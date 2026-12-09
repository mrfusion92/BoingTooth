/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef BT_ERRORS_H
#define BT_ERRORS_H

#include <exec/types.h>
#include <exec/errors.h>
#include <devices/boingtooth.h>

/*
 * Error codes used by every package. BTErr is a LONG: 0 is success, failures
 * are negative. The only codes are the BTERR_* list below (one per BTIOERR_*
 * of the public header), the Exec IOERR_* codes mapped into the BTERR_EXEC
 * range, and BTERR_HCI(status) for Bluetooth status codes. Packages use no
 * other names. io_Error and iobt_BTError follow the public header; the
 * mapping is err_to_ioerr().
 */

typedef LONG BTErr;

#define BT_OK              0

#define BTERR_NOTREADY     (-BTIOERR_NOTREADY)
#define BTERR_NOMEM        (-BTIOERR_NOMEM)
#define BTERR_BADHANDLE    (-BTIOERR_BADHANDLE)
#define BTERR_NOTFOUND     (-BTIOERR_NOTFOUND)
#define BTERR_BUSY         (-BTIOERR_BUSY)
#define BTERR_TIMEOUT      (-BTIOERR_TIMEOUT)
#define BTERR_REJECTED     (-BTIOERR_REJECTED)
#define BTERR_AUTHFAIL     (-BTIOERR_AUTHFAIL)
#define BTERR_NOTCONNECTED (-BTIOERR_NOTCONNECTED)
#define BTERR_CONNFAIL     (-BTIOERR_CONNFAIL)
#define BTERR_UNSUPPORTED  (-BTIOERR_UNSUPPORTED)
#define BTERR_LIMIT        (-BTIOERR_LIMIT)
#define BTERR_HWFAIL       (-BTIOERR_HWFAIL)
#define BTERR_FIRMWARE     (-BTIOERR_FIRMWARE)
#define BTERR_INUSE        (-BTIOERR_INUSE)
#define BTERR_BADPARAM     (-BTIOERR_BADPARAM)
#define BTERR_OVERFLOW     (-BTIOERR_OVERFLOW)
#define BTERR_CANCELLED    (-BTIOERR_CANCELLED)
#define BTERR_NOTPAIRED    (-BTIOERR_NOTPAIRED)
#define BTERR_PROTOCOL     (-BTIOERR_PROTOCOL)
#define BTERR_STOPPED      (-BTIOERR_STOPPED)
#define BTERR_INTERNAL     (-BTIOERR_INTERNAL)
#define BTERR_FILE         (-BTIOERR_FILE)

/* Exec errors: -0x80 + IOERR_x (-0x81 .. -0x85) */
#define BTERR_EXEC_BASE    (-0x80)
#define BTERR_OPENFAIL     (BTERR_EXEC_BASE + IOERR_OPENFAIL)
#define BTERR_ABORTED      (BTERR_EXEC_BASE + IOERR_ABORTED)
#define BTERR_NOCMD        (BTERR_EXEC_BASE + IOERR_NOCMD)
#define BTERR_BADLENGTH    (BTERR_EXEC_BASE + IOERR_BADLENGTH)
#define BTERR_BADADDRESS   (BTERR_EXEC_BASE + IOERR_BADADDRESS)
#define BTERR_IS_EXEC(e)   ((e) <= BTERR_EXEC_BASE + IOERR_OPENFAIL && \
                            (e) >= BTERR_EXEC_BASE + IOERR_BADADDRESS)

/* Bluetooth status code s (HCI, L2CAP, ... one byte, 1..255): -0x101 .. -0x1FF */
#define BTERR_HCI(status)  (BTERR_HCI_BASE - (LONG)(status))
#define BTERR_IS_HCI(e)    ((e) < BTERR_HCI_BASE && (e) >= BTERR_HCI_BASE - 0xFF)

/* 0 -> 0; -1..-23 -> -e; Exec range -> IOERR_x; HCI -> BTIOERR_* by the
   table in errors.c; anything else -> BTIOERR_INTERNAL. */
BYTE        err_to_ioerr(BTErr e);

/* 0 -> BT_OK, else BTERR_HCI(status). BTstack's ERROR_CODE_*, BTSTACK_* and
   L2CAP_* status values share the byte range. */
BTErr       err_from_status(UBYTE status);

/* Short constant name for logs ("NOTREADY", "HCI", ...); never NULL. */
const char *err_name(BTErr e);

#endif /* BT_ERRORS_H */
