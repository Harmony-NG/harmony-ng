/* Unit tests for classic-hid-device-v1 manifest validation, wire header LE packing,
 * and masked/non-zero idle_report release detection in bt_hid_queue.c. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "classic_hid_defs.h"
#include "plugin_defs.h"
#include "hub_btstack/bt_hid_queue.h"

static int g_pass = 0;
static int g_fail = 0;

#define CHECK(cond, msg) do { \
    if (cond) { g_pass++; printf("  PASS %s\n", msg); } \
    else { g_fail++; fprintf(stderr, "  FAIL %s (line %d)\n", msg, __LINE__); } \
} while (0)

static const char *SWITCH_MANIFEST =
"{"
"  \"id\": \"switch-pro\","
"  \"name\": \"Nintendo Switch / Switch 2 (Pro Controller)\","
"  \"version\": \"1.0.0\","
"  \"kind\": \"device\","
"  \"platform\": \"v4\","
"  \"entrypoint\": \"bin/switch_pro\","
"  \"output_definition\": {"
"    \"transport\": \"classic-hid-device-v1\","
"    \"pairing_hint\": \"Controllers > Change Grip/Order\","
"    \"identity\": {"
"      \"name\": \"Pro Controller\","
"      \"cod\": \"0x002508\","
"      \"vendor_id_source\": \"usb\","
"      \"vendor_id\": \"0x057e\","
"      \"product_id\": \"0x2009\","
"      \"version\": \"0x0100\""
"    },"
"    \"sdp\": {"
"      \"subclass\": \"0x08\","
"      \"country_code\": 33,"
"      \"virtual_cable\": true,"
"      \"remote_wake\": true,"
"      \"reconnect_initiate\": true,"
"      \"normally_connectable\": false,"
"      \"boot_device\": false,"
"      \"ssr_host_max_latency\": \"0xffff\","
"      \"ssr_host_min_timeout\": \"0xffff\","
"      \"supervision_timeout\": 8000,"
"      \"hid_descriptor_hex\": \"050115000904a1018530050105091901290a150025017501950a5500650081020509190b290e150025017501950481027501950281030b01000100a1000b300001000b310001000b320001000b35000100150027ffff0000751095048102c00b39000100150025073500463b0165147504950181020509190f2912150025017501950481027508953481030600ff852109017508953f8103858109027508953f8103850109037508953f9183851009047508953f9183858009057508953f9183858209067508953f9183c0\""
"    },"
"    \"pairing\": { \"security_exempt\": false, \"keep_bond\": true, \"inquiry\": \"limited\" },"
"    \"link\": { \"auto_reconnect\": false, \"drop_acl_on_disconnect\": true, \"default_hold_ms\": 60 },"
"    \"max_report_bytes\": 50,"
"    \"idle_report\": \"a1300090000000000880000880\","
"    \"idle_mask\": \"ffff00ffffffffffffffffffff\","
"    \"keys\": [\"Up\",\"Down\",\"Left\",\"Right\",\"A\",\"B\",\"X\",\"Y\",\"L\",\"R\",\"ZL\",\"ZR\",\"LStick\",\"RStick\",\"Plus\",\"Minus\",\"Home\",\"Capture\",\"LSL\",\"LSR\",\"RSL\",\"RSR\",\"LR\",\"Sleep\",\"PowerOff\"],"
"    \"key_map\": { \"keyboard\": { \"28\": \"a\", \"52\": \"UP\" }, \"consumer\": { \"0040\": \"Home\" } }"
"  },"
"  \"device_definition\": {"
"    \"device_type\": \"switch\","
"    \"display_name\": \"Nintendo Switch Pro Controller\","
"    \"default_commands\": ["
"      { \"name\": \"DirectionUp\", \"keyCode\": \"PLUGIN:switch-pro:up\" },"
"      { \"name\": \"Sleep\", \"keyCode\": \"PLUGIN:switch-pro:Sleep\" }"
"    ]"
"  }"
"}";

static const char *PS3_MANIFEST =
"{"
"  \"id\": \"ps3\","
"  \"name\": \"PlayStation 3 (BD remote)\","
"  \"version\": \"2.0.0\","
"  \"kind\": \"device\","
"  \"platform\": \"any\","
"  \"output_definition\": {"
"    \"transport\": \"classic-hid-device-v1\","
"    \"code_space\": \"ps3-bd\","
"    \"identity\": { \"name\": \"BD Remote Control\", \"cod\": \"0x00250c\", \"vendor_id_source\": \"usb\", \"vendor_id\": \"0x054c\", \"product_id\": \"0x0306\", \"version\": \"0x0100\" },"
"    \"sdp\": {"
"      \"subclass\": \"0x0c\", \"country_code\": 33,"
"      \"virtual_cable\": true, \"remote_wake\": true, \"reconnect_initiate\": true,"
"      \"normally_connectable\": false, \"boot_device\": false,"
"      \"ssr_host_max_latency\": \"0xffff\", \"ssr_host_min_timeout\": \"0xffff\", \"supervision_timeout\": 8000,"
"      \"hid_descriptor_hex\": \"05010905a1018501150026ff007508950b0600ff090181008501950b0901b1008502950b0901b1008503950b0901b1008504950b0901b1008505950b0901b1008506950b0901b100c0\""
"    },"
"    \"pairing\": { \"security_exempt\": true, \"keep_bond\": false, \"pin\": \"0000\", \"inquiry\": \"limited\" },"
"    \"link\": { \"auto_reconnect\": true, \"drop_acl_on_disconnect\": false, \"default_hold_ms\": 40 },"
"    \"max_report_bytes\": 13,"
"    \"idle_report\": \"a101000000ffffffffffff0005\","
"    \"key_reports\": {"
"      \"0b\": \"a1010000080bffffffffff0105\","
"      \"43\": \"a10100000143ffffffffff0105\","
"      \"54\": \"a10104000054ffffffffff0105\""
"    },"
"    \"key_map\": { \"keyboard\": { \"28\": \"0B\", \"52\": \"54\" }, \"consumer\": { \"0030\": \"43\" } }"
"  },"
"  \"device_definition\": {"
"    \"device_type\": \"ps3\","
"    \"display_name\": \"PlayStation 3\","
"    \"default_commands\": ["
"      { \"name\": \"Select\", \"keyCode\": \"PLUGIN:ps3:0B\" },"
"      { \"name\": \"PS\", \"keyCode\": \"PLUGIN:ps3:43\" }"
"    ]"
"  }"
"}";

static void test_manifests(void) {
    printf("[-] Manifest validation\n");
    classic_hid_device_t *def = (classic_hid_device_t *)calloc(1, sizeof(*def));
    assert(def);
    const char *why = NULL;

    /* Valid Switch Pro process-backed manifest */
    cJSON *m = cJSON_Parse(SWITCH_MANIFEST);
    assert(m);
    CHECK(classic_hid_device_parse(m, def, &why) == 1, "Switch Pro process-backed manifest accepted");
    CHECK(def->has_process == 1 && def->descriptor_len == 203, "Switch descriptor is 203 bytes");
    CHECK(def->cod == 0x002508u && def->vendor_id == 0x057Eu && def->product_id == 0x2009u, "Switch identity parsed");
    CHECK(def->keep_bond == 1 && def->security_exempt == 0 && def->auto_reconnect == 0 && def->drop_acl_on_disconnect == 1, "Switch pairing/link flags parsed");
    CHECK(def->idle_len == 13 && def->idle_mask_len == 13 && def->idle_mask[2] == 0x00, "Switch masked idle_report parsed");
    CHECK(def->key_count == 25 && strcmp(def->kbd_map[0].key, "A") == 0, "Switch key_map resolves case-insensitively to canonical name");
    cJSON_Delete(m);

    /* Valid PS3 data-only manifest */
    m = cJSON_Parse(PS3_MANIFEST);
    assert(m);
    CHECK(output_definition_ok(m, &why) == 1 && classic_hid_device_parse(m, def, &why) == 1, "PS3 data-only manifest accepted");
    CHECK(def->has_process == 0 && def->descriptor_len == 73 && strcmp(def->pin, "0000") == 0, "PS3 descriptor & PIN parsed");
    CHECK(def->security_exempt == 1 && def->keep_bond == 0 && strcmp(def->code_space, "ps3-bd") == 0, "PS3 security_exempt & code_space parsed");
    CHECK(def->cod == 0x00250Cu && (def->cod & 0x2000u) != 0, "PS3 limited discoverable bit preserved in CoD");
    CHECK(classic_hid_find_key_idx(def, "0B") == 0 && classic_hid_find_key_idx(def, "0b") == 0, "case-insensitive key lookup matches 0B == 0b");
    cJSON_Delete(m);

    /* Reject > 1024 byte descriptor */
    m = cJSON_Parse(PS3_MANIFEST);
    char big_hex[2052];
    memset(big_hex, 'a', 2050);
    big_hex[2050] = '\0';
    cJSON_ReplaceItemInObjectCaseSensitive(
        cJSON_GetObjectItemCaseSensitive(cJSON_GetObjectItemCaseSensitive(m, "output_definition"), "sdp"),
        "hid_descriptor_hex", cJSON_CreateString(big_hex));
    CHECK(classic_hid_device_parse(m, def, &why) == 0, "descriptor > 1024 bytes rejected");
    cJSON_Delete(m);

    /* Reject max_report_bytes > 64 */
    m = cJSON_Parse(SWITCH_MANIFEST);
    cJSON_ReplaceItemInObjectCaseSensitive(
        cJSON_GetObjectItemCaseSensitive(m, "output_definition"),
        "max_report_bytes", cJSON_CreateNumber(65));
    CHECK(classic_hid_device_parse(m, def, &why) == 0, "max_report_bytes > 64 rejected");
    cJSON_Delete(m);

    /* Reject missing idle_report in process-backed mode (iranl Addition #1) */
    m = cJSON_Parse(SWITCH_MANIFEST);
    cJSON_DeleteItemFromObjectCaseSensitive(cJSON_GetObjectItemCaseSensitive(m, "output_definition"), "idle_report");
    CHECK(classic_hid_device_parse(m, def, &why) == 0, "missing idle_report in process mode rejected");
    cJSON_Delete(m);

    /* Reject missing idle_report in data-only mode */
    m = cJSON_Parse(PS3_MANIFEST);
    cJSON_DeleteItemFromObjectCaseSensitive(cJSON_GetObjectItemCaseSensitive(m, "output_definition"), "idle_report");
    CHECK(classic_hid_device_parse(m, def, &why) == 0, "missing idle_report in data-only mode rejected");
    cJSON_Delete(m);

    /* Reject idle_report not starting with a1 */
    m = cJSON_Parse(PS3_MANIFEST);
    cJSON_ReplaceItemInObjectCaseSensitive(cJSON_GetObjectItemCaseSensitive(m, "output_definition"),
                                           "idle_report", cJSON_CreateString("a201000000ffffffffffff0005"));
    CHECK(classic_hid_device_parse(m, def, &why) == 0, "idle_report without 0xa1 header rejected");
    cJSON_Delete(m);

    /* Reject idle_mask longer than idle_report */
    m = cJSON_Parse(SWITCH_MANIFEST);
    cJSON_ReplaceItemInObjectCaseSensitive(cJSON_GetObjectItemCaseSensitive(m, "output_definition"),
                                           "idle_mask", cJSON_CreateString("ffffffffffffffffffffffffffff"));
    CHECK(classic_hid_device_parse(m, def, &why) == 0, "idle_mask longer than idle_report rejected");
    cJSON_Delete(m);

    /* Reject conflicting security_exempt + keep_bond */
    m = cJSON_Parse(PS3_MANIFEST);
    cJSON_ReplaceItemInObjectCaseSensitive(
        cJSON_GetObjectItemCaseSensitive(cJSON_GetObjectItemCaseSensitive(m, "output_definition"), "pairing"),
        "keep_bond", cJSON_CreateBool(1));
    CHECK(classic_hid_device_parse(m, def, &why) == 0, "security_exempt + keep_bond rejected");
    cJSON_Delete(m);

    /* Reject case-colliding duplicate keys in data-only key_reports */
    m = cJSON_Parse(PS3_MANIFEST);
    cJSON_AddStringToObject(
        cJSON_GetObjectItemCaseSensitive(cJSON_GetObjectItemCaseSensitive(m, "output_definition"), "key_reports"),
        "0B", "a1010000080bffffffffff0105");
    CHECK(classic_hid_device_parse(m, def, &why) == 0, "duplicate case-insensitive key_reports rejected");
    cJSON_Delete(m);

    /* Reject case-colliding duplicate keys in process-backed keys */
    m = cJSON_Parse(SWITCH_MANIFEST);
    cJSON_AddItemToArray(
        cJSON_GetObjectItemCaseSensitive(cJSON_GetObjectItemCaseSensitive(m, "output_definition"), "keys"),
        cJSON_CreateString("up"));
    CHECK(classic_hid_device_parse(m, def, &why) == 0, "duplicate case-insensitive keys rejected");
    cJSON_Delete(m);

    /* Reject data-only with keys array */
    m = cJSON_Parse(PS3_MANIFEST);
    cJSON *ka = cJSON_CreateArray();
    cJSON_AddItemToArray(ka, cJSON_CreateString("0b"));
    cJSON_AddItemToObject(cJSON_GetObjectItemCaseSensitive(m, "output_definition"), "keys", ka);
    CHECK(classic_hid_device_parse(m, def, &why) == 0, "data-only with keys array rejected");
    cJSON_Delete(m);

    /* Reject process-backed with key_reports */
    m = cJSON_Parse(SWITCH_MANIFEST);
    cJSON *kr = cJSON_CreateObject();
    cJSON_AddStringToObject(kr, "A", "a1300090000000000880000880");
    cJSON_AddItemToObject(cJSON_GetObjectItemCaseSensitive(m, "output_definition"), "key_reports", kr);
    CHECK(classic_hid_device_parse(m, def, &why) == 0, "process-backed with key_reports rejected");
    cJSON_Delete(m);

    /* Reject unknown key referenced by key_map */
    m = cJSON_Parse(SWITCH_MANIFEST);
    cJSON_AddStringToObject(
        cJSON_GetObjectItemCaseSensitive(cJSON_GetObjectItemCaseSensitive(cJSON_GetObjectItemCaseSensitive(m, "output_definition"), "key_map"), "keyboard"),
        "99", "NoSuchKey");
    CHECK(classic_hid_device_parse(m, def, &why) == 0, "key_map referencing undeclared key rejected");
    cJSON_Delete(m);

    /* Reject unknown key referenced by device_definition.default_commands */
    m = cJSON_Parse(PS3_MANIFEST);
    cJSON *bad = cJSON_CreateObject();
    cJSON_AddStringToObject(bad, "name", "Bad");
    cJSON_AddStringToObject(bad, "keyCode", "PLUGIN:ps3:ff");
    cJSON_AddItemToArray(cJSON_GetObjectItemCaseSensitive(cJSON_GetObjectItemCaseSensitive(m, "device_definition"), "default_commands"), bad);
    CHECK(classic_hid_device_parse(m, def, &why) == 0, "default_commands referencing undeclared key rejected");
    cJSON_Delete(m);

    /* Reject data-only manifest with needs */
    m = cJSON_Parse(PS3_MANIFEST);
    cJSON *needs = cJSON_CreateArray();
    cJSON_AddItemToArray(needs, cJSON_CreateString("ipv6"));
    cJSON_AddItemToObject(m, "needs", needs);
    CHECK(classic_hid_device_parse(m, def, &why) == 0, "data-only manifest with needs rejected");
    cJSON_Delete(m);

    /* Reject on_demand: true in process-backed mode */
    m = cJSON_Parse(SWITCH_MANIFEST);
    cJSON_AddBoolToObject(m, "on_demand", 1);
    CHECK(classic_hid_device_parse(m, def, &why) == 0, "process-backed manifest with on_demand: true rejected");
    cJSON_Delete(m);

    /* Reject sdp.subclass > 0xff */
    m = cJSON_Parse(SWITCH_MANIFEST);
    cJSON_ReplaceItemInObjectCaseSensitive(
        cJSON_GetObjectItemCaseSensitive(cJSON_GetObjectItemCaseSensitive(m, "output_definition"), "sdp"),
        "subclass", cJSON_CreateString("0x100"));
    CHECK(classic_hid_device_parse(m, def, &why) == 0, "sdp.subclass > 0xff rejected");
    cJSON_Delete(m);

    free(def);
}

