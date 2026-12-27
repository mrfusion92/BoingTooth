/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

/*
 * DMA back end of the UART (design P1-hardware.md section 11.4): one lite
 * channel per direction from the free mask, control blocks and data buffers
 * in memory the DMA engine can reach, a linear receive chain of 16 segments
 * with sentinel-filled words, and a transmit path that expands every byte to
 * the 32-bit word the BCM DMA writes into DR.
 *
 * Receive: the chain is linear, never a ring. At most HW_DMA_ARMED_MAX
 * segments are armed and the last one ends the chain; when it runs out the DMA
 * stops, the FIFO fills and RTS deasserts, and nothing is overwritten. Words
 * the DMA has not written still hold the sentinel 0xFFFFFFFF (a DR read has
 * bits 31:12 clear), so the CPU finds the end of the data without relying on
 * any DMA status register.
 *
 * Cache: Exec CachePreDMA()/CachePostDMA() (68040.library under Emu68). All
 * buffers own whole cache lines: they are 64-byte aligned and sized in multiples
 * of 64.
 */

#include <proto/exec.h>
#include <exec/memory.h>
#include <exec/execbase.h>

#include "hw_private.h"
#include "common/libc_min.h"

#ifndef DMA_ReadFromRAM
#define DMA_ReadFromRAM     (1UL << 3)
#endif

#define DMA_CB_AREA         ((HW_DMA_N_CB * 32 + 63) & ~63)
#define DMA_RING_BYTES      (HW_DMA_SEGS * HW_DMA_SEG_WORDS * 4)
#define DMA_TX_BYTES        (HW_DMA_TX_WORDS * 4)
#define DMA_LAYOUT          (DMA_CB_AREA + DMA_RING_BYTES + DMA_TX_BYTES)
#define DMA_ALLOC           (DMA_LAYOUT + HW_DMA_ALIGN)
#define DMA_WAIT_US         1000
#define DMA_NONE            0xFF
#define DMA_SEG_BYTES       (HW_DMA_SEG_WORDS * 4)
#define DMA_RING_WORDS      (HW_DMA_SEGS * HW_DMA_SEG_WORDS)

STATIC_ASSERT((HW_DMA_SEGS & (HW_DMA_SEGS - 1)) == 0, dma_segs_power_of_two);
STATIC_ASSERT(sizeof(struct HWDmaCB) == 32, dma_cb_is_32_bytes);

/* ---- Cache maintenance ----

   CachePreDMA() and CachePostDMA() are always called as a pair with the same
   range and flags, although only one of them does the work that is needed:
   mmu.library counts the transfers between the two calls and does not change
   the MMU tables while one is open. A single CachePreDMA() blocks it for ever
   (MuFastZero never returns), a single CachePostDMA() may end the transfer of
   another driver. The second call is harmless here: the buffers own whole
   cache lines, and no line is dirty after the first one. The length is set
   again because CachePreDMA() may change it. */

static void hw_dma_clean(const void *p, ULONG len)
{
    ULONG l = len;

    CachePreDMA((APTR)p, &l, DMA_ReadFromRAM);
    l = len;
    CachePostDMA((APTR)p, &l, DMA_ReadFromRAM);
}

static void hw_dma_invalidate(const void *p, ULONG len)
{
    ULONG l = len;

    CachePreDMA((APTR)p, &l, 0);
    l = len;
    CachePostDMA((APTR)p, &l, 0);
}

/* ---- Channel helpers ---- */

static BOOL hw_dma_chan_idle(UBYTE ch)
{
    return !(rd32le(HW_DMA_REG(ch, DMA_CS)) & DMA_CS_ACTIVE) && rd32le(HW_DMA_REG(ch, DMA_CONBLK_AD)) == 0;
}

/* Wait (system timer) until the bits of CS selected by mask equal want */
static BOOL hw_dma_cs_wait(UBYTE ch, ULONG mask, ULONG want, ULONG us)
{
    ULONG start = hw_time_us();

    do
    {
        if ((rd32le(HW_DMA_REG(ch, DMA_CS)) & mask) == want)
            return TRUE;
    } while ((ULONG)(hw_time_us() - start) < us);

    return (rd32le(HW_DMA_REG(ch, DMA_CS)) & mask) == want;
}

