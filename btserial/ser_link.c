/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

/*
 * btserial.device: the link to boingtooth.device. One RFCOMM channel per unit,
 * driven by asynchronous IOBTReqs (open/close/parameters, receive pump, wait
 * for changes, transmit chunks). Unit process only.
 */

#include <exec/types.h>
#include <proto/exec.h>
#include <string.h>

#include "btserial.h"

static BOOL ser_link_gone(LONG err)
{
    return err == BTIOERR_NOTCONNECTED || err == BTIOERR_BADHANDLE || err == BTIOERR_CONNFAIL ||
           err == BTIOERR_STOPPED || err == BTIOERR_NOTREADY;
}

static void ser_link_kick(struct SerUnit *u);

/* ---- control requests ------------------------------------------------------ */

/* Fills ctl_req (and ctl_params / open_args) for one action. */
static void ser_ctl_prepare(struct SerUnit *u, UBYTE action)
{
    struct IOBTReq *r = u->ctl_req;
    struct BTRfcParams *rp = &u->ctl_params;
    struct BTRfcOpen *ro = &u->open_args;

    r->iobt_Req.io_Flags = 0;
    r->iobt_Req.io_Error = 0;
    r->iobt_Req.io_Actual = 0;
    r->iobt_Req.io_Offset = 0;
    r->iobt_Handle = u->handle;
    r->iobt_Arg1 = 0;
    r->iobt_Arg2 = 0;

    switch (action) {
    case SER_ACT_OPEN:
        memset(ro, 0, sizeof(*ro));
        ro->ro_Version = BTRFC_OPEN_VERSION;
        ro->ro_Flags = (UWORD)(u->conf.listen ? (BTRFCF_LISTEN | (u->conf.any_addr ? BTRFCF_ANYADDR : 0))
                                              : (u->conf.use_uuid128 ? BTRFCF_UUID128 : 0));
        ro->ro_Channel = u->conf.channel;
        ro->ro_Uuid16 = u->conf.uuid16;
        memcpy(ro->ro_Uuid128, u->conf.uuid128, sizeof(ro->ro_Uuid128));
        ro->ro_Timeout = u->conf.listen ? 0 : u->conf.timeout_s * 1000UL;
        ro->ro_RxBufSize = u->conf.linkbuf;
        memcpy(r->iobt_Addr, u->conf.addr, 6);
        r->iobt_AddrType = BTADDR_CLASSIC;
        r->iobt_Handle = 0;
        r->iobt_Req.io_Command = BTCMD_RFCOPEN;
        r->iobt_Req.io_Data = ro;
        r->iobt_Req.io_Length = sizeof(*ro);
        break;

    case SER_ACT_CLOSE:
        r->iobt_Req.io_Command = BTCMD_RFCCLOSE;
        r->iobt_Req.io_Data = NULL;
        r->iobt_Req.io_Length = 0;
        break;

    default:
        memset(rp, 0, sizeof(*rp));
        rp->rp_Version = BTRFC_PARAMS_VERSION;
        r->iobt_Req.io_Command = BTCMD_RFCSETPARAMS;
        r->iobt_Req.io_Data = rp;
        r->iobt_Req.io_Length = sizeof(*rp);

        if (action == SER_ACT_MODEM) {
            u->modem_out = (UBYTE)(BTRFC_MS_RTC | BTRFC_MS_DV | (u->rts_off ? 0 : BTRFC_MS_RTR));
            rp->rp_Set = BTRFCP_MODEM;
            rp->rp_ModemOut = u->modem_out;
        } else if (action == SER_ACT_CLEARRX) {
            rp->rp_Set = BTRFCP_CLEARRX;
        } else {
            struct BTRfcPortCfg *pc = &rp->rp_Port;

            rp->rp_Set = BTRFCP_PORT;
            pc->pc_Baud = u->last_baud_code;
            pc->pc_DataBits = u->writelen;
            pc->pc_StopBits = u->stopbits;
            if (u->serflags & SERF_PARTY_ON)
                pc->pc_Parity = (u->serflags & SERF_PARTY_ODD) ? BTRFC_PARITY_ODD : BTRFC_PARITY_EVEN;
            else if (u->extflags & SEXTF_MSPON)
                pc->pc_Parity = (u->extflags & SEXTF_MARK) ? BTRFC_PARITY_MARK : BTRFC_PARITY_SPACE;
            else
                pc->pc_Parity = BTRFC_PARITY_NONE;
            if (!(u->serflags & SERF_XDISABLED))
                pc->pc_FlowCtl |= BTRFC_FC_XONXOFF_IN | BTRFC_FC_XONXOFF_OUT;
            if (u->sevenwire)
                pc->pc_FlowCtl |= BTRFC_FC_RTR_IN | BTRFC_FC_RTR_OUT;
            pc->pc_Xon = (UBYTE)(u->ctlchar >> 24);
            pc->pc_Xoff = (UBYTE)(u->ctlchar >> 16);
        }
        break;
    }
}