static void test_wire_framing(void) {
    printf("[-] Wire header LE framing\n");
    uint8_t hdr[CLASSIC_HID_IPC_HDR_LEN];
    classic_hid_pack_hdr(hdr, CLASSIC_HID_IPC_VERSION, CLASSIC_HID_MSG_COMMAND, 0x0142, CLASSIC_HID_FLAG_HOLD, 0x0013);
    CHECK(hdr[0] == 1 && hdr[1] == 0x05 && hdr[2] == 0x42 && hdr[3] == 0x01 &&
          hdr[4] == 0x01 && hdr[5] == 0x00 && hdr[6] == 0x13 && hdr[7] == 0x00,
          "header packs little-endian bytes verbatim");
    uint8_t ver = 0, type = 0;
    uint16_t cid = 0, flags = 0, len = 0;
    classic_hid_unpack_hdr(hdr, &ver, &type, &cid, &flags, &len);
    CHECK(ver == 1 && type == CLASSIC_HID_MSG_COMMAND && cid == 0x0142 &&
          flags == CLASSIC_HID_FLAG_HOLD && len == 0x0013,
          "header unpacks cleanly");
}

static int s_refuse;
static uint8_t s_sent[64][HIDQ_REPORT_MAX];
static uint16_t s_sent_len[64];
static int s_nsent;

