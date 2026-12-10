/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef BT_OBEX_H
#define BT_OBEX_H

/*
 * C:BTObex (P8, docs/design/P8-obex.md): OBEX Object Push over RFCOMM,
 * server and client, using only the public API of boingtooth.device.
 * Internal interface of the obex/ package: every structure, constant and
 * prototype shared between its files. Scope of this cycle: OPP only (X14);
 * FTP is designed in P8 Appendix A and not implemented.
 *
 * One process, one event loop (obx_loop.c). Nothing here runs on the BT
 * task. BTstack is used only for its OBEX parser and message builder
 * (classic/obex_parser.h, classic/obex_message_builder.h), never modified.
 */

#include <exec/types.h>
#include <exec/lists.h>
#include <exec/ports.h>
#include <dos/dos.h>
#include <workbench/startup.h>
#include <workbench/workbench.h>
#include <intuition/intuition.h>
#include <devices/boingtooth.h>

#include "classic/obex.h"
#include "classic/obex_parser.h"
#include "classic/obex_message_builder.h"

#include "btclient.h"
#include "errors.h"                 /* BTErr, BT_OK, BTERR_* (src/common) */

/* ---------------------------------------------------------------------- */
/* Constants                                                                */
/* ---------------------------------------------------------------------- */

#define OBX_PORT_NAME       "BTObex"        /* public port, single instance  */
#define OBX_PROGNAME        "BTObex"

#define OBX_MAX_PACKET      16384   /* offered in CONNECT; we never send more than min(ours, peer_max) */
#define OBX_MIN_PACKET      255     /* OBEX minimum; peer_max is never below it */
#define OBX_IDLE_S          60      /* session idle timeout                    */
#define OBX_RESPONSE_S      300     /* client: wait for the response to a request
                                       (the phone may ask its user first)      */
#define OBX_OBEX_VERSION    0x10    /* OBEX 1.0, as OPP 1.1 expects            */
#define OBX_RBUF_SIZE       4096    /* one CMD_READ                            */
#define OBX_FBUF_SIZE       8192    /* file I/O piece                          */
#define OBX_PENDING_MAX     16384   /* body kept before the accept decision    */
#define OBX_RX_RING         32768   /* ro_RxBufSize of every RFCOPEN           */
#define OBX_CONNECT_MS      30000   /* ro_Timeout of an outgoing RFCOPEN       */
#define OBX_ASK_S           30      /* accept requester timeout                */
#define OBX_FINISH_S        5       /* wait for DISCONNECT / ABORT responses   */
#define OBX_POLL_MS         2000    /* GETINFO poll while the stack is stopped */
#define OBX_RELISTEN_MS     2000    /* re-post a failed listener               */
#define OBX_PROGRESS_MS     250     /* progress window update interval         */
#define OBX_SHELL_PROGRESS_MS 500   /* Shell progress line update interval     */
#define OBX_EVENT_BUF       8       /* WAITEVENT buffer: events                */
#define OBX_FREE_RESERVE    65536   /* free bytes kept on the inbox volume     */
#define OBX_STACK_MIN       12288   /* SERVE warns below this stack size       */
#define OBX_QUEUE_MAX       8       /* Workbench send queue                    */
#define OBX_STOP_WAIT_S     10      /* BTObex STOP waits this long for a reply */
#define OBX_NAME_MAX        108     /* sanitised file name incl. NUL (107 bytes) */
#define OBX_NAME_EXT_MAX    16      /* extension kept when shortening          */
#define OBX_SHORT_NAME_MAX  30      /* OFS/FFS fallback name length            */
#define OBX_SHORT_EXT_MAX   4       /* extension kept in the 30-char fallback  */
#define OBX_UNIQUE_MAX      99      /* base_2 .. base_99                       */
#define OBX_PATH_MAX        256
#define OBX_PEER_MAX        64      /* display name incl. NUL, Latin-1         */
#define OBX_TYPE_MAX        64      /* Type header incl. NUL                   */
#define OBX_HNAME_MAX       256     /* Name header as Latin-1 incl. NUL        */
#define OBX_PAIRED_INITIAL  16      /* first LISTPAIRED array size             */

#define OBX_UUID16_OPP      0x1105

