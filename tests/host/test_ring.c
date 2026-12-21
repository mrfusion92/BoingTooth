/* src/serial/ser_ring.c: the byte ring used by the serial channels, against a
   plain FIFO model, with random put/get/skip/resize and wrap-around. */
#include "assert.h"
#include "../../src/serial/ser_ring.c"

static ULONG rng = 99;
static ULONG rnd(void) { rng = rng * 1664525UL + 1013904223UL; return rng >> 8; }

#define MODEL 4096
static UBYTE model[MODEL];
static ULONG mlen;
static UBYTE next_byte;

static void check_same(struct SerRing *r)
{
    ULONG i, n = r->count;
    UBYTE *p;
    ULONG run = ser_ring_contig(r, &p);

    CHECK_EQ(n, mlen);
    CHECK(run <= n);
    CHECK(n == 0 || run > 0);
    for (i = 0; i < run; i++)
        if (p[i] != model[i]) {
            CHECK(0);
            return;
        }
}

int main(void)
{
    struct SerRing r;
    UBYTE tmp[600];
    ULONG op, n, i, got;

    CHECK(!ser_ring_alloc(&r, 0));
    CHECK(r.buf == NULL && r.size == 0);
    CHECK_EQ(ser_ring_put(&r, tmp, 0), 0);

    CHECK(ser_ring_alloc(&r, 37));
    for (op = 0; op < 200000; op++) {
        switch (rnd() % 8) {
        case 0: case 1: case 2:                         /* put */
            n = rnd() % 60;
            for (i = 0; i < n; i++)
                tmp[i] = (UBYTE)(next_byte + i);
            got = ser_ring_put(&r, tmp, n);
            CHECK(got == (n < r.size - mlen ? n : r.size - mlen));
            memcpy(model + mlen, tmp, got);
            mlen += got;
            next_byte = (UBYTE)(next_byte + got);
            break;
        case 3: case 4:                                 /* get */
            n = rnd() % 60;
            got = ser_ring_get(&r, tmp, n);
            CHECK(got == (n < mlen ? n : mlen));
            CHECK(memcmp(tmp, model, got) == 0);
            memmove(model, model + got, mlen - got);
            mlen -= got;
            break;
        case 5:                                         /* skip */
            n = rnd() % 60;
            if (n > mlen)
                n = mlen;
            ser_ring_skip(&r, n);
            memmove(model, model + n, mlen - n);
            mlen -= n;
            break;
        case 6:                                         /* resize, keeping the data */
            n = rnd() % 100;
            if (ser_ring_resize(&r, n)) {
                CHECK(n != 0 && n >= mlen);
                CHECK_EQ(r.size, n);
            } else {
                CHECK(n == 0 || n < mlen);
            }
            break;
        default:
            if (rnd() % 50 == 0) {
                ser_ring_clear(&r);
                mlen = 0;
            }
            break;
        }
        check_same(&r);
        CHECK(r.head < r.size && r.tail < r.size);
    }
    /* a ring filled exactly, then resized to exactly its content */
    ser_ring_clear(&r);
    mlen = 0;
    if (!ser_ring_resize(&r, 16)) {}
    for (i = 0; i < 16; i++)
        tmp[i] = (UBYTE)i;
    CHECK_EQ(ser_ring_put(&r, tmp, 16), 16);
    CHECK_EQ(ser_ring_put(&r, tmp, 1), 0);
    CHECK_EQ(ser_ring_get(&r, tmp + 100, 5), 5);
    CHECK_EQ(ser_ring_put(&r, tmp, 5), 5);              /* wraps */
    CHECK(ser_ring_resize(&r, 16));
    CHECK(!ser_ring_resize(&r, 15));
    CHECK(ser_ring_resize(&r, 16));
    CHECK_EQ(ser_ring_get(&r, tmp + 200, 16), 16);
    for (i = 0; i < 11; i++)
        CHECK_EQ(tmp[200 + i], i + 5);
    for (i = 0; i < 5; i++)
        CHECK_EQ(tmp[211 + i], i);
    ser_ring_free(&r);
    CHECK(r.buf == NULL && r.size == 0 && r.count == 0);
    return t_done("ring");
}
