/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

/*
 * C:BTObex OBEX Object Push (P8 section 7): the OPP server (objects pushed
 * to us by phones and PCs) and the OPP client (ObxJob: files pushed to a
 * device over one session), plus the Workbench job queue helper.
 *
 * Server notes:
 *  - The Body of the first PUT packet of an object arrives (through
 *    ops->body) before the accept decision, which is taken when the whole
 *    packet is parsed: it is kept in x->pending and written when the file is
 *    created.
 *  - The object ends with the final bit of the PUT (an empty End-of-Body is
 *    not reported by the parser). A final PUT with no Body and no Length that
 *    starts an object is a delete request: Forbidden.
 *  - After obx_progress_done() the progress object belongs to the UI.
 *
 * Client notes:
 *  - Body bytes are read from the file straight into the output buffer, so a
 *    packet is filled up to min(OBX_MAX_PACKET, peer_max).
 *  - A read error in the middle of a file sends an ABORT for that file only
 *    (req_opcode ABORT) and the job goes on with the next file.
 *  - x->pad is "the last packet of this file was sent".
 */

#include <exec/types.h>
#include <exec/memory.h>
#include <dos/dos.h>
#include <dos/dosextens.h>
#include <proto/exec.h>
#include <proto/dos.h>

#include "obex.h"
#include "libc_min.h"

#define X_LAST(x)   ((x)->pad)

#define PROGRESS_TICKS_WIN    ((OBX_PROGRESS_MS * 50 + 999) / 1000)
#define PROGRESS_TICKS_SHELL  ((OBX_SHELL_PROGRESS_MS * 50 + 999) / 1000)

#define S_ALIVE(s)  ((s)->state < OBX_SS_CLOSING)

/* ---------------------------------------------------------------------- */
/* Transfer object                                                          */
/* ---------------------------------------------------------------------- */

BOOL obx_xfer_progress_due(struct ObxXfer *x)
{
    ULONG now = obx_ticks();
    ULONG interval = x->pw ? PROGRESS_TICKS_WIN : PROGRESS_TICKS_SHELL;

    if (x->last_update && now - x->last_update < interval)
        return FALSE;
    x->last_update = now;
    return TRUE;
}

static struct ObxXfer *xfer_new(struct ObxSession *s, UBYTE dirn)
{
    struct ObxXfer *x = (struct ObxXfer *)AllocVec(sizeof(*x), MEMF_PUBLIC | MEMF_CLEAR);

    if (!x)
        return NULL;
    x->dirn = dirn;
    s->xfer = x;
    return x;
}

/* Progress window / line: done. The object is the UI's afterwards. */
static void xfer_progress_done(struct ObxXfer *x, BOOL ok, const char *text)
{
    if (x->pw) {
        obx_progress_done(x->pw, ok, text);
        x->pw = NULL;
    }
}

/* Drops the transfer: .part file deleted (incoming), source closed (outgoing). */
static void xfer_free(struct ObxSession *s)
{
    struct ObxXfer *x = s->xfer;

    if (!x)
        return;
    s->xfer = NULL;
    xfer_progress_done(x, FALSE, "Cancelled");
    if (x->dirn == OBX_DIR_IN) {
        obx_fs_discard(x);
    } else if (x->fh) {
        Close(x->fh);
        x->fh = 0;
    }
    if (x->fbuf)
        FreeVec(x->fbuf);
    if (x->pending)
        FreeVec(x->pending);
    FreeVec(x);
}

/* ---------------------------------------------------------------------- */
/* Server (7.1)                                                             */
/* ---------------------------------------------------------------------- */

static const char *fail_text(UBYTE code)
{
    return code == OBEX_RESP_ENTITY_TOO_LARGE ? "Not enough disk space or too large" :
                                                "File error";
}

/* The object is refused or failed before / while receiving: log, drop, answer. */
static void srv_reject(struct ObxSession *s, UBYTE code, const char *why)
{
    struct ObxXfer *x = s->xfer;

    if (x)
        obx_log("Refused '%s' from %s: %s", x->name[0] ? x->name : "object", s->peer, why);
    xfer_free(s);
    obx_srv_respond(s, code);
}

/* A write error (or pending overflow) recorded in the transfer. */
static void srv_failed(struct ObxSession *s, struct ObxXfer *x)
{
    UBYTE code = x->fail_code ? x->fail_code : OBX_RESP_INTERNAL_ERROR;

    if (x->accepted)
        obx_log("Receiving '%s' from %s failed: %s", x->name, s->peer, fail_text(code));
    xfer_free(s);
    obx_srv_respond(s, code);
}

