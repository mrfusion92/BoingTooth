/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

/* Global settings window: edits a copy of prefs.ps_Cfg. */

#include <exec/types.h>
#include <intuition/intuition.h>
#include <intuition/gadgetclass.h>
#include <libraries/gadtools.h>
#include <proto/exec.h>
#include <proto/intuition.h>
#include <proto/gadtools.h>

#include "prefs.h"
#include "compiler.h"
#include "libc_min.h"

extern struct Window *gui_window;

enum {
    S_NAME = 1, S_START, S_VISFOR, S_RECONNECT, S_REBOOT, S_SPEED, S_PAIRING, S_PIN,
    S_QUALITY, S_WIDEBAND, S_TRANSPORT, S_BAUD, S_PRI, S_LOG, S_SNOOP, S_SNOOPFILE,
    S_NOTE, S_OK, S_CANCEL, S_COUNT
};

static struct Window *win;
static struct Gadget *glist;
static struct Gadget *gad[S_COUNT];
static struct BTConfig work;

static const char *const l_start[]     = { "Hidden", "Connectable", "Visible", NULL };
static const char *const l_pairing[]   = { "Always ask", "Accept simple pairing", NULL };
static const char *const l_quality[]   = { "Low", "Standard", "High", NULL };
static const char *const l_transport[] = { "Automatic", "Polling", "Interrupts", "DMA", NULL };
static const char *const l_baud[]      = { "Automatic", "115200", "921600", "2000000", "3000000", NULL };
static const char *const l_log[]       = { "Errors", "Warnings", "Info", "Debug", NULL };

static const UBYTE  quality_val[3] = { BTAQ_LOW, BTAQ_STANDARD, BTAQ_HIGH };
static const ULONG  baud_val[5]    = { 0, 115200UL, 921600UL, 2000000UL, 3000000UL };

static LONG speed_disp(REGARG(struct Gadget *g, "a0"), REGARG(WORD level, "d0"))
{
    UNUSED(g);
    return (LONG)level * 25;
}

static LONG quality_index(UBYTE v)
{
    int i;

    for (i = 0; i < 3; i++)
        if (quality_val[i] == v)
            return i;
    return 2;
}

static LONG baud_index(ULONG v)
{
    int i;

    for (i = 0; i < 5; i++)
        if (baud_val[i] == v)
            return i;
    return 0;
}

static struct Gadget *mk(UWORD kind, struct Gadget *prev, UWORD x, UWORD y, UWORD w, UWORD h,
                         CONST_STRPTR label, UWORD id, ULONG flags, struct TagItem *tags)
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

BOOL sw_is_open(void)
{
    return win != NULL;
}

ULONG sw_sigmask(void)
{
    return win ? 1UL << win->UserPort->mp_SigBit : 0;
}

void sw_close(void)
{
    if (win) {
        CloseWindow(win);
        win = NULL;
        gui_block(FALSE);
    }
    if (glist) {
        FreeGadgets(glist);
        glist = NULL;
    }
}

