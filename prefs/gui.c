/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

/* Main window of the preferences: status, device list, actions. */

#include <exec/types.h>
#include <exec/memory.h>
#include <intuition/intuition.h>
#include <intuition/gadgetclass.h>
#include <libraries/gadtools.h>
#include <proto/exec.h>
#include <proto/intuition.h>
#include <proto/gadtools.h>
#include <proto/graphics.h>

#include "prefs.h"
#include "libc_min.h"

struct Window *gui_window;      /* also used by the dialogs to centre and block */

enum {
    G_STATUS = 1, G_POWER, G_VISIBLE, G_LIST,
    G_SEARCH, G_PAIR, G_CONNECT, G_DISCONNECT, G_FORGET, G_DEVICE,
    G_MESSAGE, G_PADPATCH, G_FILEEX, G_SETTINGS, G_SAVE, G_USE, G_CANCEL,
    G_COUNT
};

enum { M_QUIT = 1, M_DEFAULTS, M_SAVED, M_RESTORE };

static struct Gadget *glist;
static struct Gadget *gad[G_COUNT];
static struct Menu   *menu;
static char statusbuf[128];
static char msgbuf[128];
/* The selection and the first click are kept by device address, not by list
   index: the list is re-sorted whenever a device changes. */
static UBYTE sel_addr[6];
static BOOL  sel_valid;
static ULONG click_s, click_m;
static UBYTE click_addr[6];
static BOOL  click_valid;
static UBYTE long_addr[6];              /* target of the running long operation */
static BOOL  long_valid;
static BOOL  list_detached;
static UWORD blocked;
static struct Requester block_req;
static BOOL block_active;

static struct NewMenu newmenu[] = {
    { NM_TITLE, (STRPTR)"Project",           NULL, 0, 0, NULL },
    { NM_ITEM,  (STRPTR)"Quit",              (STRPTR)"Q", 0, 0, (APTR)M_QUIT },
    { NM_TITLE, (STRPTR)"Edit",              NULL, 0, 0, NULL },
    { NM_ITEM,  (STRPTR)"Reset to Defaults", (STRPTR)"D", 0, 0, (APTR)M_DEFAULTS },
    { NM_ITEM,  (STRPTR)"Last Saved",        (STRPTR)"L", 0, 0, (APTR)M_SAVED },
    { NM_ITEM,  (STRPTR)"Restore",           (STRPTR)"R", 0, 0, (APTR)M_RESTORE },
    { NM_END,   NULL,                        NULL, 0, 0, NULL }
};

/* ---- helpers ------------------------------------------------------------- */

static void set_text(UWORD id, const char *text)
{
    if (gad[id] && gui_window)
        GT_SetGadgetAttrs(gad[id], gui_window, NULL, GTTX_Text, (ULONG)text, TAG_DONE);
}

static void set_disabled(UWORD id, BOOL off)
{
    if (gad[id] && gui_window)
        GT_SetGadgetAttrs(gad[id], gui_window, NULL, GA_Disabled, off, TAG_DONE);
}

static void set_checked(UWORD id, BOOL on)
{
    if (gad[id] && gui_window)
        GT_SetGadgetAttrs(gad[id], gui_window, NULL, GTCB_Checked, on, TAG_DONE);
}

void gui_message(const char *text)
{
    strncpy(msgbuf, (const char *)text, sizeof(msgbuf) - 1);
    msgbuf[sizeof(msgbuf) - 1] = 0;
    set_text(G_MESSAGE, msgbuf);
}

static void message_err(const char *what, BYTE err)
{
    snprintf(msgbuf, sizeof(msgbuf), "%s: %s", (const char *)what, (const char *)btc_errtext(err));
    set_text(G_MESSAGE, msgbuf);
}

static struct DLEntry *selected(void)
{
    return sel_valid ? dl_get(dl_find(sel_addr)) : NULL;
}

