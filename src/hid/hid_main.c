/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

/*
 * P4 - HID package: init and shutdown, the device table, the profile
 * registration with the stack core (P3), identity and settings handling, and
 * the device-command table (BTCMD_PADREAD, BTCMD_PADPATCH).
 *
 * Two profiles are registered: "HID" (classic HID host, BTPROF_HID) and
 * "HOGP" (HID over GATT, BTPROF_HOGP). Everything runs on the BT task except
 * the quick-safe BTCMD_PADREAD.
 */

#include "hid.h"
#include "hid_int.h"
#include "common/libc_min.h"
#include "device/cfg.h"
#include "device/dispatch.h"
#include "input/inp.h"
#include "input/pad.h"
#include "btstack_util.h"
#include "classic/hid_host.h"
#include "gap.h"

struct HidDev hid_devs[HID_MAX_DEVS];

static BOOL hid_up;

static BTErr hid_prof_connect(const bd_addr_t addr, UBYTE addr_type, ULONG connf);
static void  hid_prof_disconnect(const bd_addr_t addr, UBYTE addr_type);
static void  hid_prof_unpairing(const bd_addr_t addr, UBYTE addr_type);
static void  hid_prof_removed(const bd_addr_t addr, UBYTE addr_type);
static void  hid_prof_power(BOOL on);
static BTErr hogp_prof_connect(const bd_addr_t addr, UBYTE addr_type, ULONG connf);
static void  hogp_prof_disconnect(const bd_addr_t addr, UBYTE addr_type);
static void  hogp_prof_unpairing(const bd_addr_t addr, UBYTE addr_type);
static void  hogp_prof_power(BOOL on);

static const UWORD hid_remote_uuids[]  = { 0x1124, 0 };    /* HID                */
static const UWORD hogp_remote_uuids[] = { 0x1812, 0 };    /* HID over GATT      */

const struct CoreProfile hid_profile = {
    "HID",                               /* name           */
    BTPROF_HID,                          /* mask           */
    CORE_PROF_F_HOST_RECONNECT | CORE_PROF_F_CONNECT_ON_INCOMING | CORE_PROF_F_DEVICE_SNIFF,
    CORE_TRANSPORT_CLASSIC,
    0,                                   /* priority       */
    0,                                   /* cod_service    */
    0,                                   /* sdp_record_size */
    0,                                   /* sdp_records    */
    0,                                   /* reserved       */
    hid_remote_uuids,
    NULL,                                /* create_sdp_record: a HID host publishes none */
    hid_prof_connect,
    hid_prof_disconnect,
    hid_prof_unpairing,
    hid_prof_removed,
    hid_prof_power
};

const struct CoreProfile hogp_profile = {
    "HOGP",
    BTPROF_HOGP,
    CORE_PROF_F_HOST_RECONNECT,
    CORE_TRANSPORT_LE,
    0,
    0,
    0,
    0,
    0,
    hogp_remote_uuids,
    NULL,
    hogp_prof_connect,
    hogp_prof_disconnect,
    hogp_prof_unpairing,
    hid_prof_removed,
    hogp_prof_power
};

const struct DevHandler hid_dev_handlers[] = {
    { BTCMD_PADREAD,  DHF_QUICK | DHF_ANY, pad_cmd_padread,  NULL },
    { BTCMD_PADPATCH, 0,                   pad_cmd_padpatch, NULL },
    { 0, 0, NULL, NULL }
};

/* ---- small helpers ------------------------------------------------------ */

static const struct CoreProfile *hid_profile_of(const struct HidDev *d)
{
    return (d->transport == HID_TR_LE) ? &hogp_profile : &hid_profile;
}

/* BTstack address type of the core -> BTADDR_* of the public structures. */
static UBYTE hid_api_type(UBYTE bd_type)
{
    switch (bd_type) {
    case BD_ADDR_TYPE_LE_PUBLIC:
    case BD_ADDR_TYPE_LE_PUBLIC_IDENTITY:
        return BTADDR_LE_PUBLIC;
    case BD_ADDR_TYPE_LE_RANDOM:
    case BD_ADDR_TYPE_LE_RANDOM_IDENTITY:
        return BTADDR_LE_RANDOM;
    default:
        return BTADDR_CLASSIC;
    }
}

