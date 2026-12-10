/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

/*
 * P5, boingtooth.device side: the command handlers (BTCMD_RFCOPEN, RFCCLOSE,
 * RFCSETPARAMS, CMD_READ, CMD_WRITE), their abort hook, the listener list and
 * the status structure. BT task only. Every handler is bracketed by
 * ser_cur_begin()/ser_cur_end(), so a completion issued while it still runs
 * becomes its return value.
 */

#include <exec/types.h>
#include <exec/lists.h>
#include <proto/exec.h>
#include <string.h>

#include "btstack_util.h"
#include "serial/ser_internal.h"

#define RQ(io)          ((io)->iobt_Req)
#define NODE(io)        (&(io)->iobt_Req.io_Message.mn_Node)
#define LIST_EMPTY(l)   ((l)->lh_TailPred == (struct Node *)(l))
#define LIST_FIRST(l)   (LIST_EMPTY(l) ? NULL : (struct IOBTReq *)(l)->lh_Head)
#define NODE_NEXT(io)   ((io)->iobt_Req.io_Message.mn_Node.ln_Succ->ln_Succ == NULL ? \
                         NULL : (struct IOBTReq *)(io)->iobt_Req.io_Message.mn_Node.ln_Succ)

#define SER_PARAM_ACTIONS (BTRFCP_PORT | BTRFCP_MODEM | BTRFCP_LINE | BTRFCP_RXBUF | BTRFCP_CLEARRX | \
                           BTRFCP_RXPAUSE | BTRFCP_RXRESUME | BTRFCP_QUERYPEER)

static void ser_listen_timer_arm(void);

/* ---- helpers --------------------------------------------------------------- */

static BOOL ser_list_has(struct List *l, const struct IOBTReq *io)
{
    const struct Node *n;

    for (n = l->lh_Head; n->ln_Succ != NULL; n = n->ln_Succ) {
        if (n == (const struct Node *)io)
            return TRUE;
    }
    return FALSE;
}

static BOOL ser_state_connecting(const struct SerChannel *ch)
{
    return ch->state == SER_CS_SDP_WAIT || ch->state == SER_CS_SDP_QUERY ||
           ch->state == SER_CS_CONNECTING || ch->state == SER_CS_ACCEPTING;
}

/* BTstack status of a send call -> BTErr. */
static BTErr ser_send_err(uint8_t st)
{
    return (st == ERROR_CODE_UNKNOWN_CONNECTION_IDENTIFIER) ? BTERR_NOTCONNECTED : err_from_status(st);
}

void ser_fill_status(struct SerChannel *ch, struct BTRfcParams *rp)
{
    const struct IOBTReq *io;
    ULONG pending = 0;

    rp->rp_State = ser_chan_public_state(ch);
    rp->rp_ModemIn = ch->modem_in;
    rp->rp_ModemOut = ch->modem_out;
    rp->rp_LineIn = ch->line_in;
    ch->line_in = 0;
    rp->rp_Pad = 0;
    rp->rp_Pad2 = 0;
    rp->rp_Peer = ch->peer_cfg;
    rp->rp_MaxFrame = ch->max_frame;
    rp->rp_RxAvail = ser_ring_count(&ch->rx);

    for (io = LIST_FIRST(&ch->writes); io != NULL; io = NODE_NEXT(io))
        pending += RQ(io).io_Length;
    if (pending != 0)
        pending -= ch->tx_offset;       /* only the head can be partly sent */
    rp->rp_TxPending = pending;

    rp->rp_RxBytes = ch->rx_bytes;
    rp->rp_TxBytes = ch->tx_bytes;
    rp->rp_Seq = ch->seq;
    rp->rp_RxBufSize = ch->rx.size;
}

/* ---- listeners ------------------------------------------------------------- */

/* The server channel a listener waits on: ro_Channel with BTRFCF_SERVER, else 1. */
static UBYTE ser_listener_channel(const struct BTRfcOpen *ro)
{
    return (ro->ro_Flags & BTRFCF_SERVER) ? ro->ro_Channel : SER_SPP_SERVER_CHANNEL;
}

