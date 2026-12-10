/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

/*
 * C:BTObex user interface (P8 11.1-11.3, 11.5): the accept requester,
 * progress windows, the device chooser and error requesters.
 *
 * All our windows share one UserPort (obx_g.idcmp): they are opened with no
 * IDCMP, the port is attached and ModifyIDCMP sets the flags. Closing strips
 * the window's messages first. obx_ui_handle() copies every IntuiMessage,
 * replies to the original at once and dispatches the copy by window, so a
 * handler may close its own window.
 *
 * Ownership notes (callers in obx_opp.c / obx_wb.c):
 *  - obx_progress_done() hands the progress object to the UI: after it the
 *    pointer must not be used (the window closes itself, 1 s after success
 *    or when the user presses Close; without a window it is freed at once).
 *  - obx_prefs_handle() gets a COPY of the IntuiMessage: it must not reply.
 *  - File lists (char **) are AllocVec'ed arrays of AllocVec'ed strings.
 */

#include <exec/types.h>
#include <exec/memory.h>
#include <exec/lists.h>
#include <dos/dos.h>
#include <intuition/intuition.h>
#include <intuition/intuitionbase.h>
#include <intuition/screens.h>
#include <intuition/gadgetclass.h>
#include <graphics/gfxbase.h>
#include <graphics/text.h>
#include <libraries/gadtools.h>
#include <utility/tagitem.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/intuition.h>
#include <proto/gadtools.h>
#include <proto/graphics.h>

#include "obex.h"
#include "libc_min.h"

/* ---------------------------------------------------------------------- */
/* Font-sensitive layout (same method as prefs/layout.c)                    */
/* ---------------------------------------------------------------------- */

struct UiLay {
    UWORD fw, fh;                  /* screen font cell                       */
    UWORD fxw, fxh;                /* fixed font cell                        */
    UWORD bar_h;                   /* title bar                              */
    UWORD bl;                      /* left border                            */
    UWORD gx, gy;                  /* gaps                                   */
    UWORD bh;                      /* button height                          */
    UWORD row;                     /* text row height                        */
};

static struct UiLay L;

static void lay_init(struct Screen *scr)
{
    struct TextFont *fixed = GfxBase->DefaultFont;
    struct RastPort *rp = &scr->RastPort;

    L.fw = rp->TxWidth ? rp->TxWidth : 8;
    L.fh = rp->TxHeight ? rp->TxHeight : 8;
    L.fxw = fixed ? fixed->tf_XSize : 8;
    L.fxh = fixed ? fixed->tf_YSize : 8;
    L.bar_h = (UWORD)(scr->WBorTop + scr->Font->ta_YSize + 1);
    L.bl = scr->WBorLeft;
    L.gx = L.fw;
    L.gy = (UWORD)(L.fh / 2 + 2);
    L.bh = (UWORD)(L.fh + 6);
    L.row = (UWORD)(L.fh + 6);
}

static UWORD text_w(struct Screen *scr, const char *s)
{
    return (UWORD)TextLength(&scr->RastPort, (STRPTR)s, (ULONG)strlen(s));
}

static UWORD button_w(struct Screen *scr, const char *label)
{
    return (UWORD)(text_w(scr, label) + 2 * L.fw + 4);
}

static struct Gadget *mk(UWORD kind, struct Gadget *prev, APTR vi, struct TextAttr *attr,
                         UWORD x, UWORD y, UWORD w, UWORD h, const char *label, UWORD id,
                         ULONG place, struct TagItem *tags)
{
    struct NewGadget ng;

    memset(&ng, 0, sizeof(ng));
    ng.ng_LeftEdge = x;
    ng.ng_TopEdge = y;
    ng.ng_Width = w;
    ng.ng_Height = h;
    ng.ng_GadgetText = (UBYTE *)label;
    ng.ng_TextAttr = attr;
    ng.ng_GadgetID = id;
    ng.ng_Flags = place;
    ng.ng_VisualInfo = vi;
    return CreateGadgetA(kind, prev, &ng, tags);
}

static struct Gadget *find_gad(struct Gadget *glist, UWORD id)
{
    struct Gadget *g;

    for (g = glist; g; g = g->NextGadget)
        if (g->GadgetID == id)
            return g;
    return NULL;
}

/* Shared UserPort handling ------------------------------------------------ */

static void attach_port(struct Window *w, ULONG flags)
{
    Forbid();
    w->UserPort = obx_g.idcmp;
    ModifyIDCMP(w, flags);
    Permit();
}

static void close_shared(struct Window *w)
{
    struct IntuiMessage *m;
    struct Node *succ;

    Forbid();
    m = (struct IntuiMessage *)w->UserPort->mp_MsgList.lh_Head;
    while ((succ = m->ExecMessage.mn_Node.ln_Succ) != NULL) {
        if (m->IDCMPWindow == w) {
            Remove((struct Node *)m);
            ReplyMsg((struct Message *)m);
        }
        m = (struct IntuiMessage *)succ;
    }
    w->UserPort = NULL;
    ModifyIDCMP(w, 0);
    Permit();
    CloseWindow(w);
}

