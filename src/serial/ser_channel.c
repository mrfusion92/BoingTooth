/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

/*
 * P5, boingtooth.device side: channel table, handles, the single BTstack
 * RFCOMM packet handler, receive path with explicit credits, transmit path,
 * modem/line/port notifications, close and shutdown. BT task only.
 */

#include <exec/types.h>
#include <exec/lists.h>
#include <proto/exec.h>
#include <clib/alib_protos.h>
#include <string.h>

#include "btstack_event.h"
#include "btstack_util.h"
#include "serial/ser_internal.h"

#define RQ(io)          ((io)->iobt_Req)
#define LIST_EMPTY(l)   ((l)->lh_TailPred == (struct Node *)(l))
#define LIST_FIRST(l)   (LIST_EMPTY(l) ? NULL : (struct IOBTReq *)(l)->lh_Head)
#define NODE_NEXT(io)   ((io)->iobt_Req.io_Message.mn_Node.ln_Succ->ln_Succ == NULL ? \
                         NULL : (struct IOBTReq *)(io)->iobt_Req.io_Message.mn_Node.ln_Succ)

#define SER_CLOSE_GUARD_MS  5000   /* RFCOMM disconnect without CHANNEL_CLOSED */
#define SER_KICK_MS         1      /* deferred finish (rfcomm_disconnect refused) */

struct SerGlobals ser_g;

/* Request whose handler is running (see ser_reply). */
static struct IOBTReq *s_cur_io;
static BTErr           s_cur_err;
static UBYTE           s_cur_done;

static void ser_chan_timer_cb(btstack_timer_source_t *ts);

/* ---- completion ---------------------------------------------------------- */

void ser_reply(struct IOBTReq *io, BTErr err)
{
    if (io == s_cur_io) {
        s_cur_err = err;
        s_cur_done = 1;
        return;
    }
    dev_reply(io, err);
}

void ser_cur_begin(struct IOBTReq *io)
{
    s_cur_io = io;
    s_cur_err = BT_OK;
    s_cur_done = 0;
}

LONG ser_cur_end(LONG r)
{
    if (r == DEV_HELD && s_cur_done)
        r = s_cur_err;

    s_cur_io = NULL;
    s_cur_done = 0;
    return r;
}

/* ---- status mapping ------------------------------------------------------ */

BTErr ser_map_status(uint8_t status)
{
    BT_LOG(BTLOG_INFO, BTMOD_SER, "BTstack status 0x%02x", (unsigned)status);

    switch (status) {
    case ERROR_CODE_SUCCESS:
        return BT_OK;
    case ERROR_CODE_PAGE_TIMEOUT:
    case ERROR_CODE_CONNECTION_TIMEOUT:
    case L2CAP_CONNECTION_RESPONSE_RESULT_RTX_TIMEOUT:
        return BTERR_TIMEOUT;
    case ERROR_CODE_AUTHENTICATION_FAILURE:
    case ERROR_CODE_PIN_OR_KEY_MISSING:
    case ERROR_CODE_CONNECTION_REJECTED_DUE_TO_SECURITY_REASONS:
    case L2CAP_CONNECTION_RESPONSE_RESULT_REFUSED_SECURITY:
        return BTERR_AUTHFAIL;
    case ERROR_CODE_CONNECTION_REJECTED_DUE_TO_LIMITED_RESOURCES:
    case L2CAP_CONNECTION_RESPONSE_RESULT_REFUSED_PSM:
    case L2CAP_CONNECTION_RESPONSE_RESULT_REFUSED_RESOURCES:
        return BTERR_REJECTED;
    case BTSTACK_MEMORY_ALLOC_FAILED:
        return BTERR_NOMEM;
    case RFCOMM_MULTIPLEXER_STOPPED:
        return BTERR_NOTCONNECTED;
    default:
        return BTERR_CONNFAIL;
    }
}

/* ---- table and handles --------------------------------------------------- */

struct SerChannel *ser_chan_alloc(void)
{
    UBYTE i;

    for (i = 0; i < SER_MAX_CHANNELS; i++) {
        struct SerChannel *ch = &ser_g.chan[i];
        UBYTE gen;

        if (ch->state != SER_CS_FREE)
            continue;

        gen = ser_g.next_gen;
        if (gen == 0 || gen > SER_HANDLE_GEN_MAX)
            gen = 1;
        ser_g.next_gen = (gen >= SER_HANDLE_GEN_MAX) ? 1 : (UBYTE)(gen + 1);

        memset(ch, 0, sizeof(*ch));
        ch->slot = i;
        ch->gen = gen;
        ch->handle = SER_HANDLE_MAKE(gen, i);
        ch->line_out_pending = SER_LINE_NONE;
        ch->modem_out = BTRFC_MS_DEFAULT;
        ch->modem_in = BTRFC_MS_DEFAULT;
        ch->credits_out = SER_INITIAL_CREDITS;
        ch->seq = 1;
        NewList(&ch->reads);
        NewList(&ch->writes);
        NewList(&ch->waits);
        return ch;
    }
    return NULL;
}