struct IOBTReq *ser_cmd_find_listener(const bd_addr_t addr, UBYTE server_channel)
{
    struct IOBTReq *io;

    /* An exact address wins over "any". */
    for (io = LIST_FIRST(&ser_g.listeners); io != NULL; io = NODE_NEXT(io)) {
        const struct BTRfcOpen *ro = (const struct BTRfcOpen *)RQ(io).io_Data;

        if (ser_listener_channel(ro) == server_channel && !(ro->ro_Flags & BTRFCF_ANYADDR) &&
            memcmp(io->iobt_Addr, addr, 6) == 0)
            return io;
    }
    for (io = LIST_FIRST(&ser_g.listeners); io != NULL; io = NODE_NEXT(io)) {
        const struct BTRfcOpen *ro = (const struct BTRfcOpen *)RQ(io).io_Data;

        if (ser_listener_channel(ro) == server_channel && (ro->ro_Flags & BTRFCF_ANYADDR))
            return io;
    }
    return NULL;
}

void ser_cmd_listener_remove(struct IOBTReq *io)
{
    Remove(NODE(io));
}

void ser_cmd_listener_tick(void)
{
    struct IOBTReq *io, *next;
    ULONG now = btstack_run_loop_get_time_ms();

    for (io = LIST_FIRST(&ser_g.listeners); io != NULL; io = next) {
        struct BTRfcOpen *ro = (struct BTRfcOpen *)RQ(io).io_Data;

        next = NODE_NEXT(io);
        if (ro->ro_Deadline != 0 && (LONG)(now - ro->ro_Deadline) >= 0) {
            ro->ro_Deadline = 0;
            Remove(NODE(io));
            ser_reply(io, BTERR_TIMEOUT);
        }
    }
}

static void ser_listen_timer_cb(btstack_timer_source_t *ts)
{
    UNUSED(ts);

    ser_g.listen_timer_on = 0;
    ser_cmd_listener_tick();
    ser_listen_timer_arm();
}

/* One shared timer, armed only while a listener has a deadline. */
static void ser_listen_timer_arm(void)
{
    const struct IOBTReq *io;
    BOOL any = FALSE;

    if (ser_g.listen_timer_on)
        return;

    for (io = LIST_FIRST(&ser_g.listeners); io != NULL; io = NODE_NEXT(io)) {
        if (((const struct BTRfcOpen *)RQ(io).io_Data)->ro_Deadline != 0)
            any = TRUE;
    }
    if (!any)
        return;

    btstack_run_loop_set_timer_handler(&ser_g.listen_timer, ser_listen_timer_cb);
    btstack_run_loop_set_timer(&ser_g.listen_timer, SER_LISTEN_TICK_MS);
    btstack_run_loop_add_timer(&ser_g.listen_timer);
    ser_g.listen_timer_on = 1;
}

/* ---- BTCMD_RFCOPEN --------------------------------------------------------- */

