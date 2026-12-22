/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

/*
 * BTCMD_STREAM* of boingtooth.device: stream handles (one A2DP and one HFP
 * stream at a time), request validation, the command table of the package
 * and the request list helpers shared by aud_a2dp.c and aud_hfp.c.
 */

#include <proto/exec.h>

#include "audio/aud_internal.h"

#include "btstack_util.h"
#include "common/libc_min.h"

/* ---------------------------------------------------------------------- */
/* Request lists                                                            */
/* ---------------------------------------------------------------------- */

void aud_req_add_tail(struct MinList *l, struct IOBTReq *io)
{
    AddTail((struct List *)l, (struct Node *)AUD_REQ_NODE(io));
}

void aud_req_remove(struct IOBTReq *io)
{
    Remove((struct Node *)AUD_REQ_NODE(io));
}

struct IOBTReq *aud_req_head(struct MinList *l)
{
    if (l->mlh_Head->mln_Succ == NULL)
        return NULL;
    return AUD_NODE_REQ(l->mlh_Head);
}

struct IOBTReq *aud_req_rem_head(struct MinList *l)
{
    struct Node *n = RemHead((struct List *)l);

    return (struct IOBTReq *)n;
}

/* ---------------------------------------------------------------------- */
/* Slots and handles                                                        */
/* ---------------------------------------------------------------------- */

static UBYTE aud_gen_counter;

static void aud_list_init(struct MinList *l)
{
    l->mlh_Head = (struct MinNode *)&l->mlh_Tail;
    l->mlh_Tail = NULL;
    l->mlh_TailPred = (struct MinNode *)&l->mlh_Head;
}

struct AudStream *aud_stream_by_handle(UWORD handle)
{
    UBYTE slot = AUD_HANDLE_SLOT(handle);
    struct AudStream *s;

    if (slot >= AUD_NUM_SLOTS)
        return NULL;
    s = &aud_streams[slot];
    if (s->kind == 0 || s->handle != handle)
        return NULL;
    return s;
}

/* The stream the request's handle names, owned by the request's opener. */
static struct AudStream *aud_lookup(const struct IOBTReq *io)
{
    struct AudStream *s = aud_stream_by_handle(io->iobt_Handle);

    if (s == NULL || s->opener != dev_opener(io))
        return NULL;
    return s;
}

static UBYTE aud_slot_of(const struct AudStream *s)
{
    return (UBYTE)(s - aud_streams);
}

static ULONG aud_stream_volume(UBYTE slot)
{
    return (slot == AUD_SLOT_A2DP) ? aud_a2dp.volume : aud_hfp.spk_gain;
}

/* ---------------------------------------------------------------------- */
/* State and waiters                                                        */
/* ---------------------------------------------------------------------- */

static void aud_ctrl_fill_state(UBYTE slot, struct BTStreamCtrl *c)
{
    struct AudStream *s = &aud_streams[slot];

    c->bsc_State = s->state;
    c->bsc_Value = (LONG)aud_stream_volume(slot);
    s->last_volume_reported = (UWORD)aud_stream_volume(slot);
}

void aud_stream_wake_waiters(UBYTE slot)
{
    struct AudStream *s = &aud_streams[slot];
    struct MinNode *n, *next;

    for (n = s->waitq.mlh_Head; n->mln_Succ != NULL; n = next) {
        struct IOBTReq *io = AUD_NODE_REQ(n);
        struct BTStreamCtrl *c = (struct BTStreamCtrl *)io->iobt_Req.io_Data;

        next = n->mln_Succ;
        if (s->state != c->bsc_State || (UWORD)aud_stream_volume(slot) != s->last_volume_reported) {
            aud_req_remove(io);
            aud_ctrl_fill_state(slot, c);
            io->iobt_Req.io_Actual = sizeof(*c);
            dev_reply(io, BT_OK);
        }
    }
}

void aud_stream_set_state(UBYTE slot, UBYTE state, BTErr reason)
{
    struct AudStream *s = &aud_streams[slot];

    if (s->kind == 0)
        return;
    if (s->state == state && reason == BT_OK)
        return;
    s->state = state;
    aud_post_stream_state(slot, reason);
    aud_stream_wake_waiters(slot);
}

