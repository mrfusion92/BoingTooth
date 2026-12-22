# P3 — Stack core: GAP, pairing, devices (`src/core/`, prefix `core_`)

Package P3 owns `src/core/`. It depends on P2 (`src/port/port.h`, TLV back end, `btstack_config.h`),
BTstack (pinned, never modified) and `src/common/` (P7). It serves P4/P5/P6 through `src/core/core.h`
and the public API through its dispatch table.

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
10. implements the public handlers of the Discovery, Devices and Pairing-UI command groups of
    DESIGN §5, and the functions P7 calls for the Controller group (`core_power`, `core_set_name`,
    `core_set_scan`, `core_get_info`).

P3 does **not**: open profile channels itself (P4/P5/P6 do), touch hardware (P1), configure the
transport/chipset/TLV file (P2), own global settings (P7), or run outside the BT task (except
`core_get_info`, §8).

---

## 2. Files

| File | Job |
|---|---|
| `src/core/core.h` | Interface for P4/P5/P6/P7 (§9) |
| `src/core/core_int.h` | Private types and functions shared by the `core_*.c` files |
| `src/core/core_init.c` | `core_init`, `core_shutdown`, GAP defaults, BTstack event fan-out, power state machine, hardware-error recovery, scan mode, info snapshot |
| `src/core/core_disc.c` | Discovery state machine, EIR/AD parsing, merged result cache, remote names |
| `src/core/core_devdb.c` | Device records in RAM, key-DB reconciliation, per-device settings |
| `src/core/core_store.c` | Load/save of `ENVARC:BoingTooth/Devices` (text format, §6) |
| `src/core/core_pair.c` | Pairing sessions (classic SSP/legacy, LE SM), `BTCMD_PAIRREPLY`, unpair |
| `src/core/core_conn.c` | Link table, acceptance filter, connect scheduler, auto-reconnect, role switch, sniff policy, LE white-list arbiter |
| `src/core/core_signal.c` | Signal strength of the connected devices (§7.8) |
| `src/core/core_prof.c` | Profile registry, local SDP records, CoD, remote SDP profile detection |
| `src/core/core_cmd.c` | Public command handlers, `core_dev_handlers[]`, pending-request bookkeeping, abort |
| `src/core/core_util.c` | Address helpers, UTF-8/Latin-1 conversion, timers, event building, HCI→BTErr mapping, PRNG |

---

## 3. Run-time rules

- Every `core_*` function except `core_get_info` runs **on the BT task** (DESIGN §2). The public
  handlers are called by P7's dispatcher on the BT task.
- No dynamic memory: all tables are static arrays sized by the constants of `core.h` and `core_int.h`.
- Timers: BTstack run-loop timers (`btstack_run_loop_set_timer`, `..._set_timer_handler`,
  `..._add_timer`, `..._remove_timer`, `btstack_run_loop_get_time_ms`; `src/btstack_run_loop.h`),
  served by P2's run loop. A timer is always removed before it is re-armed (`core_timer_start`).
- DOS I/O (device file) happens on the BT task. Writes are debounced (2 s) so a burst of changes
  costs one write.
- Addresses inside P3 and in `core.h` are BTstack `bd_addr_t` (6 bytes, most significant byte
  first, i.e. the order printed by `bd_addr_to_str`). Public structures use the same order.

---

## 4. Constants, defaults and timing

### 4.1 Limits

The values are in `core.h` and `core_int.h`. The reasons:

| Constant | Value | Reason |
|---|---|---|
| `CORE_MAX_LINKS` | 7 | D14: up to 7 devices connected at once (classic + LE together) |
| `CORE_MAX_DEVICES` | 16 | = `NVM_NUM_LINK_KEYS` = `NVM_NUM_DEVICE_DB_ENTRIES` (P2). BTstack evicts the oldest link key when its DB is full; with this cap that never happens |
| `CORE_MAX_PROFILES` | 8 | HID, HOGP, SPP, OPP, A2DP, HFP are registered; the audio profile covers AVRCP |
| `CORE_SDP_POOL` | 2048 | bytes for all local SDP records together |
| `CORE_STORE_BUF` | derived | the writer's worst case for 16 records, so that a file the writer made is never taken for a truncated one |

### 4.2 GAP defaults (applied in `core_init`, before power-on)

