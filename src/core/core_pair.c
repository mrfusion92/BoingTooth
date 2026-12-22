/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#include "btstack_config.h"
#include "core_int.h"
#include "btstack_util.h"
#include "btstack_event.h"
#include "ble/le_device_db.h"
#include "ble/sm.h"
#include "ble/gatt_client.h"
#include "bluetooth_gatt.h"

/*
 * core_pair.c: pairing sessions (classic SSP / legacy PIN and LE SM), the
 * answers of BTCMD_PAIRREPLY, service authorisation requests and unpair.
 *
 * One session at a time: BTstack keeps a single pending classic reply.
 * The device record of a pairing is created when the bond exists, so a failed
 * pairing leaves nothing behind. Requests that need the user become
 * BTEV_PAIR_REQUEST events; BTCMD_PAIRREPLY answers them.
 */

#define EV_STATUS(e)   ((WORD)(BTERR_IS_HCI(e) ? (e) : err_to_ioerr(e)))

#define RECF_USER_OFF  0x40             /* same RAM-only record flag as core_conn.c */

#define IO_NO_INPUT_NO_OUTPUT  3
#define COD_MAJOR_PERIPHERAL   0x05
#define COD_KEYBOARD_BIT       0x40
#define LINGER_MS              CORE_PROF_STEP_MS
#define SM_REASON_NOT_SUPPORTED 0x05

struct CorePairing core_pairing;

static char   pin_buf[CORE_PIN_MAX + 1];            /* gap_pin_code_response keeps the pointer */
static char   pin_default[] = "0000";

/* classic facts that arrive before the session exists */
static bd_addr_t c_io_addr;
static UBYTE  c_io, c_auth;
static BOOL   c_io_valid;
static bd_addr_t c_cod_addr;
static ULONG  c_cod;
static BOOL   c_cod_valid;

static bd_addr_t ghost_addr;                        /* an aborted local pairing that BTstack still runs */
static BOOL   ghost;
static BOOL   timed_out;
static UBYTE  digits;
static bd_addr_t linger_addr;
static UBYTE  linger_type;
static BOOL   linger_set;
static btstack_timer_source_t le_timer, linger_timer, bond_timer;
static BOOL   bond_wait;                            /* gap_dedicated_bonding() waits for another page to end */

static void finish(BTErr err);
static void post_pair_event(UWORD type, UBYTE method, ULONG value, UBYTE reqflags, UBYTE ndigits);
static void send_answer(UBYTE pp, BOOL accept, ULONG passkey, const char *pin, ULONG pin_len);
static void profiles_done(const bd_addr_t a, ULONG mask, BTErr err);

/* ---- helpers --------------------------------------------------------------- */

static BOOL have_agent(void)
{
    return dev_have_listener(BTEVM_PAIRING);
}

static ULONG next_id(void)
{
    if (++core_state.req_id == 0)
        core_state.req_id = 1;
    return core_state.req_id;
}

static BOOL same_addr(const bd_addr_t a)
{
    return core_pairing.active && memcmp(core_pairing.addr, a, 6) == 0;
}

BOOL core_pair_active(void)
{
    return core_pairing.active != 0;
}

BOOL core_pair_waiting(const bd_addr_t a)
{
    return bond_wait && same_addr(a);
}

static void get_name(const bd_addr_t a, UBYTE bt, char *out, ULONG size)
{
    const struct CoreDiscEntry *d;

    if (core_device_get_name(a, bt, out, size))
        return;
    out[0] = 0;
    d = core_disc_lookup(a, bt);
    if (d && d->name[0])
        core_utf8_to_latin1(out, size, d->name, CORE_NAME_LEN);
}

static ULONG get_cod(const bd_addr_t a, UBYTE bt)
{
    struct CoreRecord *r = core_rec_find(a, bt);
    const struct CoreDiscEntry *d;

    if (c_cod_valid && memcmp(c_cod_addr, a, 6) == 0)
        return c_cod;
    if (r && r->cod)
        return r->cod;
    d = core_disc_lookup(a, bt);
    return d ? d->cod : 0;
}

static BOOL records_ok(const bd_addr_t a, UBYTE bt)
{
    return core_rec_find(a, bt) != NULL || core_rec_count() < CORE_MAX_DEVICES;
}

/* Policy of 7.3 for a session that does not exist yet (or is the same device). */
static BOOL allowed(const bd_addr_t a, UBYTE bt, BOOL local)
{
    struct CoreLink *l;

    if (!core_is_powered())
        return FALSE;
    if (core_pairing.active && !same_addr(a))
        return FALSE;
    if (!records_ok(a, bt))
        return FALSE;
    if (local)
        return TRUE;
    l = core_link_find(a, bt);
    if (l && !l->incoming)
        return TRUE;
    if (bt != BD_ADDR_TYPE_ACL)
        return TRUE;                                /* LE links are always created by us */
    return core_pairable();
}

BOOL core_pair_allowed(const bd_addr_t a, UBYTE bd_type)
{
    return allowed(a, bd_type, FALSE);
}

static void pairing_clear_timers(void)
{
    core_timer_stop(&core_pairing.reply_timer);
    core_timer_stop(&core_pairing.guard_timer);
    core_timer_stop(&le_timer);
    core_timer_stop(&bond_timer);
    bond_wait = FALSE;
}

static void guard_timeout(btstack_timer_source_t *t)
{
    UNUSED(t);
    CORE_LOG(BTLOG_WARN, "pairing guard expired");
    if (core_pairing.active && core_pairing.handle != HCI_CON_HANDLE_INVALID)
        gap_disconnect(core_pairing.handle);
    finish(BTERR_TIMEOUT);
}

/* A pending authorization has no session (active == 0), so a new session can
   start while its reply timer runs: the memset below would corrupt BTstack's
   timer list. Ends the question first, as the timeout path does. */
static void sess_drop_pending(void)
{
    UBYTE pp = core_pairing.pending;

    core_timer_stop(&core_pairing.reply_timer);
    core_timer_stop(&core_pairing.guard_timer);
    if (pp == PP_NONE)
        return;
    post_pair_event(BTEV_PAIR_CANCEL, core_pairing.method, 0, core_pairing.reqflags, 0);
    core_pairing.pending = PP_NONE;
    if (pp != PP_AUTHORIZE)
        send_answer(pp, FALSE, 0, NULL, 0);
}

static void sess_begin(const bd_addr_t a, UBYTE bt, BOOL local, hci_con_handle_t handle, ULONG pflags, struct IOBTReq *io)
{
    sess_drop_pending();
    memset(&core_pairing, 0, sizeof(core_pairing));
    core_pairing.active = 1;
    core_pairing.transport = core_transport_of(bt);
    core_pairing.addr_type = bt;
    core_pairing.local = local;
    core_pairing.state = (local && handle == HCI_CON_HANDLE_INVALID) ? PS_LINK : PS_AUTH;
    memcpy(core_pairing.addr, a, 6);
    core_pairing.handle = handle;
    core_pairing.pflags = pflags;
    core_pairing.io = io;
    timed_out = FALSE;
    digits = 0;
    if (c_io_valid && memcmp(c_io_addr, a, 6) == 0) {
        core_pairing.remote_io = c_io;
        core_pairing.remote_auth = c_auth;
    }
    core_disc_stop(BTERR_ABORTED);
    core_timer_start(&core_pairing.guard_timer, CORE_PAIR_GUARD_MS, guard_timeout, NULL);
    core_info_update();
}