/* Stop a channel: pause, wait for the outstanding writes, reset. Registers and
   the system timer only: safe in any context. */
static void hw_dma_abort(UBYTE ch)
{
    if (ch == DMA_NONE || hw.plat.dma_cpu == 0)
        return;

    wr32le(HW_DMA_REG(ch, DMA_CS), 0);
    hw_dma_cs_wait(ch, DMA_CS_WAITING_FOR_WRITES, 0, DMA_WAIT_US);
    wr32le(HW_DMA_REG(ch, DMA_CS), DMA_CS_RESET);
    hw_dma_cs_wait(ch, DMA_CS_RESET, 0, 100);
    wr32le(HW_DMA_REG(ch, DMA_CONBLK_AD), 0);
    wr32le(HW_DMA_REG(ch, DMA_DEBUG), DMA_DEBUG_ERRORS);
}

void hw_dma_abort_all(void)
{
    hw_dma_abort(hw.dma.tx_ch);
    hw_dma_abort(hw.dma.rx_ch);
}

/* Enable the channel in the global register and reset it */
static void hw_dma_chan_claim(UBYTE ch)
{
    volatile void *en = HW_DMA_GLOBAL(DMA_ENABLE);

    Disable();
    wr32le(en, rd32le(en) | (1UL << ch));
    Enable();

    wr32le(HW_DMA_REG(ch, DMA_CS), DMA_CS_RESET);
    hw_dma_cs_wait(ch, DMA_CS_RESET, 0, 100);
    wr32le(HW_DMA_REG(ch, DMA_DEBUG), DMA_DEBUG_ERRORS);
    wr32le(HW_DMA_REG(ch, DMA_CONBLK_AD), 0);
}

/* ---- Memory the DMA engine can reach ---- */

static APTR hw_dma_try_block(APTR raw, ULONG *bus, APTR *aligned_out)
{
    ULONG a = ((ULONG)raw + (HW_DMA_ALIGN - 1)) & ~(ULONG)(HW_DMA_ALIGN - 1);
    ULONG b = hw_dt_bus_for_dma(&hw.plat, a, DMA_LAYOUT);

    if (b == 0)
        return NULL;

    *bus = b;
    *aligned_out = (APTR)a;
    return raw;
}

/* AllocMem() first; if the block is not reachable, look for a fast memory
   header whose first fit is (Forbid held, Allocate/Deallocate). mem_mh is
   set when Allocate() was used. */
static APTR hw_dma_alloc_reachable(ULONG size, ULONG *bus, APTR *aligned, APTR *mh_out)
{
    APTR raw = AllocMem(size, MEMF_PUBLIC | MEMF_FAST);
    struct MemHeader *mh;

    *mh_out = NULL;

    if (raw != NULL)
    {
        if (hw_dma_try_block(raw, bus, aligned) != NULL)
            return raw;

        FreeMem(raw, size);
    }

    Forbid();
    for (mh = (struct MemHeader *)SysBase->MemList.lh_Head; mh->mh_Node.ln_Succ != NULL;
         mh = (struct MemHeader *)mh->mh_Node.ln_Succ)
    {
        if (!(mh->mh_Attributes & MEMF_FAST))
            continue;

        raw = Allocate(mh, size);
        if (raw == NULL)
            continue;

        if (hw_dma_try_block(raw, bus, aligned) != NULL)
        {
            *mh_out = mh;
            Permit();
            return raw;
        }

        Deallocate(mh, raw, size);
    }
    Permit();

    return NULL;
}

/* ---- Setup and teardown ---- */

