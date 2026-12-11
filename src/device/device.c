/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

/*
 * boingtooth.device: RomTag, Init, Open, Close, Expunge, BeginIO, AbortIO.
 * Quick-safe commands are served here in the caller's context; everything
 * else is queued to the BT process (task.c).
 */

#include <exec/types.h>
#include <exec/resident.h>
#include <exec/execbase.h>
#include <exec/memory.h>
#include <devices/newstyle.h>
#include <devices/timer.h>
#include <proto/exec.h>
#include <clib/alib_protos.h>
#include <proto/dos.h>

#include "dev.h"
#include "libc_min.h"
#include "hid/hid.h"

struct ExecBase   *SysBase;
struct DosLibrary *DOSBase;
struct Library    *UtilityBase;
struct Device     *TimerBase;
struct DevBase    *DevBase;

extern const char deviceEnd;

static const char dev_verstring[] = VERSION_STRING;

/* NSCMD_DEVICEQUERY answer, built at Init. */
static UWORD nscmd_list[BTCMD_LAST + 3];

/* ---- diagnostic output of libc_min (printf and friends) --------------------- */

void libc_print_hook(const char *text, size_t len)
{
    static char line[BT_LOG_LINE_MAX];
    static size_t fill;
    size_t i;

    for (i = 0; i < len; i++) {
        char c = text[i];

        if (c == '\n' || fill == sizeof(line) - 1) {
            line[fill] = 0;
            if (fill)
                BT_LOG(BTLOG_DEBUG, BTMOD_STACK, "%s", line);
            fill = 0;
            if (c == '\n')
                continue;
        }
        line[fill++] = c;
    }
}

/* ---- prototypes ---------------------------------------------------------------- */

static struct DevBase *dev_init(REGARG(struct DevBase *db, "d0"),
                                REGARG(BPTR seg, "a0"),
                                REGARG(struct ExecBase *sb, "a6"));
static void  dev_open(REGARG(struct IOBTReq *io, "a1"), REGARG(ULONG unit, "d0"),
                      REGARG(ULONG flags, "d1"), REGARG(struct DevBase *db, "a6"));
static BPTR  dev_close(REGARG(struct IOBTReq *io, "a1"), REGARG(struct DevBase *db, "a6"));
static BPTR  dev_expunge(REGARG(struct DevBase *db, "a6"));
static ULONG dev_extfunc(void);
static void  dev_beginio(REGARG(struct IOBTReq *io, "a1"), REGARG(struct DevBase *db, "a6"));
static LONG  dev_abortio(REGARG(struct IOBTReq *io, "a1"), REGARG(struct DevBase *db, "a6"));

static const APTR dev_functions[] = {
    (APTR)dev_open, (APTR)dev_close, (APTR)dev_expunge, (APTR)dev_extfunc,
    (APTR)dev_beginio, (APTR)dev_abortio, (APTR)-1
};

static const APTR init_table[] = {
    (APTR)sizeof(struct DevBase), (APTR)dev_functions, NULL, (APTR)dev_init
};

static const struct Resident romtag __attribute__((used)) = {
    RTC_MATCHWORD,
    (struct Resident *)&romtag,
    (APTR)&deviceEnd,
    RTF_AUTOINIT,
    BT_VERSION,
    NT_DEVICE,
    0,
    (char *)BT_DEVICE_NAME,
    (char *)DEVICE_IDSTRING,
    (APTR)init_table
};

/* ---- Init ----------------------------------------------------------------------- */

static void free_base(struct DevBase *db)
{
    ULONG neg = db->db_Device.dd_Library.lib_NegSize;
    ULONG pos = db->db_Device.dd_Library.lib_PosSize;

    FreeMem((char *)db - neg, neg + pos);
}

