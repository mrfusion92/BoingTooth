/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

/*
 * HFP microphone path of boingtooth.audio: SCO records (CVSD with packet loss
 * concealment, or mSBC through the Bluedroid decoder) -> mono PCM at 8/16 kHz
 * -> resampled to the AHI mixing rate -> AHIST_S16S buffers for the sampler
 * hook. The speaker side (SCO writes) lives in bta_task.c with the other
 * request handling.
 */

#include <proto/exec.h>
#include <proto/utility.h>

#include "bta_internal.h"

#define PCM_SLICE   256        /* mono input frames converted at a time */
#define MAX_RATIO   6          /* 48000 / 8000 */

/* ---------------------------------------------------------------------- */
/* Decoded PCM                                                              */
/* ---------------------------------------------------------------------- */

static void pcm_append(struct BtaDriver *d, const WORD *src, ULONG n)
{
    ULONG room = d->hfp_pcm_size - d->hfp_pcm_count, i;

    if (n > room)
        n = room;
    for (i = 0; i < n; i++)
        d->hfp_pcm[d->hfp_pcm_count + i] = src[i];
    d->hfp_pcm_count += n;
}

static void msbc_pcm_cb(int16_t *data, int num_samples, int num_channels, int sample_rate, void *ctx)
{
    struct BtaDriver *d = (struct BtaDriver *)ctx;

    UNUSED(sample_rate);
    if (num_samples <= 0)
        return;
    if (num_channels == 2) {
        ULONG i;
        WORD mono[BTA_MSBC_FRAME_SAMPLES];

        for (i = 0; i < (ULONG)num_samples / 2 && i < BTA_MSBC_FRAME_SAMPLES; i++)
            mono[i] = (WORD)(((LONG)data[2 * i] + (LONG)data[2 * i + 1]) >> 1);
        pcm_append(d, mono, i);
        return;
    }
    pcm_append(d, data, (ULONG)num_samples);
}

/* ---------------------------------------------------------------------- */
/* Setup / teardown                                                         */
/* ---------------------------------------------------------------------- */

BOOL bta_hfp_setup(struct BtaDriver *d, const struct BTStreamParams *p)
{
    const btstack_sbc_encoder_t *enc;
    ULONG rate;

    bta_hfp_teardown(d);
    d->hfp_codec_id = p->sp_Codec;
    rate = (p->sp_Codec == BTCODEC_MSBC) ? 16000 : 8000;

    d->hfp_pcm_size = 4096;
    d->hfp_pcm = (WORD *)AllocVec(d->hfp_pcm_size * sizeof(WORD), MEMF_PUBLIC | MEMF_CLEAR);
    d->recbuf[0] = (WORD *)AllocVec(BTA_REC_FRAMES * 2 * sizeof(WORD), MEMF_PUBLIC | MEMF_CLEAR);
    d->recbuf[1] = (WORD *)AllocVec(BTA_REC_FRAMES * 2 * sizeof(WORD), MEMF_PUBLIC | MEMF_CLEAR);
    if (d->hfp_pcm == NULL || d->recbuf[0] == NULL || d->recbuf[1] == NULL) {
        bta_hfp_teardown(d);
        return FALSE;
    }
    d->hfp_pcm_count = 0;
    d->rec_cur = 0;
    d->rec_frames = 0;

    if (p->sp_Codec == BTCODEC_MSBC) {
        d->msbc_dec_if = btstack_sbc_decoder_bluedroid_init_instance(&d->msbc_dec);
        d->msbc_dec_if->configure(&d->msbc_dec, SBC_MODE_mSBC, msbc_pcm_cb, d);
        enc = btstack_sbc_encoder_bluedroid_init_instance(&d->msbc_enc);
        enc->configure(&d->msbc_enc, SBC_MODE_mSBC, 15, 8, SBC_ALLOCATION_METHOD_LOUDNESS, 16000, 26,
                       SBC_CHANNEL_MODE_MONO);
        hfp_codec_init_msbc_with_codec(&d->hfp_codec, enc, &d->msbc_enc);
    } else {
        btstack_cvsd_plc_init(&d->cvsd_plc);
    }
    d->msbc_good = d->msbc_bad = 0;
    d->msbc_window_start = bta_now_ms(d);

    /* microphone: HFP rate -> mixing rate; speaker: mixing rate -> HFP rate */
    bta_rs_init(&d->rs_rec, rate, d->ac->ahiac_MixFreq, 1, FALSE);
    bta_rs_init(&d->rs_play, d->ac->ahiac_MixFreq, rate, 1, TRUE);
    return TRUE;
}

void bta_hfp_teardown(struct BtaDriver *d)
{
    if (d->hfp_pcm != NULL) {
        FreeVec(d->hfp_pcm);
        d->hfp_pcm = NULL;
    }
    if (d->recbuf[0] != NULL) {
        FreeVec(d->recbuf[0]);
        d->recbuf[0] = NULL;
    }
    if (d->recbuf[1] != NULL) {
        FreeVec(d->recbuf[1]);
        d->recbuf[1] = NULL;
    }
    d->hfp_pcm_count = d->hfp_pcm_size = 0;
    d->rec_frames = 0;
    d->msbc_dec_if = NULL;
}

