/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

/*
 * P4 - keyboard: HID usages to Amiga raw keys, qualifiers, Caps Lock, key
 * repeat, consumer keys and the Ctrl + Alt + Del reboot combination.
 *
 * Every BT keyboard keeps a bitmap of the usages that are down. A report is
 * delivered as begin / usage... / end; end() compares the new set with the
 * old one and emits the key-ups first, then the modifier key-downs, then the
 * other key-downs, so the qualifiers of every event are right. A report with
 * ErrorRollOver says nothing about the ordinary keys, which stay as they are;
 * its modifier keys are real (HID 1.11, appendix C) and are applied.
 */

#include <exec/types.h>
#include <devices/inputevent.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <dos/dos.h>

#include "common/compiler.h"
#include "common/libc_min.h"
#include "common/log.h"
#include "device/dispatch.h"
#include "hw/hw.h"
#include "input/inp.h"
#include "btstack_run_loop.h"

#define KBD_USAGE_LCTRL   0xE0
#define KBD_USAGE_LSHIFT  0xE1
#define KBD_USAGE_LALT    0xE2
#define KBD_USAGE_LGUI    0xE3
#define KBD_USAGE_RCTRL   0xE4
#define KBD_USAGE_RSHIFT  0xE5
#define KBD_USAGE_RALT    0xE6
#define KBD_USAGE_RGUI    0xE7
#define KBD_USAGE_CAPS    0x39
#define KBD_USAGE_DELETE  0x4C

#define RAW_CAPS          0x62
#define RAW_LSHIFT        0x60
#define RAW_RCOMMAND      0x67

#define INP_MOD_QUALS \
    (IEQUALIFIER_LSHIFT | IEQUALIFIER_RSHIFT | IEQUALIFIER_CONTROL | \
     IEQUALIFIER_LALT | IEQUALIFIER_RALT | IEQUALIFIER_LCOMMAND | \
     IEQUALIFIER_RCOMMAND)

#define PREFS_DEFAULT_DELAY_MS   500
#define PREFS_DEFAULT_PERIOD_MS  80

struct InpKbd {
    UBYTE used;
    UBYTE swap;                          /* swap Alt and GUI keys            */
    UBYTE rollover;                      /* ErrorRollOver seen in this report */
    UBYTE reboot;                        /* Ctrl+Alt+Del on it reboots       */
    UBYTE down[32];                      /* usages 0x00..0xFF currently down */
    UBYTE nw[32];                        /* usages seen in the current report */
};

static struct InpKbd  inp_kbd[INP_MAX_KBD];
static BOOL           inp_caps_on;
static void         (*inp_caps_cb)(BOOL on);
static BOOL           inp_own_repeat = TRUE;
static ULONG          inp_rpt_delay_ms  = PREFS_DEFAULT_DELAY_MS;
static ULONG          inp_rpt_period_ms = PREFS_DEFAULT_PERIOD_MS;
static btstack_timer_source_t inp_rpt_timer;
static BOOL           inp_rpt_active;
static UBYTE          inp_rpt_code = INP_RAW_NONE;
static BYTE           inp_rpt_slot = INP_KBD_NONE;

#define BIT_TEST(a, n)   (((a)[(n) >> 3] >> ((n) & 7)) & 1)
#define BIT_SET(a, n)    ((a)[(n) >> 3] |= (UBYTE)(1 << ((n) & 7)))
#define BIT_CLR(a, n)    ((a)[(n) >> 3] &= (UBYTE)~(1 << ((n) & 7)))

/* PeekQualifier(): input.device LVO -42. */
static UWORD kbd_peek_qualifier(void)
{
    register struct Device *a6 __asm("a6") = InputBase;
    register ULONG d0 __asm("d0");

    __asm volatile ("jsr -42(%%a6)"
                    : "=r" (d0)
                    : "r" (a6)
                    : "d1", "a0", "a1", "cc", "memory");
    return (UWORD)d0;
}

/* ---- input.prefs ------------------------------------------------------- */