/* Starts a long operation on a device and remembers which one. */
static BOOL start_long(UWORD cmd, const UBYTE addr[6], UBYTE type)
{
    if (!bio_long(cmd, addr, type, 0))
        return FALSE;
    memcpy(long_addr, addr, 6);
    long_valid = TRUE;
    return TRUE;
}

static void update_buttons(void)
{
    struct DLEntry *e = selected();
    BOOL busy = bio_long_busy() || blocked;
    BOOL paired = e && (e->de_Flags & (BTDF_PAIRED | BTDF_BONDED));
    BOOL conn = e && (e->de_Flags & BTDF_CONNECTED);

    set_disabled(G_SEARCH, blocked != 0);
    set_disabled(G_PAIR, busy || !e || paired);
    set_disabled(G_CONNECT, busy || !paired || conn);
    set_disabled(G_DISCONNECT, busy || !conn);
    set_disabled(G_FORGET, busy || !paired);
    set_disabled(G_DEVICE, blocked || !paired);
    set_disabled(G_FILEEX, blocked != 0);
}

/* Called by the list model before it adds, removes, reorders or rewrites a
   node: the listview reads the nodes from Intuition's context. Does nothing
   when already detached. gui_refresh_list() attaches the list again. */
void gui_list_detach(void)
{
    if (!gui_window || list_detached)
        return;
    GT_SetGadgetAttrs(gad[G_LIST], gui_window, NULL, GTLV_Labels, (ULONG)~0, TAG_DONE);
    list_detached = TRUE;
}

void gui_refresh_list(void)
{
    LONG idx;

    if (!gui_window)
        return;
    gui_list_detach();
    idx = sel_valid ? dl_find(sel_addr) : -1;
    if (idx < 0)
        sel_valid = FALSE;
    GT_SetGadgetAttrs(gad[G_LIST], gui_window, NULL,
                      GTLV_Labels, (ULONG)dl_exec_list(),
                      GTLV_Selected, (ULONG)(idx >= 0 ? idx : ~0),
                      TAG_DONE);
    list_detached = FALSE;
    update_buttons();
}

void gui_refresh_status(void)
{
    struct BTInfo *bi = &prefs.ps_Info;
    char addr[BTC_ADDRSTR_LEN];

    if (!gui_window)
        return;
    if (bio_getinfo(bi) != 0)
        return;
    if (bi->bi_RunState == BTRUN_FAILED) {
        snprintf(statusbuf, sizeof(statusbuf),
                 "Bluetooth could not start: %s. See BoingTooth LOG.",
                 (const char *)btc_errtext(bi->bi_LastError >= -23 && bi->bi_LastError < 0
                                           ? (BYTE)-bi->bi_LastError : (BYTE)-BTIOERR_INTERNAL));
    } else {
        btc_addrstr(bi->bi_Addr, addr);
        snprintf(statusbuf, sizeof(statusbuf), "Bluetooth: %s   %s   %s",
                 (const char *)btc_ctrlstate(bi->bi_CtrlState), bi->bi_Name, addr);
    }
    set_text(G_STATUS, statusbuf);
    set_checked(G_POWER, bi->bi_CtrlState == BTCTRL_WORKING ||
                         bi->bi_CtrlState == BTCTRL_INITIALIZING);
    set_checked(G_VISIBLE, bi->bi_ScanMode == BTSCAN_VISIBLE);
    set_checked(G_PADPATCH, prefs.ps_Cfg.bc_PadPatch != 0);
}

void gui_block(BOOL on)
{
    if (on) {
        if (blocked++ == 0 && gui_window) {
            InitRequester(&block_req);
            block_active = Request(&block_req, gui_window);
            SetWindowPointer(gui_window, WA_BusyPointer, TRUE, TAG_DONE);
        }
    } else if (blocked > 0 && --blocked == 0 && gui_window) {
        if (block_active)
            EndRequest(&block_req, gui_window);
        block_active = FALSE;
        SetWindowPointer(gui_window, WA_BusyPointer, FALSE, TAG_DONE);
        update_buttons();
    }
}

/* ---- opening -------------------------------------------------------------- */

