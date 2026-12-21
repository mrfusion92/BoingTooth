/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef BT_BTCLIENT_H
#define BT_BTCLIENT_H

#include <exec/types.h>
#include <exec/io.h>
#include <devices/boingtooth.h>

/*
 * Client helpers shared by C:BoingTooth and the preferences program: open and
 * close the device, send a command, texts for states and errors, address
 * formatting. Programs that use it define SysBase, DOSBase and UtilityBase
 * themselves (tools/startup.c opens them).
 */

#define BTC_ADDRSTR_LEN   18            /* "00:11:22:33:44:55" + NUL */

/* CreateMsgPort + CreateIORequest(sizeof(struct IOBTReq)) +
   OpenDevice(BOINGTOOTH_NAME, 0, flags); checks lib_Version >=
   BOINGTOOTH_API_VERSION. NULL on failure with the io_Error (or IOERR_OPENFAIL)
   in *err (may be NULL). */
struct IOBTReq *btc_open(ULONG flags, BYTE *err);

/* CloseDevice, delete the request and its port. No request may be pending. */
void            btc_close(struct IOBTReq *io);

/* A second request on the same opener with its own reply port, for async use.
   NULL when out of memory. Free it with btc_free_clone(). */
struct IOBTReq *btc_clone(struct IOBTReq *io);
void            btc_free_clone(struct IOBTReq *io);

/* Clears the argument fields, sets command, io_Data and io_Length, DoIO().
   Returns io_Error. */
BYTE            btc_do(struct IOBTReq *io, UWORD cmd, APTR data, ULONG len);

/* English text for every IOERR_* and BTIOERR_* value (io_Error as stored:
   +BTIOERR_x or Exec's negative IOERR_x; -BTIOERR_x is accepted too); never NULL. */
const char *    btc_errtext(BYTE ioerr);

/* "00:11:22:33:44:55" <-> 6 bytes in display order. btc_straddr() accepts
   ':' or '-' separators and returns FALSE on bad input. */
void            btc_addrstr(const UBYTE a[6], char out[BTC_ADDRSTR_LEN]);
BOOL            btc_straddr(const char *s, UBYTE a[6]);

/* Texts for BTRUN_*, BTCTRL_*, BTKIND_* and BTSCAN_* values. */
const char *    btc_runstate(UBYTE state);
const char *    btc_ctrlstate(UBYTE state);
const char *    btc_kind(UBYTE kind);
const char *    btc_scan(UBYTE mode);

/* One-shot START options (see CfgStartOpts in src/device/cfg.h): writes
   ENV:BoingTooth/StartOptions for the next start of the stack. 'text' is the
   KEY=VALUE file contents; returns FALSE if the file cannot be written. */
BOOL            btc_write_start_opts(const char *text);

#endif /* BT_BTCLIENT_H */