static void free_files(char **files)
{
    ULONG i;

    if (!files)
        return;
    for (i = 0; files[i]; i++)
        FreeVec(files[i]);
    FreeVec(files);
}

static ULONG count_files(char **files)
{
    ULONG n = 0;

    while (files && files[n])
        n++;
    return n;
}

/* ---------------------------------------------------------------------- */
/* Accept requester (11.1)                                                  */
/* ---------------------------------------------------------------------- */

static struct EasyStruct ask_es;
static ULONG ask_args[3];
static char  ask_peer[OBX_PEER_MAX];
static char  ask_name[OBX_NAME_MAX];
static char  ask_size[32];

static void ask_free_window(void)
{
    if (obx_g.ask_win) {
        FreeSysRequest(obx_g.ask_win);
        obx_g.ask_win = NULL;
    }
    obx_timer_stop(&obx_g.ask_t);
}

static void ask_finish(BOOL accept)
{
    struct ObxSession *s = obx_g.ask_s;

    ask_free_window();
    if (s)
        obx_opp_answer(s, accept);
    if (obx_g.ask_s == s)
        obx_g.ask_s = NULL;
}

static void ask_timeout(APTR arg)
{
    (void)arg;
    ask_finish(FALSE);
}

BOOL obx_ui_ask(struct ObxSession *s)
{
    struct Window *w;
    const struct ObxXfer *x;
    ULONG total;

    if (!s || !IntuitionBase || obx_g.ask_win)
        return FALSE;
    x = s->xfer;
    strncpy(ask_peer, s->peer[0] ? s->peer : "A device", sizeof(ask_peer) - 1);
    ask_peer[sizeof(ask_peer) - 1] = 0;
    if (x && x->name[0])
        strncpy(ask_name, x->name, sizeof(ask_name) - 1);
    else
        strncpy(ask_name, s->hdr.name[0] ? s->hdr.name : "object", sizeof(ask_name) - 1);
    ask_name[sizeof(ask_name) - 1] = 0;
    total = x ? x->total : (s->hdr.has_length ? s->hdr.length : 0);
    obx_size_text(total, total != 0, ask_size, sizeof(ask_size));

    ask_args[0] = (ULONG)ask_peer;
    ask_args[1] = (ULONG)ask_name;
    ask_args[2] = (ULONG)ask_size;
    ask_es.es_StructSize = sizeof(ask_es);
    ask_es.es_Flags = 0;
    ask_es.es_Title = (UBYTE *)"Bluetooth file exchange";
    ask_es.es_TextFormat = (UBYTE *)"%s wants to send you\n'%s' (%s).";
    ask_es.es_GadgetFormat = (UBYTE *)"Accept|Refuse";

    w = BuildEasyRequestArgs(NULL, &ask_es, 0, ask_args);
    if ((ULONG)w + 1UL <= 2UL)             /* NULL, 1 or -1: no window */
        return FALSE;
    obx_g.ask_win = w;
    obx_g.ask_s = s;
    obx_timer_set(&obx_g.ask_t, OBX_ASK_S * 1000UL);
    return TRUE;
}

/* The session went away: drop the requester without answering. */
void obx_ui_ask_close(void)
{
    ask_free_window();
    obx_g.ask_s = NULL;
}

/* ---------------------------------------------------------------------- */
/* Error requesters (non-blocking, polled)                                  */
/* ---------------------------------------------------------------------- */

#define ERR_MAX 3

struct ErrReq {
    struct Window *w;
    struct EasyStruct es;
    ULONG  args[1];
    char   text[256];
};

static struct ErrReq errq[ERR_MAX];

void obx_ui_error(const char *fmt, ...)
{
    va_list ap;
    struct ErrReq *e = NULL;
    char text[256];
    struct Window *w;
    UWORD i;

    va_start(ap, fmt);
    vsnprintf(text, sizeof(text), fmt, ap);
    va_end(ap);

    if (IntuitionBase) {
        for (i = 0; i < ERR_MAX; i++)
            if (!errq[i].w) {
                e = &errq[i];
                break;
            }
    }
    if (!e) {
        obx_log("%s", text);
        return;
    }
    strcpy(e->text, text);
    e->args[0] = (ULONG)e->text;
    e->es.es_StructSize = sizeof(e->es);
    e->es.es_Flags = 0;
    e->es.es_Title = (UBYTE *)"Bluetooth file exchange";
    e->es.es_TextFormat = (UBYTE *)"%s";
    e->es.es_GadgetFormat = (UBYTE *)"OK";
    w = BuildEasyRequestArgs(NULL, &e->es, 0, e->args);
    if ((ULONG)w + 1UL <= 2UL) {
        obx_log("%s", text);
        return;
    }
    e->w = w;
}

/* ---------------------------------------------------------------------- */
/* Progress windows (11.2)                                                  */
/* ---------------------------------------------------------------------- */

enum { PG_FILE = 1, PG_DEV, PG_STAT, PG_CANCEL, PG_CLOSE };

#define PW_IDCMP (IDCMP_REFRESHWINDOW | IDCMP_CLOSEWINDOW | IDCMP_GADGETUP | BUTTONIDCMP)