static struct Gadget *mk(UWORD kind, struct Gadget *prev, UWORD x, UWORD y, UWORD w, UWORD h,
                         const char *label, UWORD id, ULONG flags, struct TextAttr *ta,
                         struct TagItem *tags)
{
    struct NewGadget ng;

    memset(&ng, 0, sizeof(ng));
    ng.ng_LeftEdge = x;
    ng.ng_TopEdge = y;
    ng.ng_Width = w;
    ng.ng_Height = h;
    ng.ng_GadgetText = (UBYTE *)label;
    ng.ng_TextAttr = ta ? ta : prefs.ps_ScrAttr;
    ng.ng_GadgetID = id;
    ng.ng_Flags = flags;
    ng.ng_VisualInfo = prefs.ps_VisualInfo;
    prev = CreateGadgetA(kind, prev, &ng, tags);
    gad[id] = prev;
    return prev;
}

BOOL gui_open(void)
{
    static const char *const bl[6] = { "Search", "Pair", "Connect", "Disconnect", "Forget", "Device..." };
    struct Gadget *g;
    UWORD gx = lay.lay_GapX, gy = lay.lay_GapY, bh = lay.lay_ButtonH;
    UWORD x0 = lay.lay_BorderL + gx, y = lay.lay_BarH + gy;
    UWORD bw = 0, lw, w, i, h, row;
    UWORD fh = lay.lay_FontH;
    UWORD tw, fw2, setw, need;

    for (i = 0; i < 6; i++)
        if (lay_button_w(bl[i]) > bw)
            bw = lay_button_w(bl[i]);
    lw = (UWORD)(lay_fx(60) + 24);
    fw2 = lay_button_w("File exchange...");
    setw = lay_button_w("Settings...");
    need = (UWORD)(26 + lay_text_w("Gamepads as CD32 pads (lowlevel.library)") + 2 * gx + fw2 + setw + 2 * gx);
    if (lw < need)
        lw = need;
    if (lw < 6 * bw + 5 * gx)
        lw = (UWORD)(6 * bw + 5 * gx);
    bw = (UWORD)((lw - 5 * gx) / 6);
    w = (UWORD)(lw + 2 * gx);

    g = CreateContext(&glist);
    if (!g)
        return FALSE;

    row = (UWORD)(fh + 6);
    g = mk(TEXT_KIND, g, x0, y, lw, row, NULL, G_STATUS, 0, NULL,
           (struct TagItem[]){ { GTTX_Text, (ULONG)"" }, { GTTX_Border, TRUE }, { TAG_DONE, 0 } });
    y += row + gy;
    g = mk(CHECKBOX_KIND, g, x0, y, 26, (UWORD)(fh + 2), "Bluetooth on", G_POWER, PLACETEXT_RIGHT, NULL,
           (struct TagItem[]){ { GTCB_Checked, FALSE }, { TAG_DONE, 0 } });
    g = mk(CHECKBOX_KIND, g, (UWORD)(x0 + lw / 2), y, 26, (UWORD)(fh + 2), "Visible to other devices",
           G_VISIBLE, PLACETEXT_RIGHT, NULL,
           (struct TagItem[]){ { GTCB_Checked, FALSE }, { TAG_DONE, 0 } });
    y += fh + 2 + gy;
    y += fh + 2;                                    /* label of the list above it */
    h = (UWORD)(lay_fy(10) + 4);
    g = mk(LISTVIEW_KIND, g, x0, y, lw, h, "Devices", G_LIST, PLACETEXT_ABOVE, &prefs.ps_FixedAttr,
           (struct TagItem[]){ { GTLV_Labels, (ULONG)dl_exec_list() }, { GTLV_ShowSelected, 0 },
                               { TAG_DONE, 0 } });
    y += h + gy;
    for (i = 0; i < 6; i++)
        g = mk(BUTTON_KIND, g, (UWORD)(x0 + i * (bw + gx)), y, bw, bh, bl[i], (UWORD)(G_SEARCH + i),
               PLACETEXT_IN, NULL, (struct TagItem[]){ { GA_Disabled, i != 0 }, { TAG_DONE, 0 } });
    y += bh + gy;
    g = mk(TEXT_KIND, g, x0, y, lw, row, NULL, G_MESSAGE, 0, NULL,
           (struct TagItem[]){ { GTTX_Text, (ULONG)"" }, { GTTX_Border, TRUE }, { TAG_DONE, 0 } });
    y += row + gy;
    tw = setw;
    g = mk(CHECKBOX_KIND, g, x0, y, 26, (UWORD)(fh + 2), "Gamepads as CD32 pads (lowlevel.library)",
           G_PADPATCH, PLACETEXT_RIGHT, NULL,
           (struct TagItem[]){ { GTCB_Checked, prefs.ps_Cfg.bc_PadPatch != 0 }, { TAG_DONE, 0 } });
    g = mk(BUTTON_KIND, g, (UWORD)(x0 + lw - tw - gx - fw2), y, fw2, bh, "File exchange...", G_FILEEX,
           PLACETEXT_IN, NULL, (struct TagItem[]){ { TAG_DONE, 0 } });
    g = mk(BUTTON_KIND, g, (UWORD)(x0 + lw - tw), y, tw, bh, "Settings...", G_SETTINGS, PLACETEXT_IN,
           NULL, (struct TagItem[]){ { TAG_DONE, 0 } });
    y += bh + gy;
    tw = lay_button_w("Cancel");
    if (lay_button_w("Save") > tw) tw = lay_button_w("Save");
    g = mk(BUTTON_KIND, g, x0, y, tw, bh, "Save", G_SAVE, PLACETEXT_IN, NULL,
           (struct TagItem[]){ { TAG_DONE, 0 } });
    g = mk(BUTTON_KIND, g, (UWORD)(x0 + (lw - tw) / 2), y, tw, bh, "Use", G_USE, PLACETEXT_IN, NULL,
           (struct TagItem[]){ { TAG_DONE, 0 } });
    g = mk(BUTTON_KIND, g, (UWORD)(x0 + lw - tw), y, tw, bh, "Cancel", G_CANCEL, PLACETEXT_IN, NULL,
           (struct TagItem[]){ { TAG_DONE, 0 } });
    y += bh + gy;
    if (!g) {
        FreeGadgets(glist);
        glist = NULL;
        return FALSE;
    }

    gui_window = OpenWindowTags(NULL,
        WA_Left, (ULONG)((prefs.ps_Screen->Width - (w + lay.lay_BorderL + lay.lay_BorderR)) / 2),
        WA_Top, (ULONG)((prefs.ps_Screen->Height - y) / 2),
        WA_InnerWidth, w,
        WA_InnerHeight, (ULONG)(y - lay.lay_BarH),
        WA_Title, (ULONG)"BoingTooth Preferences",
        WA_PubScreen, (ULONG)prefs.ps_Screen,
        WA_Flags, WFLG_DRAGBAR | WFLG_DEPTHGADGET | WFLG_CLOSEGADGET | WFLG_ACTIVATE | WFLG_SMART_REFRESH,
        WA_IDCMP, IDCMP_CLOSEWINDOW | IDCMP_REFRESHWINDOW | IDCMP_MENUPICK | IDCMP_GADGETUP |
                  BUTTONIDCMP | CHECKBOXIDCMP | LISTVIEWIDCMP,
        WA_Gadgets, (ULONG)glist,
        WA_NewLookMenus, TRUE,
        TAG_DONE);
    if (!gui_window) {
        FreeGadgets(glist);
        glist = NULL;
        return FALSE;
    }
    list_detached = FALSE;
    GT_RefreshWindow(gui_window, NULL);
    menu = CreateMenusA(newmenu, NULL);
    if (menu && LayoutMenus(menu, prefs.ps_VisualInfo, GTMN_NewLookMenus, TRUE, TAG_DONE))
        SetMenuStrip(gui_window, menu);
    return TRUE;
}

