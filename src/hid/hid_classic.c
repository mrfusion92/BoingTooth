/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

/*
 * P4 - classic Bluetooth HID host: glue between BTstack's hid_host and the
 * rest of the package. Connection set-up, descriptor analysis with boot-
 * protocol fallback, Device ID (SDP) query, report delivery, disconnect.
 *
 * A paired device that connects to us sends its first reports while hid_host
 * still reads its SDP record. If its descriptor was stored by an earlier
 * connection (hid_cache.c) the device is ready as soon as the channels are
 * open; hid_cl_confirm() compares when the record has been read.
 *
 * One op_timer per device watches whichever step is running; every start of
 * the timer sets the handler first (hid_cl_arm), because hid_quirks.c uses the
 * same timer for its own step.
 */

#include "hid_int.h"
#include "common/libc_min.h"
#include "btstack_util.h"
#include "btstack_event.h"
#include "bluetooth_sdp.h"
#include "btstack_hid_parser.h"
#include "classic/hid_host.h"
#include "classic/sdp_client.h"
#include "gap.h"

#define HID_CL_CONNECT_MS     30000      /* paging + SDP + L2CAP                */
#define HID_CL_DESC_MS        10000      /* descriptor after OPENED             */
#define HID_CL_BOOT_MS        2000       /* SET_PROTOCOL(boot) handshake        */
#define HID_CL_IDENTIFY_MS    3000       /* Device ID query, never fails a link */
#define HID_CL_UNPLUG_MS      1000       /* device did not drop after unplug    */
#define HID_CL_CLOSE_MS       3000       /* no CONNECTION_CLOSED after disconnect */

#define HID_BOOT_KBD_ID       1
#define HID_BOOT_MOUSE_ID     2
#define HID_BOOT_TMP          64

#define HID_HEADER_DATA_INPUT 0xA1       /* HIDP DATA | INPUT                    */

static UBYTE hid_cl_desc[HID_CLASSIC_DESC_STORAGE];
UBYTE hid_cl_known[HID_MAX_DEVS][HIDC_DESC_MAX];

/* ---- Device ID query (single flight, FIFO) ------------------------------- */

#define DID_NONE              0xFF
#define DID_ATTR_VENDOR       0x0201
#define DID_ATTR_PRODUCT      0x0202
#define DID_ATTR_VERSION      0x0203
#define DID_ATTR_SOURCE       0x0205
#define DID_SOURCE_USB        2

static btstack_context_callback_registration_t hid_did_req;
static UBYTE    hid_did_queue[HID_MAX_DEVS];
static UBYTE    hid_did_count;
static UBYTE    hid_did_busy;
static UBYTE    hid_did_idx = DID_NONE;
static bd_addr_t hid_did_addr;
static UBYTE    hid_did_buf[4][4];       /* data element bytes per attribute    */
static UBYTE    hid_did_got;             /* bit per attribute seen              */
static BOOL     hid_cl_running;          /* between hid_cl_init and hid_cl_deinit */

static void hid_cl_timer(btstack_timer_source_t *t);
static void hid_cl_did_pump(void);

static void hid_cl_arm(struct HidDev *d, ULONG ms)
{
    btstack_run_loop_remove_timer(&d->op_timer);
    btstack_run_loop_set_timer_handler(&d->op_timer, hid_cl_timer);
    btstack_run_loop_set_timer_context(&d->op_timer, d);
    btstack_run_loop_set_timer(&d->op_timer, ms);
    btstack_run_loop_add_timer(&d->op_timer);
}

static BTErr hid_cl_status(uint8_t st)
{
    if (st == ERROR_CODE_COMMAND_DISALLOWED)
        return BTERR_BUSY;
    if (st == BTSTACK_MEMORY_ALLOC_FAILED)
        return BTERR_NOMEM;
    return err_from_status(st);
}

/* Silent removal of an entry the core was never told about. */
static void hid_cl_discard(struct HidDev *d)
{
    btstack_run_loop_remove_timer(&d->op_timer);
    btstack_run_loop_remove_timer(&d->out_timer);
    memset(d, 0, sizeof *d);
}

static void hid_cl_identified(struct HidDev *d)
{
    btstack_run_loop_remove_timer(&d->op_timer);
    hid_quirk_identify(d);
    hid_quirk_setup(d);
}

