/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef BT_CORE_CORE_INT_H
#define BT_CORE_CORE_INT_H

#include <stdint.h>
#include <stdbool.h>
#include <string.h>

#include <exec/types.h>
#include <devices/boingtooth.h>

#include "bluetooth.h"
#include "btstack_defines.h"
#include "btstack_event.h"
#include "btstack_run_loop.h"
#include "hci.h"
#include "gap.h"

#include "common/compiler.h"
#include "common/errors.h"
#include "common/log.h"
#include "device/cfg.h"
#include "device/dispatch.h"
#include "core.h"

/*
 * Private types and functions shared by the core_*.c files (P3). Not for
 * other packages: they use core.h. All of it runs on the BT task unless
 * stated otherwise; there is no locking.
 *
 * Files: core_init.c (init, power, GAP defaults, event fan-out, info),
 * core_disc.c (discovery), core_devdb.c (records), core_store.c (device
 * file), core_pair.c (pairing, unpair), core_conn.c (links, jobs, reconnect),
 * core_prof.c (profile registry, SDP), core_cmd.c (command handlers),
 * core_util.c (helpers).
 */

#define CORE_LOG(level, ...)  BT_LOG((level), BTMOD_CORE, __VA_ARGS__)

/* ---- sizes and timing (milliseconds unless stated) --------------------- */

#define CORE_DISC_MAX           32      /* discovery result cache */
#define CORE_SDP_POOL           2048    /* bytes for all local SDP records together */
#define CORE_UNK_TOKENS         4       /* unknown profile tokens kept per record (device file) */
#define CORE_UNK_LEN            8       /* token text incl. NUL */
#define CORE_STORE_LINE         255     /* longest line of the device file */
/* Device file image: the worst case of core_store.c's writer, per record at
   its fullest level: every field present, a quoted string at its cap (name and
   alias: CORE_STORE_LINE - 16 bytes, escapes included), 8 profile and 4 unknown
   tokens on each of the two token lines, CORE_MAX_SETTINGS settings with
   11-digit values. Plus "version 1" and a margin, so that a file the writer
   made is never taken for a truncated one. */
#define CORE_STORE_REC_MAX      (35                                       /* device <addr> le-random */ \
                                 + 2 * (6 + (CORE_STORE_LINE - 16) + 3)   /* name, alias */ \
                                 + 22 + 13 + 18                           /* transports, cod, appearance */ \
                                 + 2 * (12 + (CORE_MAX_PROFILES + CORE_UNK_TOKENS) * CORE_UNK_LEN) \
                                 + 12 + 15 + 15                           /* trusted, seq, DCFL */ \
                                 + CORE_MAX_SETTINGS * 21 + 4)            /* settings, end */
#define CORE_STORE_BUF          (10 + CORE_MAX_DEVICES * CORE_STORE_REC_MAX + 64)
#define CORE_PIN_MAX            16
#define CORE_SDP_QUEUE          4       /* queued remote SDP detections */
#define CORE_SDP_ATTR_MAX       64      /* bytes of one SDP attribute value kept */

#define CORE_POWER_ON_WD_MS         20000   /* power-on watchdog; one retry after CORE_POWER_RETRY_MS */
#define CORE_POWER_RETRY_MS         2000
#define CORE_POWER_OFF_WD_MS        10000
#define CORE_HWERR_MAX              3       /* hardware-error recoveries ... */
#define CORE_HWERR_WINDOW_MS        600000  /* ... per 10 minutes */
#define CORE_RECONNECT_DELAY_MS     1000    /* after HCI_STATE_WORKING */
#define CORE_DISC_DEFAULT_S         10
#define CORE_DISC_MAX_S             60
#define CORE_NAME_GUARD_MS          12000   /* per remote name */
#define CORE_NAME_PHASE_MS          30000   /* whole name phase */
#define CORE_FOUND_RSSI_DELTA       6       /* dB */
#define CORE_FOUND_THROTTLE_MS      2000
#define CORE_PAIR_REPLY_MS          29000
#define CORE_PAIR_GUARD_MS          60000
#define CORE_LE_CONNECT_MS          10000
#define CORE_PAIR_WAIT_MS           100     /* poll while another device is paged */
#define CORE_SDP_GUARD_MS           15000
#define CORE_LE_NAME_MS             5000
#define CORE_PROF_STEP_MS           20000   /* one profile connect */
#define CORE_PROF_DISC_MS           2000    /* profiles close before the ACL is dropped */
#define CORE_DISC_REQ_GUARD_MS      6000    /* BTCMD_DISCONNECT / UNPAIR */
#define CORE_ROLE_SWITCH_MS         500
#define CORE_SNIFF_IDLE_MS          5000
#define CORE_INCOMING_CONNECT_MS    4000    /* JOB_INCOMING after a page from a trusted device */
#define CORE_STORE_DEBOUNCE_MS      2000
#define CORE_SIGNAL_FIRST_MS        1000    /* first reading after a connection */
#define CORE_SIGNAL_MS              5000    /* then every */

