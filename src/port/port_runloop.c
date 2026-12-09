/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

/*
 * BTstack port, package P2: run loop on Exec signals, timer.device, the
 * millisecond time source, the synchronous delay and the extra signal
 * sources of the other packages.
 */

#include "device/dispatch.h"
#include "common/libc_min.h"
#include "hw/hw.h"

#include <proto/exec.h>
#include <proto/timer.h>
#include <devices/timer.h>

#include "btstack_config.h"
#include "btstack_util.h"
#include "btstack_linked_list.h"
#include "port_internal.h"

static struct Task         *bt_task;
static BYTE                 wake_bit = -1;
static struct MsgPort      *tmr_port, *dly_port;
static struct timerequest  *tmr_req, *dly_req;
static BOOL                 tmr_armed;
static ULONG                tmr_deadline;
static ULONG                eclock_freq;
static struct EClockVal     eclock_start;
static volatile UBYTE       exit_req, poll_req, stop_req;
static BOOL                 stop_noted;
static btstack_linked_list_t foreign_callbacks;

static struct {
    ULONG mask;
    void (*handler)(ULONG sigs);
} sources[PORT_MAX_SIGNAL_SOURCES];
static UBYTE n_sources;

#define WAKE_MASK()  (1UL << wake_bit)
#define TMR_MASK()   (1UL << tmr_port->mp_SigBit)

/* ---- time ---------------------------------------------------------------- */

ULONG port_time_ms(void)
{
    struct EClockVal now;
    unsigned long long ticks;

    if (eclock_freq == 0)
        return 0;
    ReadEClock(&now);
    ticks = (((unsigned long long)now.ev_hi << 32) | now.ev_lo)
          - (((unsigned long long)eclock_start.ev_hi << 32) | eclock_start.ev_lo);
    return (ULONG)(ticks * 1000ULL / eclock_freq);
}

struct Task *port_bt_task(void)
{
    return bt_task;
}

BOOL port_is_bt_task(void)
{
    return bt_task != NULL && FindTask(NULL) == bt_task;
}

void port_delay_ms(ULONG ms)
{
    if (dly_req == NULL || ms == 0)
        return;
    if (ms > 1000)
        ms = 1000;
    dly_req->tr_node.io_Command = TR_ADDREQUEST;
    dly_req->tr_time.tv_secs = ms / 1000;
    dly_req->tr_time.tv_micro = (ms % 1000) * 1000;
    DoIO((struct IORequest *)dly_req);
}

/* ---- timer.device -------------------------------------------------------- */

static void rl_rearm(void)
{
    ULONG now = port_time_ms();
    LONG next = btstack_run_loop_base_get_time_until_timeout(now);
    ULONG deadline;

    if (next < 0)
        return;
    deadline = now + (ULONG)next;
    if (tmr_armed) {
        if (btstack_time_delta(deadline, tmr_deadline) >= 0)
            return;
        AbortIO((struct IORequest *)tmr_req);
        WaitIO((struct IORequest *)tmr_req);
        tmr_armed = FALSE;
    }
    tmr_req->tr_node.io_Command = TR_ADDREQUEST;
    tmr_req->tr_time.tv_secs = (ULONG)next / 1000;
    tmr_req->tr_time.tv_micro = ((ULONG)next % 1000) * 1000;
    if (tmr_req->tr_time.tv_secs == 0 && tmr_req->tr_time.tv_micro == 0)
        tmr_req->tr_time.tv_micro = 1;
    SendIO((struct IORequest *)tmr_req);
    tmr_armed = TRUE;
    tmr_deadline = deadline;
}

static void rl_timer_fired(void)
{
    if (GetMsg(tmr_port) != NULL) {
        LONG late = btstack_time_delta(port_time_ms(), tmr_deadline);

        tmr_armed = FALSE;
        if (late > 0 && (ULONG)late > port_info.timer_late_max_ms)
            port_info.timer_late_max_ms = (ULONG)late;
    }
}

/* ---- the btstack_run_loop_t ---------------------------------------------- */

static void rl_set_timer(btstack_timer_source_t *ts, uint32_t timeout_in_ms)
{
    ts->timeout = port_time_ms() + timeout_in_ms + 1;
}

