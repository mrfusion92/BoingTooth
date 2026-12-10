/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

/*
 * C:BTObex - OBEX Object Push for boingtooth.device (P8 section 12):
 *
 *   BTObex SERVE [INBOX=dir]        receive files, AppIcon, until STOP / Ctrl-C
 *   BTObex STOP                     ask the running SERVE to quit
 *   BTObex SEND TO=device FILES=..  push files to a device
 *   BTObex SETTINGS                 settings window
 *
 * Return codes: 0 ok, 5 nothing to do / refused / skipped / not running,
 * 10 failure (connection, device, file), 20 bad arguments or no device.
 * Started from Workbench (double-click) it is SETTINGS.
 *
 * This file holds the program flows, the global state, the library bases and
 * the console / log output. The device side is obx_dev.c, the event loop
 * obx_loop.c.
 */

#include <exec/types.h>
#include <exec/memory.h>
#include <exec/nodes.h>
#include <exec/ports.h>
#include <exec/execbase.h>
#include <dos/dos.h>
#include <dos/dosextens.h>
#include <dos/dosasl.h>
#include <dos/rdargs.h>
#include <utility/date.h>
#include <workbench/startup.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/utility.h>

#include <stdarg.h>

#include "obex.h"
#include "config.h"
#include "libc_min.h"

static const char version[] __attribute__((used)) = VERSION_STRING;

/* ---------------------------------------------------------------------- */
/* Globals                                                                  */
/* ---------------------------------------------------------------------- */

struct ObxGlobals obx_g;

struct IntuitionBase *IntuitionBase;
struct GfxBase       *GfxBase;
struct Library       *GadToolsBase;
struct Library       *WorkbenchBase;
struct Library       *IconBase;
struct Library       *AslBase;
struct Library       *LocaleBase;

extern struct ExecBase   *SysBase;
extern struct DosLibrary *DOSBase;
extern struct Library    *UtilityBase;

#define TEMPLATE "SERVE/S,STOP/S,SEND/S,SETTINGS/S,TO/K,INBOX/K,QUIET/S,FILES/M"

enum { A_SERVE, A_STOP, A_SEND, A_SETTINGS, A_TO, A_INBOX, A_QUIET, A_FILES, A_COUNT };

#define USAGE \
    "Usage: BTObex SERVE [INBOX=dir]\n" \
    "       BTObex STOP\n" \
    "       BTObex SEND TO=device FILES=file... [QUIET]\n" \
    "       BTObex SETTINGS\n" \
    "TO is a paired device (name, alias or the start of one) or an address.\n" \
    "SERVE needs a 16 KB stack: Stack 16384 before it, or in S:User-Startup\n" \
    "  Run >NIL: Stack 16384 +\n" \
    "  C:BTObex SERVE\n"

static BOOL ui_libs;        /* intuition, graphics and gadtools are open        */
static BOOL ui_ok;          /* obx_ui_init() succeeded                          */
static BOOL job_cancelled;
static struct ObxJob *run_job;

static void minlist_init(struct MinList *l)
{
    l->mlh_Head = (struct MinNode *)&l->mlh_Tail;
    l->mlh_Tail = NULL;
    l->mlh_TailPred = (struct MinNode *)&l->mlh_Head;
}

void obx_assert_failed(void)
{
    obx_g.assert_hits++;
}

/* ---------------------------------------------------------------------- */
/* Formatting: RawDoFmt with the C-style argument list normalised            */
/* ---------------------------------------------------------------------- */

/* RawDoFmt reads 16-bit values for %d / %c without the l modifier and has
   no %% : this converts the C va_list into a LONG data stream. Supported:
   %s %c %d %u %x %X (all passed as 32-bit, l optional), flags - and 0,
   width, .limit, %%. Every %s is limited to 255 characters. */

#define FMT_MAXARGS   12
#define FMT_STR_LIMIT ".255"

static char fmt_in[512];
static char fmt_out[4096];      /* 12 strings of 255 plus the format text fit */

/* move.b d0,(a3)+ ; rts : the usual sprintf putch routine */
static const UBYTE putch_stub[4] = { 0x16, 0xC0, 0x4E, 0x75 };

