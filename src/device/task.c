/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

/*
 * The BT process: creation, start order, run, shutdown, restart.
 *
 * Start order on the task (DESIGN section 2): cfg_load, hw_set_policy,
 * hw_init, port_init, ctrl_init, core_init, hid_init, ser_init, aud_init,
 * port_add_signal_source, port_run. The module loop in dispatch.c does the
 * calls; this file owns the process around it.
 */

#include <exec/types.h>
#include <exec/execbase.h>
#include <dos/dos.h>
#include <dos/dostags.h>
#include <proto/exec.h>
#include <proto/dos.h>

#include "btstack_run_loop.h"

#include "dev.h"
#include "libc_min.h"
#include "port/port.h"
#include "core/core.h"

#define MAX_STOP_REQS  4

static struct IOBTReq *stop_extra[MAX_STOP_REQS];
static btstack_timer_source_t stop_timer;
static BOOL stop_timer_on;

/* ---- stack usage ---------------------------------------------------------- */

ULONG task_stack_used(void)
{
    struct Process *p = DevBase ? DevBase->db_Task : NULL;
    UBYTE *lo, *hi, *q;

    if (!p)
        return 0;
    lo = p->pr_Task.tc_SPLower;
    hi = p->pr_Task.tc_SPUpper;
    for (q = lo; q < hi && *q == BT_STACK_FILL; q++)
        ;
    return (ULONG)(hi - q);
}

static void paint_stack(void)
{
    struct Task *me = FindTask(NULL);
    UBYTE here;
    UBYTE *p = me->tc_SPLower;
    UBYTE *end = (UBYTE *)((ULONG)&here - 256);

    while (p < end)
        *p++ = BT_STACK_FILL;
}

/* ---- control ------------------------------------------------------------- */

void dev_ctl_signal(ULONG flags)
{
    struct DevBase *db = DevBase;
    struct Process *t;
    BYTE sig;

    Forbid();
    db->db_CtlFlags |= flags;
    t = db->db_Task;
    sig = db->db_CtlSig;
    Permit();
    if (t && sig >= 0)
        Signal(&t->pr_Task, 1UL << sig);
}

static void dev_on_port(ULONG sigs)
{
    UNUSED(sigs);
    dispatch_port();
}

static void dev_on_ctl(ULONG sigs)
{
    UNUSED(sigs);
    dispatch_ctl();
}

static void dev_on_break(ULONG sigs)
{
    UNUSED(sigs);
    BT_LOG(BTLOG_INFO, BTMOD_DEV, "stop requested by CTRL-C");
    task_stop_request(NULL);
}

/* ---- shutdown -------------------------------------------------------------- */

static void stop_timeout(btstack_timer_source_t *t)
{
    UNUSED(t);
    stop_timer_on = FALSE;
    BT_LOG(BTLOG_WARN, BTMOD_DEV, "HCI did not power off in %d ms", BT_STOP_TIMEOUT_MS);
    port_stop();
}

void task_stop_request(struct IOBTReq *stopreq)
{
    struct DevBase *db = DevBase;

    if (db->db_RunState == BTRUN_STOPPING) {
        int i;

        if (!stopreq)
            return;
        for (i = 0; i < MAX_STOP_REQS; i++) {
            if (!stop_extra[i]) {
                stop_extra[i] = stopreq;
                return;
            }
        }
        dev_reply(stopreq, BTERR_BUSY);
        return;
    }
    if (db->db_RunState != BTRUN_RUNNING) {
        if (stopreq)
            dev_reply(stopreq, BT_OK);
        return;
    }

    BT_LOG(BTLOG_INFO, BTMOD_DEV, "stopping");
    db->db_RunState = BTRUN_STOPPING;
    db->db_StopReq = stopreq;
    dev_post_state();
    dispatch_gate_run(BTCTRL_OFF);              /* gated requests: STOPPED */

    /* phase 1: the profile packages */
    db->db_StopPhase = DSP_PROFILES;
    modules_shutdown(DEVM_HID);

    /* phase 2: HCI power off (core), then the controller-state module */
    db->db_StopPhase = DSP_HCI_OFF;
    modules_shutdown(DEVM_DEV);
    if (db->db_CtrlState == BTCTRL_OFF || db->db_CtrlState == BTCTRL_ERROR) {
        port_stop();
        return;
    }
    btstack_run_loop_set_timer_handler(&stop_timer, &stop_timeout);
    btstack_run_loop_set_timer(&stop_timer, BT_STOP_TIMEOUT_MS);
    btstack_run_loop_add_timer(&stop_timer);
    stop_timer_on = TRUE;
}

/* ---- one run of the stack --------------------------------------------------- */