static struct HidDev *hid_find(const bd_addr_t addr, UBYTE transport)
{
    UBYTE i;

    for (i = 0; i < HID_MAX_DEVS; i++) {
        struct HidDev *d = &hid_devs[i];

        if (d->state != HDS_FREE && d->transport == transport && bd_addr_cmp(d->addr, addr) == 0)
            return d;
    }
    return NULL;
}

static void hid_remove_timers(struct HidDev *d)
{
    btstack_run_loop_remove_timer(&d->op_timer);
    btstack_run_loop_remove_timer(&d->out_timer);
}

/* ---- device table ------------------------------------------------------- */

struct HidDev *hid_dev_alloc(const bd_addr_t addr, UBYTE addr_type, UBYTE transport)
{
    UBYTE i;

    for (i = 0; i < HID_MAX_DEVS; i++) {
        struct HidDev *d = &hid_devs[i];
        struct HidCacheRec rec;
        LONG v;

        if (d->state != HDS_FREE)
            continue;

        memset(d, 0, sizeof *d);
        d->state       = HDS_CONNECTING;
        d->transport   = transport;
        d->index       = i;
        bd_addr_copy(d->addr, addr);
        d->addr_type   = addr_type;
        d->protocol    = HID_PROTOCOL_MODE_REPORT;
        d->con_handle  = HCI_CON_HANDLE_INVALID;
        d->n_services  = 1;
        d->pad_slot    = -1;
        d->kbd_slot    = -1;
        d->mouse_slot  = -1;
        d->ds4_battery = 0xFF;
        d->last_battery = 0xFF;
        btstack_run_loop_set_timer_context(&d->op_timer, d);
        btstack_run_loop_set_timer_context(&d->out_timer, d);

        /* Identity cached by an earlier connection. */
        v = core_device_get_setting(addr, addr_type, HID_SET_HVID, 0);
        if (v != 0) {
            d->vid     = (UWORD)((ULONG)v >> 16);
            d->pid     = (UWORD)((ULONG)v & 0xFFFF);
            d->version = (UWORD)core_device_get_setting(addr, addr_type, HID_SET_HVER, 0);
            d->id_known = 1;
        }
        if (hid_cache_load(addr, addr_type, &rec)) {
            d->no_id = (rec.flags & HIDC_F_NO_ID) != 0;
            if (transport == HID_TR_CLASSIC && rec.desc_len != 0) {
                memcpy(hid_cl_known[i], rec.desc, rec.desc_len);
                d->known_len = rec.desc_len;
            }
        }
        hid_dev_load_config(d);
        return d;
    }
    return NULL;
}

struct HidDev *hid_dev_by_cid(UBYTE transport, UWORD cid)
{
    UBYTE i;

    for (i = 0; i < HID_MAX_DEVS; i++) {
        struct HidDev *d = &hid_devs[i];

        if (d->state != HDS_FREE && d->transport == transport && d->cid == cid && cid != 0)
            return d;
    }
    return NULL;
}

struct HidDev *hid_dev_by_addr(const bd_addr_t addr)
{
    UBYTE i;

    for (i = 0; i < HID_MAX_DEVS; i++) {
        struct HidDev *d = &hid_devs[i];

        if (d->state != HDS_FREE && bd_addr_cmp(d->addr, addr) == 0)
            return d;
    }
    return NULL;
}

struct HidDev *hid_dev_by_handle(hci_con_handle_t h)
{
    UBYTE i;

    if (h == HCI_CON_HANDLE_INVALID)
        return NULL;
    for (i = 0; i < HID_MAX_DEVS; i++) {
        struct HidDev *d = &hid_devs[i];

        if (d->state != HDS_FREE && d->con_handle == h)
            return d;
    }
    return NULL;
}

