/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#include "btstack_config.h"
#include "core_int.h"
#include "btstack_util.h"
#include "btstack_event.h"
#include "bluetooth_sdp.h"
#include "classic/sdp_server.h"
#include "classic/sdp_client.h"
#include "classic/sdp_util.h"

/*
 * core_prof.c: profile registry, local SDP records, class of device and
 * remote profile detection over SDP.
 *
 * BTstack keeps a pointer to every registered SDP record, so the records live
 * in a static pool and are written once, when the profile registers. Enabling
 * and disabling a profile only registers or unregisters the same records.
 */

#define COD_BASE   0x000104UL           /* Computer / Desktop */
#define COD_SERVICE_MASK 0x00FFE000UL

const struct CoreProfile *core_profiles[CORE_MAX_PROFILES];
UBYTE core_profile_enabled[CORE_MAX_PROFILES];

struct CoreProfSdp {
    UWORD off;                          /* offset of the first record in the pool */
    UWORD len[CORE_MAX_SDP_RECORDS];
    ULONG handle[CORE_MAX_SDP_RECORDS];
    UBYTE count;                        /* records written */
    UBYTE registered;                   /* records known to BTstack */
};

static UWORD sdp_pool_words[CORE_SDP_POOL / 2];
static UWORD sdp_pool_used;
static struct CoreProfSdp prof_sdp[CORE_MAX_PROFILES];

#define POOL_BYTES  ((UBYTE *)sdp_pool_words)

/* Called at every start, after sdp_init(): the SDP server starts empty, so the
   packages register their profiles again (else SPP/A2DP fail with INUSE after
   STOP/START and the old records are no longer in BTstack). */
void core_prof_reset(void)
{
    memset((void *)core_profiles, 0, sizeof(core_profiles));
    memset(core_profile_enabled, 0, sizeof(core_profile_enabled));
    memset(prof_sdp, 0, sizeof(prof_sdp));
    sdp_pool_used = 0;
}

/* ---- lookups ------------------------------------------------------------- */

static int prof_index(const struct CoreProfile *p)
{
    int i;
    for (i = 0; i < CORE_MAX_PROFILES; i++)
        if (core_profiles[i] == p)
            return i;
    return -1;
}

const struct CoreProfile *core_prof_by_mask(ULONG bit)
{
    int i;
    for (i = 0; i < CORE_MAX_PROFILES; i++)
        if (core_profiles[i] && core_profiles[i]->mask == bit)
            return core_profiles[i];
    return NULL;
}

const struct CoreProfile *core_prof_by_name(const char *token)
{
    int i;
    for (i = 0; i < CORE_MAX_PROFILES; i++)
        if (core_profiles[i] && strcmp(core_profiles[i]->name, token) == 0)
            return core_profiles[i];
    return NULL;
}

BOOL core_prof_enabled(const struct CoreProfile *p)
{
    int i = prof_index(p);
    return i >= 0 && core_profile_enabled[i];
}

ULONG core_prof_match_uuid16(UWORD uuid)
{
    ULONG mask = 0;
    int i;
    for (i = 0; i < CORE_MAX_PROFILES; i++) {
        const UWORD *u;
        if (!core_profiles[i] || !(u = core_profiles[i]->remote_uuids))
            continue;
        for (; *u; u++)
            if (*u == uuid) {
                mask |= core_profiles[i]->mask;
                break;
            }
    }
    return mask;
}

/* ---- class of device ----------------------------------------------------- */

void core_prof_update_cod(void)
{
    ULONG cod = COD_BASE;
    int i;
    for (i = 0; i < CORE_MAX_PROFILES; i++)
        if (core_profiles[i] && core_profile_enabled[i])
            cod |= core_profiles[i]->cod_service & COD_SERVICE_MASK;
    gap_set_class_of_device(cod);
}

/* ---- local SDP records ----------------------------------------------------- */

static void sdp_unregister(int i)
{
    UBYTE k;
    if (!prof_sdp[i].registered)
        return;
    for (k = 0; k < prof_sdp[i].count; k++)
        sdp_unregister_service(prof_sdp[i].handle[k]);
    prof_sdp[i].registered = 0;
}

