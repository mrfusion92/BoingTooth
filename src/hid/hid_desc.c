/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

/*
 * P4 - HID report descriptor analysis.
 *
 * One walk over the descriptor with BTstack's item iterator. It records which
 * application collections the device has (keyboard, mouse, pad, consumer
 * control), which report IDs carry input for them, the logical range of the
 * axes and the hat, the number of buttons of a pad and the position of the
 * Caps Lock LED in an output report. Reports are decoded later with
 * btstack_hid_parser, which does its own descriptor walk per report.
 */

#include "hid_int.h"
#include "common/libc_min.h"
#include "btstack_hid_parser.h"

#define HD_PUSH_DEPTH   4
#define HD_MAX_USAGES   16
#define HD_MAX_FIELDS   64               /* report count looked at per item     */

#define PAGE_DESKTOP    0x01
#define PAGE_SIMULATION 0x02
#define PAGE_KEYBOARD   0x07
#define PAGE_LED        0x08
#define PAGE_BUTTON     0x09
#define PAGE_CONSUMER   0x0C

/* Main item flag bits (item value) */
#define MAIN_CONSTANT   0x01
#define MAIN_VARIABLE   0x02
#define MAIN_RELATIVE   0x04

struct HdGlobal {
    UWORD page;
    LONG  lmin, lmax;
    UBYTE lmax_size;                     /* data size of the Logical Maximum item */
    UWORD rsize, rcount;
    UWORD rid;                           /* HID_REPORT_ID_UNDEFINED when none     */
};

struct HdState {
    struct HdGlobal g;
    struct HdGlobal stack[HD_PUSH_DEPTH];
    UBYTE sp;

    /* local items, cleared after each main item */
    UWORD upage[HD_MAX_USAGES];
    UWORD uid[HD_MAX_USAGES];
    UBYTE nu;
    UWORD min_page, min_id, max_page, max_id;
    UBYTE have_min, have_max;

    UBYTE depth;                         /* collection depth                       */
    UBYTE app_kind;                      /* HIDK_* of the open application collection */
    UBYTE noid_kinds;                    /* kinds of collections whose reports have no ID */

    UBYTE out_id[HID_MAX_RID];           /* report IDs that have output items   */
    UWORD out_bits[HID_MAX_RID];         /* output bits so far, per such ID     */
    UBYTE n_out;
    UWORD out_bits_noid;                 /* output bits so far without a report ID */
};

/* Splits the value of a usage item into page and id (32-bit items carry the
   page in their upper half). */
static void hd_split(const hid_descriptor_item_t *it, UWORD gpage, UWORD *page, UWORD *id)
{
    ULONG v = (ULONG)it->item_value;

    if (it->data_size > 2) {
        *page = (UWORD)(v >> 16);
        *id   = (UWORD)(v & 0xFFFF);
    } else {
        *page = gpage;
        *id   = (UWORD)v;
    }
}

static UBYTE hd_kind_of(UWORD page, UWORD id)
{
    if (page == PAGE_DESKTOP) {
        switch (id) {
        case 0x01: case 0x02:
            return HIDK_MOUSE;
        case 0x04: case 0x05: case 0x08:
            return HIDK_PAD;
        case 0x06: case 0x07:
            return HIDK_KEYBOARD;
        default:
            return 0;
        }
    }
    if (page == PAGE_CONSUMER && id == 0x01)
        return HIDK_CONSUMER;
    return 0;
}

static LONG hd_lmax(const struct HdGlobal *g)
{
    LONG max = g->lmax;

    /* A common descriptor bug: 0x25 0xFF is read as -1 by the parser. When the
       maximum is below the minimum and the item was 1 or 2 bytes, it was
       meant unsigned. */
    if (max < g->lmin && (g->lmax_size == 1 || g->lmax_size == 2))
        max += (LONG)1 << (8 * g->lmax_size);
    return max;
}

/* Index of a report ID in caps->rid[]; adds it when there is room. */
static int hd_rid_index(struct HidCaps *caps, UWORD rid)
{
    UBYTE i;

    for (i = 0; i < caps->n_rid; i++) {
        if (caps->rid[i] == (UBYTE)rid)
            return i;
    }
    if (caps->n_rid >= HID_MAX_RID) {
        BT_LOG(BTLOG_DEBUG, BTMOD_HID, "more than %d input report IDs: 0x%02x ignored",
               HID_MAX_RID, (unsigned)rid);
        return -1;
    }
    caps->rid[caps->n_rid] = (UBYTE)rid;
    caps->rid_kind[caps->n_rid] = 0;
    return caps->n_rid++;
}

/* Usage (page, id) of field i of the current main item; FALSE when the item
   names no usage for it. */
