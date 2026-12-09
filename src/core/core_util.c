/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#include "btstack_config.h"
#include "core_int.h"
#include "btstack_util.h"
#include "btstack_event.h"

/*
 * core_util.c: address helpers, UTF-8 / Latin-1, timers, event building,
 * HCI status mapping, PRNG, device kind.
 */

/* ---- addresses --------------------------------------------------------- */

static BOOL addr_public_kind(UBYTE t)
{
    return t == BD_ADDR_TYPE_ACL || t == BD_ADDR_TYPE_SCO ||
           t == BD_ADDR_TYPE_LE_PUBLIC || t == BD_ADDR_TYPE_LE_PUBLIC_IDENTITY;
}

BOOL core_addr_same(const bd_addr_t a, UBYTE ta, const bd_addr_t b, UBYTE tb)
{
    if (memcmp(a, b, 6) != 0)
        return FALSE;
    return addr_public_kind(ta) == addr_public_kind(tb);
}

UBYTE core_addr_bd_type(UBYTE api_type)
{
    switch (api_type) {
    case BTADDR_CLASSIC:   return BD_ADDR_TYPE_ACL;
    case BTADDR_LE_PUBLIC: return BD_ADDR_TYPE_LE_PUBLIC;
    case BTADDR_LE_RANDOM: return BD_ADDR_TYPE_LE_RANDOM;
    default:               return BD_ADDR_TYPE_UNKNOWN;
    }
}

UBYTE core_addr_api_type(UBYTE bd_type)
{
    switch (bd_type) {
    case BD_ADDR_TYPE_LE_PUBLIC:
    case BD_ADDR_TYPE_LE_PUBLIC_IDENTITY:
        return BTADDR_LE_PUBLIC;
    case BD_ADDR_TYPE_LE_RANDOM:
    case BD_ADDR_TYPE_LE_RANDOM_IDENTITY:
        return BTADDR_LE_RANDOM;
    default:
        return BTADDR_CLASSIC;
    }
}

BOOL core_addr_is_zero(const UBYTE a[6])
{
    UBYTE i;
    for (i = 0; i < 6; i++)
        if (a[i])
            return FALSE;
    return TRUE;
}

UBYTE core_transport_of(UBYTE bd_type)
{
    return (bd_type == BD_ADDR_TYPE_ACL || bd_type == BD_ADDR_TYPE_SCO)
           ? CORE_TRANSPORT_CLASSIC : CORE_TRANSPORT_LE;
}

/* ---- UTF-8 <-> Latin-1 -------------------------------------------------- */

ULONG core_utf8_to_latin1(char *dst, ULONG dstsize, const char *src, ULONG srclen)
{
    ULONG i = 0, o = 0;

    if (dstsize == 0)
        return 0;
    while (i < srclen && src[i] && o + 1 < dstsize) {
        UBYTE c = (UBYTE)src[i];
        ULONG cp;
        ULONG need;

        if (c < 0x80) {
            cp = c; need = 0;
        } else if ((c & 0xE0) == 0xC0) {
            cp = c & 0x1F; need = 1;
        } else if ((c & 0xF0) == 0xE0) {
            cp = c & 0x0F; need = 2;
        } else if ((c & 0xF8) == 0xF0) {
            cp = c & 0x07; need = 3;
        } else {
            dst[o++] = '?';
            i++;
            continue;
        }
        i++;
        if (need) {
            ULONG k;
            BOOL ok = TRUE;
            for (k = 0; k < need; k++) {
                if (i >= srclen || ((UBYTE)src[i] & 0xC0) != 0x80) {
                    ok = FALSE;
                    break;
                }
                cp = (cp << 6) | ((UBYTE)src[i] & 0x3F);
                i++;
            }
            if (!ok) {
                dst[o++] = '?';
                continue;
            }
        }
        dst[o++] = (cp <= 0xFF) ? (char)cp : '?';
    }
    dst[o] = 0;
    return o;
}

ULONG core_latin1_to_utf8(char *dst, ULONG dstsize, const char *src)
{
    ULONG o = 0;

    if (dstsize == 0)
        return 0;
    while (*src) {
        UBYTE c = (UBYTE)*src;
        if (c < 0x80) {
            if (o + 1 >= dstsize)
                break;
            dst[o++] = (char)c;
        } else {
            if (o + 2 >= dstsize)
                break;
            dst[o++] = (char)(0xC0 | (c >> 6));
            dst[o++] = (char)(0x80 | (c & 0x3F));
        }
        src++;
    }
    dst[o] = 0;
    return o;
}

/* ---- timers ------------------------------------------------------------- */

void core_timer_start(btstack_timer_source_t *t, ULONG ms,
                      void (*fn)(btstack_timer_source_t *), void *ctx)
{
    btstack_run_loop_remove_timer(t);
    btstack_run_loop_set_timer_handler(t, fn);
    btstack_run_loop_set_timer_context(t, ctx);
    btstack_run_loop_set_timer(t, ms);
    btstack_run_loop_add_timer(t);
}

