/* One video picture for several remotes: what the Hub sends (rf_mcast.c) comes together on the remote
 * (remote_mcast.c); lost parts are repaired, and too many leave only that picture out; a user who closes it gets no more, another remote does; remotes
 * without multicast get copies, and one that does not answer is left alone for a while. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static unsigned long long s_now = 50000;
#define usleep(us) ((void)(s_now += (us) / 1000))
#include "../payload/source/rf_mcast.c"
#undef usleep

/* the remote's part (test_rf_mcast_remote.c) */
void remote_mcast_start(const rf_frame_t *f);
bool remote_mcast_data(const uint8_t *data);
void remote_mcast_tick(uint64_t now_ms);

remote_version_t g_remote_versions[MAX_PAIRED_REMOTES];
uint8_t g_tx_seq;
static bool s_dongle = true;
static int s_normal; /* frames sent the normal way */
static int s_drops = 1, s_drop = -1, s_sent, s_calls, s_copies[7];
static rf_blob_result_t s_copy_result = RF_BLOB_SENT;
static uint8_t s_copy_status;

uint64_t get_monotonic_ms(void) { return s_now; }
const char *rf_blob_status_text(uint8_t st) { (void)st; return "closed"; }
bool (*volatile g_rf_mcast_frame)(uint8_t slot, const uint8_t *frame);
paired_remote_t g_paired_remotes[MAX_PAIRED_REMOTES];
static int s_states[7];
void rf_send_hub_activity_query_reply(uint8_t seq, uint8_t slot) { (void)seq; s_states[slot]++; }
bool is_ota_busy(void) { return false; }
bool rf_radio_mcast(void) { return s_dongle; }
static void heard(uint8_t slot, uint8_t type);
int rf_send_frame(rf_frame_t *f) {
    if (g_rf_mcast_frame && g_rf_mcast_frame(f->dev_slot, &((uint8_t *)f)[4])) return 0;
    if (f->msg_type != RF_MSG_MCAST_VIDEO) return ++s_normal;
    if (f->payload[0] != RF_MCAST_LISTENS) return 0; /* the answer to a remote that listens */
    s_calls++;
    if (f->dev_slot == 1) remote_mcast_start(f); /* slot 1 is the real remote code, slot 2 answers below */
    if (f->dev_slot == 2) heard(2, RF_MSG_MCAST_VIDEO), rf_mcast_note(2, (uint8_t[]){ RF_MCAST_LISTENS, 0, 0, f->payload[3] });
    return 0;
}
int rf_send_mcast(uint8_t channel, const uint8_t frame[62]) {
    assert(channel == RF_MCAST_CHANNEL);
    assert((frame[0] & 0x40) == 0);
    bool lost = s_drop >= 0 && s_sent >= s_drop && s_sent < s_drop + s_drops;
    s_sent++;
    if (!lost) remote_mcast_data(&frame[1]);
    return 1;
}
rf_blob_result_t rf_blob_send(FILE *f, uint32_t size, uint8_t slot, uint8_t kind, uint8_t fmt,
                              void (*progress)(uint32_t sent, uint32_t total), const char *label,
                              uint8_t *status, uint8_t *detail, char *err, size_t err_sz) {
    (void)kind; (void)fmt; (void)progress; (void)label; (void)detail; (void)err; (void)err_sz;
    assert(ftell(f) == 0 && size);
    s_copies[slot]++;
    *status = s_copy_status;
    return s_copy_result;
}

extern uint8_t g_shown[];
extern uint32_t g_shown_size;
extern int g_shown_count, g_listening, g_power;
extern bool g_user_closed;
extern rf_frame_t g_got;
extern int g_got_count;
static void heard(uint8_t slot, uint8_t type) {
    g_paired_remotes[slot - 1].last_seen_mono_s = (uint32_t)(s_now / 1000);
    rf_mcast_heard(slot, type);
}
void remote_said(const uint8_t *payload) { heard(1, RF_MSG_MCAST_VIDEO); rf_mcast_note(1, payload); }

static uint8_t s_shown_by, s_closed_by;
static uint8_t s_pic[RF_MCAST_MAX_BYTES + 1];
static rf_blob_result_t show(uint32_t size, const uint8_t *slots, int n) {
    char err[96];
    FILE *f = tmpfile();
    assert(f);
    for (uint32_t i = 0; i < size; i++) s_pic[i] = (uint8_t)(rand() >> 7);
    fwrite(s_pic, 1, size, f);
    rewind(f);
    s_sent = 0;
    memset(s_copies, 0, sizeof(s_copies));
    rf_blob_result_t r = rf_mcast_picture(f, size, slots, n, &s_shown_by, &s_closed_by, err, sizeof(err));
    fclose(f);
    return r;
}

