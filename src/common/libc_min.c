/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

/*
 * The C library subset BTstack and BoingTooth use. See libc_min.h for the
 * guaranteed set. Built with -fno-builtin so that the compiler never turns
 * the loops below into calls to themselves.
 */

#pragma GCC optimize ("no-tree-loop-distribute-patterns")

#include <exec/types.h>
#include <exec/memory.h>
#include <proto/exec.h>

#include "libc_min.h"

#undef putchar
#undef puts
#undef printf
#undef memcpy
#undef memset
#undef strlen

extern struct ExecBase *SysBase;

/* ---- memory ------------------------------------------------------------ */

/*
 * The target is a 68040 (Emu68): a long access to normal RAM may be unaligned, so
 * only the destination is aligned and the source is read as unaligned longs.
 * A forward copy with dst < src stays correct for any overlap: each step reads
 * its long before writing, and the write ends below the end of the read.
 * Short copies skip the alignment prologue.
 */
void *memcpy(void *dst, const void *src, size_t n)
{
    unsigned char *d = dst;
    const unsigned char *s = src;

    if (n >= 8) {
        unsigned long *dl;
        const unsigned long *sl;

        while ((unsigned long)d & 3) {
            *d++ = *s++;
            n--;
        }
        dl = (unsigned long *)d;
        sl = (const unsigned long *)s;
        while (n >= 4) {
            *dl++ = *sl++;
            n -= 4;
        }
        d = (unsigned char *)dl;
        s = (const unsigned char *)sl;
    }
    while (n--)
        *d++ = *s++;
    return dst;
}

/* Backward copy (dst > src, overlapping): the same long steps, from the top. */
void *memmove(void *dst, const void *src, size_t n)
{
    unsigned char *d = dst;
    const unsigned char *s = src;

    if (d <= s || d >= s + n)
        return memcpy(dst, src, n);
    d += n;
    s += n;
    if (n >= 8) {
        unsigned long *dl;
        const unsigned long *sl;

        while ((unsigned long)d & 3) {
            *--d = *--s;
            n--;
        }
        dl = (unsigned long *)d;
        sl = (const unsigned long *)s;
        while (n >= 4) {
            *--dl = *--sl;
            n -= 4;
        }
        d = (unsigned char *)dl;
        s = (const unsigned char *)sl;
    }
    while (n--)
        *--d = *--s;
    return dst;
}

void *memset(void *dst, int c, size_t n)
{
    unsigned char *d = dst;
    unsigned char b = (unsigned char)c;

    while (n && ((unsigned long)d & 3)) {
        *d++ = b;
        n--;
    }
    if (n >= 4) {
        unsigned long w = b;
        unsigned long *dl;

        w |= w << 8;
        w |= w << 16;
        dl = (unsigned long *)d;
        while (n >= 4) {
            *dl++ = w;
            n -= 4;
        }
        d = (unsigned char *)dl;
    }
    while (n--)
        *d++ = b;
    return dst;
}

int memcmp(const void *a, const void *b, size_t n)
{
    const unsigned char *p = a, *q = b;

    while (n--) {
        if (*p != *q)
            return (int)*p - (int)*q;
        p++;
        q++;
    }
    return 0;
}

void *memchr(const void *s, int c, size_t n)
{
    const unsigned char *p = s;

    while (n--) {
        if (*p == (unsigned char)c)
            return (void *)p;
        p++;
    }
    return NULL;
}

/* ---- strings ----------------------------------------------------------- */

size_t strlen(const char *s)
{
    const char *p = s;

    while (*p)
        p++;
    return (size_t)(p - s);
}

size_t strnlen(const char *s, size_t max)
{
    size_t n = 0;

    while (n < max && s[n])
        n++;
    return n;
}

int strcmp(const char *a, const char *b)
{
    while (*a && *a == *b) {
        a++;
        b++;
    }
    return (int)(unsigned char)*a - (int)(unsigned char)*b;
}

int strncmp(const char *a, const char *b, size_t n)
{
    while (n && *a && *a == *b) {
        a++;
        b++;
        n--;
    }
    if (!n)
        return 0;
    return (int)(unsigned char)*a - (int)(unsigned char)*b;
}

char *strcpy(char *d, const char *s)
{
    char *r = d;

    while ((*d++ = *s++) != 0)
        ;
    return r;
}

char *strncpy(char *d, const char *s, size_t n)
{
    char *r = d;

    while (n && *s) {
        *d++ = *s++;
        n--;
    }
    while (n--)
        *d++ = 0;
    return r;
}

char *strchr(const char *s, int c)
{
    for (;; s++) {
        if (*s == (char)c)
            return (char *)s;
        if (!*s)
            return NULL;
    }
}

char *strrchr(const char *s, int c)
{
    const char *last = NULL;

    for (;; s++) {
        if (*s == (char)c)
            last = s;
        if (!*s)
            return (char *)last;
    }
}

char *strcat(char *d, const char *s)
{
    strcpy(d + strlen(d), s);
    return d;
}

