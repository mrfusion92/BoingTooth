/* ahi/bta_dsp.c: resampler, gain and the small format converters. The real
   file is included. */
#include "assert.h"
#include <stdlib.h>
#include "../../ahi/bta_dsp.c"

static ULONG rng = 12345;
static ULONG rnd(void) { rng = rng * 1664525UL + 1013904223UL; return rng >> 8; }

static const ULONG rates[] = { 8000, 11025, 16000, 22050, 32000, 44100, 48000 };
#define NRATES 7

/* A test signal: a slow ramp with a wiggle, so interpolation errors show. */
static void make_signal(WORD *s, ULONG frames, UBYTE nch)
{
    ULONG i;
    UBYTE c;

    for (i = 0; i < frames; i++)
        for (c = 0; c < nch; c++)
            s[i * nch + c] = (WORD)((LONG)((i * 7 + c * 1000) % 20000) - 10000 + (LONG)(rnd() % 50));
}

/* Whole signal in one call versus blocks of random size: the output must be identical. */
static void run_pair(ULONG in_rate, ULONG out_rate, UBYTE nch, BOOL lowpass)
{
    enum { N = 5000 };
    static WORD in[N * 2], a[N * 8 * 2], b[N * 8 * 2];
    struct BtaResampler ra, rb;
    ULONG na, nb = 0, pos = 0, expect;

    make_signal(in, N, nch);
    bta_rs_init(&ra, in_rate, out_rate, nch, lowpass);
    bta_rs_init(&rb, in_rate, out_rate, nch, lowpass);
    na = bta_rs_process(&ra, in, N, a, N * 8);
    while (pos < N) {
        ULONG n = 1 + rnd() % 700;

        if (n > N - pos)
            n = N - pos;
        nb += bta_rs_process(&rb, in + pos * nch, n, b + nb * nch, N * 8 - nb);
        pos += n;
    }
    CHECK_EQ(na, nb);
    CHECK(memcmp(a, b, (size_t)na * nch * sizeof(WORD)) == 0);

    /* length: out/in of the input, within a frame or two */
    expect = (ULONG)((unsigned long long)N * out_rate / in_rate);
    CHECK(na + 2 >= expect && na <= expect + 2);
    if (na + 2 < expect || na > expect + 2)
        fprintf(stderr, "  %lu -> %lu ch %u lp %d: %lu frames, expected %lu\n", (unsigned long)in_rate,
                (unsigned long)out_rate, nch, lowpass, (unsigned long)na, (unsigned long)expect);
}

static void test_resampler(void)
{
    int i, o, ch, lp;

    for (i = 0; i < NRATES; i++)
        for (o = 0; o < NRATES; o++)
            for (ch = 1; ch <= 2; ch++)
                for (lp = 0; lp < 2; lp++)
                    run_pair(rates[i], rates[o], (UBYTE)ch, lp);
}

static void test_identity(void)
{
    struct BtaResampler r;
    WORD in[64], out[64];
    ULONG i;

    for (i = 0; i < 64; i++)
        in[i] = (WORD)(i * 500 - 16000);
    bta_rs_init(&r, 44100, 44100, 2, FALSE);
    CHECK(r.identity);
    CHECK_EQ(bta_rs_need(&r, 17), 17);
    memset(out, 0, sizeof(out));
    CHECK_EQ(bta_rs_process(&r, in, 32, out, 32), 32);
    CHECK(memcmp(in, out, 64 * sizeof(WORD)) == 0);
    memset(out, 0, sizeof(out));
    CHECK_EQ(bta_rs_process(&r, in, 32, out, 10), 10);            /* limited by the output */
    CHECK(memcmp(in, out, 20 * sizeof(WORD)) == 0 && out[20] == 0);
    bta_rs_init(&r, 48000, 48000, 1, TRUE);                       /* lowpass is off when not going down */
    CHECK(r.identity);
}

/* Constant input stays constant (no filter), and settles to the same level
   (with the low-pass) when going down. */
static void test_dc(void)
{
    struct BtaResampler r;
    static WORD in[4000], out[8000];
    ULONG i, n;

    for (i = 0; i < 4000; i++)
        in[i] = 12000;
    bta_rs_init(&r, 16000, 48000, 1, FALSE);
    n = bta_rs_process(&r, in, 1000, out, 8000);
    CHECK(n > 2900);
    for (i = 0; i < n; i++)
        CHECK_EQ(out[i], 12000);
    bta_rs_init(&r, 48000, 16000, 1, TRUE);
    CHECK(r.lowpass);
    n = bta_rs_process(&r, in, 4000, out, 8000);
    for (i = n / 2; i < n; i++)
        CHECK(out[i] > 11800 && out[i] < 12200);
}

/* bta_rs_need: never more output than asked for, and short by at most the
   up-conversion ratio rounded up (its comment in bta_dsp.c says "one fewer",
   which only holds up to 2:1; the callers loop until they have enough). */
