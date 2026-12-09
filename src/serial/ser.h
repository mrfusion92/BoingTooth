/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef BT_SER_H
#define BT_SER_H

#include <exec/types.h>
#include "common/errors.h"
#include "device/dispatch.h"

/*
 * Serial (P5), device side: RFCOMM/SPP glue inside boingtooth.device. This is
 * the interface the device core (P7) uses; everything else is private to
 * src/serial/ (ser_internal.h). All functions run on the BT task.
 *
 * Commands served (ser_dev_handlers[]): BTCMD_RFCOPEN, BTCMD_RFCCLOSE,
 * BTCMD_RFCSETPARAMS, CMD_READ, CMD_WRITE. None is quick; every entry has
 * DHF_READY and a dh_Abort.
 */

/* Snapshot of one channel for BTCMD_GETINFO / C:BoingTooth INFO. */
struct SerChanInfo {
    UBYTE  Address[6];
    UBYTE  ServerChannel;
    UBYTE  State;          /* BTRFC_STATE_* */
    UBYTE  Incoming;
    UBYTE  Parked;         /* incoming channel without an owner yet */
    UBYTE  CreditsOut;     /* credits the remote still holds */
    UBYTE  Pad;
    ULONG  RxBytes, TxBytes, RxBuffered, RxBufSize;
};

#define SER_INFO_MAX 8     /* = SER_MAX_CHANNELS */

struct SerInfo {
    UWORD  NumChannels;    /* entries filled in Chan[] (channels in use) */
    UWORD  NumListeners;   /* pending listen RFCOPENs */
    struct SerChanInfo Chan[SER_INFO_MAX];
};

/* Package entry points (DESIGN §6.5), called by P7 in the order core, hid,
   ser, aud. ser_init registers the RFCOMM service and the SPP profile with
   P3; ser_shutdown runs before port_stop. */
BTErr ser_init(void);
void  ser_shutdown(void);

/* An opener closed the device: its channels and listeners are closed and its
   requests completed with IOERR_ABORTED. */
void  ser_opener_gone(APTR opener);

/* The settings changed: applies bc_SerialService (core_profile_enable of the
   SPP profile). */
void  ser_config_changed(void);

/* Fills the snapshot (BT task). */
void  ser_get_info(struct SerInfo *info);

/* Handler table, ends with { 0 } (see dispatch.h). */
extern const struct DevHandler ser_dev_handlers[];

#endif /* BT_SER_H */
