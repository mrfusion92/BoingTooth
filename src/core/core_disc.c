/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#include "btstack_config.h"
#include "core_int.h"
#include "btstack_util.h"
#include "btstack_event.h"
#include "ad_parser.h"

/*
 * core_disc.c: discovery. Classic inquiry and LE scan run together, then a
 * name phase asks the classic devices that sent no complete name.
 *
 * The result cache (core_disc[]) outlives the search: BTCMD_PAIR and
 * BTCMD_LISTPAIRED/FOUND use it. It is cleared at the next search and at
 * power off.
 */

#define EV_STATUS(e)   ((WORD)(BTERR_IS_HCI(e) ? (e) : err_to_ioerr(e)))

#define DS_IDLE     0
#define DS_SEARCH   1
#define DS_NAMES    2

#define NAME_MAX_TRIES   3
#define NAME_RETRY_MS    1000
#define RSSI_UNKNOWN     127

#define AD_FLAGS         0x01
#define AD_UUID16_INC    0x02
#define AD_UUID16_COMP   0x03
#define AD_NAME_SHORT    0x08
#define AD_NAME_COMPLETE 0x09
#define AD_APPEARANCE    0x19
#define ADF_LIMITED      0x01
#define ADF_GENERAL      0x02
#define UUID_HID         0x1812

#define EIR_OFFSET       17
#define EIR_MAX          240

struct CoreDiscEntry core_disc[CORE_DISC_MAX];

static UBYTE  d_state;
static UBYTE  d_flags;                  /* BTINQF_* of the running search */
static BOOL   d_classic_run, d_classic_done;
static BOOL   d_le_run, d_le_done;
static BOOL   d_inq_stale;              /* a cancelled inquiry has not reported yet */
static BOOL   d_full_logged;
static BOOL   d_name_retry;
static struct IOBTReq *d_io;
static bd_addr_t d_name_addr;
static btstack_timer_source_t d_timer, d_phase_timer;

static void disc_next_name(void);

/* ---- cache -------------------------------------------------------------- */

static UBYTE fold_type(UBYTE bd_type)
{
    return core_addr_bd_type(core_addr_api_type(bd_type));
}

static struct CoreDiscEntry *disc_find(const bd_addr_t a, UBYTE bd_type)
{
    UBYTE i;
    for (i = 0; i < CORE_DISC_MAX; i++)
        if (core_disc[i].in_use && core_addr_same(core_disc[i].addr, core_disc[i].addr_type, a, bd_type))
            return &core_disc[i];
    return NULL;
}

static struct CoreDiscEntry *disc_add(const bd_addr_t a, UBYTE bd_type)
{
    UBYTE i;
    struct CoreDiscEntry *e;

    for (i = 0; i < CORE_DISC_MAX; i++)
        if (!core_disc[i].in_use)
            break;
    if (i == CORE_DISC_MAX) {
        if (!d_full_logged) {
            CORE_LOG(BTLOG_WARN, "discovery cache full, results ignored");
            d_full_logged = TRUE;
        }
        return NULL;
    }
    e = &core_disc[i];
    memset(e, 0, sizeof(*e));
    e->in_use = 1;
    e->addr_type = fold_type(bd_type);
    memcpy(e->addr, a, 6);
    e->transports = core_transport_of(e->addr_type);
    e->rssi = RSSI_UNKNOWN;
    e->name_state = CORE_NAME_NONE;
    return e;
}

const struct CoreDiscEntry *core_disc_lookup(const bd_addr_t a, UBYTE bd_type)
{
    return disc_find(a, bd_type);
}

static BOOL entry_listed(const struct CoreDiscEntry *e)
{
    struct CoreRecord *r = core_rec_find(e->addr, e->addr_type);
    return !(r && !(r->flags & CORE_RECF_PENDING) && (r->flags & (CORE_RECF_KEY_CLASSIC | CORE_RECF_KEY_LE)));
}

ULONG core_disc_count(void)
{
    ULONG n = 0;
    UBYTE i;
    for (i = 0; i < CORE_DISC_MAX; i++)
        if (core_disc[i].in_use && entry_listed(&core_disc[i]))
            n++;
    return n;
}