/* ---------------------------------------------------------------------- */
/* STREAMOPEN                                                               */
/* ---------------------------------------------------------------------- */

static void aud_fill_params(UBYTE slot, struct BTStreamParams *sp)
{
    UBYTE in_flags = (UBYTE)(sp->sp_Flags & (BTSOF_CONNECT | BTSOF_WAIT));

    sp->sp_Flags = in_flags;
    sp->sp_Reserved = 0;
    sp->sp_Reserved2 = 0;
    sp->sp_QueueChunks = 0;
    sp->sp_SbcBlocks = sp->sp_SbcSubbands = sp->sp_SbcAllocation = sp->sp_SbcChannelMode = 0;
    sp->sp_SbcMinBitpool = sp->sp_SbcMaxBitpool = sp->sp_SbcBitpool = sp->sp_FramesPerChunk = 0;
    sp->sp_MaxChunkBytes = 0;
    sp->sp_ScoBytes = 0;
    sp->sp_DelayUs = 0;
    if (slot == AUD_SLOT_A2DP) {
        sp->sp_Codec = BTCODEC_SBC;
        sp->sp_Channels = (aud_a2dp.channel_mode == BTSBC_MONO) ? 1 : 2;
        sp->sp_SampleRate = aud_a2dp.rate;
        sp->sp_SbcBlocks = aud_a2dp.blocks;
        sp->sp_SbcSubbands = aud_a2dp.subbands;
        sp->sp_SbcAllocation = aud_a2dp.allocation;
        sp->sp_SbcChannelMode = aud_a2dp.channel_mode;
        sp->sp_SbcMinBitpool = aud_a2dp.min_bp;
        sp->sp_SbcMaxBitpool = aud_a2dp.max_bp;
        sp->sp_SbcBitpool = aud_a2dp.start_bp;
        sp->sp_FramesPerChunk = aud_a2dp.frames_per_chunk;
        sp->sp_MaxChunkBytes = (aud_a2dp.max_payload > 1) ? (UWORD)(aud_a2dp.max_payload - 1) : 0;
        sp->sp_QueueChunks = AUD_A2DP_QUEUE_MAX;
        sp->sp_Volume = aud_a2dp.volume;
        sp->sp_DelayUs = (ULONG)aud_a2dp.delay_100us * 100UL;
        if (aud_a2dp.abs_volume_supported)
            sp->sp_Flags |= BTSOF_ABSVOLUME;
        if (aud_a2dp.delay_reporting)
            sp->sp_Flags |= BTSOF_DELAYREP;
        bd_addr_copy(sp->sp_Address, aud_a2dp.addr);
    } else {
        sp->sp_Codec = aud_hfp.codec;
        sp->sp_Channels = 1;
        sp->sp_SampleRate = (aud_hfp.codec == BTCODEC_MSBC) ? 16000 : 8000;
        sp->sp_ScoBytes = aud_hfp.sco_payload;
        sp->sp_Volume = aud_hfp.spk_gain;
        bd_addr_copy(sp->sp_Address, aud_hfp.addr);
    }
}

static void aud_slot_free(UBYTE slot)
{
    struct AudStream *s = &aud_streams[slot];

    s->kind = 0;
    s->state = BTSS_CLOSED;
    s->opener = NULL;
    s->open_req = NULL;
    s->open_flags = 0;
}

void aud_stream_complete_open(UBYTE slot, BTErr err)
{
    struct AudStream *s = &aud_streams[slot];
    struct IOBTReq *io = s->open_req;

    if (io == NULL)
        return;
    s->open_req = NULL;
    if (err == BT_OK) {
        aud_fill_params(slot, (struct BTStreamParams *)io->iobt_Req.io_Data);
        s->last_volume_reported = (UWORD)aud_stream_volume(slot);
        io->iobt_Handle = s->handle;
        io->iobt_Req.io_Actual = sizeof(struct BTStreamParams);
        dev_reply(io, BT_OK);
    } else {
        aud_slot_free(slot);
        io->iobt_Handle = BT_NO_HANDLE;
        dev_reply(io, err);
    }
}