static void test_need(void)
{
    int i, o;

    for (i = 0; i < NRATES; i++)
        for (o = 0; o < NRATES; o++) {
            struct BtaResampler r;
            static WORD in[20000], out[20000];
            ULONG want, need, got, ratio;

            bta_rs_init(&r, rates[i], rates[o], 2, FALSE);
            want = 480;
            need = bta_rs_need(&r, want);
            CHECK(need * 2 <= sizeof(in) / sizeof(in[0]));
            memset(in, 0, sizeof(in));
            got = bta_rs_process(&r, in, need, out, want);
            ratio = rates[o] / rates[i] + 1;
            CHECK(got <= want);
            CHECK(got + ratio >= want);
            /* and a second block from the same state keeps the same bounds */
            need = bta_rs_need(&r, want);
            got = bta_rs_process(&r, in, need, out, want);
            CHECK(got <= want && got + ratio >= want);
        }
}

/* A small output buffer is never overrun (ASan checks the exact allocation). */
static void test_max_out(void)
{
    struct BtaResampler r;
    WORD in[400];
    WORD *out;
    ULONG n;
    int lp;

    for (lp = 0; lp < 2; lp++) {
        make_signal(in, 200, 2);
        bta_rs_init(&r, 8000, 48000, 2, lp);
        out = malloc(7 * 2 * sizeof(WORD));
        n = bta_rs_process(&r, in, 200, out, 7);
        CHECK(n <= 7);
        free(out);
    }
}

static WORD ref_gain(WORD s, ULONG g)
{
    long long v = ((long long)s * (long long)g) >> 16;

    return (WORD)(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
}

static void test_gain(void)
{
    static const WORD edge[] = { -32768, -32767, -32766, -16385, -16384, -2, -1, 0, 1, 2, 16383, 16384, 32766, 32767 };
    static const ULONG fixed[] = { 0, 1, 2, 0x7FFF, 0x8000, 0x8001, 0xFFFE, 0xFFFF, 0x10000, 0x10001, 0x10002,
                                   0x18000, 0x1FFFF, 0x20000, 0x20001, 0x30000, 0x7FFFF, 0x80000, 0xFFFFF,
                                   0x100000, 0x7FFFFFFF, 0x80000000UL, 0xFFFFFFFFUL };
    WORD buf[16], want[16];
    ULONG i, j, k, g;

    for (j = 0; j < sizeof(fixed) / sizeof(fixed[0]); j++) {
        for (i = 0; i < 14; i++) {
            buf[i] = edge[i];
            want[i] = ref_gain(edge[i], fixed[j]);
        }
        bta_gain(buf, 14, fixed[j]);
        for (i = 0; i < 14; i++)
            CHECK_EQ(buf[i], want[i]);
    }
    /* many gains, every edge sample and random ones */
    for (k = 0; k < 20000; k++) {
        g = (k & 1) ? rnd() % 0x10000 : rnd() % 0x400000;
        for (i = 0; i < 16; i++) {
            buf[i] = (i < 14) ? edge[i] : (WORD)rnd();
            want[i] = ref_gain(buf[i], g);
        }
        bta_gain(buf, 16, g);
        for (i = 0; i < 16; i++)
            if (buf[i] != want[i]) {
                CHECK_EQ(buf[i], want[i]);
                fprintf(stderr, "  gain 0x%lx\n", (unsigned long)g);
                return;
            }
        t_checks++;
    }
    /* unity is a no-op, n = 0 touches nothing */
    buf[0] = -32768;
    bta_gain(buf, 1, 0x10000);
    CHECK_EQ(buf[0], -32768);
    bta_gain(buf, 0, 0x30000);
    CHECK_EQ(buf[0], -32768);
}

static void test_formats(void)
{
    LONG in32[4] = { 0x7FFFFFFF, (LONG)0x80000000, 0x00010000, -1 };
    WORD o16[4], st[8], mono[4] = { 1, -2, 30000, -30000 };
    UWORD sw[2] = { 0x1234, 0xABCD };

    bta_conv32to16(in32, o16, 4);
    CHECK_EQ(o16[0], 32767);
    CHECK_EQ(o16[1], -32768);
    CHECK_EQ(o16[2], 1);
    CHECK_EQ(o16[3], -1);

    st[0] = 32767; st[1] = 32767; st[2] = -32768; st[3] = -32768; st[4] = 3; st[5] = 4; st[6] = -3; st[7] = -4;
    bta_downmix(st, o16, 4);
    CHECK_EQ(o16[0], 32767);
    CHECK_EQ(o16[1], -32768);
    CHECK_EQ(o16[2], 3);
    CHECK_EQ(o16[3], -4);

    bta_dup_stereo(mono, st, 4);
    CHECK(st[0] == 1 && st[1] == 1 && st[2] == -2 && st[3] == -2 && st[6] == -30000 && st[7] == -30000);
    {   /* in place, back to front */
        WORD buf[8] = { 5, 6, 7, 8 };
        bta_dup_stereo(buf, buf, 4);
        CHECK(buf[0] == 5 && buf[1] == 5 && buf[2] == 6 && buf[3] == 6 && buf[6] == 8 && buf[7] == 8);
    }
    bta_swap16((WORD *)sw, 2);
    CHECK(sw[0] == 0x3412 && sw[1] == 0xCDAB);
}

int main(void)
{
    test_resampler();
    test_identity();
    test_dc();
    test_need();
    test_max_out();
    test_gain();
    test_formats();
    return t_done("dsp");
}
