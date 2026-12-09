/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

/*
 * Byte ring buffer shared by boingtooth.device (receive ring of a channel) and
 * btserial.device (receive ring of a unit). Exec memory only; each binary
 * defines SysBase. Not thread-safe: callers serialise.
 */

#include <exec/types.h>
#include <exec/memory.h>
#include <proto/exec.h>
#include <string.h>

#include "ser_ring.h"

BOOL ser_ring_alloc(struct SerRing *r, ULONG size)
{
    UBYTE *buf;

    r->buf = NULL;
    r->size = 0;
    r->head = r->tail = r->count = 0;

    if (size == 0)
        return FALSE;

    buf = AllocMem(size, MEMF_PUBLIC);
    if (buf == NULL)
        return FALSE;

    r->buf = buf;
    r->size = size;
    return TRUE;
}

void ser_ring_free(struct SerRing *r)
{
    if (r->buf != NULL)
        FreeMem(r->buf, r->size);

    r->buf = NULL;
    r->size = 0;
    r->head = r->tail = r->count = 0;
}

BOOL ser_ring_resize(struct SerRing *r, ULONG size)
{
    UBYTE *buf;

    if (size == 0 || size < r->count)
        return FALSE;
    if (size == r->size)
        return TRUE;

    buf = AllocMem(size, MEMF_PUBLIC);
    if (buf == NULL)
        return FALSE;

    if (r->count != 0) {
        ULONG first = r->size - r->tail;

        if (first > r->count)
            first = r->count;
        memcpy(buf, r->buf + r->tail, first);
        if (first < r->count)
            memcpy(buf + first, r->buf, r->count - first);
    }

    if (r->buf != NULL)
        FreeMem(r->buf, r->size);

    r->buf = buf;
    r->size = size;
    r->tail = 0;
    r->head = (r->count == size) ? 0 : r->count;
    return TRUE;
}

void ser_ring_clear(struct SerRing *r)
{
    r->head = r->tail = r->count = 0;
}

ULONG ser_ring_put(struct SerRing *r, const UBYTE *src, ULONG len)
{
    ULONG room = r->size - r->count;
    ULONG first;

    if (len > room)
        len = room;
    if (len == 0)
        return 0;

    first = r->size - r->head;
    if (first > len)
        first = len;

    memcpy(r->buf + r->head, src, first);
    if (first < len)
        memcpy(r->buf, src + first, len - first);

    r->head += len;
    if (r->head >= r->size)
        r->head -= r->size;
    r->count += len;
    return len;
}

ULONG ser_ring_get(struct SerRing *r, UBYTE *dst, ULONG len)
{
    ULONG first;

    if (len > r->count)
        len = r->count;
    if (len == 0)
        return 0;

    first = r->size - r->tail;
    if (first > len)
        first = len;

    memcpy(dst, r->buf + r->tail, first);
    if (first < len)
        memcpy(dst + first, r->buf, len - first);

    r->tail += len;
    if (r->tail >= r->size)
        r->tail -= r->size;
    r->count -= len;
    return len;
}

ULONG ser_ring_contig(const struct SerRing *r, UBYTE **p)
{
    ULONG run;

    *p = r->buf + r->tail;
    if (r->count == 0)
        return 0;

    run = r->size - r->tail;
    return (run < r->count) ? run : r->count;
}

void ser_ring_skip(struct SerRing *r, ULONG len)
{
    if (len > r->count)
        len = r->count;

    r->tail += len;
    if (r->tail >= r->size)
        r->tail -= r->size;
    r->count -= len;
}
