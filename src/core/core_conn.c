/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#include "btstack_config.h"
#include "core_int.h"
#include "btstack_util.h"
#include "btstack_event.h"

/*
 * core_conn.c: link table, acceptance filter, connect jobs, disconnect
 * requests, sniff policy, LE white-list arbiter and auto-reconnect.
 *
 * Jobs run one at a time in FIFO order. All advancing goes through job_timer
 * (a 0 ms timer when something happened), so a profile may report its state
 * from inside connect() without re-entering the scheduler.
 */

#define EV_STATUS(e)   ((WORD)(BTERR_IS_HCI(e) ? (e) : err_to_ioerr(e)))

#define RECF_USER_OFF  0x40             /* RAM only: user disconnected, no auto-reconnect until power-on / connect */

#define NO_JOB         0xFF
#define JP_IDLE        0
#define JP_LINK        1                /* waiting for the LE link */
#define JP_STEP        2                /* waiting for one profile */

#define TK_NONE        0
#define TK_ROLE        1
#define TK_SNIFF       2
#define TK_DISC        3                /* profiles had their time: gap_disconnect */
#define TK_GUARD       4                /* complete the request anyway */

#define INC_MARKS      4
#define POLL_MS        1000
#define DISC_GUARD_MS  CORE_DISC_REQ_GUARD_MS

struct CoreLink core_links[CORE_MAX_LINKS];
struct CoreJob  core_jobs[CORE_MAX_DEVICES];

struct Pend {                           /* a BTCMD_DISCONNECT (or an internal disconnect) */
    UBYTE in_use;
    UBYTE whole;
    ULONG mask;
    struct IOBTReq *io;
};

static struct Pend pend[CORE_MAX_LINKS];
static UBYTE link_tk[CORE_MAX_LINKS];

static UBYTE jq[CORE_MAX_DEVICES];      /* job indexes in FIFO order */
static UBYTE jq_n;
static UBYTE job_cur = NO_JOB;
static UBYTE job_phase;
static BOOL  step_wake;
static BOOL  le_direct;                 /* a direct LE connect of a job is outstanding */
static btstack_timer_source_t job_timer;

static bd_addr_t inc_addr[INC_MARKS];
static UBYTE inc_n;

static void job_run(void);
static void link_eval_sniff(struct CoreLink *l);
static void links_eval_sniff(void);

/* ---- small helpers ----------------------------------------------------------- */

static UBYTE link_idx(const struct CoreLink *l)
{
    return (UBYTE)(l - core_links);
}

static UBYTE prof_bit(ULONG mask)
{
    UBYTE i;
    for (i = 0; i < 32; i++)
        if (mask & (1UL << i))
            return i;
    return 0;
}

static ULONG prof_flag_mask(UWORD flag)
{
    ULONG m = 0;
    UBYTE i;
    for (i = 0; i < CORE_MAX_PROFILES; i++)
        if (core_profiles[i] && core_profile_enabled[i] && (core_profiles[i]->flags & flag))
            m |= core_profiles[i]->mask;
    return m;
}

static ULONG prof_transport_mask(UBYTE transport)
{
    ULONG m = 0;
    UBYTE i;
    for (i = 0; i < CORE_MAX_PROFILES; i++)
        if (core_profiles[i] && core_profiles[i]->transport == transport)
            m |= core_profiles[i]->mask;
    return m;
}

static ULONG prof_known_mask(void)
{
    ULONG m = 0;
    UBYTE i;
    for (i = 0; i < CORE_MAX_PROFILES; i++)
        if (core_profiles[i] && core_profile_enabled[i])
            m |= core_profiles[i]->mask;
    return m;
}

static UBYTE le_type_of(const struct CoreRecord *r)
{
    return r->addr_type == BD_ADDR_TYPE_LE_RANDOM ? BD_ADDR_TYPE_LE_RANDOM : BD_ADDR_TYPE_LE_PUBLIC;
}

/* The type a profile of this transport uses for the record. */
static UBYTE type_for(const struct CoreRecord *r, const struct CoreProfile *p)
{
    return p->transport == CORE_TRANSPORT_LE ? le_type_of(r) : BD_ADDR_TYPE_ACL;
}

struct CoreLink *core_link_find(const bd_addr_t a, UBYTE bd_type)
{
    UBYTE i, tr = core_transport_of(bd_type);
    for (i = 0; i < CORE_MAX_LINKS; i++)
        if (core_links[i].in_use && core_links[i].transport == tr &&
            core_addr_same(core_links[i].addr, core_links[i].addr_type, a, bd_type))
            return &core_links[i];
    return NULL;
}

struct CoreLink *core_link_by_handle(hci_con_handle_t h)
{
    UBYTE i;
    for (i = 0; i < CORE_MAX_LINKS; i++)
        if (core_links[i].in_use && core_links[i].handle == h)
            return &core_links[i];
    return NULL;
}

UBYTE core_link_count(void)
{
    UBYTE i, n = 0;
    for (i = 0; i < CORE_MAX_LINKS; i++)
        if (core_links[i].in_use)
            n++;
    return n;
}

BOOL core_link_connected(const bd_addr_t a, UBYTE bd_type)
{
    struct CoreLink *l = core_link_find(a, bd_type);
    return l && l->prof_connected != 0;
}

hci_con_handle_t core_link_handle(const bd_addr_t a, UBYTE bd_type)
{
    struct CoreLink *l = core_link_find(a, bd_type);
    return l ? l->handle : HCI_CON_HANDLE_INVALID;
}

const struct CoreProfile *core_profile_for_job(const struct CoreJob *j)
{
    return j ? j->current : NULL;
}

/* Handle of the first link of the device (classic first), BT_NO_HANDLE if none. */
static UWORD device_handle(const struct CoreRecord *r)
{
    struct CoreLink *l = core_link_find(r->addr, BD_ADDR_TYPE_ACL);
    if (!l)
        l = core_link_find(r->addr, le_type_of(r));
    return l ? l->handle : BT_NO_HANDLE;
}

/* ---- events -------------------------------------------------------------------- */

static void conn_info(const bd_addr_t a, UBYTE bd_type, ULONG *cod, UWORD *app, ULONG *profiles, char *name, ULONG nsize)
{
    struct CoreRecord *r = core_rec_find(a, bd_type);
    const struct CoreDiscEntry *d = core_disc_lookup(a, bd_type);

    *cod = 0;
    *app = 0;
    *profiles = 0;
    if (r) {
        *cod = r->cod;
        *app = r->appearance;
        *profiles = r->profiles;
    } else if (d) {
        *cod = d->cod;
        *app = d->appearance;
        *profiles = d->profiles;
    }
    if (!core_device_get_name(a, bd_type, name, nsize)) {
        name[0] = 0;
        if (d && d->name[0])
            core_utf8_to_latin1(name, nsize, d->name, CORE_NAME_LEN);
    }
}