void hid_error(const struct HidDev *d, BTErr err, const char *text)
{
    dev_post_error(BTMOD_HID, err, "%s: %s", d != NULL ? bd_addr_to_str(d->addr) : "-", text);
}

void hid_battery(struct HidDev *d, UBYTE percent)
{
    struct BTEvent ev;

    if (percent == d->last_battery)
        return;
    d->last_battery = percent;

    dev_event_init(&ev, BTEV_BATTERY);
    dev_event_addr(&ev, d->addr, hid_api_type(d->addr_type));
    ev.be_Profile = (d->transport == HID_TR_LE) ? BTPROFB_HOGP : BTPROFB_HID;
    ev.be_U.Battery.Percent = percent;
    ev.be_U.Battery.Source  = BTBATT_HID;
    dev_post_event(&ev);
    core_device_set_battery(d->addr, d->addr_type, percent);
}

/* ---- per-device settings ------------------------------------------------ */

/* Opens the input slots that the device kinds and settings call for. Slots
   that are open stay as they are. */
static void hid_open_slots(struct HidDev *d)
{
    if (!(d->dflags & BTDCF_INPUT))
        return;

    if ((d->kinds & (HIDK_KEYBOARD | HIDK_CONSUMER)) && d->kbd_slot < 0) {
        d->kbd_slot = inp_kbd_open((d->dflags & BTDCF_SWAP_ALTGUI) != 0);
        if (d->kbd_slot == INP_KBD_NONE)
            hid_error(d, BTERR_LIMIT, "too many keyboards");
        else
            inp_kbd_set_reboot(d->kbd_slot, (d->dflags & BTDCF_REBOOT_KEYS) != 0);
    }
    if ((d->kinds & HIDK_MOUSE) && d->mouse_slot < 0) {
        d->mouse_slot = inp_mouse_open();
        if (d->mouse_slot == INP_MOUSE_NONE)
            hid_error(d, BTERR_LIMIT, "too many mice");
        else
            inp_mouse_set(d->mouse_slot, (d->dflags & BTDCF_SWAP_BUTTONS) != 0,
                          (d->dflags & BTDCF_INVERT_WHEEL) != 0, d->cfg_mouse_speed);
    }
    if ((d->kinds & HIDK_PAD) && d->pad_slot < 0 && d->cfg_pad_slot != BTPADSLOT_NEVER) {
        char name[32];
        UBYTE nb = 0, i;
        BOOL analog;

        for (i = 0; i < d->n_services; i++) {
            if (d->caps[i].n_buttons > nb)
                nb = d->caps[i].n_buttons;
        }
        if (d->quirk == HQ_DS4)
            nb = 14;
        analog = (d->quirk == HQ_DS4) || d->caps[0].axis[HAX_X].valid;
        if (!core_device_get_name(d->addr, d->addr_type, name, sizeof name))
            name[0] = '\0';

        d->pad_slot = pad_open(d->addr, d->vid, d->pid, (CONST_STRPTR)name,
                               (UBYTE)(d->layout + BTPADL_ANDROID), nb, analog,
                               (d->cfg_pad_slot > 0) ? (BYTE)(d->cfg_pad_slot - 1) : (BYTE)PAD_NONE);
        if (d->pad_slot == PAD_NONE)
            hid_error(d, BTERR_LIMIT, "no free gamepad slot");
    }
}