struct Pw {
    struct ObxProgress p;          /* first: callers see this                */
    struct DrawInfo *dri;
    ULONG  last_tick;
    ULONG  done, total;
    UBYTE  line;                   /* a Shell progress line was printed      */
    UBYTE  pad[3];
};

static void pw_set_text(struct Pw *w, UWORD id, const char *text)
{
    struct Gadget *g;

    if (!w->p.win)
        return;
    g = find_gad(w->p.glist, id);
    if (g)
        GT_SetGadgetAttrs(g, w->p.win, NULL, GTTX_Text, (ULONG)text, TAG_DONE);
}

static void pw_draw(struct Pw *w)
{
    struct ObxProgress *p = &w->p;
    struct RastPort *rp;
    WORD ix, iy, iw, ih, fill;
    ULONG done, total;
    struct TagItem bevel[3];

    if (!p->win)
        return;
    rp = p->win->RPort;
    bevel[0].ti_Tag = GT_VisualInfo;
    bevel[0].ti_Data = (ULONG)p->vi;
    bevel[1].ti_Tag = GTBB_Recessed;
    bevel[1].ti_Data = TRUE;
    bevel[2].ti_Tag = TAG_DONE;
    bevel[2].ti_Data = 0;
    DrawBevelBoxA(rp, p->bar_x, p->bar_y, p->bar_w, p->bar_h, bevel);
    ix = (WORD)(p->bar_x + 2);
    iy = (WORD)(p->bar_y + 1);
    iw = (WORD)(p->bar_w - 4);
    ih = (WORD)(p->bar_h - 2);
    if (iw <= 0 || ih <= 0)
        return;
    done = w->done;
    total = w->total;
    SetAPen(rp, w->dri->dri_Pens[BACKGROUNDPEN]);
    RectFill(rp, ix, iy, (WORD)(ix + iw - 1), (WORD)(iy + ih - 1));
    SetAPen(rp, w->dri->dri_Pens[FILLPEN]);
    if (p->finished && p->ok) {
        RectFill(rp, ix, iy, (WORD)(ix + iw - 1), (WORD)(iy + ih - 1));
    } else if (total > 0) {
        while (total > 0xFFFFFFUL) {       /* keep done * iw in 32 bits */
            total >>= 8;
            done >>= 8;
        }
        if (done > total)
            done = total;
        fill = (WORD)((done * (ULONG)iw) / total);
        if (fill > 0)
            RectFill(rp, ix, iy, (WORD)(ix + fill - 1), (WORD)(iy + ih - 1));
    } else {
        /* unknown size: a block that wanders along the bar */
        WORD bw = (WORD)(iw / 5), span = (WORD)(iw - bw), pos;

        if (bw < 1)
            bw = 1;
        pos = span > 0 ? (WORD)((done >> 12) % (ULONG)span) : 0;
        RectFill(rp, (WORD)(ix + pos), iy, (WORD)(ix + pos + bw - 1), (WORD)(iy + ih - 1));
    }
}

static void pw_close_cb(APTR arg)
{
    obx_progress_close((struct ObxProgress *)arg);
}

