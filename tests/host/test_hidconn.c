/* Reconnection of a classic HID device with the descriptor kept from an earlier
   connection: hid_cache.c (the stored record), hid_classic.c, hid_main.c,
   hid_quirks.c and hid_out.c as they are. BTstack's hid_host and SDP client,
   the core and the input side are small stand-ins. */
#include "assert.h"
#include "../../src/hid/hid_cache.c"
#include "../../src/hid/hid_main.c"
#include "../../src/hid/hid_classic.c"
#include "../../src/hid/hid_quirks.c"
#include "../../src/hid/hid_out.c"

volatile LONG log_level = BTLOG_DEBUG;
void log_write(UBYTE level, UBYTE module, const char *fmt, ...) { (void)level; (void)module; (void)fmt; }
void hci_dump_log(int level, const char *format, ...) { (void)level; (void)format; }
void btstack_assert_failed(const char *file, int line) { fprintf(stderr, "btstack_assert %s:%d\n", file, line); abort(); }

/* ---- TLV store ------------------------------------------------------------------ */

static struct { ULONG tag; UWORD len; UBYTE v[2048]; } tl[32];
static int tlv_writes;
static int tlv_at(ULONG tag)
{
    int i;
    for (i = 0; i < 32; i++)
        if (tl[i].len && tl[i].tag == tag)
            return i;
    return -1;
}
static int t_get(void *c, uint32_t tag, uint8_t *b, uint32_t size)
{
    int i = tlv_at(tag);
    if (i < 0)
        return 0;
    if (size > tl[i].len)
        size = tl[i].len;
    memcpy(b, tl[i].v, size);
    return (int)size;
}
static void t_del(void *c, uint32_t tag)
{
    int i = tlv_at(tag);
    if (i >= 0) {
        tl[i].len = 0;
        tlv_writes++;
    }
}
static int t_put(void *c, uint32_t tag, const uint8_t *d, uint32_t n)
{
    int i = tlv_at(tag);
    if (n > sizeof(tl[0].v))
        return -1;
    for (int k = 0; i < 0 && k < 32; k++)
        if (tl[k].len == 0)
            i = k;
    tl[i].tag = tag;
    tl[i].len = (UWORD)n;
    memcpy(tl[i].v, d, n);
    tlv_writes++;
    return 0;
}
static const btstack_tlv_t tlv_ram = { t_get, t_put, t_del };

/* ---- run loop: timers are only remembered ------------------------------------------ */

static btstack_timer_source_t *tm[16];
void btstack_run_loop_set_timer(btstack_timer_source_t *t, uint32_t ms) { t->timeout = ms; }
void btstack_run_loop_set_timer_handler(btstack_timer_source_t *t, void (*fn)(btstack_timer_source_t *)) { t->process = fn; }
void btstack_run_loop_set_timer_context(btstack_timer_source_t *t, void *c) { t->context = c; }
void *btstack_run_loop_get_timer_context(btstack_timer_source_t *t) { return t->context; }
int  btstack_run_loop_remove_timer(btstack_timer_source_t *t)
{
    for (int i = 0; i < 16; i++)
        if (tm[i] == t) {
            tm[i] = NULL;
            return 1;
        }
    return 0;
}
void btstack_run_loop_add_timer(btstack_timer_source_t *t)
{
    btstack_run_loop_remove_timer(t);
    for (int i = 0; i < 16; i++)
        if (!tm[i]) {
            tm[i] = t;
            return;
        }
}
uint32_t btstack_run_loop_get_time_ms(void) { return 1000; }
static void run(btstack_timer_source_t *t)
{
    if (btstack_run_loop_remove_timer(t))
        t->process(t);
}

/* ---- core ------------------------------------------------------------------------ */

