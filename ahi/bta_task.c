/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

/*
 * The driver task of boingtooth.audio. It owns every request to
 * boingtooth.device, runs the AHI player and mixer hooks (bta_mix), feeds the
 * A2DP and HFP paths and follows the state of the streams. AHIsub_* only set
 * flags and signal this task.
 *
 * A single AHI allocation exists at a time (BTALibBase.alloc_count), so the
 * bookkeeping that does not fit in struct BtaDriver is kept in file statics.
 */

#include <proto/exec.h>
#include <proto/utility.h>

#include "bta_internal.h"

struct Device *TimerBase;

#define DEVICE_NAME        "boingtooth.device"
#define TIMER_NAME         "timer.device"
#define FIFO_MASK          (BTA_FIFO_FRAMES - 1)
#define A2DP_RETRY_MS      5000
#define A2DP_REOPEN_MS     2000
#define DEVICE_RETRY_MS    5000
#define CTL_RETRY_MS       1000
#define IO_ERROR_PAUSE_MS  20
#define IDLE_TICK_MS       250
#define HFP_TX_CVSD_SAMPLES   120
#define HFP_TX_MSBC_FRAMES    2
#define HFP_STAGE_MAX      512
#define HFP_STEP           60
#define HFP_IN_MAX         512     /* input frames for HFP_STEP outputs at 6:1, rounded up */

STATIC_ASSERT((BTA_FIFO_FRAMES & (BTA_FIFO_FRAMES - 1)) == 0, fifo_pow2);

/* ---------------------------------------------------------------------- */
/* File state                                                               */
/* ---------------------------------------------------------------------- */

static struct {
    BOOL a2dp_open, a2dp_wait, hfp_open, hfp_wait, ctl;
} pend;

static UWORD ctl_op;                 /* BTSCTL_* in flight on ctl_io */
static ULONG dev_retry_ms, a2dp_retry_ms, ctl_retry_ms, io_err_ms;
static BOOL  was_playing, cvsd_forced;
static ULONG null_last_ms;
static WORD  hfp_stage[HFP_STAGE_MAX + HFP_STEP];
static ULONG hfp_stage_n;

/* EClock based time */
static ULONG tk_last_lo, tk_acc, tk_ms;
static BOOL  tk_valid;

/* ---------------------------------------------------------------------- */
/* Time                                                                     */
/* ---------------------------------------------------------------------- */

/* timer.device ReadEClock (LVO -60) without proto/timer.h, whose TimerBase
   declaration differs between SDKs. */
static ULONG read_eclock(struct EClockVal *ev)
{
    register ULONG res __asm("d0");
    register struct EClockVal *a0 __asm("a0") = ev;
    register struct Device *a6 __asm("a6") = TimerBase;

    __asm volatile ("jsr -60(%%a6)"
                    : "=r" (res), "+r" (a0)
                    : "r" (a6)
                    : "d1", "a1", "cc", "memory");
    return res;
}

ULONG bta_now_ms(struct BtaDriver *d)
{
    struct EClockVal ev;
    ULONG freq, per_ms;

    if (TimerBase == NULL)
        return d->now_ms;
    freq = read_eclock(&ev);
    per_ms = freq / 1000;
    if (per_ms == 0)
        return d->now_ms;
    if (!tk_valid) {
        tk_valid = TRUE;
        tk_last_lo = ev.ev_lo;
        tk_acc = 0;
        tk_ms = 0;
    }
    tk_acc += ev.ev_lo - tk_last_lo;
    tk_last_lo = ev.ev_lo;
    tk_ms += tk_acc / per_ms;
    tk_acc %= per_ms;
    d->now_ms = tk_ms;
    return tk_ms;
}

static BOOL due(ULONG now, ULONG when)
{
    return (LONG)(now - when) >= 0;
}

/* ---------------------------------------------------------------------- */
/* AHI hooks and the PCM FIFO                                               */
/* ---------------------------------------------------------------------- */

/* Runs the AHI player and mixer under Forbid() and appends one buffer of
   stereo S16 at the mixing rate to the FIFO (silence when not playing). */
