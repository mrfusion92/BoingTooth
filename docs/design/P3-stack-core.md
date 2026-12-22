# P3 — Stack core: GAP, pairing, devices (phase F2 design)

Package P3, prefix `core_`, owns `src/core/`. Depends on P2 (`src/port/port.h`, TLV back end,
`btstack_config.h`), BTstack (pinned `third_party/btstack`, never modified) and `src/common/`
(P7). Serves P4/P5/P6 through `src/core/core.h` and the public API through the P7 dispatch table.

Inputs read: `AGENTS.md`, `docs/STUDY.md`, `docs/DESIGN.md` (§2, §3, §5, §6.3, §6.5),
`docs/research/host-stack.md`, BTstack sources listed in §11.

Every file described here is written once, final, with all features (STUDY §7). No stubs.

---

## 1. Scope and responsibilities

P3 is the only package that:

1. initialises the shared BTstack protocol layers: `l2cap_init`, `sdp_init`, `sm_init`,
   `rfcomm_init`, `gatt_client_init`, LE device DB and classic link-key DB on P2's TLV;
2. configures GAP (local name, class of device, SSP, IO capabilities, Secure Connections,
   security level, link policy, page/inquiry scan, LE scan and connection parameters);
3. sequences power (on, off, failure retry, hardware-error recovery);
4. runs discovery (classic inquiry with RSSI/EIR + remote names, LE active scan with AD parsing),
   merging both into one stream of public events;
5. owns the **device records** (paired devices, their names, flags, profiles and per-device
   settings) and persists them in `ENVARC:BoingTooth/Devices`;
6. turns every pairing interaction (classic SSP in all association models, legacy PIN, LE SM legacy
   and Secure Connections) into public pairing events and applies `BTCMD_PAIRREPLY`;
7. unpairs (keys removed from **both** DBs, record deleted, profiles told);
8. manages ACL links (max 7): incoming acceptance policy, outgoing connect scheduling, auto-reconnect
   at power-on / on link loss / on page from a device, role switch, sniff policy, LE white-list
   auto-connection;
9. hosts the profile registry (`core_register_profile`) used by P4/P5/P6: SDP record creation,
   class-of-device service bits, remote profile detection, connect/disconnect dispatch;
10. implements the public handlers of the Controller, Discovery, Devices and Pairing-UI command
    groups of DESIGN §5.

P3 does **not**: open profile channels itself (P4/P5/P6 do), touch hardware (P1), configure the
transport/chipset/TLV file (P2), own global settings (P7), or run outside the BT task (except
`core_get_info`, §8.3).

---

## 2. Files

| File | Job |
|---|---|
| `src/core/core.h` | Interface for P4/P5/P6/P7 (exact content in §9) |
| `src/core/core_int.h` | Private types and functions shared by the `core_*.c` files |
| `src/core/core_init.c` | `core_init`, `core_shutdown`, GAP defaults, BTstack event fan-out, power state machine, hardware-error recovery, scan mode, info snapshot |
| `src/core/core_disc.c` | Discovery state machine, EIR/AD parsing, merged result cache, remote names |
| `src/core/core_devdb.c` | Device records in RAM, key-DB reconciliation, per-device settings |
| `src/core/core_store.c` | Load/save of `ENVARC:BoingTooth/Devices` (text format, §6) |
| `src/core/core_pair.c` | Pairing sessions (classic SSP/legacy, LE SM), `BTCMD_PAIRREPLY`, unpair |
| `src/core/core_conn.c` | Link table, acceptance filter, connect scheduler, auto-reconnect, role switch, sniff policy, LE white-list arbiter |
| `src/core/core_prof.c` | Profile registry, local SDP records, CoD, remote SDP profile detection |
| `src/core/core_cmd.c` | Public command handlers, `core_dev_handlers[]`, pending-request bookkeeping, abort |
| `src/core/core_util.c` | Address helpers, UTF-8/Latin-1 conversion, timers, event building, HCI→BTErr mapping, PRNG |

All files: MPL-2.0 header, gnu99, no libc beyond `src/common/libc_min.c` (`memcpy`, `memset`,
`strlen`, `memcmp`, `snprintf`-like `bt_snprintf`), AmigaOS 3.1 NDK includes, BTstack includes
with paths relative to `third_party/btstack/src`.

---

## 3. Run-time rules

- Every `core_*` function except `core_get_info` runs **on the BT task** (DESIGN §2). The public
  handlers are called by P7's dispatcher on the BT task.
- No dynamic memory: all tables are static arrays sized by the constants in §9.
- Timers: BTstack run-loop timers (`btstack_run_loop_set_timer`, `..._set_timer_handler`,
  `..._add_timer`, `..._remove_timer`, `btstack_run_loop_get_time_ms`; `src/btstack_run_loop.h`),
  served by P2's run loop. A timer is always removed before it is re-armed (`core_timer_start`).
- DOS I/O (device file) happens on the BT task, which therefore must be a DOS **process**
  (requirement on P7, §13). Writes are debounced (2 s) so a burst of changes costs one write.
- Addresses inside P3 and in `core.h` are BTstack `bd_addr_t` (6 bytes, most significant byte
  first, i.e. the order printed by `bd_addr_to_str`). Public structures use the same order.

---

## 4. Constants, defaults and timing

### 4.1 Limits

| Constant | Value | Reason |
|---|---|---|
| `CORE_MAX_LINKS` | 7 | D14: up to 7 devices connected at once (classic + LE together) |
| `CORE_MAX_DEVICES` | 16 | = `NVM_NUM_LINK_KEYS` = `NVM_NUM_DEVICE_DB_ENTRIES` (P2) — no silent key eviction |
| `CORE_MAX_PROFILES` | 8 | hid, hogp, spp, a2dp, avrcp, hfp + 2 spare |
| `CORE_MAX_SETTINGS` | 12 | per-device settings (key/value) |
| `CORE_NAME_LEN` | 64 | bytes incl. NUL (UTF-8 inside P3; Latin-1 in public events) |
| `CORE_DISC_MAX` | 32 | discovery result cache |
| `CORE_SDP_POOL` | 1024 | bytes for all local SDP records together |

### 4.2 GAP defaults (applied in `core_init`, before power-on)

| Item | Value | BTstack call (`src/gap.h`, `src/hci.h`) |
|---|---|---|
| Local name | `cfg_get_local_name()` (P7), fallback `"Amiga"`; Latin-1 → UTF-8 | `gap_set_local_name` (buffer is static, not copied by BTstack) |
| EIR | BTstack default (local name) | — |
| Class of device | `0x000104` (Computer / Desktop) OR service bits of registered profiles | `gap_set_class_of_device` (re-applied on each registration) |
| SSP | on | `gap_ssp_set_enable(1)` |
| Classic IO capability | `SSP_IO_CAPABILITY_DISPLAY_YES_NO` | `gap_ssp_set_io_capability` |
| Classic auth. requirement | `SSP_IO_AUTHREQ_MITM_PROTECTION_REQUIRED_GENERAL_BONDING` (MITM asked, falls back to Just Works when IO caps forbid it, because the security level is 2) | `gap_ssp_set_authentication_requirement` |
| Auto-accept | off | `gap_ssp_set_auto_accept(0)` |
| Secure Connections (classic) | on (used if controller supports it) | `gap_secure_connections_enable(true)` |
| SC-only | off (legacy devices must work) | `gap_set_secure_connections_only_mode(false)` |
| Security mode / level | mode 4, level 2 | `gap_set_security_mode(GAP_SECURITY_MODE_4)`, `gap_set_security_level(LEVEL_2)` |
| Bondable | on | `gap_set_bondable_mode(1)` |
| Encryption key size | 16 (BTstack default, KNOB mitigation) | `gap_set_required_encryption_key_size(16)` |
| Link policy | role switch + sniff | `gap_set_default_link_policy_settings(LM_LINK_POLICY_ENABLE_ROLE_SWITCH | LM_LINK_POLICY_ENABLE_SNIFF_MODE)` |
| Incoming role | ask to be master | `hci_set_master_slave_policy(HCI_ROLE_MASTER)` |
| Outgoing role switch | allowed | `gap_set_allow_role_switch(true)` |
| Link supervision timeout | 0x1F40 (5 s) | `gap_set_link_supervision_timeout` |
| Page timeout | 0x2000 (5.12 s) | `gap_set_page_timeout` |
| Page scan | interval 0x0200 (320 ms), window 0x0012 (11.25 ms), interlaced | `gap_set_page_scan_activity`, `gap_set_page_scan_type(PAGE_SCAN_MODE_INTERLACED)` |
| Inquiry scan | interval 0x0800 (1.28 s), window 0x0012 | `gap_inquiry_set_scan_activity` |
| Inquiry mode | RSSI + EIR | `hci_set_inquiry_mode(INQUIRY_MODE_RSSI_AND_EIR)` |
| Connectable / discoverable at start | connectable from `cfg_get_connectable()` (default on), discoverable off | `gap_connectable_control`, `gap_discoverable_control` |
| Incoming filter | `core_conn_accept_filter` | `gap_register_classic_connection_filter` |
| Hardware error | `core_on_hw_error` | `hci_set_hardware_error_callback` |
| LE IO capability | `IO_CAPABILITY_KEYBOARD_DISPLAY` | `sm_set_io_capabilities` (`src/ble/sm.h`) |
| LE auth. requirement | `SM_AUTHREQ_BONDING | SM_AUTHREQ_MITM_PROTECTION | SM_AUTHREQ_SECURE_CONNECTION` | `sm_set_authentication_requirements` |
| LE SC-only | off (LE legacy pairing allowed) | `sm_set_secure_connections_only_mode(false)` |
| LE key size range | 7..16 (old BLE keyboards) | `sm_set_encryption_key_size_range(7, 16)` |
| LE discovery scan | active, interval 0x0060 (60 ms), window 0x0030 (30 ms), no filter | `gap_set_scan_params(1, 0x0060, 0x0030, 0)`, `gap_set_scan_duplicate_filter(false)` |
| LE connection | scan 0x0100/0x0030, interval 8..16 (10–20 ms), latency 4, supervision 300 (3 s), CE 0..0 | `gap_set_connection_parameters` |
| LE param. update range | interval 6..800, latency 0..499, supervision 10..3200 | `gap_set_connection_parameter_range` |
| GATT client security | level 2 (HOGP needs encryption) | `gatt_client_set_required_security_level(LEVEL_2)` (`src/ble/gatt_client.h`) |

Rationale for IO capabilities: classic SSP has no "KeyboardDisplay"; `DisplayYesNo` gives numeric
comparison with phones/PCs and **passkey display** with classic keyboards (the user types the shown
number on the keyboard). The Workbench UI can also enter numbers, which LE allows to declare
(`KeyboardDisplay`), so LE devices that only display a passkey are paired by passkey entry.

### 4.3 Timing

| Timer | Value | Action on expiry |
|---|---|---|
| Power-on watchdog | 20 s from `hci_power_control(HCI_POWER_ON)` | power off, retry once after 2 s; second failure → state `OFF` with `BTERR_TIMEOUT` |
| Power-off watchdog | 10 s | force `HCI_POWER_OFF` again, report state `OFF` |
| Hardware-error recovery limit | 3 recoveries per 10 min | 4th error → stay off, `BTEV_POWER` failed |
| Reconnect start after `HCI_STATE_WORKING` | 1 s | start power-on reconnect jobs |
| Discovery default duration | 10 s (1..60 allowed) | stop inquiry/scan, start name phase |
| Remote-name guard | 12 s per name | skip that name, continue |
| Name phase guard | 30 s total | end discovery |
| Found-event throttle | first sight, name change, or RSSI change ≥ 6 dB and ≥ 2 s since last post | — |
| Pairing user reply | 29 s | negative reply, result `BTERR_TIMEOUT` |
| Pairing overall guard | 60 s | `gap_disconnect`, result `BTERR_TIMEOUT` |
| LE direct connect (pairing / user connect) | 10 s | `gap_connect_cancel`, `BTERR_TIMEOUT` |
| SDP profile detection | 15 s | finish with what was found |
| LE name read (GATT 0x2A00) | 5 s | keep address-only name |
| Profile connect step | 20 s per profile | treat as failed, next profile |
| Profile disconnect before ACL drop | 2 s | `gap_disconnect` |
| Disconnect request guard | 6 s | complete request anyway |
| Link-loss reconnect back-off (host-reconnect devices) | 2 s, 10 s, 30 s | then stop until next power-on or user action |
| Power-on reconnect attempts | 3 per device: 0 s, +5 s, +15 s | then stop |
| Role-switch request after incoming ACL | 500 ms, once per link, only if ≥ 2 links | — |
| Sniff entry (core-managed links) | 5 s after all profiles on link are idle | `gap_sniff_mode_enter(h, 0x0190, 0x0320, 4, 1)` (250–500 ms) |
| Discoverable/pairable window | `BTCMD_SETSCAN` value, default 180 s, max 3600 s | discoverable + pairable off |
| Store debounce | 2 s | `core_store_flush` |

