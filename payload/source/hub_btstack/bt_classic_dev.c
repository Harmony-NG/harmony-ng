#include "bt_classic_dev.h"
#include "bt_hid.h"
#include "bt_hid_queue.h"
#include "bt_pairing.h"
#include "bt_ps3.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#define CLASSIC_HID_BACKOFF_MIN_MS  100u
#define CLASSIC_HID_BACKOFF_MAX_MS  3000u
#define CLASSIC_HID_HEALTHY_MS      5000u
#define CLASSIC_HID_MAX_RECV_BATCH  16

typedef struct {
    classic_hid_device_t def;
    dev_t dev;
    ino_t ino;
    off_t size;
    time_t mtime;
    int sock_fd;
    btstack_data_source_t sock_ds;
    bool ds_added;
    bool healthy;
    uint32_t connected_at_ms;
    uint32_t backoff_ms;
    uint32_t next_reconnect_ms;
} classic_hid_slot_t;

static classic_hid_slot_t *s_slots[CLASSIC_HID_MAX_PLUGINS];
static bool s_inited;

static uint32_t now_ms(void) {
    return btstack_run_loop_get_time_ms();
}

static bool time_reached(uint32_t now, uint32_t target) {
    return (int32_t)(now - target) >= 0;
}

static bool host_bound_to_plugin(const host_conn_t *h, const char *plugin_id) {
    return h && h->connected && h->hid_cid != 0 &&
           h->profile == BT_PROFILE_PLUGIN &&
           plugin_id && strcmp(h->profile_plugin, plugin_id) == 0;
}

static bool host_for_cid_plugin(uint16_t cid, const char *plugin_id) {
    if (!cid || !plugin_id || !plugin_id[0]) return false;
    for (int i = 0; i < MAX_HOST_CONNS; i++) {
        if (g_hosts[i].hid_cid == cid && host_bound_to_plugin(&g_hosts[i], plugin_id)) {
            return true;
        }
    }
    return false;
}

static void send_idle_to_all_hosts(const classic_hid_slot_t *slot) {
    if (!slot || slot->def.idle_len < 2) return;
    for (int i = 0; i < MAX_HOST_CONNS; i++) {
        if (host_bound_to_plugin(&g_hosts[i], slot->def.id)) {
            bt_hid_send_report(g_hosts[i].hid_cid, slot->def.idle_report, slot->def.idle_len);
        }
    }
}

static void close_slot_socket(classic_hid_slot_t *slot, bool emit_idle, bool bump_backoff, const char *why) {
    if (!slot) return;
    bool was_open = slot->sock_fd >= 0;
    if (slot->ds_added) {
        btstack_run_loop_remove_data_source(&slot->sock_ds);
        slot->ds_added = false;
    }
    if (slot->sock_fd >= 0) {
        close(slot->sock_fd);
        slot->sock_fd = -1;
    }
    if (was_open && why) {
        char msg[192];
        snprintf(msg, sizeof(msg), "Classic HID device '%s': IPC socket closed (%s)", slot->def.id, why);
        log_msg(msg);
    }
    if (bump_backoff) {
        if (slot->backoff_ms < CLASSIC_HID_BACKOFF_MIN_MS) slot->backoff_ms = CLASSIC_HID_BACKOFF_MIN_MS;
        slot->next_reconnect_ms = now_ms() + slot->backoff_ms;
        if (slot->backoff_ms < CLASSIC_HID_BACKOFF_MAX_MS) {
            slot->backoff_ms *= 2;
            if (slot->backoff_ms > CLASSIC_HID_BACKOFF_MAX_MS) slot->backoff_ms = CLASSIC_HID_BACKOFF_MAX_MS;
        }
    }
    if (was_open && emit_idle) {
        send_idle_to_all_hosts(slot);
    }
}

static classic_hid_slot_t *find_slot(const char *plugin_id) {
    if (!plugin_id || !plugin_id[0]) return NULL;
    for (int i = 0; i < CLASSIC_HID_MAX_PLUGINS; i++) {
        if (s_slots[i] && strcmp(s_slots[i]->def.id, plugin_id) == 0) return s_slots[i];
    }
    return NULL;
}