static void ser_ctl_start(struct SerUnit *u, UBYTE action)
{
    ser_ctl_prepare(u, action);
    u->ctl_action = action;
    SendIO(&u->ctl_req->iobt_Req);
}

/* Starts the next queued action when ctl_req is free. */
static void ser_link_kick(struct SerUnit *u)
{
    if (u->ctl_action != 0)
        return;

    if (u->pend & SER_ACT_CLOSE) {
        u->pend &= (UBYTE)~(SER_ACT_CLOSE | SER_ACT_PORT | SER_ACT_MODEM | SER_ACT_CLEARRX);
        ser_ctl_start(u, SER_ACT_CLOSE);
        return;
    }
    if (u->pend & SER_ACT_OPEN) {
        u->pend &= (UBYTE)~SER_ACT_OPEN;
        ser_ctl_start(u, SER_ACT_OPEN);
        return;
    }
    if (u->link != SER_LS_UP) {
        u->pend &= (UBYTE)~(SER_ACT_PORT | SER_ACT_MODEM | SER_ACT_CLEARRX);
        return;
    }
    if (u->pend & SER_ACT_MODEM) {
        u->pend &= (UBYTE)~SER_ACT_MODEM;
        ser_ctl_start(u, SER_ACT_MODEM);
    } else if (u->pend & SER_ACT_PORT) {
        u->pend &= (UBYTE)~SER_ACT_PORT;
        ser_ctl_start(u, SER_ACT_PORT);
    } else if (u->pend & SER_ACT_CLEARRX) {
        u->pend &= (UBYTE)~SER_ACT_CLEARRX;
        ser_ctl_start(u, SER_ACT_CLEARRX);
    }
}

void ser_link_send_port(struct SerUnit *u)
{
    if (u->link != SER_LS_UP)
        return;
    u->pend |= SER_ACT_PORT;
    ser_link_kick(u);
}

void ser_link_send_modem(struct SerUnit *u)
{
    if (u->link != SER_LS_UP)
        return;
    u->pend |= SER_ACT_MODEM;
    ser_link_kick(u);
}

void ser_link_clear_rx(struct SerUnit *u)
{
    if (u->link != SER_LS_UP)
        return;
    u->pend |= SER_ACT_CLEARRX;
    ser_link_kick(u);
}

/* ---- open ------------------------------------------------------------------ */

void ser_link_open(struct SerUnit *u)
{
    if (u->link != SER_LS_IDLE)
        return;

    u->link = SER_LS_OPENING;
    u->pend |= SER_ACT_OPEN;
    ser_link_kick(u);
}

void ser_link_start(struct SerUnit *u)
{
    u->link = SER_LS_IDLE;
    u->handle = 0;
    ser_link_open(u);
}

void ser_link_arm_reconnect(struct SerUnit *u)
{
    /* A listening unit never spins: it retries after at least a second. */
    if (u->conf.reconnect_s == 0 && !u->conf.listen)
        return;
    u->reconnect_armed = 1;
}

static void ser_open_done(struct SerUnit *u, LONG err)
{
    if (err == 0) {
        u->handle = u->ctl_req->iobt_Handle;
        u->link = SER_LS_UP;
        u->link_up_seen = 1;
        u->wait_seq = 0;
        u->modem_in = 0;
        u->pend |= SER_ACT_MODEM | SER_ACT_PORT;
        ser_io_link_changed(u);
        ser_link_wait(u);
        ser_link_pump(u);
        return;
    }

    u->handle = 0;
    u->link = SER_LS_IDLE;
    ser_io_fail_writes(u, SerErr_NoDSR, TRUE);
    ser_io_link_changed(u);
    ser_link_arm_reconnect(u);
}

static void ser_close_done(struct SerUnit *u)
{
    u->handle = 0;
    u->link = SER_LS_IDLE;
    u->modem_in = 0;
    ser_io_link_changed(u);

    if (u->conf.listen)
        ser_link_open(u);                   /* the remote hung up: wait for the next one */
    else
        ser_link_arm_reconnect(u);
}

