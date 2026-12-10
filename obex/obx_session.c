/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

/*
 * C:BTObex OBEX session engine (P8 section 6): one OBEX session over one
 * RFCOMM handle, server and client roles. Packet in/out, BTstack parser and
 * message builder glue, timeouts, abort, close and free.
 *
 * Rules of this file:
 *  - One CMD_READ of OBX_RBUF_SIZE is pending while the state allows it. A
 *    read reply is fed to the BTstack parser only up to the end of the current
 *    packet (the packet size is known after 3 bytes); the parser is restarted
 *    for the bytes that follow.
 *  - Body / End-of-Body chunks are passed straight to ops->body(); the other
 *    headers are kept in s->hdr (6.3). Headers split across reads are
 *    assembled in hdr.scratch with obex_parser_header_store().
 *  - One write in flight; OBEX is request/response, so the output buffer is
 *    free again when the next packet is built.
 *  - A session is never freed while one of its entry points is running (the
 *    guard counter, s->pad) nor while one of its requests is still pending.
 *    After obx_session_end() the caller must not use the session again.
 *  - The builder functions that add a Connection-ID return an error status
 *    for OBEX_CONNECTION_ID_INVALID AFTER the complete packet was built
 *    without that header. OPP uses no Connection-ID, so that status is
 *    ignored on purpose.
 *  - An empty header (length 3) is not reported by the parser at all, so an
 *    empty Name or an empty End-of-Body is not seen here; the OPP code uses
 *    the final bit of the request instead.
 *
 * Fields used as private state (they are padding in obex.h): s->pad is the
 * entry guard, s->pad2 holds the SF_* flags.
 */

#include <exec/types.h>
#include <exec/memory.h>
#include <exec/io.h>
#include <exec/lists.h>
#include <dos/dos.h>
#include <proto/exec.h>

#include "obex.h"
#include "libc_min.h"

#define S_GUARD(s)      ((s)->pad)
#define S_FLAGS(s)      ((s)->pad2)

#define SF_REQ_OUT      0x0001      /* client: request sent, response not yet received */
#define SF_ABORT        0x0002      /* client: user cancel, ABORT to be sent after the response */
#define SF_LISTED       0x0004      /* on obx_g.sessions */

/* ---------------------------------------------------------------------- */
/* Small helpers                                                            */
/* ---------------------------------------------------------------------- */

static ULONG be32(const UBYTE *p)
{
    return ((ULONG)p[0] << 24) | ((ULONG)p[1] << 16) | ((ULONG)p[2] << 8) | (ULONG)p[3];
}

static UWORD out_limit(const struct ObxSession *s)
{
    UWORD m = s->peer_max;

    if (m > OBX_MAX_PACKET)
        m = OBX_MAX_PACKET;
    if (m < OBX_MIN_PACKET)
        m = OBX_MIN_PACKET;
    return m;
}

/* Prepares a request for a device command. */
static void rq_set(struct ObxReq *r, UWORD cmd, UWORD handle, APTR data, ULONG len)
{
    struct IOBTReq *io = &r->io;

    io->iobt_Req.io_Command = cmd;
    io->iobt_Req.io_Flags = 0;
    io->iobt_Req.io_Data = data;
    io->iobt_Req.io_Length = len;
    io->iobt_Req.io_Actual = 0;
    io->iobt_Req.io_Offset = 0;
    io->iobt_Req.io_Error = 0;
    io->iobt_Addr[0] = io->iobt_Addr[1] = io->iobt_Addr[2] = 0;
    io->iobt_Addr[3] = io->iobt_Addr[4] = io->iobt_Addr[5] = 0;
    io->iobt_AddrType = 0;
    io->iobt_Handle = handle;
    io->iobt_Arg1 = 0;
    io->iobt_Arg2 = 0;
    io->iobt_EventMask = 0;
    io->iobt_BTError = 0;
}

static BOOL reqs_busy(const struct ObxSession *s)
{
    return (s->rd && s->rd->busy) || (s->wr && s->wr->busy) ||
           (s->open && s->open->busy) || (s->close && s->close->busy);
}

static BOOL s_alive(const struct ObxSession *s)
{
    return s->state < OBX_SS_CLOSING;
}

/* ---------------------------------------------------------------------- */
/* Allocation and free                                                      */
/* ---------------------------------------------------------------------- */

static void idle_fn(APTR arg);
static void wait_fn(APTR arg);
static void s_try_free(struct ObxSession *s, BOOL *freed);