static void srv_finish(struct ObxSession *s, struct ObxXfer *x)
{
    UBYTE rc = obx_fs_finish(x);

    if (rc == OBEX_RESP_SUCCESS) {
        obx_log("Received '%s' (%lu bytes) from %s", obx_file_part(x->path), x->done, s->peer);
        xfer_progress_done(x, TRUE, "Done");
        xfer_free(s);
        obx_srv_respond(s, OBEX_RESP_SUCCESS);
    } else {
        obx_log("Receiving '%s' from %s failed: %s", x->name, s->peer, fail_text(rc));
        xfer_progress_done(x, FALSE, fail_text(rc));
        xfer_free(s);
        obx_srv_respond(s, rc);
    }
}

/* The object is accepted: create the file, write what was held, answer. */
static void srv_accept(struct ObxSession *s, struct ObxXfer *x)
{
    UBYTE rc = obx_fs_create(x, obx_fs_inbox(), x->name);

    if (rc != OBEX_RESP_SUCCESS) {
        obx_log("Cannot receive '%s' from %s: %s", x->name, s->peer, fail_text(rc));
        xfer_free(s);
        obx_srv_respond(s, rc);
        return;
    }
    x->accepted = 1;
    if (x->asked || obx_g.prefs.progress)
        x->pw = obx_progress_open(s, OBX_DIR_IN, x->name);
    if (x->pending_len) {
        rc = obx_fs_write(x, x->pending, x->pending_len);
        x->done += x->pending_len;
        x->pending_len = 0;
        FreeVec(x->pending);
        x->pending = NULL;
        if (rc != OBEX_RESP_SUCCESS) {
            x->fail_code = rc;
            srv_failed(s, x);
            return;
        }
    }
    if (x->pw)
        obx_progress_update(x->pw, x->done, x->total);
    if (s->final)
        srv_finish(s, x);
    else
        obx_srv_respond(s, OBEX_RESP_CONTINUE);
}

/* The accept requester answered (also called with FALSE on its timeout). */
void obx_opp_answer(struct ObxSession *s, BOOL accept)
{
    struct ObxXfer *x = s->xfer;

    if (!x || !s->held || !S_ALIVE(s) || x->accepted)
        return;
    if (accept)
        srv_accept(s, x);
    else
        srv_reject(s, OBEX_RESP_FORBIDDEN, "declined by the user");
}

/* Decision for the first PUT packet of an object. */
static void srv_first(struct ObxSession *s, struct ObxXfer *x)
{
    const struct ObxHeaders *h = &s->hdr;
    char nm[OBX_PEER_MAX];
    BOOL ask;

    if (s->final && !h->has_body && !h->has_length && x->pending_len == 0) {
        srv_reject(s, OBEX_RESP_FORBIDDEN, "delete request");
        return;
    }
    obx_name_sanitise(h->has_name ? h->name : "", x->name, sizeof(x->name),
                      h->has_type ? h->type : NULL);
    x->total = h->has_length ? h->length : 0;
    if (h->has_time) {
        x->date = h->time;
        x->has_date = 1;
    }

    if (!obx_g.inbox_ok && !obx_fs_check_inbox()) {
        if (!obx_g.inbox_warned) {
            obx_g.inbox_warned = 1;
            obx_ui_error("The inbox '%s' cannot be used.\nReceived files are refused.",
                         obx_fs_inbox());
        }
        srv_reject(s, OBX_RESP_SERVICE_UNAVAILABLE, "inbox unusable");
        return;
    }
    if (h->has_length) {
        if (obx_g.prefs.maxsize && h->length > obx_g.prefs.maxsize) {
            srv_reject(s, OBEX_RESP_ENTITY_TOO_LARGE, "larger than the maximum size");
            return;
        }
        if (!obx_fs_free_ok(obx_fs_inbox(), h->length)) {
            srv_reject(s, OBEX_RESP_ENTITY_TOO_LARGE, "not enough free space");
            return;
        }
    }

    switch (obx_g.prefs.accept) {
    case OBX_ACC_ALL:
        ask = FALSE;
        break;
    case OBX_ACC_TRUSTED:
        ask = !obx_dev_trusted(s->addr, nm, sizeof(nm));
        break;
    case OBX_ACC_NEVER:
        srv_reject(s, OBEX_RESP_FORBIDDEN, "receiving is off");
        return;
    default:                              /* OBX_ACC_ASK */
        ask = TRUE;
        break;
    }

    if (!ask) {
        srv_accept(s, x);
        return;
    }
    x->asked = 1;
    s->held = 1;                          /* the next request is not read yet */
    if (!obx_ui_ask(s)) {
        s->held = 0;
        srv_reject(s, OBEX_RESP_FORBIDDEN, "no requester");
    }
}