BOOL hw_dma_setup(void)
{
    struct HWDma *d = &hw.dma;
    ULONG bus = 0;
    APTR aligned = NULL;
    UBYTE tx = DMA_NONE, rx = DMA_NONE;
    UBYTE pass;
    LONG ch;
    UBYTE s;
    ULONG uart_dr;

    if (d->mem_raw != NULL)
        return TRUE;

    d->tx_ch = DMA_NONE;
    d->rx_ch = DMA_NONE;

    if (hw.plat.dma_cpu == 0 || hw.plat.dma_mask == 0 || hw.plat.uart_bus == 0)
    {
        HW_LOG(BTLOG_INFO, "DMA: controller or channel mask unknown");
        return FALSE;
    }

    /* Highest idle channels first, lite channels before full ones */
    for (pass = 0; pass < 2 && rx == DMA_NONE; pass++)
    {
        for (ch = DMA_CHANNEL_MAX; ch >= 0 && rx == DMA_NONE; ch--)
        {
            BOOL lite;

            if (!(hw.plat.dma_mask & (1U << ch)))
                continue;

            lite = (rd32le(HW_DMA_REG((UBYTE)ch, DMA_DEBUG)) & DMA_DEBUG_LITE) != 0;
            if (lite != (pass == 0))
                continue;

            if (!hw_dma_chan_idle((UBYTE)ch))
                continue;

            if (tx == DMA_NONE)
                tx = (UBYTE)ch;
            else
                rx = (UBYTE)ch;
        }
    }

    if (tx == DMA_NONE || rx == DMA_NONE)
    {
        HW_LOG(BTLOG_INFO, "DMA: fewer than two idle channels in mask 0x%04x", (unsigned)hw.plat.dma_mask);
        return FALSE;
    }

    d->mem_size = DMA_ALLOC;
    d->mem_raw = hw_dma_alloc_reachable(DMA_ALLOC, &bus, &aligned, &d->mem_mh);
    if (d->mem_raw == NULL)
    {
        HW_LOG(BTLOG_INFO, "DMA: no memory the DMA engine can reach");
        d->mem_size = 0;
        return FALSE;
    }

    memset(aligned, 0, DMA_LAYOUT);
    d->cb = (struct HWDmaCB *)aligned;
    d->cb_bus = bus;
    d->rx_ring = (ULONG *)((UBYTE *)aligned + DMA_CB_AREA);
    d->rx_ring_bus = bus + DMA_CB_AREA;
    d->tx_words = (ULONG *)((UBYTE *)aligned + DMA_CB_AREA + DMA_RING_BYTES);
    d->tx_words_bus = bus + DMA_CB_AREA + DMA_RING_BYTES;

    /* Control block templates (stored little endian for the engine) */
    uart_dr = hw.plat.uart_bus + UART_DR;
    for (s = 0; s < HW_DMA_SEGS; s++)
    {
        d->cb[s].ti = LE32(DMA_TI_RX);
        d->cb[s].source_ad = LE32(uart_dr);
        d->cb[s].dest_ad = LE32(d->rx_ring_bus + (ULONG)s * DMA_SEG_BYTES);
        d->cb[s].txfr_len = LE32(DMA_SEG_BYTES);
        d->cb[s].stride = 0;
        d->cb[s].nextconbk = 0;
    }

    d->cb[HW_DMA_CB_TX].ti = LE32(DMA_TI_TX);
    d->cb[HW_DMA_CB_TX].dest_ad = LE32(uart_dr);
    hw_dma_clean(d->cb, DMA_CB_AREA);

    d->tx_ch = tx;
    d->rx_ch = rx;
    hw_dma_chan_claim(tx);
    hw_dma_chan_claim(rx);

    d->q_head = 0;
    d->q_count = 0;
    d->tail = DMA_NONE;
    d->rx_cons = 0;
    d->rx_known = 0;
    d->tx_chunk = 0;
    d->rx_error = 0;
    d->tx_error = 0;

    HW_LOG(BTLOG_INFO, "DMA: TX channel %u, RX channel %u, buffers at bus 0x%08lx", (unsigned)tx, (unsigned)rx,
           (unsigned long)bus);
    return TRUE;
}

void hw_dma_teardown(void)
{
    struct HWDma *d = &hw.dma;

    hw_dma_abort_all();

    if (d->mem_raw != NULL)
    {
        if (d->mem_mh != NULL)
        {
            Forbid();
            Deallocate((struct MemHeader *)d->mem_mh, d->mem_raw, d->mem_size);
            Permit();
        }
        else
            FreeMem(d->mem_raw, d->mem_size);
    }

    d->mem_raw = NULL;
    d->mem_mh = NULL;
    d->mem_size = 0;
    d->cb = NULL;
    d->rx_ring = NULL;
    d->tx_words = NULL;
    d->tx_ch = DMA_NONE;
    d->rx_ch = DMA_NONE;
    d->q_count = 0;
    d->tail = DMA_NONE;
    d->tx_chunk = 0;
}

/* ---- Receive ---- */

