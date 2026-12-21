/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

/*
 * A2DP playback path of boingtooth.audio: mixed PCM -> resampled to the sink's
 * rate -> SBC frames (BTstack's Bluedroid encoder) -> BTAudioChunk for
 * BTCMD_STREAMWRITE, plus the bitpool adaptation driven by the device's
 * status word.
 */

#include <proto/exec.h>

#include "bta_internal.h"

#define STAGE_STEP      64      /* output frames produced per resampler call */
#define IN_FRAMES_MAX   512     /* input frames for STAGE_STEP outputs at 6:1 */

static ULONG bta_stage_frames;   /* resampled frames waiting in enc_in */
static ULONG bta_stage_cap;      /* capacity of enc_in, frames */
static BOOL  bta_discont;        /* next chunk starts a new run of audio */

/* ---------------------------------------------------------------------- */
/* Helpers                                                                  */
/* ---------------------------------------------------------------------- */

/* SBC frame length in bytes (A2DP specification, section 12.9). */
static ULONG sbc_frame_len(UBYTE mode, UBYTE blocks, UBYTE subbands, UBYTE bitpool)
{
    ULONG ch = (mode == BTSBC_MONO) ? 1 : 2;
    ULONG bits;

    switch (mode) {
    case BTSBC_DUAL:  bits = (ULONG)blocks * 2 * bitpool; break;
    case BTSBC_JOINT: bits = subbands + (ULONG)blocks * bitpool; break;
    default:          bits = (ULONG)blocks * bitpool; break;
    }
    return 4 + (4UL * subbands * ch) / 8 + (bits + 7) / 8;
}

static UBYTE bp_floor(const struct BtaDriver *d)
{
    UBYTE f = BTA_BP_MIN_FLOOR;

    if (f > d->bp_start)
        f = d->bp_start;
    if (f < d->bp_min)
        f = d->bp_min;
    return f;
}

static void bp_apply(struct BtaDriver *d, UBYTE bp)
{
    d->bitpool = bp;
    d->sbc.params.s16BitPool = bp;
}

STATIC_ASSERT((BTA_FIFO_FRAMES & (BTA_FIFO_FRAMES - 1)) == 0, fifo_pow2_a2dp);

/* Takes 'frames' stereo frames from the mixer FIFO. */
static void fifo_pull(struct BtaDriver *d, WORD *dst, ULONG frames)
{
    ULONG avail = d->fifo_wr - d->fifo_rd, i;
    ULONG pos;

    if (avail < frames)
        bta_mix(d, frames);
    /* fifo_size is only ever BTA_FIFO_FRAMES (bta_sub.c), a power of two. */
    pos = d->fifo_rd;
    for (i = 0; i < frames; i++, pos++) {
        ULONG k = 2 * (pos & (BTA_FIFO_FRAMES - 1));

        dst[2 * i] = d->pcm_fifo[k];
        dst[2 * i + 1] = d->pcm_fifo[k + 1];
    }
    d->fifo_rd += frames;
}

/* ---------------------------------------------------------------------- */
/* Setup / teardown                                                         */
/* ---------------------------------------------------------------------- */

