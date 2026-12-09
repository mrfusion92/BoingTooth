/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef BT_LOG_H
#define BT_LOG_H

#include <exec/types.h>
#include <stdarg.h>
#include <devices/boingtooth.h>

/*
 * Logging into a ring buffer that C:BoingTooth LOG reads (BTCMD_LOGREAD).
 *
 *   BT_LOG(BTLOG_INFO, BTMOD_CORE, "link %04x up", handle);
 *
 * Levels are BTLOG_ERROR .. BTLOG_DEBUG, modules are the numeric BTMOD_*
 * values of the public header. BTstack's own log_* output reaches
 * log_vwrite() with BTMOD_STACK. Task context only: never call from an
 * interrupt or from code that runs under Forbid()/Disable().
 */

extern volatile LONG  log_level;                 /* current BTLOG_* */

#define BT_LOG(level, module, ...) \
    do { \
        if ((level) <= log_level) \
            log_write((level), (module), __VA_ARGS__); \
    } while (0)

/* Ring empty, log_level = BTLOG_INFO. Called by the device's Init. */
void  log_init(void);

/* Clamped to BTLOG_DEBUG. */
void  log_set_level(UBYTE level);
UBYTE log_get_level(void);

void  log_write(UBYTE level, UBYTE module, const char *fmt, ...)
          __attribute__((format(printf, 3, 4)));

/* Formats with vsnprintf (C99 conversions, so BTstack's format strings work)
   into a BT_LOG_LINE_MAX buffer, stamps the time in ms since log_init() and
   appends a record; when the ring is full the oldest records are dropped. */
void  log_vwrite(UBYTE level, UBYTE module, const char *fmt, va_list ap);

/* Copies whole records starting at record number 'from' (0, or older than the
   oldest kept, means the oldest) as text lines
   "%6lu.%03lu E CORE  message\n" (time s.ms, level letter E W I D, module
   name padded to 5). Stops at the first record that does not fit. *next is
   the record number to ask for next, *lost the number of records skipped
   before 'from'. Returns the bytes written. */
ULONG log_read_text(ULONG from, char *buf, ULONG len, ULONG *next, ULONG *lost);

/* BTstack's btstack_assert() hook: logs "assert file:line" with BTMOD_STACK at
   BTLOG_ERROR and, on the BT task, posts a BTEV_ERROR. Execution continues. */
void  log_assert_fail(const char *file, int line);

/* 16 bytes per line, for diagnostics at BTLOG_DEBUG. */
void  log_hexdump(UBYTE level, UBYTE module, const void *p, ULONG n);

#endif /* BT_LOG_H */
