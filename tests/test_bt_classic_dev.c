/* End-to-end hub_btstack test for classic-hid-device-v1 (bt_classic_dev.c + bt_pairing.c + bt_hid.c):
 *   - Data-only mode: press/hold/release, case-insensitive key lookup (0B == 0b), key_map translation
 *   - Process-backed mode over real AF_UNIX SOCK_SEQPACKET: CONNECTED, OUTPUT_REPORT, COMMAND,
 *     INPUT_REPORT isolation (unowned cid dropped), DISCONNECTED
 *   - Non-blocking hang guard (iranl Addition #2): full socket -> close -> idle_report -> reconnect
 *     + CONNECTED replay
 *   - Dormant disabled/removed plugin: never connects and never falls back to keyboard identity
 *   - Pairing/security flags: security_exempt ignores keep_bond, drop_acl_on_disconnect calls gap_disconnect */
#define TEST_DIR "/tmp/hng_test_bt_classic_dev"
#define ACTIVITIES_FILE TEST_DIR "/activities.json"
#define BT_FAKE_CUSTOM_HID_SEND

#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include "bt_fake_btstack.h"

/* Capture full reports up to 64 bytes */
static uint8_t s_hid_pkts[64][64];
static uint16_t s_hid_lens[64];
static uint16_t s_hid_cids[64];
static int s_nhid;

uint8_t hid_device_send_interrupt_message(uint16_t cid, const uint8_t *msg, uint16_t len) {
    if (s_nhid < 64 && len <= 64) {
        s_hid_cids[s_nhid] = cid;
        s_hid_lens[s_nhid] = len;
        memcpy(s_hid_pkts[s_nhid], msg, len);
        s_nhid++;
    }
    return 0;
}

#include "../payload/source/hub_btstack/bt_state.c"
#include "../payload/source/hub_btstack/bt_paths.c"
#include "../payload/source/hub_btstack/bt_instance.c"
#include "../payload/source/bt_adapters.c"
#include "../payload/source/hub_btstack/bt_hid.c"
#include "../payload/source/hub_btstack/bt_hid_queue.c"
#include "../payload/source/hub_btstack/bt_cmd.c"
#include "../payload/source/hub_btstack/bt_reply.c"
#include "../payload/source/hub_btstack/bt_pairing.c"

static int g_pass = 0;
static int g_fail = 0;
#define CHECK(cond, msg) do { \
    if (cond) { g_pass++; printf("  PASS %s\n", msg); } \
    else { g_fail++; fprintf(stderr, "  FAIL %s (line %d)\n", msg, __LINE__); } \
} while (0)

static void write_bin(const classic_hid_device_t *def) {
    mkdir(TEST_DIR, 0755);
    mkdir(HARMONY_PLUGINS_RUN_DIR, 0755);
    mkdir(CLASSIC_HID_DEVICES_DIR, 0755);
    char path[256];
    assert(classic_hid_bin_path(def->id, path, sizeof(path)) == 0);
    FILE *f = fopen(path, "wb");
    assert(f);
    assert(fwrite(def, 1, sizeof(*def), f) == sizeof(*def));
    fclose(f);
}

static void reset_all(void) {
    bt_classic_dev_shutdown();
    memset(g_hosts, 0, sizeof(g_hosts));
    for (int i = 0; i < MAX_HOST_CONNS; i++) g_hosts[i].acl_handle = HCI_CON_HANDLE_INVALID;
    g_active_host_idx = -1;
    g_host_pending_release_type = 0;
    g_host_pending_cid = 0;
    s_nhid = 0;
    reset_calls();
    s_serve_sdp_calls = 0;
    s_now_ms = 1000;
    unlink(BT_PROFILES_FILE);
    unlink(DEVICES_FILE);
    unlink(ACTIVITIES_FILE);
    bt_classic_dev_init();
}

static const uint8_t HOST_A[6] = {0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0x01};
static const uint8_t HOST_B[6] = {0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0x02};

static int make_server_sock(const char *id) {
    char path[160];
    assert(classic_hid_socket_path(id, path, sizeof(path)) == 0);
    unlink(path);
    int sfd = socket(AF_UNIX, SOCK_SEQPACKET, 0);
    assert(sfd >= 0);
    struct sockaddr_un sun;
    memset(&sun, 0, sizeof(sun));
    sun.sun_family = AF_UNIX;
    snprintf(sun.sun_path, sizeof(sun.sun_path), "%s", path);
    assert(bind(sfd, (struct sockaddr *)&sun, sizeof(sun)) == 0);
    assert(listen(sfd, 4) == 0);
    return sfd;
}