static BOOL hd_field_usage(const struct HdState *s, UWORD i, UWORD *page, UWORD *id)
{
    if (s->nu > 0) {
        UWORD k = (i < s->nu) ? i : (UWORD)(s->nu - 1);
        *page = s->upage[k];
        *id   = s->uid[k];
        return TRUE;
    }
    if (s->have_min && s->have_max) {
        ULONG v = (ULONG)s->min_id + i;

        if (v > s->max_id)
            v = s->max_id;
        *page = s->min_page;
        *id   = (UWORD)v;
        return TRUE;
    }
    return FALSE;
}

static void hd_set_range(struct HidCaps *caps, UBYTE axis, const struct HdState *s, ULONG value)
{
    struct HidRange *r = &caps->axis[axis];

    if (r->valid)
        return;
    r->min      = s->g.lmin;
    r->max      = hd_lmax(&s->g);
    r->valid    = 1;
    r->relative = (value & MAIN_RELATIVE) ? 1 : 0;
    r->size     = (UBYTE)s->g.rsize;
}

static void hd_input(struct HidCaps *caps, struct HdState *s, ULONG value)
{
    UWORD n, i, page, id;
    UBYTE kind = s->app_kind;

    if (value & MAIN_CONSTANT)
        return;

    /* Register the report ID and the kind of the collection that owns it. */
    if (s->g.rid != HID_REPORT_ID_UNDEFINED) {
        int idx = hd_rid_index(caps, s->g.rid);

        if (idx >= 0)
            caps->rid_kind[idx] |= kind;
    } else {
        s->noid_kinds |= kind;
    }

    if (!(kind & (HIDK_PAD | HIDK_MOUSE)) || !(value & MAIN_VARIABLE))
        return;

    n = s->g.rcount;
    if (n > HD_MAX_FIELDS)
        n = HD_MAX_FIELDS;
    for (i = 0; i < n; i++) {
        if (!hd_field_usage(s, i, &page, &id))
            break;

        if (page == PAGE_DESKTOP) {
            switch (id) {
            case 0x30: hd_set_range(caps, HAX_X,   s, value); break;
            case 0x31: hd_set_range(caps, HAX_Y,   s, value); break;
            case 0x32: if (kind & HIDK_PAD) hd_set_range(caps, HAX_Z,  s, value); break;
            case 0x33: if (kind & HIDK_PAD) hd_set_range(caps, HAX_RX, s, value); break;
            case 0x34: if (kind & HIDK_PAD) hd_set_range(caps, HAX_RY, s, value); break;
            case 0x35: if (kind & HIDK_PAD) hd_set_range(caps, HAX_RZ, s, value); break;
            case 0x39: if (kind & HIDK_PAD) hd_set_range(caps, HAX_HAT, s, value); break;
            case 0x38: if (kind & HIDK_MOUSE) hd_set_range(caps, HAX_WHEEL, s, value); break;
            default: break;
            }
        } else if (page == PAGE_SIMULATION && (kind & HIDK_PAD)) {
            if (id == 0xC5)
                hd_set_range(caps, HAX_BRAKE, s, value);
            else if (id == 0xC4)
                hd_set_range(caps, HAX_ACCEL, s, value);
        } else if (page == PAGE_CONSUMER && (kind & HIDK_MOUSE) && id == 0x238) {
            hd_set_range(caps, HAX_PAN, s, value);
        } else if (page == PAGE_BUTTON && (kind & HIDK_PAD)) {
            if (id > caps->n_buttons)
                caps->n_buttons = (id > 255) ? 255 : (UBYTE)id;
        }
    }
}

/* Bit position where the next output item of the current report ID starts,
   and the running total updated. FALSE when too many output IDs are used. */
static BOOL hd_out_advance(struct HdState *s, UWORD *start)
{
    UWORD bits = (UWORD)(s->g.rsize * s->g.rcount);
    UBYTE i;

    if (s->g.rid == HID_REPORT_ID_UNDEFINED) {
        *start = s->out_bits_noid;
        s->out_bits_noid = (UWORD)(*start + bits);
        return TRUE;
    }
    for (i = 0; i < s->n_out; i++) {
        if (s->out_id[i] == (UBYTE)s->g.rid)
            break;
    }
    if (i == s->n_out) {
        if (s->n_out >= HID_MAX_RID)
            return FALSE;
        s->out_id[i] = (UBYTE)s->g.rid;
        s->out_bits[i] = 0;
        s->n_out++;
    }
    *start = s->out_bits[i];
    s->out_bits[i] = (UWORD)(*start + bits);
    return TRUE;
}

