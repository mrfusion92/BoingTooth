/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef BT_PREFS_H
#define BT_PREFS_H

#include <exec/types.h>
#include <exec/lists.h>
#include <exec/nodes.h>
#include <graphics/text.h>
#include <intuition/intuition.h>
#include <libraries/gadtools.h>
#include <devices/boingtooth.h>

#include "btclient.h"
#include "obxprefs.h"

/*
 * Shared declarations of the preferences program SYS:Prefs/BoingTooth
 * (main.c, layout.c, gui.c, devlist.c, btio.c, pairdlg.c, devwin.c, setwin.c,
 * obxwin.c).
 * GadTools, font sensitive, AmigaOS 3.1 (V39 libraries).
 */

/* ---- state shared by all files (defined in main.c) ----------------------- */

struct PrefsState {
    struct Screen   *ps_Screen;         /* public screen the windows open on  */
    APTR             ps_VisualInfo;     /* GetVisualInfo(ps_Screen)           */
    struct TextAttr *ps_ScrAttr;        /* screen font, for labels            */
    struct TextAttr  ps_FixedAttr;      /* system fixed font, for the list    */
    struct BTConfig  ps_Cfg;            /* working settings, edited by setwin */
    struct BTConfig  ps_Start;          /* settings at program start (Restore) */
    struct BTInfo    ps_Info;           /* last GETINFO                       */
    struct ObxPrefs  ps_Obx;            /* file exchange settings, edited by obxwin (P7 16) */
    struct ObxPrefs  ps_ObxStart;       /* the same at program start (Restore) */
    BOOL             ps_Running;        /* FALSE: leave the main loop         */
    BOOL             ps_Save;           /* Save/Use pressed, settings go out  */
    BOOL             ps_Dirty;          /* ps_Cfg differs from ps_Start       */
    UBYTE            ps_Pad[1];
};

extern struct PrefsState prefs;

/* ---- layout.c: font-sensitive sizes -------------------------------------- */

struct Layout {
    UWORD  lay_FontW;           /* width of one character of the screen font  */
    UWORD  lay_FontH;           /* height of the screen font                  */
    UWORD  lay_FixedW;          /* same for the fixed font                    */
    UWORD  lay_FixedH;
    UWORD  lay_BarH;            /* window title bar height                    */
    UWORD  lay_BorderL;         /* window border widths                       */
    UWORD  lay_BorderR;
    UWORD  lay_BorderB;
    UWORD  lay_GapX;            /* space between gadgets                      */
    UWORD  lay_GapY;
    UWORD  lay_ButtonH;         /* button height                              */
};

extern struct Layout lay;

/* Reads the sizes from the screen and its fonts. */
void   lay_init(struct Screen *screen);
UWORD  lay_x(UWORD cols);               /* cols characters of the screen font */
UWORD  lay_y(UWORD rows);               /* rows text lines of the screen font */
UWORD  lay_fx(UWORD cols);              /* the same for the fixed font        */
UWORD  lay_fy(UWORD rows);
UWORD  lay_button_w(const char *label);    /* label width + padding          */
UWORD  lay_text_w(const char *label);      /* label width, no padding        */

/* ---- devlist.c: device list model ---------------------------------------- */

#define DLE_LINE_LEN   72

/* One list line: paired or connected record, or device found by a search. */
struct DLEntry {
    struct Node  de_Node;               /* ln_Name = de_Line (GTLV label)     */
    UBYTE        de_Addr[6];
    UBYTE        de_AddrType;           /* BTADDR_*                           */
    UBYTE        de_Kind;               /* BTKIND_*                           */
    ULONG        de_Class;              /* class of device, 0 for LE          */
    UWORD        de_Flags;              /* BTDF_*                             */
    UWORD        de_Profiles;           /* BTPROF_* supported                 */
    UWORD        de_Active;             /* BTPROF_* connected                 */
    UWORD        de_Handle;             /* link handle or BT_NO_HANDLE        */
    BYTE         de_Rssi;               /* dBm, 127 unknown                   */
    UBYTE        de_Battery;            /* percent, 0xFF unknown              */
    UBYTE        de_Signal;             /* BTSIGNAL_*                         */
    UBYTE        de_Pad;
    struct BTDeviceConfig de_Config;
    char         de_Name[BT_NAME_LEN];  /* device name                        */
    char         de_Line[DLE_LINE_LEN]; /* formatted list line                */
};

void            dl_init(void);
void            dl_free(void);
void            dl_clear_found(void);
void            dl_update_from_list(const struct BTDeviceInfo *info, ULONG n);
void            dl_on_event(const struct BTEvent *ev);
struct DLEntry *dl_get(LONG index);             /* NULL if out of range       */
LONG            dl_count(void);
LONG            dl_find(const UBYTE addr[6]);   /* index or -1                */
struct List    *dl_exec_list(void);             /* nodes for GTLV_Labels      */
void            dl_format(struct DLEntry *e);   /* rebuilds de_Line           */
BOOL            dl_changed(void);               /* list changed since last call */