static LONG ser_open_impl(struct IOBTReq *io)
{
    struct BTRfcOpen *ro = (struct BTRfcOpen *)RQ(io).io_Data;
    struct SerChannel *ch;
    ULONG rxbuf, timeout;
    BTErr err;
    UBYTE i;

    if (ro == NULL)
        return BTERR_BADADDRESS;
    if (RQ(io).io_Length < sizeof(struct BTRfcOpen))
        return BTERR_BADLENGTH;
    if (ro->ro_Version != BTRFC_OPEN_VERSION ||
        (ro->ro_Flags & ~(BTRFCF_LISTEN | BTRFCF_ANYADDR | BTRFCF_UUID128 | BTRFCF_SERVER)) != 0)
        return BTERR_BADPARAM;

    ro->ro_Deadline = 0;

    if (ro->ro_Flags & BTRFCF_LISTEN) {
        UBYTE lchan = ser_listener_channel(ro);

        if (ro->ro_Flags & BTRFCF_SERVER) {
            if (lchan != BTRFC_SERVER_SPP && lchan != BTRFC_SERVER_OPP)
                return BTERR_BADPARAM;
            if (lchan == BTRFC_SERVER_OPP) {
                if (ser_obex_owner() == NULL)
                    return BTERR_NOTREADY;
                if (ser_obex_owner() != dev_opener(io))
                    return BTERR_INUSE;
            }
        }

        /* A channel that came in while nobody listened is handed over (SPP only). */
        ch = (lchan == SER_SPP_SERVER_CHANNEL)
                 ? ser_spp_find_parked((ro->ro_Flags & BTRFCF_ANYADDR) ? NULL : io->iobt_Addr)
                 : NULL;
        if (ch != NULL) {
            ch->owner = dev_opener(io);
            ch->open_req = io;
            ser_chan_complete_open(ch);
            return DEV_HELD;                /* ser_cur_end() turns the reply into BT_OK */
        }

        if (ro->ro_Timeout != 0) {
            ro->ro_Deadline = btstack_run_loop_get_time_ms() + ro->ro_Timeout;
            if (ro->ro_Deadline == 0)
                ro->ro_Deadline = 1;
        }
        AddTail(&ser_g.listeners, NODE(io));
        ser_listen_timer_arm();
        return DEV_HELD;
    }

    if (io->iobt_AddrType != BTADDR_CLASSIC || ro->ro_Channel > 30)
        return BTERR_BADPARAM;
    for (i = 0; i < 6 && io->iobt_Addr[i] == 0; i++)
        ;
    if (i == 6)
        return BTERR_BADPARAM;

    if (hci_get_state() != HCI_STATE_WORKING)
        return BTERR_NOTREADY;

    rxbuf = (ro->ro_RxBufSize != 0) ? ro->ro_RxBufSize : SER_RXBUF_DEFAULT;
    if (rxbuf < SER_RXBUF_MIN)
        rxbuf = SER_RXBUF_MIN;
    if (rxbuf > SER_RXBUF_MAX)
        rxbuf = SER_RXBUF_MAX;

    ch = ser_chan_alloc();
    if (ch == NULL)
        return BTERR_LIMIT;
    if (!ser_ring_alloc(&ch->rx, rxbuf)) {
        ser_chan_free(ch);
        return BTERR_NOMEM;
    }

    memcpy(ch->addr, io->iobt_Addr, 6);
    ch->server_channel = ro->ro_Channel;
    ch->uuid16 = (ro->ro_Uuid16 != 0) ? ro->ro_Uuid16 : SER_SPP_UUID16;
    if (ro->ro_Flags & BTRFCF_UUID128) {
        ch->use_uuid128 = 1;
        memcpy(ch->uuid128, ro->ro_Uuid128, sizeof(ch->uuid128));
    }
    ch->service = ch->use_uuid128 ? SER_SVC_SPP : ser_service_of_uuid(ch->uuid16);
    ch->owner = dev_opener(io);
    ch->open_req = io;
    ch->incoming = 0;

    /* SDP lookup, paging and pairing all happen inside this one timeout. */
    timeout = (ro->ro_Timeout != 0) ? ro->ro_Timeout : SER_OPEN_TIMEOUT_MS;
    ser_chan_timer_start(ch, timeout);

    BT_LOG(BTLOG_INFO, BTMOD_SER, "open to %s channel %u", bd_addr_to_str(ch->addr),
           (unsigned)ch->server_channel);

    err = ser_spp_connect(ch);
    if (err != BT_OK) {
        ch->open_req = NULL;
        ser_chan_free(ch);
        return err;
    }
    return DEV_HELD;
}

LONG ser_cmd_open(struct IOBTReq *io)
{
    ser_cur_begin(io);
    return ser_cur_end(ser_open_impl(io));
}

/* ---- BTCMD_RFCCLOSE -------------------------------------------------------- */

