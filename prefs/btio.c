/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

/*
 * Communication with boingtooth.device: four requests on one opener.
 *   evReq   always-pending WAITEVENT
 *   inqReq  INQUIRY
 *   longReq one long operation at a time (PAIR, CONNECT, DISCONNECT, UNPAIR, POWER)
 *   cmdReq  short synchronous commands (DoIO)
 */

#include <exec/types.h>
#include <exec/memory.h>
#include <proto/exec.h>

#include "prefs.h"
#include "libc_min.h"

#define EV_BATCH   8
#define LIST_START 16

static struct IOBTReq *cmdReq, *evReq, *inqReq, *longReq;
static struct BTEvent  evbuf[EV_BATCH];
static BOOL ev_pending, inq_pending, long_pending;
static UWORD long_cmd;
static struct BTDeviceInfo *listbuf;
static ULONG listcap;

static void prep(struct IOBTReq *io, UWORD cmd, APTR data, ULONG len)
{
    io->iobt_Req.io_Command = cmd;
    io->iobt_Req.io_Flags = 0;
    io->iobt_Req.io_Data = data;
    io->iobt_Req.io_Length = len;
    io->iobt_Req.io_Actual = 0;
    io->iobt_Req.io_Offset = 0;
    memset(io->iobt_Addr, 0, 6);
    io->iobt_AddrType = 0;
    io->iobt_Arg1 = 0;
    io->iobt_Arg2 = 0;
    io->iobt_EventMask = 0;
    io->iobt_Handle = BT_NO_HANDLE;
    io->iobt_BTError = 0;
}

static void send_events(void)
{
    prep(evReq, BTCMD_WAITEVENT, evbuf, sizeof(evbuf));
    evReq->iobt_EventMask = BTEVM_STATE | BTEVM_DISCOVERY | BTEVM_DEVICE |
                            BTEVM_PAIRING | BTEVM_PAD | BTEVM_AUDIO | BTEVM_ERROR;
    SendIO((struct IORequest *)evReq);
    ev_pending = TRUE;
}

BOOL bio_open(void)
{
    BYTE err;

    cmdReq = btc_open(0, &err);
    if (!cmdReq) {
        gui_message(btc_errtext(err));
        return FALSE;
    }
    evReq = btc_clone(cmdReq);
    inqReq = btc_clone(cmdReq);
    longReq = btc_clone(cmdReq);
    if (!evReq || !inqReq || !longReq) {
        bio_close();
        return FALSE;
    }
    send_events();
    return TRUE;
}

static void abort_wait(struct IOBTReq *io, BOOL *pending)
{
    if (*pending) {
        AbortIO((struct IORequest *)io);
        WaitIO((struct IORequest *)io);
        *pending = FALSE;
    }
}

void bio_close(void)
{
    abort_wait(evReq, &ev_pending);
    abort_wait(inqReq, &inq_pending);
    abort_wait(longReq, &long_pending);
    if (evReq)  { btc_free_clone(evReq);  evReq = NULL; }
    if (inqReq) { btc_free_clone(inqReq); inqReq = NULL; }
    if (longReq){ btc_free_clone(longReq); longReq = NULL; }
    if (cmdReq) { btc_close(cmdReq); cmdReq = NULL; }
    if (listbuf) {
        FreeVec(listbuf);
        listbuf = NULL;
        listcap = 0;
    }
}

static ULONG port_mask(struct IOBTReq *io)
{
    return io ? 1UL << io->iobt_Req.io_Message.mn_ReplyPort->mp_SigBit : 0;
}

ULONG bio_sigmask(void)
{
    return port_mask(evReq) | port_mask(inqReq) | port_mask(longReq);
}

void bio_handle(void)
{
    struct IOBTReq *io;

    if (!evReq)
        return;
    while ((io = (struct IOBTReq *)GetMsg(evReq->iobt_Req.io_Message.mn_ReplyPort)) != NULL) {
        ULONG n, i;
        BYTE err = io->iobt_Req.io_Error;

        ev_pending = FALSE;
        if (err) {
            if (err != IOERR_ABORTED)
                gui_message(btc_errtext(err));
            continue;              /* the device stopped or went away: do not spin */
        }
        n = io->iobt_Req.io_Actual / sizeof(struct BTEvent);
        for (i = 0; i < n; i++)
            gui_on_event(&evbuf[i]);
        if (evReq)
            send_events();
    }
    while ((io = (struct IOBTReq *)GetMsg(inqReq->iobt_Req.io_Message.mn_ReplyPort)) != NULL) {
        inq_pending = FALSE;
        gui_on_search_done((LONG)io->iobt_Req.io_Actual, io->iobt_Req.io_Error);
    }
    while ((io = (struct IOBTReq *)GetMsg(longReq->iobt_Req.io_Message.mn_ReplyPort)) != NULL) {
        long_pending = FALSE;
        gui_on_long_done(long_cmd, io->iobt_Req.io_Error);
    }
}

