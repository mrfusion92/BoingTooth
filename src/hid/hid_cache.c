/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

/*
 * P4 - what is kept of a paired HID device between two connections: the report
 * descriptor of a classic device, so that its reports can be decoded before
 * the SDP query of the new connection has ended, and the fact that a device
 * has no Device ID, so that it is not asked again. (Vendor, product and
 * version are the settings 'HVID' and 'HVER' of the device record.)
 *
 * One TLV record per device under the tags 'HDC' + slot, next to BTstack's
 * link keys and bonds, whose records stay as they are. All numbers are
 * big-endian:
 *
 *    0  2  "HD"
 *    2  1  version, HIDC_VERSION
 *    3  1  flags, HIDC_F_*
 *    4  6  address of the device
 *   10  1  address type (BTstack bd_addr_type_t)
 *   11  1  0
 *   12  2  length of the descriptor, 0 = none kept
 *   14  n  report descriptor
 * 14+n  4  CRC-32 of everything before it
 *
 * A record that is damaged, cut or of another version is not used and its slot
 * counts as free. A record is a guess about the next connection only: the
 * descriptor the device then sends always decides (hid_classic.c).
 */

#include "hid_int.h"
#include "common/libc_min.h"
#include "btstack_tlv.h"
#include "btstack_util.h"

#define HIDC_SLOTS      CORE_MAX_DEVICES
#define HIDC_TAG(slot)  ((((ULONG)'H') << 24) | (((ULONG)'D') << 16) | (((ULONG)'C') << 8) | (ULONG)(slot))

#define HIDC_OFF_VERSION  2
#define HIDC_OFF_FLAGS    3
#define HIDC_OFF_ADDR     4
#define HIDC_OFF_TYPE    10
#define HIDC_OFF_LEN     12
#define HIDC_OFF_DESC    14
#define HIDC_CRC_LEN      4

static UBYTE hidc_buf[HIDC_REC_MAX];     /* the record read last */
static UBYTE hidc_new[HIDC_REC_MAX];     /* the record being written */

static ULONG hidc_crc(const UBYTE *p, UWORD len)
{
    return btstack_crc32_finalize(btstack_crc32_update(btstack_crc32_init(), p, len));
}

UWORD hid_cache_encode(UBYTE *buf, UWORD size, const struct HidCacheRec *r)
{
    UWORD n = (UWORD)(HIDC_OFF_DESC + r->desc_len);

    if (r->desc_len > HIDC_DESC_MAX || size < n + HIDC_CRC_LEN)
        return 0;
    buf[0] = 'H';
    buf[1] = 'D';
    buf[HIDC_OFF_VERSION] = HIDC_VERSION;
    buf[HIDC_OFF_FLAGS] = r->flags;
    memcpy(buf + HIDC_OFF_ADDR, r->addr, 6);
    buf[HIDC_OFF_TYPE] = r->addr_type;
    buf[HIDC_OFF_TYPE + 1] = 0;
    big_endian_store_16(buf, HIDC_OFF_LEN, r->desc_len);
    if (r->desc_len != 0)
        memcpy(buf + HIDC_OFF_DESC, r->desc, r->desc_len);
    big_endian_store_32(buf, n, hidc_crc(buf, n));
    return (UWORD)(n + HIDC_CRC_LEN);
}

BOOL hid_cache_decode(const UBYTE *buf, ULONG len, struct HidCacheRec *r)
{
    UWORD dlen;

    if (len < HIDC_OFF_DESC + HIDC_CRC_LEN || len > HIDC_REC_MAX)
        return FALSE;
    if (buf[0] != 'H' || buf[1] != 'D' || buf[HIDC_OFF_VERSION] != HIDC_VERSION)
        return FALSE;
    dlen = (UWORD)big_endian_read_16(buf, HIDC_OFF_LEN);
    if (dlen > HIDC_DESC_MAX || len != (ULONG)HIDC_OFF_DESC + dlen + HIDC_CRC_LEN)
        return FALSE;
    if (big_endian_read_32(buf, HIDC_OFF_DESC + dlen) != hidc_crc(buf, (UWORD)(HIDC_OFF_DESC + dlen)))
        return FALSE;
    r->flags = buf[HIDC_OFF_FLAGS];
    memcpy(r->addr, buf + HIDC_OFF_ADDR, 6);
    r->addr_type = buf[HIDC_OFF_TYPE];
    r->desc_len = dlen;
    r->desc = buf + HIDC_OFF_DESC;
    return TRUE;
}

