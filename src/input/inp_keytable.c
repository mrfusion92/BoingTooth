/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

/*
 * P4 - the constant tables of the keyboard: HID Keyboard page (0x07) usage to
 * Amiga raw key, and Consumer page (0x0C) usage to raw key.
 *
 * The mapping is positional, as HID usages are positions: the national
 * layout is chosen with the Amiga keymap in Input preferences, exactly as for
 * a native keyboard. Extended codes (Insert, Home, End, ...) are the ones of
 * devices/rawkeycodes.h of AmigaOS 3.5+ and AROS; applications reading raw
 * keys can use them, 3.1 keymaps ignore them.
 */

#include <exec/types.h>

#include "input/inp.h"

#define N INP_RAW_NONE

const UBYTE inp_keytable[256] = {
    /* 0x00 */ N,    N,    N,    N,    0x20, 0x35, 0x33, 0x22,   /* -, -, -, -, A B C D */
    /* 0x08 */ 0x12, 0x23, 0x24, 0x25, 0x17, 0x26, 0x27, 0x28,   /* E F G H I J K L     */
    /* 0x10 */ 0x37, 0x36, 0x18, 0x19, 0x10, 0x13, 0x21, 0x14,   /* M N O P Q R S T     */
    /* 0x18 */ 0x16, 0x34, 0x11, 0x32, 0x15, 0x31, 0x01, 0x02,   /* U V W X Y Z 1 2     */
    /* 0x20 */ 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0A,   /* 3 4 5 6 7 8 9 0     */
    /* 0x28 */ 0x44, 0x45, 0x41, 0x42, 0x40, 0x0B, 0x0C, 0x1A,   /* Ret Esc BS Tab Spc - = [ */
    /* 0x30 */ 0x1B, 0x0D, 0x2B, 0x29, 0x2A, 0x00, 0x38, 0x39,   /* ] \ #~ ; ' ` , .    */
    /* 0x38 */ 0x3A, 0x62, 0x50, 0x51, 0x52, 0x53, 0x54, 0x55,   /* / Caps F1 .. F6     */
    /* 0x40 */ 0x56, 0x57, 0x58, 0x59, 0x4B, 0x6F, 0x5F, 0x6B,   /* F7..F10 F11 F12 PrtSc(Help) ScrLk */
    /* 0x48 */ 0x6E, 0x47, 0x70, 0x48, 0x46, 0x71, 0x49, 0x4E,   /* Pause Ins Home PgUp Del End PgDn Right */
    /* 0x50 */ 0x4F, 0x4D, 0x4C, 0x6D, 0x5C, 0x5D, 0x4A, 0x5E,   /* Left Down Up NumLk KP/ KP* KP- KP+ */
    /* 0x58 */ 0x43, 0x1D, 0x1E, 0x1F, 0x2D, 0x2E, 0x2F, 0x3D,   /* KPEnt KP1 KP2 KP3 KP4 KP5 KP6 KP7 */
    /* 0x60 */ 0x3E, 0x3F, 0x0F, 0x3C, 0x30, 0x67, N,    N,      /* KP8 KP9 KP0 KP. ISO\ Menu Power KP= */
    /* 0x68 */ N,    N,    N,    N,    N,    N,    N,    N,      /* F13..F20            */
    /* 0x70 */ N,    N,    N,    N,    N,    0x5F, N,    N,      /* F21..F24 Execute Help Menu Select */
    /* 0x78 */ N,    N,    N,    N,    N,    N,    N,    N,      /* Stop .. Volume      */
    /* 0x80 */ N,    N,    N,    N,    N,    N,    N,    N,
    /* 0x88 */ N,    N,    N,    N,    N,    N,    N,    N,
    /* 0x90 */ N,    N,    N,    N,    N,    N,    N,    N,
    /* 0x98 */ N,    N,    N,    N,    N,    N,    N,    N,
    /* 0xA0 */ N,    N,    N,    N,    N,    N,    N,    N,
    /* 0xA8 */ N,    N,    N,    N,    N,    N,    N,    N,
    /* 0xB0 */ N,    N,    N,    N,    N,    N,    0x5A, 0x5B,   /* ... KP( KP)         */
    /* 0xB8 */ N,    N,    N,    N,    N,    N,    N,    N,
    /* 0xC0 */ N,    N,    N,    N,    N,    N,    N,    N,
    /* 0xC8 */ N,    N,    N,    N,    N,    N,    N,    N,
    /* 0xD0 */ N,    N,    N,    N,    N,    N,    N,    N,
    /* 0xD8 */ N,    N,    N,    N,    N,    N,    N,    N,
    /* 0xE0 */ 0x63, 0x60, 0x64, 0x66, 0x63, 0x61, 0x65, 0x67,   /* LCtrl LShift LAlt LAmiga RCtrl RShift RAlt RAmiga */
    /* 0xE8 */ N,    N,    N,    N,    N,    N,    N,    N,
    /* 0xF0 */ N,    N,    N,    N,    N,    N,    N,    N,
    /* 0xF8 */ N,    N,    N,    N,    N,    N,    N,    N
};

#undef N

/* Keypad raw codes: IEQUALIFIER_NUMERICPAD is set on their events. */
BOOL inp_raw_is_keypad(UBYTE raw)
{
    if (raw == 0x0F || raw == 0x43 || raw == 0x4A)
        return TRUE;
    if (raw >= 0x1D && raw <= 0x1F)
        return TRUE;
    if (raw >= 0x2D && raw <= 0x2F)
        return TRUE;
    if (raw >= 0x3C && raw <= 0x3F)
        return TRUE;
    if (raw >= 0x5A && raw <= 0x5E)
        return TRUE;
    return FALSE;
}

/* Consumer page usage -> raw key (CDTV remote / media codes). Other consumer
   usages (volume, mute, browser keys) have no Amiga raw key. */
const struct InpConsumerMap inp_constable[] = {
    { 0x00B0, 0x73, 0 },     /* Play                */
    { 0x00B3, 0x77, 0 },     /* Fast Forward        */
    { 0x00B4, 0x76, 0 },     /* Rewind              */
    { 0x00B5, 0x75, 0 },     /* Scan Next Track     */
    { 0x00B6, 0x74, 0 },     /* Scan Previous Track */
    { 0x00B7, 0x72, 0 },     /* Stop                */
    { 0x00CD, 0x73, 0 },     /* Play/Pause          */
    { 0,      0,    0 }
};