const struct CoreDiscEntry *core_disc_entry(ULONG index)
{
    UBYTE i;
    for (i = 0; i < CORE_DISC_MAX; i++)
        if (core_disc[i].in_use && entry_listed(&core_disc[i])) {
            if (index == 0)
                return &core_disc[i];
            index--;
        }
    return NULL;
}

void core_disc_cleanup(void)
{
    memset(core_disc, 0, sizeof(core_disc));
}

BOOL core_disc_active(void)
{
    return d_state != DS_IDLE;
}

/* ---- events -------------------------------------------------------------- */

static void disc_post(struct CoreDiscEntry *e, UWORD type)
{
    struct BTEvent ev;
    struct CoreRecord *r = core_rec_find(e->addr, e->addr_type);
    char tmp[CORE_NAME_LEN];
    const char *src = (r && r->alias[0]) ? r->alias : e->name;

    core_event_init(&ev, type, e->addr, e->addr_type, HCI_CON_HANDLE_INVALID);
    core_utf8_to_latin1(tmp, sizeof(tmp), src, CORE_NAME_LEN);

    if (type == BTEV_NAME) {
        memcpy(ev.be_U.Name.Name, tmp, sizeof(ev.be_U.Name.Name));
        ev.be_U.Name.Name[sizeof(ev.be_U.Name.Name) - 1] = 0;
    } else {
        UBYTE fl = 0;

        ev.be_U.Found.ClassOfDevice = e->cod;
        ev.be_U.Found.Rssi = e->rssi;
        if (r && !(r->flags & CORE_RECF_PENDING) && (r->flags & (CORE_RECF_KEY_CLASSIC | CORE_RECF_KEY_LE)))
            fl |= BTDF_PAIRED;
        if (e->transports & CORE_TRANSPORT_LE)
            fl |= BTDF_LE;
        ev.be_U.Found.Flags = fl;
        ev.be_U.Found.Appearance = e->appearance;
        ev.be_U.Found.Profiles = (UWORD)e->profiles;
        ev.be_U.Found.Kind = core_kind_of(e->cod, e->appearance, e->profiles);
        memcpy(ev.be_U.Found.Name, tmp, sizeof(ev.be_U.Found.Name));
        ev.be_U.Found.Name[sizeof(ev.be_U.Found.Name) - 1] = 0;
        e->posted = 1;
        e->last_post_ms = core_now_ms();
        e->last_post_rssi = e->rssi;
    }
    core_post(&ev);
}

static void disc_maybe_post(struct CoreDiscEntry *e, BOOL name_changed)
{
    int d;

    if (!e->posted || name_changed) {
        disc_post(e, BTEV_DEVICE_FOUND);
        return;
    }
    d = (int)e->rssi - (int)e->last_post_rssi;
    if (d < 0)
        d = -d;
    if (d >= CORE_FOUND_RSSI_DELTA && core_now_ms() - e->last_post_ms >= CORE_FOUND_THROTTLE_MS)
        disc_post(e, BTEV_DEVICE_FOUND);
}

/* A name that came from the device also fills in an unnamed record. */
static void rec_name_from_device(const bd_addr_t a, UBYTE bd_type, const char *name)
{
    struct CoreRecord *r = core_rec_find(a, bd_type);

    if (!r || !name[0])
        return;
    if (strncmp(r->name, name, sizeof(r->name)) == 0 && (r->flags & CORE_RECF_NAME_VALID))
        return;
    strncpy(r->name, name, sizeof(r->name) - 1);
    r->name[sizeof(r->name) - 1] = 0;
    r->flags |= CORE_RECF_NAME_VALID;
    r->flags &= ~CORE_RECF_NAME_ASK;
    core_rec_changed(r, BTDEVCH_UPDATED);
}

/* ---- AD / EIR parsing ----------------------------------------------------- */