static int accept_nb(int sfd) {
    struct pollfd p = { .fd = sfd, .events = POLLIN };
    if (poll(&p, 1, 200) <= 0) return -1;
    int cfd = accept(sfd, NULL, NULL);
    if (cfd >= 0) {
        int fl = fcntl(cfd, F_GETFL, 0);
        fcntl(cfd, F_SETFL, fl | O_NONBLOCK);
    }
    return cfd;
}

static void test_data_only(void) {
    printf("[-] Data-only mode: press, release, case-insensitive lookup, key_map\n");
    reset_all();
    classic_hid_device_t *def = (classic_hid_device_t *)calloc(1, sizeof(*def));
    def->magic = CLASSIC_HID_BIN_MAGIC;
    def->version = CLASSIC_HID_BIN_VERSION;
    snprintf(def->id, sizeof(def->id), "data-dev");
    snprintf(def->name, sizeof(def->name), "Data Remote");
    def->cod = 0x00250C;
    def->vendor_id_source = 2;
    def->vendor_id = 0x1234;
    def->product_id = 0x5678;
    def->dev_version = 0x0100;
    def->security_exempt = 1;
    def->keep_bond = 0;
    def->auto_reconnect = 1;
    def->default_hold_ms = 55;
    def->max_report_bytes = 13;
    def->descriptor_len = 2;
    def->descriptor[0] = 0x05; def->descriptor[1] = 0x01;
    uint8_t idle[13] = {0xa1,0x01,0,0,0,0xff,0xff,0xff,0xff,0xff,0xff,0x00,0x05};
    uint8_t k0b[13]  = {0xa1,0x01,0,0,0x08,0x0b,0xff,0xff,0xff,0xff,0xff,0x01,0x05};
    def->idle_len = 13;
    memcpy(def->idle_report, idle, 13);
    def->key_count = 1;
    snprintf(def->keys[0].name, sizeof(def->keys[0].name), "0b");
    def->keys[0].report_len = 13;
    memcpy(def->keys[0].report, k0b, 13);
    def->kbd_map_count = 1;
    def->kbd_map[0].usage = 0x28;
    snprintf(def->kbd_map[0].key, sizeof(def->kbd_map[0].key), "0b");
    def->cons_map_count = 1;
    def->cons_map[0].usage = 0x0041;
    snprintf(def->cons_map[0].key, sizeof(def->cons_map[0].key), "0b");
    write_bin(def);

    host_mode_save_plugin(HOST_A, "data-dev");
    CHECK(host_profile_load(HOST_A) == BT_PROFILE_PLUGIN, "bt_host_profiles loads BT_PROFILE_PLUGIN");
    char pid[64] = "";
    CHECK(host_profile_plugin_load(HOST_A, pid, sizeof(pid)) && strcmp(pid, "data-dev") == 0,
          "host_profile_plugin_load returns plugin id");

    host_conn_t *h = register_host_target(HOST_A, "Data Host");
    assert(h);
    h->connected = true;
    h->hid_cid = 0x41;
    g_active_host_idx = (int)(h - g_hosts);

    CHECK(send_host_named_key("PLUGIN:data-dev:0B"), "case-insensitive PLUGIN:data-dev:0B accepted");
    CHECK(s_nhid == 1 && s_hid_lens[0] == 13 && memcmp(s_hid_pkts[0], k0b, 13) == 0, "press report sent");
    send_host_release_all();
    CHECK(s_nhid == 2 && s_hid_lens[1] == 13 && memcmp(s_hid_pkts[1], idle, 13) == 0, "non-zero idle report sent on release");

    s_nhid = 0;
    send_host_keyboard_report(0, 0x28);
    CHECK(s_nhid == 1 && memcmp(s_hid_pkts[0], k0b, 13) == 0, "key_map.keyboard translated 0x28 -> 0b");
    send_host_release_all();
    s_nhid = 0;
    send_host_consumer_report(0x0041);
    CHECK(s_nhid == 1 && memcmp(s_hid_pkts[0], k0b, 13) == 0, "key_map.consumer translated 0x0041 -> 0b");
    CHECK(!bt_classic_dev_keep_bond("data-dev"), "security_exempt plugin never keeps bond");

    /* Explicit btKeyHoldMs: 40 overrides plugin default_hold_ms (55); unset uses 55 */
    s_fake_bt_key_hold_ms = 40;
    s_fake_bt_key_hold_ms_set = false;
    CHECK(plugin_hold_ms("data-dev") == 55, "unset btKeyHoldMs falls back to plugin default_hold_ms (55)");
    s_fake_bt_key_hold_ms = 40;
    s_fake_bt_key_hold_ms_set = true;
    CHECK(plugin_hold_ms("data-dev") == 40, "explicit btKeyHoldMs: 40 overrides plugin default_hold_ms");
    s_fake_bt_key_hold_ms_set = false;

    free(def);
}