static BOOL mix_one(struct BtaDriver *d)
{
    struct AHIAudioCtrlDrv *ac = d->ac;
    ULONG bs = ac->ahiac_BuffSamples, i, wr;
    BOOL playing = FALSE;
    BOOL bits32 = (ac->ahiac_Flags & AHIACF_HIFI) ? TRUE : FALSE;
    BOOL stereo = (ac->ahiac_Flags & AHIACF_STEREO) ? TRUE : FALSE;

    if (bs == 0 || bs > d->mixbuf_frames)
        bs = d->mixbuf_frames;
    if (d->fifo_size - (d->fifo_wr - d->fifo_rd) < bs)
        return FALSE;

    Forbid();                               /* see bta_Disable() */
    if ((d->active & AHISF_PLAY) && ac->ahiac_MixerFunc != NULL) {
        if (ac->ahiac_PlayerFunc != NULL)
            CallHookPkt(ac->ahiac_PlayerFunc, ac, NULL);
        CallHookPkt(ac->ahiac_MixerFunc, ac, d->mixbuf);
        playing = TRUE;
    }
    Permit();

    /* The format is fixed for the whole buffer: one loop per format, no test per sample. */
    wr = d->fifo_wr;
    if (!playing) {
        for (i = 0; i < bs; i++) {
            ULONG k = 2 * ((wr + i) & FIFO_MASK);

            d->pcm_fifo[k] = 0;
            d->pcm_fifo[k + 1] = 0;
        }
    } else if (bits32) {
        const LONG *m = (const LONG *)d->mixbuf;

        if (stereo) {
            for (i = 0; i < bs; i++) {
                ULONG k = 2 * ((wr + i) & FIFO_MASK);

                d->pcm_fifo[k] = (WORD)(m[2 * i] >> 16);
                d->pcm_fifo[k + 1] = (WORD)(m[2 * i + 1] >> 16);
            }
        } else {
            for (i = 0; i < bs; i++) {
                ULONG k = 2 * ((wr + i) & FIFO_MASK);
                WORD v = (WORD)(m[i] >> 16);

                d->pcm_fifo[k] = v;
                d->pcm_fifo[k + 1] = v;
            }
        }
    } else {
        const WORD *m = (const WORD *)d->mixbuf;

        if (stereo) {
            for (i = 0; i < bs; i++) {
                ULONG k = 2 * ((wr + i) & FIFO_MASK);

                d->pcm_fifo[k] = m[2 * i];
                d->pcm_fifo[k + 1] = m[2 * i + 1];
            }
        } else {
            for (i = 0; i < bs; i++) {
                ULONG k = 2 * ((wr + i) & FIFO_MASK);
                WORD v = m[i];

                d->pcm_fifo[k] = v;
                d->pcm_fifo[k + 1] = v;
            }
        }
    }
    d->fifo_wr = wr + bs;
    return TRUE;
}

void bta_mix(struct BtaDriver *d, ULONG frames)
{
    while ((d->fifo_wr - d->fifo_rd) < frames) {
        if (!mix_one(d))
            break;
    }
}

/* ---------------------------------------------------------------------- */
/* Requests to boingtooth.device                                            */
/* ---------------------------------------------------------------------- */

static void io_prep(struct BtaDriver *d, struct IOBTReq *io)
{
    io->iobt_Req.io_Message.mn_Node.ln_Type = NT_REPLYMSG;
    io->iobt_Req.io_Message.mn_ReplyPort = d->port;
    io->iobt_Req.io_Message.mn_Length = sizeof(struct IOBTReq);
    io->iobt_Req.io_Device = d->btdev;
    io->iobt_Req.io_Unit = d->ctl_io->iobt_Req.io_Unit;
    io->iobt_Private = d->ctl_io->iobt_Private;   /* same opener: the device keys stream handles on it */
    io->iobt_Handle = BT_NO_HANDLE;
}

static struct IOBTReq *io_new(struct BtaDriver *d)
{
    struct IOBTReq *io = (struct IOBTReq *)AllocVec(sizeof(struct IOBTReq), MEMF_PUBLIC | MEMF_CLEAR);

    if (io != NULL) {
        io->iobt_Req.io_Message.mn_Node.ln_Type = NT_REPLYMSG;
        io->iobt_Req.io_Message.mn_ReplyPort = d->port;
        io->iobt_Req.io_Message.mn_Length = sizeof(struct IOBTReq);
        io->iobt_Handle = BT_NO_HANDLE;
    }
    return io;
}

static BOOL io_pending(struct IOBTReq *io)
{
    return io != NULL && io->iobt_Req.io_Device != NULL && CheckIO((struct IORequest *)io) == NULL;
}

static void io_send(struct IOBTReq *io, UWORD cmd, APTR data, ULONG len, UWORD handle)
{
    io->iobt_Req.io_Command = cmd;
    io->iobt_Req.io_Flags = 0;
    io->iobt_Req.io_Data = data;
    io->iobt_Req.io_Length = len;
    io->iobt_Req.io_Actual = 0;
    io->iobt_Req.io_Offset = 0;
    io->iobt_Req.io_Error = 0;
    io->iobt_Handle = handle;
    SendIO((struct IORequest *)io);
}

static void io_abort(struct IOBTReq *io)
{
    if (io_pending(io)) {
        AbortIO((struct IORequest *)io);
        WaitIO((struct IORequest *)io);
    }
}

static BOOL dev_open(struct BtaDriver *d)
{
    UBYTE i;

    if (OpenDevice((CONST_STRPTR)DEVICE_NAME, 0, (struct IORequest *)d->ctl_io, 0) != 0) {
        d->ctl_io->iobt_Req.io_Device = NULL;
        return FALSE;
    }
    d->btdev = d->ctl_io->iobt_Req.io_Device;
    io_prep(d, d->open_io);
    io_prep(d, d->wait_io);
    io_prep(d, d->hfp_open_io);
    io_prep(d, d->hfp_wait_io);
    io_prep(d, d->ctl_io);
    for (i = 0; i < BTA_NUM_CHUNKS; i++)
        io_prep(d, &d->chunk[i].io);
    for (i = 0; i < BTA_NUM_SCO; i++) {
        io_prep(d, &d->rx[i].io);
        io_prep(d, &d->tx[i].io);
    }
    return TRUE;
}

