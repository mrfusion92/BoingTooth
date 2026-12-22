/* BTstack's own src/classic/hid_host.c with patches/btstack/0002: a HID device
   is disconnected while the SDP query of its incoming connection runs. L2CAP and
   the SDP client are recorders. Without the patch the first SDP event after the
   disconnect fails a btstack_assert (which stops the stack on the Amiga). */
#include "assert.h"
#include <stdlib.h>
#include "btstack_config.h"
#include "btstack_event.h"
#include "btstack_memory.h"
#include "btstack_util.h"
#include "bluetooth_psm.h"
#include "gap.h"
#include "l2cap.h"
#include "classic/hid_host.h"
#include "classic/sdp_client.h"
#include "common/log.h"

volatile LONG log_level = BTLOG_DEBUG;
void log_write(UBYTE level, UBYTE module, const char *fmt, ...) { (void)level; (void)module; (void)fmt; }
void hci_dump_log(int level, const char *format, ...) { (void)level; (void)format; }
void btstack_assert_failed(const char *file, uint16_t line) { fprintf(stderr, "btstack_assert %s:%d\n", file, line); exit(3); }

/* ---- L2CAP, SDP client, memory ----------------------------------------------------- */

#define CTRL 0x41
#define INTR 0x42

static btstack_packet_handler_t l2, sdp;
static int n_l2_disc, last_disc, n_live;
static uint8_t buf[100];
uint8_t l2cap_register_service(btstack_packet_handler_t h, uint16_t psm, uint16_t mtu, gap_security_level_t s) { l2 = h; return 0; }
uint8_t l2cap_create_channel(btstack_packet_handler_t h, bd_addr_t a, uint16_t psm, uint16_t mtu, uint16_t *cid) { return 0; }
void l2cap_accept_connection(uint16_t cid) {}
void l2cap_decline_connection(uint16_t cid) {}
uint8_t l2cap_disconnect(uint16_t cid) { n_l2_disc++; last_disc = cid; return 0; }
uint8_t l2cap_request_can_send_now_event(uint16_t cid) { return 0; }
uint8_t l2cap_send(uint16_t cid, const uint8_t *d, uint16_t n) { return 0; }
uint8_t l2cap_send_prepared(uint16_t cid, uint16_t n) { return 0; }
void l2cap_reserve_packet_buffer(void) {}
uint8_t *l2cap_get_outgoing_buffer(void) { return buf; }
uint16_t l2cap_max_mtu(void) { return 100; }
gap_security_level_t gap_get_security_level(void) { return LEVEL_2; }
uint8_t sdp_client_register_query_callback(btstack_context_callback_registration_t *r) { r->callback(r->context); return 0; }
uint8_t sdp_client_query_uuid16(btstack_packet_handler_t cb, bd_addr_t a, uint16_t uuid) { sdp = cb; return 0; }
hid_host_connection_t *btstack_memory_hid_host_connection_get(void) { n_live++; return calloc(1, sizeof(hid_host_connection_t)); }
void btstack_memory_hid_host_connection_free(hid_host_connection_t *c) { n_live--; free(c); }

/* ---- our side -------------------------------------------------------------------------- */

static uint16_t cid;
static int n_opened, n_closed, n_desc, n_unplug;
static void on_hid(uint8_t type, uint16_t ch, uint8_t *p, uint16_t size)
{
    switch (p[2]) {
    case HID_SUBEVENT_INCOMING_CONNECTION:
        cid = hid_subevent_incoming_connection_get_hid_cid(p);
        hid_host_accept_connection(cid, HID_PROTOCOL_MODE_REPORT);
        break;
    case HID_SUBEVENT_CONNECTION_OPENED:    n_opened++; break;
    case HID_SUBEVENT_CONNECTION_CLOSED:    n_closed++; break;
    case HID_SUBEVENT_DESCRIPTOR_AVAILABLE: n_desc++;   break;
    case HID_SUBEVENT_VIRTUAL_CABLE_UNPLUG: n_unplug++; break;
    default: break;
    }
}

