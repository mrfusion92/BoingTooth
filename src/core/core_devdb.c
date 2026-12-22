/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#include "btstack_config.h"
#include "core_int.h"
#include "btstack_util.h"
#include "btstack_event.h"
#include "ble/le_device_db.h"

/*
 * core_devdb.c: device records in RAM, reconciliation with BTstack's key
 * databases, per-device settings and the public view of a record.
 */

struct CoreRecord core_records[CORE_MAX_DEVICES];

#define DCF_MAPPED   (BTDCF_TRUSTED | BTDCF_AUTOCONNECT)   /* flags that live in the record, not in dc_flags */
#define DCF_DEFAULT  (BTDCF_INPUT | BTDCF_REBOOT_KEYS)

/* ---- identity helpers ----------------------------------------------------- */

static UBYTE identity_type(UBYTE t)
{
    switch (t) {
    case BD_ADDR_TYPE_LE_PUBLIC_IDENTITY: return BD_ADDR_TYPE_LE_PUBLIC;
    case BD_ADDR_TYPE_LE_RANDOM_IDENTITY: return BD_ADDR_TYPE_LE_RANDOM;
    case BD_ADDR_TYPE_SCO:                return BD_ADDR_TYPE_ACL;
    default:                              return t;
    }
}

struct CoreRecord *core_rec_find(const bd_addr_t a, UBYTE bd_type)
{
    UWORD i;
    for (i = 0; i < CORE_MAX_DEVICES; i++)
        if (core_records[i].in_use &&
            core_addr_same(core_records[i].addr, core_records[i].addr_type, a, bd_type))
            return &core_records[i];
    return NULL;
}

struct CoreRecord *core_rec_create(const bd_addr_t a, UBYTE bd_type)
{
    struct CoreRecord *r = core_rec_find(a, bd_type);
    UWORD i;

    if (r) {
        r->transports |= core_transport_of(bd_type);
        return r;
    }
    for (i = 0; i < CORE_MAX_DEVICES; i++)
        if (!core_records[i].in_use)
            break;
    if (i == CORE_MAX_DEVICES)
        return NULL;
    r = &core_records[i];
    memset(r, 0, sizeof(*r));
    r->in_use = 1;
    r->addr_type = identity_type(bd_type);
    memcpy(r->addr, a, 6);
    r->transports = core_transport_of(bd_type);
    r->flags = CORE_RECF_PENDING;
    r->seq = ++core_state.rec_seq;
    r->dc_flags = DCF_DEFAULT;
    r->battery = 0xFF;
    return r;
}

void core_rec_remove(struct CoreRecord *r)
{
    memset(r, 0, sizeof(*r));
}

BOOL core_rec_trusted(const struct CoreRecord *r)
{
    return (r->flags & CORE_RECF_TRUSTED) != 0;
}

UWORD core_rec_count(void)
{
    UWORD i, n = 0;
    for (i = 0; i < CORE_MAX_DEVICES; i++)
        if (core_records[i].in_use && !(core_records[i].flags & CORE_RECF_PENDING))
            n++;
    return n;
}

static BOOL rec_paired(const struct CoreRecord *r)
{
    return (r->flags & (CORE_RECF_KEY_CLASSIC | CORE_RECF_KEY_LE)) != 0;
}

static UWORD rec_flags(const struct CoreRecord *r, const struct CoreLink *l)
{
    UWORD f = 0;

    if (rec_paired(r))
        f |= BTDF_PAIRED | BTDF_BONDED;
    if (r->flags & CORE_RECF_TRUSTED)
        f |= BTDF_TRUSTED;
    if (l)
        f |= BTDF_CONNECTED;
    if (r->transports & CORE_TRANSPORT_LE)
        f |= BTDF_LE;
    if (r->flags & CORE_RECF_KEY_CLASSIC) {
        bd_addr_t a;
        link_key_t key;
        link_key_type_t type;
        memcpy(a, r->addr, 6);
        if (gap_get_link_key_for_bd_addr(a, key, &type)) {
            if (gap_secure_connection_for_link_key_type(type))
                f |= BTDF_SC;
            if (type == COMBINATION_KEY)
                f |= BTDF_LEGACY;
        }
    } else if (l && l->transport == CORE_TRANSPORT_LE && gap_secure_connection(l->handle)) {
        f |= BTDF_SC;
    }
    return f;
}

void core_rec_changed(struct CoreRecord *r, UBYTE change)
{
    struct BTEvent ev;

    if (!(r->flags & CORE_RECF_PENDING)) {
        core_event_init(&ev, BTEV_DEVICE_CHANGED, r->addr, r->addr_type, HCI_CON_HANDLE_INVALID);
        ev.be_U.Device.Change = change;
        ev.be_U.Device.Flags = rec_flags(r, core_link_find(r->addr, r->addr_type));
        core_post(&ev);
        core_store_schedule();
    }
    core_info_update();
}