/* If the channel has stopped (the chain ran out, or it ended before a later
   segment was linked to it), restart at the first armed segment the DMA has
   not touched. A stopped chain never holds a partial segment: the engine only
   stops at the end of a control block. */
static void hw_dma_rx_restart(void)
{
    struct HWDma *d = &hw.dma;
    UBYTE i;

    if (d->rx_ch == DMA_NONE || (rd32le(HW_DMA_REG(d->rx_ch, DMA_CS)) & DMA_CS_ACTIVE))
        return;

    for (i = 0; i < d->q_count; i++)
    {
        UBYTE s = d->q[(d->q_head + i) & (HW_DMA_SEGS - 1)];
        volatile ULONG *last = d->rx_ring + (ULONG)s * HW_DMA_SEG_WORDS + (HW_DMA_SEG_WORDS - 1);

        hw_dma_invalidate((const void *)last, 4);
        if (*last == UART_DR_SENTINEL)
        {
            wr32le(HW_DMA_REG(d->rx_ch, DMA_CS), DMA_CS_END | DMA_CS_INT);
            wr32le(HW_DMA_REG(d->rx_ch, DMA_CONBLK_AD), d->cb_bus + (ULONG)s * 32UL);
            wr32le(HW_DMA_REG(d->rx_ch, DMA_CS), DMA_CS_START);
            return;
        }
    }
}

/* Append segment s to the chain (it becomes the tail). Does not start the
   channel. */
static void hw_dma_seg_arm(UBYTE s)
{
    struct HWDma *d = &hw.dma;
    volatile ULONG *seg = d->rx_ring + (ULONG)s * HW_DMA_SEG_WORDS;
    UWORD i;

    for (i = 0; i < HW_DMA_SEG_WORDS; i++)
        seg[i] = UART_DR_SENTINEL;
    hw_dma_clean((const void *)seg, DMA_SEG_BYTES);

    d->cb[s].nextconbk = 0;
    hw_dma_clean(&d->cb[s], sizeof(struct HWDmaCB));

    if (d->tail != DMA_NONE)
    {
        d->cb[d->tail].nextconbk = LE32(d->cb_bus + (ULONG)s * 32UL);
        hw_dma_clean(&d->cb[d->tail], sizeof(struct HWDmaCB));
    }

    d->q[(d->q_head + d->q_count) & (HW_DMA_SEGS - 1)] = s;
    d->q_count++;
    d->tail = s;
    MMIO_BARRIER();
}

void hw_dma_rx_start(void)
{
    struct HWDma *d = &hw.dma;
    UBYTE s;

    if (d->mem_raw == NULL)
        return;

    d->rx_cons = 0;
    d->rx_known = 0;
    d->q_head = 0;
    d->q_count = 0;
    d->tail = DMA_NONE;
    d->rx_error = 0;

    for (s = 0; s < HW_DMA_ARMED_MAX; s++)
        hw_dma_seg_arm(s);

    hw_dma_rx_restart();
    HW_WR(UART_DMACR, HW_RD(UART_DMACR) | UART_DMACR_RXDMAE);
}

void hw_dma_rx_stop(void)
{
    struct HWDma *d = &hw.dma;

    if (d->rx_ch == DMA_NONE)
        return;

    HW_WR(UART_DMACR, HW_RD(UART_DMACR) & ~UART_DMACR_RXDMAE);
    hw_dma_abort(d->rx_ch);
    d->q_count = 0;
    d->rx_cons = 0;
    d->rx_known = 0;
    d->tail = DMA_NONE;
}

/* Cache rules of the receive ring (the DMA writes RAM behind the CPU's back).

   A word the DMA has written is final until the CPU re-arms its segment, so
   once a post-invalidate read has seen a word written, any later read of it is
   right, cached or not. What can be stale is a line that the CPU read (or the
   core prefetched) while the DMA was still filling it: its words after the
   write front still hold the sentinels of the arming. So d->rx_known marks
   the front: words below it of the head segment were read after an
   invalidate and found written; the words from it up are never trusted.
   Whenever the consumer needs a word at or above the front, everything from
   the line that holds the front to the end of the segment is invalidated
   again (this includes a line that was partly written when last read) and the
   front is searched anew from the first word. A request that is served
   entirely below the front (the 1 byte / header / payload reads of the H4
   layer) touches neither the caches nor any register.

   The front belongs to the head segment only: it goes back to 0 when the
   segment is given back to the chain (the CPU then rewrites the sentinels and
   cleans them, so the old lines are stale again), at start, stop and setup.
   The ring is walked in queue order, so a wrap is a new head segment with a
   front of 0. Overrun (the chain running dry) is repaired and checked at the
   end of every call that looked at the ring or recycled a segment; a call
   served from below the front changes nothing the DMA depends on. */
