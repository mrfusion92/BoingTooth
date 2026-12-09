/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

/*
 * P4 - gamepad slots.
 *
 * The BT task owns every slot. After each report it publishes a complete
 * BTPadState into the slot's seqlock double buffer; BTCMD_PADREAD and the
 * ReadJoyPort() patch (pad_jport.c) read it without locks from any context.
 * The CD32 word that ReadJoyPort() returns is computed here, once per report.
 *
 * Publishing protocol (single 68k CPU: an interrupt can only run between
 * two instructions, so compiler barriers are all that is needed):
 *   w = cur ^ 1; seq[w]++ (odd); copy; seq[w]++ (even); cur = w.
 * A reader takes cur, reads seq, copies, reads seq again and retries when it
 * changed or was odd.
 */

#include <exec/types.h>

#include "common/compiler.h"
#include "common/libc_min.h"
#include "common/log.h"
#include "device/cfg.h"
#include "device/dispatch.h"
#include "input/pad.h"

#define PAD_BARRIER()   __asm volatile ("" ::: "memory")

/* lowlevel.library return word (libraries/lowlevel.h) */
#define JPF_TYPE_GAMECTLR   (1UL << 28)
#define JPF_BUTTON_BLUE     (1UL << 23)
#define JPF_BUTTON_RED      (1UL << 22)
#define JPF_BUTTON_YELLOW   (1UL << 21)
#define JPF_BUTTON_GREEN    (1UL << 20)
#define JPF_BUTTON_FORWARD  (1UL << 19)
#define JPF_BUTTON_REVERSE  (1UL << 18)
#define JPF_BUTTON_PLAY     (1UL << 17)
#define JPF_JOY_UP          (1UL << 3)
#define JPF_JOY_DOWN        (1UL << 2)
#define JPF_JOY_LEFT        (1UL << 1)
#define JPF_JOY_RIGHT       (1UL << 0)

#define PAD_STICK_THRESHOLD 16384

struct PadSlot pad_slots[PAD_SLOTS];

struct PadPortMap pad_map = {
    { -1, -1, -1, -1 },
    { BTPP_MERGE, BTPP_MERGE, BTPP_MERGE, BTPP_MERGE }
};

/* ---- helpers ------------------------------------------------------------ */

static BYTE pad_port_of_slot(BYTE slot)
{
    BYTE p;

    for (p = 0; p < 4; p++) {
        if (pad_map.slot[p] == slot)
            return p;
    }
    return -1;
}

static void pad_publish(struct PadSlot *s)
{
    UBYTE w = (UBYTE)(s->cur ^ 1);

    s->snap[w].seq++;                    /* odd: being written */
    PAD_BARRIER();
    s->snap[w].st = s->work;
    PAD_BARRIER();
    s->snap[w].seq++;                    /* even: complete     */
    PAD_BARRIER();
    s->cur = w;                          /* one byte store publishes it */
    PAD_BARRIER();
}

/* The CD32 word for a pad: type, six buttons plus Play, four directions. */
static ULONG pad_cd32_word(const struct BTPadState *st)
{
    ULONG b = st->ps_Buttons;
    ULONG w;
    BOOL up, down, left, right;

    if (!(st->ps_Flags & BTPSF_CONNECTED))
        return 0;

    w = JPF_TYPE_GAMECTLR;
    if (b & BTPAD_B_EAST)   w |= JPF_BUTTON_BLUE;
    if (b & BTPAD_B_SOUTH)  w |= JPF_BUTTON_RED;
    if (b & BTPAD_B_NORTH)  w |= JPF_BUTTON_YELLOW;
    if (b & BTPAD_B_WEST)   w |= JPF_BUTTON_GREEN;
    if (b & BTPAD_B_R1)     w |= JPF_BUTTON_FORWARD;
    if (b & BTPAD_B_L1)     w |= JPF_BUTTON_REVERSE;
    if (b & BTPAD_B_START)  w |= JPF_BUTTON_PLAY;

    up    = (b & BTPAD_B_UP)    != 0 || st->ps_Axes[BTPAD_AX_LY] < -PAD_STICK_THRESHOLD;
    down  = (b & BTPAD_B_DOWN)  != 0 || st->ps_Axes[BTPAD_AX_LY] >  PAD_STICK_THRESHOLD - 1;
    left  = (b & BTPAD_B_LEFT)  != 0 || st->ps_Axes[BTPAD_AX_LX] < -PAD_STICK_THRESHOLD;
    right = (b & BTPAD_B_RIGHT) != 0 || st->ps_Axes[BTPAD_AX_LX] >  PAD_STICK_THRESHOLD - 1;

    /* Opposite directions cancel. */
    if (up && !down)    w |= JPF_JOY_UP;
    if (down && !up)    w |= JPF_JOY_DOWN;
    if (left && !right) w |= JPF_JOY_LEFT;
    if (right && !left) w |= JPF_JOY_RIGHT;
    return w;
}