/* ---- events towards the user ----------------------------------------------------- */

static void post_pair_event(UWORD type, UBYTE method, ULONG value, UBYTE reqflags, UBYTE ndigits)
{
    struct BTEvent ev;
    char name[sizeof(ev.be_U.Pair.Name)];

    core_event_init(&ev, type, core_pairing.addr, core_pairing.addr_type, core_pairing.handle);
    ev.be_Detail = (LONG)core_pairing.id;
    ev.be_U.Pair.Method = method;
    ev.be_U.Pair.Flags = reqflags;
    ev.be_U.Pair.Digits = ndigits;
    ev.be_U.Pair.Value = value;
    ev.be_U.Pair.ClassOfDevice = get_cod(core_pairing.addr, core_pairing.addr_type);
    get_name(core_pairing.addr, core_pairing.addr_type, name, sizeof(name));
    memcpy(ev.be_U.Pair.Name, name, sizeof(name));
    ev.be_U.Pair.Name[sizeof(name) - 1] = 0;
    core_post(&ev);
}

static UBYTE base_reqflags(void)
{
    UBYTE f = 0;
    if (!core_pairing.local)
        f |= BTPAIRF_INCOMING;
    if (core_pairing.transport == CORE_TRANSPORT_LE)
        f |= BTPAIRF_LE;
    return f;
}

/* ---- answers into BTstack ----------------------------------------------------------- */

static void send_answer(UBYTE pp, BOOL accept, ULONG passkey, const char *pin, ULONG pin_len)
{
    bd_addr_t a;
    hci_con_handle_t h = core_pairing.handle;

    memcpy(a, core_pairing.addr, 6);
    switch (pp) {
    case PP_SSP_CONFIRM:
        if (accept) gap_ssp_confirmation_response(a); else gap_ssp_confirmation_negative(a);
        break;
    case PP_SSP_PASSKEY:
        if (accept) gap_ssp_passkey_response(a, passkey); else gap_ssp_passkey_negative(a);
        break;
    case PP_PIN:
        if (accept) {
            if (pin_len > CORE_PIN_MAX)
                pin_len = CORE_PIN_MAX;
            memcpy(pin_buf, pin, pin_len);
            pin_buf[pin_len] = 0;
            gap_pin_code_response(a, pin_buf);
        } else {
            gap_pin_code_negative(a);
        }
        break;
    case PP_SM_JUSTWORKS:
        if (accept) sm_just_works_confirm(h); else sm_bonding_decline(h);
        break;
    case PP_SM_NUMERIC:
        if (accept) sm_numeric_comparison_confirm(h); else sm_bonding_decline(h);
        break;
    case PP_SM_PASSKEY:
        if (accept) sm_passkey_input(h, passkey); else sm_bonding_decline(h);
        break;
    case PP_SM_DISPLAY:
        if (!accept) {
            if (core_pairing.transport == CORE_TRANSPORT_LE)
                sm_bonding_decline(h);
            else if (h != HCI_CON_HANDLE_INVALID)
                gap_disconnect(h);
        }
        break;
    default:
        break;
    }
}

static void reply_timeout(btstack_timer_source_t *t)
{
    UBYTE pp = core_pairing.pending;

    UNUSED(t);
    if (pp == PP_NONE)
        return;
    post_pair_event(BTEV_PAIR_CANCEL, core_pairing.method, 0, core_pairing.reqflags, 0);
    core_pairing.pending = PP_NONE;
    if (pp == PP_AUTHORIZE) {
        memset(&core_pairing.addr, 0, 6);
        return;
    }
    timed_out = TRUE;
    send_answer(pp, FALSE, 0, NULL, 0);
}

/* Posts a request that needs the user; the answer arrives with BTCMD_PAIRREPLY. */
static void ask_user(UBYTE pp, UBYTE method, ULONG value, UBYTE ndigits, UBYTE extra_flags)
{
    UBYTE reqflags = (UBYTE)(base_reqflags() | extra_flags);

    core_pairing.id = next_id();
    core_pairing.pending = pp;
    core_pairing.method = method;
    core_pairing.value = value;
    core_pairing.reqflags = reqflags;
    core_pairing.state = PS_WAIT_USER;
    post_pair_event(BTEV_PAIR_REQUEST, method, value, reqflags, ndigits);
    if (pp != PP_SM_DISPLAY)
        core_timer_start(&core_pairing.reply_timer, CORE_PAIR_REPLY_MS, reply_timeout, NULL);
}

/* Just Works / numeric comparison without or with a question. */
static void confirm_request(UBYTE pp_ok, BOOL justworks, ULONG value)
{
    BOOL mitm = (core_pairing.pflags & BTPAIRF_MITM) != 0;

    if (justworks) {
        BOOL auto_ok = core_pairing.local || core_state.pairing_mode == BTPAIRMODE_AUTO;

        if (core_pairing.local && mitm) {
            send_answer(pp_ok, FALSE, 0, NULL, 0);
            return;
        }
        if (auto_ok) {
            send_answer(pp_ok, TRUE, 0, NULL, 0);
            return;
        }
        if (!have_agent()) {
            send_answer(pp_ok, FALSE, 0, NULL, 0);
            return;
        }
        ask_user(pp_ok, BTPAIRM_JUSTWORKS, 0, 0, 0);
        return;
    }
    if (!have_agent()) {
        send_answer(pp_ok, FALSE, 0, NULL, 0);
        return;
    }
    ask_user(pp_ok, BTPAIRM_NUMERIC, value, 6, 0);
}

BTErr core_pair_reply(const UBYTE addr[6], ULONG request_id, ULONG accept, ULONG passkey, const char *pin, ULONG pin_len)
{
    UBYTE pp = core_pairing.pending;
    BOOL ok = accept == BTPR_ACCEPT;

    if (pp == PP_NONE || memcmp(core_pairing.addr, addr, 6) != 0)
        return BTERR_NOTFOUND;
    if (request_id != 0 && request_id != core_pairing.id)
        return BTERR_NOTFOUND;
    if (ok && (pp == PP_SSP_PASSKEY || pp == PP_SM_PASSKEY) && passkey > 999999)
        return BTERR_BADPARAM;
    if (ok && pp == PP_PIN && (!pin || pin_len == 0 || pin_len > CORE_PIN_MAX))
        return BTERR_BADPARAM;

    core_timer_stop(&core_pairing.reply_timer);
    core_pairing.pending = PP_NONE;

    if (pp == PP_AUTHORIZE) {
        struct CoreRecord *r = core_rec_find(core_pairing.addr, core_pairing.addr_type);

        if (ok && r) {
            r->flags |= CORE_RECF_TRUSTED;
            core_rec_changed(r, BTDEVCH_UPDATED);
        }
        return BT_OK;
    }
    core_pairing.state = PS_AUTH;
    send_answer(pp, ok, passkey, pin, pin_len);
    return BT_OK;
}