/* ---- settings --------------------------------------------------------------- */

struct CoreSetting *core_rec_setting(struct CoreRecord *r, ULONG key, BOOL create)
{
    UBYTE i;
    for (i = 0; i < r->num_settings; i++)
        if (r->settings[i].key == key)
            return &r->settings[i];
    if (!create || r->num_settings >= CORE_MAX_SETTINGS)
        return NULL;
    r->settings[r->num_settings].key = key;
    r->settings[r->num_settings].value = 0;
    return &r->settings[r->num_settings++];
}

void core_rec_remove_setting(struct CoreRecord *r, ULONG key)
{
    UBYTE i;
    for (i = 0; i < r->num_settings; i++)
        if (r->settings[i].key == key) {
            for (; i + 1 < r->num_settings; i++)
                r->settings[i] = r->settings[i + 1];
            r->num_settings--;
            return;
        }
}

static LONG rec_get_setting(struct CoreRecord *r, ULONG key, LONG def)
{
    struct CoreSetting *s;
    if (key == CORE_SET_DCFL)
        return r->dc_flags;
    s = core_rec_setting(r, key, FALSE);
    return s ? s->value : def;
}

static BOOL key_valid(ULONG key)
{
    UBYTE i;
    for (i = 0; i < 4; i++) {
        UBYTE c = (UBYTE)(key >> (24 - 8 * i));
        if (c < 0x20 || c > 0x7E)
            return FALSE;
    }
    return TRUE;
}

LONG core_device_get_setting(const bd_addr_t addr, UBYTE addr_type, ULONG key, LONG def)
{
    struct CoreRecord *r = core_rec_find(addr, addr_type);
    return r ? rec_get_setting(r, key, def) : def;
}

BTErr core_device_set_setting(const bd_addr_t addr, UBYTE addr_type, ULONG key, LONG value)
{
    struct CoreRecord *r = core_rec_find(addr, addr_type);

    if (!r)
        return BTERR_NOTFOUND;
    if (!key_valid(key))
        return BTERR_BADPARAM;
    if (key == CORE_SET_DCFL) {
        UWORD v = (UWORD)(value & ~DCF_MAPPED);
        if (v == r->dc_flags)
            return BT_OK;
        r->dc_flags = v;
    } else {
        struct CoreSetting *s = core_rec_setting(r, key, FALSE);
        if (s && s->value == value)
            return BT_OK;
        if (!s)
            s = core_rec_setting(r, key, TRUE);
        if (!s)
            return BTERR_LIMIT;
        s->value = value;
    }
    core_rec_changed(r, BTDEVCH_UPDATED);
    return BT_OK;
}

/* ---- autoconnect and profiles ------------------------------------------------- */

ULONG core_rec_default_autoconnect(const struct CoreRecord *r)
{
    ULONG mask = 0;
    UBYTE i;

    for (i = 0; i < CORE_MAX_PROFILES; i++) {
        const struct CoreProfile *p = core_profiles[i];
        if (p && (r->profiles & p->mask) &&
            (p->flags & (CORE_PROF_F_HOST_RECONNECT | CORE_PROF_F_CONNECT_ON_INCOMING)))
            mask |= p->mask;
    }
    return mask;
}

void core_device_add_profiles(const bd_addr_t addr, UBYTE addr_type, ULONG mask)
{
    struct CoreRecord *r = core_rec_find(addr, addr_type);
    ULONG old_def;

    if (!r || (r->profiles | mask) == r->profiles)
        return;
    old_def = core_rec_default_autoconnect(r);
    r->profiles |= mask;
    if (r->autoconnect == old_def)
        r->autoconnect = core_rec_default_autoconnect(r);
    core_rec_changed(r, BTDEVCH_UPDATED);
}

void core_device_set_battery(const bd_addr_t addr, UBYTE addr_type, UBYTE percent)
{
    struct CoreRecord *r = core_rec_find(addr, addr_type);
    if (r)
        r->battery = percent;
}

BOOL core_device_is_paired(const bd_addr_t addr, UBYTE addr_type)
{
    struct CoreRecord *r = core_rec_find(addr, addr_type);
    return r && rec_paired(r);
}

/* ---- public views --------------------------------------------------------------- */

