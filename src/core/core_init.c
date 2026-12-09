/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#include "btstack_config.h"
#include "core_int.h"
#include <proto/exec.h>
#include "btstack_util.h"
#include "btstack_event.h"
#include "btstack_tlv.h"
#include "l2cap.h"
#include "classic/sdp_server.h"
#include "classic/sdp_client.h"
#include "classic/rfcomm.h"
#include "classic/btstack_link_key_db_tlv.h"
#include "ble/sm.h"
#include "ble/le_device_db_tlv.h"
#include "ble/gatt_client.h"
#include "ble/att_server.h"
#include "port/port.h"
#include "device/cfg.h"

/*
 * core_init.c: BTstack layer setup, GAP defaults, the power state machine,
 * event fan-out, scan mode, local name and the info snapshot.
 *
 * Everything runs on the BT task except core_get_info().
 */

#define LOCAL_NAME_DEFAULT   "Amiga"
#define POWER_RETRY_POLL_MS  500
#define SCAN_WINDOW_MAX_S    3600

struct CoreState core_state;

/* ---- static ATT database ------------------------------------------------------------- */
/* The Amiga is an LE central: the database only has to exist for BTstack's ATT
   server. GAP service (device name, appearance) and an empty GATT service.
   Entry: size, flags (read), handle, UUID16, value; all little endian. */
static const uint8_t att_db[] = {
    0x01,                                                                       /* ATT_DB_VERSION */
    0x0A, 0x00, 0x02, 0x00, 0x01, 0x00, 0x00, 0x28, 0x00, 0x18,                 /* 1: primary service GAP */
    0x0D, 0x00, 0x02, 0x00, 0x02, 0x00, 0x03, 0x28, 0x02, 0x03, 0x00, 0x00, 0x2A, /* 2: characteristic: device name */
    0x0D, 0x00, 0x02, 0x00, 0x03, 0x00, 0x00, 0x2A, 'A', 'm', 'i', 'g', 'a',   /* 3: value */
    0x0D, 0x00, 0x02, 0x00, 0x04, 0x00, 0x03, 0x28, 0x02, 0x05, 0x00, 0x01, 0x2A, /* 4: characteristic: appearance */
    0x0A, 0x00, 0x02, 0x00, 0x05, 0x00, 0x01, 0x2A, 0x80, 0x00,                 /* 5: value (generic computer) */
    0x0A, 0x00, 0x02, 0x00, 0x06, 0x00, 0x00, 0x28, 0x01, 0x18,                 /* 6: primary service GATT */
    0x00, 0x00                                                                  /* end */
};

/* ---- state -------------------------------------------------------------------------------- */

static struct CoreInfo info_buf[2];
static volatile UBYTE  info_idx;
static bd_addr_t       local_addr;

static BOOL records_loaded;
static BOOL retry_wait;
static btstack_timer_source_t load_timer;
static struct PortListener port_listener;

static char  cfg_name[CORE_NAME_LEN];
static UBYTE cfg_scan;
static UWORD cfg_visible;

#define EV_STATUS(e)   ((WORD)(BTERR_IS_HCI(e) ? (e) : err_to_ioerr(e)))

static void core_hci_handler(uint8_t type, uint16_t ch, uint8_t *pkt, uint16_t size);
static void core_sm_handler(uint8_t type, uint16_t ch, uint8_t *pkt, uint16_t size);
static void power_timer_cb(btstack_timer_source_t *t);
static void start_power_on(UBYTE attempt);
static void begin_halt(UBYTE newstate, BTErr why);

/* ---- info snapshot -------------------------------------------------------------------------- */

void core_info_update(void)
{
    UBYTE next = (UBYTE)(info_idx ^ 1);
    struct CoreInfo *i = &info_buf[next];

    memset(i, 0, sizeof(*i));
    i->power = core_state.power;
    i->scan_mode = core_state.power == CORE_PWR_ON ? core_state.scan_mode : BTSCAN_OFF;
    i->num_links = core_link_count();
    i->num_paired = (UBYTE)core_rec_count();
    i->discovering = core_disc_active();
    i->pairing = core_pair_active();
    i->last_error = core_state.last_error;
    memcpy(i->local_addr, local_addr, 6);
    core_utf8_to_latin1(i->local_name, sizeof(i->local_name), core_state.local_name_utf8, CORE_NAME_LEN);

    Forbid();
    info_idx = next;
    Permit();
}