/* A service asked for a connection of a paired, untrusted device inside the visible window. */
void core_pair_post_authorize(const bd_addr_t a, UBYTE bd_type, const struct CoreProfile *p)
{
    struct BTEvent ev;
    char name[sizeof(ev.be_U.Pair.Name)];

    if (core_pairing.active || core_pairing.pending != PP_NONE || !have_agent())
        return;
    memset(&core_pairing, 0, sizeof(core_pairing));
    memcpy(core_pairing.addr, a, 6);
    core_pairing.addr_type = bd_type;
    core_pairing.id = next_id();
    core_pairing.pending = PP_AUTHORIZE;
    core_pairing.method = BTPAIRM_AUTHORIZE;
    core_pairing.handle = HCI_CON_HANDLE_INVALID;
    core_pairing.transport = core_transport_of(bd_type);

    core_event_init(&ev, BTEV_PAIR_REQUEST, a, bd_type, HCI_CON_HANDLE_INVALID);
    ev.be_Detail = (LONG)core_pairing.id;
    ev.be_Profile = 0;
    {
        ULONG m = p->mask;
        UBYTE i;
        for (i = 0; i < 32; i++)
            if (m & (1UL << i)) {
                ev.be_Profile = i;
                break;
            }
    }
    ev.be_U.Pair.Method = BTPAIRM_AUTHORIZE;
    ev.be_U.Pair.ClassOfDevice = get_cod(a, bd_type);
    get_name(a, bd_type, name, sizeof(name));
    memcpy(ev.be_U.Pair.Name, name, sizeof(name));
    ev.be_U.Pair.Name[sizeof(name) - 1] = 0;
    core_post(&ev);
    core_timer_start(&core_pairing.reply_timer, CORE_PAIR_REPLY_MS, reply_timeout, NULL);
}

void core_pair_agent_gone(APTR opener)
{
    if (core_pairing.pending != PP_NONE && !have_agent()) {
        UBYTE pp = core_pairing.pending;

        core_timer_stop(&core_pairing.reply_timer);
        core_pairing.pending = PP_NONE;
        if (pp != PP_AUTHORIZE)
            send_answer(pp, FALSE, 0, NULL, 0);
    }
    if (core_pairing.active && core_pairing.io && dev_opener(core_pairing.io) == opener)
        core_pair_abort(BTERR_ABORTED);
}

/* ---- finishing -------------------------------------------------------------------------- */

static void linger_timeout(btstack_timer_source_t *t)
{
    struct CoreLink *l;
    UBYTE i;

    UNUSED(t);
    if (!linger_set)
        return;
    linger_set = FALSE;
    l = core_link_find(linger_addr, linger_type);
    if (!l || l->prof_connected)
        return;
    for (i = 0; i < CORE_MAX_DEVICES; i++)
        if (core_jobs[i].in_use && core_addr_same(core_jobs[i].addr, core_jobs[i].addr_type, linger_addr, linger_type))
            return;
    gap_disconnect(l->handle);
}

/* After a successful bonding the dedicated-bonding link stays up; close it when nothing uses it. */
static void linger_start(const bd_addr_t a, UBYTE bt)
{
    memcpy(linger_addr, a, 6);
    linger_type = bt;
    linger_set = TRUE;
    core_timer_start(&linger_timer, LINGER_MS, linger_timeout, NULL);
}

static void finish(BTErr err)
{
    struct BTEvent ev;
    struct IOBTReq *io;
    struct CoreRecord *r;
    bd_addr_t a;
    UBYTE bt;
    ULONG profiles = 0;
    hci_con_handle_t h;
    BOOL local;

    if (!core_pairing.active)
        return;
    if (timed_out && err != BT_OK)
        err = BTERR_TIMEOUT;
    if (err != BT_OK)                               /* the user sees only a general text: keep the code */
        CORE_LOG(BTLOG_WARN, "pairing with %s failed: %s (%ld)", bd_addr_to_str(core_pairing.addr),
                 err_name(err), (long)err);

    pairing_clear_timers();
    io = core_pairing.io;
    local = core_pairing.local;
    h = core_pairing.handle;
    bt = core_pairing.addr_type;
    memcpy(a, core_pairing.addr, 6);

    if (core_pairing.pending != PP_NONE && core_pairing.pending != PP_AUTHORIZE)
        post_pair_event(BTEV_PAIR_CANCEL, core_pairing.method, 0, core_pairing.reqflags, 0);

    r = core_rec_find(a, bt);
    if (r && !(r->flags & CORE_RECF_PENDING))
        profiles = r->profiles;
    if (err != BT_OK) {
        if (r && (r->flags & CORE_RECF_PENDING))
            core_rec_remove(r);
        if (h != HCI_CON_HANDLE_INVALID && local)
            gap_disconnect(h);
        if (bt != BD_ADDR_TYPE_ACL && h == HCI_CON_HANDLE_INVALID)
            gap_connect_cancel();
    }

    core_event_init(&ev, BTEV_PAIR_DONE, a, bt, h);
    ev.be_Status = err ? EV_STATUS(err) : 0;
    ev.be_Detail = err;
    ev.be_U.Pair.Flags = base_reqflags();
    ev.be_U.Pair.Value = profiles;
    ev.be_U.Pair.ClassOfDevice = get_cod(a, bt);
    get_name(a, bt, ev.be_U.Pair.Name, sizeof(ev.be_U.Pair.Name));
    core_post(&ev);

    if (err == BT_OK && bt == BD_ADDR_TYPE_ACL && local)
        linger_start(a, bt);

    memset(&core_pairing, 0, sizeof(core_pairing));
    core_info_update();
    core_le_whitelist_restore();

    if (io) {
        io->iobt_Handle = h == HCI_CON_HANDLE_INVALID ? BT_NO_HANDLE : h;
        core_cmd_complete(io, err, profiles);
    }
}

void core_pair_abort(BTErr why)
{
    if (!core_pairing.active)
        return;
    if (core_pairing.pending != PP_NONE && core_pairing.pending != PP_AUTHORIZE) {
        UBYTE pp = core_pairing.pending;

        core_timer_stop(&core_pairing.reply_timer);
        core_pairing.pending = PP_NONE;
        send_answer(pp, FALSE, 0, NULL, 0);
    }
    if (core_pairing.local && core_pairing.transport == CORE_TRANSPORT_CLASSIC &&
        core_pairing.state <= PS_AUTH && core_pairing.handle == HCI_CON_HANDLE_INVALID && !bond_wait) {
        memcpy(ghost_addr, core_pairing.addr, 6);   /* BTstack still pages: refuse what follows */
        ghost = TRUE;
    }
    if (core_pairing.handle != HCI_CON_HANDLE_INVALID && core_pairing.state != PS_PROFILES)
        gap_disconnect(core_pairing.handle);
    finish(why);
}

/* ---- success: record, profile detection ----------------------------------------------------- */

static void name_event(const bd_addr_t a, UBYTE bt, const char *utf8)
{
    struct BTEvent ev;
    char tmp[CORE_NAME_LEN];

    core_event_init(&ev, BTEV_NAME, a, bt, HCI_CON_HANDLE_INVALID);
    core_utf8_to_latin1(tmp, sizeof(tmp), utf8, CORE_NAME_LEN);
    memcpy(ev.be_U.Name.Name, tmp, sizeof(ev.be_U.Name.Name));
    ev.be_U.Name.Name[sizeof(ev.be_U.Name.Name) - 1] = 0;
    core_post(&ev);
}