static BOOL paired = TRUE;
static struct { ULONG key; LONG v; } set[16];
static int n_set, n_up, n_down;
LONG core_device_get_setting(const bd_addr_t a, UBYTE t, ULONG key, LONG def)
{
    for (int i = 0; i < n_set; i++)
        if (set[i].key == key)
            return set[i].v;
    return def;
}
BTErr core_device_set_setting(const bd_addr_t a, UBYTE t, ULONG key, LONG v)
{
    int i;
    for (i = 0; i < n_set && set[i].key != key; i++)
        ;
    if (i == n_set)
        n_set++;
    set[i].key = key;
    set[i].v = v;
    return BT_OK;
}
void core_profile_state(const struct CoreProfile *p, const bd_addr_t a, UBYTE t, UBYTE state, BTErr err)
{
    if (state == CORE_PSTATE_CONNECTED) n_up++;
    if (state == CORE_PSTATE_DISCONNECTED || state == CORE_PSTATE_FAILED) n_down++;
}
BOOL core_device_is_paired(const bd_addr_t a, UBYTE t) { return paired; }
BOOL core_profile_accept(const struct CoreProfile *p, const bd_addr_t a, UBYTE t) { return TRUE; }
BTErr core_register_profile(const struct CoreProfile *p) { return BT_OK; }
hci_con_handle_t core_link_handle(const bd_addr_t a, UBYTE t) { return 0x0B; }
BOOL core_device_get_name(const bd_addr_t a, UBYTE t, char *s, ULONG n) { s[0] = 0; return FALSE; }
void core_device_add_profiles(const bd_addr_t a, UBYTE t, ULONG m) {}
void core_device_set_battery(const bd_addr_t a, UBYTE t, UBYTE p) {}
BTErr core_device_unpair(const bd_addr_t a, UBYTE t) { return BT_OK; }
void dev_event_init(struct BTEvent *ev, UWORD type) { memset(ev, 0, sizeof(*ev)); }
void dev_event_addr(struct BTEvent *ev, const UBYTE a[6], UBYTE t) {}
void dev_post_event(const struct BTEvent *ev) {}
void dev_post_error(UBYTE mod, LONG err, const char *fmt, ...) {}
BTErr err_from_status(UBYTE st) { return BTERR_CONNFAIL; }
static struct BTConfig config;
const struct BTConfig *cfg_get(void) { return &config; }

/* ---- input side ------------------------------------------------------------------- */

static UBYTE key[256], cur[256];
static int kbd_open_n;
BTErr inp_init(void) { return BT_OK; }
void inp_shutdown(void) {}
BYTE inp_kbd_open(BOOL s) { kbd_open_n++; return 0; }
void inp_kbd_close(BYTE s) { memset(key, 0, sizeof(key)); }
void inp_kbd_set_swap(BYTE s, BOOL on) {}
void inp_kbd_set_reboot(BYTE s, BOOL on) {}
void inp_kbd_begin(BYTE s) { memset(cur, 0, sizeof(cur)); }
void inp_kbd_usage(BYTE s, UWORD u, BOOL d) { cur[u & 255] = 1; }
void inp_kbd_rollover(BYTE s) {}
void inp_kbd_end(BYTE s) { memcpy(key, cur, sizeof(key)); }
void inp_consumer(BYTE s, UWORD u, BOOL d) {}
BOOL inp_caps_state(void) { return FALSE; }
void inp_set_caps_callback(void (*cb)(BOOL on)) {}
void inp_set_own_repeat(BOOL on) {}
void inp_set_mouse_speed(UWORD v) {}
BYTE inp_mouse_open(void) { return 0; }
void inp_mouse_close(BYTE s) {}
void inp_mouse_set(BYTE s, BOOL a, BOOL b, UWORD c) {}
void inp_mouse_report(BYTE s, UBYTE b, LONG x, LONG y, LONG w, LONG p) {}
BTErr pad_init(void) { return BT_OK; }
void pad_shutdown(void) {}
BOOL pad_can_unload(void) { return TRUE; }
void pad_config_changed(void) {}
BYTE pad_open(const UBYTE a[6], UWORD v, UWORD p, CONST_STRPTR n, UBYTE l, UBYTE b, BOOL an, BYTE w) { return 0; }
void pad_close(BYTE s) {}
void pad_update(BYTE s, ULONG b, const WORD ax[BTPAD_AXES], UBYTE h, UBYTE bat) {}
void pad_set_layout(BYTE s, UBYTE l) {}
LONG pad_cmd_padread(struct IOBTReq *io) { return 0; }
LONG pad_cmd_padpatch(struct IOBTReq *io) { return 0; }

