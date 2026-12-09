/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

/*
 * Time for the hardware layer: the free-running 1 MHz system timer for
 * busy waits and time stamps (any context), timer.device for delays that may
 * block a task, and the poll timer of the BT task (design section 11.9).
 * The timer.device base of the device (UNIT_ECLOCK) is not used: this file
 * opens its own UNIT_MICROHZ requests and needs no library base for them.
 */

#include <proto/exec.h>
#include <exec/memory.h>
#include <devices/timer.h>

#include "hw_private.h"

/* ---- System timer (any context) ---- */

ULONG hw_time_us(void)
{
    if (hw.plat.stimer_cpu == 0)
        return 0;

    return rd32le(HW_STIMER_REG(STIMER_CLO));
}

void hw_delay_us(ULONG us)
{
    ULONG start = hw_time_us();
    ULONG spin = 0;

    /* If the timer register is unavailable the loop is bounded by a count
       instead (about 100 ns per pass is a generous guess on a JIT). */
    while ((ULONG)(hw_time_us() - start) < us)
    {
        MMIO_BARRIER();
        if (hw.plat.stimer_cpu == 0 && ++spin > us * 10UL)
            break;
    }
}

/* ---- Blocking delay (any task) ---- */

BTErr hw_delay_ms(ULONG ms)
{
    struct MsgPort *port;
    struct timerequest *req;

    if (ms == 0)
        return BT_OK;

    port = CreateMsgPort();
    req = (port != NULL) ? (struct timerequest *)CreateIORequest(port, sizeof(struct timerequest)) : NULL;

    if (req != NULL && OpenDevice((CONST_STRPTR)TIMERNAME, UNIT_MICROHZ, (struct IORequest *)req, 0) == 0)
    {
        req->tr_node.io_Command = TR_ADDREQUEST;
        req->tr_time.tv_secs = ms / 1000UL;
        req->tr_time.tv_micro = (ms % 1000UL) * 1000UL;
        DoIO((struct IORequest *)req);
        CloseDevice((struct IORequest *)req);
    }
    else
    {
        /* No timer.device request: busy wait in short steps (never fails) */
        ULONG i;

        for (i = 0; i < ms; i++)
            hw_delay_us(1000);
    }

    if (req != NULL)
        DeleteIORequest((struct IORequest *)req);
    if (port != NULL)
        DeleteMsgPort(port);

    /* The delay itself was served either way */
    return BT_OK;
}

/* ---- Poll timer (BT task) ---- */

BOOL hw_timer_open(void)
{
    if (hw.tport != NULL)
        return TRUE;

    hw.tport = CreateMsgPort();
    if (hw.tport == NULL)
        return FALSE;

    hw.treq = (struct timerequest *)CreateIORequest(hw.tport, sizeof(struct timerequest));
    if (hw.treq == NULL)
    {
        DeleteMsgPort(hw.tport);
        hw.tport = NULL;
        return FALSE;
    }

    if (OpenDevice((CONST_STRPTR)TIMERNAME, UNIT_MICROHZ, (struct IORequest *)hw.treq, 0) != 0)
    {
        DeleteIORequest((struct IORequest *)hw.treq);
        DeleteMsgPort(hw.tport);
        hw.treq = NULL;
        hw.tport = NULL;
        return FALSE;
    }

    hw.t_armed = 0;
    return TRUE;
}

static void hw_timer_abort(void)
{
    if (hw.t_armed)
    {
        AbortIO((struct IORequest *)hw.treq);
        WaitIO((struct IORequest *)hw.treq);
        hw.t_armed = 0;
    }
}

void hw_timer_close(void)
{
    if (hw.tport == NULL)
        return;

    hw_timer_abort();
    CloseDevice((struct IORequest *)hw.treq);
    DeleteIORequest((struct IORequest *)hw.treq);
    DeleteMsgPort(hw.tport);
    hw.treq = NULL;
    hw.tport = NULL;
}

void hw_timer_collect(void)
{
    struct Message *msg;

    if (hw.tport == NULL)
        return;

    while ((msg = GetMsg(hw.tport)) != NULL)
        hw.t_armed = 0;
}

/* Interval until the next poll the current state needs, 0 if none. */
static ULONG hw_timer_need(ULONG now)
{
    ULONG need = 0;

    /* Receive side: DMA ring and polled FIFO are emptied by the task */
    if (hw.rx_mode == HW_XFER_DMA || hw.rx_mode == HW_XFER_POLL)
    {
        ULONG iv;

        if (hw.rx_mode == HW_XFER_POLL && !hw.flow_active)
            iv = 500;
        else if ((hw.rx.pending && hw.rx.got != 0) || (ULONG)(now - hw.last_rx_us) < 50000UL)
            iv = 1000;
        else
            iv = 4000;

        if (hw.realtime && iv > 1000 && hw.rx_mode == HW_XFER_POLL)
            iv = 1000;

        need = iv;
    }

    /* Transmit side */
    if (hw.tx.busy && !hw.tx.done)
    {
        ULONG iv = 0;

        if (hw.tx_mode == HW_XFER_DMA)
        {
            ULONG el = (ULONG)(now - hw.tx.t_start);

            iv = (el < hw.tx.expect_us) ? (hw.tx.expect_us - el) : 250;
            if (iv < 250)
                iv = 250;
        }
        else if (hw.tx_mode == HW_XFER_POLL)
            iv = 250;
        else if (hw.tx_mode == HW_XFER_IRQ)
            iv = 5000;      /* safety net: stall detection and a lost interrupt */

        if (iv != 0 && (need == 0 || iv < need))
            need = iv;
    }

    return need;
}

void hw_timer_schedule(void)
{
    ULONG now, need, deadline;

    if (hw.tport == NULL)
        return;

    now = hw_time_us();
    need = hw_timer_need(now);

    if (need == 0)
        return;                 /* nothing to poll; an armed request is harmless */

    deadline = now + need;

    if (hw.t_armed)
    {
        /* Keep the armed request unless the new need is clearly earlier */
        if ((LONG)(hw.t_deadline - deadline) <= 500)
            return;

        hw_timer_abort();
    }

    hw.treq->tr_node.io_Command = TR_ADDREQUEST;
    hw.treq->tr_time.tv_secs = need / 1000000UL;
    hw.treq->tr_time.tv_micro = need % 1000000UL;
    SendIO((struct IORequest *)hw.treq);
    hw.t_armed = 1;
    hw.t_deadline = deadline;
}