static BOOL finalize_record(void)
{
    struct CoreRecord *r;
    const struct CoreDiscEntry *d;
    BOOL created;
    UBYTE bt = core_pairing.addr_type;
    bd_addr_t a;

    memcpy(a, core_pairing.addr, 6);
    r = core_rec_find(a, bt);
    created = r == NULL || (r->flags & CORE_RECF_PENDING);
    if (!r)
        r = core_rec_create(a, bt);
    if (!r)
        return FALSE;
    r->flags &= ~(CORE_RECF_PENDING | RECF_USER_OFF);
    r->flags |= CORE_RECF_TRUSTED;
    r->transports |= core_transport_of(bt);
    if (core_pairing.transport == CORE_TRANSPORT_LE)
        r->flags |= CORE_RECF_KEY_LE;
    else
        r->flags |= CORE_RECF_KEY_CLASSIC;

    d = core_disc_lookup(a, bt);
    if (core_pairing.transport == CORE_TRANSPORT_CLASSIC) {
        ULONG cod = get_cod(a, bt);
        if (cod)
            r->cod = cod;
    }
    if (d) {
        if (d->appearance)
            r->appearance = d->appearance;
        r->profiles |= d->profiles;
        if (d->name[0] && d->name_state == CORE_NAME_COMPLETE) {
            strncpy(r->name, d->name, sizeof(r->name) - 1);
            r->name[sizeof(r->name) - 1] = 0;
            r->flags |= CORE_RECF_NAME_VALID;
        }
    }
    r->autoconnect = core_rec_default_autoconnect(r);
    core_rec_changed(r, created ? BTDEVCH_ADDED : BTDEVCH_UPDATED);
    return TRUE;
}

static void le_name_handler(uint8_t packet_type, uint16_t channel, uint8_t *packet, uint16_t size)
{
    UNUSED(channel);
    UNUSED(size);

    if (packet_type != HCI_EVENT_PACKET || !core_pairing.active || core_pairing.state != PS_PROFILES)
        return;
    switch (hci_event_packet_get_type(packet)) {
    case GATT_EVENT_CHARACTERISTIC_VALUE_QUERY_RESULT: {
        char tmp[CORE_NAME_LEN];
        UWORD n = gatt_event_characteristic_value_query_result_get_value_length(packet);
        struct CoreRecord *r = core_rec_find(core_pairing.addr, core_pairing.addr_type);

        if (n >= CORE_NAME_LEN)
            n = CORE_NAME_LEN - 1;
        memcpy(tmp, gatt_event_characteristic_value_query_result_get_value(packet), n);
        tmp[n] = 0;
        if (r && tmp[0]) {
            strcpy(r->name, tmp);
            r->flags |= CORE_RECF_NAME_VALID;
            r->flags &= ~CORE_RECF_NAME_ASK;
            core_rec_changed(r, BTDEVCH_UPDATED);
            name_event(r->addr, r->addr_type, tmp);
        }
        break;
    }
    case GATT_EVENT_QUERY_COMPLETE:
        core_timer_stop(&le_timer);
        profiles_done(core_pairing.addr, 0, BT_OK);
        break;
    default:
        break;
    }
}

static void le_name_timeout(btstack_timer_source_t *t)
{
    UNUSED(t);
    if (core_pairing.active && core_pairing.state == PS_PROFILES)
        profiles_done(core_pairing.addr, 0, BTERR_TIMEOUT);
}

static void profiles_done(const bd_addr_t a, ULONG mask, BTErr err)
{
    struct CoreRecord *r;

    UNUSED(err);
    if (!core_pairing.active || core_pairing.state != PS_PROFILES || memcmp(core_pairing.addr, a, 6) != 0)
        return;
    if (mask)
        core_device_add_profiles(a, core_pairing.addr_type, mask);
    r = core_rec_find(core_pairing.addr, core_pairing.addr_type);
    if (r && core_pairing.local && !(core_pairing.pflags & BTPAIRF_NOCONNECT))
        core_conn_connect(r->addr, r->addr_type, 0, JOB_PAIRED, NULL);
    finish(BT_OK);
}

static void sdp_done(const bd_addr_t a, ULONG mask, BTErr err)
{
    profiles_done(a, mask, err);
}

/* The bond exists: record, then name / profile detection. */
static void bonded_ok(void)
{
    struct CoreRecord *r;

    if (core_pairing.state == PS_PROFILES)
        return;
    core_pairing.bonded = 1;
    core_timer_stop(&core_pairing.reply_timer);
    if (!finalize_record()) {
        finish(BTERR_LIMIT);
        return;
    }
    core_pairing.state = PS_PROFILES;
    r = core_rec_find(core_pairing.addr, core_pairing.addr_type);

    if (core_pairing.transport == CORE_TRANSPORT_CLASSIC) {
        if (r && !(r->flags & CORE_RECF_NAME_VALID))
            gap_remote_name_request(core_pairing.addr, 0, 0);       /* answered in core_disc.c */
        if (core_prof_sdp_discover(core_pairing.addr, sdp_done) != BT_OK)
            profiles_done(core_pairing.addr, 0, BTERR_LIMIT);
        return;
    }
    if (r && !(r->flags & CORE_RECF_NAME_VALID) && core_pairing.handle != HCI_CON_HANDLE_INVALID) {
        if (gatt_client_read_value_of_characteristics_by_uuid16(le_name_handler, core_pairing.handle, 0x0001, 0xFFFF,
                                                                ORG_BLUETOOTH_CHARACTERISTIC_GAP_DEVICE_NAME) == 0) {
            core_timer_start(&le_timer, CORE_LE_NAME_MS, le_name_timeout, NULL);
            return;
        }
    }
    profiles_done(core_pairing.addr, 0, BT_OK);
}

/* ---- start --------------------------------------------------------------------------------- */

static void drop_bond(struct CoreRecord *r)
{
    bd_addr_t a;

    memcpy(a, r->addr, 6);
    if (r->flags & CORE_RECF_KEY_CLASSIC)
        gap_drop_link_key_for_bd_addr(a);
    if (r->flags & CORE_RECF_KEY_LE) {
        if (r->addr_type == BD_ADDR_TYPE_LE_RANDOM) {
            gap_delete_bonding(BD_ADDR_TYPE_LE_RANDOM, a);
        } else {
            gap_delete_bonding(BD_ADDR_TYPE_LE_PUBLIC, a);
        }
    }
    r->flags &= ~(CORE_RECF_KEY_CLASSIC | CORE_RECF_KEY_LE);
}

static void le_connect_timeout(btstack_timer_source_t *t)
{
    UNUSED(t);
    if (core_pairing.active && core_pairing.state == PS_LINK) {
        gap_connect_cancel();
        finish(BTERR_TIMEOUT);
    }
}

/* An outgoing classic connection is being set up. The controller pages one device
   at a time and BTstack does not serialise its create-connection commands
   (ENABLE_HCI_SERIALIZED_CONTROLLER_OPERATIONS keeps the command buffer reserved
   for ever with an asynchronous transport such as H4, so it is not an option). */
static BOOL classic_paging(void)
{
    btstack_linked_list_iterator_t it;

    hci_connections_get_iterator(&it);
    while (btstack_linked_list_iterator_has_next(&it)) {
        const hci_connection_t *c = (const hci_connection_t *)btstack_linked_list_iterator_next(&it);

        if (c->address_type == BD_ADDR_TYPE_ACL &&
            (c->state == SEND_CREATE_CONNECTION || c->state == SENT_CREATE_CONNECTION))
            return TRUE;
    }
    return FALSE;
}