static void pad_event(UWORD type, const struct PadSlot *s, UBYTE nbuttons)
{
    struct BTEvent ev;
    const struct BTPadState *st = &s->work;

    dev_event_init(&ev, type);
    dev_event_addr(&ev, st->ps_Addr, BTADDR_CLASSIC);
    ev.be_U.Pad.Slot        = st->ps_Slot;
    ev.be_U.Pad.Port        = st->ps_Port;
    ev.be_U.Pad.NumButtons  = nbuttons;
    ev.be_U.Pad.NumAxes     = (st->ps_Flags & BTPSF_ANALOG) ? BTPAD_AXES : 0;
    ev.be_U.Pad.Layout      = st->ps_Layout;
    ev.be_U.Pad.Vendor      = st->ps_Vendor;
    ev.be_U.Pad.Product     = st->ps_Product;
    memcpy(ev.be_U.Pad.Name, st->ps_Name, sizeof ev.be_U.Pad.Name);
    dev_post_event(&ev);
}

/* ---- interface ---------------------------------------------------------- */

/* Re-applies bc_PadPatch, bc_PadSlotPort[] and bc_PadPortMode[]. */
static void pad_apply_cfg(void)
{
    const struct BTConfig *c = cfg_get();
    struct BTPadPatch pp;
    UWORD i;

    memset(&pp, 0, sizeof pp);
    pp.pp_Action = BTPP_SET;
    pp.pp_Enable = c->bc_PadPatch ? 1 : 0;
    for (i = 0; i < BTPAD_SLOTS; i++)
        pp.pp_SlotPort[i] = (c->bc_PadSlotPort[i] <= 3) ? (BYTE)c->bc_PadSlotPort[i] : (BYTE)-1;
    for (i = 0; i < 4; i++)
        pp.pp_PortMode[i] = c->bc_PadPortMode[i] ? BTPP_REPLACE : BTPP_MERGE;

    pad_jp_apply(&pp);

    if (pp.pp_Enable && !pad_jp_installed()) {
        dev_post_error(BTMOD_PAD, BTERR_OPENFAIL,
                       "ReadJoyPort patch off: lowlevel.library V40 missing");
    }
}

BTErr pad_init(void)
{
    UWORD i;

    memset(pad_slots, 0, sizeof pad_slots);
    for (i = 0; i < PAD_SLOTS; i++) {
        pad_slots[i].work.ps_Slot = (UBYTE)i;
        pad_slots[i].work.ps_Port = -1;
        pad_slots[i].work.ps_Hat  = BTHAT_CENTER;
        pad_slots[i].snap[0].st = pad_slots[i].work;
        pad_slots[i].snap[1].st = pad_slots[i].work;
    }
    for (i = 0; i < 4; i++) {
        pad_map.slot[i] = -1;
        pad_map.mode[i] = BTPP_MERGE;
    }
    pad_apply_cfg();
    return BT_OK;
}

void pad_shutdown(void)
{
    UWORD i;

    for (i = 0; i < PAD_SLOTS; i++)
        pad_close((BYTE)i);
    pad_jp_remove();
}

void pad_config_changed(void)
{
    pad_apply_cfg();
}

BOOL pad_can_unload(void)
{
    return (!pad_jp_installed() && !pad_jp_stuck()) ? TRUE : FALSE;
}

BYTE pad_open(const UBYTE addr[6], UWORD vid, UWORD pid, CONST_STRPTR name,
              UBYTE layout, UBYTE nbuttons, BOOL analog, BYTE preferred)
{
    struct PadSlot *s;
    BYTE slot = PAD_NONE;
    BYTE i;

    if (preferred >= 0 && preferred < PAD_SLOTS && !pad_slots[preferred].used) {
        slot = preferred;
    } else {
        for (i = 0; i < PAD_SLOTS; i++) {
            if (!pad_slots[i].used) {
                slot = i;
                break;
            }
        }
    }
    if (slot == PAD_NONE)
        return PAD_NONE;

    s = &pad_slots[slot];
    memset(&s->work, 0, sizeof s->work);
    s->used  = 1;
    s->pad0  = nbuttons;
    s->work.ps_Slot    = (UBYTE)slot;
    s->work.ps_Port    = pad_port_of_slot(slot);
    s->work.ps_Flags   = BTPSF_CONNECTED;
    if (analog)
        s->work.ps_Flags |= BTPSF_ANALOG;
    if (s->work.ps_Port >= 0 && pad_jp_installed())
        s->work.ps_Flags |= BTPSF_MAPPED;
    s->work.ps_Layout  = layout;
    s->work.ps_Hat     = BTHAT_CENTER;
    s->work.ps_Battery = 0xFF;
    s->work.ps_Vendor  = vid;
    s->work.ps_Product = pid;
    memcpy(s->work.ps_Addr, addr, 6);
    if (name != NULL) {
        strncpy(s->work.ps_Name, (const char *)name, sizeof s->work.ps_Name - 1);
        s->work.ps_Name[sizeof s->work.ps_Name - 1] = '\0';
    }
    pad_publish(s);

    BT_LOG(BTLOG_INFO, BTMOD_PAD, "pad slot %d attached, port %d", (int)slot, (int)s->work.ps_Port);
    pad_event(BTEV_PAD_ATTACHED, s, nbuttons);
    return slot;
}