static void s_free(struct ObxSession *s)
{
    BOOL server = s->role == OBX_ROLE_SERVER;

    obx_timer_stop(&s->idle);
    obx_timer_stop(&s->wait);
    obx_req_free(s->rd);
    obx_req_free(s->wr);
    obx_req_free(s->open);
    obx_req_free(s->close);
    if (S_FLAGS(s) & SF_LISTED)
        Remove((struct Node *)&s->node);
    if (s->rbuf)
        FreeVec(s->rbuf);
    if (s->obuf)
        FreeVec(s->obuf);
    FreeVec(s);
    if (server) {
        obx_g.listen.blocked = 0;       /* the incoming session is gone (X9) */
        obx_listen_post();
    }
}

static struct ObxSession *s_alloc(UBYTE role, const UBYTE addr[6])
{
    struct ObxSession *s;

    s = (struct ObxSession *)AllocVec(sizeof(*s), MEMF_PUBLIC | MEMF_CLEAR);
    if (!s)
        return NULL;
    s->role = role;
    s->state = OBX_SS_OPENING;
    s->handle = BT_NO_HANDLE;
    s->peer_max = OBX_MIN_PACKET;
    memcpy(s->addr, addr, 6);
    obx_timer_init(&s->idle, idle_fn, s);
    obx_timer_init(&s->wait, wait_fn, s);
    s->rbuf = (UBYTE *)AllocVec(OBX_RBUF_SIZE, MEMF_PUBLIC);
    s->obuf = (UBYTE *)AllocVec(OBX_MAX_PACKET, MEMF_PUBLIC);
    s->rd = obx_req_new(obx_g.base, OBX_RQ_READ, s);
    s->wr = obx_req_new(obx_g.base, OBX_RQ_WRITE, s);
    s->close = obx_req_new(obx_g.base, OBX_RQ_CLOSE, s);
    if (role == OBX_ROLE_CLIENT)
        s->open = obx_req_new(obx_g.base, OBX_RQ_OPEN, s);
    if (!s->rbuf || !s->obuf || !s->rd || !s->wr || !s->close ||
        (role == OBX_ROLE_CLIENT && !s->open)) {
        s_free(s);                       /* only the server role calls obx_listen_post */
        return NULL;
    }
    AddTail((struct List *)&obx_g.sessions, (struct Node *)&s->node);
    S_FLAGS(s) |= SF_LISTED;
    return s;
}

/* Frees the session when it is closing, no entry point runs and no request is
   pending. *freed is set when it was freed. */
static void s_try_free(struct ObxSession *s, BOOL *freed)
{
    if (s->state == OBX_SS_CLOSING && S_GUARD(s) == 0 && !reqs_busy(s)) {
        s_free(s);
        if (freed)
            *freed = TRUE;
    }
}

/* RFCCLOSE of a handle nobody owns (out of memory at session creation). */
static void close_handle_sync(UWORD handle)
{
    struct ObxReq *r = obx_req_new(obx_g.base, OBX_RQ_SYNC, NULL);

    if (!r)
        return;
    rq_set(r, BTCMD_RFCCLOSE, handle, NULL, 0);
    DoIO((struct IORequest *)&r->io);
    obx_req_free(r);
}

/* ---------------------------------------------------------------------- */
/* Texts                                                                    */
/* ---------------------------------------------------------------------- */

const char *obx_resp_text(UBYTE code)
{
    switch (code | 0x80) {
    case OBEX_RESP_CONTINUE:               return "continue";
    case OBEX_RESP_SUCCESS:                return "success";
    case OBEX_RESP_BAD_REQUEST:            return "bad request";
    case OBEX_RESP_UNAUTHORIZED:           return "authorisation required";
    case OBEX_RESP_FORBIDDEN:              return "refused by the device";
    case OBEX_RESP_NOT_FOUND:              return "not found";
    case OBEX_RESP_NOT_ACCEPTABLE:         return "not acceptable to the device";
    case OBEX_RESP_ENTITY_TOO_LARGE:       return "too large";
    case OBEX_RESP_UNSUPPORTED_MEDIA_TYPE: return "file type not supported by the device";
    case OBX_RESP_INTERNAL_ERROR:          return "internal error of the device";
    case OBEX_RESP_NOT_IMPLEMENTED:        return "not implemented by the device";
    case OBX_RESP_SERVICE_UNAVAILABLE:     return "service unavailable";
    default:                               return "unexpected response";
    }
}