int main(void) {
    const uint8_t both[] = { 1, 2 }, three[] = { 1, 2, 3 };
    g_remote_versions[0].caps13 = g_remote_versions[1].caps13 = RF_CAP13_MCAST;

    static const uint32_t sizes[] = { 1, 55, 56, 57, 112, 3000, RF_MCAST_MAX_BYTES };
    for (int i = 0; i < 7; i++) {
        assert(show(sizes[i], both, 2) == RF_BLOB_SENT && s_shown_by == 3 && s_closed_by == 0);
        assert(g_shown_count == i + 1 && g_shown_size == sizes[i] && memcmp(g_shown, s_pic, sizes[i]) == 0);
    }
    assert(s_calls == 2 && g_listening == 1 && !s_copies[1] && !s_copies[2]);

    /* any frame lost: repaired. Then each run of two to four lost, with 72 parts and 5 repair frames */
    for (int i = 0; i < 5; i++) {
        int before = g_shown_count;
        s_drop = i;
        show(200, both, 2);
        assert(s_sent == 5 && g_shown_count == before + 1 && g_shown_size == 200 && memcmp(g_shown, s_pic, 200) == 0);
    }
    for (int i = 0; i < 72; i++) {
        int before = g_shown_count;
        s_drop = i;
        s_drops = 2 + i % 3;
        if (i + s_drops > 72) break;
        show(4000, both, 2);
        assert(s_sent == 77 && g_shown_count == before + 1 && memcmp(g_shown, s_pic, 4000) == 0);
    }
    /* more than that lost: that picture only */
    for (int i = 0; i < 60; i += 7) {
        int before = g_shown_count;
        s_drop = i;
        s_drops = 6;
        show(4000, both, 2);
        assert(g_shown_count == before);
        s_drop = -1;
        show(4000, both, 2);
        assert(g_shown_count == before + 1 && memcmp(g_shown, s_pic, 4000) == 0);
    }
    s_drop = -1;
    s_drops = 1;

    /* other frames to a remote that listens go into the stream, but not the first one after a frame of its own */
    rf_frame_t f;
    rf_build_frame(&f, 1, RF_MSG_ACK, 9, 3, (const uint8_t *)"0123456789abcdefghijklmno", 25);
    assert(rf_send_frame(&f) == 0 && g_got_count == 1 && !s_normal);
    assert(memcmp(&f.hdr_flag, &g_got.hdr_flag, 28) == 0 && g_got.dev_slot == 1 && g_got.seq == 9);
    heard(1, RF_MSG_BUTTON_PRESS);
    rf_send_frame(&f);
    assert(s_normal == 1 && g_got_count == 1);
    rf_send_frame(&f);
    assert(s_normal == 1 && g_got_count == 2);
    f.dev_slot = 2; /* the radio of remote 1 hears it too */
    rf_send_frame(&f);
    assert(s_normal == 1 && g_got_count == 2);
    f.dev_slot = 3;
    rf_send_frame(&f);
    assert(s_normal == 2);
    heard(1, RF_MSG_BUTTON_PRESS); /* a key without an answer: the next picture brings the radio back */
    show(100, both, 2);
    rf_send_frame(&f);
    f.dev_slot = 1;
    rf_send_frame(&f);
    assert(g_got_count == 3);
    /* each listener is told the state once a second; one that started again is called at once */
    int states = s_states[1];
    s_now += 1000;
    show(100, both, 2);
    show(100, both, 2);
    assert(s_states[1] == states + 1 && s_states[2] && !s_states[3]);
    s_calls = 0;
    heard(1, RF_MSG_VERSION_REPORT);
    assert(s_calls == 1 && show(100, both, 2) == RF_BLOB_SENT && s_shown_by == 3);
    /* one that is silent for long is gone: the Hub calls it again */
    assert(rf_mcast_listens(1) && rf_mcast_listens(2) && !rf_mcast_listens(3) && !rf_mcast_listens(0));
    s_calls = 0;
    g_paired_remotes[1].last_seen_mono_s -= 80;
    assert(!rf_mcast_listens(2));
    s_now += 3000;
    show(100, both, 2);
    assert(s_calls == 1 && s_shown_by == 3);

    /* too large for the stream, or no dongle that can: copies. A third remote without it: its copy only */
    show(RF_MCAST_MAX_BYTES + 1, both, 2);
    assert(s_sent == 0 && s_copies[1] == 1 && s_copies[2] == 1);
    s_dongle = false;
    show(100, both, 2);
    assert(s_sent == 0 && s_copies[1] == 1 && s_copies[2] == 1 && s_shown_by == 3);
    s_dongle = true;
    show(100, three, 3);
    assert(s_sent == 3 && !s_copies[1] && !s_copies[2] && s_copies[3] == 1 && s_shown_by == 7);

    /* the third one does not answer: not asked for each picture */
    s_copy_result = RF_BLOB_NO_ANSWER;
    assert(show(100, three, 3) == RF_BLOB_SENT && s_copies[3] == 1 && s_shown_by == 3);
    assert(show(100, three, 3) == RF_BLOB_SENT && s_copies[3] == 0);
    for (int i = 0; i < 5; i++) {
        s_now += 2100;
        show(100, three, 3);
        assert(s_copies[3] == (i == 4));
    }

    /* the user of remote 1 closes it: the radio goes back, the Hub goes on for the others only */
    g_user_closed = true;
    remote_mcast_tick(s_now);
    assert(!g_listening && g_power == RF_PM_ACTIVE);
    int before = g_shown_count;
    assert(show(100, both, 2) == RF_BLOB_SENT && s_shown_by == 2 && s_closed_by == 1);
    s_now += 4000;
    s_calls = 0;
    show(100, both, 2);
    assert(s_calls == 0 && g_shown_count == before);
    /* both closed: nothing is sent */
    rf_mcast_note(2, (uint8_t[]){ RF_MCAST_CLOSED, 0, 0, s_stream });
    assert(show(100, both, 2) != RF_BLOB_SENT && s_closed_by == 3 && s_sent == 0);

    /* a new stream after a pause; then the Hub is silent: the radio goes back, and the next picture calls again */
    g_user_closed = false;
    s_now += RF_MCAST_END_MS + 1000;
    assert(show(100, both, 2) == RF_BLOB_SENT && s_shown_by == 3 && g_listening && g_shown_count == before + 1);
    remote_mcast_tick(s_now + 5000);
    assert(g_listening);
    remote_mcast_tick(s_now + 7000);
    assert(!g_listening);
    printf("[+] test_rf_mcast: one picture for several remotes\n");
    return 0;
}
