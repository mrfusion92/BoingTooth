/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

/*
 * btserial.device: serial.device semantics. Requests, the receive ring, flow
 * control, breaks, parameters and status. The functions named ser_io_* run in
 * the unit process, except ser_io_try_read() and ser_io_status() (caller
 * context, under the unit lock). Everything takes SerUnit.lock itself, which
 * is a nesting semaphore.
 */

#include <exec/types.h>
#include <proto/exec.h>
#include <string.h>

#include "btserial.h"

#ifndef IOSERF_ABORT
#define IOSERF_ABORT        (1 << 5)
#endif

#define NODE(io)        (&(io)->IOSer.io_Message.mn_Node)
#define MLIST_EMPTY(l)  ((l)->mlh_TailPred == (struct MinNode *)(l))
#define MLIST_FIRST(l)  (MLIST_EMPTY(l) ? NULL : (struct IOExtSer *)(l)->mlh_Head)
#define MNEXT(io)       ((io)->IOSer.io_Message.mn_Node.ln_Succ->ln_Succ == NULL ? NULL : \
                         (struct IOExtSer *)(io)->IOSer.io_Message.mn_Node.ln_Succ)

static const ULONG ser_baud_codes[SER_RPN_BAUD_CODES] = {
    2400, 4800, 7200, 9600, 19200, 38400, 57600, 115200, 230400
};

/* ---- small helpers ---------------------------------------------------------- */

static void ser_done(struct IOExtSer *io, LONG err)
{
    io->IOSer.io_Error = (BYTE)err;
    io->IOSer.io_Flags &= (UBYTE)~IOSERF_ABORT;
    ReplyMsg(&io->IOSer.io_Message);
}

static BOOL ser_is_break(const struct IOExtSer *io)
{
    return io->IOSer.io_Command == SDCMD_BREAK;
}

static BOOL ser_tx_busy_any(const struct SerUnit *u)
{
    int i;

    for (i = 0; i < SER_TX_INFLIGHT; i++) {
        if (u->tx_busy[i])
            return TRUE;
    }
    return FALSE;
}

static BOOL ser_tx_outstanding(const struct SerUnit *u, const struct IOExtSer *io)
{
    int i;

    for (i = 0; i < SER_TX_INFLIGHT; i++) {
        if (u->tx_busy[i] && u->tx_owner[i] == io)
            return TRUE;
    }
    return FALSE;
}

static void ser_build_bitmap(struct SerUnit *u)
{
    UBYTE chars[8];
    int i;

    for (i = 0; i < 4; i++) {
        chars[i] = (UBYTE)(u->termarray.TermArray0 >> (24 - 8 * i));
        chars[4 + i] = (UBYTE)(u->termarray.TermArray1 >> (24 - 8 * i));
    }
    memset(u->term_bitmap, 0, sizeof(u->term_bitmap));
    for (i = 0; i < 8; i++)
        u->term_bitmap[chars[i] >> 3] |= (UBYTE)(1 << (chars[i] & 7));
}

static UBYTE ser_baud_to_code(const struct SerUnit *u, ULONG baud)
{
    int i;

    for (i = 0; i < SER_RPN_BAUD_CODES; i++) {
        if (ser_baud_codes[i] == baud)
            return (UBYTE)i;
    }
    return u->last_baud_code;
}

void ser_unit_set_defaults(struct SerUnit *u)
{
    u->ctlchar = SER_DEFAULT_CTLCHAR;
    u->rbuflen = (u->conf.rxbuf != 0) ? u->conf.rxbuf : SER_RBUF_DEFAULT;
    u->extflags = 0;
    u->baud = SER_DEFAULT_BAUD;
    u->brktime = SER_DEFAULT_BRKTIME;
    u->termarray.TermArray0 = 0x1c1c1c1cUL;
    u->termarray.TermArray1 = 0x1c1c1c1cUL;
    u->readlen = SER_DEFAULT_READLEN;
    u->writelen = SER_DEFAULT_WRITELEN;
    u->stopbits = SER_DEFAULT_STOPBITS;
    u->serflags = (UBYTE)(u->sevenwire ? SERF_7WIRE : 0);
    u->last_baud_code = BTRFC_BAUD_9600;
    ser_build_bitmap(u);
}

