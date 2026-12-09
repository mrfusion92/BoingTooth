/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

/*
 * P4 - input reports: one pass of BTstack's report parser per report,
 * dispatching the fields to the keyboard, mouse and gamepad sides.
 */

#include "hid_int.h"
#include "common/libc_min.h"
#include "input/inp.h"
#include "input/pad.h"
#include "btstack_hid_parser.h"
#include "classic/hid_host.h"
#include "ble/gatt-service/hids_host.h"

#define PAGE_DESKTOP    0x01
#define PAGE_SIMULATION 0x02
#define PAGE_KEYBOARD   0x07
#define PAGE_BUTTON     0x09
#define PAGE_CONSUMER   0x0C

#define USAGE_ROLLOVER  0x01
#define CONSUMER_PAN    0x238

#define TRIGGER_BUTTON  16384            /* trigger value that counts as L2/R2 */

/* ---- axis scaling ------------------------------------------------------- */

/* Position of v in the range of the axis, 0..65535 (or 0 for a bad range). */
static ULONG hr_pos65535(const struct HidRange *r, LONG v)
{
    LONG span = r->max - r->min;
    ULONG off;

    if (!r->valid || span <= 0)
        return 0;
    if (v < r->min)
        v = r->min;
    if (v > r->max)
        v = r->max;
    off = (ULONG)(v - r->min);
    while (span > 0xFFFF) {              /* 32-bit axes: drop low bits */
        span >>= 1;
        off >>= 1;
    }
    return off * 65535UL / (ULONG)span;
}

static WORD hr_stick(const struct HidRange *r, LONG v)
{
    return (WORD)((LONG)hr_pos65535(r, v) - 32768L);
}

static WORD hr_trigger(const struct HidRange *r, LONG v)
{
    return (WORD)(hr_pos65535(r, v) >> 1);
}

/* ---- per-kind helpers --------------------------------------------------- */

static const UBYTE *hr_descriptor(const struct HidDev *d, UBYTE service, UWORD *len)
{
    if (d->transport == HID_TR_LE) {
        *len = hids_host_descriptor_storage_get_descriptor_len(d->cid, service);
        return hids_host_descriptor_storage_get_descriptor_data(d->cid, service);
    }
    if (d->protocol == HID_PROTOCOL_MODE_BOOT) {
        *len = btstack_hid_get_boot_descriptor_len();
        return btstack_hid_get_boot_descriptor_data();
    }
    *len = hid_descriptor_storage_get_descriptor_len(d->cid);
    return hid_descriptor_storage_get_descriptor_data(d->cid);
}

static void hr_consumer_apply(struct HidDev *d, const UWORD *now, UBYTE n_now)
{
    UBYTE i, j;
    BOOL found;

    if (d->kbd_slot < 0)
        return;
    /* released */
    for (i = 0; i < d->consumer_n; i++) {
        found = FALSE;
        for (j = 0; j < n_now; j++) {
            if (now[j] == d->consumer_down[i]) {
                found = TRUE;
                break;
            }
        }
        if (!found)
            inp_consumer(d->kbd_slot, d->consumer_down[i], FALSE);
    }
    /* pressed */
    for (j = 0; j < n_now; j++) {
        found = FALSE;
        for (i = 0; i < d->consumer_n; i++) {
            if (now[j] == d->consumer_down[i]) {
                found = TRUE;
                break;
            }
        }
        if (!found)
            inp_consumer(d->kbd_slot, now[j], TRUE);
    }
    for (j = 0; j < n_now; j++)
        d->consumer_down[j] = now[j];
    d->consumer_n = n_now;
}

/* The collected values of one pad report. */
struct HrPad {
    ULONG buttons;
    LONG  val[HAX_COUNT];
    UBYTE have[HAX_COUNT];
};