#define OBX_PREFS_ENV       "ENV:BoingTooth/BTObex.prefs"
#define OBX_PREFS_ENVARC    "ENVARC:BoingTooth/BTObex.prefs"
#define OBX_INBOX_DEFAULT   "SYS:BTInbox"

/* Default names for objects pushed without a Name (P8 7.1) */
#define OBX_DEFNAME_VCARD   "contact.vcf"
#define OBX_DEFNAME_VCAL    "calendar.vcs"
#define OBX_DEFNAME_OTHER   "object.bin"

/* Response codes BTstack's classic/obex.h does not define (P8 6.6). The
   others (OBEX_RESP_CONTINUE, _SUCCESS, _BAD_REQUEST, _FORBIDDEN,
   _NOT_FOUND, _NOT_ACCEPTABLE, _UNSUPPORTED_MEDIA_TYPE,
   _ENTITY_TOO_LARGE, _NOT_IMPLEMENTED) come from classic/obex.h. */
#define OBX_RESP_INTERNAL_ERROR       0xD0
#define OBX_RESP_SERVICE_UNAVAILABLE  0xD3

/* Return codes (P8 12) */
#define OBX_RC_OK      RETURN_OK      /*  0 */
#define OBX_RC_WARN    RETURN_WARN    /*  5 nothing to do / refused / skipped / not running */
#define OBX_RC_ERROR   RETURN_ERROR   /* 10 connection, device, file */
#define OBX_RC_FAIL    RETURN_FAIL    /* 20 bad arguments, SERVE without device */

/* ---------------------------------------------------------------------- */
/* Device requests (obx_dev.c, P8 4)                                        */
/* ---------------------------------------------------------------------- */

#define OBX_RQ_EVENT   1           /* WAITEVENT (BTEVM_STATE)                */
#define OBX_RQ_LISTEN  2           /* RFCOPEN listen                         */
#define OBX_RQ_OPEN    3           /* RFCOPEN connect                        */
#define OBX_RQ_READ    4
#define OBX_RQ_WRITE   5
#define OBX_RQ_CLOSE   6           /* RFCCLOSE                               */
#define OBX_RQ_SYNC    7           /* DoIO commands                          */
#define OBX_RQ_POLL    8           /* GETINFO while stopped (DoIO, quick)    */

/* CreateIORequest(obx_g.devport, sizeof(struct ObxReq)); io_Device and
   io_Unit copied from the opener's base request. */
struct ObxReq {
    struct IOBTReq io;
    UBYTE  kind;                   /* OBX_RQ_*                               */
    UBYTE  busy;                   /* sent, not yet replied                  */
    UWORD  pad;
    APTR   owner;                  /* struct ObxSession *, NULL for globals  */
};

/* Data buffers of the requests that carry them (RFCOPEN, WAITEVENT) */
struct ObxListen {
    struct ObxReq   *req;          /* OBX_RQ_LISTEN, NULL when not posted    */
    struct BTRfcOpen ro;
    UBYTE  posted;                 /* request sent                           */
    UBYTE  wanted;                 /* claim held and ACCEPT != NEVER         */
    UBYTE  blocked;                /* an incoming session runs (X9)          */
    UBYTE  pad;
};

/* ---------------------------------------------------------------------- */
/* Timers (obx_loop.c, P8 5)                                                */
/* ---------------------------------------------------------------------- */

struct ObxTimer {
    struct MinNode node;
    ULONG  due_ticks;              /* in 1/50 s since the loop started       */
    void (*fn)(APTR arg);
    APTR   arg;
    UBYTE  armed;
    UBYTE  pad[3];
};

/* ---------------------------------------------------------------------- */
/* Sessions (obx_session.c, P8 6)                                           */
/* ---------------------------------------------------------------------- */

#define OBX_ROLE_SERVER   0
#define OBX_ROLE_CLIENT   1

#define OBX_SS_OPENING        0    /* client: RFCOPEN running                */
#define OBX_SS_CONNECTING     1    /* client: CONNECT sent                   */
#define OBX_SS_IDLE           2    /* connected, no operation                */
#define OBX_SS_OP             3    /* operation running                      */
#define OBX_SS_DISCONNECTING  4    /* DISCONNECT sent                        */
#define OBX_SS_ABORTING       5    /* client: ABORT sent                     */
#define OBX_SS_CLOSING        6    /* RFCCLOSE sent                          */
#define OBX_SS_DEAD           7    /* to free                                */

