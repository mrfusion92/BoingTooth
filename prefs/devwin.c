/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

/* Per-device settings window. */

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
    D_ADDR = 1, D_NAME, D_ALIAS, D_AUTO, D_TRUSTED, D_INPUT, D_SLOT, D_LAYOUT,
    D_SWAP, D_WHEEL, D_SPEED, D_VOLUME, D_REBOOT, D_AUDIO, D_OK, D_CANCEL, D_COUNT
};

static struct Window *win;
static struct Gadget *glist;
static struct Gadget *gad[D_COUNT];
static struct BTDeviceConfig dc;
static UBYTE  addr[6];
static UBYTE  atype;
static char   addrline[96];
static char   nameline[BT_NAME_LEN];
static LONG   slot_idx, layout_idx;
static LONG   speed_level;
static UBYTE  volume;                   /* 0..BTVOL_MAX, the sink's */
static BOOL   volume_drag;              /* the knob is being moved */

static const char *const slot_labels[] = { "Automatic", "Slot 1", "Slot 2", "Slot 3", "Slot 4", "Never", NULL };
static const char *const layout_labels[] = { "Automatic", "Android", "Sequential", "DualShock", NULL };

static LONG speed_disp(REGARG(struct Gadget *g, "a0"), REGARG(WORD level, "d0"))
{
    UNUSED(g);
    return (LONG)level * 25;
}

static LONG volume_disp(REGARG(struct Gadget *g, "a0"), REGARG(WORD level, "d0"))
{
    UNUSED(g);
    return ((LONG)level * 100 + BTVOL_MAX / 2) / BTVOL_MAX;
}

static LONG slot_to_index(BYTE s)
{
    if (s < 0) return 5;
    if (s > 4) return 0;
    return s;
}

static BYTE index_to_slot(LONG i)
{
    return i >= 5 ? (BYTE)BTPADSLOT_NEVER : (BYTE)i;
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
    ng.ng_TextAttr = prefs.ps_ScrAttr;
    ng.ng_GadgetID = id;
    ng.ng_Flags = flags;
    ng.ng_VisualInfo = prefs.ps_VisualInfo;
    prev = CreateGadgetA(kind, prev, &ng, tags);
    gad[id] = prev;
    return prev;
}

BOOL dw_is_open(void)
{
    return win != NULL;
}

ULONG dw_sigmask(void)
{
    return win ? 1UL << win->UserPort->mp_SigBit : 0;
}

void dw_close(void)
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

static void profiles_text(UWORD p, char *out, ULONG size)
{
    static const char *const names[] = { "HID", "HOGP", "SPP", "A2DP", "AVRCP", "HFP", "BAS", "OPP" };
    ULONG n = 0;
    int i;

    out[0] = 0;
    for (i = 0; i < 8; i++) {
        if (p & (1U << i))
            n += (ULONG)snprintf(out + n, size - n, "%s%s", n ? " " : "", names[i]);
    }
    if (!n)
        snprintf(out, size, "none known");
}

