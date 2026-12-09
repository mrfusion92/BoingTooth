/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

/*
 * btserial.device: the unit process. One DOS process per open unit: it reads
 * the configuration, owns the link to boingtooth.device and runs the main
 * loop that serves client requests (see ser_io.c) and link replies (see
 * ser_link.c).
 */

#include <exec/types.h>
#include <proto/exec.h>
#include <clib/alib_protos.h>
#include <proto/dos.h>
#include <utility/tagitem.h>
#include <dos/dostags.h>
#include <string.h>

#include "btserial.h"

static char ser_proc_names[SER_MAX_UNITS][24];

/* ---- startup ------------------------------------------------------------------ */

static void ser_proc_name(char *dst, ULONG unit)
{
    static const char prefix[] = "btserial.device unit ";
    ULONG i = 0;

    memcpy(dst, prefix, sizeof(prefix) - 1);
    i = sizeof(prefix) - 1;
    if (unit >= 10)
        dst[i++] = (char)('0' + (unit / 10) % 10);
    dst[i++] = (char)('0' + unit % 10);
    dst[i] = 0;
}

struct SerUnit *ser_unit_create(struct SerDevBase *base, ULONG unit, struct IOExtSer *io)
{
    struct SerUnit *u;
    struct MsgPort *reply;
    struct Process *proc;
    struct SerStartup st;
    struct TagItem tags[5];

    u = (struct SerUnit *)AllocMem(sizeof(*u), MEMF_PUBLIC | MEMF_CLEAR);
    if (u == NULL)
        return NULL;

    InitSemaphore(&u->lock);
    u->number = unit;
    u->base = base;
    u->exclusive = (io->io_SerFlags & SERF_SHARED) ? 0 : 1;
    u->sevenwire = (io->io_SerFlags & SERF_7WIRE) ? 1 : 0;
    NewList((struct List *)&u->reads);
    NewList((struct List *)&u->writes);
    NewList((struct List *)&u->breaks);
    u->unit.unit_MsgPort.mp_Node.ln_Type = NT_MSGPORT;
    u->unit.unit_MsgPort.mp_Flags = PA_IGNORE;
    NewList(&u->unit.unit_MsgPort.mp_MsgList);
    ser_unit_set_defaults(u);

    reply = CreateMsgPort();
    if (reply == NULL) {
        FreeMem(u, sizeof(*u));
        return NULL;
    }

    ser_proc_name(ser_proc_names[unit], unit);
    tags[0].ti_Tag = NP_Entry;      tags[0].ti_Data = (ULONG)ser_unit_main;
    tags[1].ti_Tag = NP_Name;       tags[1].ti_Data = (ULONG)ser_proc_names[unit];
    tags[2].ti_Tag = NP_Priority;   tags[2].ti_Data = SER_UNIT_PRI;
    tags[3].ti_Tag = NP_StackSize;  tags[3].ti_Data = SER_UNIT_STACK;
    tags[4].ti_Tag = TAG_DONE;      tags[4].ti_Data = 0;

    proc = CreateNewProc(tags);
    if (proc == NULL) {
        DeleteMsgPort(reply);
        FreeMem(u, sizeof(*u));
        return NULL;
    }

    memset(&st, 0, sizeof(st));
    st.msg.mn_Node.ln_Type = NT_MESSAGE;
    st.msg.mn_Length = sizeof(st);
    st.msg.mn_ReplyPort = reply;
    st.unit = u;
    st.io = io;
    PutMsg(&proc->pr_MsgPort, &st.msg);

    WaitPort(reply);
    GetMsg(reply);
    DeleteMsgPort(reply);

    if (st.result != 0) {
        io->IOSer.io_Error = (BYTE)st.result;
        FreeMem(u, sizeof(*u));
        return NULL;
    }
    return u;
}

/* ---- resources of the unit process ------------------------------------------------ */