/* Completes every request still attached to the channel with err. */
static void ser_chan_abort_all(struct SerChannel *ch, BTErr err)
{
    struct IOBTReq *io;

    io = ch->open_req;
    ch->open_req = NULL;
    if (io != NULL)
        ser_reply(io, err);

    io = ch->close_req;
    ch->close_req = NULL;
    if (io != NULL)
        ser_reply(io, err);

    while ((io = (struct IOBTReq *)RemHead(&ch->reads)) != NULL) {
        RQ(io).io_Actual = 0;
        ser_reply(io, err);
    }
    while ((io = (struct IOBTReq *)RemHead(&ch->writes)) != NULL) {
        RQ(io).io_Actual = ch->tx_offset;   /* only the head can be partly sent */
        ch->tx_offset = 0;
        ser_reply(io, err);
    }
    while ((io = (struct IOBTReq *)RemHead(&ch->waits)) != NULL)
        ser_reply(io, err);
}

/* Completes the queued writes with err; io_Actual = bytes already sent. */
static void ser_chan_fail_writes(struct SerChannel *ch, BTErr err)
{
    struct IOBTReq *io;

    while ((io = (struct IOBTReq *)RemHead(&ch->writes)) != NULL) {
        RQ(io).io_Actual = ch->tx_offset;
        ch->tx_offset = 0;
        ser_reply(io, err);
    }
}

void ser_chan_free(struct SerChannel *ch)
{
    ser_chan_abort_all(ch, BTERR_ABORTED);
    ser_chan_timer_stop(ch);
    ser_ring_free(&ch->rx);
    ch->state = SER_CS_FREE;
    ch->owner = NULL;
    ch->rfcomm_cid = 0;
}

struct SerChannel *ser_chan_by_handle(UWORD handle, const void *opener)
{
    LONG slot = SER_HANDLE_SLOT(handle);
    struct SerChannel *ch;

    if (slot < 0 || slot >= SER_MAX_CHANNELS)
        return NULL;

    ch = &ser_g.chan[slot];
    if (ch->state == SER_CS_FREE || ch->handle != handle)
        return NULL;
    if (opener == NULL || ch->owner != opener)
        return NULL;
    return ch;
}

struct SerChannel *ser_chan_by_cid(UWORD cid)
{
    UBYTE i;

    if (cid == 0)
        return NULL;

    for (i = 0; i < SER_MAX_CHANNELS; i++) {
        struct SerChannel *ch = &ser_g.chan[i];

        if (ch->state != SER_CS_FREE && ch->rfcomm_cid == cid)
            return ch;
    }
    return NULL;
}

UBYTE ser_chan_public_state(const struct SerChannel *ch)
{
    switch (ch->state) {
    case SER_CS_SDP_WAIT:
    case SER_CS_SDP_QUERY:
    case SER_CS_CONNECTING:
    case SER_CS_ACCEPTING:
        return BTRFC_STATE_CONNECTING;
    case SER_CS_OPEN:
        return BTRFC_STATE_OPEN;
    case SER_CS_DRAINING:
    case SER_CS_CLOSING:
    case SER_CS_ZOMBIE:
        return BTRFC_STATE_CLOSING;
    default:
        return BTRFC_STATE_CLOSED;
    }
}

/* ---- timers -------------------------------------------------------------- */

void ser_chan_timer_start(struct SerChannel *ch, ULONG ms)
{
    if (ch->timer_on)
        btstack_run_loop_remove_timer(&ch->timer);

    btstack_run_loop_set_timer_handler(&ch->timer, ser_chan_timer_cb);
    btstack_run_loop_set_timer_context(&ch->timer, ch);
    btstack_run_loop_set_timer(&ch->timer, ms);
    btstack_run_loop_add_timer(&ch->timer);
    ch->timer_on = 1;
}

void ser_chan_timer_stop(struct SerChannel *ch)
{
    if (ch->timer_on) {
        btstack_run_loop_remove_timer(&ch->timer);
        ch->timer_on = 0;
    }
}