/* Signal levels: at least GOOD, at least FAIR, else weak */
#define CORE_SIGNAL_LE_GOOD         (-70)   /* dBm */
#define CORE_SIGNAL_LE_FAIR         (-85)
#define CORE_SIGNAL_BR_GOOD         (-8)    /* dB from the ideal range */
#define CORE_SIGNAL_BR_FAIR         (-18)
#define CORE_SIGNAL_HYST            3
#define CORE_SIGNAL_DELTA           5       /* BTEV_SIGNAL without a change of level */

/* Sniff parameters (0.625 ms units): 250..500 ms, attempt 4, timeout 1 */
#define CORE_SNIFF_MAX_INTERVAL     0x0320
#define CORE_SNIFF_MIN_INTERVAL     0x0190
#define CORE_SNIFF_ATTEMPT          4
#define CORE_SNIFF_TIMEOUT          1
/* Input links while another link carries audio: 7.5..11.25 ms */
#define CORE_SNIFF_INPUT_MIN        12
#define CORE_SNIFF_INPUT_MAX        18

/* Back-off tables (ms) */
#define CORE_LINKLOSS_TRIES         3       /* 2 s, 10 s, 30 s */
#define CORE_POWERON_TRIES          3       /* 0 s, +5 s, +15 s */

/* ---- device records ------------------------------------------------------ */

/* CoreRecord.flags */
#define CORE_RECF_KEY_CLASSIC  0x01   /* link key in the classic DB (derived at run time) */
#define CORE_RECF_KEY_LE       0x02   /* bond in the LE device DB (derived at run time) */
#define CORE_RECF_TRUSTED      0x04   /* incoming links accepted, auto-reconnect allowed */
#define CORE_RECF_NAME_VALID   0x08   /* the name came from the device */
#define CORE_RECF_NAME_ASK     0x10   /* created from the key DB: ask the name / SDP on the next connection */
#define CORE_RECF_PENDING      0x80   /* created by a pairing in progress, not yet persisted */

struct CoreSetting {
    ULONG key;                        /* CORE_4CC */
    LONG  value;
};

struct CoreUnknownTok {               /* profile token of a later release, kept and re-emitted */
    UBYTE which;                      /* 0 free, 1 profiles, 2 autoconnect */
    char  text[CORE_UNK_LEN];
};

/* One per paired device. Persisted in ENVARC:BoingTooth/Devices (core_store.c). */
struct CoreRecord {
    UBYTE      in_use;
    UBYTE      addr_type;             /* BD_ADDR_TYPE_ACL, _LE_PUBLIC, _LE_RANDOM (identity) */
    UBYTE      transports;            /* CORE_TRANSPORT_* */
    UBYTE      flags;                 /* CORE_RECF_* */
    bd_addr_t  addr;                  /* identity address */
    UWORD      appearance;            /* LE GAP appearance, 0 unknown */
    ULONG      cod;                   /* class of device, 0 unknown */
    ULONG      profiles;              /* BTPROF_* the device supports */
    ULONG      autoconnect;           /* BTPROF_* reconnected automatically (subset of profiles) */
    ULONG      seq;                   /* pairing order: LISTPAIRED order */
    ULONG      last_conn;             /* running counter value of the last connection (0 never): "most recent" */
    ULONG      last_seen;             /* seconds since 1-Jan-1978, 0 never (BTDeviceInfo.bd_LastSeen) */
    UWORD      dc_flags;              /* BTDCF_* except TRUSTED/AUTOCONNECT (those map to flags/autoconnect) */
    UBYTE      num_settings;
    UBYTE      battery;               /* percent, 0xFF unknown; RAM only */
    struct CoreSetting settings[CORE_MAX_SETTINGS];
    struct CoreUnknownTok unk[CORE_UNK_TOKENS];
    char       name[CORE_NAME_LEN];   /* remote name, UTF-8 */
    char       alias[CORE_ALIAS_LEN]; /* user alias, UTF-8, "" none */
};

