/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

/*
 * P4 - HID over GATT (BLE): Device Information query, then BTstack's
 * hids_host for the HID services of the device.
 *
 * hids_host uses its client object after the callback returns, so
 * hids_host_disconnect() must never be called from inside our callback. The
 * two places that need it from a callback (boot retry, failure) go through a
 * 0 ms timer.
 */

#include "hid_int.h"
#include "common/libc_min.h"
#include "btstack_util.h"
#include "btstack_event.h"
#include "gap.h"
#include "ble/gatt-service/hids_host.h"
#include "ble/gatt-service/device_information_service_client.h"

#define HID_LE_DIS_MS       5000
#define HID_LE_HIDS_MS      15000        /* service discovery on a slow link */

static UBYTE hid_le_desc[HID_LE_DESC_STORAGE];

/* Clean-up of BTstack clients that could not be released inside a callback. */
struct HidLeClean {
    UWORD cid;
    hci_con_handle_t handle;
    UBYTE drop_link;
};

static struct HidLeClean hid_le_clean[HID_MAX_DEVS];
static UBYTE hid_le_clean_n;
static btstack_timer_source_t hid_le_clean_timer;

static void hid_le_packet(UBYTE type, UWORD channel, UBYTE *p, UWORD size);
static void hid_le_dis_packet(UBYTE type, UWORD channel, UBYTE *p, UWORD size);
static void hid_le_timer(btstack_timer_source_t *t);

static void hid_le_arm(struct HidDev *d, ULONG ms)
{
    btstack_run_loop_remove_timer(&d->op_timer);
    btstack_run_loop_set_timer_handler(&d->op_timer, hid_le_timer);
    btstack_run_loop_set_timer_context(&d->op_timer, d);
    btstack_run_loop_set_timer(&d->op_timer, ms);
    btstack_run_loop_add_timer(&d->op_timer);
}

static void hid_le_clean_run(btstack_timer_source_t *t)
{
    UBYTE i;

    UNUSED(t);
    for (i = 0; i < hid_le_clean_n; i++) {
        if (hid_le_clean[i].cid != 0)
            (void)hids_host_disconnect(hid_le_clean[i].cid);
        if (hid_le_clean[i].drop_link && hid_le_clean[i].handle != HCI_CON_HANDLE_INVALID)
            (void)gap_disconnect(hid_le_clean[i].handle);
    }
    hid_le_clean_n = 0;
}

static void hid_le_defer_clean(UWORD cid, hci_con_handle_t handle, BOOL drop_link)
{
    if (hid_le_clean_n >= HID_MAX_DEVS)
        return;
    hid_le_clean[hid_le_clean_n].cid = cid;
    hid_le_clean[hid_le_clean_n].handle = handle;
    hid_le_clean[hid_le_clean_n].drop_link = drop_link ? 1 : 0;
    hid_le_clean_n++;

    btstack_run_loop_remove_timer(&hid_le_clean_timer);
    btstack_run_loop_set_timer_handler(&hid_le_clean_timer, hid_le_clean_run);
    btstack_run_loop_set_timer(&hid_le_clean_timer, 0);
    btstack_run_loop_add_timer(&hid_le_clean_timer);
}

/* Failure seen inside a callback: report it, free our entry now, release the
   BTstack side a moment later. */
static void hid_le_fail(struct HidDev *d, BTErr err, const char *text)
{
    UWORD cid = d->cid;
    hci_con_handle_t h = d->con_handle;

    hid_error(d, err, text);
    hid_dev_free(d, err);
    hid_le_defer_clean(cid, h, TRUE);
}

static BTErr hid_le_start_hids(struct HidDev *d, hid_protocol_mode_t mode)
{
    uint16_t cid = 0;
    uint8_t st = hids_host_connect(d->con_handle, hid_le_packet, mode, &cid);

    if (st != ERROR_CODE_SUCCESS)
        return (st == ERROR_CODE_COMMAND_DISALLOWED) ? BTERR_BUSY : err_from_status(st);
    d->cid = cid;
    d->state = HDS_LE_HIDS;
    d->op = HOP_IDLE;
    hid_le_arm(d, HID_LE_HIDS_MS);
    return BT_OK;
}