static void ser_chan_timer_cb(btstack_timer_source_t *ts)
{
    struct SerChannel *ch = (struct SerChannel *)ts->context;

    ch->timer_on = 0;

    switch (ch->state) {
    case SER_CS_SDP_WAIT:
    case SER_CS_SDP_QUERY:
    case SER_CS_CONNECTING:
    case SER_CS_ACCEPTING:
        BT_LOG(BTLOG_INFO, BTMOD_SER, "open timeout, channel %u", (unsigned)ch->slot);
        ser_chan_cancel(ch, BTERR_TIMEOUT);
        break;
    case SER_CS_OPEN:
        if (ch->owner == NULL) {
            BT_LOG(BTLOG_INFO, BTMOD_SER, "parked channel %s expired", bd_addr_to_str(ch->addr));
            ch->close_reason = BTERR_TIMEOUT;
            ser_chan_disconnect(ch);
        }
        break;
    case SER_CS_DRAINING:
        ser_chan_fail_writes(ch, BTERR_ABORTED);
        ser_chan_disconnect(ch);
        break;
    case SER_CS_CLOSING:
        ser_chan_finish(ch, ch->close_reason != BT_OK ? ch->close_reason : BTERR_NOTCONNECTED);
        break;
    default:
        break;
    }
}

/* ---- profile and event reports ------------------------------------------- */

static BOOL ser_state_is_up(enum SerChanState st)
{
    return st == SER_CS_OPEN || st == SER_CS_DRAINING || st == SER_CS_CLOSING;
}

/* One report per device, not per channel: the first channel up and the last
   channel down. */
static void ser_report(const struct SerChannel *ch, UBYTE pstate, BTErr err)
{
    UBYTE i;

    for (i = 0; i < SER_MAX_CHANNELS; i++) {
        const struct SerChannel *o = &ser_g.chan[i];

        if (o != ch && o->service == ch->service && ser_state_is_up(o->state) &&
            memcmp(o->addr, ch->addr, 6) == 0)
            return;
    }
    core_profile_state(ser_profile_of(ch->service), ch->addr, BD_ADDR_TYPE_ACL, pstate, err);
}

void ser_post_state(const struct SerChannel *ch, UBYTE state, BTErr reason)
{
    struct BTEvent ev;

    dev_event_init(&ev, BTEV_RFC_STATE);
    dev_event_addr(&ev, ch->addr, BTADDR_CLASSIC);
    ev.be_Profile = ser_profb_of(ch->service);
    if (ch->owner != NULL)
        ev.be_Handle = ch->handle;      /* handles are private to the owner */
    ev.be_Status = err_to_ioerr(reason);
    ev.be_Detail = reason;
    ev.be_U.Rfc.State = state;
    ev.be_U.Rfc.Channel = ch->server_channel;
    ev.be_U.Rfc.Incoming = ch->incoming;
    ev.be_U.Rfc.MaxFrame = ch->max_frame;
    dev_post_event(&ev);
}

void ser_post_incoming(const struct SerChannel *ch)
{
    struct BTEvent ev;

    dev_event_init(&ev, BTEV_RFC_INCOMING);
    dev_event_addr(&ev, ch->addr, BTADDR_CLASSIC);
    ev.be_Profile = BTPROFB_SPP;
    ev.be_U.Rfc.State = BTRFC_STATE_OPEN;
    ev.be_U.Rfc.Channel = ch->server_channel;
    ev.be_U.Rfc.Incoming = 1;
    ev.be_U.Rfc.MaxFrame = ch->max_frame;
    dev_post_event(&ev);
}

/* ---- change notification ------------------------------------------------- */

void ser_chan_changed(struct SerChannel *ch)
{
    struct IOBTReq *io;

    ch->seq++;
    if (ch->seq == 0)
        ch->seq = 1;

    while ((io = (struct IOBTReq *)RemHead(&ch->waits)) != NULL) {
        ser_fill_status(ch, (struct BTRfcParams *)RQ(io).io_Data);
        ser_reply(io, BT_OK);
    }
}

/* ---- open, close, finish ------------------------------------------------- */

void ser_chan_complete_open(struct SerChannel *ch)
{
    struct IOBTReq *io = ch->open_req;
    struct BTRfcOpen *ro;

    ser_chan_timer_stop(ch);
    if (io == NULL)
        return;

    ch->open_req = NULL;
    ro = (struct BTRfcOpen *)RQ(io).io_Data;

    io->iobt_Handle = ch->handle;
    memcpy(io->iobt_Addr, ch->addr, 6);
    io->iobt_AddrType = BTADDR_CLASSIC;

    ro->ro_Channel = ch->server_channel;
    ro->ro_MaxFrame = ch->max_frame;
    ro->ro_Incoming = ch->incoming;
    ro->ro_RxBufSize = ch->rx.size;
    ro->ro_Deadline = 0;
    memset(ro->ro_ServiceName, 0, sizeof(ro->ro_ServiceName));
    strncpy(ro->ro_ServiceName, ch->service_name, sizeof(ro->ro_ServiceName) - 1);

    BT_LOG(BTLOG_INFO, BTMOD_SER, "channel %u open to %s (ch %u, frame %u, %s)",
           (unsigned)ch->slot, bd_addr_to_str(ch->addr), (unsigned)ch->server_channel,
           (unsigned)ch->max_frame, ch->incoming ? "incoming" : "outgoing");

    ser_post_state(ch, BTRFC_STATE_OPEN, BT_OK);
    ser_reply(io, BT_OK);
}

