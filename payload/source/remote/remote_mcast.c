/* Video that the Hub sends to several remotes at once: remote_mcast.h */
#include "remote_mcast.h"
#include "remote_blob.h"
#include "remote_picture.h"
#include "remote_plugin.h"
#include "remote_radio.h"
#include "remote_rf.h"
#include "remote_rf_ota.h"
#include "remote_state.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define QUIET_MS 6000 /* without a frame the radio goes back; the view stays for a moment longer */
/* the chip's setting (mcast_on, mcast_ch, mcast_pfx) and the command that writes its RAM */
#define POKE     0x2E
#define MCAST_ON 0x044B
#define CHANNEL_0 21 /* of the stock firmware's channel numbers */

static pthread_mutex_t s_lock = PTHREAD_MUTEX_INITIALIZER;
static bool s_on;
static uint8_t s_stream, s_picture, s_next; /* s_next: the part that comes now, 0: wait for a first one */
static uint32_t s_size;
static uint8_t *s_data;
static uint64_t s_heard_ms;

static void radio(const uint8_t *cmd, size_t len) {
    if (g_rf_fd < 0) return;
    pthread_mutex_lock(&g_rf_write_mutex);
    if (write(g_rf_fd, cmd, len) < 0) perror("write /dev/rfspi");
    pthread_mutex_unlock(&g_rf_write_mutex);
}

static void radio_back(void) {
    static const uint8_t off[] = { POKE, MCAST_ON >> 8, MCAST_ON & 0xff, 1, 0 };
    radio(off, sizeof(off));
}

static void tell(uint8_t what, uint8_t stream) {
    uint8_t p[4] = { what, 0, 0, stream };
    rf_frame_t f;
    rf_build_frame(&f, g_remote_slot, RF_MSG_MCAST_VIDEO, ++g_tx_seq, 0, p, sizeof(p));
    rf_send_frame(&f);
}

static bool busy(void) {
    return g_is_ota_updating || remote_blob_streaming() || remote_plugin_blob_active();
}

void remote_mcast_start(const rf_frame_t *f) {
    uint8_t stream = f->payload[3];
    if (f->payload[0] != RF_MCAST_LISTENS || !remote_radio_is_fast() || busy()) return;
    if (remote_picture_refused()) {
        tell(RF_MCAST_CLOSED, stream);
        return;
    }
    pthread_mutex_lock(&s_lock);
    if (!s_data) s_data = malloc(RF_MCAST_MAX_BYTES);
    s_on = s_data != NULL;
    s_stream = stream;
    s_next = 0;
    s_heard_ms = get_monotonic_ms();
    bool on = s_on;
    pthread_mutex_unlock(&s_lock);
    if (!on) return;
    tell(RF_MCAST_LISTENS, stream); /* before the radio leaves the Hub's channel: it sends first */
    if (g_rf_pm != RF_PM_TRANSFER) remote_rf_set_power_mode(RF_PM_TRANSFER); /* else it does not listen */
    const uint8_t cmd[] = { POKE, MCAST_ON >> 8, MCAST_ON & 0xff, 3, 1, (uint8_t)((f->payload[1] + CHANNEL_0) & 0x7f), f->payload[2] };
    radio(cmd, sizeof(cmd));
    printf("[*] Multicast video: listening\n");
}

bool remote_mcast_data(const uint8_t *data) {
    if ((data[0] & 0xf0) != RF_MCAST_DATA_MAGIC) return false;
    uint8_t part = data[2];
    uint32_t size = data[3] | (uint32_t)data[4] << 8, at = (uint32_t)part * RF_MCAST_DATA_BYTES;
    pthread_mutex_lock(&s_lock);
    bool mine = s_on && data[1] == s_stream;
    if (mine) {
        s_heard_ms = get_monotonic_ms();
        if (part == 0) {
            s_picture = data[0];
            s_size = size;
        }
        if (part != s_next && part != 0) {
            s_next = 0; /* a part is missing */
        } else if (data[0] == s_picture && size == s_size && at < size && size <= RF_MCAST_MAX_BYTES) {
            uint32_t n = size - at < RF_MCAST_DATA_BYTES ? size - at : RF_MCAST_DATA_BYTES;
            memcpy(s_data + at, &data[5], n);
            s_next = (uint8_t)(part + 1);
            if (at + n == size) {
                remote_picture_put(s_data, size);
                s_next = 0;
            }
        } else {
            s_next = 0;
        }
    }
    pthread_mutex_unlock(&s_lock);
    return mine;
}

void remote_mcast_tick(uint64_t now_ms) {
    pthread_mutex_lock(&s_lock);
    bool closed = s_on && remote_picture_refused();
    bool stop = s_on && (closed || busy() || ms_since(now_ms, s_heard_ms) > QUIET_MS);
    uint8_t stream = s_stream;
    if (stop) {
        s_on = false;
        free(s_data);
        s_data = NULL;
    }
    bool on = s_on;
    pthread_mutex_unlock(&s_lock);
    if (stop) {
        radio_back();
        if (!busy()) remote_rf_set_power_mode(RF_PM_ACTIVE);
        tell(closed ? RF_MCAST_CLOSED : RF_MCAST_LEFT, stream);
        printf("[*] Multicast video: %s\n", closed ? "closed" : "ended");
    } else if (on && g_rf_pm != RF_PM_TRANSFER) {
        remote_rf_set_power_mode(RF_PM_TRANSFER); /* a transfer ended meanwhile */
    }
}

void remote_mcast_init(void) {
    if (remote_radio_is_fast()) radio_back();
}
