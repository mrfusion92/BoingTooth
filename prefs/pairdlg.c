/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

/* Pairing dialogs: one at a time, the main window is blocked meanwhile. */

#include <exec/types.h>
#include <intuition/intuition.h>
#include <intuition/gadgetclass.h>
#include <libraries/gadtools.h>
#include <proto/exec.h>
#include <proto/intuition.h>
#include <proto/gadtools.h>

#include "prefs.h"
#include "libc_min.h"

#define PD_TIMEOUT_S  30

extern struct Window *gui_window;

enum { P_L1 = 1, P_L2, P_L3, P_INPUT, P_OK, P_CANCEL, P_COUNT };

static struct Window *win;
static struct Gadget *glist;
static struct Gadget *gad[P_COUNT];
static BOOL   open_flag;
static UBYTE  addr[6];
static UBYTE  atype;
static UBYTE  method;
static ULONG  request_id;
static ULONG  start_s;
static char   l1[112], l2[112], l3[48];
static char   addrtxt[BTC_ADDRSTR_LEN];

static CONST_STRPTR profile_name(UBYTE p)
{
    switch (p) {
    case BTPROFB_HID:   return "the keyboard/mouse (HID) service";
    case BTPROFB_HOGP:  return "the HID over GATT service";
    case BTPROFB_SPP:   return "the serial port service";
    case BTPROFB_A2DP:  return "audio streaming";
    case BTPROFB_AVRCP: return "the media remote control";
    case BTPROFB_HFP:   return "the headset (hands-free) service";
    case BTPROFB_BAS:   return "the battery service";
    default:            return "a service";
    }
}

static struct Gadget *mk(UWORD kind, struct Gadget *prev, UWORD x, UWORD y, UWORD w, UWORD h,
                         CONST_STRPTR label, UWORD id, struct TagItem *tags)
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
    ng.ng_Flags = kind == BUTTON_KIND ? PLACETEXT_IN : 0;
    ng.ng_VisualInfo = prefs.ps_VisualInfo;
    prev = CreateGadgetA(kind, prev, &ng, tags);
    gad[id] = prev;
    return prev;
}

static void set_line(UWORD id, const char *text)
{
    if (win && gad[id])
        GT_SetGadgetAttrs(gad[id], win, NULL, GTTX_Text, (ULONG)text, TAG_DONE);
}

BOOL pd_is_open(void)
{
    return open_flag;
}

ULONG pd_sigmask(void)
{
    return win ? 1UL << win->UserPort->mp_SigBit : 0;
}

void pd_close(void)
{
    if (win) {
        CloseWindow(win);
        win = NULL;
    }
    if (glist) {
        FreeGadgets(glist);
        glist = NULL;
    }
    if (open_flag) {
        open_flag = FALSE;
        gui_block(FALSE);
    }
}

static void reply(BOOL accept)
{
    ULONG passkey = 0;
    char pin[24];
    CONST_STRPTR pinp = NULL;

    if (accept && gad[P_INPUT]) {
        struct StringInfo *si = (struct StringInfo *)gad[P_INPUT]->SpecialInfo;

        if (method == BTPAIRM_PASSKEY_ENTRY) {
            passkey = (ULONG)si->LongInt;
        } else if (method == BTPAIRM_PIN) {
            strncpy(pin, (const char *)si->Buffer, sizeof(pin) - 1);
            pin[sizeof(pin) - 1] = 0;
            if (pin[0] == 0) {
                gui_message("Enter the PIN first");
                return;
            }
            pinp = (CONST_STRPTR)pin;
        }
    }
    bio_pairreply(addr, accept ? BTPR_ACCEPT : BTPR_REJECT, passkey, pinp, request_id);
    pd_close();
}