void gui_close(void)
{
    if (gui_window) {
        if (block_active) {
            EndRequest(&block_req, gui_window);
            block_active = FALSE;
        }
        if (menu)
            ClearMenuStrip(gui_window);
        CloseWindow(gui_window);
        gui_window = NULL;
    }
    if (menu) {
        FreeMenus(menu);
        menu = NULL;
    }
    if (glist) {
        FreeGadgets(glist);
        glist = NULL;
    }
    blocked = 0;
}

ULONG gui_sigmask(void)
{
    return gui_window ? 1UL << gui_window->UserPort->mp_SigBit : 0;
}

/* ---- results from the device ------------------------------------------------ */

void gui_on_search_done(LONG found, BYTE err)
{
    if (err && err != IOERR_ABORTED)
        message_err("Search failed", err);
    else
        snprintf(msgbuf, sizeof(msgbuf), "Search finished: %ld device%s found", (long)found,
                 found == 1 ? "" : "s");
    set_text(G_MESSAGE, msgbuf);
}

void gui_on_long_done(UWORD cmd, BYTE err)
{
    struct DLEntry *e = long_valid ? dl_get(dl_find(long_addr)) : NULL;
    const char *name = e ? e->de_Name : "device";
    const char *what = "Operation";

    switch (cmd) {
    case BTCMD_PAIR:       what = "Pairing"; break;
    case BTCMD_CONNECT:    what = "Connecting"; break;
    case BTCMD_DISCONNECT: what = "Disconnecting"; break;
    case BTCMD_UNPAIR:     what = "Forgetting"; break;
    case BTCMD_POWER:      what = "Power"; break;
    }
    if (err) {
        if (err == IOERR_ABORTED)
            snprintf(msgbuf, sizeof(msgbuf), "%s cancelled", what);
        else
            snprintf(msgbuf, sizeof(msgbuf), "%s failed: %s", what, (const char *)btc_errtext(err));
        set_text(G_MESSAGE, msgbuf);
    } else if (cmd == BTCMD_PAIR) {
        snprintf(msgbuf, sizeof(msgbuf), "Paired with %s", name);
        set_text(G_MESSAGE, msgbuf);
    } else if (cmd == BTCMD_CONNECT) {
        snprintf(msgbuf, sizeof(msgbuf), "Connected to %s", name);
        set_text(G_MESSAGE, msgbuf);
    } else if (cmd == BTCMD_DISCONNECT) {
        snprintf(msgbuf, sizeof(msgbuf), "Disconnected from %s", name);
        set_text(G_MESSAGE, msgbuf);
    } else if (cmd == BTCMD_UNPAIR) {
        gui_message("Device forgotten");
    }
    if (cmd != BTCMD_POWER) {
        bio_list();
        gui_refresh_list();
    }
    gui_refresh_status();
    update_buttons();
}