static BTErr sdp_register(int i)
{
    UBYTE k;
    UWORD off = prof_sdp[i].off;

    if (prof_sdp[i].registered)
        return BT_OK;
    for (k = 0; k < prof_sdp[i].count; k++) {
        UBYTE st = sdp_register_service(POOL_BYTES + off);
        if (st) {
            UBYTE j;
            for (j = 0; j < k; j++)
                sdp_unregister_service(prof_sdp[i].handle[j]);
            CORE_LOG(BTLOG_ERROR, "SDP register %s record %u failed: 0x%02x",
                     core_profiles[i]->name, k, st);
            return core_err_from_hci(st);
        }
        off += core_profiles[i]->sdp_record_size;
    }
    prof_sdp[i].registered = 1;
    return BT_OK;
}

/* ---- registry ---------------------------------------------------------------- */

BTErr core_register_profile(const struct CoreProfile *p)
{
    int i, slot = -1;
    ULONG m;
    UWORD need;
    UBYTE k;

    if (!p || !p->name || !p->name[0] || strlen(p->name) > 7)
        return BTERR_BADPARAM;
    m = p->mask;
    if (m == 0 || (m & (m - 1)) != 0)
        return BTERR_BADPARAM;
    if (p->transport != CORE_TRANSPORT_CLASSIC && p->transport != CORE_TRANSPORT_LE)
        return BTERR_BADPARAM;
    if (!p->connect || !p->disconnect)
        return BTERR_BADPARAM;
    if (p->sdp_record_size == 0) {
        if (p->sdp_records != 0)
            return BTERR_BADPARAM;
    } else if (p->sdp_records == 0 || p->sdp_records > CORE_MAX_SDP_RECORDS ||
               !p->create_sdp_record) {
        return BTERR_BADPARAM;
    }

    for (i = 0; i < CORE_MAX_PROFILES; i++) {
        if (core_profiles[i]) {
            if (core_profiles[i] == p || core_profiles[i]->mask == m ||
                strcmp(core_profiles[i]->name, p->name) == 0)
                return BTERR_INUSE;
        } else if (slot < 0) {
            slot = i;
        }
    }
    if (slot < 0)
        return BTERR_LIMIT;

    need = (UWORD)(p->sdp_record_size * p->sdp_records);
    need = (UWORD)((need + 1) & ~1);
    if (need > CORE_SDP_POOL - sdp_pool_used) {
        CORE_LOG(BTLOG_ERROR, "SDP pool full registering %s", p->name);
        return BTERR_LIMIT;
    }

    memset(&prof_sdp[slot], 0, sizeof(prof_sdp[slot]));
    if (need) {
        UWORD off = sdp_pool_used;
        prof_sdp[slot].off = off;
        for (k = 0; k < p->sdp_records; k++) {
            ULONG handle = sdp_create_service_record_handle();
            UBYTE *buf = POOL_BYTES + off;
            UWORD len;

            memset(buf, 0, p->sdp_record_size);
            len = p->create_sdp_record(buf, p->sdp_record_size, k, handle);
            if (len == 0 || len > p->sdp_record_size) {
                CORE_LOG(BTLOG_ERROR, "SDP creator of %s failed for record %u", p->name, k);
                return BTERR_BADPARAM;
            }
            prof_sdp[slot].handle[k] = handle;
            prof_sdp[slot].len[k] = len;
            prof_sdp[slot].count = k + 1;
            off += p->sdp_record_size;
        }
        core_profiles[slot] = p;
        core_profile_enabled[slot] = 1;
        {
            BTErr err = sdp_register(slot);
            if (err) {
                core_profiles[slot] = NULL;
                core_profile_enabled[slot] = 0;
                return err;
            }
        }
        sdp_pool_used = (UWORD)(sdp_pool_used + need);
    } else {
        core_profiles[slot] = p;
        core_profile_enabled[slot] = 1;
    }

    core_prof_update_cod();
    CORE_LOG(BTLOG_INFO, "profile %s registered", p->name);
    if (core_is_powered() && p->power)
        p->power(TRUE);
    return BT_OK;
}

BTErr core_profile_enable(const struct CoreProfile *p, BOOL on)
{
    int i = prof_index(p);
    BTErr err = BT_OK;

    if (i < 0)
        return BTERR_NOTFOUND;
    on = on ? TRUE : FALSE;
    if ((BOOL)core_profile_enabled[i] == on)
        return BT_OK;
    if (on) {
        err = sdp_register(i);
        if (err)
            return err;
    } else {
        sdp_unregister(i);
    }
    core_profile_enabled[i] = on;
    core_prof_update_cod();
    CORE_LOG(BTLOG_INFO, "profile %s %s", p->name, on ? "enabled" : "disabled");
    return BT_OK;
}