static void ser_unit_free(struct SerUnit *u)
{
    int i;

    if (u->timer_req != NULL) {
        if (u->timer_busy) {
            AbortIO(&u->timer_req->tr_node);
            WaitIO(&u->timer_req->tr_node);
            u->timer_busy = 0;
        }
        if (u->timer_req->tr_node.io_Device != NULL)
            CloseDevice(&u->timer_req->tr_node);
        DeleteIORequest(&u->timer_req->tr_node);
        u->timer_req = NULL;
    }
    if (u->timerport != NULL) {
        DeleteMsgPort(u->timerport);
        u->timerport = NULL;
    }

    for (i = 0; i < SER_TX_INFLIGHT; i++) {
        if (u->tx_req[i] != NULL) {
            DeleteIORequest(&u->tx_req[i]->iobt_Req);
            u->tx_req[i] = NULL;
        }
    }
    if (u->pump_req != NULL) {
        DeleteIORequest(&u->pump_req->iobt_Req);
        u->pump_req = NULL;
    }
    if (u->wait_req != NULL) {
        DeleteIORequest(&u->wait_req->iobt_Req);
        u->wait_req = NULL;
    }
    if (u->ctl_req != NULL) {
        if (u->ctl_req->iobt_Req.io_Device != NULL)
            CloseDevice(&u->ctl_req->iobt_Req);
        DeleteIORequest(&u->ctl_req->iobt_Req);
        u->ctl_req = NULL;
    }
    if (u->btport != NULL) {
        DeleteMsgPort(u->btport);
        u->btport = NULL;
    }

    if (u->tx_buf[0] != NULL) {
        FreeMem(u->tx_buf[0], SER_TX_INFLIGHT * SER_TX_CHUNK);
        for (i = 0; i < SER_TX_INFLIGHT; i++)
            u->tx_buf[i] = NULL;
    }
    if (u->pump_buf != NULL) {
        FreeMem(u->pump_buf, SER_PUMP_MAX);
        u->pump_buf = NULL;
    }
    ser_ring_free(&u->ring);

    if (u->unit.unit_MsgPort.mp_Flags == PA_SIGNAL) {
        FreeSignal(u->unit.unit_MsgPort.mp_SigBit);
        u->unit.unit_MsgPort.mp_Flags = PA_IGNORE;
    }
    if (u->sig_wake != 0) {
        BYTE bit = 0;
        ULONG m = u->sig_wake;

        while (m > 1) {
            m >>= 1;
            bit++;
        }
        FreeSignal(bit);
        u->sig_wake = 0;
    }
}

static struct IOBTReq *ser_clone_req(struct SerUnit *u)
{
    struct IOBTReq *r = (struct IOBTReq *)CreateIORequest(u->btport, sizeof(struct IOBTReq));

    /* A copy of the opened request: same device, unit and opener identity. */
    if (r != NULL)
        CopyMem(u->ctl_req, r, sizeof(struct IOBTReq));
    return r;
}

/* Returns 0 or the io_Error for OpenDevice. */
static LONG ser_unit_init(struct SerUnit *u)
{
    struct Process *me = u->proc;
    BYTE bit;
    int i;

    if (!ser_conf_load(&u->conf, u->number))
        return IOERR_OPENFAIL;

    u->rbuflen = u->conf.rxbuf;
    ser_unit_set_defaults(u);

    bit = AllocSignal(-1);
    if (bit < 0)
        return IOERR_OPENFAIL;
    u->unit.unit_MsgPort.mp_SigBit = (UBYTE)bit;
    u->unit.unit_MsgPort.mp_SigTask = &me->pr_Task;
    u->unit.unit_MsgPort.mp_Flags = PA_SIGNAL;

    bit = AllocSignal(-1);
    if (bit < 0)
        return IOERR_OPENFAIL;
    u->sig_wake = 1UL << bit;

    u->btport = CreateMsgPort();
    u->timerport = CreateMsgPort();
    if (u->btport == NULL || u->timerport == NULL)
        return IOERR_OPENFAIL;

    u->timer_req = (struct timerequest *)CreateIORequest(u->timerport, sizeof(struct timerequest));
    if (u->timer_req == NULL)
        return IOERR_OPENFAIL;
    if (OpenDevice((STRPTR)"timer.device", UNIT_MICROHZ, &u->timer_req->tr_node, 0) != 0) {
        u->timer_req->tr_node.io_Device = NULL;
        return IOERR_OPENFAIL;
    }

    u->ctl_req = (struct IOBTReq *)CreateIORequest(u->btport, sizeof(struct IOBTReq));
    if (u->ctl_req == NULL)
        return IOERR_OPENFAIL;
    if (OpenDevice((STRPTR)BOINGTOOTH_NAME, 0, &u->ctl_req->iobt_Req, 0) != 0) {
        u->ctl_req->iobt_Req.io_Device = NULL;
        return IOERR_OPENFAIL;
    }

    u->wait_req = ser_clone_req(u);
    u->pump_req = ser_clone_req(u);
    for (i = 0; i < SER_TX_INFLIGHT; i++)
        u->tx_req[i] = ser_clone_req(u);
    if (u->wait_req == NULL || u->pump_req == NULL || u->tx_req[0] == NULL || u->tx_req[1] == NULL)
        return IOERR_OPENFAIL;

    if (!ser_conf_resolve_paired(u))
        return IOERR_OPENFAIL;

    if (!ser_ring_alloc(&u->ring, u->rbuflen))
        return IOERR_OPENFAIL;
    u->pump_buf = (UBYTE *)AllocMem(SER_PUMP_MAX, MEMF_PUBLIC);
    u->tx_buf[0] = (UBYTE *)AllocMem(SER_TX_INFLIGHT * SER_TX_CHUNK, MEMF_PUBLIC);
    if (u->pump_buf == NULL || u->tx_buf[0] == NULL)
        return IOERR_OPENFAIL;
    for (i = 1; i < SER_TX_INFLIGHT; i++)
        u->tx_buf[i] = u->tx_buf[0] + (ULONG)i * SER_TX_CHUNK;

    return 0;
}

