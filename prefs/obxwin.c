/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

/*
 * File exchange in the preferences (P7 section 16, decision X15): the File
 * exchange window (settings of C:BTObex, Start/Stop of the server), Send
 * files, and the public port that keeps the program to one instance.
 */

#include <exec/types.h>
#include <exec/memory.h>
#include <dos/dos.h>
#include <dos/dosextens.h>
#include <intuition/intuition.h>
#include <intuition/gadgetclass.h>
#include <libraries/gadtools.h>
#include <libraries/asl.h>
#include <workbench/startup.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/intuition.h>
#include <proto/graphics.h>
#include <proto/gadtools.h>
#include <proto/asl.h>

#include "prefs.h"
#include "libc_min.h"

extern struct DosLibrary *DOSBase;
extern struct Window *gui_window;

struct Library *AslBase;

#define OW_PATH_BUF 512

enum {
    O_STATUS = 1, O_STARTSTOP, O_INBOX, O_CHOOSE, O_ACCEPT, O_MAXKB, O_APPICON, O_PROGRESS,
    O_OK, O_CANCEL, O_COUNT
};

static struct Window  *win;
static struct Gadget  *glist;
static struct Gadget  *gad[O_COUNT];
static struct ObxPrefs work;
static ULONG           orig_kb;         /* MAXSIZE as shown, to keep odd byte values */
static BOOL            running;         /* last server state shown                   */
static char            statusbuf[48];

static struct MsgPort *port;
static BOOL            port_added;

static const char *const l_accept[] = {
    "Trusted devices without asking", "Always ask", "Everyone without asking", "Nobody", NULL
};

/* ---- helpers ------------------------------------------------------------- */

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
    ng.ng_TextAttr = prefs.ps_ScrAttr;
    ng.ng_GadgetID = id;
    ng.ng_Flags = flags;
    ng.ng_VisualInfo = prefs.ps_VisualInfo;
    prev = CreateGadgetA(kind, prev, &ng, tags);
    gad[id] = prev;
    return prev;
}

static const char *str_value(UWORD id)
{
    return (const char *)((struct StringInfo *)gad[id]->SpecialInfo)->Buffer;
}

static LONG int_value(UWORD id)
{
    return ((struct StringInfo *)gad[id]->SpecialInfo)->LongInt;
}

static void say(const char *text)
{
    gui_message(text);
}

static void error_requester(const char *text)
{
    struct EasyStruct es;

    es.es_StructSize = sizeof(es);
    es.es_Flags = 0;
    es.es_Title = (UBYTE *)"BoingTooth";
    es.es_TextFormat = (UBYTE *)text;
    es.es_GadgetFormat = (UBYTE *)"OK";
    EasyRequestArgs(gui_window, &es, NULL, NULL);
}

/* Shows the server state: status text and the Start/Stop button. */
static void show_state(BOOL force)
{
    BOOL now = obp_server_running() != 0;
    const char *label = now ? "Stop" : "Start";
    struct Gadget *g;
    struct IntuiText *it;

    if (!win || (now == running && !force))
        return;
    running = now;
    snprintf(statusbuf, sizeof(statusbuf), "%s", now ? "on (BTObex is running)" : "off");
    GT_SetGadgetAttrs(gad[O_STATUS], win, NULL, GTTX_Text, (ULONG)statusbuf, TAG_DONE);

    g = gad[O_STARTSTOP];
    it = g->GadgetText;
    if (it && it->IText != (UBYTE *)label) {
        it->IText = (UBYTE *)label;
        it->LeftEdge = (WORD)((g->Width - lay_text_w(label)) / 2);
        EraseRect(win->RPort, g->LeftEdge + 2, g->TopEdge + 1, g->LeftEdge + g->Width - 3,
                  g->TopEdge + g->Height - 2);
        RefreshGList(g, win, NULL, 1);
    }
}

static ULONG kb_of(const struct ObxPrefs *p)
{
    return (p->maxsize + 1023UL) / 1024UL;
}

/* ---- the window ------------------------------------------------------------ */

BOOL ow_is_open(void)
{
    return win != NULL;
}

ULONG ow_sigmask(void)
{
    return win ? 1UL << win->UserPort->mp_SigBit : 0;
}

void ow_close(void)
{
    if (win) {
        CloseWindow(win);
        win = NULL;
    }
    if (glist) {
        FreeGadgets(glist);
        glist = NULL;
    }
}

