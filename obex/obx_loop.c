/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

/*
 * C:BTObex event loop (P8 section 5), shared by SERVE and the Shell commands.
 *
 * One Wait() on: the device reply port, the public port (SERVE), the
 * Workbench AppMessage port, the shared IDCMP port and requester signals, the
 * timer port and Ctrl-C. Timers are a list sorted by due time served by one
 * timer.device UNIT_VBLANK request (granularity 1/50 s).
 */

#include <exec/types.h>
#include <exec/io.h>
#include <exec/ports.h>
#include <exec/lists.h>
#include <devices/timer.h>
#include <dos/dos.h>
#include <proto/exec.h>

/* TimerBase is private to this file: only the inline stub of GetSysTime()
   is wanted from proto/timer.h, not its extern declaration. */
#define __NOLIBBASE__
#include <proto/timer.h>
#undef __NOLIBBASE__

#include "obex.h"
#include "libc_min.h"

#define TICK_US          20000UL     /* 1/50 s */
#define TICKS_PER_SEC    50UL
#define TIMERS_PER_PASS  64          /* guard against a timer that re-arms itself with 0 ms */

static struct Device *TimerBase;
static ULONG base_secs;              /* system time (s) at obx_loop_init() */
static ULONG armed_due;              /* tick at which the pending timer request fires */

static void minlist_init(struct MinList *l)
{
    l->mlh_Head = (struct MinNode *)&l->mlh_Tail;
    l->mlh_Tail = NULL;
    l->mlh_TailPred = (struct MinNode *)&l->mlh_Head;
}

/* TRUE when tick a is strictly earlier than tick b (wrap-safe). */
static BOOL tick_before(ULONG a, ULONG b)
{
    return (LONG)(a - b) < 0;
}

/* ---------------------------------------------------------------------- */
/* Init / exit                                                              */
/* ---------------------------------------------------------------------- */

BOOL obx_loop_init(void)
{
    struct timeval tv;

    minlist_init(&obx_g.timers);
    obx_g.ticks = 0;
    obx_g.timer_open = 0;
    obx_g.timer_busy = 0;

    obx_g.timerport = CreateMsgPort();
    if (!obx_g.timerport)
        return FALSE;
    obx_g.timereq = (struct timerequest *)CreateIORequest(obx_g.timerport, sizeof(struct timerequest));
    if (!obx_g.timereq) {
        DeleteMsgPort(obx_g.timerport);
        obx_g.timerport = NULL;
        return FALSE;
    }
    if (OpenDevice((STRPTR)TIMERNAME, UNIT_VBLANK, (struct IORequest *)obx_g.timereq, 0) != 0) {
        DeleteIORequest((struct IORequest *)obx_g.timereq);
        DeleteMsgPort(obx_g.timerport);
        obx_g.timereq = NULL;
        obx_g.timerport = NULL;
        return FALSE;
    }
    obx_g.timer_open = 1;
    TimerBase = (struct Device *)obx_g.timereq->tr_node.io_Device;
    GetSysTime(&tv);
    base_secs = tv.tv_secs;
    armed_due = 0;
    return TRUE;
}

void obx_loop_exit(void)
{
    if (obx_g.timer_open) {
        if (obx_g.timer_busy) {
            AbortIO((struct IORequest *)obx_g.timereq);
            WaitIO((struct IORequest *)obx_g.timereq);
            obx_g.timer_busy = 0;
        }
        CloseDevice((struct IORequest *)obx_g.timereq);
        obx_g.timer_open = 0;
    }
    if (obx_g.timereq) {
        DeleteIORequest((struct IORequest *)obx_g.timereq);
        obx_g.timereq = NULL;
    }
    if (obx_g.timerport) {
        DeleteMsgPort(obx_g.timerport);
        obx_g.timerport = NULL;
    }
    TimerBase = NULL;
    minlist_init(&obx_g.timers);
}

/* ---------------------------------------------------------------------- */
/* Timers                                                                   */
/* ---------------------------------------------------------------------- */

ULONG obx_ticks(void)
{
    struct timeval tv;

    if (!obx_g.timer_open)
        return obx_g.ticks;
    GetSysTime(&tv);
    obx_g.ticks = (tv.tv_secs - base_secs) * TICKS_PER_SEC + tv.tv_micro / TICK_US;
    return obx_g.ticks;
}

/* Makes sure the timer.device request fires no later than the first timer is
   due. A request that is already pending and fires early enough is left alone
   (a spurious wake-up is harmless, the loop re-checks the list). */