static void conn_event(UWORD type, const struct CoreLink *l, ULONG profmask, WORD status, UWORD reason)
{
    struct BTEvent ev;
    ULONG cod, profiles;
    UWORD app;

    core_event_init(&ev, type, l->addr, l->addr_type, l->handle);
    conn_info(l->addr, l->addr_type, &cod, &app, &profiles, ev.be_U.Conn.Name, sizeof(ev.be_U.Conn.Name));
    ev.be_U.Conn.Profiles = (UWORD)l->prof_connected;
    ev.be_U.Conn.Reason = reason;
    ev.be_U.Conn.ClassOfDevice = cod;
    ev.be_U.Conn.Kind = core_kind_of(cod, app, profiles);
    if (profmask)
        ev.be_Profile = prof_bit(profmask);
    ev.be_Status = status;
    core_post(&ev);
}

static void rec_updated_event(struct CoreRecord *r)
{
    struct BTEvent ev;
    struct BTDeviceInfo info;

    core_event_init(&ev, BTEV_DEVICE_CHANGED, r->addr, r->addr_type, HCI_CON_HANDLE_INVALID);
    ev.be_U.Device.Change = BTDEVCH_UPDATED;
    core_rec_to_info(r, &info);
    ev.be_U.Device.Flags = info.bd_Flags;
    core_post(&ev);
}

/* ---- incoming marks and the accept filter ---------------------------------------------- */

static void inc_mark(const bd_addr_t a)
{
    UBYTE i;
    for (i = 0; i < inc_n; i++)
        if (memcmp(inc_addr[i], a, 6) == 0)
            return;
    if (inc_n == INC_MARKS) {
        memmove(inc_addr[0], inc_addr[1], (INC_MARKS - 1) * 6);
        inc_n--;
    }
    memcpy(inc_addr[inc_n++], a, 6);
}

static BOOL inc_take(const bd_addr_t a)
{
    UBYTE i;
    for (i = 0; i < inc_n; i++)
        if (memcmp(inc_addr[i], a, 6) == 0) {
            memmove(inc_addr[i], inc_addr[i + 1], (inc_n - i - 1) * 6);
            inc_n--;
            return TRUE;
        }
    return FALSE;
}

int core_conn_accept_filter(bd_addr_t a, hci_link_type_t t)
{
    struct CoreRecord *r;

    if (t != HCI_LINK_TYPE_ACL)
        return core_link_find(a, BD_ADDR_TYPE_ACL) != NULL;
    if (core_link_count() >= CORE_MAX_LINKS)
        return 0;
    if (core_pair_waiting(a))
        return 0;                                   /* we page it in a moment: one connection, not two */
    r = core_rec_find(a, BD_ADDR_TYPE_ACL);
    if (r && !(r->flags & CORE_RECF_PENDING)) {
        if (!core_rec_trusted(r))
            return 0;
    } else if (!(core_pairable() ||
                 (core_pair_active() && core_pairing.local && memcmp(core_pairing.addr, a, 6) == 0))) {
        return 0;
    }
    inc_mark(a);
    return 1;
}

/* ---- jobs ------------------------------------------------------------------------------ */

static void jq_remove(UBYTE idx)
{
    UBYTE i;
    for (i = 0; i < jq_n; i++)
        if (jq[i] == idx) {
            memmove(&jq[i], &jq[i + 1], jq_n - i - 1);
            jq_n--;
            return;
        }
}

static struct CoreJob *job_find(const bd_addr_t a, UBYTE bd_type)
{
    UBYTE i;
    for (i = 0; i < CORE_MAX_DEVICES; i++)
        if (core_jobs[i].in_use && core_addr_same(core_jobs[i].addr, core_jobs[i].addr_type, a, bd_type))
            return &core_jobs[i];
    return NULL;
}

static void job_complete_io(struct CoreJob *j, BTErr err)
{
    struct IOBTReq *io = j->io;
    struct CoreRecord *r;

    if (!io)
        return;
    j->io = NULL;
    r = core_rec_find(j->addr, j->addr_type);
    io->iobt_Handle = r ? device_handle(r) : BT_NO_HANDLE;
    core_cmd_complete(io, err, j->connected);
}

static void job_free(struct CoreJob *j)
{
    UBYTE idx = (UBYTE)(j - core_jobs);

    jq_remove(idx);
    if (job_cur == idx) {
        job_cur = NO_JOB;
        job_phase = JP_IDLE;
        step_wake = FALSE;
    }
    memset(j, 0, sizeof(*j));
}

static struct CoreJob *job_new(const bd_addr_t a, UBYTE bd_type, ULONG wanted, UBYTE reason,
                               struct IOBTReq *io, ULONG delay_ms)
{
    UBYTE i;
    struct CoreJob *j;

    for (i = 0; i < CORE_MAX_DEVICES; i++)
        if (!core_jobs[i].in_use)
            break;
    if (i == CORE_MAX_DEVICES)
        return NULL;
    j = &core_jobs[i];
    memset(j, 0, sizeof(*j));
    j->in_use = 1;
    j->addr_type = bd_type;
    memcpy(j->addr, a, 6);
    j->reason = reason;
    j->wanted = wanted;
    j->remaining = wanted;
    j->io = io;
    j->due_ms = core_now_ms() + delay_ms;
    jq[jq_n++] = i;
    return j;
}

static void job_timer_cb(btstack_timer_source_t *t);

static void job_arm(ULONG ms)
{
    core_timer_start(&job_timer, ms, job_timer_cb, NULL);
}

/* A job was added or changed: let the scheduler look, unless a job is running
   (job_end() looks again) so that the running step's timer is left alone. */
static void job_kick(void)
{
    if (job_cur == NO_JOB)
        job_arm(0);
}

static UWORD connf_of(const struct CoreJob *j, BOOL link_up)
{
    UWORD f = 0;

    switch (j->reason) {
    case JOB_USER:     f = CORE_CONNF_USER; break;
    case JOB_PAIRED:   f = CORE_CONNF_PAIRED; break;
    case JOB_INCOMING: f = CORE_CONNF_INCOMING; break;
    default:           f = CORE_CONNF_RECONNECT; break;
    }
    if (link_up)
        f |= CORE_CONNF_LINK_UP;
    return f;
}