static ULONG prefs_be32(const UBYTE *p)
{
    return ((ULONG)p[0] << 24) | ((ULONG)p[1] << 16) | ((ULONG)p[2] << 8) | (ULONG)p[3];
}

static ULONG prefs_ms(ULONG secs, ULONG micros, ULONG lo, ULONG hi)
{
    ULONG ms;

    if (secs > 100)
        secs = 100;
    ms = secs * 1000 + micros / 1000;
    if (ms < lo)
        ms = lo;
    if (ms > hi)
        ms = hi;
    return ms;
}

/* ENV:Sys/input.prefs is an IFF FORM PREF with a PRHD and an INPT chunk;
   struct InputPrefs has ip_KeyRptDelay at offset 26 and ip_KeyRptSpeed at 34
   (each a struct timeval: seconds, microseconds). */
static void inp_read_prefs(void)
{
    UBYTE buf[256];
    BPTR  fh;
    LONG  n;
    ULONG pos, size;

    inp_rpt_delay_ms  = PREFS_DEFAULT_DELAY_MS;
    inp_rpt_period_ms = PREFS_DEFAULT_PERIOD_MS;

    fh = Open((CONST_STRPTR)"ENV:Sys/input.prefs", MODE_OLDFILE);
    if (fh == 0)
        return;
    n = Read(fh, buf, sizeof buf);
    Close(fh);
    if (n < 12 || memcmp(buf, "FORM", 4) != 0 || memcmp(buf + 8, "PREF", 4) != 0)
        return;

    pos = 12;
    while (pos + 8 <= (ULONG)n) {
        size = prefs_be32(buf + pos + 4);
        if (memcmp(buf + pos, "INPT", 4) == 0) {
            if (size >= 42 && pos + 8 + 42 <= (ULONG)n) {
                const UBYTE *ip = buf + pos + 8;
                inp_rpt_delay_ms  = prefs_ms(prefs_be32(ip + 26), prefs_be32(ip + 30), 100, 2000);
                inp_rpt_period_ms = prefs_ms(prefs_be32(ip + 34), prefs_be32(ip + 38), 16, 1000);
            }
            return;
        }
        pos += 8 + ((size + 1) & ~1UL);
    }
}

/* ---- qualifiers -------------------------------------------------------- */

/* Raw key a HID usage acts as on this keyboard (Alt and GUI exchanged when the
   device setting asks for it). */
static UBYTE kbd_raw(const struct InpKbd *k, UWORD usage)
{
    if (k->swap) {
        switch (usage) {
        case KBD_USAGE_LALT: usage = KBD_USAGE_LGUI; break;
        case KBD_USAGE_LGUI: usage = KBD_USAGE_LALT; break;
        case KBD_USAGE_RALT: usage = KBD_USAGE_RGUI; break;
        case KBD_USAGE_RGUI: usage = KBD_USAGE_RALT; break;
        default: break;
        }
    }
    return inp_keytable[usage & 0xFF];
}

static UWORD kbd_qual_of_raw(UBYTE raw)
{
    switch (raw) {
    case 0x60: return IEQUALIFIER_LSHIFT;
    case 0x61: return IEQUALIFIER_RSHIFT;
    case 0x63: return IEQUALIFIER_CONTROL;
    case 0x64: return IEQUALIFIER_LALT;
    case 0x65: return IEQUALIFIER_RALT;
    case 0x66: return IEQUALIFIER_LCOMMAND;
    case 0x67: return IEQUALIFIER_RCOMMAND;
    default:   return 0;
    }
}

/* Menu/Application (0x65) also acts as Right Amiga; it is a normal key in the
   table (raw 0x67) and counts as a qualifier like the Right GUI key. */
static BOOL kbd_usage_is_modifier(UWORD usage)
{
    return (usage >= KBD_USAGE_LCTRL && usage <= KBD_USAGE_RGUI) || usage == 0x65;
}