static void hid_cl_identify(struct HidDev *d)
{
    UBYTE i;

    if (d->id_known || d->no_id) {
        hid_cl_identified(d);
        return;
    }
    d->state = HDS_IDENTIFY;
    hid_cl_arm(d, HID_CL_IDENTIFY_MS);
    for (i = 0; i < hid_did_count; i++) {
        if (hid_did_queue[i] == d->index)
            return;
    }
    if (hid_did_count < HID_MAX_DEVS)
        hid_did_queue[hid_did_count++] = d->index;
    hid_cl_did_pump();
}

static UWORD hid_did_value(UBYTE slot)
{
    if (hid_did_buf[slot][0] != 0x09)    /* data element: unsigned int, 2 bytes */
        return 0;
    return (UWORD)big_endian_read_16(&hid_did_buf[slot][1], 0);
}

/* answered: the query ran to its end, so what is missing is not there. */
static void hid_did_done(BOOL answered)
{
    struct HidDev *d = NULL;

    if (hid_did_idx != DID_NONE) {
        d = &hid_devs[hid_did_idx];
        if (d->state != HDS_IDENTIFY || bd_addr_cmp(d->addr, hid_did_addr) != 0)
            d = NULL;                    /* gone, or moved on after the timeout */
    }
    hid_did_busy = 0;
    hid_did_idx = DID_NONE;

    if (d != NULL) {
        UWORD source = (hid_did_got & 8) ? hid_did_value(3) : DID_SOURCE_USB;

        if ((hid_did_got & 3) == 3 && source == DID_SOURCE_USB) {
            d->vid = hid_did_value(0);
            d->pid = hid_did_value(1);
            d->version = (hid_did_got & 4) ? hid_did_value(2) : 0;
            d->id_known = 1;
        } else if (answered) {
            d->no_id = 1;
        }
        hid_cl_identified(d);
    }
    hid_cl_did_pump();
}

static void hid_cl_did_result(UBYTE type, UWORD channel, UBYTE *p, UWORD size)
{
    UWORD attr, off;
    UBYTE slot;

    UNUSED(channel);
    if (type != HCI_EVENT_PACKET || size < 3)
        return;

    switch (p[0]) {
    case SDP_EVENT_QUERY_ATTRIBUTE_VALUE:
        if (size < 11 || little_endian_read_16(p, 2) != 0)
            break;                       /* first record only */
        attr = little_endian_read_16(p, 4);
        off  = little_endian_read_16(p, 8);
        switch (attr) {
        case DID_ATTR_VENDOR:  slot = 0; break;
        case DID_ATTR_PRODUCT: slot = 1; break;
        case DID_ATTR_VERSION: slot = 2; break;
        case DID_ATTR_SOURCE:  slot = 3; break;
        default:               return;
        }
        if (off < 4) {
            hid_did_buf[slot][off] = p[10];
            hid_did_got |= (UBYTE)(1 << slot);
        }
        break;
    case SDP_EVENT_QUERY_COMPLETE:
        hid_did_done(sdp_event_query_complete_get_status(p) == ERROR_CODE_SUCCESS);
        break;
    default:
        break;
    }
}

/* The SDP client is ready: start the query for the device we picked. */
static void hid_cl_did_start(void *ctx)
{
    struct HidDev *d;
    uint8_t st;

    UNUSED(ctx);
    if (!hid_did_busy || hid_did_idx == DID_NONE)
        return;
    d = &hid_devs[hid_did_idx];
    if (d->state != HDS_IDENTIFY || bd_addr_cmp(d->addr, hid_did_addr) != 0) {
        hid_did_done(FALSE);             /* gone while we waited */
        return;
    }
    memset(hid_did_buf, 0, sizeof hid_did_buf);
    hid_did_got = 0;
    st = sdp_client_query_uuid16(hid_cl_did_result, hid_did_addr,
                                 BLUETOOTH_SERVICE_CLASS_PNP_INFORMATION);
    if (st != ERROR_CODE_SUCCESS) {
        BT_LOG(BTLOG_DEBUG, BTMOD_HID, "Device ID query refused: 0x%02x", (unsigned)st);
        hid_did_done(FALSE);
    }
}