LONG aud_cmd_open(struct IOBTReq *io)
{
    struct BTStreamParams *sp = (struct BTStreamParams *)io->iobt_Req.io_Data;
    struct AudStream *s;
    bd_addr_t addr;
    BOOL connected;
    UBYTE slot;
    BTErr err;
    LONG r;

    if (sp == NULL)
        return BTERR_BADPARAM;
    if (io->iobt_Req.io_Length < sizeof(*sp))
        return BTERR_BADLENGTH;
    if (sp->sp_Kind == BTSTREAM_A2DP)
        slot = AUD_SLOT_A2DP;
    else if (sp->sp_Kind == BTSTREAM_HFP)
        slot = AUD_SLOT_HFP;
    else
        return BTERR_BADPARAM;
    s = &aud_streams[slot];
    if (s->kind != 0)
        return BTERR_BUSY;

    err = aud_resolve_device(sp->sp_Kind, io->iobt_Addr, addr, &connected);
    UNUSED(connected);
    if (err != BT_OK) {
        if (!(sp->sp_Flags & BTSOF_WAIT))
            return err;
        memset(addr, 0, sizeof(bd_addr_t));       /* wait for any device */
    }

    if (++aud_gen_counter == 0)
        aud_gen_counter = 1;
    s->kind = sp->sp_Kind;
    s->state = BTSS_CONNECTING;
    s->gen = aud_gen_counter;
    s->handle = AUD_HANDLE(s->gen, slot);
    s->open_flags = sp->sp_Flags;
    s->pref_rate = sp->sp_SampleRate;
    s->opener = dev_opener(io);
    s->open_req = io;
    s->last_volume_reported = (UWORD)aud_stream_volume(slot);
    aud_list_init(&s->waitq);
    memcpy(io->iobt_Addr, addr, 6);
    io->iobt_AddrType = BTADDR_CLASSIC;

    if (slot == AUD_SLOT_A2DP)
        r = aud_a2dp_open(s, addr, sp->sp_Flags, sp->sp_SampleRate);
    else
        r = aud_hfp_open(s, addr, sp->sp_Flags);

    if (r == DEV_HELD)
        return DEV_HELD;               /* may already be replied: completion ran inside */
    if (s->open_req != io)
        return DEV_HELD;               /* completed (and replied) by the callee */
    s->open_req = NULL;
    if (r < 0) {
        aud_slot_free(slot);
        return (BTErr)r;
    }
    /* open at once */
    if (slot == AUD_SLOT_HFP)
        aud_stream_set_state(slot, (aud_hfp.state == HFS_AUDIO_ON) ? BTSS_STREAMING : BTSS_OPEN, BT_OK);
    aud_fill_params(slot, sp);
    io->iobt_Handle = s->handle;
    io->iobt_Req.io_Actual = sizeof(*sp);
    return BT_OK;
}

/* ---------------------------------------------------------------------- */
/* STREAMWRITE / STREAMREAD                                                 */
/* ---------------------------------------------------------------------- */

LONG aud_cmd_write(struct IOBTReq *io)
{
    struct AudStream *s = aud_lookup(io);

    io->iobt_Req.io_Actual = 0;
    io->iobt_Req.io_Offset = 0;
    if (s == NULL)
        return BTERR_BADHANDLE;

    if (s->kind == BTSTREAM_A2DP) {
        const struct BTAudioChunk *c = (const struct BTAudioChunk *)io->iobt_Req.io_Data;

        if (s->state == BTSS_LOST || s->state == BTSS_CLOSED || s->state == BTSS_CONNECTING)
            return (s->state == BTSS_CONNECTING) ? BTERR_NOTREADY : BTERR_NOTCONNECTED;
        if (aud_a2dp.state != A2S_STREAMING)
            return BTERR_NOTREADY;
        if (c == NULL || io->iobt_Req.io_Length < BTCHUNK_HDRSIZE)
            return BTERR_BADLENGTH;
        if (c->bach_Version != BTCHUNK_VERSION || c->bach_Codec != BTCODEC_SBC ||
            c->bach_Bytes == 0 || (c->bach_SbcHeader & 0x0F) == 0 || c->bach_Samples == 0)
            return BTERR_BADPARAM;
        if (io->iobt_Req.io_Length != (ULONG)BTCHUNK_HDRSIZE + c->bach_Bytes)
            return BTERR_BADLENGTH;
        if (aud_a2dp.max_payload != 0 && (UWORD)(c->bach_Bytes + 1) > aud_a2dp.max_payload)
            return BTERR_BADLENGTH;
        aud_a2dp_write(io);
        return DEV_HELD;
    }

    if (io->iobt_Req.io_Length == 0 || io->iobt_Req.io_Data == NULL)
        return BT_OK;
    aud_hfp_write(io);
    return DEV_HELD;
}