static BOOL entry_set_name(struct CoreDiscEntry *e, const uint8_t *s, UBYTE len, BOOL complete)
{
    char tmp[CORE_NAME_LEN];
    UBYTE n = len < CORE_NAME_LEN - 1 ? len : CORE_NAME_LEN - 1;

    if (e->name_state == CORE_NAME_COMPLETE && !complete)
        return FALSE;
    memcpy(tmp, s, n);
    tmp[n] = 0;
    n = (UBYTE)strlen(tmp);                 /* a NUL inside ends the name */
    if (n == 0)
        return FALSE;
    if (strcmp(tmp, e->name) == 0 && (!complete || e->name_state == CORE_NAME_COMPLETE))
        return FALSE;
    strcpy(e->name, tmp);
    e->name_state = complete ? CORE_NAME_COMPLETE : CORE_NAME_SHORT;
    return TRUE;
}

/* Returns the AD flags byte (0 when absent); *name_changed set on a new name. */
static UBYTE disc_parse_ad(struct CoreDiscEntry *e, const uint8_t *data, UBYTE len, BOOL *name_changed)
{
    ad_context_t ctx;
    UBYTE flags = 0;

    for (ad_iterator_init(&ctx, len, data); ad_iterator_has_more(&ctx); ad_iterator_next(&ctx)) {
        UBYTE type = ad_iterator_get_data_type(&ctx);
        UBYTE dlen = ad_iterator_get_data_len(&ctx);
        const uint8_t *d = ad_iterator_get_data(&ctx);

        switch (type) {
        case AD_FLAGS:
            if (dlen >= 1)
                flags = d[0] | 0x80;            /* 0x80: the field was present */
            break;
        case AD_UUID16_INC:
        case AD_UUID16_COMP: {
            UBYTE i;
            for (i = 0; i + 1 < dlen; i += 2) {
                UWORD u = (UWORD)(d[i] | (d[i + 1] << 8));
                e->profiles |= core_prof_match_uuid16(u);
                if (u == UUID_HID && (e->transports & CORE_TRANSPORT_LE) && core_prof_by_mask(BTPROF_HOGP))
                    e->profiles |= BTPROF_HOGP;
            }
            break;
        }
        case AD_NAME_SHORT:
        case AD_NAME_COMPLETE:
            if (entry_set_name(e, d, dlen, type == AD_NAME_COMPLETE))
                *name_changed = TRUE;
            break;
        case AD_APPEARANCE:
            if (dlen >= 2)
                e->appearance = (UWORD)(d[0] | (d[1] << 8));
            break;
        default:
            break;
        }
    }
    return flags;
}

/* ---- search and name phase ------------------------------------------------- */

static void disc_finish(BTErr err)
{
    struct BTEvent ev;
    struct IOBTReq *io = d_io;
    ULONG n = core_disc_count();
    UBYTE i;

    core_timer_stop(&d_timer);
    core_timer_stop(&d_phase_timer);
    d_state = DS_IDLE;
    d_io = NULL;
    d_name_retry = FALSE;
    for (i = 0; i < CORE_DISC_MAX; i++)
        if (core_disc[i].in_use && core_disc[i].name_state == CORE_NAME_ASKED)
            core_disc[i].name_state = CORE_NAME_FAILED;

    core_event_init(&ev, BTEV_INQUIRY_DONE, NULL, 0, HCI_CON_HANDLE_INVALID);
    ev.be_Status = err ? EV_STATUS(err) : 0;
    ev.be_Detail = (LONG)n;
    core_post(&ev);

    if (io)
        core_cmd_complete(io, err, n);
}

static void disc_phase_timeout(btstack_timer_source_t *t)
{
    UNUSED(t);
    CORE_LOG(BTLOG_INFO, "name phase timed out");
    disc_finish(BT_OK);
}

static void disc_name_timeout(btstack_timer_source_t *t)
{
    UBYTE i;

    UNUSED(t);
    if (d_state == DS_SEARCH) {                 /* LE scan time is over */
        if (d_le_run) {
            gap_stop_scan();
            d_le_run = FALSE;
        }
        d_le_done = TRUE;
        if (d_classic_done)
            disc_next_name();
        return;
    }
    if (d_state != DS_NAMES)
        return;
    if (d_name_retry) {                         /* retry after a refused request */
        d_name_retry = FALSE;
        disc_next_name();
        return;
    }
    for (i = 0; i < CORE_DISC_MAX; i++)         /* guard of the outstanding request */
        if (core_disc[i].in_use && core_disc[i].name_state == CORE_NAME_ASKED) {
            core_disc[i].name_state = CORE_NAME_FAILED;
            CORE_LOG(BTLOG_INFO, "remote name request timed out");
        }
    disc_next_name();
}