static void hr_pad_finish(struct HidDev *d, UBYTE service, struct HrPad *p)
{
    const struct HidCaps *c = &d->caps[service];
    WORD axes[BTPAD_AXES];
    UBYTE hat = BTHAT_CENTER;
    UBYTE ax_rx, ax_ry, ax_lt, ax_rt;

    memset(axes, 0, sizeof axes);

    if (p->have[HAX_X]) axes[BTPAD_AX_LX] = hr_stick(&c->axis[HAX_X], p->val[HAX_X]);
    if (p->have[HAX_Y]) axes[BTPAD_AX_LY] = hr_stick(&c->axis[HAX_Y], p->val[HAX_Y]);

    if (c->has_zrz) {                    /* X Y Z Rz sticks; triggers Rx/Ry or Brake/Accel */
        ax_rx = HAX_Z;  ax_ry = HAX_RZ;
        ax_lt = c->axis[HAX_BRAKE].valid ? HAX_BRAKE : HAX_RX;
        ax_rt = c->axis[HAX_ACCEL].valid ? HAX_ACCEL : HAX_RY;
    } else {                             /* X Y Rx Ry sticks; triggers Brake/Accel */
        ax_rx = HAX_RX; ax_ry = HAX_RY;
        ax_lt = HAX_BRAKE;
        ax_rt = HAX_ACCEL;
    }
    if (p->have[ax_rx]) axes[BTPAD_AX_RX] = hr_stick(&c->axis[ax_rx], p->val[ax_rx]);
    if (p->have[ax_ry]) axes[BTPAD_AX_RY] = hr_stick(&c->axis[ax_ry], p->val[ax_ry]);
    if (p->have[ax_lt]) axes[BTPAD_AX_LT] = hr_trigger(&c->axis[ax_lt], p->val[ax_lt]);
    if (p->have[ax_rt]) axes[BTPAD_AX_RT] = hr_trigger(&c->axis[ax_rt], p->val[ax_rt]);

    if (axes[BTPAD_AX_LT] > TRIGGER_BUTTON) p->buttons |= BTPAD_B_L2;
    if (axes[BTPAD_AX_RT] > TRIGGER_BUTTON) p->buttons |= BTPAD_B_R2;

    if (p->have[HAX_HAT]) {
        LONG h = p->val[HAX_HAT] - c->axis[HAX_HAT].min;

        if (c->axis[HAX_HAT].valid && h >= 0 && h <= 7 &&
            c->axis[HAX_HAT].max - c->axis[HAX_HAT].min == 7) {
            hat = (UBYTE)h;
            if (hat == 7 || hat == 0 || hat == 1) p->buttons |= BTPAD_B_UP;
            if (hat == 1 || hat == 2 || hat == 3) p->buttons |= BTPAD_B_RIGHT;
            if (hat == 3 || hat == 4 || hat == 5) p->buttons |= BTPAD_B_DOWN;
            if (hat == 5 || hat == 6 || hat == 7) p->buttons |= BTPAD_B_LEFT;
        }
    }

    pad_update(d->pad_slot, p->buttons, axes, hat, d->ds4_battery);
}

/* ---- entry points ------------------------------------------------------- */

