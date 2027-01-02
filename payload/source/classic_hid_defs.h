#ifndef HNG_CLASSIC_HID_DEFS_H
#define HNG_CLASSIC_HID_DEFS_H

/*
 * classic_hid_defs.h — generic Classic Bluetooth HID device transport (classic-hid-device-v1)
 * shared by hub_daemon (plugin_mgr manifest validation + tmpfs publishing) and hub_btstack
 * (bt_classic_dev.c). No BTstack dependency; all wire headers use explicit little-endian
 * encoding so MIPS32 big-endian Hubs and x86/ARM tests share the exact same bytes.
 */

#include <ctype.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "bt_identity_fields.h"
#include "cJSON.h"

#ifndef HARMONY_PLUGINS_RUN_DIR
#define HARMONY_PLUGINS_RUN_DIR "/tmp/plugins"
#endif

#define CLASSIC_HID_DEVICE_TRANSPORT "classic-hid-device-v1"
#define CLASSIC_HID_DEVICES_DIR      HARMONY_PLUGINS_RUN_DIR "/classic-hid-devices"

#define CLASSIC_HID_BIN_MAGIC        0x44494843u /* "CHID" */
#define CLASSIC_HID_BIN_VERSION      1u

#define CLASSIC_HID_MAX_PLUGINS      4
#define CLASSIC_HID_MAX_DESCRIPTOR   1024
#define CLASSIC_HID_MAX_REPORT       64   /* matches HIDQ_REPORT_MAX */
#define CLASSIC_HID_MAX_KEYS         64
#define CLASSIC_HID_MAX_KEY_NAME     24
#define CLASSIC_HID_MAX_KBD_MAP      64
#define CLASSIC_HID_MAX_CONS_MAP     64
#define CLASSIC_HID_PLUGIN_ID_MAX    64
#define CLASSIC_HID_MAX_PAIR_HINT    256

/* SDP boolean flags packed into classic_hid_device_t.sdp_flags */
#define CLASSIC_HID_SDP_VIRTUAL_CABLE        0x01u
#define CLASSIC_HID_SDP_REMOTE_WAKE          0x02u
#define CLASSIC_HID_SDP_RECONNECT_INITIATE   0x04u
#define CLASSIC_HID_SDP_NORMALLY_CONNECTABLE 0x08u
#define CLASSIC_HID_SDP_BOOT_DEVICE          0x10u

/* Direct AF_UNIX SOCK_SEQPACKET IPC between hub_btstack (client) and plugin (server) */
#define CLASSIC_HID_IPC_VERSION      1u
#define CLASSIC_HID_IPC_HDR_LEN      8u

/* v1 opcodes (0x04 FEATURE_REPORT and 0x11 REPEAT_CONFIG stay reserved) */
#define CLASSIC_HID_MSG_CONNECTED      0x01u /* core -> plugin: host_bdaddr[6] || local_bdaddr[6] */
#define CLASSIC_HID_MSG_DISCONNECTED   0x02u /* core -> plugin: empty */
#define CLASSIC_HID_MSG_OUTPUT_REPORT  0x03u /* core -> plugin: raw HID 0xA2 packet */
/* 0x04 reserved */
#define CLASSIC_HID_MSG_COMMAND        0x05u /* core -> plugin: action[1] || key_name (UTF-8) */
#define CLASSIC_HID_MSG_INPUT_REPORT   0x10u /* plugin -> core: raw HID 0xA1 packet */
/* 0x11 reserved */

#define CLASSIC_HID_FLAG_HOLD          0x0001u

#define CLASSIC_HID_ACTION_TAP         0u
#define CLASSIC_HID_ACTION_PRESS       1u
#define CLASSIC_HID_ACTION_RELEASE     2u

typedef struct {
    char name[CLASSIC_HID_MAX_KEY_NAME + 1];
    uint8_t report_len; /* 0 in process-backed mode; 2..max_report_bytes in data-only mode */
    uint8_t report[CLASSIC_HID_MAX_REPORT];
} classic_hid_key_t;

typedef struct {
    uint8_t usage;
    char key[CLASSIC_HID_MAX_KEY_NAME + 1];
} classic_hid_kbd_map_t;

typedef struct {
    uint16_t usage;
    char key[CLASSIC_HID_MAX_KEY_NAME + 1];
} classic_hid_cons_map_t;