int abs(int v)
{
    return v < 0 ? -v : v;
}

long labs(long v)
{
    return v < 0 ? -v : v;
}

/* ---- formatted output --------------------------------------------------- */

struct fmt_out {
    char   *buf;
    size_t  size;
    size_t  pos;        /* characters produced, also beyond size */
};

static void out_ch(struct fmt_out *o, char c)
{
    if (o->size && o->pos < o->size - 1)
        o->buf[o->pos] = c;
    o->pos++;
}

static void out_rep(struct fmt_out *o, char c, long n)
{
    while (n-- > 0)
        out_ch(o, c);
}

static void out_mem(struct fmt_out *o, const char *s, size_t n)
{
    while (n--)
        out_ch(o, *s++);
}

#define F_LEFT   0x01
#define F_ZERO   0x02
#define F_PLUS   0x04
#define F_SPACE  0x08
#define F_ALT    0x10

static void out_number(struct fmt_out *o, unsigned long long v, int neg,
                       unsigned base, int upper, unsigned flags,
                       long width, long prec, int is_signed, int is_ptr)
{
    char tmp[24];
    int n = 0;
    char sign = 0;
    const char *prefix = "";
    long plen = 0, zeros, total;
    const char *digits = upper ? "0123456789ABCDEF" : "0123456789abcdef";

    if (is_signed) {
        if (neg)
            sign = '-';
        else if (flags & F_PLUS)
            sign = '+';
        else if (flags & F_SPACE)
            sign = ' ';
    }

    if (v == 0 && prec == 0) {
        n = 0;
    } else if ((v >> 32) == 0) {
        unsigned long u = (unsigned long)v;
        do {
            tmp[n++] = digits[u % base];
            u /= base;
        } while (u);
    } else {
        do {
            tmp[n++] = digits[(unsigned)(v % base)];
            v /= base;
        } while (v);
    }

    if (is_ptr || ((flags & F_ALT) && base == 16 && v != 0))
        prefix = upper ? "0X" : "0x";
    if (prefix[0])
        plen = 2;
    if (!is_ptr && (flags & F_ALT) && base == 8 && (n == 0 || tmp[n - 1] != '0'))
        tmp[n++] = '0';

    zeros = prec > n ? prec - n : 0;
    total = n + zeros + plen + (sign ? 1 : 0);
    if ((flags & F_ZERO) && !(flags & F_LEFT) && prec < 0 && width > total)
        zeros += width - total, total = width;

    if (!(flags & F_LEFT))
        out_rep(o, ' ', width - total);
    if (sign)
        out_ch(o, sign);
    if (plen)
        out_mem(o, prefix, 2);
    out_rep(o, '0', zeros);
    while (n--)
        out_ch(o, tmp[n]);
    if (flags & F_LEFT)
        out_rep(o, ' ', width - total);
}

int vsnprintf(char *buf, size_t size, const char *fmt, va_list ap)
{
    struct fmt_out o;

    o.buf = buf;
    o.size = size;
    o.pos = 0;

    for (; *fmt; fmt++) {
        unsigned flags = 0;
        long width = 0, prec = -1;
        int lmod = 0;           /* -2 hh, -1 h, 0 int, 1 l, 2 ll/j, 3 z/t(=l) */
        char c;

        if (*fmt != '%') {
            out_ch(&o, *fmt);
            continue;
        }
        fmt++;
        for (;; fmt++) {
            if (*fmt == '-') flags |= F_LEFT;
            else if (*fmt == '0') flags |= F_ZERO;
            else if (*fmt == '+') flags |= F_PLUS;
            else if (*fmt == ' ') flags |= F_SPACE;
            else if (*fmt == '#') flags |= F_ALT;
            else break;
        }
        if (*fmt == '*') {
            width = va_arg(ap, int);
            if (width < 0) {
                flags |= F_LEFT;
                width = -width;
            }
            fmt++;
        } else {
            while (*fmt >= '0' && *fmt <= '9')
                width = width * 10 + (*fmt++ - '0');
        }
        if (*fmt == '.') {
            fmt++;
            prec = 0;
            if (*fmt == '*') {
                prec = va_arg(ap, int);
                fmt++;
            } else {
                while (*fmt >= '0' && *fmt <= '9')
                    prec = prec * 10 + (*fmt++ - '0');
            }
        }
        for (;; fmt++) {
            if (*fmt == 'h') lmod = lmod == -1 ? -2 : -1;
            else if (*fmt == 'l') lmod = lmod == 1 ? 2 : 1;
            else if (*fmt == 'j') lmod = 2;
            else if (*fmt == 'z' || *fmt == 't') lmod = 3;
            else if (*fmt == 'L' || *fmt == 'q') lmod = 2;
            else break;
        }
        c = *fmt;
        if (!c)
            break;

        switch (c) {
        case 'd':
        case 'i': {
            long long sv;
            unsigned long long uv;
            int neg;

            if (lmod == 2)
                sv = va_arg(ap, long long);
            else if (lmod >= 1)
                sv = va_arg(ap, long);
            else
                sv = va_arg(ap, int);
            if (lmod == -2) sv = (signed char)sv;
            else if (lmod == -1) sv = (short)sv;
            neg = sv < 0;
            uv = neg ? (unsigned long long)(-sv) : (unsigned long long)sv;
            out_number(&o, uv, neg, 10, 0, flags, width, prec, 1, 0);
            break;
        }
        case 'u':
        case 'x':
        case 'X':
        case 'o': {
            unsigned long long uv;
            unsigned base = c == 'u' ? 10 : (c == 'o' ? 8 : 16);

            if (lmod == 2)
                uv = va_arg(ap, unsigned long long);
            else if (lmod >= 1)
                uv = va_arg(ap, unsigned long);
            else
                uv = va_arg(ap, unsigned int);
            if (lmod == -2) uv = (unsigned char)uv;
            else if (lmod == -1) uv = (unsigned short)uv;
            out_number(&o, uv, 0, base, c == 'X', flags, width, prec, 0, 0);
            break;
        }
        case 'p': {
            unsigned long pv = (unsigned long)va_arg(ap, void *);
            out_number(&o, pv, 0, 16, 0, flags, width, -1, 0, 1);
            break;
        }
        case 'c':
            if (!(flags & F_LEFT))
                out_rep(&o, ' ', width - 1);
            out_ch(&o, (char)va_arg(ap, int));
            if (flags & F_LEFT)
                out_rep(&o, ' ', width - 1);
            break;
        case 's': {
            const char *s = va_arg(ap, const char *);
            size_t n;

            if (!s)
                s = "(null)";
            n = prec >= 0 ? strnlen(s, (size_t)prec) : strlen(s);
            if (!(flags & F_LEFT))
                out_rep(&o, ' ', width - (long)n);
            out_mem(&o, s, n);
            if (flags & F_LEFT)
                out_rep(&o, ' ', width - (long)n);
            break;
        }
        case '%':
            out_ch(&o, '%');
            break;
        default:
            out_ch(&o, '%');
            out_ch(&o, c);
            break;
        }
    }

    if (size)
        buf[o.pos < size ? o.pos : size - 1] = 0;
    return (int)o.pos;
}