void ser_on_opened(const uint8_t *packet)
{
    uint8_t  status = rfcomm_event_channel_opened_get_status(packet);
    uint16_t cid = rfcomm_event_channel_opened_get_rfcomm_cid(packet);
    struct SerChannel *ch = ser_chan_by_cid(cid);
    struct IOBTReq *l;

    /* Event order safety: the cid is not stored yet while rfcomm_create_channel
       is still running. */
    if (ch == NULL && ser_g.creating != NULL && ser_g.creating->rfcomm_cid == 0) {
        ch = ser_g.creating;
        ch->rfcomm_cid = cid;
    }
    if (ch == NULL) {
        BT_LOG(BTLOG_DEBUG, BTMOD_SER, "opened event for unknown cid 0x%04x", (unsigned)cid);
        return;
    }

    if (status != ERROR_CODE_SUCCESS) {
        BT_LOG(BTLOG_INFO, BTMOD_SER, "channel %u failed", (unsigned)ch->slot);
        ser_chan_finish(ch, ser_map_status(status));
        return;
    }

    ch->rfcomm_cid = cid;
    ch->max_frame = rfcomm_event_channel_opened_get_max_frame_size(packet);
    ch->server_channel = rfcomm_event_channel_opened_get_server_channel(packet);
    ch->incoming = rfcomm_event_channel_opened_get_incoming(packet) ? 1 : 0;
    rfcomm_event_channel_opened_get_bd_addr(packet, ch->addr);

    /* Cancelled while connecting, or no usable ring: nobody wants the link. */
    if (ch->state != SER_CS_ZOMBIE &&
        (ch->max_frame == 0 ||
         (ch->rx.size < 2UL * ch->max_frame && !ser_ring_resize(&ch->rx, 2UL * ch->max_frame)))) {
        BTErr err = (ch->max_frame == 0) ? BTERR_PROTOCOL : BTERR_NOMEM;

        l = ch->open_req;
        ch->open_req = NULL;
        ch->owner = NULL;
        ser_chan_timer_stop(ch);
        ch->state = SER_CS_ZOMBIE;
        if (l != NULL)
            ser_reply(l, err);
    }

    if (ch->state == SER_CS_ZOMBIE) {
        if (rfcomm_disconnect(cid) != ERROR_CODE_SUCCESS)
            ser_chan_free(ch);
        return;
    }

    ch->state = SER_CS_OPEN;
    ch->credits_out = SER_INITIAL_CREDITS;
    ser_chan_timer_stop(ch);
    ser_report(ch, CORE_PSTATE_CONNECTED, BT_OK);

    /* A listener may have appeared while the incoming channel was setting up. */
    if (ch->owner == NULL && ch->incoming && ch->service == SER_SVC_SPP) {
        l = ser_cmd_find_listener(ch->addr, SER_SPP_SERVER_CHANNEL);
        if (l != NULL) {
            ser_cmd_listener_remove(l);
            ch->owner = dev_opener(l);
            ch->open_req = l;
        }
    }

    ser_chan_grant_credits(ch);

    if (ch->owner != NULL) {
        ser_chan_complete_open(ch);
    } else {
        BT_LOG(BTLOG_INFO, BTMOD_SER, "incoming from %s parked", bd_addr_to_str(ch->addr));
        ser_chan_timer_start(ch, SER_PARK_TIMEOUT_MS);
        ser_post_incoming(ch);
    }

    ser_chan_kick_tx(ch);
}

void ser_chan_cancel(struct SerChannel *ch, BTErr reason)
{
    struct IOBTReq *io = ch->open_req;

    ch->open_req = NULL;
    ch->owner = NULL;
    ser_chan_timer_stop(ch);
    ch->state = SER_CS_ZOMBIE;     /* freed by the pending BTstack callback */

    if (io != NULL)
        ser_reply(io, reason);
}