static void rl_add_timer(btstack_timer_source_t *ts)
{
    btstack_run_loop_base_add_timer(ts);
    rl_rearm();
}

static void rl_poll_from_irq(void)
{
    poll_req = 1;
    if (bt_task != NULL)
        Signal(bt_task, WAKE_MASK());
}

static void rl_execute_on_main_thread(btstack_context_callback_registration_t *reg)
{
    if (port_is_bt_task()) {
        btstack_run_loop_base_add_callback(reg);
        return;
    }
    Disable();
    btstack_linked_list_add_tail(&foreign_callbacks, (btstack_linked_item_t *)reg);
    Enable();
    port_runloop_wake();
}

static uint32_t rl_get_time_ms(void)
{
    return (uint32_t)port_time_ms();
}

static void rl_trigger_exit(void)
{
    exit_req = 1;
}

static const btstack_run_loop_t port_run_loop = {
    &btstack_run_loop_base_init,
    &btstack_run_loop_base_add_data_source,
    &btstack_run_loop_base_remove_data_source,
    &btstack_run_loop_base_enable_data_source_callbacks,
    &btstack_run_loop_base_disable_data_source_callbacks,
    &rl_set_timer,
    &rl_add_timer,
    &btstack_run_loop_base_remove_timer,
    &port_runloop_execute,
    &btstack_run_loop_base_dump_timer,
    &rl_get_time_ms,
    &rl_poll_from_irq,
    &rl_execute_on_main_thread,
    &rl_trigger_exit,
};

const btstack_run_loop_t *port_runloop_instance(void)
{
    return &port_run_loop;
}

/* ---- open / close -------------------------------------------------------- */

BTErr port_runloop_open(void)
{
    if (TimerBase == NULL)
        return BTERR_NOTREADY;

    bt_task = FindTask(NULL);
    wake_bit = AllocSignal(-1);
    if (wake_bit < 0)
        goto fail;
    tmr_port = CreateMsgPort();
    dly_port = CreateMsgPort();
    if (tmr_port == NULL || dly_port == NULL)
        goto fail;
    tmr_req = (struct timerequest *)CreateIORequest(tmr_port, sizeof(struct timerequest));
    dly_req = (struct timerequest *)CreateIORequest(dly_port, sizeof(struct timerequest));
    if (tmr_req == NULL || dly_req == NULL)
        goto fail;
    if (OpenDevice((CONST_STRPTR)TIMERNAME, UNIT_MICROHZ, (struct IORequest *)tmr_req, 0) != 0) {
        tmr_req->tr_node.io_Device = NULL;
        goto fail;
    }
    if (OpenDevice((CONST_STRPTR)TIMERNAME, UNIT_MICROHZ, (struct IORequest *)dly_req, 0) != 0) {
        dly_req->tr_node.io_Device = NULL;
        goto fail;
    }
    eclock_freq = ReadEClock(&eclock_start);
    if (eclock_freq == 0)
        goto fail;

    tmr_armed = FALSE;
    exit_req = poll_req = stop_req = 0;
    stop_noted = FALSE;
    foreign_callbacks = NULL;
    n_sources = 0;
    return BT_OK;

fail:
    port_runloop_close();
    return BTERR_NOMEM;
}

void port_runloop_close(void)
{
    if (tmr_req != NULL && tmr_req->tr_node.io_Device != NULL) {
        if (tmr_armed) {
            AbortIO((struct IORequest *)tmr_req);
            WaitIO((struct IORequest *)tmr_req);
        }
        CloseDevice((struct IORequest *)tmr_req);
    }
    tmr_armed = FALSE;
    if (dly_req != NULL && dly_req->tr_node.io_Device != NULL)
        CloseDevice((struct IORequest *)dly_req);
    if (tmr_req != NULL)
        DeleteIORequest((struct IORequest *)tmr_req);
    if (dly_req != NULL)
        DeleteIORequest((struct IORequest *)dly_req);
    if (tmr_port != NULL)
        DeleteMsgPort(tmr_port);
    if (dly_port != NULL)
        DeleteMsgPort(dly_port);
    tmr_req = dly_req = NULL;
    tmr_port = dly_port = NULL;
    if (wake_bit >= 0)
        FreeSignal(wake_bit);
    wake_bit = -1;
    eclock_freq = 0;
    bt_task = NULL;
    n_sources = 0;
}