static void hd_output(struct HidCaps *caps, struct HdState *s, ULONG value, const UBYTE *desc, UWORD len)
{
    UWORD n, i, page, id, start;

    if (!hd_out_advance(s, &start))
        return;
    if ((value & MAIN_CONSTANT) || caps->led_valid || s->g.rsize != 1)
        return;

    n = s->g.rcount;
    if (n > HD_MAX_FIELDS)
        n = HD_MAX_FIELDS;
    for (i = 0; i < n; i++) {
        int size;

        if (!hd_field_usage(s, i, &page, &id))
            break;
        if (page != PAGE_LED || id != HID_USAGE_LED_CAPS_LOCK)
            continue;
        if (start + i > 255)
            return;

        caps->led_valid = 1;
        caps->led_bit   = (UBYTE)(start + i);     /* bit inside the report, after the ID */
        caps->led_rid   = s->g.rid;
        size = btstack_hid_get_report_size_for_id(s->g.rid, HID_REPORT_TYPE_OUTPUT, desc, len);
        caps->led_len   = (size > 0) ? (UWORD)size : (UWORD)((caps->led_bit >> 3) + 1);
        return;
    }
}

BTErr hid_desc_analyse(const UBYTE *desc, UWORD len, struct HidCaps *caps)
{
    btstack_hid_descriptor_iterator_t it;
    struct HdState st;
    struct HdState *s = &st;
    UBYTE all_kinds = 0;

    memset(caps, 0, sizeof *caps);
    memset(s, 0, sizeof *s);
    caps->led_rid = HID_REPORT_ID_UNDEFINED;
    s->g.rid = HID_REPORT_ID_UNDEFINED;

    btstack_hid_descriptor_iterator_init(&it, desc, len);
    while (btstack_hid_descriptor_iterator_has_more(&it)) {
        const hid_descriptor_item_t *item = btstack_hid_descriptor_iterator_get_item(&it);

        switch (item->item_type) {
        case Global:
            switch (item->item_tag) {
            case UsagePage:     s->g.page = (UWORD)item->item_value; break;
            case LogicalMinimum: s->g.lmin = item->item_value; break;
            case LogicalMaximum:
                s->g.lmax = item->item_value;
                s->g.lmax_size = item->data_size;
                break;
            case ReportSize:    s->g.rsize = (UWORD)item->item_value; break;
            case ReportCount:   s->g.rcount = (UWORD)item->item_value; break;
            case ReportID:      s->g.rid = (UWORD)(item->item_value & 0xFF); break;
            case Push:
                if (s->sp < HD_PUSH_DEPTH)
                    s->stack[s->sp++] = s->g;
                break;
            case Pop:
                if (s->sp > 0)
                    s->g = s->stack[--s->sp];
                break;
            default:
                break;
            }
            break;

        case Local:
            switch (item->item_tag) {
            case Usage:
                if (s->nu < HD_MAX_USAGES) {
                    hd_split(item, s->g.page, &s->upage[s->nu], &s->uid[s->nu]);
                    s->nu++;
                }
                break;
            case UsageMinimum:
                hd_split(item, s->g.page, &s->min_page, &s->min_id);
                s->have_min = 1;
                break;
            case UsageMaximum:
                hd_split(item, s->g.page, &s->max_page, &s->max_id);
                s->have_max = 1;
                break;
            default:
                break;
            }
            break;

        case Main:
            switch (item->item_tag) {
            case Coll:
                if (s->depth == 0 && item->item_value == 0x01 && s->nu > 0) {
                    s->app_kind = hd_kind_of(s->upage[0], s->uid[0]);
                    all_kinds |= s->app_kind;
                    /* A report ID given before the collection belongs to it. */
                    if (s->g.rid != HID_REPORT_ID_UNDEFINED) {
                        int idx = hd_rid_index(caps, s->g.rid);

                        if (idx >= 0)
                            caps->rid_kind[idx] |= s->app_kind;
                    }
                }
                if (s->depth < 255)
                    s->depth++;
                break;
            case EndColl:
                if (s->depth > 0)
                    s->depth--;
                if (s->depth == 0)
                    s->app_kind = 0;
                break;
            case Input:
                hd_input(caps, s, (ULONG)item->item_value);
                break;
            case Output:
                hd_output(caps, s, (ULONG)item->item_value, desc, len);
                break;
            default:
                break;
            }
            /* Local items do not survive a main item. */
            s->nu = 0;
            s->have_min = 0;
            s->have_max = 0;
            break;

        default:
            break;
        }
    }

    if (!btstack_hid_descriptor_iterator_valid(&it))
        return BTERR_UNSUPPORTED;

    caps->uses_ids   = btstack_hid_report_id_declared(desc, len) ? 1 : 0;
    caps->nokey_kind = s->noid_kinds;
    caps->kinds      = all_kinds;
    caps->has_zrz    = (caps->axis[HAX_Z].valid && caps->axis[HAX_RZ].valid) ? 1 : 0;

    if (caps->kinds == 0)
        return BTERR_UNSUPPORTED;
    return BT_OK;
}

UBYTE hid_desc_kind_for_report(const struct HidCaps *caps, UWORD report_id)
{
    UBYTE i;

    if (!caps->uses_ids)
        return caps->nokey_kind;
    for (i = 0; i < caps->n_rid; i++) {
        if (caps->rid[i] == (UBYTE)report_id)
            return caps->rid_kind[i];
    }
    return 0;
}