/* ---- links --------------------------------------------------------------- */

#define CORE_LINK_UP            1
#define CORE_LINK_DISCONNECTING 2

/* CoreLink.lflags */
#define CORE_LINKF_ROLE_TRIED   0x01  /* role switch already requested */
#define CORE_LINKF_NAME_ASKED   0x02
#define CORE_LINKF_DEDICATED    0x04  /* bonding link of a BTCMD_PAIR */
#define CORE_LINKF_BOND_LOST    0x08
#define CORE_LINKF_USER_OFF     0x10  /* user disconnected: no auto-reconnect until power-on / BTCMD_CONNECT */
#define CORE_LINKF_WHITELIST    0x20  /* LE link created by the white-list auto-connection */
#define CORE_LINKF_INCOMING_JOB 0x40  /* JOB_INCOMING scheduled */
#define CORE_LINKF_INPUT_SNIFF  0x80  /* short sniff interval asked for, because of audio on another link */

/* One per ACL (classic or LE). Not persisted. */
struct CoreLink {
    UBYTE            in_use;
    UBYTE            transport;       /* CORE_TRANSPORT_* */
    UBYTE            addr_type;       /* as seen on the link (LE: possibly resolvable until identity known) */
    UBYTE            state;           /* CORE_LINK_* */
    bd_addr_t        addr;            /* identity address once known */
    hci_con_handle_t handle;
    UBYTE            incoming;        /* the remote paged us */
    UBYTE            role;            /* HCI_ROLE_MASTER / HCI_ROLE_SLAVE */
    UBYTE            mode;            /* 0 active, 2 sniff (HCI mode) */
    UBYTE            lflags;          /* CORE_LINKF_* */
    UBYTE            reason;          /* last disconnect reason (diagnostic) */
    UBYTE            signal;          /* BTSIGNAL_*, 0 not measured yet */
    BYTE             signal_db;       /* last value (LE dBm, classic dB from the ideal range) */
    BYTE             signal_posted;   /* value of the last BTEV_SIGNAL */
    ULONG            prof_connected;  /* BTPROF_* connected on this link */
    ULONG            prof_active;     /* BTPROF_* that demand CORE_LPM_ACTIVE */
    btstack_timer_source_t timer;     /* role switch / sniff / disconnect guard */
};

/* ---- discovery cache (RAM) ---------------------------------------------- */

/* CoreDiscEntry.name_state */
#define CORE_NAME_NONE      0
#define CORE_NAME_SHORT     1         /* truncated or shortened name */
#define CORE_NAME_COMPLETE  2
#define CORE_NAME_ASKED     3         /* remote name request outstanding */
#define CORE_NAME_FAILED    4

struct CoreDiscEntry {
    UBYTE     in_use, addr_type, transports, name_state;
    bd_addr_t addr;
    BYTE      rssi;
    UBYTE     psrm;
    UWORD     clock_offset;           /* page-scan repetition mode and offset for the name request */
    ULONG     cod;
    UWORD     appearance;
    UWORD     pad;
    ULONG     profiles;               /* BTPROF_* hints from CoD / EIR / AD */
    ULONG     last_post_ms;
    BYTE      last_post_rssi;
    UBYTE     posted;                 /* BTEV_DEVICE_FOUND sent */
    UBYTE     name_tries;
    UBYTE     pad2;
    char      name[CORE_NAME_LEN];    /* UTF-8 */
};

/* ---- pairing --------------------------------------------------------------- */

/* CorePairing.state */
#define PS_IDLE         0
#define PS_LINK         1             /* BTCMD_PAIR: creating the link */
#define PS_AUTH         2             /* authentication / SSP / SM in progress */
#define PS_WAIT_USER    3             /* BTEV_PAIR_REQUEST posted, waiting for BTCMD_PAIRREPLY */
#define PS_PROFILES     4             /* bonded: SDP / name / profile connect */