static BOOL hw_dma_word_written(ULONG w)
{
    return (w & ~UART_DR_ERRORS & ~UART_DR_DATA) == 0;
}

UWORD hw_dma_rx_collect(UBYTE *dst, UWORD max)
{
    struct HWDma *d = &hw.dma;
    UWORD n = 0;
    BOOL touched = d->q_count == 0;

    if (d->mem_raw == NULL || d->rx_ch == DMA_NONE)
        return 0;

    while (n < max && d->q_count != 0)
    {
        UBYTE s = d->q[d->q_head];
        UWORD pos = d->rx_cons;                 /* next word of this segment, 0 .. SEG_WORDS-1 */
        volatile ULONG *seg = d->rx_ring + (ULONG)s * HW_DMA_SEG_WORDS;
        BOOL looked = FALSE;

        if (pos >= d->rx_known)
        {
            UWORD first = (UWORD)(pos & ~15);   /* first word of the cache line (64 bytes) */
            UWORD k = pos;

            /* Whatever the DMA wrote since the last look is in RAM, not in the cache */
            hw_dma_invalidate((const void *)(seg + first), (ULONG)(HW_DMA_SEG_WORDS - first) * 4UL);
            looked = TRUE;
            touched = TRUE;

            while (k < HW_DMA_SEG_WORDS && hw_dma_word_written(LE32(seg[k])))
                k++;
            if (k == pos)
                break;                          /* sentinel: nothing new */

            d->rx_known = k;
            hw.last_rx_us = hw_time_us();       /* bytes seen arriving: the poll timer stays fast */
        }

        while (n < max && pos < d->rx_known)
        {
            ULONG w = LE32(seg[pos]);

            if (w & UART_DR_ERRORS)
            {
                if (w & UART_DR_FE)
                    hw.stats.rx_framing++;
                if (w & UART_DR_PE)
                    hw.stats.rx_parity++;
                if (w & UART_DR_OE)
                    hw.stats.rx_overrun++;
                if (w & UART_DR_BE)
                    hw.stats.rx_break++;
            }

            if (!(w & UART_DR_BE))
                dst[n++] = (UBYTE)(w & UART_DR_DATA);

            pos++;
        }

        d->rx_cons = pos;
        if (pos < HW_DMA_SEG_WORDS)
        {
            if (pos < d->rx_known || looked)
                break;                          /* the caller's buffer is full, or the data ran out */
            continue;                           /* the front was reached without a fresh look */
        }

        /* Segment consumed: give it back to the chain, which follows the
           queue order (segment 15 is the spare that keeps the chain linear) */
        d->rx_cons = 0;
        d->rx_known = 0;
        d->q_head = (UBYTE)((d->q_head + 1) & (HW_DMA_SEGS - 1));
        d->q_count--;
        hw_dma_seg_arm(s);
        touched = TRUE;
    }

    if (!touched)
        return n;

    hw_dma_rx_restart();

    if (!d->rx_error && d->rx_ch != DMA_NONE &&
        ((rd32le(HW_DMA_REG(d->rx_ch, DMA_CS)) & DMA_CS_ERROR) ||
         (rd32le(HW_DMA_REG(d->rx_ch, DMA_DEBUG)) & DMA_DEBUG_ERRORS)))
    {
        d->rx_error = 1;
        hw.stats.dma_errors++;
    }

    return n;
}

/* ---- Transmit ---- */

UWORD hw_dma_tx_sent_chars(void)
{
    struct HWDma *d = &hw.dma;
    ULONG src;

    if (d->tx_ch == DMA_NONE || d->tx_chunk == 0)
        return 0;

    src = rd32le(HW_DMA_REG(d->tx_ch, DMA_SOURCE_AD));
    if (src >= d->tx_words_bus && src < d->tx_words_bus + (ULONG)d->tx_chunk * 4UL)
        return (UWORD)((src - d->tx_words_bus) / 4UL);

    return 0;
}

