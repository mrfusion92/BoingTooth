/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

/*
 * Sample-rate conversion (linear interpolation with an optional low-pass
 * in front when the rate goes down), format conversion and gain. Integer
 * arithmetic only, except for the one-off filter design.
 */

#include "bta_internal.h"

#define RS_CHUNK   128          /* input frames filtered at a time */
#define Q14        16384

/* ---------------------------------------------------------------------- */
/* Filter design (called when a conversion is set up, never per sample)     */
/* ---------------------------------------------------------------------- */

/* tan(x) for 0 < x < 1.5 from the Taylor series of sin and cos. */
static double dsp_tan(double x)
{
    double x2 = x * x, term = x, s = x, c = 1.0, t = 1.0;
    int i;

    for (i = 1; i < 14; i++) {
        term = term * x2 / ((2.0 * i) * (2.0 * i + 1.0));
        s += (i & 1) ? -term : term;
        t = t * x2 / ((2.0 * i - 1.0) * (2.0 * i));
        c += (i & 1) ? -t : t;
    }
    return s / c;
}

static LONG dsp_q14(double v)
{
    return (LONG)(v * Q14 + (v < 0 ? -0.5 : 0.5));
}

/* Second order Butterworth low-pass, cutoff = 0.45 x out rate, designed at
   the input rate. */
static void dsp_design(struct BtaResampler *r)
{
    double ratio = 0.45 * (double)r->out_rate / (double)r->in_rate;
    double k, norm, q = 0.70710678;
    const double pi = 3.14159265358979;
    double b0, a1, a2;

    if (ratio > 0.45)
        ratio = 0.45;
    k = dsp_tan(pi * ratio);
    norm = 1.0 / (1.0 + k / q + k * k);
    b0 = k * k * norm;
    a1 = 2.0 * (k * k - 1.0) * norm;
    a2 = (1.0 - k / q + k * k) * norm;
    r->b0 = dsp_q14(b0);
    r->b1 = dsp_q14(2.0 * b0);
    r->b2 = r->b0;
    r->a1 = dsp_q14(a1);
    r->a2 = dsp_q14(a2);
}

/* ---------------------------------------------------------------------- */
/* Resampler                                                                */
/* ---------------------------------------------------------------------- */

void bta_rs_init(struct BtaResampler *r, ULONG in_rate, ULONG out_rate,
                 UBYTE channels, BOOL lowpass)
{
    UBYTE c;

    r->in_rate = in_rate;
    r->out_rate = out_rate;
    r->channels = (channels == 1) ? 1 : 2;
    r->step = (out_rate != 0) ? (in_rate << 16) / out_rate : 0x10000;
    r->phase = 0;
    r->primed = FALSE;
    r->last[0] = r->last[1] = 0;
    r->lowpass = (lowpass && out_rate < in_rate) ? TRUE : FALSE;
    r->identity = (in_rate == out_rate && !r->lowpass) ? TRUE : FALSE;
    for (c = 0; c < 2; c++)
        r->z1[c] = r->z2[c] = 0;
    r->b0 = r->b1 = r->b2 = r->a1 = r->a2 = 0;
    if (r->lowpass)
        dsp_design(r);
}

/* Input frames that bta_rs_process() consumes to give at most out_frames
   output frames (it then produces out_frames, or one fewer). */
ULONG bta_rs_need(const struct BtaResampler *r, ULONG out_frames)
{
    unsigned long long pos;

    if (r->identity)
        return out_frames;
    pos = (unsigned long long)r->phase + (unsigned long long)out_frames * r->step;
    return (ULONG)(pos >> 16);
}

/* One biquad step in transposed direct form II, Q14. */
static WORD dsp_biquad(struct BtaResampler *r, UBYTE ch, LONG x)
{
    long long y, acc;
    LONG out;

    y = ((long long)r->b0 * x + r->z1[ch]);
    out = (LONG)((y + (Q14 / 2)) >> 14);
    if (out > 32767)
        out = 32767;
    else if (out < -32768)
        out = -32768;
    acc = (long long)r->b1 * x - (long long)r->a1 * out + r->z2[ch];
    r->z1[ch] = (LONG)acc;
    acc = (long long)r->b2 * x - (long long)r->a2 * out;
    r->z2[ch] = (LONG)acc;
    return (WORD)out;
}