BOOL ow_open(void)
{
    UWORD gx = lay.lay_GapX, gy = lay.lay_GapY, bh = lay.lay_ButtonH;
    UWORD fh = lay.lay_FontH, fw = lay.lay_FontW, cbh = (UWORD)(fh + 2);
    UWORD x0 = lay.lay_BorderL + gx, y = lay.lay_BarH + gy;
    UWORD lblw, ctlw, cw, w, bw, ssw, chw, chooseW, strw, i;
    struct Gadget *g;
    static const char *const lbl[] = { "Receiving files", "Inbox", "Accept files from",
                                       "Maximum size (KB)" };

    if (win) {
        WindowToFront(win);
        ActivateWindow(win);
        return TRUE;
    }
    if (!gui_window)
        return FALSE;
    work = prefs.ps_Obx;
    orig_kb = kb_of(&work);

    lblw = 0;
    for (i = 0; i < 4; i++)
        if (lay_text_w(lbl[i]) > lblw)
            lblw = lay_text_w(lbl[i]);
    lblw = (UWORD)(lblw + gx);
    chw = 0;
    for (i = 0; l_accept[i]; i++)
        if (lay_text_w(l_accept[i]) > chw)
            chw = lay_text_w(l_accept[i]);
    ctlw = (UWORD)(chw + 2 * fh + fw);
    if (ctlw < lay_x(36))
        ctlw = lay_x(36);
    cw = (UWORD)(lblw + ctlw);
    w = (UWORD)(cw + 2 * gx);
    bw = lay_button_w("Cancel");
    ssw = lay_button_w("Start");
    if (lay_button_w("Stop") > ssw)
        ssw = lay_button_w("Stop");
    chooseW = lay_button_w("Choose...");
    strw = (UWORD)(ctlw - chooseW - gx);

    g = CreateContext(&glist);
    if (!g)
        return FALSE;
    running = obp_server_running() != 0;
    snprintf(statusbuf, sizeof(statusbuf), "%s", running ? "on (BTObex is running)" : "off");

    g = mk(TEXT_KIND, g, (UWORD)(x0 + lblw), y, (UWORD)(ctlw - ssw - gx), bh, "Receiving files",
           O_STATUS, PLACETEXT_LEFT,
           (struct TagItem[]){ { GTTX_Text, (ULONG)statusbuf }, { GTTX_Border, TRUE }, { TAG_DONE, 0 } });
    g = mk(BUTTON_KIND, g, (UWORD)(x0 + lblw + ctlw - ssw), y, ssw, bh, running ? "Stop" : "Start",
           O_STARTSTOP, PLACETEXT_IN, (struct TagItem[]){ { TAG_DONE, 0 } });
    y += bh + gy;
    g = mk(STRING_KIND, g, (UWORD)(x0 + lblw), y, strw, bh, "Inbox", O_INBOX, PLACETEXT_LEFT,
           (struct TagItem[]){ { GTST_String, (ULONG)work.inbox }, { GTST_MaxChars, OBX_PREFS_PATH_MAX - 1 },
                               { TAG_DONE, 0 } });
    g = mk(BUTTON_KIND, g, (UWORD)(x0 + lblw + strw + gx), y, chooseW, bh, "Choose...", O_CHOOSE,
           PLACETEXT_IN, (struct TagItem[]){ { GA_Disabled, AslBase == NULL }, { TAG_DONE, 0 } });
    y += bh + gy;
    g = mk(CYCLE_KIND, g, (UWORD)(x0 + lblw), y, ctlw, bh, "Accept files from", O_ACCEPT, PLACETEXT_LEFT,
           (struct TagItem[]){ { GTCY_Labels, (ULONG)l_accept }, { GTCY_Active, work.accept },
                               { TAG_DONE, 0 } });
    y += bh + gy;
    g = mk(INTEGER_KIND, g, (UWORD)(x0 + lblw), y, lay_x(10), bh, "Maximum size (KB)", O_MAXKB,
           PLACETEXT_LEFT,
           (struct TagItem[]){ { GTIN_Number, orig_kb }, { GTIN_MaxChars, 8 }, { TAG_DONE, 0 } });
    y += bh + gy;
    g = mk(CHECKBOX_KIND, g, x0, y, 26, cbh, "\"Bluetooth\" icon on Workbench", O_APPICON, PLACETEXT_RIGHT,
           (struct TagItem[]){ { GTCB_Checked, work.appicon != 0 }, { TAG_DONE, 0 } });
    y += cbh + gy;
    g = mk(CHECKBOX_KIND, g, x0, y, 26, cbh, "Progress window for every transfer", O_PROGRESS,
           PLACETEXT_RIGHT, (struct TagItem[]){ { GTCB_Checked, work.progress != 0 }, { TAG_DONE, 0 } });
    y += cbh + gy;
    g = mk(BUTTON_KIND, g, x0, y, bw, bh, "OK", O_OK, PLACETEXT_IN, (struct TagItem[]){ { TAG_DONE, 0 } });
    g = mk(BUTTON_KIND, g, (UWORD)(x0 + cw - bw), y, bw, bh, "Cancel", O_CANCEL, PLACETEXT_IN,
           (struct TagItem[]){ { TAG_DONE, 0 } });
    y += bh + gy;
    if (!g) {
        FreeGadgets(glist);
        glist = NULL;
        return FALSE;
    }

    win = OpenWindowTags(NULL,
        WA_Left, (ULONG)(gui_window->LeftEdge + 16),
        WA_Top, (ULONG)(gui_window->TopEdge + 16),
        WA_InnerWidth, w,
        WA_InnerHeight, (ULONG)(y - lay.lay_BarH),
        WA_Title, (ULONG)"BoingTooth File Exchange",
        WA_PubScreen, (ULONG)prefs.ps_Screen,
        WA_Flags, WFLG_DRAGBAR | WFLG_DEPTHGADGET | WFLG_CLOSEGADGET | WFLG_ACTIVATE | WFLG_SMART_REFRESH,
        WA_IDCMP, IDCMP_CLOSEWINDOW | IDCMP_REFRESHWINDOW | IDCMP_GADGETUP | BUTTONIDCMP |
                  CHECKBOXIDCMP | CYCLEIDCMP | STRINGIDCMP,
        WA_Gadgets, (ULONG)glist,
        TAG_DONE);
    if (!win) {
        FreeGadgets(glist);
        glist = NULL;
        return FALSE;
    }
    GT_RefreshWindow(win, NULL);
    return TRUE;
}