void core_timer_stop(btstack_timer_source_t *t)
{
    btstack_run_loop_remove_timer(t);
}

ULONG core_now_ms(void)
{
    return btstack_run_loop_get_time_ms();
}

/* ---- events -------------------------------------------------------------- */

void core_event_init(struct BTEvent *ev, UWORD type, const bd_addr_t a, UBYTE bd_type, hci_con_handle_t handle)
{
    dev_event_init(ev, type);
    if (a)
        dev_event_addr(ev, a, core_addr_api_type(bd_type));
    if (handle != HCI_CON_HANDLE_INVALID)
        ev->be_Handle = handle;
}

void core_post(const struct BTEvent *ev)
{
    dev_post_event(ev);
}

/* ---- HCI status -> BTErr ------------------------------------------------- */

BTErr core_err_from_hci(UBYTE status)
{
    switch (status) {
    case 0x00: return BT_OK;
    case 0x02: return BTERR_NOTCONNECTED;
    case 0x04: case 0x08: case 0x10: case 0x22:
        return BTERR_TIMEOUT;
    case 0x05: return BTERR_AUTHFAIL;
    case 0x06: return BTERR_NOTPAIRED;
    case 0x07: case 0x0D:
        return BTERR_NOMEM;
    case 0x09: return BTERR_LIMIT;
    case 0x0C: return BTERR_BUSY;
    case 0x0E: case 0x0F: case 0x18:
        return BTERR_REJECTED;
    case 0x11: case 0x1A:
        return BTERR_UNSUPPORTED;
    case 0x12: return BTERR_BADPARAM;
    case 0x13: case 0x14: case 0x15: case 0x16:
        return BTERR_NOTCONNECTED;
    case 0x25: case 0x2F:
        return BTERR_AUTHFAIL;
    default:
        break;
    }
    if (status == BTSTACK_MEMORY_ALLOC_FAILED)
        return BTERR_NOMEM;
    return BTERR_HCI(status);
}

/* ---- misc ----------------------------------------------------------------- */

ULONG core_prng(ULONG modulo)
{
    static ULONG state;
    bd_addr_t local;

    if (state == 0) {
        gap_local_bd_addr(local);
        state = core_now_ms() ^ 0x9E3779B9UL ^
                ((ULONG)local[2] << 24) ^ ((ULONG)local[3] << 16) ^
                ((ULONG)local[4] << 8) ^ local[5];
        if (state == 0)
            state = 0x2545F491UL;
    }
    state ^= state << 13;
    state ^= state >> 17;
    state ^= state << 5;
    return modulo ? state % modulo : state;
}

void core_log_addr(char out[18], const bd_addr_t a)
{
    const char *s = bd_addr_to_str(a);
    memcpy(out, s, 17);
    out[17] = 0;
}

UBYTE core_kind_of(ULONG cod, UWORD appearance, ULONG profiles)
{
    if (cod) {
        ULONG major = (cod >> 8) & 0x1F;
        ULONG minor = (cod >> 2) & 0x3F;

        switch (major) {
        case 0x01: return BTKIND_COMPUTER;
        case 0x02: return BTKIND_PHONE;
        case 0x04:                                  /* audio / video */
            switch (minor) {
            case 0x01: case 0x02: return BTKIND_HEADSET;
            case 0x05: case 0x07: case 0x08: return BTKIND_SPEAKER;
            case 0x06: return BTKIND_HEADPHONES;
            default:   return (profiles & BTPROF_HFP) ? BTKIND_HEADSET : BTKIND_HEADPHONES;
            }
        case 0x05:                                  /* peripheral */
            switch ((minor >> 4) & 3) {
            case 1: return BTKIND_KEYBOARD;
            case 2: return BTKIND_MOUSE;
            case 3: return BTKIND_COMBO;
            default:
                if ((minor & 0x0F) == 0x01 || (minor & 0x0F) == 0x02)
                    return BTKIND_GAMEPAD;
                break;
            }
            break;
        default:
            break;
        }
    }
    if (appearance) {
        switch (appearance >> 6) {
        case 0x01: return BTKIND_PHONE;
        case 0x02: return BTKIND_COMPUTER;
        case 0x0F:                                  /* HID */
            switch (appearance) {
            case 0x03C1: return BTKIND_KEYBOARD;
            case 0x03C2: return BTKIND_MOUSE;
            case 0x03C3: case 0x03C4: return BTKIND_GAMEPAD;
            default: break;
            }
            break;
        default:
            break;
        }
    }
    if (profiles & BTPROF_SPP)
        return BTKIND_SERIAL;
    return BTKIND_OTHER;
}