#define OBX_END_NONE      0
#define OBX_END_DONE      1
#define OBX_END_REMOTE    2        /* remote disconnected                    */
#define OBX_END_ABORTED   3        /* user cancel                            */
#define OBX_END_TIMEOUT   4
#define OBX_END_PROTOCOL  5        /* bad packet                             */
#define OBX_END_REFUSED   6        /* CONNECT refused / RFCOPEN failed       */
#define OBX_END_STOPPED   7        /* stack stop                             */
#define OBX_END_IOERR     8        /* device error                           */
#define OBX_END_NOMEM     9

/* Headers kept per packet (P8 6.3). Reset before every packet. */
struct ObxHeaders {
    char   name[OBX_HNAME_MAX];    /* Latin-1, NUL-terminated                */
    char   type[OBX_TYPE_MAX];     /* ASCII, NUL-terminated                  */
    ULONG  length;
    ULONG  conn_id;
    struct DateStamp time;
    UBYTE  has_name;
    UBYTE  empty_name;             /* present with length 0                  */
    UBYTE  has_type;
    UBYTE  has_length;
    UBYTE  has_time;
    UBYTE  has_target;
    UBYTE  has_conn_id;
    UBYTE  has_body;               /* Body or End-of-Body seen in this packet */
    UBYTE  end_of_body;            /* End-of-Body seen in this packet         */
    UBYTE  pad[3];
    /* Partial header assembly (headers arrive in pieces across reads):
       obex_parser_header_store() into scratch. */
    UBYTE  scratch[512];
};

struct ObxSession;
struct ObxXfer;
struct ObxProgress;

/* Callbacks of a service role (OPP server, OPP client). NULL = not used. */
struct ObxOps {
    /* server: a complete PUT / GET request packet (headers in s->hdr, Body
       already passed through body()); answers with obx_srv_respond() now
       or later (held). */
    void (*put)(struct ObxSession *s);
    void (*get)(struct ObxSession *s);
    /* server: ABORT received (the engine answers success). */
    void (*abort)(struct ObxSession *s);
    /* both: one Body / End-of-Body chunk, passed as it is parsed. end = 1
       for End-of-Body. Returns FALSE to drop the rest of this packet's body
       (error already recorded by the callee). */
    BOOL (*body)(struct ObxSession *s, const UBYTE *data, UWORD len, BOOL end);
    /* client: CONNECT succeeded. */
    void (*connected)(struct ObxSession *s);
    /* client: complete response packet to the current request. */
    void (*response)(struct ObxSession *s, UBYTE code);
    /* both: the session ended (before it is freed). */
    void (*end)(struct ObxSession *s, UBYTE reason);
};

struct ObxSession {
    struct MinNode node;           /* in obx_g.sessions                      */
    UBYTE   role;                  /* OBX_ROLE_*                             */
    UBYTE   state;                 /* OBX_SS_*                               */
    UBYTE   end_reason;            /* OBX_END_*                              */
    UBYTE   held;                  /* server: response delayed (requester)   */
    UWORD   handle;                /* RFCOMM handle, BT_NO_HANDLE before open */
    UBYTE   addr[6];
    char    peer[OBX_PEER_MAX];    /* display name, Latin-1                  */
    UWORD   peer_max;              /* peer's max OBEX packet (>= 255)        */
    UBYTE   req_opcode;            /* request being parsed (server) / sent (client) */
    UBYTE   final;                 /* final bit of the request being parsed  */
    UBYTE   resp_code;             /* response being parsed (client)         */
    UBYTE   body_drop;             /* body() returned FALSE in this packet   */
    UBYTE   read_stalled;          /* no read posted while held              */
    UBYTE   pad;
    obex_parser_t parser;
    struct ObxHeaders hdr;         /* headers of the current packet (6.3)    */
    struct ObxReq *rd, *wr, *open, *close;
    struct BTRfcOpen ro;           /* client RFCOPEN data                    */
    UBYTE  *rbuf;                  /* OBX_RBUF_SIZE                          */
    UBYTE  *obuf;                  /* OBX_MAX_PACKET                         */
    UWORD   olen;                  /* bytes of obuf in flight                */
    UWORD   pad2;
    struct ObxTimer idle;          /* OBX_IDLE_S                             */
    struct ObxTimer wait;          /* DISCONNECT / ABORT response wait       */
    struct ObxXfer *xfer;          /* current object transfer, NULL none     */
    const struct ObxOps *ops;      /* OPP server or client callbacks         */
    APTR    job;                   /* client: the job that owns the session  */
};