/* ---- completion of the active write ---------------------------------------- */

static void ser_tx_check_complete(struct SerUnit *u, struct IOExtSer *io)
{
    if (io != u->tx_active || ser_tx_outstanding(u, io))
        return;
    if (io->IOSer.io_Error == 0 && u->tx_off < io->IOSer.io_Length)
        return;                             /* more chunks to send */

    Remove(NODE(io));
    u->tx_active = NULL;
    u->tx_off = 0;
    ser_done(io, io->IOSer.io_Error);
}

void ser_io_tx_done(struct SerUnit *u, int slot, LONG err)
{
    struct IOExtSer *owner;

    ObtainSemaphore(&u->lock);

    owner = u->tx_owner[slot];
    u->tx_busy[slot] = 0;
    u->tx_owner[slot] = NULL;

    if (owner != NULL) {
        if (err == 0) {
            owner->IOSer.io_Actual += u->tx_len[slot];
            u->tx_bytes += u->tx_len[slot];
        } else if (owner->IOSer.io_Error == 0) {
            owner->IOSer.io_Error = SerErr_LineErr;
        }
        ser_tx_check_complete(u, owner);
    }

    ReleaseSemaphore(&u->lock);
}

/* all FALSE: fail the active write only; TRUE: every queued write too. */
void ser_io_fail_writes(struct SerUnit *u, UBYTE error, BOOL all)
{
    struct IOExtSer *io, *next;

    ObtainSemaphore(&u->lock);

    if (u->tx_active != NULL) {
        io = u->tx_active;
        if (io->IOSer.io_Error == 0)
            io->IOSer.io_Error = (BYTE)error;
        ser_tx_check_complete(u, io);
    }
    if (all) {
        for (io = MLIST_FIRST(&u->writes); io != NULL; io = next) {
            next = MNEXT(io);
            if (io == u->tx_active || ser_is_break(io))
                continue;
            Remove(NODE(io));
            io->IOSer.io_Actual = 0;
            ser_done(io, error);
        }
    }

    ReleaseSemaphore(&u->lock);
}

/* ---- aborting --------------------------------------------------------------- */

/* The active write (chunks at boingtooth.device) or the timed break. */
static void ser_abort_active(struct SerUnit *u, struct IOExtSer *io)
{
    int i;

    io->IOSer.io_Flags &= (UBYTE)~IOSERF_ABORT;
    if (io->IOSer.io_Error == 0)
        io->IOSer.io_Error = IOERR_ABORTED;

    if (io == u->tx_active) {
        for (i = 0; i < SER_TX_INFLIGHT; i++) {
            if (u->tx_busy[i] && u->tx_owner[i] == io)
                AbortIO(&u->tx_req[i]->iobt_Req);
        }
        ser_tx_check_complete(u, io);
    } else if (u->break_active && io == MLIST_FIRST(&u->breaks)) {
        if (u->timer_busy && u->timer_purpose == SER_TMR_BREAK)
            AbortIO(&u->timer_req->tr_node);
    }
}

void ser_io_handle_aborts(struct SerUnit *u)
{
    struct IOExtSer *io, *next;

    ObtainSemaphore(&u->lock);

    for (io = MLIST_FIRST(&u->writes); io != NULL; io = next) {
        next = MNEXT(io);
        if (!(io->IOSer.io_Flags & IOSERF_ABORT))
            continue;
        if (io == u->tx_active) {
            ser_abort_active(u, io);
        } else {
            Remove(NODE(io));
            ser_done(io, IOERR_ABORTED);
        }
    }
    for (io = MLIST_FIRST(&u->breaks); io != NULL; io = next) {
        next = MNEXT(io);
        if (!(io->IOSer.io_Flags & IOSERF_ABORT))
            continue;
        if (u->break_active && io == MLIST_FIRST(&u->breaks)) {
            ser_abort_active(u, io);
        } else {
            Remove(NODE(io));
            ser_done(io, IOERR_ABORTED);
        }
    }

    ReleaseSemaphore(&u->lock);
}