const char *obx_end_text(UBYTE reason)
{
    switch (reason) {
    case OBX_END_NONE:
    case OBX_END_DONE:     return "finished";
    case OBX_END_REMOTE:   return "the other device disconnected";
    case OBX_END_ABORTED:  return "cancelled";
    case OBX_END_TIMEOUT:  return "timed out";
    case OBX_END_PROTOCOL: return "protocol error";
    case OBX_END_REFUSED:  return "connection refused";
    case OBX_END_STOPPED:  return "Bluetooth stopped";
    case OBX_END_IOERR:    return "Bluetooth error";
    case OBX_END_NOMEM:    return "out of memory";
    default:               return "ended";
    }
}

/* ---------------------------------------------------------------------- */
/* Headers (6.3)                                                            */
/* ---------------------------------------------------------------------- */

static void s_hdr_reset(struct ObxSession *s)
{
    memset(&s->hdr, 0, offsetof(struct ObxHeaders, scratch));
    s->body_drop = 0;
}

/* Collects one header value into scratch. Returns TRUE when the value is
   complete; *got is the number of valid bytes in scratch (a value longer than
   scratch is cut: only a Name can reasonably be that long). */
static BOOL hdr_store(struct ObxHeaders *h, UWORD total, UWORD off, const UBYTE *d, UWORD len,
                      UWORD *got)
{
    UWORD cap = (UWORD)sizeof(h->scratch);

    if (total <= cap) {
        *got = total;
        return obex_parser_header_store(h->scratch, cap, total, off, d, len) ==
               OBEX_PARSER_HEADER_COMPLETE;
    }
    if (off < cap) {
        UWORD n = (UWORD)(cap - off);

        if (n > len)
            n = len;
        memcpy(h->scratch + off, d, n);
    }
    *got = cap;
    return (UWORD)(off + len) == total;
}

static void parse_cb(void *user, uint8_t id, uint16_t total, uint16_t off, const uint8_t *d,
                     uint16_t len)
{
    struct ObxSession *s = (struct ObxSession *)user;
    struct ObxHeaders *h = &s->hdr;
    UWORD got;
    char tmp[24];

    switch (id) {
    case OBEX_HEADER_BODY:
    case OBEX_HEADER_END_OF_BODY:
        h->has_body = 1;
        if (id == OBEX_HEADER_END_OF_BODY)
            h->end_of_body = 1;
        if (!s->body_drop && s_alive(s) && s->ops && s->ops->body) {
            if (!s->ops->body(s, d, len, id == OBEX_HEADER_END_OF_BODY))
                s->body_drop = 1;
        }
        break;
    case OBEX_HEADER_NAME:
        if (hdr_store(h, total, off, d, len, &got)) {
            obx_utf16_to_latin1(h->scratch, got, h->name, sizeof(h->name));
            h->has_name = 1;
            h->empty_name = h->name[0] == 0;
        }
        break;
    case OBEX_HEADER_TYPE:
        if (hdr_store(h, total, off, d, len, &got)) {
            UWORD n = got;

            if (n > OBX_TYPE_MAX - 1)
                n = OBX_TYPE_MAX - 1;
            memcpy(h->type, h->scratch, n);
            h->type[n] = 0;
            h->has_type = 1;
        }
        break;
    case OBEX_HEADER_LENGTH:
        if (hdr_store(h, total, off, d, len, &got) && got == 4) {
            h->length = be32(h->scratch);
            h->has_length = 1;
        }
        break;
    case OBEX_HEADER_TIME_ISO_8601:
        if (hdr_store(h, total, off, d, len, &got)) {
            UWORD n = got;

            if (n > sizeof(tmp) - 1)
                n = sizeof(tmp) - 1;
            memcpy(tmp, h->scratch, n);
            tmp[n] = 0;
            if (obx_iso_to_ds(tmp, &h->time))
                h->has_time = 1;
        }
        break;
    case OBEX_HEADER_TIME_4_BYTE:
        if (hdr_store(h, total, off, d, len, &got) && got == 4) {
            if (obx_unix_to_ds(be32(h->scratch), &h->time))
                h->has_time = 1;
        }
        break;
    case OBEX_HEADER_TARGET:
        h->has_target = 1;
        break;
    case OBEX_HEADER_CONNECTION_ID:
        if (hdr_store(h, total, off, d, len, &got) && got == 4) {
            h->conn_id = be32(h->scratch);
            h->has_conn_id = 1;
        }
        break;
    default:
        break;                           /* anything else is ignored */
    }
}

