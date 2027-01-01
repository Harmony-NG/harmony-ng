/* One video picture for several screen remotes: rf_mcast.h */
#include "rf_mcast.h"

#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "rf_ota.h"
#include "rf_spi.h"
#include "rf_state.h"

#define ANSWER_MS 1000 /* for the first answers of a stream */
#define CALL_MS   3000 /* remotes that do not listen are called this often */
#define RETRY_MS  10000 /* a copy to a remote that did not answer */
#define PACE_US   600  /* a remote loses frames that come faster: 400 us lost 1 of 5 */
#define ROOM_WAITS 100 /* ms without room in the dongle: it is gone */

/* bit slot - 1, set by the receive thread */
static uint8_t s_listens, s_closed;
static uint8_t s_stream;
static uint64_t s_last_ms, s_called_ms, s_lost_ms[MAX_PAIRED_REMOTES];

void rf_mcast_note(uint8_t slot, const uint8_t *payload) {
    if (slot < 1 || slot > MAX_PAIRED_REMOTES || payload[3] != __atomic_load_n(&s_stream, __ATOMIC_ACQUIRE)) return;
    uint8_t bit = (uint8_t)(1u << (slot - 1));
    if (payload[0] == RF_MCAST_LISTENS) __atomic_or_fetch(&s_listens, bit, __ATOMIC_ACQ_REL);
    else __atomic_and_fetch(&s_listens, (uint8_t)~bit, __ATOMIC_ACQ_REL);
    if (payload[0] == RF_MCAST_CLOSED) __atomic_or_fetch(&s_closed, bit, __ATOMIC_ACQ_REL);
    printf("[*] Multicast video: slot %u %s\n", slot,
           payload[0] == RF_MCAST_LISTENS ? "listens" : payload[0] == RF_MCAST_CLOSED ? "closed the picture" : "left");
}

static void call(uint8_t who) {
    uint8_t p[4] = { RF_MCAST_LISTENS, RF_MCAST_CHANNEL, RF_MCAST_PREFIX, s_stream };
    for (uint8_t slot = 1; slot <= MAX_PAIRED_REMOTES; slot++) {
        if (!(who >> (slot - 1) & 1)) continue;
        rf_frame_t f;
        rf_build_frame(&f, slot, RF_MSG_MCAST_VIDEO, ++g_tx_seq, 0, p, sizeof(p));
        rf_send_frame(&f);
    }
    s_called_ms = get_monotonic_ms();
}

static bool send_all(const uint8_t *data, uint32_t size) {
    static uint8_t s_picture;
    s_picture++;
    for (uint32_t i = 0; i * RF_MCAST_DATA_BYTES < size; i++) {
        uint32_t at = i * RF_MCAST_DATA_BYTES, left = size - at;
        uint8_t air[62] = { (uint8_t)((i & 63) | (left <= RF_MCAST_DATA_BYTES ? 0x80 : 0)),
                            (uint8_t)(RF_MCAST_DATA_MAGIC | (s_picture & 15)), s_stream, (uint8_t)i,
                            (uint8_t)size, (uint8_t)(size >> 8) };
        memcpy(&air[62 - RF_MCAST_DATA_BYTES], data + at, left < RF_MCAST_DATA_BYTES ? left : RF_MCAST_DATA_BYTES);
        int r, waits = 0;
        while ((r = rf_send_mcast(RF_MCAST_CHANNEL, air)) == 0 && waits++ < ROOM_WAITS) usleep(1000);
        if (r <= 0) return false;
        usleep(PACE_US);
    }
    return true;
}

rf_blob_result_t rf_mcast_picture(FILE *f, uint32_t size, const uint8_t *slots, int n, uint8_t *shown,
                                  uint8_t *closed, char *err, size_t err_sz) {
    uint64_t now = get_monotonic_ms();
    uint8_t all = 0, group = 0;
    for (int i = 0; i < n; i++) {
        uint8_t bit = (uint8_t)(1u << (slots[i] - 1));
        all |= bit;
        if (g_remote_versions[slots[i] - 1].caps13 & RF_CAP13_MCAST) group |= bit;
    }
    /* for one remote alone a copy is better: nothing gets lost */
    if (!rf_radio_mcast() || size > RF_MCAST_MAX_BYTES || !(group & (group - 1))) group = 0;
    bool first = !s_last_ms || now - s_last_ms > RF_MCAST_END_MS;
    if (first) {
        __atomic_store_n(&s_stream, s_stream ? (uint8_t)(s_stream + 1) : (uint8_t)(now | 1), __ATOMIC_RELEASE);
        __atomic_store_n(&s_listens, 0, __ATOMIC_RELEASE);
        __atomic_store_n(&s_closed, 0, __ATOMIC_RELEASE);
        memset(s_lost_ms, 0, sizeof(s_lost_ms));
    }
    *shown = 0;
    snprintf(err, err_sz, "no remote answers");
    rf_blob_result_t res = RF_BLOB_NO_ANSWER;

    if (group && is_ota_busy()) {
        snprintf(err, err_sz, "a remote update runs");
        return RF_BLOB_LOCAL;
    }
    uint8_t here = __atomic_load_n(&s_listens, __ATOMIC_ACQUIRE) | __atomic_load_n(&s_closed, __ATOMIC_ACQUIRE);
    if ((group & ~here) && (first || now - s_called_ms >= CALL_MS)) {
        call(group & ~here);
        for (int i = 0; first && i < ANSWER_MS / 10 && (group & ~here); i++) {
            usleep(10000);
            here = __atomic_load_n(&s_listens, __ATOMIC_ACQUIRE) | __atomic_load_n(&s_closed, __ATOMIC_ACQUIRE);
        }
    }
    uint8_t listens = group & __atomic_load_n(&s_listens, __ATOMIC_ACQUIRE);
    if (listens) {
        uint8_t *data = malloc(size);
        if (data && fread(data, 1, size, f) == size && send_all(data, size)) {
            *shown = listens;
            res = RF_BLOB_SENT;
        } else {
            snprintf(err, err_sz, "the picture was not sent");
            res = RF_BLOB_LOCAL;
        }
        free(data);
    }
    for (int i = 0; i < n; i++) {
        uint8_t bit = (uint8_t)(1u << (slots[i] - 1)), status = 0;
        uint64_t *lost = &s_lost_ms[slots[i] - 1];
        if (((group | *shown | __atomic_load_n(&s_closed, __ATOMIC_ACQUIRE)) & bit) ||
            (*lost && now - *lost < RETRY_MS)) continue;
        rewind(f);
        rf_blob_result_t r = rf_blob_send(f, size, slots[i], RF_BLOB_KIND_PICTURE, RF_BLOB_FMT_RAW, NULL, "picture",
                                          &status, NULL, err, err_sz);
        *lost = r == RF_BLOB_NO_ANSWER ? get_monotonic_ms() : 0;
        if (r == RF_BLOB_SENT) *shown |= bit;
        if (status == RF_BLOB_CLOSED) __atomic_or_fetch(&s_closed, bit, __ATOMIC_ACQ_REL);
        if (res != RF_BLOB_SENT) res = r;
    }
    *closed = all & __atomic_load_n(&s_closed, __ATOMIC_ACQUIRE);
    if (*closed == all) snprintf(err, err_sz, "%s", rf_blob_status_text(RF_BLOB_CLOSED));
    s_last_ms = get_monotonic_ms();
    return res;
}