static BOOL pw_open_window(struct Pw *w)
{
    struct ObxProgress *p = &w->p;
    struct Screen *scr;
    struct Gadget *g;
    UWORD x0, y, lw, labw, tw, bw, bwc, row, n = 0;
    struct ObxProgress *o;
    LONG left;

    scr = LockPubScreen(NULL);
    if (!scr)
        return FALSE;
    p->scr = scr;
    p->vi = GetVisualInfoA(scr, NULL);
    w->dri = GetScreenDrawInfo(scr);
    if (!p->vi || !w->dri)
        goto fail;
    lay_init(scr);
    row = L.row;
    x0 = (UWORD)(L.bl + L.gx);
    y = (UWORD)(L.bar_h + L.gy);
    labw = text_w(scr, "Device");
    bw = button_w(scr, "Cancel");
    bwc = button_w(scr, "Close");
    if (bwc > bw)
        bw = bwc;
    lw = (UWORD)(L.fw * 46);
    if (lw < 2 * bw + 3 * L.gx)
        lw = (UWORD)(2 * bw + 3 * L.gx);
    tw = (UWORD)(lw - labw - L.gx);

    g = CreateContext(&p->glist);
    if (!g)
        goto fail;
    g = mk(TEXT_KIND, g, p->vi, scr->Font, (UWORD)(x0 + labw + L.gx), y, tw, row, "File", PG_FILE,
           PLACETEXT_LEFT,
           (struct TagItem[]){ { GTTX_Text, (ULONG)p->file }, { GTTX_CopyText, TRUE },
                               { GTTX_Border, TRUE }, { TAG_DONE, 0 } });
    y = (UWORD)(y + row + L.gy / 2);
    g = mk(TEXT_KIND, g, p->vi, scr->Font, (UWORD)(x0 + labw + L.gx), y, tw, row, "Device", PG_DEV,
           PLACETEXT_LEFT,
           (struct TagItem[]){ { GTTX_Text, (ULONG)p->peer }, { GTTX_CopyText, TRUE },
                               { GTTX_Border, TRUE }, { TAG_DONE, 0 } });
    y = (UWORD)(y + row + L.gy);
    p->bar_x = (WORD)x0;
    p->bar_y = (WORD)y;
    p->bar_w = (WORD)lw;
    p->bar_h = (WORD)(L.fh + 6);
    y = (UWORD)(y + p->bar_h + L.gy);
    g = mk(TEXT_KIND, g, p->vi, scr->Font, x0, y, lw, row, NULL, PG_STAT, 0,
           (struct TagItem[]){ { GTTX_Text, (ULONG)p->text }, { GTTX_CopyText, TRUE },
                               { GTTX_Justification, GTJ_CENTER }, { TAG_DONE, 0 } });
    y = (UWORD)(y + row + L.gy);
    g = mk(BUTTON_KIND, g, p->vi, scr->Font, x0, y, bw, L.bh, "Cancel", PG_CANCEL, PLACETEXT_IN,
           (struct TagItem[]){ { TAG_DONE, 0 } });
    p->cancel = g;
    g = mk(BUTTON_KIND, g, p->vi, scr->Font, (UWORD)(x0 + lw - bw), y, bw, L.bh, "Close", PG_CLOSE,
           PLACETEXT_IN,
           (struct TagItem[]){ { GA_Disabled, TRUE }, { TAG_DONE, 0 } });
    y = (UWORD)(y + L.bh + L.gy);
    if (!g)
        goto fail;

    for (o = obx_g.progress; o; o = o->next)
        n++;
    left = ((LONG)scr->Width - (LONG)(lw + 2 * L.gx)) / 2 + 16 * (LONG)(n % 6);
    if (left < 0)
        left = 0;
    p->win = OpenWindowTags(NULL,
        WA_Left, (ULONG)left,
        WA_Top, (ULONG)((scr->Height - y) / 3 + 16 * (n % 6)),
        WA_InnerWidth, (ULONG)(lw + 2 * L.gx),
        WA_InnerHeight, (ULONG)(y - L.bar_h),
        WA_Title, (ULONG)(p->dirn == OBX_DIR_IN ? "Receiving" : "Sending"),
        WA_PubScreen, (ULONG)scr,
        WA_Flags, WFLG_DRAGBAR | WFLG_DEPTHGADGET | WFLG_CLOSEGADGET | WFLG_SMART_REFRESH,
        WA_Gadgets, (ULONG)p->glist,
        TAG_DONE);
    if (!p->win)
        goto fail;
    attach_port(p->win, PW_IDCMP);
    GT_RefreshWindow(p->win, NULL);
    pw_draw(w);
    return TRUE;

fail:
    if (p->glist) {
        FreeGadgets(p->glist);
        p->glist = NULL;
    }
    p->cancel = NULL;
    if (w->dri) {
        FreeScreenDrawInfo(scr, w->dri);
        w->dri = NULL;
    }
    if (p->vi) {
        FreeVisualInfo(p->vi);
        p->vi = NULL;
    }
    UnlockPubScreen(NULL, scr);
    p->scr = NULL;
    return FALSE;
}

/* A progress line on the Shell (no window): only for Shell jobs, not QUIET. */
static BOOL shell_line_ok(const struct ObxSession *s)
{
    return !obx_g.serve && s && s->job && !((const struct ObxJob *)s->job)->quiet;
}

struct ObxProgress *obx_progress_open(struct ObxSession *s, UBYTE dirn, const char *file)
{
    struct Pw *w;
    struct ObxProgress *p;
    BOOL window;

    w = AllocVec(sizeof(*w), MEMF_PUBLIC | MEMF_CLEAR);
    if (!w)
        return NULL;
    p = &w->p;
    p->s = s;
    p->dirn = dirn;
    if (file) {
        strncpy(p->file, file, sizeof(p->file) - 1);
        p->file[sizeof(p->file) - 1] = 0;
    }
    if (s) {
        strncpy(p->peer, s->peer, sizeof(p->peer) - 1);
        p->peer[sizeof(p->peer) - 1] = 0;
    }
    strcpy(p->text, dirn == OBX_DIR_IN ? "Receiving..." : "Sending...");
    obx_timer_init(&p->close_t, pw_close_cb, p);
    p->next = obx_g.progress;
    obx_g.progress = p;

    window = obx_g.idcmp && IntuitionBase && GadToolsBase && GfxBase &&
             (!s || s->role == OBX_ROLE_SERVER ||
              (s->job && ((struct ObxJob *)s->job)->ui == OBX_UI_WB));
    if (window)
        pw_open_window(w);                 /* failure: no window, no line in SERVE */
    return p;
}

void obx_progress_update(struct ObxProgress *p, ULONG done, ULONG total)
{
    struct Pw *w = (struct Pw *)p;
    char a[32], b[32];
    ULONG now, interval;

    if (!p || p->finished)
        return;
    now = obx_ticks();
    interval = p->win ? (OBX_PROGRESS_MS / 20 + 1) : (OBX_SHELL_PROGRESS_MS / 20);
    w->done = done;
    w->total = total;
    if (w->last_tick && now - w->last_tick < interval && !(total && done >= total))
        return;
    w->last_tick = now;
    obx_size_text(done, TRUE, a, sizeof(a));
    if (total) {
        obx_size_text(total, TRUE, b, sizeof(b));
        snprintf(p->text, sizeof(p->text), "%s of %s", a, b);
    } else {
        snprintf(p->text, sizeof(p->text), "%s", a);
    }
    if (p->win) {
        pw_set_text(w, PG_STAT, p->text);
        pw_draw(w);
    } else if (shell_line_ok(p->s)) {
        obx_say("\r%s: %s     ", p->file, p->text);
        w->line = 1;
    }
}

