/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

/*
 * C:BTObex device usage (P8 section 4): the opener (weak for SERVE, normal
 * for Shell commands), the request pool on one reply port, state watch with
 * GETINFO polling while the stack is stopped, the RFCSERVICE claim, the OPP
 * listener, outgoing connects and the paired-device helpers.
 *
 * Only the public API of boingtooth.device is used. Nothing here blocks except
 * short synchronous commands (GETINFO, RFCSERVICE, LISTPAIRED, RFCCLOSE) and,
 * for Shell commands, the one-time wait for the controller after the open.
 */

#include <exec/types.h>
#include <exec/memory.h>
#include <exec/io.h>
#include <exec/ports.h>
#include <dos/dos.h>
#include <proto/exec.h>
#include <proto/dos.h>

#include "obex.h"
#include "libc_min.h"

#define WORKING_WAIT_STEPS   180     /* Shell: 45 s in steps of 250 ms          */
#define WORKING_WAIT_TICKS   12      /* Delay() ticks per step                  */

static struct ObxReq *sync_req;      /* DoIO commands                           */
static UBYTE stack_alive;            /* bi_RunState == BTRUN_RUNNING            */

/* ---------------------------------------------------------------------- */
/* Request pool (P8 4.2)                                                    */
/* ---------------------------------------------------------------------- */

struct ObxReq *obx_req_new(struct IOBTReq *base, UBYTE kind, APTR owner)
{
    struct ObxReq *r;

    if (!obx_g.devport || !base)
        return NULL;
    r = (struct ObxReq *)CreateIORequest(obx_g.devport, sizeof(struct ObxReq));
    if (!r)
        return NULL;
    r->io.iobt_Req.io_Device = base->iobt_Req.io_Device;
    r->io.iobt_Req.io_Unit = base->iobt_Req.io_Unit;
    r->io.iobt_Private = base->iobt_Private;    /* the device finds the opener here */
    r->io.iobt_Handle = BT_NO_HANDLE;
    r->kind = kind;
    r->busy = 0;
    r->owner = owner;
    return r;
}

void obx_req_free(struct ObxReq *r)
{
    if (!r)
        return;
    if (r->busy) {
        AbortIO((struct IORequest *)r);
        WaitIO((struct IORequest *)r);
        r->busy = 0;
    }
    DeleteIORequest((struct IORequest *)r);
}

void obx_req_send(struct ObxReq *r)
{
    r->io.iobt_Req.io_Flags = 0;
    r->io.iobt_Req.io_Error = 0;
    r->busy = 1;
    SendIO((struct IORequest *)r);
}

void obx_req_abort(struct ObxReq *r)
{
    if (r && r->busy)
        AbortIO((struct IORequest *)r);
}

/* Clears every argument field, then sets the ones of the command. */
static void req_fill(struct ObxReq *r, UWORD cmd, APTR data, ULONG len,
                     ULONG a1, ULONG a2, UWORD handle)
{
    struct IOBTReq *io = &r->io;

    io->iobt_Req.io_Command = cmd;
    io->iobt_Req.io_Flags = 0;
    io->iobt_Req.io_Error = 0;
    io->iobt_Req.io_Data = data;
    io->iobt_Req.io_Length = len;
    io->iobt_Req.io_Actual = 0;
    io->iobt_Req.io_Offset = 0;
    memset(io->iobt_Addr, 0, 6);
    io->iobt_AddrType = BTADDR_CLASSIC;
    io->iobt_Handle = handle;
    io->iobt_Arg1 = a1;
    io->iobt_Arg2 = a2;
    io->iobt_EventMask = 0;
    io->iobt_BTError = 0;
}

static BYTE req_do(struct ObxReq *r, UWORD cmd, APTR data, ULONG len,
                   ULONG a1, ULONG a2, UWORD handle)
{
    req_fill(r, cmd, data, len, a1, a2, handle);
    DoIO((struct IORequest *)r);
    /* WaitIO() inside DoIO() may have taken the signal of replies that are
       still queued on the shared port: wake the loop once more. */
    if (obx_g.devport)
        Signal(FindTask(NULL), 1UL << obx_g.devport->mp_SigBit);
    return r->io.iobt_Req.io_Error;
}