void ser_chan_disconnect(struct SerChannel *ch)
{
    uint8_t st = ERROR_CODE_UNKNOWN_CONNECTION_IDENTIFIER;

    ch->state = SER_CS_CLOSING;
    if (ch->rfcomm_cid != 0)
        st = rfcomm_disconnect(ch->rfcomm_cid);

    if (st == ERROR_CODE_UNKNOWN_CONNECTION_IDENTIFIER) {
        /* Nothing to wait for: finish from the run loop, never from here, so
           that a handler still running does not see its request replied. */
        ser_chan_timer_start(ch, SER_KICK_MS);
    } else {
        if (st != ERROR_CODE_SUCCESS)
            BT_LOG(BTLOG_DEBUG, BTMOD_SER, "rfcomm_disconnect status 0x%02x", (unsigned)st);
        ser_chan_timer_start(ch, SER_CLOSE_GUARD_MS);
    }
}

void ser_on_closed(struct SerChannel *ch)
{
    ser_chan_finish(ch, ch->close_reason != BT_OK ? ch->close_reason : BTERR_NOTCONNECTED);
}

void ser_chan_complete_reads(struct SerChannel *ch)
{
    struct IOBTReq *io;

    while (ser_ring_count(&ch->rx) != 0 && (io = LIST_FIRST(&ch->reads)) != NULL) {
        RQ(io).io_Actual = ser_ring_get(&ch->rx, (UBYTE *)RQ(io).io_Data, RQ(io).io_Length);
        Remove(&RQ(io).io_Message.mn_Node);
        ser_reply(io, BT_OK);
    }
    ser_chan_grant_credits(ch);
}

void ser_chan_finish(struct SerChannel *ch, BTErr reason)
{
    struct IOBTReq *io;
    BOOL was_up = ser_state_is_up(ch->state);
    BOOL had_open = (ch->open_req != NULL);
    BOOL keep;

    ser_chan_timer_stop(ch);

    if (was_up)
        ser_report(ch, CORE_PSTATE_DISCONNECTED, reason);

    io = ch->open_req;
    ch->open_req = NULL;
    if (io != NULL)
        ser_reply(io, reason != BT_OK ? reason : BTERR_NOTCONNECTED);

    ch->state = SER_CS_CLOSED;

    /* What the ring still holds can be read; the rest of the reads fail. */
    ser_chan_complete_reads(ch);
    while ((io = (struct IOBTReq *)RemHead(&ch->reads)) != NULL) {
        RQ(io).io_Actual = 0;
        ser_reply(io, BTERR_NOTCONNECTED);
    }
    while ((io = (struct IOBTReq *)RemHead(&ch->writes)) != NULL) {
        RQ(io).io_Actual = ch->tx_offset;
        ch->tx_offset = 0;
        ser_reply(io, BTERR_NOTCONNECTED);
    }
    ser_chan_changed(ch);               /* waits see BTRFC_STATE_CLOSED */

    if (was_up) {
        BT_LOG(BTLOG_INFO, BTMOD_SER, "channel %u to %s closed (%s)", (unsigned)ch->slot,
               bd_addr_to_str(ch->addr), err_name(reason));
        ser_post_state(ch, BTRFC_STATE_CLOSED, reason);
    }

    io = ch->close_req;
    ch->close_req = NULL;
    keep = (ch->owner != NULL && io == NULL && !had_open);
    if (io != NULL)
        ser_reply(io, BT_OK);

    if (!keep)
        ser_chan_free(ch);
}

/* ---- receive path -------------------------------------------------------- */

void ser_chan_grant_credits(struct SerChannel *ch)
{
    ULONG room, target;

    if (ch->state != SER_CS_OPEN || ch->max_frame == 0)
        return;

    room = ser_ring_free_space(&ch->rx) / ch->max_frame;
    target = ch->rx_paused ? 0 : ((room > SER_MAX_CREDITS) ? SER_MAX_CREDITS : room);

    if (target <= ch->credits_out)
        return;
    if (ch->credits_out != 0 && (target - ch->credits_out) < SER_CREDIT_BATCH)
        return;

    if (rfcomm_grant_credits(ch->rfcomm_cid, (uint8_t)(target - ch->credits_out)) == ERROR_CODE_SUCCESS)
        ch->credits_out = (UBYTE)target;
}