static void kbd_recalc_quals(void)
{
    UWORD bits = 0;
    UWORD i, u;

    for (i = 0; i < INP_MAX_KBD; i++) {
        if (!inp_kbd[i].used)
            continue;
        for (u = KBD_USAGE_LCTRL; u <= KBD_USAGE_RGUI; u++) {
            if (BIT_TEST(inp_kbd[i].down, u))
                bits |= kbd_qual_of_raw(kbd_raw(&inp_kbd[i], u));
        }
        if (BIT_TEST(inp_kbd[i].down, 0x65))
            bits |= IEQUALIFIER_RCOMMAND;
    }
    inp_qual_set(INP_MOD_QUALS, FALSE);
    inp_qual_set(bits, TRUE);
}

/* ---- repeat ------------------------------------------------------------ */

static void kbd_rpt_stop(void)
{
    if (inp_rpt_active) {
        btstack_run_loop_remove_timer(&inp_rpt_timer);
        inp_rpt_active = FALSE;
    }
    inp_rpt_code = INP_RAW_NONE;
    inp_rpt_slot = INP_KBD_NONE;
}

static void kbd_rpt_fire(btstack_timer_source_t *t)
{
    UWORD qual;

    UNUSED(t);
    inp_rpt_active = FALSE;
    if (!inp_own_repeat || inp_rpt_code == INP_RAW_NONE)
        return;

    /* Repeats are dropped, never queued, while the input queue is busy. */
    if (inp_pool_free() >= 4) {
        qual = (UWORD)(inp_qualifiers() | IEQUALIFIER_REPEAT);
        if (inp_raw_is_keypad(inp_rpt_code))
            qual |= IEQUALIFIER_NUMERICPAD;
        (void)inp_send(IECLASS_RAWKEY, inp_rpt_code, qual, 0, 0, FALSE);
    }
    btstack_run_loop_set_timer(&inp_rpt_timer, inp_rpt_period_ms);
    btstack_run_loop_add_timer(&inp_rpt_timer);
    inp_rpt_active = TRUE;
}

static void kbd_rpt_start(BYTE slot, UBYTE raw)
{
    kbd_rpt_stop();
    if (!inp_own_repeat)
        return;
    inp_rpt_code = raw;
    inp_rpt_slot = slot;
    btstack_run_loop_set_timer_handler(&inp_rpt_timer, kbd_rpt_fire);
    btstack_run_loop_set_timer(&inp_rpt_timer, inp_rpt_delay_ms);
    btstack_run_loop_add_timer(&inp_rpt_timer);
    inp_rpt_active = TRUE;
}

/* ---- reboot ------------------------------------------------------------ */

static BOOL kbd_chord_down(void)
{
    BOOL ctrl = FALSE, alt = FALSE, del = FALSE;
    UWORD i;

    for (i = 0; i < INP_MAX_KBD; i++) {
        if (!inp_kbd[i].used)
            continue;
        if (BIT_TEST(inp_kbd[i].down, KBD_USAGE_LCTRL) || BIT_TEST(inp_kbd[i].down, KBD_USAGE_RCTRL))
            ctrl = TRUE;
        if (BIT_TEST(inp_kbd[i].down, KBD_USAGE_LALT) || BIT_TEST(inp_kbd[i].down, KBD_USAGE_RALT))
            alt = TRUE;
        if (BIT_TEST(inp_kbd[i].down, KBD_USAGE_DELETE))
            del = TRUE;
    }
    return ctrl && alt && del;
}

/* ---- one key ----------------------------------------------------------- */