static void s_parser_reset(struct ObxSession *s)
{
    s_hdr_reset(s);
    if (s->role == OBX_ROLE_SERVER)
        obex_parser_init_for_request(&s->parser, parse_cb, s);
    else
        obex_parser_init_for_response(&s->parser, s->req_opcode, parse_cb, s);
}

/* ---------------------------------------------------------------------- */
/* Reading                                                                  */
/* ---------------------------------------------------------------------- */

static void s_read_post(struct ObxSession *s)
{
    if (S_GUARD(s) != 0 || s->held || !s->rd || s->rd->busy || s->handle == BT_NO_HANDLE)
        return;
    switch (s->state) {
    case OBX_SS_CONNECTING:
    case OBX_SS_IDLE:
    case OBX_SS_OP:
    case OBX_SS_DISCONNECTING:
    case OBX_SS_ABORTING:
        break;
    default:
        return;
    }
    rq_set(s->rd, CMD_READ, s->handle, s->rbuf, OBX_RBUF_SIZE);
    obx_req_send(s->rd);
}

static void proto_error(struct ObxSession *s)
{
    if (s->role == OBX_ROLE_SERVER)
        obx_log("Protocol error from %s (opcode 0x%lx, position %ld)", s->peer,
                (LONG)s->parser.opcode, (LONG)s->parser.packet_pos);
    obx_session_end(s, OBX_END_PROTOCOL);
}

/* ---------------------------------------------------------------------- */
/* Output (6.2)                                                             */
/* ---------------------------------------------------------------------- */

/* The previous write must be done before obuf is rebuilt. It normally is (the
   peer cannot answer before our packet is handed to the stack); wait for it
   otherwise. */
static void out_wait(struct ObxSession *s)
{
    if (s->wr && s->wr->busy) {
        WaitIO((struct IORequest *)&s->wr->io);
        s->wr->busy = 0;
        if (s->wr->io.iobt_Req.io_Error && s_alive(s))
            obx_session_end(s, s->wr->io.iobt_Req.io_Error == BTIOERR_NOTCONNECTED ?
                                   OBX_END_REMOTE : OBX_END_IOERR);
    }
}

void obx_out_begin(struct ObxSession *s, UBYTE code)
{
    out_wait(s);
    s->olen = 0;
    obex_message_builder_response_create_general(s->obuf, out_limit(s), code);
}

BOOL obx_out_name(struct ObxSession *s, const char *latin1)
{
    return obex_message_builder_header_add_name(s->obuf, out_limit(s), latin1) == 0;
}

BOOL obx_out_type(struct ObxSession *s, const char *type)
{
    return obex_message_builder_header_add_type(s->obuf, out_limit(s), type) == 0;
}

BOOL obx_out_length(struct ObxSession *s, ULONG len)
{
    return obex_message_builder_header_add_length(s->obuf, out_limit(s), len) == 0;
}

BOOL obx_out_time(struct ObxSession *s, const struct DateStamp *ds)
{
    char iso[16];

    obx_ds_to_iso(ds, iso);
    return obex_message_builder_header_add_variable(s->obuf, out_limit(s),
                                                    OBEX_HEADER_TIME_ISO_8601,
                                                    (const uint8_t *)iso, 15) == 0;
}

BOOL obx_out_body(struct ObxSession *s, const UBYTE *data, UWORD len, BOOL end)
{
    if (end)
        return obex_message_builder_header_add_end_of_body(s->obuf, out_limit(s), data, len) == 0;
    return obex_message_builder_header_add_body(s->obuf, out_limit(s), data, len) == 0;
}

UWORD obx_out_room(struct ObxSession *s)
{
    LONG room = (LONG)out_limit(s) -
                (LONG)obex_message_builder_get_message_length(s->obuf) - 3;

    return room > 0 ? (UWORD)room : 0;
}

void obx_out_send(struct ObxSession *s)
{
    if (!s_alive(s) || s->handle == BT_NO_HANDLE)
        return;
    out_wait(s);
    if (!s_alive(s))
        return;
    s->olen = obex_message_builder_get_message_length(s->obuf);
    rq_set(s->wr, CMD_WRITE, s->handle, s->obuf, s->olen);
    obx_req_send(s->wr);
    /* A client waits for the response: a phone may hold it while its user
       decides whether to accept the file, longer than the idle timeout. */
    if (s->role == OBX_ROLE_CLIENT)
        obx_timer_set(&s->idle, OBX_RESPONSE_S * 1000);
}