/* ---- LE side: not used ---------------------------------------------------------------- */

void hid_le_init(void) {}
void hid_le_deinit(void) {}
BTErr hid_le_attach(const bd_addr_t a, UBYTE t, hci_con_handle_t h) { return BT_OK; }
void hid_le_disconnect(struct HidDev *d) {}
const uint8_t *hids_host_descriptor_storage_get_descriptor_data(uint16_t cid, uint8_t s) { return NULL; }
uint16_t hids_host_descriptor_storage_get_descriptor_len(uint16_t cid, uint8_t s) { return 0; }
uint8_t hids_host_send_write_report(uint16_t cid, uint8_t id, hid_report_type_t t, const uint8_t *r, uint8_t n) { return 0; }

/* ---- hid_host, SDP client --------------------------------------------------------------- */

static btstack_packet_handler_t host_cb, did_cb;
static const UBYTE *host_desc;
static UWORD host_len;
static BOOL host_busy;                  /* its SDP query runs: no output, no control request */
static int  n_out, n_get_report, n_did;
void hid_host_init(uint8_t *s, uint16_t n) {}
void hid_host_deinit(void) {}
void hid_host_register_packet_handler(btstack_packet_handler_t cb) { host_cb = cb; }
uint8_t hid_host_accept_connection(uint16_t cid, hid_protocol_mode_t m) { return 0; }
uint8_t hid_host_decline_connection(uint16_t cid) { return 0; }
uint8_t hid_host_connect(bd_addr_t a, hid_protocol_mode_t m, uint16_t *cid) { *cid = 1; return 0; }
static int n_disc;
void hid_host_disconnect(uint16_t cid) { n_disc++; }
uint8_t hid_host_send_virtual_cable_unplug(uint16_t cid) { return 0; }
uint8_t hid_host_send_set_protocol_mode(uint16_t cid, hid_protocol_mode_t m) { return 0; }
uint8_t hid_host_send_get_report(uint16_t cid, hid_report_type_t t, uint16_t id)
{
    if (host_busy)
        return ERROR_CODE_COMMAND_DISALLOWED;
    n_get_report++;
    return 0;
}
uint8_t hid_host_send_report(uint16_t cid, uint16_t id, const uint8_t *r, uint16_t n)
{
    if (host_busy)
        return ERROR_CODE_COMMAND_DISALLOWED;
    n_out++;
    return 0;
}
const uint8_t *hid_descriptor_storage_get_descriptor_data(uint16_t cid) { return host_desc; }
uint16_t hid_descriptor_storage_get_descriptor_len(uint16_t cid) { return host_busy ? 0 : host_len; }
const uint8_t *btstack_hid_get_boot_descriptor_data(void) { return NULL; }
uint16_t btstack_hid_get_boot_descriptor_len(void) { return 0; }
uint8_t gap_sniff_subrating_configure(hci_con_handle_t h, uint16_t a, uint16_t b, uint16_t c) { return 0; }
uint8_t sdp_client_register_query_callback(btstack_context_callback_registration_t *r) { r->callback(r->context); return 0; }
uint8_t sdp_client_query_uuid16(btstack_packet_handler_t cb, bd_addr_t a, uint16_t uuid) { n_did++; did_cb = cb; return 0; }

static bd_addr_t kbd_addr = { 0x00, 0x11, 0x22, 0x33, 0x44, 0x55 };

/* ---- what the device does ------------------------------------------------------------------ */