static void hid_cl_did_pump(void)
{
    struct HidDev *d;
    UBYTE idx;

    while (!hid_did_busy && hid_did_count > 0) {
        idx = hid_did_queue[0];
        hid_did_count--;
        memmove(hid_did_queue, hid_did_queue + 1, hid_did_count);

        d = &hid_devs[idx];
        if (d->state != HDS_IDENTIFY)
            continue;                    /* timed out or gone while queued */

        hid_did_busy = 1;
        hid_did_idx = idx;
        bd_addr_copy(hid_did_addr, d->addr);
        hid_did_req.callback = hid_cl_did_start;
        hid_did_req.context  = NULL;
        if (sdp_client_register_query_callback(&hid_did_req) != ERROR_CODE_SUCCESS) {
            hid_did_busy = 0;
            hid_did_idx = DID_NONE;
            hid_cl_identified(d);        /* no identity, go on */
        }
    }
}

/* ---- boot protocol fallback ---------------------------------------------- */

static void hid_cl_fail(struct HidDev *d, BTErr err, const char *text)
{
    hid_error(d, err, text);
    d->state = HDS_CLOSING;
    hid_host_disconnect(d->cid);
    hid_cl_arm(d, HID_CL_CLOSE_MS);
}

static void hid_cl_boot_fallback(struct HidDev *d)
{
    uint8_t st = hid_host_send_set_protocol_mode(d->cid, HID_PROTOCOL_MODE_BOOT);

    if (st != ERROR_CODE_SUCCESS) {
        hid_cl_fail(d, BTERR_UNSUPPORTED, "no usable HID descriptor");
        return;
    }
    d->state = HDS_W4_BOOT;
    hid_cl_arm(d, HID_CL_BOOT_MS);
}

static void hid_cl_descriptor(struct HidDev *d, UBYTE status)
{
    const UBYTE *desc;
    UWORD len;

    if (status == ERROR_CODE_SUCCESS) {
        desc = hid_descriptor_storage_get_descriptor_data(d->cid);
        len  = hid_descriptor_storage_get_descriptor_len(d->cid);
        if (desc != NULL && len != 0 && hid_desc_analyse(desc, len, &d->caps[0]) == BT_OK) {
            d->protocol = HID_PROTOCOL_MODE_REPORT;
            d->kinds = d->caps[0].kinds;
            hid_cl_identify(d);
            return;
        }
    }
    hid_cl_boot_fallback(d);
}

/* ---- stored descriptor ---------------------------------------------------- */

/* Channels open, SDP query about to run: use the stored descriptor if there is
   one and the identity question is settled. FALSE: wait for the query. */
static BOOL hid_cl_start_known(struct HidDev *d)
{
    if (!d->incoming || d->known_len == 0 || !(d->id_known || d->no_id) ||
        hid_desc_analyse(hid_cl_known[d->index], d->known_len, &d->caps[0]) != BT_OK)
        return FALSE;
    d->protocol = HID_PROTOCOL_MODE_REPORT;
    d->kinds = d->caps[0].kinds;
    d->desc_own = 1;
    d->sdp_wait = 1;
    hid_cl_identified(d);
    return TRUE;
}

/* The query has ended for a device that runs on its stored descriptor. */
static void hid_cl_confirm(struct HidDev *d, UBYTE status)
{
    const UBYTE *desc = hid_descriptor_storage_get_descriptor_data(d->cid);
    UWORD len = hid_descriptor_storage_get_descriptor_len(d->cid);
    struct HidCaps caps;

    d->sdp_wait = 0;
    if (status != ERROR_CODE_SUCCESS || desc == NULL || len == 0) {
        BT_LOG(BTLOG_DEBUG, BTMOD_HID, "%s: no descriptor this time, keeping the stored one",
               bd_addr_to_str(d->addr));
    } else if (len == d->known_len && memcmp(desc, hid_cl_known[d->index], len) == 0) {
        d->desc_own = 0;                 /* the same: go on with BTstack's copy */
    } else if (hid_desc_analyse(desc, len, &caps) == BT_OK) {
        /* Another descriptor (new firmware, another device mode): start over
           with it, and ask for the identity again. hid_dev_ready() stores it. */
        BT_LOG(BTLOG_INFO, BTMOD_HID, "%s: the report descriptor has changed", bd_addr_to_str(d->addr));
        hid_report_release_all(d);
        d->desc_own = 0;
        d->known_len = 0;
        d->caps[0] = caps;
        d->kinds = caps.kinds;
        d->vid = d->pid = d->version = 0;
        d->id_known = 0;
        d->no_id = 0;
        if (core_device_get_setting(d->addr, d->addr_type, HID_SET_HVID, 0) != 0)
            (void)core_device_set_setting(d->addr, d->addr_type, HID_SET_HVID, 0);
        hid_cl_identify(d);
        return;
    }
    hid_quirk_late_setup(d);
    hid_out_request(d, 0);               /* what was held back meanwhile */
}

