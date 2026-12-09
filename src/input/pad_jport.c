/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

/*
 * P4 - lowlevel.library ReadJoyPort() patch.
 *
 * A SetFunction() patch of LVO -30. Ports 2 and 3 have no native hardware;
 * ports 0 and 1 are merged with the native result (OR) or replaced. When no
 * BT pad is mapped to a port, or the mapped pad is not connected, the
 * original function is called with the same arguments and its result is
 * returned unchanged, so native joysticks, CD32 pads and mice keep working.
 *
 * The patch runs in the caller's context (task or interrupt): it reads the
 * published pad snapshot and the port map, uses no global data base, calls no
 * Exec function and takes no lock. Removal uses an in-flight counter; if
 * somebody patched on top of us the patch stays in the chain as a
 * pass-through and the device refuses to be expunged (pad_can_unload()).
 */

#include <exec/types.h>
#include <exec/libraries.h>
#include <proto/exec.h>
#include <proto/dos.h>

#include "common/compiler.h"
#include "common/libc_min.h"
#include "common/log.h"
#include "device/dispatch.h"
#include "input/pad.h"

#define JP_LVO_READJOYPORT   (-30)

/* libraries/lowlevel.h */
#define JP_TYPE_MASK         0xF0000000UL
#define JP_TYPE_GAMECTLR     0x10000000UL
#define JP_TYPE_MOUSE        0x20000000UL
#define JP_BUTTON_MASK       0x00FE0000UL   /* JPF_BUTTON_* bits 17..23 */
#define JP_DIRECTION_MASK    0x0000000FUL

#define JP_REMOVE_WAIT_TICKS 100

static struct Library  *LowLevelBase;
static APTR             jp_old;              /* the function we replaced        */
static volatile UBYTE   jp_enabled;
static volatile ULONG   jp_users;            /* callers currently in the patch  */
static UBYTE            jp_installed;        /* our code may be in the vector   */
static UBYTE            jp_stuck;            /* could not be taken out          */

/* One instruction, so an interrupt cannot split it. */
static inline void jp_inc(volatile ULONG *p)
{
    __asm volatile ("addq.l #1,%0" : "+m" (*p) : : "cc");
}

static inline void jp_dec(volatile ULONG *p)
{
    __asm volatile ("subq.l #1,%0" : "+m" (*p) : : "cc");
}

/* Calls the original ReadJoyPort(): D0 = port, A6 = library, result in D0. */
static inline ULONG jp_call_old(ULONG port, struct Library *lib)
{
    register ULONG d0 __asm("d0") = port;
    register APTR  a0 __asm("a0") = jp_old;
    register struct Library *a6 __asm("a6") = lib;

    __asm volatile ("jsr (%%a0)"
                    : "+r" (d0), "+r" (a0)
                    : "r" (a6)
                    : "d1", "a1", "cc", "memory");
    return d0;
}

/* The patch. Registers: D0 = port, A6 = lowlevel.library base. */
static ULONG pad_jp_patch(REGARG(ULONG port, "d0"), REGARG(struct Library *lib, "a6"))
{
    ULONG r, w, n;
    BYTE  slot;
    UBYTE cur;

    jp_inc(&jp_users);

    if (!jp_enabled || port > 3) {
        r = jp_call_old(port, lib);
    } else {
        slot = pad_map.slot[port];
        w = 0;
        if (slot >= 0 && slot < PAD_SLOTS) {
            cur = pad_slots[slot].cur;
            w = *(volatile ULONG *)&pad_slots[slot].snap[cur].st.ps_JoyPort;
        }
        if (w == 0) {
            r = jp_call_old(port, lib);                 /* no BT pad there: native */
        } else if (port >= 2 || pad_map.mode[port] == BTPP_REPLACE) {
            r = w;
        } else {
            n = jp_call_old(port, lib);                 /* merge with the native port */
            if ((n & JP_TYPE_MASK) == JP_TYPE_MOUSE)
                r = w;                                  /* mouse counters cannot be merged */
            else
                r = JP_TYPE_GAMECTLR | (n & (JP_BUTTON_MASK | JP_DIRECTION_MASK)) |
                    (w & ~JP_TYPE_MASK);
        }
    }

    jp_dec(&jp_users);
    return r;
}

/* ---- install / remove ---------------------------------------------------- */

BTErr pad_jp_install(void)
{
    if (jp_installed) {
        jp_enabled = 1;                  /* in the chain already (maybe stuck) */
        return BT_OK;
    }

    LowLevelBase = OpenLibrary((CONST_STRPTR)"lowlevel.library", 40);
    if (LowLevelBase == NULL)
        return BTERR_OPENFAIL;

    jp_enabled = 1;
    Forbid();
    jp_old = SetFunction(LowLevelBase, JP_LVO_READJOYPORT, (APTR)pad_jp_patch);
    Permit();
    jp_installed = 1;
    BT_LOG(BTLOG_INFO, BTMOD_PAD, "ReadJoyPort patch installed");
    return BT_OK;
}