/* ---------------------------------------------------------------------- */
/* Object transfers (obx_opp.c, obx_fs.c, P8 7.1, 9.3)                      */
/* ---------------------------------------------------------------------- */

#define OBX_DIR_IN    0
#define OBX_DIR_OUT   1

struct ObxXfer {
    BPTR   fh;                     /* .part (in) or source file (out)        */
    char   path[OBX_PATH_MAX];     /* final full path (in) / source (out)    */
    char   part[OBX_PATH_MAX + 8]; /* full path of the .part file            */
    char   dir[OBX_PATH_MAX];      /* target folder (in)                     */
    char   name[OBX_NAME_MAX];     /* display / sanitised name               */
    ULONG  done;                   /* bytes so far                           */
    ULONG  total;                  /* 0 = unknown                            */
    struct DateStamp date;
    UBYTE  has_date;
    UBYTE  dirn;                   /* OBX_DIR_*                              */
    UBYTE  accepted;
    UBYTE  asked;                  /* a requester was shown (progress window) */
    UBYTE  cancel;                 /* user pressed Cancel                    */
    UBYTE  failed;                 /* write error: response chosen below     */
    UBYTE  fail_code;              /* OBEX response for the failure          */
    UBYTE  pad;
    UBYTE *fbuf;                   /* OBX_FBUF_SIZE                          */
    UWORD  fbuf_len;
    UWORD  pending_len;
    UBYTE *pending;                /* body before the accept decision, <= OBX_PENDING_MAX */
    struct ObxProgress *pw;        /* NULL = no window                       */
    ULONG  last_update;            /* ticks of the last progress update      */
};

/* ---------------------------------------------------------------------- */
/* Jobs (obx_opp.c client, P8 7.2)                                          */
/* ---------------------------------------------------------------------- */

#define OBX_JOB_SEND  1            /* the only job of this cycle             */

#define OBX_UI_SHELL  0
#define OBX_UI_WB     1

struct ObxJob {
    struct MinNode node;           /* in obx_g.jobs (Workbench queue)        */
    UBYTE  type;                   /* OBX_JOB_*                              */
    UBYTE  quiet;                  /* Shell QUIET                            */
    UBYTE  ui;                     /* OBX_UI_*                               */
    UBYTE  rc;                     /* OBX_RC_*                               */
    UBYTE  addr[6];
    UBYTE  done;                   /* job finished (session ended)           */
    UBYTE  cancel;                 /* user cancel / Ctrl-C                   */
    char   peer[OBX_PEER_MAX];
    char **files;                  /* NULL-terminated, full Amiga paths; owned by the job */
    ULONG  index;                  /* next file                              */
    ULONG  refused, failed, sent, skipped;
    struct ObxSession *s;          /* NULL until connected / after the end   */
};

/* ---------------------------------------------------------------------- */
/* Settings (obx_prefs.c, P8 10)                                            */
/* ---------------------------------------------------------------------- */

#define OBX_ACC_TRUSTED  0         /* default: trusted devices without asking */
#define OBX_ACC_ASK      1
#define OBX_ACC_ALL      2
#define OBX_ACC_NEVER    3

struct ObxPrefs {
    char  inbox[OBX_PATH_MAX];     /* INBOX, default "SYS:BTInbox"           */
    UBYTE accept;                  /* ACCEPT: OBX_ACC_*                      */
    UBYTE appicon;                 /* APPICON: 1 (default)                   */
    UBYTE progress;                /* PROGRESS: 0 = only asked/started transfers (default), 1 = always */
    UBYTE pad;
    ULONG maxsize;                 /* MAXSIZE in bytes, 0 = no limit (default) */
    char  logfile[OBX_PATH_MAX];   /* LOGFILE, "" = none                     */
};