/* Start the next run of the block in hw.tx (at most HW_DMA_TX_WORDS chars) */
static void hw_dma_tx_run(void)
{
    struct HWDma *d = &hw.dma;
    struct HWTxReq *t = &hw.tx;
    struct HWDmaCB *cb = &d->cb[HW_DMA_CB_TX];
    UWORD n = (UWORD)(t->len - t->off);
    UWORD i;

    if (n > HW_DMA_TX_WORDS)
        n = HW_DMA_TX_WORDS;

    for (i = 0; i < n; i++)
        d->tx_words[i] = LE32(t->buf[t->off + i]);
    hw_dma_clean(d->tx_words, (ULONG)n * 4UL);

    cb->ti = LE32(DMA_TI_TX);
    cb->source_ad = LE32(d->tx_words_bus);
    cb->dest_ad = LE32(hw.plat.uart_bus + UART_DR);
    cb->txfr_len = LE32((ULONG)n * 4UL);
    cb->stride = 0;
    cb->nextconbk = 0;
    hw_dma_clean(cb, sizeof(struct HWDmaCB));
    MMIO_BARRIER();

    d->tx_chunk = n;
    t->t_start = hw_time_us();
    t->expect_us = (ULONG)(((unsigned long long)n * 10ULL * 1000000ULL) / (hw.baud != 0 ? hw.baud : HW_BAUD_INIT)) + 50;

    wr32le(HW_DMA_REG(d->tx_ch, DMA_CS), DMA_CS_END | DMA_CS_INT);
    wr32le(HW_DMA_REG(d->tx_ch, DMA_DEBUG), DMA_DEBUG_ERRORS);
    wr32le(HW_DMA_REG(d->tx_ch, DMA_CONBLK_AD), d->cb_bus + (ULONG)HW_DMA_CB_TX * 32UL);
    wr32le(HW_DMA_REG(d->tx_ch, DMA_CS), DMA_CS_START);
}

BOOL hw_dma_tx_start(const UBYTE *buf, UWORD len)
{
    struct HWDma *d = &hw.dma;

    if (d->mem_raw == NULL || d->tx_ch == DMA_NONE)
        return FALSE;

    /* A channel left active by an abandoned block must not run on */
    if (rd32le(HW_DMA_REG(d->tx_ch, DMA_CS)) & DMA_CS_ACTIVE)
        hw_dma_abort(d->tx_ch);

    hw.tx.buf = buf;
    hw.tx.len = len;
    hw.tx.off = 0;
    d->tx_chunk = 0;
    d->tx_error = 0;

    if (len == 0)
        return TRUE;

    hw_dma_tx_run();
    return TRUE;
}

BOOL hw_dma_tx_poll(void)
{
    struct HWDma *d = &hw.dma;
    ULONG cs;

    if (d->tx_ch == DMA_NONE)
        return FALSE;

    if (hw.tx.off >= hw.tx.len && d->tx_chunk == 0)
        return TRUE;

    cs = rd32le(HW_DMA_REG(d->tx_ch, DMA_CS));

    if ((cs & DMA_CS_ERROR) || (rd32le(HW_DMA_REG(d->tx_ch, DMA_DEBUG)) & DMA_DEBUG_ERRORS))
    {
        /* Count what went out, stop the channel; the caller demotes the
           direction and sends the rest another way */
        hw.tx.off = (UWORD)(hw.tx.off + hw_dma_tx_sent_chars());
        if (hw.tx.off > hw.tx.len)
            hw.tx.off = hw.tx.len;
        hw_dma_abort(d->tx_ch);
        d->tx_chunk = 0;
        d->tx_error = 1;
        hw.stats.dma_errors++;
        return FALSE;
    }

    if (cs & DMA_CS_END)
    {
        wr32le(HW_DMA_REG(d->tx_ch, DMA_CS), DMA_CS_END | DMA_CS_INT);
        hw.tx.off = (UWORD)(hw.tx.off + d->tx_chunk);
        d->tx_chunk = 0;

        if (hw.tx.off < hw.tx.len)
        {
            hw_dma_tx_run();
            return FALSE;
        }

        return TRUE;
    }

    return FALSE;
}