/* ---- timer ---------------------------------------------------------------- */

static void hid_cl_timer(btstack_timer_source_t *t)
{
    struct HidDev *d = (struct HidDev *)btstack_run_loop_get_timer_context(t);

    switch (d->state) {
    case HDS_CONNECTING:
    case HDS_INCOMING:
        BT_LOG(BTLOG_DEBUG, BTMOD_HID, "%s: connect timed out", bd_addr_to_str(d->addr));
        if (d->cid != 0)
            hid_host_disconnect(d->cid);
        hid_dev_free(d, BTERR_TIMEOUT);
        break;
    case HDS_W4_DESCRIPTOR:
        hid_cl_boot_fallback(d);
        break;
    case HDS_W4_BOOT:
        hid_cl_fail(d, BTERR_TIMEOUT, "boot protocol not confirmed");
        break;
    case HDS_IDENTIFY:
        BT_LOG(BTLOG_DEBUG, BTMOD_HID, "%s: Device ID query timed out", bd_addr_to_str(d->addr));
        hid_cl_identified(d);
        break;
    case HDS_CLOSING:
        if (d->cid != 0)
            hid_host_disconnect(d->cid);
        hid_dev_free(d, BT_OK);
        break;
    default:
        break;
    }
}

/* ---- events ----------------------------------------------------------------- */

static void hid_cl_report(struct HidDev *d, const UBYTE *rep, UWORD len)
{
    UBYTE tmp[HID_BOOT_TMP];
    UWORD plen;

    if (d->state != HDS_READY && d->state != HDS_SETUP)
        return;                          /* before the descriptor: dropped */
    if (len < 2 || rep[0] != HID_HEADER_DATA_INPUT)
        return;
    if (hid_quirk_input(d, rep, len))
        return;
    if (d->state != HDS_READY)
        return;

    rep++;
    plen = (UWORD)(len - 1);
    if (d->protocol == HID_PROTOCOL_MODE_BOOT) {
        /* Boot reports carry no ID: a keyboard report is 8 bytes, a mouse's 3-4. */
        if (plen > HID_BOOT_TMP - 1)
            plen = HID_BOOT_TMP - 1;
        tmp[0] = (plen >= 8) ? HID_BOOT_KBD_ID : HID_BOOT_MOUSE_ID;
        memcpy(tmp + 1, rep, plen);
        hid_report_input(d, 0, tmp, (UWORD)(plen + 1));
        return;
    }
    hid_report_input(d, 0, rep, plen);
}

static void hid_cl_incoming(const UBYTE *p)
{
    bd_addr_t addr;
    UWORD cid = hid_subevent_incoming_connection_get_hid_cid(p);
    struct HidDev *d;

    hid_subevent_incoming_connection_get_address(p, addr);
    if (hid_dev_by_addr(addr) != NULL ||
        !core_profile_accept(&hid_profile, addr, BD_ADDR_TYPE_ACL)) {
        hid_host_decline_connection(cid);
        return;
    }
    d = hid_dev_alloc(addr, BD_ADDR_TYPE_ACL, HID_TR_CLASSIC);
    if (d == NULL) {
        hid_error(NULL, BTERR_LIMIT, "too many HID devices");
        hid_host_decline_connection(cid);
        return;
    }
    d->incoming = 1;
    d->cid = cid;
    if (hid_host_accept_connection(cid, HID_PROTOCOL_MODE_REPORT) != ERROR_CODE_SUCCESS) {
        hid_cl_discard(d);
        hid_host_decline_connection(cid);
        return;
    }
    d->state = HDS_INCOMING;
    hid_cl_arm(d, HID_CL_CONNECT_MS);
    core_profile_state(&hid_profile, addr, BD_ADDR_TYPE_ACL, CORE_PSTATE_CONNECTING, 0);
}