/* Cancels every request, closes the streams and the device. */
static void dev_close(struct BtaDriver *d)
{
    UBYTE i;

    if (d->btdev == NULL)
        return;
    io_abort(d->open_io);
    io_abort(d->wait_io);
    io_abort(d->hfp_open_io);
    io_abort(d->hfp_wait_io);
    io_abort(d->ctl_io);
    for (i = 0; i < BTA_NUM_CHUNKS; i++)
        io_abort(&d->chunk[i].io);
    for (i = 0; i < BTA_NUM_SCO; i++) {
        io_abort(&d->rx[i].io);
        io_abort(&d->tx[i].io);
    }
    pend.a2dp_open = pend.a2dp_wait = pend.hfp_open = pend.hfp_wait = pend.ctl = FALSE;
    d->hfp_open_pending = FALSE;
    d->chunks_out = 0;
    for (i = 0; i < BTA_NUM_CHUNKS; i++)
        d->chunk[i].busy = 0;
    for (i = 0; i < BTA_NUM_SCO; i++)
        d->rx[i].busy = d->tx[i].busy = 0;

    if (d->hfp_handle != BT_NO_HANDLE) {
        io_send(d->ctl_io, BTCMD_STREAMCLOSE, NULL, 0, d->hfp_handle);
        WaitIO((struct IORequest *)d->ctl_io);
        d->hfp_handle = BT_NO_HANDLE;
    }
    if (d->a2dp_handle != BT_NO_HANDLE) {
        io_send(d->ctl_io, BTCMD_STREAMCLOSE, NULL, 0, d->a2dp_handle);
        WaitIO((struct IORequest *)d->ctl_io);
        d->a2dp_handle = BT_NO_HANDLE;
    }
    CloseDevice((struct IORequest *)d->ctl_io);
    d->ctl_io->iobt_Req.io_Device = NULL;
    d->btdev = NULL;
}

/* Asks the device for a BTCMD_STREAMCTRL operation. One at a time: if one is
   in flight the caller asks again on its next turn. */
void bta_request_ctrl(struct BtaDriver *d, UWORD op, UWORD state, LONG value)
{
    UWORD handle;

    if (d->btdev == NULL || pend.ctl)
        return;
    switch (op) {
    case BTSCTL_FORCECVSD:
    case BTSCTL_SETMICGAIN:
        handle = d->hfp_handle;
        break;
    case BTSCTL_REPORTSTATS:
        handle = (d->a2dp_handle != BT_NO_HANDLE) ? d->a2dp_handle : d->hfp_handle;
        break;
    default:
        handle = d->a2dp_handle;
        break;
    }
    if (handle == BT_NO_HANDLE)
        return;
    d->ctl_cmd.bsc_Op = op;
    d->ctl_cmd.bsc_State = state;
    d->ctl_cmd.bsc_Value = value;
    ctl_op = op;
    pend.ctl = TRUE;
    io_send(d->ctl_io, BTCMD_STREAMCTRL, &d->ctl_cmd, sizeof(d->ctl_cmd), handle);
}

/* ---------------------------------------------------------------------- */
/* Routing                                                                  */
/* ---------------------------------------------------------------------- */

void bta_route_changed(struct BtaDriver *d, UBYTE route)
{
    struct AHIAudioCtrlDrv *ac = d->ac;

    d->route = route;
    d->fifo_rd = d->fifo_wr;                   /* drop what was mixed for the old route */
    null_last_ms = bta_now_ms(d);
    hfp_stage_n = 0;
    if (route == BR_A2DP) {
        UBYTE ch = (d->a2dp_par.sp_SbcChannelMode == BTSBC_MONO) ? 1 : 2;

        bta_rs_init(&d->rs_play, ac->ahiac_MixFreq, d->a2dp_par.sp_SampleRate, ch,
                    d->a2dp_par.sp_SampleRate < ac->ahiac_MixFreq);
    } else if (route == BR_HFP) {
        ULONG rate = (d->hfp_codec_id == BTCODEC_MSBC) ? 16000 : 8000;

        bta_rs_init(&d->rs_play, ac->ahiac_MixFreq, rate, 1, TRUE);
    }
}

static UBYTE route_wanted(struct BtaDriver *d)
{
    if (d->hfp_handle != BT_NO_HANDLE && d->hfp_state == BTSS_STREAMING && d->hfp_pcm != NULL)
        return BR_HFP;
    if ((d->active & AHISF_PLAY) && d->a2dp_handle != BT_NO_HANDLE &&
        d->a2dp_state == BTSS_STREAMING && d->sbc_if != NULL)
        return BR_A2DP;
    return BR_NULL;
}

/* ---------------------------------------------------------------------- */
/* Stream state                                                             */
/* ---------------------------------------------------------------------- */