void ser_on_data(struct SerChannel *ch, const UBYTE *data, UWORD len)
{
    struct IOBTReq *io;
    ULONG left = len;

    if (ch->state != SER_CS_OPEN && ch->state != SER_CS_DRAINING)
        return;

    if (ch->credits_out != 0)
        ch->credits_out--;                      /* one credit per non-empty frame */

    /* Pending reads exist only while the ring is empty: stream semantics, each
       read takes what it can and completes. */
    while (left != 0 && (io = LIST_FIRST(&ch->reads)) != NULL) {
        ULONG n = RQ(io).io_Length;

        if (n > left)
            n = left;
        memcpy(RQ(io).io_Data, data, n);
        RQ(io).io_Actual = n;
        data += n;
        left -= n;
        Remove(&RQ(io).io_Message.mn_Node);
        ser_reply(io, BT_OK);
    }

    if (left != 0 && ser_ring_put(&ch->rx, data, left) < left) {
        /* Only a remote that ignores its credits gets here. */
        BT_LOG(BTLOG_WARN, BTMOD_SER, "receive overrun on channel %u", (unsigned)ch->slot);
        ch->line_in |= BTRFC_LS_OVERRUN;
        if (rfcomm_send_local_line_status(ch->rfcomm_cid, LINE_STATUS_OVERRUN_ERROR) != ERROR_CODE_SUCCESS) {
            ch->line_out_pending = LINE_STATUS_OVERRUN_ERROR;
            ser_chan_kick_tx(ch);
        }
        ser_chan_changed(ch);
    }

    ch->rx_bytes += len;
    ser_chan_grant_credits(ch);
}

/* ---- transmit path ------------------------------------------------------- */

void ser_chan_kick_tx(struct SerChannel *ch)
{
    if (ch->state != SER_CS_OPEN && ch->state != SER_CS_DRAINING)
        return;
    if (LIST_EMPTY(&ch->writes) && ch->line_out_pending == SER_LINE_NONE && ch->state != SER_CS_DRAINING)
        return;
    if (ch->can_send_requested)
        return;

    /* BTstack may emit CAN_SEND_NOW inside the call: flag first. */
    ch->can_send_requested = 1;
    if (rfcomm_request_can_send_now_event(ch->rfcomm_cid) != ERROR_CODE_SUCCESS)
        ch->can_send_requested = 0;
}

void ser_chan_send_frame(struct SerChannel *ch)
{
    struct IOBTReq *io;

    if (ch->state != SER_CS_OPEN && ch->state != SER_CS_DRAINING)
        return;

    if (ch->line_out_pending != SER_LINE_NONE &&
        rfcomm_send_local_line_status(ch->rfcomm_cid, ch->line_out_pending) == ERROR_CODE_SUCCESS)
        ch->line_out_pending = SER_LINE_NONE;

    io = LIST_FIRST(&ch->writes);
    if (io != NULL) {
        UBYTE *buf;
        ULONG limit, pos = 0, off = ch->tx_offset;
        struct IOBTReq *w;
        uint8_t st;

        if (!rfcomm_can_send_packet_now(ch->rfcomm_cid)) {
            ser_chan_kick_tx(ch);
            return;
        }

        rfcomm_reserve_packet_buffer();
        buf = rfcomm_get_outgoing_buffer();
        limit = (ch->max_frame < SER_TX_FRAME_MAX) ? ch->max_frame : SER_TX_FRAME_MAX;

        /* Coalesce small writes into one frame. */
        for (w = io; w != NULL && pos < limit; w = NODE_NEXT(w)) {
            ULONG take = RQ(w).io_Length - off;

            if (take > limit - pos)
                take = limit - pos;
            memcpy(buf + pos, (UBYTE *)RQ(w).io_Data + off, take);
            pos += take;
            off = 0;
        }

        st = rfcomm_send_prepared(ch->rfcomm_cid, (uint16_t)pos);

        if (st == ERROR_CODE_SUCCESS) {
            ULONG sent = pos;

            ch->tx_bytes += pos;
            while (sent != 0 && (w = LIST_FIRST(&ch->writes)) != NULL) {
                ULONG remain = RQ(w).io_Length - ch->tx_offset;

                if (sent >= remain) {
                    sent -= remain;
                    ch->tx_offset = 0;
                    Remove(&RQ(w).io_Message.mn_Node);
                    RQ(w).io_Actual = RQ(w).io_Length;
                    ser_reply(w, BT_OK);
                } else {
                    ch->tx_offset += sent;
                    sent = 0;
                }
            }
        } else if (st != BTSTACK_ACL_BUFFERS_FULL && st != RFCOMM_NO_OUTGOING_CREDITS &&
                   st != RFCOMM_AGGREGATE_FLOW_OFF) {
            /* Nothing is consumed for the three transient statuses (BTstack
               already released the buffer); anything else fails the head. */
            BT_LOG(BTLOG_WARN, BTMOD_SER, "rfcomm_send_prepared status 0x%02x", (unsigned)st);
            Remove(&RQ(io).io_Message.mn_Node);
            RQ(io).io_Actual = ch->tx_offset;
            ch->tx_offset = 0;
            ser_reply(io, BTERR_CONNFAIL);
        }
    }

    if (!LIST_EMPTY(&ch->writes) || ch->line_out_pending != SER_LINE_NONE)
        ser_chan_kick_tx(ch);
    else if (ch->state == SER_CS_DRAINING)
        ser_chan_disconnect(ch);
}

