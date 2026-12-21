/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

/*
 * P7's own commands (GETINFO, GETCONFIG, SETCONFIG, LOGREAD, WAITEVENT,
 * RESIDENT, POWER, SETNAME, SETSCAN, SNOOP, CMD_FLUSH) and the controller
 * state tracking from BTstack's HCI state events.
 */

#include <exec/types.h>
#include <proto/exec.h>

#include "bluetooth.h"
#include "btstack_defines.h"
#include "btstack_event.h"
#include "btstack_run_loop.h"
#include "hci.h"

#include "dev.h"
#include "libc_min.h"
#include "port/port.h"
#include "core/core.h"

static btstack_packet_callback_registration_t ctrl_hci_reg;
static btstack_timer_source_t ctrl_timer;
static BOOL ctrl_timer_on;

/* ---- controller state ---------------------------------------------------- */

UBYTE dev_ctrl_state(void)
{
    return DevBase->db_CtrlState;
}

static UBYTE map_hci_state(HCI_STATE s)
{
    switch (s) {
    case HCI_STATE_OFF:            return BTCTRL_OFF;
    case HCI_STATE_INITIALIZING:   return BTCTRL_INITIALIZING;
    case HCI_STATE_WORKING:        return BTCTRL_WORKING;
    case HCI_STATE_HALTING:        return BTCTRL_HALTING;
    case HCI_STATE_FALLING_ASLEEP:
    case HCI_STATE_SLEEPING:       return BTCTRL_SLEEPING;
    default:                       return BTCTRL_OFF;
    }
}

/* POWER requests wait in db_Held; io_Length = wanted state, iobt_Arg2 = deadline (ms). */
static void power_waiters(UBYTE state, BOOL timeout_check)
{
    struct DevBase *db = DevBase;
    struct MinNode *n, *next;
    ULONG now = port_time_ms();

    for (n = db->db_Held.mlh_Head; n->mln_Succ; n = next) {
        struct IOBTReq *io = DEV_HELD_REQ(n);
        BOOL want_on = io->iobt_Req.io_Length != 0;

        next = n->mln_Succ;
        if (io->iobt_Req.io_Command != BTCMD_POWER)
            continue;
        if (state == BTCTRL_WORKING && want_on) {
            dev_reply(io, BT_OK);
        } else if (state == BTCTRL_OFF && !want_on) {
            dev_reply(io, BT_OK);
        } else if (state == BTCTRL_OFF && want_on) {
            struct CoreInfo ci;

            core_get_info(&ci);
            if (ci.power == CORE_PWR_OFF || ci.power == CORE_PWR_FAILED)
                dev_reply(io, ci.last_error ? ci.last_error : BTERR_HWFAIL);
        } else if (state == BTCTRL_ERROR) {
            dev_reply(io, db->db_LastError ? db->db_LastError : BTERR_HWFAIL);
        } else if (timeout_check && (LONG)(now - io->iobt_Arg2) >= 0) {
            dev_reply(io, BTERR_TIMEOUT);
        }
    }
}

/* P7 T7.4: a missing firmware file is a failed start, not a silent run on the ROM
   firmware. The port tells it while the chip is being set up; the bring-up that ends
   in WORKING is then turned into BTCTRL_ERROR (the cause is in the log and in
   bi_LastError). A STOP and START after the file is back works without a reboot. */
static BOOL fw_missing;
static struct PortListener ctrl_port_listener;

static void ctrl_port_notify(UBYTE what, ULONG value)
{
    if (what == PORT_NOTE_FIRMWARE)
        fw_missing = (value == PORT_FW_MISSING);
}

static void ctrl_set_state(UBYTE state)
{
    struct DevBase *db = DevBase;

    if (state == BTCTRL_WORKING && fw_missing) {
        struct PortInfo pi;

        port_get_info(&pi);
        BT_LOG(BTLOG_ERROR, BTMOD_DEV, "no firmware %s.hcd in %s", pi.chip_name, BT_FIRMWARE_DIR);
        dev_report_fatal(BTMOD_DEV, BTERR_FIRMWARE, "Bluetooth chip firmware file missing");
        return;
    }
    if (db->db_CtrlState == state)
        return;
    db->db_CtrlState = state;
    if (state == BTCTRL_WORKING)
        db->db_LastError = BT_OK;
    BT_LOG(BTLOG_INFO, BTMOD_DEV, "controller state %s",
           state == BTCTRL_OFF ? "off" : state == BTCTRL_INITIALIZING ? "initializing" :
           state == BTCTRL_WORKING ? "working" : state == BTCTRL_HALTING ? "halting" :
           state == BTCTRL_SLEEPING ? "sleeping" : "error");
    /* WORKING: the gate and the POWER waiters wait for core, whose handler
       runs after this one (registration order) and has not set power ON yet;
       core calls ctrl_core_working() when it has. */
    if (state != BTCTRL_WORKING) {
        dispatch_gate_run(state);
        power_waiters(state, FALSE);
    }
    info_refresh();
    dev_post_state();
}