static UBYTE dev_state_of(UBYTE s)
{
    switch (s) {
    case BTSS_OPEN:      return BD_OPEN;
    case BTSS_STARTING:  return BD_STARTING;
    case BTSS_STREAMING: return BD_STREAMING;
    case BTSS_SUSPENDED: return BD_SUSPENDED;
    case BTSS_PREEMPTED: return BD_PREEMPTED;
    case BTSS_CONNECTING: return BD_WAITING;
    default:             return BD_OFFLINE;
    }
}

static void a2dp_forget(struct BtaDriver *d)
{
    UBYTE i;

    if (d->a2dp_handle != BT_NO_HANDLE && d->btdev != NULL) {
        io_abort(d->wait_io);
        pend.a2dp_wait = FALSE;
        for (i = 0; i < BTA_NUM_CHUNKS; i++)
            io_abort(&d->chunk[i].io);
        for (i = 0; i < BTA_NUM_CHUNKS; i++)
            d->chunk[i].busy = 0;
        d->chunks_out = 0;
        io_send(d->ctl_io, BTCMD_STREAMCLOSE, NULL, 0, d->a2dp_handle);
        WaitIO((struct IORequest *)d->ctl_io);
    }
    d->a2dp_handle = BT_NO_HANDLE;
    d->a2dp_state = BTSS_CLOSED;
    d->dev_state = BD_OFFLINE;
    bta_a2dp_teardown(d);
}

static void hfp_forget(struct BtaDriver *d)
{
    UBYTE i;

    if (d->hfp_handle != BT_NO_HANDLE && d->btdev != NULL) {
        io_abort(d->hfp_wait_io);
        pend.hfp_wait = FALSE;
        for (i = 0; i < BTA_NUM_SCO; i++) {
            io_abort(&d->rx[i].io);
            io_abort(&d->tx[i].io);
            d->rx[i].busy = d->tx[i].busy = 0;
        }
        io_send(d->ctl_io, BTCMD_STREAMCLOSE, NULL, 0, d->hfp_handle);
        WaitIO((struct IORequest *)d->ctl_io);
    }
    d->hfp_handle = BT_NO_HANDLE;
    d->hfp_state = BTSS_CLOSED;
    bta_hfp_teardown(d);
    cvsd_forced = FALSE;
}

/* ---------------------------------------------------------------------- */
/* Replies                                                                  */
/* ---------------------------------------------------------------------- */

static void reply_open_a2dp(struct BtaDriver *d, struct IOBTReq *io, ULONG now)
{
    pend.a2dp_open = FALSE;
    if (io->iobt_Req.io_Error != 0) {
        d->a2dp_handle = BT_NO_HANDLE;
        d->dev_state = BD_OFFLINE;
        if (io->iobt_Req.io_Error != IOERR_ABORTED)
            a2dp_retry_ms = now + A2DP_RETRY_MS;
        return;
    }
    d->a2dp_handle = io->iobt_Handle;
    if (!bta_a2dp_setup(d, &d->a2dp_par)) {
        a2dp_forget(d);
        a2dp_retry_ms = now + A2DP_RETRY_MS;
        return;
    }
    d->a2dp_state = BTSS_CLOSED;               /* the first WAITSTATE returns the real state */
    d->dev_state = BD_OPEN;
    d->idle_since_ms = now;
}

static void reply_wait_a2dp(struct BtaDriver *d, struct IOBTReq *io, ULONG now)
{
    pend.a2dp_wait = FALSE;
    if (io->iobt_Req.io_Error != 0) {
        if (io->iobt_Req.io_Error != IOERR_ABORTED && d->a2dp_handle != BT_NO_HANDLE) {
            a2dp_forget(d);
            a2dp_retry_ms = now + A2DP_REOPEN_MS;
        }
        return;
    }
    d->a2dp_state = (UBYTE)d->ctl_a2dp.bsc_State;
    d->dev_state = dev_state_of(d->a2dp_state);
    if (d->a2dp_state == BTSS_LOST) {
        a2dp_forget(d);
        a2dp_retry_ms = now + A2DP_REOPEN_MS;
    }
}

static void reply_open_hfp(struct BtaDriver *d, struct IOBTReq *io, ULONG now)
{
    pend.hfp_open = FALSE;
    d->hfp_open_pending = FALSE;
    if (io->iobt_Req.io_Error != 0) {
        d->hfp_handle = BT_NO_HANDLE;
        if (io->iobt_Req.io_Error != IOERR_ABORTED)
            d->hfp_retry_ms = now + BTA_HFP_RETRY_MS;
        return;
    }
    d->hfp_handle = io->iobt_Handle;
    if (!bta_hfp_setup(d, &d->hfp_par)) {
        hfp_forget(d);
        d->hfp_retry_ms = now + BTA_HFP_RETRY_MS;
        return;
    }
    d->hfp_state = BTSS_CLOSED;
}