void hid_dev_load_config(struct HidDev *d)
{
    LONG v;
    UBYTE old_layout = d->layout;

    v = core_device_get_setting(d->addr, d->addr_type, CORE_SET_DCFL, -1);
    d->dflags = (v < 0) ? (UWORD)(BTDCF_INPUT | BTDCF_REBOOT_KEYS) : (UWORD)v;

    v = core_device_get_setting(d->addr, d->addr_type, CORE_SET_DCPS, 0);
    d->cfg_pad_slot = (v < -1 || v > BTPAD_SLOTS) ? (BYTE)0 : (BYTE)v;

    v = core_device_get_setting(d->addr, d->addr_type, CORE_SET_DCPM, 0);
    d->cfg_pad_layout = (v < 0 || v > BTPADL_DS) ? (UBYTE)0 : (UBYTE)v;

    v = core_device_get_setting(d->addr, d->addr_type, CORE_SET_DCMS, 0);
    d->cfg_mouse_speed = (v < 0 || v > 1000) ? (UWORD)0 : (UWORD)v;

    if (d->state != HDS_READY)
        return;

    /* Connected: apply at once. */
    if (!(d->dflags & BTDCF_INPUT)) {
        hid_report_release_all(d);
        return;
    }
    hid_open_slots(d);
    if (d->kbd_slot >= 0) {
        inp_kbd_set_swap(d->kbd_slot, (d->dflags & BTDCF_SWAP_ALTGUI) != 0);
        inp_kbd_set_reboot(d->kbd_slot, (d->dflags & BTDCF_REBOOT_KEYS) != 0);
    }
    if (d->mouse_slot >= 0)
        inp_mouse_set(d->mouse_slot, (d->dflags & BTDCF_SWAP_BUTTONS) != 0,
                      (d->dflags & BTDCF_INVERT_WHEEL) != 0, d->cfg_mouse_speed);
    if (d->pad_slot >= 0) {
        hid_quirk_identify(d);           /* layout override may have changed */
        if (d->layout != old_layout)
            pad_set_layout(d->pad_slot, (UBYTE)(d->layout + BTPADL_ANDROID));
    }
}

/* Keeps what the next connection can use, unless it came from there. */
static void hid_dev_remember(const struct HidDev *d)
{
    struct HidCacheRec rec;

    if (d->desc_own || !core_device_is_paired(d->addr, d->addr_type))
        return;
    memset(&rec, 0, sizeof rec);
    bd_addr_copy(rec.addr, d->addr);
    rec.addr_type = d->addr_type;
    if (d->no_id && !d->id_known)
        rec.flags = HIDC_F_NO_ID;
    if (d->transport == HID_TR_CLASSIC && d->protocol == HID_PROTOCOL_MODE_REPORT) {
        rec.desc = hid_descriptor_storage_get_descriptor_data(d->cid);
        rec.desc_len = hid_descriptor_storage_get_descriptor_len(d->cid);
        if (rec.desc == NULL || rec.desc_len > HIDC_DESC_MAX)
            rec.desc_len = 0;
    }
    if (rec.desc_len != 0 || rec.flags != 0)
        hid_cache_store(&rec);
}

void hid_dev_ready(struct HidDev *d)
{
    BOOL again = (d->connect_time != 0);  /* set up anew: the descriptor had changed */

    if (d->state == HDS_READY)
        return;

    /* Remember the identity so the next connection skips the query. */
    if (d->id_known) {
        LONG nv = (LONG)(((ULONG)d->vid << 16) | d->pid);

        if (core_device_get_setting(d->addr, d->addr_type, HID_SET_HVID, 0) != nv)
            (void)core_device_set_setting(d->addr, d->addr_type, HID_SET_HVID, nv);
        if (core_device_get_setting(d->addr, d->addr_type, HID_SET_HVER, 0) != (LONG)d->version)
            (void)core_device_set_setting(d->addr, d->addr_type, HID_SET_HVER, (LONG)d->version);
    }
    hid_dev_remember(d);

    d->state = HDS_READY;
    d->connect_time = btstack_run_loop_get_time_ms();
    if (d->connect_time == 0)
        d->connect_time = 1;

    hid_open_slots(d);

    if (d->transport == HID_TR_LE)
        core_device_add_profiles(d->addr, d->addr_type, BTPROF_HOGP);
    if (!again)
        core_profile_state(hid_profile_of(d), d->addr, d->addr_type, CORE_PSTATE_CONNECTED, 0);
    BT_LOG(BTLOG_INFO, BTMOD_HID, "%s ready: kinds 0x%x, %s, %04x:%04x%s",
           bd_addr_to_str(d->addr), (unsigned)d->kinds,
           d->transport == HID_TR_LE ? "LE" : "classic",
           (unsigned)d->vid, (unsigned)d->pid, d->desc_own ? ", stored descriptor" : "");

    if (d->kinds & HIDK_KEYBOARD)
        hid_out_request(d, HOUT_LED);    /* LED shows the current Caps Lock state */
}

