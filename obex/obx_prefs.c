/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

/*
 * C:BTObex settings (P8 section 10): the ENV:/ENVARC: KEY=VALUE file, its
 * defaults, load and save, and the GadTools settings window.
 *
 * The window shares obx_g.idcmp with the other windows of the program: it is
 * opened with IDCMP 0, then gets the shared UserPort and ModifyIDCMP(), and is
 * closed with the usual strip-messages-then-close sequence. obx_ui.c reads
 * the IntuiMessages with GT_GetIMsg(), passes the ones of obx_g.prefs_win to
 * obx_prefs_handle() and replies them with GT_ReplyIMsg() afterwards: the
 * handler never replies, and may close the window.
 */

#include <exec/types.h>
#include <exec/memory.h>
#include <dos/dos.h>
#include <graphics/text.h>
#include <intuition/intuition.h>
#include <intuition/gadgetclass.h>
#include <intuition/screens.h>
#include <libraries/gadtools.h>
#include <libraries/asl.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/intuition.h>
#include <proto/graphics.h>
#include <proto/gadtools.h>
#include <proto/asl.h>

#include "obex.h"
#include "libc_min.h"

/* ---------------------------------------------------------------------- */
/* Defaults, load, save                                                     */
/* ---------------------------------------------------------------------- */

static const char *const accept_name[4] = { "TRUSTED", "ASK", "ALL", "NEVER" };

void obx_prefs_defaults(struct ObxPrefs *p)
{
    memset(p, 0, sizeof(*p));
    strcpy(p->inbox, OBX_INBOX_DEFAULT);
    p->accept = OBX_ACC_TRUSTED;
    p->appicon = 1;
    p->progress = 0;
    p->maxsize = 0;
    p->logfile[0] = 0;
}

static void bad_value(const char *key, const char *val)
{
    obx_say("BTObex: bad value '%s' for %s in the settings file, using the default\n", val, key);
}