BOOL dw_open(const struct DLEntry *e)
{
    UWORD gx = lay.lay_GapX, gy = lay.lay_GapY, bh = lay.lay_ButtonH;
    UWORD fh = lay.lay_FontH;
    UWORD x0 = lay.lay_BorderL + gx, y = lay.lay_BarH + gy;
    UWORD rowh = (UWORD)(fh + 6);
    UWORD lblw, lw, w, bw, ctlx, ctlw;
    BOOL kb, mouse, pad, audio, input, has_volume;
    struct Gadget *g;
    char addrbuf[BTC_ADDRSTR_LEN], prof[64];
    static const char *const lbl[] = { "Address", "Name", "Alias", "Gamepad port", "Gamepad layout",
                                       "Mouse speed (0 = global)" };
    int i;

    if (win || !e)
        return FALSE;
    memcpy(addr, e->de_Addr, 6);
    atype = e->de_AddrType;
    dc = e->de_Config;
    kb = e->de_Kind == BTKIND_KEYBOARD || e->de_Kind == BTKIND_COMBO;
    mouse = e->de_Kind == BTKIND_MOUSE || e->de_Kind == BTKIND_COMBO;
    pad = e->de_Kind == BTKIND_GAMEPAD;
    audio = e->de_Kind == BTKIND_HEADPHONES || e->de_Kind == BTKIND_HEADSET ||
            e->de_Kind == BTKIND_SPEAKER;
    input = kb || mouse || pad;
    audio = audio || (!input && (e->de_Profiles & BTPROF_A2DP));
    memset(gad, 0, sizeof(gad));
    volume = 0;
    volume_drag = FALSE;
    has_volume = audio && bio_volume(addr, BTVOL_GET, &volume) == 0;
    slot_idx = slot_to_index(dc.dc_PadSlot);
    layout_idx = dc.dc_PadLayout <= BTPADL_DS ? dc.dc_PadLayout : 0;
    speed_level = dc.dc_MouseSpeed / 25;
    if (speed_level > 16) speed_level = 16;

    btc_addrstr(e->de_Addr, addrbuf);
    profiles_text(e->de_Profiles, prof, sizeof(prof));
    snprintf(addrline, sizeof(addrline), "%s  %s%s  %s", addrbuf,
             (const char *)btc_kind(e->de_Kind),
             e->de_AddrType != BTADDR_CLASSIC ? " (LE)" : "", prof);
    strncpy(nameline, e->de_Name, sizeof(nameline) - 1);
    nameline[sizeof(nameline) - 1] = 0;

    lblw = 0;
    for (i = 0; i < 6; i++)
        if (lay_text_w(lbl[i]) > lblw)
            lblw = lay_text_w(lbl[i]);
    lblw = (UWORD)(lblw + gx);
    ctlx = (UWORD)(x0 + lblw);
    ctlw = lay_x(36);
    lw = (UWORD)(lblw + ctlw);
    w = (UWORD)(lw + 2 * gx);

    g = CreateContext(&glist);
    if (!g)
        return FALSE;
    g = mk(TEXT_KIND, g, ctlx, y, ctlw, rowh, "Address", D_ADDR, PLACETEXT_LEFT,
           (struct TagItem[]){ { GTTX_Text, (ULONG)addrline }, { GTTX_Border, TRUE }, { TAG_DONE, 0 } });
    y += rowh + gy;
    g = mk(TEXT_KIND, g, ctlx, y, ctlw, rowh, "Name", D_NAME, PLACETEXT_LEFT,
           (struct TagItem[]){ { GTTX_Text, (ULONG)nameline }, { GTTX_Border, TRUE }, { TAG_DONE, 0 } });
    y += rowh + gy;
    g = mk(STRING_KIND, g, ctlx, y, ctlw, bh, "Alias", D_ALIAS, PLACETEXT_LEFT,
           (struct TagItem[]){ { GTST_String, (ULONG)dc.dc_Alias }, { GTST_MaxChars, 23 },
                               { TAG_DONE, 0 } });
    y += bh + gy;
    g = mk(CHECKBOX_KIND, g, ctlx, y, 26, (UWORD)(fh + 2), "Connect automatically", D_AUTO,
           PLACETEXT_RIGHT,
           (struct TagItem[]){ { GTCB_Checked, (dc.dc_Flags & BTDCF_AUTOCONNECT) != 0 }, { TAG_DONE, 0 } });
    y += fh + 2 + gy;
    g = mk(CHECKBOX_KIND, g, ctlx, y, 26, (UWORD)(fh + 2), "Trusted", D_TRUSTED, PLACETEXT_RIGHT,
           (struct TagItem[]){ { GTCB_Checked, (dc.dc_Flags & BTDCF_TRUSTED) != 0 }, { TAG_DONE, 0 } });
    y += fh + 2 + gy;
    g = mk(CHECKBOX_KIND, g, ctlx, y, 26, (UWORD)(fh + 2), "Use as input device", D_INPUT,
           PLACETEXT_RIGHT,
           (struct TagItem[]){ { GTCB_Checked, (dc.dc_Flags & BTDCF_INPUT) != 0 },
                               { GA_Disabled, !input }, { TAG_DONE, 0 } });
    y += fh + 2 + gy;
    g = mk(CYCLE_KIND, g, ctlx, y, ctlw, bh, "Gamepad port", D_SLOT, PLACETEXT_LEFT,
           (struct TagItem[]){ { GTCY_Labels, (ULONG)slot_labels }, { GTCY_Active, (ULONG)slot_idx },
                               { GA_Disabled, !pad }, { TAG_DONE, 0 } });
    y += bh + gy;
    g = mk(CYCLE_KIND, g, ctlx, y, ctlw, bh, "Gamepad layout", D_LAYOUT, PLACETEXT_LEFT,
           (struct TagItem[]){ { GTCY_Labels, (ULONG)layout_labels }, { GTCY_Active, (ULONG)layout_idx },
                               { GA_Disabled, !pad }, { TAG_DONE, 0 } });
    y += bh + gy;
    g = mk(CHECKBOX_KIND, g, ctlx, y, 26, (UWORD)(fh + 2), "Swap mouse buttons", D_SWAP,
           PLACETEXT_RIGHT,
           (struct TagItem[]){ { GTCB_Checked, (dc.dc_Flags & BTDCF_SWAP_BUTTONS) != 0 },
                               { GA_Disabled, !mouse }, { TAG_DONE, 0 } });
    y += fh + 2 + gy;
    g = mk(CHECKBOX_KIND, g, ctlx, y, 26, (UWORD)(fh + 2), "Invert wheel", D_WHEEL, PLACETEXT_RIGHT,
           (struct TagItem[]){ { GTCB_Checked, (dc.dc_Flags & BTDCF_INVERT_WHEEL) != 0 },
                               { GA_Disabled, !mouse }, { TAG_DONE, 0 } });
    y += fh + 2 + gy;
    /* One slider row: no device is both a mouse and headphones. The volume is
       the sink's and acts at once, not with OK; it is ghosted while the device
       is not connected or has no absolute volume. */
    if (audio)
        g = mk(SLIDER_KIND, g, ctlx, y, ctlw, bh, "Volume", D_VOLUME, PLACETEXT_LEFT,
           (struct TagItem[]){ { GTSL_Min, 0 }, { GTSL_Max, BTVOL_MAX }, { GTSL_Level, (ULONG)volume },
                               { GTSL_LevelFormat, (ULONG)"%ld%%" }, { GTSL_MaxLevelLen, 4 },
                               { GTSL_DispFunc, (ULONG)volume_disp },
                               { GA_RelVerify, TRUE }, { GA_Disabled, !has_volume }, { TAG_DONE, 0 } });
    else
        g = mk(SLIDER_KIND, g, ctlx, y, ctlw, bh, "Mouse speed (0 = global)", D_SPEED, PLACETEXT_LEFT,
           (struct TagItem[]){ { GTSL_Min, 0 }, { GTSL_Max, 16 }, { GTSL_Level, (ULONG)speed_level },
                               { GTSL_LevelFormat, (ULONG)"%ld%%" }, { GTSL_MaxLevelLen, 4 },
                               { GTSL_DispFunc, (ULONG)speed_disp },
                               { GA_RelVerify, TRUE }, { GA_Disabled, !mouse }, { TAG_DONE, 0 } });
    y += bh + gy;
    g = mk(CHECKBOX_KIND, g, ctlx, y, 26, (UWORD)(fh + 2), "Ctrl+Alt+Del reboots", D_REBOOT,
           PLACETEXT_RIGHT,
           (struct TagItem[]){ { GTCB_Checked, (dc.dc_Flags & BTDCF_REBOOT_KEYS) != 0 },
                               { GA_Disabled, !kb }, { TAG_DONE, 0 } });
    y += fh + 2 + gy;
    g = mk(CHECKBOX_KIND, g, ctlx, y, 26, (UWORD)(fh + 2), "Default audio output", D_AUDIO,
           PLACETEXT_RIGHT,
           (struct TagItem[]){ { GTCB_Checked, (dc.dc_Flags & BTDCF_AUDIO_DEFAULT) != 0 },
                               { GA_Disabled, !audio }, { TAG_DONE, 0 } });
    y += fh + 2 + gy;
    bw = lay_button_w("Cancel");
    g = mk(BUTTON_KIND, g, x0, y, bw, bh, "OK", D_OK, PLACETEXT_IN,
           (struct TagItem[]){ { TAG_DONE, 0 } });
    g = mk(BUTTON_KIND, g, (UWORD)(x0 + lw - bw), y, bw, bh, "Cancel", D_CANCEL, PLACETEXT_IN,
           (struct TagItem[]){ { TAG_DONE, 0 } });
    y += bh + gy;
    if (!g) {
        FreeGadgets(glist);
        glist = NULL;
        return FALSE;
    }

    win = OpenWindowTags(NULL,
        WA_Left, (ULONG)(gui_window ? gui_window->LeftEdge + 24 : (prefs.ps_Screen->Width - w) / 2),
        WA_Top, (ULONG)(gui_window ? gui_window->TopEdge + 24 : 20),
        WA_InnerWidth, w,
        WA_InnerHeight, (ULONG)(y - lay.lay_BarH),
        WA_Title, (ULONG)"Device settings",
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

static void volume_show(BOOL usable)
{
    GT_SetGadgetAttrs(gad[D_VOLUME], win, NULL, GTSL_Level, (ULONG)volume,
                      GA_Disabled, (ULONG)!usable, TAG_DONE);
}

static void volume_set(UBYTE v)
{
    BYTE err;

    volume = v;
    err = bio_volume(addr, BTVOL_SET, &volume);
    if (err) {
        gui_message(btc_errtext(err));
        volume_show(FALSE);
    }
}

void dw_on_event(const struct BTEvent *ev)
{
    BOOL usable;

    if (!win || !gad[D_VOLUME] || volume_drag || memcmp(ev->be_Addr, addr, 6) != 0)
        return;
    switch (ev->be_Type) {
    case BTEV_STREAM_VOLUME:            /* the headphones' buttons, another program, or first report */
    case BTEV_PROFILE_DOWN:
    case BTEV_DISCONNECTED:
        usable = bio_volume(addr, BTVOL_GET, &volume) == 0;
        volume_show(usable);
        break;
    default:
        break;
    }
}

static void set_flag(UWORD f, BOOL on)
{
    if (on)
        dc.dc_Flags |= f;
    else
        dc.dc_Flags &= (UWORD)~f;
}

static void apply(void)
{
    struct StringInfo *si = (struct StringInfo *)gad[D_ALIAS]->SpecialInfo;
    BYTE err;

    strncpy(dc.dc_Alias, (const char *)si->Buffer, sizeof(dc.dc_Alias) - 1);
    dc.dc_Alias[sizeof(dc.dc_Alias) - 1] = 0;
    dc.dc_PadSlot = index_to_slot(slot_idx);
    dc.dc_PadLayout = (UBYTE)layout_idx;
    dc.dc_MouseSpeed = (UWORD)(speed_level * 25);
    err = bio_setdevconfig(addr, atype, &dc);
    if (err)
        gui_message(btc_errtext(err));
    else
        gui_message("Device settings saved");
    bio_list();
    gui_refresh_list();
}

void dw_handle_idcmp(void)
{
    struct IntuiMessage *im;

    while (win && (im = GT_GetIMsg(win->UserPort)) != NULL) {
        ULONG cls = im->Class;
        UWORD code = im->Code;
        struct Gadget *g = (struct Gadget *)im->IAddress;

        GT_ReplyIMsg(im);
        if (cls == IDCMP_CLOSEWINDOW) {
            dw_close();
        } else if (cls == IDCMP_REFRESHWINDOW) {
            GT_BeginRefresh(win);
            GT_EndRefresh(win, TRUE);
        } else if (cls == IDCMP_GADGETUP || cls == IDCMP_MOUSEMOVE) {
            BOOL on = g && (g->Flags & GFLG_SELECTED);

            if (cls == IDCMP_MOUSEMOVE || !g) {
                if (gad[D_VOLUME])      /* slider drag; the window has one slider */
                    volume_drag = TRUE;
                else
                    speed_level = code;
                continue;
            }
            switch (g->GadgetID) {
            case D_AUTO:    set_flag(BTDCF_AUTOCONNECT, on); break;
            case D_TRUSTED: set_flag(BTDCF_TRUSTED, on); break;
            case D_INPUT:   set_flag(BTDCF_INPUT, on); break;
            case D_SWAP:    set_flag(BTDCF_SWAP_BUTTONS, on); break;
            case D_WHEEL:   set_flag(BTDCF_INVERT_WHEEL, on); break;
            case D_REBOOT:  set_flag(BTDCF_REBOOT_KEYS, on); break;
            case D_AUDIO:   set_flag(BTDCF_AUDIO_DEFAULT, on); break;
            case D_SLOT:    slot_idx = code; break;
            case D_LAYOUT:  layout_idx = code; break;
            case D_SPEED:   speed_level = code; break;
            case D_VOLUME:
                volume_drag = FALSE;
                volume_set((UBYTE)code);
                break;
            case D_OK:
                apply();
                dw_close();
                break;
            case D_CANCEL:
                dw_close();
                break;
            default:
                break;
            }
        }
    }
}