/* ---- the process ---------------------------------------------------------------------- */

void ser_unit_main(void)
{
    struct Process *me = (struct Process *)FindTask(NULL);
    struct SerStartup *st;
    struct SerUnit *u;
    struct Message *exitmsg;
    LONG res;
    ULONG mask, sigs;

    WaitPort(&me->pr_MsgPort);
    st = (struct SerStartup *)GetMsg(&me->pr_MsgPort);
    u = st->unit;
    u->proc = me;

    res = ser_unit_init(u);
    if (res != 0) {
        ser_unit_free(u);
        st->result = res;
        Forbid();                           /* the creator runs only once this process is gone */
        ReplyMsg(&st->msg);
        return;
    }

    st->result = 0;
    ReplyMsg(&st->msg);                     /* st is not touched again */

    ser_link_start(u);

    mask = (1UL << u->unit.unit_MsgPort.mp_SigBit) | (1UL << u->btport->mp_SigBit) |
           (1UL << u->timerport->mp_SigBit) | u->sig_wake | SIGBREAKF_CTRL_C;

    for (;;) {
        sigs = Wait(mask);
        if (sigs & SIGBREAKF_CTRL_C)
            break;

        ser_io_handle_requests(u);
        ser_link_handle_replies(u);
        ser_io_handle_timer(u);
        ser_io_handle_aborts(u);
        ser_io_schedule(u);
    }

    ser_link_shutdown(u);
    ser_io_abort_all(u);
    ser_unit_free(u);

    /* Hand over the exit message with Forbid held: ser_unit_destroy() and the
       code of this file stay around until the process is gone. */
    Forbid();
    exitmsg = GetMsg(&me->pr_MsgPort);
    if (exitmsg != NULL)
        ReplyMsg(exitmsg);
}

void ser_unit_destroy(struct SerUnit *u)
{
    struct MsgPort *reply = CreateMsgPort();
    struct SerStartup ex;

    if (reply == NULL) {
        /* No port, no handshake: stop the process and give it a moment. */
        Signal(&u->proc->pr_Task, SIGBREAKF_CTRL_C);
        Delay(50);
        return;
    }

    memset(&ex, 0, sizeof(ex));
    ex.msg.mn_Node.ln_Type = NT_MESSAGE;
    ex.msg.mn_Length = sizeof(ex);
    ex.msg.mn_ReplyPort = reply;
    ex.unit = u;

    PutMsg(&u->proc->pr_MsgPort, &ex.msg);
    Signal(&u->proc->pr_Task, SIGBREAKF_CTRL_C);

    WaitPort(reply);
    GetMsg(reply);
    DeleteMsgPort(reply);

    FreeMem(u, sizeof(*u));
}