void hid_dev_free(struct HidDev *d, BTErr reason)
{
    bd_addr_t addr;
    UBYTE type;
    const struct CoreProfile *prof = hid_profile_of(d);
    BOOL was_up = (d->connect_time != 0);
    BOOL closing = (d->state == HDS_CLOSING);

    hid_report_release_all(d);
    hid_out_cancel(d);
    hid_remove_timers(d);

    bd_addr_copy(addr, d->addr);
    type = d->addr_type;
    memset(d, 0, sizeof *d);             /* state HDS_FREE */

    if (was_up || (closing && reason == BT_OK))
        core_profile_state(prof, addr, type, CORE_PSTATE_DISCONNECTED, reason);
    else
        core_profile_state(prof, addr, type, CORE_PSTATE_FAILED,
                           reason != BT_OK ? reason : BTERR_CONNFAIL);
}

/* ---- profile callbacks -------------------------------------------------- */

static BTErr hid_prof_connect(const bd_addr_t addr, UBYTE addr_type, ULONG connf)
{
    struct HidDev *d;
    BTErr err;

    UNUSED(addr_type);

    /* A device that has connected to us by itself reconnects by itself: the
       core need not page it at power-on or after a link loss. */
    if ((connf & CORE_CONNF_RECONNECT) &&
        !(connf & (CORE_CONNF_USER | CORE_CONNF_PAIRED | CORE_CONNF_INCOMING)) &&
        core_device_get_setting(addr, BD_ADDR_TYPE_ACL, HID_SET_HINC, 0) != 0)
        return BTERR_UNSUPPORTED;

    d = hid_find(addr, HID_TR_CLASSIC);
    if (d != NULL) {
        if (d->state == HDS_READY)
            core_profile_state(&hid_profile, addr, BD_ADDR_TYPE_ACL, CORE_PSTATE_CONNECTED, 0);
        return BT_OK;                    /* in progress: the end is reported later */
    }
    err = hid_cl_connect(addr);
    if (err == BT_OK)
        core_profile_state(&hid_profile, addr, BD_ADDR_TYPE_ACL, CORE_PSTATE_CONNECTING, 0);
    return err;
}

static BTErr hogp_prof_connect(const bd_addr_t addr, UBYTE addr_type, ULONG connf)
{
    struct HidDev *d;
    hci_con_handle_t h;
    BTErr err;

    UNUSED(connf);

    d = hid_find(addr, HID_TR_LE);
    if (d != NULL) {
        if (d->state == HDS_READY)
            core_profile_state(&hogp_profile, addr, addr_type, CORE_PSTATE_CONNECTED, 0);
        return BT_OK;
    }
    h = core_link_handle(addr, addr_type);
    if (h == HCI_CON_HANDLE_INVALID)
        return BTERR_NOTCONNECTED;
    err = hid_le_attach(addr, addr_type, h);
    if (err == BT_OK)
        core_profile_state(&hogp_profile, addr, addr_type, CORE_PSTATE_CONNECTING, 0);
    return err;
}

static void hid_prof_disc(const struct CoreProfile *prof, const bd_addr_t addr, UBYTE addr_type,
                          UBYTE transport, BOOL unplug)
{
    struct HidDev *d = hid_find(addr, transport);

    if (d == NULL) {
        core_profile_state(prof, addr, addr_type, CORE_PSTATE_DISCONNECTED, 0);
        return;
    }
    if (transport == HID_TR_LE) {
        hid_le_disconnect(d);
    } else if (unplug) {
        hid_cl_unplug(d);
    } else {
        hid_cl_disconnect(d);
    }
}

