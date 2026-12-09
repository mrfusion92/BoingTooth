/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

/*
 * Event queues: one ring of BT_EVQ_LEN events per opener, filled by
 * dev_post_event() on the BT task, drained by BTCMD_WAITEVENT.
 */

#include <exec/types.h>
#include <proto/exec.h>

#include "dev.h"
#include "libc_min.h"
#include "port/port.h"
#include "core/core.h"

void dev_event_init(struct BTEvent *ev, UWORD type)
{
    memset(ev, 0, sizeof(*ev));
    ev->be_Type = type;
    ev->be_Profile = BTPROFB_NONE;
    ev->be_Handle = BT_NO_HANDLE;
}

void dev_event_addr(struct BTEvent *ev, const UBYTE addr[6], UBYTE type)
{
    memcpy(ev->be_Addr, addr, 6);
    ev->be_AddrType = type;
}

static void push(struct DevOpener *o, const struct BTEvent *ev)
{
    UWORD slot;

    if (o->o_EvCount == BT_EVQ_LEN) {
        o->o_EvHead = (UWORD)((o->o_EvHead + 1) % BT_EVQ_LEN);
        o->o_EvCount--;
        o->o_EvLost++;
    }
    slot = (UWORD)((o->o_EvHead + o->o_EvCount) % BT_EVQ_LEN);
    o->o_Ev[slot] = *ev;
    o->o_EvCount++;
}

/* Copies the queued events into the request's buffer; no reply. */
static void fill(struct DevOpener *o, struct IOBTReq *io)
{
    struct BTEvent *dst;
    ULONG max, n, i;

    max = io->iobt_Req.io_Length / sizeof(struct BTEvent);
    n = o->o_EvCount < max ? o->o_EvCount : max;
    dst = io->iobt_Req.io_Data;
    for (i = 0; i < n; i++) {
        dst[i] = o->o_Ev[(o->o_EvHead + i) % BT_EVQ_LEN];
        if (i == 0 && o->o_EvLost) {
            dst[0].be_Flags |= BTEVF_LOST;
            o->o_EvLost = 0;
        }
    }
    o->o_EvHead = (UWORD)((o->o_EvHead + n) % BT_EVQ_LEN);
    o->o_EvCount = (UWORD)(o->o_EvCount - n);
    io->iobt_Req.io_Actual = n * sizeof(struct BTEvent);
    io->iobt_Arg1 = o->o_EvCount;
}

/* Completes the pending WAITEVENT of the opener. BT task. */
static void deliver(struct DevOpener *o)
{
    struct IOBTReq *io = o->o_Wait;

    if (!io || o->o_EvCount == 0)
        return;
    fill(o, io);
    o->o_Wait = NULL;
    dev_reply(io, BT_OK);
}

static ULONG event_time(void)
{
    return dispatch_module_up(DEVM_PORT) ? port_time_ms() : 0;
}

void dev_post_event(const struct BTEvent *ev)
{
    struct DevBase *db = DevBase;
    struct BTEvent e = *ev;
    struct MinNode *n;
    ULONG bit = 1UL << BTEV_CLASS(e.be_Type);

    e.be_Seq = ++db->db_EventSeq;
    e.be_Time = event_time();

    Forbid();
    for (n = db->db_Openers.mlh_Head; n->mln_Succ; n = n->mln_Succ) {
        struct DevOpener *o = (struct DevOpener *)n;

        if (!(o->o_EvMask & bit))
            continue;
        push(o, &e);
        if (o->o_Wait)
            deliver(o);
    }
    Permit();
}

BOOL dev_have_listener(ULONG evmask)
{
    struct MinNode *n;
    BOOL found = FALSE;

    Forbid();
    for (n = DevBase->db_Openers.mlh_Head; n->mln_Succ; n = n->mln_Succ)
        if (((struct DevOpener *)n)->o_EvMask & evmask) {
            found = TRUE;
            break;
        }
    Permit();
    return found;
}

static void build_state(struct BTEvent *ev)
{
    struct DevBase *db = DevBase;
    UBYTE scan = BTSCAN_OFF;

    dev_event_init(ev, BTEV_STATE);
    if (dispatch_module_up(DEVM_CORE)) {
        struct CoreInfo ci;

        core_get_info(&ci);
        scan = ci.scan_mode;
    }
    ev->be_U.State.RunState = db->db_RunState;
    ev->be_U.State.CtrlState = db->db_CtrlState;
    ev->be_U.State.ScanMode = scan;
    ev->be_U.State.Error = db->db_LastError;
    ev->be_Status = (WORD)(db->db_LastError & 0xFFFF);
    ev->be_Detail = db->db_LastError;
}

void dev_post_state(void)
{
    struct BTEvent ev;

    build_state(&ev);
    dev_post_event(&ev);
}

void dev_post_error(UBYTE module, BTErr err, const char *fmt, ...)
{
    struct BTEvent ev;
    char text[BT_LOG_LINE_MAX];
    va_list ap;

    va_start(ap, fmt);
    vsnprintf(text, sizeof(text), fmt, ap);
    va_end(ap);
    BT_LOG(BTLOG_ERROR, module, "%s", text);

    dev_event_init(&ev, BTEV_ERROR);
    ev.be_Status = (WORD)(err & 0xFFFF);
    ev.be_Detail = err;
    ev.be_U.Error.Module = module;
    ev.be_U.Error.Level = BTLOG_ERROR;
    strncpy(ev.be_U.Error.Text, text, sizeof(ev.be_U.Error.Text) - 1);
    dev_post_event(&ev);
}

LONG evq_cmd_waitevent(struct IOBTReq *io)
{
    struct DevOpener *o = io->iobt_Private;
    ULONG newmask;

    if (io->iobt_Req.io_Length < sizeof(struct BTEvent) || !io->iobt_Req.io_Data)
        return BTERR_BADLENGTH;
    if (o->o_Wait)
        return BTERR_BUSY;

    newmask = io->iobt_EventMask & BTEVM_ALL;
    Forbid();
    if ((newmask & BTEVM_STATE) && !(o->o_EvMask & BTEVM_STATE)) {
        struct BTEvent ev;

        /* a new listener learns the current state first */
        build_state(&ev);
        ev.be_Seq = ++DevBase->db_EventSeq;
        ev.be_Time = event_time();
        o->o_EvMask = newmask;
        push(o, &ev);
    }
    o->o_EvMask = newmask;
    if (o->o_EvCount) {
        fill(o, io);
        Permit();
        return BT_OK;
    }
    o->o_Wait = io;
    Permit();
    return DEV_HELD;
}

void evq_abort_wait(struct IOBTReq *io)
{
    struct DevOpener *o = io->iobt_Private;

    if (o && o->o_Wait == io)
        o->o_Wait = NULL;
    dev_reply(io, BTERR_ABORTED);
}

void evq_opener_gone(APTR opener)
{
    struct DevOpener *o = opener;
    struct IOBTReq *io;

    io = o->o_Wait;
    o->o_Wait = NULL;
    o->o_EvMask = 0;
    o->o_EvCount = 0;
    o->o_EvLost = 0;
    if (io && (io->iobt_Internal & IOBTI_STATE_MASK) == IOBTS_HELD)
        dev_reply(io, BTERR_ABORTED);
}