static void kbd_key(BYTE slot, UWORD usage, BOOL down)
{
    struct InpKbd *k = &inp_kbd[slot];
    UBYTE raw = kbd_raw(k, usage);
    UWORD qual;

    if (down)
        BIT_SET(k->down, usage);
    else
        BIT_CLR(k->down, usage);

    if (raw == INP_RAW_NONE) {
        BT_LOG(BTLOG_DEBUG, BTMOD_INPUT, "unmapped usage 0x%02x", (unsigned)usage);
        return;
    }

    if (kbd_usage_is_modifier(usage))
        kbd_recalc_quals();

    /* Reboot: Ctrl + Alt + Del, completed by this key-down on a keyboard
       that allows it (BTDCF_REBOOT_KEYS). */
    if (down && k->reboot && kbd_chord_down()) {
        BT_LOG(BTLOG_WARN, BTMOD_INPUT, "Ctrl+Alt+Del: rebooting");
        hw_quiesce();
        ColdReboot();
        return;
    }

    if (raw == RAW_CAPS) {
        /* Like the Amiga keyboard: the key reports the lock state, a down
           code when it locks and an up code when it unlocks. HID key-up is
           ignored. */
        if (!down)
            return;
        inp_caps_on = !inp_caps_on;
        inp_qual_set(IEQUALIFIER_CAPSLOCK, inp_caps_on);
        qual = inp_qualifiers();
        (void)inp_send(IECLASS_RAWKEY,
                       inp_caps_on ? RAW_CAPS : (UWORD)(RAW_CAPS | IECODE_UP_PREFIX),
                       qual, 0, 0, TRUE);
        if (inp_caps_cb != NULL)
            inp_caps_cb(inp_caps_on);
        return;
    }

    qual = inp_qualifiers();
    if (inp_raw_is_keypad(raw))
        qual |= IEQUALIFIER_NUMERICPAD;
    (void)inp_send(IECLASS_RAWKEY, down ? raw : (UWORD)(raw | IECODE_UP_PREFIX),
                   qual, 0, 0, TRUE);

    if (down) {
        if (!kbd_usage_is_modifier(usage))
            kbd_rpt_start(slot, raw);
        else
            kbd_rpt_stop();
    } else if (inp_rpt_slot == slot && inp_rpt_code == raw) {
        kbd_rpt_stop();
    }
}

/* ---- public interface -------------------------------------------------- */

BYTE inp_kbd_open(BOOL swap_alt_gui)
{
    BYTE i;
    BOOL first = TRUE;

    for (i = 0; i < INP_MAX_KBD; i++) {
        if (inp_kbd[i].used)
            first = FALSE;
    }
    for (i = 0; i < INP_MAX_KBD; i++) {
        if (!inp_kbd[i].used)
            break;
    }
    if (i >= INP_MAX_KBD)
        return INP_KBD_NONE;

    memset(&inp_kbd[i], 0, sizeof inp_kbd[i]);
    inp_kbd[i].used = 1;
    inp_kbd[i].swap = swap_alt_gui ? 1 : 0;

    if (first) {
        /* Take over the lock state of the native keyboard and re-read the
           repeat timing: the user may have changed Input preferences. */
        inp_caps_on = (kbd_peek_qualifier() & IEQUALIFIER_CAPSLOCK) != 0;
        inp_qual_set(IEQUALIFIER_CAPSLOCK, inp_caps_on);
        inp_read_prefs();
    }
    return i;
}

/* Key-up for everything still down on a keyboard, Caps Lock excluded. */
static void kbd_release(BYTE slot)
{
    struct InpKbd *k = &inp_kbd[slot];
    UWORD u;

    for (u = 0; u < 256; u++) {
        if (BIT_TEST(k->down, u) && u != KBD_USAGE_CAPS)
            kbd_key(slot, u, FALSE);
    }
    memset(k->down, 0, sizeof k->down);
    memset(k->nw, 0, sizeof k->nw);
    k->rollover = 0;
    if (inp_rpt_slot == slot)
        kbd_rpt_stop();
    kbd_recalc_quals();
}

void inp_kbd_set_swap(BYTE slot, BOOL swap_alt_gui)
{
    if (slot < 0 || slot >= INP_MAX_KBD || !inp_kbd[slot].used)
        return;
    if ((inp_kbd[slot].swap != 0) == (swap_alt_gui != FALSE))
        return;
    kbd_release(slot);                   /* up events with the old mapping */
    inp_kbd[slot].swap = swap_alt_gui ? 1 : 0;
}