static classic_hid_slot_t *find_slot_by_ds(const btstack_data_source_t *ds) {
    if (!ds) return NULL;
    for (int i = 0; i < CLASSIC_HID_MAX_PLUGINS; i++) {
        if (s_slots[i] && &s_slots[i]->sock_ds == ds) return s_slots[i];
    }
    return NULL;
}

static bool validate_bin(const classic_hid_device_t *def, const char *expect_id) {
    if (def->magic != CLASSIC_HID_BIN_MAGIC || def->version != CLASSIC_HID_BIN_VERSION) return false;
    if (!memchr(def->id, 0, sizeof(def->id)) || !def->id[0]) return false;
    if (expect_id && strcmp(def->id, expect_id) != 0) return false;
    if (!memchr(def->name, 0, sizeof(def->name)) || !def->name[0]) return false;
    if (!memchr(def->pin, 0, sizeof(def->pin))) return false;
    if (!memchr(def->code_space, 0, sizeof(def->code_space))) return false;
    if (def->descriptor_len == 0 || def->descriptor_len > CLASSIC_HID_MAX_DESCRIPTOR) return false;
    if (def->max_report_bytes < 2 || def->max_report_bytes > CLASSIC_HID_MAX_REPORT) return false;
    if (def->idle_len < 2 || def->idle_len > def->max_report_bytes || def->idle_report[0] != 0xA1u) return false;
    if (def->idle_mask_len > def->idle_len) return false;
    if (def->key_count == 0 || def->key_count > CLASSIC_HID_MAX_KEYS) return false;
    if (def->kbd_map_count > CLASSIC_HID_MAX_KBD_MAP) return false;
    if (def->cons_map_count > CLASSIC_HID_MAX_CONS_MAP) return false;
    for (int i = 0; i < def->key_count; i++) {
        if (!memchr(def->keys[i].name, 0, sizeof(def->keys[i].name))) return false;
        if (def->keys[i].report_len > def->max_report_bytes) return false;
    }
    return true;
}

static void free_slot(int idx, bool emit_idle) {
    classic_hid_slot_t *slot = s_slots[idx];
    if (!slot) return;
    s_slots[idx] = NULL;
    if (slot->sock_fd >= 0) {
        close_slot_socket(slot, emit_idle, false, "plugin unloaded");
    } else if (emit_idle) {
        send_idle_to_all_hosts(slot);
    }
    free(slot);
}