void core_get_info(struct CoreInfo *out)
{
    Forbid();
    memcpy(out, &info_buf[info_idx], sizeof(*out));
    Permit();
}

void core_state_changed(void)
{
    core_info_update();
    dev_post_state();
}

BOOL core_is_powered(void)
{
    return core_state.power == CORE_PWR_ON;
}

BOOL core_pairable(void)
{
    return core_state.power == CORE_PWR_ON && core_state.scan_mode == BTSCAN_VISIBLE;
}

/* ---- scan mode and name ------------------------------------------------------------------------ */

static void scan_window_expired(btstack_timer_source_t *t)
{
    UNUSED(t);
    if (core_state.scan_mode == BTSCAN_VISIBLE) {
        core_state.scan_mode = BTSCAN_CONNECTABLE;
        core_scan_apply();
        core_state_changed();
    }
}

void core_scan_apply(void)
{
    core_timer_stop(&core_state.scan_timer);
    if (core_state.power != CORE_PWR_ON)
        return;
    gap_connectable_control(core_state.scan_mode != BTSCAN_OFF);
    gap_discoverable_control(core_state.scan_mode == BTSCAN_VISIBLE);
    if (core_state.scan_mode == BTSCAN_VISIBLE && core_state.visible_s)
        core_timer_start(&core_state.scan_timer, core_state.visible_s * 1000, scan_window_expired, NULL);
}

BTErr core_set_scan(UBYTE mode, ULONG timeout_s)
{
    if (mode > BTSCAN_VISIBLE)
        return BTERR_BADPARAM;
    if (timeout_s > SCAN_WINDOW_MAX_S)
        timeout_s = SCAN_WINDOW_MAX_S;
    core_state.scan_mode = mode;
    core_state.visible_s = timeout_s;
    core_scan_apply();
    core_state_changed();
    return BT_OK;
}

BTErr core_set_name(CONST_STRPTR latin1)
{
    ULONG n;

    if (!latin1)
        return BTERR_BADPARAM;
    n = strlen((const char *)latin1);
    if (n == 0 || n > CORE_NAME_LEN - 1)
        return BTERR_BADPARAM;
    core_latin1_to_utf8(core_state.local_name_utf8, sizeof(core_state.local_name_utf8), (const char *)latin1);
    gap_set_local_name(core_state.local_name_utf8);        /* BTstack keeps the pointer: the buffer is static */
    core_info_update();
    return BT_OK;
}

/* ---- GAP defaults -------------------------------------------------------------------------------- */