/* ---- signal sources ------------------------------------------------------ */

BTErr port_add_signal_source(ULONG sigmask, void (*handler)(ULONG sigs))
{
    UBYTE i;

    if (sigmask == 0 || handler == NULL || wake_bit < 0)
        return BTERR_BADPARAM;
    if (sigmask & (WAKE_MASK() | TMR_MASK() | hw_signals()))
        return BTERR_BADPARAM;
    for (i = 0; i < n_sources; i++)
        if (sources[i].mask & sigmask)
            return BTERR_BADPARAM;
    if (n_sources >= PORT_MAX_SIGNAL_SOURCES)
        return BTERR_LIMIT;
    sources[n_sources].mask = sigmask;
    sources[n_sources].handler = handler;
    n_sources++;
    return BT_OK;
}

void port_remove_signal_source(ULONG sigmask)
{
    UBYTE i;

    for (i = 0; i < n_sources; i++) {
        if (sources[i].mask == sigmask) {
            for (; i + 1 < n_sources; i++)
                sources[i] = sources[i + 1];
            n_sources--;
            return;
        }
    }
}

static ULONG sources_mask(void)
{
    ULONG m = 0;
    UBYTE i;

    for (i = 0; i < n_sources; i++)
        m |= sources[i].mask;
    return m;
}

static void sources_dispatch(ULONG sigs)
{
    struct { ULONG mask; void (*handler)(ULONG); } snap[PORT_MAX_SIGNAL_SOURCES];
    UBYTE n = n_sources, i;

    for (i = 0; i < n; i++) {
        snap[i].mask = sources[i].mask;
        snap[i].handler = sources[i].handler;
    }
    for (i = 0; i < n; i++)
        if (sigs & snap[i].mask)
            snap[i].handler(sigs & snap[i].mask);
}

/* ---- the loops ----------------------------------------------------------- */

void port_runloop_wake(void)
{
    if (bt_task != NULL && wake_bit >= 0)
        Signal(bt_task, WAKE_MASK());
}

void port_runloop_request_exit(void)
{
    exit_req = 1;
}

void port_stop(void)
{
    stop_req = 1;
    port_runloop_wake();
}

static BOOL foreign_pending(void)
{
    BOOL p;

    Disable();
    p = !btstack_linked_list_empty(&foreign_callbacks);
    Enable();
    return p;
}

static void foreign_move(void)
{
    for (;;) {
        btstack_linked_item_t *it;

        Disable();
        it = btstack_linked_list_pop(&foreign_callbacks);
        Enable();
        if (it == NULL)
            break;
        btstack_run_loop_base_add_callback((btstack_context_callback_registration_t *)it);
    }
}

void port_runloop_execute(void)
{
    ULONG sigs = 0, mask;

    exit_req = 0;
    for (;;) {
        hw_service(sigs & hw_signals());
        if (sigs & sources_mask())
            sources_dispatch(sigs);
        if (sigs & TMR_MASK())
            rl_timer_fired();
        foreign_move();
        if (stop_req && !stop_noted) {
            stop_noted = TRUE;
            port_sup_stop_requested();
        }
        poll_req = 0;
        btstack_run_loop_base_process_timers(port_time_ms());
        btstack_run_loop_base_poll_data_sources();
        btstack_run_loop_base_execute_callbacks();
        if (exit_req)
            break;
        rl_rearm();
        mask = hw_signals() | WAKE_MASK() | TMR_MASK() | sources_mask();
        if (poll_req || foreign_pending())
            sigs = SetSignal(0, mask) & mask;
        else
            sigs = Wait(mask);
    }
}

void port_runloop_degraded(void)
{
    ULONG sigs, mask;

    if (tmr_armed) {
        AbortIO((struct IORequest *)tmr_req);
        WaitIO((struct IORequest *)tmr_req);
        tmr_armed = FALSE;
    }
    exit_req = 0;
    for (;;) {
        if (exit_req || stop_req)
            break;
        mask = WAKE_MASK() | sources_mask();
        sigs = Wait(mask);
        if (sigs & sources_mask())
            sources_dispatch(sigs);
    }
}