static classic_hid_slot_t *load_slot_file(const char *plugin_id) {
    if (!plugin_id || !plugin_id[0] || strlen(plugin_id) >= CLASSIC_HID_PLUGIN_ID_MAX) return NULL;
    char path[256];
    if (classic_hid_bin_path(plugin_id, path, sizeof(path)) != 0) return NULL;

    struct stat st;
    int existing_idx = -1;
    for (int i = 0; i < CLASSIC_HID_MAX_PLUGINS; i++) {
        if (s_slots[i] && strcmp(s_slots[i]->def.id, plugin_id) == 0) {
            existing_idx = i;
            break;
        }
    }

    if (stat(path, &st) != 0 || !S_ISREG(st.st_mode) ||
        st.st_size != (off_t)sizeof(classic_hid_device_t)) {
        if (existing_idx >= 0) free_slot(existing_idx, true);
        return NULL;
    }

    if (existing_idx >= 0) {
        classic_hid_slot_t *cur = s_slots[existing_idx];
        if (cur->dev == st.st_dev && cur->ino == st.st_ino &&
            cur->size == st.st_size && cur->mtime == st.st_mtime) {
            return cur;
        }
    }

    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) {
        if (existing_idx >= 0) free_slot(existing_idx, true);
        return NULL;
    }
    classic_hid_device_t *tmp = (classic_hid_device_t *)malloc(sizeof(*tmp));
    if (!tmp) {
        close(fd);
        return NULL;
    }
    size_t got = 0;
    while (got < sizeof(*tmp)) {
        ssize_t n = read(fd, ((uint8_t *)tmp) + got, sizeof(*tmp) - got);
        if (n <= 0) break;
        got += (size_t)n;
    }
    close(fd);

    if (got != sizeof(*tmp) || !validate_bin(tmp, plugin_id)) {
        free(tmp);
        if (existing_idx >= 0) free_slot(existing_idx, true);
        return NULL;
    }

    if (existing_idx >= 0) {
        classic_hid_slot_t *cur = s_slots[existing_idx];
        bool drop_sock = cur->def.has_process != tmp->has_process;
        if (drop_sock) close_slot_socket(cur, true, false, "manifest updated");
        memcpy(&cur->def, tmp, sizeof(cur->def));
        free(tmp);
        cur->dev = st.st_dev;
        cur->ino = st.st_ino;
        cur->size = st.st_size;
        cur->mtime = st.st_mtime;
        return cur;
    }

    int free_idx = -1;
    for (int i = 0; i < CLASSIC_HID_MAX_PLUGINS; i++) {
        if (!s_slots[i]) {
            free_idx = i;
            break;
        }
    }
    if (free_idx < 0) {
        char emsg[160];
        snprintf(emsg, sizeof(emsg), "Classic HID device '%s': all %d slots are in use",
                 plugin_id, CLASSIC_HID_MAX_PLUGINS);
        log_msg(emsg);
        free(tmp);
        return NULL;
    }

    classic_hid_slot_t *slot = (classic_hid_slot_t *)calloc(1, sizeof(*slot));
    if (!slot) {
        free(tmp);
        return NULL;
    }
    memcpy(&slot->def, tmp, sizeof(slot->def));
    free(tmp);
    slot->dev = st.st_dev;
    slot->ino = st.st_ino;
    slot->size = st.st_size;
    slot->mtime = st.st_mtime;
    slot->sock_fd = -1;
    slot->backoff_ms = CLASSIC_HID_BACKOFF_MIN_MS;
    slot->next_reconnect_ms = 0;
    s_slots[free_idx] = slot;
    return slot;
}

/* Non-blocking send: if the socket buffer is full (EAGAIN/EWOULDBLOCK) or errors, close the
 * socket immediately, send idle_report to open hosts, and schedule growing reconnect backoff.
 * A hung plugin must never block hub_btstack. */