BYTE obx_req_do(struct ObxReq *r, UWORD cmd, APTR data, ULONG len)
{
    return req_do(r, cmd, data, len, 0, 0, BT_NO_HANDLE);
}

ULONG obx_dev_sigmask(void)
{
    return obx_g.devport ? (1UL << obx_g.devport->mp_SigBit) : 0;
}

/* ---------------------------------------------------------------------- */
/* Small helpers                                                            */
/* ---------------------------------------------------------------------- */

static BOOL get_info(struct BTInfo *bi)
{
    if (!sync_req)
        return FALSE;
    memset(bi, 0, sizeof(*bi));
    return req_do(sync_req, BTCMD_GETINFO, bi, sizeof(*bi), 0, 0, BT_NO_HANDLE) == 0;
}

static void rfc_close_sync(UWORD handle)
{
    if (sync_req && handle != BT_NO_HANDLE)
        req_do(sync_req, BTCMD_RFCCLOSE, NULL, 0, 0, 0, handle);
}

/* Copies at most min(len - 1, srcmax) characters of src and terminates. */
static void copy_str(char *out, ULONG len, const char *src, ULONG srcmax)
{
    ULONG i = 0;

    if (!len)
        return;
    while (i + 1 < len && i < srcmax && src[i]) {
        out[i] = src[i];
        i++;
    }
    out[i] = 0;
}

/* TRUE while a server (incoming) session exists: the listener waits (X9). */
static BOOL server_alive(void)
{
    struct MinNode *n;

    for (n = obx_g.sessions.mlh_Head; n->mln_Succ; n = n->mln_Succ) {
        struct ObxSession *s = (struct ObxSession *)n;

        if (s->role == OBX_ROLE_SERVER && s->state != OBX_SS_DEAD)
            return TRUE;
    }
    return FALSE;
}

/* ---------------------------------------------------------------------- */
/* Paired devices (LISTPAIRED helpers)                                      */
/* ---------------------------------------------------------------------- */

/* Allocates and fills an array of BTDeviceInfo; returns the count, 0 (no
   array) or -1 on error. */
static LONG list_devices(ULONG lflags, struct BTDeviceInfo **out)
{
    ULONG cap = OBX_PAIRED_INITIAL;
    UWORD tries;

    *out = NULL;
    if (!sync_req)
        return -1;
    for (tries = 0; tries < 3; tries++) {
        struct BTDeviceInfo *buf;
        ULONG total, n;
        BYTE e;

        buf = (struct BTDeviceInfo *)AllocVec(cap * sizeof(struct BTDeviceInfo), MEMF_PUBLIC | MEMF_CLEAR);
        if (!buf)
            return -1;
        e = req_do(sync_req, BTCMD_LISTPAIRED, buf, cap * sizeof(struct BTDeviceInfo), lflags, 0, BT_NO_HANDLE);
        if (e) {
            FreeVec(buf);
            return -1;
        }
        total = sync_req->io.iobt_Arg2;
        if (total > cap) {              /* short buffer: ask again with room */
            FreeVec(buf);
            cap = total + 4;
            continue;
        }
        n = sync_req->io.iobt_Req.io_Actual / sizeof(struct BTDeviceInfo);
        if (n > total)
            n = total;
        if (n == 0) {
            FreeVec(buf);
            return 0;
        }
        *out = buf;
        return (LONG)n;
    }
    return -1;
}

LONG obx_dev_paired(struct BTDeviceInfo **out)
{
    return list_devices(BTLISTF_PAIRED, out);
}

/* alias, else name, else the address */
static void display_name(const struct BTDeviceInfo *d, char *out, ULONG len)
{
    if (d->bd_Config.dc_Alias[0]) {
        copy_str(out, len, d->bd_Config.dc_Alias, sizeof(d->bd_Config.dc_Alias));
    } else if (d->bd_Name[0]) {
        copy_str(out, len, d->bd_Name, sizeof(d->bd_Name));
    } else {
        char a[BTC_ADDRSTR_LEN];

        btc_addrstr(d->bd_Addr, a);
        copy_str(out, len, a, sizeof(a));
    }
}