void ow_refresh(void)
{
    if (!win)
        return;
    work = prefs.ps_Obx;
    orig_kb = kb_of(&work);
    GT_SetGadgetAttrs(gad[O_INBOX], win, NULL, GTST_String, (ULONG)work.inbox, TAG_DONE);
    GT_SetGadgetAttrs(gad[O_ACCEPT], win, NULL, GTCY_Active, work.accept, TAG_DONE);
    GT_SetGadgetAttrs(gad[O_MAXKB], win, NULL, GTIN_Number, orig_kb, TAG_DONE);
    GT_SetGadgetAttrs(gad[O_APPICON], win, NULL, GTCB_Checked, work.appicon != 0, TAG_DONE);
    GT_SetGadgetAttrs(gad[O_PROGRESS], win, NULL, GTCB_Checked, work.progress != 0, TAG_DONE);
}

void ow_tick(void)
{
    show_state(FALSE);
}

/* Reads the string and integer gadgets into the working copy. */
static void collect(void)
{
    const char *s = str_value(O_INBOX);
    LONG kb = int_value(O_MAXKB);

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
}

static void choose_inbox(void)
{
    struct FileRequester *fr;

    if (!AslBase || !win)
        return;
    fr = (struct FileRequester *)AllocAslRequestTags(ASL_FileRequest,
        ASLFR_Window, (ULONG)win,
        ASLFR_TitleText, (ULONG)"Choose the inbox folder",
        ASLFR_DrawersOnly, TRUE,
        ASLFR_InitialDrawer, (ULONG)str_value(O_INBOX),
        TAG_DONE);
    if (!fr)
        return;
    if (AslRequest(fr, NULL) && fr->fr_Drawer && fr->fr_Drawer[0])
        GT_SetGadgetAttrs(gad[O_INBOX], win, NULL, GTST_String, (ULONG)fr->fr_Drawer, TAG_DONE);
    FreeAslRequest(fr);
}