static bool send_msg(classic_hid_slot_t *slot, uint8_t type, uint16_t cid, uint16_t flags,
                     const uint8_t *payload, uint16_t len) {
    if (!slot || slot->sock_fd < 0) return false;
    uint8_t buf[CLASSIC_HID_IPC_HDR_LEN + CLASSIC_HID_MAX_REPORT];
    if (len > CLASSIC_HID_MAX_REPORT) return false;
    classic_hid_pack_hdr(buf, CLASSIC_HID_IPC_VERSION, type, cid, flags, len);
    if (len > 0 && payload) memcpy(buf + CLASSIC_HID_IPC_HDR_LEN, payload, len);
    size_t total = CLASSIC_HID_IPC_HDR_LEN + len;
    int sflags = MSG_DONTWAIT;
#ifdef MSG_NOSIGNAL
    sflags |= MSG_NOSIGNAL;
#endif
    ssize_t n = send(slot->sock_fd, buf, total, sflags);
    if (n == (ssize_t)total) return true;
    const char *why = (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
                          ? "socket full (non-blocking hang guard)"
                          : (n < 0 ? strerror(errno) : "short send");
    close_slot_socket(slot, true, true, why);
    return false;
}

static bool send_connected_event(classic_hid_slot_t *slot, uint16_t cid, const bd_addr_t host_addr) {
    bd_addr_t local_addr;
    memset(local_addr, 0, sizeof(local_addr));
    gap_local_bd_addr(local_addr);
    uint8_t payload[12];
    memcpy(payload, host_addr, 6);
    memcpy(payload + 6, local_addr, 6);
    return send_msg(slot, CLASSIC_HID_MSG_CONNECTED, cid, 0, payload, sizeof(payload));
}

static void sock_on_read(btstack_data_source_t *ds, btstack_data_source_callback_type_t cb_type) {
    if (cb_type != DATA_SOURCE_CALLBACK_READ || !ds) return;
    classic_hid_slot_t *slot = find_slot_by_ds(ds);
    if (!slot) return;

    uint8_t buf[CLASSIC_HID_IPC_HDR_LEN + CLASSIC_HID_MAX_REPORT + 16];
    for (int iter = 0; iter < CLASSIC_HID_MAX_RECV_BATCH && slot->sock_fd >= 0; iter++) {
        ssize_t n = recv(slot->sock_fd, buf, sizeof(buf), MSG_DONTWAIT);
        if (n == 0) {
            close_slot_socket(slot, true, true, "peer closed");
            return;
        }
        if (n < 0) {
            if (errno == EINTR) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) return;
            close_slot_socket(slot, true, true, strerror(errno));
            return;
        }
        if ((size_t)n < CLASSIC_HID_IPC_HDR_LEN) continue;
        uint8_t ver = 0, type = 0;
        uint16_t cid = 0, flags = 0, len = 0;
        classic_hid_unpack_hdr(buf, &ver, &type, &cid, &flags, &len);
        (void)flags;
        if (ver != CLASSIC_HID_IPC_VERSION) continue;
        if ((size_t)n != (size_t)CLASSIC_HID_IPC_HDR_LEN + (size_t)len) continue;
        if (type != CLASSIC_HID_MSG_INPUT_REPORT) continue;
        if (len < 2 || len > slot->def.max_report_bytes) continue;
        const uint8_t *payload = buf + CLASSIC_HID_IPC_HDR_LEN;
        if (payload[0] != 0xA1u) continue;
        /* Plugin is responsive: reset reconnect backoff */
        if (!slot->healthy) {
            slot->healthy = true;
            slot->backoff_ms = CLASSIC_HID_BACKOFF_MIN_MS;
        }
        /* Isolation: drop any INPUT_REPORT whose cid is not bound to this plugin on this adapter */
        if (!host_for_cid_plugin(cid, slot->def.id)) {
            hub_bt_log_debug("Classic HID device: dropped INPUT_REPORT for unowned cid");
            continue;
        }
        bt_hid_send_report(cid, payload, len);
    }
}