void pad_jp_remove(void)
{
    APTR cur;
    UWORD waited;

    if (!jp_installed)
        return;

    jp_enabled = 0;                      /* from now on a pure pass-through */
    if (jp_stuck)
        return;

    Forbid();
    cur = SetFunction(LowLevelBase, JP_LVO_READJOYPORT, jp_old);
    if (cur != (APTR)pad_jp_patch) {
        /* Somebody patched on top of us and calls our address as their
           "old" function: put their patch back and stay in the chain. */
        SetFunction(LowLevelBase, JP_LVO_READJOYPORT, cur);
        jp_stuck = 1;
    }
    Permit();

    if (jp_stuck) {
        BT_LOG(BTLOG_WARN, BTMOD_PAD, "ReadJoyPort patch is covered by another patch: staying as pass-through");
        return;
    }

    for (waited = 0; jp_users != 0 && waited < JP_REMOVE_WAIT_TICKS; waited++)
        Delay(1);
    if (jp_users != 0) {
        /* A caller is still inside our code: the segment must stay. */
        jp_stuck = 1;
        BT_LOG(BTLOG_WARN, BTMOD_PAD, "ReadJoyPort patch still in use after removal");
        return;
    }

    CloseLibrary(LowLevelBase);
    LowLevelBase = NULL;
    jp_old = NULL;
    jp_installed = 0;
    BT_LOG(BTLOG_INFO, BTMOD_PAD, "ReadJoyPort patch removed");
}

BOOL pad_jp_installed(void)
{
    return (jp_installed && jp_enabled) ? TRUE : FALSE;
}

BOOL pad_jp_stuck(void)
{
    return jp_stuck ? TRUE : FALSE;
}

/* Map, modes and enable. The patch sees one consistent byte per port. */
void pad_jp_apply(const struct BTPadPatch *pp)
{
    BYTE  slot_of_port[4];
    BYTE  p;
    UWORD i;

    for (p = 0; p < 4; p++)
        slot_of_port[(int)p] = -1;
    for (i = 0; i < BTPAD_SLOTS; i++) {
        p = pp->pp_SlotPort[i];
        if (p >= 0 && p < 4 && slot_of_port[(int)p] < 0)
            slot_of_port[(int)p] = (BYTE)i;
    }
    for (p = 0; p < 4; p++) {
        pad_map.mode[(int)p] = pp->pp_PortMode[(int)p] ? BTPP_REPLACE : BTPP_MERGE;
        pad_map.slot[(int)p] = slot_of_port[(int)p];
    }

    if (pp->pp_Enable) {
        if (pad_jp_install() != BT_OK)
            BT_LOG(BTLOG_WARN, BTMOD_PAD, "lowlevel.library V40 not available: no ReadJoyPort patch");
    } else {
        pad_jp_remove();
    }
    pad_ports_changed();
}

void pad_jp_get(struct BTPadPatch *pp)
{
    UWORD i;
    BYTE  p;

    memset(pp, 0, sizeof *pp);
    pp->pp_Action = BTPP_GET;
    pp->pp_Enable = jp_enabled ? 1 : 0;
    for (i = 0; i < BTPAD_SLOTS; i++) {
        pp->pp_SlotPort[i] = -1;
        for (p = 0; p < 4; p++) {
            if (pad_map.slot[(int)p] == (BYTE)i) {
                pp->pp_SlotPort[i] = p;
                break;
            }
        }
    }
    for (p = 0; p < 4; p++)
        pp->pp_PortMode[(int)p] = pad_map.mode[(int)p];
    pp->pp_Installed = pad_jp_installed() ? 1 : 0;
    pp->pp_Stuck     = jp_stuck ? 1 : 0;
}

/* BTCMD_PADPATCH, BT task. */
LONG pad_cmd_padpatch(struct IOBTReq *req)
{
    struct IOStdReq *io = &req->iobt_Req;
    struct BTPadPatch *pp = (struct BTPadPatch *)io->io_Data;
    struct BTPadPatch in;
    BYTE  seen[4];
    UWORD i;

    if (pp == NULL || io->io_Length < sizeof(struct BTPadPatch))
        return BTERR_BADLENGTH;

    if (req->iobt_Arg1 == BTPP_GET) {
        pad_jp_get(pp);
        io->io_Actual = sizeof(struct BTPadPatch);
        return BT_OK;
    }
    if (req->iobt_Arg1 != BTPP_SET)
        return BTERR_BADPARAM;

    in = *pp;
    if (in.pp_Enable > 1)
        return BTERR_BADPARAM;
    for (i = 0; i < 4; i++) {
        seen[i] = 0;
        if (in.pp_PortMode[i] > BTPP_REPLACE)
            return BTERR_BADPARAM;
    }
    for (i = 0; i < BTPAD_SLOTS; i++) {
        BYTE p = in.pp_SlotPort[i];

        if (p == -1)
            continue;
        if (p < 0 || p > 3 || seen[(int)p])
            return BTERR_BADPARAM;       /* bad port, or two slots on one port */
        seen[(int)p] = 1;
    }

    pad_jp_apply(&in);
    pad_jp_get(pp);                      /* fill back the state now in force */
    io->io_Actual = sizeof(struct BTPadPatch);

    if (in.pp_Enable && !pad_jp_installed())
        return BTERR_OPENFAIL;           /* no lowlevel.library V40 */
    return BT_OK;
}