static void disc_next_name(void)
{
    UBYTE i;

    if (d_state == DS_SEARCH) {
        d_state = DS_NAMES;
        core_timer_stop(&d_timer);
        core_timer_start(&d_phase_timer, CORE_NAME_PHASE_MS, disc_phase_timeout, NULL);
    }
    if (!(d_flags & BTINQF_NAMES)) {
        disc_finish(BT_OK);
        return;
    }
    for (i = 0; i < CORE_DISC_MAX; i++) {
        struct CoreDiscEntry *e = &core_disc[i];
        int st;

        if (!e->in_use || !(e->transports & CORE_TRANSPORT_CLASSIC) ||
            e->name_state == CORE_NAME_COMPLETE || e->name_state == CORE_NAME_FAILED)
            continue;
        memcpy(d_name_addr, e->addr, 6);
        st = gap_remote_name_request(e->addr, e->psrm, (UWORD)(e->clock_offset | 0x8000));
        if (st == 0) {
            e->name_state = CORE_NAME_ASKED;
            core_timer_start(&d_timer, CORE_NAME_GUARD_MS, disc_name_timeout, NULL);
            return;
        }
        if (++e->name_tries >= NAME_MAX_TRIES)
            e->name_state = CORE_NAME_FAILED;
        else
            e->name_state = CORE_NAME_SHORT == e->name_state ? CORE_NAME_SHORT : CORE_NAME_NONE;
        if (e->name_state != CORE_NAME_FAILED) {            /* a request of someone else is active */
            d_name_retry = TRUE;
            core_timer_start(&d_timer, NAME_RETRY_MS, disc_name_timeout, NULL);
            return;
        }
    }
    disc_finish(BT_OK);
}

static void disc_check_search_end(void)
{
    if (d_state == DS_SEARCH && d_classic_done && d_le_done)
        disc_next_name();
}

BTErr core_disc_start(ULONG inqf, ULONG seconds, struct IOBTReq *io)
{
    BTErr err = BT_OK;

    if (!core_is_powered())
        return BTERR_NOTREADY;
    if (d_state != DS_IDLE || core_pair_active())
        return BTERR_BUSY;

    if (seconds == 0)
        seconds = CORE_DISC_DEFAULT_S;
    if (seconds > CORE_DISC_MAX_S)
        seconds = CORE_DISC_MAX_S;
    if (!(inqf & (BTINQF_CLASSIC | BTINQF_LE)))
        inqf |= BTINQF_CLASSIC | BTINQF_LE;

    core_disc_cleanup();
    d_full_logged = FALSE;
    d_flags = (UBYTE)inqf;
    d_classic_run = d_le_run = FALSE;
    d_classic_done = d_le_done = TRUE;
    d_name_retry = FALSE;

    if (inqf & BTINQF_CLASSIC) {
        ULONG units = (seconds * 100 + 127) / 128;
        int st;

        if (units < 1)
            units = 1;
        if (units > 0x30)
            units = 0x30;
        gap_inquiry_set_lap((inqf & BTINQF_LIMITED) ? GAP_IAC_LIMITED_INQUIRY : GAP_IAC_GENERAL_INQUIRY);
        st = gap_inquiry_start((uint8_t)units);
        if (st == 0) {
            d_classic_run = TRUE;
            d_classic_done = FALSE;
            d_inq_stale = FALSE;
        } else {
            err = core_err_from_hci((UBYTE)st);
            CORE_LOG(BTLOG_WARN, "inquiry start failed: 0x%02x", (unsigned)st);
            if (!(inqf & BTINQF_LE))
                return err;
        }
    }
    if (inqf & BTINQF_LE) {
        gap_start_scan();
        d_le_run = TRUE;
        d_le_done = FALSE;
    }

    d_state = DS_SEARCH;
    d_io = io;
    if (d_le_run)
        core_timer_start(&d_timer, seconds * 1000, disc_name_timeout, NULL);
    CORE_LOG(BTLOG_INFO, "discovery started: flags 0x%02x, %lu s", (unsigned)inqf, (unsigned long)seconds);
    return io ? DEV_HELD : BT_OK;
}

