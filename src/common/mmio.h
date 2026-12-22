/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef BT_MMIO_H
#define BT_MMIO_H

#include <exec/types.h>

#include "compiler.h"

/*
 * Access to Raspberry Pi registers and DMA control blocks from big-endian
 * 68k code. The Pi side is little endian; every multi-byte access swaps.
 * Emu68 maps the peripherals as device memory (P1 section 1.2, E1): poll
 * status bits and do not rely on the order of writes to different blocks.
 * The 68040 'nop' is a serialising point that Emu68 turns into a bus
 * synchronisation; MMIO_BARRIER() / mmio_barrier() is that point.
 */

#define MMIO_BARRIER()      __asm__ volatile ("nop" ::: "memory")

/* Byte swap for words kept in RAM that the Pi side reads (DMA control blocks) */
#define LE32(x)             ((ULONG)__builtin_bswap32((ULONG)(x)))
#define LE16(x)             ((UWORD)__builtin_bswap16((UWORD)(x)))

static inline void mmio_barrier(void)
{
    MMIO_BARRIER();
}

static inline ULONG rd32le(volatile const void *a)
{
    ULONG v;
    MMIO_BARRIER();
    v = *(volatile const ULONG *)a;
    return LE32(v);
}

static inline void wr32le(volatile void *a, ULONG v)
{
    *(volatile ULONG *)a = LE32(v);
    MMIO_BARRIER();
}

static inline UWORD rd16le(volatile const void *a)
{
    UWORD v;
    MMIO_BARRIER();
    v = *(volatile const UWORD *)a;
    return LE16(v);
}

static inline void wr16le(volatile void *a, UWORD v)
{
    *(volatile UWORD *)a = LE16(v);
    MMIO_BARRIER();
}

static inline UBYTE rd8(volatile const void *a)
{
    UBYTE v;
    MMIO_BARRIER();
    v = *(volatile const UBYTE *)a;
    return v;
}

static inline void wr8(volatile void *a, UBYTE v)
{
    *(volatile UBYTE *)a = v;
    MMIO_BARRIER();
}

/* Read-modify-write helpers (not atomic) */
static inline void mmio_set32le(volatile void *a, ULONG bits)
{
    wr32le(a, rd32le(a) | bits);
}

static inline void mmio_clr32le(volatile void *a, ULONG bits)
{
    wr32le(a, rd32le(a) & ~bits);
}

static inline void mmio_mask32le(volatile void *a, ULONG mask, ULONG val)
{
    wr32le(a, (rd32le(a) & ~mask) | (val & mask));
}

#endif /* BT_MMIO_H */
