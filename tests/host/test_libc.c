/* src/common/libc_min.c: memcpy / memmove / memset against a plain byte loop,
   every size 0..80, every source and destination alignment, overlaps from -40
   to +40. The functions come from the real file, built with 4-byte "long" and
   renamed lm_* (see the Makefile) so that they are not mixed up with the host's. */
#include "assert.h"
#include <stdlib.h>

void *lm_memcpy(void *dst, const void *src, size_t n);
void *lm_memmove(void *dst, const void *src, size_t n);
void *lm_memset(void *dst, int c, size_t n);
int   lm_memcmp(const void *a, const void *b, size_t n);
size_t lm_strlen(const char *s);

#define SZ 512
#define GUARD 0xA5

static unsigned char src_pat(int i) { return (unsigned char)(i * 31 + 7); }

static void test_memcpy(void)
{
    static unsigned char src[SZ], dst[SZ], want[SZ];
    int n, so, dof, i;

    for (n = 0; n <= 80; n++)
        for (so = 0; so < 8; so++)
            for (dof = 0; dof < 8; dof++) {
                for (i = 0; i < SZ; i++) {
                    src[i] = src_pat(i);
                    dst[i] = GUARD;
                    want[i] = GUARD;
                }
                for (i = 0; i < n; i++)
                    want[16 + dof + i] = src[16 + so + i];
                CHECK(lm_memcpy(dst + 16 + dof, src + 16 + so, (size_t)n) == dst + 16 + dof);
                if (memcmp(dst, want, SZ) != 0) {
                    CHECK(0);
                    fprintf(stderr, "  memcpy n=%d so=%d do=%d\n", n, so, dof);
                    return;
                }
                t_checks++;
            }
}

/* delta = dst - src; dst below src for memcpy as well (its documented overlap case) */
static void test_overlap(int use_memmove)
{
    static unsigned char buf[SZ], want[SZ], tmp[SZ];
    int n, so, delta, i;

    for (n = 0; n <= 80; n++)
        for (so = 0; so < 8; so++)
            for (delta = -40; delta <= 40; delta++) {
                unsigned char *s = buf + 100 + so, *d = s + delta;

                if (!use_memmove && delta > 0)
                    continue;                           /* memcpy: dst >= src overlap is not promised */
                for (i = 0; i < SZ; i++)
                    buf[i] = want[i] = src_pat(i);
                memcpy(tmp, s, (size_t)n);              /* the host's, on the side: the reference */
                memcpy(want + 100 + so + delta, tmp, (size_t)n);
                if (use_memmove)
                    CHECK(lm_memmove(d, s, (size_t)n) == d);
                else
                    CHECK(lm_memcpy(d, s, (size_t)n) == d);
                if (memcmp(buf, want, SZ) != 0) {
                    CHECK(0);
                    fprintf(stderr, "  %s n=%d so=%d delta=%d\n", use_memmove ? "memmove" : "memcpy", n, so, delta);
                    return;
                }
                t_checks++;
            }
}

static void test_memset(void)
{
    static unsigned char dst[SZ], want[SZ];
    int n, dof, i;
    static const int vals[] = { 0, 1, 0x7F, 0x80, 0xFF, 0x1A5, -1 };

    for (n = 0; n <= 80; n++)
        for (dof = 0; dof < 8; dof++) {
            int v = vals[(n + dof) % 7];

            for (i = 0; i < SZ; i++)
                dst[i] = want[i] = GUARD;
            for (i = 0; i < n; i++)
                want[16 + dof + i] = (unsigned char)v;
            CHECK(lm_memset(dst + 16 + dof, v, (size_t)n) == dst + 16 + dof);
            CHECK(memcmp(dst, want, SZ) == 0);
        }
}

static void test_small(void)
{
    char a[8] = "abc", b[8] = "abd";

    CHECK(lm_memcmp(a, b, 3) < 0);
    CHECK(lm_memcmp(a, b, 2) == 0);
    CHECK(lm_memcmp(a, b, 0) == 0);
    CHECK_EQ(lm_strlen(""), 0);
    CHECK_EQ(lm_strlen("hello"), 5);
}

int main(void)
{
    test_memcpy();
    test_overlap(1);
    test_overlap(0);
    test_memset();
    test_small();
    return t_done("libc");
}