/* ---------------------------------------------------------------------- */
/* Server role (6.4)                                                        */
/* ---------------------------------------------------------------------- */

void obx_srv_respond(struct ObxSession *s, UBYTE code)
{
    obx_out_begin(s, code);
    obx_out_send(s);
    s->held = 0;
    if (s->state == OBX_SS_OP && code != OBEX_RESP_CONTINUE)
        s->state = OBX_SS_IDLE;           /* the operation is over */
    s_read_post(s);                       /* no-op while an entry point runs */
}

void obx_session_resume(struct ObxSession *s)
{
    s->held = 0;
    s_read_post(s);
}

static void srv_request(struct ObxSession *s)
{
    UBYTE op = s->req_opcode;

    if (op == OBEX_OPCODE_CONNECT) {
        obex_parser_operation_info_t info;

        obex_parser_get_operation_info(&s->parser, &info);
        s->peer_max = info.max_packet_length < OBX_MIN_PACKET ? OBX_MIN_PACKET :
                                                                info.max_packet_length;
        if (s->hdr.has_target) {          /* a directed service (FTP): not ours */
            obx_srv_respond(s, OBX_RESP_SERVICE_UNAVAILABLE);
            return;
        }
        obx_out_begin(s, OBEX_RESP_SUCCESS);
        obex_message_builder_response_create_connect(s->obuf, out_limit(s), OBX_OBEX_VERSION, 0,
                                                     OBX_MAX_PACKET, OBEX_CONNECTION_ID_INVALID);
        obx_out_send(s);
        return;
    }
    if (op == OBEX_OPCODE_DISCONNECT) {
        obx_srv_respond(s, OBEX_RESP_SUCCESS);
        obx_session_end(s, OBX_END_DONE);
        return;
    }
    if (op == OBEX_OPCODE_ABORT) {
        if (s->ops && s->ops->abort)
            s->ops->abort(s);
        if (s->state == OBX_SS_OP)
            s->state = OBX_SS_IDLE;
        obx_srv_respond(s, OBEX_RESP_SUCCESS);
        return;
    }
    switch (op & 0x7F) {
    case OBEX_OPCODE_PUT:
        if (!s->ops || !s->ops->put) {
            obx_srv_respond(s, OBEX_RESP_NOT_IMPLEMENTED);
            break;
        }
        s->state = OBX_SS_OP;
        s->ops->put(s);
        break;
    case OBEX_OPCODE_GET:
        if (!s->ops || !s->ops->get) {
            obx_srv_respond(s, OBEX_RESP_NOT_IMPLEMENTED);
            break;
        }
        s->state = OBX_SS_OP;
        s->ops->get(s);
        break;
    default:                              /* SETPATH and the rest */
        obx_srv_respond(s, OBEX_RESP_NOT_IMPLEMENTED);
        break;
    }
}

/* ---------------------------------------------------------------------- */
/* Client role (6.5)                                                        */
/* ---------------------------------------------------------------------- */

void obx_cli_request(struct ObxSession *s, UBYTE opcode, BOOL final)
{
    UWORD lim = out_limit(s);

    out_wait(s);
    s->olen = 0;
    s->req_opcode = opcode;
    S_FLAGS(s) |= SF_REQ_OUT;
    switch (opcode & 0x7F) {
    case OBEX_OPCODE_PUT:
        s->state = s->state == OBX_SS_IDLE ? OBX_SS_OP : s->state;
        obex_message_builder_request_create_put(s->obuf, lim, OBEX_CONNECTION_ID_INVALID);
        obex_message_builder_set_final_bit(s->obuf, lim, final != 0);
        break;
    case OBEX_OPCODE_GET:
        s->state = s->state == OBX_SS_IDLE ? OBX_SS_OP : s->state;
        obex_message_builder_request_create_get(s->obuf, lim, OBEX_CONNECTION_ID_INVALID);
        obex_message_builder_set_final_bit(s->obuf, lim, final != 0);
        break;
    default:
        if (opcode == OBEX_OPCODE_CONNECT)
            obex_message_builder_request_create_connect(s->obuf, lim, OBX_OBEX_VERSION, 0,
                                                        OBX_MAX_PACKET);
        else if (opcode == OBEX_OPCODE_ABORT)
            obex_message_builder_request_create_abort(s->obuf, lim, OBEX_CONNECTION_ID_INVALID);
        else
            obex_message_builder_request_create_disconnect(s->obuf, lim,
                                                           OBEX_CONNECTION_ID_INVALID);
        break;
    }
    /* Inside a read reply the parser is restarted after the handler returns. */
    if (S_GUARD(s) == 0)
        s_parser_reset(s);
}