static void job_end(struct CoreJob *j)
{
    BTErr err = BT_OK;
    BOOL retry = FALSE;
    ULONG delay = 0;
    struct CoreRecord *r = core_rec_find(j->addr, j->addr_type);

    if (j->connected == 0 && j->failed != 0) {
        if (j->reason == JOB_USER || j->reason == JOB_PAIRED) {
            err = j->first_error ? j->first_error : BTERR_CONNFAIL;
        } else if ((j->reason == JOB_POWERON || j->reason == JOB_LINKLOSS) &&
                   j->attempt + 1 < CORE_POWERON_TRIES && r && core_is_powered() &&
                   !(r->flags & RECF_USER_OFF)) {
            retry = TRUE;
            if (j->reason == JOB_POWERON)
                delay = j->attempt == 0 ? 5000 : 15000;
            else
                delay = j->attempt == 0 ? 10000 : 30000;
        }
    } else if (j->connected == 0 && j->unattempted != 0 && j->reason == JOB_USER) {
        err = BTERR_UNSUPPORTED;
    }

    job_cur = NO_JOB;
    job_phase = JP_IDLE;
    step_wake = FALSE;
    le_direct = FALSE;

    if (retry) {
        UBYTE idx = (UBYTE)(j - core_jobs);

        j->attempt++;
        j->remaining = j->failed;
        j->failed = 0;
        j->first_error = 0;
        j->current = NULL;
        j->due_ms = core_now_ms() + delay;
        jq_remove(idx);
        jq[jq_n++] = idx;
    } else {
        job_complete_io(j, err);
        job_free(j);
    }
    core_le_whitelist_restore();
    job_arm(0);
}

static void job_fail_bits(struct CoreJob *j, ULONG bits, BTErr err)
{
    j->failed |= bits;
    j->remaining &= ~bits;
    if (!j->first_error)
        j->first_error = err;
}

static void job_step(struct CoreJob *j)
{
    struct CoreRecord *r = core_rec_find(j->addr, j->addr_type);
    const struct CoreProfile *best = NULL;
    UBYTE i;

    if (!r || !core_is_powered()) {
        job_fail_bits(j, j->remaining, BTERR_NOTREADY);
        job_end(j);
        return;
    }
    j->current = NULL;
    for (i = 0; i < CORE_MAX_PROFILES; i++) {
        const struct CoreProfile *p = core_profiles[i];
        if (p && (p->mask & j->remaining) && (!best || p->priority < best->priority))
            best = p;
    }
    if (!best) {
        if (j->remaining) {                         /* profiles that are no longer registered */
            job_fail_bits(j, j->remaining, BTERR_UNSUPPORTED);
        }
        job_end(j);
        return;
    }

    {
        UBYTE bt = type_for(r, best);
        struct CoreLink *l = core_link_find(r->addr, bt);
        BTErr err;

        if (best->transport == CORE_TRANSPORT_LE && !l) {
            UBYTE st;

            if (core_pair_active() || core_link_count() >= CORE_MAX_LINKS) {
                job_fail_bits(j, prof_transport_mask(CORE_TRANSPORT_LE) & j->remaining, BTERR_BUSY);
                job_phase = JP_STEP;
                step_wake = TRUE;
                job_arm(0);
                return;
            }
            gap_auto_connection_stop_all();
            st = gap_connect(r->addr, bt);
            if (st) {
                job_fail_bits(j, prof_transport_mask(CORE_TRANSPORT_LE) & j->remaining, core_err_from_hci(st));
                core_le_whitelist_restore();
                step_wake = TRUE;
                job_phase = JP_STEP;
                job_arm(0);
                return;
            }
            le_direct = TRUE;
            job_phase = JP_LINK;
            job_arm(CORE_LE_CONNECT_MS);
            return;
        }

        if (!l && core_pair_active() && j->reason != JOB_PAIRED) {
            job_cur = NO_JOB;                       /* would page during a pairing: job_run() resumes it later */
            job_phase = JP_IDLE;
            job_arm(POLL_MS);
            return;
        }

        j->current = best;
        job_phase = JP_STEP;
        step_wake = FALSE;
        err = best->connect(r->addr, bt, connf_of(j, l != NULL));
        if (err == BTERR_UNSUPPORTED) {
            j->unattempted |= best->mask;
            j->remaining &= ~best->mask;
            j->current = NULL;
            step_wake = TRUE;
            job_arm(0);
            return;
        }
        if (err != BT_OK) {
            job_fail_bits(j, best->mask, err);
            j->current = NULL;
            step_wake = TRUE;
            job_arm(0);
            return;
        }
        if (!step_wake)                             /* the profile did not answer inside connect() */
            job_arm(CORE_PROF_STEP_MS);
    }
}

static void job_start(struct CoreJob *j)
{
    struct CoreRecord *r = core_rec_find(j->addr, j->addr_type);
    struct CoreLink *l;

    job_cur = (UBYTE)(j - core_jobs);
    job_phase = JP_STEP;
    step_wake = FALSE;
    j->current = NULL;
    if (r) {
        if (j->reason == JOB_USER)
            r->flags &= ~RECF_USER_OFF;
        l = core_link_find(r->addr, BD_ADDR_TYPE_ACL);
        if (l) {
            j->connected |= l->prof_connected & j->wanted;
            j->remaining &= ~l->prof_connected;
        }
        l = core_link_find(r->addr, le_type_of(r));
        if (l) {
            j->connected |= l->prof_connected & j->wanted;
            j->remaining &= ~l->prof_connected;
        }
    }
    job_step(j);
}

static void job_run(void)
{
    UBYTE i;
    ULONG now = core_now_ms();
    LONG wait = -1;
    BOOL blocked = FALSE;

    if (job_cur != NO_JOB || !core_is_powered())
        return;
    for (i = 0; i < jq_n; i++) {
        struct CoreJob *j = &core_jobs[jq[i]];
        LONG d = (LONG)(j->due_ms - now);

        if (d > 0) {
            if (wait < 0 || d < wait)
                wait = d;
            continue;
        }
        if (core_disc_active() || (core_pair_active() && j->reason != JOB_PAIRED)) {
            blocked = TRUE;                         /* waits without using an attempt */
            continue;
        }
        job_start(j);
        return;
    }
    if (blocked && (wait < 0 || wait > POLL_MS))
        wait = POLL_MS;
    if (wait >= 0)
        job_arm((ULONG)wait);
    else
        core_timer_stop(&job_timer);
}