void pad_close(BYTE slot)
{
    struct PadSlot *s;
    UBYTE nbuttons;
    struct PadSlot ev_copy;

    if (slot < 0 || slot >= PAD_SLOTS || !pad_slots[slot].used)
        return;
    s = &pad_slots[slot];

    /* Keep the identity for the event; the published state is "not connected". */
    ev_copy = *s;
    nbuttons = s->pad0;

    s->work.ps_Flags   = 0;
    s->work.ps_Buttons = 0;
    s->work.ps_Hat     = BTHAT_CENTER;
    memset(s->work.ps_Axes, 0, sizeof s->work.ps_Axes);
    s->work.ps_JoyPort = 0;
    s->work.ps_Port    = -1;
    s->work.ps_Seq++;
    pad_publish(s);
    s->used = 0;

    BT_LOG(BTLOG_INFO, BTMOD_PAD, "pad slot %d detached", (int)slot);
    pad_event(BTEV_PAD_DETACHED, &ev_copy, nbuttons);
}

void pad_update(BYTE slot, ULONG buttons, const WORD axes[BTPAD_AXES],
                UBYTE hat, UBYTE battery)
{
    struct PadSlot *s;
    UWORD i;

    if (slot < 0 || slot >= PAD_SLOTS || !pad_slots[slot].used)
        return;
    s = &pad_slots[slot];

    s->work.ps_Buttons = buttons;
    for (i = 0; i < BTPAD_AXES; i++)
        s->work.ps_Axes[i] = axes[i];
    s->work.ps_Hat     = hat;
    s->work.ps_Battery = battery;
    s->work.ps_JoyPort = pad_cd32_word(&s->work);
    s->work.ps_Seq++;
    pad_publish(s);
}

void pad_set_layout(BYTE slot, UBYTE layout)
{
    struct PadSlot *s;

    if (slot < 0 || slot >= PAD_SLOTS || !pad_slots[slot].used)
        return;
    s = &pad_slots[slot];
    s->work.ps_Layout = layout;
    s->work.ps_Seq++;
    pad_publish(s);
}

/* The map changed: recompute ps_Port of every connected slot, publish, and
   tell the preferences about slots whose port changed. */
void pad_ports_changed(void)
{
    UWORD i;
    BYTE  port;
    UBYTE flags;

    for (i = 0; i < PAD_SLOTS; i++) {
        struct PadSlot *s = &pad_slots[i];

        if (!s->used)
            continue;
        port  = pad_port_of_slot((BYTE)i);
        flags = s->work.ps_Flags & (UBYTE)~BTPSF_MAPPED;
        if (port >= 0 && pad_jp_installed())
            flags |= BTPSF_MAPPED;
        if (port == s->work.ps_Port && flags == s->work.ps_Flags)
            continue;

        s->work.ps_Port  = port;
        s->work.ps_Flags = flags;
        s->work.ps_Seq++;
        pad_publish(s);
        pad_event(BTEV_PAD_ATTACHED, s, s->pad0);
    }
}

LONG pad_cmd_padread(struct IOBTReq *req)
{
    struct IOStdReq *io = &req->iobt_Req;
    struct BTPadState *dst = (struct BTPadState *)io->io_Data;
    const struct PadSlot *s;
    ULONG slot = req->iobt_Arg1;
    UWORD tries;
    UBYTE i;
    ULONG s1, s2;

    if (slot >= PAD_SLOTS)
        return BTERR_BADPARAM;
    if (dst == NULL || io->io_Length < sizeof(struct BTPadState))
        return BTERR_BADLENGTH;

    s = &pad_slots[slot];
    for (tries = 0; tries < 4; tries++) {
        i = s->cur;
        PAD_BARRIER();
        s1 = s->snap[i].seq;
        PAD_BARRIER();
        memcpy(dst, &s->snap[i].st, sizeof(struct BTPadState));
        PAD_BARRIER();
        s2 = s->snap[i].seq;
        if (s1 == s2 && !(s1 & 1))
            goto done;
    }
    /* The writer only writes one buffer at a time: the other one is whole. */
    i = (UBYTE)(s->cur ^ 1);
    memcpy(dst, &s->snap[i].st, sizeof(struct BTPadState));

done:
    io->io_Actual = sizeof(struct BTPadState);
    return BT_OK;
}