void core_disc_stop(BTErr reason)
{
    if (d_state == DS_IDLE)
        return;
    if (d_classic_run && !d_classic_done) {
        if (gap_inquiry_stop() == 0)
            d_inq_stale = TRUE;
    }
    if (d_le_run)
        gap_stop_scan();
    d_classic_run = d_le_run = FALSE;
    d_classic_done = d_le_done = TRUE;
    disc_finish(reason);
}

/* ---- results ---------------------------------------------------------------- */

static void disc_classic_result(const bd_addr_t a, ULONG cod, UBYTE psrm, UWORD clock, int rssi,
                                const uint8_t *eir, UBYTE eir_len,
                                const uint8_t *name, UBYTE name_len)
{
    struct CoreDiscEntry *e;
    BOOL name_changed = FALSE;

    if (d_state != DS_SEARCH)
        return;
    e = disc_find(a, BD_ADDR_TYPE_ACL);
    if (!e)
        e = disc_add(a, BD_ADDR_TYPE_ACL);
    if (!e)
        return;
    e->transports |= CORE_TRANSPORT_CLASSIC;
    if (cod)
        e->cod = cod;
    e->psrm = psrm;
    e->clock_offset = clock;
    if (rssi != RSSI_UNKNOWN)
        e->rssi = (BYTE)rssi;
    if (name && name_len && e->name_state != CORE_NAME_COMPLETE)
        name_changed |= entry_set_name(e, name, name_len, FALSE);
    if (eir && eir_len)
        disc_parse_ad(e, eir, eir_len, &name_changed);
    core_prof_hints(e);
    disc_maybe_post(e, name_changed);
}

static void disc_le_report(const uint8_t *pkt)
{
    bd_addr_t a;
    UBYTE atype = gap_event_advertising_report_get_address_type(pkt);
    UBYTE evtype = gap_event_advertising_report_get_advertising_event_type(pkt);
    UBYTE dlen = gap_event_advertising_report_get_data_length(pkt);
    const uint8_t *data = gap_event_advertising_report_get_data(pkt);
    struct CoreDiscEntry *e;
    BOOL name_changed = FALSE;
    UBYTE flags;

    if (d_state != DS_SEARCH || !(d_flags & BTINQF_LE))
        return;
    gap_event_advertising_report_get_address(pkt, a);
    e = disc_find(a, atype);
    if (!e) {
        struct CoreRecord *r = core_rec_find(a, atype);
        BOOL known = r && !(r->flags & CORE_RECF_PENDING);
        UBYTE need = (d_flags & BTINQF_LIMITED) ? ADF_LIMITED : (ADF_LIMITED | ADF_GENERAL);
        struct CoreDiscEntry probe;

        if (evtype == 4 && !known)                  /* scan response without its advertisement */
            return;
        if (!known) {
            memset(&probe, 0, sizeof(probe));
            probe.transports = CORE_TRANSPORT_LE;
            flags = disc_parse_ad(&probe, data, dlen, &name_changed);
            name_changed = FALSE;
            if (!(flags & need))
                return;
        }
        e = disc_add(a, atype);
        if (!e)
            return;
    }
    e->transports |= CORE_TRANSPORT_LE;
    e->rssi = gap_event_advertising_report_get_rssi(pkt);
    disc_parse_ad(e, data, dlen, &name_changed);
    core_prof_hints(e);
    disc_maybe_post(e, name_changed);
}