static void bond_timeout(btstack_timer_source_t *t)
{
    bd_addr_t a;
    int st;

    UNUSED(t);
    if (!bond_wait)
        return;
    if (classic_paging()) {                         /* ends by itself: page timeout, 5 s */
        core_timer_start(&bond_timer, CORE_PAIR_WAIT_MS, bond_timeout, NULL);
        return;
    }
    bond_wait = FALSE;
    memcpy(a, core_pairing.addr, 6);
    st = gap_dedicated_bonding(a, 0);
    if (st != 0)
        finish(core_err_from_hci((UBYTE)st));
}

BTErr core_pair_start(const bd_addr_t a, UBYTE bd_type, ULONG pflags, struct IOBTReq *io)
{
    struct CoreRecord *r;
    BOOL le = bd_type != BD_ADDR_TYPE_ACL || (pflags & BTPAIRF_LE);
    UBYTE bt = le ? (bd_type == BD_ADDR_TYPE_ACL ? BD_ADDR_TYPE_LE_PUBLIC : bd_type) : BD_ADDR_TYPE_ACL;
    bd_addr_t addr;
    hci_con_handle_t h = HCI_CON_HANDLE_INVALID;
    struct CoreLink *l;

    if (!core_is_powered())
        return BTERR_NOTREADY;
    if (core_pairing.active || core_pairing.pending != PP_NONE)
        return BTERR_BUSY;
    if (!records_ok(a, bt))
        return BTERR_LIMIT;

    memcpy(addr, a, 6);
    core_disc_stop(BTERR_ABORTED);
    ghost = FALSE;

    r = core_rec_find(a, bt);
    if (r) {
        core_conn_cancel(r->addr, r->addr_type);
        drop_bond(r);
    }
    l = core_link_find(a, bt);
    if (l)
        h = l->handle;

    sess_begin(addr, bt, TRUE, h, pflags, io);

    if (!le) {
        int st;

        if (classic_paging()) {                     /* e.g. the reconnection of an absent headset */
            CORE_LOG(BTLOG_INFO, "pairing waits for another connection attempt");
            bond_wait = TRUE;
            core_timer_start(&bond_timer, CORE_PAIR_WAIT_MS, bond_timeout, NULL);
            return io ? DEV_HELD : BT_OK;
        }
        st = gap_dedicated_bonding(addr, 0);

        if (st != 0) {
            BTErr e = core_err_from_hci((UBYTE)st);

            core_pairing.io = NULL;                 /* reported by the return value */
            finish(e);
            return e;
        }
        return io ? DEV_HELD : BT_OK;
    }

    gap_auto_connection_stop_all();
    if (h != HCI_CON_HANDLE_INVALID) {
        core_pairing.state = PS_AUTH;
        sm_request_pairing(h);
    } else {
        UBYTE st = gap_connect(addr, bt);

        if (st) {
            BTErr e = core_err_from_hci(st);
            core_pairing.io = NULL;                 /* reported by the return value */
            finish(e);
            return e;
        }
        core_timer_start(&le_timer, CORE_LE_CONNECT_MS, le_connect_timeout, NULL);
    }
    return io ? DEV_HELD : BT_OK;
}

/* ---- classic events -------------------------------------------------------------------------- */

static BOOL begin_remote(const bd_addr_t a, UBYTE bt)
{
    struct CoreLink *l;

    if (same_addr(a))
        return TRUE;
    if (!allowed(a, bt, FALSE))
        return FALSE;
    l = core_link_find(a, bt);
    sess_begin(a, bt, FALSE, l ? l->handle : HCI_CON_HANDLE_INVALID, 0, NULL);
    return TRUE;
}

static BOOL is_ghost(const bd_addr_t a)
{
    return ghost && memcmp(ghost_addr, a, 6) == 0;
}

static void classic_io_cap_request(const uint8_t *pkt)
{
    bd_addr_t a;

    hci_event_io_capability_request_get_bd_addr(pkt, a);
    if (is_ghost(a) || !begin_remote(a, BD_ADDR_TYPE_ACL)) {
        gap_ssp_io_capabilities_negative(a);
        return;
    }
    core_pairing.state = PS_AUTH;
    gap_ssp_io_capabilities_response(a);
}

static void classic_confirmation(const uint8_t *pkt)
{
    bd_addr_t a;
    BOOL jw;

    hci_event_user_confirmation_request_get_bd_addr(pkt, a);
    if (is_ghost(a) || !same_addr(a)) {
        gap_ssp_confirmation_negative(a);
        return;
    }
    jw = core_pairing.remote_io == IO_NO_INPUT_NO_OUTPUT;
    confirm_request(PP_SSP_CONFIRM, jw, hci_event_user_confirmation_request_get_numeric_value(pkt));
}

static void classic_passkey_request(const uint8_t *pkt)
{
    bd_addr_t a;

    hci_event_user_passkey_request_get_bd_addr(pkt, a);
    if (is_ghost(a) || !same_addr(a) || !have_agent()) {
        gap_ssp_passkey_negative(a);
        return;
    }
    ask_user(PP_SSP_PASSKEY, BTPAIRM_PASSKEY_ENTRY, 0, 6, 0);
}

static void classic_passkey_notification(const uint8_t *pkt)
{
    bd_addr_t a;

    hci_event_user_passkey_notification_get_bd_addr(pkt, a);
    if (!same_addr(a) || !have_agent())
        return;
    digits = 0;
    ask_user(PP_SM_DISPLAY, BTPAIRM_PASSKEY_DISPLAY, hci_event_user_passkey_notification_get_numeric_value(pkt), 6, 0);
}

static void keypress(UBYTE kind)
{
    switch (kind) {
    case 1: if (digits < 255) digits++; break;      /* entered */
    case 2: if (digits) digits--; break;            /* erased */
    case 3: digits = 0; break;                      /* cleared */
    default: break;                                 /* started / completed */
    }
    post_pair_event(BTEV_PAIR_KEYPRESS, core_pairing.method, core_pairing.value, base_reqflags(), digits);
}

static void classic_pin_request(const uint8_t *pkt)
{
    bd_addr_t a;
    ULONG cod;

    hci_event_pin_code_request_get_bd_addr(pkt, a);
    if (is_ghost(a)) {
        gap_pin_code_negative(a);
        return;
    }
    if (!begin_remote(a, BD_ADDR_TYPE_ACL)) {
        gap_pin_code_negative(a);
        return;
    }
    core_pairing.state = PS_AUTH;
    if (core_pairing.local && (core_pairing.pflags & BTPAIRF_PIN0000)) {
        gap_pin_code_response(a, pin_default);
        return;
    }
    if (!core_state.legacy_pin || !have_agent()) {
        gap_pin_code_negative(a);
        return;
    }
    cod = get_cod(a, BD_ADDR_TYPE_ACL);
    if (((cod >> 8) & 0x1F) == COD_MAJOR_PERIPHERAL && (cod & COD_KEYBOARD_BIT)) {
        ULONG pin = core_prng(1000000);
        core_pairing.id = 0;
        ask_user(PP_PIN, BTPAIRM_PIN, pin, 6, BTPAIRF_TYPEONDEVICE);
    } else {
        ask_user(PP_PIN, BTPAIRM_PIN, 0, 0, 0);
    }
}