/* ---- RPN ----------------------------------------------------------------- */

void ser_rpn_to_cfg(const uint8_t *packet, struct BTRfcPortCfg *cfg)
{
    UBYTE baud = (UBYTE)rfcomm_event_port_configuration_get_baud_rate(packet);

    cfg->pc_Baud = (baud <= BTRFC_BAUD_230400) ? baud : BTRFC_BAUD_9600;
    cfg->pc_DataBits = (UBYTE)(5 + ((UBYTE)rfcomm_event_port_configuration_get_data_bits(packet) & 3));
    cfg->pc_StopBits = ((UBYTE)rfcomm_event_port_configuration_get_stop_bits(packet) & 1) ? 2 : 1;

    switch ((UBYTE)rfcomm_event_port_configuration_get_parity(packet)) {
    case RPN_PARITY_ODD:
        cfg->pc_Parity = BTRFC_PARITY_ODD;
        break;
    case RPN_PARITY_EVEN:
        cfg->pc_Parity = BTRFC_PARITY_EVEN;
        break;
    case RPN_PARITY_MARK:
        cfg->pc_Parity = BTRFC_PARITY_MARK;
        break;
    case RPN_PARITY_SPACE:
        cfg->pc_Parity = BTRFC_PARITY_SPACE;
        break;
    default:
        cfg->pc_Parity = BTRFC_PARITY_NONE;
        break;
    }

    cfg->pc_FlowCtl = rfcomm_event_port_configuration_get_flow_control(packet);
    cfg->pc_Xon = rfcomm_event_port_configuration_get_xon(packet);
    cfg->pc_Xoff = rfcomm_event_port_configuration_get_xoff(packet);
}

/* ---- the BTstack packet handler ------------------------------------------ */

void ser_packet_handler(uint8_t type, uint16_t channel, uint8_t *packet, uint16_t size)
{
    struct SerChannel *ch;
    uint16_t cid;
    UBYTE ls;

    if (type == RFCOMM_DATA_PACKET) {
        ch = ser_chan_by_cid(channel);
        if (ch != NULL)
            ser_on_data(ch, packet, size);
        return;
    }
    if (type != HCI_EVENT_PACKET)
        return;

    switch (hci_event_packet_get_type(packet)) {
    case RFCOMM_EVENT_INCOMING_CONNECTION:
        ser_spp_on_incoming(packet);
        break;

    case RFCOMM_EVENT_CHANNEL_OPENED:
        ser_on_opened(packet);
        break;

    case RFCOMM_EVENT_CHANNEL_CLOSED:
        ch = ser_chan_by_cid(rfcomm_event_channel_closed_get_rfcomm_cid(packet));
        if (ch != NULL)
            ser_on_closed(ch);
        break;

    case RFCOMM_EVENT_CAN_SEND_NOW:
        ch = ser_chan_by_cid(rfcomm_event_can_send_now_get_rfcomm_cid(packet));
        if (ch != NULL) {
            ch->can_send_requested = 0;
            ser_chan_send_frame(ch);
        }
        break;

    case RFCOMM_EVENT_REMOTE_MODEM_STATUS: {
        /* The length byte of this event is wrong in BTstack; only the getters
           are used. It can arrive before CHANNEL_OPENED. */
        UBYTE ms;

        ch = ser_chan_by_cid(rfcomm_event_remote_modem_status_get_rfcomm_cid(packet));
        if (ch == NULL)
            break;
        ms = (UBYTE)(rfcomm_event_remote_modem_status_get_modem_status(packet) & SER_MS_MASK_IN);
        if (ms != ch->modem_in) {
            ch->modem_in = ms;
            ser_chan_changed(ch);
        }
        break;
    }

    case RFCOMM_EVENT_REMOTE_LINE_STATUS:
        cid = rfcomm_event_remote_line_status_get_rfcomm_cid(packet);
        ch = ser_chan_by_cid(cid);
        if (ch == NULL)
            break;
        switch (rfcomm_event_remote_line_status_get_line_status(packet)) {
        case LINE_STATUS_OVERRUN_ERROR:
            ls = BTRFC_LS_OVERRUN;
            break;
        case LINE_STATUS_PARITY_ERORR:
            ls = BTRFC_LS_PARITY;
            break;
        case LINE_STATUS_FRAMING_ERROR:
            ls = BTRFC_LS_FRAMING;
            break;
        default:
            ls = 0;
            break;
        }
        if (ls != 0) {
            ch->line_in |= ls;
            ser_chan_changed(ch);
        }
        break;

    case RFCOMM_EVENT_PORT_CONFIGURATION:
        ch = ser_chan_by_cid(rfcomm_event_port_configuration_get_rfcomm_cid(packet));
        if (ch == NULL)
            break;
        /* remote == 0: the remote's RPN command (BTstack also emits its
           defaults once when the channel opens); remote == 1: the answer to
           BTRFCP_QUERYPEER. */
        ser_rpn_to_cfg(packet, &ch->peer_cfg);
        ch->peer_cfg.pc_Valid = rfcomm_event_port_configuration_get_remote(packet) ? 2 : 1;
        ser_chan_changed(ch);
        break;

    default:
        break;
    }
}