static BOOL parse_onoff(const char *v, UBYTE *out)
{
    if (!obx_stricmp(v, "ON") || !obx_stricmp(v, "YES") || !obx_stricmp(v, "1") || !obx_stricmp(v, "TRUE")) {
        *out = 1;
        return TRUE;
    }
    if (!obx_stricmp(v, "OFF") || !obx_stricmp(v, "NO") || !obx_stricmp(v, "0") || !obx_stricmp(v, "FALSE")) {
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

static void parse_line(struct ObxPrefs *p, char *line)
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

    if (!obx_stricmp(key, "INBOX")) {
        if (*val && strlen(val) < sizeof(p->inbox))
            strcpy(p->inbox, val);
        else
            bad_value(key, val);
    } else if (!obx_stricmp(key, "ACCEPT")) {
        for (i = 0; i < 4; i++)
            if (!obx_stricmp(val, accept_name[i])) {
                p->accept = (UBYTE)i;
                return;
            }
        bad_value(key, val);
    } else if (!obx_stricmp(key, "APPICON")) {
        if (parse_onoff(val, &b))
            p->appicon = b;
        else
            bad_value(key, val);
    } else if (!obx_stricmp(key, "PROGRESS")) {
        if (parse_onoff(val, &b))
            p->progress = b;
        else
            bad_value(key, val);
    } else if (!obx_stricmp(key, "MAXSIZE")) {
        if (parse_size(val, &n))
            p->maxsize = n;
        else
            bad_value(key, val);
    } else if (!obx_stricmp(key, "LOGFILE")) {
        if (strlen(val) < sizeof(p->logfile))
            strcpy(p->logfile, val);
        else
            bad_value(key, val);
    }
}

BOOL obx_prefs_load(struct ObxPrefs *p)
{
    char *line;
    BPTR fh;

    obx_prefs_defaults(p);
    fh = Open((CONST_STRPTR)OBX_PREFS_ENV, MODE_OLDFILE);
    if (!fh)
        fh = Open((CONST_STRPTR)OBX_PREFS_ENVARC, MODE_OLDFILE);   /* ENV: not filled yet */
    if (!fh)
        return TRUE;                                               /* missing file = defaults */
    line = (char *)AllocVec(600, MEMF_PUBLIC);
    if (!line) {
        Close(fh);
        return FALSE;
    }
    while (FGets(fh, (STRPTR)line, 600))
        parse_line(p, line);
    FreeVec(line);
    Close(fh);
    return TRUE;
}

/* Creates the folder of a file path when it is missing (one level). */
static void ensure_dir(const char *file)
{
    char dir[OBX_PATH_MAX];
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

BOOL obx_prefs_save(const struct ObxPrefs *p, BOOL envarc)
{
    char *buf;
    LONG len;
    BOOL ok;
    UBYTE acc = p->accept < 4 ? p->accept : OBX_ACC_TRUSTED;

    buf = (char *)AllocVec(1200, MEMF_PUBLIC);
    if (!buf)
        return FALSE;
    len = (LONG)snprintf(buf, 1200,
                         "; BTObex settings (written by the settings window)\n"
                         "INBOX=%s\n"
                         "ACCEPT=%s\n"
                         "APPICON=%s\n"
                         "PROGRESS=%s\n"
                         "MAXSIZE=%lu\n"
                         "LOGFILE=%s\n",
                         p->inbox, accept_name[acc], p->appicon ? "ON" : "OFF",
                         p->progress ? "ON" : "OFF", (unsigned long)p->maxsize, p->logfile);
    if (len < 0 || len >= 1200)
        len = 1199;
    ok = write_file(OBX_PREFS_ENV, buf, len);
    if (envarc && !write_file(OBX_PREFS_ENVARC, buf, len))
        ok = FALSE;
    FreeVec(buf);
    return ok;
}

void obx_prefs_applied(void)
{
    if (!obx_g.serve)
        return;
    obx_prefs_load(&obx_g.prefs);
    obx_fs_check_inbox();
    obx_dev_apply_prefs();
    obx_wb_refresh();
}

/* ---------------------------------------------------------------------- */
/* Settings window                                                          */
/* ---------------------------------------------------------------------- */

enum {
    G_INBOX = 1, G_CHOOSE, G_ACCEPT, G_MAXKB, G_APPICON, G_PROGRESS, G_SAVE, G_USE, G_CANCEL, G_COUNT
};

static const char *const l_accept[] = {
    "Trusted devices, without asking", "Always ask", "Everyone, without asking",
    "Nobody (receiving off)", NULL
};

static struct Window *win;
static struct Gadget *glist;
static struct Gadget *gad[G_COUNT];
static APTR vi;
static struct Screen *scr;
static struct ObxPrefs work;
static ULONG orig_kb;                   /* MAXSIZE as shown, to keep odd byte values */

static UWORD text_w(const char *s)
{
    return (UWORD)TextLength(&scr->RastPort, (STRPTR)s, (ULONG)strlen(s));
}

static struct Gadget *mk(UWORD kind, struct Gadget *prev, UWORD x, UWORD y, UWORD w, UWORD h,
                         const char *label, UWORD id, ULONG flags, struct TagItem *tags)
{
    struct NewGadget ng;

    memset(&ng, 0, sizeof(ng));
    ng.ng_LeftEdge = x;
    ng.ng_TopEdge = y;
    ng.ng_Width = w;
    ng.ng_Height = h;
    ng.ng_GadgetText = (UBYTE *)label;
    ng.ng_TextAttr = scr->Font;
    ng.ng_GadgetID = id;
    ng.ng_Flags = flags;
    ng.ng_VisualInfo = vi;
    prev = CreateGadgetA(kind, prev, &ng, tags);
    gad[id] = prev;
    return prev;
}

static void win_free(void)
{
    if (glist) {
        FreeGadgets(glist);
        glist = NULL;
    }
    if (vi) {
        FreeVisualInfo(vi);
        vi = NULL;
    }
    if (scr) {
        UnlockPubScreen(NULL, scr);
        scr = NULL;
    }
}

void obx_prefs_window_close(void)
{
    if (win) {
        struct MsgPort *port = win->UserPort;
        struct Node *succ;
        struct IntuiMessage *msg;

        /* shared UserPort: strip our messages, detach the port, then close */
        Forbid();
        msg = (struct IntuiMessage *)port->mp_MsgList.lh_Head;
        while ((succ = msg->ExecMessage.mn_Node.ln_Succ) != NULL) {
            if (msg->IDCMPWindow == win) {
                Remove((struct Node *)msg);
                ReplyMsg((struct Message *)msg);
            }
            msg = (struct IntuiMessage *)succ;
        }
        win->UserPort = NULL;
        ModifyIDCMP(win, 0);
        Permit();
        CloseWindow(win);
        win = NULL;
        obx_g.prefs_win = NULL;
    }
    win_free();
}

BOOL obx_prefs_window(void)
{
    UWORD fw, fh, gx, gy, bh, cbh, bar, x0, lblw, ctlw, cw, w, bw, chw, strw, chooseW = 0, y, i;
    struct Gadget *g;
    static const char *const lbl[] = { "Inbox", "Accept files from", "Maximum size (KB)" };

    if (win) {
        WindowToFront(win);
        ActivateWindow(win);
        return TRUE;
    }
    if (!obx_g.idcmp)
        return FALSE;

    scr = LockPubScreen(NULL);
    if (!scr)
        return FALSE;
    vi = GetVisualInfoA(scr, NULL);
    if (!vi) {
        win_free();
        return FALSE;
    }

    obx_prefs_load(&work);
    orig_kb = (work.maxsize + 1023UL) / 1024UL;

    /* font-sensitive layout, as in prefs/layout.c */
    fw = scr->RastPort.TxWidth ? scr->RastPort.TxWidth : 8;
    fh = scr->RastPort.TxHeight ? scr->RastPort.TxHeight : 8;
    gx = fw;
    gy = (UWORD)(fh / 2 + 2);
    bh = (UWORD)(fh + 6);
    cbh = (UWORD)(fh + 2);
    bar = (UWORD)(scr->WBorTop + scr->Font->ta_YSize + 1);
    x0 = (UWORD)(scr->WBorLeft + gx);

    lblw = 0;
    for (i = 0; i < 3; i++)
        if (text_w(lbl[i]) > lblw)
            lblw = text_w(lbl[i]);
    lblw = (UWORD)(lblw + gx);
    chw = 0;
    for (i = 0; l_accept[i]; i++)
        if (text_w(l_accept[i]) > chw)
            chw = text_w(l_accept[i]);
    ctlw = (UWORD)(chw + 2 * fh + fw);
    if (ctlw < (UWORD)(36 * fw))
        ctlw = (UWORD)(36 * fw);
    cw = (UWORD)(lblw + ctlw);
    w = (UWORD)(cw + 2 * gx);
    bw = text_w("Cancel");
    if (text_w("Save") > bw)
        bw = text_w("Save");
    bw = (UWORD)(bw + 2 * fw + 4);

    strw = ctlw;
    if (AslBase) {
        chooseW = (UWORD)(text_w("Choose...") + 2 * fw + 4);
        strw = (UWORD)(ctlw - chooseW - gx);
    }

    y = (UWORD)(bar + gy);
    g = CreateContext(&glist);
    if (!g) {
        win_free();
        return FALSE;
    }
    g = mk(STRING_KIND, g, (UWORD)(x0 + lblw), y, strw, bh, "Inbox", G_INBOX, PLACETEXT_LEFT,
           (struct TagItem[]){ { GTST_String, (ULONG)work.inbox }, { GTST_MaxChars, OBX_PATH_MAX - 1 },
                               { TAG_DONE, 0 } });
    if (AslBase)
        g = mk(BUTTON_KIND, g, (UWORD)(x0 + lblw + strw + gx), y, chooseW, bh, "Choose...", G_CHOOSE,
               PLACETEXT_IN, (struct TagItem[]){ { TAG_DONE, 0 } });
    y = (UWORD)(y + bh + gy);
    g = mk(CYCLE_KIND, g, (UWORD)(x0 + lblw), y, ctlw, bh, "Accept files from", G_ACCEPT, PLACETEXT_LEFT,
           (struct TagItem[]){ { GTCY_Labels, (ULONG)l_accept }, { GTCY_Active, work.accept }, { TAG_DONE, 0 } });
    y = (UWORD)(y + bh + gy);
    g = mk(INTEGER_KIND, g, (UWORD)(x0 + lblw), y, (UWORD)(10 * fw), bh, "Maximum size (KB)", G_MAXKB,
           PLACETEXT_LEFT,
           (struct TagItem[]){ { GTIN_Number, orig_kb }, { GTIN_MaxChars, 8 }, { TAG_DONE, 0 } });
    y = (UWORD)(y + bh + gy);
    g = mk(CHECKBOX_KIND, g, (UWORD)(x0 + lblw), y, 26, cbh, "AppIcon on Workbench", G_APPICON, PLACETEXT_RIGHT,
           (struct TagItem[]){ { GTCB_Checked, work.appicon != 0 }, { TAG_DONE, 0 } });
    y = (UWORD)(y + cbh + gy);
    g = mk(CHECKBOX_KIND, g, (UWORD)(x0 + lblw), y, 26, cbh, "Progress for every transfer", G_PROGRESS,
           PLACETEXT_RIGHT, (struct TagItem[]){ { GTCB_Checked, work.progress != 0 }, { TAG_DONE, 0 } });
    y = (UWORD)(y + cbh + gy);
    g = mk(BUTTON_KIND, g, x0, y, bw, bh, "Save", G_SAVE, PLACETEXT_IN, (struct TagItem[]){ { TAG_DONE, 0 } });
    g = mk(BUTTON_KIND, g, (UWORD)(x0 + (cw - bw) / 2), y, bw, bh, "Use", G_USE, PLACETEXT_IN,
           (struct TagItem[]){ { TAG_DONE, 0 } });
    g = mk(BUTTON_KIND, g, (UWORD)(x0 + cw - bw), y, bw, bh, "Cancel", G_CANCEL, PLACETEXT_IN,
           (struct TagItem[]){ { TAG_DONE, 0 } });
    y = (UWORD)(y + bh + gy);
    if (!g) {
        win_free();
        return FALSE;
    }

    win = OpenWindowTags(NULL,
        WA_Left, (ULONG)(scr->Width > w + 40 ? (scr->Width - w) / 2 - 8 : 0),
        WA_Top, (ULONG)(scr->BarHeight + 12),
        WA_InnerWidth, (ULONG)w,
        WA_InnerHeight, (ULONG)(y - bar),
        WA_Title, (ULONG)"Bluetooth file exchange settings",
        WA_PubScreen, (ULONG)scr,
        WA_Flags, WFLG_DRAGBAR | WFLG_DEPTHGADGET | WFLG_CLOSEGADGET | WFLG_ACTIVATE | WFLG_SMART_REFRESH,
        WA_Gadgets, (ULONG)glist,
        TAG_DONE);
    if (!win) {
        win_free();
        return FALSE;
    }
    win->UserPort = obx_g.idcmp;
    ModifyIDCMP(win, IDCMP_CLOSEWINDOW | IDCMP_REFRESHWINDOW | BUTTONIDCMP | CHECKBOXIDCMP | CYCLEIDCMP |
                     STRINGIDCMP);
    obx_g.prefs_win = win;
    GT_RefreshWindow(win, NULL);
    return TRUE;
}

static const char *str_value(UWORD id)
{
    return (const char *)((struct StringInfo *)gad[id]->SpecialInfo)->Buffer;
}

/* Reads the string and integer gadgets into the working copy. */
static void collect(void)
{
    const char *s = str_value(G_INBOX);
    LONG kb = ((struct StringInfo *)gad[G_MAXKB]->SpecialInfo)->LongInt;

    while (*s == ' ')
        s++;
    if (*s) {
        strncpy(work.inbox, s, sizeof(work.inbox) - 1);
        work.inbox[sizeof(work.inbox) - 1] = 0;
    } else {
        strcpy(work.inbox, OBX_INBOX_DEFAULT);
    }
    if (kb < 0)
        kb = 0;
    if (kb > 4194303L)
        kb = 4194303L;
    if ((ULONG)kb != orig_kb)               /* untouched: keep the exact byte value */
        work.maxsize = (ULONG)kb * 1024UL;
    work.appicon = (gad[G_APPICON]->Flags & GFLG_SELECTED) ? 1 : 0;
    work.progress = (gad[G_PROGRESS]->Flags & GFLG_SELECTED) ? 1 : 0;
}

/* Tells a running server (another process) to read the files again. */
static void notify_server(void)
{
    struct MsgPort *rp = CreateMsgPort();
    struct ObxMsg *m;
    struct MsgPort *port;
    int i;

    if (!rp)
        return;
    m = (struct ObxMsg *)AllocVec(sizeof(*m), MEMF_PUBLIC | MEMF_CLEAR);
    if (!m) {
        DeleteMsgPort(rp);
        return;
    }
    m->msg.mn_Node.ln_Type = NT_MESSAGE;
    m->msg.mn_Length = sizeof(*m);
    m->msg.mn_ReplyPort = rp;
    m->cmd = OBX_MSG_RELOAD;
    Forbid();
    port = FindPort((CONST_STRPTR)OBX_PORT_NAME);
    if (port)
        PutMsg(port, &m->msg);
    Permit();
    if (!port) {
        FreeVec(m);
        DeleteMsgPort(rp);
        return;
    }
    for (i = 0; i < OBX_STOP_WAIT_S * 10; i++) {
        if (GetMsg(rp)) {
            FreeVec(m);
            DeleteMsgPort(rp);
            return;
        }
        Delay(5);
    }
    /* no answer: message and port stay allocated, the server may still reply */
}

static void do_apply(BOOL save)
{
    collect();
    if (!obx_prefs_save(&work, save)) {
        obx_ui_error("Cannot write the settings file.");
        return;
    }
    obx_prefs_window_close();
    if (obx_g.serve)
        obx_prefs_applied();
    else
        notify_server();
}

static void choose_inbox(void)
{
    struct FileRequester *fr;
    struct TagItem set[2];

    if (!AslBase || !win)
        return;
    fr = (struct FileRequester *)AllocAslRequestTags(ASL_FileRequest,
        ASLFR_Window, (ULONG)win,
        ASLFR_TitleText, (ULONG)"Choose the inbox folder",
        ASLFR_DrawersOnly, TRUE,
        ASLFR_InitialDrawer, (ULONG)str_value(G_INBOX),
        TAG_DONE);
    if (!fr)
        return;
    if (AslRequest(fr, NULL) && fr->fr_Drawer && fr->fr_Drawer[0]) {
        set[0].ti_Tag = GTST_String;
        set[0].ti_Data = (ULONG)fr->fr_Drawer;
        set[1].ti_Tag = TAG_DONE;
        set[1].ti_Data = 0;
        GT_SetGadgetAttrsA(gad[G_INBOX], win, NULL, set);
    }
    FreeAslRequest(fr);
}

void obx_prefs_handle(struct IntuiMessage *im)
{
    ULONG cls = im->Class;
    UWORD code = im->Code;
    struct Gadget *g = (struct Gadget *)im->IAddress;

    if (!win || im->IDCMPWindow != win)
        return;
    if (cls == IDCMP_CLOSEWINDOW) {
        obx_prefs_window_close();
    } else if (cls == IDCMP_REFRESHWINDOW) {
        GT_BeginRefresh(win);
        GT_EndRefresh(win, TRUE);
    } else if (cls == IDCMP_GADGETUP && g) {
        switch (g->GadgetID) {
        case G_ACCEPT:
            work.accept = (UBYTE)(code < 4 ? code : OBX_ACC_TRUSTED);
            break;
        case G_CHOOSE:
            choose_inbox();
            break;
        case G_SAVE:
            do_apply(TRUE);
            break;
        case G_USE:
            do_apply(FALSE);
            break;
        case G_CANCEL:
            obx_prefs_window_close();
            break;
        default:
            break;
        }
    }
}
