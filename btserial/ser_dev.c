/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

/*
 * btserial.device: Exec device entry points (ROMTag, Open, Close, Expunge,
 * BeginIO, AbortIO). BeginIO and AbortIO run in the caller's context: what
 * can be answered at once is answered here, everything else goes to the unit
 * process through the unit's message port.
 */

/* Must stay the first code of the file: running the device file from a shell
   returns an error instead of executing the ROMTag. */
__asm__(".text\n\tmoveq #-1,d0\n\trts\n");

#include <exec/types.h>
#include <exec/resident.h>
#include <exec/initializers.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <string.h>

#include "btserial.h"
#include "../src/common/config.h"

#ifndef IOSERF_ABORT
#define IOSERF_ABORT        (1 << 5)
#endif

struct ExecBase   *SysBase;
struct DosLibrary *DOSBase;
struct Library    *UtilityBase;

#define NODE(io)    (&(io)->IOSer.io_Message.mn_Node)

static const char ser_dev_name[] = SER_DEVICE_NAME;
static const char ser_dev_id[]   = DEVICE_IDSTRING;
static const char ser_dev_ver[] __attribute__((used)) = VERSION_STRING;

static const UWORD ser_commands[] = {
    CMD_RESET, CMD_READ, CMD_WRITE, CMD_CLEAR, CMD_STOP, CMD_START, CMD_FLUSH,
    SDCMD_QUERY, SDCMD_BREAK, SDCMD_SETPARAMS, NSCMD_DEVICEQUERY, 0
};

static LONG ser_dev_reserved(void)
{
    return 0;
}

/* ---- ROMTag --------------------------------------------------------------------------- */

static const APTR ser_vectors[] = {
    (APTR)ser_dev_open,
    (APTR)ser_dev_close,
    (APTR)ser_dev_expunge,
    (APTR)ser_dev_reserved,
    (APTR)ser_dev_beginio,
    (APTR)ser_dev_abortio,
    (APTR)-1
};

static const struct {
    ULONG       size;
    const APTR *vectors;
    APTR        init_struct;
    APTR        init_func;
} ser_init_table = {
    sizeof(struct SerDevBase),
    ser_vectors,
    NULL,
    (APTR)ser_dev_init
};

static const struct Resident ser_romtag __attribute__((used, aligned(2))) = {
    RTC_MATCHWORD,
    (struct Resident *)&ser_romtag,
    (APTR)(&ser_romtag + 1),
    RTF_AUTOINIT,
    BT_VERSION,
    NT_DEVICE,
    0,
    (char *)ser_dev_name,
    (char *)ser_dev_id,
    (APTR)&ser_init_table
};

/* ---- init, open, close, expunge ------------------------------------------------------------ */

struct Library *ser_dev_init(REGARG(struct SerDevBase *base, "d0"),
                             REGARG(BPTR seglist, "a0"),
                             REGARG(struct ExecBase *sys, "a6"))
{
    SysBase = sys;

    base->lib.lib_Node.ln_Type = NT_DEVICE;
    base->lib.lib_Node.ln_Name = (char *)ser_dev_name;
    base->lib.lib_Flags = LIBF_SUMUSED | LIBF_CHANGED;
    base->lib.lib_Version = BT_VERSION;
    base->lib.lib_Revision = BT_REVISION;
    base->lib.lib_IdString = (APTR)ser_dev_id;
    base->seglist = seglist;
    base->sysbase = sys;
    InitSemaphore(&base->lock);

    DOSBase = (struct DosLibrary *)OpenLibrary((STRPTR)"dos.library", 37);
    UtilityBase = OpenLibrary((STRPTR)"utility.library", 37);
    base->dosbase = (struct Library *)DOSBase;
    base->utilitybase = UtilityBase;

    if (DOSBase == NULL || UtilityBase == NULL) {
        if (DOSBase != NULL)
            CloseLibrary((struct Library *)DOSBase);
        if (UtilityBase != NULL)
            CloseLibrary(UtilityBase);
        DOSBase = NULL;
        UtilityBase = NULL;
        return NULL;
    }
    return &base->lib;
}

static void ser_open_fail(struct IOExtSer *io, struct SerDevBase *base, LONG err)
{
    io->IOSer.io_Error = (BYTE)err;
    io->IOSer.io_Device = NULL;
    io->IOSer.io_Unit = NULL;
    base->lib.lib_OpenCnt--;
}