/* ---------------------------------------------------------------------- */
/* Recording                                                                */
/* ---------------------------------------------------------------------- */

static void rec_deliver(struct BtaDriver *d)
{
    struct AHIAudioCtrlDrv *ac = d->ac;
    struct AHIRecordMessage msg;

    if (d->rec_frames == 0)
        return;
    if ((d->active & AHISF_RECORD) && ac->ahiac_SamplerFunc != NULL && d->recbuf[d->rec_cur] != NULL) {
        msg.ahirm_Type = AHIST_S16S;
        msg.ahirm_Buffer = d->recbuf[d->rec_cur];
        msg.ahirm_Length = d->rec_frames;
        Forbid();                           /* see bta_Disable() */
        if (d->active & AHISF_RECORD)
            CallHookPkt(ac->ahiac_SamplerFunc, ac, &msg);
        Permit();
        d->rec_cur ^= 1;
    }
    d->rec_frames = 0;
}

/* Converts the decoded mono PCM to the mixing rate and stereo, and hands full
   buffers to AHI. */
static void rec_flush_pcm(struct BtaDriver *d)
{
    ULONG pos = 0;

    while (pos < d->hfp_pcm_count) {
        ULONG n = d->hfp_pcm_count - pos, cap, got;
        WORD *dst;

        if (n > PCM_SLICE)
            n = PCM_SLICE;
        cap = n * MAX_RATIO + 2;
        if (d->rec_frames + cap > BTA_REC_FRAMES)
            rec_deliver(d);
        bta_gain(d->hfp_pcm + pos, n, d->in_gain);
        dst = d->recbuf[d->rec_cur] + d->rec_frames * 2;
        got = bta_rs_process(&d->rs_rec, d->hfp_pcm + pos, n, dst, cap);
        bta_dup_stereo(dst, dst, got);
        d->rec_frames += got;
        pos += n;
        if (d->rec_frames >= BTA_REC_DELIVER)
            rec_deliver(d);
    }
    d->hfp_pcm_count = 0;
}

/* A STREAMREAD came back with whole SCO records. */
void bta_hfp_on_read(struct BtaDriver *d, struct BtaScoBuf *sb)
{
    const UBYTE *data = sb->data;
    ULONG total = sb->io.iobt_Req.io_Actual, pos = 0;

    sb->busy = 0;
    if (sb->io.iobt_Req.io_Error != 0 || d->hfp_pcm == NULL)
        return;
    if (total > BTA_SCO_BUF_SIZE)
        total = BTA_SCO_BUF_SIZE;

    while (pos + BTSCOREC_HDRSIZE <= total) {
        UBYTE status = data[pos], len = data[pos + 1];
        const UBYTE *payload = data + pos + BTSCOREC_HDRSIZE;

        if (pos + BTSCOREC_HDRSIZE + len > total)
            break;
        pos += BTSCOREC_HDRSIZE + len;

        if (d->hfp_codec_id == BTCODEC_MSBC) {
            if (d->msbc_dec_if != NULL)
                d->msbc_dec_if->decode_signed_16(&d->msbc_dec, status, payload, len);
        } else {
            ULONG done = 0, samples = len / 2;

            while (done < samples) {
                int16_t in[CVSD_FS], out[CVSD_FS];
                ULONG n = samples - done, i;

                if (n > CVSD_FS)
                    n = CVSD_FS;
                for (i = 0; i < n; i++)      /* SCO carries little-endian samples */
                    in[i] = (int16_t)(payload[2 * (done + i)] | (payload[2 * (done + i) + 1] << 8));
                btstack_cvsd_plc_process_data(&d->cvsd_plc, status != 0, in, (uint16_t)n, out);
                pcm_append(d, out, n);
                done += n;
            }
        }
    }
    if (d->active & AHISF_RECORD)
        rec_flush_pcm(d);
    else
        d->hfp_pcm_count = 0;
}

/* mSBC that mostly fails to decode (controllers that do not pass the
   transparent data through): ask the device to renegotiate with CVSD. */
void bta_hfp_check_quality(struct BtaDriver *d)
{
    ULONG now = bta_now_ms(d), good, bad, dg, db;

    if (d->hfp_codec_id != BTCODEC_MSBC || d->msbc_dec_if == NULL)
        return;
    if ((now - d->msbc_window_start) < BTA_MSBC_CHECK_MS)
        return;
    good = (ULONG)d->msbc_dec.good_frames_nr;
    bad = (ULONG)d->msbc_dec.bad_frames_nr + (ULONG)d->msbc_dec.zero_frames_nr;
    dg = good - d->msbc_good;
    db = bad - d->msbc_bad;
    d->msbc_good = good;
    d->msbc_bad = bad;
    d->msbc_window_start = now;
    if (dg + db >= 10 && db * 100 > (dg + db) * BTA_MSBC_BAD_PERCENT)
        bta_request_ctrl(d, BTSCTL_FORCECVSD, 0, 0);
}
