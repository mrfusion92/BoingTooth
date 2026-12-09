/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

/*
 * P4 - mouse: buttons, relative movement, wheel and the fourth button.
 *
 * Buttons and movement are IECLASS_RAWMOUSE events. The wheel and the fourth
 * button follow the NewMouse convention: codes 0x7A-0x7E, sent as an
 * IECLASS_NEWMOUSE event followed by an IECLASS_RAWKEY event with the same
 * code. Movement is scaled by the speed settings with the fraction carried
 * over, and merged while input.device is busy: nothing is lost.
 */

#include <exec/types.h>
#include <devices/inputevent.h>

#include "common/compiler.h"
#include "common/libc_min.h"
#include "common/log.h"
#include "input/inp.h"

#define INP_IECLASS_NEWMOUSE   0x16

#define NM_WHEEL_UP            0x7A
#define NM_WHEEL_DOWN          0x7B
#define NM_WHEEL_LEFT          0x7C
#define NM_WHEEL_RIGHT         0x7D
#define NM_BUTTON_FOURTH       0x7E

#define INP_MAX_WHEEL_STEPS    8
#define INP_MOUSE_BTN_QUALS \
    (IEQUALIFIER_LEFTBUTTON | IEQUALIFIER_RBUTTON | IEQUALIFIER_MIDBUTTON)

struct InpMouse {
    UBYTE used;
    UBYTE buttons;                       /* INP_BTN_* currently down (after swap) */
    UBYTE swap;
    UBYTE invert;
    UWORD speed;                         /* device percent, 0 = global only   */
    UWORD pad;
    LONG  acc_x, acc_y;                  /* scaled movement not yet sent      */
    LONG  rem_x, rem_y;                  /* fraction, in 1/100 units          */
};

static struct InpMouse inp_mouse[INP_MAX_MOUSE];
static UWORD           inp_speed_global = 100;

static void mouse_recalc_quals(void)
{
    UWORD bits = 0;
    UWORD i;

    for (i = 0; i < INP_MAX_MOUSE; i++) {
        if (!inp_mouse[i].used)
            continue;
        if (inp_mouse[i].buttons & INP_BTN_LEFT)
            bits |= IEQUALIFIER_LEFTBUTTON;
        if (inp_mouse[i].buttons & INP_BTN_RIGHT)
            bits |= IEQUALIFIER_RBUTTON;
        if (inp_mouse[i].buttons & INP_BTN_MIDDLE)
            bits |= IEQUALIFIER_MIDBUTTON;
    }
    inp_qual_set(INP_MOUSE_BTN_QUALS, FALSE);
    inp_qual_set(bits, TRUE);
}

static UWORD mouse_qual(void)
{
    return (UWORD)(inp_qualifiers() | IEQUALIFIER_RELATIVEMOUSE);
}

/* One NewMouse code: NEWMOUSE event, then the RAWKEY event. */
static void mouse_newmouse(UBYTE code, BOOL down)
{
    UWORD c = down ? code : (UWORD)(code | IECODE_UP_PREFIX);
    UWORD q = inp_qualifiers();

    (void)inp_send(INP_IECLASS_NEWMOUSE, c, q, 0, 0, TRUE);
    (void)inp_send(IECLASS_RAWKEY, c, q, 0, 0, TRUE);
}

/* |amount| steps (at most 8) of the positive or the negative code. */
static void mouse_steps(LONG amount, UBYTE code_pos, UBYTE code_neg)
{
    UBYTE code = (amount > 0) ? code_pos : code_neg;
    LONG  n = (amount > 0) ? amount : -amount;

    if (n > INP_MAX_WHEEL_STEPS)
        n = INP_MAX_WHEEL_STEPS;
    while (n-- > 0) {
        mouse_newmouse(code, TRUE);
        mouse_newmouse(code, FALSE);
    }
}

/* Effective speed in percent: global times the device factor (0 = 100). */
static LONG mouse_percent(const struct InpMouse *m)
{
    LONG p = (LONG)inp_speed_global;

    if (m->speed != 0)
        p = (p * (LONG)m->speed) / 100;
    if (p < 1)
        p = 1;
    if (p > 1600)
        p = 1600;
    return p;
}

/* Sends the pending movement of one mouse. */
static void mouse_send_move(struct InpMouse *m)
{
    LONG x, y;

    if (m->acc_x == 0 && m->acc_y == 0)
        return;
    x = m->acc_x;
    y = m->acc_y;
    if (x > 32767)  x = 32767;
    if (x < -32767) x = -32767;
    if (y > 32767)  y = 32767;
    if (y < -32767) y = -32767;

    if (inp_send(IECLASS_RAWMOUSE, IECODE_NOBUTTON, mouse_qual(), (WORD)x, (WORD)y, FALSE)) {
        m->acc_x -= x;
        m->acc_y -= y;
    }
}

BYTE inp_mouse_open(void)
{
    BYTE i;

    for (i = 0; i < INP_MAX_MOUSE; i++) {
        if (!inp_mouse[i].used) {
            memset(&inp_mouse[i], 0, sizeof inp_mouse[i]);
            inp_mouse[i].used = 1;
            return i;
        }
    }
    return INP_MOUSE_NONE;
}

