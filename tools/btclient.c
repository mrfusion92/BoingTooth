/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

/* Client helpers for boingtooth.device, see btclient.h. */

#include <exec/types.h>
#include <exec/memory.h>
#include <exec/ports.h>
#include <exec/io.h>
#include <dos/dos.h>
#include <proto/exec.h>
#include <proto/dos.h>

#include "btclient.h"
#include "config.h"

struct IOBTReq *btc_open(ULONG flags, BYTE *err)
{
    struct MsgPort *port;
    struct IOBTReq *io;
    BYTE e;

    port = CreateMsgPort();
    if (!port) {
        if (err) *err = IOERR_OPENFAIL;
        return NULL;
    }
    io = (struct IOBTReq *)CreateIORequest(port, sizeof(struct IOBTReq));
    if (!io) {
        DeleteMsgPort(port);
        if (err) *err = IOERR_OPENFAIL;
        return NULL;
    }
    if (OpenDevice(BOINGTOOTH_NAME, 0, (struct IORequest *)io, flags) != 0) {
        e = io->iobt_Req.io_Error ? io->iobt_Req.io_Error : IOERR_OPENFAIL;
        DeleteIORequest((struct IORequest *)io);
        DeleteMsgPort(port);
        if (err) *err = e;
        return NULL;
    }
    if (io->iobt_Req.io_Device->dd_Library.lib_Version < BOINGTOOTH_API_VERSION) {
        CloseDevice((struct IORequest *)io);
        DeleteIORequest((struct IORequest *)io);
        DeleteMsgPort(port);
        if (err) *err = IOERR_OPENFAIL;
        return NULL;
    }
    if (err) *err = 0;
    return io;
}

void btc_close(struct IOBTReq *io)
{
    struct MsgPort *port;

    if (!io)
        return;
    port = io->iobt_Req.io_Message.mn_ReplyPort;
    CloseDevice((struct IORequest *)io);
    DeleteIORequest((struct IORequest *)io);
    DeleteMsgPort(port);
}

struct IOBTReq *btc_clone(struct IOBTReq *io)
{
    struct MsgPort *port = CreateMsgPort();
    struct IOBTReq *c;

    if (!port)
        return NULL;
    c = (struct IOBTReq *)CreateIORequest(port, sizeof(struct IOBTReq));
    if (!c) {
        DeleteMsgPort(port);
        return NULL;
    }
    CopyMem(io, c, sizeof(struct IOBTReq));
    c->iobt_Req.io_Message.mn_ReplyPort = port;
    return c;
}

void btc_free_clone(struct IOBTReq *io)
{
    struct MsgPort *port;

    if (!io)
        return;
    port = io->iobt_Req.io_Message.mn_ReplyPort;
    DeleteIORequest((struct IORequest *)io);
    DeleteMsgPort(port);
}

BYTE btc_do(struct IOBTReq *io, UWORD cmd, APTR data, ULONG len)
{
    io->iobt_Req.io_Command = cmd;
    io->iobt_Req.io_Flags = 0;
    io->iobt_Req.io_Data = data;
    io->iobt_Req.io_Length = len;
    io->iobt_Req.io_Actual = 0;
    io->iobt_Req.io_Offset = 0;
    io->iobt_Addr[0] = io->iobt_Addr[1] = io->iobt_Addr[2] = 0;
    io->iobt_Addr[3] = io->iobt_Addr[4] = io->iobt_Addr[5] = 0;
    io->iobt_AddrType = 0;
    io->iobt_Arg1 = 0;
    io->iobt_Arg2 = 0;
    io->iobt_EventMask = 0;
    io->iobt_Handle = BT_NO_HANDLE;
    io->iobt_BTError = 0;
    DoIO((struct IORequest *)io);
    return io->iobt_Req.io_Error;
}

/*
 * io_Error is +BTIOERR_x (1..23) for the device's own errors and -1..-4 for
 * the Exec errors. A negative value from -1 to -4 is shown as the Exec error;
 * positive values are always BTIOERR_*. For the detailed error pass
 * -iobt_BTError (it holds -BTIOERR_x); other negative values are accepted as
 * -BTIOERR_x too.
 */