/* Completes the not-active requests of a list; active ones too when all. */
static void ser_drop_list(struct SerUnit *u, struct MinList *l, BOOL all)
{
    struct IOExtSer *io, *next;

    for (io = MLIST_FIRST(l); io != NULL; io = next) {
        next = MNEXT(io);

        if (l == &u->writes && io == u->tx_active) {
            if (all)
                ser_abort_active(u, io);
            continue;
        }
        if (l == &u->breaks && u->break_active && io == MLIST_FIRST(l)) {
            if (all)
                ser_abort_active(u, io);
            continue;
        }
        if (l == &u->reads && !all && io->IOSer.io_Actual != 0)
            continue;                       /* a read that already holds data goes on */

        Remove(NODE(io));
        ser_done(io, IOERR_ABORTED);
    }
}

void ser_io_abort_all(struct SerUnit *u)
{
    struct IOExtSer *io;
    struct Message *msg;

    ObtainSemaphore(&u->lock);

    /* The link is shut down: no chunk is outstanding any more. */
    u->tx_active = NULL;
    u->tx_off = 0;
    u->break_active = 0;

    while ((io = MLIST_FIRST(&u->reads)) != NULL) {
        Remove(NODE(io));
        ser_done(io, IOERR_ABORTED);
    }
    while ((io = MLIST_FIRST(&u->writes)) != NULL) {
        Remove(NODE(io));
        ser_done(io, IOERR_ABORTED);
    }
    while ((io = MLIST_FIRST(&u->breaks)) != NULL) {
        Remove(NODE(io));
        ser_done(io, IOERR_ABORTED);
    }
    while ((msg = GetMsg(&u->unit.unit_MsgPort)) != NULL)
        ser_done((struct IOExtSer *)msg, IOERR_ABORTED);

    ReleaseSemaphore(&u->lock);
}

/* ---- receive ---------------------------------------------------------------- */

void ser_io_receive(struct SerUnit *u, const UBYTE *p, ULONG n)
{
    UBYTE mask, xon, xoff;
    BOOL xon_en;

    ObtainSemaphore(&u->lock);

    mask = (u->readlen >= 8) ? 0xff : (UBYTE)((1 << u->readlen) - 1);
    xon_en = !(u->serflags & SERF_XDISABLED);
    xon = (UBYTE)(u->ctlchar >> 24);
    xoff = (UBYTE)(u->ctlchar >> 16);

    u->rx_bytes += n;

    while (n != 0) {
        UBYTE b;
        struct IOExtSer *io;

        /* No read waiting: the bytes up to the next XON/XOFF go to the ring in blocks. */
        if (MLIST_FIRST(&u->reads) == NULL) {
            ULONG run = n;

            if (xon_en) {
                for (run = 0; run < n; run++) {
                    b = (UBYTE)(p[run] & mask);
                    if (b == xoff || b == xon)
                        break;
                }
            }
            n -= run;
            if (mask == 0xff) {
                if (ser_ring_put(&u->ring, p, run) < run)
                    u->status |= IO_STATF_OVERRUN;  /* the pump never asks for more than fits */
                p += run;
            } else {
                UBYTE tmp[32];

                while (run != 0) {
                    ULONG k = (run < sizeof(tmp)) ? run : sizeof(tmp), i;

                    for (i = 0; i < k; i++)
                        tmp[i] = (UBYTE)(p[i] & mask);
                    if (ser_ring_put(&u->ring, tmp, k) < k)
                        u->status |= IO_STATF_OVERRUN;
                    p += k;
                    run -= k;
                }
            }
            if (n == 0)
                break;
        }

        b = (UBYTE)(*p++ & mask);
        n--;

        if (xon_en) {
            if (b == xoff) {
                u->tx_xoff = 1;
                continue;
            }
            if (b == xon) {
                u->tx_xoff = 0;
                continue;
            }
        }

        io = MLIST_FIRST(&u->reads);
        if (io != NULL) {
            ((UBYTE *)io->IOSer.io_Data)[io->IOSer.io_Actual++] = b;
            if (io->IOSer.io_Actual >= io->IOSer.io_Length ||
                ((io->io_SerFlags & SERF_EOFMODE) && (u->term_bitmap[b >> 3] & (1 << (b & 7))))) {
                Remove(NODE(io));
                ser_done(io, 0);
            }
        } else if (ser_ring_put(&u->ring, &b, 1) == 0) {
            u->status |= IO_STATF_OVERRUN;  /* the pump never asks for more than fits */
        }
    }

    ReleaseSemaphore(&u->lock);
}