static BTErr stack_run_once(void)
{
    struct DevBase *db = DevBase;
    struct Process *me = db->db_Task;
    const struct BTConfig *cfg;
    const struct CfgStartOpts *so;
    BTErr err;
    int i;

    if (cfg_load() != BT_OK)
        BT_LOG(BTLOG_WARN, BTMOD_DEV, "settings: defaults used");
    cfg = cfg_get();
    SetTaskPri(&me->pr_Task, cfg->bc_TaskPri);
    log_set_level(cfg->bc_LogLevel);
    so = cfg_start_opts();

    db->db_ModUp = 0;
    db->db_ModFailed = 0;
    db->db_CtrlState = BTCTRL_OFF;
    db->db_StopPhase = DSP_NONE;
    db->db_StopReq = NULL;
    for (i = 0; i < MAX_STOP_REQS; i++)
        stop_extra[i] = NULL;
    BT_LOG(BTLOG_INFO, BTMOD_DEV, "%s starting", DEVICE_IDSTRING);

    err = modules_init();                       /* hw, port, ctrl, core, hid, ser, aud */
    if (err != BT_OK)
        return err;
    core_load_records();                        /* profiles are registered; before the first request */

    if (so->so_Flags & CSO_RESET)
        port_force_recovery();

    err = port_add_signal_source(1UL << db->db_Port.mp_SigBit, dev_on_port);
    if (err == BT_OK)
        err = port_add_signal_source(1UL << db->db_CtlSig, dev_on_ctl);
    if (err == BT_OK)
        err = port_add_signal_source(SIGBREAKF_CTRL_C, dev_on_break);
    if (err != BT_OK) {
        BT_LOG(BTLOG_ERROR, BTMOD_DEV, "run loop sources: %s", err_name(err));
        modules_shutdown(DEVM_HW);
        return err;
    }

    db->db_RunState = BTRUN_RUNNING;
    info_refresh();
    dev_post_state();
    dispatch_ctl();                             /* settings changed while starting */
    dispatch_port();                            /* requests that arrived while starting */

    port_run();

    /* stopped: close the transport and the hardware */
    if (stop_timer_on) {
        btstack_run_loop_remove_timer(&stop_timer);
        stop_timer_on = FALSE;
    }
    info_refresh();
    modules_shutdown(DEVM_HW);
    return BT_OK;
}

static void complete_stop_requests(void)
{
    struct DevBase *db = DevBase;
    int i;

    if (db->db_StopReq) {
        struct IOBTReq *r = db->db_StopReq;

        db->db_StopReq = NULL;
        dev_reply(r, BT_OK);
    }
    for (i = 0; i < MAX_STOP_REQS; i++) {
        if (stop_extra[i]) {
            struct IOBTReq *r = stop_extra[i];

            stop_extra[i] = NULL;
            dev_reply(r, BT_OK);
        }
    }
}

static void dev_task_entry(void)
{
    struct DevBase *db = DevBase;
    struct Task *me = FindTask(NULL);
    BTErr err = BT_OK;
    BYTE portsig, ctlsig;

    paint_stack();
    db->db_Task = (struct Process *)me;
    ctlsig = AllocSignal(-1);
    db->db_CtlSig = ctlsig;
    portsig = AllocSignal(-1);
    if (ctlsig < 0 || portsig < 0) {
        err = BTERR_NOMEM;
        db->db_LastError = err;
        db->db_RunState = BTRUN_FAILED;
        dispatch_fail_all(err);
    } else {
        Forbid();
        db->db_Port.mp_SigBit = (UBYTE)portsig;
        db->db_Port.mp_SigTask = me;
        db->db_Port.mp_Flags = PA_SIGNAL;
        if (!IsListEmpty(&db->db_Port.mp_MsgList))
            SetSignal(1UL << portsig, 1UL << portsig);
        Permit();

        for (;;) {
            err = stack_run_once();
            complete_stop_requests();
            if (err != BT_OK) {
                /* Logged first: from FAILED on, a caller may start the next process
                   (dev_stack_start), so nothing between here and the exit waits
                   before this run's requests are answered. */
                BT_LOG(BTLOG_ERROR, BTMOD_DEV, "start failed: %s", err_name(err));
                db->db_LastError = err;
                db->db_RunState = BTRUN_FAILED;
                dispatch_fail_all(err);
                break;
            }
            dispatch_fail_all(BTERR_STOPPED);
            Forbid();
            if (db->db_Restart && db->db_Strong > 0) {
                db->db_Restart = 0;
                db->db_RunState = BTRUN_STARTING;
                Permit();
                continue;
            }
            Permit();
            break;
        }
    }

    /* The exit is atomic with respect to Open/Close/Expunge: nothing runs from
       our segment after the return (DOS cleans the process up). Once the run
       state is FAILED, an opener or BTCMD_RESIDENT may already have started the
       next process (dev_stack_start): the shared state is then that process's,
       and this one frees only its own signals. */
    Forbid();
    if (portsig >= 0)
        FreeSignal(portsig);
    if (ctlsig >= 0)
        FreeSignal(ctlsig);
    if (db->db_Task == (struct Process *)me) {
        db->db_Restart = 0;
        db->db_Port.mp_Flags = PA_IGNORE;
        db->db_Port.mp_SigTask = NULL;
        db->db_CtlSig = -1;
        if (db->db_RunState != BTRUN_FAILED)
            db->db_RunState = BTRUN_STOPPED;
        db->db_CtrlState = BTCTRL_OFF;
        db->db_Info.bi_RunState = db->db_RunState;
        db->db_Task = NULL;
    }
}

BOOL dev_stack_start(struct DevBase *db)
{
    struct Process *p;

    /* Under Forbid until db_Task is set: the new process (priority 10) must not
       run, fail and exit before, or db_Task would point to a process that is gone
       and the caller's request would wait in a port nobody reads. */
    Forbid();
    db->db_RunState = BTRUN_STARTING;
    db->db_LastError = BT_OK;
    db->db_CtlSig = -1;
    p = CreateNewProcTags(NP_Entry, (ULONG)dev_task_entry,
                          NP_Name, (ULONG)BT_TASK_NAME,
                          NP_Priority, BT_TASK_PRI_DEFAULT,
                          NP_StackSize, BT_TASK_STACK,
                          NP_Input, 0, NP_Output, 0,
                          NP_CloseInput, FALSE, NP_CloseOutput, FALSE,
                          NP_CurrentDir, 0, NP_HomeDir, 0,
                          NP_CopyVars, FALSE,
                          NP_WindowPtr, (ULONG)-1,
                          NP_Cli, FALSE,
                          TAG_DONE);
    if (!p) {
        db->db_RunState = BTRUN_FAILED;
        db->db_LastError = BTERR_NOMEM;
        Permit();
        return FALSE;
    }
    db->db_Task = p;
    Permit();
    return TRUE;
}