static void job_timer_cb(btstack_timer_source_t *t)
{
    struct CoreJob *j;

    UNUSED(t);
    if (job_cur == NO_JOB) {
        job_run();
        return;
    }
    j = &core_jobs[job_cur];

    if (job_phase == JP_LINK) {                     /* LE connect timed out */
        gap_connect_cancel();
        le_direct = FALSE;
        job_fail_bits(j, prof_transport_mask(CORE_TRANSPORT_LE) & j->remaining, BTERR_TIMEOUT);
        core_le_whitelist_restore();
        job_step(j);
        return;
    }
    if (step_wake) {
        step_wake = FALSE;
        job_step(j);
        return;
    }
    if (j->current) {                               /* 20 s without an answer */
        CORE_LOG(BTLOG_WARN, "profile %s connect timed out", j->current->name);
        job_fail_bits(j, j->current->mask, BTERR_TIMEOUT);
        j->current = NULL;
    }
    job_step(j);
}

/* BTCMD_CONNECT, reconnects, JOB_PAIRED. */
LONG core_conn_connect(const bd_addr_t a, UBYTE bd_type, ULONG mask, UBYTE reason, struct IOBTReq *io)
{
    struct CoreRecord *r;
    struct CoreJob *j;
    ULONG wanted, known;
    BOOL user = reason == JOB_USER || reason == JOB_PAIRED;

    if (!core_is_powered())
        return BTERR_NOTREADY;
    r = core_rec_find(a, bd_type);
    if (!r)
        return BTERR_NOTFOUND;
    if (reason != JOB_PAIRED && core_pair_active())
        return BTERR_BUSY;

    known = prof_known_mask();
    if (mask)
        wanted = mask & r->profiles & known;
    else if (reason == JOB_USER)
        wanted = r->profiles & known;
    else
        wanted = r->autoconnect & known;
    if (wanted == 0)
        return user ? BTERR_UNSUPPORTED : BT_OK;

    j = job_find(r->addr, r->addr_type);
    if (j) {
        if (io && j->io)
            return BTERR_BUSY;
        if (job_cur == (UBYTE)(j - core_jobs))
            return user ? BTERR_BUSY : BT_OK;
        j->wanted |= wanted;
        j->remaining |= wanted;
        j->failed = 0;
        if (user) {
            j->reason = reason;
            j->due_ms = core_now_ms();
            j->attempt = 0;
        }
        if (io)
            j->io = io;
        job_kick();
        return io ? DEV_HELD : BT_OK;
    }

    /* Everything wanted is up already: nothing to do. */
    {
        ULONG up = 0;
        struct CoreLink *l = core_link_find(r->addr, BD_ADDR_TYPE_ACL);
        if (l)
            up |= l->prof_connected;
        l = core_link_find(r->addr, le_type_of(r));
        if (l)
            up |= l->prof_connected;
        if ((wanted & ~up) == 0 && user) {
            if (io) {
                io->iobt_Req.io_Actual = wanted;
                io->iobt_Handle = device_handle(r);
            }
            r->flags &= ~RECF_USER_OFF;
            return BT_OK;
        }
    }

    if (core_link_count() >= CORE_MAX_LINKS && !core_link_find(r->addr, BD_ADDR_TYPE_ACL) &&
        !core_link_find(r->addr, le_type_of(r)))
        return BTERR_LIMIT;

    j = job_new(r->addr, r->addr_type, wanted, reason, io, 0);
    if (!j)
        return BTERR_LIMIT;
    if (reason == JOB_USER)
        r->flags &= ~RECF_USER_OFF;
    job_kick();
    return io ? DEV_HELD : BT_OK;
}

void core_conn_cancel(const bd_addr_t a, UBYTE bd_type)
{
    struct CoreJob *j = job_find(a, bd_type);

    if (!j)
        return;
    if (job_cur == (UBYTE)(j - core_jobs) && job_phase == JP_LINK) {
        gap_connect_cancel();
        le_direct = FALSE;
        core_le_whitelist_restore();
    }
    job_complete_io(j, BTERR_CANCELLED);
    job_free(j);
    job_kick();
}

void core_conn_job_abort(struct IOBTReq *io)
{
    UBYTE i;

    for (i = 0; i < CORE_MAX_DEVICES; i++) {
        struct CoreJob *j = &core_jobs[i];

        if (!j->in_use || j->io != io)
            continue;
        /* Profiles that are already connected stay; a running profile step
           cannot be undone, the profile reports its result by itself. */
        j->io = NULL;
        io->iobt_Handle = BT_NO_HANDLE;
        core_cmd_complete(io, BTERR_ABORTED, j->connected);
        if (job_cur != i) {
            job_free(j);
        } else if (job_phase == JP_LINK) {
            gap_connect_cancel();
            le_direct = FALSE;
            job_free(j);
            core_le_whitelist_restore();
        } else {
            j->remaining = 0;
        }
        job_kick();
        return;
    }
    core_cmd_complete(io, BTERR_ABORTED, 0);
}

/* ---- LE white list -------------------------------------------------------------------- */

void core_le_whitelist_restore(void)
{
    UWORD i;

    if (!core_is_powered() || le_direct || core_pair_active())
        return;
    gap_auto_connection_stop_all();
    if (!core_state.auto_reconnect)
        return;
    for (i = 0; i < CORE_MAX_DEVICES; i++) {
        struct CoreRecord *r = &core_records[i];

        if (!r->in_use || (r->flags & CORE_RECF_PENDING) || !(r->flags & CORE_RECF_KEY_LE) ||
            !(r->flags & CORE_RECF_TRUSTED) || (r->flags & RECF_USER_OFF) || r->autoconnect == 0)
            continue;
        if (!(r->autoconnect & prof_transport_mask(CORE_TRANSPORT_LE)))
            continue;
        if (core_link_find(r->addr, le_type_of(r)))
            continue;
        gap_auto_connection_start(le_type_of(r), r->addr);
    }
}

/* ---- pending disconnects ---------------------------------------------------------------- */

static void pend_complete(UBYTE idx, BTErr err)
{
    struct Pend *p = &pend[idx];
    struct IOBTReq *io = p->io;

    if (!p->in_use)
        return;
    p->in_use = 0;
    p->io = NULL;
    if (io)
        core_cmd_complete(io, err, 0);
}

static void link_arm(struct CoreLink *l, UBYTE kind, ULONG ms);