static void classic_auth_complete(const uint8_t *pkt)
{
    hci_con_handle_t h = hci_event_authentication_complete_get_connection_handle(pkt);
    UBYTE status = hci_event_authentication_complete_get_status(pkt);
    struct CoreLink *l;

    if (status != ERROR_CODE_PIN_OR_KEY_MISSING || core_pairing.active)
        return;
    l = core_link_by_handle(h);
    if (!l || l->transport != CORE_TRANSPORT_CLASSIC)
        return;
    CORE_LOG(BTLOG_WARN, "classic bond lost");
    {
        struct BTEvent ev;
        struct CoreRecord *r = core_rec_find(l->addr, BD_ADDR_TYPE_ACL);

        core_event_init(&ev, BTEV_PAIR_DONE, l->addr, BD_ADDR_TYPE_ACL, h);
        ev.be_Status = EV_STATUS(BTERR_NOTPAIRED);
        ev.be_Detail = BTERR_NOTPAIRED;
        get_name(l->addr, BD_ADDR_TYPE_ACL, ev.be_U.Pair.Name, sizeof(ev.be_U.Pair.Name));
        core_post(&ev);
        if (r) {
            r->flags &= ~CORE_RECF_KEY_CLASSIC;
            core_rec_changed(r, BTDEVCH_UPDATED);
        }
    }
    gap_disconnect(h);
}

/* ---- unpair ---------------------------------------------------------------------------------------- */

struct UnpEnt {
    bd_addr_t addr;
    UBYTE type;
    UBYTE prepped;
    struct IOBTReq *io;
};

static struct UnpEnt uq[CORE_MAX_DEVICES];
static UBYTE uq_n;
static BOOL up_all;
static struct IOBTReq *up_all_io;
static BOOL up_waiting;
static BOOL up_force;
static hci_con_handle_t up_gone = HCI_CON_HANDLE_INVALID;
static btstack_timer_source_t up_timer;

static void unp_step(void);

static UBYTE le_type_of_type(UBYTE t)
{
    return t == BD_ADDR_TYPE_LE_RANDOM ? BD_ADDR_TYPE_LE_RANDOM : BD_ADDR_TYPE_LE_PUBLIC;
}

static struct CoreLink *unp_link(const struct UnpEnt *e, UBYTE which)
{
    struct CoreLink *l = core_link_find(e->addr, which == 0 ? BD_ADDR_TYPE_ACL : le_type_of_type(e->type));

    if (l && l->handle == up_gone)
        return NULL;
    return l;
}

static void unp_remove_device(struct UnpEnt *e)
{
    struct CoreRecord *r = core_rec_find(e->addr, e->type);
    struct BTEvent ev;
    bd_addr_t a;
    UBYTE rt;

    memcpy(a, e->addr, 6);
    if (r) {
        rt = r->addr_type;
        gap_drop_link_key_for_bd_addr(a);
        gap_delete_bonding(le_type_of_type(rt), a);
        if (rt == BD_ADDR_TYPE_ACL)
            gap_delete_bonding(BD_ADDR_TYPE_LE_RANDOM, a);
        core_prof_device_removed(a, rt);
        core_event_init(&ev, BTEV_DEVICE_CHANGED, a, rt, HCI_CON_HANDLE_INVALID);
        ev.be_U.Device.Change = BTDEVCH_REMOVED;
        core_rec_remove(r);
        core_post(&ev);
        core_store_schedule();
    }
    core_info_update();
}

static void unp_clear_orphans(void)
{
    int n = le_device_db_max_count(), i;

    gap_delete_all_link_keys();
    for (i = 0; i < n; i++) {
        int type = BD_ADDR_TYPE_UNKNOWN;
        bd_addr_t a;
        sm_key_t irk;

        le_device_db_info(i, &type, a, irk);
        if (type == BD_ADDR_TYPE_LE_PUBLIC || type == BD_ADDR_TYPE_LE_RANDOM)
            gap_delete_bonding((bd_addr_type_t)type, a);
    }
}

static void unp_timeout(btstack_timer_source_t *t)
{
    UNUSED(t);
    CORE_LOG(BTLOG_WARN, "unpair: link did not drop in time");
    up_force = TRUE;
    up_waiting = FALSE;
    unp_step();
}

static void unp_step(void)
{
    while (!up_waiting) {
        struct UnpEnt *e;
        struct CoreRecord *r;
        BOOL linked = FALSE;
        UBYTE w;

        if (uq_n == 0) {
            if (up_all) {
                struct IOBTReq *io = up_all_io;
                up_all = FALSE;
                up_all_io = NULL;
                unp_clear_orphans();
                if (io)
                    core_cmd_complete(io, BT_OK, 0);
            }
            return;
        }
        e = &uq[0];
        r = core_rec_find(e->addr, e->type);
        if (!r) {
            struct IOBTReq *io = e->io;
            memmove(&uq[0], &uq[1], (uq_n - 1) * sizeof(uq[0]));
            uq_n--;
            up_force = FALSE;
            if (io)
                core_cmd_complete(io, BTERR_NOTFOUND, 0);
            continue;
        }
        if (!e->prepped) {
            e->prepped = 1;
            if (core_pairing.active && same_addr(e->addr))
                core_pair_abort(BTERR_ABORTED);
            core_conn_cancel(e->addr, e->type);
            gap_auto_connection_stop(le_type_of_type(r->addr_type), e->addr);
            core_prof_unpairing(e->addr, r->addr_type);
        }
        for (w = 0; w < 2; w++) {
            struct CoreLink *l = unp_link(e, w);

            if (!l)
                continue;
            linked = TRUE;
            if (l->state != CORE_LINK_DISCONNECTING)
                core_conn_disconnect(l->addr, l->addr_type, 0, NULL);
        }
        if (linked && !up_force) {
            up_waiting = TRUE;
            core_timer_start(&up_timer, CORE_DISC_REQ_GUARD_MS, unp_timeout, NULL);
            return;
        }
        {
            struct IOBTReq *io = e->io;
            struct UnpEnt copy = *e;

            memmove(&uq[0], &uq[1], (uq_n - 1) * sizeof(uq[0]));
            uq_n--;
            up_force = FALSE;
            unp_remove_device(&copy);
            if (io)
                core_cmd_complete(io, BT_OK, 0);
        }
    }
}

static BOOL unp_queued(const bd_addr_t a, UBYTE t)
{
    UBYTE i;
    for (i = 0; i < uq_n; i++)
        if (core_addr_same(uq[i].addr, uq[i].type, a, t))
            return TRUE;
    return FALSE;
}

BTErr core_unpair(const bd_addr_t a, UBYTE bd_type, ULONG flags, struct IOBTReq *io)
{
    UWORD i;
    BOOL held = FALSE;

    if (flags & BTUNPAIRF_ALL) {
        if (io && up_all_io)
            return BTERR_BUSY;
        for (i = 0; i < CORE_MAX_DEVICES; i++) {
            struct CoreRecord *r = &core_records[i];

            if (r->in_use && !(r->flags & CORE_RECF_PENDING) && !unp_queued(r->addr, r->addr_type)) {
                memcpy(uq[uq_n].addr, r->addr, 6);
                uq[uq_n].type = r->addr_type;
                uq[uq_n].prepped = 0;
                uq[uq_n].io = NULL;
                uq_n++;
            }
        }
        up_all = TRUE;
        up_all_io = io;
        held = io != NULL;
    } else {
        struct CoreRecord *r = core_rec_find(a, bd_type);
        UBYTE k;

        if (!r)
            return BTERR_NOTFOUND;
        for (k = 0; k < uq_n; k++)
            if (core_addr_same(uq[k].addr, uq[k].type, r->addr, r->addr_type)) {
                if (io && uq[k].io)
                    return BTERR_BUSY;
                if (io) {
                    uq[k].io = io;
                    held = TRUE;
                }
                break;
            }
        if (k == uq_n) {
            memcpy(uq[uq_n].addr, r->addr, 6);
            uq[uq_n].type = r->addr_type;
            uq[uq_n].prepped = 0;
            uq[uq_n].io = io;
            uq_n++;
            held = io != NULL;
        }
    }
    unp_step();
    /* A device without a link is forgotten inside unp_step(), which has then
       already replied to the request: BT_OK here would reply a second time and
       corrupt the client's reply port. DEV_HELD is right in both cases, the
       dispatcher holds only a request that is still active. */
    return held ? DEV_HELD : BT_OK;
}

