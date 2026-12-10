/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef BT_DEVICE_DEV_H
#define BT_DEVICE_DEV_H

#include <exec/types.h>
#include <exec/lists.h>
#include <exec/nodes.h>
#include <exec/ports.h>
#include <exec/io.h>
#include <exec/devices.h>
#include <exec/execbase.h>
#include <dos/dosextens.h>
#include <devices/timer.h>
#include <devices/boingtooth.h>

#include "common/compiler.h"
#include "common/config.h"
#include "common/errors.h"
#include "common/log.h"
#include "dispatch.h"
#include "cfg.h"

/*
 * Private structures and prototypes of boingtooth.device's own files
 * (device.c, dispatch.c, events.c, task.c, ctrl.c, info.c). Packages include
 * dispatch.h and cfg.h only.
 */

/* ---- openers ----------------------------------------------------------- */

#define DOF_NOSTART   0x0001            /* opened with BTOPF_NOSTART          */
#define DOF_WEAK      0x0002            /* opened with BTOPF_WEAK (also NOSTART) */

struct DevOpener {
    struct Node      o_Node;            /* in db_Openers (Forbid)             */
    ULONG            o_Flags;           /* DOF_*                              */
    ULONG            o_EvMask;          /* BTEVM_* from the last WAITEVENT    */
    UWORD            o_EvHead;          /* oldest queued event                */
    UWORD            o_EvCount;
    ULONG            o_EvLost;          /* dropped since the last delivery    */
    struct IOBTReq  *o_Wait;            /* pending WAITEVENT or NULL          */
    struct Task     *o_Task;            /* opener task (diagnostics)          */
    struct BTEvent   o_Ev[BT_EVQ_LEN];
};

/* ---- device base ------------------------------------------------------- */

/* db_CtlFlags: set by any context under Forbid(), taken by the BT task on its
   control signal */
#define DCF_ABORT     0x0001            /* look at IOBTI_ABORT requests       */
#define DCF_CONFIG    0x0002            /* settings changed: cfg_refresh()    */
#define DCF_STOP      0x0004            /* stop the stack                     */

/* db_StopPhase */
#define DSP_NONE      0
#define DSP_PROFILES  1                 /* aud/ser/hid shut down              */
#define DSP_HCI_OFF   2                 /* core_shutdown() started            */

struct DevBase {
    struct Device    db_Device;
    UWORD            db_Strong;         /* openers without DOF_WEAK (Forbid)  */
    BPTR             db_SegList;
    struct Unit      db_Unit;           /* unit 0                             */
    struct MsgPort   db_Port;           /* command port; mp_SigTask = BT task */
    struct List      db_Openers;        /* Forbid                             */
    struct MinList   db_Held;           /* BT task only; see DEV_HELD_NODE    */
    struct List      db_Gate;           /* BT task only: wait for WORKING     */
    struct Process  *db_Task;           /* BT process or NULL                 */
    volatile UBYTE   db_RunState;       /* BTRUN_*                            */
    volatile UBYTE   db_CtrlState;      /* BTCTRL_*                           */
    UBYTE            db_Resident;
    UBYTE            db_Restart;        /* Open during STOPPING               */
    BYTE             db_CtlSig;         /* control signal of the BT task      */
    UBYTE            db_StopPhase;      /* DSP_*                              */
    UWORD            db_Pad2;
    volatile ULONG   db_CtlFlags;       /* DCF_*                              */
    struct IOBTReq  *db_StopReq;        /* replied when stopped               */
    ULONG            db_EventSeq;
    BTErr            db_LastError;
    ULONG            db_ModUp;          /* 1 << BTMOD_*                       */
    ULONG            db_ModFailed;
    struct timerequest db_TimeReq;      /* opens TimerBase (UNIT_ECLOCK)      */
    struct BTInfo    db_Info;           /* snapshot, Forbid                   */
    const struct DevHandler *db_Index[BTCMD_LAST + 1];
    UBYTE            db_IndexMod[BTCMD_LAST + 1];  /* DEVM_* of the owner     */
};

extern struct DevBase *DevBase;

/* IOBTReq.iobt_Internal (device private) */
#define IOBTI_STATE_MASK  0x03          /* IOBTS_*                            */
#define IOBTI_ABORT       0x04          /* abort requested                    */
#define IOBTI_GATED       0x08          /* in db_Gate                         */

/* A request a package holds (DEV_HELD) is linked into db_Held through
   iobt_Reserved[0..1], not through io_Message.mn_Node: the packages link
   their held requests into their own queues through mn_Node. dev_reply()
   unlinks it and clears iobt_Reserved again. */
#define DEV_HELD_NODE(io) ((struct MinNode *)&(io)->iobt_Reserved[0])
#define DEV_HELD_REQ(n)   ((struct IOBTReq *)((UBYTE *)(n) - __builtin_offsetof(struct IOBTReq, iobt_Reserved)))

#define IOBTS_IDLE        0
#define IOBTS_QUEUED      1
#define IOBTS_ACTIVE      2
#define IOBTS_HELD        3

/* Private messages on db_Port (io_Command values outside every public range) */
#define DEVCMD_CLOSE      0x7F01        /* Close: abort the opener's requests */
#define DEVCMD_STOP       0x7F02        /* last close / RESIDENT 0: stop      */