static void test_process_ipc_and_hang_guard(void) {
    printf("[-] Process-backed SOCK_SEQPACKET IPC, isolation, and hang guard\n");
    reset_all();
    classic_hid_device_t *def = (classic_hid_device_t *)calloc(1, sizeof(*def));
    def->magic = CLASSIC_HID_BIN_MAGIC;
    def->version = CLASSIC_HID_BIN_VERSION;
    def->has_process = 1;
    snprintf(def->id, sizeof(def->id), "proc-dev");
    snprintf(def->name, sizeof(def->name), "Proc Controller");
    def->cod = 0x002508;
    def->vendor_id_source = 2;
    def->vendor_id = 0x057E;
    def->product_id = 0x2009;
    def->dev_version = 0x0100;
    def->keep_bond = 1;
    def->drop_acl_on_disconnect = 1;
    def->auto_reconnect = 0;
    def->max_report_bytes = 50;
    def->descriptor_len = 2;
    def->descriptor[0] = 0x05; def->descriptor[1] = 0x01;
    uint8_t idle[13] = {0xa1,0x30,0x00,0x90,0,0,0,0,0x08,0x80,0,0x08,0x80};
    uint8_t mask[13] = {0xff,0xff,0x00,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff};
    def->idle_len = 13;
    memcpy(def->idle_report, idle, 13);
    def->idle_mask_len = 13;
    memcpy(def->idle_mask, mask, 13);
    def->key_count = 1;
    snprintf(def->keys[0].name, sizeof(def->keys[0].name), "Home");
    def->kbd_map_count = 1;
    def->kbd_map[0].usage = 0x4a;
    snprintf(def->kbd_map[0].key, sizeof(def->kbd_map[0].key), "Home");
    write_bin(def);

    int sfd = make_server_sock("proc-dev");
    host_mode_save_plugin(HOST_A, "proc-dev");
    host_conn_t *h = register_host_target(HOST_A, "Console");
    assert(h);
    h->connected = true;
    h->hid_cid = 0x61;
    h->acl_handle = 0x0042;
    g_active_host_idx = (int)(h - g_hosts);

    bt_classic_dev_on_opened(0x61, HOST_A, "proc-dev");
    int cfd = accept_nb(sfd);
    CHECK(cfd >= 0, "hub_btstack connected as SOCK_SEQPACKET client");

    uint8_t buf[128];
    uint8_t ver, type; uint16_t cid, flags, len;
    ssize_t n = recv(cfd, buf, sizeof(buf), 0);
    classic_hid_unpack_hdr(buf, &ver, &type, &cid, &flags, &len);
    CHECK(n == 20 && ver == 1 && type == CLASSIC_HID_MSG_CONNECTED && cid == 0x61 && len == 12 &&
          memcmp(buf + 8, HOST_A, 6) == 0, "0x01 CONNECTED sent with host_bdaddr || local_bdaddr");

    /* OUTPUT_REPORT forwarded */
    uint8_t out_rep[6] = {0xa2, 0x01, 0x00, 0x01, 0x02, 0x03};
    CHECK(bt_classic_dev_raw_data(0x61, out_rep, sizeof(out_rep)), "OUTPUT_REPORT consumed");
    n = recv(cfd, buf, sizeof(buf), 0);
    classic_hid_unpack_hdr(buf, &ver, &type, &cid, &flags, &len);
    CHECK(n == 8 + 6 && type == CLASSIC_HID_MSG_OUTPUT_REPORT && memcmp(buf + 8, out_rep, 6) == 0,
          "0x03 OUTPUT_REPORT forwarded to plugin");

    /* COMMAND forwarded with canonical key name */
    CHECK(send_host_plugin_key("proc-dev", "home", CLASSIC_HID_ACTION_PRESS, true), "case-insensitive COMMAND sent");
    n = recv(cfd, buf, sizeof(buf), 0);
    classic_hid_unpack_hdr(buf, &ver, &type, &cid, &flags, &len);
    CHECK(n == 8 + 5 && type == CLASSIC_HID_MSG_COMMAND && (flags & CLASSIC_HID_FLAG_HOLD) &&
          buf[8] == CLASSIC_HID_ACTION_PRESS && memcmp(buf + 9, "Home", 4) == 0,
          "0x05 COMMAND sent with canonical key name and HOLD flag");
    send_host_plugin_key("proc-dev", "home", CLASSIC_HID_ACTION_RELEASE, false);
    n = recv(cfd, buf, sizeof(buf), 0);
    classic_hid_unpack_hdr(buf, &ver, &type, &cid, &flags, &len);
    CHECK(n == 8 + 5 && type == CLASSIC_HID_MSG_COMMAND && buf[8] == CLASSIC_HID_ACTION_RELEASE,
          "explicit RELEASE sends action=2 to plugin");

    /* Held key via key_map (KBD_DOWN -> RELEASE / RELEASE_ALL) sends action=1 and action=2 */
    g_host_send_hold_mode = 1;
    send_host_keyboard_report(0, 0x4a);
    g_host_send_hold_mode = 0;
    n = recv(cfd, buf, sizeof(buf), 0);
    classic_hid_unpack_hdr(buf, &ver, &type, &cid, &flags, &len);
    CHECK(n == 8 + 5 && type == CLASSIC_HID_MSG_COMMAND && buf[8] == CLASSIC_HID_ACTION_PRESS &&
          memcmp(buf + 9, "Home", 4) == 0 && g_host_pending_release_type == 7 &&
          g_host_key_release_timer.armed,
          "KBD_DOWN via key_map sends COMMAND press and arms hold safety timer");
    send_host_release_all();
    n = recv(cfd, buf, sizeof(buf), 0);
    classic_hid_unpack_hdr(buf, &ver, &type, &cid, &flags, &len);
    CHECK(n == 8 + 5 && type == CLASSIC_HID_MSG_COMMAND && buf[8] == CLASSIC_HID_ACTION_RELEASE &&
          memcmp(buf + 9, "Home", 4) == 0 && !g_host_key_release_timer.armed,
          "RELEASE/RELEASE_ALL sends COMMAND release to process-backed plugin");

    /* Hold safety timer expiry also emits COMMAND release */
    g_host_send_hold_mode = 1;
    send_host_keyboard_report(0, 0x4a);
    g_host_send_hold_mode = 0;
    (void)recv(cfd, buf, sizeof(buf), 0); /* drain press */
    CHECK(g_host_key_release_timer.armed, "safety timer armed on second KBD_DOWN");
    g_host_key_release_timer.armed = false;
    g_host_key_release_timer.process(&g_host_key_release_timer);
    n = recv(cfd, buf, sizeof(buf), 0);
    classic_hid_unpack_hdr(buf, &ver, &type, &cid, &flags, &len);
    CHECK(n == 8 + 5 && type == CLASSIC_HID_MSG_COMMAND && buf[8] == CLASSIC_HID_ACTION_RELEASE,
          "hold safety timer expiry sends COMMAND release to process-backed plugin");

    /* INPUT_REPORT isolation: unowned cid dropped, owned cid delivered */
    classic_hid_slot_t *slot = find_slot("proc-dev");
    assert(slot);
    uint8_t in_msg[8 + 13];
    classic_hid_pack_hdr(in_msg, 1, CLASSIC_HID_MSG_INPUT_REPORT, 0x99 /* unowned */, 0, 13);
    memcpy(in_msg + 8, idle, 13);
    send(cfd, in_msg, sizeof(in_msg), 0);
    sock_on_read(&slot->sock_ds, DATA_SOURCE_CALLBACK_READ);
    CHECK(s_nhid == 0, "INPUT_REPORT for unowned cid dropped");

    classic_hid_pack_hdr(in_msg, 1, CLASSIC_HID_MSG_INPUT_REPORT, 0x61 /* owned */, 0, 13);
    send(cfd, in_msg, sizeof(in_msg), 0);
    sock_on_read(&slot->sock_ds, DATA_SOURCE_CALLBACK_READ);
    CHECK(s_nhid == 1 && s_hid_cids[0] == 0x61 && memcmp(s_hid_pkts[0], idle, 13) == 0,
          "INPUT_REPORT for owned cid delivered");

    /* Non-blocking hang guard: fill receive buffer without reading */
    int rcv = 2048;
    setsockopt(cfd, SOL_SOCKET, SO_RCVBUF, &rcv, sizeof(rcv));
    int snd = 2048;
    setsockopt(slot->sock_fd, SOL_SOCKET, SO_SNDBUF, &snd, sizeof(snd));
    s_nhid = 0;
    uint8_t big_out[50];
    memset(big_out, 0x11, sizeof(big_out));
    big_out[0] = 0xa2; big_out[1] = 0x01;
    bool closed_on_full = false;
    for (int i = 0; i < 20000; i++) {
        bt_classic_dev_raw_data(0x61, big_out, sizeof(big_out));
        if (slot->sock_fd < 0) { closed_on_full = true; break; }
    }
    CHECK(closed_on_full, "hung/full socket closed without blocking hub_btstack");
    CHECK(s_nhid == 1 && s_hid_cids[0] == 0x61 && memcmp(s_hid_pkts[0], idle, 13) == 0,
          "idle_report sent to open host when full socket dropped");

    /* Drain and reconnect after backoff -> CONNECTED replayed */
    while (recv(cfd, buf, sizeof(buf), MSG_DONTWAIT) > 0) {}
    close(cfd);
    /* Connect succeeded before, backoff was NOT reset yet (already doubled to 200ms) */
    uint32_t prev_backoff = slot->backoff_ms;
    s_now_ms += 500;
    bt_classic_dev_poll();
    int cfd2 = accept_nb(sfd);
    CHECK(cfd2 >= 0, "reconnected after backoff");
    CHECK(!slot->healthy && slot->backoff_ms == prev_backoff,
          "backoff is not reset solely by connect()");
    n = recv(cfd2, buf, sizeof(buf), 0);
    classic_hid_unpack_hdr(buf, &ver, &type, &cid, &flags, &len);
    CHECK(n == 20 && type == CLASSIC_HID_MSG_CONNECTED && cid == 0x61,
          "0x01 CONNECTED replayed for open host on reconnect");
    /* Promote to healthy after 5 s */
    s_now_ms += CLASSIC_HID_HEALTHY_MS;
    bt_classic_dev_poll();
    CHECK(slot->healthy && slot->backoff_ms == CLASSIC_HID_BACKOFF_MIN_MS,
          "backoff resets after connection stays healthy for 5 s");

    /* DISCONNECTED emitted on close */
    bt_classic_dev_on_closed(0x61);
    n = recv(cfd2, buf, sizeof(buf), 0);
    classic_hid_unpack_hdr(buf, &ver, &type, &cid, &flags, &len);
    CHECK(n == 8 && type == CLASSIC_HID_MSG_DISCONNECTED && cid == 0x61,
          "0x02 DISCONNECTED emitted on link close");

    /* drop_acl_on_disconnect calls gap_disconnect */
    reset_calls();
    host_close_by_hub(h);
    CHECK(count_calls("gap_disconnect 0042") == 1, "drop_acl_on_disconnect disconnects ACL handle");
    CHECK(bt_classic_dev_keep_bond("proc-dev"), "keep_bond=true reported");

    close(cfd2);
    close(sfd);
    free(def);
}

static void test_dormant_plugin(void) {
    printf("[-] Dormant plugin never connects or falls back to keyboard\n");
    reset_all();
    char path[256];
    assert(classic_hid_bin_path("missing-plug", path, sizeof(path)) == 0);
    unlink(path);
    host_mode_save_plugin(HOST_B, "missing-plug");
    CHECK(host_profile_load(HOST_B) == BT_PROFILE_PLUGIN, "dormant host keeps plugin profile");
    CHECK(host_auto_reconnect_disabled(HOST_B), "dormant plugin disables auto-reconnect");
    s_serve_sdp_calls = 0;
    reset_calls();
    try_connect_host_addr(HOST_B);
    CHECK(s_serve_sdp_calls == 0 && count_calls("hid_device_connect") == 0,
          "dormant plugin refuses outbound connect and never serves keyboard SDP");
}

int main(void) {
    test_data_only();
    test_process_ipc_and_hang_guard();
    test_dormant_plugin();
    printf("bt_classic_dev: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