/* ---- btio.c: device communication ---------------------------------------- */

/* Opens the device (starting the stack if needed) and sends the always-pending
   WAITEVENT; closing aborts and waits for what is pending. */
BOOL   bio_open(void);
void   bio_close(void);
ULONG  bio_sigmask(void);               /* signals of the device reply port   */

/* Drains the reply port: events go to gui_on_event(), a finished search to
   gui_on_search_done(), a finished long operation to gui_on_long_done(). */
void   bio_handle(void);

BOOL   bio_search(BOOL on);             /* INQUIRY / CANCELINQUIRY            */
BOOL   bio_searching(void);

/* Starts one long operation (PAIR, CONNECT, DISCONNECT, UNPAIR, POWER) when
   none is running; arg is iobt_Arg1. FALSE if one is already running. */
BOOL   bio_long(UWORD cmd, const UBYTE addr[6], UBYTE type, ULONG arg);
BOOL   bio_long_busy(void);
void   bio_long_abort(void);

/* Short synchronous commands (DoIO); each returns io_Error. */
BYTE   bio_pairreply(const UBYTE addr[6], ULONG accept, ULONG passkey,
                     const char *pin, ULONG request_id);
BYTE   bio_list(void);                  /* LISTPAIRED(PAIRED|CONNECTED), grows the buffer */
BYTE   bio_getinfo(struct BTInfo *info);
BYTE   bio_getconfig(struct BTConfig *cfg, ULONG which);
BYTE   bio_setconfig(const struct BTConfig *cfg, ULONG flags);
BYTE   bio_setscan(UBYTE mode, ULONG timeout_s);
BYTE   bio_setdevconfig(const UBYTE addr[6], UBYTE type,
                        const struct BTDeviceConfig *dc);
BYTE   bio_volume(const UBYTE addr[6], ULONG op, UBYTE *vol);   /* BTVOL_GET / BTVOL_SET */

/* ---- gui.c: main window --------------------------------------------------- */

BOOL   gui_open(void);
void   gui_close(void);
ULONG  gui_sigmask(void);
void   gui_handle_idcmp(void);

void   gui_on_event(const struct BTEvent *ev);
void   gui_on_search_done(LONG found, BYTE err);
void   gui_on_long_done(UWORD cmd, BYTE err);
void   gui_message(const char *text);          /* the message line           */
void   gui_refresh_status(void);                /* status line and checkboxes */
void   gui_refresh_list(void);                  /* attach the labels, reselect */
void   gui_list_detach(void);                   /* before the list is modified */
void   gui_block(BOOL on);                      /* modal state of a dialog    */

/* ---- pairdlg.c: pairing dialogs ------------------------------------------ */

/* One dialog at a time; a second BTEV_PAIR_REQUEST is rejected. */
BOOL   pd_open(const struct BTEvent *ev);       /* BTEV_PAIR_REQUEST          */
void   pd_on_event(const struct BTEvent *ev);   /* KEYPRESS, DONE, CANCEL     */
void   pd_handle_idcmp(void);
void   pd_close(void);
BOOL   pd_is_open(void);
ULONG  pd_sigmask(void);

/* ---- devwin.c: per-device settings --------------------------------------- */

BOOL   dw_open(const struct DLEntry *e);
void   dw_handle_idcmp(void);
void   dw_on_event(const struct BTEvent *ev);   /* volume slider follows the sink */
void   dw_close(void);
BOOL   dw_is_open(void);
ULONG  dw_sigmask(void);

/* ---- setwin.c: global settings ------------------------------------------- */

BOOL   sw_open(void);                   /* edits prefs.ps_Cfg                 */
void   sw_handle_idcmp(void);
void   sw_close(void);
BOOL   sw_is_open(void);
ULONG  sw_sigmask(void);

/* ---- obxwin.c: file exchange window, single instance (P7 16) ------------- */

BOOL   ow_open(void);                   /* edits a copy of prefs.ps_Obx       */
void   ow_handle_idcmp(void);
void   ow_close(void);
BOOL   ow_is_open(void);
ULONG  ow_sigmask(void);
void   ow_refresh(void);                /* show prefs.ps_Obx again (Edit menu) */
void   ow_tick(void);                   /* server status, from main.c's timer */

/* Public port OBP_PREFS_PORT_NAME. ow_port_init: FALSE when another copy
   runs; then it has been sent OBX_MSG_OPENFILES (files TRUE) or
   OBX_MSG_FRONT, and this copy exits. */
BOOL   ow_port_init(BOOL files);
void   ow_port_exit(void);              /* removes, drains and deletes it     */
ULONG  ow_port_sigmask(void);
void   ow_port_handle(void);            /* OPENFILES / FRONT                  */

#endif /* BT_PREFS_H */