typedef struct {
    uint32_t magic;
    uint32_t version;
    char id[CLASSIC_HID_PLUGIN_ID_MAX];
    uint8_t has_process;
    uint8_t vendor_id_source; /* 1 = bluetooth, 2 = usb */
    uint8_t country_code;
    uint8_t sdp_flags;
    uint8_t security_exempt;
    uint8_t keep_bond;
    uint8_t limited_inquiry;
    uint8_t auto_reconnect;
    uint8_t drop_acl_on_disconnect;
    uint8_t max_report_bytes;
    uint8_t idle_len;
    uint8_t idle_mask_len; /* 0 = exact full-report match */
    uint16_t vendor_id;
    uint16_t product_id;
    uint16_t dev_version;
    uint16_t subclass;
    uint16_t ssr_host_max_latency;
    uint16_t ssr_host_min_timeout;
    uint16_t supervision_timeout;
    uint16_t default_hold_ms;
    uint16_t descriptor_len;
    uint32_t cod;
    char name[HUB_BT_IDENTITY_NAME_MAX];
    char pin[17];
    char code_space[24];
    uint8_t idle_report[CLASSIC_HID_MAX_REPORT];
    uint8_t idle_mask[CLASSIC_HID_MAX_REPORT];
    uint8_t descriptor[CLASSIC_HID_MAX_DESCRIPTOR];
    uint8_t key_count;
    classic_hid_key_t keys[CLASSIC_HID_MAX_KEYS];
    uint8_t kbd_map_count;
    classic_hid_kbd_map_t kbd_map[CLASSIC_HID_MAX_KBD_MAP];
    uint8_t cons_map_count;
    classic_hid_cons_map_t cons_map[CLASSIC_HID_MAX_CONS_MAP];
} classic_hid_device_t;

static inline void classic_hid_pack_hdr(uint8_t out[CLASSIC_HID_IPC_HDR_LEN],
                                        uint8_t version, uint8_t type,
                                        uint16_t cid, uint16_t flags, uint16_t len) {
    out[0] = version;
    out[1] = type;
    out[2] = (uint8_t)(cid & 0xFFu);
    out[3] = (uint8_t)((cid >> 8) & 0xFFu);
    out[4] = (uint8_t)(flags & 0xFFu);
    out[5] = (uint8_t)((flags >> 8) & 0xFFu);
    out[6] = (uint8_t)(len & 0xFFu);
    out[7] = (uint8_t)((len >> 8) & 0xFFu);
}

static inline void classic_hid_unpack_hdr(const uint8_t in[CLASSIC_HID_IPC_HDR_LEN],
                                          uint8_t *version, uint8_t *type,
                                          uint16_t *cid, uint16_t *flags, uint16_t *len) {
    if (version) *version = in[0];
    if (type) *type = in[1];
    if (cid) *cid = (uint16_t)in[2] | (uint16_t)((uint16_t)in[3] << 8);
    if (flags) *flags = (uint16_t)in[4] | (uint16_t)((uint16_t)in[5] << 8);
    if (len) *len = (uint16_t)in[6] | (uint16_t)((uint16_t)in[7] << 8);
}

/* Socket and tmpfs descriptor paths for a plugin id */
static inline int classic_hid_socket_path(const char *plugin_id, char *out, size_t outsz) {
    if (!plugin_id || !plugin_id[0] || !out || outsz == 0) return -1;
    int n = snprintf(out, outsz, "%s/%s.hid.sock", HARMONY_PLUGINS_RUN_DIR, plugin_id);
    return (n > 0 && (size_t)n < outsz) ? 0 : -1;
}

static inline int classic_hid_bin_path(const char *plugin_id, char *out, size_t outsz) {
    if (!plugin_id || !plugin_id[0] || !out || outsz == 0) return -1;
    int n = snprintf(out, outsz, "%s/%s.bin", CLASSIC_HID_DEVICES_DIR, plugin_id);
    return (n > 0 && (size_t)n < outsz) ? 0 : -1;
}

/* 1 when report matches a plugin's idle_report (with optional idle_mask); bytes past idle_mask
 * are ignored so rolling timers or trailing IMU bytes still match as releases. */
static inline int classic_hid_idle_matches(const uint8_t *pkt, uint16_t pkt_len,
                                           const uint8_t *idle, uint16_t idle_len,
                                           const uint8_t *mask, uint16_t mask_len) {
    if (!pkt || !idle || idle_len < 2) return 0;
    if (mask && mask_len > 0) {
        if (mask_len > idle_len || pkt_len < mask_len || pkt_len < 2) return 0;
        if (pkt[0] != idle[0] || pkt[1] != idle[1]) return 0;
        for (uint16_t i = 0; i < mask_len; i++) {
            if ((pkt[i] & mask[i]) != (idle[i] & mask[i])) return 0;
        }
        return 1;
    }
    if (pkt_len != idle_len) return 0;
    return memcmp(pkt, idle, idle_len) == 0;
}