static struct DevBase *dev_init(REGARG(struct DevBase *db, "d0"),
                                REGARG(BPTR seg, "a0"),
                                REGARG(struct ExecBase *sb, "a6"))
{
    UWORD n = 0, c;

    SysBase = sb;
    DevBase = db;
    db->db_SegList = seg;

    db->db_Device.dd_Library.lib_Node.ln_Type = NT_DEVICE;
    db->db_Device.dd_Library.lib_Node.ln_Name = (char *)BT_DEVICE_NAME;
    db->db_Device.dd_Library.lib_Flags = LIBF_SUMUSED | LIBF_CHANGED;
    db->db_Device.dd_Library.lib_Version = BT_VERSION;
    db->db_Device.dd_Library.lib_Revision = BT_REVISION;
    db->db_Device.dd_Library.lib_IdString = (APTR)DEVICE_IDSTRING;
    (void)dev_verstring;

    NewList(&db->db_Openers);
    NewList((struct List *)&db->db_Held);
    NewList(&db->db_Gate);
    NewList(&db->db_Port.mp_MsgList);
    db->db_Port.mp_Node.ln_Type = NT_MSGPORT;
    db->db_Port.mp_Flags = PA_IGNORE;
    db->db_Port.mp_SigTask = NULL;
    db->db_Unit.unit_MsgPort.mp_Node.ln_Type = NT_MSGPORT;
    db->db_Unit.unit_MsgPort.mp_Flags = PA_IGNORE;
    NewList(&db->db_Unit.unit_MsgPort.mp_MsgList);
    db->db_RunState = BTRUN_STOPPED;
    db->db_CtrlState = BTCTRL_OFF;
    db->db_CtlSig = -1;

    DOSBase = (struct DosLibrary *)OpenLibrary("dos.library", 37);
    UtilityBase = OpenLibrary("utility.library", 37);
    if (!DOSBase || !UtilityBase)
        goto fail;
    if (OpenDevice("timer.device", UNIT_ECLOCK, (struct IORequest *)&db->db_TimeReq, 0))
        goto fail;
    TimerBase = db->db_TimeReq.tr_node.io_Device;

    log_init();
    if (!dispatch_build(db))
        goto fail_timer;

    nscmd_list[n++] = NSCMD_DEVICEQUERY;
    for (c = 0; c <= BTCMD_LAST; c++)
        if (db->db_Index[c])
            nscmd_list[n++] = c;
    nscmd_list[n] = 0;

    BT_LOG(BTLOG_INFO, BTMOD_DEV, "%s loaded", DEVICE_IDSTRING);
    return db;

fail_timer:
    CloseDevice((struct IORequest *)&db->db_TimeReq);
fail:
    if (UtilityBase)
        CloseLibrary(UtilityBase);
    if (DOSBase)
        CloseLibrary((struct Library *)DOSBase);
    free_base(db);
    return NULL;
}

/* ---- Open / Close / Expunge -------------------------------------------------------- */

static void dev_open(REGARG(struct IOBTReq *io, "a1"), REGARG(ULONG unit, "d0"),
                     REGARG(ULONG flags, "d1"), REGARG(struct DevBase *db, "a6"))
{
    struct DevOpener *o;

    io->iobt_Req.io_Error = IOERR_OPENFAIL;
    if (unit != 0)
        goto fail;
    if (io->iobt_Req.io_Message.mn_Length < sizeof(struct IOBTReq)) {
        io->iobt_Req.io_Error = IOERR_BADLENGTH;
        goto fail;
    }
    o = AllocMem(sizeof(*o), MEMF_PUBLIC | MEMF_CLEAR);
    if (!o)
        goto fail;
    if (flags & BTOPF_WEAK)
        o->o_Flags |= DOF_WEAK | DOF_NOSTART;
    else if (flags & BTOPF_NOSTART)
        o->o_Flags |= DOF_NOSTART;
    o->o_Task = FindTask(NULL);

    if (!(flags & (BTOPF_NOSTART | BTOPF_WEAK))) {
        switch (db->db_RunState) {
        case BTRUN_STOPPED:
        case BTRUN_FAILED:
            if (!dev_stack_start(db)) {
                FreeMem(o, sizeof(*o));
                goto fail;
            }
            break;
        case BTRUN_STOPPING:
            db->db_Restart = 1;
            break;
        default:
            break;
        }
    }

    Forbid();
    AddTail(&db->db_Openers, &o->o_Node);
    if (!(o->o_Flags & DOF_WEAK))
        db->db_Strong++;
    Permit();
    io->iobt_Private = o;
    io->iobt_Internal = IOBTS_IDLE;
    io->iobt_Req.io_Unit = &db->db_Unit;
    io->iobt_Req.io_Device = &db->db_Device;
    io->iobt_Req.io_Error = 0;
    db->db_Device.dd_Library.lib_OpenCnt++;
    db->db_Device.dd_Library.lib_Flags &= ~LIBF_DELEXP;
    return;

fail:
    io->iobt_Req.io_Device = (struct Device *)-1;
}

