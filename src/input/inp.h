/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef BT_INP_H
#define BT_INP_H

#include <exec/types.h>

#include "common/errors.h"

/*
 * P4 - keyboard and mouse injection into input.device (IND_WRITEEVENT).
 *
 * Used by src/hid/ on the BT task only. Events are sent with SendIO() from a
 * pool of 32 requests; replies are collected through a run-loop signal
 * source. A key or button transition is never lost (when the pool is empty it
 * is sent with DoIO()); mouse movement is coalesced and repeats are dropped.
 *
 * Keyboard: HID usage (page 0x07) -> Amiga raw key through a fixed table.
 * Qualifiers are computed here and merged with PeekQualifier(). Caps Lock
 * behaves like the Amiga keyboard (down code when it locks, up code when it
 * unlocks) and drives the LED of every BT keyboard. Key repeat follows
 * ENV:Sys/input.prefs. Ctrl + Alt + Del (either Ctrl, either Alt, Delete)
 * calls hw_quiesce() and ColdReboot() when enabled.
 *
 * Mouse: IECLASS_RAWMOUSE with relative deltas and IECODE_LBUTTON/RBUTTON/
 * MBUTTON; wheel and the fourth button are NewMouse codes (0x7A-0x7E) sent as
 * IECLASS_NEWMOUSE followed by IECLASS_RAWKEY.
 */

#define INP_KBD_NONE     (-1)
#define INP_MOUSE_NONE   (-1)
#define INP_MAX_KBD      7
#define INP_MAX_MOUSE    7
#define INP_POOL         32              /* IOStdReq + InputEvent pairs      */

/* Mouse button bits of inp_mouse_report() */
#define INP_BTN_LEFT     0x01
#define INP_BTN_RIGHT    0x02
#define INP_BTN_MIDDLE   0x04
#define INP_BTN_FOURTH   0x08            /* NewMouse 0x7E; higher bits ignored */

/* Opens input.device and timer.device, reads ENV:Sys/input.prefs and hooks
   the reply port into the run loop (port_add_signal_source). Fails with
   BTERR_OPENFAIL. */
BTErr inp_init(void);

/* Releases every key and button, waits for the pool (2 s at most, then
   AbortIO/WaitIO), removes the signal source and closes the devices. */
void  inp_shutdown(void);

/* ---- keyboard ---------------------------------------------------------- */

/* swap_alt_gui: BTDCF_SWAP_ALTGUI of the device. Returns a slot or
   INP_KBD_NONE. On the first keyboard the Caps Lock state is synchronised
   with PeekQualifier() and input.prefs is read again. */
BYTE  inp_kbd_open(BOOL swap_alt_gui);
void  inp_kbd_set_swap(BYTE slot, BOOL swap_alt_gui);   /* config change     */
void  inp_kbd_set_reboot(BYTE slot, BOOL on);  /* BTDCF_REBOOT_KEYS: Ctrl+Alt+Del on it reboots */
void  inp_kbd_close(BYTE slot);          /* key-up for everything still down */

void  inp_kbd_begin(BYTE slot);          /* start of one report              */
void  inp_kbd_usage(BYTE slot, UWORD usage, BOOL down);   /* page 0x07 usage  */
void  inp_kbd_rollover(BYTE slot);       /* ErrorRollOver: keep the ordinary keys, take the modifiers */
void  inp_kbd_end(BYTE slot);            /* diff against previous, emit events */

void  inp_consumer(BYTE slot, UWORD usage, BOOL down);    /* page 0x0C        */

BOOL  inp_caps_state(void);
void  inp_set_caps_callback(void (*cb)(BOOL on));         /* LED update       */

/* ---- mouse ------------------------------------------------------------- */

BYTE  inp_mouse_open(void);
void  inp_mouse_close(BYTE slot);        /* releases the buttons             */

/* Per-device settings: BTDCF_SWAP_BUTTONS, BTDCF_INVERT_WHEEL and
   dc_MouseSpeed (percent, 0 = global). Applied at once. */
void  inp_mouse_set(BYTE slot, BOOL swap_buttons, BOOL invert_wheel,
                    UWORD speed_percent);

/* buttons = INP_BTN_*; wheel positive = away from the user (HID), pan
   positive = right. dx/dy are HID relative units, scaled by the speed. */
void  inp_mouse_report(BYTE slot, UBYTE buttons, LONG dx, LONG dy,
                       LONG wheel, LONG pan);

/* ---- global settings (hid_config_changed) ------------------------------ */

void  inp_set_own_repeat(BOOL on);       /* bc_KeyRepeat                      */
void  inp_set_mouse_speed(UWORD percent);/* bc_MouseSpeed, 25..400            */

/* ---- internal to src/input/ -------------------------------------------- */

#define INP_RAW_NONE     0xFF            /* unmapped HID usage               */

/* IECLASS_*, IEQUALIFIER_* and IECODE_* come from <devices/inputevent.h>. */
extern struct Device *InputBase;         /* input.device, for PeekQualifier() */

/* Sends one event. must = TRUE for key/button transitions (falls back to
   DoIO() when the pool is empty); FALSE returns FALSE when no request is
   free. The qualifier is qual | (PeekQualifier() & IEQUALIFIER_NATIVE). */
BOOL  inp_send(UBYTE ie_class, UWORD code, UWORD qual, WORD x, WORD y,
               BOOL must);

UWORD inp_qualifiers(void);              /* BT-generated qualifier bits      */
void  inp_qual_set(UWORD bits, BOOL on);
UWORD inp_pool_free(void);
void  inp_mouse_flush(void);             /* pending coalesced movement       */

/* HID Keyboard page usage 0x00..0xFF -> Amiga raw key, INP_RAW_NONE if
   unmapped. Caps Lock (0x39) maps to 0x62 and has its own lock logic. */
extern const UBYTE inp_keytable[256];

/* TRUE for raw codes of the numeric keypad (IEQUALIFIER_NUMERICPAD). */
BOOL  inp_raw_is_keypad(UBYTE raw);

/* Consumer page usage -> raw key, terminated by usage == 0. */
struct InpConsumerMap {
    UWORD usage;
    UBYTE raw;
    UBYTE pad;
};
extern const struct InpConsumerMap inp_constable[];

#endif /* BT_INP_H */
