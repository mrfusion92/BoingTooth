/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef BT_PAD_H
#define BT_PAD_H

#include <exec/types.h>
#include <devices/boingtooth.h>      /* struct BTPadState, struct BTPadPatch, BTPAD_* */

#include "common/compiler.h"
#include "common/errors.h"

/*
 * P4 - gamepad slots and the lowlevel.library ReadJoyPort() patch.
 *
 * Up to BTPAD_SLOTS pads. The BT task writes a normalised state per slot into
 * a seqlock double buffer; BTCMD_PADREAD (quick-safe) and the ReadJoyPort
 * patch read it without locks, from any context, and call no BTstack or
 * allocating Exec function.
 *
 * Button layout, axes and hat are the public BTPAD_* of devices/boingtooth.h.
 * ps_JoyPort holds the CD32 word that ReadJoyPort() returns for the pad
 * (JP_TYPE_GAMECTLR, red/blue/yellow/green, forward/reverse, play and the
 * four directions; opposite directions cancel).
 */

STATIC_ASSERT(sizeof(struct BTPadState) == 80, btpadstate_size);
STATIC_ASSERT(sizeof(struct BTPadPatch) == 16, btpadpatch_size);

#define PAD_NONE       (-1)              /* no slot */
#define PAD_SLOTS      BTPAD_SLOTS

/* ---- interface used by src/hid/ and P7 --------------------------------- */

/* BT task. Clears the slots and applies cfg_get() (patch, port map, modes);
   installs the patch if bc_PadPatch is set. A missing lowlevel.library is
   not an error here: the patch stays off and dev_post_error() is called. */
BTErr pad_init(void);

/* BT task. Closes every slot and removes the patch, or leaves it as a
   pass-through if it cannot be removed (pad_can_unload() is then FALSE). */
void  pad_shutdown(void);

/* BT task. cfg_get() changed: re-apply patch enable, port map and modes. */
void  pad_config_changed(void);

/* Any context. FALSE while the patch is in lowlevel.library's vector. */
BOOL  pad_can_unload(void);

/*
 * BT task. Takes a slot for a new pad and posts BTEV_PAD_ATTACHED.
 *   addr       6 bytes, display order
 *   vid, pid   0 if unknown
 *   name       device name, ISO-8859-1, may be NULL (copied, 31 chars)
 *   layout     BTPADL_ANDROID / SEQUENTIAL / DS (stored in ps_Layout)
 *   nbuttons   buttons the pad has, for the event
 *   analog     TRUE if it has analog axes (sets BTPSF_ANALOG)
 *   preferred  0..BTPAD_SLOTS-1 wanted slot, or PAD_NONE for the lowest free
 * Returns the slot, or PAD_NONE if every slot is taken.
 */
BYTE  pad_open(const UBYTE addr[6], UWORD vid, UWORD pid, CONST_STRPTR name,
               UBYTE layout, UBYTE nbuttons, BOOL analog, BYTE preferred);

/* BT task. Zeroes the slot's published state (not connected), frees it and
   posts BTEV_PAD_DETACHED. ReadJoyPort() falls back to the native port. */
void  pad_close(BYTE slot);

/*
 * BT task. Publishes a new report: buttons = BTPAD_B_*, axes in BTPAD_AX_*
 * order (sticks -32768..32767, triggers 0..32767), hat 0..7 or BTHAT_CENTER,
 * battery 0..100 or 0xFF. Computes ps_JoyPort and increments ps_Seq.
 */
void  pad_update(BYTE slot, ULONG buttons, const WORD axes[BTPAD_AXES],
                 UBYTE hat, UBYTE battery);

/* BT task. Changes the layout reported in ps_Layout of a slot. */
void  pad_set_layout(BYTE slot, UBYTE layout);

/*
 * BTCMD_PADREAD (DHF_QUICK): iobt_Arg1 = slot, io_Data = struct BTPadState,
 * io_Length >= sizeof(struct BTPadState). Fills it with a consistent
 * snapshot, io_Actual = sizeof(struct BTPadState). An empty slot is not an
 * error: ps_Flags has no BTPSF_CONNECTED. Errors: BTERR_BADPARAM (slot),
 * BTERR_BADLENGTH. Runs in the caller's context, possibly in a task other
 * than the BT task.
 */
LONG  pad_cmd_padread(struct IOBTReq *req);

/* BTCMD_PADPATCH (BT task): iobt_Arg1 = BTPP_GET/BTPP_SET, io_Data = struct
   BTPadPatch (run-time state only, the prefs persist through SETCONFIG).
   Errors: BTERR_BADLENGTH, BTERR_BADPARAM, BTERR_OPENFAIL (no lowlevel). */
LONG  pad_cmd_padpatch(struct IOBTReq *req);

/* ---- internal to src/input/ (pad_state.c, pad_jport.c) ------------------ */

struct PadSnap {
    volatile ULONG   seq;                /* odd while being written          */
    struct BTPadState st;
};

struct PadSlot {
    UBYTE            used;
    UBYTE            pad0;
    struct PadSnap   snap[2];
    volatile UBYTE   cur;                /* index of the last complete snap  */
    UBYTE            pad1;
    struct BTPadState work;              /* BT task's working copy           */
};

extern struct PadSlot pad_slots[PAD_SLOTS];

/* Port map seen by the patch. slot[port] = slot 0..3 or -1 (byte reads/writes
   only, so the patch always sees a consistent byte per port). */
struct PadPortMap {
    volatile BYTE    slot[4];
    volatile UBYTE   mode[4];            /* BTPP_MERGE / BTPP_REPLACE        */
};

extern struct PadPortMap pad_map;

/* pad_state.c: recomputes ps_Port of every connected slot from pad_map and
   publishes them; posts BTEV_PAD_ATTACHED for slots whose port changed. */
void  pad_ports_changed(void);

/* pad_jport.c (BT task) */
BTErr pad_jp_install(void);              /* BTERR_OPENFAIL: no lowlevel V40  */
void  pad_jp_remove(void);               /* may leave a pass-through         */
void  pad_jp_apply(const struct BTPadPatch *pp);   /* map + modes + enable   */
void  pad_jp_get(struct BTPadPatch *pp); /* fills slots, modes, Installed, Stuck */
BOOL  pad_jp_installed(void);
BOOL  pad_jp_stuck(void);

#endif /* BT_PAD_H */
