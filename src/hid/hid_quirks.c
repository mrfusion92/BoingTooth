/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

/*
 * P4 - device quirks and gamepad button layouts.
 *
 * - VID/PID table: which pads need special handling and which button order
 *   they use (public descriptions of these pads, checked on real hardware in
 *   F5; unknown pads are guessed from their button count).
 * - DualShock 4 over Bluetooth: the pad starts with the reduced input report
 *   0x01. Reading feature report 0x05 and sending output report 0x11 makes
 *   it send the full report 0x11, which has no entry in its descriptor and is
 *   decoded here by hand (CRC-32 checked), with battery and light bar.
 * - Button usage to BTPAD_B_* mapping per layout.
 */

#include "hid_int.h"
#include "common/libc_min.h"
#include "input/pad.h"
#include "btstack_util.h"
#include "classic/hid_host.h"

#define DS4_REPORT_FULL     0x11
#define DS4_FULL_LEN        79           /* 0xA1 header + 78 bytes             */
#define DS4_CRC_OFFSET      75
#define DS4_OUT_LEN         77           /* output report 0x11 without its ID  */
#define DS4_FEATURE_CALIB   0x05
#define DS4_SETUP_MS        1000

static const struct HidQuirkEntry hid_quirk_table[] = {
    { 0x054C, 0x05C4, HQ_DS4,      PL_DS         },   /* DualShock 4 v1            */
    { 0x054C, 0x09CC, HQ_DS4,      PL_DS         },   /* DualShock 4 v2            */
    { 0x057E, 0x2009, HQ_NINTENDO, PL_SEQUENTIAL },   /* Switch Pro, 8BitDo Switch mode */
    { 0x045E, 0xFFFF, HQ_XBOX_BLE, PL_ANDROID    },   /* Xbox Wireless Controller (BLE) */
    { 0x2DC8, 0xFFFF, HQ_8BITDO,   PL_ANDROID    }    /* 8BitDo D-input / Android  */
};

/* Button usage 1..15 -> bit number of BTPAD_B_*; usages above 15 are generic
   buttons. 0xFF = no button. */
static const UBYTE hid_map_android[15]    = { 0, 1, 18, 2, 3, 19, 4, 5, 6, 7, 8, 9, 12, 10, 11 };
static const UBYTE hid_map_sequential[15] = { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 18 };
static const UBYTE hid_map_ds[15]         = { 2, 0, 1, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 18 };

static void hid_quirk_set_timer(struct HidDev *d, ULONG ms, void (*fn)(btstack_timer_source_t *))
{
    btstack_run_loop_remove_timer(&d->op_timer);
    btstack_run_loop_set_timer_handler(&d->op_timer, fn);
    btstack_run_loop_set_timer_context(&d->op_timer, d);
    btstack_run_loop_set_timer(&d->op_timer, ms);
    btstack_run_loop_add_timer(&d->op_timer);
}

void hid_quirk_identify(struct HidDev *d)
{
    UBYTE i, nb = 0;
    UBYTE quirk = HQ_NONE;
    UBYTE layout;

    for (i = 0; i < d->n_services; i++) {
        if (d->caps[i].n_buttons > nb)
            nb = d->caps[i].n_buttons;
    }
    layout = (nb >= 13) ? PL_ANDROID : PL_SEQUENTIAL;

    if (d->id_known) {
        const struct HidQuirkEntry *e = NULL;
        UWORD n = (UWORD)(sizeof hid_quirk_table / sizeof hid_quirk_table[0]);
        UWORD k;

        for (k = 0; k < n && e == NULL; k++) {
            if (hid_quirk_table[k].vid == d->vid && hid_quirk_table[k].pid == d->pid)
                e = &hid_quirk_table[k];
        }
        for (k = 0; k < n && e == NULL; k++) {
            if (hid_quirk_table[k].vid == d->vid && hid_quirk_table[k].pid == 0xFFFF)
                e = &hid_quirk_table[k];
        }
        if (e != NULL) {
            quirk  = e->quirk;
            layout = e->layout;
        }
    }

    if (quirk == HQ_DS4) {
        /* The full report is not in the descriptor: the device is a pad. */
        d->kinds = HIDK_PAD;
        d->caps[0].kinds = HIDK_PAD;
    }

    /* The user's layout setting wins. */
    if (d->cfg_pad_layout >= BTPADL_ANDROID && d->cfg_pad_layout <= BTPADL_DS)
        layout = (UBYTE)(d->cfg_pad_layout - BTPADL_ANDROID);

    d->quirk  = quirk;
    d->layout = layout;
    BT_LOG(BTLOG_DEBUG, BTMOD_HID, "identify %04x:%04x quirk %u layout %u",
           (unsigned)d->vid, (unsigned)d->pid, (unsigned)quirk, (unsigned)layout);
}