/* Caller context, under the lock. TRUE when io is complete. */
BOOL ser_io_try_read(struct SerUnit *u, struct IOExtSer *io)
{
    ULONG want = io->IOSer.io_Length;
    UBYTE *dst = (UBYTE *)io->IOSer.io_Data;
    ULONG got = io->IOSer.io_Actual;
    BOOL done = FALSE;
    BOOL eof = (io->io_SerFlags & SERF_EOFMODE) != 0;
    ULONG before = ser_ring_count(&u->ring);

    if (!MLIST_EMPTY(&u->reads))
        return FALSE;                       /* FIFO: earlier reads come first */

    if (want == 0) {
        io->IOSer.io_Error = 0;
        return TRUE;
    }

    if (!eof) {
        got += ser_ring_get(&u->ring, dst + got, want - got);
        done = (got >= want);
    } else {
        while (!done && got < want && ser_ring_count(&u->ring) != 0) {
            UBYTE *run;
            ULONG avail = ser_ring_contig(&u->ring, &run), i;

            if (avail > want - got)
                avail = want - got;
            for (i = 0; i < avail; i++) {
                UBYTE b = run[i];

                dst[got++] = b;
                if (u->term_bitmap[b >> 3] & (1 << (b & 7))) {
                    done = TRUE;
                    i++;
                    break;
                }
            }
            ser_ring_skip(&u->ring, i);
        }
        if (got >= want)
            done = TRUE;
    }
    io->IOSer.io_Actual = got;
    io->IOSer.io_Error = 0;

    if (!done && u->pending_rx_error != 0) {
        io->IOSer.io_Error = (BYTE)u->pending_rx_error;
        u->pending_rx_error = 0;
        done = TRUE;
    }

    if (ser_ring_count(&u->ring) != before && u->proc != NULL)
        Signal(&u->proc->pr_Task, u->sig_wake);     /* the pump may have room again */

    return done;
}

/* A line error arrived: the head read ends with it. */
void ser_io_link_changed(struct SerUnit *u)
{
    struct IOExtSer *io;

    ObtainSemaphore(&u->lock);

    if (u->pending_rx_error != 0 && (io = MLIST_FIRST(&u->reads)) != NULL) {
        UBYTE e = u->pending_rx_error;

        Remove(NODE(io));
        u->pending_rx_error = 0;
        ser_done(io, e);
    }

    ReleaseSemaphore(&u->lock);
}

/* ---- status ----------------------------------------------------------------- */

UWORD ser_io_io_status(const struct SerUnit *u)
{
    UWORD s = (UWORD)(u->status & (IO_STATF_OVERRUN | IO_STATF_WROTEBREAK | IO_STATF_READBREAK));
    BOOL up = (u->link == SER_LS_UP);

    if (u->tx_xoff)
        s |= IO_STATF_XOFFWRITE;
    if (u->rx_xoff_sent)
        s |= IO_STATF_XOFFREAD;

    if (up && (u->modem_in & BTRFC_MS_IC))
        s |= (1 << 2);                      /* RI, active high */
    if (!(up && (u->modem_in & BTRFC_MS_RTC)))
        s |= (1 << 3);                      /* DSR, active low */
    if (!(up && (u->modem_in & BTRFC_MS_RTR)))
        s |= (1 << 4);                      /* CTS */
    if (!(up && (u->conf.cd_mode == SER_CD_LINK || (u->modem_in & BTRFC_MS_DV))))
        s |= (1 << 5);                      /* CD */
    if (u->rts_off)
        s |= (1 << 6);                      /* RTS */
    if (!up)
        s |= (1 << 7);                      /* DTR: asserted while connected */
    return s;
}