static void ser_ctl_done(struct SerUnit *u)
{
    UBYTE action = u->ctl_action;
    LONG err = (LONG)u->ctl_req->iobt_Req.io_Error;

    u->ctl_action = 0;

    switch (action) {
    case SER_ACT_OPEN:
        ser_open_done(u, err);
        break;
    case SER_ACT_CLOSE:
        ser_close_done(u);
        break;
    default:
        if (err == 0)
            u->modem_in = u->ctl_params.rp_ModemIn;
        else if (ser_link_gone(err))
            ser_link_down(u);
        break;
    }
    ser_link_kick(u);
}

/* ---- down and shutdown ------------------------------------------------------ */

void ser_link_down(struct SerUnit *u)
{
    int i;

    if (u->link != SER_LS_UP)
        return;

    u->link = SER_LS_DOWN;

    if (u->pump_busy)
        AbortIO(&u->pump_req->iobt_Req);
    if (u->wait_busy)
        AbortIO(&u->wait_req->iobt_Req);
    for (i = 0; i < SER_TX_INFLIGHT; i++) {
        if (u->tx_busy[i])
            AbortIO(&u->tx_req[i]->iobt_Req);
    }

    ser_io_fail_writes(u, SerErr_LineErr, FALSE);

    u->pend |= SER_ACT_CLOSE;
    ser_link_kick(u);
    ser_io_link_changed(u);
}

void ser_link_shutdown(struct SerUnit *u)
{
    int i;

    u->link = SER_LS_CLOSING;

    /* Everything outstanding at boingtooth.device first: after this no client
       buffer is referenced any more. */
    if (u->pump_busy)
        AbortIO(&u->pump_req->iobt_Req);
    if (u->wait_busy)
        AbortIO(&u->wait_req->iobt_Req);
    for (i = 0; i < SER_TX_INFLIGHT; i++) {
        if (u->tx_busy[i])
            AbortIO(&u->tx_req[i]->iobt_Req);
    }
    if (u->ctl_action == SER_ACT_OPEN)
        AbortIO(&u->ctl_req->iobt_Req);

    if (u->pump_busy) {
        WaitIO(&u->pump_req->iobt_Req);
        u->pump_busy = 0;
    }
    if (u->wait_busy) {
        WaitIO(&u->wait_req->iobt_Req);
        u->wait_busy = 0;
    }
    for (i = 0; i < SER_TX_INFLIGHT; i++) {
        if (u->tx_busy[i]) {
            WaitIO(&u->tx_req[i]->iobt_Req);
            u->tx_busy[i] = 0;
            u->tx_owner[i] = NULL;
        }
    }
    if (u->ctl_action != 0) {
        UBYTE action = u->ctl_action;

        WaitIO(&u->ctl_req->iobt_Req);
        u->ctl_action = 0;
        if (action == SER_ACT_OPEN && u->ctl_req->iobt_Req.io_Error == 0)
            u->handle = u->ctl_req->iobt_Handle;
        else if (action == SER_ACT_CLOSE)
            u->handle = 0;
    }
    u->pend = 0;

    if (u->handle != 0) {
        /* Hang up (the peer sees DSR drop), then close. */
        ser_ctl_prepare(u, SER_ACT_MODEM);
        u->ctl_params.rp_ModemOut = 0;
        DoIO(&u->ctl_req->iobt_Req);

        ser_ctl_prepare(u, SER_ACT_CLOSE);
        DoIO(&u->ctl_req->iobt_Req);
        u->handle = 0;
    }
    u->link = SER_LS_IDLE;
}

/* ---- receive pump ------------------------------------------------------------ */

void ser_link_pump(struct SerUnit *u)
{
    struct IOBTReq *r = u->pump_req;
    ULONG room;

    if (u->link != SER_LS_UP || u->pump_busy || u->stopped)
        return;

    ObtainSemaphore(&u->lock);
    room = ser_ring_free_space(&u->ring);
    ReleaseSemaphore(&u->lock);

    if (room < SER_PUMP_MIN)
        return;
    if (room > SER_PUMP_MAX)
        room = SER_PUMP_MAX;

    r->iobt_Req.io_Command = CMD_READ;
    r->iobt_Req.io_Flags = 0;
    r->iobt_Req.io_Error = 0;
    r->iobt_Req.io_Actual = 0;
    r->iobt_Req.io_Data = u->pump_buf;
    r->iobt_Req.io_Length = room;
    r->iobt_Handle = u->handle;
    u->pump_busy = 1;
    SendIO(&r->iobt_Req);
}