static void hid_quirk_setup_timeout(btstack_timer_source_t *t)
{
    struct HidDev *d = (struct HidDev *)btstack_run_loop_get_timer_context(t);

    if (d->op == HOP_CTRL) {
        BT_LOG(BTLOG_DEBUG, BTMOD_HID, "feature report 0x05 timed out");
        hid_quirk_get_report_done(d, 0xFF);
    }
}

/* Asks a DualShock 4 for its feature report 0x05. FALSE: not asked. */
static BOOL hid_quirk_ds4_ask(struct HidDev *d)
{
    uint8_t st;

    if (d->quirk != HQ_DS4 || d->transport != HID_TR_CLASSIC)
        return FALSE;
    st = hid_host_send_get_report(d->cid, HID_REPORT_TYPE_FEATURE, DS4_FEATURE_CALIB);
    if (st != ERROR_CODE_SUCCESS) {
        BT_LOG(BTLOG_DEBUG, BTMOD_HID, "DS4 get_report refused (0x%02x)", (unsigned)st);
        return FALSE;
    }
    d->op = HOP_CTRL;
    hid_quirk_set_timer(d, DS4_SETUP_MS, hid_quirk_setup_timeout);
    return TRUE;
}

void hid_quirk_setup(struct HidDev *d)
{
    d->state = HDS_SETUP;
    /* While hid_host is busy with its SDP query it takes no control request:
       hid_quirk_late_setup() follows when the query has ended. */
    if (d->sdp_wait || !hid_quirk_ds4_ask(d))
        hid_dev_ready(d);
}

void hid_quirk_late_setup(struct HidDev *d)
{
    if (d->state == HDS_READY && d->op == HOP_IDLE)
        (void)hid_quirk_ds4_ask(d);      /* the reports keep coming meanwhile */
}

void hid_quirk_get_report_done(struct HidDev *d, UBYTE status)
{
    UNUSED(status);                      /* clones may refuse the report: go on */

    if (d->state != HDS_SETUP && d->state != HDS_READY)
        return;
    d->op = HOP_IDLE;
    btstack_run_loop_remove_timer(&d->op_timer);
    hid_dev_ready(d);                    /* nothing to do after hid_quirk_late_setup() */
    if (d->quirk == HQ_DS4)
        hid_out_request(d, HOUT_DS4);
}

static ULONG hid_quirk_hat_dpad(UBYTE hat)
{
    ULONG b = 0;

    if (hat == 7 || hat == 0 || hat == 1) b |= BTPAD_B_UP;
    if (hat == 1 || hat == 2 || hat == 3) b |= BTPAD_B_RIGHT;
    if (hat == 3 || hat == 4 || hat == 5) b |= BTPAD_B_DOWN;
    if (hat == 5 || hat == 6 || hat == 7) b |= BTPAD_B_LEFT;
    return b;
}

static WORD hid_quirk_stick(UBYTE v)
{
    return (WORD)(((LONG)v - 128) * 256);
}

BOOL hid_quirk_input(struct HidDev *d, const UBYTE *rep, UWORD len)
{
    const UBYTE *b;
    ULONG buttons = 0;
    WORD axes[BTPAD_AXES];
    UBYTE hat, status, cap, pct;
    uint32_t crc;

    if (d->quirk != HQ_DS4 || len < 2 || rep[1] != DS4_REPORT_FULL || rep[0] != 0xA1)
        return FALSE;
    if (len != DS4_FULL_LEN)
        return TRUE;                     /* malformed: dropped */

    crc = btstack_crc32_init();
    crc = btstack_crc32_update(crc, rep, DS4_CRC_OFFSET);
    crc = btstack_crc32_finalize(crc);
    if (crc != little_endian_read_32(rep, DS4_CRC_OFFSET)) {
        BT_LOG(BTLOG_DEBUG, BTMOD_HID, "DS4 report with bad CRC dropped");
        return TRUE;
    }

    d->ds4_mode11 = 1;
    if (d->state != HDS_READY || d->pad_slot < 0)
        return TRUE;

    b = rep + 4;                         /* after header, ID and two reserved bytes */

    hat = (UBYTE)(b[4] & 0x0F);
    if (hat > 7)
        hat = BTHAT_CENTER;
    else
        buttons |= hid_quirk_hat_dpad(hat);

    if (b[4] & 0x10) buttons |= BTPAD_B_WEST;     /* Square   */
    if (b[4] & 0x20) buttons |= BTPAD_B_SOUTH;    /* Cross    */
    if (b[4] & 0x40) buttons |= BTPAD_B_EAST;     /* Circle   */
    if (b[4] & 0x80) buttons |= BTPAD_B_NORTH;    /* Triangle */
    if (b[5] & 0x01) buttons |= BTPAD_B_L1;
    if (b[5] & 0x02) buttons |= BTPAD_B_R1;
    if (b[5] & 0x04) buttons |= BTPAD_B_L2;
    if (b[5] & 0x08) buttons |= BTPAD_B_R2;
    if (b[5] & 0x10) buttons |= BTPAD_B_SELECT;   /* Share    */
    if (b[5] & 0x20) buttons |= BTPAD_B_START;    /* Options  */
    if (b[5] & 0x40) buttons |= BTPAD_B_L3;
    if (b[5] & 0x80) buttons |= BTPAD_B_R3;
    if (b[6] & 0x01) buttons |= BTPAD_B_HOME;     /* PS       */
    if (b[6] & 0x02) buttons |= BTPAD_B_MISC;     /* touchpad */

    if (d->dflags & BTDCF_PAD_SWAP_AB) {
        ULONG s = buttons & BTPAD_B_SOUTH;
        ULONG e = buttons & BTPAD_B_EAST;

        buttons &= ~(BTPAD_B_SOUTH | BTPAD_B_EAST);
        if (s) buttons |= BTPAD_B_EAST;
        if (e) buttons |= BTPAD_B_SOUTH;
    }

    axes[BTPAD_AX_LX] = hid_quirk_stick(b[0]);
    axes[BTPAD_AX_LY] = hid_quirk_stick(b[1]);
    axes[BTPAD_AX_RX] = hid_quirk_stick(b[2]);
    axes[BTPAD_AX_RY] = hid_quirk_stick(b[3]);
    axes[BTPAD_AX_LT] = (WORD)((LONG)b[7] * 128);
    axes[BTPAD_AX_RT] = (WORD)((LONG)b[8] * 128);

    status = b[29];
    cap = (UBYTE)(status & 0x0F);
    if (status & 0x10)
        pct = (UBYTE)((cap > 10 ? 10 : cap) * 10);          /* on the cable */
    else
        pct = (UBYTE)((cap * 10 + 5 > 100) ? 100 : cap * 10 + 5);
    d->ds4_battery = pct;

    pad_update(d->pad_slot, buttons, axes, hat, pct);
    hid_battery(d, pct);
    return TRUE;
}