static BPTR dev_close(REGARG(struct IOBTReq *io, "a1"), REGARG(struct DevBase *db, "a6"))
{
    struct DevOpener *o = io->iobt_Private;
    BOOL strong = o && !(o->o_Flags & DOF_WEAK);   /* o is freed below */

    if (db->db_Task && db->db_RunState != BTRUN_STOPPED && db->db_RunState != BTRUN_FAILED) {
        io->iobt_Req.io_Command = DEVCMD_CLOSE;
        io->iobt_Req.io_Flags &= ~IOF_QUICK;
        PutMsg(&db->db_Port, &io->iobt_Req.io_Message);
        WaitIO((struct IORequest *)io);
    } else if (o) {
        Remove(&o->o_Node);
        FreeMem(o, sizeof(*o));
        io->iobt_Private = NULL;
    }

    if (db->db_Device.dd_Library.lib_OpenCnt)
        db->db_Device.dd_Library.lib_OpenCnt--;
    if (strong) {
        Forbid();
        if (db->db_Strong)
            db->db_Strong--;
        Permit();
    }

    if (db->db_Strong == 0 && !db->db_Resident &&
        db->db_Task && db->db_RunState == BTRUN_RUNNING) {
        io->iobt_Req.io_Command = DEVCMD_STOP;
        PutMsg(&db->db_Port, &io->iobt_Req.io_Message);
        WaitIO((struct IORequest *)io);
    }

    io->iobt_Req.io_Device = (struct Device *)-1;
    io->iobt_Req.io_Unit = (struct Unit *)-1;

    if (db->db_Device.dd_Library.lib_OpenCnt == 0 &&
        (db->db_Device.dd_Library.lib_Flags & LIBF_DELEXP))
        return dev_expunge(db);
    return 0;
}

static BPTR dev_expunge(REGARG(struct DevBase *db, "a6"))
{
    BPTR seg;

    if (db->db_Device.dd_Library.lib_OpenCnt > 0 || db->db_RunState != BTRUN_STOPPED ||
        db->db_Task || !hid_can_unload()) {
        db->db_Device.dd_Library.lib_Flags |= LIBF_DELEXP;
        return 0;
    }
    seg = db->db_SegList;
    Remove(&db->db_Device.dd_Library.lib_Node);
    CloseDevice((struct IORequest *)&db->db_TimeReq);
    CloseLibrary(UtilityBase);
    CloseLibrary((struct Library *)DOSBase);
    free_base(db);
    return seg;
}

static ULONG dev_extfunc(void)
{
    return 0;
}

/* ---- BeginIO / AbortIO --------------------------------------------------------------- */

static void finish_quick(struct IOBTReq *io, BTErr err)
{
    io->iobt_BTError = err;
    io->iobt_Req.io_Error = err_to_ioerr(err);
    io->iobt_Internal &= ~(ULONG)IOBTI_STATE_MASK;
    if (!(io->iobt_Req.io_Flags & IOF_QUICK))
        ReplyMsg(&io->iobt_Req.io_Message);
}