void ser_io_status(struct SerUnit *u, struct IOExtSer *io)
{
    io->IOSer.io_Actual = ser_ring_count(&u->ring);
    io->io_Status = ser_io_io_status(u);
    u->status &= (UWORD)~(IO_STATF_OVERRUN | IO_STATF_WROTEBREAK | IO_STATF_READBREAK);
    io->IOSer.io_Error = 0;
}

/* ---- SDCMD_SETPARAMS --------------------------------------------------------- */

void ser_io_setparams(struct SerUnit *u, struct IOExtSer *io)
{
    LONG err = 0;

    if (io->io_ReadLen < 5 || io->io_ReadLen > 8 || io->io_WriteLen < 5 || io->io_WriteLen > 8 ||
        io->io_StopBits < 1 || io->io_StopBits > 2 || io->io_Baud == 0 ||
        io->io_RBufLen < SER_RBUF_MIN || io->io_RBufLen > SER_RBUF_MAX) {
        io->IOSer.io_Error = SerErr_InvParam;
        return;
    }

    ObtainSemaphore(&u->lock);

    if (io->io_RBufLen != u->rbuflen) {
        if (ser_ring_resize(&u->ring, io->io_RBufLen))
            u->rbuflen = io->io_RBufLen;
        else
            err = SerErr_BufErr;            /* the old buffer stays, the rest applies */
    }

    u->ctlchar = io->io_CtlChar;
    u->extflags = io->io_ExtFlags;
    u->baud = io->io_Baud;
    u->brktime = io->io_BrkTime;
    u->termarray = io->io_TermArray;
    ser_build_bitmap(u);
    u->readlen = io->io_ReadLen;
    u->writelen = io->io_WriteLen;
    u->stopbits = io->io_StopBits;
    u->serflags = (UBYTE)((io->io_SerFlags & ~(SERF_SHARED | SERF_7WIRE)) |
                          (u->sevenwire ? SERF_7WIRE : 0));
    u->last_baud_code = ser_baud_to_code(u, io->io_Baud);

    ReleaseSemaphore(&u->lock);

    ser_link_send_port(u);
    io->IOSer.io_Error = (BYTE)err;
}

/* ---- requests from the unit port ---------------------------------------------- */

static void ser_do_write(struct SerUnit *u, struct IOExtSer *io)
{
    if (io->IOSer.io_Length == 0xffffffffUL) {
        if (io->IOSer.io_Data == NULL) {
            ser_done(io, IOERR_BADADDRESS);
            return;
        }
        io->IOSer.io_Length = strlen((const char *)io->IOSer.io_Data);
    }
    io->IOSer.io_Actual = 0;
    if (io->IOSer.io_Length == 0) {
        ser_done(io, 0);
        return;
    }
    if (io->IOSer.io_Data == NULL) {
        ser_done(io, IOERR_BADADDRESS);
        return;
    }
    AddTail((struct List *)&u->writes, NODE(io));
}

static void ser_do_reset(struct SerUnit *u)
{
    ser_drop_list(u, &u->reads, TRUE);
    ser_drop_list(u, &u->writes, TRUE);
    ser_drop_list(u, &u->breaks, TRUE);

    ser_ring_clear(&u->ring);
    ser_unit_set_defaults(u);
    ser_ring_resize(&u->ring, u->rbuflen);
    u->rbuflen = u->ring.size;
    u->status = 0;
    u->pending_rx_error = 0;
    u->stopped = 0;
    u->tx_xoff = 0;

    ser_link_clear_rx(u);
    ser_link_send_port(u);
}

