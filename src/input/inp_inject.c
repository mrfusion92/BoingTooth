/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

/*
 * P4 - input.device injection.
 *
 * Every keyboard and mouse event reaches AmigaOS through IND_WRITEEVENT. A
 * pool of INP_POOL request/event pairs is sent with SendIO() and collected
 * through a reply port whose signal is part of the run loop. A key or button
 * transition is never lost: when the pool is empty it goes through DoIO() on
 * a separate request (input.device handles both in arrival order). Movement
 * and repeats are dropped or merged by the callers when no request is free.
 *
 * All of it runs on the BT task.
 */

#include <exec/types.h>
#include <exec/ports.h>
#include <exec/io.h>
#include <devices/input.h>
#include <devices/inputevent.h>
#include <devices/timer.h>
#include <proto/exec.h>
#include <proto/dos.h>

#include "common/compiler.h"
#include "common/errors.h"
#include "common/libc_min.h"
#include "common/log.h"
#include "device/dispatch.h"
#include "port/port.h"
#include "input/inp.h"

/* Qualifier bits that come from the real Amiga keyboard and mouse and are
   merged into every event we write. */
#define INP_NATIVE_QUALS \
    (IEQUALIFIER_LSHIFT | IEQUALIFIER_RSHIFT | IEQUALIFIER_CAPSLOCK | \
     IEQUALIFIER_CONTROL | IEQUALIFIER_LALT | IEQUALIFIER_RALT | \
     IEQUALIFIER_LCOMMAND | IEQUALIFIER_RCOMMAND | IEQUALIFIER_MIDBUTTON | \
     IEQUALIFIER_RBUTTON | IEQUALIFIER_LEFTBUTTON)

#define INP_DRAIN_MS     2000

struct InpReq {
    struct IOStdReq   io;                /* first member: the reply message is the entry */
    struct InputEvent ev;
    UBYTE             busy;
    UBYTE             pad;
};

struct Device *InputBase;                /* input.device, for PeekQualifier() */

static struct MsgPort    *inp_port;      /* reply port of the pool, in the run loop */
static struct MsgPort    *inp_sync_port; /* reply port of the DoIO() fallback       */
static struct IOStdReq   *inp_sync;      /* also the template of the pool           */
static struct InputEvent  inp_sync_ev;
static struct InpReq      inp_pool[INP_POOL];
static UWORD              inp_free;      /* idle pool entries                       */
static UWORD              inp_quals;     /* BT-generated qualifier bits             */
/* Bits a Bluetooth device has set at least once. PeekQualifier() reports them
   too once input.device has seen our own events, so a stale bit (the left button
   of the previous click) came back in every later event: these bits come from
   inp_quals only, never from PeekQualifier(). */
static UWORD              inp_quals_owned;
static ULONG              inp_sigmask;
static BOOL               inp_up;

/* PeekQualifier(): input.device LVO -42, no arguments, result in D0. */
static UWORD inp_peek_qualifier(void)
{
    register struct Device *a6 __asm("a6") = InputBase;
    register ULONG d0 __asm("d0");

    __asm volatile ("jsr -42(%%a6)"
                    : "=r" (d0)
                    : "r" (a6)
                    : "d1", "a0", "a1", "cc", "memory");
    return (UWORD)d0;
}

/* GetSysTime(): timer.device LVO -66, A0 = struct timeval *. */
static void inp_get_systime(struct timeval *tv)
{
    register struct Device *a6 __asm("a6") = TimerBase;
    register struct timeval *a0 __asm("a0") = tv;

    __asm volatile ("jsr -66(%%a6)"
                    : "+r" (a0)
                    : "r" (a6)
                    : "d0", "d1", "a1", "cc", "memory");
}

static void inp_fill(struct InputEvent *ev, UBYTE ie_class, UWORD code,
                     UWORD qual, WORD x, WORD y)
{
    ev->ie_NextEvent = NULL;
    ev->ie_Class     = ie_class;
    ev->ie_SubClass  = 0;
    ev->ie_Code      = code;
    ev->ie_Qualifier = (UWORD)(qual | (inp_peek_qualifier() & INP_NATIVE_QUALS & ~inp_quals_owned));
    ev->ie_X         = x;
    ev->ie_Y         = y;
    inp_get_systime(&ev->ie_TimeStamp);
}

static struct InpReq *inp_take(void)
{
    UWORD i;

    if (inp_free == 0)
        return NULL;
    for (i = 0; i < INP_POOL; i++) {
        if (!inp_pool[i].busy) {
            inp_pool[i].busy = 1;
            inp_free--;
            return &inp_pool[i];
        }
    }
    return NULL;
}

BOOL inp_send(UBYTE ie_class, UWORD code, UWORD qual, WORD x, WORD y, BOOL must)
{
    struct InpReq *r;

    if (!inp_up)
        return FALSE;

    r = inp_take();
    if (r == NULL) {
        if (!must)
            return FALSE;
        /* No request free: block for one round trip rather than lose a
           key or button transition. */
        inp_fill(&inp_sync_ev, ie_class, code, qual, x, y);
        inp_sync->io_Command = IND_WRITEEVENT;
        inp_sync->io_Flags   = 0;
        inp_sync->io_Data    = &inp_sync_ev;
        inp_sync->io_Length  = sizeof(struct InputEvent);
        (void)DoIO((struct IORequest *)inp_sync);
        return TRUE;
    }

    inp_fill(&r->ev, ie_class, code, qual, x, y);
    r->io.io_Command = IND_WRITEEVENT;
    r->io.io_Flags   = 0;
    r->io.io_Data    = &r->ev;
    r->io.io_Length  = sizeof(struct InputEvent);
    SendIO((struct IORequest *)&r->io);
    return TRUE;
}