static void dev_beginio(REGARG(struct IOBTReq *io, "a1"), REGARG(struct DevBase *db, "a6"))
{
    const struct DevHandler *h;
    struct DevOpener *o = io->iobt_Private;
    UBYTE mod;
    UWORD cmd = io->iobt_Req.io_Command;

    io->iobt_Req.io_Error = 0;
    io->iobt_BTError = 0;
    io->iobt_Req.io_Message.mn_Node.ln_Type = NT_MESSAGE;
    io->iobt_Internal = IOBTS_IDLE;

    if (cmd == NSCMD_DEVICEQUERY) {
        struct NSDeviceQueryResult *q = io->iobt_Req.io_Data;

        if (io->iobt_Req.io_Length < sizeof(struct NSDeviceQueryResult) || !q) {
            finish_quick(io, BTERR_BADLENGTH);
            return;
        }
        q->nsdqr_DevQueryFormat = 0;
        q->nsdqr_SizeAvailable = sizeof(struct NSDeviceQueryResult);
        q->nsdqr_DeviceType = NSDEVTYPE_UNKNOWN;
        q->nsdqr_DeviceSubType = 0;
        q->nsdqr_SupportedCommands = nscmd_list;
        io->iobt_Req.io_Actual = sizeof(struct NSDeviceQueryResult);
        finish_quick(io, BT_OK);
        return;
    }

    if (cmd == BTCMD_RESIDENT) {
        /* Under Forbid: the run state it reads cannot change before its PutMsg, and a
           stack it starts runs only after the request is in the port. */
        Forbid();
        ctrl_resident_front(io);
        Permit();
        return;
    }

    h = dispatch_lookup(cmd, &mod);
    if (!h) {
        finish_quick(io, BTERR_NOCMD);
        return;
    }

    if (h->dh_Flags & DHF_QUICK) {
        if (!dispatch_module_up(mod)) {
            finish_quick(io, BTERR_STOPPED);
            return;
        }
        finish_quick(io, (BTErr)h->dh_Fn(io));
        return;
    }

    Forbid();
    if (cmd == CMD_FLUSH && db->db_RunState != BTRUN_STARTING && db->db_RunState != BTRUN_RUNNING) {
        Permit();
        finish_quick(io, BT_OK);
        return;
    }
    if (db->db_RunState != BTRUN_STARTING && db->db_RunState != BTRUN_RUNNING) {
        Permit();
        finish_quick(io, BTERR_STOPPED);
        return;
    }
    if (o && (o->o_Flags & DOF_NOSTART) && !(h->dh_Flags & DHF_ANY) &&
        db->db_RunState != BTRUN_RUNNING) {
        Permit();
        finish_quick(io, BTERR_STOPPED);
        return;
    }
    io->iobt_Req.io_Flags &= ~IOF_QUICK;
    io->iobt_Internal = IOBTS_QUEUED;
    PutMsg(&db->db_Port, &io->iobt_Req.io_Message);
    Permit();
}

static LONG dev_abortio(REGARG(struct IOBTReq *io, "a1"), REGARG(struct DevBase *db, "a6"))
{
    Forbid();
    switch (io->iobt_Internal & IOBTI_STATE_MASK) {
    case IOBTS_QUEUED:
        if (io->iobt_Req.io_Message.mn_Node.ln_Type == NT_MESSAGE) {
            Remove(&io->iobt_Req.io_Message.mn_Node);
            io->iobt_Internal &= ~(ULONG)IOBTI_STATE_MASK;
            io->iobt_BTError = BTERR_ABORTED;
            io->iobt_Req.io_Error = IOERR_ABORTED;
            ReplyMsg(&io->iobt_Req.io_Message);
            break;
        }
        /* already taken by the BT task */
        __attribute__((fallthrough));
    case IOBTS_ACTIVE:
    case IOBTS_HELD:
        io->iobt_Internal |= IOBTI_ABORT;
        Permit();
        dev_ctl_signal(DCF_ABORT);
        return 0;
    default:
        break;
    }
    Permit();
    UNUSED(db);
    return 0;
}