BOOL sw_open(void)
{
    UWORD gx = lay.lay_GapX, gy = lay.lay_GapY, bh = lay.lay_ButtonH;
    UWORD fh = lay.lay_FontH, cbh = (UWORD)(fh + 2);
    UWORD x0 = lay.lay_BorderL + gx, ytop = lay.lay_BarH + gy;
    UWORD yl = ytop, yr = ytop;
    UWORD lblw, ctlw, colw, xr, w, bw, y;
    struct Gadget *g;
    int i;
    static const char *const lbl[] = {
        "Bluetooth name", "At startup", "Visible for (s, 0 = always)", "Mouse speed", "Pairing",
        "Audio quality", "Transport *", "UART speed *", "Task priority *", "Log level",
        "HCI log file"
    };

    if (win)
        return FALSE;
    work = prefs.ps_Cfg;

    lblw = 0;
    for (i = 0; i < 11; i++)
        if (lay_text_w(lbl[i]) > lblw)
            lblw = lay_text_w(lbl[i]);
    lblw = (UWORD)(lblw + gx);
    ctlw = lay_x(26);
    colw = (UWORD)(lblw + ctlw);
    xr = (UWORD)(x0 + colw + 2 * gx);
    w = (UWORD)(2 * colw + 3 * gx);

    g = CreateContext(&glist);
    if (!g)
        return FALSE;

    /* left column */
    g = mk(STRING_KIND, g, (UWORD)(x0 + lblw), yl, ctlw, bh, "Bluetooth name", S_NAME, PLACETEXT_LEFT,
           (struct TagItem[]){ { GTST_String, (ULONG)work.bc_Name }, { GTST_MaxChars, 63 }, { TAG_DONE, 0 } });
    yl += bh + gy;
    g = mk(CYCLE_KIND, g, (UWORD)(x0 + lblw), yl, ctlw, bh, "At startup", S_START, PLACETEXT_LEFT,
           (struct TagItem[]){ { GTCY_Labels, (ULONG)l_start }, { GTCY_Active, work.bc_ScanMode }, { TAG_DONE, 0 } });
    yl += bh + gy;
    g = mk(INTEGER_KIND, g, (UWORD)(x0 + lblw), yl, lay_x(8), bh, "Visible for (s, 0 = always)", S_VISFOR,
           PLACETEXT_LEFT,
           (struct TagItem[]){ { GTIN_Number, work.bc_VisibleTimeout }, { GTIN_MaxChars, 5 }, { TAG_DONE, 0 } });
    yl += bh + gy;
    g = mk(CHECKBOX_KIND, g, x0, yl, 26, cbh, "Reconnect paired devices", S_RECONNECT, PLACETEXT_RIGHT,
           (struct TagItem[]){ { GTCB_Checked, work.bc_AutoReconnect != 0 }, { TAG_DONE, 0 } });
    yl += cbh + gy;
    g = mk(CHECKBOX_KIND, g, x0, yl, 26, cbh, "Ctrl+Alt+Del reboots", S_REBOOT, PLACETEXT_RIGHT,
           (struct TagItem[]){ { GTCB_Checked, work.bc_RebootKeys != 0 }, { TAG_DONE, 0 } });
    yl += cbh + gy;
    g = mk(SLIDER_KIND, g, (UWORD)(x0 + lblw), yl, ctlw, bh, "Mouse speed", S_SPEED, PLACETEXT_LEFT,
           (struct TagItem[]){ { GTSL_Min, 1 }, { GTSL_Max, 16 }, { GTSL_Level, work.bc_MouseSpeed / 25 },
                               { GTSL_LevelFormat, (ULONG)"%ld%%" }, { GTSL_MaxLevelLen, 4 },
                               { GTSL_DispFunc, (ULONG)speed_disp }, { GA_RelVerify, TRUE }, { TAG_DONE, 0 } });
    yl += bh + gy;
    g = mk(CYCLE_KIND, g, (UWORD)(x0 + lblw), yl, ctlw, bh, "Pairing", S_PAIRING, PLACETEXT_LEFT,
           (struct TagItem[]){ { GTCY_Labels, (ULONG)l_pairing }, { GTCY_Active, work.bc_PairingMode }, { TAG_DONE, 0 } });
    yl += bh + gy;
    g = mk(CHECKBOX_KIND, g, x0, yl, 26, cbh, "Allow PIN pairing (old devices)", S_PIN, PLACETEXT_RIGHT,
           (struct TagItem[]){ { GTCB_Checked, work.bc_LegacyPin != 0 }, { TAG_DONE, 0 } });
    yl += cbh + gy;

    /* right column */
    g = mk(CYCLE_KIND, g, (UWORD)(xr + lblw), yr, ctlw, bh, "Audio quality", S_QUALITY, PLACETEXT_LEFT,
           (struct TagItem[]){ { GTCY_Labels, (ULONG)l_quality },
                               { GTCY_Active, (ULONG)quality_index(work.bc_AudioQuality) }, { TAG_DONE, 0 } });
    yr += bh + gy;
    g = mk(CHECKBOX_KIND, g, xr, yr, 26, cbh, "Wideband microphone (mSBC)", S_WIDEBAND, PLACETEXT_RIGHT,
           (struct TagItem[]){ { GTCB_Checked, work.bc_Wideband != 0 }, { TAG_DONE, 0 } });
    yr += cbh + gy;
    g = mk(CYCLE_KIND, g, (UWORD)(xr + lblw), yr, ctlw, bh, "Transport *", S_TRANSPORT, PLACETEXT_LEFT,
           (struct TagItem[]){ { GTCY_Labels, (ULONG)l_transport }, { GTCY_Active, work.bc_Transport }, { TAG_DONE, 0 } });
    yr += bh + gy;
    g = mk(CYCLE_KIND, g, (UWORD)(xr + lblw), yr, ctlw, bh, "UART speed *", S_BAUD, PLACETEXT_LEFT,
           (struct TagItem[]){ { GTCY_Labels, (ULONG)l_baud }, { GTCY_Active, (ULONG)baud_index(work.bc_Baud) },
                               { TAG_DONE, 0 } });
    yr += bh + gy;
    g = mk(INTEGER_KIND, g, (UWORD)(xr + lblw), yr, lay_x(8), bh, "Task priority *", S_PRI, PLACETEXT_LEFT,
           (struct TagItem[]){ { GTIN_Number, (ULONG)(LONG)work.bc_TaskPri }, { GTIN_MaxChars, 3 }, { TAG_DONE, 0 } });
    yr += bh + gy;
    g = mk(CYCLE_KIND, g, (UWORD)(xr + lblw), yr, ctlw, bh, "Log level", S_LOG, PLACETEXT_LEFT,
           (struct TagItem[]){ { GTCY_Labels, (ULONG)l_log }, { GTCY_Active, work.bc_LogLevel }, { TAG_DONE, 0 } });
    yr += bh + gy;
    g = mk(CHECKBOX_KIND, g, xr, yr, 26, cbh, "HCI log at startup", S_SNOOP, PLACETEXT_RIGHT,
           (struct TagItem[]){ { GTCB_Checked, work.bc_Snoop != 0 }, { TAG_DONE, 0 } });
    yr += cbh + gy;
    g = mk(STRING_KIND, g, (UWORD)(xr + lblw), yr, ctlw, bh, "HCI log file", S_SNOOPFILE, PLACETEXT_LEFT,
           (struct TagItem[]){ { GTST_String, (ULONG)work.bc_SnoopFile }, { GTST_MaxChars, 107 }, { TAG_DONE, 0 } });
    yr += bh + gy;

    y = yl > yr ? yl : yr;
    g = mk(TEXT_KIND, g, x0, y, (UWORD)(w - 2 * gx), (UWORD)(fh + 4), NULL, S_NOTE, 0,
           (struct TagItem[]){ { GTTX_Text, (ULONG)"* takes effect after BoingTooth STOP and START" },
                               { TAG_DONE, 0 } });
    y += fh + 4 + gy;
    bw = lay_button_w("Cancel");
    g = mk(BUTTON_KIND, g, x0, y, bw, bh, "OK", S_OK, PLACETEXT_IN, (struct TagItem[]){ { TAG_DONE, 0 } });
    g = mk(BUTTON_KIND, g, (UWORD)(x0 + w - 2 * gx - bw), y, bw, bh, "Cancel", S_CANCEL, PLACETEXT_IN,
           (struct TagItem[]){ { TAG_DONE, 0 } });
    y += bh + gy;
    if (!g) {
        FreeGadgets(glist);
        glist = NULL;
        return FALSE;
    }

    win = OpenWindowTags(NULL,
        WA_Left, (ULONG)(gui_window ? gui_window->LeftEdge + 16 : 0),
        WA_Top, (ULONG)(gui_window ? gui_window->TopEdge + 16 : 0),
        WA_InnerWidth, w,
        WA_InnerHeight, (ULONG)(y - lay.lay_BarH),
        WA_Title, (ULONG)"BoingTooth Settings",
        WA_PubScreen, (ULONG)prefs.ps_Screen,
        WA_Flags, WFLG_DRAGBAR | WFLG_DEPTHGADGET | WFLG_CLOSEGADGET | WFLG_ACTIVATE | WFLG_SMART_REFRESH,
        WA_IDCMP, IDCMP_CLOSEWINDOW | IDCMP_REFRESHWINDOW | IDCMP_GADGETUP | IDCMP_GADGETDOWN |
                  IDCMP_MOUSEMOVE | BUTTONIDCMP | CHECKBOXIDCMP | CYCLEIDCMP | SLIDERIDCMP |
                  STRINGIDCMP,
        WA_Gadgets, (ULONG)glist,
        TAG_DONE);
    if (!win) {
        FreeGadgets(glist);
        glist = NULL;
        return FALSE;
    }
    GT_RefreshWindow(win, NULL);
    gui_block(TRUE);
    return TRUE;
}