static void srv_put(struct ObxSession *s)
{
    struct ObxXfer *x = s->xfer;

    if (!x)
        x = xfer_new(s, OBX_DIR_IN);
    if (!x) {
        obx_srv_respond(s, OBX_RESP_INTERNAL_ERROR);
        return;
    }
    if (x->failed) {
        srv_failed(s, x);
        return;
    }
    if (!x->accepted) {
        srv_first(s, x);
        return;
    }
    if (x->cancel) {                      /* Cancel in the progress window */
        obx_log("Receiving '%s' from %s cancelled", x->name, s->peer);
        xfer_free(s);
        obx_srv_respond(s, OBEX_RESP_FORBIDDEN);
        obx_session_end(s, OBX_END_ABORTED);
        return;
    }
    if (s->final)
        srv_finish(s, x);
    else
        obx_srv_respond(s, OBEX_RESP_CONTINUE);
}

static void srv_get(struct ObxSession *s)
{
    obx_srv_respond(s, OBEX_RESP_NOT_FOUND);   /* no default object to pull */
}

static void srv_abort(struct ObxSession *s)
{
    struct ObxXfer *x = s->xfer;

    if (x) {
        obx_log("Receiving '%s' from %s cancelled by the other device",
                x->name[0] ? x->name : "object", s->peer);
        xfer_free(s);
    }
}

static BOOL srv_body(struct ObxSession *s, const UBYTE *data, UWORD len, BOOL end)
{
    struct ObxXfer *x = s->xfer;

    (void)end;                            /* the object ends with the final bit */
    if (!x)
        x = xfer_new(s, OBX_DIR_IN);
    if (!x)
        return FALSE;                     /* srv_put answers Internal Error */
    if (x->failed)
        return FALSE;
    if (x->accepted) {
        UBYTE rc;

        if (obx_g.prefs.maxsize && x->done + len > obx_g.prefs.maxsize) {
            x->failed = 1;
            x->fail_code = OBEX_RESP_ENTITY_TOO_LARGE;
            return FALSE;
        }
        rc = obx_fs_write(x, data, len);
        if (rc != OBEX_RESP_SUCCESS) {
            x->failed = 1;
            x->fail_code = rc;
            return FALSE;
        }
        x->done += len;
        if (x->pw && obx_xfer_progress_due(x))
            obx_progress_update(x->pw, x->done, x->total);
        return TRUE;
    }
    /* before the decision: keep it */
    if (!x->pending) {
        x->pending = (UBYTE *)AllocVec(OBX_PENDING_MAX, MEMF_PUBLIC);
        if (!x->pending) {
            x->failed = 1;
            x->fail_code = OBX_RESP_INTERNAL_ERROR;
            return FALSE;
        }
    }
    if ((ULONG)x->pending_len + len > OBX_PENDING_MAX ||
        (obx_g.prefs.maxsize && (ULONG)x->pending_len + len > obx_g.prefs.maxsize)) {
        x->failed = 1;
        x->fail_code = OBEX_RESP_ENTITY_TOO_LARGE;
        return FALSE;
    }
    memcpy(x->pending + x->pending_len, data, len);
    x->pending_len = (UWORD)(x->pending_len + len);
    return TRUE;
}

static void srv_end(struct ObxSession *s, UBYTE reason)
{
    struct ObxXfer *x = s->xfer;

    if (obx_g.ask_s == s)
        obx_ui_ask_close();
    if (x) {
        if (x->accepted)
            obx_log("Receiving '%s' from %s interrupted: %s", x->name, s->peer,
                    obx_end_text(reason));
        xfer_progress_done(x, FALSE, obx_end_text(reason));
        xfer_free(s);
    }
    obx_progress_detach(s);
}

const struct ObxOps obx_opp_server_ops = {
    srv_put,            /* put */
    srv_get,            /* get */
    srv_abort,          /* abort */
    srv_body,           /* body */
    NULL,               /* connected */
    NULL,               /* response */
    srv_end             /* end */
};

/* ---------------------------------------------------------------------- */
/* Client (7.2)                                                             */
/* ---------------------------------------------------------------------- */

static void cli_next_file(struct ObxSession *s);