static void vformat(char *buf, ULONG size, const char *fmt, va_list ap)
{
    LONG args[FMT_MAXARGS];
    char chars[FMT_MAXARGS][2];
    UWORD na = 0, nc = 0;
    char *o = fmt_in;
    char *oend = fmt_in + sizeof(fmt_in) - 16;
    const char *p = fmt;
    ULONG n;

    if (!size)
        return;
    while (*p && o < oend && na < FMT_MAXARGS) {
        BOOL dot = FALSE, lng = FALSE;
        char t;

        if (*p != '%') {
            *o++ = *p++;
            continue;
        }
        p++;
        if (*p == '%') {                /* RawDoFmt has no %%: print it as a string */
            chars[nc][0] = '%';
            chars[nc][1] = 0;
            args[na++] = (LONG)chars[nc++];
            *o++ = '%';
            *o++ = 's';
            p++;
            continue;
        }
        *o++ = '%';
        while (*p && o < oend && (*p == '-' || *p == '.' || (*p >= '0' && *p <= '9'))) {
            if (*p == '.')
                dot = TRUE;
            *o++ = *p++;
        }
        if (*p == 'l') {
            lng = TRUE;
            p++;
        }
        (void)lng;
        t = *p;
        if (!t)
            break;
        p++;
        switch (t) {
        case 's': {
            const char *sv = va_arg(ap, const char *);

            if (!sv)
                sv = "(null)";
            args[na++] = (LONG)sv;
            if (!dot) {
                const char *l = FMT_STR_LIMIT;

                while (*l)
                    *o++ = *l++;
            }
            *o++ = 's';
            break;
        }
        case 'c': {
            int c = va_arg(ap, int);

            if (nc >= FMT_MAXARGS)
                nc = FMT_MAXARGS - 1;
            chars[nc][0] = (char)c;
            chars[nc][1] = 0;
            args[na++] = (LONG)chars[nc++];
            *o++ = 's';
            break;
        }
        case 'd':
        case 'u':
        case 'x':
        case 'X':
            args[na++] = va_arg(ap, long);
            *o++ = 'l';
            *o++ = (t == 'X') ? 'x' : t;
            break;
        default:
            *o++ = t;
            break;
        }
    }
    *o = 0;
    RawDoFmt((CONST_STRPTR)fmt_in, (APTR)args, (void (*)())putch_stub, (APTR)fmt_out);
    fmt_out[sizeof(fmt_out) - 1] = 0;
    n = strlen(fmt_out);
    if (n >= size)
        n = size - 1;
    memcpy(buf, fmt_out, n);
    buf[n] = 0;
}

void obx_sprintf(char *buf, ULONG size, const char *fmt, ...)
{
    va_list ap;

    va_start(ap, fmt);
    vformat(buf, size, fmt, ap);
    va_end(ap);
}

/* ---------------------------------------------------------------------- */
/* Console and log                                                          */
/* ---------------------------------------------------------------------- */

/* Output() is 0 when started from Workbench and a NIL: handle (no handler
   port) after Run >NIL: : nothing is written there. */
static BOOL out_usable(BPTR fh)
{
    struct FileHandle *f;

    if (!fh)
        return FALSE;
    f = (struct FileHandle *)BADDR(fh);
    return f->fh_Type != NULL;
}