void ctrl_core_working(void)
{
    if (DevBase->db_CtrlState != BTCTRL_WORKING)
        return;                         /* ERROR (firmware missing): the gate was failed already */
    dispatch_gate_run(BTCTRL_WORKING);
    power_waiters(BTCTRL_WORKING, FALSE);
    info_refresh();
}

static void ctrl_hci_handler(uint8_t type, uint16_t ch, uint8_t *packet, uint16_t size)
{
    UNUSED(ch);
    UNUSED(size);
    if (type != HCI_EVENT_PACKET)
        return;
    switch (hci_event_packet_get_type(packet)) {
    case BTSTACK_EVENT_STATE: {
        HCI_STATE s = (HCI_STATE)btstack_event_state_get_state(packet);

        ctrl_set_state(map_hci_state(s));
        if (s == HCI_STATE_OFF && DevBase->db_StopPhase == DSP_HCI_OFF)
            port_stop();
        break;
    }
    case HCI_EVENT_HARDWARE_ERROR:
        /* recovery belongs to P2 and P3; the counters come from P2 */
        BT_LOG(BTLOG_WARN, BTMOD_DEV, "HCI hardware error 0x%02x",
               (unsigned)hci_event_hardware_error_get_hardware_code(packet));
        break;
    default:
        break;
    }
}

static void ctrl_info_timer(btstack_timer_source_t *t)
{
    info_refresh();
    power_waiters(DevBase->db_CtrlState, TRUE);
    btstack_run_loop_set_timer(t, BT_INFO_PERIOD_MS);
    btstack_run_loop_add_timer(t);
}

BTErr ctrl_init(void)
{
    /* hci_init() (port_init) clears BTstack's handler list at every start of the
       stack, so the registration is repeated; adding it twice is harmless. */
    ctrl_hci_reg.callback = &ctrl_hci_handler;
    hci_add_event_handler(&ctrl_hci_reg);
    DevBase->db_CtrlState = BTCTRL_OFF;
    fw_missing = FALSE;
    ctrl_port_listener.notify = ctrl_port_notify;
    port_add_listener(&ctrl_port_listener);
    btstack_run_loop_set_timer_handler(&ctrl_timer, &ctrl_info_timer);
    btstack_run_loop_set_timer(&ctrl_timer, BT_INFO_PERIOD_MS);
    btstack_run_loop_add_timer(&ctrl_timer);
    ctrl_timer_on = TRUE;
    return BT_OK;
}

void ctrl_shutdown(void)
{
    port_remove_listener(&ctrl_port_listener);
    if (ctrl_timer_on) {
        btstack_run_loop_remove_timer(&ctrl_timer);
        ctrl_timer_on = FALSE;
    }
}

void ctrl_config_changed(void)
{
    /* The log level is applied by cfg_set() in the caller's context; every
       other setting belongs to the packages' own hooks. */
    log_set_level(cfg_get()->bc_LogLevel);
}

void dev_report_fatal(UBYTE module, BTErr err, const char *text)
{
    struct DevBase *db = DevBase;

    db->db_LastError = err;
    BT_LOG(BTLOG_ERROR, module, "fatal: %s (%s)", text, err_name(err));
    if (db->db_CtrlState != BTCTRL_ERROR) {
        db->db_CtrlState = BTCTRL_ERROR;
        dispatch_gate_run(BTCTRL_ERROR);
        power_waiters(BTCTRL_ERROR, FALSE);
    }
    info_refresh();
    dev_post_state();
    {
        struct BTEvent ev;

        dev_event_init(&ev, BTEV_ERROR);
        ev.be_Status = (WORD)(err & 0xFFFF);
        ev.be_Detail = err;
        ev.be_U.Error.Module = module;
        ev.be_U.Error.Level = BTLOG_ERROR;
        strncpy(ev.be_U.Error.Text, text, sizeof(ev.be_U.Error.Text) - 1);
        dev_post_event(&ev);
    }
}

/* ---- handlers ------------------------------------------------------------ */

static LONG cmd_getinfo(struct IOBTReq *io)
{
    ULONG len = io->iobt_Req.io_Length;

    if (!io->iobt_Req.io_Data && len)
        return BTERR_BADPARAM;
    info_copy(io->iobt_Req.io_Data, len);
    io->iobt_Req.io_Actual = len > sizeof(struct BTInfo) ? sizeof(struct BTInfo) : len;
    return BT_OK;
}