static void apply_gap_defaults(void)
{
    le_connection_parameter_range_t range;

    /* classic */
    gap_set_class_of_device(0x000104UL);
    gap_ssp_set_enable(1);
    gap_ssp_set_io_capability(SSP_IO_CAPABILITY_DISPLAY_YES_NO);
    gap_ssp_set_authentication_requirement(SSP_IO_AUTHREQ_MITM_PROTECTION_REQUIRED_GENERAL_BONDING);
    gap_ssp_set_auto_accept(0);
    gap_secure_connections_enable(true);
    gap_set_secure_connections_only_mode(false);
    gap_set_security_mode(GAP_SECURITY_MODE_4);
    gap_set_security_level(LEVEL_2);
    gap_set_bondable_mode(1);
    gap_set_required_encryption_key_size(16);
    gap_set_default_link_policy_settings(LM_LINK_POLICY_ENABLE_ROLE_SWITCH | LM_LINK_POLICY_ENABLE_SNIFF_MODE);
    hci_set_master_slave_policy(HCI_ROLE_MASTER);
    gap_set_allow_role_switch(true);
    gap_set_link_supervision_timeout(0x1F40);
    gap_set_page_timeout(0x2000);
    gap_set_page_scan_activity(0x0200, 0x0012);
    gap_set_page_scan_type(PAGE_SCAN_MODE_INTERLACED);
    gap_inquiry_set_scan_activity(0x0800, 0x0012);
    hci_set_inquiry_mode(INQUIRY_MODE_RSSI_AND_EIR);

    /* LE security manager and GATT client */
    sm_set_io_capabilities(IO_CAPABILITY_KEYBOARD_DISPLAY);
    sm_set_authentication_requirements(SM_AUTHREQ_BONDING | SM_AUTHREQ_MITM_PROTECTION | SM_AUTHREQ_SECURE_CONNECTION);
    sm_set_secure_connections_only_mode(false);         /* sm_init() defaults to SC-only */
    sm_set_encryption_key_size_range(7, 16);
    gatt_client_set_required_security_level(LEVEL_2);

    /* LE discovery and connection */
    gap_set_scan_params(1, 0x0060, 0x0030, 0);
    gap_set_scan_duplicate_filter(false);
    gap_set_connection_parameters(0x0100, 0x0030, 8, 16, 4, 300, 0, 0);
    range.le_conn_interval_min = 6;
    range.le_conn_interval_max = 800;
    range.le_conn_latency_min = 0;
    range.le_conn_latency_max = 499;
    range.le_supervision_timeout_min = 10;
    range.le_supervision_timeout_max = 3200;
    gap_set_connection_parameter_range(&range);

    gap_set_local_name(core_state.local_name_utf8);
}

/* ---- power state machine ----------------------------------------------------------------------------- */

static void enter_failed(BTErr err, const char *text, BOOL btstack_ok)
{
    if (btstack_ok) {
        core_timer_stop(&core_state.power_timer);
        core_timer_stop(&core_state.scan_timer);
    }
    core_state.power = CORE_PWR_FAILED;
    core_state.last_error = err;
    retry_wait = FALSE;
    core_info_update();
    dev_report_fatal(BTMOD_CORE, err, text);
}

static void start_power_on(UBYTE attempt)
{
    core_state.power = CORE_PWR_STARTING;
    core_state.power_attempt = attempt;
    core_state.last_error = 0;
    retry_wait = FALSE;
    core_timer_start(&core_state.power_timer, CORE_POWER_ON_WD_MS, power_timer_cb, NULL);
    hci_power_control(HCI_POWER_ON);
    core_state_changed();
}

static void startup_failed(BTErr err)
{
    core_timer_stop(&core_state.power_timer);
    hci_power_control(HCI_POWER_OFF);
    if (core_state.power_attempt == 0 && !core_state.shutting_down) {
        CORE_LOG(BTLOG_WARN, "controller start failed (%ld), retrying", (long)err);
        retry_wait = TRUE;
        core_timer_start(&core_state.power_timer, CORE_POWER_RETRY_MS, power_timer_cb, NULL);
        return;
    }
    enter_failed(err, "controller did not start", TRUE);
}

static void on_working(void)
{
    if (!records_loaded) {
        records_loaded = TRUE;
        if (core_store_load() != BT_OK)
            CORE_LOG(BTLOG_INFO, "no device file: starting without records");
    }
    core_timer_stop(&core_state.power_timer);
    core_state.power = CORE_PWR_ON;
    core_state.power_attempt = 0;
    core_state.last_error = 0;
    gap_local_bd_addr(local_addr);

    core_rec_reconcile();
    core_scan_apply();
    core_prof_power(TRUE);
    core_conn_power_on();
    core_state_changed();
    CORE_LOG(BTLOG_INFO, "controller up");
}

static void on_off(void)
{
    BOOL restart = core_state.power == CORE_PWR_RECOVERING && !core_state.shutting_down;

    core_timer_stop(&core_state.power_timer);
    core_disc_cleanup();
    if (restart) {
        start_power_on(0);
        return;
    }
    if (core_state.power != CORE_PWR_FAILED)
        core_state.power = CORE_PWR_OFF;
    core_state_changed();
}