static void abort_now(struct ObxSession *s)
{
    S_FLAGS(s) &= ~SF_ABORT;
    s->state = OBX_SS_ABORTING;
    obx_cli_request(s, OBEX_OPCODE_ABORT, TRUE);
    obx_out_send(s);
    obx_timer_set(&s->wait, OBX_FINISH_S * 1000);
}

void obx_session_finish(struct ObxSession *s)
{
    if (s->state == OBX_SS_DISCONNECTING || !s_alive(s))
        return;
    if (s->state == OBX_SS_OPENING || s->state == OBX_SS_CONNECTING) {
        obx_session_end(s, OBX_END_DONE);
        return;
    }
    S_FLAGS(s) &= ~SF_ABORT;
    s->state = OBX_SS_DISCONNECTING;
    obx_cli_request(s, OBEX_OPCODE_DISCONNECT, TRUE);
    obx_out_send(s);
    obx_timer_set(&s->wait, OBX_FINISH_S * 1000);
}

void obx_session_abort(struct ObxSession *s)
{
    if (!s_alive(s) || s->state == OBX_SS_DISCONNECTING || s->state == OBX_SS_ABORTING)
        return;
    if (s->role == OBX_ROLE_SERVER || s->state == OBX_SS_OPENING ||
        s->state == OBX_SS_CONNECTING) {
        obx_session_end(s, OBX_END_ABORTED);
        return;
    }
    s->end_reason = OBX_END_ABORTED;
    if (S_FLAGS(s) & SF_REQ_OUT) {
        /* a response is still due: the ABORT goes out after it */
        S_FLAGS(s) |= SF_ABORT;
        obx_timer_set(&s->wait, OBX_FINISH_S * 1000);
    } else if (s->state == OBX_SS_OP) {
        abort_now(s);
    } else {
        obx_session_finish(s);
    }
}

static void cli_response(struct ObxSession *s)
{
    UBYTE code = s->resp_code;
    UWORD f = S_FLAGS(s);

    S_FLAGS(s) = (UWORD)(f & ~SF_REQ_OUT);
    switch (s->state) {
    case OBX_SS_CONNECTING:
        if (s->req_opcode == OBEX_OPCODE_CONNECT && code == OBEX_RESP_SUCCESS) {
            obex_parser_operation_info_t info;

            obex_parser_get_operation_info(&s->parser, &info);
            s->peer_max = info.max_packet_length < OBX_MIN_PACKET ? OBX_MIN_PACKET :
                                                                    info.max_packet_length;
            s->state = OBX_SS_IDLE;
            if (s->ops && s->ops->connected)
                s->ops->connected(s);
        } else {
            obx_session_end(s, OBX_END_REFUSED);
        }
        break;
    case OBX_SS_IDLE:
    case OBX_SS_OP:
        if (f & SF_ABORT) {
            obx_timer_stop(&s->wait);
            abort_now(s);
        } else if (s->ops && s->ops->response) {
            s->ops->response(s, code);
        }
        break;
    case OBX_SS_ABORTING:
        obx_timer_stop(&s->wait);
        obx_session_finish(s);
        break;
    case OBX_SS_DISCONNECTING:
        obx_timer_stop(&s->wait);
        obx_session_end(s, OBX_END_DONE);
        break;
    default:
        break;
    }
}

/* ---------------------------------------------------------------------- */
/* Packet loop (6.2)                                                        */
/* ---------------------------------------------------------------------- */

static void s_packet(struct ObxSession *s)
{
    if (s->role == OBX_ROLE_SERVER) {
        s->req_opcode = s->parser.opcode;
        s->final = (UBYTE)((s->parser.opcode & OBEX_OPCODE_FINAL_BIT_MASK) != 0);
        srv_request(s);
    } else {
        s->resp_code = (UBYTE)(s->parser.response_code | 0x80);
        cli_response(s);
    }
}