| Item | Value | BTstack call (`src/gap.h`, `src/hci.h`) |
|---|---|---|
| Local name | `bc_Name` of the settings, if empty `"Amiga"`; Latin-1 → UTF-8 | `gap_set_local_name` (buffer is static, not copied by BTstack) |
| EIR | BTstack default (local name) | — |
| Class of device | `0x000104` (Computer / Desktop) OR service bits of the enabled profiles | `gap_set_class_of_device` |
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
| Connectable / discoverable | from the scan mode: `bc_ScanMode` and `bc_VisibleTimeout` at start, then `BTCMD_SETSCAN` | `gap_connectable_control`, `gap_discoverable_control` |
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
| Power-on watchdog | 20 s from `hci_power_control(HCI_POWER_ON)` | power off, retry once after 2 s; second failure → `CORE_PWR_FAILED` |
| Power-off watchdog | 10 s | force `HCI_POWER_OFF` again, report state `OFF` |
| Recovery limit | 3 recoveries per 10 min | 4th fault → `CORE_PWR_FAILED`, `dev_report_fatal()` |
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
| Visible window | `BTCMD_SETSCAN` value or `bc_VisibleTimeout` (default 180 s), max 3600 s, 0 = no limit | `BTSCAN_VISIBLE` drops to `BTSCAN_CONNECTABLE` |
| Store debounce | 2 s | `core_store_flush` |
| Signal reading | 1 s after a connection, then every 5 s while there are links | `gap_read_rssi` for each link |

---

## 5. Data structures

`core_int.h` defines them: `struct CoreRecord` (one per paired device, persisted, §6), `struct CoreLink`
(one per ACL), `struct CoreDiscEntry` (discovery cache), `struct CorePairing` (the one session),
`struct CoreJob` (connect jobs) and `struct CoreState`.

**Record identity rule** (`core_addr_same`): two addresses denote the same device if the 6 bytes
are equal and both are "public kind" (`BD_ADDR_TYPE_ACL`, `_LE_PUBLIC`, `_LE_PUBLIC_IDENTITY`) or
both are "random kind" (`_LE_RANDOM`, `_LE_RANDOM_IDENTITY`). So a dual-mode device seen by inquiry
and by LE scan with the same public address is one entry with both transport bits.

---

## 6. Persistence: `ENVARC:BoingTooth/Devices`

Owner: P3. Keys themselves are **not** in this file: classic link keys are in BTstack's link-key DB
(`btstack_link_key_db_tlv`, tags `'BTL'+n`) and LE bonds in `le_device_db_tlv`, both stored by P2's
TLV back end. The record file holds everything else.

### 6.1 Locations

- Load: `ENV:BoingTooth/Devices`, else `ENVARC:BoingTooth/Devices`, else `ENVARC:BoingTooth/Devices.bak`.
- Save (debounced): write `ENVARC:BoingTooth/Devices.new`; `DeleteFile(Devices.bak)`;
  `Rename(Devices, Devices.bak)`; `Rename(Devices.new, Devices)`; then write the same bytes to
  `ENV:BoingTooth/Devices` (plain overwrite). Directories are created with `CreateDir` if missing.
  A failure is logged and retried at the next change.

### 6.2 Format

Text; names are escaped UTF-8.

```
version 1
device 00:1F:20:AB:CD:EF classic
name "Logitech K810"
transports classic
cod 0x002540
profiles HID
autoconnect HID
trusted yes
seq 3
set DCFL 260
set HVID 74302260
end
device C4:12:34:56:78:9A le-random
name "MX Keys Mini"
transports le
profiles HOGP
autoconnect HOGP
trusted yes
seq 4
set DCFL 260
end
end
```

Grammar (one statement per line, max 255 bytes, leading blanks ignored, `#` or `;` comment lines):

| Line | Meaning |
|---|---|
| `version 1` | written first; not checked |
| `device <addr> <classic|le-public|le-random>` | opens a record; address `XX:XX:XX:XX:XX:XX` hex |
| `name "<str>"`, `alias "<str>"` | UTF-8 bytes; escapes `\"`, `\\`, `\xHH` for bytes < 0x20 or ≥ 0x7F |
| `transports <list>` | `classic`, `le`, separated by blanks |
| `cod 0x<hex>`, `appearance 0x<hex>`, `seq <dec>` | numbers; omitted when 0 |
| `profiles <list>`, `autoconnect <list>` | profile tokens (`CoreProfile.name`); unknown tokens are kept as text (4 per record) and written again on save |
| `trusted yes|no` | |
| `set <4CC> <dec>` | per-device setting; 4CC = 4 printable chars of the ULONG key, big-endian |

The fields of `struct BTDeviceConfig` are stored as settings: `DCFL` (flags, without TRUSTED and
AUTOCONNECT, which are the record's own fields), `DCPS` (pad slot), `DCPM` (pad layout), `DCMS` (mouse
speed). P4 adds `HVID` and `HVER` (its identity cache).