static void start_stop(void)
{
    struct ObxMsg m;
    int i;

    if (obp_server_running()) {
        memset(&m, 0, sizeof(m));
        m.msg.mn_Node.ln_Type = NT_MESSAGE;
        m.msg.mn_Length = sizeof(m);
        m.cmd = OBX_MSG_QUIT;
        obp_server_cmd(&m);
        for (i = 0; i < 10 && obp_server_running(); i++)
            Delay(5);
    } else if (!obp_server_start()) {
        error_requester("C:BTObex cannot be started");
    }
    show_state(TRUE);
}

void ow_handle_idcmp(void)
{
    struct IntuiMessage *im;

    while (win && (im = GT_GetIMsg(win->UserPort)) != NULL) {
        ULONG cls = im->Class;
        UWORD code = im->Code;
        struct Gadget *g = (struct Gadget *)im->IAddress;

        GT_ReplyIMsg(im);
        if (cls == IDCMP_CLOSEWINDOW) {
            ow_close();
        } else if (cls == IDCMP_REFRESHWINDOW) {
            GT_BeginRefresh(win);
            GT_EndRefresh(win, TRUE);
        } else if (cls == IDCMP_GADGETUP && g) {
            BOOL on = (g->Flags & GFLG_SELECTED) != 0;

            switch (g->GadgetID) {
            case O_STARTSTOP: start_stop(); break;
            case O_CHOOSE:    choose_inbox(); break;
            case O_ACCEPT:    work.accept = (UBYTE)(code < 4 ? code : OBX_ACC_TRUSTED); break;
            case O_APPICON:   work.appicon = on; break;
            case O_PROGRESS:  work.progress = on; break;
            case O_OK:
                collect();
                prefs.ps_Obx = work;
                ow_close();
                break;
            case O_CANCEL:
                ow_close();
                break;
            default:
                break;
            }
        }
    }
}

/* ---- Send files ---------------------------------------------------------------- */

static BOOL full_path(BPTR lock, const char *name, char *out)
{
    out[0] = 0;
    if (lock) {
        if (!NameFromLock(lock, (STRPTR)out, OW_PATH_BUF))
            return FALSE;
    }
    if (name && name[0])
        return AddPart((STRPTR)out, (CONST_STRPTR)name, OW_PATH_BUF) != 0;
    return out[0] != 0;
}

void ow_send_files(const struct DLEntry *e)
{
    struct FileRequester *fr;
    struct ObxMsg m;
    char title[64], text[96], drawer_path[OW_PATH_BUF];
    char **files = NULL;
    char *bufs;
    ULONG n = 0, i, count = 0;
    LONG res;

    if (!e)
        return;
    if (!AslBase) {
        error_requester("asl.library 37 or newer is needed to choose files");
        return;
    }
    snprintf(title, sizeof(title), "Send to %s", e->de_Config.dc_Alias[0] ? e->de_Config.dc_Alias : e->de_Name);

    gui_block(TRUE);
    fr = (struct FileRequester *)AllocAslRequestTags(ASL_FileRequest,
        ASLFR_Window, (ULONG)gui_window,
        ASLFR_TitleText, (ULONG)title,
        ASLFR_DoMultiSelect, TRUE,
        TAG_DONE);
    if (!fr) {
        gui_block(FALSE);
        say("Not enough memory");
        return;
    }
    if (!AslRequest(fr, NULL)) {
        FreeAslRequest(fr);
        gui_block(FALSE);
        return;
    }

    n = (ULONG)fr->fr_NumArgs;
    if (n == 0 && fr->fr_File && fr->fr_File[0])
        n = 1;
    if (n == 0) {
        FreeAslRequest(fr);
        gui_block(FALSE);
        return;
    }
    files = (char **)AllocVec((n + 1) * sizeof(char *) + n * OW_PATH_BUF, MEMF_PUBLIC | MEMF_CLEAR);
    if (!files) {
        FreeAslRequest(fr);
        gui_block(FALSE);
        say("Not enough memory");
        return;
    }
    bufs = (char *)(files + n + 1);
    if (fr->fr_NumArgs > 0 && fr->fr_ArgList) {
        for (i = 0; i < n; i++)
        {
            char *slot = bufs + count * OW_PATH_BUF;

            if (full_path(fr->fr_ArgList[i].wa_Lock, (const char *)fr->fr_ArgList[i].wa_Name, slot))
                files[count++] = slot;
        }
    } else {
        strncpy(drawer_path, (const char *)fr->fr_Drawer, sizeof(drawer_path) - 1);
        drawer_path[sizeof(drawer_path) - 1] = 0;
        if (AddPart((STRPTR)drawer_path, fr->fr_File, sizeof(drawer_path))) {
            strcpy(bufs, drawer_path);
            files[count++] = bufs;
        }
    }
    FreeAslRequest(fr);
    if (count == 0) {
        FreeVec(files);
        gui_block(FALSE);
        say("Cannot find the chosen files");
        return;
    }
    files[count] = NULL;

    if (!obp_server_running()) {
        say("Starting the file exchange...");
        if (!obp_server_start()) {
            FreeVec(files);
            gui_block(FALSE);
            error_requester("C:BTObex cannot be started");
            return;
        }
    }

    memset(&m, 0, sizeof(m));
    m.msg.mn_Node.ln_Type = NT_MESSAGE;
    m.msg.mn_Length = sizeof(m);
    m.cmd = OBX_MSG_SEND;
    memcpy(m.addr, e->de_Addr, 6);
    strncpy(m.peer, e->de_Config.dc_Alias[0] ? e->de_Config.dc_Alias : e->de_Name, sizeof(m.peer) - 1);
    m.files = files;
    res = obp_server_cmd(&m);
    FreeVec(files);
    gui_block(FALSE);

    switch (res) {
    case OBX_R_OK:
        snprintf(text, sizeof(text), "Sending %lu file%s to %s", (unsigned long)count,
                 count == 1 ? "" : "s", m.peer);
        say(text);
        break;
    case OBX_R_BUSY:
        say("The file exchange is busy, try again later");
        break;
    case OBX_R_STOPPED:
        say("Bluetooth is not running");
        break;
    case OBX_R_NOMEM:
        say("Not enough memory");
        break;
    default:
        say("C:BTObex cannot be reached");
        break;
    }
}