static LONG cmd_getconfig(struct IOBTReq *io)
{
    struct BTConfig c;
    ULONG len = io->iobt_Req.io_Length;
    BTErr err;

    if (!io->iobt_Req.io_Data && len)
        return BTERR_BADPARAM;
    err = cfg_get_for_client(&c, io->iobt_Arg1 & (BTCFGF_DEFAULTS | BTCFGF_SAVED));
    if (err != BT_OK)
        return err;
    if (len > sizeof(c))
        len = sizeof(c);
    memcpy(io->iobt_Req.io_Data, &c, len);
    io->iobt_Req.io_Actual = len;
    return BT_OK;
}

static LONG cmd_setconfig(struct IOBTReq *io)
{
    const struct BTConfig *in = io->iobt_Req.io_Data;
    ULONG clamped = 0;
    BTErr err;

    if (!in || io->iobt_Req.io_Length < sizeof(struct BTConfig))
        return BTERR_BADLENGTH;
    if (in->bc_Version != BTCONFIG_VERSION || in->bc_Size != sizeof(struct BTConfig))
        return BTERR_BADPARAM;
    err = cfg_set(in, io->iobt_Arg1 & (BTCFGF_USE | BTCFGF_SAVE), &clamped);
    io->iobt_Req.io_Actual = clamped;
    return err;
}

static LONG cmd_logread(struct IOBTReq *io)
{
    ULONG next, lost;

    if (!io->iobt_Req.io_Data && io->iobt_Req.io_Length)
        return BTERR_BADPARAM;
    io->iobt_Req.io_Actual = log_read_text(io->iobt_Req.io_Offset, io->iobt_Req.io_Data,
                                           io->iobt_Req.io_Length, &next, &lost);
    io->iobt_Arg1 = next;
    io->iobt_Arg2 = lost;
    return BT_OK;
}

static LONG cmd_resident(struct IOBTReq *io)
{
    /* Back half on the BT task. Length 1: the inits are done once the task
       reads its port. Length 0: stop. */
    if (io->iobt_Req.io_Length != 0)
        return BT_OK;
    task_stop_request(io);
    return DEV_HELD;
}

static void abort_resident(struct IOBTReq *io)
{
    UNUSED(io);     /* a stop cannot be aborted; the request ends with the stop */
}

/* Declared in P2's port_internal.h; the debug RESET command (NOPARK) needs it. */
void port_uart_set_park(BOOL enable);

static LONG cmd_power(struct IOBTReq *io)
{
    struct DevBase *db = DevBase;
    BOOL want = io->iobt_Req.io_Length != 0;
    BTErr err;

    if (io->iobt_Req.io_Length == BT_POWER_RESET) {
        /* debug command C:BoingTooth RESET [NOPARK] (P2 R7.8) */
        if (db->db_CtrlState != BTCTRL_WORKING)
            return BTERR_NOTREADY;
        if (io->iobt_Arg1 & BT_POWERF_NOPARK)
            port_uart_set_park(FALSE);
        port_force_recovery();
        return BT_OK;
    }

    if (want && db->db_CtrlState == BTCTRL_WORKING)
        return BT_OK;
    if (!want && db->db_CtrlState == BTCTRL_OFF)
        return BT_OK;
    err = core_power(want);
    if (err == BTERR_BUSY &&
        ((want && db->db_CtrlState == BTCTRL_INITIALIZING) ||
         (!want && db->db_CtrlState == BTCTRL_HALTING)))
        err = BT_OK;
    if (err != BT_OK)
        return err;
    if (want && db->db_CtrlState == BTCTRL_WORKING)
        return BT_OK;
    if (!want && db->db_CtrlState == BTCTRL_OFF)
        return BT_OK;
    io->iobt_Arg2 = port_time_ms() + BT_POWER_TIMEOUT_MS;
    return DEV_HELD;
}

static void abort_power(struct IOBTReq *io)
{
    /* the power change itself goes on */
    dev_reply(io, BTERR_ABORTED);
}

static LONG cmd_setname(struct IOBTReq *io)
{
    char name[BT_NAME_LEN];
    const char *src = io->iobt_Req.io_Data;

    if (!src)
        return BTERR_BADPARAM;
    strncpy(name, src, sizeof(name) - 1);
    name[sizeof(name) - 1] = 0;
    return core_set_name((CONST_STRPTR)name);
}