/* ---- package entry points ------------------------------------------------ */

BTErr ser_init(void)
{
    BTErr err;
    UBYTE i;

    memset(&ser_g, 0, sizeof(ser_g));
    ser_g.next_gen = 1;
    NewList(&ser_g.listeners);
    for (i = 0; i < SER_MAX_CHANNELS; i++)
        ser_g.chan[i].slot = i;

    err = ser_spp_init();
    if (err != BT_OK)
        return err;

    err = ser_obex_init();
    if (err != BT_OK)
        ser_spp_shutdown();
    return err;
}

void ser_shutdown(void)
{
    struct IOBTReq *io;
    UBYTE i;

    while ((io = (struct IOBTReq *)RemHead(&ser_g.listeners)) != NULL)
        ser_reply(io, BTERR_ABORTED);

    if (ser_g.listen_timer_on) {
        btstack_run_loop_remove_timer(&ser_g.listen_timer);
        ser_g.listen_timer_on = 0;
    }

    for (i = 0; i < SER_MAX_CHANNELS; i++) {
        struct SerChannel *ch = &ser_g.chan[i];

        if (ch->state == SER_CS_FREE)
            continue;
        if (ch->rfcomm_cid != 0 && (ch->state == SER_CS_OPEN || ch->state == SER_CS_DRAINING))
            (void)rfcomm_disconnect(ch->rfcomm_cid);
        ser_chan_free(ch);
    }

    ser_obex_shutdown();
    ser_spp_shutdown();
}

void ser_opener_gone(APTR opener)
{
    struct IOBTReq *io, *next;
    UBYTE i;

    ser_obex_opener_gone(opener);

    for (io = LIST_FIRST(&ser_g.listeners); io != NULL; io = next) {
        next = NODE_NEXT(io);
        if (dev_opener(io) == opener) {
            Remove(&RQ(io).io_Message.mn_Node);
            ser_reply(io, BTERR_ABORTED);
        }
    }

    for (i = 0; i < SER_MAX_CHANNELS; i++) {
        struct SerChannel *ch = &ser_g.chan[i];

        if (ch->state == SER_CS_FREE || ch->owner != opener)
            continue;

        if (ch->open_req != NULL) {
            ser_chan_cancel(ch, BTERR_ABORTED);
            continue;
        }

        ser_chan_abort_all(ch, BTERR_ABORTED);

        switch (ch->state) {
        case SER_CS_OPEN:
        case SER_CS_DRAINING:
            /* As RFCCLOSE without the drain; the slot is freed on close. */
            ch->owner = NULL;
            ch->close_reason = BTERR_ABORTED;
            ser_chan_disconnect(ch);
            break;
        case SER_CS_CLOSED:
            ser_chan_free(ch);
            break;
        default:
            ch->owner = NULL;
            break;
        }
    }
}

void ser_get_info(struct SerInfo *info)
{
    struct IOBTReq *io;
    UBYTE i;

    memset(info, 0, sizeof(*info));

    for (i = 0; i < SER_MAX_CHANNELS; i++) {
        const struct SerChannel *ch = &ser_g.chan[i];
        struct SerChanInfo *ci;

        if (ch->state == SER_CS_FREE || info->NumChannels >= SER_INFO_MAX)
            continue;

        ci = &info->Chan[info->NumChannels++];
        memcpy(ci->Address, ch->addr, 6);
        ci->ServerChannel = ch->server_channel;
        ci->State = ser_chan_public_state(ch);
        ci->Incoming = ch->incoming;
        ci->Parked = (ch->owner == NULL && ch->incoming &&
                      (ch->state == SER_CS_OPEN || ch->state == SER_CS_ACCEPTING)) ? 1 : 0;
        ci->CreditsOut = ch->credits_out;
        ci->RxBytes = ch->rx_bytes;
        ci->TxBytes = ch->tx_bytes;
        ci->RxBuffered = ser_ring_count(&ch->rx);
        ci->RxBufSize = ch->rx.size;
    }

    for (io = LIST_FIRST(&ser_g.listeners); io != NULL; io = NODE_NEXT(io))
        info->NumListeners++;
}