void ser_io_handle_requests(struct SerUnit *u)
{
    struct IOExtSer *io;

    ObtainSemaphore(&u->lock);

    while ((io = (struct IOExtSer *)GetMsg(&u->unit.unit_MsgPort)) != NULL) {
        io->IOSer.io_Error = 0;

        switch (io->IOSer.io_Command) {
        case CMD_READ:
            if (ser_io_try_read(u, io))
                ser_done(io, io->IOSer.io_Error);
            else
                AddTail((struct List *)&u->reads, NODE(io));
            break;

        case CMD_WRITE:
            ser_do_write(u, io);
            break;

        case SDCMD_BREAK:
            io->IOSer.io_Actual = 0;
            if (io->io_SerFlags & SERF_QUEUEDBRK)
                AddTail((struct List *)&u->writes, NODE(io));
            else
                AddTail((struct List *)&u->breaks, NODE(io));
            break;

        case SDCMD_SETPARAMS:
            ser_io_setparams(u, io);
            ser_done(io, io->IOSer.io_Error);
            break;

        case CMD_CLEAR:
            ser_ring_clear(&u->ring);
            u->status &= (UWORD)~IO_STATF_OVERRUN;
            u->pending_rx_error = 0;
            ser_link_clear_rx(u);
            ser_done(io, 0);
            break;

        case CMD_FLUSH:
            ser_drop_list(u, &u->reads, FALSE);
            ser_drop_list(u, &u->writes, FALSE);
            ser_drop_list(u, &u->breaks, FALSE);
            ser_done(io, 0);
            break;

        case CMD_RESET:
            ser_do_reset(u);
            ser_done(io, 0);
            break;

        case CMD_STOP:
            u->stopped = 1;
            ser_done(io, 0);
            break;

        case CMD_START:
            u->stopped = 0;
            ser_done(io, 0);
            break;

        default:
            ser_done(io, IOERR_NOCMD);
            break;
        }
    }

    ReleaseSemaphore(&u->lock);
}

/* ---- timer: break end, reconnect ------------------------------------------------ */

static void ser_timer_start(struct SerUnit *u, UBYTE purpose, ULONG secs, ULONG micros)
{
    struct timerequest *tr = u->timer_req;

    tr->tr_node.io_Command = TR_ADDREQUEST;
    tr->tr_node.io_Flags = 0;
    tr->tr_node.io_Error = 0;
    tr->tr_time.tv_secs = secs;
    tr->tr_time.tv_micro = micros;
    u->timer_purpose = purpose;
    u->timer_busy = 1;
    SendIO(&tr->tr_node);
}

void ser_io_handle_timer(struct SerUnit *u)
{
    while (GetMsg(u->timerport) != NULL) {
        UBYTE purpose = u->timer_purpose;

        u->timer_busy = 0;
        u->timer_purpose = SER_TMR_NONE;

        if (purpose == SER_TMR_BREAK) {
            struct IOExtSer *io;

            ObtainSemaphore(&u->lock);
            io = MLIST_FIRST(&u->breaks);
            u->break_active = 0;
            if (io != NULL) {
                Remove(NODE(io));
                if (io->IOSer.io_Error == 0)
                    u->status |= IO_STATF_WROTEBREAK;
                ser_done(io, io->IOSer.io_Error);
            }
            ReleaseSemaphore(&u->lock);
        } else if (purpose == SER_TMR_RECONNECT) {
            u->reconnect_armed = 0;
            if (u->link == SER_LS_IDLE)
                ser_link_open(u);
        }
    }
}

/* ---- the scheduler ---------------------------------------------------------------- */

static BOOL ser_tx_allowed(const struct SerUnit *u)
{
    return u->link == SER_LS_UP && !u->stopped && !u->tx_xoff && !u->break_active &&
           (!u->sevenwire || (u->modem_in & BTRFC_MS_RTR));
}