LONG aud_cmd_read(struct IOBTReq *io)
{
    struct AudStream *s = aud_lookup(io);

    io->iobt_Req.io_Actual = 0;
    if (s == NULL)
        return BTERR_BADHANDLE;
    if (s->kind != BTSTREAM_HFP)
        return BTERR_UNSUPPORTED;
    if (io->iobt_Req.io_Data == NULL || io->iobt_Req.io_Length < BTSCOREC_HDRSIZE)
        return BTERR_BADLENGTH;
    aud_hfp_read(io);
    return DEV_HELD;
}

/* ---------------------------------------------------------------------- */
/* STREAMCTRL                                                               */
/* ---------------------------------------------------------------------- */

static void aud_hfp_flush_writes(void)
{
    struct IOBTReq *w;

    while ((w = aud_req_rem_head(&aud_hfp.writeq)) != NULL)
        dev_reply(w, BTERR_ABORTED);
    aud_hfp.tx_rd = aud_hfp.tx_wr = 0;
}

LONG aud_cmd_ctrl(struct IOBTReq *io)
{
    struct AudStream *s = aud_lookup(io);
    struct BTStreamCtrl *c = (struct BTStreamCtrl *)io->iobt_Req.io_Data;
    UBYTE slot;

    if (s == NULL)
        return BTERR_BADHANDLE;
    if (c == NULL || io->iobt_Req.io_Length < sizeof(*c))
        return BTERR_BADLENGTH;
    slot = aud_slot_of(s);
    io->iobt_Req.io_Actual = sizeof(*c);

    switch (c->bsc_Op) {
    case BTSCTL_START:
        if (slot != AUD_SLOT_A2DP)
            return BTERR_UNSUPPORTED;
        if (s->state == BTSS_LOST || s->state == BTSS_CLOSED)
            return BTERR_NOTCONNECTED;
        return aud_a2dp_start(io);

    case BTSCTL_SUSPEND:
        if (slot != AUD_SLOT_A2DP)
            return BTERR_UNSUPPORTED;
        if (s->state == BTSS_LOST || s->state == BTSS_CLOSED)
            return BTERR_NOTCONNECTED;
        return aud_a2dp_suspend(io);

    case BTSCTL_GETSTATE:
        aud_ctrl_fill_state(slot, c);
        return BT_OK;

    case BTSCTL_WAITSTATE:
        if (s->state != c->bsc_State || (UWORD)aud_stream_volume(slot) != s->last_volume_reported) {
            aud_ctrl_fill_state(slot, c);
            return BT_OK;
        }
        aud_req_add_tail(&s->waitq, io);
        return DEV_HELD;

    case BTSCTL_SETVOLUME:
        if (slot == AUD_SLOT_A2DP) {
            LONG v = c->bsc_Value;

            if (v < 0 || v > 127)
                return BTERR_BADPARAM;
            aud_a2dp_set_volume((UBYTE)v);
            aud_post_volume(slot, 0, (UBYTE)v, 127);
        } else {
            LONG v = c->bsc_Value;

            if (v < 0 || v > 15)
                return BTERR_BADPARAM;
            aud_hfp_set_gain((UBYTE)v, aud_hfp.mic_gain);
            aud_post_volume(slot, 0, (UBYTE)v, 15);
        }
        s->last_volume_reported = (UWORD)aud_stream_volume(slot);
        return BT_OK;

    case BTSCTL_SETMICGAIN:
        if (slot != AUD_SLOT_HFP)
            return BTERR_UNSUPPORTED;
        if (c->bsc_Value < 0 || c->bsc_Value > 15)
            return BTERR_BADPARAM;
        aud_hfp_set_gain(aud_hfp.spk_gain, (UBYTE)c->bsc_Value);
        aud_post_volume(slot, 1, (UBYTE)c->bsc_Value, 15);
        return BT_OK;

    case BTSCTL_FLUSH:
        if (slot == AUD_SLOT_A2DP) {
            aud_a2dp_flush(BTERR_ABORTED);
            aud_a2dp.flags |= A2F_MARKER_NEXT;
        } else {
            aud_hfp_flush_writes();
        }
        return BT_OK;

    case BTSCTL_FORCECVSD:
        if (slot != AUD_SLOT_HFP)
            return BTERR_UNSUPPORTED;
        aud_hfp_force_cvsd();
        return BT_OK;

    case BTSCTL_REPORTSTATS:
        AUD_LOG(BTLOG_INFO, "client: load %lu permille, %lu underruns",
                (unsigned long)((ULONG)c->bsc_Value >> 16), (unsigned long)((ULONG)c->bsc_Value & 0xFFFF));
        aud_a2dp_log_stats();
        return BT_OK;

    default:
        return BTERR_BADPARAM;
    }
}