void obx_progress_done(struct ObxProgress *p, BOOL ok, const char *text)
{
    struct Pw *w = (struct Pw *)p;
    struct Gadget *g;

    if (!p || p->finished)
        return;
    p->finished = 1;
    p->ok = ok ? 1 : 0;
    p->s = NULL;
    if (text) {
        strncpy(p->text, text, sizeof(p->text) - 1);
        p->text[sizeof(p->text) - 1] = 0;
    } else {
        strcpy(p->text, ok ? "Done" : "Failed");
    }
    if (!p->win) {
        if (w->line)
            obx_say("\n");
        obx_progress_close(p);             /* nothing to show: free it */
        return;
    }
    pw_set_text(w, PG_STAT, p->text);
    pw_draw(w);
    g = find_gad(p->glist, PG_CANCEL);
    if (g)
        GT_SetGadgetAttrs(g, p->win, NULL, GA_Disabled, TRUE, TAG_DONE);
    g = find_gad(p->glist, PG_CLOSE);
    if (g)
        GT_SetGadgetAttrs(g, p->win, NULL, GA_Disabled, FALSE, TAG_DONE);
    if (ok)
        obx_timer_set(&p->close_t, 1000);
}

void obx_progress_close(struct ObxProgress *p)
{
    struct Pw *w = (struct Pw *)p;
    struct ObxProgress **pp;

    if (!p)
        return;
    obx_timer_stop(&p->close_t);
    for (pp = &obx_g.progress; *pp; pp = &(*pp)->next)
        if (*pp == p) {
            *pp = p->next;
            break;
        }
    if (p->win) {
        close_shared(p->win);
        p->win = NULL;
    }
    if (p->glist)
        FreeGadgets(p->glist);
    if (w->dri && p->scr)
        FreeScreenDrawInfo(p->scr, w->dri);
    if (p->vi)
        FreeVisualInfo(p->vi);
    if (p->scr)
        UnlockPubScreen(NULL, p->scr);
    FreeVec(w);
}

/* The session ends: an unfinished transfer is shown as interrupted. */
void obx_progress_detach(struct ObxSession *s)
{
    struct ObxProgress *p, *next;

    for (p = obx_g.progress; p; p = next) {
        next = p->next;
        if (p->s == s) {
            if (!p->finished)
                obx_progress_done(p, FALSE, "Transfer interrupted");
            else
                p->s = NULL;
        }
    }
}

static void pw_cancel(struct Pw *w)
{
    struct ObxProgress *p = &w->p;
    struct ObxSession *s = p->s;
    struct Gadget *g;

    if (p->finished || !s)
        return;
    g = find_gad(p->glist, PG_CANCEL);
    if (g)
        GT_SetGadgetAttrs(g, p->win, NULL, GA_Disabled, TRUE, TAG_DONE);
    strcpy(p->text, "Cancelling...");
    pw_set_text(w, PG_STAT, p->text);
    obx_opp_cancel(s);                     /* p may be done (not freed) after this */
}

static void pw_event(struct Pw *w, const struct IntuiMessage *im)
{
    struct ObxProgress *p = &w->p;

    switch (im->Class) {
    case IDCMP_REFRESHWINDOW:
        GT_BeginRefresh(p->win);
        GT_EndRefresh(p->win, TRUE);
        pw_draw(w);
        break;
    case IDCMP_CLOSEWINDOW:
        if (p->finished || !p->s)
            obx_progress_close(p);
        else
            pw_cancel(w);
        break;
    case IDCMP_GADGETUP: {
        struct Gadget *g = (struct Gadget *)im->IAddress;

        if (g->GadgetID == PG_CANCEL)
            pw_cancel(w);
        else if (g->GadgetID == PG_CLOSE)
            obx_progress_close(p);
        break;
    }
    default:
        break;
    }
}

/* ---------------------------------------------------------------------- */
/* Device chooser (11.3)                                                    */
/* ---------------------------------------------------------------------- */

enum { CH_INFO = 1, CH_LIST, CH_ADDR, CH_SEND, CH_CANCEL };

#define CH_IDCMP (IDCMP_REFRESHWINDOW | IDCMP_CLOSEWINDOW | IDCMP_GADGETUP | IDCMP_VANILLAKEY | \
                  BUTTONIDCMP | LISTVIEWIDCMP | STRINGIDCMP)

struct ChEntry {
    struct Node node;              /* ln_Name = line                         */
    UBYTE  addr[6];
    UBYTE  opp;
    UBYTE  pad;
    char   peer[OBX_PEER_MAX];
    char   line[80];
};