static void core_link_timer(btstack_timer_source_t *t)
{
    struct CoreLink *l = (struct CoreLink *)btstack_run_loop_get_timer_context(t);
    UBYTE idx = link_idx(l);
    UBYTE kind = link_tk[idx];

    link_tk[idx] = TK_NONE;
    if (!l->in_use)
        return;
    switch (kind) {
    case TK_ROLE:
        if (gap_get_role(l->handle) == HCI_ROLE_SLAVE && !(l->lflags & CORE_LINKF_ROLE_TRIED)) {
            l->lflags |= CORE_LINKF_ROLE_TRIED;
            if (gap_request_role(l->addr, HCI_ROLE_MASTER))
                CORE_LOG(BTLOG_INFO, "role switch request refused");
        }
        break;
    case TK_SNIFF:
        if (l->mode == 0 && l->prof_active == 0 && l->state == CORE_LINK_UP && l->prof_connected)
            gap_sniff_mode_enter(l->handle, CORE_SNIFF_MIN_INTERVAL, CORE_SNIFF_MAX_INTERVAL,
                                 CORE_SNIFF_ATTEMPT, CORE_SNIFF_TIMEOUT);
        break;
    case TK_DISC:
        gap_disconnect(l->handle);
        link_arm(l, TK_GUARD, DISC_GUARD_MS - CORE_PROF_DISC_MS);
        break;
    case TK_GUARD:
        CORE_LOG(BTLOG_WARN, "disconnect request guard expired");
        pend_complete(idx, BT_OK);
        break;
    default:
        break;
    }
}

static void link_arm(struct CoreLink *l, UBYTE kind, ULONG ms)
{
    UBYTE idx = link_idx(l);

    link_tk[idx] = kind;
    core_timer_start(&l->timer, ms, core_link_timer, l);
}

static void link_disarm(struct CoreLink *l)
{
    link_tk[link_idx(l)] = TK_NONE;
    core_timer_stop(&l->timer);
}

/* ---- sniff ----------------------------------------------------------------------------- */

/* Another classic link carries audio. */
static BOOL audio_elsewhere(const struct CoreLink *l)
{
    UBYTE i;

    for (i = 0; i < CORE_MAX_LINKS; i++)
        if (&core_links[i] != l && core_links[i].in_use &&
            core_links[i].transport == CORE_TRANSPORT_CLASSIC && core_links[i].prof_active)
            return TRUE;
    return FALSE;
}

/* A game controller reports more often than the short sniff interval allows. */
static BOOL input_may_sniff(const struct CoreLink *l)
{
    const struct CoreRecord *r = core_rec_find(l->addr, l->addr_type);

    return !r || r->cod == 0 || (r->cod & 0xC0) != 0;   /* unknown, keyboard or pointing device */
}

/* An active link is polled when the audio leaves a slot free; the anchor
   points of sniff mode are reserved. Asked once per audio session. */
static void link_eval_input(struct CoreLink *l)
{
    if (audio_elsewhere(l)) {
        if (l->mode == 0 && !(l->lflags & CORE_LINKF_INPUT_SNIFF) && input_may_sniff(l)) {
            l->lflags |= CORE_LINKF_INPUT_SNIFF;
            gap_sniff_mode_enter(l->handle, CORE_SNIFF_INPUT_MIN, CORE_SNIFF_INPUT_MAX,
                                 CORE_SNIFF_ATTEMPT, CORE_SNIFF_TIMEOUT);
        }
    } else if (l->lflags & CORE_LINKF_INPUT_SNIFF) {
        l->lflags &= (UBYTE)~CORE_LINKF_INPUT_SNIFF;
        gap_sniff_mode_exit(l->handle);
    }
}

static void link_eval_sniff(struct CoreLink *l)
{
    UBYTE i, idx = link_idx(l);

    if (l->transport != CORE_TRANSPORT_CLASSIC || l->state != CORE_LINK_UP)
        return;
    if (link_tk[idx] != TK_NONE && link_tk[idx] != TK_SNIFF && link_tk[idx] != TK_ROLE)
        return;                                     /* a disconnect owns the timer */
    for (i = 0; i < CORE_MAX_PROFILES; i++)
        if (core_profiles[i] && (core_profiles[i]->mask & l->prof_connected) &&
            (core_profiles[i]->flags & CORE_PROF_F_DEVICE_SNIFF)) {
            if (link_tk[idx] == TK_SNIFF)
                link_disarm(l);
            link_eval_input(l);
            return;                                 /* otherwise the device manages it */
        }
    if (l->prof_active) {
        if (link_tk[idx] == TK_SNIFF)
            link_disarm(l);
        if (l->mode == 2)
            gap_sniff_mode_exit(l->handle);
        return;
    }
    if (l->mode == 0 && l->prof_connected && l->role == HCI_ROLE_MASTER && link_tk[idx] == TK_NONE)
        link_arm(l, TK_SNIFF, CORE_SNIFF_IDLE_MS);
}

static void links_eval_sniff(void)
{
    UBYTE i;

    for (i = 0; i < CORE_MAX_LINKS; i++)
        if (core_links[i].in_use)
            link_eval_sniff(&core_links[i]);
}

void core_link_power_mode(const struct CoreProfile *p, hci_con_handle_t handle, UBYTE mode)
{
    struct CoreLink *l = core_link_by_handle(handle);

    if (!l || !p)
        return;
    if (mode == CORE_LPM_ACTIVE)
        l->prof_active |= p->mask;
    else
        l->prof_active &= ~p->mask;
    links_eval_sniff();
}

/* ---- profile reports ------------------------------------------------------------------------ */

static void pend_check_profiles(struct CoreLink *l)
{
    UBYTE idx = link_idx(l);
    struct Pend *p = &pend[idx];

    if (p->in_use && !p->whole && (l->prof_connected & p->mask) == 0) {
        if (link_tk[idx] == TK_GUARD)
            link_disarm(l);
        pend_complete(idx, BT_OK);
    }
}

void core_profile_state(const struct CoreProfile *p, const bd_addr_t addr, UBYTE addr_type, UBYTE state, BTErr err)
{
    struct CoreLink *l = core_link_find(addr, addr_type);
    struct CoreRecord *r = core_rec_find(addr, addr_type);
    BOOL was_up = l && (l->prof_connected & p->mask);

    if (state == CORE_PSTATE_CONNECTING)
        return;

    if (l) {
        if (state == CORE_PSTATE_CONNECTED) {
            l->prof_connected |= p->mask;
        } else {
            l->prof_connected &= ~p->mask;
            l->prof_active &= ~p->mask;
        }
    }

    if (state == CORE_PSTATE_CONNECTED) {
        if (r) {
            r->last_conn = ++core_state.conn_seq;
            rec_updated_event(r);
        }
    } else if (r && was_up) {
        rec_updated_event(r);
    }

    if (l) {
        if (state == CORE_PSTATE_CONNECTED)
            conn_event(BTEV_PROFILE_UP, l, p->mask, 0, 0);
        else if (state == CORE_PSTATE_FAILED || was_up)
            conn_event(BTEV_PROFILE_DOWN, l, p->mask, err ? EV_STATUS(err) : 0, 0);
    } else if (state != CORE_PSTATE_CONNECTED) {
        struct CoreLink tmp;

        memset(&tmp, 0, sizeof(tmp));
        memcpy(tmp.addr, addr, 6);
        tmp.addr_type = addr_type;
        tmp.handle = BT_NO_HANDLE;
        if (state == CORE_PSTATE_FAILED)
            conn_event(BTEV_PROFILE_DOWN, &tmp, p->mask, err ? EV_STATUS(err) : 0, 0);
    }
    core_info_update();

    /* the running job */
    if (job_cur != NO_JOB) {
        struct CoreJob *j = &core_jobs[job_cur];

        if (core_addr_same(j->addr, j->addr_type, addr, addr_type) || (r && core_addr_same(j->addr, j->addr_type, r->addr, r->addr_type))) {
            if (state == CORE_PSTATE_CONNECTED && (j->remaining & p->mask)) {
                j->connected |= p->mask;
                j->remaining &= ~p->mask;
                if (j->current == p) {
                    step_wake = TRUE;
                    job_arm(0);
                }
            } else if ((state == CORE_PSTATE_FAILED || state == CORE_PSTATE_DISCONNECTED) &&
                       j->current == p && (j->remaining & p->mask)) {
                job_fail_bits(j, p->mask, err ? err : BTERR_CONNFAIL);
                step_wake = TRUE;
                job_arm(0);
            }
        }
    }

    if (l) {
        pend_check_profiles(l);
        links_eval_sniff();
    }
}