void ser_dev_open(REGARG(struct IOExtSer *io, "a1"),
                  REGARG(ULONG unit, "d0"),
                  REGARG(ULONG flags, "d1"),
                  REGARG(struct SerDevBase *base, "a6"))
{
    struct SerUnit *u;

    UNUSED(flags);

    /* Counted up front: no expunge while the unit process is starting. */
    base->lib.lib_OpenCnt++;
    base->lib.lib_Flags &= (UBYTE)~LIBF_DELEXP;

    if (io->IOSer.io_Message.mn_Length < sizeof(struct IOExtSer) || unit >= SER_MAX_UNITS) {
        ser_open_fail(io, base, IOERR_OPENFAIL);
        return;
    }

    ObtainSemaphore(&base->lock);

    u = base->units[unit];
    if (u == NULL) {
        io->IOSer.io_Error = (BYTE)IOERR_OPENFAIL;
        u = ser_unit_create(base, unit, io);
        if (u == NULL) {
            ReleaseSemaphore(&base->lock);
            ser_open_fail(io, base, io->IOSer.io_Error != 0 ? io->IOSer.io_Error : IOERR_OPENFAIL);
            return;
        }
        base->units[unit] = u;
    } else if (u->exclusive || !(io->io_SerFlags & SERF_SHARED)) {
        ReleaseSemaphore(&base->lock);
        ser_open_fail(io, base, SerErr_DevBusy);
        return;
    }

    u->opencnt++;
    ReleaseSemaphore(&base->lock);

    ObtainSemaphore(&u->lock);
    io->io_CtlChar = u->ctlchar;
    io->io_RBufLen = u->rbuflen;
    io->io_ExtFlags = u->extflags;
    io->io_Baud = u->baud;
    io->io_BrkTime = u->brktime;
    io->io_TermArray = u->termarray;
    io->io_ReadLen = u->readlen;
    io->io_WriteLen = u->writelen;
    io->io_StopBits = u->stopbits;
    io->io_SerFlags = (UBYTE)((u->serflags & ~(SERF_SHARED | SERF_7WIRE)) |
                              (io->io_SerFlags & (SERF_SHARED | SERF_7WIRE)));
    ReleaseSemaphore(&u->lock);

    io->io_Status = 0;
    io->IOSer.io_Device = (struct Device *)base;
    io->IOSer.io_Unit = &u->unit;
    io->IOSer.io_Error = 0;
}

BPTR ser_dev_expunge(REGARG(struct SerDevBase *base, "a6"))
{
    BPTR seg;

    if (base->lib.lib_OpenCnt != 0) {
        base->lib.lib_Flags |= LIBF_DELEXP;
        return 0;
    }

    Remove(&base->lib.lib_Node);
    seg = base->seglist;

    if (DOSBase != NULL)
        CloseLibrary((struct Library *)DOSBase);
    if (UtilityBase != NULL)
        CloseLibrary(UtilityBase);
    DOSBase = NULL;
    UtilityBase = NULL;

    FreeMem((UBYTE *)base - base->lib.lib_NegSize, base->lib.lib_NegSize + base->lib.lib_PosSize);
    return seg;
}

BPTR ser_dev_close(REGARG(struct IOExtSer *io, "a1"),
                   REGARG(struct SerDevBase *base, "a6"))
{
    struct SerUnit *u = (struct SerUnit *)io->IOSer.io_Unit;

    io->IOSer.io_Device = (struct Device *)-1;
    io->IOSer.io_Unit = (struct Unit *)-1;

    ObtainSemaphore(&base->lock);
    if (u != NULL && u->opencnt != 0 && --u->opencnt == 0) {
        base->units[u->number] = NULL;
        ser_unit_destroy(u);
    }
    ReleaseSemaphore(&base->lock);

    if (base->lib.lib_OpenCnt != 0)
        base->lib.lib_OpenCnt--;
    if (base->lib.lib_OpenCnt == 0 && (base->lib.lib_Flags & LIBF_DELEXP))
        return ser_dev_expunge(base);
    return 0;
}

/* ---- BeginIO, AbortIO ------------------------------------------------------------------------ */

static void ser_quick_done(struct IOExtSer *io, LONG err)
{
    io->IOSer.io_Error = (BYTE)err;
    if (!(io->IOSer.io_Flags & IOF_QUICK))
        ReplyMsg(&io->IOSer.io_Message);
}