static struct Gadget *ch_glist;
static struct Gadget *ch_addr;
static struct Gadget *ch_info;
static APTR           ch_vi;
static struct Screen *ch_scr;
static struct List    ch_list;
static struct ChEntry *ch_ent;
static LONG           ch_n;
static LONG           ch_sel = -1;
static ULONG          ch_click_s, ch_click_m;
static struct TextAttr ch_fixed;
static char           ch_infotxt[48];

static void ch_set_info(void)
{
    ULONG n = count_files(obx_g.wb_pending);

    snprintf(ch_infotxt, sizeof(ch_infotxt), "%lu file%s to send", (unsigned long)n,
             n == 1 ? "" : "s");
    if (ch_info && obx_g.chooser_win)
        GT_SetGadgetAttrs(ch_info, obx_g.chooser_win, NULL, GTTX_Text, (ULONG)ch_infotxt,
                          TAG_DONE);
}

static void ch_free(void)
{
    if (obx_g.chooser_win) {
        close_shared(obx_g.chooser_win);
        obx_g.chooser_win = NULL;
    }
    if (ch_glist) {
        FreeGadgets(ch_glist);
        ch_glist = NULL;
    }
    ch_addr = ch_info = NULL;
    if (ch_vi) {
        FreeVisualInfo(ch_vi);
        ch_vi = NULL;
    }
    if (ch_scr) {
        UnlockPubScreen(NULL, ch_scr);
        ch_scr = NULL;
    }
    if (ch_ent) {
        FreeVec(ch_ent);
        ch_ent = NULL;
    }
    ch_n = 0;
    ch_sel = -1;
}

void obx_chooser_close(void)
{
    ch_free();
    if (obx_g.wb_pending) {
        free_files(obx_g.wb_pending);
        obx_g.wb_pending = NULL;
    }
}

static void ch_fill_entries(void)
{
    struct BTDeviceInfo *dev = NULL;
    LONG nd, i, k = 0, pass;

    ch_list.lh_Head = (struct Node *)&ch_list.lh_Tail;
    ch_list.lh_Tail = NULL;
    ch_list.lh_TailPred = (struct Node *)&ch_list.lh_Head;
    nd = obx_dev_paired(&dev);
    if (nd <= 0 || !dev) {
        if (dev)
            FreeVec(dev);
        return;
    }
    ch_ent = AllocVec((ULONG)nd * sizeof(struct ChEntry), MEMF_PUBLIC | MEMF_CLEAR);
    if (!ch_ent) {
        FreeVec(dev);
        return;
    }
    for (pass = 0; pass < 2; pass++) {         /* OPP-capable devices first */
        for (i = 0; i < nd; i++) {
            const struct BTDeviceInfo *d = &dev[i];
            BOOL opp = (d->bd_Profiles & BTPROF_OPP) != 0;
            struct ChEntry *e;
            char at[BTC_ADDRSTR_LEN];
            const char *name;

            if ((d->bd_Flags & BTDF_LE) || (pass == 0) != opp)
                continue;
            e = &ch_ent[k++];
            memcpy(e->addr, d->bd_Addr, 6);
            e->opp = opp;
            btc_addrstr(d->bd_Addr, at);
            name = d->bd_Config.dc_Alias[0] ? d->bd_Config.dc_Alias :
                   (d->bd_Name[0] ? d->bd_Name : at);
            strncpy(e->peer, name, sizeof(e->peer) - 1);
            snprintf(e->line, sizeof(e->line), "%-26.26s %s %s", name, at, opp ? "OPP" : "");
            e->node.ln_Name = e->line;
            AddTail(&ch_list, &e->node);
        }
    }
    ch_n = k;
    FreeVec(dev);
}

static void ch_select(LONG sel)
{
    char at[BTC_ADDRSTR_LEN];

    if (sel < 0 || sel >= ch_n || !ch_addr || !obx_g.chooser_win)
        return;
    ch_sel = sel;
    btc_addrstr(ch_ent[sel].addr, at);
    GT_SetGadgetAttrs(ch_addr, obx_g.chooser_win, NULL, GTST_String, (ULONG)at, TAG_DONE);
}

static void ch_send(void)
{
    struct StringInfo *si;
    UBYTE a[6];
    char peer[OBX_PEER_MAX];
    struct ObxJob *job;
    LONG i;

    if (!ch_addr || !obx_g.wb_pending)
        return;
    si = (struct StringInfo *)ch_addr->SpecialInfo;
    if (!btc_straddr((const char *)si->Buffer, a)) {
        obx_ui_error("'%s' is not a Bluetooth address.\n"
                     "Choose a device from the list or type 00:11:22:33:44:55.",
                     (const char *)si->Buffer);
        return;
    }
    btc_addrstr(a, peer);
    for (i = 0; i < ch_n; i++)
        if (memcmp(ch_ent[i].addr, a, 6) == 0) {
            strcpy(peer, ch_ent[i].peer);
            break;
        }
    job = obx_job_new(OBX_UI_WB, a, peer, obx_g.wb_pending);
    if (!job) {
        obx_ui_error("Not enough memory to send the files.");
        return;
    }
    obx_g.wb_pending = NULL;               /* the job owns the files now */
    ch_free();
    if (!obx_wb_queue(job)) {
        obx_job_free(job);
        obx_ui_error("Too many files are waiting to be sent: busy, try again later.");
    }
}