static void ev_incoming(void)
{
    UBYTE e[14] = { HCI_EVENT_HID_META, 12, HID_SUBEVENT_INCOMING_CONNECTION, 1, 0 };
    reverse_bd_addr(kbd_addr, &e[5]);
    e[11] = 0x0B;
    host_busy = TRUE;
    host_cb(HCI_EVENT_PACKET, 1, e, sizeof(e));
}
static void ev_opened(void)
{
    UBYTE e[15] = { HCI_EVENT_HID_META, 13, HID_SUBEVENT_CONNECTION_OPENED, 1, 0, 0 };
    reverse_bd_addr(kbd_addr, &e[6]);
    e[12] = 0x0B;
    e[14] = 1;
    host_cb(HCI_EVENT_PACKET, 1, e, sizeof(e));
}
static void ev_descriptor(UBYTE status)
{
    UBYTE e[6] = { HCI_EVENT_HID_META, 4, HID_SUBEVENT_DESCRIPTOR_AVAILABLE, 1, 0, status };
    host_busy = FALSE;
    host_cb(HCI_EVENT_PACKET, 1, e, sizeof(e));
}
static void ev_closed(void)
{
    UBYTE e[5] = { HCI_EVENT_HID_META, 3, HID_SUBEVENT_CONNECTION_CLOSED, 1, 0 };
    host_cb(HCI_EVENT_PACKET, 1, e, sizeof(e));
}
static void ev_report(const UBYTE *r, UBYTE n)
{
    UBYTE e[40] = { HCI_EVENT_HID_META, (UBYTE)(n + 5), HID_SUBEVENT_REPORT, 1, 0, n, 0 };
    memcpy(&e[7], r, n);
    host_cb(HCI_EVENT_PACKET, 1, e, (uint16_t)(n + 7));
}
static void ev_did_byte(UWORD attr, UWORD off, UBYTE v)
{
    UBYTE e[11] = { SDP_EVENT_QUERY_ATTRIBUTE_VALUE, 9 };
    little_endian_store_16(e, 4, attr);
    little_endian_store_16(e, 6, 3);
    little_endian_store_16(e, 8, off);
    e[10] = v;
    did_cb(HCI_EVENT_PACKET, 0, e, sizeof(e));
}
static void ev_did_done(UWORD vid, UWORD pid)
{
    UBYTE e[3] = { SDP_EVENT_QUERY_COMPLETE, 1, 0 };
    if (vid) {
        ev_did_byte(0x0201, 0, 9); ev_did_byte(0x0201, 1, (UBYTE)(vid >> 8)); ev_did_byte(0x0201, 2, (UBYTE)vid);
        ev_did_byte(0x0202, 0, 9); ev_did_byte(0x0202, 1, (UBYTE)(pid >> 8)); ev_did_byte(0x0202, 2, (UBYTE)pid);
    }
    did_cb(HCI_EVENT_PACKET, 0, e, sizeof(e));
}

/* 6-key keyboard with a Caps Lock LED; B has the same report under ID 1 */
#define KBD_BODY \
      0x05,0x07, 0x19,0xE0, 0x29,0xE7, 0x15,0x00, 0x25,0x01, 0x75,0x01, 0x95,0x08, 0x81,0x02, \
      0x95,0x06, 0x75,0x08, 0x15,0x00, 0x25,0x65, 0x05,0x07, 0x19,0x00, 0x29,0x65, 0x81,0x00, \
      0x05,0x08, 0x19,0x01, 0x29,0x03, 0x25,0x01, 0x75,0x01, 0x95,0x03, 0x91,0x02, 0x95,0x05, 0x91,0x01
static const UBYTE desc_a[] = { 0x05,0x01, 0x09,0x06, 0xA1,0x01, KBD_BODY, 0xC0 };
static const UBYTE desc_b[] = { 0x05,0x01, 0x09,0x06, 0xA1,0x01, 0x85,0x01, KBD_BODY, 0xC0 };
static const UBYTE key_a[] = { 0xA1, 0, 4, 0, 0, 0, 0, 0 };
static const UBYTE key_a_id1[] = { 0xA1, 1, 0, 4, 0, 0, 0, 0, 0 };
static const UBYTE key_none[] = { 0xA1, 0, 0, 0, 0, 0, 0, 0 };