static void hid_cl_opened(const UBYTE *p)
{
    UWORD cid = hid_subevent_connection_opened_get_hid_cid(p);
    UBYTE status = hid_subevent_connection_opened_get_status(p);
    struct HidDev *d = hid_dev_by_cid(HID_TR_CLASSIC, cid);

    if (d == NULL) {
        if (status == ERROR_CODE_SUCCESS)
            hid_host_disconnect(cid);    /* nobody wants it */
        return;
    }
    if (status != ERROR_CODE_SUCCESS) {
        hid_dev_free(d, hid_cl_status(status));
        return;
    }
    if (d->state == HDS_CLOSING) {
        /* Disconnected or forgotten while it was connecting: BTstack had no
           channel to close then. The timer repeats this if need be. */
        hid_host_disconnect(cid);
        return;
    }
    d->con_handle = hid_subevent_connection_opened_get_con_handle(p);
    d->incoming = hid_subevent_connection_opened_get_incoming(p);
    if (d->incoming &&
        core_device_get_setting(d->addr, d->addr_type, HID_SET_HINC, 0) == 0)
        (void)core_device_set_setting(d->addr, d->addr_type, HID_SET_HINC, 1);

    if (hid_cl_start_known(d))
        return;
    d->state = HDS_W4_DESCRIPTOR;
    hid_cl_arm(d, HID_CL_DESC_MS);
}

static void hid_cl_set_protocol(struct HidDev *d, UBYTE handshake)
{
    if (d->state != HDS_W4_BOOT)
        return;
    if (handshake == HID_HANDSHAKE_PARAM_TYPE_SUCCESSFUL &&
        hid_desc_analyse(btstack_hid_get_boot_descriptor_data(),
                         btstack_hid_get_boot_descriptor_len(), &d->caps[0]) == BT_OK) {
        d->protocol = HID_PROTOCOL_MODE_BOOT;
        d->kinds = d->caps[0].kinds;
        hid_cl_identify(d);
        return;
    }
    hid_cl_fail(d, BTERR_UNSUPPORTED, "boot protocol refused");
}

static void hid_cl_packet(UBYTE type, UWORD channel, UBYTE *p, UWORD size)
{
    struct HidDev *d;
    UWORD cid;

    UNUSED(channel);
    if (type != HCI_EVENT_PACKET || size < 3 || p[0] != HCI_EVENT_HID_META)
        return;

    /* Stopped (hid_cl_deinit) while BTstack still runs: a device that connects
       now is turned away, anything else is dropped */
    if (!hid_cl_running) {
        if (p[2] == HID_SUBEVENT_INCOMING_CONNECTION)
            hid_host_decline_connection(hid_subevent_incoming_connection_get_hid_cid(p));
        return;
    }

    switch (p[2]) {
    case HID_SUBEVENT_INCOMING_CONNECTION:
        hid_cl_incoming(p);
        return;
    case HID_SUBEVENT_CONNECTION_OPENED:
        hid_cl_opened(p);
        return;
    case HID_SUBEVENT_REPORT:
        d = hid_dev_by_cid(HID_TR_CLASSIC, hid_subevent_report_get_hid_cid(p));
        if (d != NULL)
            hid_cl_report(d, hid_subevent_report_get_report(p),
                          hid_subevent_report_get_report_len(p));
        return;
    default:
        break;
    }

    /* The remaining events all start with the cid after the subevent code. */
    cid = little_endian_read_16(p, 3);
    d = hid_dev_by_cid(HID_TR_CLASSIC, cid);
    if (d == NULL)
        return;

    switch (p[2]) {
    case HID_SUBEVENT_DESCRIPTOR_AVAILABLE:
        if (d->state == HDS_W4_DESCRIPTOR)
            hid_cl_descriptor(d, hid_subevent_descriptor_available_get_status(p));
        else if (d->state == HDS_READY && d->sdp_wait)
            hid_cl_confirm(d, hid_subevent_descriptor_available_get_status(p));
        break;
    case HID_SUBEVENT_SET_PROTOCOL_RESPONSE:
        hid_cl_set_protocol(d, hid_subevent_set_protocol_response_get_handshake_status(p));
        break;
    case HID_SUBEVENT_GET_REPORT_RESPONSE:
        d->op = HOP_IDLE;
        hid_quirk_get_report_done(d, hid_subevent_get_report_response_get_handshake_status(p));
        break;
    case HID_SUBEVENT_SNIFF_SUBRATING_PARAMS: {
        UWORD lat = hid_subevent_sniff_subrating_params_get_host_max_latency(p);
        UWORD tmo = hid_subevent_sniff_subrating_params_get_host_min_timeout(p);

        /* Sniff mode is asked for by the device, or by the core during audio. */
        if (lat != 0xFFFF && tmo != 0xFFFF && d->con_handle != HCI_CON_HANDLE_INVALID)
            (void)gap_sniff_subrating_configure(d->con_handle, lat, tmo, tmo);
        break;
    }
    case HID_SUBEVENT_VIRTUAL_CABLE_UNPLUG:
        BT_LOG(BTLOG_INFO, BTMOD_HID, "%s unplugged itself", bd_addr_to_str(d->addr));
        d->state = HDS_CLOSING;          /* P3's unpairing callback finds us closing */
        hid_cl_arm(d, HID_CL_CLOSE_MS);
        (void)core_device_unpair(d->addr, d->addr_type);
        break;
    case HID_SUBEVENT_CONNECTION_CLOSED:
        hid_dev_free(d, BT_OK);
        break;
    default:
        break;
    }
}