A malformed line is skipped and logged; a record without valid `device` line or without `end` before
EOF is dropped. Paired state is **not** stored: it is derived from the key DBs at power-on (§7.6).

The records are loaded by `core_load_records()`, which P7 calls once after every package has
initialised (the parser needs the profile names) and before the first request is dispatched. It runs
once per boot: the records stay in memory across STOP and START.

---

## 7. State machines

### 7.1 Power

```
 OFF ──core_init / core_power(TRUE)──▶ STARTING ──HCI_STATE_WORKING──▶ ON
 STARTING ──20 s watchdog / POWERON_FAILED──▶ HCI off, once more after 2 s; 2nd failure ──▶ FAILED
 ON ──core_power(FALSE) / shutdown──▶ STOPPING ──HCI_STATE_OFF──▶ OFF
 ON ──fault (max 3 per 10 min)──▶ RECOVERING ──HCI_STATE_OFF──▶ STARTING;  4th ──▶ FAILED
 FAILED ──core_power(TRUE)──▶ STARTING
```

- `STARTING`: `hci_power_control(HCI_POWER_ON)`. The call only starts the sequence; it completes
  inside P2's run loop, so all profiles (registered by the inits after `core_init`) are there before
  `HCI_STATE_WORKING` arrives. A late `core_register_profile` works too.
- Entering `ON`: read the local address, reconcile records with the key DBs (§7.6), apply the scan
  mode, `core_prof_power(TRUE)`, start the reconnects (§7.5), `dev_post_state()`. Last step:
  `ctrl_core_working()` (P7): core's handler runs after P7's in BTstack's list, so the gated requests
  are replayed and the POWER-on waiters completed only now, when `core_is_powered()` is true (nothing
  happens if P7 turned the state into `BTCTRL_ERROR`).
- `STOPPING` / `RECOVERING` (`begin_halt()`): stop discovery, abort pairing, cancel jobs (their
  requests end with `BTERR_ABORTED`), stop the white list, `core_prof_power(FALSE)`, flush the store,
  `hci_power_control(HCI_POWER_OFF)` (BTstack disconnects all links while halting).
- Faults: BTstack's hardware-error callback (`core_on_hw_error`, P3 is its only owner) and P2's
  faults (`core_on_port_fault`) take the same path. They post `BTEV_ERROR` and recover, or end in
  `FAILED` with `dev_report_fatal()`. P2's control layer decides whether the power line may really be
  cycled; P3 only uses `hci_power_control`.
- `core_power(TRUE)` calls `port_clear_failure()` first, so a P2 GAVEUP state can be left.
- `core_init` deinitialises BTstack's layers before it initialises them: the device stays loaded
  across STOP/START, and the `*_init` functions do not clear the services registered by the previous
  run.

### 7.2 Discovery (`core_disc.c`)

```
IDLE ──BTCMD_INQUIRY──▶ SEARCH ──(inquiry complete && LE timer expired)──▶ NAMES ──(no name left)──▶ IDLE
  ▲                        │                                                 │
  └──── BTCMD_CANCELINQUIRY / AbortIO / BTCMD_PAIR / power off ──────────────┘ (post BTEV_INQUIRY_DONE)
```

- Start (`core_disc_start(inqf, seconds, io)`): requires `ON` (`BTERR_NOTREADY`), no discovery
  and no pairing in progress (`BTERR_BUSY`). Clears the cache.
  - Classic (`BTINQF_CLASSIC`): `gap_inquiry_set_lap(GAP_IAC_GENERAL_INQUIRY` or
    `GAP_IAC_LIMITED_INQUIRY` with `BTINQF_LIMITED)`, `gap_inquiry_start(n)` with
    `n = clamp((seconds*100+127)/128, 1, 0x30)`.
  - LE (`BTINQF_LE`): scan parameters of §4.2, `gap_start_scan()`, timer `seconds`.
  - The name phase runs only with `BTINQF_NAMES`.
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
  - Profile hints (`core_prof_hints`): CoD major class 0x05 (peripheral) → `BTPROF_HID`; 0x04
    (audio/video) → `BTPROF_A2DP`; minor 0x01/0x02 of audio (headset, hands-free) also
    `BTPROF_HFP`; UUID16 matched against every registered profile's `remote_uuids`
    (`core_prof_match_uuid16`); LE appearance category 0x03C0–0x03CF or UUID 0x1812 → `BTPROF_HOGP`.
  - Merge by the record identity rule; new entry or changed name → `BTEV_DEVICE_FOUND`; RSSI
    updates follow the throttle of §4.3.
  - Cache full → result ignored (logged once per discovery).
