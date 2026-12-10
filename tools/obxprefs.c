/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

/*
 * File exchange settings and server access, shared by C:BTObex and
 * SYS:Prefs/BoingTooth (P7 section 16.2, P8 section 10 and 20): the
 * ENV:/ENVARC: KEY=VALUE file with its defaults, load and save, and the
 * helpers that talk to, start or open the programs. exec, dos and utility
 * only; the program defines SysBase, DOSBase and UtilityBase (startup.c).
 */

#include <exec/types.h>
#include <exec/memory.h>
#include <exec/ports.h>
#include <dos/dos.h>
#include <dos/dostags.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/utility.h>

#include "libc_min.h"
#include "obxprefs.h"

static const char *const accept_name[4] = { "TRUSTED", "ASK", "ALL", "NEVER" };

#define LINE_MAX_LEN 600
#define SAVE_BUF_LEN 1200
#define PATH_BUF_LEN 300

void obp_defaults(struct ObxPrefs *p)
{
    memset(p, 0, sizeof(*p));
    strcpy(p->inbox, OBX_INBOX_DEFAULT);
    p->accept = OBX_ACC_TRUSTED;
    p->appicon = 1;
    p->progress = 0;
    p->maxsize = 0;
    p->logfile[0] = 0;
}

static BOOL parse_onoff(const char *v, UBYTE *out)
{
    if (!Stricmp((CONST_STRPTR)v, (CONST_STRPTR)"ON") || !Stricmp((CONST_STRPTR)v, (CONST_STRPTR)"YES") ||
        !Stricmp((CONST_STRPTR)v, (CONST_STRPTR)"1") || !Stricmp((CONST_STRPTR)v, (CONST_STRPTR)"TRUE")) {
        *out = 1;
        return TRUE;
    }
    if (!Stricmp((CONST_STRPTR)v, (CONST_STRPTR)"OFF") || !Stricmp((CONST_STRPTR)v, (CONST_STRPTR)"NO") ||
        !Stricmp((CONST_STRPTR)v, (CONST_STRPTR)"0") || !Stricmp((CONST_STRPTR)v, (CONST_STRPTR)"FALSE")) {
        *out = 0;
        return TRUE;
    }
    return FALSE;
}

/* Decimal bytes with an optional K, M or G suffix. */
static BOOL parse_size(const char *v, ULONG *out)
{
    unsigned long long r = 0;
    const char *p = v;

    if (*p < '0' || *p > '9')
        return FALSE;
    while (*p >= '0' && *p <= '9') {
        r = r * 10 + (unsigned long long)(*p - '0');
        if (r > 0xFFFFFFFFULL)
            r = 0xFFFFFFFFULL;
        p++;
    }
    if (*p == 'k' || *p == 'K') {
        r *= 1024ULL;
        p++;
    } else if (*p == 'm' || *p == 'M') {
        r *= 1048576ULL;
        p++;
    } else if (*p == 'g' || *p == 'G') {
        r *= 1073741824ULL;
        p++;
    }
    if (*p)
        return FALSE;
    *out = r > 0xFFFFFFFFULL ? 0xFFFFFFFFUL : (ULONG)r;
    return TRUE;
}

static BOOL key_is(const char *key, const char *name)
{
    return Stricmp((CONST_STRPTR)key, (CONST_STRPTR)name) == 0;
}