/* ---- disconnect requests -------------------------------------------------------------------- */

LONG core_conn_disconnect(const bd_addr_t a, UBYTE bd_type, ULONG mask, struct IOBTReq *io)
{
    struct CoreLink *l = core_link_find(a, bd_type);
    struct CoreRecord *r = core_rec_find(a, bd_type);
    UBYTE idx, i;
    struct Pend *p;
    ULONG up;

    if (!l)
        return BTERR_NOTCONNECTED;
    idx = link_idx(l);
    p = &pend[idx];
    if (p->in_use)
        return BTERR_BUSY;

    core_conn_cancel(a, bd_type);
    if (r)
        r->flags |= RECF_USER_OFF;
    l->lflags |= CORE_LINKF_USER_OFF;

    up = l->prof_connected;
    if (mask)
        up &= mask;
    p->in_use = 1;
    p->whole = mask == 0;
    p->mask = mask;
    p->io = io;

    if (mask) {
        if (up == 0) {
            p->in_use = 0;                          /* the return value replies to io, once */
            p->io = NULL;
            return BT_OK;
        }
        for (i = 0; i < CORE_MAX_PROFILES; i++)
            if (core_profiles[i] && (core_profiles[i]->mask & up))
                core_profiles[i]->disconnect(l->addr, l->addr_type);
        link_arm(l, TK_GUARD, DISC_GUARD_MS);
        link_eval_sniff(l);
        return io ? DEV_HELD : BT_OK;
    }

    l->state = CORE_LINK_DISCONNECTING;
    for (i = 0; i < CORE_MAX_PROFILES; i++)
        if (core_profiles[i] && (core_profiles[i]->mask & up))
            core_profiles[i]->disconnect(l->addr, l->addr_type);
    link_arm(l, TK_DISC, up ? CORE_PROF_DISC_MS : 0);
    return io ? DEV_HELD : BT_OK;
}

/* ---- link table -------------------------------------------------------------------------- */

static struct CoreLink *link_add(UBYTE transport, const bd_addr_t a, UBYTE bd_type, hci_con_handle_t h,
                                 BOOL incoming, UBYTE role)
{
    UBYTE i;
    struct CoreLink *l;

    for (i = 0; i < CORE_MAX_LINKS; i++)
        if (!core_links[i].in_use)
            break;
    if (i == CORE_MAX_LINKS)
        return NULL;
    l = &core_links[i];
    memset(l, 0, sizeof(*l));
    link_tk[i] = TK_NONE;
    l->in_use = 1;
    l->transport = transport;
    l->addr_type = bd_type;
    l->state = CORE_LINK_UP;
    memcpy(l->addr, a, 6);
    l->handle = h;
    l->incoming = incoming;
    l->role = role;
    core_signal_start();
    return l;
}

static void link_remove(struct CoreLink *l)
{
    UBYTE idx = link_idx(l);

    link_disarm(l);
    pend_complete(idx, BT_OK);
    memset(l, 0, sizeof(*l));
    links_eval_sniff();                             /* it may have carried audio */
}

/* Two piconets share the radio worse than one: with a second classic link, ask
   for the master role on the incoming links that still have us as slave. */
static void roles_for_new_link(void)
{
    UBYTE i, n = 0;

    for (i = 0; i < CORE_MAX_LINKS; i++)
        if (core_links[i].in_use && core_links[i].transport == CORE_TRANSPORT_CLASSIC)
            n++;
    if (n < 2)
        return;
    for (i = 0; i < CORE_MAX_LINKS; i++) {
        struct CoreLink *l = &core_links[i];

        if (l->in_use && l->transport == CORE_TRANSPORT_CLASSIC && l->state == CORE_LINK_UP && l->incoming &&
            l->role == HCI_ROLE_SLAVE && !(l->lflags & CORE_LINKF_ROLE_TRIED) && link_tk[i] == TK_NONE)
            link_arm(l, TK_ROLE, CORE_ROLE_SWITCH_MS);
    }
}

static void names_for_new_link(struct CoreRecord *r, struct CoreLink *l)
{
    if (!(r->flags & CORE_RECF_NAME_ASK) || core_pair_active() || (l->lflags & CORE_LINKF_NAME_ASKED))
        return;
    l->lflags |= CORE_LINKF_NAME_ASKED;
    if (gap_remote_name_request(r->addr, 0, 0) != 0)
        CORE_LOG(BTLOG_INFO, "name request of a restored record refused");
    core_prof_sdp_discover(r->addr, NULL);
}

