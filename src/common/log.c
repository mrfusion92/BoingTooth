/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

/*
 * Log ring buffer read by C:BoingTooth LOG (BTCMD_LOGREAD).
 *
 * Ring of records, never wrapping inside a record (a pad record fills the
 * tail). Record: UWORD len (whole record, multiple of 4), UBYTE level (0xFF
 * = pad), UBYTE module, ULONG seq, ULONG time_ms, NUL-terminated text.
 * Record numbers (seq) start at 1.
 */

#include <exec/types.h>
#include <exec/execbase.h>
#include <devices/timer.h>
#include <proto/exec.h>

#include "device/dev.h"
#include "libc_min.h"

#define LOG_PAD_LEVEL  0xFF
#define LOG_HDR        12

struct LogRec {
    UWORD len;
    UBYTE level;
    UBYTE module;
    ULONG seq;
    ULONG time_ms;
    char  text[4];
};

volatile UBYTE log_level = BTLOG_INFO;

static UBYTE  ring[BT_LOG_RING_SIZE] __attribute__((aligned(4)));
static ULONG  r_head, r_tail, r_used;
static ULONG  r_next_seq = 1;
static ULONG  r_oldest_seq = 1;
static ULONG  t_base_lo, t_base_hi, t_freq;
static BOOL   t_valid;

static const char *const mod_names[BTMOD_COUNT] = {
    "DEV", "CFG", "HW", "PORT", "STACK", "CORE", "HID", "INPUT", "PAD", "SER", "AUD"
};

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

static ULONG now_ms(void)
{
    struct EClockVal ev;
    unsigned long long ticks;
    ULONG per_ms;

    if (!TimerBase)
        return 0;
    t_freq = read_eclock(&ev);
    if (!t_valid) {
        t_base_lo = ev.ev_lo;
        t_base_hi = ev.ev_hi;
        t_valid = TRUE;
    }
    ticks = (((unsigned long long)ev.ev_hi << 32) | ev.ev_lo) -
            (((unsigned long long)t_base_hi << 32) | t_base_lo);
    per_ms = t_freq / 1000;
    if (per_ms == 0)
        return 0;
    return (ULONG)(ticks / per_ms);
}

void log_init(void)
{
    Forbid();
    r_head = r_tail = r_used = 0;
    r_next_seq = 1;
    r_oldest_seq = 1;
    log_level = BTLOG_INFO;
    t_valid = FALSE;
    Permit();
    (void)now_ms();
}

void log_set_level(UBYTE level)
{
    log_level = level > BTLOG_DEBUG ? BTLOG_DEBUG : level;
}

UBYTE log_get_level(void)
{
    return log_level;
}

static void drop_oldest(void)
{
    struct LogRec *r = (struct LogRec *)&ring[r_tail];

    r_tail = (r_tail + r->len) % BT_LOG_RING_SIZE;
    r_used -= r->len;
    if (r->level != LOG_PAD_LEVEL)
        r_oldest_seq++;
    if (r_used == 0)
        r_head = r_tail = 0;
}

static void append(UBYTE level, UBYTE module, ULONG time_ms, const char *text, ULONG tlen)
{
    ULONG rec = (LOG_HDR + tlen + 1 + 3) & ~3UL;
    ULONG need, pad;
    struct LogRec *r;

    Forbid();
    for (;;) {
        ULONG tailroom = BT_LOG_RING_SIZE - r_head;

        if (tailroom >= rec) {
            pad = 0;
            need = rec;
        } else {
            pad = tailroom;
            need = tailroom + rec;
        }
        if (BT_LOG_RING_SIZE - r_used >= need)
            break;
        drop_oldest();
    }
    if (pad) {
        r = (struct LogRec *)&ring[r_head];
        r->len = (UWORD)pad;
        r->level = LOG_PAD_LEVEL;
        r->module = 0;
        r_head = 0;
        r_used += pad;
    }
    r = (struct LogRec *)&ring[r_head];
    r->len = (UWORD)rec;
    r->level = level;
    r->module = module;
    r->seq = r_next_seq++;
    r->time_ms = time_ms;
    memcpy(r->text, text, tlen);
    r->text[tlen] = 0;
    r_head = (r_head + rec) % BT_LOG_RING_SIZE;
    r_used += rec;
    Permit();
}