void core_rec_config_get(const struct CoreRecord *r, struct BTDeviceConfig *out)
{
    struct CoreRecord *w = (struct CoreRecord *)r;     /* lookups only, nothing is created */
    LONG v;

    memset(out, 0, sizeof(*out));
    out->dc_Flags = r->dc_flags;
    if (r->flags & CORE_RECF_TRUSTED)
        out->dc_Flags |= BTDCF_TRUSTED;
    if (r->autoconnect)
        out->dc_Flags |= BTDCF_AUTOCONNECT;
    v = rec_get_setting(w, CORE_SET_DCPS, 0);
    out->dc_PadSlot = (BYTE)v;
    v = rec_get_setting(w, CORE_SET_DCPM, 0);
    out->dc_PadLayout = (UBYTE)v;
    v = rec_get_setting(w, CORE_SET_DCMS, 0);
    out->dc_MouseSpeed = (UWORD)v;
    core_utf8_to_latin1(out->dc_Alias, sizeof(out->dc_Alias), r->alias, sizeof(r->alias));
}

BTErr core_device_get_config(const bd_addr_t addr, UBYTE addr_type, struct BTDeviceConfig *out)
{
    struct CoreRecord *r = core_rec_find(addr, addr_type);
    if (!r)
        return BTERR_NOTFOUND;
    core_rec_config_get(r, out);
    return BT_OK;
}

BOOL core_device_get_name(const bd_addr_t addr, UBYTE addr_type, char *latin1, ULONG len)
{
    struct CoreRecord *r = core_rec_find(addr, addr_type);
    const char *src;

    if (len == 0)
        return FALSE;
    latin1[0] = 0;
    if (!r)
        return FALSE;
    src = r->alias[0] ? r->alias : r->name;
    if (!src[0])
        return FALSE;
    core_utf8_to_latin1(latin1, len, src, CORE_NAME_LEN);
    return latin1[0] != 0;
}

void core_rec_to_info(const struct CoreRecord *r, struct BTDeviceInfo *out)
{
    const struct CoreLink *l = core_link_find(r->addr, r->addr_type);
    const struct CoreDiscEntry *d;

    memset(out, 0, sizeof(*out));
    memcpy(out->bd_Addr, r->addr, 6);
    out->bd_AddrType = core_addr_api_type(r->addr_type);
    out->bd_Kind = core_kind_of(r->cod, r->appearance, r->profiles);
    out->bd_ClassOfDevice = (r->transports & CORE_TRANSPORT_CLASSIC) ? r->cod : 0;
    out->bd_Appearance = r->appearance;
    out->bd_Flags = rec_flags(r, l);
    out->bd_Profiles = (UWORD)r->profiles;
    out->bd_ActiveProfiles = l ? (UWORD)l->prof_connected : 0;
    out->bd_Handle = l ? l->handle : BT_NO_HANDLE;
    d = core_disc_lookup(r->addr, r->addr_type);
    out->bd_Rssi = d ? d->rssi : 127;
    out->bd_Battery = r->battery;
    out->bd_Signal = l ? l->signal : BTSIGNAL_UNKNOWN;
    out->bd_SignalDb = l ? l->signal_db : 0;
    out->bd_LastSeen = r->last_seen;
    core_utf8_to_latin1(out->bd_Name, sizeof(out->bd_Name), r->name, sizeof(r->name));
    core_rec_config_get(r, &out->bd_Config);
}

/* ---- BTCMD_SETDEVICECONFIG -------------------------------------------------------- */

static void rec_put_setting(struct CoreRecord *r, ULONG key, LONG value)
{
    if (value == 0) {
        core_rec_remove_setting(r, key);          /* 0 is the default of all three */
    } else {
        struct CoreSetting *s = core_rec_setting(r, key, TRUE);
        if (s)
            s->value = value;
    }
}

BTErr core_rec_apply_config(const bd_addr_t a, UBYTE bd_type, const struct BTDeviceConfig *c)
{
    struct CoreRecord *r = core_rec_find(a, bd_type);
    BOOL was_trusted;
    char alias[sizeof(c->dc_Alias) + 1];

    if (!r)
        return BTERR_NOTFOUND;
    if (c->dc_PadSlot < BTPADSLOT_NEVER || c->dc_PadSlot > BT_MAX_PADS ||
        c->dc_PadLayout > BTPADL_DS ||
        (c->dc_MouseSpeed != 0 && (c->dc_MouseSpeed < CFG_MOUSESPEED_MIN || c->dc_MouseSpeed > CFG_MOUSESPEED_MAX)))
        return BTERR_BADPARAM;

    memcpy(alias, c->dc_Alias, sizeof(c->dc_Alias));
    alias[sizeof(c->dc_Alias)] = 0;                    /* the field need not be terminated */

    was_trusted = core_rec_trusted(r);
    r->dc_flags = (UWORD)(c->dc_Flags & ~DCF_MAPPED);
    if (c->dc_Flags & BTDCF_TRUSTED)
        r->flags |= CORE_RECF_TRUSTED;
    else
        r->flags &= ~CORE_RECF_TRUSTED;
    if (c->dc_Flags & BTDCF_AUTOCONNECT) {
        if (r->autoconnect == 0)
            r->autoconnect = core_rec_default_autoconnect(r);
    } else {
        r->autoconnect = 0;
    }
    rec_put_setting(r, CORE_SET_DCPS, c->dc_PadSlot);
    rec_put_setting(r, CORE_SET_DCPM, c->dc_PadLayout);
    rec_put_setting(r, CORE_SET_DCMS, c->dc_MouseSpeed);
    core_latin1_to_utf8(r->alias, sizeof(r->alias), alias);

    if (was_trusted && !core_rec_trusted(r))
        core_conn_cancel(a, bd_type);
    core_le_whitelist_restore();
    core_rec_changed(r, BTDEVCH_UPDATED);
    return BT_OK;
}