- `GAP_EVENT_INQUIRY_COMPLETE` and LE timer expiry (`gap_stop_scan`) both needed to leave SEARCH.
- NAMES: classic entries without a complete name, one at a time:
  `gap_remote_name_request(addr, psrm, clock_offset | 0x8000)`; guard 12 s; on
  `HCI_EVENT_REMOTE_NAME_REQUEST_COMPLETE` (status 0) store the name and post `BTEV_NAME`.
  Names are never requested during the inquiry itself (paging during inquiry is unreliable).
  If `gap_remote_name_request` returns `ERROR_CODE_COMMAND_DISALLOWED` (a name request of another
  user is active) the entry is retried after the next `REMOTE_NAME_REQUEST_COMPLETE` (max 3 tries).
- End: post `BTEV_INQUIRY_DONE` (`be_Detail` = count), complete `BTCMD_INQUIRY` (`io_Actual` = number
  of entries, error `0` or the abort reason). Cancel: `gap_inquiry_stop()` and `gap_stop_scan()`, then
  directly to the end (pending name request is left to complete and ignored).
- The cache stays valid after the end so `BTCMD_PAIR` can use CoD/psrm hints; it is cleared at the
  next start or at power off.

### 7.3 Pairing policy

A pairing (any transport, either initiator) is **allowed** (`core_pair_allowed`) only if all hold:

1. power `ON`, no other pairing session active (else: negative reply, BUSY);
2. the device already has a record, or fewer than `CORE_MAX_DEVICES` records exist (no key eviction);
3. at least one of: started by `BTCMD_PAIR`; the ACL was created by us (outgoing, e.g. a P5 RFCOMM
   connect to a new device); the scan mode is `BTSCAN_VISIBLE` (the pairable window).

Re-pairing initiated by a remote paired device whose key was lost is treated like any remote
pairing: allowed only in the pairable window (prevents impersonation by address spoofing).

Requests are shown to a **pairing agent**: an opener that waits for `BTEVM_PAIRING` events. Without
one, everything that needs a user is refused at once.

| Request | Answer without a question |
|---|---|
| Just Works, started here | accepted (refused with `BTPAIRF_MITM`) |
| Just Works, started by the device | accepted with "Pair automatically" (`bc_PairingMode` = `BTPAIRMODE_AUTO`), else asked |
| Legacy PIN with `BTPAIRF_PIN0000` | "0000" |
| Legacy PIN with `bc_LegacyPin` off | refused |

Everything else becomes a `BTEV_PAIR_REQUEST`.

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
     │                   │                                       (unless BTPAIRF_NOCONNECT)
     └── failure at any stage (status ≠ 0, timeout, abort) ──▶ post BTEV_PAIR_DONE, PS_IDLE