/* Messages of a Shell job; Workbench jobs show theirs in the progress window. */
static void job_error1(struct ObxJob *job, const char *fmt, const char *a)
{
    if (job->ui != OBX_UI_WB)
        obx_say(fmt, a);
}

static void job_error2(struct ObxJob *job, const char *fmt, const char *a, const char *b)
{
    if (job->ui != OBX_UI_WB)
        obx_say(fmt, a, b);
}

/* Opens the next file for sending. FALSE: the file was skipped or failed
   (counted, said); TRUE: s->xfer is ready. */
static BOOL cli_open_file(struct ObxSession *s, struct ObxJob *job, const char *path)
{
    struct FileInfoBlock *fib;
    struct ObxXfer *x;
    BPTR lock, fh;
    BOOL isdir = FALSE, ok = FALSE;

    fib = (struct FileInfoBlock *)AllocDosObject(DOS_FIB, NULL);
    if (!fib) {
        job->failed++;
        job_error1(job, "BTObex: out of memory (%s)\n", path);
        return FALSE;
    }
    lock = Lock((CONST_STRPTR)path, ACCESS_READ);
    if (lock) {
        ok = Examine(lock, fib) ? TRUE : FALSE;
        UnLock(lock);
    }
    if (!ok) {
        job->failed++;
        job_error1(job, "BTObex: cannot read '%s'\n", path);
        FreeDosObject(DOS_FIB, fib);
        return FALSE;
    }
    isdir = fib->fib_DirEntryType > 0;
    if (isdir) {
        job->skipped++;
        job_error1(job, "BTObex: '%s' is a drawer, skipped\n", path);
        FreeDosObject(DOS_FIB, fib);
        return FALSE;
    }
    fh = Open((CONST_STRPTR)path, MODE_OLDFILE);
    x = fh ? xfer_new(s, OBX_DIR_OUT) : NULL;
    if (!x) {
        if (fh)
            Close(fh);
        job->failed++;
        job_error1(job, "BTObex: cannot open '%s'\n", path);
        FreeDosObject(DOS_FIB, fib);
        return FALSE;
    }
    x->fh = fh;
    x->total = (ULONG)fib->fib_Size;
    x->date = fib->fib_Date;
    x->has_date = 1;
    strncpy(x->path, path, sizeof(x->path) - 1);
    strncpy(x->name, obx_file_part(path), sizeof(x->name) - 1);
    FreeDosObject(DOS_FIB, fib);
    x->pw = obx_progress_open(s, OBX_DIR_OUT, x->name);
    return TRUE;
}

/* One file is over (counted by the caller): the next one. */
static void cli_file_done(struct ObxSession *s, BOOL ok, const char *text)
{
    struct ObxXfer *x = s->xfer;

    if (x)
        xfer_progress_done(x, ok, text);
    xfer_free(s);
}

/* Builds and sends the next PUT packet of the current file. */
static void cli_send_packet(struct ObxSession *s, BOOL first)
{
    struct ObxXfer *x = s->xfer;
    struct ObxJob *job = (struct ObxJob *)s->job;
    UWORD lim = s->peer_max > OBX_MAX_PACKET ? OBX_MAX_PACKET : s->peer_max;
    UWORD room, pos, n = 0;
    ULONG remaining;
    BOOL last;

    if (first && 3 + 3 + 2 * (strlen(x->name) + 1) + 3 > lim) {
        job->failed++;
        obx_progress_done(x->pw, FALSE, "Name too long for the device");
        x->pw = NULL;
        job_error2(job, "BTObex: the name of '%s' is too long for %s\n", x->name, s->peer);
        xfer_free(s);
        cli_next_file(s);
        return;
    }

    obx_cli_request(s, OBEX_OPCODE_PUT, FALSE);
    if (first) {
        obx_out_name(s, x->name);
        obx_out_type(s, obx_mime_of(x->name));
        obx_out_length(s, x->total);
        if (x->has_date)
            obx_out_time(s, &x->date);
    }
    room = obx_out_room(s);
    remaining = x->total > x->done ? x->total - x->done : 0;
    n = remaining < room ? (UWORD)remaining : room;
    last = remaining <= room;
    pos = (UWORD)((s->obuf[1] << 8) | s->obuf[2]);

    if (n > 0) {
        LONG got = Read(x->fh, s->obuf + pos + 3, (LONG)n);

        if (got < 0) {                    /* read error: ABORT this file only */
            job->failed++;
            job_error1(job, "BTObex: read error on '%s'\n", x->name);
            cli_file_done(s, FALSE, "Read error");
            obx_cli_request(s, OBEX_OPCODE_ABORT, TRUE);
            obx_out_send(s);
            return;
        }
        if ((UWORD)got < n) {             /* the file got shorter: this is the end */
            n = (UWORD)got;
            last = TRUE;
        }
    }
    if (n > 0 || last) {
        UWORD blen = (UWORD)(3 + n);

        s->obuf[pos] = last ? OBEX_HEADER_END_OF_BODY : OBEX_HEADER_BODY;
        s->obuf[pos + 1] = (UBYTE)(blen >> 8);
        s->obuf[pos + 2] = (UBYTE)blen;
        pos = (UWORD)(pos + blen);
        s->obuf[1] = (UBYTE)(pos >> 8);
        s->obuf[2] = (UBYTE)pos;
    }
    s->obuf[0] = (UBYTE)(OBEX_OPCODE_PUT | (last ? OBEX_OPCODE_FINAL_BIT_MASK : 0));
    X_LAST(x) = last ? 1 : 0;
    x->done += n;
    if (x->pw && obx_xfer_progress_due(x))
        obx_progress_update(x->pw, x->done, x->total);
    obx_out_send(s);
}