/* Linear interpolation over one block of input. Position 0 is the 'last'
   frame of the previous block, input frame j sits at position j + 1. All the
   input is consumed: the phase left over is relative to the new last frame. */
static ULONG rs_core(struct BtaResampler *r, const WORD *in, ULONG n, WORD *out, ULONG max_out)
{
    ULONG produced = 0, limit = n << 16;
    UBYTE nch = r->channels, c;

    if (n == 0)
        return 0;
    if (!r->primed) {
        for (c = 0; c < nch; c++)
            r->last[c] = in[c];
        r->primed = TRUE;
    }
    while (produced < max_out && r->phase < limit) {
        ULONG a = r->phase >> 16;
        LONG f = (LONG)(r->phase & 0xFFFF);

        for (c = 0; c < nch; c++) {
            LONG s0 = (a == 0) ? r->last[c] : in[(a - 1) * nch + c];
            LONG s1 = in[a * nch + c];

            out[produced * nch + c] = (WORD)(s0 + (((s1 - s0) * f) >> 16));
        }
        produced++;
        r->phase += r->step;
    }
    for (c = 0; c < nch; c++)
        r->last[c] = in[(n - 1) * nch + c];
    if (r->phase >= limit)
        r->phase -= limit;
    else
        r->phase = 0;                 /* output was full first: drop the rest */
    return produced;
}

ULONG bta_rs_process(struct BtaResampler *r, const WORD *in, ULONG in_frames,
                     WORD *out, ULONG max_out)
{
    UBYTE nch = r->channels, c;
    ULONG produced = 0, i;
    WORD tmp[RS_CHUNK * 2];

    if (r->identity) {
        ULONG n = (in_frames < max_out) ? in_frames : max_out;

        for (i = 0; i < n * nch; i++)
            out[i] = in[i];
        return n;
    }
    if (!r->lowpass)
        return rs_core(r, in, in_frames, out, max_out);

    while (in_frames != 0) {
        ULONG n = (in_frames < RS_CHUNK) ? in_frames : RS_CHUNK;

        for (i = 0; i < n; i++)
            for (c = 0; c < nch; c++)
                tmp[i * nch + c] = dsp_biquad(r, c, in[i * nch + c]);
        produced += rs_core(r, tmp, n, out + produced * nch, max_out - produced);
        in += n * nch;
        in_frames -= n;
    }
    return produced;
}

/* ---------------------------------------------------------------------- */
/* Formats and gain                                                         */
/* ---------------------------------------------------------------------- */

void bta_conv32to16(const LONG *in, WORD *out, ULONG samples)
{
    ULONG i;

    for (i = 0; i < samples; i++)
        out[i] = (WORD)(in[i] >> 16);
}

void bta_downmix(const WORD *stereo, WORD *mono, ULONG frames)
{
    ULONG i;

    for (i = 0; i < frames; i++)
        mono[i] = (WORD)(((LONG)stereo[2 * i] + (LONG)stereo[2 * i + 1]) >> 1);
}

void bta_dup_stereo(const WORD *mono, WORD *stereo, ULONG frames)
{
    ULONG i;

    for (i = frames; i-- > 0; ) {      /* back to front: works in place */
        WORD v = mono[i];

        stereo[2 * i] = v;
        stereo[2 * i + 1] = v;
    }
}

void bta_gain(WORD *samples, ULONG n, ULONG fixed16)
{
    ULONG i;

    if (fixed16 == 0x10000UL)
        return;
    if (fixed16 < 0x10000UL) {
        /* |sample * gain| <= 2^31 and the result never exceeds the sample in size, so
           32-bit arithmetic is exact and no saturation is needed. Same result as below. */
        LONG g = (LONG)fixed16;

        for (i = 0; i < n; i++)
            samples[i] = (WORD)(((LONG)samples[i] * g) >> 16);
        return;
    }
    for (i = 0; i < n; i++) {
        long long v = ((long long)samples[i] * (long long)fixed16) >> 16;

        if (v > 32767)
            v = 32767;
        else if (v < -32768)
            v = -32768;
        samples[i] = (WORD)v;
    }
}

void bta_swap16(WORD *samples, ULONG n)
{
    UWORD *p = (UWORD *)samples;
    ULONG i;

    for (i = 0; i < n; i++)
        p[i] = (UWORD)((p[i] << 8) | (p[i] >> 8));
}