static LONG int_value(UWORD id)
{
    return ((struct StringInfo *)gad[id]->SpecialInfo)->LongInt;
}

static const char *str_value(UWORD id)
{
    return (const char *)((struct StringInfo *)gad[id]->SpecialInfo)->Buffer;
}

/* Reads the string and integer gadgets into the working copy. */
static void collect(void)
{
    LONG v;

    strncpy(work.bc_Name, str_value(S_NAME), sizeof(work.bc_Name) - 1);
    work.bc_Name[sizeof(work.bc_Name) - 1] = 0;
    if (!work.bc_Name[0])
        strncpy(work.bc_Name, "Amiga", sizeof(work.bc_Name) - 1);
    v = int_value(S_VISFOR);
    work.bc_VisibleTimeout = (UWORD)(v < 0 ? 0 : (v > 3600 ? 3600 : v));
    v = int_value(S_PRI);
    work.bc_TaskPri = (BYTE)(v < -5 ? -5 : (v > 30 ? 30 : v));
    strncpy(work.bc_SnoopFile, str_value(S_SNOOPFILE), sizeof(work.bc_SnoopFile) - 1);
    work.bc_SnoopFile[sizeof(work.bc_SnoopFile) - 1] = 0;
    if (!work.bc_SnoopFile[0])
        strncpy(work.bc_SnoopFile, "RAM:BoingTooth.btsnoop", sizeof(work.bc_SnoopFile) - 1);
}