BOOL bio_search(BOOL on)
{
    if (on) {
        if (inq_pending)
            return FALSE;
        prep(inqReq, BTCMD_INQUIRY, NULL, 0);
        inqReq->iobt_Arg1 = 10;
        inqReq->iobt_Arg2 = BTINQF_ALL;
        SendIO((struct IORequest *)inqReq);
        inq_pending = TRUE;
        return TRUE;
    }
    if (!inq_pending)
        return TRUE;
    prep(cmdReq, BTCMD_CANCELINQUIRY, NULL, 0);
    DoIO((struct IORequest *)cmdReq);
    return cmdReq->iobt_Req.io_Error == 0;
}

BOOL bio_searching(void)
{
    return inq_pending;
}

BOOL bio_long(UWORD cmd, const UBYTE addr[6], UBYTE type, ULONG arg)
{
    if (long_pending)
        return FALSE;
    prep(longReq, cmd, NULL, 0);
    if (addr)
        memcpy(longReq->iobt_Addr, addr, 6);
    longReq->iobt_AddrType = type;
    longReq->iobt_Arg1 = arg;
    if (cmd == BTCMD_POWER)
        longReq->iobt_Req.io_Length = arg;      /* POWER takes 0/1 in io_Length */
    long_cmd = cmd;
    SendIO((struct IORequest *)longReq);
    long_pending = TRUE;
    return TRUE;
}

BOOL bio_long_busy(void)
{
    return long_pending;
}

void bio_long_abort(void)
{
    if (long_pending)
        AbortIO((struct IORequest *)longReq);
}

BYTE bio_pairreply(const UBYTE addr[6], ULONG accept, ULONG passkey,
                   const char *pin, ULONG request_id)
{
    prep(cmdReq, BTCMD_PAIRREPLY, (APTR)pin, pin ? strlen((const char *)pin) : 0);
    memcpy(cmdReq->iobt_Addr, addr, 6);
    cmdReq->iobt_Arg1 = accept;
    cmdReq->iobt_Arg2 = passkey;
    cmdReq->iobt_Req.io_Offset = request_id;
    DoIO((struct IORequest *)cmdReq);
    return cmdReq->iobt_Req.io_Error;
}

BYTE bio_list(void)
{
    for (;;) {
        ULONG total;

        if (!listbuf) {
            listcap = listcap ? listcap : LIST_START;
            listbuf = AllocVec(listcap * sizeof(*listbuf), MEMF_PUBLIC | MEMF_CLEAR);
            if (!listbuf)
                return BTIOERR_NOMEM;
        }
        prep(cmdReq, BTCMD_LISTPAIRED, listbuf, listcap * sizeof(*listbuf));
        cmdReq->iobt_Arg1 = BTLISTF_PAIRED | BTLISTF_CONNECTED;
        DoIO((struct IORequest *)cmdReq);
        if (cmdReq->iobt_Req.io_Error)
            return cmdReq->iobt_Req.io_Error;
        total = cmdReq->iobt_Arg2;
        if (total > listcap) {
            FreeVec(listbuf);
            listbuf = NULL;
            listcap = total + 4;
            continue;
        }
        dl_update_from_list(listbuf, cmdReq->iobt_Req.io_Actual / sizeof(*listbuf));
        return 0;
    }
}

BYTE bio_getinfo(struct BTInfo *info)
{
    return btc_do(cmdReq, BTCMD_GETINFO, info, sizeof(*info));
}

BYTE bio_getconfig(struct BTConfig *cfg, ULONG which)
{
    prep(cmdReq, BTCMD_GETCONFIG, cfg, sizeof(*cfg));
    cmdReq->iobt_Arg1 = which;
    DoIO((struct IORequest *)cmdReq);
    return cmdReq->iobt_Req.io_Error;
}

BYTE bio_setconfig(const struct BTConfig *cfg, ULONG flags)
{
    prep(cmdReq, BTCMD_SETCONFIG, (APTR)cfg, sizeof(*cfg));
    cmdReq->iobt_Arg1 = flags;
    DoIO((struct IORequest *)cmdReq);
    return cmdReq->iobt_Req.io_Error;
}

BYTE bio_setscan(UBYTE mode, ULONG timeout_s)
{
    prep(cmdReq, BTCMD_SETSCAN, NULL, mode);
    cmdReq->iobt_Arg1 = timeout_s;
    DoIO((struct IORequest *)cmdReq);
    return cmdReq->iobt_Req.io_Error;
}

BYTE bio_volume(const UBYTE addr[6], ULONG op, UBYTE *vol)
{
    prep(cmdReq, BTCMD_VOLUME, NULL, 0);
    memcpy(cmdReq->iobt_Addr, addr, 6);
    cmdReq->iobt_Arg1 = op;
    cmdReq->iobt_Arg2 = *vol;
    DoIO((struct IORequest *)cmdReq);
    if (cmdReq->iobt_Req.io_Error == 0)
        *vol = (UBYTE)cmdReq->iobt_Arg2;
    return cmdReq->iobt_Req.io_Error;
}

BYTE bio_setdevconfig(const UBYTE addr[6], UBYTE type, const struct BTDeviceConfig *dc)
{
    prep(cmdReq, BTCMD_SETDEVICECONFIG, (APTR)dc, sizeof(*dc));
    memcpy(cmdReq->iobt_Addr, addr, 6);
    cmdReq->iobt_AddrType = type;
    DoIO((struct IORequest *)cmdReq);
    return cmdReq->iobt_Req.io_Error;
}