static void reply_wait_hfp(struct BtaDriver *d, struct IOBTReq *io, ULONG now)
{
    UBYTE prev = d->hfp_state;

    pend.hfp_wait = FALSE;
    if (io->iobt_Req.io_Error != 0) {
        if (io->iobt_Req.io_Error != IOERR_ABORTED && d->hfp_handle != BT_NO_HANDLE) {
            hfp_forget(d);
            d->hfp_retry_ms = now + BTA_HFP_RETRY_MS;
        }
        return;
    }
    d->hfp_state = (UBYTE)d->ctl_hfp.bsc_State;
    if (d->hfp_state == BTSS_LOST) {
        hfp_forget(d);
        d->hfp_retry_ms = now + BTA_HFP_RETRY_MS;
        return;
    }
    if (d->hfp_state == BTSS_STREAMING && prev != BTSS_STREAMING && cvsd_forced) {
        /* the device renegotiated with CVSD */
        d->hfp_par.sp_Codec = BTCODEC_CVSD;
        d->hfp_par.sp_SampleRate = 8000;
        bta_hfp_setup(d, &d->hfp_par);
        cvsd_forced = FALSE;
        if (d->route == BR_HFP)
            bta_route_changed(d, BR_HFP);
    }
}

static void reply_ctl(struct BtaDriver *d, struct IOBTReq *io, ULONG now)
{
    LONG err = io->iobt_Req.io_Error;

    pend.ctl = FALSE;
    switch (ctl_op) {
    case BTSCTL_START:
        if (err == 0 && d->a2dp_state != BTSS_PREEMPTED)
            d->a2dp_state = BTSS_STREAMING;
        else if (err != 0 && err != IOERR_ABORTED)
            ctl_retry_ms = now + CTL_RETRY_MS;
        break;
    case BTSCTL_SUSPEND:
        if (err == 0 && d->a2dp_state == BTSS_STREAMING)
            d->a2dp_state = BTSS_SUSPENDED;
        break;
    case BTSCTL_FORCECVSD:
        if (err == 0)
            cvsd_forced = TRUE;
        break;
    default:
        break;
    }
    if (d->a2dp_handle != BT_NO_HANDLE)
        d->dev_state = dev_state_of(d->a2dp_state);
}

static void handle_reply(struct BtaDriver *d, struct IOBTReq *io, ULONG now)
{
    UBYTE i;

    if (io == d->open_io) {
        reply_open_a2dp(d, io, now);
    } else if (io == d->wait_io) {
        reply_wait_a2dp(d, io, now);
    } else if (io == d->hfp_open_io) {
        reply_open_hfp(d, io, now);
    } else if (io == d->hfp_wait_io) {
        reply_wait_hfp(d, io, now);
    } else if (io == d->ctl_io) {
        reply_ctl(d, io, now);
    } else {
        for (i = 0; i < BTA_NUM_CHUNKS; i++) {
            if (io == &d->chunk[i].io) {
                if (io->iobt_Req.io_Error != 0)
                    io_err_ms = now;
                bta_a2dp_on_reply(d, io);
                return;
            }
        }
        for (i = 0; i < BTA_NUM_SCO; i++) {
            if (io == &d->rx[i].io) {
                if (io->iobt_Req.io_Error != 0)
                    io_err_ms = now;
                bta_hfp_on_read(d, &d->rx[i]);
                return;
            }
            if (io == &d->tx[i].io) {
                if (io->iobt_Req.io_Error != 0)
                    io_err_ms = now;
                d->tx[i].busy = 0;
                return;
            }
        }
    }
}

/* ---------------------------------------------------------------------- */
/* Speaker over SCO                                                         */
/* ---------------------------------------------------------------------- */

static BOOL hfp_fill_tx(struct BtaDriver *d, struct BtaScoBuf *sb)
{
    BOOL msbc = (d->hfp_codec_id == BTCODEC_MSBC);
    ULONG want = msbc ? (ULONG)BTA_MSBC_FRAME_SAMPLES * HFP_TX_MSBC_FRAMES : HFP_TX_CVSD_SAMPLES;
    WORD in_buf[HFP_IN_MAX * 2];
    WORD mono_buf[HFP_IN_MAX];
    ULONG len;

    while (hfp_stage_n < want) {
        ULONG need = bta_rs_need(&d->rs_play, HFP_STEP), n;

        if (need == 0)
            need = 1;
        if (need > HFP_IN_MAX)
            need = HFP_IN_MAX;
        if ((d->fifo_wr - d->fifo_rd) < need)
            bta_mix(d, need);
        {
            ULONG i;

            for (i = 0; i < need; i++) {
                ULONG pos = (d->fifo_rd + i) & FIFO_MASK;

                in_buf[2 * i] = d->pcm_fifo[2 * pos];
                in_buf[2 * i + 1] = d->pcm_fifo[2 * pos + 1];
            }
            d->fifo_rd += need;
        }
        bta_gain(in_buf, need * 2, d->out_volume);
        bta_downmix(in_buf, mono_buf, need);
        n = bta_rs_process(&d->rs_play, mono_buf, need, hfp_stage + hfp_stage_n, HFP_STEP);
        hfp_stage_n += n;
    }

    if (msbc) {
        ULONG f;

        for (f = 0; f < HFP_TX_MSBC_FRAMES; f++) {
            hfp_codec_encode_audio_frame(&d->hfp_codec, hfp_stage + f * BTA_MSBC_FRAME_SAMPLES);
            hfp_codec_read_from_stream(&d->hfp_codec, sb->data + f * BTA_MSBC_FRAME_BYTES,
                                       BTA_MSBC_FRAME_BYTES);
        }
        len = (ULONG)HFP_TX_MSBC_FRAMES * BTA_MSBC_FRAME_BYTES;
    } else {
        ULONG i;
        UBYTE *dst = sb->data;

        for (i = 0; i < want; i++) {           /* SCO wants little-endian samples */
            dst[2 * i] = (UBYTE)(hfp_stage[i] & 0xFF);
            dst[2 * i + 1] = (UBYTE)((hfp_stage[i] >> 8) & 0xFF);
        }
        len = want * 2;
    }
    {
        ULONG i, left = hfp_stage_n - want;

        for (i = 0; i < left; i++)
            hfp_stage[i] = hfp_stage[want + i];
        hfp_stage_n = left;
    }
    io_send(&sb->io, BTCMD_STREAMWRITE, sb->data, len, d->hfp_handle);
    return TRUE;
}

