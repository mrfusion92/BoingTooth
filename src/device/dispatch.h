/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef BT_DEVICE_DISPATCH_H
#define BT_DEVICE_DISPATCH_H

#include <exec/types.h>
#include <exec/execbase.h>
#include <exec/devices.h>
#include <dos/dosextens.h>
#include <devices/boingtooth.h>

#include "common/errors.h"

/*
 * Interface between boingtooth.device's core (P7) and the packages that serve
 * commands: handler tables, request completion, events, controller state.
 *
 * Packages with commands export pkg_init, pkg_shutdown, pkg_dev_handlers[]
 * and, where they need them, pkg_config_changed() and pkg_opener_gone(APTR).
 * They are core (P3), hid (P4), ser (P5) and aud (P6); P1 and P2 export no
 * handlers. Everything here runs on the BT task unless stated otherwise.
 */

/* Handler return value: BT_OK, a negative BTERR_*, or DEV_HELD. */
#define DEV_HELD  1                      /* the handler kept the request;
                                            complete it later with dev_reply() */

typedef LONG (*DevCmdFn)(struct IOBTReq *io);
typedef void (*DevAbortFn)(struct IOBTReq *io);   /* must end in dev_reply() */

#define DHF_QUICK  0x0001   /* runs in the caller's context: reentrant, no
                               BTstack calls, no Wait(); never returns DEV_HELD */
#define DHF_READY  0x0002   /* needs BTCTRL_WORKING: held while INITIALIZING,
                               BTERR_NOTREADY when OFF/ERROR/HALTING        */
#define DHF_ANY    0x0004   /* accepted from BTOPF_NOSTART openers too      */

struct DevHandler {
    UWORD      dh_Command;                   /* 0 terminates the table        */
    UWORD      dh_Flags;                     /* DHF_*                         */
    DevCmdFn   dh_Fn;
    DevAbortFn dh_Abort;                     /* required if dh_Fn can hold;
                                                runs on the BT task           */
};

/* Handler tables, each ending with { 0 }. A command number in two tables
   makes the device's Init fail. */
extern const struct DevHandler core_dev_handlers[];   /* P3 */
extern const struct DevHandler hid_dev_handlers[];    /* P4 */
extern const struct DevHandler ser_dev_handlers[];    /* P5 */
extern const struct DevHandler aud_dev_handlers[];    /* P6 */

/*
 * Completes a held request: iobt_BTError = err, io_Error = err_to_ioerr(err),
 * ReplyMsg. Does not touch io_Actual, io_Offset or iobt_Handle (the handler
 * sets them before). BT task only.
 */
void  dev_reply(struct IOBTReq *io, BTErr err);

/* Identity of the opener that sent the request (stable until it closes). */
APTR  dev_opener(const struct IOBTReq *io);

/* Events. dev_event_init zeroes the event and sets be_Type, be_Profile =
   BTPROFB_NONE and be_Handle = BT_NO_HANDLE. dev_post_event fills be_Seq and
   be_Time and queues it for every opener whose mask has the class. */
void  dev_event_init(struct BTEvent *ev, UWORD type);
void  dev_event_addr(struct BTEvent *ev, const UBYTE addr[6], UBYTE type);
void  dev_post_event(const struct BTEvent *ev);   /* BT task only */

/* TRUE if any opener asked for the event classes in evmask
   (BTEVM_PAIRING: a pairing agent is present). */
BOOL  dev_have_listener(ULONG evmask);

/* Builds and posts BTEV_STATE from the run state, core_get_info() and the
   last error. P3 calls it on power and scan-mode changes. */
void  dev_post_state(void);

/* Logs at BTLOG_ERROR for the module and posts a BTEV_ERROR with the text
   (the first 63 characters). */
void  dev_post_error(UBYTE module, BTErr err, const char *fmt, ...)
          __attribute__((format(printf, 3, 4)));

/* The controller is unusable and recovery failed: records the error, sets
   BTCTRL_ERROR, fails the gated requests with BTERR_NOTREADY, posts
   BTEV_STATE and BTEV_ERROR. 'module' is the BTMOD_* that found it. */
void  dev_report_fatal(UBYTE module, BTErr err, const char *text);

/* BTCTRL_* as tracked from BTstack's state events. */
UBYTE dev_ctrl_state(void);

/* Called by core, from its HCI handler, once it has set power ON after the
   controller reached WORKING: replays the gated requests and completes the
   POWER-on waiters. Does nothing if the controller state is not WORKING any
   more (BTCTRL_ERROR after a missing firmware file). BT task only. */
void  ctrl_core_working(void);

/* High-water mark of the BT task's stack, bytes (painted with 0xBB). */
ULONG task_stack_used(void);

/*
 * Amiga globals, defined once in device.c. No other package of
 * boingtooth.device defines them. btserial.device and boingtooth.audio are
 * separate binaries and keep their own library bases.
 */
extern struct ExecBase   *SysBase;
extern struct DosLibrary *DOSBase;
extern struct Library    *UtilityBase;
extern struct Device     *TimerBase;      /* timer.device, UNIT_ECLOCK */

#endif /* BT_DEVICE_DISPATCH_H */
