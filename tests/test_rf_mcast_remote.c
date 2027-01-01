/* The remote's side of test_rf_mcast.c: remote_mcast.c with a picture view and a radio that only note */
#include <unistd.h>

static ssize_t radio_write(int fd, const void *cmd, size_t len);
#define write radio_write
#define rf_send_frame remote_send_frame
#define remote_radio_is_fast radio_fast_file
#include "remote_radio.h"
#undef remote_radio_is_fast
static inline int remote_radio_is_fast(void) { return 1; }
#include "../payload/source/remote/remote_mcast.c"
#undef write

int g_rf_fd = 3;
pthread_mutex_t g_rf_write_mutex = PTHREAD_MUTEX_INITIALIZER;
uint8_t g_rf_pm = RF_PM_ACTIVE, g_remote_slot = 1;
volatile bool g_is_ota_updating;
uint8_t g_shown[RF_MCAST_MAX_BYTES];
uint32_t g_shown_size;
int g_shown_count, g_listening, g_power;
bool g_user_closed;
void remote_said(const uint8_t *payload);

static ssize_t radio_write(int fd, const void *cmd, size_t len) {
    const uint8_t *c = cmd;
    (void)fd;
    if (c[0] == POKE) g_listening = c[4];
    return (ssize_t)len;
}
rf_frame_t g_got;
int g_got_count;
void handle_hub_frame_remote(const rf_frame_t *f) { g_got = *f, g_got_count++; }
int remote_send_frame(rf_frame_t *f) {
    remote_said(f->payload);
    return 0;
}
void remote_rf_set_power_mode(uint8_t mode) { g_rf_pm = mode, g_power = mode; }
bool remote_blob_streaming(void) { return false; }
bool remote_plugin_blob_active(void) { return false; }
bool remote_picture_refused(void) { return g_user_closed; }
bool remote_picture_put(const uint8_t *data, size_t len) {
    memcpy(g_shown, data, len);
    g_shown_size = (uint32_t)len;
    g_shown_count++;
    return true;
}