BOOL bta_a2dp_setup(struct BtaDriver *d, const struct BTStreamParams *p)
{
    UBYTE start, fpc, ch;
    ULONG rate = p->sp_SampleRate;
    btstack_sbc_allocation_method_t alloc;

    bta_a2dp_teardown(d);
    if ((p->sp_SbcBlocks != 4 && p->sp_SbcBlocks != 8 && p->sp_SbcBlocks != 12 && p->sp_SbcBlocks != 16) ||
        (p->sp_SbcSubbands != 4 && p->sp_SbcSubbands != 8) ||
        p->sp_SbcChannelMode > BTSBC_JOINT || p->sp_SbcMinBitpool < 2 ||
        p->sp_SbcMaxBitpool < p->sp_SbcMinBitpool || rate == 0 || p->sp_FramesPerChunk == 0)
        return FALSE;

    d->bp_min = p->sp_SbcMinBitpool;
    d->bp_max = p->sp_SbcMaxBitpool;
    d->bp_start = p->sp_SbcBitpool;
    if (d->bp_start < d->bp_min)
        d->bp_start = d->bp_min;
    if (d->bp_start > d->bp_max)
        d->bp_start = d->bp_max;
    start = d->bp_start;

    fpc = p->sp_FramesPerChunk;
    while (fpc > 1 && fpc * sbc_frame_len(p->sp_SbcChannelMode, p->sp_SbcBlocks, p->sp_SbcSubbands,
                                          d->bp_max) > BTA_CHUNK_DATA_MAX)
        fpc--;
    ((struct BTStreamParams *)p)->sp_FramesPerChunk = fpc;

    alloc = (p->sp_SbcAllocation == BTSBC_SNR) ? SBC_ALLOCATION_METHOD_SNR : SBC_ALLOCATION_METHOD_LOUDNESS;
    d->sbc_if = btstack_sbc_encoder_bluedroid_init_instance(&d->sbc);
    if (d->sbc_if->configure(&d->sbc, SBC_MODE_STANDARD, p->sp_SbcBlocks, p->sp_SbcSubbands, alloc,
                             (uint16_t)rate, start, (btstack_sbc_channel_mode_t)p->sp_SbcChannelMode) != 0) {
        d->sbc_if = NULL;
        return FALSE;
    }
    bp_apply(d, start);

    ch = (p->sp_SbcChannelMode == BTSBC_MONO) ? 1 : 2;
    d->enc_in_samples = (ULONG)p->sp_SbcBlocks * p->sp_SbcSubbands * ch;
    bta_stage_cap = (ULONG)fpc * p->sp_SbcBlocks * p->sp_SbcSubbands + STAGE_STEP;
    d->enc_in = (WORD *)AllocVec(bta_stage_cap * ch * sizeof(WORD), MEMF_PUBLIC | MEMF_CLEAR);
    if (d->enc_in == NULL) {
        d->sbc_if = NULL;
        return FALSE;
    }
    bta_stage_frames = 0;
    bta_discont = TRUE;
    d->bp_last_change = d->bp_last_congestion = bta_now_ms(d);
    d->chunks_out = 0;
    bta_rs_init(&d->rs_play, d->ac->ahiac_MixFreq, rate, ch, rate < d->ac->ahiac_MixFreq);
    return TRUE;
}

void bta_a2dp_teardown(struct BtaDriver *d)
{
    if (d->enc_in != NULL) {
        FreeVec(d->enc_in);
        d->enc_in = NULL;
    }
    d->enc_in_samples = 0;
    d->sbc_if = NULL;
    bta_stage_frames = 0;
}

/* ---------------------------------------------------------------------- */
/* One chunk                                                                */
/* ---------------------------------------------------------------------- */