static BOOL find_device(const UBYTE addr[6], ULONG lflags, struct BTDeviceInfo *found)
{
    struct BTDeviceInfo *list;
    LONG n, i;
    BOOL ok = FALSE;

    n = list_devices(lflags, &list);
    if (n <= 0)
        return FALSE;
    for (i = 0; i < n; i++) {
        if (list[i].bd_AddrType == BTADDR_CLASSIC && memcmp(list[i].bd_Addr, addr, 6) == 0) {
            CopyMem(&list[i], found, sizeof(struct BTDeviceInfo));
            ok = TRUE;
            break;
        }
    }
    FreeVec(list);
    return ok;
}

void obx_dev_peer_name(const UBYTE addr[6], char *name, ULONG len)
{
    struct BTDeviceInfo d;

    if (find_device(addr, BTLISTF_PAIRED | BTLISTF_CONNECTED, &d)) {
        display_name(&d, name, len);
    } else {
        char a[BTC_ADDRSTR_LEN];

        btc_addrstr(addr, a);
        copy_str(name, len, a, sizeof(a));
    }
}

BOOL obx_dev_trusted(const UBYTE addr[6], char *name, ULONG len)
{
    struct BTDeviceInfo d;

    if (find_device(addr, BTLISTF_PAIRED | BTLISTF_CONNECTED, &d)) {
        if (name)
            display_name(&d, name, len);
        return (d.bd_Flags & BTDF_TRUSTED) != 0;
    }
    if (name) {
        char a[BTC_ADDRSTR_LEN];

        btc_addrstr(addr, a);
        copy_str(name, len, a, sizeof(a));
    }
    return FALSE;
}

BOOL obx_dev_resolve(const char *to, UBYTE addr[6], char *name, ULONG len)
{
    struct BTDeviceInfo *list;
    LONG n, i, hits = 0, idx = -1, nexact = 0, exact = -1;

    if (btc_straddr(to, addr)) {
        obx_dev_peer_name(addr, name, len);
        return TRUE;
    }
    n = obx_dev_paired(&list);
    if (n < 0) {
        obx_say("BTObex: cannot read the list of paired devices\n");
        return FALSE;
    }
    for (i = 0; i < n; i++) {
        const struct BTDeviceInfo *d = &list[i];
        const char *alias = d->bd_Config.dc_Alias;
        const char *nm = d->bd_Name;
        BOOL ex, pre;

        if (d->bd_AddrType != BTADDR_CLASSIC)
            continue;
        ex = (alias[0] && obx_stricmp(alias, to) == 0) || (nm[0] && obx_stricmp(nm, to) == 0);
        pre = ex || (alias[0] && obx_stricmp_prefix(alias, to)) || (nm[0] && obx_stricmp_prefix(nm, to));
        if (ex) {
            nexact++;
            exact = i;
        }
        if (pre) {
            hits++;
            idx = i;
        }
    }
    if (nexact == 1) {              /* a full name wins over longer names that start with it */
        hits = 1;
        idx = exact;
    }
    if (hits == 0) {
        obx_say("BTObex: no paired device matches '%s'\n", to);
        if (n > 0)
            obx_say("       (BoingTooth INFO lists them; an address also works)\n");
        FreeVec(list);
        return FALSE;
    }
    if (hits > 1) {
        obx_say("BTObex: '%s' is ambiguous, it matches:\n", to);
        for (i = 0; i < n; i++) {
            const struct BTDeviceInfo *d = &list[i];
            char dn[OBX_PEER_MAX], a[BTC_ADDRSTR_LEN];

            if (d->bd_AddrType != BTADDR_CLASSIC)
                continue;
            if (!((d->bd_Config.dc_Alias[0] && obx_stricmp_prefix(d->bd_Config.dc_Alias, to)) ||
                  (d->bd_Name[0] && obx_stricmp_prefix(d->bd_Name, to))))
                continue;
            display_name(d, dn, sizeof(dn));
            btc_addrstr(d->bd_Addr, a);
            obx_say("  %s  (%s)\n", dn, a);
        }
        FreeVec(list);
        return FALSE;
    }
    CopyMem(list[idx].bd_Addr, addr, 6);
    display_name(&list[idx], name, len);
    FreeVec(list);
    return TRUE;
}