/* Which BTstack call a BTCMD_PAIRREPLY answers (CorePairing.pending) */
#define PP_NONE             0
#define PP_SSP_CONFIRM      1         /* gap_ssp_confirmation_response/_negative */
#define PP_SSP_PASSKEY      2         /* gap_ssp_passkey_response/_negative */
#define PP_PIN              3         /* gap_pin_code_response/_negative */
#define PP_SM_JUSTWORKS     4         /* sm_just_works_confirm / sm_bonding_decline */
#define PP_SM_NUMERIC       5         /* sm_numeric_comparison_confirm / sm_bonding_decline */
#define PP_SM_PASSKEY       6         /* sm_passkey_input / sm_bonding_decline */
#define PP_SM_DISPLAY       7         /* display only: any reply, a reject declines */
#define PP_AUTHORIZE        8         /* BTPAIRM_AUTHORIZE: accept sets 'trusted' */

/* One session at a time (BTstack keeps a single pending classic reply). */
struct CorePairing {
    UBYTE            active, transport, addr_type, method;   /* method: BTPAIRM_* of the outstanding request */
    UBYTE            state;                                  /* PS_* */
    UBYTE            local;           /* started by BTCMD_PAIR */
    UBYTE            remote_io, remote_auth;                 /* classic IO capability response */
    UBYTE            pending;         /* PP_* */
    UBYTE            reqflags;        /* BTPAIRF_* of the outstanding request event */
    UBYTE            bonded;
    UBYTE            pad;
    bd_addr_t        addr;
    hci_con_handle_t handle;
    ULONG            id;              /* request id (be_Detail), echoed in io_Offset by BTCMD_PAIRREPLY */
    ULONG            value;           /* number shown / suggested PIN */
    ULONG            pflags;          /* BTPAIRF_* from BTCMD_PAIR */
    struct IOBTReq  *io;              /* pending BTCMD_PAIR, or NULL */
    APTR             agent;           /* opener that received the request (dev_opener of the reply), NULL unknown */
    btstack_timer_source_t reply_timer, guard_timer;
};

/* ---- connect jobs ------------------------------------------------------------ */

/* CoreJob.reason */
#define JOB_USER       1
#define JOB_POWERON    2
#define JOB_LINKLOSS   3
#define JOB_PAIRED     4
#define JOB_INCOMING   5

struct CoreJob {
    UBYTE            in_use, addr_type, reason, attempt;
    bd_addr_t        addr;
    ULONG            wanted, remaining, connected, failed, unattempted;   /* BTPROF_* */
    const struct CoreProfile *current;
    struct IOBTReq  *io;              /* pending BTCMD_CONNECT, or NULL */
    BTErr            first_error;     /* first profile error, for the reply */
    ULONG            due_ms;          /* not before this time (back-off) */
};

/* ---- global state --------------------------------------------------------------- */

struct CoreState {
    UBYTE  power;                     /* CORE_PWR_* */
    UBYTE  power_attempt;
    UBYTE  scan_mode;                 /* BTSCAN_* wanted (applied while ON) */
    UBYTE  hwerr_count;
    ULONG  hwerr_window_ms;
    BTErr  last_error;
    ULONG  rec_seq, conn_seq;         /* record order, last-connected counter */
    ULONG  req_id;                    /* pairing request ids */
    ULONG  visible_s;                 /* VISIBLE window of the last core_set_scan / config, 0 = no limit */
    UBYTE  auto_reconnect;            /* cfg bc_AutoReconnect */
    UBYTE  pairing_mode;              /* cfg bc_PairingMode: BTPAIRMODE_* */
    UBYTE  legacy_pin;                /* cfg bc_LegacyPin */
    UBYTE  shutting_down;
    btstack_timer_source_t power_timer, scan_timer, store_timer, reconnect_timer;
    char   local_name_utf8[CORE_NAME_LEN];       /* static: BTstack keeps the pointer */
    btstack_packet_callback_registration_t hci_cb, sm_cb;
};

extern struct CoreState   core_state;
extern struct CoreRecord  core_records[CORE_MAX_DEVICES];
extern struct CoreLink    core_links[CORE_MAX_LINKS];
extern struct CoreDiscEntry core_disc[CORE_DISC_MAX];
extern struct CorePairing core_pairing;
extern struct CoreJob     core_jobs[CORE_MAX_DEVICES];
extern const struct CoreProfile *core_profiles[CORE_MAX_PROFILES];
extern UBYTE              core_profile_enabled[CORE_MAX_PROFILES];