---

## 5. Data structures (`core_int.h`)

```c
/* Device record: one per paired device. Persisted (§6). */
struct CoreRecord {
    UBYTE           in_use;
    UBYTE           addr_type;        /* BD_ADDR_TYPE_ACL, _LE_PUBLIC, _LE_RANDOM (identity) */
    UBYTE           transports;       /* CORE_TRANSPORT_CLASSIC | CORE_TRANSPORT_LE */
    UBYTE           flags;            /* CORE_RECF_* below */
    bd_addr_t       addr;             /* identity address */
    UWORD           appearance;       /* LE GAP appearance, 0 = unknown */
    ULONG           cod;              /* class of device, 0 = unknown */
    ULONG           profiles;         /* BTPROF_* the device supports */
    ULONG           autoconnect;      /* BTPROF_* reconnected automatically (subset of profiles) */
    ULONG           seq;              /* pairing order, used for list order */
    UBYTE           num_settings;
    UBYTE           pad[3];
    struct { ULONG key; LONG value; } settings[CORE_MAX_SETTINGS];
    char            name[CORE_NAME_LEN];   /* remote name, UTF-8 */
    char            alias[CORE_NAME_LEN];  /* user alias, UTF-8, "" = none */
};
#define CORE_RECF_KEY_CLASSIC  0x01   /* link key present in classic DB (derived at run time) */
#define CORE_RECF_KEY_LE       0x02   /* bond present in LE device DB (derived at run time) */
#define CORE_RECF_TRUSTED      0x04   /* incoming links accepted, auto-reconnect allowed */
#define CORE_RECF_NAME_VALID   0x08   /* name came from the device */
#define CORE_RECF_PENDING      0x80   /* created by a pairing in progress, not yet persisted */

/* Link: one per ACL (classic or LE). Not persisted. */
struct CoreLink {
    UBYTE            in_use;
    UBYTE            transport;       /* CORE_TRANSPORT_* */
    UBYTE            addr_type;       /* as seen on the link (LE: may be resolvable before identity known) */
    UBYTE            state;           /* LINK_UP, LINK_DISCONNECTING */
    bd_addr_t        addr;            /* identity address once known */
    hci_con_handle_t handle;
    UBYTE            incoming;        /* remote paged us / we did not create it */
    UBYTE            role;            /* HCI_ROLE_MASTER / HCI_ROLE_SLAVE */
    UBYTE            mode;            /* 0 active, 2 sniff (HCI mode change) */
    UBYTE            lflags;          /* LINKF_ROLE_TRIED, LINKF_NAME_ASKED, LINKF_DEDICATED, LINKF_BOND_LOST */
    ULONG            prof_connected;  /* BTPROF_* currently connected on this link */
    ULONG            prof_active;     /* BTPROF_* that demand CORE_LPM_ACTIVE */
    btstack_timer_source_t timer;     /* role switch / sniff / disconnect guard */
};

/* Discovery cache entry (RAM only). */
struct CoreDiscEntry {
    UBYTE     in_use, addr_type, transports, name_state; /* NAME_NONE/SHORT/COMPLETE/ASKED/FAILED */
    bd_addr_t addr;
    BYTE      rssi;  UBYTE psrm;  UWORD clock_offset;   /* psrm/clock offset for remote name request */
    ULONG     cod;   UWORD appearance; UWORD pad;
    ULONG     profiles;                                 /* BTPROF_* hints from CoD/EIR/AD */
    ULONG     last_post_ms; BYTE last_post_rssi; UBYTE posted; UWORD pad2;
    char      name[CORE_NAME_LEN];
};

/* Pairing session (one at a time, see §7.4). */
struct CorePairing {
    UBYTE            active, transport, addr_type, method;  /* BTPAIR_* */
    UBYTE            state;                                 /* PS_* in §7.4 */
    UBYTE            local;          /* started by BTCMD_PAIR */
    UBYTE            remote_io, remote_auth;                /* classic IO capability response */
    bd_addr_t        addr;
    hci_con_handle_t handle;
    ULONG            id;             /* increments per request event, echoed by BTCMD_PAIRREPLY */
    ULONG            value;          /* number shown / suggested PIN */
    ULONG            pflags;         /* BTPAIRF_* from BTCMD_PAIR */
    struct IOBTReq  *io;             /* pending BTCMD_PAIR, or NULL */
    btstack_timer_source_t reply_timer, guard_timer;
};

/* Connect job (outgoing connect / reconnect), FIFO of CORE_MAX_DEVICES. */
struct CoreJob {
    UBYTE            in_use, addr_type, reason, attempt;   /* reason: JOB_USER, JOB_POWERON, JOB_LINKLOSS, JOB_PAIRED, JOB_INCOMING */
    bd_addr_t        addr;
    ULONG            wanted, remaining, connected, failed;  /* BTPROF_* */
    const struct CoreProfile *current;
    struct IOBTReq  *io;             /* pending BTCMD_CONNECT, or NULL */
    ULONG            due_ms;         /* not before this time (back-off) */
};

/* Global state. */
struct CoreState {
    UBYTE  power;                    /* CORE_PWR_OFF, _STARTING, _ON, _STOPPING, _RECOVERING, _FAILED */
    UBYTE  power_attempt;
    UBYTE  scan_flags;               /* BTSCAN_CONNECTABLE | BTSCAN_DISCOVERABLE | BTSCAN_PAIRABLE */
    UBYTE  hwerr_count;
    ULONG  hwerr_window_ms;
    LONG   last_error;
    ULONG  pair_seq, rec_seq;
    struct IOBTReq *power_io;        /* pending BTCMD_POWER */
    btstack_timer_source_t power_timer, scan_timer, store_timer, reconnect_timer;
    char   local_name_utf8[CORE_NAME_LEN];
    btstack_packet_callback_registration_t hci_cb, sm_cb;
};
```

Static instances: `core_records[CORE_MAX_DEVICES]`, `core_links[CORE_MAX_LINKS]`,
`core_disc[CORE_DISC_MAX]`, `core_pairing`, `core_jobs[CORE_MAX_DEVICES]`,
`core_profiles[CORE_MAX_PROFILES]`, `core_state`, `core_sdp_pool[CORE_SDP_POOL]`,
`core_info[2]` + `core_info_index` (§8.3).

**Record identity rule** (`core_addr_same`): two addresses denote the same device if the 6 bytes
are equal and both are "public kind" (`BD_ADDR_TYPE_ACL`, `_LE_PUBLIC`, `_LE_PUBLIC_IDENTITY`) or
both are "random kind" (`_LE_RANDOM`, `_LE_RANDOM_IDENTITY`). So a dual-mode device seen by inquiry
and by LE scan with the same public address is one entry with both transport bits.

---

## 6. Persistence: `ENVARC:BoingTooth/Devices`

Owner: P3. Keys themselves are **not** in this file: classic link keys are in BTstack's link-key DB
(`btstack_link_key_db_tlv`, tags `'BTL'+n`) and LE bonds in `le_device_db_tlv`, both stored by P2's
TLV back end (DESIGN §3). The record file holds everything else.

### 6.1 Locations

- Load: `ENV:BoingTooth/Devices`, else `ENVARC:BoingTooth/Devices`, else `ENVARC:BoingTooth/Devices.bak`.
- Save (debounced): write `ENVARC:BoingTooth/Devices.new`; `DeleteFile(Devices.bak)`;
  `Rename(Devices, Devices.bak)`; `Rename(Devices.new, Devices)`; then write the same bytes to
  `ENV:BoingTooth/Devices` (plain overwrite). Directories are created with `CreateDir` if missing.
  A failure posts `BTEV_ERROR` (`BTERR_IO`) once and retries at the next change.

### 6.2 Format (text, Latin-1-safe because names are stored as escaped UTF-8)

```
# BoingTooth device records - written by boingtooth.device, do not edit while it runs
version 1
device 00:1F:20:AB:CD:EF classic
  name "Logitech K810"
  alias ""
  transports classic
  cod 0x002540
  appearance 0x0000
  profiles hid
  autoconnect hid
  trusted yes
  seq 3
  set HPRT 1
  set KMAP 0
end
device C4:12:34:56:78:9A le-random
  name "MX Keys Mini"
  transports le
  profiles hogp
  autoconnect hogp
  trusted yes
  seq 4
end
```

Grammar (one statement per line, max 255 bytes, leading blanks ignored, `#` comment lines):

| Line | Meaning |
|---|---|
| `version 1` | must be first statement; other versions → file ignored (logged), records start empty |
| `device <addr> <classic|le-public|le-random>` | opens a record; address `XX:XX:XX:XX:XX:XX` hex |
| `name "<str>"`, `alias "<str>"` | UTF-8 bytes; escapes `\"`, `\\`, `\xHH` for bytes < 0x20 or ≥ 0x7F |
| `transports <list>` | comma list of `classic`, `le` |
| `cod 0x<hex>`, `appearance 0x<hex>`, `seq <dec>` | numbers |
| `profiles <list>`, `autoconnect <list>` | comma list of profile tokens (`CoreProfile.name`) or `-` for none; unknown tokens are kept as bits only if a profile with that token registers later (they are stored as text in a side table of 4 unknown tokens per record and re-emitted on save) |
| `trusted yes|no` | |
| `set <4CC> <dec>` | per-device setting; 4CC = 4 printable chars of the ULONG key, big-endian |
| `end` | closes the record |

Parser: hand-written, no libc (`core_store_parse_line`). A malformed line is skipped and logged;
a record without valid `device` line or without `end` before EOF is dropped. Paired state is
**not** stored: it is derived from the key DBs at power-on (§7.6).

---

## 7. State machines

### 7.1 Power

```
            core_init / BTCMD_POWER on
   OFF ─────────────────────────────────▶ STARTING ──(BTSTACK_EVENT_STATE=WORKING)──▶ ON
    ▲  ▲                                   │   │                                       │
    │  │ 2nd failure (BTERR_TIMEOUT /      │   └─ watchdog 20 s / POWERON_FAILED ──▶ (OFF, retry
    │  │ BTSTACK_EVENT_POWERON_FAILED)      │        once after 2 s → STARTING)         │
    │  └────────────────────────────────────┘                                          │
    │                                                                                  │
    │        BTSTACK_EVENT_STATE=OFF                       BTCMD_POWER off / shutdown  │
    └──────────────────────────────── STOPPING ◀───────────────────────────────────────┘
                                         ▲
   ON ──(hardware error, < 3 per 10 min)─▶ RECOVERING: HCI_POWER_OFF; at OFF → STARTING
```

- `STARTING`: `hci_power_control(HCI_POWER_ON)` (`src/hci.h`). The call only starts the sequence;
  it completes inside P2's run loop, so all profile inits (called after `core_init`, before
  `port_run`) are registered before `HCI_STATE_WORKING` arrives.
- Entering `ON` (`core_on_working`): read local address (`gap_local_bd_addr`), reconcile records
  with key DBs (§7.6), apply scan mode, `core_prof_power(TRUE)`, start LE white-list
  auto-connections (§7.5), arm reconnect timer (1 s), post `BTEV_POWER` (`BTPWR_ON`), complete the
  pending `BTCMD_POWER`, update info snapshot. Last step: `ctrl_core_working()` (P7): core's handler runs
  after P7's in BTstack's list, so the gated requests are replayed and the POWER-on waiters completed
  only now, when `core_is_powered()` is true (nothing happens if P7 turned the state into `BTCTRL_ERROR`).