static void ch_event(const struct IntuiMessage *im)
{
    struct Window *win = obx_g.chooser_win;

    switch (im->Class) {
    case IDCMP_REFRESHWINDOW:
        GT_BeginRefresh(win);
        GT_EndRefresh(win, TRUE);
        break;
    case IDCMP_CLOSEWINDOW:
        obx_chooser_close();
        break;
    case IDCMP_VANILLAKEY:
        if (im->Code == 27)
            obx_chooser_close();
        break;
    case IDCMP_GADGETUP: {
        struct Gadget *g = (struct Gadget *)im->IAddress;

        switch (g->GadgetID) {
        case CH_LIST:
            if (ch_sel == (LONG)im->Code && DoubleClick(ch_click_s, ch_click_m, im->Seconds,
                                                         im->Micros)) {
                ch_send();
            } else {
                ch_select((LONG)im->Code);
                ch_click_s = im->Seconds;
                ch_click_m = im->Micros;
            }
            break;
        case CH_ADDR:
        case CH_SEND:
            ch_send();
            break;
        case CH_CANCEL:
            obx_chooser_close();
            break;
        }
        break;
    }
    default:
        break;
    }
}

BOOL obx_chooser_open(char **files)
{
    struct Screen *scr;
    struct Gadget *g;
    UWORD x0, y, lw, lh, labw, bw, bwc;
    WORD bl;

    if (!files || !files[0])
        return FALSE;

    if (obx_g.chooser_win) {               /* already open: add the files */
        ULONG n1 = count_files(obx_g.wb_pending), n2 = count_files(files), i;
        char **all = AllocVec((n1 + n2 + 1) * sizeof(char *), MEMF_PUBLIC | MEMF_CLEAR);

        if (!all)
            return FALSE;
        for (i = 0; i < n1; i++)
            all[i] = obx_g.wb_pending[i];
        for (i = 0; i < n2; i++)
            all[n1 + i] = files[i];
        FreeVec(obx_g.wb_pending);
        FreeVec(files);                    /* the strings moved into all[] */
        obx_g.wb_pending = all;
        ch_set_info();
        WindowToFront(obx_g.chooser_win);
        ActivateWindow(obx_g.chooser_win);
        return TRUE;
    }

    if (!IntuitionBase || !GadToolsBase || !GfxBase || !obx_g.idcmp)
        return FALSE;
    scr = LockPubScreen(NULL);
    if (!scr)
        return FALSE;
    ch_scr = scr;
    ch_vi = GetVisualInfoA(scr, NULL);
    if (!ch_vi)
        goto fail;
    lay_init(scr);
    if (GfxBase->DefaultFont) {
        ch_fixed.ta_Name = (STRPTR)GfxBase->DefaultFont->tf_Message.mn_Node.ln_Name;
        ch_fixed.ta_YSize = GfxBase->DefaultFont->tf_YSize;
        ch_fixed.ta_Style = FS_NORMAL;
        ch_fixed.ta_Flags = FPF_ROMFONT;
    }
    obx_g.wb_pending = files;              /* owned from here on */
    ch_fill_entries();
    ch_set_info();

    x0 = (UWORD)(L.bl + L.gx);
    y = (UWORD)(L.bar_h + L.gy);
    lw = (UWORD)(L.fxw * 50 + 24);
    labw = text_w(scr, "Address");
    bw = button_w(scr, "Send");
    bwc = button_w(scr, "Cancel");
    if (bwc > bw)
        bw = bwc;
    if (lw < 2 * bw + 3 * L.gx)
        lw = (UWORD)(2 * bw + 3 * L.gx);

    g = CreateContext(&ch_glist);
    if (!g)
        goto fail2;
    g = mk(TEXT_KIND, g, ch_vi, scr->Font, x0, y, lw, L.row, NULL, CH_INFO, 0,
           (struct TagItem[]){ { GTTX_Text, (ULONG)ch_infotxt }, { GTTX_CopyText, TRUE },
                               { GTTX_Border, TRUE }, { TAG_DONE, 0 } });
    ch_info = g;
    y = (UWORD)(y + L.row + L.gy);
    lh = (UWORD)(L.fxh * 8 + 4);
    g = mk(LISTVIEW_KIND, g, ch_vi, &ch_fixed, x0, y, lw, lh, NULL, CH_LIST, 0,
           (struct TagItem[]){ { GTLV_Labels, (ULONG)&ch_list }, { GTLV_ShowSelected, 0 },
                               { GTLV_Selected, (ULONG)(ch_n > 0 ? 0 : ~0UL) },
                               { TAG_DONE, 0 } });
    y = (UWORD)(y + lh + L.gy);
    g = mk(STRING_KIND, g, ch_vi, scr->Font, (UWORD)(x0 + labw + L.gx), y,
           (UWORD)(lw - labw - L.gx), L.bh, "Address", CH_ADDR, PLACETEXT_LEFT,
           (struct TagItem[]){ { GTST_MaxChars, BTC_ADDRSTR_LEN - 1 }, { GTST_String, (ULONG)"" },
                               { TAG_DONE, 0 } });
    ch_addr = g;
    y = (UWORD)(y + L.bh + L.gy);
    g = mk(BUTTON_KIND, g, ch_vi, scr->Font, x0, y, bw, L.bh, "Send", CH_SEND, PLACETEXT_IN,
           (struct TagItem[]){ { TAG_DONE, 0 } });
    g = mk(BUTTON_KIND, g, ch_vi, scr->Font, (UWORD)(x0 + lw - bw), y, bw, L.bh, "Cancel",
           CH_CANCEL, PLACETEXT_IN, (struct TagItem[]){ { TAG_DONE, 0 } });
    y = (UWORD)(y + L.bh + L.gy);
    if (!g)
        goto fail2;

    bl = (WORD)(((LONG)scr->Width - (LONG)(lw + 2 * L.gx)) / 2);
    if (bl < 0)
        bl = 0;
    obx_g.chooser_win = OpenWindowTags(NULL,
        WA_Left, (ULONG)bl,
        WA_Top, (ULONG)((scr->Height - y) / 4),
        WA_InnerWidth, (ULONG)(lw + 2 * L.gx),
        WA_InnerHeight, (ULONG)(y - L.bar_h),
        WA_Title, (ULONG)"Send via Bluetooth",
        WA_PubScreen, (ULONG)scr,
        WA_Flags, WFLG_DRAGBAR | WFLG_DEPTHGADGET | WFLG_CLOSEGADGET | WFLG_ACTIVATE |
                  WFLG_SMART_REFRESH,
        WA_Gadgets, (ULONG)ch_glist,
        TAG_DONE);
    if (!obx_g.chooser_win)
        goto fail2;
    attach_port(obx_g.chooser_win, CH_IDCMP);
    GT_RefreshWindow(obx_g.chooser_win, NULL);
    if (ch_n > 0) {
        ch_sel = -1;
        ch_select(0);
    }
    return TRUE;

fail2:
    obx_g.wb_pending = NULL;               /* the caller keeps and frees the files */
fail:
    ch_free();
    return FALSE;
}