static void parse_line(struct ObxPrefs *p, char *line, void (*bad)(const char *key, const char *val))
{
    char *key, *val, *eq, *e;
    UBYTE b;
    ULONG n;
    int i;

    while (*line == ' ' || *line == '\t')
        line++;
    if (*line == 0 || *line == ';' || *line == '\n' || *line == '\r')
        return;
    eq = strchr(line, '=');
    if (!eq)
        return;
    *eq = 0;
    key = line;
    for (e = eq; e > key && (e[-1] == ' ' || e[-1] == '\t'); e--)
        e[-1] = 0;
    val = eq + 1;
    while (*val == ' ' || *val == '\t')
        val++;
    for (e = val + strlen(val); e > val && (e[-1] == '\n' || e[-1] == '\r' || e[-1] == ' ' || e[-1] == '\t'); e--)
        e[-1] = 0;

    if (key_is(key, "INBOX")) {
        if (*val && strlen(val) < sizeof(p->inbox))
            strcpy(p->inbox, val);
        else if (bad)
            bad(key, val);
    } else if (key_is(key, "ACCEPT")) {
        for (i = 0; i < 4; i++)
            if (key_is(val, accept_name[i])) {
                p->accept = (UBYTE)i;
                return;
            }
        if (bad)
            bad(key, val);
    } else if (key_is(key, "APPICON")) {
        if (parse_onoff(val, &b))
            p->appicon = b;
        else if (bad)
            bad(key, val);
    } else if (key_is(key, "PROGRESS")) {
        if (parse_onoff(val, &b))
            p->progress = b;
        else if (bad)
            bad(key, val);
    } else if (key_is(key, "MAXSIZE")) {
        if (parse_size(val, &n))
            p->maxsize = n;
        else if (bad)
            bad(key, val);
    } else if (key_is(key, "LOGFILE")) {
        if (strlen(val) < sizeof(p->logfile))
            strcpy(p->logfile, val);
        else if (bad)
            bad(key, val);
    }
}

BOOL obp_load(struct ObxPrefs *p, BOOL saved, void (*bad)(const char *key, const char *val))
{
    char *line;
    BPTR fh = 0;

    obp_defaults(p);
    if (!saved)
        fh = Open((CONST_STRPTR)OBX_PREFS_ENV, MODE_OLDFILE);
    if (!fh)
        fh = Open((CONST_STRPTR)OBX_PREFS_ENVARC, MODE_OLDFILE);   /* ENV: not filled yet */
    if (!fh)
        return TRUE;                                               /* missing file = defaults */
    line = (char *)AllocVec(LINE_MAX_LEN, MEMF_PUBLIC);
    if (!line) {
        Close(fh);
        return FALSE;
    }
    while (FGets(fh, (STRPTR)line, LINE_MAX_LEN))
        parse_line(p, line, bad);
    FreeVec(line);
    Close(fh);
    return TRUE;
}

/* Creates the folder of a file path when it is missing (one level). */
static void ensure_dir(const char *file)
{
    char dir[PATH_BUF_LEN];
    char *s;
    BPTR l;

    strncpy(dir, file, sizeof(dir) - 1);
    dir[sizeof(dir) - 1] = 0;
    s = strrchr(dir, '/');
    if (!s)
        return;
    *s = 0;
    l = Lock((CONST_STRPTR)dir, ACCESS_READ);
    if (l)
        UnLock(l);
    else {
        l = CreateDir((CONST_STRPTR)dir);
        if (l)
            UnLock(l);
    }
}

static BOOL write_file(const char *path, const char *buf, LONG len)
{
    BPTR fh;
    BOOL ok;

    ensure_dir(path);
    fh = Open((CONST_STRPTR)path, MODE_NEWFILE);
    if (!fh)
        return FALSE;
    ok = Write(fh, (APTR)buf, len) == len;
    if (!Close(fh))
        ok = FALSE;
    return ok;
}

BOOL obp_save(const struct ObxPrefs *p, BOOL envarc)
{
    char *buf;
    LONG len;
    BOOL ok;
    UBYTE acc = p->accept < 4 ? p->accept : OBX_ACC_TRUSTED;

    buf = (char *)AllocVec(SAVE_BUF_LEN, MEMF_PUBLIC);
    if (!buf)
        return FALSE;
    len = (LONG)snprintf(buf, SAVE_BUF_LEN,
                         "; BTObex settings (written by the BoingTooth preferences)\n"
                         "INBOX=%s\n"
                         "ACCEPT=%s\n"
                         "APPICON=%s\n"
                         "PROGRESS=%s\n"
                         "MAXSIZE=%lu\n"
                         "LOGFILE=%s\n",
                         p->inbox, accept_name[acc], p->appicon ? "ON" : "OFF",
                         p->progress ? "ON" : "OFF", (unsigned long)p->maxsize, p->logfile);
    if (len < 0 || len >= SAVE_BUF_LEN)
        len = SAVE_BUF_LEN - 1;
    ok = write_file(OBX_PREFS_ENV, buf, len);
    if (envarc && !write_file(OBX_PREFS_ENVARC, buf, len))
        ok = FALSE;
    FreeVec(buf);
    return ok;
}