void core_prof_power(BOOL on)
{
    int i;
    for (i = 0; i < CORE_MAX_PROFILES; i++)
        if (core_profiles[i] && core_profiles[i]->power)
            core_profiles[i]->power(on);
}

void core_prof_unpairing(const bd_addr_t a, UBYTE bd_type)
{
    int i;
    for (i = 0; i < CORE_MAX_PROFILES; i++)
        if (core_profiles[i] && core_profiles[i]->unpairing)
            core_profiles[i]->unpairing(a, bd_type);
}

void core_prof_device_removed(const bd_addr_t a, UBYTE bd_type)
{
    int i;
    for (i = 0; i < CORE_MAX_PROFILES; i++)
        if (core_profiles[i] && core_profiles[i]->device_removed)
            core_profiles[i]->device_removed(a, bd_type);
}

/* ---- hints from CoD / appearance --------------------------------------------- */

ULONG core_prof_hints_from_cod(ULONG cod)
{
    ULONG hints = 0;
    ULONG major = (cod >> 8) & 0x1F;
    ULONG minor = (cod >> 2) & 0x3F;

    if (major == 0x05) {
        hints |= BTPROF_HID;
    } else if (major == 0x04) {
        hints |= BTPROF_A2DP | BTPROF_AVRCP;
        if (minor == 0x01 || minor == 0x02)
            hints |= BTPROF_HFP;
    }
    /* only profiles that this build and run actually registered */
    {
        ULONG out = 0, bit;
        for (bit = 1; bit && bit <= BTPROF_BAS; bit <<= 1)
            if ((hints & bit) && core_prof_by_mask(bit))
                out |= bit;
        return out;
    }
}

void core_prof_hints(struct CoreDiscEntry *e)
{
    ULONG hints = 0;

    if (e->cod)
        hints |= core_prof_hints_from_cod(e->cod);
    if ((e->appearance >> 6) == 0x0F && core_prof_by_mask(BTPROF_HOGP))
        hints |= BTPROF_HOGP;
    e->profiles |= hints;
}

/* ---- remote SDP detection ------------------------------------------------------ */

struct CoreSdpJob {
    bd_addr_t addr;
    void (*done)(const bd_addr_t, ULONG, BTErr);
};

static const uint8_t sdp_pattern[] = { 0x35, 0x03, 0x19, 0x01, 0x00 };   /* L2CAP: every record */
static const uint8_t sdp_attrs[]   = { 0x35, 0x03, 0x09, 0x00, 0x01 };   /* ServiceClassIDList */

static struct CoreSdpJob sdp_q[CORE_SDP_QUEUE];
static UBYTE sdp_count;                         /* queued, the first one is the active one */
static BOOL  sdp_active;
static BOOL  sdp_reg_pending;
static btstack_context_callback_registration_t sdp_reg;
static btstack_timer_source_t sdp_timer;
static ULONG sdp_found;
static UBYTE sdp_attr[CORE_SDP_ATTR_MAX];
static UWORD sdp_attr_len;
static BOOL  sdp_attr_skip;

static void sdp_kick(void);

static void sdp_finish(BTErr err)
{
    struct CoreSdpJob job;
    ULONG found = sdp_found;

    core_timer_stop(&sdp_timer);
    if (sdp_count == 0)
        return;
    job = sdp_q[0];
    memmove(&sdp_q[0], &sdp_q[1], (CORE_SDP_QUEUE - 1) * sizeof(sdp_q[0]));
    sdp_count--;
    sdp_active = FALSE;
    sdp_found = 0;

    if (found)
        core_device_add_profiles(job.addr, BD_ADDR_TYPE_ACL, found);
    if (job.done)
        job.done(job.addr, found, err);
    sdp_kick();
}

static void sdp_guard(btstack_timer_source_t *t)
{
    UNUSED(t);
    CORE_LOG(BTLOG_WARN, "SDP detection timed out");
    sdp_finish(BTERR_TIMEOUT);
}