static LONG ser_close_impl(struct IOBTReq *io)
{
    struct SerChannel *ch = ser_chan_by_handle(io->iobt_Handle, dev_opener(io));
    struct IOBTReq *r;

    if (ch == NULL || ser_state_connecting(ch))
        return BTERR_BADHANDLE;

    if (ch->state == SER_CS_CLOSED) {
        ser_chan_free(ch);                  /* the handle is invalid from now on */
        return BT_OK;
    }
    if (ch->close_req != NULL)
        return BTERR_BUSY;

    ch->close_req = io;

    /* Reads cannot complete any more; waits report the change. */
    while ((r = (struct IOBTReq *)RemHead(&ch->reads)) != NULL) {
        RQ(r).io_Actual = 0;
        ser_reply(r, BTERR_ABORTED);
    }
    ser_chan_changed(ch);

    if (ch->state == SER_CS_OPEN) {
        if (!LIST_EMPTY(&ch->writes)) {
            ch->state = SER_CS_DRAINING;
            ser_chan_timer_start(ch, SER_DRAIN_TIMEOUT_MS);
            ser_chan_kick_tx(ch);
        } else {
            ser_chan_disconnect(ch);
        }
    }
    /* DRAINING and CLOSING are already on their way; finish replies. */
    return DEV_HELD;
}

LONG ser_cmd_close(struct IOBTReq *io)
{
    ser_cur_begin(io);
    return ser_cur_end(ser_close_impl(io));
}

/* ---- BTCMD_RFCSETPARAMS ---------------------------------------------------- */

static LONG ser_setparams_impl(struct IOBTReq *io)
{
    static const uint8_t parity_code[5] = {
        RPN_PARITY_NONE, RPN_PARITY_ODD, RPN_PARITY_EVEN, RPN_PARITY_MARK, RPN_PARITY_SPACE
    };
    struct BTRfcParams *rp = (struct BTRfcParams *)RQ(io).io_Data;
    struct SerChannel *ch;
    UWORD set, wait_seq;
    uint8_t st;

    if (rp == NULL)
        return BTERR_BADADDRESS;
    if (RQ(io).io_Length < sizeof(struct BTRfcParams))
        return BTERR_BADLENGTH;
    if (rp->rp_Version != BTRFC_PARAMS_VERSION)
        return BTERR_BADPARAM;

    ch = ser_chan_by_handle(io->iobt_Handle, dev_opener(io));
    if (ch == NULL || ser_state_connecting(ch))
        return BTERR_BADHANDLE;

    set = rp->rp_Set;
    wait_seq = rp->rp_Seq;

    /* Validate everything before applying anything. */
    if ((set & ~(SER_PARAM_ACTIONS | BTRFCP_WAIT)) != 0)
        return BTERR_BADPARAM;
    if ((set & BTRFCP_RXPAUSE) && (set & BTRFCP_RXRESUME))
        return BTERR_BADPARAM;
    if ((set & (BTRFCP_PORT | BTRFCP_MODEM | BTRFCP_LINE | BTRFCP_QUERYPEER)) && ch->state != SER_CS_OPEN)
        return BTERR_NOTCONNECTED;

    if (set & BTRFCP_RXBUF) {
        ULONG sz = rp->rp_RxBufSize;

        if (sz < SER_RXBUF_MIN || sz > SER_RXBUF_MAX || sz < ser_ring_count(&ch->rx) ||
            sz < 2UL * ch->max_frame)
            return BTERR_BADPARAM;
    }
    if (set & BTRFCP_PORT) {
        const struct BTRfcPortCfg *pc = &rp->rp_Port;

        if (pc->pc_Baud > BTRFC_BAUD_230400 || pc->pc_DataBits < 5 || pc->pc_DataBits > 8 ||
            pc->pc_StopBits < 1 || pc->pc_StopBits > 2 || pc->pc_Parity > BTRFC_PARITY_SPACE)
            return BTERR_BADPARAM;
    }
    if ((set & BTRFCP_LINE) &&
        (rp->rp_LineOut & ~(BTRFC_LS_OVERRUN | BTRFC_LS_PARITY | BTRFC_LS_FRAMING)) != 0)
        return BTERR_BADPARAM;

    /* Apply. */
    if ((set & BTRFCP_RXBUF) && !ser_ring_resize(&ch->rx, rp->rp_RxBufSize))
        return BTERR_NOMEM;
    if (set & BTRFCP_CLEARRX) {
        ser_ring_clear(&ch->rx);
        ch->line_in &= (UBYTE)~BTRFC_LS_OVERRUN;
    }
    if (set & BTRFCP_RXPAUSE)
        ch->rx_paused = 1;
    if (set & BTRFCP_RXRESUME)
        ch->rx_paused = 0;
    if (set & (BTRFCP_RXBUF | BTRFCP_CLEARRX | BTRFCP_RXRESUME))
        ser_chan_grant_credits(ch);

    if (set & BTRFCP_MODEM) {
        UBYTE ms = (UBYTE)(rp->rp_ModemOut & SER_MS_MASK_OUT);

        st = rfcomm_send_modem_status(ch->rfcomm_cid, (uint8_t)(ms | SER_MSC_EA));
        if (st != ERROR_CODE_SUCCESS)
            return ser_send_err(st);
        ch->modem_out = ms;
    }

    if (set & BTRFCP_PORT) {
        const struct BTRfcPortCfg *pc = &rp->rp_Port;

        /* The RPN data bit code is 0..3 for 5..8 bits: BTstack's rpn_data_bits_t
           names are all zero, so the raw code is passed. */
        st = rfcomm_send_port_configuration(ch->rfcomm_cid, (rpn_baud_t)pc->pc_Baud,
                                            (rpn_data_bits_t)(pc->pc_DataBits - 5),
                                            (rpn_stop_bits_t)((pc->pc_StopBits == 2) ? 1 : 0),
                                            (rpn_parity_t)parity_code[pc->pc_Parity],
                                            (uint8_t)(pc->pc_FlowCtl & 0x3f));
        if (st != ERROR_CODE_SUCCESS)
            return ser_send_err(st);
    }

    if (set & BTRFCP_QUERYPEER) {
        st = rfcomm_query_port_configuration(ch->rfcomm_cid);
        if (st != ERROR_CODE_SUCCESS)
            return ser_send_err(st);
    }

    if (set & BTRFCP_LINE) {
        UBYTE code;

        if (rp->rp_LineOut & BTRFC_LS_OVERRUN)
            code = LINE_STATUS_OVERRUN_ERROR;
        else if (rp->rp_LineOut & BTRFC_LS_PARITY)
            code = LINE_STATUS_PARITY_ERORR;
        else if (rp->rp_LineOut & BTRFC_LS_FRAMING)
            code = LINE_STATUS_FRAMING_ERROR;
        else
            code = LINE_STATUS_NO_ERROR;

        st = rfcomm_send_local_line_status(ch->rfcomm_cid, code);
        if (st == ERROR_CODE_COMMAND_DISALLOWED) {          /* one is still pending */
            ch->line_out_pending = code;
            ser_chan_kick_tx(ch);
        } else if (st != ERROR_CODE_SUCCESS) {
            return ser_send_err(st);
        }
    }

    if (!(set & BTRFCP_WAIT) || ch->state == SER_CS_CLOSED || ch->seq != wait_seq) {
        ser_fill_status(ch, rp);
        return BT_OK;
    }

    AddTail(&ch->waits, NODE(io));
    return DEV_HELD;
}