void core_unpair_abort_all(BTErr why)
{
    UBYTE k;
    struct IOBTReq *io;

    core_timer_stop(&up_timer);
    up_waiting = FALSE;
    for (k = 0; k < uq_n; k++) {
        io = uq[k].io;
        uq[k].io = NULL;
        if (io)
            core_cmd_complete(io, why, 0);
    }
    uq_n = 0;
    io = up_all_io;
    up_all_io = NULL;
    up_all = FALSE;
    if (io)
        core_cmd_complete(io, why, 0);
}

BTErr core_device_unpair(const bd_addr_t addr, UBYTE addr_type)
{
    return core_unpair(addr, addr_type, 0, NULL);
}

/* ---- event entry points ----------------------------------------------------------------------------- */

static void link_gone(const uint8_t *pkt)
{
    hci_con_handle_t h = hci_event_disconnection_complete_get_connection_handle(pkt);
    UBYTE reason = hci_event_disconnection_complete_get_reason(pkt);

    if (core_pairing.active && core_pairing.handle == h && core_pairing.state != PS_PROFILES) {
        BTErr e = core_err_from_hci(reason);

        if (e == BT_OK || e == BTERR_NOTCONNECTED)
            e = BTERR_CONNFAIL;
        finish(e);
    } else if (core_pairing.active && core_pairing.handle == h) {
        finish(BT_OK);                               /* bonded already: the link only went away */
    }
    if (ghost) {
        struct CoreLink *l = core_link_by_handle(h);
        if (!l || memcmp(l->addr, ghost_addr, 6) == 0)
            ghost = FALSE;
    }
    if (up_waiting) {
        up_gone = h;
        up_waiting = FALSE;
        core_timer_stop(&up_timer);
        unp_step();
        up_gone = HCI_CON_HANDLE_INVALID;
    }
}

void core_pair_on_event(const uint8_t *pkt, uint16_t size)
{
    bd_addr_t a;

    UNUSED(size);
    switch (hci_event_packet_get_type(pkt)) {
    case HCI_EVENT_CONNECTION_REQUEST:
        hci_event_connection_request_get_bd_addr(pkt, c_cod_addr);
        c_cod = hci_event_connection_request_get_class_of_device(pkt);
        c_cod_valid = TRUE;
        break;
    case HCI_EVENT_IO_CAPABILITY_RESPONSE:
        hci_event_io_capability_response_get_bd_addr(pkt, c_io_addr);
        c_io = hci_event_io_capability_response_get_io_capability(pkt);
        c_auth = hci_event_io_capability_response_get_authentication_requirements(pkt);
        c_io_valid = TRUE;
        if (same_addr(c_io_addr)) {
            core_pairing.remote_io = c_io;
            core_pairing.remote_auth = c_auth;
        }
        break;
    case HCI_EVENT_IO_CAPABILITY_REQUEST:
        classic_io_cap_request(pkt);
        break;
    case HCI_EVENT_USER_CONFIRMATION_REQUEST:
        classic_confirmation(pkt);
        break;
    case HCI_EVENT_USER_PASSKEY_REQUEST:
        classic_passkey_request(pkt);
        break;
    case HCI_EVENT_USER_PASSKEY_NOTIFICATION:
        classic_passkey_notification(pkt);
        break;
    case HCI_EVENT_KEYPRESS_NOTIFICATION:
        hci_event_keypress_notification_get_bd_addr(pkt, a);
        if (same_addr(a))
            keypress(hci_event_keypress_notification_get_notification_type(pkt));
        break;
    case HCI_EVENT_PIN_CODE_REQUEST:
        classic_pin_request(pkt);
        break;
    case HCI_EVENT_AUTHENTICATION_COMPLETE:
        classic_auth_complete(pkt);
        break;
    case GAP_EVENT_PAIRING_STARTED:
        gap_event_pairing_started_get_bd_addr(pkt, a);
        if (!same_addr(a) && !is_ghost(a)) {
            if (!begin_remote(a, BD_ADDR_TYPE_ACL))
                gap_disconnect(gap_event_pairing_started_get_con_handle(pkt));
        }
        if (same_addr(a)) {
            core_pairing.handle = gap_event_pairing_started_get_con_handle(pkt);
            if (core_pairing.state == PS_LINK)
                core_pairing.state = PS_AUTH;
        }
        break;
    case GAP_EVENT_PAIRING_COMPLETE:
        gap_event_pairing_complete_get_bd_addr(pkt, a);
        if (is_ghost(a))
            break;
        if (same_addr(a) && core_pairing.transport == CORE_TRANSPORT_CLASSIC) {
            UBYTE status = gap_event_pairing_complete_get_status(pkt);

            if (status == 0) {
                link_key_t key;
                link_key_type_t type;
                bd_addr_t k;

                /* Simple Pairing Complete comes before Link Key Notification: without a
                 * key yet, wait for the notification or the end of the dedicated bonding. */
                memcpy(k, a, 6);
                if (gap_get_link_key_for_bd_addr(k, key, &type))
                    bonded_ok();
            } else {
                finish(core_err_from_hci(status));
            }
        }
        break;
    case HCI_EVENT_LINK_KEY_NOTIFICATION:
        /* same layout as the link key request; hci.c stored the key before passing it on */
        hci_event_link_key_request_get_bd_addr(pkt, a);
        if (same_addr(a) && core_pairing.transport == CORE_TRANSPORT_CLASSIC) {
            link_key_t key;
            link_key_type_t type;

            if (gap_get_link_key_for_bd_addr(a, key, &type))
                bonded_ok();
        }
        break;
    case GAP_EVENT_DEDICATED_BONDING_COMPLETED:
        gap_event_dedicated_bonding_completed_get_address(pkt, a);
        if (same_addr(a) && core_pairing.state != PS_PROFILES) {
            UBYTE status = gap_event_dedicated_bonding_completed_get_status(pkt);
            link_key_t key;
            link_key_type_t type;

            if (status != 0)
                finish(core_err_from_hci(status));
            else if (gap_get_link_key_for_bd_addr(a, key, &type))
                bonded_ok();
            else
                finish(BTERR_AUTHFAIL);
        }
        break;
    case HCI_EVENT_DISCONNECTION_COMPLETE:
        if (hci_event_disconnection_complete_get_status(pkt) == 0)
            link_gone(pkt);
        break;
    case HCI_EVENT_META_GAP:
        if (hci_event_gap_meta_get_subevent_code(pkt) == GAP_SUBEVENT_LE_CONNECTION_COMPLETE &&
            core_pairing.active && core_pairing.local && core_pairing.state == PS_LINK &&
            core_pairing.transport == CORE_TRANSPORT_LE) {
            bd_addr_t pa;
            UBYTE status = gap_subevent_le_connection_complete_get_status(pkt);

            gap_subevent_le_connection_complete_get_peer_address(pkt, pa);
            if (memcmp(pa, core_pairing.addr, 6) != 0)
                break;
            core_timer_stop(&le_timer);
            if (status != 0) {
                finish(core_err_from_hci(status));
                break;
            }
            core_pairing.handle = gap_subevent_le_connection_complete_get_connection_handle(pkt);
            core_pairing.state = PS_AUTH;
            sm_request_pairing(core_pairing.handle);
        }
        break;
    default:
        break;
    }
}