/* ---------------------------------------------------------------------- */
/* Init, signals, dispatch                                                  */
/* ---------------------------------------------------------------------- */

BOOL obx_ui_init(void)
{
    obx_timer_init(&obx_g.ask_t, ask_timeout, NULL);
    if (!IntuitionBase)
        return FALSE;
    obx_g.idcmp = CreateMsgPort();
    return obx_g.idcmp != NULL;
}

void obx_ui_exit(void)
{
    UWORD i;

    ask_free_window();
    obx_g.ask_s = NULL;
    for (i = 0; i < ERR_MAX; i++)
        if (errq[i].w) {
            FreeSysRequest(errq[i].w);
            errq[i].w = NULL;
        }
    while (obx_g.progress)
        obx_progress_close(obx_g.progress);
    obx_chooser_close();
    if (obx_g.prefs_win)
        obx_prefs_window_close();
    if (obx_g.idcmp) {
        struct Message *m;

        while ((m = GetMsg(obx_g.idcmp)) != NULL)
            ReplyMsg(m);
        DeleteMsgPort(obx_g.idcmp);
        obx_g.idcmp = NULL;
    }
}

ULONG obx_ui_sigmask(void)
{
    ULONG m = 0;
    UWORD i;

    if (obx_g.idcmp)
        m |= 1UL << obx_g.idcmp->mp_SigBit;
    if (obx_g.ask_win && obx_g.ask_win->UserPort)
        m |= 1UL << obx_g.ask_win->UserPort->mp_SigBit;
    for (i = 0; i < ERR_MAX; i++)
        if (errq[i].w && errq[i].w->UserPort)
            m |= 1UL << errq[i].w->UserPort->mp_SigBit;
    return m;
}

static void ui_dispatch(const struct IntuiMessage *im)
{
    struct Window *w = im->IDCMPWindow;
    struct ObxProgress *p;

    if (!w)
        return;
    if (w == obx_g.chooser_win) {
        ch_event(im);
        return;
    }
    if (w == obx_g.prefs_win) {
        obx_prefs_handle((struct IntuiMessage *)im);
        return;
    }
    for (p = obx_g.progress; p; p = p->next)
        if (p->win == w) {
            pw_event((struct Pw *)p, im);
            return;
        }
}

void obx_ui_handle(void)
{
    struct IntuiMessage *im;
    UWORD i;

    if (obx_g.ask_win) {
        LONG r = SysReqHandler(obx_g.ask_win, NULL, FALSE);

        if (r != -2)
            ask_finish(r == 1);
    }
    for (i = 0; i < ERR_MAX; i++)
        if (errq[i].w && SysReqHandler(errq[i].w, NULL, FALSE) != -2) {
            FreeSysRequest(errq[i].w);
            errq[i].w = NULL;
        }
    if (!obx_g.idcmp)
        return;
    while ((im = GT_GetIMsg(obx_g.idcmp)) != NULL) {
        struct IntuiMessage copy = *im;

        GT_ReplyIMsg(im);
        ui_dispatch(&copy);
    }
}