/* ---- interface -------------------------------------------------------------- */

void hid_cl_init(void)
{
    hid_did_count = 0;
    hid_did_busy = 0;
    hid_did_idx = DID_NONE;
    /* BTstack's HID host is reset here, at the start, not at the stop: its
       L2CAP services outlive hid_cl_deinit() while the stack goes down, and
       hid_host_deinit() clears the callback that a late event would call
       (a crash at STOP, seen with HFP). */
    hid_host_deinit();
    hid_host_init(hid_cl_desc, sizeof hid_cl_desc);
    hid_host_register_packet_handler(hid_cl_packet);
    hid_cl_running = TRUE;
}

void hid_cl_deinit(void)
{
    hid_cl_running = FALSE;             /* hid_cl_packet() ignores BTstack from now on */
    hid_did_count = 0;
    hid_did_busy = 0;
    hid_did_idx = DID_NONE;
}

BTErr hid_cl_connect(const bd_addr_t addr)
{
    struct HidDev *d = hid_dev_alloc(addr, BD_ADDR_TYPE_ACL, HID_TR_CLASSIC);
    bd_addr_t a;
    uint16_t cid = 0;
    uint8_t st;

    if (d == NULL)
        return BTERR_LIMIT;

    bd_addr_copy(a, addr);               /* hid_host_connect() wants it non-const */
    st = hid_host_connect(a, HID_PROTOCOL_MODE_REPORT, &cid);
    if (st != ERROR_CODE_SUCCESS) {
        hid_cl_discard(d);
        return hid_cl_status(st);
    }
    d->cid = cid;
    hid_cl_arm(d, HID_CL_CONNECT_MS);
    return BT_OK;
}

void hid_cl_disconnect(struct HidDev *d)
{
    if (d->state == HDS_CLOSING)
        return;
    if (d->cid == 0) {
        hid_dev_free(d, BT_OK);
        return;
    }
    d->state = HDS_CLOSING;
    hid_host_disconnect(d->cid);
    hid_cl_arm(d, HID_CL_CLOSE_MS);
}

void hid_cl_unplug(struct HidDev *d)
{
    if (d->state == HDS_CLOSING)
        return;
    if (d->cid != 0 && d->connect_time != 0 &&
        hid_host_send_virtual_cable_unplug(d->cid) == ERROR_CODE_SUCCESS) {
        d->state = HDS_CLOSING;
        hid_cl_arm(d, HID_CL_UNPLUG_MS);  /* then the timer drops the link */
        return;
    }
    hid_cl_disconnect(d);
}