void inp_mouse_close(BYTE slot)
{
    struct InpMouse *m;
    UBYTE held;

    if (slot < 0 || slot >= INP_MAX_MOUSE || !inp_mouse[slot].used)
        return;
    m = &inp_mouse[slot];

    held = m->buttons;
    m->buttons = 0;
    mouse_recalc_quals();
    if (held & INP_BTN_LEFT)
        (void)inp_send(IECLASS_RAWMOUSE, (UWORD)(IECODE_LBUTTON | IECODE_UP_PREFIX), mouse_qual(), 0, 0, TRUE);
    if (held & INP_BTN_RIGHT)
        (void)inp_send(IECLASS_RAWMOUSE, (UWORD)(IECODE_RBUTTON | IECODE_UP_PREFIX), mouse_qual(), 0, 0, TRUE);
    if (held & INP_BTN_MIDDLE)
        (void)inp_send(IECLASS_RAWMOUSE, (UWORD)(IECODE_MBUTTON | IECODE_UP_PREFIX), mouse_qual(), 0, 0, TRUE);
    if (held & INP_BTN_FOURTH)
        mouse_newmouse(NM_BUTTON_FOURTH, FALSE);

    m->used = 0;
    m->acc_x = m->acc_y = 0;
    m->rem_x = m->rem_y = 0;
}

void inp_mouse_set(BYTE slot, BOOL swap_buttons, BOOL invert_wheel, UWORD speed_percent)
{
    struct InpMouse *m;

    if (slot < 0 || slot >= INP_MAX_MOUSE || !inp_mouse[slot].used)
        return;
    m = &inp_mouse[slot];
    m->swap   = swap_buttons ? 1 : 0;
    m->invert = invert_wheel ? 1 : 0;
    m->speed  = speed_percent;
}

void inp_set_mouse_speed(UWORD percent)
{
    if (percent < 25)
        percent = 25;
    if (percent > 400)
        percent = 400;
    inp_speed_global = percent;
}

void inp_mouse_report(BYTE slot, UBYTE buttons, LONG dx, LONG dy, LONG wheel, LONG pan)
{
    struct InpMouse *m;
    UBYTE changed, nb;
    LONG  p, v;
    BOOL  down;

    if (slot < 0 || slot >= INP_MAX_MOUSE || !inp_mouse[slot].used)
        return;
    m = &inp_mouse[slot];

    /* 1. movement, scaled; the fraction stays for the next report */
    if (dx != 0 || dy != 0) {
        p = mouse_percent(m);
        v = dx * p + m->rem_x;
        m->acc_x += v / 100;
        m->rem_x  = v % 100;
        v = dy * p + m->rem_y;
        m->acc_y += v / 100;
        m->rem_y  = v % 100;
    }
    mouse_send_move(m);

    /* 2. buttons */
    nb = (UBYTE)(buttons & (INP_BTN_LEFT | INP_BTN_RIGHT | INP_BTN_MIDDLE | INP_BTN_FOURTH));
    if (m->swap) {
        UBYTE l = (UBYTE)(nb & INP_BTN_LEFT);
        UBYTE r = (UBYTE)(nb & INP_BTN_RIGHT);
        nb = (UBYTE)((nb & ~(INP_BTN_LEFT | INP_BTN_RIGHT)) |
                     (l ? INP_BTN_RIGHT : 0) | (r ? INP_BTN_LEFT : 0));
    }
    changed = (UBYTE)(nb ^ m->buttons);
    if (changed != 0) {
        /* Movement first, so a click happens where the pointer is. */
        if (m->acc_x != 0 || m->acc_y != 0)
            mouse_send_move(m);
        m->buttons = nb;
        mouse_recalc_quals();

        if (changed & INP_BTN_LEFT) {
            down = (nb & INP_BTN_LEFT) != 0;
            (void)inp_send(IECLASS_RAWMOUSE,
                           down ? IECODE_LBUTTON : (UWORD)(IECODE_LBUTTON | IECODE_UP_PREFIX),
                           mouse_qual(), 0, 0, TRUE);
        }
        if (changed & INP_BTN_RIGHT) {
            down = (nb & INP_BTN_RIGHT) != 0;
            (void)inp_send(IECLASS_RAWMOUSE,
                           down ? IECODE_RBUTTON : (UWORD)(IECODE_RBUTTON | IECODE_UP_PREFIX),
                           mouse_qual(), 0, 0, TRUE);
        }
        if (changed & INP_BTN_MIDDLE) {
            down = (nb & INP_BTN_MIDDLE) != 0;
            (void)inp_send(IECLASS_RAWMOUSE,
                           down ? IECODE_MBUTTON : (UWORD)(IECODE_MBUTTON | IECODE_UP_PREFIX),
                           mouse_qual(), 0, 0, TRUE);
        }
        if (changed & INP_BTN_FOURTH)
            mouse_newmouse(NM_BUTTON_FOURTH, (nb & INP_BTN_FOURTH) != 0);
    }

    /* 3. wheel and pan: one NewMouse step per unit, at most 8 per report */
    if (m->invert)
        wheel = -wheel;
    if (wheel != 0)
        mouse_steps(wheel, NM_WHEEL_UP, NM_WHEEL_DOWN);
    if (pan != 0)
        mouse_steps(pan, NM_WHEEL_RIGHT, NM_WHEEL_LEFT);
}

/* Called when a request came back: movement that found the pool empty. */
void inp_mouse_flush(void)
{
    UWORD i;

    for (i = 0; i < INP_MAX_MOUSE; i++) {
        if (inp_mouse[i].used)
            mouse_send_move(&inp_mouse[i]);
    }
}