/* ---- single instance port --------------------------------------------------------- */

BOOL ow_port_init(BOOL files)
{
    struct MsgPort *reply = NULL, *other;
    struct ObxMsg m;

    if (!AslBase)
        AslBase = OpenLibrary("asl.library", 37);

    port = CreateMsgPort();
    if (!port)
        return TRUE;                    /* run without the single instance guard */
    port->mp_Node.ln_Name = (char *)OBP_PREFS_PORT_NAME;
    port->mp_Node.ln_Pri = 0;

    Forbid();
    other = FindPort((CONST_STRPTR)OBP_PREFS_PORT_NAME);
    if (!other) {
        AddPort(port);
        port_added = TRUE;
    } else {
        reply = CreateMsgPort();
        if (reply) {
            memset(&m, 0, sizeof(m));
            m.msg.mn_Node.ln_Type = NT_MESSAGE;
            m.msg.mn_Length = sizeof(m);
            m.msg.mn_ReplyPort = reply;
            m.cmd = files ? OBX_MSG_OPENFILES : OBX_MSG_FRONT;
            PutMsg(other, &m.msg);
        }
    }
    Permit();
    if (!other)
        return TRUE;

    if (reply) {
        WaitPort(reply);
        GetMsg(reply);
        DeleteMsgPort(reply);
    }
    DeleteMsgPort(port);
    port = NULL;
    if (AslBase) {
        CloseLibrary(AslBase);
        AslBase = NULL;
    }
    return FALSE;
}

ULONG ow_port_sigmask(void)
{
    return port ? 1UL << port->mp_SigBit : 0;
}

static void drain_port(BOOL act)
{
    struct ObxMsg *m;

    while (port && (m = (struct ObxMsg *)GetMsg(port)) != NULL) {
        if (act && gui_window) {
            if (m->cmd == OBX_MSG_FRONT || m->cmd == OBX_MSG_OPENFILES) {
                ScreenToFront(gui_window->WScreen);
                WindowToFront(gui_window);
                ActivateWindow(gui_window);
                if (m->cmd == OBX_MSG_OPENFILES)
                    ow_open();
            }
        }
        m->result = OBX_R_OK;
        ReplyMsg(&m->msg);
    }
}

void ow_port_handle(void)
{
    drain_port(TRUE);
}

void ow_port_exit(void)
{
    if (port) {
        if (port_added) {
            Forbid();
            RemPort(port);
            Permit();
            port_added = FALSE;
        }
        drain_port(FALSE);
        DeleteMsgPort(port);
        port = NULL;
    }
    if (AslBase) {
        CloseLibrary(AslBase);
        AslBase = NULL;
    }
}