/* STOPPING or RECOVERING: abort everything, flush, HCI off. */
static void begin_halt(UBYTE newstate, BTErr why)
{
    BOOL was_up = core_state.power == CORE_PWR_ON;

    core_timer_stop(&core_state.scan_timer);
    core_timer_stop(&core_state.power_timer);
    retry_wait = FALSE;
    core_disc_stop(why);
    core_pair_abort(why);
    core_conn_power_off();
    if (was_up)
        core_prof_power(FALSE);
    core_store_flush();
    core_state.power = newstate;

    if (hci_get_state() == HCI_STATE_OFF) {
        on_off();
        return;
    }
    hci_power_control(HCI_POWER_OFF);
    core_timer_start(&core_state.power_timer, CORE_POWER_OFF_WD_MS, power_timer_cb, NULL);
    core_state_changed();
}

void core_power_off(BTErr why)
{
    if (core_state.power == CORE_PWR_OFF || core_state.power == CORE_PWR_FAILED ||
        core_state.power == CORE_PWR_STOPPING)
        return;
    begin_halt(CORE_PWR_STOPPING, why);
}

BTErr core_power(BOOL on)
{
    if (on) {
        port_clear_failure();
        switch (core_state.power) {
        case CORE_PWR_ON:
        case CORE_PWR_STARTING:
        case CORE_PWR_RECOVERING:
            return BT_OK;
        case CORE_PWR_STOPPING:
            return BTERR_BUSY;
        default:
            start_power_on(0);
            return BT_OK;
        }
    }
    switch (core_state.power) {
    case CORE_PWR_OFF:
    case CORE_PWR_FAILED:
    case CORE_PWR_STOPPING:
        return BT_OK;
    default:
        begin_halt(CORE_PWR_STOPPING, BTERR_ABORTED);
        return BT_OK;
    }
}

static void power_timer_cb(btstack_timer_source_t *t)
{
    UNUSED(t);
    switch (core_state.power) {
    case CORE_PWR_STARTING:
        if (retry_wait) {
            retry_wait = FALSE;
            if (hci_get_state() != HCI_STATE_OFF) {
                retry_wait = TRUE;
                core_timer_start(&core_state.power_timer, POWER_RETRY_POLL_MS, power_timer_cb, NULL);
                return;
            }
            start_power_on(1);
        } else {
            startup_failed(BTERR_TIMEOUT);
        }
        break;
    case CORE_PWR_STOPPING:
    case CORE_PWR_RECOVERING:
        CORE_LOG(BTLOG_WARN, "power-off did not finish, forcing");
        hci_power_control(HCI_POWER_OFF);
        on_off();
        break;
    default:
        break;
    }
}

/* Counts a recovery; FALSE when the limit of CORE_HWERR_MAX per window is exceeded. */
static BOOL recovery_allowed(void)
{
    ULONG now = core_now_ms();

    if (core_state.hwerr_count == 0 || now - core_state.hwerr_window_ms > CORE_HWERR_WINDOW_MS) {
        core_state.hwerr_count = 0;
        core_state.hwerr_window_ms = now;
    }
    return ++core_state.hwerr_count <= CORE_HWERR_MAX;
}

static void recover(BTErr err, const char *what, UBYTE code)
{
    if (core_state.shutting_down || core_state.power == CORE_PWR_OFF || core_state.power == CORE_PWR_FAILED ||
        core_state.power == CORE_PWR_STOPPING || core_state.power == CORE_PWR_RECOVERING)
        return;
    if (!recovery_allowed()) {
        begin_halt(CORE_PWR_STOPPING, BTERR_ABORTED);
        enter_failed(err, "controller failed repeatedly", TRUE);
        return;
    }
    dev_post_error(BTMOD_CORE, err, "%s 0x%02x: restarting the controller", what, (unsigned)code);
    begin_halt(CORE_PWR_RECOVERING, BTERR_ABORTED);
}

void core_on_hw_error(uint8_t code)
{
    if (core_state.power == CORE_PWR_STARTING) {
        /* During bring-up it is noise from a controller that was reset or got
           bytes at the wrong rate (recovery parks it at 115200 first). BTstack
           resends HCI_Reset, which resynchronises it; a controller that really
           does not work ends in the port's command or init timeout. */
        CORE_LOG(BTLOG_WARN, "hardware error 0x%02x during start: ignored", (unsigned)code);
        return;
    }
    recover(BTERR_HWFAIL, "hardware error", code);
}