static bool ensure_socket_connected(classic_hid_slot_t *slot, bool force) {
    if (!slot || !slot->def.has_process) return false;
    if (slot->sock_fd >= 0) return true;
    uint32_t now = now_ms();
    if (!force && slot->next_reconnect_ms != 0 && !time_reached(now, slot->next_reconnect_ms)) {
        return false;
    }

    char path[160];
    if (classic_hid_socket_path(slot->def.id, path, sizeof(path)) != 0) return false;

    int fd = socket(AF_UNIX, SOCK_SEQPACKET, 0);
    if (fd < 0) return false;
    fcntl(fd, F_SETFD, FD_CLOEXEC);
    int fl = fcntl(fd, F_GETFL, 0);
    if (fl >= 0) fcntl(fd, F_SETFL, fl | O_NONBLOCK);

    struct sockaddr_un sun;
    memset(&sun, 0, sizeof(sun));
    sun.sun_family = AF_UNIX;
    if (strlen(path) >= sizeof(sun.sun_path)) {
        close(fd);
        return false;
    }
    snprintf(sun.sun_path, sizeof(sun.sun_path), "%s", path);

    if (connect(fd, (struct sockaddr *)&sun, sizeof(sun)) != 0) {
        close(fd);
        if (slot->backoff_ms < CLASSIC_HID_BACKOFF_MIN_MS) slot->backoff_ms = CLASSIC_HID_BACKOFF_MIN_MS;
        slot->next_reconnect_ms = now + slot->backoff_ms;
        if (slot->backoff_ms < CLASSIC_HID_BACKOFF_MAX_MS) {
            slot->backoff_ms *= 2;
            if (slot->backoff_ms > CLASSIC_HID_BACKOFF_MAX_MS) slot->backoff_ms = CLASSIC_HID_BACKOFF_MAX_MS;
        }
        return false;
    }

    slot->sock_fd = fd;
    slot->healthy = false;
    slot->connected_at_ms = now;
    slot->next_reconnect_ms = 0;
    btstack_run_loop_set_data_source_fd(&slot->sock_ds, fd);
    btstack_run_loop_set_data_source_handler(&slot->sock_ds, sock_on_read);
    btstack_run_loop_add_data_source(&slot->sock_ds);
    btstack_run_loop_enable_data_source_callbacks(&slot->sock_ds, DATA_SOURCE_CALLBACK_READ);
    slot->ds_added = true;

    char msg[192];
    snprintf(msg, sizeof(msg), "Classic HID device '%s': connected IPC socket %s", slot->def.id, path);
    log_msg(msg);

    /* Replay 0x01 CONNECTED for every currently open host bound to this plugin on this adapter */
    for (int i = 0; i < MAX_HOST_CONNS; i++) {
        if (host_bound_to_plugin(&g_hosts[i], slot->def.id)) {
            if (!send_connected_event(slot, g_hosts[i].hid_cid, g_hosts[i].addr)) {
                return false;
            }
        }
    }
    return true;
}

void bt_classic_dev_init(void) {
    if (s_inited) return;
    memset(s_slots, 0, sizeof(s_slots));
    hidq_set_release_fn(bt_classic_dev_is_release);
    s_inited = true;
    bt_classic_dev_poll();
}

void bt_classic_dev_shutdown(void) {
    for (int i = 0; i < CLASSIC_HID_MAX_PLUGINS; i++) {
        if (s_slots[i]) free_slot(i, false);
    }
    hidq_set_release_fn(NULL);
    s_inited = false;
}

void bt_classic_dev_poll(void) {
    /* Refresh/unload currently loaded slots */
    for (int i = 0; i < CLASSIC_HID_MAX_PLUGINS; i++) {
        if (!s_slots[i]) continue;
        char id[CLASSIC_HID_PLUGIN_ID_MAX];
        snprintf(id, sizeof(id), "%s", s_slots[i]->def.id);
        load_slot_file(id);
    }

    /* Scan directory for newly published plugin binaries */
    DIR *d = opendir(CLASSIC_HID_DEVICES_DIR);
    if (d) {
        struct dirent *de;
        while ((de = readdir(d)) != NULL) {
            size_t len = strlen(de->d_name);
            if (len <= 4 || strcmp(de->d_name + len - 4, ".bin") != 0) continue;
            if (len - 4 >= CLASSIC_HID_PLUGIN_ID_MAX) continue;
            char id[CLASSIC_HID_PLUGIN_ID_MAX];
            memcpy(id, de->d_name, len - 4);
            id[len - 4] = '\0';
            load_slot_file(id);
        }
        closedir(d);
    }

    /* Promote healthy sockets (resets backoff) and retry disconnected process-backed sockets */
    uint32_t now = now_ms();
    for (int i = 0; i < CLASSIC_HID_MAX_PLUGINS; i++) {
        classic_hid_slot_t *slot = s_slots[i];
        if (!slot || !slot->def.has_process) continue;
        if (slot->sock_fd >= 0) {
            if (!slot->healthy && time_reached(now, slot->connected_at_ms + CLASSIC_HID_HEALTHY_MS)) {
                slot->healthy = true;
                slot->backoff_ms = CLASSIC_HID_BACKOFF_MIN_MS;
            }
            continue;
        }
        if (bt_classic_dev_has_open_host(slot->def.id)) {
            ensure_socket_connected(slot, false);
        }
    }
}