void hid_report_input(struct HidDev *d, UBYTE service, const UBYTE *rep, UWORD len)
{
    const struct HidCaps *c;
    btstack_hid_parser_t parser;
    const UBYTE *desc;
    UWORD dlen, page, usage;
    int32_t value;
    UBYTE kind;
    BOOL kbd, mouse, pad, cons, have_cons = FALSE, rollover = FALSE;
    UBYTE mbuttons = 0, n_cons = 0;
    LONG dx = 0, dy = 0, wheel = 0, pan = 0;
    UWORD cons_now[8];
    struct HrPad hp;

    if (service >= d->n_services || len == 0 || d->state != HDS_READY)
        return;
    c = &d->caps[service];
    kind = hid_desc_kind_for_report(c, c->uses_ids ? rep[0] : 0);
    if (kind == 0)
        return;

    kbd   = (kind & (HIDK_KEYBOARD | HIDK_CONSUMER)) != 0 && d->kbd_slot >= 0;
    mouse = (kind & HIDK_MOUSE) != 0 && d->mouse_slot >= 0;
    pad   = (kind & HIDK_PAD) != 0 && d->pad_slot >= 0;
    cons  = kbd && (kind & (HIDK_CONSUMER | HIDK_KEYBOARD)) != 0;
    if (!kbd && !mouse && !pad)
        return;

    desc = hr_descriptor(d, service, &dlen);
    if (desc == NULL || dlen == 0)
        return;

    memset(&hp, 0, sizeof hp);
    if ((kind & HIDK_KEYBOARD) && d->kbd_slot >= 0)
        inp_kbd_begin(d->kbd_slot);

    btstack_hid_parser_init(&parser, desc, dlen, HID_REPORT_TYPE_INPUT, rep, len);
    while (btstack_hid_parser_has_more(&parser)) {
        btstack_hid_parser_get_field(&parser, &page, &usage, &value);

        switch (page) {
        case PAGE_KEYBOARD:
            if (!(kind & HIDK_KEYBOARD) || d->kbd_slot < 0)
                break;
            if (usage == USAGE_ROLLOVER && value != 0)
                rollover = TRUE;
            else if (usage >= 0x04 && usage <= 0xE7 && value != 0)
                inp_kbd_usage(d->kbd_slot, usage, TRUE);
            break;

        case PAGE_CONSUMER:
            if (usage == CONSUMER_PAN && mouse) {
                pan = value;
            } else if (cons) {
                have_cons = TRUE;
                if (usage != 0 && value != 0 && n_cons < 8)
                    cons_now[n_cons++] = usage;
            }
            break;

        case PAGE_BUTTON:
            if (usage < 1 || value == 0)
                break;
            if (pad && !(mouse && !(kind & HIDK_PAD))) {
                hp.buttons |= hid_quirk_map_button(d, usage);
            } else if (mouse && usage <= 4) {
                mbuttons |= (UBYTE)(1 << (usage - 1));
            }
            break;

        case PAGE_DESKTOP:
            switch (usage) {
            case 0x30: case 0x31:
                if (mouse && !pad) {
                    if (c->axis[usage == 0x30 ? HAX_X : HAX_Y].relative) {
                        if (usage == 0x30) dx = value; else dy = value;
                    }
                } else if (pad) {
                    UBYTE a = (usage == 0x30) ? HAX_X : HAX_Y;
                    hp.val[a] = value;
                    hp.have[a] = 1;
                }
                break;
            case 0x32: case 0x33: case 0x34: case 0x35: {
                UBYTE a = (UBYTE)(HAX_Z + (usage - 0x32));
                if (pad) {
                    hp.val[a] = value;
                    hp.have[a] = 1;
                }
                break;
            }
            case 0x38:
                if (mouse)
                    wheel = value;
                break;
            case 0x39:
                if (pad) {
                    hp.val[HAX_HAT] = value;
                    hp.have[HAX_HAT] = 1;
                }
                break;
            case 0x90: if (pad && value) hp.buttons |= BTPAD_B_UP;    break;
            case 0x91: if (pad && value) hp.buttons |= BTPAD_B_DOWN;  break;
            case 0x92: if (pad && value) hp.buttons |= BTPAD_B_RIGHT; break;
            case 0x93: if (pad && value) hp.buttons |= BTPAD_B_LEFT;  break;
            default: break;
            }
            break;

        case PAGE_SIMULATION:
            if (pad && usage == 0xC5) {
                hp.val[HAX_BRAKE] = value;
                hp.have[HAX_BRAKE] = 1;
            } else if (pad && usage == 0xC4) {
                hp.val[HAX_ACCEL] = value;
                hp.have[HAX_ACCEL] = 1;
            }
            break;

        default:
            break;
        }
    }

    if ((kind & HIDK_KEYBOARD) && d->kbd_slot >= 0) {
        if (rollover)
            inp_kbd_rollover(d->kbd_slot);
        inp_kbd_end(d->kbd_slot);
    }
    if (have_cons)
        hr_consumer_apply(d, cons_now, n_cons);
    if (mouse)
        inp_mouse_report(d->mouse_slot, mbuttons, dx, dy, wheel, pan);
    if (pad)
        hr_pad_finish(d, service, &hp);
}

void hid_report_release_all(struct HidDev *d)
{
    UBYTE i;

    if (d->kbd_slot >= 0) {
        for (i = 0; i < d->consumer_n; i++)
            inp_consumer(d->kbd_slot, d->consumer_down[i], FALSE);
        inp_kbd_close(d->kbd_slot);
        d->kbd_slot = -1;
    }
    d->consumer_n = 0;
    if (d->mouse_slot >= 0) {
        inp_mouse_close(d->mouse_slot);
        d->mouse_slot = -1;
    }
    if (d->pad_slot >= 0) {
        pad_close(d->pad_slot);
        d->pad_slot = -1;
    }
}