/* ---------------------------------------------------------------------- */
/* Messages on the public port (single instance, P8 12)                     */
/* ---------------------------------------------------------------------- */

#define OBX_MSG_QUIT      1        /* BTObex STOP                            */
#define OBX_MSG_SETTINGS  2        /* BTObex SETTINGS: the server opens its window */
#define OBX_MSG_RELOAD    3        /* settings written by another process    */

struct ObxMsg {
    struct Message msg;
    ULONG  cmd;                    /* OBX_MSG_*                              */
    LONG   result;                 /* filled by the server                   */
};

/* ---------------------------------------------------------------------- */
/* User interface (obx_ui.c, obx_wb.c, P8 11)                               */
/* ---------------------------------------------------------------------- */

struct ObxProgress {
    struct Window *win;            /* NULL: Shell progress line instead      */
    APTR   vi;                     /* GadTools VisualInfo                    */
    struct Gadget *glist;
    struct Gadget *cancel;
    struct Screen *scr;            /* locked public screen                   */
    struct ObxSession *s;          /* owner, NULL once the session ended     */
    UBYTE  dirn;                   /* OBX_DIR_*                              */
    UBYTE  finished;               /* success or failure shown               */
    UBYTE  ok;
    UBYTE  pad;
    struct ObxTimer close_t;       /* closes 1 s after success               */
    struct ObxProgress *next;      /* obx_g.progress list                    */
    WORD   bar_x, bar_y, bar_w, bar_h;
    char   file[OBX_NAME_MAX];
    char   peer[OBX_PEER_MAX];
    char   text[80];               /* "1.2 MB of 2.4 MB" / error text        */
};

/* ---------------------------------------------------------------------- */
/* Globals (obx_main.c)                                                     */
/* ---------------------------------------------------------------------- */

struct ObxGlobals {
    /* device */
    struct MsgPort  *devport;      /* reply port of every request            */
    struct IOBTReq  *base;         /* the opener (btc_open)                  */
    UBYTE  serve;                  /* SERVE mode                             */
    UBYTE  running;                /* stack running and controller WORKING   */
    UBYTE  claimed;                /* OPP claim held                         */
    UBYTE  claim_busy;             /* RFCSERVICE answered BTERR_INUSE        */
    UBYTE  stopped_msg;            /* "Bluetooth stopped" printed            */
    UBYTE  inbox_ok;               /* inbox exists (else Service Unavailable) */
    UBYTE  inbox_warned;           /* requester shown once                   */
    UBYTE  quit;                   /* leave the loop                         */
    struct ObxReq   *ev;           /* OBX_RQ_EVENT, NULL when not posted     */
    struct BTEvent  *evbuf;        /* OBX_EVENT_BUF events                   */
    struct ObxListen listen;       /* OPP listener                           */
    struct ObxTimer  poll_t;       /* GETINFO poll while stopped             */
    struct ObxTimer  relisten_t;   /* re-post a failed listener              */

    /* sessions and jobs */
    struct MinList   sessions;     /* struct ObxSession                      */
    struct MinList   jobs;         /* struct ObxJob, Workbench queue         */
    struct ObxJob   *cur_job;      /* the job running now, NULL none         */
    UWORD  part_counter;           /* BTObex_NNNN.part                       */
    UWORD  pad1;

    /* event loop */
    struct MsgPort  *pubport;      /* "BTObex" (SERVE only)                  */
    struct MsgPort  *timerport;
    struct timerequest *timereq;
    UBYTE  timer_open;
    UBYTE  timer_busy;
    UWORD  pad2;
    ULONG  ticks;                  /* 1/50 s since the loop started          */
    struct MinList   timers;       /* struct ObxTimer, sorted by due_ticks   */

    /* settings */
    struct ObxPrefs  prefs;
    char   inbox_override[OBX_PATH_MAX];   /* SERVE INBOX=, "" = none        */

