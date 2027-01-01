/* Video that the Hub sends to several remotes at once: remote_mcast.h */
#include "remote_mcast.h"
#include "remote_blob.h"
#include "remote_picture.h"
#include "remote_plugin.h"
#include "remote_radio.h"
#include "remote_rf.h"
#include "remote_rf_ota.h"
#include "remote_rf_sync.h"
#include "remote_state.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define QUIET_MS 6000 /* without a frame the radio goes back; the view stays for a moment longer */
#define AGAIN_MS 200 /* the chip listens from the next frame of the Hub on, and not after a frame of ours */
/* the chip's setting (mcast_on, mcast_ch, mcast_pfx) and the command that writes its RAM */
#define POKE     0x2E
#define MCAST_ON 0x044B
#define COLLECT_US 600
#define CHANNEL_0 21 /* of the stock firmware's channel numbers */

static pthread_mutex_t s_lock = PTHREAD_MUTEX_INITIALIZER;
static bool s_on;
static uint8_t s_stream, s_picture, s_next; /* s_next: the part that comes now, 0: wait for a first one */
static uint32_t s_size;
static uint8_t *s_data;
static uint64_t s_heard_ms, s_told_ms;
static unsigned s_begun, s_whole, s_late; /* pictures of this stream */

static void radio(const uint8_t *cmd, size_t len) {
    if (g_rf_fd < 0) return;
    pthread_mutex_lock(&g_rf_write_mutex);
    if (write(g_rf_fd, cmd, len) < 0) perror("write /dev/rfspi");
    pthread_mutex_unlock(&g_rf_write_mutex);
}

/* The driver reads several frames at once, which leaves the processor more time for the picture. An older
 * kernel does not have it. */
static void collect(unsigned us) {
    FILE *f = fopen("/sys/module/harmony_cc2544/parameters/remote_collect_us", "w");
    if (!f) return;
    fprintf(f, "%u", us);
    fclose(f);
}

static void radio_back(void) {
    collect(0);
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
    s_begun = s_whole = s_late = 0;
    s_heard_ms = get_monotonic_ms();
    bool on = s_on;
    pthread_mutex_unlock(&s_lock);
    if (!on) return;
    if (g_rf_pm != RF_PM_TRANSFER) remote_rf_set_power_mode(RF_PM_TRANSFER); /* else it does not listen */
    const uint8_t cmd[] = { POKE, MCAST_ON >> 8, MCAST_ON & 0xff, 3, 1, (uint8_t)((f->payload[1] + CHANNEL_0) & 0x7f), f->payload[2] };
    radio(cmd, sizeof(cmd));
    collect(COLLECT_US);
    tell(RF_MCAST_LISTENS, stream); /* the Hub's answer starts it */
    printf("[*] Multicast video: listening\n");
}

/* A frame that the Hub put into the stream: [2] slot, then the frame from its header byte on */
static void frame_for(const uint8_t *data) {
    pthread_mutex_lock(&s_lock);
    bool mine = s_on && data[1] == s_stream && data[2] == (g_remote_slot & 0x0F);
    pthread_mutex_unlock(&s_lock);
    if (!mine) return;
    rf_frame_t f;
    rf_build_frame(&f, data[2], data[4], data[3] & 0x0F, data[5], &data[6], sizeof(f.payload));
    f.hdr_flag = data[3];
    handle_hub_frame_remote(&f);
}

bool remote_mcast_data(const uint8_t *data) {
    if (data[0] == RF_MCAST_FRAME_MAGIC) {
        frame_for(data);
        return true;
    }
    if ((data[0] & 0xf0) != RF_MCAST_DATA_MAGIC) return false;
    uint8_t part = data[2];
    uint32_t size = data[3] | (uint32_t)data[4] << 8, at = (uint32_t)part * RF_MCAST_DATA_BYTES;
    pthread_mutex_lock(&s_lock);
    bool mine = s_on && data[1] == s_stream;
    if (mine) {
        s_heard_ms = get_monotonic_ms();
        if (part == 0) {
            s_picture = data[0];
            s_begun++;
            s_size = size;
        }
        if (part != s_next && part != 0) {
            s_next = 0; /* a part is missing */
        } else if (data[0] == s_picture && size == s_size && at < size && size <= RF_MCAST_MAX_BYTES) {
            uint32_t n = size - at < RF_MCAST_DATA_BYTES ? size - at : RF_MCAST_DATA_BYTES;
            memcpy(s_data + at, &data[5], n);
            s_next = (uint8_t)(part + 1);
            if (at + n == size) {
                s_whole++;
                s_late += !remote_picture_put(s_data, size);
                s_next = 0;
            }
        } else {
            s_next = 0;
        }
    }
    pthread_mutex_unlock(&s_lock);
    return mine;
}

bool remote_mcast_listens(void) {
    pthread_mutex_lock(&s_lock);
    bool on = s_on;
    pthread_mutex_unlock(&s_lock);
    return on;
}

void remote_mcast_tick(uint64_t now_ms) {
    pthread_mutex_lock(&s_lock);
    bool closed = s_on && remote_picture_refused();
    bool stop = s_on && (closed || busy() || ms_since(now_ms, s_heard_ms) > QUIET_MS);
    uint8_t stream = s_stream;
    if (stop) {
        printf("[*] Multicast video: %s, %u pictures begun, %u whole, %u of them left out for a newer one\n", closed ? "closed" : "ended", s_begun, s_whole, s_late);
        s_on = false;
        free(s_data);
        s_data = NULL;
    }
    bool on = s_on, again = on && ms_since(now_ms, s_heard_ms) > AGAIN_MS && ms_since(now_ms, s_told_ms) > AGAIN_MS;
    if (again) s_told_ms = now_ms;
    pthread_mutex_unlock(&s_lock);
    if (stop) {
        radio_back();
        if (!busy()) remote_rf_set_power_mode(RF_PM_ACTIVE);
        tell(closed ? RF_MCAST_CLOSED : RF_MCAST_LEFT, stream);
    } else if (on && g_rf_pm != RF_PM_TRANSFER) {
        remote_rf_set_power_mode(RF_PM_TRANSFER); /* a transfer ended meanwhile */
    }
    if (again) tell(RF_MCAST_LISTENS, stream);
}

void remote_mcast_init(void) {
    if (remote_radio_is_fast()) radio_back();
}