/* ---------------------------------------------------------------------- */
/* STREAMCLOSE and the loss of streams                                      */
/* ---------------------------------------------------------------------- */

/* Ends the stream in the slot: queued requests are completed (when 'reply'),
   the profile stops using it, the slot becomes free. */
static void aud_close_slot(UBYTE slot, BOOL reply)
{
    struct AudStream *s = &aud_streams[slot];
    struct IOBTReq *io;

    if (s->kind == 0)
        return;
    while ((io = aud_req_rem_head(&s->waitq)) != NULL) {
        if (reply) {
            io->iobt_Req.io_Actual = 0;
            dev_reply(io, BTERR_ABORTED);
        }
    }
    s->open_req = NULL;
    if (slot == AUD_SLOT_A2DP)
        aud_a2dp_close();
    else
        aud_hfp_close();
    s->state = BTSS_CLOSED;
    aud_post_stream_state(slot, BT_OK);
    aud_slot_free(slot);
}

/* BTCMD_VOLUME: the volume of the connected A2DP sink, for any opener. No
   stream handle: that one belongs to whoever plays (the AHI driver). */
LONG aud_cmd_volume(struct IOBTReq *io)
{
    static const UBYTE none[6];

    if (io->iobt_Arg1 != BTVOL_GET && io->iobt_Arg1 != BTVOL_SET)
        return BTERR_BADPARAM;
    if (io->iobt_Arg1 == BTVOL_SET && io->iobt_Arg2 > BTVOL_MAX)
        return BTERR_BADPARAM;
    if (aud_a2dp.a2dp_cid == 0 ||
        (memcmp(io->iobt_Addr, none, 6) != 0 && bd_addr_cmp(io->iobt_Addr, aud_a2dp.addr) != 0))
        return BTERR_NOTCONNECTED;
    /* Without absolute volume there is nothing to read or set. Scaling the
       samples instead is up to the player: AHI's own volume does that. */
    if (!aud_a2dp.abs_volume_supported)
        return BTERR_UNSUPPORTED;
    if (io->iobt_Arg1 == BTVOL_SET &&
        ((UBYTE)io->iobt_Arg2 != aud_a2dp.volume || aud_a2dp.volume_want != AUD_VOLUME_NONE)) {
        aud_a2dp_set_volume((UBYTE)io->iobt_Arg2);
        aud_post_volume(AUD_SLOT_A2DP, 0, aud_a2dp.volume, BTVOL_MAX);
        aud_stream_wake_waiters(AUD_SLOT_A2DP);
    }
    io->iobt_Arg2 = aud_a2dp.volume;
    memcpy(io->iobt_Addr, aud_a2dp.addr, 6);
    io->iobt_AddrType = BTADDR_CLASSIC;
    return BT_OK;
}