void inp_kbd_set_reboot(BYTE slot, BOOL on)
{
    if (slot < 0 || slot >= INP_MAX_KBD || !inp_kbd[slot].used)
        return;
    inp_kbd[slot].reboot = on ? 1 : 0;
}

void inp_kbd_close(BYTE slot)
{
    if (slot < 0 || slot >= INP_MAX_KBD || !inp_kbd[slot].used)
        return;
    kbd_release(slot);
    inp_kbd[slot].used = 0;
    kbd_recalc_quals();
}

void inp_kbd_begin(BYTE slot)
{
    struct InpKbd *k;

    if (slot < 0 || slot >= INP_MAX_KBD || !inp_kbd[slot].used)
        return;
    k = &inp_kbd[slot];
    memset(k->nw, 0, sizeof k->nw);
    k->rollover = 0;
}

void inp_kbd_usage(BYTE slot, UWORD usage, BOOL down)
{
    if (slot < 0 || slot >= INP_MAX_KBD || !inp_kbd[slot].used)
        return;
    if (usage > 0xFF || !down)
        return;
    BIT_SET(inp_kbd[slot].nw, usage);
}

void inp_kbd_rollover(BYTE slot)
{
    if (slot < 0 || slot >= INP_MAX_KBD || !inp_kbd[slot].used)
        return;
    inp_kbd[slot].rollover = 1;
}

void inp_kbd_end(BYTE slot)
{
    struct InpKbd *k;
    UWORD u;

    if (slot < 0 || slot >= INP_MAX_KBD || !inp_kbd[slot].used)
        return;
    k = &inp_kbd[slot];

    if (k->rollover) {
        /* ErrorRollOver: the ordinary keys keep their state, the modifiers
           (last byte of the bitmap, 0xE0..0xE7 of 0x00..0xFF) are the new ones. */
        UBYTE mods = k->nw[KBD_USAGE_LCTRL >> 3];

        k->rollover = 0;
        memcpy(k->nw, k->down, sizeof k->nw);
        k->nw[KBD_USAGE_LCTRL >> 3] = mods;
    }

    /* 1. key-ups */
    for (u = 0; u < 256; u++) {
        if (BIT_TEST(k->down, u) && !BIT_TEST(k->nw, u) && u != KBD_USAGE_CAPS)
            kbd_key(slot, u, FALSE);
    }
    /* Caps Lock key-up is only bookkeeping (the lock logic acts on the down). */
    if (BIT_TEST(k->down, KBD_USAGE_CAPS) && !BIT_TEST(k->nw, KBD_USAGE_CAPS))
        BIT_CLR(k->down, KBD_USAGE_CAPS);

    /* 2. modifier key-downs */
    for (u = KBD_USAGE_LCTRL; u <= KBD_USAGE_RGUI; u++) {
        if (BIT_TEST(k->nw, u) && !BIT_TEST(k->down, u))
            kbd_key(slot, u, TRUE);
    }
    /* 3. the other key-downs */
    for (u = 0; u < KBD_USAGE_LCTRL; u++) {
        if (BIT_TEST(k->nw, u) && !BIT_TEST(k->down, u))
            kbd_key(slot, u, TRUE);
    }
}

void inp_consumer(BYTE slot, UWORD usage, BOOL down)
{
    const struct InpConsumerMap *m;

    if (slot < 0 || slot >= INP_MAX_KBD || !inp_kbd[slot].used)
        return;
    for (m = inp_constable; m->usage != 0; m++) {
        if (m->usage == usage) {
            (void)inp_send(IECLASS_RAWKEY,
                           down ? m->raw : (UWORD)(m->raw | IECODE_UP_PREFIX),
                           inp_qualifiers(), 0, 0, TRUE);
            return;
        }
    }
}

BOOL inp_caps_state(void)
{
    return inp_caps_on;
}

void inp_set_caps_callback(void (*cb)(BOOL on))
{
    inp_caps_cb = cb;
}

void inp_set_own_repeat(BOOL on)
{
    inp_own_repeat = on ? TRUE : FALSE;
    if (!inp_own_repeat)
        kbd_rpt_stop();
}