static void hid_prof_disconnect(const bd_addr_t addr, UBYTE addr_type)
{
    hid_prof_disc(&hid_profile, addr, addr_type, HID_TR_CLASSIC, FALSE);
}

static void hid_prof_unpairing(const bd_addr_t addr, UBYTE addr_type)
{
    /* The bond is about to go: ask the device to forget us too. */
    hid_prof_disc(&hid_profile, addr, addr_type, HID_TR_CLASSIC, TRUE);
}

/* The record is gone, and the settings with the identity in it. */
static void hid_prof_removed(const bd_addr_t addr, UBYTE addr_type)
{
    UNUSED(addr_type);
    hid_cache_forget(addr);
}

static void hogp_prof_disconnect(const bd_addr_t addr, UBYTE addr_type)
{
    hid_prof_disc(&hogp_profile, addr, addr_type, HID_TR_LE, FALSE);
}

static void hogp_prof_unpairing(const bd_addr_t addr, UBYTE addr_type)
{
    hid_prof_disc(&hogp_profile, addr, addr_type, HID_TR_LE, TRUE);
}

/* The controller goes away: every link of the transport is gone. */
static void hid_drop_transport(UBYTE transport)
{
    UBYTE i;

    for (i = 0; i < HID_MAX_DEVS; i++) {
        struct HidDev *d = &hid_devs[i];

        if (d->state != HDS_FREE && d->transport == transport)
            hid_dev_free(d, BT_OK);
    }
}

static void hid_prof_power(BOOL on)
{
    if (!on)
        hid_drop_transport(HID_TR_CLASSIC);
}

static void hogp_prof_power(BOOL on)
{
    if (!on)
        hid_drop_transport(HID_TR_LE);
}

/* ---- package entry points ----------------------------------------------- */

BTErr hid_init(void)
{
    BTErr err;

    memset(hid_devs, 0, sizeof hid_devs);

    err = inp_init();
    if (err != BT_OK)
        return err;                      /* HID without injection is useless */

    err = pad_init();
    if (err != BT_OK)
        hid_error(NULL, err, "gamepad support unavailable");

    inp_set_caps_callback(hid_out_caps_changed);
    hid_config_changed();

    hid_cl_init();
    hid_le_init();

    err = core_register_profile(&hid_profile);
    if (err == BTERR_INUSE)
        err = BT_OK;                     /* registered by an earlier start */
    if (err == BT_OK) {
        err = core_register_profile(&hogp_profile);
        if (err == BTERR_INUSE)
            err = BT_OK;
    }
    if (err != BT_OK) {
        hid_cl_deinit();
        hid_le_deinit();
        pad_shutdown();
        inp_shutdown();
        return err;
    }

    hid_up = TRUE;
    return BT_OK;
}

void hid_shutdown(void)
{
    UBYTE i;

    if (!hid_up)
        return;

    for (i = 0; i < HID_MAX_DEVS; i++) {
        struct HidDev *d = &hid_devs[i];

        if (d->state == HDS_FREE)
            continue;
        hid_report_release_all(d);       /* nothing stays pressed */
        if (d->transport == HID_TR_LE) {
            hid_le_disconnect(d);        /* frees the entry */
        } else {
            hid_cl_disconnect(d);        /* no wait for the close event */
            hid_out_cancel(d);
            hid_remove_timers(d);
            memset(d, 0, sizeof *d);
        }
    }

    hid_cl_deinit();
    hid_le_deinit();
    inp_set_caps_callback(NULL);
    pad_shutdown();
    inp_shutdown();
    hid_up = FALSE;
}

void hid_config_changed(void)
{
    const struct BTConfig *c = cfg_get();
    UBYTE i;

    inp_set_mouse_speed(c->bc_MouseSpeed);
    inp_set_own_repeat(c->bc_KeyRepeat != 0);
    pad_config_changed();

    for (i = 0; i < HID_MAX_DEVS; i++) {
        if (hid_devs[i].state != HDS_FREE)
            hid_dev_load_config(&hid_devs[i]);
    }
}

BOOL hid_can_unload(void)
{
    return pad_can_unload();
}