- `STOPPING` (`core_power_off`): stop discovery (`BTERR_ABORTED`), abort pairing, cancel jobs
  (pending `BTCMD_CONNECT` → `BTERR_ABORTED`), `gap_auto_connection_stop_all`, flush store,
  `core_prof_power(FALSE)`, `hci_power_control(HCI_POWER_OFF)` (BTstack disconnects all links while
  halting). On `HCI_STATE_OFF`: clear link table, post `BTEV_POWER` (`BTPWR_OFF`).
- `RECOVERING` (`core_on_hw_error`, from `hci_set_hardware_error_callback`): post
  `BTEV_ERROR` (`BTERR_HARDWARE`, code), then as STOPPING but without completing user requests with
  errors other than `BTERR_ABORTED`; at OFF go to STARTING. P2's control layer decides whether the
  power line may really be cycled (shared line, STUDY §4.2); P3 only uses `hci_power_control`.

### 7.2 Discovery (`core_disc.c`)

```
IDLE ──BTCMD_INQUIRY──▶ SEARCH ──(inquiry complete && LE timer expired)──▶ NAMES ──(no name left)──▶ IDLE
  ▲                        │                                                 │
  └──── BTCMD_CANCELINQUIRY / AbortIO / BTCMD_PAIR / power off ──────────────┘ (post BTEV_INQUIRY_DONE)
```

- Start (`core_disc_start(flags, seconds, io)`): requires `ON` (`BTERR_NOT_POWERED`), no discovery
  and no pairing in progress (`BTERR_BUSY`). Clears the cache.
  - Classic (`BTINQ_CLASSIC`): `gap_inquiry_set_lap(GAP_IAC_GENERAL_INQUIRY` or
    `GAP_IAC_LIMITED_INQUIRY` with `BTINQ_LIMITED)`, `gap_inquiry_start(n)` with
    `n = clamp((seconds*100+127)/128, 1, 0x30)`.
  - LE (`BTINQ_LE`): scan parameters of §4.2, `gap_start_scan()`, timer `seconds`.
  - Default flags: both; `BTINQ_NONAMES` skips the name phase.
- Results:
  - `GAP_EVENT_INQUIRY_RESULT` (`gap_event_inquiry_result_get_*`, `src/btstack_event.h`): address,
    page-scan repetition mode, CoD, clock offset, RSSI if available, name if the EIR had one
    (BTstack truncates at `GAP_INQUIRY_MAX_NAME_LEN`, 32).
  - Raw `HCI_EVENT_EXTENDED_INQUIRY_RESPONSE` (the HCI handler sees raw events too): parsed with
    `ad_iterator_*` (`src/ad_parser.h`) for 16-bit UUID lists (types 0x02/0x03) → profile hints,
    and for the full complete/short name (up to 63 bytes, better than the 32-byte GAP copy).
  - `GAP_EVENT_ADVERTISING_REPORT` (`gap_event_advertising_report_get_*`): address + type, RSSI,
    AD data; parsed for flags (0x01, ignore entries with neither general nor limited discoverable
    flag unless the address is already a paired record), UUID16 lists (0x02/0x03), complete/short
    name (0x09/0x08), appearance (0x19). Scan responses (event type 4) merge into the same entry.
  - Profile hints (`core_disc_hints`): CoD major class 0x05 (peripheral) → `BTPROF_HID`; 0x04
    (audio/video) → `BTPROF_A2DP`; minor 0x01/0x02 of audio (headset, hands-free) also
    `BTPROF_HFP`; UUID16 matched against every registered profile's `remote_uuids`
    (`core_prof_match_uuid16`); LE appearance category 0x03C0–0x03CF or UUID 0x1812 → `BTPROF_HOGP`.
  - Merge by the record identity rule; new entry or changed name → `BTEV_DEVICE_FOUND`; RSSI
    updates follow the throttle of §4.3. Entries for paired records carry `BTFOUNDF_PAIRED`.
  - Cache full → result ignored (logged once per discovery).
- `GAP_EVENT_INQUIRY_COMPLETE` and LE timer expiry (`gap_stop_scan`) both needed to leave SEARCH.
- NAMES: classic entries without a complete name, one at a time:
  `gap_remote_name_request(addr, psrm, clock_offset | 0x8000)`; guard 12 s; on
  `HCI_EVENT_REMOTE_NAME_REQUEST_COMPLETE` (status 0) store the name and post `BTEV_DEVICE_NAME`.
  Names are never requested during the inquiry itself (paging during inquiry is unreliable).
  If `gap_remote_name_request` returns `ERROR_CODE_COMMAND_DISALLOWED` (a name request of another
  user is active) the entry is retried after the next `REMOTE_NAME_REQUEST_COMPLETE` (max 3 tries).
- End: post `BTEV_INQUIRY_DONE` (count, error), complete `BTCMD_INQUIRY` (`io_Actual` = number of
  entries, error `0` or the abort reason). Cancel: `gap_inquiry_stop()` and `gap_stop_scan()`, then
  directly to the end (pending name request is left to complete and ignored).
- The cache stays valid after the end so `BTCMD_PAIR` can use CoD/psrm hints; it is cleared at the
  next start or at power off.

### 7.3 Pairing policy

A pairing (any transport, either initiator) is **allowed** (`core_pair_allowed`) only if all hold:

1. power `ON`, no other pairing session active (else: negative reply, BUSY);
2. the device already has a record, or fewer than `CORE_MAX_DEVICES` records exist (no key eviction);
3. at least one of: started by `BTCMD_PAIR`; the ACL was created by us (outgoing, e.g. a P5 RFCOMM
   connect to a new device); the controller is **pairable** (`BTSCAN_PAIRABLE` window open).

Re-pairing initiated by a remote paired device whose key was lost is treated like any remote
pairing: allowed only in the pairable window (prevents impersonation by address spoofing).

Answers that need no user: Just Works with `local` session → auto-accept (BTstack's
`gap_ssp_confirmation_response` / `sm_just_works_confirm`); `BTPAIRF_PIN0000` → legacy PIN "0000"
sent automatically. Everything else becomes a `BTEV_PAIR_REQUEST`.

Classic acceptance is decided at the IO-capability stage thanks to
`ENABLE_EXPLICIT_IO_CAPABILITIES_REPLY` (P2): on `HCI_EVENT_IO_CAPABILITY_REQUEST` P3 calls
`gap_ssp_io_capabilities_response(addr)` or `gap_ssp_io_capabilities_negative(addr)`
(`src/gap.h`). Legacy: `gap_pin_code_negative`. LE: `sm_bonding_decline(handle)`.

### 7.4 Pairing session (`core_pair.c`)

States `PS_IDLE → PS_LINK → PS_AUTH → PS_WAIT_USER → PS_AUTH → PS_PROFILES → PS_IDLE`.

```
BTCMD_PAIR(addr)          remote starts (IO cap req / PIN req / SM_EVENT_*)
     │                              │ allowed? no → negative reply, stay IDLE
     ▼                              ▼
  PS_LINK ──link up──▶ PS_AUTH ◀────┘
     │                   │  request needing the user → post BTEV_PAIR_REQUEST → PS_WAIT_USER
     │                   │       BTCMD_PAIRREPLY / 29 s timeout ─────────────▶ PS_AUTH
     │                   │  pairing complete (success) → record created/updated
     │                   ▼
     │              PS_PROFILES: SDP detect (classic) / GATT name (LE), then connect profiles
     │                   │                                       (BTPAIRF_CONNECT, default on)
     └── failure at any stage (status ≠ 0, timeout, abort) ──▶ post BTEV_PAIR_RESULT, PS_IDLE
```

**Starting (`core_pair_start(addr, type, pflags, io)`)**: checks policy 1–2, stops discovery
(`core_disc_stop(BTERR_ABORTED)`), existing bond for that device → it is dropped first (the user
asked to pair again).

- Classic: `gap_dedicated_bonding(addr, 0)` (`src/gap.h`). `mitm=0` means security level 2, so
  devices without IO still pair (Just Works); MITM is still requested through the authentication
  requirement of §4.2, so keyboards and phones use passkey / numeric comparison.
- LE: LE white-list arbiter (§7.5) pauses auto-connection, `gap_connect(addr, type)`, 10 s timer;
  on `GAP_SUBEVENT_LE_CONNECTION_COMPLETE` (in `HCI_EVENT_META_GAP`) → `sm_request_pairing(handle)`.

**Event → public request mapping** (`BTEV_PAIR_REQUEST`, union `pair`: id, method, value, flags):

| BTstack event (file) | Condition | Method / action |
|---|---|---|
| `HCI_EVENT_IO_CAPABILITY_RESPONSE` (`hci_event_io_capability_response_get_*`) | — | remember remote IO cap and auth req |
| `HCI_EVENT_IO_CAPABILITY_REQUEST` | policy | `gap_ssp_io_capabilities_response` / `_negative` |
| `HCI_EVENT_USER_CONFIRMATION_REQUEST` (`..._get_numeric_value`) | remote IO = NoInputNoOutput, or neither side's auth req has bit 0 (MITM) | Just Works: local → `gap_ssp_confirmation_response`; remote → `BTPAIR_JUSTWORKS` |
| same | otherwise | `BTPAIR_CONFIRM`, value = 6-digit number |
| `HCI_EVENT_USER_PASSKEY_NOTIFICATION` (`..._get_numeric_value`) | — | `BTPAIR_PASSKEY_DISPLAY`, value; no reply needed (reply with reject → `gap_disconnect`) |
| `HCI_EVENT_KEYPRESS_NOTIFICATION` | — | `BTEV_PAIR_KEYPRESS` (digit entered / erased / cleared / completed) |
| `HCI_EVENT_USER_PASSKEY_REQUEST` | (only if a remote forces it) | `BTPAIR_PASSKEY_ENTRY` → `gap_ssp_passkey_response` / `_negative` |
| `HCI_EVENT_PIN_CODE_REQUEST` | `BTPAIRF_PIN0000` | `gap_pin_code_response(addr, "0000")` |
| same | CoD minor = keyboard (major 0x05, minor bits 0x40) | `BTPAIR_PIN` with `BTPAIRREQF_TYPE_ON_DEVICE`, value = suggested random 6-digit PIN (`core_prng`); UI shows it, user types it on the keyboard + Return, UI replies with it |
| same | otherwise | `BTPAIR_PIN` → `gap_pin_code_response(addr, pin)` / `gap_pin_code_negative` |
| `SM_EVENT_JUST_WORKS_REQUEST` (`src/ble/sm.h` events) | local | `sm_just_works_confirm` |
| same | remote | `BTPAIR_JUSTWORKS` → `sm_just_works_confirm` / `sm_bonding_decline` |
| `SM_EVENT_NUMERIC_COMPARISON_REQUEST` | — | `BTPAIR_CONFIRM` → `sm_numeric_comparison_confirm` / `sm_bonding_decline` |
| `SM_EVENT_PASSKEY_DISPLAY_NUMBER` | — | `BTPAIR_PASSKEY_DISPLAY` (reject → `sm_bonding_decline`) |
| `SM_EVENT_PASSKEY_DISPLAY_CANCEL` | — | `BTEV_PAIR_CANCEL` |
| `SM_EVENT_PASSKEY_INPUT_NUMBER` | — | `BTPAIR_PASSKEY_ENTRY` → `sm_passkey_input(handle, value)` / `sm_bonding_decline` |
| `SM_EVENT_KEYPRESS_NOTIFICATION` | — | `BTEV_PAIR_KEYPRESS` |
| `SM_EVENT_SECURITY_REQUEST` | not allowed by policy | `sm_bonding_decline` (BTstack starts pairing itself otherwise) |
| `SM_EVENT_IDENTITY_CREATED` (`sm_event_identity_created_get_identity_*`) | — | record keyed by identity address/type |
| `GAP_EVENT_PAIRING_STARTED` / `SM_EVENT_PAIRING_STARTED` | — | session to `PS_AUTH` (creates a session for remote-initiated pairing) |
| `GAP_EVENT_PAIRING_COMPLETE` (`gap_event_pairing_complete_get_status`) | — | classic result |
| `SM_EVENT_PAIRING_COMPLETE` (`sm_event_pairing_complete_get_status/_reason`) | — | LE result |
| `GAP_EVENT_DEDICATED_BONDING_COMPLETED` | — | classic `BTCMD_PAIR` link phase done (§7.4 end) |
| `SM_EVENT_REENCRYPTION_COMPLETE` status `ERROR_CODE_PIN_OR_KEY_MISSING` | bonded LE reconnect | bond lost: `BTEV_PAIR_RESULT` with `BTERR_KEY_MISSING`, `gap_disconnect`; no automatic re-pairing |
| `HCI_EVENT_AUTHENTICATION_COMPLETE` status `ERROR_CODE_PIN_OR_KEY_MISSING` on a non-pairing link | classic | same "bond lost" handling |