    /* user interface */
    struct MsgPort  *idcmp;        /* shared UserPort of our windows         */
    struct Window   *ask_win;      /* accept requester (BuildEasyRequest)    */
    struct ObxSession *ask_s;      /* session waiting for the answer         */
    struct ObxTimer  ask_t;        /* OBX_ASK_S                              */
    struct ObxProgress *progress;  /* open progress windows                  */
    struct Window   *prefs_win;    /* settings window, NULL when closed      */
    struct Window   *chooser_win;  /* device chooser, NULL when closed       */
    struct MsgPort  *appport;      /* AppIcon / AppMenuItem messages         */
    struct AppIcon  *appicon;
    struct AppMenuItem *menu_send;
    struct AppMenuItem *menu_prefs;
    struct DiskObject *appdobj;
    char **wb_pending;             /* files waiting for the chooser          */
    BPTR   logfh;                  /* LOGFILE, 0 = none                      */
    ULONG  assert_hits;            /* btstack_assert failures (obex/btstack_config.h) */
};

extern struct ObxGlobals obx_g;

/* Library bases opened by obx_main.c (SysBase, DOSBase, UtilityBase come
   from tools/startup.c). Optional ones may be NULL. */
extern struct IntuitionBase *IntuitionBase;
extern struct GfxBase       *GfxBase;
extern struct Library       *GadToolsBase;
extern struct Library       *WorkbenchBase;   /* optional */
extern struct Library       *IconBase;        /* optional */
extern struct Library       *AslBase;         /* optional (settings window) */
extern struct Library       *LocaleBase;      /* optional (GMT offset)      */

/* ---------------------------------------------------------------------- */
/* obx_main.c                                                               */
/* ---------------------------------------------------------------------- */

LONG  app_main(struct WBStartup *wb);
/* Console and log output: printf-style through RawDoFmt (%s %ld %lu %lx
   %c; arguments as LONG). obx_say: to Output() unless NIL:/QUIET handling
   by the caller. obx_log: SERVE line to Output() and LOGFILE with time stamp. */
void  obx_say(const char *fmt, ...);
void  obx_log(const char *fmt, ...);
void  obx_sprintf(char *buf, ULONG size, const char *fmt, ...);
/* Handles one message from the public port (SERVE). */
void  obx_pub_message(struct ObxMsg *m);

/* ---------------------------------------------------------------------- */
/* obx_dev.c (P8 4)                                                         */
/* ---------------------------------------------------------------------- */

BOOL  obx_dev_init(BOOL serve);
void  obx_dev_exit(void);
void  obx_dev_state(UBYTE run, UBYTE ctrl);
void  obx_dev_poll(APTR arg);
BTErr obx_dev_claim(BOOL on);
void  obx_dev_apply_prefs(void);
void  obx_listen_post(void);
void  obx_listen_withdraw(void);
void  obx_listen_done(struct ObxReq *r);
BTErr obx_dev_connect(const UBYTE addr[6], struct ObxSession *s);
LONG  obx_dev_paired(struct BTDeviceInfo **out);      /* FreeVec(*out) */
BOOL  obx_dev_trusted(const UBYTE addr[6], char *name, ULONG len);
BOOL  obx_dev_resolve(const char *to, UBYTE addr[6], char *name, ULONG len);
void  obx_dev_peer_name(const UBYTE addr[6], char *name, ULONG len);  /* alias/name/address */

struct ObxReq *obx_req_new(struct IOBTReq *base, UBYTE kind, APTR owner);
void  obx_req_free(struct ObxReq *r);                 /* aborts and waits if busy; NULL ok */
void  obx_req_send(struct ObxReq *r);                 /* SendIO, busy = 1 */
void  obx_req_abort(struct ObxReq *r);                /* AbortIO if busy, no wait */
BYTE  obx_req_do(struct ObxReq *r, UWORD cmd, APTR data, ULONG len);  /* DoIO */
void  obx_dev_dispatch(void);                         /* replies on devport */
ULONG obx_dev_sigmask(void);

/* ---------------------------------------------------------------------- */
/* obx_loop.c (P8 5)                                                        */
/* ---------------------------------------------------------------------- */

BOOL  obx_loop_init(void);                            /* timer.device, lists */
void  obx_loop_exit(void);
/* Runs until obx_g.quit, Ctrl-C (returns SIGBREAKF_CTRL_C in the result) or
   idle() returning FALSE. extra_sigs are added to the wait mask and
   returned when they fire. */