void obx_say(const char *fmt, ...)
{
    char buf[512];
    BPTR out;
    va_list ap;

    va_start(ap, fmt);
    vformat(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    out = Output();
    if (out_usable(out))
        Write(out, (CONST_APTR)buf, (LONG)strlen(buf));
}

static char logname[OBX_PATH_MAX];      /* file obx_g.logfh was opened for */

/* Keeps obx_g.logfh in step with the LOGFILE setting (it may change at any
   time through the settings window). */
static void log_sync(void)
{
    const char *want = obx_g.prefs.logfile;

    if (strcmp(logname, want) == 0)
        return;
    if (obx_g.logfh) {
        Close(obx_g.logfh);
        obx_g.logfh = 0;
    }
    strncpy(logname, want, sizeof(logname) - 1);
    logname[sizeof(logname) - 1] = 0;
    if (want[0]) {
        BPTR fh = Open((CONST_STRPTR)want, MODE_READWRITE);

        if (fh) {
            Seek(fh, 0, OFFSET_END);
            obx_g.logfh = fh;
        } else {
            obx_say("BTObex: cannot open the log file '%s'\n", want);
        }
    }
}

static void log_close(void)
{
    if (obx_g.logfh) {
        Close(obx_g.logfh);
        obx_g.logfh = 0;
    }
    logname[0] = 0;
}

/* One line to Output() (when usable) and, in SERVE, to LOGFILE with a time
   stamp "[2026-12-10 15:30:02] ". The message may or may not end in \n. */
void obx_log(const char *fmt, ...)
{
    char msg[512], stamp[32];
    BPTR out;
    ULONG len;
    va_list ap;

    va_start(ap, fmt);
    vformat(msg, sizeof(msg), fmt, ap);
    va_end(ap);
    len = strlen(msg);
    while (len && (msg[len - 1] == '\n' || msg[len - 1] == '\r'))
        msg[--len] = 0;

    out = Output();
    if (out_usable(out)) {
        Write(out, (CONST_APTR)msg, (LONG)len);
        Write(out, (CONST_APTR)"\n", 1);
    }

    if (obx_g.serve) {
        log_sync();
        if (obx_g.logfh) {
            struct DateStamp ds;
            struct ClockData cd;

            DateStamp(&ds);
            Amiga2Date((ULONG)ds.ds_Days * 86400UL + (ULONG)ds.ds_Minute * 60UL + (ULONG)ds.ds_Tick / 50UL, &cd);
            obx_sprintf(stamp, sizeof(stamp), "[%04ld-%02ld-%02ld %02ld:%02ld:%02ld] ",
                        (LONG)cd.year, (LONG)cd.month, (LONG)cd.mday,
                        (LONG)cd.hour, (LONG)cd.min, (LONG)cd.sec);
            Write(obx_g.logfh, (CONST_APTR)stamp, (LONG)strlen(stamp));
            Write(obx_g.logfh, (CONST_APTR)msg, (LONG)len);
            Write(obx_g.logfh, (CONST_APTR)"\n", 1);
        }
    }
}

/* ---------------------------------------------------------------------- */
/* Public port (single instance)                                            */
/* ---------------------------------------------------------------------- */

/* Creates and adds the "BTObex" port. 1 = ok, 0 = another instance owns it,
   -1 = out of memory. */
static LONG pubport_create(void)
{
    struct MsgPort *p = CreateMsgPort();
    BOOL dup;

    if (!p)
        return -1;
    p->mp_Node.ln_Name = (char *)OBX_PORT_NAME;
    p->mp_Node.ln_Pri = 0;
    Forbid();
    dup = FindPort((CONST_STRPTR)OBX_PORT_NAME) != NULL;
    if (!dup)
        AddPort(p);
    Permit();
    if (dup) {
        DeleteMsgPort(p);
        return 0;
    }
    obx_g.pubport = p;
    return 1;
}

/* Removes the port; messages that arrived meanwhile are answered. */
static void pubport_remove(void)
{
    struct ObxMsg *m;

    if (!obx_g.pubport)
        return;
    Forbid();
    RemPort(obx_g.pubport);
    while ((m = (struct ObxMsg *)GetMsg(obx_g.pubport)) != NULL) {
        m->result = OBX_RC_WARN;
        ReplyMsg(&m->msg);
    }
    Permit();
    DeleteMsgPort(obx_g.pubport);
    obx_g.pubport = NULL;
}

/* SERVE side: one message from the public port; answers it. */
void obx_pub_message(struct ObxMsg *m)
{
    switch (m->cmd) {
    case OBX_MSG_QUIT:
        obx_g.quit = 1;
        m->result = OBX_RC_OK;
        break;
    case OBX_MSG_SETTINGS:
        m->result = obx_prefs_window() ? OBX_RC_OK : OBX_RC_ERROR;
        break;
    case OBX_MSG_RELOAD:
        obx_prefs_load(&obx_g.prefs);
        obx_fs_check_inbox();
        obx_prefs_applied();
        m->result = OBX_RC_OK;
        break;
    default:
        m->result = OBX_RC_FAIL;
        break;
    }
    ReplyMsg(&m->msg);
}

/* Sends cmd to the running server and waits for its answer (OBX_STOP_WAIT_S).
   *found = FALSE when there is no server. Returns the result code. */
static LONG pub_call(ULONG cmd, BOOL *found)
{
    struct MsgPort *reply, *port;
    struct ObxMsg *m;
    BOOL replied = FALSE, safe = FALSE;
    LONG rc;
    UWORD i;

    *found = FALSE;
    reply = CreateMsgPort();
    m = (struct ObxMsg *)AllocVec(sizeof(struct ObxMsg), MEMF_PUBLIC | MEMF_CLEAR);
    if (!reply || !m) {
        if (m)
            FreeVec(m);
        if (reply)
            DeleteMsgPort(reply);
        obx_say("BTObex: out of memory\n");
        return OBX_RC_ERROR;
    }
    m->msg.mn_Node.ln_Type = NT_MESSAGE;
    m->msg.mn_Length = sizeof(struct ObxMsg);
    m->msg.mn_ReplyPort = reply;
    m->cmd = cmd;
    m->result = OBX_RC_ERROR;

    Forbid();
    port = FindPort((CONST_STRPTR)OBX_PORT_NAME);
    if (port)
        PutMsg(port, &m->msg);
    Permit();
    if (!port) {
        FreeVec(m);
        DeleteMsgPort(reply);
        return OBX_RC_OK;
    }
    *found = TRUE;

    for (i = 0; i < OBX_STOP_WAIT_S * 10; i++) {
        if (GetMsg(reply)) {
            replied = TRUE;
            break;
        }
        if (SetSignal(0, 0) & SIGBREAKF_CTRL_C)
            break;
        Delay(5);
    }
    if (!replied) {
        /* Give up. If the server has not picked the message up it is taken
           back; if it holds it, the memory and the port are left alone and
           the port stops signalling this task (it may reply later). */
        Forbid();
        if (m->msg.mn_Node.ln_Type == NT_REPLYMSG) {
            replied = TRUE;
        } else {
            struct MsgPort *p = FindPort((CONST_STRPTR)OBX_PORT_NAME);

            if (p) {
                struct Node *n;

                for (n = p->mp_MsgList.lh_Head; n->ln_Succ; n = n->ln_Succ) {
                    if (n == &m->msg.mn_Node) {
                        Remove(n);
                        safe = TRUE;
                        break;
                    }
                }
            }
            if (!safe)
                reply->mp_Flags = PA_IGNORE;
        }
        Permit();
    }
    if (replied || safe) {
        rc = replied ? m->result : OBX_RC_ERROR;
        FreeVec(m);
        DeleteMsgPort(reply);
    } else {
        rc = OBX_RC_ERROR;
    }
    if (!replied)
        obx_say("BTObex: the running BTObex does not answer\n");
    return rc;
}

/* ---------------------------------------------------------------------- */
/* Libraries, loop and UI start-up shared by the commands                    */
/* ---------------------------------------------------------------------- */

static void close_libs(void)
{
    if (LocaleBase)     { CloseLibrary(LocaleBase);              LocaleBase = NULL; }
    if (AslBase)        { CloseLibrary(AslBase);                 AslBase = NULL; }
    if (IconBase)       { CloseLibrary(IconBase);                IconBase = NULL; }
    if (WorkbenchBase)  { CloseLibrary(WorkbenchBase);           WorkbenchBase = NULL; }
    if (GadToolsBase)   { CloseLibrary(GadToolsBase);            GadToolsBase = NULL; }
    if (GfxBase)        { CloseLibrary((struct Library *)GfxBase);       GfxBase = NULL; }
    if (IntuitionBase)  { CloseLibrary((struct Library *)IntuitionBase); IntuitionBase = NULL; }
    ui_libs = FALSE;
}

/* need_ui: intuition, graphics and gadtools are required (SERVE, SETTINGS),
   and the optional workbench, icon and asl are tried. Shell sends open the
   same ones only if available. locale is always optional. */
static BOOL open_libs(BOOL need_ui)
{
    IntuitionBase = (struct IntuitionBase *)OpenLibrary((CONST_STRPTR)"intuition.library", 37);
    GfxBase = (struct GfxBase *)OpenLibrary((CONST_STRPTR)"graphics.library", 37);
    GadToolsBase = OpenLibrary((CONST_STRPTR)"gadtools.library", 37);
    ui_libs = IntuitionBase && GfxBase && GadToolsBase;
    if (need_ui && !ui_libs) {
        obx_say("BTObex: intuition, graphics and gadtools.library 37 or newer are needed\n");
        close_libs();
        return FALSE;
    }
    if (need_ui) {
        WorkbenchBase = OpenLibrary((CONST_STRPTR)"workbench.library", 37);
        IconBase = OpenLibrary((CONST_STRPTR)"icon.library", 37);
        AslBase = OpenLibrary((CONST_STRPTR)"asl.library", 37);
    }
    LocaleBase = OpenLibrary((CONST_STRPTR)"locale.library", 38);
    return TRUE;
}

static BOOL common_init(BOOL need_ui)
{
    minlist_init(&obx_g.sessions);
    minlist_init(&obx_g.jobs);
    obx_prefs_defaults(&obx_g.prefs);

    if (!open_libs(need_ui))
        return FALSE;
    if (!obx_loop_init()) {
        obx_say("BTObex: cannot open timer.device\n");
        close_libs();
        return FALSE;
    }
    if (ui_libs) {
        ui_ok = obx_ui_init() ? TRUE : FALSE;
        if (!ui_ok && need_ui) {
            obx_say("BTObex: cannot set up the user interface\n");
            obx_loop_exit();
            close_libs();
            return FALSE;
        }
    }
    return TRUE;
}

static void common_exit(void)
{
    if (ui_ok) {
        obx_ui_exit();
        ui_ok = FALSE;
    }
    obx_loop_exit();
    log_close();
    close_libs();
}

/* ---------------------------------------------------------------------- */
/* STOP                                                                     */
/* ---------------------------------------------------------------------- */

static LONG do_stop(LONG *args)
{
    BOOL found;
    LONG rc = pub_call(OBX_MSG_QUIT, &found);

    if (!found) {
        obx_say("BTObex: not running\n");
        return OBX_RC_WARN;
    }
    if (rc == OBX_RC_OK && !args[A_QUIET])
        obx_say("BTObex: stopping\n");
    return rc;
}

/* ---------------------------------------------------------------------- */
/* SETTINGS                                                                 */
/* ---------------------------------------------------------------------- */

static BOOL settings_idle(void)
{
    return obx_g.prefs_win != NULL;
}

static LONG do_settings(void)
{
    BOOL found;
    LONG rc = pub_call(OBX_MSG_SETTINGS, &found);

    if (found)
        return rc;          /* the running server opened its window */

    if (!common_init(TRUE))
        return OBX_RC_FAIL;
    obx_prefs_load(&obx_g.prefs);
    if (!obx_prefs_window()) {
        obx_say("BTObex: cannot open the settings window\n");
        rc = OBX_RC_ERROR;
    } else {
        rc = OBX_RC_OK;
        obx_loop_run(0, settings_idle);
        obx_prefs_window_close();
    }
    common_exit();
    return rc;
}

/* ---------------------------------------------------------------------- */
/* SERVE                                                                    */
/* ---------------------------------------------------------------------- */

static LONG do_serve(LONG *args)
{
    LONG rc = OBX_RC_OK, pr;
    BOOL wb_up = FALSE, dev_up = FALSE;
    struct Process *me;
    ULONG stack;
    ULONG sig;

    pr = pubport_create();
    if (pr == 0) {
        obx_say("BTObex: already running\n");
        return OBX_RC_WARN;
    }
    if (pr < 0) {
        obx_say("BTObex: out of memory\n");
        return OBX_RC_ERROR;
    }
    if (!common_init(TRUE)) {
        pubport_remove();
        return OBX_RC_FAIL;
    }

    obx_g.serve = 1;
    obx_prefs_load(&obx_g.prefs);
    if (args[A_INBOX]) {
        strncpy(obx_g.inbox_override, (const char *)args[A_INBOX], sizeof(obx_g.inbox_override) - 1);
        obx_g.inbox_override[sizeof(obx_g.inbox_override) - 1] = 0;
    }

    me = (struct Process *)FindTask(NULL);
    stack = (ULONG)me->pr_Task.tc_SPUpper - (ULONG)me->pr_Task.tc_SPLower;
    if (stack < OBX_STACK_MIN)
        obx_log("Warning: the stack is %lu bytes, %lu are needed (use Stack 16384 first)",
                stack, (ULONG)(OBX_STACK_MIN + 4096));

    obx_fs_check_inbox();

    if (!obx_dev_init(TRUE)) {
        rc = OBX_RC_FAIL;
        goto out;
    }
    dev_up = TRUE;
    wb_up = obx_wb_init() ? TRUE : FALSE;
    obx_dev_apply_prefs();

    obx_log("BTObex serving, inbox '%s'", obx_fs_inbox());
    sig = obx_loop_run(0, NULL);
    if (sig & SIGBREAKF_CTRL_C)
        obx_log("***Break");

out:
    pubport_remove();
    if (wb_up)
        obx_wb_exit();
    if (dev_up)
        obx_dev_exit();
    if (rc == OBX_RC_OK)
        obx_log("BTObex stopped");
    common_exit();
    return rc;
}

/* ---------------------------------------------------------------------- */
/* SEND                                                                     */
/* ---------------------------------------------------------------------- */

static void free_files(char **files)
{
    ULONG i;

    if (!files)
        return;
    for (i = 0; files[i]; i++)
        FreeVec(files[i]);
    FreeVec(files);
}

/* Adds one path (copied) to the growing NULL-terminated list. */
static BOOL files_add(char ***list, ULONG *count, ULONG *cap, const char *path)
{
    char *copy;

    if (*count + 1 >= *cap) {
        ULONG ncap = *cap ? *cap * 2 : 16;
        char **nl = (char **)AllocVec((ncap + 1) * sizeof(char *), MEMF_PUBLIC | MEMF_CLEAR);

        if (!nl)
            return FALSE;
        if (*list) {
            CopyMem(*list, nl, *count * sizeof(char *));
            FreeVec(*list);
        }
        *list = nl;
        *cap = ncap;
    }
    copy = (char *)AllocVec(strlen(path) + 1, MEMF_PUBLIC);
    if (!copy)
        return FALSE;
    strcpy(copy, path);
    (*list)[(*count)++] = copy;
    (*list)[*count] = NULL;
    return TRUE;
}

/* Expands the FILES patterns with MatchFirst/MatchNext. Drawers are skipped
   with a note, patterns that match nothing are reported. Returns the number
   of files; *out is the list (NULL when empty). */
static ULONG expand_files(char **patterns, char ***out, ULONG *skipped, ULONG *missing)
{
    struct AnchorPath *ap;
    char **list = NULL;
    ULONG count = 0, cap = 0, i;
    BOOL broke = FALSE, nomem = FALSE;
    char full[OBX_PATH_MAX];

    *out = NULL;
    *skipped = 0;
    *missing = 0;
    if (!patterns)
        return 0;
    ap = (struct AnchorPath *)AllocVec(sizeof(struct AnchorPath) + OBX_PATH_MAX, MEMF_PUBLIC | MEMF_CLEAR);
    if (!ap) {
        obx_say("BTObex: out of memory\n");
        return 0;
    }
    for (i = 0; patterns[i] && !broke && !nomem; i++) {
        ULONG found = 0;
        LONG err;

        memset(ap, 0, sizeof(struct AnchorPath));
        ap->ap_Strlen = OBX_PATH_MAX;
        ap->ap_BreakBits = SIGBREAKF_CTRL_C;
        err = MatchFirst((CONST_STRPTR)patterns[i], ap);
        while (err == 0) {
            if (ap->ap_Info.fib_DirEntryType > 0) {
                obx_say("BTObex: '%s' is a drawer, skipped\n", ap->ap_Buf);
                (*skipped)++;
            } else {
                BPTR lock = Lock((CONST_STRPTR)ap->ap_Buf, SHARED_LOCK);
                BOOL ok = FALSE;

                if (lock) {
                    ok = NameFromLock(lock, (STRPTR)full, sizeof(full)) != 0;
                    UnLock(lock);
                }
                if (!ok) {
                    strncpy(full, (const char *)ap->ap_Buf, sizeof(full) - 1);
                    full[sizeof(full) - 1] = 0;
                }
                if (!files_add(&list, &count, &cap, full)) {
                    nomem = TRUE;
                    break;
                }
                found++;
            }
            err = MatchNext(ap);
        }
        MatchEnd(ap);
        if (nomem)
            break;
        if (err == ERROR_BREAK) {
            broke = TRUE;
        } else if (err != ERROR_NO_MORE_ENTRIES && err != 0) {
            obx_say("BTObex: cannot read '%s'\n", patterns[i]);
            (*missing)++;
        } else if (found == 0 && *skipped == 0) {
            obx_say("BTObex: nothing matches '%s'\n", patterns[i]);
            (*missing)++;
        }
    }
    FreeVec(ap);
    if (nomem) {
        obx_say("BTObex: out of memory\n");
        free_files(list);
        (*missing)++;
        return 0;
    }
    if (broke) {
        obx_say("BTObex: ***Break\n");
        free_files(list);
        *missing = 1;
        return 0;
    }
    *out = list;
    return count;
}

static BOOL send_idle(void)
{
    return run_job && !run_job->done;
}

static LONG do_send(LONG *args)
{
    char **files = NULL;
    ULONG nfiles, skipped = 0, missing = 0;
    UBYTE addr[6];
    char peer[OBX_PEER_MAX];
    struct ObxJob *job;
    BOOL quiet = args[A_QUIET] != 0, dev_up = FALSE;
    LONG rc;

    if (!common_init(FALSE))
        return OBX_RC_ERROR;

    nfiles = expand_files((char **)args[A_FILES], &files, &skipped, &missing);
    if (nfiles == 0) {
        if (!missing && !skipped)
            obx_say("BTObex: no files to send\n");
        else if (!missing)
            obx_say("BTObex: nothing to send\n");
        rc = missing ? OBX_RC_ERROR : OBX_RC_WARN;
        goto out;
    }

    if (!obx_dev_init(FALSE)) {
        rc = OBX_RC_ERROR;
        goto out;
    }
    dev_up = TRUE;
    if (!obx_dev_resolve((const char *)args[A_TO], addr, peer, sizeof(peer))) {
        rc = OBX_RC_ERROR;
        goto out;
    }

    job = obx_job_new(OBX_UI_SHELL, addr, peer, files);
    if (!job) {
        obx_say("BTObex: out of memory\n");
        rc = OBX_RC_ERROR;
        goto out;
    }
    files = NULL;                       /* owned by the job now */
    job->quiet = quiet ? 1 : 0;
    job->skipped += skipped;
    if (!quiet)
        obx_say("Sending %lu file(s) to %s\n", nfiles, peer);

    obx_g.cur_job = job;
    run_job = job;
    job_cancelled = FALSE;
    if (!obx_job_start(job)) {
        rc = job->rc ? job->rc : OBX_RC_ERROR;
    } else {
        for (;;) {
            ULONG sig = obx_loop_run(0, send_idle);

            if (job->done)
                break;
            if (sig & SIGBREAKF_CTRL_C) {
                if (!job_cancelled) {
                    job_cancelled = TRUE;
                    obx_job_cancel(job);        /* ABORT, then DISCONNECT */
                } else {
                    obx_session_end_all(OBX_END_ABORTED);
                    break;                      /* second Ctrl-C: do not wait */
                }
            } else {
                break;                          /* loop ended for another reason */
            }
        }
        rc = job->rc;
        if (job_cancelled)
            rc = OBX_RC_ERROR;
        if (!quiet)
            obx_say("%lu sent, %lu refused, %lu failed, %lu skipped\n",
                    job->sent, job->refused, job->failed, job->skipped);
    }
    if (skipped && rc < OBX_RC_WARN)
        rc = OBX_RC_WARN;
    if (missing && rc < OBX_RC_ERROR)
        rc = OBX_RC_ERROR;
    obx_session_end_all(OBX_END_STOPPED);
    run_job = NULL;
    obx_g.cur_job = NULL;
    obx_job_free(job);

out:
    free_files(files);
    if (dev_up)
        obx_dev_exit();
    common_exit();
    return rc;
}

/* ---------------------------------------------------------------------- */
/* Entry                                                                    */
/* ---------------------------------------------------------------------- */

LONG app_main(struct WBStartup *wb)
{
    LONG args[A_COUNT];
    struct RDArgs *rda;
    LONG rc, actions;

    memset(args, 0, sizeof(args));
    if (wb) {                           /* double-click on C:BTObex */
        args[A_SETTINGS] = 1;
        return do_settings();
    }

    rda = ReadArgs((CONST_STRPTR)TEMPLATE, args, NULL);
    if (!rda) {
        PrintFault(IoErr(), (CONST_STRPTR)"BTObex");
        obx_say(USAGE);
        return OBX_RC_FAIL;
    }

    actions = (args[A_SERVE] ? 1 : 0) + (args[A_STOP] ? 1 : 0) + (args[A_SEND] ? 1 : 0) +
              (args[A_SETTINGS] ? 1 : 0);
    if (actions != 1) {
        obx_say(USAGE);
        rc = OBX_RC_FAIL;
    } else if (args[A_SEND] && (!args[A_TO] || !args[A_FILES])) {
        obx_say("BTObex: SEND needs TO and FILES\n" USAGE);
        rc = OBX_RC_FAIL;
    } else if (args[A_SERVE]) {
        rc = do_serve(args);
    } else if (args[A_STOP]) {
        rc = do_stop(args);
    } else if (args[A_SEND]) {
        rc = do_send(args);
    } else {
        rc = do_settings();
    }
    FreeArgs(rda);
    return rc;
}