LONG ser_cmd_setparams(struct IOBTReq *io)
{
    ser_cur_begin(io);
    return ser_cur_end(ser_setparams_impl(io));
}

/* ---- CMD_READ, CMD_WRITE --------------------------------------------------- */

static LONG ser_read_impl(struct IOBTReq *io)
{
    struct SerChannel *ch = ser_chan_by_handle(io->iobt_Handle, dev_opener(io));

    if (ch == NULL || ser_state_connecting(ch))
        return BTERR_BADHANDLE;

    RQ(io).io_Actual = 0;
    if (RQ(io).io_Length >= 0x80000000UL)
        return BTERR_BADLENGTH;
    if (RQ(io).io_Length == 0)
        return BT_OK;
    if (RQ(io).io_Data == NULL)
        return BTERR_BADADDRESS;

    if (ser_ring_count(&ch->rx) != 0) {
        RQ(io).io_Actual = ser_ring_get(&ch->rx, (UBYTE *)RQ(io).io_Data, RQ(io).io_Length);
        ser_chan_grant_credits(ch);
        return BT_OK;
    }
    if (ch->state == SER_CS_CLOSED)
        return BTERR_NOTCONNECTED;

    AddTail(&ch->reads, NODE(io));      /* stream semantics: completes with >= 1 byte */
    return DEV_HELD;
}