/* Four per-device settings of struct BTDeviceConfig reserve slots in
   CoreRecord.settings: DCPS, DCPM, DCMS, plus keys of P4 ('HVID', 'HVER'). */

/* ---- core_init.c --------------------------------------------------------------- */

/* Power state machine entry points (also used by core_power / core_shutdown). */
void  core_power_off(BTErr why);                  /* STOPPING: stop discovery, pairing, jobs; flush; HCI off */
void  core_on_port_fault(UBYTE fault, UBYTE code);/* port_set_fault_handler() callback (PORT_FAULT_*) */
void  core_on_hw_error(uint8_t code);             /* hci_set_hardware_error_callback() */
void  core_scan_apply(void);                      /* scan_mode -> gap_connectable/discoverable_control, window timer */
BOOL  core_pairable(void);                        /* BTSCAN_VISIBLE window open */
void  core_info_update(void);                     /* BT task: refill the idle CoreInfo buffer and flip it */
void  core_state_changed(void);                   /* core_info_update() + dev_post_state() */

/* ---- core_util.c ----------------------------------------------------------------- */

/* Identity rule: the same device if the 6 bytes are equal and both types are
   "public kind" (ACL, LE_PUBLIC, LE_PUBLIC_IDENTITY) or both "random kind"
   (LE_RANDOM, LE_RANDOM_IDENTITY). */
BOOL  core_addr_same(const bd_addr_t a, UBYTE ta, const bd_addr_t b, UBYTE tb);

/* BTADDR_* (iobt_AddrType, events) <-> bd_addr_type_t kept in records. */
UBYTE core_addr_bd_type(UBYTE api_type);          /* BTADDR_CLASSIC -> BD_ADDR_TYPE_ACL, ... */
UBYTE core_addr_api_type(UBYTE bd_type);          /* identity/LE kinds folded to BTADDR_* */
BOOL  core_addr_is_zero(const UBYTE a[6]);
UBYTE core_transport_of(UBYTE bd_type);           /* CORE_TRANSPORT_CLASSIC for ACL, else LE */

/* UTF-8 <-> Latin-1: code points > 0xFF and invalid sequences become '?',
   output is always NUL-terminated and a UTF-8 sequence is never split.
   Returns the bytes written without the NUL. */
ULONG core_utf8_to_latin1(char *dst, ULONG dstsize, const char *src, ULONG srclen);
ULONG core_latin1_to_utf8(char *dst, ULONG dstsize, const char *src);

/* A timer is removed before it is re-armed. */
void  core_timer_start(btstack_timer_source_t *t, ULONG ms,
                       void (*fn)(btstack_timer_source_t *), void *ctx);
void  core_timer_stop(btstack_timer_source_t *t);
ULONG core_now_ms(void);                          /* btstack_run_loop_get_time_ms() */

/* Event building: dev_event_init + dev_event_addr (converts bd_type to
   BTADDR_*) + handle; core_post() = dev_post_event(). */
void  core_event_init(struct BTEvent *ev, UWORD type, const bd_addr_t a, UBYTE bd_type, hci_con_handle_t handle);
void  core_post(const struct BTEvent *ev);

/* HCI status -> BTErr: 0 BT_OK; 0x02 NOTCONNECTED; 0x04 (page timeout),
   0x08, 0x10, 0x22 TIMEOUT; 0x05 AUTHFAIL; 0x06 NOTPAIRED; 0x07, 0x0D NOMEM;
   0x09 LIMIT; 0x0C BUSY; 0x0E, 0x0F, 0x18 REJECTED; 0x11, 0x1A UNSUPPORTED;
   0x12 BADPARAM; 0x13..0x16 NOTCONNECTED; 0x25, 0x2F AUTHFAIL;
   BTSTACK_MEMORY_ALLOC_FAILED NOMEM; anything else BTERR_HCI(status). */
BTErr core_err_from_hci(UBYTE status);

ULONG core_prng(ULONG modulo);                    /* xorshift32; suggested PINs only */
UBYTE core_kind_of(ULONG cod, UWORD appearance, ULONG profiles);   /* BTKIND_* from CoD / LE appearance / profiles */
void  core_log_addr(char out[18], const bd_addr_t a);

/* ---- core_devdb.c ------------------------------------------------------------------ */