/* ---------------------------------------------------------------------- */
/* State watch (P8 4.1)                                                     */
/* ---------------------------------------------------------------------- */

static void event_post(void)
{
    struct ObxReq *r = obx_g.ev;

    memset(obx_g.evbuf, 0, OBX_EVENT_BUF * sizeof(struct BTEvent));
    req_fill(r, BTCMD_WAITEVENT, obx_g.evbuf, OBX_EVENT_BUF * sizeof(struct BTEvent), 0, 0, BT_NO_HANDLE);
    r->io.iobt_EventMask = BTEVM_STATE;
    obx_req_send(r);
}

/* WAITEVENT pending whenever the stack is alive (SERVE). Never called while
   the event buffer is being read. */
static void event_ensure(void)
{
    if (obx_g.serve && obx_g.ev && obx_g.evbuf && stack_alive && !obx_g.ev->busy)
        event_post();
}

void obx_dev_state(UBYTE run, UBYTE ctrl)
{
    BOOL up = (run == BTRUN_RUNNING && ctrl == BTCTRL_WORKING);

    stack_alive = (run == BTRUN_RUNNING);

    if (up) {
        BOOL was = obx_g.running;

        obx_g.running = 1;
        obx_timer_stop(&obx_g.poll_t);
        if (obx_g.stopped_msg) {
            obx_g.stopped_msg = 0;
            obx_log("Bluetooth running again\n");
        }
        if (!was)
            obx_dev_apply_prefs();      /* claim and listener */
        return;
    }

    if (obx_g.running) {
        obx_g.running = 0;
        obx_session_end_all(OBX_END_STOPPED);
        obx_listen_withdraw();
        obx_g.claimed = 0;              /* the stack forgot it, or re-claim on WORKING */
        obx_g.claim_busy = 0;
        obx_g.stopped_msg = 1;
        if (run == BTRUN_RUNNING)
            obx_log("Bluetooth controller is not working, waiting for it\n");
        else
            obx_log("Bluetooth stopped\n");
    } else if (run != BTRUN_RUNNING && !obx_g.stopped_msg && obx_g.serve) {
        obx_g.stopped_msg = 1;
    }

    if (!stack_alive) {
        /* No event can arrive while the stack is down: poll GETINFO. */
        if (obx_g.serve && !obx_g.poll_t.armed)
            obx_timer_set(&obx_g.poll_t, OBX_POLL_MS);
    } else {
        obx_timer_stop(&obx_g.poll_t);  /* WAITEVENT reports the controller coming back */
    }
}

void obx_dev_poll(APTR arg)
{
    struct BTInfo bi;

    (void)arg;
    if (get_info(&bi))
        obx_dev_state(bi.bi_RunState, bi.bi_CtrlState);
    else
        obx_dev_state(BTRUN_STOPPED, BTCTRL_OFF);
    event_ensure();
    if (obx_g.serve && !obx_g.poll_t.armed && (!stack_alive || !obx_g.ev || !obx_g.ev->busy))
        obx_timer_set(&obx_g.poll_t, OBX_POLL_MS);
}

/* A WAITEVENT came back. */
static void event_done(struct ObxReq *r)
{
    BYTE e = r->io.iobt_Req.io_Error;

    if (e == 0) {
        ULONG n = r->io.iobt_Req.io_Actual / sizeof(struct BTEvent), i;

        for (i = 0; i < n && i < OBX_EVENT_BUF; i++) {
            const struct BTEvent *ev = &obx_g.evbuf[i];

            if (ev->be_Type == BTEV_STATE)
                obx_dev_state(ev->be_U.State.RunState, ev->be_U.State.CtrlState);
        }
        event_ensure();
        return;
    }
    if (e == BTIOERR_STOPPED) {
        obx_dev_state(BTRUN_STOPPED, BTCTRL_OFF);
        return;
    }
    /* Anything else: say so, and let the poll look at the real state and
       post the request again. */
    obx_log("Bluetooth event request failed: %s\n", btc_errtext(e));
    obx_timer_set(&obx_g.poll_t, OBX_POLL_MS);
}