void gui_on_event(const struct BTEvent *ev)
{
    if (ev->be_Flags & BTEVF_LOST) {
        bio_list();
        gui_refresh_list();
    }
    dw_on_event(ev);
    switch (ev->be_Type) {
    case BTEV_STATE:
        gui_refresh_status();
        break;
    case BTEV_DEVICE_FOUND:
    case BTEV_NAME:
    case BTEV_CONNECTED:
    case BTEV_DISCONNECTED:
    case BTEV_PROFILE_UP:
    case BTEV_PROFILE_DOWN:
    case BTEV_BATTERY:
    case BTEV_SIGNAL:
        dl_on_event(ev);
        if (dl_changed())
            gui_refresh_list();
        if (ev->be_Type == BTEV_DEVICE_FOUND && bio_searching()) {
            snprintf(msgbuf, sizeof(msgbuf), "Searching... %ld devices", (long)dl_count());
            set_text(G_MESSAGE, msgbuf);
        }
        break;
    case BTEV_DEVICE_CHANGED:
        bio_list();
        gui_refresh_list();
        break;
    case BTEV_PAIR_REQUEST:
        if (!pd_open(ev))
            bio_pairreply(ev->be_Addr, BTPR_REJECT, 0, NULL, (ULONG)ev->be_Detail);
        break;
    case BTEV_PAIR_KEYPRESS:
    case BTEV_PAIR_CANCEL:
        pd_on_event(ev);
        break;
    case BTEV_PAIR_DONE:
        pd_on_event(ev);
        if (ev->be_Status > 0 && ev->be_Status <= BTIOERR_FILE)
            message_err("Pairing failed", (BYTE)ev->be_Status);
        else if (ev->be_Status)
            gui_message("Pairing failed");
        bio_list();
        gui_refresh_list();
        break;
    case BTEV_ERROR:
        gui_message(ev->be_U.Error.Text);
        break;
    default:
        break;
    }
}