const char *btc_errtext(BYTE e)
{
    int v = e;

    if (v == 0)
        return "no error";
    if (v < 0 && v >= -4) {
        switch (v) {
        case IOERR_OPENFAIL:  return "cannot open the device";
        case IOERR_ABORTED:   return "aborted";
        case IOERR_NOCMD:     return "command not supported";
        default:              return "bad length";
        }
    }
    if (v < 0)
        v = -v;
    switch (v) {
    case BTIOERR_NOTREADY:     return "Bluetooth controller is not ready";
    case BTIOERR_NOMEM:        return "out of memory";
    case BTIOERR_BADHANDLE:    return "unknown handle";
    case BTIOERR_NOTFOUND:     return "device not found";
    case BTIOERR_BUSY:         return "operation already running";
    case BTIOERR_TIMEOUT:      return "timed out";
    case BTIOERR_REJECTED:     return "rejected by the remote device";
    case BTIOERR_AUTHFAIL:     return "authentication failed";
    case BTIOERR_NOTCONNECTED: return "not connected";
    case BTIOERR_CONNFAIL:     return "connection failed";
    case BTIOERR_UNSUPPORTED:  return "not supported";
    case BTIOERR_LIMIT:        return "limit reached";
    case BTIOERR_HWFAIL:       return "Bluetooth hardware does not respond";
    case BTIOERR_FIRMWARE:     return "firmware file missing or rejected";
    case BTIOERR_INUSE:        return "in use by other programs";
    case BTIOERR_BADPARAM:     return "invalid argument";
    case BTIOERR_OVERFLOW:     return "data lost";
    case BTIOERR_CANCELLED:    return "cancelled";
    case BTIOERR_NOTPAIRED:    return "device is not paired";
    case BTIOERR_PROTOCOL:     return "protocol error";
    case BTIOERR_STOPPED:      return "Bluetooth is stopped";
    case BTIOERR_INTERNAL:     return "internal error (see BoingTooth LOG)";
    case BTIOERR_FILE:         return "file error";
    default:                   return "unknown error";
    }
}

void btc_addrstr(const UBYTE a[6], char out[BTC_ADDRSTR_LEN])
{
    static const char hex[] = "0123456789ABCDEF";
    int i, n = 0;

    for (i = 0; i < 6; i++) {
        if (i)
            out[n++] = ':';
        out[n++] = hex[a[i] >> 4];
        out[n++] = hex[a[i] & 15];
    }
    out[n] = 0;
}

static int hexval(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

BOOL btc_straddr(const char *s, UBYTE a[6])
{
    UBYTE tmp[6];
    int i;

    for (i = 0; i < 6; i++) {
        int h = hexval(s[0]);
        int l = h < 0 ? -1 : hexval(s[1]);

        if (h < 0 || l < 0)
            return FALSE;
        tmp[i] = (UBYTE)(h * 16 + l);
        s += 2;
        if (i < 5) {
            if (*s != ':' && *s != '-')
                return FALSE;
            s++;
        }
    }
    if (*s)
        return FALSE;
    CopyMem(tmp, a, 6);
    return TRUE;
}

const char *btc_runstate(UBYTE s)
{
    switch (s) {
    case BTRUN_STOPPED:  return "stopped";
    case BTRUN_STARTING: return "starting";
    case BTRUN_RUNNING:  return "running";
    case BTRUN_STOPPING: return "stopping";
    case BTRUN_FAILED:   return "failed";
    default:             return "unknown";
    }
}

const char *btc_ctrlstate(UBYTE s)
{
    switch (s) {
    case BTCTRL_OFF:          return "off";
    case BTCTRL_INITIALIZING: return "initializing";
    case BTCTRL_WORKING:      return "working";
    case BTCTRL_HALTING:      return "halting";
    case BTCTRL_SLEEPING:     return "sleeping";
    case BTCTRL_ERROR:        return "error";
    default:                  return "unknown";
    }
}

const char *btc_kind(UBYTE k)
{
    switch (k) {
    case BTKIND_KEYBOARD:   return "keyboard";
    case BTKIND_MOUSE:      return "mouse";
    case BTKIND_COMBO:      return "keyboard+mouse";
    case BTKIND_GAMEPAD:    return "gamepad";
    case BTKIND_HEADPHONES: return "headphones";
    case BTKIND_HEADSET:    return "headset";
    case BTKIND_SPEAKER:    return "speaker";
    case BTKIND_SERIAL:     return "serial";
    case BTKIND_PHONE:      return "phone";
    case BTKIND_COMPUTER:   return "computer";
    default:                return "device";
    }
}

const char *btc_scan(UBYTE m)
{
    switch (m) {
    case BTSCAN_OFF:         return "off";
    case BTSCAN_CONNECTABLE: return "connectable";
    case BTSCAN_VISIBLE:     return "visible";
    default:                 return "unknown";
    }
}

BOOL btc_write_start_opts(const char *text)
{
    BPTR lock, fh;
    LONG len = 0;
    BOOL ok;

    while (text[len])
        len++;
    lock = Lock(BT_ENV_DIR, ACCESS_READ);
    if (lock)
        UnLock(lock);
    else if ((lock = CreateDir(BT_ENV_DIR)) != 0)
        UnLock(lock);
    fh = Open(BT_ENV_DIR "/" BT_START_OPTS_FILE, MODE_NEWFILE);
    if (!fh)
        return FALSE;
    ok = Write(fh, (APTR)text, len) == len;
    if (!Close(fh))
        ok = FALSE;
    return ok;
}