void core_on_port_fault(UBYTE fault, UBYTE code)
{
    switch (fault) {
    case PORT_FAULT_ASSERT:
        if (core_state.power != CORE_PWR_FAILED)
            enter_failed(BTERR_INTERNAL, "BTstack assertion", FALSE);   /* no BTstack call is allowed any more */
        break;
    case PORT_FAULT_HW_ERROR:
        break;                                          /* counted by P2, handled by core_on_hw_error() */
    case PORT_FAULT_NONE:
        break;
    default:
        if (core_state.power == CORE_PWR_STARTING)
            startup_failed(BTERR_TIMEOUT);
        else
            recover(BTERR_HWFAIL, "controller fault", code);
        break;
    }
}

static void port_note(UBYTE what, ULONG value)
{
    if (what != PORT_NOTE_STATE)
        return;
    if (value == PORT_STATE_FATAL) {
        if (core_state.power != CORE_PWR_FAILED)
            enter_failed(BTERR_INTERNAL, "BTstack assertion", FALSE);
    } else if (value == PORT_STATE_GAVEUP && core_state.power != CORE_PWR_FAILED &&
               core_state.power != CORE_PWR_OFF) {
        enter_failed(BTERR_HWFAIL, "controller gave up", FALSE);
    }
}

/* ---- events ------------------------------------------------------------------------------------------- */

static void on_state_event(uint8_t state)
{
    if (state == HCI_STATE_WORKING) {
        if (core_state.power == CORE_PWR_STARTING && !retry_wait)
            on_working();
        return;
    }
    if (state != HCI_STATE_OFF)
        return;
    switch (core_state.power) {
    case CORE_PWR_STOPPING:
    case CORE_PWR_RECOVERING:
        on_off();
        break;
    case CORE_PWR_ON:                                   /* went down by itself */
        recover(BTERR_HWFAIL, "controller stopped", 0);
        break;
    default:
        break;
    }
}

static void core_hci_handler(uint8_t type, uint16_t ch, uint8_t *pkt, uint16_t size)
{
    UNUSED(ch);

    if (type != HCI_EVENT_PACKET)
        return;
    switch (hci_event_packet_get_type(pkt)) {
    case BTSTACK_EVENT_STATE:
        on_state_event(btstack_event_state_get_state(pkt));
        break;
    case BTSTACK_EVENT_POWERON_FAILED:
        if (core_state.power == CORE_PWR_STARTING && !retry_wait)
            startup_failed(BTERR_HWFAIL);
        break;
    case BTSTACK_EVENT_SCAN_MODE_CHANGED:
        core_info_update();
        break;
    default:
        break;
    }
    core_disc_on_event(pkt, size);
    core_pair_on_event(pkt, size);
    core_conn_on_event(pkt, size);
    core_prof_on_event(pkt, size);
}

static void core_sm_handler(uint8_t type, uint16_t ch, uint8_t *pkt, uint16_t size)
{
    UNUSED(ch);

    if (type != HCI_EVENT_PACKET)
        return;
    core_pair_on_sm_event(pkt, size);
    core_conn_on_sm_event(pkt, size);
}

/* ---- init, shutdown, configuration ---------------------------------------------------------------------- */

static void load_cb(btstack_timer_source_t *t)
{
    UNUSED(t);
    if (!records_loaded) {                  /* first pass of the run loop: every package has registered its profiles */
        records_loaded = TRUE;
        if (core_store_load() != BT_OK)
            CORE_LOG(BTLOG_INFO, "no device file: starting without records");
        core_info_update();
    }
}

static void take_config(void)
{
    const struct BTConfig *c = cfg_get();

    core_state.auto_reconnect = c->bc_AutoReconnect ? 1 : 0;
    core_state.pairing_mode = c->bc_PairingMode;
    core_state.legacy_pin = c->bc_LegacyPin ? 1 : 0;
}

