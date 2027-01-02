#ifndef HARMONY_BT_CLASSIC_DEV_H
#define HARMONY_BT_CLASSIC_DEV_H

/* Generic Classic Bluetooth HID device transport (classic-hid-device-v1).
 * Symmetric to bt_classic_input.h: plugin_mgr validates each enabled plugin's manifest and
 * publishes a fixed-size classic_hid_device_t binary in tmpfs (CLASSIC_HID_DEVICES_DIR/<id>.bin).
 *
 * - Data-only mode (has_process == 0): core sends key_reports on press and idle_report on release.
 * - Process-backed mode (has_process == 1): hub_btstack connects as a non-blocking AF_UNIX
 *   SOCK_SEQPACKET client to /tmp/plugins/<id>.hid.sock (the plugin listens). If send() returns
 *   EAGAIN/EWOULDBLOCK or errors, or the socket closes, hub_btstack closes the socket, sends
 *   idle_report to every open host bound to <id>, and reconnects with growing backoff, replaying
 *   0x01 CONNECTED for every open host of <id> upon reconnect. */

#include "bt_state.h"
#include "../classic_hid_defs.h"

#ifdef __cplusplus
extern "C" {
#endif

void bt_classic_dev_init(void);
void bt_classic_dev_shutdown(void);
/* Periodic poll (from cmd_poll_timeout): reloads changed .bin files, drops unloaded plugins
 * (sending idle_report to open hosts), and retries disconnected process-backed sockets. */
void bt_classic_dev_poll(void);

/* Returns the loaded definition for plugin_id (refreshing from tmpfs if needed), or NULL when
 * the plugin is not active (disabled / uninstalled / invalid). */
const classic_hid_device_t *bt_classic_dev_get(const char *plugin_id);
bool bt_classic_dev_active(const char *plugin_id);

/* Convenience accessors (return false / default when plugin is not active). */
bool bt_classic_dev_security_exempt(const char *plugin_id);
bool bt_classic_dev_keep_bond(const char *plugin_id);
bool bt_classic_dev_auto_reconnect_default(const char *plugin_id);
bool bt_classic_dev_drop_acl_on_disconnect(const char *plugin_id);
const char *bt_classic_dev_pin(const char *plugin_id);
uint32_t bt_classic_dev_default_hold_ms(const char *plugin_id);
const char *bt_classic_dev_code_space(const char *plugin_id);

/* Key map lookup (keyboard page 0x07 / consumer page 0x0C -> canonical key name, or NULL). */
const char *bt_classic_dev_map_keyboard(const char *plugin_id, uint8_t usage);
const char *bt_classic_dev_map_consumer(const char *plugin_id, uint16_t usage);

/* Link lifecycle notifications from bt_main.c */
void bt_classic_dev_on_opened(uint16_t cid, const bd_addr_t host_addr, const char *plugin_id);
void bt_classic_dev_on_closed(uint16_t cid);

/* Raw HID DATA hook (bt_main.c): forwards 0xA2 OUTPUT reports for process-backed plugin hosts.
 * Returns true if the packet was consumed. */
bool bt_classic_dev_raw_data(uint16_t cid, const uint8_t *packet, uint16_t size);

/* Sends a key action (CLASSIC_HID_ACTION_TAP / PRESS / RELEASE) to cid for plugin_id.
 * Returns true if the plugin exists and the key is known (case-insensitive). */
bool bt_classic_dev_send_key(uint16_t cid, const char *plugin_id, const char *key_name,
                             uint8_t action, bool hold_mode);

/* Sends the plugin's declared idle_report to cid (e.g. on key release or plugin stop). */
bool bt_classic_dev_send_idle(uint16_t cid, const char *plugin_id);

/* hidq_set_release_fn() callback: 1 if report matches the bound plugin's idle_report
 * (with optional idle_mask), 0 if not, -1 if cid is not bound to an active plugin. */
int bt_classic_dev_is_release(uint16_t cid, const uint8_t *report, uint16_t len);

/* True if the plugin is bound to a connected host on this adapter. */
bool bt_classic_dev_has_open_host(const char *plugin_id);

#ifdef __cplusplus
}
#endif

#endif /* HARMONY_BT_CLASSIC_DEV_H */