static void ser_pump_done(struct SerUnit *u)
{
    struct IOBTReq *r = u->pump_req;
    LONG err = (LONG)r->iobt_Req.io_Error;

    u->pump_busy = 0;

    if (err == 0 && r->iobt_Req.io_Actual != 0)
        ser_io_receive(u, u->pump_buf, r->iobt_Req.io_Actual);
    else if (err != 0 && u->link == SER_LS_UP && ser_link_gone(err))
        ser_link_down(u);
}

/* ---- wait for changes -------------------------------------------------------- */

void ser_link_wait(struct SerUnit *u)
{
    struct IOBTReq *r = u->wait_req;
    struct BTRfcParams *rp = &u->wait_params;

    if (u->link != SER_LS_UP || u->wait_busy)
        return;

    memset(rp, 0, sizeof(*rp));
    rp->rp_Version = BTRFC_PARAMS_VERSION;
    rp->rp_Set = BTRFCP_WAIT;
    rp->rp_Seq = u->wait_seq;

    r->iobt_Req.io_Command = BTCMD_RFCSETPARAMS;
    r->iobt_Req.io_Flags = 0;
    r->iobt_Req.io_Error = 0;
    r->iobt_Req.io_Data = rp;
    r->iobt_Req.io_Length = sizeof(*rp);
    r->iobt_Handle = u->handle;
    u->wait_busy = 1;
    SendIO(&r->iobt_Req);
}

static void ser_wait_done(struct SerUnit *u)
{
    struct IOBTReq *r = u->wait_req;
    const struct BTRfcParams *rp = &u->wait_params;
    LONG err = (LONG)r->iobt_Req.io_Error;

    u->wait_busy = 0;

    if (err != 0) {
        if (u->link == SER_LS_UP && ser_link_gone(err))
            ser_link_down(u);
        return;
    }
    if (u->link != SER_LS_UP)
        return;

    u->wait_seq = rp->rp_Seq;
    u->modem_in = rp->rp_ModemIn;

    ObtainSemaphore(&u->lock);
    if (rp->rp_LineIn & BTRFC_LS_OVERRUN)
        u->status |= IO_STATF_OVERRUN;
    if (rp->rp_LineIn & BTRFC_LS_PARITY)
        u->pending_rx_error = SerErr_ParityErr;
    else if (rp->rp_LineIn & BTRFC_LS_FRAMING)
        u->pending_rx_error = SerErr_LineErr;
    ReleaseSemaphore(&u->lock);

    if (rp->rp_State == BTRFC_STATE_CLOSED) {
        ser_link_down(u);
        return;
    }

    ser_io_link_changed(u);
    ser_link_wait(u);
}

/* ---- transmit ---------------------------------------------------------------- */

void ser_link_write(struct SerUnit *u, int slot, const UBYTE *data, ULONG len)
{
    struct IOBTReq *r = u->tx_req[slot];

    r->iobt_Req.io_Command = CMD_WRITE;
    r->iobt_Req.io_Flags = 0;
    r->iobt_Req.io_Error = 0;
    r->iobt_Req.io_Actual = 0;
    r->iobt_Req.io_Data = (APTR)data;
    r->iobt_Req.io_Length = len;
    r->iobt_Handle = u->handle;
    u->tx_busy[slot] = 1;
    u->tx_len[slot] = len;
    SendIO(&r->iobt_Req);
}

/* ---- replies ------------------------------------------------------------------ */

void ser_link_handle_replies(struct SerUnit *u)
{
    struct Message *msg;

    while ((msg = GetMsg(u->btport)) != NULL) {
        int i;

        if ((APTR)msg == (APTR)u->ctl_req) {
            ser_ctl_done(u);
        } else if ((APTR)msg == (APTR)u->wait_req) {
            ser_wait_done(u);
        } else if ((APTR)msg == (APTR)u->pump_req) {
            ser_pump_done(u);
        } else {
            for (i = 0; i < SER_TX_INFLIGHT; i++) {
                if ((APTR)msg == (APTR)u->tx_req[i]) {
                    LONG err = (LONG)u->tx_req[i]->iobt_Req.io_Error;

                    ser_io_tx_done(u, i, err);
                    if (err != 0 && u->link == SER_LS_UP && ser_link_gone(err))
                        ser_link_down(u);
                    break;
                }
            }
        }
    }
}