static void cli_next_file(struct ObxSession *s)
{
    struct ObxJob *job = (struct ObxJob *)s->job;

    while (S_ALIVE(s) && !job->cancel) {
        const char *path = job->files ? job->files[job->index] : NULL;

        if (!path) {                      /* all files done */
            obx_session_finish(s);
            return;
        }
        job->index++;
        if (cli_open_file(s, job, path)) {
            cli_send_packet(s, TRUE);
            return;
        }
    }
}

static void cli_connected(struct ObxSession *s)
{
    struct ObxJob *job = (struct ObxJob *)s->job;

    job->rc = OBX_RC_OK;                  /* connected; the end recomputes it */
    cli_next_file(s);
}

static void cli_response(struct ObxSession *s, UBYTE code)
{
    struct ObxJob *job = (struct ObxJob *)s->job;
    struct ObxXfer *x = s->xfer;

    if (s->req_opcode == OBEX_OPCODE_ABORT) {   /* answer to a per-file ABORT */
        cli_next_file(s);
        return;
    }
    if (!x)
        return;
    if (code == OBEX_RESP_CONTINUE) {
        if (X_LAST(x)) {                  /* Continue to the last packet: unexpected */
            job->failed++;
            job_error1(job, "BTObex: unexpected response for '%s'\n", x->name);
            cli_file_done(s, FALSE, "Unexpected response");
            obx_cli_request(s, OBEX_OPCODE_ABORT, TRUE);
            obx_out_send(s);
            return;
        }
        cli_send_packet(s, FALSE);
        return;
    }
    if (code == OBEX_RESP_SUCCESS) {
        job->sent++;
        cli_file_done(s, TRUE, "Done");
    } else {
        const char *why = obx_resp_text(code);

        if (code == OBEX_RESP_FORBIDDEN || code == OBEX_RESP_NOT_ACCEPTABLE ||
            code == OBEX_RESP_UNSUPPORTED_MEDIA_TYPE || code == OBEX_RESP_ENTITY_TOO_LARGE)
            job->refused++;
        else
            job->failed++;
        xfer_progress_done(x, FALSE, why);
        if (job->ui != OBX_UI_WB)
            obx_say("BTObex: '%s' not sent to %s: %s\n", x->name, s->peer, why);
        xfer_free(s);
    }
    cli_next_file(s);
}