/* Reads a slot into hidc_buf. Returns the length, 0 if it is empty or not usable. */
static ULONG hidc_read(const btstack_tlv_t *tlv, void *ctx, UBYTE slot, struct HidCacheRec *r)
{
    int n = tlv->get_tag(ctx, HIDC_TAG(slot), hidc_buf, sizeof hidc_buf);

    if (n <= 0)
        return 0;
    if (!hid_cache_decode(hidc_buf, (ULONG)n, r)) {
        BT_LOG(BTLOG_WARN, BTMOD_HID, "stored descriptor %u is damaged or of another version: not used",
               (unsigned)slot);
        return 0;
    }
    return (ULONG)n;
}

BOOL hid_cache_load(const bd_addr_t addr, UBYTE addr_type, struct HidCacheRec *r)
{
    const btstack_tlv_t *tlv = NULL;
    void *ctx = NULL;
    UBYTE i;

    btstack_tlv_get_instance(&tlv, &ctx);
    if (tlv == NULL)
        return FALSE;
    for (i = 0; i < HIDC_SLOTS; i++) {
        if (hidc_read(tlv, ctx, i, r) != 0 && r->addr_type == addr_type &&
            memcmp(r->addr, addr, 6) == 0)
            return TRUE;
    }
    return FALSE;
}

void hid_cache_store(const struct HidCacheRec *rec)
{
    const btstack_tlv_t *tlv = NULL;
    void *ctx = NULL;
    struct HidCacheRec r;
    int slot = -1, unused = -1;
    ULONG len;
    UWORD n;
    UBYTE i;

    btstack_tlv_get_instance(&tlv, &ctx);
    if (tlv == NULL)
        return;
    n = hid_cache_encode(hidc_new, sizeof hidc_new, rec);
    if (n == 0)
        return;
    for (i = 0; i < HIDC_SLOTS && slot < 0; i++) {
        len = hidc_read(tlv, ctx, i, &r);
        if (len == 0) {
            if (unused < 0)
                unused = i;
        } else if (r.addr_type == rec->addr_type && memcmp(r.addr, rec->addr, 6) == 0) {
            if (len == n && memcmp(hidc_buf, hidc_new, n) == 0)
                return;                  /* nothing new: no file access */
            slot = i;
        } else if (unused < 0 && !core_device_is_paired(r.addr, r.addr_type)) {
            unused = i;                  /* left over from a device that is gone */
        }
    }
    if (slot < 0)
        slot = unused;
    if (slot < 0 || tlv->store_tag(ctx, HIDC_TAG(slot), hidc_new, n) != 0)
        BT_LOG(BTLOG_WARN, BTMOD_HID, "%s: descriptor not stored", bd_addr_to_str(rec->addr));
    else
        BT_LOG(BTLOG_DEBUG, BTMOD_HID, "%s: descriptor stored, %u bytes", bd_addr_to_str(rec->addr),
               (unsigned)rec->desc_len);
}

void hid_cache_forget(const bd_addr_t addr)
{
    const btstack_tlv_t *tlv = NULL;
    void *ctx = NULL;
    struct HidCacheRec r;
    UBYTE i;

    btstack_tlv_get_instance(&tlv, &ctx);
    if (tlv == NULL)
        return;
    for (i = 0; i < HIDC_SLOTS; i++) {
        if (hidc_read(tlv, ctx, i, &r) != 0 && memcmp(r.addr, addr, 6) == 0)
            tlv->delete_tag(ctx, HIDC_TAG(i));
    }
}