static struct HidDev *dev0(void) { return &hid_devs[0]; }

static void begin(const UBYTE *desc, UWORD len)
{
    host_desc = desc;
    host_len = len;
    n_up = n_down = n_out = n_did = n_get_report = kbd_open_n = tlv_writes = 0;
    memset(key, 0, sizeof(key));
    ev_incoming();
    ev_opened();
}

/* ---- the record --------------------------------------------------------------------------------- */

static void test_record(void)
{
    static UBYTE buf[HIDC_REC_MAX + 8], bad[HIDC_REC_MAX + 8], big[HIDC_DESC_MAX + 1];
    struct HidCacheRec r = { { 1, 2, 3, 4, 5, 6 }, BD_ADDR_TYPE_ACL, HIDC_F_NO_ID, sizeof(desc_a), desc_a }, q;
    UWORD n = hid_cache_encode(buf, sizeof(buf), &r), i;
    ULONG crc;

    /* the layout is the one on disk: big-endian, fixed offsets */
    CHECK_EQ(n, 14 + sizeof(desc_a) + 4);
    CHECK(buf[0] == 'H' && buf[1] == 'D' && buf[2] == 1 && buf[3] == 1);
    CHECK(memcmp(buf + 4, "\1\2\3\4\5\6", 6) == 0);
    CHECK_EQ(buf[10], BD_ADDR_TYPE_ACL);
    CHECK_EQ((buf[12] << 8) | buf[13], sizeof(desc_a));
    CHECK(memcmp(buf + 14, desc_a, sizeof(desc_a)) == 0);

    CHECK(hid_cache_decode(buf, n, &q));
    CHECK_EQ(q.desc_len, sizeof(desc_a));
    CHECK_EQ(q.flags, HIDC_F_NO_ID);
    CHECK_EQ(q.addr_type, BD_ADDR_TYPE_ACL);
    CHECK(memcmp(q.addr, r.addr, 6) == 0 && memcmp(q.desc, desc_a, q.desc_len) == 0);

    /* any changed bit is found */
    for (i = 0; i < n * 8; i++) {
        memcpy(bad, buf, n);
        bad[i >> 3] ^= (UBYTE)(1 << (i & 7));
        CHECK(!hid_cache_decode(bad, n, &q));
    }
    /* cut or longer */
    for (i = 0; i < n; i++)
        CHECK(!hid_cache_decode(buf, i, &q));
    CHECK(!hid_cache_decode(buf, n + 1u, &q));
    /* another version with a right checksum */
    memcpy(bad, buf, n);
    bad[2] = HIDC_VERSION + 1;
    crc = hidc_crc(bad, (UWORD)(n - 4));
    big_endian_store_32(bad, (uint16_t)(n - 4), crc);
    CHECK(!hid_cache_decode(bad, n, &q));

    /* limits */
    r.desc = big;
    r.desc_len = HIDC_DESC_MAX;
    CHECK_EQ(hid_cache_encode(buf, HIDC_REC_MAX, &r), HIDC_REC_MAX);
    CHECK(hid_cache_decode(buf, HIDC_REC_MAX, &q));
    CHECK_EQ(hid_cache_encode(buf, HIDC_REC_MAX - 1, &r), 0);
    r.desc_len = HIDC_DESC_MAX + 1;
    CHECK_EQ(hid_cache_encode(buf, sizeof(buf), &r), 0);
    r.desc_len = 0;
    CHECK_EQ(hid_cache_encode(buf, sizeof(buf), &r), 18);
    CHECK(hid_cache_decode(buf, 18, &q) && q.desc_len == 0);
}