/* xON/xOFF and RTR thresholds: 3/4 full holds the remote, below 1/4 releases it. */
static void ser_sched_flow(struct SerUnit *u)
{
    ULONG size = u->ring.size, cnt = ser_ring_count(&u->ring);
    ULONG high = size - size / 4, low = size / 4;
    BOOL xon_en = !(u->serflags & SERF_XDISABLED);
    BOOL want;
    int i;

    if (u->link != SER_LS_UP)
        return;

    if (!xon_en) {
        u->rx_xoff_sent = 0;
    } else {
        if (u->rx_xoff_sent)
            want = u->stopped || cnt >= low;
        else
            want = u->stopped || cnt > high;

        if (want != (u->rx_xoff_sent != 0)) {
            for (i = 0; i < SER_TX_INFLIGHT; i++) {
                if (!u->tx_busy[i]) {
                    u->tx_buf[i][0] = (UBYTE)(want ? (u->ctlchar >> 16) : (u->ctlchar >> 24));
                    u->tx_owner[i] = NULL;
                    ser_link_write(u, i, u->tx_buf[i], 1);
                    u->rx_xoff_sent = want ? 1 : 0;
                    break;
                }
            }
        }
    }

    if (u->sevenwire) {
        if (u->rts_off)
            want = cnt >= low;
        else
            want = cnt > high;
        if (want != (u->rts_off != 0)) {
            u->rts_off = want ? 1 : 0;
            ser_link_send_modem(u);
        }
    }
}

static void ser_sched_tx(struct SerUnit *u)
{
    struct IOExtSer *io;
    int slot;

    /* A queued break reaches the head: once nothing is in flight it is timed. */
    io = MLIST_FIRST(&u->writes);
    if (io != NULL && ser_is_break(io) && u->tx_active == NULL && !ser_tx_busy_any(u)) {
        Remove(NODE(io));
        AddTail((struct List *)&u->breaks, NODE(io));
    }

    if (u->tx_active == NULL) {
        io = MLIST_FIRST(&u->writes);
        if (io == NULL || ser_is_break(io))
            return;
        if (!ser_tx_allowed(u))
            return;
        u->tx_active = io;
        u->tx_off = 0;
    }
    io = u->tx_active;

    while (io->IOSer.io_Error == 0 && u->tx_off < io->IOSer.io_Length && ser_tx_allowed(u)) {
        ULONG chunk = io->IOSer.io_Length - u->tx_off;
        const UBYTE *data = (const UBYTE *)io->IOSer.io_Data + u->tx_off;

        for (slot = 0; slot < SER_TX_INFLIGHT && u->tx_busy[slot]; slot++)
            ;
        if (slot == SER_TX_INFLIGHT)
            break;

        if (chunk > SER_TX_CHUNK)
            chunk = SER_TX_CHUNK;

        if (u->writelen < 8) {
            UBYTE m = (UBYTE)((1 << u->writelen) - 1);
            UBYTE *copy = u->tx_buf[slot];
            ULONG i;

            for (i = 0; i < chunk; i++)
                copy[i] = (UBYTE)(data[i] & m);
            data = copy;
        }

        u->tx_owner[slot] = io;
        u->tx_off += chunk;
        ser_link_write(u, slot, data, chunk);
    }
}

void ser_io_schedule(struct SerUnit *u)
{
    struct IOExtSer *io;

    ObtainSemaphore(&u->lock);

    /* A connect unit dials when something waits to be sent. */
    if (u->link == SER_LS_IDLE && !u->conf.listen) {
        for (io = MLIST_FIRST(&u->writes); io != NULL; io = MNEXT(io)) {
            if (!ser_is_break(io)) {
                ser_link_open(u);
                break;
            }
        }
    }

    if (u->reconnect_armed && !u->timer_busy && u->link == SER_LS_IDLE) {
        ULONG secs = u->conf.reconnect_s;

        if (secs == 0)
            secs = 1;
        ser_timer_start(u, SER_TMR_RECONNECT, secs, 0);
    }

    ser_sched_flow(u);
    ser_sched_tx(u);

    if (!u->break_active && !u->timer_busy && (io = MLIST_FIRST(&u->breaks)) != NULL) {
        ULONG t = u->brktime;

        u->break_active = 1;
        ser_timer_start(u, SER_TMR_BREAK, t / 1000000UL, t % 1000000UL);
    }

    ser_link_pump(u);

    ReleaseSemaphore(&u->lock);
}