BOOL pd_open(const struct BTEvent *ev)
{
    UWORD gx = lay.lay_GapX, gy = lay.lay_GapY, bh = lay.lay_ButtonH;
    UWORD x0 = lay.lay_BorderL + gx, y = lay.lay_BarH + gy;
    UWORD lw = lay_x(52), w = (UWORD)(lw + 2 * gx);
    UWORD row = (UWORD)(lay.lay_FontH + 6);
    UWORD bw, bwc, i;
    const char *name = ev->be_U.Pair.Name[0] ? ev->be_U.Pair.Name : "device";
    const char *okl = "OK", *cancell = "Cancel";
    BOOL input = FALSE;
    struct Gadget *g;
    ULONG ms;

    if (open_flag)
        return FALSE;
    memcpy(addr, ev->be_Addr, 6);
    atype = ev->be_AddrType;
    method = ev->be_U.Pair.Method;
    request_id = (ULONG)ev->be_Detail;
    btc_addrstr(addr, addrtxt);
    l1[0] = l2[0] = l3[0] = 0;

    switch (method) {
    case BTPAIRM_NUMERIC:
        snprintf(l1, sizeof(l1), "Pair with %s (%s)?", name, addrtxt);
        snprintf(l2, sizeof(l2), "Check that this number is shown on the device:");
        snprintf(l3, sizeof(l3), "%06lu", (unsigned long)ev->be_U.Pair.Value);
        okl = "Pair";
        break;
    case BTPAIRM_PASSKEY_DISPLAY:
        snprintf(l1, sizeof(l1), "Type this code on %s and press Return:", name);
        snprintf(l2, sizeof(l2), "Typed: ------");
        snprintf(l3, sizeof(l3), "%06lu", (unsigned long)ev->be_U.Pair.Value);
        okl = NULL;
        break;
    case BTPAIRM_PASSKEY_ENTRY:
        snprintf(l1, sizeof(l1), "Enter the code shown on %s:", name);
        input = TRUE;
        break;
    case BTPAIRM_PIN:
        snprintf(l1, sizeof(l1), "Enter the PIN for %s (often 0000):", name);
        if (ev->be_U.Pair.Flags & BTPAIRF_PIN16)
            snprintf(l2, sizeof(l2), "16 digits needed");
        input = TRUE;
        break;
    case BTPAIRM_AUTHORIZE:
        snprintf(l1, sizeof(l1), "%s wants to use %s.", name, (const char *)profile_name(ev->be_Profile));
        okl = "Allow";
        cancell = "Deny";
        break;
    case BTPAIRM_JUSTWORKS:
    default:
        snprintf(l1, sizeof(l1), "%s wants to pair with this Amiga.", name);
        okl = "Allow";
        cancell = "Deny";
        break;
    }

    g = CreateContext(&glist);
    if (!g)
        return FALSE;
    g = mk(TEXT_KIND, g, x0, y, lw, row, NULL, P_L1,
           (struct TagItem[]){ { GTTX_Text, (ULONG)l1 }, { TAG_DONE, 0 } });
    y += row;
    g = mk(TEXT_KIND, g, x0, y, lw, row, NULL, P_L2,
           (struct TagItem[]){ { GTTX_Text, (ULONG)l2 }, { TAG_DONE, 0 } });
    y += row;
    g = mk(TEXT_KIND, g, x0, y, lw, (UWORD)(row + 4), NULL, P_L3,
           (struct TagItem[]){ { GTTX_Text, (ULONG)l3 }, { GTTX_Border, TRUE },
                               { GTTX_Justification, GTJ_CENTER }, { TAG_DONE, 0 } });
    y += row + 4 + gy;
    gad[P_INPUT] = NULL;
    if (input) {
        if (method == BTPAIRM_PASSKEY_ENTRY)
            g = mk(INTEGER_KIND, g, x0, y, lay_x(16), bh, NULL, P_INPUT,
                   (struct TagItem[]){ { GTIN_MaxChars, 6 }, { GTIN_Number, 0 },
                                       { GA_TabCycle, TRUE }, { TAG_DONE, 0 } });
        else
            g = mk(STRING_KIND, g, x0, y, lay_x(24), bh, NULL, P_INPUT,
                   (struct TagItem[]){ { GTST_MaxChars, 16 }, { GTST_String, (ULONG)"" },
                                       { TAG_DONE, 0 } });
        y += bh + gy;
    }
    bw = lay_button_w(okl ? okl : "OK");
    bwc = lay_button_w(cancell);
    if (bwc > bw) bw = bwc;
    gad[P_OK] = NULL;
    if (okl)
        g = mk(BUTTON_KIND, g, x0, y, bw, bh, okl, P_OK, (struct TagItem[]){ { TAG_DONE, 0 } });
    g = mk(BUTTON_KIND, g, (UWORD)(x0 + lw - bw), y, bw, bh, cancell, P_CANCEL,
           (struct TagItem[]){ { TAG_DONE, 0 } });
    y += bh + gy;
    (void)i;
    if (!g) {
        FreeGadgets(glist);
        glist = NULL;
        return FALSE;
    }

    win = OpenWindowTags(NULL,
        WA_Left, (ULONG)(gui_window ? gui_window->LeftEdge + 16 :
                         (prefs.ps_Screen->Width - w) / 2),
        WA_Top, (ULONG)(gui_window ? gui_window->TopEdge + 40 :
                        (prefs.ps_Screen->Height - y) / 2),
        WA_InnerWidth, w,
        WA_InnerHeight, (ULONG)(y - lay.lay_BarH),
        WA_Title, (ULONG)"Pairing",
        WA_PubScreen, (ULONG)prefs.ps_Screen,
        WA_Flags, WFLG_DRAGBAR | WFLG_DEPTHGADGET | WFLG_ACTIVATE | WFLG_SMART_REFRESH,
        WA_IDCMP, IDCMP_REFRESHWINDOW | IDCMP_GADGETUP | BUTTONIDCMP | STRINGIDCMP | IDCMP_VANILLAKEY,
        WA_Gadgets, (ULONG)glist,
        TAG_DONE);
    if (!win) {
        FreeGadgets(glist);
        glist = NULL;
        return FALSE;
    }
    GT_RefreshWindow(win, NULL);
    open_flag = TRUE;
    CurrentTime(&start_s, &ms);
    gui_block(TRUE);
    if (gad[P_INPUT])
        ActivateGadget(gad[P_INPUT], win, NULL);
    return TRUE;
}