/* DIS is over (or skipped): go on with the HID services. */
static void hid_le_after_dis(struct HidDev *d)
{
    BTErr err;

    btstack_run_loop_remove_timer(&d->op_timer);
    err = hid_le_start_hids(d, HID_PROTOCOL_MODE_REPORT);
    if (err != BT_OK)
        hid_le_fail(d, err, "HID service connect failed");
}

static void hid_le_timer(btstack_timer_source_t *t)
{
    struct HidDev *d = (struct HidDev *)btstack_run_loop_get_timer_context(t);
    uint16_t cid = 0;

    switch (d->state) {
    case HDS_LE_DIS:
        BT_LOG(BTLOG_DEBUG, BTMOD_HID, "%s: Device Information query timed out", bd_addr_to_str(d->addr));
        hid_le_after_dis(d);
        break;
    case HDS_LE_HIDS:
        if (d->op == HOP_CTRL) {
            /* Retry in boot protocol: the failed client is released here, not in the callback. */
            (void)hids_host_disconnect(d->cid);
            d->cid = 0;
            d->op = HOP_IDLE;
            if (hids_host_connect(d->con_handle, hid_le_packet, HID_PROTOCOL_MODE_BOOT, &cid) ==
                ERROR_CODE_SUCCESS) {
                d->cid = cid;
                hid_le_arm(d, HID_LE_HIDS_MS);
            } else {
                hid_le_fail(d, BTERR_UNSUPPORTED, "no usable HID service");
            }
            break;
        }
        hid_le_fail(d, BTERR_TIMEOUT, "HID service discovery timed out");
        break;
    default:
        break;
    }
}

/* ---- Device Information --------------------------------------------------- */

static void hid_le_dis_packet(UBYTE type, UWORD channel, UBYTE *p, UWORD size)
{
    struct HidDev *d;

    UNUSED(channel);
    if (type != HCI_EVENT_PACKET || size < 3 || p[0] != HCI_EVENT_GATTSERVICE_META)
        return;

    switch (p[2]) {
    case GATTSERVICE_SUBEVENT_DEVICE_INFORMATION_PNP_ID:
        d = hid_dev_by_handle(gattservice_subevent_device_information_pnp_id_get_con_handle(p));
        if (d == NULL || d->state != HDS_LE_DIS)
            return;
        if (gattservice_subevent_device_information_pnp_id_get_att_status(p) == ATT_ERROR_SUCCESS) {
            d->vid = gattservice_subevent_device_information_pnp_id_get_vendor_id(p);
            d->pid = gattservice_subevent_device_information_pnp_id_get_product_id(p);
            d->version = gattservice_subevent_device_information_pnp_id_get_product_version(p);
            d->id_known = 1;
        }
        break;
    case GATTSERVICE_SUBEVENT_DEVICE_INFORMATION_DONE:
        d = hid_dev_by_handle(gattservice_subevent_device_information_done_get_con_handle(p));
        if (d != NULL && d->state == HDS_LE_DIS) {
            if (!d->id_known && gattservice_subevent_device_information_done_get_att_status(p) == ATT_ERROR_SUCCESS)
                d->no_id = 1;            /* asked and answered: not again next time */
            hid_le_after_dis(d);
        }
        break;
    default:
        break;
    }
}

/* ---- HID services ---------------------------------------------------------- */

static void hid_le_connected(struct HidDev *d, UBYTE status, UBYTE protocol, UBYTE n)
{
    UBYTE i;

    if (status != ERROR_CODE_SUCCESS) {
        if (status == ERROR_CODE_UNSUPPORTED_FEATURE_OR_PARAMETER_VALUE &&
            d->protocol == HID_PROTOCOL_MODE_REPORT) {
            /* Boot keyboards and mice have no report map: try boot protocol once. */
            d->protocol = HID_PROTOCOL_MODE_BOOT;
            d->op = HOP_CTRL;
            hid_le_arm(d, 0);
            return;
        }
        hid_le_fail(d, BTERR_UNSUPPORTED, "no usable HID service");
        return;
    }

    if (n < 1)
        n = 1;
    if (n > HID_MAX_SERVICES)
        n = HID_MAX_SERVICES;
    d->n_services = n;
    d->kinds = 0;
    for (i = 0; i < n; i++) {
        const UBYTE *desc = hids_host_descriptor_storage_get_descriptor_data(d->cid, i);
        UWORD len = hids_host_descriptor_storage_get_descriptor_len(d->cid, i);

        memset(&d->caps[i], 0, sizeof d->caps[i]);
        if (desc != NULL && len != 0 && hid_desc_analyse(desc, len, &d->caps[i]) == BT_OK)
            d->kinds |= d->caps[i].kinds;
    }
    if (d->kinds == 0) {
        hid_le_fail(d, BTERR_UNSUPPORTED, "no usable HID service");
        return;
    }
    d->protocol = protocol;
    btstack_run_loop_remove_timer(&d->op_timer);
    hid_quirk_identify(d);
    hid_quirk_setup(d);
}