static LONG cmd_setscan(struct IOBTReq *io)
{
    if (io->iobt_Req.io_Length > BTSCAN_VISIBLE)
        return BTERR_BADPARAM;
    return core_set_scan((UBYTE)io->iobt_Req.io_Length, io->iobt_Arg1);
}

static LONG cmd_snoop(struct IOBTReq *io)
{
    BOOL on = io->iobt_Req.io_Length != 0;
    struct PortInfo pi;
    BTErr err;

    if (io->iobt_Req.io_Data) {
        const char *path = io->iobt_Req.io_Data;

        if (strlen(path) >= sizeof(((struct BTConfig *)0)->bc_SnoopFile))
            return BTERR_BADPARAM;
        cfg_set_snoop_file((CONST_STRPTR)path);
        err = port_set_snoop_path(path);
        if (err != BT_OK)
            return err;
    } else {
        err = port_set_snoop_path(cfg_get()->bc_SnoopFile);
        if (err != BT_OK)
            return err;
    }
    port_snoop(on);
    port_get_info(&pi);
    io->iobt_Req.io_Actual = pi.snoop_on;
    if (on && !pi.snoop_on)
        return BTERR_FILE;
    return BT_OK;
}

static LONG cmd_flush(struct IOBTReq *io)
{
    dispatch_flush_opener(io->iobt_Private, BTERR_ABORTED);
    return BT_OK;
}

const struct DevHandler dev_ctrl_handlers[] = {
    { CMD_FLUSH,         DHF_ANY,                cmd_flush,      NULL },
    { BTCMD_GETINFO,     DHF_QUICK | DHF_ANY,    cmd_getinfo,    NULL },
    { BTCMD_POWER,       0,                      cmd_power,      abort_power },
    { BTCMD_SETNAME,     DHF_READY,              cmd_setname,    NULL },
    { BTCMD_SETSCAN,     DHF_READY,              cmd_setscan,    NULL },
    { BTCMD_GETCONFIG,   DHF_QUICK | DHF_ANY,    cmd_getconfig,  NULL },
    { BTCMD_SETCONFIG,   DHF_QUICK | DHF_ANY,    cmd_setconfig,  NULL },
    { BTCMD_RESIDENT,    DHF_ANY,                cmd_resident,   abort_resident },
    { BTCMD_WAITEVENT,   DHF_ANY,                evq_cmd_waitevent, evq_abort_wait },
    { BTCMD_LOGREAD,     DHF_QUICK | DHF_ANY,    cmd_logread,    NULL },
    { BTCMD_SNOOP,       0,                      cmd_snoop,      NULL },
    { 0, 0, NULL, NULL }
};

/* BeginIO front half of BTCMD_RESIDENT: caller context, under Forbid. */
void ctrl_resident_front(struct IOBTReq *io)
{
    struct DevBase *db = DevBase;
    BOOL queue = FALSE;
    BTErr err = BT_OK;
    struct DevOpener *caller = io->iobt_Private;
    BOOL caller_strong = caller && !(caller->o_Flags & DOF_WEAK);

    if (io->iobt_Req.io_Length == 1) {
        db->db_Resident = 1;
        switch (db->db_RunState) {
        case BTRUN_RUNNING:
            break;
        case BTRUN_STOPPED:
        case BTRUN_FAILED:
            if (dev_stack_start(db))
                queue = TRUE;
            else
                err = db->db_LastError ? db->db_LastError : BTERR_NOMEM;
            break;
        case BTRUN_STOPPING:
            db->db_Restart = 1;
            queue = TRUE;
            break;
        default:
            queue = TRUE;
            break;
        }
    } else {
        db->db_Resident = 0;
        if (db->db_RunState == BTRUN_STOPPED || db->db_RunState == BTRUN_FAILED) {
            err = BT_OK;
        } else if (db->db_Strong - (caller_strong ? 1 : 0) > 0 &&
                   !(io->iobt_Arg1 & BTRESF_FORCE)) {
            err = BTERR_INUSE;
        } else if (db->db_RunState == BTRUN_STOPPING) {
            err = BT_OK;
        } else {
            queue = TRUE;
        }
    }

    if (queue) {
        io->iobt_Req.io_Flags &= ~IOF_QUICK;
        io->iobt_Internal = (io->iobt_Internal & ~(ULONG)IOBTI_STATE_MASK) | IOBTS_QUEUED;
        PutMsg(&db->db_Port, &io->iobt_Req.io_Message);
        return;
    }
    io->iobt_BTError = err;
    io->iobt_Req.io_Error = err_to_ioerr(err);
    if (!(io->iobt_Req.io_Flags & IOF_QUICK))
        ReplyMsg(&io->iobt_Req.io_Message);
}