Only one request is outstanding at a time; each new request event increments `id`. A
`BTCMD_PAIRREPLY` whose id or address does not match → `BTERR_NOT_FOUND` (stale dialog). Note that
BTstack keeps a single pending classic reply (`gap_pairing_state` in `hci.c`), which is why only one
session exists.

**Completion (success)**:

- Classic: bonded if `gap_get_link_key_for_bd_addr(addr, ...)` now returns a key (BTstack only stores
  it when bondable and the level is sufficient, `hci.c` LINK_KEY_NOTIFICATION). LE: bonded if
  `sm_le_device_index(handle) >= 0`.
- Record created/updated (`core_rec_create`; name from discovery cache if any; CoD/appearance;
  profile hints; `trusted` = yes; `autoconnect` = hints ∩ profiles flagged `HOST_RECONNECT` or
  `CONNECT_ON_INCOMING`), `CORE_RECF_PENDING` cleared, store scheduled, `BTEV_DEVICE_CHANGED`
  (`BTDEVCHG_ADDED`).
- `PS_PROFILES`:
  - Classic: `core_prof_sdp_discover(addr)` (§7.7) adds the exact profile mask; with
    `ENABLE_EXPLICIT_DEDICATED_BONDING_DISCONNECT` (P2) the bonding ACL stays up and the SDP query and
    profile connects reuse it; without it BTstack drops the ACL and the query re-pages — the flow is
    the same either way. If the name is still unknown, `gap_remote_name_request` on the live link.
  - LE: if no name yet, read GAP Device Name (`gatt_client_read_value_of_characteristics_by_uuid16(
    handler, handle, 0x0001, 0xFFFF, ORG_BLUETOOTH_CHARACTERISTIC_GAP_DEVICE_NAME)`, 5 s).
  - Then, with `BTPAIRF_CONNECT`, a connect job (`JOB_PAIRED`) for `autoconnect` profiles.
- Post `BTEV_PAIR_RESULT` (error 0, bonded flag), complete `BTCMD_PAIR` (`io_Actual` = profiles).

**Completion (failure)**: remove a `PENDING` record, map status with `core_err_from_hci`
(`ERROR_CODE_AUTHENTICATION_FAILURE` → `BTERR_AUTH_FAILED`, `ERROR_CODE_PAIRING_NOT_ALLOWED` /
user reject → `BTERR_REJECTED`, `ERROR_CODE_PAGE_TIMEOUT` / connection timeout → `BTERR_TIMEOUT`,
`ERROR_CODE_INSUFFICIENT_SECURITY` → `BTERR_SECURITY`), post `BTEV_PAIR_RESULT`, complete the request.

**Unpair (`core_unpair(addr, type, flags, io)`)**:

1. record lookup (`BTERR_NOT_FOUND` unless `BTUNPAIRF_ALL`);
2. stop jobs for it; `gap_auto_connection_stop(type, addr)`;
3. if linked: profiles' `disconnect`, then `gap_disconnect`; wait for disconnection (6 s guard);
4. `gap_drop_link_key_for_bd_addr(addr)` (classic DB) **and** `gap_delete_bonding(type, addr)` for
   the LE DB with the record's LE type and, for public-kind records, also
   `BD_ADDR_TYPE_LE_PUBLIC` (covers CTKD-derived bonds);
5. each profile's `device_removed`; remove record; store; `BTEV_DEVICE_CHANGED` (`BTDEVCHG_REMOVED`);
   complete request.

`BTUNPAIRF_ALL`: the same for every record, then `gap_delete_all_link_keys()` and removal of every
LE DB entry (`le_device_db_info` loop + `gap_delete_bonding`) to clear orphans.

### 7.5 Links, acceptance, reconnect (`core_conn.c`)

**Acceptance filter** `int core_conn_accept_filter(bd_addr_t addr, hci_link_type_t type)`
(registered with `gap_register_classic_connection_filter`; return 1 accept, 0 reject):

| Case | Decision |
|---|---|
| SCO/eSCO | accept iff an ACL to `addr` exists |
| ACL, links already `CORE_MAX_LINKS` | reject |
| ACL, record exists and trusted | accept (page from device → reconnect path) |
| ACL, record exists, not trusted | reject |
| ACL, unknown device, pairable window open | accept (it may pair; policy §7.3 still applies) |
| ACL, unknown device, a `BTCMD_PAIR` to it is running (crossed connection) | accept |
| otherwise | reject (`ERROR_CODE_CONNECTION_REJECTED_DUE_TO_SECURITY_REASONS` by BTstack) |

LE: the Amiga is central only (no advertising), so no LE acceptance is needed.

**Link table**: `HCI_EVENT_CONNECTION_REQUEST` marks the address as incoming;
`HCI_EVENT_CONNECTION_COMPLETE` (status 0) and `GAP_SUBEVENT_LE_CONNECTION_COMPLETE` add a
`CoreLink`, post `BTEV_CONNECTED`; `HCI_EVENT_DISCONNECTION_COMPLETE` removes it, posts
`BTEV_DISCONNECTED` (reason), clears profile bits (profiles report their own state too),
completes pending disconnect requests and triggers the reconnect rules below.
`HCI_EVENT_ROLE_CHANGE` and `HCI_EVENT_MODE_CHANGE` update role and mode.
`SM_EVENT_IDENTITY_RESOLVING_SUCCEEDED` replaces a resolvable address by the identity address.

**Role switch**: we ask to be master for incoming links (`hci_set_master_slave_policy`). If an
incoming classic link still ends with us as slave and there are ≥ 2 links, 500 ms later
`gap_request_role(addr, HCI_ROLE_MASTER)` once (`LINKF_ROLE_TRIED`); a refused switch is logged and
kept (some headsets refuse; the link works, only the 7-link capacity may suffer).

**Sniff policy** (`core_link_eval_sniff`):

- Links with a profile flagged `CORE_PROF_F_DEVICE_SNIFF` connected (HID): never sniffed or
  un-sniffed by the core; the device manages it (link policy allows it).
- Other classic links: if any connected profile demands `CORE_LPM_ACTIVE` (A2DP streaming, HFP SCO,
  RFCOMM data) and mode is sniff → `gap_sniff_mode_exit(handle)`; if all are idle for 5 s and we are
  master → `gap_sniff_mode_enter(handle, 0x0190, 0x0320, 4, 1)`.
- Profiles report demand with `core_link_power_mode()`.

**Connect jobs** (`core_conn_connect(addr, type, mask, reason, io)`), FIFO, one job running:

1. requires `ON` and a record (`BTERR_NOT_FOUND`), no pairing (`BTERR_BUSY`), fewer than
   `CORE_MAX_LINKS` links unless already linked (`BTERR_NO_RESOURCES`);
2. `wanted = mask ? mask & record.profiles : record.autoconnect` (`BTERR_UNSUPPORTED` if 0);
3. LE device not linked: white-list arbiter → `gap_connect`, 10 s; failure → job failed;
4. for each wanted profile in ascending `priority`, call `connect(addr, type, flags)`; the profile
   answers asynchronously with `core_profile_state(...)` (`CONNECTED` / `FAILED`); 20 s per step;
   `connect` returning `BTERR_UNSUPPORTED` (e.g. P4 for a HID device that reconnects by itself,
   `HIDReconnectInitiate`) counts as "not attempted" and is not retried;
5. job end: `io_Actual` = connected mask, error 0 if ≥ 1 profile connected or nothing was attempted
   for a reconnect, else the first profile error; `BTEV_PROFILE` events are posted per profile as
   they report.

Classic profiles create the ACL themselves (`l2cap_create_channel` inside `hid_host`, `a2dp`, `rfcomm`
etc.); running one job at a time guarantees only one page at a time (the controller pages one
device at a time and BTstack does not serialise create-connection commands across connections).
LE profiles (HOGP) need the link first: the core creates it in step 3 and passes the job to the
profile with the link up (`core_link_handle()` gives the handle).

**LE white-list arbiter**: BTstack allows either direct `gap_connect` or white-list
auto-connection (`gap_auto_connection_start`), not both (`gap_connect` returns
`ERROR_CODE_COMMAND_DISALLOWED` while a white-list connect is active). The core keeps its own set
of "LE autoconnect" records; for a direct connect it calls `gap_auto_connection_stop_all()`, then
`gap_connect()`, and on completion/timeout `core_le_whitelist_restore()` re-adds every LE record
with `autoconnect` ≠ 0, trusted, and not linked. On an LE connection from the white list the core
calls `gap_auto_connection_stop(type, addr)` for that device; on its disconnection it calls
`gap_auto_connection_start` again (no limit: white-list connecting costs no host work).
Resolvable private addresses are handled by the controller resolving list loaded from the LE DB
(`ENABLE_LE_PRIVACY_ADDRESS_RESOLUTION`, P2); controllers without a resolving list reconnect only
devices that use their identity address (F5 test T3.18 decides).

**Auto-reconnect rules**:

| Trigger | Classic records | LE records |
|---|---|---|
| Power on (`WORKING` + 1 s) | job `JOB_POWERON` for trusted records whose `autoconnect` contains a profile with `CORE_PROF_F_HOST_RECONNECT`; attempts at 0, +5, +15 s | white-list auto-connection |
| Link loss (reason `ERROR_CODE_CONNECTION_TIMEOUT` 0x08, `ERROR_CODE_LMP_RESPONSE_TIMEOUT_LL_RESPONSE_TIMEOUT` 0x22) | job `JOB_LINKLOSS` back-off 2 / 10 / 30 s | back to white list |
| Remote disconnect (0x13–0x15: user ended, low resources, power off) | none (device turned off) | back to white list |
| Local disconnect (`BTCMD_DISCONNECT`) | none | not re-added until next power-on or `BTCMD_CONNECT` (`CORE_LINKF_USER_OFF` kept in RAM) |
| Page from device (incoming ACL of trusted record) | after 4 s, job `JOB_INCOMING` for `autoconnect` profiles flagged `CORE_PROF_F_CONNECT_ON_INCOMING` that the device did not open itself | — |

Jobs are not started while discovery or pairing is running; they wait (no attempt is consumed).
A job that is already running when a pairing starts finishes its current page (5 s at most) and then
waits before it pages again; the classic pairing starts when no outgoing ACL is being set up.

### 7.6 Records ↔ key DB reconciliation (`core_rec_reconcile`, at every `ON`)

- Walk the classic DB (`gap_link_key_iterator_init/_get_next/_done`): key without record → create a
  minimal record (transports classic, trusted, name empty, profiles 0) and schedule a name request
  and SDP detection on its next connection; record with key → `CORE_RECF_KEY_CLASSIC`.
- Walk the LE DB (`le_device_db_max_count`, `le_device_db_info`): same with `CORE_RECF_KEY_LE`.
- Record with neither flag → it lost its bond (TLV deleted by the user): record removed,
  `BTEV_DEVICE_CHANGED` removed, store scheduled.

### 7.7 Remote profile detection (`core_prof_sdp_discover`)