/* ---------------------------------------------------------------------- */
/* The state machine                                                        */
/* ---------------------------------------------------------------------- */

static void submit_open_a2dp(struct BtaDriver *d)
{
    struct BTStreamParams *p = &d->a2dp_par;
    UBYTE *b = (UBYTE *)p;
    ULONG i;

    for (i = 0; i < sizeof(*p); i++)
        b[i] = 0;
    p->sp_Kind = BTSTREAM_A2DP;
    p->sp_Flags = BTSOF_CONNECT | BTSOF_WAIT;
    p->sp_SampleRate = (d->ac->ahiac_MixFreq % 48000 == 0 && d->ac->ahiac_MixFreq <= 48000) ? 48000 : 44100;
    for (i = 0; i < 6; i++)
        d->open_io->iobt_Addr[i] = 0;
    d->open_io->iobt_AddrType = BTADDR_CLASSIC;
    pend.a2dp_open = TRUE;
    d->dev_state = BD_OPENING;
    io_send(d->open_io, BTCMD_STREAMOPEN, p, sizeof(*p), BT_NO_HANDLE);
}

static void submit_open_hfp(struct BtaDriver *d)
{
    struct BTStreamParams *p = &d->hfp_par;
    UBYTE *b = (UBYTE *)p;
    ULONG i;

    for (i = 0; i < sizeof(*p); i++)
        b[i] = 0;
    p->sp_Kind = BTSTREAM_HFP;
    p->sp_Flags = BTSOF_CONNECT;
    for (i = 0; i < 6; i++)    /* the A2DP device when there is one: headphones with a microphone */
        d->hfp_open_io->iobt_Addr[i] = (d->a2dp_handle != BT_NO_HANDLE) ? d->a2dp_par.sp_Address[i] : 0;
    d->hfp_open_io->iobt_AddrType = BTADDR_CLASSIC;
    pend.hfp_open = TRUE;
    d->hfp_open_pending = TRUE;
    io_send(d->hfp_open_io, BTCMD_STREAMOPEN, p, sizeof(*p), BT_NO_HANDLE);
}

static void submit_wait_a2dp(struct BtaDriver *d)
{
    d->ctl_a2dp.bsc_Op = BTSCTL_WAITSTATE;
    d->ctl_a2dp.bsc_State = d->a2dp_state;
    d->ctl_a2dp.bsc_Value = 0;
    pend.a2dp_wait = TRUE;
    io_send(d->wait_io, BTCMD_STREAMCTRL, &d->ctl_a2dp, sizeof(d->ctl_a2dp), d->a2dp_handle);
}

static void submit_wait_hfp(struct BtaDriver *d)
{
    d->ctl_hfp.bsc_Op = BTSCTL_WAITSTATE;
    d->ctl_hfp.bsc_State = d->hfp_state;
    d->ctl_hfp.bsc_Value = 0;
    pend.hfp_wait = TRUE;
    io_send(d->hfp_wait_io, BTCMD_STREAMCTRL, &d->ctl_hfp, sizeof(d->ctl_hfp), d->hfp_handle);
}

static void stats_report(struct BtaDriver *d, ULONG now)
{
    ULONG wall = now - d->stats_last, load = 0;

    if (wall < BTA_STATS_PERIOD_MS || pend.ctl)
        return;
    if (wall != 0)
        load = (d->enc_eclocks * 1000UL) / wall;       /* enc_eclocks counts milliseconds */
    if (load > 1000)
        load = 1000;
    d->stats_last = now;
    d->enc_eclocks = 0;
    d->wall_eclocks = 0;
    bta_request_ctrl(d, BTSCTL_REPORTSTATS, 0, (LONG)((load << 16) | (d->underruns & 0xFFFF)));
}