BOOL bta_a2dp_fill_chunk(struct BtaDriver *d, struct BtaChunkBuf *cb)
{
    const struct BTStreamParams *p = &d->a2dp_par;
    struct BTAudioChunk *c = (struct BTAudioChunk *)cb->data;
    UBYTE *out = cb->data + BTCHUNK_HDRSIZE;
    UBYTE fpc = p->sp_FramesPerChunk, f;
    UBYTE ch = (p->sp_SbcChannelMode == BTSBC_MONO) ? 1 : 2;
    ULONG fs = (ULONG)p->sp_SbcBlocks * p->sp_SbcSubbands;
    ULONG total = fs * fpc, bytes = 0, flen, t0;
    WORD in_buf[IN_FRAMES_MAX * 2];
    WORD mono_buf[IN_FRAMES_MAX];

    if (d->sbc_if == NULL || d->enc_in == NULL)
        return FALSE;
    t0 = bta_now_ms(d);
    if (d->chunks_out == 0)
        bta_discont = TRUE;          /* nothing in flight: the sink may have run dry */

    while (bta_stage_frames < total) {
        ULONG need = bta_rs_need(&d->rs_play, STAGE_STEP), n;
        const WORD *src = in_buf;

        if (need == 0)
            need = 1;
        if (need > IN_FRAMES_MAX)
            need = IN_FRAMES_MAX;
        fifo_pull(d, in_buf, need);
        bta_gain(in_buf, need * 2, d->out_volume);
        if (ch == 1) {
            bta_downmix(in_buf, mono_buf, need);
            src = mono_buf;
        }
        n = bta_rs_process(&d->rs_play, src, need, d->enc_in + bta_stage_frames * ch,
                           bta_stage_cap - bta_stage_frames);
        bta_stage_frames += n;
    }

    flen = sbc_frame_len(p->sp_SbcChannelMode, p->sp_SbcBlocks, p->sp_SbcSubbands, d->bitpool);
    for (f = 0; f < fpc; f++) {
        d->sbc_if->encode_signed_16(&d->sbc, d->enc_in + (ULONG)f * fs * ch, out + bytes);
        bytes += flen;
    }
    /* keep what was produced beyond this chunk */
    {
        ULONG left = bta_stage_frames - total, i;
        WORD *dst = d->enc_in, *src = d->enc_in + total * ch;

        for (i = 0; i < left * ch; i++)
            dst[i] = src[i];
        bta_stage_frames = left;
    }

    c->bach_Version = BTCHUNK_VERSION;
    c->bach_Codec = BTCODEC_SBC;
    c->bach_Samples = (UWORD)total;
    c->bach_Bytes = (UWORD)bytes;
    c->bach_Flags = bta_discont ? BTCHF_DISCONTINUITY : 0;
    c->bach_SbcHeader = fpc;
    bta_discont = FALSE;

    cb->io.iobt_Req.io_Command = BTCMD_STREAMWRITE;
    cb->io.iobt_Req.io_Data = cb->data;
    cb->io.iobt_Req.io_Length = BTCHUNK_HDRSIZE + bytes;
    cb->io.iobt_Req.io_Error = 0;
    cb->io.iobt_Req.io_Actual = 0;
    cb->io.iobt_Req.io_Offset = 0;
    cb->io.iobt_Handle = d->a2dp_handle;
    d->enc_eclocks += bta_now_ms(d) - t0;      /* milliseconds spent encoding */
    return TRUE;
}

/* A STREAMWRITE came back: bookkeeping and bitpool adaptation. */
void bta_a2dp_on_reply(struct BtaDriver *d, struct IOBTReq *io)
{
    struct BtaChunkBuf *cb = (struct BtaChunkBuf *)io;
    ULONG status = io->iobt_Req.io_Offset, now = bta_now_ms(d);
    UBYTE floor = bp_floor(d);

    cb->busy = 0;
    if (d->chunks_out != 0)
        d->chunks_out--;
    if (io->iobt_Req.io_Error != 0 || d->sbc_if == NULL)
        return;

    if (status & BTWS_UNDERRUN)
        d->underruns++;
    if (status & BTWS_CONGESTED) {
        d->bp_last_congestion = now;
        if (d->bitpool > floor && (now - d->bp_last_change) >= BTA_BP_DOWN_MIN_MS) {
            UBYTE bp = (d->bitpool > floor + BTA_BP_DOWN_STEP) ? (UBYTE)(d->bitpool - BTA_BP_DOWN_STEP) : floor;

            bp_apply(d, bp);
            d->bp_last_change = now;
        }
    } else if (d->bitpool < d->bp_start &&
               (now - d->bp_last_congestion) >= BTA_BP_UP_AFTER_MS &&
               (now - d->bp_last_change) >= BTA_BP_UP_AFTER_MS) {
        UBYTE bp = (d->bitpool + BTA_BP_UP_STEP < d->bp_start) ? (UBYTE)(d->bitpool + BTA_BP_UP_STEP) : d->bp_start;

        bp_apply(d, bp);
        d->bp_last_change = now;
    }
    if (status & BTWS_DROPPED)
        bta_discont = TRUE;
}