LONG aud_cmd_close(struct IOBTReq *io)
{
    struct AudStream *s = aud_lookup(io);

    if (s == NULL)
        return BTERR_BADHANDLE;
    aud_close_slot(aud_slot_of(s), TRUE);
    return BT_OK;
}

void aud_opener_gone(APTR opener)
{
    UBYTE slot;

    for (slot = 0; slot < AUD_NUM_SLOTS; slot++) {
        if (aud_streams[slot].kind != 0 && aud_streams[slot].opener == opener)
            aud_close_slot(slot, FALSE);
    }
}

void aud_stream_close_all(BTErr err)
{
    UBYTE slot;

    for (slot = 0; slot < AUD_NUM_SLOTS; slot++) {
        struct AudStream *s = &aud_streams[slot];

        if (s->kind == 0)
            continue;
        if (s->open_req != NULL) {
            aud_stream_complete_open(slot, err);
            continue;
        }
        if (slot == AUD_SLOT_A2DP) {
            aud_a2dp_flush(err);
        } else {
            aud_hfp_flush_writes();
        }
        aud_stream_set_state(slot, BTSS_LOST, err);
    }
}

void aud_stream_link_lost(hci_con_handle_t acl)
{
    if (aud_a2dp.a2dp_cid != 0 && aud_a2dp.acl == acl)
        aud_a2dp_link_lost();
    if (aud_hfp.state != HFS_IDLE && aud_hfp.acl == acl)
        aud_hfp_link_lost();
}

/* ---------------------------------------------------------------------- */
/* Abort                                                                    */
/* ---------------------------------------------------------------------- */

void aud_abort(struct IOBTReq *io)
{
    UBYTE slot = AUD_HANDLE_SLOT(io->iobt_Handle);
    struct MinNode *n;
    UBYTE i;

    switch (io->iobt_Req.io_Command) {
    case BTCMD_STREAMOPEN:
        for (i = 0; i < AUD_NUM_SLOTS; i++) {
            if (aud_streams[i].open_req == io) {
                aud_streams[i].open_req = NULL;
                aud_slot_free(i);
                io->iobt_Handle = BT_NO_HANDLE;
                dev_reply(io, BTERR_ABORTED);
                return;
            }
        }
        break;

    case BTCMD_STREAMWRITE:
        if (slot == AUD_SLOT_A2DP)
            aud_a2dp_abort(io);
        else
            aud_hfp_abort(io);
        break;

    case BTCMD_STREAMREAD:
        aud_hfp_abort(io);
        break;

    case BTCMD_STREAMCTRL:
        if (slot < AUD_NUM_SLOTS) {
            for (n = aud_streams[slot].waitq.mlh_Head; n->mln_Succ != NULL; n = n->mln_Succ) {
                if (AUD_NODE_REQ(n) == io) {
                    aud_req_remove(io);
                    dev_reply(io, BTERR_ABORTED);
                    return;
                }
            }
        }
        aud_a2dp_abort(io);            /* START / SUSPEND waiting for AVDTP */
        break;

    default:
        break;
    }
}

/* ---------------------------------------------------------------------- */
/* Command table                                                            */
/* ---------------------------------------------------------------------- */

const struct DevHandler aud_dev_handlers[] = {
    { BTCMD_STREAMOPEN,  DHF_READY, aud_cmd_open,  aud_abort },
    { BTCMD_STREAMWRITE, DHF_READY, aud_cmd_write, aud_abort },
    { BTCMD_STREAMREAD,  DHF_READY, aud_cmd_read,  aud_abort },
    { BTCMD_STREAMCTRL,  DHF_READY, aud_cmd_ctrl,  aud_abort },
    { BTCMD_STREAMCLOSE, 0,         aud_cmd_close, aud_abort },
    { BTCMD_VOLUME,      DHF_READY, aud_cmd_volume, NULL },
    { 0, 0, NULL, NULL }
};
