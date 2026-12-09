/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef BT_SER_RING_H
#define BT_SER_RING_H

#include <exec/types.h>

/*
 * Byte ring buffer shared by boingtooth.device (receive ring of a channel) and
 * btserial.device (receive ring of a unit). No BTstack, no device code; it
 * uses Exec AllocMem/FreeMem only (through SysBase, which each binary
 * defines). Not thread-safe: callers serialise (BT task; btserial unit lock).
 */

struct SerRing {
    UBYTE *buf;
    ULONG  size;   /* bytes allocated (0 = no buffer) */
    ULONG  head;   /* next write position */
    ULONG  tail;   /* next read position */
    ULONG  count;  /* bytes stored */
};

BOOL  ser_ring_alloc(struct SerRing *r, ULONG size);     /* AllocMem MEMF_PUBLIC; FALSE: nothing allocated */
void  ser_ring_free(struct SerRing *r);                  /* frees the memory, size = 0 */
BOOL  ser_ring_resize(struct SerRing *r, ULONG size);    /* keeps data; FALSE: unchanged (also if size < count) */
void  ser_ring_clear(struct SerRing *r);                 /* drops the data, keeps the memory */
ULONG ser_ring_put(struct SerRing *r, const UBYTE *src, ULONG len);  /* returns bytes stored */
ULONG ser_ring_get(struct SerRing *r, UBYTE *dst, ULONG len);        /* returns bytes taken */
ULONG ser_ring_contig(const struct SerRing *r, UBYTE **p);           /* readable run at tail; *p = its start */
void  ser_ring_skip(struct SerRing *r, ULONG len);                   /* drops len bytes (<= count) */

#define ser_ring_count(r)      ((r)->count)
#define ser_ring_free_space(r) ((r)->size - (r)->count)

#endif /* BT_SER_RING_H */