ULONG obx_loop_run(ULONG extra_sigs, BOOL (*idle)(void));
void  obx_timer_init(struct ObxTimer *t, void (*fn)(APTR), APTR arg);
void  obx_timer_set(struct ObxTimer *t, ULONG ms);
void  obx_timer_stop(struct ObxTimer *t);
ULONG obx_ticks(void);                                /* 1/50 s */

/* ---------------------------------------------------------------------- */
/* obx_session.c (P8 6)                                                     */
/* ---------------------------------------------------------------------- */

/* Server session on an accepted RFCOMM handle (state IDLE). */
struct ObxSession *obx_session_new(UBYTE role, UWORD handle, const UBYTE addr[6]);
/* Client: allocates a session for job, RFCOPEN connect (state OPENING). */
struct ObxSession *obx_session_connect(struct ObxJob *job, const UBYTE addr[6]);
void  obx_session_end(struct ObxSession *s, UBYTE reason);   /* RFCCLOSE, ops->end, free */
void  obx_session_finish(struct ObxSession *s);              /* client: DISCONNECT, then close */
void  obx_session_abort(struct ObxSession *s);               /* client: ABORT, then finish */
void  obx_session_end_all(UBYTE reason);
void  obx_session_reply(struct ObxReq *r);                   /* from obx_dev_dispatch */
void  obx_session_resume(struct ObxSession *s);              /* server: held cleared, read again */

/* Output packet */
void  obx_out_begin(struct ObxSession *s, UBYTE code);       /* opcode or response code */
BOOL  obx_out_name(struct ObxSession *s, const char *latin1);
BOOL  obx_out_type(struct ObxSession *s, const char *type);
BOOL  obx_out_length(struct ObxSession *s, ULONG len);
BOOL  obx_out_time(struct ObxSession *s, const struct DateStamp *ds);
BOOL  obx_out_body(struct ObxSession *s, const UBYTE *data, UWORD len, BOOL end);
UWORD obx_out_room(struct ObxSession *s);    /* body bytes that still fit min(ours, peer_max) */
void  obx_out_send(struct ObxSession *s);    /* one CMD_WRITE */

/* Server answers (whole response packet with no headers). */
void  obx_srv_respond(struct ObxSession *s, UBYTE code);
/* Client request: begins a packet; caller adds headers and calls obx_out_send. */
void  obx_cli_request(struct ObxSession *s, UBYTE opcode, BOOL final);
const char *obx_resp_text(UBYTE code);
const char *obx_end_text(UBYTE reason);

/* ---------------------------------------------------------------------- */
/* obx_opp.c (P8 7)                                                         */
/* ---------------------------------------------------------------------- */

extern const struct ObxOps obx_opp_server_ops;
extern const struct ObxOps obx_opp_client_ops;

/* Requester answer for the session waiting in obx_g.ask_s. */
void  obx_opp_answer(struct ObxSession *s, BOOL accept);
/* Cancel from a progress window. */
void  obx_opp_cancel(struct ObxSession *s);

struct ObxJob *obx_job_new(UBYTE ui, const UBYTE addr[6], const char *peer, char **files);
void  obx_job_free(struct ObxJob *job);              /* frees files too */
BOOL  obx_job_start(struct ObxJob *job);             /* connects; FALSE: rc set */
void  obx_job_cancel(struct ObxJob *job);
void  obx_job_next(void);                            /* Workbench queue: start the next */
BOOL  obx_xfer_progress_due(struct ObxXfer *x);

/* ---------------------------------------------------------------------- */
/* obx_names.c (P8 9)                                                       */
/* ---------------------------------------------------------------------- */

UWORD obx_utf16_to_latin1(const UBYTE *be, UWORD bytes, char *out, UWORD size);
UWORD obx_latin1_to_utf16(const char *in, UBYTE *out, UWORD size);  /* bytes written incl. NUL */
void  obx_name_sanitise(const char *in, char *out, ULONG size, const char *type);
void  obx_name_shorten(char *name, ULONG max, ULONG ext_max);
const char *obx_mime_of(const char *name);
BOOL  obx_iso_to_ds(const char *iso, struct DateStamp *ds);
BOOL  obx_unix_to_ds(ULONG secs, struct DateStamp *ds);
void  obx_ds_to_iso(const struct DateStamp *ds, char out[16]);  /* YYYYMMDDTHHMMSS */
void  obx_size_text(ULONG bytes, BOOL known, char *out, ULONG size);   /* "2.4 MB" */
const char *obx_file_part(const char *path);
BOOL  obx_stricmp_prefix(const char *s, const char *prefix);
LONG  obx_stricmp(const char *a, const char *b);