/* ---------------------------------------------------------------------- */
/* Claim and listener                                                       */
/* ---------------------------------------------------------------------- */

BTErr obx_dev_claim(BOOL on)
{
    BYTE e;

    if (!sync_req)
        return BTERR_INTERNAL;
    e = req_do(sync_req, BTCMD_RFCSERVICE, NULL, 0, BTRFC_SERVER_OPP, on ? 1 : 0, BT_NO_HANDLE);
    if (e == 0) {
        obx_g.claimed = on ? 1 : 0;
        obx_g.claim_busy = 0;
        return BT_OK;
    }
    if (on) {
        obx_g.claimed = 0;
        if (e == BTIOERR_INUSE) {
            if (!obx_g.claim_busy)
                obx_log("Another program receives files; BTObex does not receive\n");
            obx_g.claim_busy = 1;
        }
    }
    /* io_Error -> BTErr: BTIOERR_x (positive) -> -x, Exec IOERR_x -> exec range */
    return e > 0 ? -(BTErr)e : BTERR_EXEC_BASE + e;
}

void obx_dev_apply_prefs(void)
{
    BOOL want = obx_g.serve && obx_g.prefs.accept != OBX_ACC_NEVER;

    if (!obx_g.serve)
        return;
    if (!obx_g.running) {
        obx_g.listen.wanted = 0;
        return;
    }
    if (want) {
        if (!obx_g.claimed) {
            BTErr e = obx_dev_claim(TRUE);

            if (e != BT_OK && e != BTERR_INUSE)
                obx_log("Cannot receive files: %s\n",
                        btc_errtext((BYTE)(e > BTERR_EXEC_BASE ? -e : e - BTERR_EXEC_BASE)));
        }
        obx_g.listen.wanted = obx_g.claimed ? 1 : 0;
        if (obx_g.listen.wanted)
            obx_listen_post();
    } else {
        obx_g.listen.wanted = 0;
        obx_listen_withdraw();
        if (obx_g.claimed)
            obx_dev_claim(FALSE);
    }
}

void obx_listen_post(void)
{
    struct ObxListen *l = &obx_g.listen;
    struct ObxReq *r;

    if (!obx_g.serve || !obx_g.running || !l->wanted || !obx_g.base)
        return;
    if (obx_g.relisten_t.armed)
        return;                         /* a failed listener is retried by the timer only */
    l->blocked = server_alive() ? 1 : 0;
    if (l->blocked)
        return;                         /* one incoming session at a time (X9) */
    if (l->req && l->req->busy)
        return;
    if (!l->req)
        l->req = obx_req_new(obx_g.base, OBX_RQ_LISTEN, l);
    r = l->req;
    if (!r) {
        obx_timer_set(&obx_g.relisten_t, OBX_RELISTEN_MS);
        return;
    }
    memset(&l->ro, 0, sizeof(l->ro));
    l->ro.ro_Version = BTRFC_OPEN_VERSION;
    l->ro.ro_Flags = BTRFCF_LISTEN | BTRFCF_SERVER | BTRFCF_ANYADDR;
    l->ro.ro_Channel = BTRFC_SERVER_OPP;
    l->ro.ro_RxBufSize = OBX_RX_RING;
    l->ro.ro_Timeout = 0;
    l->ro.ro_Deadline = 0;
    req_fill(r, BTCMD_RFCOPEN, &l->ro, sizeof(l->ro), 0, 0, BT_NO_HANDLE);
    obx_req_send(r);
    l->posted = 1;
}

void obx_listen_withdraw(void)
{
    struct ObxListen *l = &obx_g.listen;
    struct ObxReq *r = l->req;

    obx_timer_stop(&obx_g.relisten_t);
    if (!r || !r->busy) {
        l->posted = 0;
        return;
    }
    AbortIO((struct IORequest *)r);
    WaitIO((struct IORequest *)r);
    r->busy = 0;
    l->posted = 0;
    /* The remote may have connected just before the abort: close that channel. */
    if (r->io.iobt_Req.io_Error == 0)
        rfc_close_sync(r->io.iobt_Handle);
}