```

**Starting (`core_pair_start(addr, type, pflags, io)`)**: checks policy 1–2, stops discovery
(`core_disc_stop(BTERR_ABORTED)`), existing bond for that device → it is dropped first (the user
asked to pair again).

- Classic: `gap_dedicated_bonding(addr, 0)` (`src/gap.h`). `mitm=0` means security level 2, so
  devices without IO still pair (Just Works); MITM is still requested through the authentication
  requirement of §4.2, so keyboards and phones use passkey / numeric comparison. BTstack does not
  serialise create-connection commands: while another device is paged (for example the reconnection
  of an absent headset) the pairing waits, and a page from the device itself is refused meanwhile
  (one connection, not two).
- LE: LE white-list arbiter (§7.5) pauses auto-connection, `gap_connect(addr, type)`, 10 s timer;
  on `GAP_SUBEVENT_LE_CONNECTION_COMPLETE` (in `HCI_EVENT_META_GAP`) → `sm_request_pairing(handle)`.

**Event → public request mapping** (`BTEV_PAIR_REQUEST`, request id in `be_Detail`, member `Pair`):

| BTstack event (file) | Condition | Method / action |
|---|---|---|
| `HCI_EVENT_IO_CAPABILITY_RESPONSE` (`hci_event_io_capability_response_get_*`) | — | remember remote IO cap and auth req |
| `HCI_EVENT_IO_CAPABILITY_REQUEST` | policy | `gap_ssp_io_capabilities_response` / `_negative` |
| `HCI_EVENT_USER_CONFIRMATION_REQUEST` | remote IO = NoInputNoOutput, or neither side's auth req has bit 0 (MITM) | Just Works: `gap_ssp_confirmation_response`, or first `BTPAIRM_JUSTWORKS` (§7.3) |
| same | otherwise | `BTPAIRM_NUMERIC`, value = 6-digit number |
| `HCI_EVENT_USER_PASSKEY_NOTIFICATION` | — | `BTPAIRM_PASSKEY_DISPLAY`, value; no reply needed (reply with reject → `gap_disconnect`) |
| `HCI_EVENT_KEYPRESS_NOTIFICATION` | — | `BTEV_PAIR_KEYPRESS` with the number of digits typed |
| `HCI_EVENT_USER_PASSKEY_REQUEST` | (only if a remote forces it) | `BTPAIRM_PASSKEY_ENTRY` → `gap_ssp_passkey_response` / `_negative` |
| `HCI_EVENT_PIN_CODE_REQUEST` | `BTPAIRF_PIN0000` | `gap_pin_code_response(addr, "0000")` |
| same | CoD minor = keyboard (major 0x05, minor bits 0x40) | `BTPAIRM_PIN` with `BTPAIRF_TYPEONDEVICE`, value = suggested random 6-digit PIN (`core_prng`); UI shows it, user types it on the keyboard + Return, UI replies with it |
| same | otherwise | `BTPAIRM_PIN` → `gap_pin_code_response` / `gap_pin_code_negative` |
| `SM_EVENT_JUST_WORKS_REQUEST` (`src/ble/sm.h` events) | local | `sm_just_works_confirm` |
| same | remote | `BTPAIRM_JUSTWORKS` → `sm_just_works_confirm` / `sm_bonding_decline` |
| `SM_EVENT_NUMERIC_COMPARISON_REQUEST` | — | `BTPAIRM_NUMERIC` → `sm_numeric_comparison_confirm` / `sm_bonding_decline` |
| `SM_EVENT_PASSKEY_DISPLAY_NUMBER` | — | `BTPAIRM_PASSKEY_DISPLAY` (reject → `sm_bonding_decline`) |
| `SM_EVENT_PASSKEY_DISPLAY_CANCEL` | — | `BTEV_PAIR_CANCEL` |
| `SM_EVENT_PASSKEY_INPUT_NUMBER` | — | `BTPAIRM_PASSKEY_ENTRY` → `sm_passkey_input(handle, value)` / `sm_bonding_decline` |
| `SM_EVENT_KEYPRESS_NOTIFICATION` | — | `BTEV_PAIR_KEYPRESS` |
| `SM_EVENT_SECURITY_REQUEST` | not allowed by policy | `sm_bonding_decline` (BTstack starts pairing itself otherwise) |
| `SM_EVENT_IDENTITY_CREATED` (`sm_event_identity_created_get_identity_*`) | — | record keyed by identity address/type |
| `GAP_EVENT_PAIRING_STARTED` / `SM_EVENT_PAIRING_STARTED` | — | session to `PS_AUTH` (creates a session for remote-initiated pairing) |
| `GAP_EVENT_PAIRING_COMPLETE` (`gap_event_pairing_complete_get_status`) | — | classic result |
| `SM_EVENT_PAIRING_COMPLETE` (`sm_event_pairing_complete_get_status/_reason`) | — | LE result |
| `GAP_EVENT_DEDICATED_BONDING_COMPLETED` | — | classic `BTCMD_PAIR` link phase done (§7.4 end) |
| `SM_EVENT_REENCRYPTION_COMPLETE` status `ERROR_CODE_PIN_OR_KEY_MISSING` | bonded LE reconnect | bond lost: `BTEV_PAIR_DONE` with `BTERR_NOTPAIRED`, `gap_disconnect`; no automatic re-pairing |
| `HCI_EVENT_AUTHENTICATION_COMPLETE` status `ERROR_CODE_PIN_OR_KEY_MISSING` on a non-pairing link | classic | same "bond lost" handling |

Only one request is outstanding at a time; each has a new id. A `BTCMD_PAIRREPLY` whose id (unless 0)
or address does not match → `BTERR_NOTFOUND` (stale dialog). When the last agent closes, a waiting
request is answered negatively. Note that
BTstack keeps a single pending classic reply (`gap_pairing_state` in `hci.c`), which is why only one
session exists.

`BTPAIRM_AUTHORIZE` is a request of its own, not a pairing: `core_profile_accept()` posts it when a
paired but untrusted device asks for a service inside the visible window. Accept makes the device
trusted; the connection itself is refused and the remote retries.
**Completion (success)**:

- Classic: bonded if `gap_get_link_key_for_bd_addr(addr, ...)` now returns a key (BTstack only stores
  it when bondable and the level is sufficient, `hci.c` LINK_KEY_NOTIFICATION). LE: bonded if
  `sm_le_device_index(handle) >= 0`.
- Record created/updated (`core_rec_create`; name from discovery cache if any; CoD/appearance;
  profile hints; `trusted` = yes; `autoconnect` = hints ∩ profiles flagged `HOST_RECONNECT` or
  `CONNECT_ON_INCOMING`), `CORE_RECF_PENDING` cleared, store scheduled, `BTEV_DEVICE_CHANGED`
  (`BTDEVCH_ADDED`).
- `PS_PROFILES`:
  - Classic: `core_prof_sdp_discover(addr)` (§7.7) adds the exact profile mask;
    `ENABLE_EXPLICIT_DEDICATED_BONDING_DISCONNECT` (P2) keeps the bonding ACL up, so the SDP query and
    the profile connects reuse it. A link nothing uses in the end is closed.
  - LE: if no name yet, read GAP Device Name (`gatt_client_read_value_of_characteristics_by_uuid16(
    handler, handle, 0x0001, 0xFFFF, ORG_BLUETOOTH_CHARACTERISTIC_GAP_DEVICE_NAME)`, 5 s).
  - Then, unless `BTPAIRF_NOCONNECT`, a connect job (`JOB_PAIRED`) for `autoconnect` profiles.
- Post `BTEV_PAIR_DONE` (`be_Status` 0), complete `BTCMD_PAIR` (`io_Actual` = profiles).

**Completion (failure)**: remove a `PENDING` record, map the status with `core_err_from_hci`, log it,
post `BTEV_PAIR_DONE`, complete the request.

**Unpair (`core_unpair(addr, type, flags, io)`)**:

1. record lookup (`BTERR_NOTFOUND` unless `BTUNPAIRF_ALL`);
2. stop jobs for it; `gap_auto_connection_stop(type, addr)`; the profiles' `unpairing` (P4:
   virtual-cable unplug);
3. if linked: profiles' `disconnect`, then `gap_disconnect`; wait for disconnection (6 s guard);
4. `gap_drop_link_key_for_bd_addr(addr)` (classic DB) **and** `gap_delete_bonding(type, addr)` for
   the LE DB with the record's LE type and, for public-kind records, also
   `BD_ADDR_TYPE_LE_PUBLIC` (covers CTKD-derived bonds);
5. each profile's `device_removed`; remove record; store; `BTEV_DEVICE_CHANGED` (`BTDEVCH_REMOVED`);
   complete request.

`BTUNPAIRF_ALL`: the same for every record, then `gap_delete_all_link_keys()` and removal of every
LE DB entry (`le_device_db_info` loop + `gap_delete_bonding`) to clear orphans.

`core_device_unpair()` is the same path for a device that unplugs itself (P4).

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
kept (some headsets refuse; the link works, only the 7-link capacity may suffer). A second classic
link also starts this for an earlier incoming link on which we are still slave: two piconets share the
radio worse than one. Role and mode changes are logged at Info.

**Sniff policy** (`core_link_eval_sniff`):

- Links with a profile flagged `CORE_PROF_F_DEVICE_SNIFF` connected (HID): the device manages it
  (link policy allows it), except **while another classic link carries audio** (A2DP streaming, HFP
  SCO). An active link is then only polled in the slots that the audio leaves free, and after the
  priority command of P6 §4.4 a mouse visibly lags. If such a link is still in active mode, the core
  asks once for a short sniff interval, `gap_sniff_mode_enter(handle, 12, 18, 4, 1)` (7.5–11.25 ms):
  its anchor points are reserved slots. When the audio ends the core leaves the mode again. A device
  that is already in sniff mode, or refuses, is left alone. Game controllers (class of device known,
  neither keyboard nor pointing device) are excluded: they report more often than the interval.
  Tested on a Pi 3A+ with a classic mouse, headphones and Wi-Fi active: the pointer is smooth and the
  audio has no gaps (judged by eye and ear).
- Other classic links: if any connected profile demands `CORE_LPM_ACTIVE` (A2DP streaming, HFP SCO,
  RFCOMM data) and mode is sniff → `gap_sniff_mode_exit(handle)`; if all are idle for 5 s and we are
  master → `gap_sniff_mode_enter(handle, 0x0190, 0x0320, 4, 1)`.
- Profiles report demand with `core_link_power_mode()`.

**Connect jobs** (`core_conn_connect(addr, type, mask, reason, io)`), FIFO, one job running:

1. requires `ON` and a record (`BTERR_NOTFOUND`), no pairing (`BTERR_BUSY`), fewer than
   `CORE_MAX_LINKS` links unless already linked (`BTERR_LIMIT`);
2. `wanted = mask & record.profiles`; without a mask all known profiles for a user's connect, the
   `autoconnect` set for the others (`BTERR_UNSUPPORTED` if 0);
3. LE device not linked: white-list arbiter → `gap_connect`, 10 s; failure → job failed;
4. for each wanted profile in ascending `priority`, call `connect(addr, type, flags)`; the profile
   answers asynchronously with `core_profile_state(...)` (`CONNECTED` / `FAILED`); 20 s per step;
   `connect` returning `BTERR_UNSUPPORTED` (e.g. P4 for a HID device that reconnects by itself, or SPP)
   counts as "not attempted" and is not retried;
5. job end: `io_Actual` = connected mask, `iobt_Handle` = link handle, error 0 if ≥ 1 profile
   connected or nothing was attempted for a reconnect, else the first profile error;
   `BTEV_PROFILE_UP` / `BTEV_PROFILE_DOWN` are posted per profile as they report.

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
devices that use their identity address (T3.18 decides).

**Auto-reconnect rules**:

| Trigger | Classic records | LE records |
|---|---|---|
| Power on (`WORKING` + 1 s) | job `JOB_POWERON` for trusted records whose `autoconnect` contains a profile with `CORE_PROF_F_HOST_RECONNECT`; attempts at 0, +5, +15 s | white-list auto-connection |
| Link loss (reason `ERROR_CODE_CONNECTION_TIMEOUT` 0x08, `ERROR_CODE_LMP_RESPONSE_TIMEOUT_LL_RESPONSE_TIMEOUT` 0x22) | job `JOB_LINKLOSS` back-off 2 / 10 / 30 s | back to white list |
| Remote disconnect (0x13–0x15: user ended, low resources, power off) | none (device turned off) | back to white list |
| Local disconnect (`BTCMD_DISCONNECT`) | none | not re-added until next power-on or `BTCMD_CONNECT` (flag kept in RAM) |
| Page from device (incoming ACL of trusted record) | after 4 s, job `JOB_INCOMING` for `autoconnect` profiles flagged `CORE_PROF_F_CONNECT_ON_INCOMING` that the device did not open itself | — |

`bc_AutoReconnect` switches all of them off. Jobs are not started while discovery or pairing is running; they wait (no attempt is consumed).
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

### 7.8 Signal of the connected devices (`core_signal.c`)

`gap_read_rssi()` for every link, every 5 s; the answer is `GAP_EVENT_RSSI_MEASUREMENT`. It is a question to
our own controller: nothing goes over the air, and a link in sniff mode is not woken up. With no link the
timer stops.

- **Two scales** (Bluetooth Core, `HCI_Read_RSSI`): LE gives dBm; classic gives dB above or below the
  controller's ideal range, and 0 inside it. So programs get a level (`bd_Signal`: weak, fair, good) and,
  next to it, the value with its own scale (`bd_SignalDb`). `bd_Rssi` stays the dBm of the last search.
- **Levels:** LE good from -70 dBm, fair from -85; classic good from -8 dB, fair from -18; 3 dB of
  hysteresis. The limits are estimates, and how the Pi's chip fills in the classic value is UNVERIFIED (T3.22).
- **`BTEV_SIGNAL`** only when the level changes or the value moves by 5 dB or more.

---

## 8. Functions

`core_int.h` has the private prototypes with their rules, `core.h` the public ones. Points that are
not visible there:

- **Info snapshot** (`core_get_info`, any context): the BT task fills the idle one of two `CoreInfo`
  buffers and flips them under `Forbid()`, so `BTCMD_GETINFO` stays quick.
- **Event fan-out** (`core_hci_handler`): power events first, then discovery, pairing, links, profiles,
  in that order; SM events go to pairing, then links.
- **Commands** (`core_dev_handlers[]`): argument and result fields are in the public header. PAIR,
  CONNECT, DISCONNECT and INQUIRY need the controller (`DHF_READY`); LISTPAIRED, SETDEVICECONFIG,
  UNPAIR and PAIRREPLY also work while it is off. LISTPAIRED returns the records in pairing order; the
  `PAIRED=n` index of `btserial.config` and the list in the preferences use the same order. A buffer
  too small gives `BT_OK` with partial data, `iobt_Arg2` = total.
- **Abort** (`core_cmd_abort`): INQUIRY stops the search, PAIR ends the session, CONNECT cancels the
  job (profiles already connected stay); UNPAIR and DISCONNECT complete normally.
- **SDP records** (`core_register_profile`): the creator is called for index 0, 1, … with a slice of
  the SDP pool; `core_profile_enable()` registers and unregisters the records and the class-of-device
  bits (used by `bc_SerialService` and by the OPP claim).
- **Unknown-address PRNG** (`core_prng`): xorshift32, used only for suggested legacy PINs.

## 9. `src/core/core.h`

The header is the reference: `struct CoreProfile`, connection flags and states, power states, the
functions for the other packages with their errors. `addr_type` there is always a BTstack
`bd_addr_type_t` value (`BD_ADDR_TYPE_ACL` for classic).

What a profile package must respect:

- One `CoreProfile` per profile, registered from `pkg_init`.
- Report every state change with `core_profile_state()`, including incoming connections the profile
  accepted on its own; report streaming demand with `core_link_power_mode()`.
- No `gap_*` pairing, scan, connectable, role or sniff calls, no `hci_power_control`. Every SDP query
  starts from a `sdp_client_register_query_callback` callback: BTstack has one SDP client.
- Classic profiles create the ACL themselves. For LE the core creates the link and calls `connect` with
  `CORE_CONNF_LINK_UP`; the handle comes from `core_link_handle()`.
- On `device_removed`, drop per-device caches.

## 10. Error handling

| Situation | Handling |
|---|---|
| TLV missing at `core_init` | `BTERR_NOTREADY` returned to P7 (start fails: P2 bug) |
| Device file unreadable/corrupt | start with what parsed (or empty); keys still valid → §7.6 recreates minimal records |
| Device file write fails | logged; retried on next change; RAM state unaffected |
| Power-on failure / timeout | §7.1 retry once, then `CORE_PWR_FAILED`; `BTCMD_POWER on` may retry |
| Hardware error event, P2 fault | §7.1 recovery, limited |
| Command while off | `DHF_READY` commands: `BTERR_NOTREADY` (P7's gate); the others work on the records |
| BTstack call returns non-zero status | mapped by `core_err_from_hci`, request completed with it, logged with the raw code |
| Profile never reports | 20 s step timeout → `BTERR_TIMEOUT` for that profile |
| Pairing UI absent | 29 s reply timeout → negative reply, `BTERR_TIMEOUT` |
| Bond lost (remote forgot us) | `BTERR_NOTPAIRED` result event, link dropped, record kept (user re-pairs or forgets) |
| More than 7 links | filter rejects; connect → `BTERR_LIMIT` |
| Record table full | `BTCMD_PAIR` → `BTERR_LIMIT`; remote pairing rejected at IO-cap stage |

`core_err_from_hci()` maps the statuses P3 meets to `BTERR_*` (list in `core_int.h`); anything else
becomes `BTERR_HCI(status)`.

---

## 12. Test points on the Pi 3A+

[TESTPLAN.md](../TESTPLAN.md) says when and how to run them. Only measured results are reported. Logs
come from `C:BoingTooth LOG`; HCI traces from `SNOOP`.

| # | Test | Pass criterion / what is recorded |
|---|---|---|
| T3.1 | Power-on | `BTEV_STATE` working; time from `core_init` to `WORKING` measured; `INFO` shows local address and name |
| T3.2 | Visibility | `BTSCAN_VISIBLE`: a phone sees the name and a "computer" icon (CoD 0x0001xx + service bits); after the window it disappears |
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
| T3.15 | Seven links | 7 devices connected (mix of classic/LE as available); 8th rejected with `BTERR_LIMIT` |
| T3.16 | Role switch | incoming link ends as master or refusal logged |
| T3.17 | Sniff | SPP link idle 5 s → `HCI_EVENT_MODE_CHANGE` sniff; data → active |
| T3.18 | LE privacy | BLE device with resolvable private address reconnects after reboot (controller resolving list); result recorded per device |
| T3.19 | Robustness | truncated `Devices` file → `.bak` used; deleted file → records rebuilt from key DB |
| T3.20 | UI timeout | pairing request unanswered: negative reply at 29 s, result `BTERR_TIMEOUT` |
| T3.21 | Power cycle | `BTCMD_POWER` off/on ×10: no leaked links/jobs, reconnects each time |
| T3.22 | Signal | a classic and an LE device: value next to the Pi, at 5 m, behind a wall; the level follows; is the classic value 0 when close (ideal range) or a negative dBm? |

---

## 14. Reasons behind the main choices

| Topic | Choice |
|---|---|
| Device records | Own text file; keys stay in BTstack's TLV and the paired state is derived from the key DBs, so the two cannot contradict each other. |
| Settings | P3 only reads `cfg_get()`. `BTCMD_SETNAME` and `BTCMD_SETSCAN` act at run time; the preferences persist with `BTCMD_SETCONFIG`. |
| "Up to 7 devices" (D14) | A classic piconet limit; LE has its own. 7 links in total (classic + LE), enforced by P3. |
| "Trusted" | Incoming links accepted and auto-reconnect allowed; an untrusted paired device connects only by `BTCMD_CONNECT`. |
| Remote-initiated pairing | Only inside the visible window. |