static void on_classic_up(const uint8_t *pkt)
{
    bd_addr_t a;
    hci_con_handle_t h = hci_event_connection_complete_get_connection_handle(pkt);
    struct CoreLink *l;
    struct CoreRecord *r;
    BOOL incoming;

    hci_event_connection_complete_get_bd_addr(pkt, a);
    incoming = inc_take(a);
    if (core_link_by_handle(h))
        return;
    l = link_add(CORE_TRANSPORT_CLASSIC, a, BD_ADDR_TYPE_ACL, h, incoming,
                 incoming ? gap_get_role(h) : HCI_ROLE_MASTER);
    if (!l) {
        CORE_LOG(BTLOG_ERROR, "link table full");
        gap_disconnect(h);
        return;
    }
    if (l->role == HCI_ROLE_INVALID)
        l->role = incoming ? HCI_ROLE_SLAVE : HCI_ROLE_MASTER;
    CORE_LOG(BTLOG_INFO, "link 0x%04x up: we are %s", (unsigned)h, l->role == HCI_ROLE_SLAVE ? "slave" : "master");
    conn_event(BTEV_CONNECTED, l, 0, 0, 0);
    core_info_update();

    r = core_rec_find(a, BD_ADDR_TYPE_ACL);
    if (!r)
        return;
    roles_for_new_link();
    names_for_new_link(r, l);
    if (incoming && !(r->flags & CORE_RECF_PENDING) && core_rec_trusted(r) && core_state.auto_reconnect) {
        ULONG want = r->autoconnect & prof_flag_mask(CORE_PROF_F_CONNECT_ON_INCOMING) &
                     prof_transport_mask(CORE_TRANSPORT_CLASSIC);
        if (want && !job_find(r->addr, r->addr_type) && job_new(r->addr, r->addr_type, want, JOB_INCOMING, NULL, CORE_INCOMING_CONNECT_MS)) {
            l->lflags |= CORE_LINKF_INCOMING_JOB;
            job_kick();
        }
    }
}

static void on_le_up(const uint8_t *pkt)
{
    bd_addr_t a;
    UBYTE status = gap_subevent_le_connection_complete_get_status(pkt);
    UBYTE bt;
    hci_con_handle_t h;
    struct CoreLink *l;
    struct CoreRecord *r;
    BOOL direct;

    gap_subevent_le_connection_complete_get_peer_address(pkt, a);
    bt = core_addr_bd_type(core_addr_api_type(gap_subevent_le_connection_complete_get_peer_address_type(pkt)));
    direct = le_direct && job_cur != NO_JOB && job_phase == JP_LINK;

    if (status != 0) {
        if (direct && core_addr_same(core_jobs[job_cur].addr, core_jobs[job_cur].addr_type, a, bt)) {
            struct CoreJob *j = &core_jobs[job_cur];
            le_direct = FALSE;
            job_fail_bits(j, prof_transport_mask(CORE_TRANSPORT_LE) & j->remaining, core_err_from_hci(status));
            core_le_whitelist_restore();
            job_step(j);
        }
        return;
    }

    h = gap_subevent_le_connection_complete_get_connection_handle(pkt);
    if (core_link_by_handle(h))
        return;
    l = link_add(CORE_TRANSPORT_LE, a, bt, h, FALSE, gap_subevent_le_connection_complete_get_role(pkt));
    if (!l) {
        CORE_LOG(BTLOG_ERROR, "link table full");
        gap_disconnect(h);
        return;
    }
    r = core_rec_find(a, bt);
    conn_event(BTEV_CONNECTED, l, 0, 0, 0);
    core_info_update();

    if (direct && core_addr_same(core_jobs[job_cur].addr, core_jobs[job_cur].addr_type, a, bt)) {
        le_direct = FALSE;
        core_timer_stop(&job_timer);
        core_le_whitelist_restore();
        job_step(&core_jobs[job_cur]);
        return;
    }
    if (core_pair_active())
        return;                                     /* the pairing session owns this link */

    /* Link from the white list: the device reconnected itself. */
    l->lflags |= CORE_LINKF_WHITELIST;
    gap_auto_connection_stop(bt, a);
    if (r && !(r->flags & CORE_RECF_PENDING) && core_rec_trusted(r)) {
        ULONG want = r->autoconnect & prof_transport_mask(CORE_TRANSPORT_LE);

        if (want && !job_find(r->addr, r->addr_type)) {
            if (job_new(r->addr, r->addr_type, want, JOB_INCOMING, NULL, 0))
                job_kick();
        }
    }
}

static BOOL reason_is_loss(UBYTE reason)
{
    return reason == ERROR_CODE_CONNECTION_TIMEOUT || reason == 0x22;
}

static void on_link_down(const uint8_t *pkt)
{
    hci_con_handle_t h = hci_event_disconnection_complete_get_connection_handle(pkt);
    struct CoreLink *l = core_link_by_handle(h);
    UBYTE reason = hci_event_disconnection_complete_get_reason(pkt);
    struct CoreLink copy;
    struct CoreRecord *r;

    if (!l)
        return;
    copy = *l;
    copy.in_use = 1;
    link_remove(l);

    r = core_rec_find(copy.addr, copy.addr_type);
    conn_event(BTEV_DISCONNECTED, &copy, 0, 0, reason);
    if (r)
        rec_updated_event(r);
    core_info_update();

    if (!r || !core_is_powered())
        return;

    if (copy.transport == CORE_TRANSPORT_LE) {
        core_le_whitelist_restore();
        return;
    }
    if (!(copy.lflags & CORE_LINKF_USER_OFF) && !(r->flags & RECF_USER_OFF) &&
        reason_is_loss(reason) && core_state.auto_reconnect && core_rec_trusted(r) &&
        !(r->flags & CORE_RECF_PENDING)) {
        ULONG want = r->autoconnect & prof_flag_mask(CORE_PROF_F_HOST_RECONNECT) &
                     prof_transport_mask(CORE_TRANSPORT_CLASSIC);
        if (want && !job_find(r->addr, r->addr_type) &&
            job_new(r->addr, r->addr_type, want, JOB_LINKLOSS, NULL, 2000))
            job_kick();
    }
}