/* ---- reconciliation with the key databases ------------------------------------------- */

static struct CoreRecord *rec_from_key(const bd_addr_t a, UBYTE bd_type, UBYTE flag)
{
    struct CoreRecord *r = core_rec_find(a, bd_type);

    if (!r) {
        r = core_rec_create(a, bd_type);
        if (!r) {
            CORE_LOG(BTLOG_WARN, "no room for a record of a bonded device");
            return NULL;
        }
        r->flags = CORE_RECF_TRUSTED | CORE_RECF_NAME_ASK;      /* not PENDING: it is bonded */
        r->dc_flags = DCF_DEFAULT;
        r->flags |= flag;
        core_rec_changed(r, BTDEVCH_ADDED);
    }
    r->flags |= flag;
    return r;
}

void core_rec_reconcile(void)
{
    UWORD i;
    int n, idx;
    btstack_link_key_iterator_t it;
    bd_addr_t addr;
    link_key_t key;
    link_key_type_t ktype;

    for (i = 0; i < CORE_MAX_DEVICES; i++)
        core_records[i].flags &= ~(CORE_RECF_KEY_CLASSIC | CORE_RECF_KEY_LE);

    if (gap_link_key_iterator_init(&it)) {
        while (gap_link_key_iterator_get_next(&it, addr, key, &ktype))
            rec_from_key(addr, BD_ADDR_TYPE_ACL, CORE_RECF_KEY_CLASSIC);
        gap_link_key_iterator_done(&it);
    }

    n = le_device_db_max_count();
    for (idx = 0; idx < n; idx++) {
        int type = BD_ADDR_TYPE_UNKNOWN;
        sm_key_t irk;

        le_device_db_info(idx, &type, addr, irk);
        if (type != BD_ADDR_TYPE_LE_PUBLIC && type != BD_ADDR_TYPE_LE_RANDOM)
            continue;
        rec_from_key(addr, (UBYTE)type, CORE_RECF_KEY_LE);
    }

    /* records that lost their bond (the TLV file was removed) */
    for (i = 0; i < CORE_MAX_DEVICES; i++) {
        struct CoreRecord *r = &core_records[i];
        if (r->in_use && !(r->flags & CORE_RECF_PENDING) && !rec_paired(r)) {
            bd_addr_t a;
            UBYTE t = r->addr_type;
            struct BTEvent ev;

            memcpy(a, r->addr, 6);
            CORE_LOG(BTLOG_INFO, "record of %s lost its bond: removed", bd_addr_to_str(a));
            core_prof_device_removed(a, t);
            core_event_init(&ev, BTEV_DEVICE_CHANGED, a, t, HCI_CON_HANDLE_INVALID);
            ev.be_U.Device.Change = BTDEVCH_REMOVED;
            core_rec_remove(r);
            core_post(&ev);
            core_store_schedule();
        }
    }
    core_info_update();
}

/* ---- default audio device ---------------------------------------------------------------- */

BTErr core_find_audio_device(UBYTE kind, bd_addr_t out)
{
    ULONG bit;
    struct CoreRecord *best = NULL;
    UWORD i;

    if (kind == BTSTREAM_A2DP)
        bit = BTPROF_A2DP;
    else if (kind == BTSTREAM_HFP)
        bit = BTPROF_HFP;
    else
        return BTERR_BADPARAM;

    for (i = 0; i < CORE_MAX_DEVICES; i++) {
        struct CoreRecord *r = &core_records[i];

        if (!r->in_use || (r->flags & CORE_RECF_PENDING) || !(r->flags & CORE_RECF_KEY_CLASSIC) ||
            !(r->profiles & bit))
            continue;
        if (r->dc_flags & BTDCF_AUDIO_DEFAULT) {
            best = r;
            break;
        }
        if (!best || r->last_conn > best->last_conn ||
            (r->last_conn == best->last_conn && r->seq > best->seq))
            best = r;
    }
    if (!best)
        return BTERR_NOTFOUND;
    memcpy(out, best->addr, 6);
    return BT_OK;
}