void pd_on_event(const struct BTEvent *ev)
{
    if (!open_flag)
        return;
    switch (ev->be_Type) {
    case BTEV_PAIR_KEYPRESS:
        if (method == BTPAIRM_PASSKEY_DISPLAY) {
            UBYTE n = ev->be_U.Pair.Digits, i;
            char *p = l2;

            p += snprintf(l2, sizeof(l2), "Typed: ");
            for (i = 0; i < 6; i++)
                *p++ = i < n ? '*' : '-';
            *p = 0;
            set_line(P_L2, l2);
        }
        break;
    case BTEV_PAIR_DONE:
        pd_close();
        break;
    case BTEV_PAIR_CANCEL:
        if (!ev->be_Detail || (ULONG)ev->be_Detail == request_id) {
            pd_close();
            gui_message("Pairing cancelled by the device");
        }
        break;
    default:
        break;
    }
}

void pd_handle_idcmp(void)
{
    struct IntuiMessage *im;
    ULONG s, m;

    if (!open_flag)
        return;
    CurrentTime(&s, &m);
    if (s - start_s > PD_TIMEOUT_S) {
        bio_pairreply(addr, BTPR_REJECT, 0, NULL, request_id);
        pd_close();
        gui_message("Pairing request timed out");
        return;
    }
    while (win && (im = GT_GetIMsg(win->UserPort)) != NULL) {
        ULONG cls = im->Class;
        UWORD code = im->Code;
        struct Gadget *g = (struct Gadget *)im->IAddress;

        GT_ReplyIMsg(im);
        if (cls == IDCMP_REFRESHWINDOW) {
            GT_BeginRefresh(win);
            GT_EndRefresh(win, TRUE);
        } else if (cls == IDCMP_GADGETUP) {
            if (g->GadgetID == P_OK || g->GadgetID == P_INPUT)
                reply(TRUE);
            else if (g->GadgetID == P_CANCEL)
                reply(FALSE);
        } else if (cls == IDCMP_VANILLAKEY && code == 27) {
            reply(FALSE);
        }
        if (!open_flag)
            break;
    }
}