struct CoreRecord *core_rec_find(const bd_addr_t a, UBYTE bd_type);
struct CoreRecord *core_rec_create(const bd_addr_t a, UBYTE bd_type);   /* existing or new (PENDING); NULL if full */
void  core_rec_remove(struct CoreRecord *r);
void  core_rec_changed(struct CoreRecord *r, UBYTE change);             /* BTEV_DEVICE_CHANGED (BTDEVCH_*), store, info */
void  core_rec_reconcile(void);                                         /* records <-> key DBs, at every ON */
UWORD core_rec_count(void);                                             /* records not PENDING */
void  core_rec_to_info(const struct CoreRecord *r, struct BTDeviceInfo *out);   /* public view, Latin-1, link state */
BOOL  core_rec_trusted(const struct CoreRecord *r);
struct CoreSetting *core_rec_setting(struct CoreRecord *r, ULONG key, BOOL create);
void  core_rec_remove_setting(struct CoreRecord *r, ULONG key);
void  core_rec_config_get(const struct CoreRecord *r, struct BTDeviceConfig *out);

/* BTCMD_SETDEVICECONFIG: replaces dc_Flags, pad slot/layout, mouse speed and
   alias; TRUSTED and AUTOCONNECT map to the record (autoconnect = all
   profiles that may autoconnect, or none). Un-trusting removes the device
   from the white list and cancels its jobs. */
BTErr core_rec_apply_config(const bd_addr_t a, UBYTE bd_type, const struct BTDeviceConfig *c);

/* Default autoconnect mask: the record's profiles that have
   CORE_PROF_F_HOST_RECONNECT or CORE_PROF_F_CONNECT_ON_INCOMING. */
ULONG core_rec_default_autoconnect(const struct CoreRecord *r);

/* ---- core_store.c -------------------------------------------------------------------- */

BTErr core_store_load(void);                      /* ENV:, ENVARC:, ENVARC: .bak; BTERR_FILE if nothing readable */
void  core_store_schedule(void);                  /* arms the 2 s debounce */
BTErr core_store_flush(void);                     /* writes now if dirty (sequence of the design); BTERR_FILE on failure */
BOOL  core_store_parse_line(char *line, struct CoreRecord **cur);
LONG  core_store_format(UBYTE *buf, ULONG size);  /* length or -1 */

/* ---- core_disc.c ----------------------------------------------------------------------- */

BTErr core_disc_start(ULONG inqf, ULONG seconds, struct IOBTReq *io);   /* BTINQF_*; keeps io when it returns DEV_HELD */
void  core_disc_stop(BTErr reason);               /* no-op when idle */
BOOL  core_disc_active(void);
void  core_disc_on_event(const uint8_t *pkt, uint16_t size);
const struct CoreDiscEntry *core_disc_lookup(const bd_addr_t a, UBYTE bd_type);
ULONG core_disc_count(void);                      /* entries, for BTLISTF_FOUND */
const struct CoreDiscEntry *core_disc_entry(ULONG index);   /* index < core_disc_count(), NULL after */
void  core_disc_cleanup(void);                    /* power off: clear the cache */

/* ---- core_pair.c ------------------------------------------------------------------------- */

BTErr core_pair_start(const bd_addr_t a, UBYTE bd_type, ULONG pflags, struct IOBTReq *io);
/* BTCMD_PAIRREPLY: request_id 0 = no check; accept = BTPR_ACCEPT/BTPR_REJECT;
   passkey 0..999999; pin 1..CORE_PIN_MAX bytes. BTERR_NOTFOUND for a stale
   or non-matching request, BTERR_BADPARAM for a bad passkey or PIN. */
BTErr core_pair_reply(const UBYTE addr[6], ULONG request_id, ULONG accept,
                      ULONG passkey, const char *pin, ULONG pin_len);
BTErr core_unpair(const bd_addr_t a, UBYTE bd_type, ULONG flags, struct IOBTReq *io);   /* flags: BTUNPAIRF_* */
BOOL  core_pair_allowed(const bd_addr_t a, UBYTE bd_type);
BOOL  core_pair_active(void);
BOOL  core_pair_waiting(const bd_addr_t a);  /* local pairing of a not started yet: another page is running */
void  core_pair_abort(BTErr why);
void  core_pair_post_authorize(const bd_addr_t a, UBYTE bd_type, const struct CoreProfile *p);
void  core_pair_on_event(const uint8_t *pkt, uint16_t size);
void  core_pair_on_sm_event(const uint8_t *pkt, uint16_t size);
void  core_pair_agent_gone(APTR opener);
void  core_unpair_abort_all(BTErr why);   /* shutdown: completes every queued BTCMD_UNPAIR with why */