static bd_addr_t addr = { 0, 1, 2, 3, 4, 5 };
static void ev_incoming(uint16_t psm, uint16_t lcid)
{
    uint8_t e[16] = { L2CAP_EVENT_INCOMING_CONNECTION, 14 };
    reverse_bd_addr(addr, &e[2]);
    little_endian_store_16(e, 8, 0x0B);
    little_endian_store_16(e, 10, psm);
    little_endian_store_16(e, 12, lcid);
    l2(HCI_EVENT_PACKET, lcid, e, sizeof(e));
}
static void ev_channel_open(uint16_t lcid)
{
    uint8_t e[26] = { L2CAP_EVENT_CHANNEL_OPENED, 24, 0 };
    reverse_bd_addr(addr, &e[3]);
    little_endian_store_16(e, 9, 0x0B);
    little_endian_store_16(e, 13, lcid);
    l2(HCI_EVENT_PACKET, lcid, e, sizeof(e));
}
static void ev_channel_closed(uint16_t lcid)
{
    uint8_t e[4] = { L2CAP_EVENT_CHANNEL_CLOSED, 2 };
    little_endian_store_16(e, 2, lcid);
    l2(HCI_EVENT_PACKET, lcid, e, sizeof(e));
}
static void sdp_byte(uint16_t attr, uint16_t len, uint16_t off, uint8_t v)
{
    uint8_t e[11] = { SDP_EVENT_QUERY_ATTRIBUTE_VALUE, 9 };
    little_endian_store_16(e, 4, attr);
    little_endian_store_16(e, 6, len);
    little_endian_store_16(e, 8, off);
    e[10] = v;
    sdp(HCI_EVENT_PACKET, 0, e, sizeof(e));
}
static void sdp_done(void)
{
    uint8_t e[3] = { SDP_EVENT_QUERY_COMPLETE, 1, 0 };
    sdp(HCI_EVENT_PACKET, 0, e, sizeof(e));
}
static void sdp_attr(uint16_t attr, const uint8_t *d, uint16_t n)
{
    for (uint16_t i = 0; i < n; i++)
        sdp_byte(attr, n, i, d[i]);
}
/* protocol lists with the PSMs 0x11 and 0x13, a descriptor of two bytes */
static const uint8_t prot[] = { 0x35,0x08, 0x35,0x06, 0x19,0x01,0x00, 0x09,0x00,0x11 };
static const uint8_t more[] = { 0x35,0x0A, 0x35,0x08, 0x35,0x06, 0x19,0x01,0x00, 0x09,0x00,0x13 };
static const uint8_t desc[] = { 0x35,0x08, 0x35,0x06, 0x08,0x22, 0x25,0x02, 0xAA,0xBB };
static void sdp_record(void)
{
    sdp_attr(0x0004, prot, sizeof(prot));
    sdp_attr(0x000D, more, sizeof(more));
    sdp_attr(0x0206, desc, sizeof(desc));
}
static void control(uint8_t msg) { uint8_t b[16] = { 0 }; b[8] = msg; l2(L2CAP_DATA_PACKET, CTRL, &b[8], 1); }

/* up to the point where the SDP query has been sent */
static void connect_device(void)
{
    n_l2_disc = n_opened = n_closed = n_desc = n_unplug = 0;
    ev_incoming(BLUETOOTH_PSM_HID_CONTROL, CTRL);
    ev_channel_open(CTRL);
    ev_incoming(BLUETOOTH_PSM_HID_INTERRUPT, INTR);
    ev_channel_open(INTR);
    CHECK_EQ(n_opened, 1);
    CHECK_EQ(n_live, 1);
}
static void finish_close(void)
{
    CHECK_EQ(last_disc, INTR);
    ev_channel_closed(INTR);
    CHECK_EQ(n_l2_disc, 2);
    CHECK_EQ(last_disc, CTRL);
    ev_channel_closed(CTRL);
    CHECK_EQ(n_closed, 1);
    CHECK_EQ(n_desc, 0);
    CHECK_EQ(n_live, 0);
}

int main(void)
{
    static uint8_t store[256];

    hid_host_init(store, sizeof(store));
    hid_host_register_packet_handler(on_hid);

    /* undisturbed */
    connect_device();
    sdp_record();
    sdp_done();
    CHECK_EQ(n_desc, 1);
    CHECK_EQ(hid_descriptor_storage_get_descriptor_len(cid), 2);
    hid_host_disconnect(cid);
    ev_channel_closed(INTR);
    ev_channel_closed(CTRL);
    CHECK_EQ(n_live, 0);

    /* Disconnect or Forget in the middle of the record */
    connect_device();
    sdp_attr(0x0004, prot, sizeof(prot));
    hid_host_disconnect(cid);
    sdp_attr(0x000D, more, sizeof(more));
    sdp_done();
    finish_close();

    /* the device unplugs itself; the query ends after the channels */
    connect_device();
    control(0x15);
    CHECK_EQ(n_unplug, 1);
    sdp_byte(0x0004, sizeof(prot), 0, prot[0]);
    finish_close();
    sdp_done();

    /* an unexpected control message does not end the query */
    connect_device();
    control(0x00);
    sdp_record();
    sdp_done();
    CHECK_EQ(n_desc, 1);
    CHECK_EQ(hid_descriptor_storage_get_descriptor_len(cid), 2);
    /* nor a disconnect */
    n_l2_disc = 0;
    n_desc = 0;
    hid_host_disconnect(cid);
    control(0x00);
    finish_close();

    return t_done("hidhost");
}