static void s_process(struct ObxSession *s, UWORD n)
{
    UWORD pos = 0;

    while (pos < n && s_alive(s)) {
        UWORD lim, chunk = (UWORD)(n - pos);
        obex_parser_object_state_t st;

        if (s->parser.packet_pos < 3)
            lim = (UWORD)(3 - s->parser.packet_pos);
        else if (s->parser.packet_size > s->parser.packet_pos)
            lim = (UWORD)(s->parser.packet_size - s->parser.packet_pos);
        else
            lim = 0;
        if (lim == 0) {
            proto_error(s);
            return;
        }
        if (chunk > lim)
            chunk = lim;
        st = obex_parser_process_data(&s->parser, s->rbuf + pos, chunk);
        pos = (UWORD)(pos + chunk);
        if (st == OBEX_PARSER_OBJECT_STATE_INCOMPLETE)
            continue;
        if (st != OBEX_PARSER_OBJECT_STATE_COMPLETE) {
            proto_error(s);
            return;
        }
        s_packet(s);
        if (!s_alive(s))
            return;
        s_parser_reset(s);
        if (s->held && pos < n) {         /* a peer must wait for our response */
            proto_error(s);
            return;
        }
    }
}

/* ---------------------------------------------------------------------- */
/* Timers                                                                   */
/* ---------------------------------------------------------------------- */

static void idle_fn(APTR arg)
{
    struct ObxSession *s = (struct ObxSession *)arg;

    if (s_alive(s))
        obx_session_end(s, OBX_END_TIMEOUT);
}

static void wait_fn(APTR arg)
{
    struct ObxSession *s = (struct ObxSession *)arg;

    switch (s->state) {
    case OBX_SS_ABORTING:                 /* no ABORT response: go on with DISCONNECT */
        obx_session_finish(s);
        break;
    case OBX_SS_DISCONNECTING:            /* no DISCONNECT response: close anyway */
        obx_session_end(s, OBX_END_DONE);
        break;
    case OBX_SS_OP:
    case OBX_SS_IDLE:                     /* the response before our ABORT never came */
        if (S_FLAGS(s) & SF_ABORT)
            obx_session_end(s, OBX_END_ABORTED);
        break;
    default:
        break;
    }
}

/* ---------------------------------------------------------------------- */
/* End                                                                      */
/* ---------------------------------------------------------------------- */

void obx_session_end(struct ObxSession *s, UBYTE reason)
{
    if (!s_alive(s))
        return;
    if (reason == OBX_END_DONE && s->end_reason != OBX_END_NONE)
        reason = s->end_reason;           /* a cancel is reported as a cancel */
    s->end_reason = reason;
    obx_timer_stop(&s->idle);
    obx_timer_stop(&s->wait);
    s->state = OBX_SS_CLOSING;
    s->held = 0;
    S_GUARD(s)++;

    if (s->rd)
        obx_req_abort(s->rd);
    if (s->open)
        obx_req_abort(s->open);
    if (reason == OBX_END_STOPPED || reason == OBX_END_IOERR || reason == OBX_END_NOMEM)
        if (s->wr)
            obx_req_abort(s->wr);

    if (s->ops && s->ops->end)
        s->ops->end(s, reason);

    if (s->handle != BT_NO_HANDLE && s->close && !s->close->busy) {
        rq_set(s->close, BTCMD_RFCCLOSE, s->handle, NULL, 0);
        obx_req_send(s->close);
    }
    S_GUARD(s)--;
    s_try_free(s, NULL);
}

void obx_session_end_all(UBYTE reason)
{
    for (;;) {
        struct ObxSession *s;

        for (s = (struct ObxSession *)obx_g.sessions.mlh_Head; s->node.mln_Succ;
             s = (struct ObxSession *)s->node.mln_Succ) {
            if (s_alive(s))
                break;
        }
        if (!s->node.mln_Succ)
            break;
        obx_session_end(s, reason);
    }
}

/* ---------------------------------------------------------------------- */
/* Creation                                                                 */
/* ---------------------------------------------------------------------- */

struct ObxSession *obx_session_new(UBYTE role, UWORD handle, const UBYTE addr[6])
{
    struct ObxSession *s = s_alloc(role, addr);

    if (!s) {
        obx_log("Out of memory: connection refused");
        close_handle_sync(handle);
        obx_g.listen.blocked = 0;
        obx_listen_post();                /* the server keeps listening */
        return NULL;
    }
    s->handle = handle;
    s->state = OBX_SS_IDLE;
    s->ops = role == OBX_ROLE_SERVER ? &obx_opp_server_ops : &obx_opp_client_ops;
    obx_dev_peer_name(addr, s->peer, sizeof(s->peer));
    s_parser_reset(s);
    obx_timer_set(&s->idle, OBX_IDLE_S * 1000);
    s_read_post(s);
    return s;
}