/* ---- core_conn.c --------------------------------------------------------------------------- */

void  core_conn_init(void);                       /* registers the accept filter, clears the tables */
int   core_conn_accept_filter(bd_addr_t a, hci_link_type_t t);   /* 1 accept, 0 reject */
void  core_conn_on_event(const uint8_t *pkt, uint16_t size);
void  core_conn_on_sm_event(const uint8_t *pkt, uint16_t size);
void  core_conn_power_on(void);                   /* reconnect start (WORKING + 1 s), white list */
void  core_conn_power_off(void);                  /* tear down jobs, white list, links table */

/* ---- core_signal.c ------------------------------------------------------------------------- */

UBYTE core_signal_level(BOOL le, LONG db, UBYTE old);   /* BTSIGNAL_* */
void  core_signal_start(void);                    /* a link is up; stops by itself after the last one */
void  core_signal_stop(void);
void  core_signal_on_event(const uint8_t *pkt);   /* GAP_EVENT_RSSI_MEASUREMENT */

/* Connect job (BTCMD_CONNECT, reconnects, JOB_PAIRED). mask 0 = the record's
   autoconnect set. Returns DEV_HELD when io was kept (completes with
   io_Actual = connected mask, iobt_Handle = link handle), BT_OK or an error. */
LONG  core_conn_connect(const bd_addr_t a, UBYTE bd_type, ULONG mask, UBYTE reason, struct IOBTReq *io);
LONG  core_conn_disconnect(const bd_addr_t a, UBYTE bd_type, ULONG mask, struct IOBTReq *io);
void  core_conn_cancel(const bd_addr_t a, UBYTE bd_type);       /* drops jobs of the device (unpair, un-trust) */
void  core_conn_job_abort(struct IOBTReq *io);                  /* AbortIO of a pending BTCMD_CONNECT */
struct CoreLink *core_link_find(const bd_addr_t a, UBYTE bd_type);
struct CoreLink *core_link_by_handle(hci_con_handle_t h);
UBYTE core_link_count(void);
BOOL  core_link_connected(const bd_addr_t a, UBYTE bd_type);    /* any profile connected */
void  core_le_whitelist_restore(void);            /* re-adds every LE record with autoconnect, trusted, not linked */
const struct CoreProfile *core_profile_for_job(const struct CoreJob *j);

/* ---- core_prof.c ------------------------------------------------------------------------------ */

void  core_prof_reset(void);                      /* every start, after sdp_init(): empty registry */
void  core_prof_update_cod(void);                /* gap_set_class_of_device(0x000104 | enabled cod_service bits) */
const struct CoreProfile *core_prof_by_mask(ULONG bit);
const struct CoreProfile *core_prof_by_name(const char *token);         /* device-file parser */
ULONG core_prof_match_uuid16(UWORD uuid);         /* mask of profiles listing the UUID in remote_uuids */
BOOL  core_prof_enabled(const struct CoreProfile *p);
void  core_prof_power(BOOL on);                   /* every power() callback */
void  core_prof_unpairing(const bd_addr_t a, UBYTE bd_type);
void  core_prof_device_removed(const bd_addr_t a, UBYTE bd_type);
void  core_prof_hints(struct CoreDiscEntry *e);   /* CoD / appearance / UUIDs -> BTPROF_* hints */
ULONG core_prof_hints_from_cod(ULONG cod);

/* Remote SDP detection: waits for BTstack's single SDP client
   (sdp_client_register_query_callback), queries ServiceClassIDList, matches
   remote_uuids, ORs the result into the record. done(addr, mask, err) is
   called once; queue of CORE_SDP_QUEUE addresses. */
BTErr core_prof_sdp_discover(const bd_addr_t a, void (*done)(const bd_addr_t, ULONG, BTErr));
void  core_prof_on_event(const uint8_t *pkt, uint16_t size);

/* ---- core_cmd.c ---------------------------------------------------------------------------------- */

/* Completes a held request: io_Actual = actual, then dev_reply(io, err). */
void  core_cmd_complete(struct IOBTReq *io, BTErr err, ULONG actual);

#endif /* BT_CORE_CORE_INT_H */