void obx_listen_done(struct ObxReq *r)
{
    struct ObxListen *l = &obx_g.listen;
    BYTE e = r->io.iobt_Req.io_Error;

    l->posted = 0;
    if (e == 0) {
        UWORD handle = r->io.iobt_Handle;
        UBYTE addr[6];
        struct ObxSession *s;

        CopyMem(r->io.iobt_Addr, addr, 6);
        s = obx_session_new(OBX_ROLE_SERVER, handle, addr);
        if (s)
            l->blocked = 1;             /* no new listener until it ends (X9) */
        /* else: obx_session_new() closed the handle and posted the listener again */
        return;
    }
    if (e == BTIOERR_STOPPED) {
        obx_dev_state(BTRUN_STOPPED, BTCTRL_OFF);
        return;
    }
    if (e == IOERR_ABORTED && (!l->wanted || !obx_g.running))
        return;
    obx_log("Cannot listen for incoming files: %s\n", btc_errtext(e));
    obx_timer_set(&obx_g.relisten_t, OBX_RELISTEN_MS);
}

static void relisten_cb(APTR arg)
{
    (void)arg;
    obx_listen_post();
}

/* ---------------------------------------------------------------------- */
/* Outgoing connect                                                         */
/* ---------------------------------------------------------------------- */

BTErr obx_dev_connect(const UBYTE addr[6], struct ObxSession *s)
{
    struct ObxReq *r;

    if (!obx_g.base || !obx_g.devport)
        return BTERR_NOTREADY;
    if (!s->open)
        s->open = obx_req_new(obx_g.base, OBX_RQ_OPEN, s);
    r = s->open;
    if (!r)
        return BTERR_NOMEM;
    if (r->busy)
        return BTERR_BUSY;
    memset(&s->ro, 0, sizeof(s->ro));
    s->ro.ro_Version = BTRFC_OPEN_VERSION;
    s->ro.ro_Flags = 0;
    s->ro.ro_Channel = 0;               /* SDP lookup of the OPP record */
    s->ro.ro_Uuid16 = OBX_UUID16_OPP;
    s->ro.ro_RxBufSize = OBX_RX_RING;
    s->ro.ro_Timeout = OBX_CONNECT_MS;
    s->ro.ro_Deadline = 0;
    req_fill(r, BTCMD_RFCOPEN, &s->ro, sizeof(s->ro), 0, 0, BT_NO_HANDLE);
    CopyMem((APTR)addr, r->io.iobt_Addr, 6);
    r->owner = s;
    obx_req_send(r);
    return BT_OK;
}

/* ---------------------------------------------------------------------- */
/* Dispatch                                                                 */
/* ---------------------------------------------------------------------- */

void obx_dev_dispatch(void)
{
    struct ObxReq *r;

    if (!obx_g.devport)
        return;
    while ((r = (struct ObxReq *)GetMsg(obx_g.devport)) != NULL) {
        r->busy = 0;
        /* r may be freed by the handler: not touched afterwards. */
        switch (r->kind) {
        case OBX_RQ_EVENT:
            event_done(r);
            break;
        case OBX_RQ_LISTEN:
            obx_listen_done(r);
            break;
        case OBX_RQ_OPEN:
        case OBX_RQ_READ:
        case OBX_RQ_WRITE:
        case OBX_RQ_CLOSE:
            obx_session_reply(r);
            break;
        default:
            break;
        }
    }
    /* A session that ended during this pass frees the listener (X9). */
    obx_listen_post();
}

/* ---------------------------------------------------------------------- */
/* Init / exit                                                              */
/* ---------------------------------------------------------------------- */

/* Shell commands: the stack was started by the open; wait until the
   controller works. */
static BOOL wait_working(void)
{
    struct BTInfo bi;
    UWORD i;

    for (i = 0; i < WORKING_WAIT_STEPS; i++) {
        if (!get_info(&bi)) {
            obx_say("BTObex: cannot read the Bluetooth state\n");
            return FALSE;
        }
        if (bi.bi_RunState == BTRUN_RUNNING && bi.bi_CtrlState == BTCTRL_WORKING)
            return TRUE;
        if (bi.bi_RunState == BTRUN_FAILED || bi.bi_CtrlState == BTCTRL_ERROR) {
            obx_say("BTObex: the Bluetooth controller failed (see BoingTooth LOG)\n");
            return FALSE;
        }
        if (SetSignal(0, 0) & SIGBREAKF_CTRL_C) {
            obx_say("BTObex: ***Break\n");
            return FALSE;
        }
        Delay(WORKING_WAIT_TICKS);
    }
    obx_say("BTObex: the Bluetooth controller is not ready\n");
    return FALSE;
}