static uint8_t fake_send(uint16_t cid, const uint8_t *r, uint16_t len) {
    (void)cid;
    if (s_refuse) return 0x02;
    if (s_nsent < 64) {
        memcpy(s_sent[s_nsent], r, len);
        s_sent_len[s_nsent] = len;
        s_nsent++;
    }
    return 0;
}
static void fake_req(uint16_t cid) { (void)cid; }
static void fake_log(const char *s) { (void)s; }

static const uint8_t PS3_IDLE[13] = {0xa1,0x01,0x00,0x00,0x00,0xff,0xff,0xff,0xff,0xff,0xff,0x00,0x05};
static const uint8_t PS3_PRESS[13] = {0xa1,0x01,0x00,0x00,0x08,0x0b,0xff,0xff,0xff,0xff,0xff,0x01,0x05};
static const uint8_t SW_IDLE[13]  = {0xa1,0x30,0x00,0x90,0x00,0x00,0x00,0x00,0x08,0x80,0x00,0x08,0x80};
static const uint8_t SW_MASK[13]  = {0xff,0xff,0x00,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff};

static int test_release_hook(uint16_t cid, const uint8_t *r, uint16_t len) {
    if (cid == 0x51) return classic_hid_idle_matches(r, len, PS3_IDLE, sizeof(PS3_IDLE), NULL, 0);
    if (cid == 0x52) return classic_hid_idle_matches(r, len, SW_IDLE, sizeof(SW_IDLE), SW_MASK, sizeof(SW_MASK));
    return -1;
}