void ser_dev_beginio(REGARG(struct IOExtSer *io, "a1"),
                     REGARG(struct SerDevBase *base, "a6"))
{
    struct SerUnit *u = (struct SerUnit *)io->IOSer.io_Unit;

    UNUSED(base);

    io->IOSer.io_Message.mn_Node.ln_Type = NT_MESSAGE;
    io->IOSer.io_Error = 0;

    switch (io->IOSer.io_Command) {
    case SDCMD_QUERY:
        ObtainSemaphore(&u->lock);
        ser_io_status(u, io);
        ReleaseSemaphore(&u->lock);
        ser_quick_done(io, 0);
        return;

    case NSCMD_DEVICEQUERY: {
        struct NSDeviceQueryResult *q = (struct NSDeviceQueryResult *)io->IOSer.io_Data;

        if (q == NULL || io->IOSer.io_Length < sizeof(*q)) {
            ser_quick_done(io, IOERR_BADLENGTH);
            return;
        }
        q->nsdqr_DevQueryFormat = 0;
        q->nsdqr_SizeAvailable = sizeof(*q);
        q->nsdqr_DeviceType = NSDEVTYPE_SERIAL;
        q->nsdqr_DeviceSubType = 0;
        q->nsdqr_SupportedCommands = (UWORD *)ser_commands;
        io->IOSer.io_Actual = sizeof(*q);
        ser_quick_done(io, 0);
        return;
    }

    case CMD_READ: {
        BOOL done = FALSE;

        io->IOSer.io_Actual = 0;
        ObtainSemaphore(&u->lock);
        if (u->reads.mlh_TailPred == (struct MinNode *)&u->reads && ser_io_try_read(u, io))
            done = TRUE;
        ReleaseSemaphore(&u->lock);
        if (done) {
            ser_quick_done(io, io->IOSer.io_Error);
            return;
        }
        break;
    }

    case CMD_WRITE:
    case SDCMD_BREAK:
    case SDCMD_SETPARAMS:
    case CMD_CLEAR:
    case CMD_FLUSH:
    case CMD_RESET:
    case CMD_STOP:
    case CMD_START:
        break;

    default:
        /* CMD_UPDATE, CMD_INVALID and anything else. */
        ser_quick_done(io, IOERR_NOCMD);
        return;
    }

    io->IOSer.io_Flags &= (UBYTE)~IOF_QUICK;
    PutMsg(&u->unit.unit_MsgPort, &io->IOSer.io_Message);
}

static BOOL ser_in_list(struct MinList *l, const struct IOExtSer *io)
{
    const struct MinNode *n;

    for (n = l->mlh_Head; n->mln_Succ != NULL; n = n->mln_Succ) {
        if (n == (const struct MinNode *)io)
            return TRUE;
    }
    return FALSE;
}

static void ser_abort_done(struct IOExtSer *io)
{
    io->IOSer.io_Error = (BYTE)IOERR_ABORTED;
    ReplyMsg(&io->IOSer.io_Message);
}

LONG ser_dev_abortio(REGARG(struct IOExtSer *io, "a1"),
                     REGARG(struct SerDevBase *base, "a6"))
{
    struct SerUnit *u = (struct SerUnit *)io->IOSer.io_Unit;
    struct Node *n;

    UNUSED(base);

    ObtainSemaphore(&u->lock);

    if (ser_in_list(&u->reads, io)) {
        /* Reads are never active outside the lock: the bytes so far stay in io_Actual. */
        Remove(NODE(io));
        ser_abort_done(io);
    } else if (ser_in_list(&u->writes, io)) {
        if (io == u->tx_active) {
            io->IOSer.io_Flags |= IOSERF_ABORT;
            Signal(&u->proc->pr_Task, u->sig_wake);
        } else {
            Remove(NODE(io));
            ser_abort_done(io);
        }
    } else if (ser_in_list(&u->breaks, io)) {
        if (u->break_active && (struct IOExtSer *)u->breaks.mlh_Head == io) {
            io->IOSer.io_Flags |= IOSERF_ABORT;
            Signal(&u->proc->pr_Task, u->sig_wake);
        } else {
            Remove(NODE(io));
            ser_abort_done(io);
        }
    } else {
        /* Not seen by the unit process yet. */
        Forbid();
        for (n = u->unit.unit_MsgPort.mp_MsgList.lh_Head; n->ln_Succ != NULL; n = n->ln_Succ) {
            if (n == NODE(io)) {
                Remove(n);
                Permit();
                ser_abort_done(io);
                ReleaseSemaphore(&u->lock);
                return 0;
            }
        }
        Permit();
    }

    ReleaseSemaphore(&u->lock);
    return 0;
}