BTErr core_init(void)
{
    const btstack_tlv_t *tlv = NULL;
    void *tlv_ctx = NULL;
    const struct BTConfig *c;

    btstack_tlv_get_instance(&tlv, &tlv_ctx);
    if (!tlv)
        return BTERR_NOTREADY;

    c = cfg_get();
    take_config();
    strncpy(cfg_name, c->bc_Name, sizeof(cfg_name) - 1);
    cfg_name[sizeof(cfg_name) - 1] = 0;
    cfg_scan = c->bc_ScanMode;
    cfg_visible = c->bc_VisibleTimeout;
    core_state.scan_mode = cfg_scan > BTSCAN_VISIBLE ? BTSCAN_CONNECTABLE : cfg_scan;
    core_state.visible_s = cfg_visible > SCAN_WINDOW_MAX_S ? SCAN_WINDOW_MAX_S : cfg_visible;
    if (cfg_name[0])
        core_latin1_to_utf8(core_state.local_name_utf8, sizeof(core_state.local_name_utf8), cfg_name);
    else
        strcpy(core_state.local_name_utf8, LOCAL_NAME_DEFAULT);

    /* shared layers: the LE device DB must be configured before sm_init(), and L2CAP before both */
    le_device_db_tlv_configure(tlv, tlv_ctx);
    hci_set_link_key_db(btstack_link_key_db_tlv_get_instance(tlv, tlv_ctx));
    /* The device stays loaded across STOP/START, and the *_init functions do not clear the
       services registered by the previous run (PSM / RFCOMM channel "already registered"). */
    att_server_deinit();
    sm_deinit();
    sdp_client_deinit();
    rfcomm_deinit();
    sdp_deinit();
    l2cap_deinit();
    l2cap_init();
    sdp_init();
    core_prof_reset();
    rfcomm_init();
    sm_init();
    gatt_client_init();
    att_server_init(att_db, NULL, NULL);

    apply_gap_defaults();

    core_state.hci_cb.callback = &core_hci_handler;
    hci_add_event_handler(&core_state.hci_cb);
    core_state.sm_cb.callback = &core_sm_handler;
    sm_add_event_handler(&core_state.sm_cb);
    hci_set_hardware_error_callback(core_on_hw_error);
    port_set_fault_handler(core_on_port_fault);
    port_listener.notify = port_note;
    port_add_listener(&port_listener);

    core_conn_init();
    core_timer_start(&load_timer, 0, load_cb, NULL);
    core_info_update();

    start_power_on(0);
    return BT_OK;
}

void core_shutdown(void)
{
    if (core_state.shutting_down)
        return;
    core_state.shutting_down = 1;
    core_timer_stop(&load_timer);
    core_unpair_abort_all(BTERR_ABORTED);

    switch (core_state.power) {
    case CORE_PWR_ON:
    case CORE_PWR_STARTING:
    case CORE_PWR_RECOVERING:
        begin_halt(CORE_PWR_STOPPING, BTERR_ABORTED);
        break;
    case CORE_PWR_OFF:
        core_disc_stop(BTERR_ABORTED);
        core_pair_abort(BTERR_ABORTED);
        core_conn_power_off();
        core_store_flush();
        break;
    default:                                    /* STOPPING: already going down; FAILED: no BTstack calls */
        core_store_flush();
        break;
    }
}

void core_config_changed(void)
{
    const struct BTConfig *c = cfg_get();
    UBYTE old_reconnect = core_state.auto_reconnect;

    take_config();
    if (strncmp(c->bc_Name, cfg_name, sizeof(cfg_name)) != 0) {
        strncpy(cfg_name, c->bc_Name, sizeof(cfg_name) - 1);
        cfg_name[sizeof(cfg_name) - 1] = 0;
        if (cfg_name[0])
            core_set_name((CONST_STRPTR)cfg_name);
    }
    if (c->bc_ScanMode != cfg_scan || c->bc_VisibleTimeout != cfg_visible) {
        cfg_scan = c->bc_ScanMode;
        cfg_visible = c->bc_VisibleTimeout;
        core_set_scan(cfg_scan, cfg_visible);
    }
    if (old_reconnect != core_state.auto_reconnect)
        core_le_whitelist_restore();
}

void core_opener_gone(APTR opener)
{
    core_pair_agent_gone(opener);
}