const classic_hid_device_t *bt_classic_dev_get(const char *plugin_id) {
    classic_hid_slot_t *slot = load_slot_file(plugin_id);
    return slot ? &slot->def : NULL;
}

bool bt_classic_dev_active(const char *plugin_id) {
    return bt_classic_dev_get(plugin_id) != NULL;
}

bool bt_classic_dev_security_exempt(const char *plugin_id) {
    const classic_hid_device_t *def = bt_classic_dev_get(plugin_id);
    return def && def->security_exempt != 0;
}

bool bt_classic_dev_keep_bond(const char *plugin_id) {
    const classic_hid_device_t *def = bt_classic_dev_get(plugin_id);
    return def && !def->security_exempt && def->keep_bond != 0;
}

bool bt_classic_dev_auto_reconnect_default(const char *plugin_id) {
    const classic_hid_device_t *def = bt_classic_dev_get(plugin_id);
    if (!def) return false; /* dormant plugin: never auto-reconnect */
    return def->auto_reconnect != 0;
}

bool bt_classic_dev_drop_acl_on_disconnect(const char *plugin_id) {
    const classic_hid_device_t *def = bt_classic_dev_get(plugin_id);
    return def && def->drop_acl_on_disconnect != 0;
}

const char *bt_classic_dev_pin(const char *plugin_id) {
    const classic_hid_device_t *def = bt_classic_dev_get(plugin_id);
    return (def && def->pin[0]) ? def->pin : NULL;
}

uint32_t bt_classic_dev_default_hold_ms(const char *plugin_id) {
    const classic_hid_device_t *def = bt_classic_dev_get(plugin_id);
    return (def && def->default_hold_ms >= 10) ? (uint32_t)def->default_hold_ms : 40u;
}

const char *bt_classic_dev_map_keyboard(const char *plugin_id, uint8_t usage) {
    const classic_hid_device_t *def = bt_classic_dev_get(plugin_id);
    if (!def) return NULL;
    for (int i = 0; i < def->kbd_map_count; i++) {
        if (def->kbd_map[i].usage == usage) return def->kbd_map[i].key;
    }
    return NULL;
}

const char *bt_classic_dev_map_consumer(const char *plugin_id, uint16_t usage) {
    const classic_hid_device_t *def = bt_classic_dev_get(plugin_id);
    if (!def) return NULL;
    for (int i = 0; i < def->cons_map_count; i++) {
        if (def->cons_map[i].usage == usage) return def->cons_map[i].key;
    }
    return NULL;
}

bool bt_classic_dev_has_open_host(const char *plugin_id) {
    if (!plugin_id || !plugin_id[0]) return false;
    for (int i = 0; i < MAX_HOST_CONNS; i++) {
        if (host_bound_to_plugin(&g_hosts[i], plugin_id)) return true;
    }
    return false;
}

void bt_classic_dev_on_opened(uint16_t cid, const bd_addr_t host_addr, const char *plugin_id) {
    if (!cid || !plugin_id || !plugin_id[0]) return;
    classic_hid_slot_t *slot = load_slot_file(plugin_id);
    if (!slot || !slot->def.has_process) return;
    /* If already connected, send CONNECTED for this new host; otherwise connect (which replays
     * CONNECTED for every open host including this one). */
    if (slot->sock_fd >= 0) {
        send_connected_event(slot, cid, host_addr);
    } else {
        ensure_socket_connected(slot, true);
    }
}

void bt_classic_dev_on_closed(uint16_t cid) {
    if (!cid) return;
    for (int i = 0; i < CLASSIC_HID_MAX_PLUGINS; i++) {
        classic_hid_slot_t *slot = s_slots[i];
        if (!slot || !slot->def.has_process || slot->sock_fd < 0) continue;
        if (host_for_cid_plugin(cid, slot->def.id)) {
            send_msg(slot, CLASSIC_HID_MSG_DISCONNECTED, cid, 0, NULL, 0);
        }
    }
}