/* Output report 0x11 of the DualShock 4: HID | CRC-32 hardware control, motors
   off, light bar in the colour of the pad slot. 77 bytes without the ID,
   CRC-32 over 0xA2, 0x11 and the first 73 bytes, stored little-endian at the
   end. */
UWORD hid_quirk_build_output(struct HidDev *d, UBYTE *buf, UWORD *report_id)
{
    static const UBYTE colours[4][3] = {
        { 0x00, 0x00, 0x40 },            /* slot 1: blue  */
        { 0x40, 0x00, 0x00 },            /* slot 2: red   */
        { 0x00, 0x40, 0x00 },            /* slot 3: green */
        { 0x40, 0x00, 0x20 }             /* slot 4: pink  */
    };
    static const UBYTE seed[2] = { 0xA2, DS4_REPORT_FULL };
    const UBYTE *c;
    uint32_t crc;
    UBYTE white[3] = { 0x10, 0x10, 0x10 };

    if (d->quirk != HQ_DS4)
        return 0;

    memset(buf, 0, DS4_OUT_LEN);
    buf[0] = 0xC0;                       /* HID | CRC-32 */
    buf[2] = 0x03;                       /* valid: motor + light bar */
    c = (d->pad_slot >= 0 && d->pad_slot < 4) ? colours[(int)d->pad_slot] : white;
    buf[7] = c[0];
    buf[8] = c[1];
    buf[9] = c[2];

    crc = btstack_crc32_init();
    crc = btstack_crc32_update(crc, seed, 2);
    crc = btstack_crc32_update(crc, buf, DS4_OUT_LEN - 4);
    crc = btstack_crc32_finalize(crc);
    little_endian_store_32(buf, DS4_OUT_LEN - 4, crc);

    *report_id = DS4_REPORT_FULL;
    return DS4_OUT_LEN;
}

/* Button usage n (1-based) -> BTPAD_B_* mask, 0 if none. */
ULONG hid_quirk_map_button(const struct HidDev *d, UWORD button)
{
    ULONG mask;
    UBYTE bit;

    if (button < 1 || button > 29)
        return 0;

    if (button <= 15) {
        switch (d->layout) {
        case PL_ANDROID:    bit = hid_map_android[button - 1];    break;
        case PL_DS:         bit = hid_map_ds[button - 1];         break;
        default:            bit = hid_map_sequential[button - 1]; break;
        }
    } else {
        /* generic buttons: EXTRA2.. on Android order, EXTRA1.. otherwise */
        UWORD base = (d->layout == PL_ANDROID) ? 20 : 19;

        bit = (UBYTE)(base + (button - 16));
        if (bit > 31)
            return 0;
    }

    mask = 1UL << bit;
    if (d->dflags & BTDCF_PAD_SWAP_AB) {
        if (mask == BTPAD_B_SOUTH)
            mask = BTPAD_B_EAST;
        else if (mask == BTPAD_B_EAST)
            mask = BTPAD_B_SOUTH;
    }
    return mask;
}