static void cli_end(struct ObxSession *s, UBYTE reason)
{
    struct ObxJob *job = (struct ObxJob *)s->job;
    BOOL connected, inflight = FALSE;
    ULONG rem = 0, i;

    if (!job)
        return;
    connected = job->rc == OBX_RC_OK;
    if (s->xfer) {
        inflight = TRUE;
        xfer_progress_done(s->xfer, FALSE, obx_end_text(reason));
        xfer_free(s);
    }
    obx_progress_detach(s);
    for (i = job->index; job->files && job->files[i]; i++)
        rem++;

    if (!connected) {
        const char *text = obx_end_text(reason);
        BYTE err = s->open ? s->open->io.iobt_Req.io_Error : 0;

        if (reason == OBX_END_REFUSED)
            text = err ? btc_errtext(err) : "the device refused the connection";
        job->rc = OBX_RC_ERROR;
        job->failed += rem;
        if (job->ui == OBX_UI_WB)
            obx_ui_error("Cannot connect to %s: %s", job->peer, text);
        else
            obx_say("BTObex: cannot connect to %s: %s\n", job->peer, text);
    } else {
        if (inflight)
            job->failed++;
        job->failed += rem;
        if (reason != OBX_END_DONE && (inflight || rem)) {
            if (job->ui == OBX_UI_WB)
                obx_ui_error("Sending to %s stopped: %s", job->peer, obx_end_text(reason));
            else
                obx_say("BTObex: sending to %s stopped: %s\n", job->peer, obx_end_text(reason));
        }
        if (job->failed || job->cancel)
            job->rc = OBX_RC_ERROR;
        else if (job->refused || job->skipped)
            job->rc = OBX_RC_WARN;
        else
            job->rc = OBX_RC_OK;
    }
    job->index += rem;
    job->done = 1;
    job->s = NULL;
    s->job = NULL;
    if (obx_g.cur_job == job)
        obx_g.cur_job = NULL;
    if (job->ui == OBX_UI_WB) {           /* Workbench jobs are owned by the queue */
        obx_job_free(job);
        obx_job_next();
    }
}

const struct ObxOps obx_opp_client_ops = {
    NULL,               /* put */
    NULL,               /* get */
    NULL,               /* abort */
    NULL,               /* body */
    cli_connected,      /* connected */
    cli_response,       /* response */
    cli_end             /* end */
};

/* ---------------------------------------------------------------------- */
/* Jobs                                                                     */
/* ---------------------------------------------------------------------- */

struct ObxJob *obx_job_new(UBYTE ui, const UBYTE addr[6], const char *peer, char **files)
{
    struct ObxJob *job = (struct ObxJob *)AllocVec(sizeof(*job), MEMF_PUBLIC | MEMF_CLEAR);

    if (!job)
        return NULL;
    job->type = OBX_JOB_SEND;
    job->ui = ui;
    job->rc = OBX_RC_ERROR;               /* until connected */
    memcpy(job->addr, addr, 6);
    if (peer) {
        strncpy(job->peer, peer, sizeof(job->peer) - 1);
        job->peer[sizeof(job->peer) - 1] = 0;
    }
    job->files = files;
    return job;
}

void obx_job_free(struct ObxJob *job)
{
    if (!job)
        return;
    if (job->files) {
        ULONG i;

        for (i = 0; job->files[i]; i++)
            FreeVec(job->files[i]);
        FreeVec(job->files);
    }
    FreeVec(job);
}

BOOL obx_job_start(struct ObxJob *job)
{
    job->rc = OBX_RC_ERROR;
    job->s = obx_session_connect(job, job->addr);
    if (!job->s) {
        job->done = 1;
        return FALSE;
    }
    obx_g.cur_job = job;
    return TRUE;
}

void obx_job_cancel(struct ObxJob *job)
{
    struct ObxSession *s;

    job->cancel = 1;
    s = job->s;
    if (s)
        obx_session_abort(s);             /* the job may be freed by this */
}

/* Workbench queue: starts the next waiting job when none runs. */
void obx_job_next(void)
{
    /* SERVE has a weak opener: it cannot start Bluetooth, so while it is
       stopped every queued send would fail with a requester of its own.
       Drop them all with one requester instead. */
    if (obx_g.serve && !obx_g.running && !obx_g.cur_job) {
        struct ObxJob *job;
        ULONG n = 0;

        while ((job = (struct ObxJob *)RemHead((struct List *)&obx_g.jobs)) != NULL) {
            obx_job_free(job);
            n++;
        }
        if (n)
            obx_ui_error(n == 1 ? "Bluetooth is not running: the files were not sent.\n"
                                  "Start it with 'BoingTooth START' and send them again."
                                : "Bluetooth is not running: %lu sends were cancelled.\n"
                                  "Start it with 'BoingTooth START' and send them again.",
                         n);
        return;
    }
    while (!obx_g.cur_job) {
        struct ObxJob *job = (struct ObxJob *)RemHead((struct List *)&obx_g.jobs);

        if (!job)
            return;
        if (obx_job_start(job))
            return;
        obx_job_free(job);                /* could not connect: already reported */
    }
}

void obx_opp_cancel(struct ObxSession *s)
{
    if (s->role == OBX_ROLE_SERVER) {
        if (s->xfer)
            s->xfer->cancel = 1;          /* applied at the next PUT */
    } else if (s->job) {
        obx_job_cancel((struct ObxJob *)s->job);
    }
}