static inline int classic_hid_str_is(const cJSON *o, const char *field, const char *want) {
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, field);
    return cJSON_IsString(v) && v->valuestring && strcmp(v->valuestring, want) == 0;
}

static inline int classic_hid_is_device_manifest(const cJSON *m) {
    return classic_hid_str_is(cJSON_GetObjectItemCaseSensitive(m, "output_definition"),
                              "transport", CLASSIC_HID_DEVICE_TRANSPORT);
}

static inline int classic_hid_lower_hex_nibble(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

/* Parses an exact lowercase hex string into out[0..max_bytes). Returns byte count, or -1. */
static inline int classic_hid_parse_lower_hex(const char *s, uint8_t *out, size_t max_bytes) {
    if (!s || !s[0]) return -1;
    size_t slen = strlen(s);
    if ((slen & 1u) != 0) return -1;
    size_t nbytes = slen / 2u;
    if (nbytes == 0 || nbytes > max_bytes) return -1;
    for (size_t i = 0; i < nbytes; i++) {
        int hi = classic_hid_lower_hex_nibble(s[i * 2]);
        int lo = classic_hid_lower_hex_nibble(s[i * 2 + 1]);
        if (hi < 0 || lo < 0) return -1;
        out[i] = (uint8_t)((hi << 4) | lo);
    }
    return (int)nbytes;
}

static inline int classic_hid_parse_uint(const cJSON *j, uint32_t max_val, uint32_t *out) {
    if (!j) return 0; /* absent */
    if (cJSON_IsNumber(j)) {
        double d = j->valuedouble;
        if (!(d >= 0 && d <= (double)max_val) || d != (double)(uint32_t)d) return -1;
        if (out) *out = (uint32_t)d;
        return 1;
    }
    if (cJSON_IsString(j) && j->valuestring && j->valuestring[0]) {
        const char *s = j->valuestring;
        int hex = (s[0] == '0' && (s[1] == 'x' || s[1] == 'X'));
        const char *p = hex ? s + 2 : s;
        if (!*p) return -1;
        uint64_t v = 0;
        for (; *p; p++) {
            int d = -1;
            if (*p >= '0' && *p <= '9') d = *p - '0';
            else if (hex && *p >= 'a' && *p <= 'f') d = *p - 'a' + 10;
            else if (hex && *p >= 'A' && *p <= 'F') d = *p - 'A' + 10;
            else return -1;
            v = v * (hex ? 16u : 10u) + (uint64_t)d;
            if (v > (uint64_t)max_val) return -1;
        }
        if (out) *out = (uint32_t)v;
        return 1;
    }
    return -1;
}

static inline int classic_hid_parse_bool(const cJSON *o, const char *field, uint8_t def_val,
                                         uint8_t *out) {
    const cJSON *j = cJSON_GetObjectItemCaseSensitive(o, field);
    if (!j) {
        *out = def_val;
        return 1;
    }
    if (!cJSON_IsBool(j)) return 0;
    *out = cJSON_IsTrue(j) ? 1u : 0u;
    return 1;
}

static inline int classic_hid_key_name_ok(const char *name) {
    size_t len = name ? strlen(name) : 0;
    if (len == 0 || len > CLASSIC_HID_MAX_KEY_NAME) return 0;
    return strspn(name, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") == len;
}

static inline int classic_hid_find_key_idx(const classic_hid_device_t *def, const char *name) {
    if (!def || !name || !name[0]) return -1;
    for (int i = 0; i < def->key_count; i++) {
        if (strcasecmp(def->keys[i].name, name) == 0) return i;
    }
    return -1;
}

/* Validates a classic-hid-device-v1 manifest and populates *out. Returns 1 on success,
 * 0 on failure with a descriptive message in *why. */
static inline int classic_hid_device_parse(const cJSON *m, classic_hid_device_t *out,
                                           const char **why) {
    static const char *fallback_why = "Invalid classic-hid-device-v1 output_definition";
    if (!why) why = &fallback_why;
    if (!m || !out) {
        *why = "Missing manifest";
        return 0;
    }
    memset(out, 0, sizeof(*out));
    out->magic = CLASSIC_HID_BIN_MAGIC;
    out->version = CLASSIC_HID_BIN_VERSION;

    const cJSON *o = cJSON_GetObjectItemCaseSensitive(m, "output_definition");
    if (!cJSON_IsObject(o) || !classic_hid_str_is(o, "transport", CLASSIC_HID_DEVICE_TRANSPORT)) {
        *why = "output_definition.transport must be \"" CLASSIC_HID_DEVICE_TRANSPORT "\"";
        return 0;
    }

    const cJSON *j_id = cJSON_GetObjectItemCaseSensitive(m, "id");
    if (!cJSON_IsString(j_id) || !j_id->valuestring || !j_id->valuestring[0] ||
        strlen(j_id->valuestring) >= CLASSIC_HID_PLUGIN_ID_MAX) {
        *why = "Manifest id is missing or too long";
        return 0;
    }
    snprintf(out->id, sizeof(out->id), "%s", j_id->valuestring);

    if (cJSON_GetObjectItemCaseSensitive(m, "remote_definition") ||
        classic_hid_str_is(m, "kind", "remote")) {
        *why = "classic-hid-device-v1 plugins cannot declare remote_definition or kind \"remote\"";
        return 0;
    }

    if (cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(m, "on_demand"))) {
        *why = "classic-hid-device-v1 plugins cannot set on_demand: true";
        return 0;
    }
    out->has_process = cJSON_GetObjectItemCaseSensitive(m, "entrypoint") != NULL ? 1u : 0u;
    if (!out->has_process) {
        if (cJSON_GetObjectItemCaseSensitive(m, "files") ||
            cJSON_GetObjectItemCaseSensitive(m, "dev_files") ||
            cJSON_GetObjectItemCaseSensitive(m, "needs") ||
            cJSON_GetObjectItemCaseSensitive(m, "requires_libs") ||
            cJSON_GetObjectItemCaseSensitive(m, "events") ||
            cJSON_GetObjectItemCaseSensitive(m, "on_demand") ||
            cJSON_GetObjectItemCaseSensitive(m, "apps")) {
            *why = "Data-only classic-hid-device-v1 plugins cannot declare entrypoint, files, needs, requires_libs, events, on_demand, or apps";
            return 0;
        }
    }

    /* Optional pairing_hint */
    const cJSON *j_hint = cJSON_GetObjectItemCaseSensitive(o, "pairing_hint");
    if (j_hint && (!cJSON_IsString(j_hint) || !j_hint->valuestring ||
                   strlen(j_hint->valuestring) > CLASSIC_HID_MAX_PAIR_HINT)) {
        *why = "output_definition.pairing_hint must be a string up to 256 bytes";
        return 0;
    }

    /* identity (required) */
    const cJSON *ident = cJSON_GetObjectItemCaseSensitive(o, "identity");
    if (!cJSON_IsObject(ident)) {
        *why = "output_definition.identity must be an object";
        return 0;
    }
    const cJSON *j_name = cJSON_GetObjectItemCaseSensitive(ident, "name");
    if (!cJSON_IsString(j_name) || !j_name->valuestring ||
        hub_bt_identity_clean_name(j_name->valuestring, out->name, sizeof(out->name)) != 0) {
        *why = "output_definition.identity.name must be 1..63 printable ASCII bytes";
        return 0;
    }
    uint32_t v = 0;
    if (classic_hid_parse_uint(cJSON_GetObjectItemCaseSensitive(ident, "cod"), 0xFFFFFFu, &v) != 1) {
        *why = "output_definition.identity.cod must be a 24-bit integer or hex string";
        return 0;
    }
    out->cod = v;

    const cJSON *j_vsrc = cJSON_GetObjectItemCaseSensitive(ident, "vendor_id_source");
    out->vendor_id_source = 2u; /* USB */
    if (j_vsrc) {
        if (classic_hid_str_is(ident, "vendor_id_source", "usb")) out->vendor_id_source = 2u;
        else if (classic_hid_str_is(ident, "vendor_id_source", "bluetooth")) out->vendor_id_source = 1u;
        else {
            *why = "output_definition.identity.vendor_id_source must be \"usb\" or \"bluetooth\"";
            return 0;
        }
    }
    if (classic_hid_parse_uint(cJSON_GetObjectItemCaseSensitive(ident, "vendor_id"), 0xFFFFu, &v) != 1) {
        *why = "output_definition.identity.vendor_id must be a 16-bit integer or hex string";
        return 0;
    }
    out->vendor_id = (uint16_t)v;
    if (classic_hid_parse_uint(cJSON_GetObjectItemCaseSensitive(ident, "product_id"), 0xFFFFu, &v) != 1) {
        *why = "output_definition.identity.product_id must be a 16-bit integer or hex string";
        return 0;
    }
    out->product_id = (uint16_t)v;
    int rver = classic_hid_parse_uint(cJSON_GetObjectItemCaseSensitive(ident, "version"), 0xFFFFu, &v);
    if (rver < 0) {
        *why = "output_definition.identity.version must be a 16-bit integer or hex string";
        return 0;
    }
    out->dev_version = rver == 1 ? (uint16_t)v : 0x0100u;

    /* sdp (required) */
    const cJSON *sdp = cJSON_GetObjectItemCaseSensitive(o, "sdp");
    if (!cJSON_IsObject(sdp)) {
        *why = "output_definition.sdp must be an object";
        return 0;
    }
    const cJSON *j_desc = cJSON_GetObjectItemCaseSensitive(sdp, "hid_descriptor_hex");
    int dlen = (cJSON_IsString(j_desc) && j_desc->valuestring)
                   ? classic_hid_parse_lower_hex(j_desc->valuestring, out->descriptor,
                                                 sizeof(out->descriptor))
                   : -1;
    if (dlen <= 0) {
        *why = "output_definition.sdp.hid_descriptor_hex must be valid lowercase hex, 1..1024 bytes";
        return 0;
    }
    out->descriptor_len = (uint16_t)dlen;

    int rsub = classic_hid_parse_uint(cJSON_GetObjectItemCaseSensitive(sdp, "subclass"), 0xFFu, &v);
    if (rsub < 0) {
        *why = "output_definition.sdp.subclass must be an 8-bit integer or hex string (0..0xff)";
        return 0;
    }
    out->subclass = rsub == 1 ? (uint16_t)v : (uint16_t)(out->cod & 0xFFu);

    int rcc = classic_hid_parse_uint(cJSON_GetObjectItemCaseSensitive(sdp, "country_code"), 255u, &v);
    if (rcc < 0) {
        *why = "output_definition.sdp.country_code must be 0..255";
        return 0;
    }
    out->country_code = rcc == 1 ? (uint8_t)v : 33u;

    uint8_t b = 0;
    if (!classic_hid_parse_bool(sdp, "virtual_cable", 1, &b)) {
        *why = "output_definition.sdp.virtual_cable must be a boolean"; return 0;
    }
    if (b) out->sdp_flags |= CLASSIC_HID_SDP_VIRTUAL_CABLE;
    if (!classic_hid_parse_bool(sdp, "remote_wake", 1, &b)) {
        *why = "output_definition.sdp.remote_wake must be a boolean"; return 0;
    }
    if (b) out->sdp_flags |= CLASSIC_HID_SDP_REMOTE_WAKE;
    if (!classic_hid_parse_bool(sdp, "reconnect_initiate", 1, &b)) {
        *why = "output_definition.sdp.reconnect_initiate must be a boolean"; return 0;
    }
    if (b) out->sdp_flags |= CLASSIC_HID_SDP_RECONNECT_INITIATE;
    if (!classic_hid_parse_bool(sdp, "normally_connectable", 0, &b)) {
        *why = "output_definition.sdp.normally_connectable must be a boolean"; return 0;
    }
    if (b) out->sdp_flags |= CLASSIC_HID_SDP_NORMALLY_CONNECTABLE;
    if (!classic_hid_parse_bool(sdp, "boot_device", 0, &b)) {
        *why = "output_definition.sdp.boot_device must be a boolean"; return 0;
    }
    if (b) out->sdp_flags |= CLASSIC_HID_SDP_BOOT_DEVICE;

    int rl = classic_hid_parse_uint(cJSON_GetObjectItemCaseSensitive(sdp, "ssr_host_max_latency"), 0xFFFFu, &v);
    if (rl < 0) { *why = "output_definition.sdp.ssr_host_max_latency must be 0..0xffff"; return 0; }
    out->ssr_host_max_latency = rl == 1 ? (uint16_t)v : 0xFFFFu;

    int rt = classic_hid_parse_uint(cJSON_GetObjectItemCaseSensitive(sdp, "ssr_host_min_timeout"), 0xFFFFu, &v);
    if (rt < 0) { *why = "output_definition.sdp.ssr_host_min_timeout must be 0..0xffff"; return 0; }
    out->ssr_host_min_timeout = rt == 1 ? (uint16_t)v : 0xFFFFu;

    int rs = classic_hid_parse_uint(cJSON_GetObjectItemCaseSensitive(sdp, "supervision_timeout"), 0xFFFFu, &v);
    if (rs < 0) { *why = "output_definition.sdp.supervision_timeout must be 0..0xffff"; return 0; }
    out->supervision_timeout = rs == 1 ? (uint16_t)v : 8000u;

    /* pairing (optional) */
    out->limited_inquiry = 1u;
    const cJSON *pairing = cJSON_GetObjectItemCaseSensitive(o, "pairing");
    if (pairing) {
        if (!cJSON_IsObject(pairing)) {
            *why = "output_definition.pairing must be an object";
            return 0;
        }
        if (!classic_hid_parse_bool(pairing, "security_exempt", 0, &out->security_exempt)) {
            *why = "output_definition.pairing.security_exempt must be a boolean";
            return 0;
        }
        if (!classic_hid_parse_bool(pairing, "keep_bond", 0, &out->keep_bond)) {
            *why = "output_definition.pairing.keep_bond must be a boolean";
            return 0;
        }
        if (out->security_exempt && out->keep_bond) {
            *why = "output_definition.pairing.security_exempt and keep_bond are mutually exclusive";
            return 0;
        }
        const cJSON *j_pin = cJSON_GetObjectItemCaseSensitive(pairing, "pin");
        if (j_pin) {
            const char *pin = cJSON_GetStringValue(j_pin);
            size_t plen = pin ? strlen(pin) : 0;
            if (!pin || plen == 0 || plen > 16 || strspn(pin, "0123456789") != plen) {
                *why = "output_definition.pairing.pin must be 1..16 ASCII digits";
                return 0;
            }
            memcpy(out->pin, pin, plen + 1);
        }
        const cJSON *j_inq = cJSON_GetObjectItemCaseSensitive(pairing, "inquiry");
        if (j_inq) {
            if (classic_hid_str_is(pairing, "inquiry", "limited")) out->limited_inquiry = 1u;
            else if (classic_hid_str_is(pairing, "inquiry", "general")) out->limited_inquiry = 0u;
            else {
                *why = "output_definition.pairing.inquiry must be \"limited\" or \"general\"";
                return 0;
            }
        }
    }

    /* link (optional) */
    out->auto_reconnect = 1u;
    out->drop_acl_on_disconnect = 0u;
    out->default_hold_ms = 40u;
    const cJSON *link = cJSON_GetObjectItemCaseSensitive(o, "link");
    if (link) {
        if (!cJSON_IsObject(link)) {
            *why = "output_definition.link must be an object";
            return 0;
        }
        if (!classic_hid_parse_bool(link, "auto_reconnect", 1, &out->auto_reconnect)) {
            *why = "output_definition.link.auto_reconnect must be a boolean";
            return 0;
        }
        if (!classic_hid_parse_bool(link, "drop_acl_on_disconnect", 0, &out->drop_acl_on_disconnect)) {
            *why = "output_definition.link.drop_acl_on_disconnect must be a boolean";
            return 0;
        }
        const cJSON *j_hold = cJSON_GetObjectItemCaseSensitive(link, "default_hold_ms");
        if (j_hold) {
            if (!cJSON_IsNumber(j_hold) || j_hold->valueint < 10 || j_hold->valueint > 1000 ||
                j_hold->valuedouble != j_hold->valueint) {
                *why = "output_definition.link.default_hold_ms must be an integer 10..1000";
                return 0;
            }
            out->default_hold_ms = (uint16_t)j_hold->valueint;
        }
    }

    /* max_report_bytes (optional, 2..64, default 64) */
    out->max_report_bytes = CLASSIC_HID_MAX_REPORT;
    const cJSON *j_maxr = cJSON_GetObjectItemCaseSensitive(o, "max_report_bytes");
    if (j_maxr) {
        if (!cJSON_IsNumber(j_maxr) || j_maxr->valueint < 2 ||
            j_maxr->valueint > CLASSIC_HID_MAX_REPORT ||
            j_maxr->valuedouble != j_maxr->valueint) {
            *why = "output_definition.max_report_bytes must be an integer 2..64";
            return 0;
        }
        out->max_report_bytes = (uint8_t)j_maxr->valueint;
    }

    /* idle_report (REQUIRED in BOTH data-only and process-backed modes) */
    const cJSON *j_idle = cJSON_GetObjectItemCaseSensitive(o, "idle_report");
    int ilen = (cJSON_IsString(j_idle) && j_idle->valuestring)
                   ? classic_hid_parse_lower_hex(j_idle->valuestring, out->idle_report,
                                                 out->max_report_bytes)
                   : -1;
    if (ilen < 2 || out->idle_report[0] != 0xA1u) {
        *why = "output_definition.idle_report is required in both modes (lowercase hex, 2..max_report_bytes, starting with a1)";
        return 0;
    }
    out->idle_len = (uint8_t)ilen;

    /* idle_mask (optional, 1..idle_len bytes) */
    const cJSON *j_mask = cJSON_GetObjectItemCaseSensitive(o, "idle_mask");
    if (j_mask) {
        int mlen = (cJSON_IsString(j_mask) && j_mask->valuestring)
                       ? classic_hid_parse_lower_hex(j_mask->valuestring, out->idle_mask,
                                                     out->idle_len)
                       : -1;
        if (mlen < 1) {
            *why = "output_definition.idle_mask must be lowercase hex, 1..len(idle_report) bytes";
            return 0;
        }
        out->idle_mask_len = (uint8_t)mlen;
    }

    /* code_space (optional) */
    const cJSON *j_cs = cJSON_GetObjectItemCaseSensitive(o, "code_space");
    if (j_cs) {
        const char *cs = cJSON_GetStringValue(j_cs);
        size_t cslen = cs ? strlen(cs) : 0;
        if (!cslen || cslen >= sizeof(out->code_space) ||
            strspn(cs, "abcdefghijklmnopqrstuvwxyz0123456789_-") != cslen) {
            *why = "output_definition.code_space must be 1..23 chars of [a-z0-9_-]";
            return 0;
        }
        memcpy(out->code_space, cs, cslen + 1);
    }

    /* key_reports (data-only) vs keys (process-backed) */
    const cJSON *j_kr = cJSON_GetObjectItemCaseSensitive(o, "key_reports");
    const cJSON *j_keys = cJSON_GetObjectItemCaseSensitive(o, "keys");
    if (out->has_process) {
        if (j_kr) {
            *why = "Process-backed classic-hid-device-v1 plugins must not declare key_reports";
            return 0;
        }
        if (!cJSON_IsArray(j_keys) || cJSON_GetArraySize(j_keys) == 0 ||
            cJSON_GetArraySize(j_keys) > CLASSIC_HID_MAX_KEYS) {
            *why = "Process-backed classic-hid-device-v1 plugins must declare 1..64 entries in keys";
            return 0;
        }
        const cJSON *item = NULL;
        cJSON_ArrayForEach(item, j_keys) {
            const char *kname = cJSON_GetStringValue(item);
            if (!classic_hid_key_name_ok(kname)) {
                *why = "Invalid key name in output_definition.keys";
                return 0;
            }
            if (classic_hid_find_key_idx(out, kname) >= 0) {
                *why = "Duplicate key name in output_definition.keys (case-insensitive)";
                return 0;
            }
            snprintf(out->keys[out->key_count++].name, CLASSIC_HID_MAX_KEY_NAME + 1, "%s", kname);
        }
    } else {
        if (j_keys) {
            *why = "Data-only classic-hid-device-v1 plugins must not declare keys (use key_reports)";
            return 0;
        }
        if (!cJSON_IsObject(j_kr) || cJSON_GetArraySize(j_kr) == 0 ||
            cJSON_GetArraySize(j_kr) > CLASSIC_HID_MAX_KEYS) {
            *why = "Data-only classic-hid-device-v1 plugins must declare 1..64 entries in key_reports";
            return 0;
        }
        const cJSON *item = NULL;
        cJSON_ArrayForEach(item, j_kr) {
            if (!classic_hid_key_name_ok(item->string)) {
                *why = "Invalid key name in output_definition.key_reports";
                return 0;
            }
            if (classic_hid_find_key_idx(out, item->string) >= 0) {
                *why = "Duplicate key name in output_definition.key_reports (case-insensitive)";
                return 0;
            }
            classic_hid_key_t *k = &out->keys[out->key_count];
            int rlen = (cJSON_IsString(item) && item->valuestring)
                           ? classic_hid_parse_lower_hex(item->valuestring, k->report,
                                                         out->max_report_bytes)
                           : -1;
            if (rlen < 2 || k->report[0] != 0xA1u) {
                *why = "output_definition.key_reports values must be lowercase hex, 2..max_report_bytes, starting with a1";
                return 0;
            }
            snprintf(k->name, sizeof(k->name), "%s", item->string);
            k->report_len = (uint8_t)rlen;
            out->key_count++;
        }
    }

    /* key_map (optional) */
    const cJSON *km = cJSON_GetObjectItemCaseSensitive(o, "key_map");
    if (km) {
        if (!cJSON_IsObject(km)) {
            *why = "output_definition.key_map must be an object";
            return 0;
        }
        const cJSON *kbd = cJSON_GetObjectItemCaseSensitive(km, "keyboard");
        if (kbd) {
            if (!cJSON_IsObject(kbd) || cJSON_GetArraySize(kbd) > CLASSIC_HID_MAX_KBD_MAP) {
                *why = "output_definition.key_map.keyboard must be an object with up to 64 entries";
                return 0;
            }
            const cJSON *item = NULL;
            cJSON_ArrayForEach(item, kbd) {
                uint8_t ub = 0;
                const char *target = cJSON_GetStringValue(item);
                if (!item->string || strlen(item->string) != 2 ||
                    classic_hid_parse_lower_hex(item->string, &ub, 1) != 1 ||
                    !target || classic_hid_find_key_idx(out, target) < 0) {
                    *why = "output_definition.key_map.keyboard entries must map 2-digit lowercase hex to a declared key";
                    return 0;
                }
                for (int i = 0; i < out->kbd_map_count; i++) {
                    if (out->kbd_map[i].usage == ub) {
                        *why = "Duplicate usage in output_definition.key_map.keyboard";
                        return 0;
                    }
                }
                int idx = classic_hid_find_key_idx(out, target);
                out->kbd_map[out->kbd_map_count].usage = ub;
                memcpy(out->kbd_map[out->kbd_map_count].key, out->keys[idx].name,
                       CLASSIC_HID_MAX_KEY_NAME + 1);
                out->kbd_map_count++;
            }
        }
        const cJSON *cons = cJSON_GetObjectItemCaseSensitive(km, "consumer");
        if (cons) {
            if (!cJSON_IsObject(cons) || cJSON_GetArraySize(cons) > CLASSIC_HID_MAX_CONS_MAP) {
                *why = "output_definition.key_map.consumer must be an object with up to 64 entries";
                return 0;
            }
            const cJSON *item = NULL;
            cJSON_ArrayForEach(item, cons) {
                uint8_t ub[2] = {0, 0};
                const char *target = cJSON_GetStringValue(item);
                if (!item->string || strlen(item->string) != 4 ||
                    classic_hid_parse_lower_hex(item->string, ub, 2) != 2 ||
                    !target || classic_hid_find_key_idx(out, target) < 0) {
                    *why = "output_definition.key_map.consumer entries must map 4-digit lowercase hex to a declared key";
                    return 0;
                }
                uint16_t usage = (uint16_t)(((uint16_t)ub[0] << 8) | ub[1]);
                for (int i = 0; i < out->cons_map_count; i++) {
                    if (out->cons_map[i].usage == usage) {
                        *why = "Duplicate usage in output_definition.key_map.consumer";
                        return 0;
                    }
                }
                int idx = classic_hid_find_key_idx(out, target);
                out->cons_map[out->cons_map_count].usage = usage;
                memcpy(out->cons_map[out->cons_map_count].key, out->keys[idx].name,
                       CLASSIC_HID_MAX_KEY_NAME + 1);
                out->cons_map_count++;
            }
        }
    }

    /* device_definition command validation */
    const cJSON *dd = cJSON_GetObjectItemCaseSensitive(m, "device_definition");
    if (!out->has_process) {
        const cJSON *dc = cJSON_GetObjectItemCaseSensitive(dd, "default_commands");
        if (!cJSON_IsObject(dd) || !cJSON_IsArray(dc) || !cJSON_GetArraySize(dc) ||
            cJSON_GetObjectItemCaseSensitive(dd, "optional_commands")) {
            *why = "Data-only classic-hid-device-v1 plugins need device_definition.default_commands and no optional_commands";
            return 0;
        }
    }
    if (cJSON_IsObject(dd)) {
        char prefix[CLASSIC_HID_PLUGIN_ID_MAX + 12];
        int plen = snprintf(prefix, sizeof(prefix), "PLUGIN:%s:", out->id);
        const char *lists[2] = { "default_commands", "optional_commands" };
        for (int li = 0; li < 2; li++) {
            const cJSON *arr = cJSON_GetObjectItemCaseSensitive(dd, lists[li]);
            if (!cJSON_IsArray(arr)) continue;
            const cJSON *c = NULL;
            cJSON_ArrayForEach(c, arr) {
                const cJSON *n = cJSON_GetObjectItemCaseSensitive(c, "name");
                const char *kc = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(c, "keyCode"));
                if (!cJSON_IsString(n) || !n->valuestring || !n->valuestring[0]) {
                    *why = "device_definition command is missing name";
                    return 0;
                }
                if (!out->has_process && (!kc || strncasecmp(kc, prefix, (size_t)plen) != 0)) {
                    *why = "Data-only classic-hid-device-v1 commands must use PLUGIN:<id>:<key>";
                    return 0;
                }
                if (kc && strncasecmp(kc, prefix, (size_t)plen) == 0) {
                    const char *key = kc + plen;
                    if (classic_hid_find_key_idx(out, key) < 0) {
                        *why = "PLUGIN:<id>:<key> references a key not declared in output_definition";
                        return 0;
                    }
                }
            }
        }
    }

    return 1;
}

#endif /* HNG_CLASSIC_HID_DEFS_H */