void log_vwrite(UBYTE level, UBYTE module, const char *fmt, va_list ap)
{
    char line[BT_LOG_LINE_MAX];
    int n = vsnprintf(line, sizeof(line), fmt, ap);
    ULONG len;

    if (n < 0)
        return;
    len = (ULONG)n < sizeof(line) ? (ULONG)n : sizeof(line) - 1;
    while (len && (line[len - 1] == '\n' || line[len - 1] == '\r'))
        len--;
    line[len] = 0;
    append(level, module < BTMOD_COUNT ? module : BTMOD_DEV, now_ms(), line, len);
}

void log_write(UBYTE level, UBYTE module, const char *fmt, ...)
{
    va_list ap;

    va_start(ap, fmt);
    log_vwrite(level, module, fmt, ap);
    va_end(ap);
}

/* Copies the record with number 'seq' or, if it is gone, the oldest one. */
static BOOL fetch(ULONG seq, struct LogRec *out, char *text, ULONG tsize,
                  ULONG *found_seq, ULONG *next_seq_out)
{
    BOOL ok = FALSE;

    Forbid();
    *next_seq_out = r_next_seq;
    if (seq < r_oldest_seq)
        seq = r_oldest_seq;
    if (seq < r_next_seq) {
        ULONG off = r_tail, left = r_used;

        while (left) {
            struct LogRec *r = (struct LogRec *)&ring[off];

            if (r->level != LOG_PAD_LEVEL && r->seq == seq) {
                ULONG tl = r->len - LOG_HDR;

                if (tl >= tsize)
                    tl = tsize - 1;
                out->level = r->level;
                out->module = r->module;
                out->seq = r->seq;
                out->time_ms = r->time_ms;
                memcpy(text, r->text, tl);
                text[tl] = 0;
                *found_seq = seq;
                ok = TRUE;
                break;
            }
            off = (off + r->len) % BT_LOG_RING_SIZE;
            left -= r->len;
        }
    }
    Permit();
    return ok;
}

ULONG log_read_text(ULONG from, char *buf, ULONG len, ULONG *next, ULONG *lost)
{
    ULONG seq = from, written = 0, nl = 0, newest;
    char text[BT_LOG_LINE_MAX + 4];
    char line[BT_LOG_LINE_MAX + 40];

    Forbid();
    if (from != 0 && from < r_oldest_seq)
        nl = r_oldest_seq - from;
    if (from == 0 || from < r_oldest_seq)
        seq = r_oldest_seq;
    newest = r_next_seq;
    Permit();
    if (seq > newest)
        seq = newest;

    for (;;) {
        struct LogRec rec;
        ULONG found, cur_next, ll;
        static const char letters[4] = { 'E', 'W', 'I', 'D' };

        if (!fetch(seq, &rec, text, sizeof(text), &found, &cur_next))
            break;
        if (found > seq)
            nl += found - seq;
        ll = (ULONG)snprintf(line, sizeof(line), "%6lu.%03lu %c %-5s %s\n",
                             (unsigned long)(rec.time_ms / 1000),
                             (unsigned long)(rec.time_ms % 1000),
                             letters[rec.level & 3],
                             mod_names[rec.module < BTMOD_COUNT ? rec.module : 0],
                             text);
        if (written + ll > len)
            break;
        memcpy(buf + written, line, ll);
        written += ll;
        seq = found + 1;
    }
    *next = seq;
    *lost = nl;
    return written;
}

void log_assert_fail(const char *file, int line)
{
    const char *base = strrchr(file, '/');

    if (!base)
        base = strrchr(file, ':');
    base = base ? base + 1 : file;
    if (DevBase && DevBase->db_Task &&
        FindTask(NULL) == (struct Task *)DevBase->db_Task)
        dev_post_error(BTMOD_STACK, BTERR_INTERNAL, "assert %s:%d", base, line);
    else
        BT_LOG(BTLOG_ERROR, BTMOD_STACK, "assert %s:%d", base, line);
}

void log_hexdump(UBYTE level, UBYTE module, const void *p, ULONG n)
{
    const UBYTE *b = p;
    ULONG off;

    if (level > log_level)
        return;
    for (off = 0; off < n; off += 16) {
        char hex[16 * 3 + 1];
        ULONG i, m = n - off < 16 ? n - off : 16;

        for (i = 0; i < m; i++)
            snprintf(hex + i * 3, 4, "%02x ", b[off + i]);
        hex[m * 3] = 0;
        log_write(level, module, "%04lx: %s", (unsigned long)off, hex);
    }
}