/* ---- actions ------------------------------------------------------------------ */

static void do_save(BOOL save)
{
    BYTE err = bio_setconfig(&prefs.ps_Cfg, save ? BTCFGF_SAVE : BTCFGF_USE);

    if (err) {
        message_err(save ? "Cannot save" : "Cannot apply", err);
        return;
    }
    if (!obp_equal(&prefs.ps_Obx, &prefs.ps_ObxStart)) {
        if (!obp_save(&prefs.ps_Obx, save)) {
            gui_message("Cannot write the file exchange settings");
            return;
        }
        if (obp_server_running()) {
            struct ObxMsg m;

            memset(&m, 0, sizeof(m));
            m.msg.mn_Node.ln_Type = NT_MESSAGE;
            m.msg.mn_Length = sizeof(m);
            m.cmd = OBX_MSG_RELOAD;
            obp_server_cmd(&m);
        }
    }
    prefs.ps_Save = TRUE;
    prefs.ps_Running = FALSE;
}

static void reload_config(ULONG which)
{
    BYTE err = bio_getconfig(&prefs.ps_Cfg, which);

    if (err)
        message_err("Cannot read the settings", err);
    else
        prefs.ps_Dirty = TRUE;
    set_checked(G_PADPATCH, prefs.ps_Cfg.bc_PadPatch != 0);
}

static void do_menu(UWORD code)
{
    while (code != MENUNULL) {
        struct MenuItem *item = ItemAddress(menu, code);

        if (!item)
            break;
        switch ((ULONG)GTMENUITEM_USERDATA(item)) {
        case M_QUIT:     prefs.ps_Running = FALSE; break;
        case M_DEFAULTS:
            reload_config(BTCFGF_DEFAULTS);
            obp_defaults(&prefs.ps_Obx);
            ow_refresh();
            break;
        case M_SAVED:
            reload_config(BTCFGF_SAVED);
            obp_load(&prefs.ps_Obx, TRUE, NULL);
            ow_refresh();
            break;
        case M_RESTORE:
            prefs.ps_Cfg = prefs.ps_Start;
            prefs.ps_Obx = prefs.ps_ObxStart;
            set_checked(G_PADPATCH, prefs.ps_Cfg.bc_PadPatch != 0);
            ow_refresh();
            break;
        }
        code = item->NextSelect;
    }
}

static void do_pair(struct DLEntry *e)
{
    if (!start_long(BTCMD_PAIR, e->de_Addr, e->de_AddrType))
        return;
    snprintf(msgbuf, sizeof(msgbuf), "Pairing with %s...", e->de_Name);
    set_text(G_MESSAGE, msgbuf);
    update_buttons();
}

static void do_forget(struct DLEntry *e)
{
    struct EasyStruct es;
    UBYTE addr[6], type = e->de_AddrType;
    char name[BT_NAME_LEN];

    memcpy(addr, e->de_Addr, 6);
    strncpy(name, e->de_Name, sizeof(name) - 1);
    name[sizeof(name) - 1] = 0;
    es.es_StructSize = sizeof(es);
    es.es_Flags = 0;
    es.es_Title = (UBYTE *)"BoingTooth";
    es.es_TextFormat = (UBYTE *)"Forget %s?\nIts pairing is removed.";
    es.es_GadgetFormat = (UBYTE *)"Forget|Cancel";
    if (EasyRequest(gui_window, &es, NULL, (ULONG)name) == 1)
        if (start_long(BTCMD_UNPAIR, addr, type))
            update_buttons();
}