bool bt_classic_dev_raw_data(uint16_t cid, const uint8_t *packet, uint16_t size) {
    if (!cid || !packet || size < 2) return false;
    if (packet[0] != 0xA2u) return false; /* only OUTPUT reports in v1; 0x04 feature reserved */
    const char *plugin_id = NULL;
    for (int i = 0; i < MAX_HOST_CONNS; i++) {
        if (g_hosts[i].connected && g_hosts[i].hid_cid == cid &&
            g_hosts[i].profile == BT_PROFILE_PLUGIN && g_hosts[i].profile_plugin[0]) {
            plugin_id = g_hosts[i].profile_plugin;
            break;
        }
    }
    if (!plugin_id) return false;
    classic_hid_slot_t *slot = load_slot_file(plugin_id);
    if (!slot || !slot->def.has_process) return true; /* consume: not a keyboard descriptor */
    if (size > slot->def.max_report_bytes) return true;
    if (slot->sock_fd >= 0 || ensure_socket_connected(slot, false)) {
        send_msg(slot, CLASSIC_HID_MSG_OUTPUT_REPORT, cid, 0, packet, size);
    }
    return true;
}

bool bt_classic_dev_send_idle(uint16_t cid, const char *plugin_id) {
    if (!cid || !plugin_id || !plugin_id[0]) return false;
    classic_hid_slot_t *slot = load_slot_file(plugin_id);
    if (!slot || slot->def.idle_len < 2) return false;
    bt_hid_send_report(cid, slot->def.idle_report, slot->def.idle_len);
    return true;
}

bool bt_classic_dev_send_key(uint16_t cid, const char *plugin_id, const char *key_name,
                             uint8_t action, bool hold_mode) {
    if (!cid || !plugin_id || !plugin_id[0] || !key_name || !key_name[0]) return false;
    classic_hid_slot_t *slot = load_slot_file(plugin_id);
    if (!slot) return false;
    int idx = classic_hid_find_key_idx(&slot->def, key_name);
    if (idx < 0) return false;

    if (!slot->def.has_process) {
        /* Data-only mode: send key report on press/tap, idle_report on release */
        if (action == CLASSIC_HID_ACTION_RELEASE) {
            bt_hid_send_report(cid, slot->def.idle_report, slot->def.idle_len);
        } else {
            const classic_hid_key_t *k = &slot->def.keys[idx];
            if (k->report_len < 2) return false;
            bt_hid_send_report(cid, k->report, k->report_len);
        }
        return true;
    }

    /* Process-backed mode: send 0x05 COMMAND with manifest's canonical key name */
    if (slot->sock_fd < 0 && !ensure_socket_connected(slot, false)) {
        return false;
    }
    const char *canon = slot->def.keys[idx].name;
    size_t klen = strlen(canon);
    if (klen == 0 || 1 + klen > CLASSIC_HID_MAX_REPORT) return false;
    uint8_t payload[CLASSIC_HID_MAX_REPORT];
    payload[0] = action;
    memcpy(payload + 1, canon, klen);
    uint16_t flags = hold_mode ? CLASSIC_HID_FLAG_HOLD : 0u;
    return send_msg(slot, CLASSIC_HID_MSG_COMMAND, cid, flags, payload, (uint16_t)(1 + klen));
}

int bt_classic_dev_is_release(uint16_t cid, const uint8_t *report, uint16_t len) {
    if (!cid || !report || len < 2) return -1;
    const char *plugin_id = NULL;
    for (int i = 0; i < MAX_HOST_CONNS; i++) {
        if (g_hosts[i].hid_cid == cid && g_hosts[i].profile == BT_PROFILE_PLUGIN &&
            g_hosts[i].profile_plugin[0]) {
            plugin_id = g_hosts[i].profile_plugin;
            break;
        }
    }
    if (!plugin_id) return -1;
    classic_hid_slot_t *slot = find_slot(plugin_id);
    if (!slot) return -1;
    return classic_hid_idle_matches(report, len, slot->def.idle_report, slot->def.idle_len,
                                    slot->def.idle_mask, slot->def.idle_mask_len);
}
