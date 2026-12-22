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
#define USAGE_MOD_FIRST 0xE0             /* Left Control .. Right GUI */
#define USAGE_MOD_LAST  0xE7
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
    if (d->desc_own) {
        *len = d->known_len;
        return hid_cl_known[d->index];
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

/* Owner token of the report: 1 + service * HID_MAX_RID + index of its ID. */
static UBYTE hr_token(const struct HidCaps *c, UBYTE service, UBYTE rid)
{
    UBYTE i = 0;

    if (c->uses_ids) {
        for (i = 0; i < c->n_rid; i++) {
            if (c->rid[i] == rid)
                break;
        }
        if (i >= c->n_rid)
            i = 0;
    }
    return (UBYTE)(1 + service * HID_MAX_RID + i);
}

/* TRUE if keys can come from more than one report ID. */
static BOOL hr_kbd_multi(const struct HidDev *d, const struct HidCaps *c)
{
    UBYTE i, n = 0;

    if (d->n_services > 1)
        return TRUE;
    if (!c->uses_ids)
        return FALSE;
    for (i = 0; i < c->n_rid; i++) {
        if (c->rid_kind[i] & HIDK_KEYBOARD)
            n++;
    }
    return n > 1;
}

static void hr_pad_finish(struct HidDev *d, UBYTE service)
{
    const struct HidCaps *c = &d->caps[service];
    struct HidPadState *p = &d->pad_st;
    ULONG buttons = p->buttons;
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

    if (axes[BTPAD_AX_LT] > TRIGGER_BUTTON) buttons |= BTPAD_B_L2;
    if (axes[BTPAD_AX_RT] > TRIGGER_BUTTON) buttons |= BTPAD_B_R2;

    if (p->have[HAX_HAT]) {
        LONG h = p->val[HAX_HAT] - c->axis[HAX_HAT].min;

        if (c->axis[HAX_HAT].valid && h >= 0 && h <= 7 &&
            c->axis[HAX_HAT].max - c->axis[HAX_HAT].min == 7) {
            hat = (UBYTE)h;
            if (hat == 7 || hat == 0 || hat == 1) buttons |= BTPAD_B_UP;
            if (hat == 1 || hat == 2 || hat == 3) buttons |= BTPAD_B_RIGHT;
            if (hat == 3 || hat == 4 || hat == 5) buttons |= BTPAD_B_DOWN;
            if (hat == 5 || hat == 6 || hat == 7) buttons |= BTPAD_B_LEFT;
        }
    }

    pad_update(d->pad_slot, buttons, axes, hat, d->ds4_battery);
}

/* ---- entry points ------------------------------------------------------- */

void hid_report_input(struct HidDev *d, UBYTE service, const UBYTE *rep, UWORD len)
{
    const struct HidCaps *c;
    struct HidPadState *ps = &d->pad_st;
    btstack_hid_parser_t parser;
    const UBYTE *desc;
    UWORD dlen, page, usage;
    int32_t value;
    UBYTE kind, token = 0;
    BOOL kbd, mouse, pad, cons, have_cons = FALSE, rollover = FALSE;
    BOOL kbd_seen = FALSE, mouse_seen = FALSE, pad_seen = FALSE, multi = FALSE;
    UBYTE mpressed = 0, mmask = 0, n_cons = 0;
    ULONG ppressed = 0, pmask = 0, bit;
    LONG dx = 0, dy = 0, wheel = 0, pan = 0;
    UWORD cons_now[8];
    UBYTE mine[32];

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

    /* Only what a report carries is updated: a report without fields of a
       kind (a battery report in a pad collection, motion without buttons)
       must not release that kind. Whether a field is present comes from the
       descriptor, not from its value: an all-zero key report is a release. */
    if ((kind & HIDK_KEYBOARD) && d->kbd_slot >= 0) {
        inp_kbd_begin(d->kbd_slot);
        multi = hr_kbd_multi(d, c);
        if (multi) {
            token = hr_token(c, service, c->uses_ids ? rep[0] : 0);
            memset(mine, 0, sizeof mine);
        }
    }

    btstack_hid_parser_init(&parser, desc, dlen, HID_REPORT_TYPE_INPUT, rep, len);
    while (btstack_hid_parser_has_more(&parser)) {
        btstack_hid_parser_get_field(&parser, &page, &usage, &value);

        switch (page) {
        case PAGE_KEYBOARD:
            if (!(kind & HIDK_KEYBOARD) || d->kbd_slot < 0)
                break;
            kbd_seen = TRUE;
            if (usage == USAGE_ROLLOVER && value != 0)
                rollover = TRUE;
            else if (usage >= 0x04 && usage <= USAGE_MOD_LAST && value != 0) {
                if (multi)
                    mine[usage >> 3] |= (UBYTE)(1 << (usage & 7));
                else
                    inp_kbd_usage(d->kbd_slot, usage, TRUE);
            }
            break;

        case PAGE_CONSUMER:
            if (usage == CONSUMER_PAN && mouse) {
                pan = value;
                mouse_seen = TRUE;
            } else if (cons) {
                have_cons = TRUE;
                if (usage != 0 && value != 0 && n_cons < 8)
                    cons_now[n_cons++] = usage;
            }
            break;

        case PAGE_BUTTON:
            if (!(parser.descriptor_usage_item.descriptor_item.item_value & 2)) {
                /* Array field: it lists the buttons that are down (0 = none),
                   so it speaks for all of them. */
                if (pad) {
                    pad_seen = TRUE;
                    pmask = ~0UL;
                } else if (mouse) {
                    mouse_seen = TRUE;
                    mmask = 0x0F;
                }
            }
            if (usage < 1)
                break;
            if (pad) {
                bit = hid_quirk_map_button(d, usage);
                pad_seen = TRUE;
                pmask |= bit;
                if (value != 0)
                    ppressed |= bit;
            } else if (mouse && usage <= 4) {
                mouse_seen = TRUE;
                mmask |= (UBYTE)(1 << (usage - 1));
                if (value != 0)
                    mpressed |= (UBYTE)(1 << (usage - 1));
            }
            break;

        case PAGE_DESKTOP:
            switch (usage) {
            case 0x30: case 0x31:
                if (mouse && !pad) {
                    if (c->axis[usage == 0x30 ? HAX_X : HAX_Y].relative) {
                        mouse_seen = TRUE;
                        if (usage == 0x30) dx = value; else dy = value;
                    }
                } else if (pad) {
                    UBYTE a = (usage == 0x30) ? HAX_X : HAX_Y;
                    ps->val[a] = value;
                    ps->have[a] = 1;
                    pad_seen = TRUE;
                }
                break;
            case 0x32: case 0x33: case 0x34: case 0x35: {
                UBYTE a = (UBYTE)(HAX_Z + (usage - 0x32));
                if (pad) {
                    ps->val[a] = value;
                    ps->have[a] = 1;
                    pad_seen = TRUE;
                }
                break;
            }
            case 0x38:
                if (mouse) {
                    wheel = value;
                    mouse_seen = TRUE;
                }
                break;
            case 0x39:
                if (pad) {
                    ps->val[HAX_HAT] = value;
                    ps->have[HAX_HAT] = 1;
                    pad_seen = TRUE;
                }
                break;
            case 0x90: case 0x91: case 0x92: case 0x93:
                if (pad) {
                    bit = usage == 0x90 ? BTPAD_B_UP : usage == 0x91 ? BTPAD_B_DOWN :
                          usage == 0x92 ? BTPAD_B_RIGHT : BTPAD_B_LEFT;
                    pad_seen = TRUE;
                    pmask |= bit;
                    if (value != 0)
                        ppressed |= bit;
                }
                break;
            default: break;
            }
            break;

        case PAGE_SIMULATION:
            if (pad && usage == 0xC5) {
                ps->val[HAX_BRAKE] = value;
                ps->have[HAX_BRAKE] = 1;
                pad_seen = TRUE;
            } else if (pad && usage == 0xC4) {
                ps->val[HAX_ACCEL] = value;
                ps->have[HAX_ACCEL] = 1;
                pad_seen = TRUE;
            }
            break;

        default:
            break;
        }
    }

    if (kbd_seen) {
        /* ErrorRollOver: the ordinary keys, and their owners, stay as they
           were; the modifiers of the report count. */
        if (rollover)
            inp_kbd_rollover(d->kbd_slot);
        if (multi) {
            UWORD u;

            /* Keys of this report are down and owned by it; its previous keys
               that are gone are up; keys of other report IDs stay down. */
            for (u = rollover ? USAGE_MOD_FIRST : 0x04; u <= USAGE_MOD_LAST; u++) {
                if (mine[u >> 3] & (1 << (u & 7))) {
                    if (d->kbd_owner[u] == 0)
                        d->kbd_owner[u] = token;
                    inp_kbd_usage(d->kbd_slot, u, TRUE);
                } else if (d->kbd_owner[u] == token) {
                    d->kbd_owner[u] = 0;
                } else if (d->kbd_owner[u] != 0) {
                    inp_kbd_usage(d->kbd_slot, u, TRUE);
                }
            }
        }
        inp_kbd_end(d->kbd_slot);
    }
    if (have_cons)
        hr_consumer_apply(d, cons_now, n_cons);
    if (mouse_seen) {
        d->mouse_btn = (UBYTE)((d->mouse_btn & ~mmask) | mpressed);
        inp_mouse_report(d->mouse_slot, d->mouse_btn, dx, dy, wheel, pan);
    }
    if (pad_seen) {
        ps->buttons = (ps->buttons & ~pmask) | ppressed;
        hr_pad_finish(d, service);
    }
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
    memset(d->kbd_owner, 0, sizeof d->kbd_owner);
    d->mouse_btn = 0;
    memset(&d->pad_st, 0, sizeof d->pad_st);
    if (d->mouse_slot >= 0) {
        inp_mouse_close(d->mouse_slot);
        d->mouse_slot = -1;
    }
    if (d->pad_slot >= 0) {
        pad_close(d->pad_slot);
        d->pad_slot = -1;
    }
}