/* Reports a failed connection attempt to the user of the job. */
static void connect_failed(struct ObxJob *job, const char *text)
{
    if (!job)
        return;
    if (job->ui == OBX_UI_WB)
        obx_ui_error("Cannot connect to %s: %s", job->peer, text);
    else
        obx_say("BTObex: cannot connect to %s: %s\n", job->peer, text);
}

struct ObxSession *obx_session_connect(struct ObxJob *job, const UBYTE addr[6])
{
    struct ObxSession *s = s_alloc(OBX_ROLE_CLIENT, addr);
    BTErr err;

    if (!s) {
        connect_failed(job, "out of memory");
        return NULL;
    }
    s->ops = &obx_opp_client_ops;
    s->job = job;
    if (job) {
        strncpy(s->peer, job->peer, sizeof(s->peer) - 1);
        s->peer[sizeof(s->peer) - 1] = 0;
    } else {
        obx_dev_peer_name(addr, s->peer, sizeof(s->peer));
    }
    s->state = OBX_SS_OPENING;
    s->handle = BT_NO_HANDLE;
    s->req_opcode = OBEX_OPCODE_CONNECT;
    err = obx_dev_connect(addr, s);       /* RFCOPEN with s->open and s->ro */
    if (err != BT_OK) {
        connect_failed(job, btc_errtext((BYTE)(err > BTERR_EXEC_BASE ? -err : err - BTERR_EXEC_BASE)));
        s_free(s);
        return NULL;
    }
    return s;
}

/* ---------------------------------------------------------------------- */
/* Replies from the device (called by obx_dev_dispatch)                     */
/* ---------------------------------------------------------------------- */

static UBYTE end_for_error(const struct ObxSession *s, BYTE err)
{
    if (err == BTIOERR_NOTCONNECTED) {
        /* the peer closed the channel: normal after DISCONNECT or when idle */
        if (s->state == OBX_SS_DISCONNECTING ||
            (s->role == OBX_ROLE_SERVER && s->state == OBX_SS_IDLE))
            return OBX_END_DONE;
        return OBX_END_REMOTE;
    }
    if (err == BTIOERR_STOPPED)
        return OBX_END_STOPPED;
    return OBX_END_IOERR;
}

static void reply_open(struct ObxSession *s, struct ObxReq *r)
{
    BYTE err = r->io.iobt_Req.io_Error;

    if (s->state == OBX_SS_CLOSING) {     /* ended while the open was running */
        if (!err && s->handle == BT_NO_HANDLE) {
            s->handle = r->io.iobt_Handle;
            rq_set(s->close, BTCMD_RFCCLOSE, s->handle, NULL, 0);
            obx_req_send(s->close);
        }
        return;
    }
    if (err) {
        obx_session_end(s, err == BTIOERR_STOPPED ? OBX_END_STOPPED : OBX_END_REFUSED);
        return;
    }
    s->handle = r->io.iobt_Handle;
    s->state = OBX_SS_CONNECTING;
    obx_timer_set(&s->idle, OBX_IDLE_S * 1000);
    s_parser_reset(s);
    obx_cli_request(s, OBEX_OPCODE_CONNECT, TRUE);
    obx_out_send(s);
}

static void reply_read(struct ObxSession *s, struct ObxReq *r)
{
    BYTE err = r->io.iobt_Req.io_Error;

    if (!s_alive(s))
        return;
    if (err) {
        obx_session_end(s, end_for_error(s, err));
        return;
    }
    obx_timer_set(&s->idle, OBX_IDLE_S * 1000);
    if (r->io.iobt_Req.io_Actual > 0)
        s_process(s, (UWORD)r->io.iobt_Req.io_Actual);
}

void obx_session_reply(struct ObxReq *r)
{
    struct ObxSession *s = (struct ObxSession *)r->owner;
    BOOL freed = FALSE;

    if (!s)
        return;
    S_GUARD(s)++;
    switch (r->kind) {
    case OBX_RQ_OPEN:
        reply_open(s, r);
        break;
    case OBX_RQ_READ:
        reply_read(s, r);
        break;
    case OBX_RQ_WRITE:
        if (r->io.iobt_Req.io_Error && s_alive(s))
            obx_session_end(s, end_for_error(s, r->io.iobt_Req.io_Error));
        break;
    case OBX_RQ_CLOSE:
    default:
        break;
    }
    S_GUARD(s)--;
    if (S_GUARD(s) == 0) {
        s_try_free(s, &freed);
        if (!freed)
            s_read_post(s);
    }
}