static void pump(struct BtaDriver *d)
{
    ULONG now = bta_now_ms(d);
    BOOL want_play = (d->active & AHISF_PLAY) ? TRUE : FALSE;
    BOOL want_rec = (d->active & AHISF_RECORD) ? TRUE : FALSE;
    UBYTE route, i;

    if (want_play)
        was_playing = TRUE;
    else if (was_playing) {
        was_playing = FALSE;
        d->idle_since_ms = now;
    }

    if (d->btdev == NULL && (want_play || want_rec) && due(now, dev_retry_ms)) {
        if (!dev_open(d))
            dev_retry_ms = now + DEVICE_RETRY_MS;
    }

    if (d->btdev != NULL) {
        /* A2DP stream */
        if (d->a2dp_handle == BT_NO_HANDLE) {
            if (want_play && !pend.a2dp_open && due(now, a2dp_retry_ms))
                submit_open_a2dp(d);
        } else {
            if (!pend.a2dp_wait)
                submit_wait_a2dp(d);
            if (want_play && (d->a2dp_state == BTSS_OPEN || d->a2dp_state == BTSS_SUSPENDED) &&
                !pend.ctl && due(now, ctl_retry_ms)) {
                d->a2dp_suspended_by_us = FALSE;
                bta_request_ctrl(d, BTSCTL_START, 0, 0);
            } else if (!want_play && d->a2dp_state == BTSS_STREAMING && !pend.ctl &&
                       (now - d->idle_since_ms) >= BTA_IDLE_SUSPEND_MS) {
                d->a2dp_suspended_by_us = TRUE;
                bta_request_ctrl(d, BTSCTL_SUSPEND, 0, 0);
            }
        }

        /* HFP stream: only while something records */
        if (want_rec) {
            if (d->hfp_handle == BT_NO_HANDLE) {
                if (!pend.hfp_open && due(now, d->hfp_retry_ms))
                    submit_open_hfp(d);
            } else if (!pend.hfp_wait) {
                submit_wait_hfp(d);
            }
        } else if (pend.hfp_open) {
            AbortIO((struct IORequest *)d->hfp_open_io);
        } else if (d->hfp_handle != BT_NO_HANDLE) {
            hfp_forget(d);
        }
        if (d->hfp_handle != BT_NO_HANDLE)
            bta_hfp_check_quality(d);
        if (d->a2dp_handle != BT_NO_HANDLE || d->hfp_handle != BT_NO_HANDLE)
            stats_report(d, now);
    }

    route = route_wanted(d);
    if (route != d->route)
        bta_route_changed(d, route);

    if (d->btdev == NULL || (LONG)(now - io_err_ms) < IO_ERROR_PAUSE_MS)
        return;

    if (d->route == BR_A2DP) {
        for (i = 0; i < BTA_NUM_CHUNKS && d->chunks_out < BTA_CHUNKS_MAX_OUT; i++) {
            struct BtaChunkBuf *cb = &d->chunk[i];

            if (cb->busy)
                continue;
            if (!bta_a2dp_fill_chunk(d, cb))
                break;
            cb->busy = 1;
            d->chunks_out++;
            SendIO((struct IORequest *)&cb->io);
        }
    } else if (d->route == BR_HFP) {
        for (i = 0; i < BTA_NUM_SCO; i++) {
            if (!d->tx[i].busy && hfp_fill_tx(d, &d->tx[i]))
                d->tx[i].busy = 1;
        }
    }
    if (d->hfp_handle != BT_NO_HANDLE && d->hfp_state == BTSS_STREAMING && want_rec && d->hfp_pcm != NULL) {
        for (i = 0; i < BTA_NUM_SCO; i++) {
            if (!d->rx[i].busy) {
                d->rx[i].busy = 1;
                io_send(&d->rx[i].io, BTCMD_STREAMREAD, d->rx[i].data, BTA_SCO_BUF_SIZE, d->hfp_handle);
            }
        }
    }
}

/* Timer tick: real-time pacing of the null sink, then the state machine. */
static void tick(struct BtaDriver *d)
{
    ULONG now = bta_now_ms(d);

    if (d->route == BR_NULL && (d->active & AHISF_PLAY)) {
        ULONG dt = now - null_last_ms, frames;

        if (dt > 40)
            dt = 40;
        frames = (dt * d->ac->ahiac_MixFreq) / 1000;
        if (frames != 0) {
            null_last_ms = now;
            bta_mix(d, frames);
            d->fifo_rd += (d->fifo_wr - d->fifo_rd < frames) ? (d->fifo_wr - d->fifo_rd) : frames;
        }
    } else if (d->route == BR_NULL) {
        null_last_ms = now;
        d->fifo_rd = d->fifo_wr;
    }
}

static void timer_arm(struct BtaDriver *d)
{
    ULONG ms;

    if (d->timer_busy || d->tr == NULL)
        return;
    if (!(d->active != 0 || d->a2dp_handle != BT_NO_HANDLE || d->hfp_handle != BT_NO_HANDLE || pend.a2dp_open))
        return;
    ms = (d->active & AHISF_PLAY) ? BTA_NULL_PERIOD_MS : IDLE_TICK_MS;
    d->tr->tr_node.io_Command = TR_ADDREQUEST;
    d->tr->tr_time.tv_secs = 0;
    d->tr->tr_time.tv_micro = ms * 1000;
    d->timer_busy = TRUE;
    SendIO((struct IORequest *)d->tr);
}