`sdp_client_register_query_callback` (waits until BTstack's single SDP client is free, because P4/P5/P6
also query) → `sdp_client_query(handler, addr, {DES: UUID16 0x0100 (L2CAP)}, {DES: attribute
0x0001 ServiceClassIDList})` (`src/classic/sdp_client.h`). `SDP_EVENT_QUERY_ATTRIBUTE_VALUE`
bytes are assembled per record (max 64 bytes, larger values skipped), parsed with
`des_iterator_init_with_len` (peer data: bounded), `des_iterator_*`, `de_get_element_type` and
`de_get_uuid32` (`src/classic/sdp_util.h`); each UUID is matched against the registered
profiles' `remote_uuids`. `SDP_EVENT_QUERY_COMPLETE` or 15 s → `record.profiles |=` matches; if
`autoconnect` was derived from hints only, it is recomputed; store; `BTEV_DEVICE_CHANGED`.

---

## 8. Functions

### 8.1 `core_init.c`

| Signature | Behaviour |
|---|---|
| `BTErr core_init(void)` | Called by P7 on the BT task after `port_init`. Gets the TLV (`btstack_tlv_get_instance`, error `BTERR_NOT_READY` if P2 set none); `le_device_db_tlv_configure(tlv, ctx)` (must precede `sm_init`, which calls `le_device_db_init`); `hci_set_link_key_db(btstack_link_key_db_tlv_get_instance(tlv, ctx))`; `l2cap_init`; `sdp_init`; `sm_init`; `rfcomm_init`; `gatt_client_init`; registers `core_hci_handler` (`hci_add_event_handler`) and `core_sm_handler` (`sm_add_event_handler`); `core_apply_gap_defaults()`; `core_conn_init()`; `core_power_request(TRUE, NULL)`. The device records are loaded by `core_load_records()`, which P7 calls once after every package has initialised (the parser needs the profile names) and before the first request is dispatched; it does nothing if `core_init` failed, and runs once per boot (the records stay in memory across STOP and START). Errors are logged, never fatal. Returns `BTERR_OK` or the first error. |
| `void core_shutdown(void)` | Called by P7 before `port_stop`. Completes all pending requests with `BTERR_ABORTED`, stops discovery/pairing/jobs, `core_store_flush()`, `core_power_off()` and runs no further jobs. Idempotent. |
| `static void core_apply_gap_defaults(void)` | All calls of §4.2. |
| `static void core_hci_handler(uint8_t type, uint16_t ch, uint8_t *pkt, uint16_t size)` | `HCI_EVENT_PACKET` only. Power events (`BTSTACK_EVENT_STATE`, `BTSTACK_EVENT_POWERON_FAILED`, `BTSTACK_EVENT_SCAN_MODE_CHANGED`) handled here; then fan-out in fixed order: `core_disc_on_event`, `core_pair_on_event`, `core_conn_on_event`, `core_prof_on_event`. |
| `static void core_sm_handler(uint8_t type, uint16_t ch, uint8_t *pkt, uint16_t size)` | `core_pair_on_sm_event`, then `core_conn_on_sm_event`. |
| `void core_power_request(BOOL on, struct IOBTReq *io)` | Starts the transition of §7.1; a second request while one is pending → `BTERR_BUSY`; same state → completes at once. |
| `static void core_on_working(void)` / `static void core_on_off(void)` | §7.1 entry actions. |
| `static void core_power_watchdog(btstack_timer_source_t *t)` | Watchdogs of §4.3. |
| `static void core_on_hw_error(uint8_t code)` | Recovery of §7.1 with the 3-per-10-min limit. |
| `BTErr core_scan_set(ULONG flags, ULONG seconds)` | Connectable → `gap_connectable_control`, saved with `cfg_set_connectable` (P7); discoverable → `gap_discoverable_control(1)`; pairable is a P3 flag. Discoverable/pairable window timer (`seconds`, 0 → 180, max 3600); expiry turns both off. Posts `BTEV_SCANMODE`. |
| `BTErr core_set_local_name(const char *latin1)` | Length 1..`CORE_NAME_LEN-1` after conversion else `BTERR_BADARG`; converts to UTF-8 into the static buffer, `gap_set_local_name`, `cfg_set_local_name` (P7) to persist; info update. |
| `void core_get_info(struct CoreInfo *out)` | **Any context** (quick-safe `BTCMD_GETINFO`): `Forbid()`, copy `core_info[core_info_index]`, `Permit()`. |
| `void core_info_update(void)` | BT task: fills the other buffer, then `Forbid()`, flips `core_info_index`, `Permit()`. Called on every change of power, scan mode, links, records, discovery, name, error. |
| `BOOL core_is_powered(void)` | `power == CORE_PWR_ON`. |

### 8.2 `core_disc.c`

| Signature | Behaviour |
|---|---|
| `BTErr core_disc_start(ULONG flags, ULONG seconds, struct IOBTReq *io)` | §7.2. Returns error immediately or keeps `io` pending. |
| `void core_disc_stop(BTErr reason)` | Cancel and finish with `reason` (no-op if idle). |
| `BOOL core_disc_active(void)` | — |
| `void core_disc_on_event(const uint8_t *pkt, uint16_t size)` | Handles `GAP_EVENT_INQUIRY_RESULT`, `HCI_EVENT_EXTENDED_INQUIRY_RESPONSE`, `GAP_EVENT_INQUIRY_COMPLETE`, `GAP_EVENT_ADVERTISING_REPORT`, `HCI_EVENT_REMOTE_NAME_REQUEST_COMPLETE` (also for names asked by `core_conn`/`core_pair`: stores into the record). |
| `const struct CoreDiscEntry *core_disc_lookup(const bd_addr_t a, UBYTE type)` | For pairing hints (CoD → PIN method; profiles; name). |
| `static void core_disc_parse_ad(struct CoreDiscEntry *e, const uint8_t *data, UBYTE len, BOOL eir)` | AD/EIR parsing of §7.2 with `ad_iterator_*`. |
| `static void core_disc_post(struct CoreDiscEntry *e, UWORD type)` | Builds `BTEV_DEVICE_FOUND` / `BTEV_DEVICE_NAME` (name converted UTF-8 → Latin-1; alias of a paired record wins). |
| `static void core_disc_next_name(void)` | Name phase step; ends discovery when none left. |
| `static void core_disc_timer(btstack_timer_source_t *t)` | LE scan end, name guard, name-phase guard. |

### 8.3 `core_devdb.c`

| Signature | Behaviour |
|---|---|
| `struct CoreRecord *core_rec_find(const bd_addr_t a, UBYTE type)` | Identity rule of §5. |
| `struct CoreRecord *core_rec_create(const bd_addr_t a, UBYTE type)` | Existing or new (`PENDING`, `seq = ++rec_seq`); NULL if full. |
| `void core_rec_remove(struct CoreRecord *r)` | Clears slot. |
| `void core_rec_changed(struct CoreRecord *r, UBYTE change)` | Posts `BTEV_DEVICE_CHANGED`, `core_store_schedule`, `core_info_update`. |
| `void core_rec_reconcile(void)` | §7.6. |
| `UWORD core_rec_count(void)` | Records not `PENDING`. |
| `void core_rec_to_info(const struct CoreRecord *r, struct BTDeviceInfo *out)` | Public view: names converted to Latin-1, link state from the link table. |
| `BTErr core_rec_apply_config(const struct BTDeviceConfig *c)` | `BTCMD_SETDEVICECONFIG`: fields selected by `set_mask` (alias, trusted, autoconnect mask ∩ profiles, settings add/replace/remove where value `BTSET_DELETE`); un-trusting removes it from the white list and cancels its jobs; `BTERR_NO_SPACE` beyond `CORE_MAX_SETTINGS`. |
| `LONG core_device_get_setting(const bd_addr_t a, UBYTE type, ULONG key, LONG def)` | For profiles (`core.h`). |
| `BTErr core_device_set_setting(const bd_addr_t a, UBYTE type, ULONG key, LONG value)` | For profiles; persisted; `BTEV_DEVICE_CHANGED` (`BTDEVCHG_UPDATED`). |
| `void core_device_add_profiles(const bd_addr_t a, UBYTE type, ULONG mask)` | For profiles that learn more than SDP/AD told (e.g. P4 after HOGP discovery). |
| `BOOL core_device_is_paired(const bd_addr_t a, UBYTE type)` | Record exists with a key flag. |

### 8.4 `core_store.c`