static void do_button(UWORD id)
{
    struct DLEntry *e = selected();

    switch (id) {
    case G_SEARCH:
        if (bio_searching()) {
            bio_search(FALSE);
        } else {
            dl_clear_found();
            gui_refresh_list();
            if (bio_search(TRUE))
                gui_message("Searching... (press Search again to stop)");
        }
        break;
    case G_PAIR:
        if (e) do_pair(e);
        break;
    case G_CONNECT:
        if (e && start_long(BTCMD_CONNECT, e->de_Addr, e->de_AddrType))
            update_buttons();
        break;
    case G_DISCONNECT:
        if (e && start_long(BTCMD_DISCONNECT, e->de_Addr, e->de_AddrType))
            update_buttons();
        break;
    case G_FORGET:
        if (e) do_forget(e);
        break;
    case G_DEVICE:
        if (e) dw_open(e);
        break;
    case G_FILEEX:
        ow_open();
        break;
    case G_SETTINGS:
        sw_open();
        break;
    case G_SAVE:
        do_save(TRUE);
        break;
    case G_USE:
        do_save(FALSE);
        break;
    case G_CANCEL:
        prefs.ps_Running = FALSE;
        break;
    }
}

static void do_gadget(struct Gadget *g, UWORD code)
{
    BYTE err;

    switch (g->GadgetID) {
    case G_LIST: {
        ULONG s, m;
        struct DLEntry *e;

        e = dl_get(code);
        sel_valid = e != NULL;
        if (e)
            memcpy(sel_addr, e->de_Addr, 6);
        CurrentTime(&s, &m);
        update_buttons();
        if (e && click_valid && memcmp(click_addr, e->de_Addr, 6) == 0 &&
            DoubleClick(click_s, click_m, s, m)) {
            if (e->de_Flags & (BTDF_PAIRED | BTDF_BONDED))
                dw_open(e);
            else
                do_pair(e);
            click_valid = FALSE;
        } else if (e) {
            memcpy(click_addr, e->de_Addr, 6);
            click_valid = TRUE;
            click_s = s;
            click_m = m;
        } else {
            click_valid = FALSE;
        }
        break;
    }
    case G_POWER:
        long_valid = FALSE;
        if (!bio_long(BTCMD_POWER, NULL, 0, (g->Flags & GFLG_SELECTED) ? 1 : 0))
            gui_refresh_status();
        update_buttons();
        break;
    case G_VISIBLE:
        err = bio_setscan((g->Flags & GFLG_SELECTED) ? BTSCAN_VISIBLE : BTSCAN_CONNECTABLE,
                          prefs.ps_Cfg.bc_VisibleTimeout);
        if (err)
            message_err("Cannot change visibility", err);
        gui_refresh_status();
        break;
    case G_PADPATCH:
        prefs.ps_Cfg.bc_PadPatch = (g->Flags & GFLG_SELECTED) ? 1 : 0;
        prefs.ps_Dirty = TRUE;
        break;
    default:
        do_button(g->GadgetID);
        break;
    }
}

void gui_handle_idcmp(void)
{
    struct IntuiMessage *im;

    while (gui_window && (im = GT_GetIMsg(gui_window->UserPort)) != NULL) {
        ULONG cls = im->Class;
        UWORD code = im->Code;
        struct Gadget *g = (struct Gadget *)im->IAddress;

        GT_ReplyIMsg(im);
        switch (cls) {
        case IDCMP_CLOSEWINDOW:
            prefs.ps_Running = FALSE;
            break;
        case IDCMP_REFRESHWINDOW:
            GT_BeginRefresh(gui_window);
            GT_EndRefresh(gui_window, TRUE);
            break;
        case IDCMP_MENUPICK:
            if (!blocked)
                do_menu(code);
            break;
        case IDCMP_GADGETUP:
            if (!blocked)
                do_gadget(g, code);
            break;
        default:
            break;
        }
    }
}