UWORD inp_qualifiers(void)
{
    return inp_quals;
}

void inp_qual_set(UWORD bits, BOOL on)
{
    if (on) {
        inp_quals |= bits;
        inp_quals_owned |= bits;
    } else {
        inp_quals &= (UWORD)~bits;
    }
}

UWORD inp_pool_free(void)
{
    return inp_free;
}

/* Run-loop signal: collect the replies, then send movement that was waiting
   for a free request. */
static void inp_reply_sig(ULONG sigs)
{
    struct Message *msg;
    struct InpReq  *r;

    UNUSED(sigs);

    while ((msg = GetMsg(inp_port)) != NULL) {
        r = (struct InpReq *)msg;
        if (r->busy) {
            r->busy = 0;
            inp_free++;
        }
    }
    inp_mouse_flush();
}

BTErr inp_init(void)
{
    UWORD i;
    BTErr err = BTERR_OPENFAIL;

    memset(inp_pool, 0, sizeof inp_pool);
    inp_quals = 0;
    inp_quals_owned = 0;
    inp_free  = 0;
    inp_up    = FALSE;

    inp_port = CreateMsgPort();
    inp_sync_port = CreateMsgPort();
    if (inp_port == NULL || inp_sync_port == NULL)
        goto fail;

    inp_sync = (struct IOStdReq *)CreateIORequest(inp_sync_port, sizeof(struct IOStdReq));
    if (inp_sync == NULL)
        goto fail;

    if (OpenDevice((CONST_STRPTR)"input.device", 0, (struct IORequest *)inp_sync, 0) != 0) {
        BT_LOG(BTLOG_ERROR, BTMOD_INPUT, "cannot open input.device");
        goto fail;
    }
    InputBase = inp_sync->io_Device;

    for (i = 0; i < INP_POOL; i++) {
        memcpy(&inp_pool[i].io, inp_sync, sizeof(struct IOStdReq));
        inp_pool[i].io.io_Message.mn_ReplyPort = inp_port;
        inp_pool[i].io.io_Message.mn_Length    = sizeof(struct IOStdReq);
        inp_pool[i].busy = 0;
    }
    inp_free = INP_POOL;

    inp_sigmask = 1UL << inp_port->mp_SigBit;
    err = port_add_signal_source(inp_sigmask, inp_reply_sig);
    if (err != BT_OK) {
        BT_LOG(BTLOG_ERROR, BTMOD_INPUT, "no run-loop signal source (%d)", (int)err);
        CloseDevice((struct IORequest *)inp_sync);
        InputBase = NULL;
        goto fail;
    }

    inp_up = TRUE;
    BT_LOG(BTLOG_INFO, BTMOD_INPUT, "input.device ready, %u requests", (unsigned)INP_POOL);
    return BT_OK;

fail:
    if (inp_sync != NULL) {
        DeleteIORequest((struct IORequest *)inp_sync);
        inp_sync = NULL;
    }
    if (inp_sync_port != NULL) {
        DeleteMsgPort(inp_sync_port);
        inp_sync_port = NULL;
    }
    if (inp_port != NULL) {
        DeleteMsgPort(inp_port);
        inp_port = NULL;
    }
    return err;
}

void inp_shutdown(void)
{
    UWORD i;
    ULONG waited;

    if (!inp_up)
        return;

    /* Key-up and button-up for everything still held. */
    for (i = 0; i < INP_MAX_KBD; i++)
        inp_kbd_close((BYTE)i);
    for (i = 0; i < INP_MAX_MOUSE; i++)
        inp_mouse_close((BYTE)i);

    /* Wait for the pool, 2 s at most. */
    waited = 0;
    for (;;) {
        inp_reply_sig(0);
        if (inp_free == INP_POOL)
            break;
        if (waited >= INP_DRAIN_MS)
            break;
        Delay(1);
        waited += 20;
    }
    if (inp_free != INP_POOL) {
        BT_LOG(BTLOG_WARN, BTMOD_INPUT, "%u requests still pending, aborting",
               (unsigned)(INP_POOL - inp_free));
        for (i = 0; i < INP_POOL; i++) {
            if (inp_pool[i].busy) {
                AbortIO((struct IORequest *)&inp_pool[i].io);
                WaitIO((struct IORequest *)&inp_pool[i].io);
                inp_pool[i].busy = 0;
            }
        }
        while (GetMsg(inp_port) != NULL)
            ;
        inp_free = INP_POOL;
    }

    inp_up = FALSE;
    port_remove_signal_source(inp_sigmask);

    CloseDevice((struct IORequest *)inp_sync);
    InputBase = NULL;
    DeleteIORequest((struct IORequest *)inp_sync);
    inp_sync = NULL;
    DeleteMsgPort(inp_sync_port);
    inp_sync_port = NULL;
    DeleteMsgPort(inp_port);
    inp_port = NULL;
}