LONG ser_cmd_read(struct IOBTReq *io)
{
    ser_cur_begin(io);
    return ser_cur_end(ser_read_impl(io));
}

static LONG ser_write_impl(struct IOBTReq *io)
{
    struct SerChannel *ch = ser_chan_by_handle(io->iobt_Handle, dev_opener(io));

    if (ch == NULL || ser_state_connecting(ch))
        return BTERR_BADHANDLE;

    RQ(io).io_Actual = 0;
    if (RQ(io).io_Length >= 0x80000000UL)      /* includes -1: no NUL-terminated mode here */
        return BTERR_BADLENGTH;
    if (RQ(io).io_Length == 0)
        return BT_OK;
    if (RQ(io).io_Data == NULL)
        return BTERR_BADADDRESS;
    if (ch->state != SER_CS_OPEN)
        return BTERR_NOTCONNECTED;

    AddTail(&ch->writes, NODE(io));
    ser_chan_kick_tx(ch);
    return DEV_HELD;
}

LONG ser_cmd_write(struct IOBTReq *io)
{
    ser_cur_begin(io);
    return ser_cur_end(ser_write_impl(io));
}

/* ---- abort ------------------------------------------------------------------ */

void ser_cmd_abort(struct IOBTReq *io)
{
    UBYTE i;

    if (ser_list_has(&ser_g.listeners, io)) {
        Remove(NODE(io));
        ser_reply(io, BTERR_ABORTED);
        return;
    }

    for (i = 0; i < SER_MAX_CHANNELS; i++) {
        struct SerChannel *ch = &ser_g.chan[i];

        if (ch->state == SER_CS_FREE)
            continue;

        if (ch->open_req == io) {
            ser_chan_cancel(ch, BTERR_ABORTED);
            return;
        }

        if (ch->close_req == io) {
            /* The close goes on without the drain; the channel stays with its
               owner as CLOSED afterwards. */
            ch->close_req = NULL;
            if (ch->state == SER_CS_DRAINING) {
                struct IOBTReq *w;

                while ((w = (struct IOBTReq *)RemHead(&ch->writes)) != NULL) {
                    RQ(w).io_Actual = ch->tx_offset;
                    ch->tx_offset = 0;
                    ser_reply(w, BTERR_ABORTED);
                }
                ser_chan_disconnect(ch);
            }
            ser_reply(io, BTERR_ABORTED);
            return;
        }

        if (ser_list_has(&ch->reads, io)) {
            Remove(NODE(io));
            RQ(io).io_Actual = 0;
            ser_reply(io, BTERR_ABORTED);
            return;
        }

        if (ser_list_has(&ch->writes, io)) {
            RQ(io).io_Actual = 0;
            if (LIST_FIRST(&ch->writes) == io) {
                RQ(io).io_Actual = ch->tx_offset;     /* bytes of it already sent */
                ch->tx_offset = 0;
            }
            Remove(NODE(io));
            ser_reply(io, BTERR_ABORTED);
            return;
        }

        if (ser_list_has(&ch->waits, io)) {
            Remove(NODE(io));
            ser_reply(io, BTERR_ABORTED);
            return;
        }
    }
    /* Not found: already completed. */
}

/* ---- handler table ----------------------------------------------------------- */

const struct DevHandler ser_dev_handlers[] = {
    { BTCMD_RFCOPEN,      DHF_READY, ser_cmd_open,      ser_cmd_abort },
    { BTCMD_RFCCLOSE,     DHF_READY, ser_cmd_close,     ser_cmd_abort },
    { BTCMD_RFCSETPARAMS, DHF_READY, ser_cmd_setparams, ser_cmd_abort },
    { BTCMD_RFCSERVICE,   DHF_READY, ser_cmd_service,   NULL },
    { CMD_READ,           DHF_READY, ser_cmd_read,      ser_cmd_abort },
    { CMD_WRITE,          DHF_READY, ser_cmd_write,     ser_cmd_abort },
    { 0, 0, NULL, NULL }
};