int snprintf(char *buf, size_t size, const char *fmt, ...)
{
    va_list ap;
    int r;

    va_start(ap, fmt);
    r = vsnprintf(buf, size, fmt, ap);
    va_end(ap);
    return r;
}

int vsprintf(char *buf, const char *fmt, va_list ap)
{
    return vsnprintf(buf, (size_t)0x7FFFFFFFUL, fmt, ap);
}

int sprintf(char *buf, const char *fmt, ...)
{
    va_list ap;
    int r;

    va_start(ap, fmt);
    r = vsnprintf(buf, (size_t)0x7FFFFFFFUL, fmt, ap);
    va_end(ap);
    return r;
}

/* ---- diagnostic output -------------------------------------------------- */

int vprintf(const char *fmt, va_list ap)
{
    char buf[256];
    int n = vsnprintf(buf, sizeof(buf), fmt, ap);

    if (libc_print_hook)
        libc_print_hook(buf, (size_t)(n < (int)sizeof(buf) ? n : (int)sizeof(buf) - 1));
    return n;
}

int printf(const char *fmt, ...)
{
    va_list ap;
    int r;

    va_start(ap, fmt);
    r = vprintf(fmt, ap);
    va_end(ap);
    return r;
}

int puts(const char *s)
{
    if (libc_print_hook) {
        libc_print_hook(s, strlen(s));
        libc_print_hook("\n", 1);
    }
    return 1;
}

int putchar(int c)
{
    char ch = (char)c;

    if (libc_print_hook)
        libc_print_hook(&ch, 1);
    return (unsigned char)ch;
}

/* ---- allocator ---------------------------------------------------------- */

#define ALLOC_HDR 8

void *malloc(size_t n)
{
    ULONG *p;

    if (n == 0 || n > 0x7FFFFFF0UL)
        return NULL;
    p = AllocVec((ULONG)n + ALLOC_HDR, MEMF_ANY | MEMF_CLEAR);
    if (!p)
        return NULL;
    p[0] = (ULONG)n;
    return (char *)p + ALLOC_HDR;
}

void *calloc(size_t count, size_t size)
{
    unsigned long long total = (unsigned long long)count * size;

    if (total > 0x7FFFFFF0ULL)
        return NULL;
    return malloc((size_t)total);
}

void free(void *ptr)
{
    if (ptr)
        FreeVec((char *)ptr - ALLOC_HDR);
}

void *realloc(void *ptr, size_t n)
{
    void *np;
    ULONG old;

    if (!ptr)
        return malloc(n);
    if (n == 0) {
        free(ptr);
        return NULL;
    }
    old = ((ULONG *)((char *)ptr - ALLOC_HDR))[0];
    if (n <= old)
        return ptr;
    np = malloc(n);
    if (!np)
        return NULL;
    memcpy(np, ptr, old);
    free(ptr);
    return np;
}
