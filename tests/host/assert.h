/* Tiny test harness: CHECK() counts and reports, the process exits non-zero if
   any check failed. No dependencies beyond the C library. */
#ifndef HOST_ASSERT_H
#define HOST_ASSERT_H

#include <stdio.h>
#include <string.h>

static int t_checks, t_fails;

#define CHECK(cond) \
    do { \
        t_checks++; \
        if (!(cond)) { \
            t_fails++; \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        } \
    } while (0)

#define CHECK_EQ(a, b) \
    do { \
        long long a_ = (long long)(a), b_ = (long long)(b); \
        t_checks++; \
        if (a_ != b_) { \
            t_fails++; \
            fprintf(stderr, "FAIL %s:%d: %s == %s (%lld vs %lld)\n", __FILE__, __LINE__, #a, #b, a_, b_); \
        } \
    } while (0)

#define CHECK_STR(a, b) \
    do { \
        const char *a_ = (a), *b_ = (b); \
        t_checks++; \
        if (strcmp(a_, b_) != 0) { \
            t_fails++; \
            fprintf(stderr, "FAIL %s:%d: %s == %s (\"%s\" vs \"%s\")\n", __FILE__, __LINE__, #a, #b, a_, b_); \
        } \
    } while (0)

static int t_done(const char *name)
{
    printf("%s: %d checks, %d failed\n", name, t_checks, t_fails);
    return t_fails ? 1 : 0;
}

#endif