/* ---- module table (dispatch.c) ----------------------------------------- */

/* Index of a module in the table, in dispatch order. db_IndexMod holds it. */
#define DEVM_DEV      0                 /* P7: ctrl.c, events.c               */
#define DEVM_HW       1                 /* P1                                 */
#define DEVM_PORT     2                 /* P2                                 */
#define DEVM_CORE     3                 /* P3                                 */
#define DEVM_HID      4                 /* P4                                 */
#define DEVM_SERIAL   5                 /* P5                                 */
#define DEVM_AUDIO    6                 /* P6                                 */
#define DEVM_COUNT    7

struct DevModule {
    const char              *dm_Name;
    UBYTE                    dm_BtMod;      /* BTMOD_* of its log and masks   */
    UBYTE                    dm_Fatal;      /* init failure stops the stack   */
    UWORD                    dm_Pad;
    BTErr                  (*dm_Init)(void);
    void                   (*dm_Shutdown)(void);
    const struct DevHandler *dm_Handlers;   /* NULL = no commands             */
    void                   (*dm_Config)(void);          /* NULL = none        */
    void                   (*dm_OpenerGone)(APTR opener); /* NULL = none      */
};

/* Fills db_Index / db_IndexMod from every table. A command above BTCMD_LAST
   or already taken gives a log line and FALSE (the device's Init fails). */
BOOL  dispatch_build(struct DevBase *db);

/* Index lookup, any context. *mod receives the DEVM_* of the owner. */
const struct DevHandler *dispatch_lookup(UWORD cmd, UBYTE *mod);

/* TRUE if the module's init succeeded and it has not been shut down. */
BOOL  dispatch_module_up(UBYTE mod);

/* BT task: drains db_Port (commands, DEVCMD_CLOSE, DEVCMD_STOP). */
void  dispatch_port(void);

/* BT task, on the control signal: DCF_ABORT, DCF_CONFIG. */
void  dispatch_ctl(void);

/* BT task, on a controller state change: WORKING replays the gated requests
   in order, OFF/ERROR fails them with BTERR_NOTREADY. */
void  dispatch_gate_run(UBYTE ctrl);

/* Every queued, gated and held request of the opener: queued/gated ones are
   replied with err, held ones go to their abort hook; then the opener's event
   state is cleared. */
void  dispatch_flush_opener(struct DevOpener *o, BTErr err);

/* DEVCMD_CLOSE: flush with BTERR_ABORTED, module opener-gone hooks, unlink
   and free the opener, ReplyMsg. */
void  dispatch_close_opener(struct IOBTReq *io);

/* Shutdown: every queued, gated and held request is aborted or replied with
   err; held ones still present after the hooks are replied directly. */
void  dispatch_fail_all(BTErr err);

/* Loops over the table. modules_init() runs the inits in the order of the
   start sequence and records db_ModUp / db_ModFailed; a fatal module failing
   returns its error. modules_shutdown(from) shuts down the modules that are up
   from table index 'from' downwards. */
BTErr modules_init(void);
void  modules_shutdown(int from);
void  modules_config_changed(void);
void  modules_opener_gone(APTR opener);

/* ---- events.c ----------------------------------------------------------- */

/* BTCMD_WAITEVENT handler and its abort function (DHF_ANY). */
LONG  evq_cmd_waitevent(struct IOBTReq *io);
void  evq_abort_wait(struct IOBTReq *io);

/* Pending wait aborted and mask cleared (the opener's queue is freed by
   dispatch_close_opener). */
void  evq_opener_gone(APTR opener);

/* ---- task.c ------------------------------------------------------------- */

/* Creates the BT process (caller context, under Forbid from Open/RESIDENT).
   FALSE: db_RunState = BTRUN_FAILED and db_LastError = BTERR_NOMEM. */
BOOL  dev_stack_start(struct DevBase *db);

/* Begins the shutdown sequence; stopreq (may be NULL) is replied when the
   stack has stopped. Also run on SIGBREAKF_CTRL_C. BT task only. */
void  task_stop_request(struct IOBTReq *stopreq);

/* Any context: db_CtlFlags |= flags under Forbid, then signals the BT task. */
void  dev_ctl_signal(ULONG flags);

/* ---- ctrl.c ------------------------------------------------------------- */

/* P7's own commands (GETINFO, GETCONFIG, SETCONFIG, LOGREAD, WAITEVENT,
   RESIDENT, POWER, SETNAME, SETSCAN, SNOOP, CMD_FLUSH). */
extern const struct DevHandler dev_ctrl_handlers[];

/* BeginIO front half of BTCMD_RESIDENT, caller context under Forbid. */
void  ctrl_resident_front(struct IOBTReq *io);

BTErr ctrl_init(void);              /* registers the HCI state handler, info timer */
void  ctrl_shutdown(void);          /* stops the info timer */
void  ctrl_config_changed(void);

/* ---- info.c ------------------------------------------------------------- */

/* BT task: builds a BTInfo from hw_get_info(), port_get_info(),
   core_get_info() and the device state, then stores it under Forbid. */
void  info_refresh(void);

/* Any context: Forbid copy of min(len, sizeof(struct BTInfo)) bytes. */
void  info_copy(APTR dst, ULONG len);

#endif /* BT_DEVICE_DEV_H */