static void timer_rearm(void)
{
    struct ObxTimer *first;
    LONG d;

    if (!obx_g.timer_open)
        return;
    first = (struct ObxTimer *)obx_g.timers.mlh_Head;
    if (!first->node.mln_Succ)
        return;
    if (obx_g.timer_busy) {
        if (!tick_before(first->due_ticks, armed_due))
            return;
        AbortIO((struct IORequest *)obx_g.timereq);
        WaitIO((struct IORequest *)obx_g.timereq);
        obx_g.timer_busy = 0;
    }
    d = (LONG)(first->due_ticks - obx_ticks());
    if (d < 1)
        d = 1;
    obx_g.timereq->tr_node.io_Command = TR_ADDREQUEST;
    obx_g.timereq->tr_node.io_Flags = 0;
    obx_g.timereq->tr_time.tv_secs = (ULONG)d / TICKS_PER_SEC;
    obx_g.timereq->tr_time.tv_micro = ((ULONG)d % TICKS_PER_SEC) * TICK_US;
    armed_due = obx_g.ticks + (ULONG)d;
    SendIO((struct IORequest *)obx_g.timereq);
    obx_g.timer_busy = 1;
}

void obx_timer_init(struct ObxTimer *t, void (*fn)(APTR), APTR arg)
{
    t->due_ticks = 0;
    t->fn = fn;
    t->arg = arg;
    t->armed = 0;
    t->pad[0] = t->pad[1] = t->pad[2] = 0;
}

void obx_timer_stop(struct ObxTimer *t)
{
    if (t->armed) {
        Remove((struct Node *)&t->node);
        t->armed = 0;
    }
}

void obx_timer_set(struct ObxTimer *t, ULONG ms)
{
    ULONG due = obx_ticks() + (ms + (TICK_US / 1000 - 1)) / (TICK_US / 1000);
    struct MinNode *n;

    obx_timer_stop(t);
    t->due_ticks = due;
    n = obx_g.timers.mlh_Head;
    while (n->mln_Succ) {
        if (tick_before(due, ((struct ObxTimer *)n)->due_ticks))
            break;
        n = n->mln_Succ;
    }
    Insert((struct List *)&obx_g.timers, (struct Node *)&t->node, (struct Node *)n->mln_Pred);
    t->armed = 1;
    timer_rearm();
}

/* Calls every timer that is due. A timer is taken off the list before its
   callback runs, so the callback may set or stop any timer, itself included. */
static void timers_run(void)
{
    ULONG now = obx_ticks();
    UWORD n;

    for (n = 0; n < TIMERS_PER_PASS; n++) {
        struct ObxTimer *t = (struct ObxTimer *)obx_g.timers.mlh_Head;

        if (!t->node.mln_Succ || tick_before(now, t->due_ticks))
            break;
        Remove((struct Node *)&t->node);
        t->armed = 0;
        if (t->fn)
            t->fn(t->arg);
    }
}

/* ---------------------------------------------------------------------- */
/* The loop                                                                 */
/* ---------------------------------------------------------------------- */

static void timer_port_drain(void)
{
    if (!obx_g.timerport)
        return;
    while (GetMsg(obx_g.timerport))
        obx_g.timer_busy = 0;
}

static void pub_port_drain(void)
{
    struct ObxMsg *m;

    if (!obx_g.pubport)
        return;
    while ((m = (struct ObxMsg *)GetMsg(obx_g.pubport)) != NULL)
        obx_pub_message(m);
}

ULONG obx_loop_run(ULONG extra_sigs, BOOL (*idle)(void))
{
    ULONG ret = 0;

    for (;;) {
        ULONG mask, wbmask = 0, uimask = 0, sigs;

        timers_run();
        timer_rearm();
        if (obx_g.devport)
            obx_dev_dispatch();
        if (obx_g.quit)
            break;
        if (idle && !idle())
            break;

        mask = SIGBREAKF_CTRL_C | extra_sigs | obx_dev_sigmask();
        if (obx_g.pubport)
            mask |= 1UL << obx_g.pubport->mp_SigBit;
        if (obx_g.timerport)
            mask |= 1UL << obx_g.timerport->mp_SigBit;
        if (obx_g.appport) {
            wbmask = obx_wb_sigmask();
            mask |= wbmask;
        }
        if (obx_g.idcmp) {
            uimask = obx_ui_sigmask();
            mask |= uimask;
        }

        sigs = Wait(mask);

        /* Device replies first, then the public port, AppMessages,
           IntuiMessages and the requester, then the timers. */
        if (obx_g.devport)
            obx_dev_dispatch();
        pub_port_drain();
        if (obx_g.appport && (sigs & wbmask))
            obx_wb_handle();
        if (obx_g.idcmp && (sigs & uimask))
            obx_ui_handle();
        timer_port_drain();
        timers_run();
        timer_rearm();
        if (obx_g.devport)
            obx_dev_dispatch();

        if (sigs & SIGBREAKF_CTRL_C)
            ret |= SIGBREAKF_CTRL_C;
        ret |= sigs & extra_sigs;
        if (ret)
            break;
    }
    return ret;
}