BOOL obx_dev_init(BOOL serve)
{
    BYTE err = 0;

    obx_g.serve = serve ? 1 : 0;
    obx_g.running = 0;
    obx_g.claimed = 0;
    obx_g.claim_busy = 0;
    stack_alive = 0;
    obx_timer_init(&obx_g.poll_t, obx_dev_poll, NULL);
    obx_timer_init(&obx_g.relisten_t, relisten_cb, NULL);

    obx_g.devport = CreateMsgPort();
    if (!obx_g.devport) {
        obx_say("BTObex: out of memory\n");
        return FALSE;
    }
    obx_g.base = btc_open(serve ? BTOPF_WEAK : 0, &err);
    if (!obx_g.base) {
        obx_say("BTObex: boingtooth.device %ld or newer needed (%s)\n",
                (LONG)BOINGTOOTH_API_VERSION, btc_errtext(err));
        goto fail;
    }
    sync_req = obx_req_new(obx_g.base, OBX_RQ_SYNC, NULL);
    if (!sync_req) {
        obx_say("BTObex: out of memory\n");
        goto fail;
    }

    if (serve) {
        struct BTInfo bi;

        obx_g.evbuf = (struct BTEvent *)AllocVec(OBX_EVENT_BUF * sizeof(struct BTEvent), MEMF_PUBLIC | MEMF_CLEAR);
        obx_g.ev = obx_req_new(obx_g.base, OBX_RQ_EVENT, NULL);
        if (!obx_g.evbuf || !obx_g.ev) {
            obx_say("BTObex: out of memory\n");
            goto fail;
        }
        if (get_info(&bi))
            obx_dev_state(bi.bi_RunState, bi.bi_CtrlState);
        else
            obx_dev_state(BTRUN_STOPPED, BTCTRL_OFF);
        if (!obx_g.running) {
            obx_g.stopped_msg = 1;
            obx_log("Bluetooth is not running; waiting for it to start\n");
        }
        event_ensure();
    } else {
        if (!wait_working())
            goto fail;
        obx_g.running = 1;
        stack_alive = 1;
    }
    return TRUE;

fail:
    obx_dev_exit();
    return FALSE;
}

void obx_dev_exit(void)
{
    obx_timer_stop(&obx_g.poll_t);
    obx_timer_stop(&obx_g.relisten_t);
    if (obx_g.devport) {
        UWORD i;

        obx_g.listen.wanted = 0;        /* nothing re-posts the listener from here on */
        obx_session_end_all(OBX_END_STOPPED);
        obx_listen_withdraw();
        /* An ended session is freed when its last request (RFCCLOSE) is back:
           wait for that before the opener and the port go (at most 5 s). */
        for (i = 0; i < 250 && obx_g.sessions.mlh_Head->mln_Succ; i++) {
            obx_dev_dispatch();
            if (!obx_g.sessions.mlh_Head->mln_Succ)
                break;
            Delay(1);
        }
        if (obx_g.claimed && obx_g.running)
            obx_dev_claim(FALSE);
        obx_g.claimed = 0;
        obx_g.listen.wanted = 0;
        obx_req_free(obx_g.listen.req);
        obx_g.listen.req = NULL;
        obx_g.listen.posted = 0;
        obx_req_free(obx_g.ev);
        obx_g.ev = NULL;
        if (obx_g.evbuf) {
            FreeVec(obx_g.evbuf);
            obx_g.evbuf = NULL;
        }
        obx_req_free(sync_req);
        sync_req = NULL;
    }
    if (obx_g.base) {
        btc_close(obx_g.base);
        obx_g.base = NULL;
    }
    if (obx_g.devport) {
        DeleteMsgPort(obx_g.devport);
        obx_g.devport = NULL;
    }
    obx_g.running = 0;
    stack_alive = 0;
}