| Signature | Behaviour |
|---|---|
| `BTErr core_store_load(void)` | §6.1 order; parses into `core_records`; `BTERR_IO` if no file could be read (normal on first start, logged at info level). |
| `void core_store_schedule(void)` | (Re)arms the 2 s debounce timer. |
| `BTErr core_store_flush(void)` | Writes now if dirty (§6.1 sequence); `BTERR_IO` on failure. |
| `static BOOL core_store_parse_line(char *line, struct CoreRecord **cur)` | Grammar of §6.2. |
| `static LONG core_store_format(UBYTE *buf, ULONG size)` | Serialises all non-pending records into a static buffer of `CORE_STORE_BUF` bytes (`core_int.h`, derived from the writer's worst case: 16 records × ~1.1 KB, about 17.6 KB); returns length or -1. |

DOS calls used: `Open`, `Read`, `Write`, `Close`, `DeleteFile`, `Rename`, `CreateDir`, `UnLock`
(`dos.library` V37).

### 8.5 `core_pair.c`

| Signature | Behaviour |
|---|---|
| `BTErr core_pair_start(const bd_addr_t a, UBYTE type, ULONG pflags, struct IOBTReq *io)` | §7.4 start. |
| `BTErr core_pair_reply(const struct BTPairReply *r)` | Validates id/address/state; dispatches to the BTstack reply of the table in §7.4; `BTERR_BADARG` for passkey > 999999 or PIN length 0 or > 16. |
| `BTErr core_unpair(const bd_addr_t a, UBYTE type, ULONG flags, struct IOBTReq *io)` | §7.4 unpair. |
| `BOOL core_pair_allowed(const bd_addr_t a, UBYTE type)` | §7.3. |
| `BOOL core_pair_active(void)` | — |
| `void core_pair_abort(BTErr why)` | Ends a session: negative reply if waiting, `gap_disconnect` if `local`, result event, completes request. |
| `void core_pair_on_event(const uint8_t *pkt, uint16_t size)` | Classic/GAP rows of §7.4. |
| `void core_pair_on_sm_event(const uint8_t *pkt, uint16_t size)` | SM rows of §7.4. |
| `static void core_pair_request(UBYTE method, ULONG value, UBYTE reqflags)` | Posts `BTEV_PAIR_REQUEST`, arms 29 s reply timer. |
| `static void core_pair_finish(BTErr err, UBYTE hci_status)` | Completion of §7.4. |
| `static void core_pair_profiles_done(const bd_addr_t a, ULONG mask, BTErr err)` | Callback from SDP detection / GATT name read; starts the `JOB_PAIRED` job. |

### 8.6 `core_conn.c`

| Signature | Behaviour |
|---|---|
| `void core_conn_init(void)` | Registers the filter; clears tables. |
| `int core_conn_accept_filter(bd_addr_t a, hci_link_type_t t)` | §7.5 table. |
| `void core_conn_on_event(const uint8_t *pkt, uint16_t size)` | Link table, role, mode, disconnection, LE connection complete, reconnect triggers. |
| `void core_conn_on_sm_event(const uint8_t *pkt, uint16_t size)` | Identity resolving; re-encryption result logging. |
| `BTErr core_conn_connect(const bd_addr_t a, UBYTE type, ULONG mask, UBYTE reason, struct IOBTReq *io)` | §7.5 jobs. |
| `BTErr core_conn_disconnect(const bd_addr_t a, UBYTE type, ULONG mask, struct IOBTReq *io)` | `mask == 0`: whole device — profiles' `disconnect`, after 2 s `gap_disconnect(handle)`; completes on `HCI_EVENT_DISCONNECTION_COMPLETE` or 6 s. `mask ≠ 0`: those profiles only; completes when they report `DISCONNECTED` or 6 s. `BTERR_NOT_CONNECTED` if no link. Sets `CORE_LINKF_USER_OFF` (no auto-reconnect). |
| `void core_conn_power_on(void)` / `void core_conn_power_off(void)` | Reconnect start; teardown of jobs/white list. |
| `hci_con_handle_t core_link_handle(const bd_addr_t a, UBYTE type)` | `HCI_CON_HANDLE_INVALID` if none. |
| `void core_profile_state(const struct CoreProfile *p, const bd_addr_t a, UBYTE type, UBYTE state, BTErr err)` | Updates link `prof_connected`, the running job, pending disconnects, sniff evaluation; posts `BTEV_PROFILE`. |
| `void core_link_power_mode(const struct CoreProfile *p, hci_con_handle_t h, UBYTE mode)` | Sniff policy input. |
| `UBYTE core_link_count(void)` | — |
| `static void core_job_run(void)` / `static void core_job_timer(btstack_timer_source_t *t)` | Scheduler. |
| `static BTErr core_le_connect_direct(const bd_addr_t a, UBYTE type)` / `static void core_le_whitelist_restore(void)` | Arbiter. |
| `static void core_link_timer(btstack_timer_source_t *t)` | Role-switch, sniff, disconnect guards (context = link). |

### 8.7 `core_prof.c`

| Signature | Behaviour |
|---|---|
| `BTErr core_register_profile(const struct CoreProfile *p)` | Validates (one mask bit, unique, name ≤ 7 chars, callbacks non-NULL except `create_sdp_record`/`device_removed`/`power`); `BTERR_NO_SPACE` if table full. If `sdp_record_size`: carve from `core_sdp_pool` (`BTERR_NO_SPACE` if exhausted), `handle = sdp_create_service_record_handle()`, `create_sdp_record(buf, handle)`, `sdp_register_service(buf)` (`src/classic/sdp_server.h`); then `core_prof_update_cod()`. If already powered, calls `p->power(TRUE)`. Must be called from the profile's `pkg_init` (allowed later too). |
| `void core_prof_update_cod(void)` | `gap_set_class_of_device(0x000104 | OR cod_service)`. |
| `const struct CoreProfile *core_prof_by_mask(ULONG bit)` / `const struct CoreProfile *core_prof_by_name(const char *token)` | Lookups (store parser uses the name). |
| `ULONG core_prof_match_uuid16(UWORD uuid)` | Mask of profiles listing `uuid` in `remote_uuids`. |
| `void core_prof_power(BOOL on)` | Calls every `power` callback. |
| `void core_prof_device_removed(const bd_addr_t a, UBYTE type)` | Calls every `device_removed`. |
| `BTErr core_prof_sdp_discover(const bd_addr_t a, void (*done)(const bd_addr_t, ULONG, BTErr))` | §7.7. One detection at a time (queue of 4 addresses). |
| `void core_prof_on_event(const uint8_t *pkt, uint16_t size)` | Nothing but `HCI_STATE_OFF` cleanup of a running SDP detection. |

### 8.8 `core_cmd.c`

`const struct DevHandler core_dev_handlers[]` — terminated by `{ 0, NULL, NULL }` (layout §13):

| Command | Input (assumed `IOBTReq` fields, §13) | Behaviour | Completion |
|---|---|---|---|
| `BTCMD_POWER` | `iobt_Value` 0 off / 1 on | `core_power_request` | when target state reached; `BTERR_TIMEOUT`/`BTERR_HARDWARE` on failure |
| `BTCMD_SETNAME` | `io_Data` Latin-1 NUL-terminated, `io_Length` ≤ 63 | `core_set_local_name` | immediate |
| `BTCMD_SETSCAN` | `iobt_Flags` `BTSCAN_*`, `iobt_Value` seconds | `core_scan_set` | immediate |
| `BTCMD_INQUIRY` | `iobt_Flags` `BTINQ_*`, `iobt_Value` seconds | `core_disc_start` | at discovery end; `io_Actual` = found |
| `BTCMD_CANCELINQUIRY` | — | `core_disc_stop(BTERR_ABORTED)` | immediate (`BTERR_NOT_ACTIVE` if idle) |
| `BTCMD_PAIR` | `iobt_Addr`, `iobt_AddrType`, `iobt_Flags` `BTPAIRF_*` | `core_pair_start` | at pairing end; `io_Actual` = profiles |
| `BTCMD_UNPAIR` | addr/type, `iobt_Flags` `BTUNPAIRF_ALL` | `core_unpair` | after keys removed |
| `BTCMD_LISTPAIRED` | `io_Data` array of `struct BTDeviceInfo`, `io_Length` bytes | fills records ordered by `seq`; `io_Actual` = bytes written; `BTERR_NO_SPACE` (with partial data) if too small; `iobt_Value` = total count | immediate |
| `BTCMD_CONNECT` | addr/type, `iobt_Flags` profile mask (0 = autoconnect set) | `core_conn_connect(..., JOB_USER, io)` | at job end; `io_Actual` = connected mask |
| `BTCMD_DISCONNECT` | addr/type, `iobt_Flags` profile mask (0 = whole device) | `core_conn_disconnect` | at disconnection |
| `BTCMD_SETDEVICECONFIG` | `io_Data` `struct BTDeviceConfig` | `core_rec_apply_config` | immediate |
| `BTCMD_PAIRREPLY` | `io_Data` `struct BTPairReply` | `core_pair_reply` | immediate |

`BTCMD_GETINFO` is quick-safe and served by P7 in the caller's context with `core_get_info` +
`port_get_info` + `hw_get_info`.

| Signature | Behaviour |
|---|---|
| `static LONG core_cmd_<name>(struct IOBTReq *io)` | One per row; return `DEV_DONE` (P7 replies with `io_Error` set) or `DEV_PENDING` (P3 keeps `io`). Bad `io_Data`/`io_Length` → `BTERR_BADARG`. |
| `void core_cmd_abort(struct IOBTReq *io)` | P7 calls it for `AbortIO` on a pending P3 request: inquiry → `core_disc_stop`; pair → `core_pair_abort`; connect → job cancelled (profiles already connected stay); power/unpair/disconnect → cannot be aborted, completes normally. The request is completed with `IOERR_ABORTED` by P7's mapping of `BTERR_ABORTED`. |
| `void core_cmd_complete(struct IOBTReq *io, BTErr err, ULONG actual)` | Sets `io_Actual`, calls `dev_reply(io, err)` (P7). |

### 8.9 `core_util.c`

| Signature | Behaviour |
|---|---|
| `BOOL core_addr_same(const bd_addr_t a, UBYTE ta, const bd_addr_t b, UBYTE tb)` | §5 identity rule. |
| `UBYTE core_addr_public_type(UBYTE public_api_type)` / `UBYTE core_addr_api_type(UBYTE bd_type)` | `BTADDR_CLASSIC/LE_PUBLIC/LE_RANDOM` ↔ `bd_addr_type_t`. |
| `ULONG core_utf8_to_latin1(char *dst, ULONG dstsize, const char *src, ULONG srclen)` | Code points > 0xFF and invalid sequences → `?`; always NUL-terminates. |
| `ULONG core_latin1_to_utf8(char *dst, ULONG dstsize, const char *src)` | Never splits a sequence. |
| `void core_timer_start(btstack_timer_source_t *t, ULONG ms, void (*fn)(btstack_timer_source_t *), void *ctx)` / `void core_timer_stop(btstack_timer_source_t *t)` | Wrappers. |
| `void core_event_init(struct BTEvent *ev, UWORD type, const bd_addr_t a, UBYTE bd_type, UWORD handle)` / `void core_post(struct BTEvent *ev)` | Zero + header; `dev_post_event` (P7). |
| `BTErr core_err_from_hci(UBYTE status)` | HCI error → `BTErr` (table in §10). |
| `ULONG core_prng(ULONG modulo)` | xorshift32 seeded from `btstack_run_loop_get_time_ms()` XOR local address XOR `ReadEClock` low word; used only for suggested legacy PINs. |
| `void core_log_addr(char out[18], const bd_addr_t a)` | `bd_addr_to_str` copy for logs. |

---

## 9. Exact content of `src/core/core.h`

```c
/* SPDX-License-Identifier: MPL-2.0
 * BoingTooth - stack core (P3): GAP, pairing, device records, profile registry.
 * All functions run on the BT task, except core_get_info().
 */
#ifndef BOINGTOOTH_CORE_CORE_H
#define BOINGTOOTH_CORE_CORE_H

#include <exec/types.h>
#include "bluetooth.h"            /* BTstack: bd_addr_t, hci_con_handle_t */
#include "common/errors.h"        /* BTErr */
#include "device/dispatch.h"      /* struct DevHandler, struct IOBTReq */
#include <devices/boingtooth.h>   /* BTPROF_*, struct BTDeviceInfo, ... */

/* ---- limits ---- */
#define CORE_MAX_LINKS      7
#define CORE_MAX_DEVICES    16
#define CORE_MAX_PROFILES   8
#define CORE_MAX_SETTINGS   12
#define CORE_NAME_LEN       64

/* ---- transports (CoreProfile.transport, CoreInfo) ---- */
#define CORE_TRANSPORT_CLASSIC  0x01
#define CORE_TRANSPORT_LE       0x02

/* ---- profile flags ---- */
#define CORE_PROF_F_HOST_RECONNECT    0x0001  /* core pages the device at power-on / link loss */
#define CORE_PROF_F_CONNECT_ON_INCOMING 0x0002 /* connect it when the device pages us without it */
#define CORE_PROF_F_DEVICE_SNIFF      0x0004  /* device manages sniff (HID): core never sniffs */

/* ---- flags passed to CoreProfile.connect ---- */
#define CORE_CONNF_USER         0x0001  /* BTCMD_CONNECT */
#define CORE_CONNF_RECONNECT    0x0002  /* power-on or link-loss reconnect */
#define CORE_CONNF_PAIRED       0x0004  /* right after pairing */
#define CORE_CONNF_INCOMING     0x0008  /* device paged us */
#define CORE_CONNF_LINK_UP      0x0010  /* ACL already up (always set for LE) */

/* ---- profile connection states (core_profile_state) ---- */
#define CORE_PSTATE_DISCONNECTED 0
#define CORE_PSTATE_CONNECTING   1
#define CORE_PSTATE_CONNECTED    2
#define CORE_PSTATE_FAILED       3

/* ---- link power-mode demand (core_link_power_mode) ---- */
#define CORE_LPM_IDLE    0
#define CORE_LPM_ACTIVE  1

/* ---- power states (CoreInfo.power) ---- */
#define CORE_PWR_OFF         0
#define CORE_PWR_STARTING    1
#define CORE_PWR_ON          2
#define CORE_PWR_STOPPING    3
#define CORE_PWR_RECOVERING  4
#define CORE_PWR_FAILED      5

struct CoreProfile {
    const char  *name;            /* token for the device file and logs, <= 7 chars: "hid" */
    ULONG        mask;            /* exactly one BTPROF_* bit */
    UWORD        flags;           /* CORE_PROF_F_* */
    UBYTE        transport;       /* CORE_TRANSPORT_CLASSIC or CORE_TRANSPORT_LE */
    UBYTE        priority;        /* connect order, lower first */
    ULONG        cod_service;     /* class-of-device service bits (13..23) this profile adds */
    UWORD        sdp_record_size; /* bytes for the local SDP record, 0 = none */
    UWORD        reserved;
    const UWORD *remote_uuids;    /* 0-terminated UUID16s meaning "device supports this profile"
                                     (classic: SDP service classes / EIR; LE: AD service UUIDs) */
    BTErr (*create_sdp_record)(UBYTE *buffer, ULONG record_handle);   /* may be NULL */
    BTErr (*connect)(const bd_addr_t addr, UBYTE addr_type, ULONG connf);
          /* start connecting; report with core_profile_state(); BTERR_UNSUPPORTED = not attempted */
    void  (*disconnect)(const bd_addr_t addr, UBYTE addr_type);
    void  (*device_removed)(const bd_addr_t addr, UBYTE addr_type);    /* may be NULL */
    void  (*power)(BOOL on);                                           /* may be NULL */
};

struct CoreInfo {                 /* snapshot for BTCMD_GETINFO */
    UBYTE     power;              /* CORE_PWR_* */
    UBYTE     scan_flags;         /* BTSCAN_* */
    UBYTE     num_links;
    UBYTE     num_paired;
    UBYTE     discovering;
    UBYTE     pairing;
    bd_addr_t local_addr;
    LONG      last_error;         /* BTErr of the last power/hardware failure, 0 = none */
    char      local_name[CORE_NAME_LEN];   /* Latin-1 */
};

/* package entry points (DESIGN 6.5) */
BTErr core_init(void);
void  core_shutdown(void);
extern const struct DevHandler core_dev_handlers[];
void  core_cmd_abort(struct IOBTReq *io);

/* any context */
void  core_get_info(struct CoreInfo *out);

/* profile registry and reporting (P4/P5/P6) */
BTErr core_register_profile(const struct CoreProfile *profile);
void  core_profile_state(const struct CoreProfile *profile, const bd_addr_t addr,
                         UBYTE addr_type, UBYTE state, BTErr err);
void  core_link_power_mode(const struct CoreProfile *profile, hci_con_handle_t handle, UBYTE mode);

/* queries and per-device data (P4/P5/P6) */
BOOL             core_is_powered(void);
hci_con_handle_t core_link_handle(const bd_addr_t addr, UBYTE addr_type);
BOOL             core_device_is_paired(const bd_addr_t addr, UBYTE addr_type);
LONG             core_device_get_setting(const bd_addr_t addr, UBYTE addr_type, ULONG key, LONG def);
BTErr            core_device_set_setting(const bd_addr_t addr, UBYTE addr_type, ULONG key, LONG value);
void             core_device_add_profiles(const bd_addr_t addr, UBYTE addr_type, ULONG mask);
BTErr            core_err_from_hci(UBYTE hci_status);

#endif /* BOINGTOOTH_CORE_CORE_H */
```

`addr_type` in `core.h` is always a BTstack `bd_addr_type_t` value (`BD_ADDR_TYPE_ACL` for classic).

---

## 10. Error handling

| Situation | Handling |
|---|---|
| TLV missing at `core_init` | `BTERR_NOT_READY` returned to P7 (device open fails: P2 bug) |
| Device file unreadable/corrupt | start with what parsed (or empty); keys still valid → §7.6 recreates minimal records |
| Device file write fails | `BTEV_ERROR` `BTERR_IO` once; retried on next change; RAM state unaffected |
| Power-on failure / timeout | §7.1 retry once, then `CORE_PWR_FAILED`, `BTEV_POWER` with error; `BTCMD_POWER on` may retry |
| Hardware error event | §7.1 recovery, limited |
| Command while off | `BTERR_NOT_POWERED` (except `BTCMD_POWER`, `BTCMD_SETNAME`, `BTCMD_LISTPAIRED`, `BTCMD_SETDEVICECONFIG`, `BTCMD_SETSCAN` connectable flag — stored and applied at `ON`) |
| BTstack call returns non-zero status | mapped by `core_err_from_hci`, request completed with it, logged with the raw code |
| Profile never reports | 20 s step timeout → `BTERR_TIMEOUT` for that profile |
| Pairing UI absent | 29 s reply timeout → negative reply, `BTERR_TIMEOUT` |
| Bond lost (remote forgot us) | `BTERR_KEY_MISSING` result event, link dropped, record kept (user re-pairs or forgets) |
| More than 7 links | filter rejects; connect → `BTERR_NO_RESOURCES` |
| Record table full | `BTCMD_PAIR` → `BTERR_NO_SPACE`; remote pairing rejected at IO-cap stage |

`core_err_from_hci`: 0x00 → `BTERR_OK`; 0x02 → `BTERR_NOT_CONNECTED`; 0x04 page timeout, 0x08,
0x10, 0x22 → `BTERR_TIMEOUT`; 0x05 → `BTERR_AUTH_FAILED`; 0x06 → `BTERR_KEY_MISSING`; 0x07,
0x09, 0x0D → `BTERR_NO_RESOURCES`; 0x0C → `BTERR_BUSY`; 0x0E, 0x0F, 0x18 → `BTERR_REJECTED`;
0x11, 0x1A → `BTERR_UNSUPPORTED`; 0x12 → `BTERR_BADARG`; 0x13–0x16 → `BTERR_NOT_CONNECTED`;
0x2F/0x25 insufficient security → `BTERR_SECURITY`; `BTSTACK_MEMORY_ALLOC_FAILED` →
`BTERR_NO_RESOURCES`; anything else → `BTERR_HCI`.

Logging: `BT_LOG(level, "core", ...)` on every state transition, every rejected connection/pairing
(with reason), every BTstack call that fails, every store load/save.

---

## 11. BTstack APIs and events used (paths under `third_party/btstack/src`)

| File | Used |
|---|---|
| `hci.h` / `hci.c` | `hci_power_control`, `hci_add_event_handler`, `hci_set_link_key_db`, `hci_set_inquiry_mode`, `hci_set_master_slave_policy`, `hci_set_hardware_error_callback`, `hci_get_state` |
| `gap.h` | all calls of §4.2; `gap_inquiry_start/_stop/_set_lap/_set_scan_activity`, `gap_remote_name_request`, `gap_start_scan/_stop_scan/_set_scan_params/_set_scan_duplicate_filter`, `gap_connect/_connect_cancel`, `gap_auto_connection_start/_stop/_stop_all`, `gap_disconnect`, `gap_dedicated_bonding`, `gap_ssp_io_capabilities_response/_negative`, `gap_ssp_confirmation_response/_negative`, `gap_ssp_passkey_response/_negative`, `gap_pin_code_response/_negative`, `gap_drop_link_key_for_bd_addr`, `gap_get_link_key_for_bd_addr`, `gap_link_key_iterator_*`, `gap_delete_all_link_keys`, `gap_delete_bonding`, `gap_request_role`, `gap_sniff_mode_enter/_exit`, `gap_connectable_control`, `gap_discoverable_control`, `gap_local_bd_addr`, `gap_register_classic_connection_filter` |
| `ble/sm.h` | `sm_init`, `sm_add_event_handler`, `sm_set_io_capabilities`, `sm_set_authentication_requirements`, `sm_set_secure_connections_only_mode`, `sm_set_encryption_key_size_range`, `sm_request_pairing`, `sm_just_works_confirm`, `sm_numeric_comparison_confirm`, `sm_passkey_input`, `sm_bonding_decline`, `sm_le_device_index` |
| `ble/le_device_db.h`, `ble/le_device_db_tlv.h` | `le_device_db_tlv_configure`, `le_device_db_max_count`, `le_device_db_info` |
| `classic/btstack_link_key_db_tlv.h` | `btstack_link_key_db_tlv_get_instance` |
| `btstack_tlv.h` | `btstack_tlv_get_instance` |
| `l2cap.h` | `l2cap_init` |
| `classic/sdp_server.h` | `sdp_init`, `sdp_create_service_record_handle`, `sdp_register_service` |
| `classic/sdp_client.h`, `classic/sdp_util.h` | `sdp_client_register_query_callback`, `sdp_client_query`, `des_iterator_*`, `de_get_uuid32`, `de_get_element_type` |
| `classic/rfcomm.h` | `rfcomm_init` |
| `ble/gatt_client.h` | `gatt_client_init`, `gatt_client_set_required_security_level`, `gatt_client_read_value_of_characteristics_by_uuid16` |
| `ad_parser.h` | `ad_iterator_init/_has_more/_next/_get_data_type/_get_data_len/_get_data` |
| `btstack_run_loop.h` | timers, `btstack_run_loop_get_time_ms` |
| `btstack_event.h` | getters for every event below |
| `btstack_defines.h` (events) | `BTSTACK_EVENT_STATE`, `BTSTACK_EVENT_POWERON_FAILED`, `BTSTACK_EVENT_SCAN_MODE_CHANGED`, `HCI_EVENT_CONNECTION_REQUEST/_COMPLETE`, `HCI_EVENT_DISCONNECTION_COMPLETE`, `HCI_EVENT_ROLE_CHANGE`, `HCI_EVENT_MODE_CHANGE`, `HCI_EVENT_REMOTE_NAME_REQUEST_COMPLETE`, `HCI_EVENT_EXTENDED_INQUIRY_RESPONSE`, `HCI_EVENT_IO_CAPABILITY_REQUEST/_RESPONSE`, `HCI_EVENT_USER_CONFIRMATION_REQUEST`, `HCI_EVENT_USER_PASSKEY_REQUEST/_NOTIFICATION`, `HCI_EVENT_KEYPRESS_NOTIFICATION`, `HCI_EVENT_PIN_CODE_REQUEST`, `HCI_EVENT_AUTHENTICATION_COMPLETE`, `HCI_EVENT_META_GAP`/`GAP_SUBEVENT_LE_CONNECTION_COMPLETE`, `GAP_EVENT_INQUIRY_RESULT/_COMPLETE`, `GAP_EVENT_ADVERTISING_REPORT`, `GAP_EVENT_PAIRING_STARTED/_COMPLETE`, `GAP_EVENT_DEDICATED_BONDING_COMPLETED`, all `SM_EVENT_*` of §7.4, `SDP_EVENT_QUERY_ATTRIBUTE_VALUE/_COMPLETE`, `GATT_EVENT_CHARACTERISTIC_VALUE_QUERY_RESULT`, `GATT_EVENT_QUERY_COMPLETE` |

Examples consulted for patterns: `example/gap_inquiry.c` (names after inquiry),
`example/sm_pairing_central.c` (SM handling, bond-lost case), `example/hid_host_demo.c` (link policy,
master policy). Manual: `doc/manual/docs-template/protocols.md` (SMP, identity resolving, CTKD).

---

## 12. F5 test points (Pi 3A+, CYW43455 / BCM4345C0)

Only measured results are reported. Logs come from `C:BoingTooth LOG`; HCI traces from `SNOOP`.

| # | Test | Pass criterion / what is recorded |
|---|---|---|
| T3.1 | Power-on | `BTEV_POWER ON`; time from `core_init` to `WORKING` measured; `INFO` shows local address and name |
| T3.2 | Visibility | `BTCMD_SETSCAN` discoverable: a phone sees the name and a "computer" icon (CoD 0x0001xx + service bits); after the window it disappears |
| T3.3 | Classic discovery | phone and a classic keyboard found with RSSI; names from EIR or the name phase; duration ≈ requested |
| T3.4 | LE discovery | a BLE keyboard/mouse found with name (scan response) and `BTPROF_HOGP` hint; merged entry for a dual-mode device |
| T3.5 | SSP numeric comparison | pair with a phone, both directions (Amiga-initiated and phone-initiated in pairable mode); numbers match |
| T3.6 | SSP passkey display | classic keyboard: passkey shown, typed on the keyboard, keypress events seen |
| T3.7 | Just Works | headset/mouse (NoInputNoOutput): local pairing completes without dialog |
| T3.8 | Legacy PIN | pre-2.1 device if available (else "untested"); `BTPAIRF_PIN0000` with an old headset |
| T3.9 | LE SC / LE legacy | BLE keyboard: passkey entry or display; LE legacy with an older BLE device if available |
| T3.10 | Persistence | reboot the Amiga: `LISTPAIRED` unchanged; `Devices` file content matches; keyboard works after a key press (page from device) |
| T3.11 | Power-on reconnect | paired headphones on before `S:User-Startup`: reconnected without user action; attempts logged |
| T3.12 | Link loss | headphones taken out of range and back: back-off attempts 2/10/30 s logged; reconnection |
| T3.13 | Unpair | link dropped; TLV no longer holds `BTL` / LE entries for it (`SNOOP` + log); re-pairing works |
| T3.14 | Rejection | unknown phone outside the pairable window cannot connect/pair (rejected in log) |
| T3.15 | Seven links | 7 devices connected (mix of classic/LE as available); 8th rejected with `BTERR_NO_RESOURCES` |
| T3.16 | Role switch | incoming link ends as master or refusal logged |
| T3.17 | Sniff | SPP link idle 5 s → `HCI_EVENT_MODE_CHANGE` sniff; data → active |
| T3.18 | LE privacy | BLE device with resolvable private address reconnects after reboot (controller resolving list); result recorded per device |
| T3.19 | Robustness | truncated `Devices` file → `.bak` used; deleted file → records rebuilt from key DB |
| T3.20 | UI timeout | pairing request unanswered: negative reply at 29 s, result `BTERR_TIMEOUT` |
| T3.21 | Power cycle | `BTCMD_POWER` off/on ×10: no leaked links/jobs, reconnects each time |

---

## 13. Requirements on other packages

**P2 (`btstack_config.h`, port):**

- Defines: `ENABLE_CLASSIC`, `ENABLE_BLE`, `ENABLE_LE_CENTRAL`, `ENABLE_LE_SECURE_CONNECTIONS`
  (ECDH by the controller when supported; P2 chooses the software fallback),
  `ENABLE_LE_PRIVACY_ADDRESS_RESOLUTION`, `ENABLE_LE_PROACTIVE_AUTHENTICATION` (encrypt bonded LE
  links at once, HOGP), `ENABLE_GATT_CLIENT_PAIRING`, `ENABLE_EXPLICIT_IO_CAPABILITIES_REPLY`
  (pairing policy, §7.3), `ENABLE_EXPLICIT_CONNECTABLE_MODE_CONTROL` (P3 owns page scan),
  `ENABLE_EXPLICIT_DEDICATED_BONDING_DISCONNECT` (keeps the bonding ACL for SDP/profiles).
  **Not** defined: `ENABLE_EXPLICIT_LINK_KEY_REPLY` (BTstack answers link-key requests from the DB).
- `NVM_NUM_LINK_KEYS 16`, `NVM_NUM_DEVICE_DB_ENTRIES 16`; `MAX_NR_HCI_CONNECTIONS` ≥ 9 (7 ACL +
  SCO + 1 transient for crossed/rejected connections); `MAX_NR_WHITELIST_ENTRIES` ≥ 16;
  `MAX_NR_SM_LOOKUP_ENTRIES` ≥ 3; `MAX_NR_GATT_CLIENTS` ≥ 7; `GAP_INQUIRY_MAX_NAME_LEN` may stay 32
  (P3 parses raw EIR for longer names).
- `port_init` must call `btstack_tlv_set_instance()` (TLV ready before `core_init`) and must not call
  `hci_power_control`, `hci_set_link_key_db`, `le_device_db_tlv_configure` or
  `hci_set_hardware_error_callback` (P3 does).

**P7 (device, common, public header):**

- `src/common/errors.h`: `BTERR_OK`, `BTERR_NOT_READY`, `BTERR_NOT_POWERED`, `BTERR_BUSY`,
  `BTERR_NOT_FOUND`, `BTERR_NO_SPACE`, `BTERR_NO_RESOURCES`, `BTERR_TIMEOUT`, `BTERR_REJECTED`,
  `BTERR_AUTH_FAILED`, `BTERR_KEY_MISSING`, `BTERR_SECURITY`, `BTERR_NOT_CONNECTED`,
  `BTERR_NOT_ACTIVE`, `BTERR_BADARG`, `BTERR_UNSUPPORTED`, `BTERR_ABORTED`, `BTERR_IO`,
  `BTERR_HARDWARE`, `BTERR_HCI`, and their `io_Error` mapping (`BTERR_ABORTED` → `IOERR_ABORTED`).
- `src/device/dispatch.h`: `struct DevHandler { UWORD command; UWORD flags;
  LONG (*handler)(struct IOBTReq *io); }` with return values `DEV_DONE` / `DEV_PENDING`;
  `void dev_reply(struct IOBTReq *io, BTErr err)` for deferred completion (BT task);
  `void dev_post_event(const struct BTEvent *ev)`; P7 calls `core_cmd_abort(io)` for `AbortIO` of a
  pending P3 request; P7 calls all `pkg_init()` on the BT task before `port_run()`.
- The BT task is a DOS process (`CreateNewProc`), so P3 (and P2's TLV) can use `dos.library`.
- `cfg_get_local_name()` / `cfg_set_local_name(const char *latin1)` and
  `cfg_get_connectable()` / `cfg_set_connectable(BOOL)` for the global settings file.
- `struct IOBTReq` fields used by P3: `iobt_Addr[6]`, `iobt_AddrType` (`BTADDR_CLASSIC`,
  `BTADDR_LE_PUBLIC`, `BTADDR_LE_RANDOM`), `iobt_Flags` (ULONG), `iobt_Value` (ULONG), plus
  `io_Data`, `io_Length`, `io_Actual`.
- Public header (`include/devices/boingtooth.h`) items P3 needs:
  - profile bits `BTPROF_HID`, `BTPROF_HOGP`, `BTPROF_SPP`, `BTPROF_A2DP`, `BTPROF_AVRCP`, `BTPROF_HFP`;
  - `BTSCAN_CONNECTABLE`, `BTSCAN_DISCOVERABLE`, `BTSCAN_PAIRABLE`;
  - `BTINQ_CLASSIC`, `BTINQ_LE`, `BTINQ_LIMITED`, `BTINQ_NONAMES`;
  - `BTPAIRF_CONNECT`, `BTPAIRF_PIN0000`; `BTUNPAIRF_ALL`;
  - pairing methods `BTPAIR_CONFIRM`, `BTPAIR_JUSTWORKS`, `BTPAIR_PASSKEY_DISPLAY`,
    `BTPAIR_PASSKEY_ENTRY`, `BTPAIR_PIN`; request flag `BTPAIRREQF_TYPE_ON_DEVICE`;
  - `BTPWR_OFF`, `BTPWR_ON`, `BTPWR_FAILED`; `BTDEVCHG_ADDED/_UPDATED/_REMOVED`;
    `BTFOUNDF_PAIRED`, `BTFOUNDF_NAME_COMPLETE`; `BTSET_DELETE` (value that removes a setting);
  - `struct BTPairReply { ULONG id; UBYTE addr[6]; UBYTE accept; UBYTE pad; ULONG passkey; char pin[17]; }`;
  - `struct BTDeviceInfo { UBYTE addr[6]; UBYTE addr_type; UBYTE transports; ULONG flags /* paired
    classic/LE, trusted, connected */; ULONG cod; UWORD appearance; UWORD num_settings; ULONG profiles;
    ULONG autoconnect; ULONG connected_profiles; char name[64]; char alias[64];
    struct BTSetting { ULONG key; LONG value; } settings[12]; }`;
  - `struct BTDeviceConfig { UBYTE addr[6]; UBYTE addr_type; UBYTE pad; ULONG set_mask /* alias,
    trusted, autoconnect, settings */; ULONG trusted; ULONG autoconnect; char alias[64];
    UWORD num_settings; UWORD pad2; struct BTSetting settings[12]; }`;
  - setting keys (`BTSET_*`, 4CC ULONGs) defined by the owning packages.
- `struct BTEvent` types and union members needed by P3 (names indicative, layout P7's):
  `BTEV_POWER {state, error}`, `BTEV_SCANMODE {flags, seconds}`, `BTEV_DEVICE_FOUND` and
  `BTEV_DEVICE_NAME {transports, cod, appearance, rssi, flags, profiles, name[64]}`,
  `BTEV_INQUIRY_DONE {count, error}`, `BTEV_PAIR_REQUEST {id, method, reqflags, value, name[64]}`,
  `BTEV_PAIR_CANCEL {id}`, `BTEV_PAIR_KEYPRESS {id, notification}`,
  `BTEV_PAIR_RESULT {id, error, hci_status, bonded}`, `BTEV_CONNECTED {transport, role, incoming}`,
  `BTEV_DISCONNECTED {reason, error}`, `BTEV_PROFILE {profile, state, error}`,
  `BTEV_DEVICE_CHANGED {change}`, `BTEV_ERROR {error, code}`; common header: type, address,
  address type, transport, handle. Names in events are Latin-1, max 63 chars + NUL.

**P4/P5/P6 (profiles):**

- Register exactly one `CoreProfile` per profile from `pkg_init` (P4: `hid` classic with
  `HOST_RECONNECT` only for devices that do not reconnect themselves — decided per device by
  returning `BTERR_UNSUPPORTED` from `connect` — and `DEVICE_SNIFF`; `hogp` LE; P5: `spp`;
  P6: `a2dp` with `HOST_RECONNECT | CONNECT_ON_INCOMING`, `avrcp`, `hfp`), providing
  `remote_uuids` (e.g. HID 0x1124; HOGP 0x1812; SPP 0x1101; A2DP sink 0x110B; AVRCP controller
  0x110E/0x110F; HFP HF 0x111E, HSP 0x1108) and `cod_service` (e.g. P6: Audio 0x200000 | Capturing
  0x080000 | Telephony 0x400000 as they see fit).
- Report every state change with `core_profile_state()`, including incoming connections the
  profile accepted on its own; report streaming demand with `core_link_power_mode()`.
- Do not call `gap_*` pairing, scan, discoverable/connectable, role or sniff functions, nor
  `hci_power_control`; use `core_*` instead. Use `sdp_client_register_query_callback` before SDP
  queries (shared single SDP client).
- On `device_removed`, drop any per-device cache (e.g. HID descriptors).

---

## 14. Contract issues (with the choice made)

1. **`core_init` powers on before profiles register** (§6.3 order). Choice: `core_init` only
   *requests* power-on; it completes in the run loop after all `pkg_init`s; late
   `core_register_profile` calls also work (SDP record and CoD applied live). Contract kept; P7 must
   call all inits before `port_run` (§13).
2. **Handler signature, deferred completion and abort are not fixed in §6.5.** Choice:
   `LONG handler(struct IOBTReq *)` returning `DEV_DONE`/`DEV_PENDING`, `dev_reply()` for later
   completion, `core_cmd_abort()` for `AbortIO`. P7 to confirm in `dispatch.h`.
3. **`BTCMD_GETINFO` is quick-safe but its data lives on the BT task.** Choice: double-buffered
   `CoreInfo` flipped under `Forbid()`; `core_get_info()` callable in any context.
4. **Device-record storage format is not specified.** Choice: own text file
   `ENVARC:BoingTooth/Devices` (+ `.bak`), keys stay in BTstack's TLV; paired state derived from the
   key DBs. Requires the BT task to be a DOS process.
5. **Local name and connectable default are "global settings" (P7) but set through P3 commands.**
   Choice: P3 applies them and persists through `cfg_*` calls into P7.
6. **Owner of BTstack's single hardware-error callback** (P2 error recovery vs P3 power state).
   Choice: P3 owns it (`hci_set_hardware_error_callback`); P2 must not set it.
7. **BTstack configuration options P3 depends on** (explicit IO-capability reply, explicit
   connectable control, explicit dedicated-bonding disconnect, privacy, proactive authentication)
   belong to P2's file. Listed in §13; the bonding flow also works without the last one.
8. **"Up to 7 devices" (D14)** is a classic piconet limit; LE has its own. Choice: 7 links in total
   (classic + LE), enforced by P3.
9. **Meaning of "trusted"** is not defined. Choice: trusted = incoming links accepted and
   auto-reconnect allowed; untrusted paired devices connect only by `BTCMD_CONNECT`.
10. **Remote-initiated pairing policy** is not defined. Choice: only inside the pairable window
    opened by `BTCMD_SETSCAN` (`BTSCAN_PAIRABLE`); Just Works auto-accepted only for local pairing.
11. **LE profile connect needs the link first, classic profiles create it.** Choice: for
    `transport == LE` the core creates the LE link and calls `connect` with `CORE_CONNF_LINK_UP`;
    for classic the profile creates the ACL.
12. **`BTCMD_LISTPAIRED`, `BTCMD_SETDEVICECONFIG`, `BTCMD_PAIRREPLY` structures** are not in §5.
    Choice: `BTDeviceInfo`, `BTDeviceConfig`, `BTPairReply` as proposed in §13 for P7's header.
13. **Key-DB capacity vs. silent eviction** (BTstack evicts the oldest link key when full).
    Choice: P3 caps paired devices at 16 = DB size, so eviction never happens.