static void hid_le_packet(UBYTE type, UWORD channel, UBYTE *p, UWORD size)
{
    struct HidDev *d;

    UNUSED(type);                        /* reports come with another packet type */
    UNUSED(channel);
    if (size < 5 || p[0] != HCI_EVENT_GATTSERVICE_META)
        return;

    d = hid_dev_by_cid(HID_TR_LE, little_endian_read_16(p, 3));
    if (d == NULL)
        return;

    switch (p[2]) {
    case GATTSERVICE_SUBEVENT_HID_SERVICE_CONNECTED:
        if (d->state == HDS_LE_HIDS && d->op == HOP_IDLE)
            hid_le_connected(d, gattservice_subevent_hid_service_connected_get_status(p),
                             gattservice_subevent_hid_service_connected_get_protocol_mode(p),
                             gattservice_subevent_hid_service_connected_get_num_instances(p));
        break;
    case GATTSERVICE_SUBEVENT_HID_REPORT: {
        const UBYTE *rep = gattservice_subevent_hid_report_get_report(p);
        UWORD len = gattservice_subevent_hid_report_get_report_len(p);
        UBYTE svc = gattservice_subevent_hid_report_get_service_index(p);

        if (d->state != HDS_READY || svc >= d->n_services || len == 0)
            break;
        /* hids_host inserted the report ID; without IDs in the descriptor it is not wanted. */
        if (!d->caps[svc].uses_ids) {
            rep++;
            len--;
        }
        if (len != 0)
            hid_report_input(d, svc, rep, len);
        break;
    }
    case GATTSERVICE_SUBEVENT_HID_REPORT_WRITTEN:
        hid_out_le_written(d);
        break;
    case GATTSERVICE_SUBEVENT_HID_SERVICE_DISCONNECTED:
        hid_dev_free(d, BT_OK);
        break;
    default:
        break;
    }
}

/* ---- interface -------------------------------------------------------------- */

void hid_le_init(void)
{
    hid_le_clean_n = 0;
    hids_host_init(hid_le_desc, sizeof hid_le_desc);
    device_information_service_client_init();
}

void hid_le_deinit(void)
{
    btstack_run_loop_remove_timer(&hid_le_clean_timer);
    hid_le_clean_n = 0;
    hids_host_deinit();
    device_information_service_client_deinit();
}

BTErr hid_le_attach(const bd_addr_t addr, UBYTE addr_type, hci_con_handle_t h)
{
    struct HidDev *d = hid_dev_alloc(addr, addr_type, HID_TR_LE);
    BTErr err;

    if (d == NULL)
        return BTERR_LIMIT;
    d->con_handle = h;

    if (!d->id_known && !d->no_id &&
        device_information_service_client_query(h, hid_le_dis_packet) == ERROR_CODE_SUCCESS) {
        d->state = HDS_LE_DIS;
        hid_le_arm(d, HID_LE_DIS_MS);
        return BT_OK;
    }
    err = hid_le_start_hids(d, HID_PROTOCOL_MODE_REPORT);
    if (err != BT_OK) {
        btstack_run_loop_remove_timer(&d->op_timer);
        memset(d, 0, sizeof *d);         /* the core gets the error from our return */
        return err;
    }
    return BT_OK;
}

/* Called from core (not from a hids callback): safe to release the client now. */
void hid_le_disconnect(struct HidDev *d)
{
    UWORD cid = d->cid;
    hci_con_handle_t h = d->con_handle;

    d->state = HDS_CLOSING;              /* reported as DISCONNECTED, not as a failed connect */
    if (cid != 0)
        (void)hids_host_disconnect(cid);
    if (h != HCI_CON_HANDLE_INVALID)
        (void)gap_disconnect(h);
    hid_dev_free(d, BT_OK);
}