static void test_slots(void)
{
    struct HidCacheRec r = { { 9, 9, 9, 9, 9, 0 }, BD_ADDR_TYPE_ACL, 0, sizeof(desc_a), desc_a }, q;
    int i, w;

    memset(tl, 0, sizeof(tl));
    for (i = 0; i < HIDC_SLOTS; i++) {
        r.addr[5] = (UBYTE)i;
        hid_cache_store(&r);
    }
    for (i = 0; i < HIDC_SLOTS; i++) {
        r.addr[5] = (UBYTE)i;
        CHECK(hid_cache_load(r.addr, BD_ADDR_TYPE_ACL, &q));
        CHECK(!hid_cache_load(r.addr, BD_ADDR_TYPE_LE_PUBLIC, &q));
    }
    w = tlv_writes;
    hid_cache_store(&r);
    CHECK_EQ(tlv_writes, w);                    /* unchanged: no write */
    r.addr[5] = 100;
    hid_cache_store(&r);                        /* full of paired devices */
    CHECK(!hid_cache_load(r.addr, BD_ADDR_TYPE_ACL, &q));
    paired = FALSE;
    hid_cache_store(&r);                        /* leftovers give way */
    paired = TRUE;
    CHECK(hid_cache_load(r.addr, BD_ADDR_TYPE_ACL, &q));
    r.addr[5] = 3;
    hid_cache_forget(r.addr);
    CHECK(!hid_cache_load(r.addr, BD_ADDR_TYPE_ACL, &q));
    r.addr[5] = 4;
    CHECK(hid_cache_load(r.addr, BD_ADDR_TYPE_ACL, &q));
    memset(tl, 0, sizeof(tl));
}

/* ---- connections ---------------------------------------------------------------------------------- */

static void test_connections(void)
{
    struct HidCacheRec q;
    int i;

    /* 1. first time: nothing known, everything is asked, then stored */
    begin(desc_a, sizeof(desc_a));
    CHECK_EQ(dev0()->state, HDS_W4_DESCRIPTOR);
    ev_report(key_a, sizeof(key_a));
    CHECK(!key[4]);
    ev_descriptor(0);
    CHECK_EQ(dev0()->state, HDS_IDENTIFY);
    ev_did_done(0x1234, 0x5678);
    CHECK_EQ(dev0()->state, HDS_READY);
    CHECK_EQ(n_up, 1);
    CHECK_EQ(tlv_writes, 1);
    CHECK(hid_cache_load(kbd_addr, BD_ADDR_TYPE_ACL, &q) && q.desc_len == sizeof(desc_a));
    ev_report(key_a, sizeof(key_a));
    CHECK(key[4]);
    ev_closed();
    CHECK_EQ(n_down, 1);

    /* 2. the device comes back: its first key counts, before the SDP answer */
    begin(desc_a, sizeof(desc_a));
    CHECK_EQ(dev0()->state, HDS_READY);
    CHECK_EQ(n_up, 1);
    CHECK_EQ(dev0()->vid, 0x1234);
    ev_report(key_a, sizeof(key_a));
    CHECK(key[4]);
    run(&dev0()->out_timer);                    /* the LED waits for hid_host */
    CHECK_EQ(n_out, 0);
    CHECK_EQ(dev0()->out_dirty, HOUT_LED);
    ev_descriptor(0);
    CHECK(key[4]);                              /* nothing was released */
    run(&dev0()->out_timer);
    CHECK_EQ(n_out, 1);
    ev_report(key_none, sizeof(key_none));
    CHECK(!key[4]);
    CHECK_EQ(n_up, 1);
    CHECK_EQ(n_did, 0);
    CHECK_EQ(kbd_open_n, 1);
    CHECK_EQ(tlv_writes, 0);
    ev_closed();

    /* 3. the query brings no descriptor: go on with the stored one */
    begin(desc_a, sizeof(desc_a));
    ev_descriptor(0x11);
    ev_report(key_a, sizeof(key_a));
    CHECK(key[4]);
    CHECK_EQ(dev0()->state, HDS_READY);
    ev_closed();

    /* 4. another descriptor: used at once, identity asked again, stored */
    begin(desc_b, sizeof(desc_b));
    ev_report(key_a, sizeof(key_a));
    CHECK(key[4]);
    ev_descriptor(0);
    CHECK(!key[4]);                             /* what was down is released */
    CHECK_EQ(dev0()->state, HDS_IDENTIFY);
    ev_did_done(0, 0);                          /* and now it has no Device ID */
    CHECK_EQ(dev0()->state, HDS_READY);
    CHECK_EQ(n_up, 1);
    CHECK_EQ(tlv_writes, 1);
    ev_report(key_a_id1, sizeof(key_a_id1));
    CHECK(key[4]);
    CHECK_EQ(core_device_get_setting(kbd_addr, 0, HID_SET_HVID, -1), 0);
    ev_closed();

    /* 5. a device without Device ID is not asked again */
    begin(desc_b, sizeof(desc_b));
    CHECK_EQ(dev0()->state, HDS_READY);
    ev_report(key_a_id1, sizeof(key_a_id1));
    CHECK(key[4]);
    ev_descriptor(0);
    CHECK_EQ(n_did, 0);
    ev_closed();

    /* 6. a damaged record: as the first time, and it is replaced */
    for (i = 0; i < 32; i++)
        if (tl[i].len)
            tl[i].v[20] ^= 0x10;
    begin(desc_b, sizeof(desc_b));
    CHECK_EQ(dev0()->state, HDS_W4_DESCRIPTOR);
    ev_descriptor(0);
    ev_did_done(0, 0);
    CHECK_EQ(dev0()->state, HDS_READY);
    CHECK(hid_cache_load(kbd_addr, BD_ADDR_TYPE_ACL, &q));
    ev_closed();

    /* 7. Forget: nothing is left */
    hid_profile.device_removed(kbd_addr, BD_ADDR_TYPE_ACL);
    for (i = 0; i < 32; i++)
        CHECK_EQ(tl[i].len, 0);
}