static void disc_name_complete(const uint8_t *pkt, uint16_t size)
{
    bd_addr_t a;
    UBYTE status = hci_event_remote_name_request_complete_get_status(pkt);
    struct CoreDiscEntry *e;
    BOOL ours;

    hci_event_remote_name_request_complete_get_bd_addr(pkt, a);
    e = disc_find(a, BD_ADDR_TYPE_ACL);
    ours = d_state == DS_NAMES && memcmp(a, d_name_addr, 6) == 0 && e && e->name_state == CORE_NAME_ASKED;

    if (status == 0) {
        char tmp[CORE_NAME_LEN];
        const char *raw = hci_event_remote_name_request_complete_get_remote_name(pkt);
        ULONG max = size > 9 ? (ULONG)(size - 9) : 0;
        ULONG n = strnlen(raw, max < CORE_NAME_LEN - 1 ? max : CORE_NAME_LEN - 1);

        memcpy(tmp, raw, n);
        tmp[n] = 0;
        if (n) {
            struct CoreDiscEntry fake;
            struct CoreDiscEntry *src = e;

            if (!src) {                         /* name of a device that is not in the cache: only the record */
                rec_name_from_device(a, BD_ADDR_TYPE_ACL, tmp);
                memset(&fake, 0, sizeof(fake));
                memcpy(fake.addr, a, 6);
                fake.addr_type = BD_ADDR_TYPE_ACL;
                strcpy(fake.name, tmp);
                src = &fake;
            } else {
                strcpy(e->name, tmp);
                e->name_state = CORE_NAME_COMPLETE;
                rec_name_from_device(a, BD_ADDR_TYPE_ACL, tmp);
            }
            disc_post(src, BTEV_NAME);
            if (e && e->posted)
                e->last_post_ms = core_now_ms();
        } else if (e && ours) {
            e->name_state = CORE_NAME_FAILED;
        }
    } else if (e && ours) {
        e->name_state = (++e->name_tries >= NAME_MAX_TRIES) ? CORE_NAME_FAILED : CORE_NAME_NONE;
    }

    if (d_state == DS_NAMES && (ours || d_name_retry)) {
        d_name_retry = FALSE;
        core_timer_stop(&d_timer);
        disc_next_name();
    }
}

void core_disc_on_event(const uint8_t *pkt, uint16_t size)
{
    bd_addr_t a;

    switch (hci_event_packet_get_type(pkt)) {
    case GAP_EVENT_INQUIRY_RESULT: {
        const uint8_t *name = NULL;
        UBYTE name_len = 0;
        int rssi = RSSI_UNKNOWN;

        gap_event_inquiry_result_get_bd_addr(pkt, a);
        if (gap_event_inquiry_result_get_rssi_available(pkt))
            rssi = gap_event_inquiry_result_get_rssi(pkt);
        if (gap_event_inquiry_result_get_name_available(pkt)) {
            name = gap_event_inquiry_result_get_name(pkt);
            name_len = gap_event_inquiry_result_get_name_len(pkt);
        }
        disc_classic_result(a, gap_event_inquiry_result_get_class_of_device(pkt),
                            gap_event_inquiry_result_get_page_scan_repetition_mode(pkt),
                            gap_event_inquiry_result_get_clock_offset(pkt), rssi,
                            NULL, 0, name, name_len);
        break;
    }
    case HCI_EVENT_EXTENDED_INQUIRY_RESPONSE: {
        UBYTE len;

        if (size <= EIR_OFFSET)
            break;
        len = (UBYTE)((size - EIR_OFFSET) < EIR_MAX ? (size - EIR_OFFSET) : EIR_MAX);
        hci_event_extended_inquiry_response_get_bd_addr(pkt, a);
        disc_classic_result(a, hci_event_extended_inquiry_response_get_class_of_device(pkt),
                            hci_event_extended_inquiry_response_get_page_scan_repetition_mode(pkt),
                            hci_event_extended_inquiry_response_get_clock_offset(pkt),
                            hci_event_extended_inquiry_response_get_rssi(pkt),
                            pkt + EIR_OFFSET, len, NULL, 0);
        break;
    }
    case GAP_EVENT_ADVERTISING_REPORT:
        disc_le_report(pkt);
        break;
    case GAP_EVENT_INQUIRY_COMPLETE:
        if (d_inq_stale) {
            d_inq_stale = FALSE;
            break;
        }
        if (d_state == DS_SEARCH && d_classic_run) {
            d_classic_run = FALSE;
            d_classic_done = TRUE;
            disc_check_search_end();
        }
        break;
    case HCI_EVENT_REMOTE_NAME_REQUEST_COMPLETE:
        disc_name_complete(pkt, size);
        break;
    default:
        break;
    }
}