static void test_queue_idle_release(void) {
    printf("[-] bt_hid_queue masked/non-zero idle_report release preservation\n");
    hidq_init(fake_send, fake_req, fake_log);
    hidq_set_release_fn(test_release_hook);
    s_nsent = 0;
    s_refuse = 1;

    /* Fill cid 0x51 queue: release first, then presses, then overflow */
    hidq_send(0x51, PS3_IDLE, sizeof(PS3_IDLE), 1);
    for (int i = 0; i < HIDQ_DEPTH; i++) {
        hidq_send(0x51, PS3_PRESS, sizeof(PS3_PRESS), (uint32_t)(2 + i));
    }
    CHECK(hidq_dropped() == 1, "full PS3 queue dropped one report");
    s_refuse = 0;
    hidq_service(0x51, 50);
    CHECK(s_nsent == HIDQ_DEPTH && memcmp(s_sent[0], PS3_IDLE, sizeof(PS3_IDLE)) == 0,
          "non-zero PS3 idle_report was kept while oldest press was dropped");

    /* Switch masked 0x30 idle report with rolling timer byte [2]=0x7f and trailing IMU bytes */
    uint8_t sw_idle_rolling[50];
    memcpy(sw_idle_rolling, SW_IDLE, sizeof(SW_IDLE));
    sw_idle_rolling[2] = 0x7f;
    memset(sw_idle_rolling + 13, 0xaa, sizeof(sw_idle_rolling) - 13);

    uint8_t sw_press[50];
    memcpy(sw_press, sw_idle_rolling, sizeof(sw_press));
    sw_press[4] = 0x08; /* A button pressed */

    CHECK(hidq_is_release_for(0x52, sw_idle_rolling, sizeof(sw_idle_rolling)) == 1,
          "masked Switch 0x30 with rolling timer & trailing IMU matches idle");
    CHECK(hidq_is_release_for(0x52, sw_press, sizeof(sw_press)) == 0,
          "Switch 0x30 with button pressed does not match idle");

    /* Default fallback when hook returns -1 */
    uint8_t kbd_rel[10] = {0xa1, 0x01};
    CHECK(hidq_is_release_for(0x99, kbd_rel, sizeof(kbd_rel)) == 1,
          "unbound cid falls back to all-zero release check");

    hidq_set_release_fn(NULL);
}

int main(void) {
    test_manifests();
    test_wire_framing();
    test_queue_idle_release();
    printf("classic_hid_transport: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