/* Disconnected while still connecting: the channels that open afterwards are
   closed, the device does not come up */
static void test_closing(void)
{
    begin(desc_b, sizeof(desc_b));
    ev_closed();
    ev_incoming();
    hid_cl_disconnect(dev0());
    CHECK_EQ(dev0()->state, HDS_CLOSING);
    n_disc = n_up = 0;
    ev_opened();
    CHECK_EQ(dev0()->state, HDS_CLOSING);
    CHECK_EQ(n_disc, 1);
    ev_descriptor(0);
    CHECK_EQ(n_up, 0);
    ev_closed();
    CHECK_EQ(dev0()->state, HDS_FREE);
}

/* DualShock 4: the request for its full reports follows the SDP query */
static void test_ds4(void)
{
    memset(tl, 0, sizeof(tl));
    n_set = 0;
    begin(desc_a, sizeof(desc_a));
    ev_descriptor(0);
    ev_did_done(0x054C, 0x05C4);
    CHECK_EQ(n_get_report, 1);
    hid_quirk_get_report_done(dev0(), 0);
    CHECK_EQ(dev0()->state, HDS_READY);
    ev_closed();

    begin(desc_a, sizeof(desc_a));
    CHECK_EQ(dev0()->state, HDS_READY);
    CHECK_EQ(n_get_report, 0);
    ev_descriptor(0);
    CHECK_EQ(n_get_report, 1);
    CHECK_EQ(dev0()->state, HDS_READY);
    dev0()->op = HOP_IDLE;
    hid_quirk_get_report_done(dev0(), 0);
    run(&dev0()->out_timer);
    CHECK_EQ(n_out, 1);
    CHECK_EQ(n_up, 1);
    ev_closed();
}

int main(void)
{
    btstack_tlv_set_instance(&tlv_ram, NULL);
    CHECK_EQ(hid_init(), BT_OK);
    test_record();
    test_slots();
    test_connections();
    test_closing();
    test_ds4();
    return t_done("hidconn");
}