void core_conn_on_event(const uint8_t *pkt, uint16_t size)
{
    UNUSED(size);

    switch (hci_event_packet_get_type(pkt)) {
    case HCI_EVENT_CONNECTION_COMPLETE:
        if (hci_event_connection_complete_get_link_type(pkt) != HCI_LINK_TYPE_ACL)
            break;
        if (hci_event_connection_complete_get_status(pkt) == 0) {
            on_classic_up(pkt);
        } else {
            bd_addr_t a;
            hci_event_connection_complete_get_bd_addr(pkt, a);
            inc_take(a);
        }
        break;
    case HCI_EVENT_META_GAP:
        if (hci_event_gap_meta_get_subevent_code(pkt) == GAP_SUBEVENT_LE_CONNECTION_COMPLETE)
            on_le_up(pkt);
        break;
    case HCI_EVENT_DISCONNECTION_COMPLETE:
        if (hci_event_disconnection_complete_get_status(pkt) == 0)
            on_link_down(pkt);
        break;
    case GAP_EVENT_RSSI_MEASUREMENT:
        core_signal_on_event(pkt);
        break;
    case HCI_EVENT_ROLE_CHANGE: {
        bd_addr_t a;
        struct CoreLink *l;

        if (hci_event_role_change_get_status(pkt) != 0) {
            CORE_LOG(BTLOG_INFO, "role switch failed, status 0x%02x",
                     (unsigned)hci_event_role_change_get_status(pkt));
            break;
        }
        hci_event_role_change_get_bd_addr(pkt, a);
        l = core_link_find(a, BD_ADDR_TYPE_ACL);
        if (l) {
            l->role = hci_event_role_change_get_role(pkt);
            CORE_LOG(BTLOG_INFO, "link 0x%04x: we are now %s", (unsigned)l->handle,
                     l->role == HCI_ROLE_SLAVE ? "slave" : "master");
            link_eval_sniff(l);
        }
        break;
    }
    case HCI_EVENT_COMMAND_STATUS:
        if (hci_event_command_status_get_status(pkt) != 0) {
            UWORD op = hci_event_command_status_get_command_opcode(pkt);

            if (op == HCI_OPCODE_HCI_SNIFF_MODE || op == HCI_OPCODE_HCI_EXIT_SNIFF_MODE ||
                op == HCI_OPCODE_HCI_SWITCH_ROLE_COMMAND)
                CORE_LOG(BTLOG_INFO, "link command 0x%04x refused, status 0x%02x", (unsigned)op,
                         (unsigned)hci_event_command_status_get_status(pkt));
        }
        break;
    case HCI_EVENT_MODE_CHANGE: {
        struct CoreLink *l;

        CORE_LOG(BTLOG_INFO, "link 0x%04x: mode %u, interval %u slots, status 0x%02x",
                 (unsigned)hci_event_mode_change_get_handle(pkt), (unsigned)hci_event_mode_change_get_mode(pkt),
                 (unsigned)hci_event_mode_change_get_interval(pkt), (unsigned)hci_event_mode_change_get_status(pkt));
        if (hci_event_mode_change_get_status(pkt) != 0)
            break;
        l = core_link_by_handle(hci_event_mode_change_get_handle(pkt));
        if (l) {
            l->mode = hci_event_mode_change_get_mode(pkt);
            link_eval_sniff(l);
        }
        break;
    }
    default:
        break;
    }
}

void core_conn_on_sm_event(const uint8_t *pkt, uint16_t size)
{
    UNUSED(size);

    switch (hci_event_packet_get_type(pkt)) {
    case SM_EVENT_IDENTITY_RESOLVING_SUCCEEDED: {
        struct CoreLink *l = core_link_by_handle(sm_event_identity_resolving_succeeded_get_handle(pkt));

        if (l) {
            sm_event_identity_resolving_succeeded_get_identity_address(pkt, l->addr);
            l->addr_type = core_addr_bd_type(core_addr_api_type(
                sm_event_identity_resolving_succeeded_get_identity_addr_type(pkt)));
        }
        break;
    }
    case SM_EVENT_REENCRYPTION_COMPLETE:
        if (sm_event_reencryption_complete_get_status(pkt) != 0)
            CORE_LOG(BTLOG_INFO, "LE re-encryption failed: 0x%02x",
                     (unsigned)sm_event_reencryption_complete_get_status(pkt));
        break;
    default:
        break;
    }
}

/* ---- acceptance of profile connections --------------------------------------------------------- */

BOOL core_profile_accept(const struct CoreProfile *profile, const bd_addr_t addr, UBYTE addr_type)
{
    struct CoreRecord *r = core_rec_find(addr, addr_type);
    struct CoreJob *j;

    if (!r || (r->flags & CORE_RECF_PENDING) || !(r->flags & (CORE_RECF_KEY_CLASSIC | CORE_RECF_KEY_LE)))
        return FALSE;
    if (core_rec_trusted(r))
        return TRUE;
    j = job_find(r->addr, r->addr_type);
    if (j && (j->wanted & profile->mask))
        return TRUE;
    if (core_pairable())
        core_pair_post_authorize(addr, addr_type, profile);
    return FALSE;
}

/* ---- power ------------------------------------------------------------------------------------- */

static void reconnect_start(btstack_timer_source_t *t)
{
    UWORD i;

    UNUSED(t);
    if (!core_is_powered())
        return;
    for (i = 0; i < CORE_MAX_DEVICES; i++)
        core_records[i].flags &= ~RECF_USER_OFF;
    if (core_state.auto_reconnect) {
        for (i = 0; i < CORE_MAX_DEVICES; i++) {
            struct CoreRecord *r = &core_records[i];
            ULONG want;

            if (!r->in_use || (r->flags & CORE_RECF_PENDING) || !core_rec_trusted(r) ||
                !(r->flags & CORE_RECF_KEY_CLASSIC))
                continue;
            want = r->autoconnect & prof_flag_mask(CORE_PROF_F_HOST_RECONNECT) &
                   prof_transport_mask(CORE_TRANSPORT_CLASSIC);
            if (want && !job_find(r->addr, r->addr_type))
                job_new(r->addr, r->addr_type, want, JOB_POWERON, NULL, 0);
        }
    }
    core_le_whitelist_restore();
    job_kick();
}

void core_conn_power_on(void)
{
    core_timer_start(&core_state.reconnect_timer, CORE_RECONNECT_DELAY_MS, reconnect_start, NULL);
}

void core_conn_power_off(void)
{
    UBYTE i;

    core_timer_stop(&core_state.reconnect_timer);
    core_timer_stop(&job_timer);
    core_signal_stop();
    for (i = 0; i < CORE_MAX_DEVICES; i++)
        if (core_jobs[i].in_use) {
            job_complete_io(&core_jobs[i], BTERR_ABORTED);
            memset(&core_jobs[i], 0, sizeof(core_jobs[i]));
        }
    jq_n = 0;
    job_cur = NO_JOB;
    job_phase = JP_IDLE;
    step_wake = FALSE;
    le_direct = FALSE;
    inc_n = 0;

    for (i = 0; i < CORE_MAX_LINKS; i++) {
        struct CoreLink *l = &core_links[i];

        if (!l->in_use)
            continue;
        l->prof_connected = 0;
        link_disarm(l);
        pend_complete(i, BTERR_ABORTED);
        conn_event(BTEV_DISCONNECTED, l, 0, 0, ERROR_CODE_CONNECTION_TERMINATED_BY_LOCAL_HOST);
        memset(l, 0, sizeof(*l));
    }
    gap_auto_connection_stop_all();
    core_info_update();
}

void core_conn_init(void)
{
    memset(core_links, 0, sizeof(core_links));
    memset(core_jobs, 0, sizeof(core_jobs));
    memset(pend, 0, sizeof(pend));
    memset(link_tk, 0, sizeof(link_tk));
    jq_n = 0;
    job_cur = NO_JOB;
    job_phase = JP_IDLE;
    inc_n = 0;
    gap_register_classic_connection_filter(core_conn_accept_filter);
}