static void sdp_parse_attr(void)
{
    des_iterator_t it;

    if (!des_iterator_init_with_len(&it, sdp_attr, sdp_attr_len))
        return;
    while (des_iterator_has_more(&it)) {
        if (des_iterator_get_type(&it) == DE_UUID) {
            uint32_t u = de_get_uuid32(des_iterator_get_element(&it));
            if (u <= 0xFFFF)
                sdp_found |= core_prof_match_uuid16((UWORD)u);
        }
        des_iterator_next(&it);
    }
}

static void sdp_handler(uint8_t packet_type, uint16_t channel, uint8_t *packet, uint16_t size)
{
    UNUSED(channel);
    UNUSED(size);

    if (packet_type != HCI_EVENT_PACKET || !sdp_active)
        return;
    switch (hci_event_packet_get_type(packet)) {
    case SDP_EVENT_QUERY_ATTRIBUTE_VALUE: {
        uint16_t len, off;

        if (sdp_event_query_attribute_byte_get_attribute_id(packet) != BLUETOOTH_ATTRIBUTE_SERVICE_CLASS_ID_LIST)
            break;
        len = sdp_event_query_attribute_byte_get_attribute_length(packet);
        off = sdp_event_query_attribute_byte_get_data_offset(packet);
        if (off == 0) {
            sdp_attr_len = 0;
            sdp_attr_skip = len > CORE_SDP_ATTR_MAX;
        }
        if (sdp_attr_skip)
            break;
        if (off != sdp_attr_len) {          /* a byte was lost: ignore the attribute */
            sdp_attr_skip = TRUE;
            break;
        }
        sdp_attr[sdp_attr_len++] = sdp_event_query_attribute_byte_get_data(packet);
        if (sdp_attr_len == len)
            sdp_parse_attr();
        break;
    }
    case SDP_EVENT_QUERY_COMPLETE:
        sdp_finish(core_err_from_hci(sdp_event_query_complete_get_status(packet)));
        break;
    default:
        break;
    }
}

static void sdp_ready(void *ctx)
{
    bd_addr_t addr;
    UBYTE st;

    UNUSED(ctx);
    sdp_reg_pending = FALSE;
    if (sdp_count == 0 || sdp_active)
        return;
    memcpy(addr, sdp_q[0].addr, 6);
    sdp_found = 0;
    sdp_attr_len = 0;
    sdp_attr_skip = FALSE;
    sdp_active = TRUE;
    st = sdp_client_query(sdp_handler, addr, sdp_pattern, sdp_attrs);
    if (st) {
        CORE_LOG(BTLOG_WARN, "SDP query failed: 0x%02x", st);
        sdp_finish(core_err_from_hci(st));
        return;
    }
    core_timer_start(&sdp_timer, CORE_SDP_GUARD_MS, sdp_guard, NULL);
}

static void sdp_kick(void)
{
    UBYTE st;

    if (sdp_count == 0 || sdp_active || sdp_reg_pending)
        return;
    sdp_reg.callback = sdp_ready;
    sdp_reg.context = NULL;
    sdp_reg_pending = TRUE;
    st = sdp_client_register_query_callback(&sdp_reg);
    if (st) {
        sdp_reg_pending = FALSE;
        sdp_finish(core_err_from_hci(st));
    }
}

BTErr core_prof_sdp_discover(const bd_addr_t a, void (*done)(const bd_addr_t, ULONG, BTErr))
{
    UBYTE i;

    for (i = 0; i < sdp_count; i++)
        if (memcmp(sdp_q[i].addr, a, 6) == 0) {
            sdp_q[i].done = done;
            return BT_OK;
        }
    if (sdp_count >= CORE_SDP_QUEUE)
        return BTERR_LIMIT;
    memcpy(sdp_q[sdp_count].addr, a, 6);
    sdp_q[sdp_count].done = done;
    sdp_count++;
    sdp_kick();
    return BT_OK;
}

void core_prof_on_event(const uint8_t *pkt, uint16_t size)
{
    UNUSED(size);

    if (hci_event_packet_get_type((uint8_t *)pkt) == BTSTACK_EVENT_STATE &&
        btstack_event_state_get_state(pkt) == HCI_STATE_OFF) {
        core_timer_stop(&sdp_timer);
        sdp_active = FALSE;
        while (sdp_count)
            sdp_finish(BTERR_ABORTED);
    }
}