BOOL obp_equal(const struct ObxPrefs *a, const struct ObxPrefs *b)
{
    return strcmp(a->inbox, b->inbox) == 0 && a->accept == b->accept && a->appicon == b->appicon &&
           a->progress == b->progress && a->maxsize == b->maxsize && strcmp(a->logfile, b->logfile) == 0;
}

/* ---------------------------------------------------------------------- */
/* The server and the preferences program                                   */
/* ---------------------------------------------------------------------- */

BOOL obp_server_running(void)
{
    BOOL r;

    Forbid();
    r = FindPort((CONST_STRPTR)OBX_PORT_NAME) != NULL;
    Permit();
    return r;
}

/* Sends m to the named public port and waits for the reply; FALSE when the
   port does not exist or no reply port can be made. */
static BOOL port_call(const char *name, struct ObxMsg *m, BOOL *noport)
{
    struct MsgPort *reply, *port;

    *noport = FALSE;
    reply = CreateMsgPort();
    if (!reply)
        return FALSE;
    m->msg.mn_Node.ln_Type = NT_MESSAGE;
    m->msg.mn_ReplyPort = reply;
    m->msg.mn_Length = sizeof(*m);
    Forbid();
    port = FindPort((CONST_STRPTR)name);
    if (port)
        PutMsg(port, &m->msg);
    Permit();
    if (!port) {
        DeleteMsgPort(reply);
        *noport = TRUE;
        return FALSE;
    }
    WaitPort(reply);
    GetMsg(reply);
    DeleteMsgPort(reply);
    return TRUE;
}

LONG obp_server_cmd(struct ObxMsg *m)
{
    BOOL noport;

    m->result = OBX_R_NOMEM;
    if (!port_call(OBX_PORT_NAME, m, &noport))
        return noport ? OBX_R_NOSERVER : OBX_R_NOMEM;
    return m->result;
}

BOOL obp_server_start(void)
{
    BPTR in, out;
    LONG rc;
    int i;

    if (obp_server_running())
        return TRUE;
    in = Open((CONST_STRPTR)"NIL:", MODE_OLDFILE);
    out = Open((CONST_STRPTR)"NIL:", MODE_NEWFILE);
    if (!in || !out) {
        if (in)
            Close(in);
        if (out)
            Close(out);
        return FALSE;
    }
    rc = SystemTags((CONST_STRPTR)OBX_SERVER_CMD,
                    SYS_Asynch, TRUE,
                    SYS_Input, in,
                    SYS_Output, out,
                    NP_StackSize, OBX_SERVER_STACK,
                    TAG_DONE);
    if (rc == -1) {                       /* not started: the handles are still ours */
        Close(in);
        Close(out);
        return FALSE;
    }
    for (i = 0; i < OBX_SERVER_WAIT_S * 5; i++) {
        if (obp_server_running())
            return TRUE;
        Delay(10);
    }
    return obp_server_running();
}

BOOL obp_prefs_open(void)
{
    struct ObxMsg m;
    BOOL noport;
    BPTR in, out;
    LONG rc;

    memset(&m, 0, sizeof(m));
    m.cmd = OBX_MSG_OPENFILES;
    if (port_call(OBP_PREFS_PORT_NAME, &m, &noport))
        return TRUE;
    if (!noport)
        return FALSE;
    in = Open((CONST_STRPTR)"NIL:", MODE_OLDFILE);
    out = Open((CONST_STRPTR)"NIL:", MODE_NEWFILE);
    if (!in || !out) {
        if (in)
            Close(in);
        if (out)
            Close(out);
        return FALSE;
    }
    rc = SystemTags((CONST_STRPTR)OBX_PREFS_CMD,
                    SYS_Asynch, TRUE,
                    SYS_Input, in,
                    SYS_Output, out,
                    TAG_DONE);
    if (rc == -1) {
        Close(in);
        Close(out);
        return FALSE;
    }
    return TRUE;
}