/* ---------------------------------------------------------------------- */
/* obx_fs.c (P8 9.3, 16)                                                    */
/* ---------------------------------------------------------------------- */

const char *obx_fs_inbox(void);                      /* override or prefs */
BOOL  obx_fs_check_inbox(void);                      /* creates it once; sets obx_g.inbox_ok */
BOOL  obx_fs_free_ok(const char *dir, ULONG bytes);  /* free - OBX_FREE_RESERVE >= bytes */
/* Opens <dir>/BTObex_NNNN.part and picks the final unique name. Returns an
   OBEX response code: OBEX_RESP_SUCCESS or the failure response. */
UBYTE obx_fs_create(struct ObxXfer *x, const char *dir, const char *name);
UBYTE obx_fs_write(struct ObxXfer *x, const UBYTE *data, ULONG len);  /* through fbuf */
UBYTE obx_fs_finish(struct ObxXfer *x);              /* flush, close, date, rename */
void  obx_fs_discard(struct ObxXfer *x);             /* close and delete .part */
BOOL  obx_fs_unique(const char *dir, const char *name, char *out, ULONG size);
void  obx_fs_join(const char *dir, const char *name, char *out, ULONG size);
UBYTE obx_fs_ioerr_resp(LONG ioerr);                 /* disk full -> too large, else internal */

/* ---------------------------------------------------------------------- */
/* obx_ui.c (P8 11.1-11.3, 11.5)                                            */
/* ---------------------------------------------------------------------- */

BOOL  obx_ui_init(void);                             /* shared IDCMP port */
void  obx_ui_exit(void);
ULONG obx_ui_sigmask(void);
void  obx_ui_handle(void);                           /* IntuiMessages, requester */
BOOL  obx_ui_ask(struct ObxSession *s);              /* FALSE: could not open -> refuse */
void  obx_ui_ask_close(void);
void  obx_ui_error(const char *fmt, ...);            /* EasyRequest, Workbench jobs only */
struct ObxProgress *obx_progress_open(struct ObxSession *s, UBYTE dirn, const char *file);
void  obx_progress_update(struct ObxProgress *p, ULONG done, ULONG total);
void  obx_progress_done(struct ObxProgress *p, BOOL ok, const char *text);
void  obx_progress_close(struct ObxProgress *p);
void  obx_progress_detach(struct ObxSession *s);     /* the session ends */
/* Device chooser: opens the window for files; the answer starts a job. */
BOOL  obx_chooser_open(char **files);
void  obx_chooser_close(void);

/* ---------------------------------------------------------------------- */
/* obx_wb.c (P8 11.4)                                                       */
/* ---------------------------------------------------------------------- */

BOOL  obx_wb_init(void);
void  obx_wb_exit(void);
ULONG obx_wb_sigmask(void);
void  obx_wb_handle(void);                           /* AppMessages */
void  obx_wb_message(struct AppMessage *am);
void  obx_wb_refresh(void);                          /* AppIcon on/off after settings */
BOOL  obx_wb_queue(struct ObxJob *job);              /* FALSE: queue full */

/* ---------------------------------------------------------------------- */
/* obx_prefs.c (P8 10)                                                      */
/* ---------------------------------------------------------------------- */

void  obx_prefs_defaults(struct ObxPrefs *p);
BOOL  obx_prefs_load(struct ObxPrefs *p);
BOOL  obx_prefs_save(const struct ObxPrefs *p, BOOL envarc);
BOOL  obx_prefs_window(void);                        /* opens (or brings to front) */
void  obx_prefs_window_close(void);
void  obx_prefs_handle(struct IntuiMessage *im);     /* from obx_ui_handle */
void  obx_prefs_applied(void);                       /* SERVE: apply at once */

#endif /* BT_OBEX_H */