void sw_handle_idcmp(void)
{
    struct IntuiMessage *im;

    while (win && (im = GT_GetIMsg(win->UserPort)) != NULL) {
        ULONG cls = im->Class;
        UWORD code = im->Code;
        struct Gadget *g = (struct Gadget *)im->IAddress;

        GT_ReplyIMsg(im);
        if (cls == IDCMP_CLOSEWINDOW) {
            sw_close();
        } else if (cls == IDCMP_REFRESHWINDOW) {
            GT_BeginRefresh(win);
            GT_EndRefresh(win, TRUE);
        } else if (cls == IDCMP_MOUSEMOVE) {
            work.bc_MouseSpeed = (UWORD)(code * 25);
        } else if (cls == IDCMP_GADGETUP && g) {
            BOOL on = (g->Flags & GFLG_SELECTED) != 0;

            switch (g->GadgetID) {
            case S_START:     work.bc_ScanMode = (UBYTE)code; break;
            case S_RECONNECT: work.bc_AutoReconnect = on; break;
            case S_REBOOT:    work.bc_RebootKeys = on; break;
            case S_SPEED:     work.bc_MouseSpeed = (UWORD)(code * 25); break;
            case S_PAIRING:   work.bc_PairingMode = (UBYTE)code; break;
            case S_PIN:       work.bc_LegacyPin = on; break;
            case S_QUALITY:   work.bc_AudioQuality = quality_val[code < 3 ? code : 2]; break;
            case S_WIDEBAND:  work.bc_Wideband = on; break;
            case S_TRANSPORT: work.bc_Transport = (UBYTE)code; break;
            case S_BAUD:      work.bc_Baud = baud_val[code < 5 ? code : 0]; break;
            case S_LOG:       work.bc_LogLevel = (UBYTE)code; break;
            case S_SNOOP:     work.bc_Snoop = on; break;
            case S_OK:
                collect();
                prefs.ps_Cfg = work;
                prefs.ps_Dirty = TRUE;
                sw_close();
                break;
            case S_CANCEL:
                sw_close();
                break;
            default:
                break;
            }
        }
    }
}