/* ---- LE (SM) events -------------------------------------------------------------------------------------- */

static BOOL sm_session(hci_con_handle_t h, const bd_addr_t a, UBYTE addr_type)
{
    UBYTE bt = core_addr_bd_type(core_addr_api_type(addr_type));

    if (core_pairing.active) {
        if (core_pairing.transport != CORE_TRANSPORT_LE || memcmp(core_pairing.addr, a, 6) != 0)
            return FALSE;
        core_pairing.handle = h;
        return TRUE;
    }
    if (!allowed(a, bt, FALSE))
        return FALSE;
    sess_begin(a, bt, FALSE, h, 0, NULL);
    return TRUE;
}

void core_pair_on_sm_event(const uint8_t *pkt, uint16_t size)
{
    bd_addr_t a;
    hci_con_handle_t h;
    UBYTE t;

    UNUSED(size);
    switch (hci_event_packet_get_type(pkt)) {
    case SM_EVENT_JUST_WORKS_REQUEST:
        h = sm_event_just_works_request_get_handle(pkt);
        sm_event_just_works_request_get_address(pkt, a);
        t = sm_event_just_works_request_get_addr_type(pkt);
        if (!sm_session(h, a, t)) {
            sm_bonding_decline(h);
            break;
        }
        confirm_request(PP_SM_JUSTWORKS, TRUE, 0);
        break;
    case SM_EVENT_NUMERIC_COMPARISON_REQUEST:
        h = sm_event_numeric_comparison_request_get_handle(pkt);
        sm_event_numeric_comparison_request_get_address(pkt, a);
        t = sm_event_numeric_comparison_request_get_addr_type(pkt);
        if (!sm_session(h, a, t)) {
            sm_bonding_decline(h);
            break;
        }
        confirm_request(PP_SM_NUMERIC, FALSE, sm_event_numeric_comparison_request_get_passkey(pkt));
        break;
    case SM_EVENT_PASSKEY_DISPLAY_NUMBER:
        h = sm_event_passkey_display_number_get_handle(pkt);
        sm_event_passkey_display_number_get_address(pkt, a);
        t = sm_event_passkey_display_number_get_addr_type(pkt);
        if (!sm_session(h, a, t)) {
            sm_bonding_decline(h);
            break;
        }
        digits = 0;
        if (have_agent())
            ask_user(PP_SM_DISPLAY, BTPAIRM_PASSKEY_DISPLAY, sm_event_passkey_display_number_get_passkey(pkt), 6, 0);
        break;
    case SM_EVENT_PASSKEY_DISPLAY_CANCEL:
        if (core_pairing.active && core_pairing.pending == PP_SM_DISPLAY) {
            core_pairing.pending = PP_NONE;
            post_pair_event(BTEV_PAIR_CANCEL, core_pairing.method, 0, core_pairing.reqflags, 0);
        }
        break;
    case SM_EVENT_PASSKEY_INPUT_NUMBER:
        h = sm_event_passkey_input_number_get_handle(pkt);
        sm_event_passkey_input_number_get_address(pkt, a);
        t = sm_event_passkey_input_number_get_addr_type(pkt);
        if (!sm_session(h, a, t) || !have_agent()) {
            sm_bonding_decline(h);
            break;
        }
        ask_user(PP_SM_PASSKEY, BTPAIRM_PASSKEY_ENTRY, 0, 6, 0);
        break;
    case SM_EVENT_KEYPRESS_NOTIFICATION:
        if (core_pairing.active && core_pairing.handle == sm_event_keypress_notification_get_handle(pkt))
            keypress(sm_event_keypress_notification_get_action(pkt));
        break;
    case SM_EVENT_PAIRING_STARTED:
        h = sm_event_pairing_started_get_handle(pkt);
        sm_event_pairing_started_get_address(pkt, a);
        t = sm_event_pairing_started_get_addr_type(pkt);
        if (!sm_session(h, a, t))
            sm_bonding_decline(h);
        else if (core_pairing.state == PS_LINK)
            core_pairing.state = PS_AUTH;
        break;
    case SM_EVENT_IDENTITY_CREATED:
        h = sm_event_identity_created_get_handle(pkt);
        if (core_pairing.active && core_pairing.handle == h) {
            struct CoreLink *l = core_link_by_handle(h);
            bd_addr_t id;
            UBYTE it = core_addr_bd_type(core_addr_api_type(sm_event_identity_created_get_identity_addr_type(pkt)));

            sm_event_identity_created_get_identity_address(pkt, id);
            memcpy(core_pairing.addr, id, 6);
            core_pairing.addr_type = it;
            if (l) {
                memcpy(l->addr, id, 6);
                l->addr_type = it;
            }
        }
        break;
    case SM_EVENT_PAIRING_COMPLETE:
        h = sm_event_pairing_complete_get_handle(pkt);
        if (core_pairing.active && core_pairing.handle == h && core_pairing.transport == CORE_TRANSPORT_LE) {
            UBYTE status = sm_event_pairing_complete_get_status(pkt);

            if (status == 0) {
                if (sm_le_device_index(h) >= 0)
                    bonded_ok();
                else
                    finish(BTERR_AUTHFAIL);
            } else if (status == ERROR_CODE_AUTHENTICATION_FAILURE &&
                       sm_event_pairing_complete_get_reason(pkt) == SM_REASON_NOT_SUPPORTED) {
                finish(BTERR_REJECTED);
            } else {
                finish(core_err_from_hci(status));
            }
        }
        break;
    case SM_EVENT_REENCRYPTION_COMPLETE:
        if (sm_event_reencryption_complete_get_status(pkt) == ERROR_CODE_PIN_OR_KEY_MISSING && !core_pairing.active) {
            struct BTEvent ev;
            struct CoreRecord *r;

            h = sm_event_reencryption_complete_get_handle(pkt);
            sm_event_reencryption_complete_get_address(pkt, a);
            t = core_addr_bd_type(core_addr_api_type(sm_event_reencryption_complete_get_addr_type(pkt)));
            core_event_init(&ev, BTEV_PAIR_DONE, a, t, h);
            ev.be_Status = EV_STATUS(BTERR_NOTPAIRED);
            ev.be_Detail = BTERR_NOTPAIRED;
            get_name(a, t, ev.be_U.Pair.Name, sizeof(ev.be_U.Pair.Name));
            core_post(&ev);
            r = core_rec_find(a, t);
            if (r) {
                r->flags &= ~CORE_RECF_KEY_LE;
                core_rec_changed(r, BTDEVCH_UPDATED);
            }
            gap_disconnect(h);
        }
        break;
    default:
        break;
    }
}