/* ---------------------------------------------------------------------- */
/* Task                                                                     */
/* ---------------------------------------------------------------------- */

static BOOL task_init(struct BtaDriver *d)
{
    d->sig_ctl = AllocSignal(-1);
    d->port = CreateMsgPort();
    d->tport = CreateMsgPort();
    if (d->sig_ctl < 0 || d->port == NULL || d->tport == NULL)
        return FALSE;
    d->tr = (struct timerequest *)CreateIORequest(d->tport, sizeof(struct timerequest));
    if (d->tr == NULL)
        return FALSE;
    if (OpenDevice((CONST_STRPTR)TIMER_NAME, UNIT_MICROHZ, (struct IORequest *)d->tr, 0) != 0) {
        d->tr->tr_node.io_Device = NULL;
        return FALSE;
    }
    TimerBase = d->tr->tr_node.io_Device;

    d->ctl_io = io_new(d);
    d->open_io = io_new(d);
    d->wait_io = io_new(d);
    d->hfp_open_io = io_new(d);
    d->hfp_wait_io = io_new(d);
    if (d->ctl_io == NULL || d->open_io == NULL || d->wait_io == NULL ||
        d->hfp_open_io == NULL || d->hfp_wait_io == NULL)
        return FALSE;

    d->a2dp_handle = d->hfp_handle = BT_NO_HANDLE;
    d->a2dp_state = d->hfp_state = BTSS_CLOSED;
    d->dev_state = BD_OFFLINE;
    d->route = BR_NULL;
    d->idle_since_ms = 0;
    d->stats_last = 0;
    tk_valid = FALSE;
    pend.a2dp_open = pend.a2dp_wait = pend.hfp_open = pend.hfp_wait = pend.ctl = FALSE;
    dev_retry_ms = a2dp_retry_ms = ctl_retry_ms = io_err_ms = 0;
    d->hfp_retry_ms = 0;
    was_playing = cvsd_forced = FALSE;
    hfp_stage_n = 0;
    null_last_ms = bta_now_ms(d);
    d->stats_last = null_last_ms;
    return TRUE;
}

static void task_exit(struct BtaDriver *d)
{
    dev_close(d);
    bta_a2dp_teardown(d);
    bta_hfp_teardown(d);
    if (d->tr != NULL) {
        if (d->timer_busy) {
            AbortIO((struct IORequest *)d->tr);
            WaitIO((struct IORequest *)d->tr);
            d->timer_busy = FALSE;
        }
        if (d->tr->tr_node.io_Device != NULL)
            CloseDevice((struct IORequest *)d->tr);
        DeleteIORequest((struct IORequest *)d->tr);
        d->tr = NULL;
    }
    TimerBase = NULL;
    if (d->ctl_io != NULL)
        FreeVec(d->ctl_io);
    if (d->open_io != NULL)
        FreeVec(d->open_io);
    if (d->wait_io != NULL)
        FreeVec(d->wait_io);
    if (d->hfp_open_io != NULL)
        FreeVec(d->hfp_open_io);
    if (d->hfp_wait_io != NULL)
        FreeVec(d->hfp_wait_io);
    d->ctl_io = d->open_io = d->wait_io = d->hfp_open_io = d->hfp_wait_io = NULL;
    if (d->port != NULL)
        DeleteMsgPort(d->port);
    if (d->tport != NULL)
        DeleteMsgPort(d->tport);
    d->port = d->tport = NULL;
    if (d->sig_ctl >= 0)
        FreeSignal(d->sig_ctl);
    d->sig_ctl = -1;
}

void bta_task_entry(void)
{
    struct Task *me = FindTask(NULL);
    struct BtaDriver *d = (struct BtaDriver *)me->tc_UserData;
    BOOL quit = FALSE;

    d->task = me;
    d->task_ok = task_init(d) ? TRUE : FALSE;
    if (d->task_ok)
        Signal(d->creator, 1UL << d->sig_ack);   /* started; a failed start only signals at exit */

    while (d->task_ok && !quit) {
        ULONG mask = (1UL << d->sig_ctl) | (1UL << d->port->mp_SigBit) | (1UL << d->tport->mp_SigBit);
        ULONG sigs = Wait(mask);
        struct IOBTReq *io;
        UWORD req;
        ULONG now;

        if (sigs & (1UL << d->sig_ctl)) {
            Disable();                    /* AHIsub_Update may set flags from an interrupt */
            req = d->req_flags;
            d->req_flags = 0;
            Enable();
            if (req & BTA_REQ_QUIT)
                quit = TRUE;
        }
        now = bta_now_ms(d);
        while ((io = (struct IOBTReq *)GetMsg(d->port)) != NULL)
            handle_reply(d, io, now);
        if (sigs & (1UL << d->tport->mp_SigBit)) {
            while (GetMsg(d->tport) != NULL)
                d->timer_busy = FALSE;
            tick(d);
        }
        if (quit)
            break;
        pump(d);
        timer_arm(d);
    }

    task_exit(d);
    Forbid();                                    /* the creator may unload this code once it runs */
    Signal(d->creator, 1UL << d->sig_ack);
}
