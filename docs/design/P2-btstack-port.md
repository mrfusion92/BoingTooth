# P2 — BTstack port (detailed design, phase F2)

Package P2, prefix `port_`, owns `src/port/` (including `btstack_config.h`). Depends on P1
(`src/hw/hw.h`), BTstack (`third_party/btstack`, pinned at `808474196`, never modified) and
`src/common/` (P7). Inputs: `AGENTS.md`, `docs/STUDY.md`, `docs/DESIGN.md` (§2, §3, §6.1, §6.2),
`docs/research/hardware.md`, the BTstack sources cited below with `file:line`, and the
requirements already written in `P3-stack-core.md`, `P4-hid-input.md`, `P5-serial.md`,
`P6-audio.md` (they are answered here; differences are listed in §16).

Everything in this file is final: every file listed in §2 is written once (F3 headers, F4 `.c`
files), with all features. Hardware unknowns are handled by run-time branches (baud preflight,
baud hunt, shared/non-shared power line, firmware present or not); F5 on the Pi 3A+ decides which
branch runs.

---

## 0. Summary of the main choices

| Topic | Choice |
|---|---|
| Run loop | Own `btstack_run_loop_t` (`port_runloop.c`) on Exec signals, built on BTstack's `btstack_run_loop_base_*` list helpers (`src/btstack_run_loop.c`). One `Wait()` on: P1 hardware signals, one `timer.device` request (UNIT_MICROHZ) for the earliest BTstack timer, a private wake signal, and up to 8 extra signal sources (P7 message port, P4 input reply port, …). |
| Time source | `port_time_ms()` = E-clock ticks since `port_init` (`ReadEClock`) × 1000 / E-clock frequency (64-bit, libgcc). 1 ms resolution, monotonic. Exposed to BTstack as `btstack_run_loop_get_time_ms()`. |
| UART driver | Own `btstack_uart_t` (`port_uart.c`) mapped 1:1 onto P1's block API (`hw_uart_*`). Completions arrive from `hw_service()` on the BT task, never synchronously. H4 transport is BTstack's `hci_transport_h4.c`, unmodified. |
| Baud rates | Init 115200. Main rate = min(preflight maximum accepted by P1, per-chip maximum, user cap `port_set_max_baud`), chosen after `HCI_Read_Local_Version` and before BTstack sends `0xFC18`. Step-down on failed bring-ups; baud hunt when the chip does not answer at 115200 (shared power line, chip left at a high rate). Best-effort "park" of the chip at 115200 before the transport closes on a shared line. |
| Firmware | `.hcd` chosen by LMP subversion → chip name (`BCM4345C0`, `BCM43430A1`, …) and loaded from `DEVS:Firmware/BoingTooth/` with `dos.library` into one `AllocVec` buffer, validated, then handed to BTstack's Broadcom driver with `btstack_chipset_bcm_set_patchram()` (non-POSIX branch of `chipset/bcm/btstack_chipset_bcm.c`). Our chipset object wraps BTstack's: it injects one `HCI_Read_BD_ADDR`, loads the file lazily, delegates everything else. Missing firmware ⇒ controller runs with ROM firmware (warning, not an error). |
| BD_ADDR | Chip address read before the download; if it is a known Broadcom default/invalid address, `hci_set_bd_addr()` with an address derived from `hw_get_bdaddr_seed()` (fallback: random, persisted in the TLV). BTstack sends `0xFC01` after the download. |
| SCO | `ENABLE_SCO_OVER_HCI`: BTstack's `hci.c` itself sends `0xFC1C` (`hci_bcm_write_sco_pcm_int(1,0,0,0,0)`, `hci.c:2333-2340`) for Broadcom controllers. P2 records its status; it registers no SCO handler (P6 does). |
| Power | `btstack_control_t` (`port_control.c`) over `hw_power()`. P3 owns `hci_power_control` and the hardware-error callback (P3 contract issue 6, accepted). P2 detects other faults (command timeout, init timeout, no reply, RX desync) and reports them to P3 through `port_set_fault_handler()`; P2's control layer decides real power cycles (never on a shared line), baud step-down and giving up. |
| TLV | Own `btstack_tlv_t` (`port_tlv.c`): entries in RAM (Exec pool), file format identical to BTstack's POSIX TLV (`"BTstack"` header, big-endian tag/len records). Read from `ENV:BoingTooth/btstack.tlv` (fallback `ENVARC:`), every change rewritten atomically (`.new` → rename) to both `ENV:` and `ENVARC:`. |
| hci_dump / logging | Own `hci_dump_t` (`port_dump.c`): BTstack `log_*` → P7 log ring (rate-limited); packets → btsnoop file (Linux-monitor datalink 2001, BTstack's own header helper), buffered 16 KB, on demand (`port_snoop`, `BTCMD_SNOOP`). The packet hook also feeds the HCI command watchdog. |
| Memory | No `HAVE_MALLOC`: BTstack static pools sized for 7 devices (§4). Our own dynamic memory: one Exec pool (TLV) + one `AllocVec` (firmware, freed after download). |
| Asserts | `ENABLE_BTSTACK_ASSERT`; `btstack_assert_failed()` logs, flushes the snoop file, marks the port FATAL and `longjmp`s out of BTstack into a degraded loop that only serves the extra signal sources (requests are refused by P7's dispatcher). No BTstack call after that. |
| BTstack bug found | `src/classic/avdtp_acceptor.c:304,312,319,327` pass `(uint16_t *)&offset` with `int offset` (`:235`): on big-endian 68k this reads/writes the high half. AVDTP commands **from** the headphones (GET_CAPABILITIES, SET_CONFIGURATION, OPEN, START, SUSPEND, CLOSE, ABORT, DELAYREPORT) fail. Contract issue C1 (§16): fix upstream and move the pin. |

---

## 1. Place in the system

- Runs entirely on the **BT task**, which P7 creates as a **DOS process** (`CreateNewProc`, stack
  32 KB, priority 10 — between the AHI driver task (5, P6 R2.8) and `input.device` (20)). DOS is
  needed for firmware, TLV and snoop files.
- Call order (P7, on the BT task): `hw_init()` (P1) → `port_init()` → `core_init()` (P3) →
  `hid_init()` … `aud_init()` → `port_run()` (returns on stop) → package shutdowns in reverse
  order (P6…P3) → `port_shutdown()` → `hw_shutdown()` (P1).
- `port_init()` never powers on. P3's `core_init()` requests `hci_power_control(HCI_POWER_ON)`;
  the bring-up runs inside `port_run()` (P3 contract issue 1).
- P2 is the only package that touches the UART, the chip power line (through P1), the HCI
  transport, the chipset driver, `hci_dump` and the TLV back end.

---

## 2. Files

| File | Kind | Job |
|---|---|---|
| `src/port/port.h` | public header | Interface for P3, P4, P6, P7 (exact content §3). |
| `src/port/btstack_config.h` | public header | BTstack configuration for both binaries (exact content §4). Includes nothing. |
| `src/port/port_internal.h` | private header | Declarations shared by the `port_*.c` files (§5.1). |
| `src/port/port_main.c` | C | Lifecycle (`port_init/run/stop/shutdown`), info snapshot, settings, `BTCMD_SNOOP` handler, assert containment. |
| `src/port/port_runloop.c` | C | `btstack_run_loop_t` on Exec signals, `timer.device`, time source, synchronous delay, signal sources, cross-task callbacks. |
| `src/port/port_uart.c` | C | `btstack_uart_t` over P1's `hw_uart_*`; baud preflight; RX-stall detection; park. |
| `src/port/port_control.c` | C | `btstack_control_t` (chip power) over `hw_power()`; power-cycle timing; failure budget. |
| `src/port/port_chipset.c` | C | Broadcom chipset wrapper: firmware lookup/load/validation, BD_ADDR check and choice, per-chip baud cap, `brcm_patchram_*` symbols. |
| `src/port/port_supervisor.c` | C | HCI event observer, bring-up supervision, baud hunt, watchdogs, fault reporting, listeners, housekeeping timer. |
| `src/port/port_tlv.c` | C | `btstack_tlv_t` on `ENV:`/`ENVARC:` files. |
| `src/port/port_dump.c` | C | `hci_dump_t`: log routing, btsnoop file, command watchdog accounting. |

No other file is owned by P2. Nothing in `third_party/btstack` is modified, and none of its
`platform/` or `port/` files is compiled (our run loop, UART, TLV and dump replace them).

---

## 3. `src/port/port.h` (exact content)

```c
/* SPDX-License-Identifier: MPL-2.0
 * BoingTooth - BTstack port (package P2): public interface.
 * All functions run on the BT task unless marked "any task".
 */
#ifndef BOINGTOOTH_PORT_H
#define BOINGTOOTH_PORT_H

#include <exec/types.h>
#include "common/errors.h"

struct DevHandler;                 /* src/device/dispatch.h (P7) */

/* ---- Port states (PortInfo.state, port_get_state()) ---- */
#define PORT_STATE_OFF          0  /* controller off: never started, or powered off by P3 */
#define PORT_STATE_STARTING     1  /* power on, HCI_Reset, version, first baud change */
#define PORT_STATE_FIRMWARE     2  /* .hcd download in progress */
#define PORT_STATE_CONFIG       3  /* post-download reset and HCI configuration */
#define PORT_STATE_WORKING      4  /* HCI_STATE_WORKING */
#define PORT_STATE_HALTING      5  /* power-off in progress (P3, fault recovery or stop) */
#define PORT_STATE_GAVEUP       6  /* failure budget exhausted; cleared by port_clear_failure() */
#define PORT_STATE_FATAL        7  /* BTstack assertion: no BTstack call allowed until unload */

/* ---- Fault reasons (fault handler, PortInfo.last_fault) ---- */
#define PORT_FAULT_NONE         0
#define PORT_FAULT_HW_ERROR     1  /* HCI Hardware Error event (code = error code); reported by P3's own callback, counted here */
#define PORT_FAULT_CMD_TIMEOUT  2  /* HCI command without Command Complete/Status (code = OGF) */
#define PORT_FAULT_INIT_TIMEOUT 3  /* bring-up did not reach WORKING in time (code = PORT_STATE_*) */
#define PORT_FAULT_NO_REPLY     4  /* no answer to HCI_Reset at any baud rate */
#define PORT_FAULT_RX_DESYNC    5  /* H4 receive stalled inside a packet */
#define PORT_FAULT_OPEN_FAILED  6  /* UART could not be opened */
#define PORT_FAULT_USER         7  /* port_force_recovery() */
#define PORT_FAULT_ASSERT       8  /* BTstack assertion (state FATAL) */

/* ---- BD_ADDR sources ---- */
#define PORT_ADDR_UNKNOWN       0
#define PORT_ADDR_CHIP          1  /* the controller's own valid address */
#define PORT_ADDR_SEED          2  /* derived from hw_get_bdaddr_seed() */
#define PORT_ADDR_STORED        3  /* random, generated once and stored in the TLV */

/* ---- Firmware status ---- */
#define PORT_FW_NOT_YET         0
#define PORT_FW_LOADED          1  /* downloaded */
#define PORT_FW_MISSING         2  /* no matching file: ROM firmware in use */
#define PORT_FW_INVALID         3  /* file rejected by validation: ROM firmware in use */
#define PORT_FW_IOERR           4  /* DOS error while reading: ROM firmware in use */

/* ---- Listener notifications (struct PortListener.notify) ---- */
#define PORT_NOTE_STATE         1  /* value = new PORT_STATE_* */
#define PORT_NOTE_BAUD          2  /* value = new host UART baud rate */
#define PORT_NOTE_FIRMWARE      3  /* value = PORT_FW_* */

/* ---- BTstack log mask (port_set_btstack_log) ---- */
#define PORT_BTLOG_ERROR        0x01
#define PORT_BTLOG_INFO         0x02
#define PORT_BTLOG_DEBUG        0x04  /* no effect: ENABLE_LOG_DEBUG is not compiled */

#define PORT_MAX_SIGNAL_SOURCES 8
#define PORT_PATH_LEN           108

struct PortInfo {
    UBYTE state;               /* PORT_STATE_* */
    UBYTE last_fault;          /* PORT_FAULT_* */
    UBYTE last_fault_code;
    UBYTE addr_source;         /* PORT_ADDR_* */
    UBYTE fw_status;           /* PORT_FW_* */
    UBYTE power_shared;        /* hw_power_shared() at the last power-on */
    UBYTE snoop_on;
    BYTE  sco_route_status;    /* -1 unknown, else HCI status of 0xFC1C */
    UBYTE hci_version;
    UBYTE lmp_version;
    UWORD manufacturer;        /* after BTstack's Cypress/Infineon -> Broadcom mapping */
    UWORD hci_revision;        /* ROM, before the download */
    UWORD lmp_subversion;      /* ROM, before the download: selects the .hcd */
    UWORD fw_hci_revision;     /* read again after the download (0 = not read) */
    UWORD fw_lmp_subversion;
    UBYTE bd_addr[6];          /* in use, BTstack order (as printed, MSB first) */
    UBYTE chip_bd_addr[6];     /* read before the download */
    char  chip_name[16];       /* "BCM4345C0", or "BCM_xxxx" if unknown */
    char  fw_path[PORT_PATH_LEN];
    ULONG fw_size;             /* bytes */
    ULONG fw_commands;         /* HCI commands in the file */
    ULONG fw_time_ms;          /* download duration */
    ULONG baud_init;           /* 115200 */
    ULONG baud_main;           /* target main rate of the current/last bring-up (0 = none) */
    ULONG baud_current;        /* host UART now */
    ULONG baud_preflight_max;  /* highest rate P1 accepted at port_init */
    ULONG bringups;            /* power-ons */
    ULONG bringup_ms;          /* duration of the last successful bring-up */
    ULONG faults;              /* faults reported to the fault handler */
    ULONG hw_errors;           /* HCI Hardware Error events seen */
    ULONG cmd_timeouts;
    ULONG rx_resyncs;
    ULONG hunts;               /* baud hunts started */
    ULONG power_cycles;        /* real power-line cycles */
    ULONG rx_packets;
    ULONG tx_packets;
    ULONG log_dropped;         /* BTstack log lines dropped by the rate limiter */
    ULONG uptime_ms;           /* port_time_ms() at the last snapshot */
    ULONG timer_late_max_ms;   /* worst timer.device lateness seen */
    ULONG stack_size;
    ULONG stack_used_max;      /* high-water mark of the BT task stack */
    ULONG tlv_entries;
    ULONG tlv_bytes;
    LONG  tlv_error;           /* last BTErr of a TLV file write (0 = OK) */
    ULONG snoop_bytes;
    char  snoop_path[PORT_PATH_LEN];
};

struct PortListener {          /* owned by the caller, linked by P2 */
    struct PortListener *next;
    void (*notify)(UBYTE what, ULONG value);   /* called on the BT task */
};

/* ---- Lifecycle (BT task) ---- */
BTErr port_init(void);
void  port_run(void);                  /* run loop; returns after port_stop() */
void  port_stop(void);                 /* any task: ask port_run() to return */
void  port_shutdown(void);             /* after port_run() returned: free everything */

/* ---- Run loop extensions (BT task) ---- */
BTErr port_add_signal_source(ULONG sigmask, void (*handler)(ULONG sigs));
void  port_remove_signal_source(ULONG sigmask);
ULONG port_time_ms(void);              /* = btstack_run_loop_get_time_ms() */
BOOL  port_is_bt_task(void);           /* any task */

/* ---- Settings (BT task; take effect at the next power-on) ---- */
void  port_set_max_baud(ULONG baud);            /* 0 = no user cap */
BTErr port_set_firmware_path(const char *path); /* NULL or "" = automatic lookup */
void  port_set_btstack_log(UBYTE mask);         /* PORT_BTLOG_*, immediate */

/* ---- Diagnostics ---- */
void  port_snoop(BOOL on);                      /* BT task */
BTErr port_set_snoop_path(const char *path);    /* BT task; NULL = default */
void  port_get_info(struct PortInfo *info);     /* any task (quick-safe) */
UBYTE port_get_state(void);                     /* any task */

/* ---- Fault handling and notifications (BT task) ---- */
void  port_set_fault_handler(void (*handler)(UBYTE fault, UBYTE code)); /* P3, single owner */
void  port_force_recovery(void);                /* reports PORT_FAULT_USER */
void  port_clear_failure(void);                 /* leave GAVEUP: before a user power-on */
void  port_add_listener(struct PortListener *l);
void  port_remove_listener(struct PortListener *l);
void  port_set_realtime(BOOL on);               /* nesting; forwarded to hw_set_realtime() */

/* ---- Device commands served by P2 (BTCMD_SNOOP) ---- */
extern const struct DevHandler port_dev_handlers[];

#endif /* BOINGTOOTH_PORT_H */
```

Notes:
- `btstack_run_loop_execute_on_main_thread()` (BTstack API) is the way for another task to run a
  function on the BT task; P2's implementation is safe from any task (§5.3). No extra `port_`
  function is needed for it.
- `port_get_info()` and `port_get_state()` copy a snapshot under `Forbid()`; they never call
  BTstack, so they are quick-safe (`BTCMD_GETINFO`).

---

## 4. `src/port/btstack_config.h` (exact content)

```c
/* SPDX-License-Identifier: MPL-2.0
 * BoingTooth - BTstack configuration (package P2).
 * Used by boingtooth.device and, through ahi/btstack_config.h (P6), by boingtooth.audio.
 * Must stay includable alone: no includes, no port-private names.
 * Changing a size or a feature here changes the layout of structures stored in the TLV
 * (link keys, LE bonds): never change it without a deliberate migration.
 */
#ifndef BTSTACK_CONFIG_H
#define BTSTACK_CONFIG_H

/* ---- Port features ---- */
#define HAVE_EMBEDDED_TIME_MS          /* ms time source: btstack_run_loop_get_time_ms() */
#define ENABLE_BTSTACK_ASSERT          /* btstack_assert() -> btstack_assert_failed() (P2) */
#define ENABLE_LOG_ERROR
#define ENABLE_LOG_INFO

/* ---- Transports and roles ---- */
#define ENABLE_CLASSIC
#define ENABLE_BLE
#define ENABLE_LE_CENTRAL
#define ENABLE_SCO_OVER_HCI            /* hci.c sends 0xFC1C (route SCO over HCI) to Broadcom */
#define ENABLE_HFP_WIDE_BAND_SPEECH    /* mSBC */

/* ---- Security ---- */
#define ENABLE_LE_SECURE_CONNECTIONS
#define ENABLE_MICRO_ECC_FOR_LE_SECURE_CONNECTIONS   /* software P-256: works on 4.1 controllers */
#define ENABLE_LE_PRIVACY_ADDRESS_RESOLUTION
#define ENABLE_LE_PROACTIVE_AUTHENTICATION
#define ENABLE_GATT_CLIENT_PAIRING
#define ENABLE_LE_DATA_LENGTH_EXTENSION

/* ---- Explicit control requested by P3 (P3 §13) ---- */
#define ENABLE_EXPLICIT_IO_CAPABILITIES_REPLY
#define ENABLE_EXPLICIT_CONNECTABLE_MODE_CONTROL
#define ENABLE_EXPLICIT_DEDICATED_BONDING_DISCONNECT

/* ---- Buffers ---- */
#define HCI_ACL_PAYLOAD_SIZE                    1021   /* BCM43xx ACL buffer; >= 258 for chipset_bcm */

/* ---- Static memory pools (no HAVE_MALLOC) — 7 simultaneous devices ---- */
#define MAX_NR_HCI_CONNECTIONS                  10     /* 7 ACL + 1 SCO + 2 transient */
#define MAX_NR_L2CAP_SERVICES                   8      /* SDP, HID ctrl/intr, AVDTP, AVCTP, RFCOMM + 2 */
#define MAX_NR_L2CAP_CHANNELS                   24
#define MAX_NR_RFCOMM_MULTIPLEXERS              7
#define MAX_NR_RFCOMM_SERVICES                  4
#define MAX_NR_RFCOMM_CHANNELS                  10     /* >= 8 serial + 1 HFP (P5 R6) */
#define MAX_NR_HID_HOST_CONNECTIONS             7
#define MAX_NR_HIDS_HOSTS                       7
#define MAX_NR_GATT_CLIENTS                     7
#define MAX_NR_SM_LOOKUP_ENTRIES                7
#define MAX_NR_WHITELIST_ENTRIES                16
#define MAX_NR_SERVICE_RECORD_ITEMS             8
#define MAX_NR_AVDTP_CONNECTIONS                1
#define MAX_NR_AVDTP_STREAM_ENDPOINTS           1
#define MAX_NR_AVRCP_CONNECTIONS                2      /* controller + target object per remote */
#define MAX_NR_AVRCP_BROWSING_CONNECTIONS       0
#define MAX_NR_HFP_CONNECTIONS                  1
#define MAX_NR_BNEP_SERVICES                    0
#define MAX_NR_BNEP_CHANNELS                    0
#define MAX_NR_BTSTACK_LINK_KEY_DB_MEMORY_ENTRIES 0
#define MAX_NR_BATTERY_SERVICE_CLIENTS          0
#define MAX_NR_GOEP_SERVER_SERVICES             0
#define MAX_NR_GOEP_SERVER_CONNECTIONS          0
#define MAX_NR_HCI_ISO_STREAMS                  0
#define MAX_NR_PERIODIC_ADVERTISER_LIST_ENTRIES 0

/* ---- Persistent storage (TLV) ---- */
#define NVM_NUM_LINK_KEYS                       16
#define NVM_NUM_DEVICE_DB_ENTRIES               16

#endif /* BTSTACK_CONFIG_H */
```

Rationale and deliberate omissions:

| Item | Why |
|---|---|
| No `HAVE_MALLOC` | Deterministic memory, no allocator in the device; `btstack_memory.c` then uses the `MAX_NR_*` static pools. `att_db_util.c` and the `abort()` in `hci.c:5693` stay out. |
| `HAVE_EMBEDDED_TIME_MS` | Required by DESIGN §3; BTstack's core only uses `btstack_run_loop_get_time_ms()` (no `HAVE_EMBEDDED_TICK`, so `hci.c:48-52` does not include `btstack_run_loop_embedded.h`). |
| `ENABLE_MICRO_ECC_FOR_LE_SECURE_CONNECTIONS` | The 43430 family is Bluetooth 4.1 (no LE P-256 in the controller). The old macro name is used because `hci.c`/`hci.h:96` test it for `HCI_CMD_PAYLOAD_SIZE_LE`; `btstack_crypto.c:75-77` maps it to `ENABLE_MICRO_ECC_P256`. |
| No `ENABLE_SOFTWARE_AES128` | AES-128 by the controller (`HCI_LE_Encrypt`), available on every Pi chip; one file less. |
| No `ENABLE_LE_PERIPHERAL` | BoingTooth is always LE central (HOGP host). `sm.c:68` accepts central alone. |
| No `ENABLE_PRINTF_*`, no `ENABLE_LOG_DEBUG`, no `ENABLE_TESTING_SUPPORT` | Keep `printf` out of the device (all `printf` calls in the compiled files are under these flags). |
| No `ENABLE_HCI_CONTROLLER_TO_HOST_FLOW_CONTROL` | H4 consumes each packet synchronously from one buffer; UART RTS/CTS is the back-pressure. |
| No `ENABLE_EHCILL`, no Broadcom sleep (0xFC27) | The chip stays awake (no host-wake GPIO on the Pi). |
| No `ENABLE_CYPRESS_BAUDRATE_CHANGE_FLOWCONTROL_BUG_WORKAROUND` | Pi chips report Broadcom (0x000F); the workaround targets other Cypress parts. |
| No `ENABLE_SCO_OVER_PCM`, `ENABLE_BCM_PCM_WBS`, `ENABLE_A2DP_EXPLICIT_CONFIG`, `ENABLE_AVDTP_ACCEPTOR_EXPLICIT_START_STREAM_CONFIRMATION`, `ENABLE_AVRCP_COVER_ART` | P6 R2.1. |
| No `ENABLE_EXPLICIT_LINK_KEY_REPLY` | P3 §13. |
| `MAX_NR_AVRCP_CONNECTIONS 2` | `avrcp.c:1210-1213` and `:1282-1283` allocate one `avrcp_connection_t` for the controller role **and** one for the target role of the same remote. P6 asked for 1 (§16 C5). |
| `MAX_NR_L2CAP_CHANNELS 24` | Worst mixes of 7 devices: 1 headset (AVDTP signalling + media, AVCTP, RFCOMM = 4) + 6 classic HID (12) + SDP client 1 + SDP server 2 = 19; 7 serial devices = 7 RFCOMM multiplexers + SDP 3 = 10. LE uses fixed channels (no pool entry). |
| `MAX_NR_SM_LOOKUP_ENTRIES 7` | One address-resolution request per LE device that may connect at once (P3 asked ≥ 3). |
| `MAX_NUM_HID_SERVICES` | Default 3 (`hids_host.h:61-62`), enough (P4). |
| `HCI_INCOMING_PRE_BUFFER_SIZE`, `HCI_OUTGOING_PRE_BUFFER_SIZE` | Defaults (`hci.h:149-178`): 8 incoming (classic), 1 outgoing (H4 packet type byte, used by `hci_transport_h4.c:426-428`). |
| `HCI_RESET_RESEND_TIMEOUT_MS` | Default 200 ms (`hci.c:117-118`); the baud hunt (§6.4) is built around it. |
| Device Information Service client | No pool: it is a singleton (`device_information_service_client.c:90`). Note for P4: one query at a time. |

P6's `ahi/btstack_config.h` includes this file and removes logging and assert back ends
(P6 contract issue C2, accepted). This file therefore has no audio-build switch.

---

## 5. File-by-file design

Conventions: all functions are `static` unless listed in `port.h` or `port_internal.h`. Every
function runs on the BT task unless stated otherwise. `BT_LOG(level, "port", …)` is P7's logging
macro. Types `BTErr`, `BTERR_*` from `common/errors.h` (P7).

### 5.1 `port_internal.h`

```c
#include "port.h"
#include "btstack_run_loop.h"
#include "btstack_uart.h"
#include "btstack_control.h"
#include "btstack_chipset.h"
#include "btstack_tlv.h"
#include "hci_dump.h"

/* port_main.c */
extern struct PortInfo port_info;            /* live info, written on the BT task only */
void  port_set_state(UBYTE state);            /* updates info, notifies listeners */
void  port_notify(UBYTE what, ULONG value);   /* calls every PortListener */
void  port_fatal(const char *file, UWORD line); /* never returns */

/* port_runloop.c */
const btstack_run_loop_t *port_runloop_instance(void);
BTErr port_runloop_open(void);
void  port_runloop_close(void);
void  port_runloop_execute(void);           /* the loop; returns on exit request */
void  port_runloop_degraded(void);          /* loop after a fatal assertion */
void  port_runloop_request_exit(void);      /* BT task */
void  port_runloop_wake(void);              /* any task / interrupt: Signal() */
void  port_delay_ms(ULONG ms);              /* blocking, BT task, <= 1000 ms */
struct Task *port_bt_task(void);

/* port_uart.c */
const btstack_uart_t *port_uart_instance(void);
ULONG port_uart_preflight(void);            /* highest accepted rate, 115200 minimum */
void  port_uart_force_baud(ULONG baud);     /* hunt: local rate only */
ULONG port_uart_baud(void);
ULONG port_uart_rx_wait_ms(ULONG now);      /* age of an incomplete multi-byte read, 0 if none */
void  port_uart_set_park(BOOL enable);      /* park at next close (shared line, healthy link) */
UWORD port_uart_take_bad_types(UBYTE *last); /* invalid H4 packet types since the last call */

/* port_control.c */
const btstack_control_t *port_control_instance(void);
void  port_control_note_working(void);      /* resets the failure budget */
void  port_control_clear_failure(void);

/* port_chipset.c */
const btstack_chipset_t *port_chipset_instance(void);
void  port_chipset_local_version(const UBYTE *event);  /* Command Complete of Read_Local_Version */
void  port_chipset_bd_addr(const UBYTE *event);        /* Command Complete of Read_BD_ADDR */
void  port_chipset_prepare_addr(void);                 /* port_init: seed -> candidate address */
void  port_chipset_set_path(const char *path);
void  port_chipset_step_down(void);                    /* lower the next main rate */
ULONG port_chipset_main_baud(void);

/* port_supervisor.c */
BTErr port_sup_init(void);
void  port_sup_shutdown(void);
void  port_sup_transport_opened(void);      /* from port_uart open */
void  port_sup_fault(UBYTE fault, UBYTE code);  /* deferred report to P3 */
void  port_sup_stop_requested(void);

/* port_tlv.c */
BTErr port_tlv_open(void);
void  port_tlv_close(void);
const btstack_tlv_t *port_tlv_instance(void);
void *port_tlv_context(void);

/* port_dump.c */
const hci_dump_t *port_dump_instance(void);
BTErr port_dump_snoop_open(const char *path);
void  port_dump_snoop_close(void);
void  port_dump_flush(void);
void  port_dump_set_mask(UBYTE mask);
ULONG port_dump_cmd_age_ms(ULONG now, UWORD *opcode); /* oldest outstanding command, 0 if none */
void  port_dump_cmd_reset(void);
```

### 5.2 `port_main.c`

Data: `struct PortInfo port_info;` `static struct PortListener *listeners;`
`static void (*fault_handler)(UBYTE, UBYTE);` `static jmp_buf fatal_jmp;`
`static volatile BOOL fatal;` `static char fw_path_setting[PORT_PATH_LEN];`
`static ULONG max_baud_setting;` `static UWORD realtime_nest;`
`static hci_transport_config_uart_t uart_config;` (lives for the whole run: BTstack keeps the pointer).

| Function | Behaviour |
|---|---|
| `BTErr port_init(void)` | 1. `FindTask(NULL)` must be a process (`ln_Type == NT_PROCESS`), else `BTERR_NOT_READY`. 2. Clear `port_info`; `sco_route_status = -1`; stack size from `tc_SPUpper - tc_SPLower`; paint the free stack below `SP - 512` with `0xB7B7B7B7` (high-water). 3. `port_runloop_open()` (timer.device, signals). 4. `btstack_memory_init()`; `btstack_run_loop_init(port_runloop_instance())`. 5. `hci_dump_init(port_dump_instance())`; `port_dump_set_mask(PORT_BTLOG_ERROR \| PORT_BTLOG_INFO)`. 6. `port_tlv_open()`; `btstack_tlv_set_instance(port_tlv_instance(), port_tlv_context())` (TLV ready before `core_init`, P3 §13). 7. `port_info.baud_preflight_max = port_uart_preflight()`. 8. `uart_config = { HCI_TRANSPORT_CONFIG_UART, 115200, <preflight max>, 1 /*flow*/, NULL, BTSTACK_UART_PARITY_OFF }`; `hci_init(hci_transport_h4_instance_for_uart(port_uart_instance()), &uart_config)`. 9. `hci_set_chipset(port_chipset_instance())`; `hci_set_control(port_control_instance())`. 10. `port_chipset_prepare_addr()` (and, before step 7, `port_chipset_reset()`: `step_down_cap` and the hunt rate of an earlier start are forgotten). 11. `port_sup_init()` (event handler, housekeeping timer). 12. state OFF. Any failure: undo the completed steps in reverse, return the error (`BTERR_NO_RESOURCES`, `BTERR_IO`, `BTERR_NOT_READY`). P2 does **not** call `hci_power_control`, `hci_set_link_key_db`, `le_device_db_tlv_configure`, `hci_set_hardware_error_callback` (P3 §13). |
| `void port_run(void)` | `if (setjmp(fatal_jmp)) { port_runloop_degraded(); return; }` then `btstack_run_loop_execute()` (= `port_runloop_execute`). Returns when the loop exits. |
| `void port_stop(void)` (any task) | Sets the stop flag, `port_runloop_wake()`. On the BT task the loop calls `port_sup_stop_requested()` (§6.6). Idempotent. |
| `void port_shutdown(void)` | Only after `port_run` returned (or if `port_run` never ran). If not FATAL: `hci_close()` (power already off; closes link-key DB). `port_sup_shutdown()`, `port_dump_snoop_close()`, `port_tlv_close()`, `btstack_run_loop_deinit()`, `port_runloop_close()`. Leaves the power line as P1/P3 left it. Idempotent. |
| `void port_get_info(struct PortInfo *info)` (any task) | `Forbid(); *info = port_info; Permit();` If called on the BT task, first refreshes `uptime_ms`, `stack_used_max` (scan of the painted area, bounded) and `snoop_bytes`. |
| `UBYTE port_get_state(void)` (any task) | Returns `port_info.state` (byte read, atomic). |
| `void port_set_state(UBYTE s)` | If different: store, `BT_LOG(INFO)`, `port_notify(PORT_NOTE_STATE, s)`. |
| `void port_notify(UBYTE what, ULONG v)` | Calls every listener's `notify` (list copied pointer-by-pointer so a listener may remove itself). |
| `void port_add_listener / port_remove_listener` | Singly linked list, no allocation. |
| `void port_set_fault_handler(fn)` | Stores the single handler (P3). |
| `void port_force_recovery(void)` | `port_sup_fault(PORT_FAULT_USER, 0)`. |
| `void port_clear_failure(void)` | `port_control_clear_failure()`; if state GAVEUP → OFF. |
| `void port_set_max_baud(ULONG b)` | Stores the cap (0 = none); used by `port_chipset` at the next bring-up. |
| `BTErr port_set_firmware_path(const char *p)` | `BTERR_BADARG` if longer than 107; stores; `port_chipset_set_path()`. |
| `void port_set_btstack_log(UBYTE mask)` | `port_dump_set_mask(mask)`. |
| `void port_snoop(BOOL on)` | On: `port_dump_snoop_open(port_info.snoop_path)` (default `T:BoingTooth.btsnoop`); errors are logged and leave `snoop_on = 0`. Off: `port_dump_snoop_close()`. |
| `BTErr port_set_snoop_path(const char *p)` | NULL → default; else length check; if snoop is on, the file is reopened at the new path. |
| `void port_set_realtime(BOOL on)` | Nesting counter; on 0→1 `hw_set_realtime(TRUE)`, on 1→0 `hw_set_realtime(FALSE)` (P1 requirement R1.9). |
| `BOOL port_is_bt_task(void)` (any task) | `FindTask(NULL) == port_bt_task()`. |
| `void btstack_assert_failed(const char *file, uint16_t line)` | BTstack's hook (`btstack_debug.h`, `ENABLE_BTSTACK_ASSERT`). Calls `port_fatal(file, line)`. Declared `BTSTACK_NORETURN`. |
| `void port_fatal(const char *file, UWORD line)` | `BT_LOG(ERROR, "BTstack assert %s:%u")`; `port_dump_flush()`; state FATAL, `last_fault = PORT_FAULT_ASSERT`; posts `BTEV_ERROR` (`BTERR_HARDWARE`, detail `PORT_FAULT_ASSERT`) with `dev_post_event()`; `hw_uart_close()`; `longjmp(fatal_jmp, 1)`. If called outside `port_run` (during `port_init`), it marks FATAL and returns to `port_init` through a second `jmp_buf` set there, which fails with `BTERR_HARDWARE`. |
| `static LONG port_cmd_snoop(struct IOBTReq *io)` | `BTCMD_SNOOP`: `io_Length` 0 = off, 1 = on; `io_Data` = optional NUL-terminated path (only with on). Applies, sets `io_Actual = port_info.snoop_on`, returns `DEV_DONE` with `BTERR_OK`, `BTERR_BADARG` (path too long) or `BTERR_IO` (file could not be opened). |
| `const struct DevHandler port_dev_handlers[]` | `{ { BTCMD_SNOOP, 0, port_cmd_snoop }, { 0, 0, NULL } }` (layout from P7's `dispatch.h`; not quick). |

### 5.3 `port_runloop.c` — run loop, time, signals

Data:
```c
static struct Task       *bt_task;
static ULONG              wake_sig;                 /* AllocSignal(-1) */
static struct MsgPort    *tmr_port, *dly_port;      /* CreateMsgPort() */
static struct timerequest *tmr_req, *dly_req;       /* CreateIORequest(), UNIT_MICROHZ */
static struct Device     *TimerBase;                /* for ReadEClock */
static BOOL               tmr_armed;
static ULONG              tmr_deadline;             /* ms */
static ULONG              eclock_freq;
static struct EClockVal   eclock_start;
static volatile UBYTE     exit_req, poll_req;
static btstack_linked_list_t foreign_callbacks;     /* filled by other tasks under Disable() */
static struct { ULONG mask; void (*handler)(ULONG); } sources[PORT_MAX_SIGNAL_SOURCES];
static UBYTE              n_sources;
```

`port_runloop_instance()` returns:

| `btstack_run_loop_t` field | Implementation |
|---|---|
| `init` | `btstack_run_loop_base_init()` (`btstack_run_loop.c:67`). |
| `add_data_source`, `remove_data_source`, `enable_data_source_callbacks`, `disable_data_source_callbacks` | `btstack_run_loop_base_*` (only `DATA_SOURCE_CALLBACK_POLL` has a meaning here; no file descriptors on AmigaOS). P2 itself adds no data source. |
| `set_timer(ts, ms)` | `ts->timeout = port_time_ms() + ms + 1` (same "+1" rule as `btstack_run_loop_embedded.c` so a timer never fires early). |
| `add_timer(ts)` | `btstack_run_loop_base_add_timer(ts)` (sorted insert, asserts on double add: `btstack_run_loop.c:93-120`), then `rl_rearm()`. |
| `remove_timer(ts)` | `btstack_run_loop_base_remove_timer(ts)` (no re-arm: an early wake-up is harmless). |
| `execute` | `port_runloop_execute()`. |
| `dump_timer` | `btstack_run_loop_base_dump_timer()`. |
| `get_time_ms` | `port_time_ms()`. |
| `poll_data_sources_from_irq` | `poll_req = 1; Signal(bt_task, 1 << wake_sig)` (legal from interrupts). |
| `execute_on_main_thread(reg)` | On the BT task: `btstack_run_loop_base_add_callback(reg)`. From another task: `Disable(); btstack_linked_list_add_tail(&foreign_callbacks, reg); Enable(); Signal(...)`. Not from interrupts (documented in `port.h` note). |
| `trigger_exit` | `exit_req = 1`. |

Functions:

| Function | Behaviour |
|---|---|
| `BTErr port_runloop_open(void)` | `bt_task = FindTask(NULL)`; `wake_sig = AllocSignal(-1)`; two message ports, two `timerequest`s, `OpenDevice(TIMERNAME, UNIT_MICROHZ, …)` twice (one for BTstack timers, one for `port_delay_ms`); `TimerBase = tmr_req->tr_node.io_Device`; `eclock_freq = ReadEClock(&eclock_start)`. Errors → `BTERR_NO_RESOURCES`. |
| `void port_runloop_close(void)` | If armed: `AbortIO` + `WaitIO`; close devices, delete requests/ports, `FreeSignal`. |
| `ULONG port_time_ms(void)` | `ReadEClock(&now)`; `ticks = (now.hi:lo) − (start.hi:lo)` as `unsigned long long`; returns `(ULONG)(ticks * 1000 / eclock_freq)`. Wraps after 49.7 days like every BTstack port; BTstack timers use `btstack_time_delta()` (wrap-safe, `btstack_util.c:211-213`). BT task only (`TimerBase` calls are reentrant, but kept on one task for simplicity). |
| `void port_delay_ms(ULONG ms)` | `dly_req` with `TR_ADDREQUEST`, `DoIO()`. Used only during power-on (≤ 250 ms), the post-minidriver pause (50 ms) and the park (≤ 100 ms). |
| `BTErr port_add_signal_source(ULONG mask, handler)` | `BTERR_BADARG` if mask is 0 or overlaps the wake/timer/hw signals or an existing source; `BTERR_NO_SPACE` if 8 are registered. |
| `void port_remove_signal_source(ULONG mask)` | Removes the entry with that mask (compacting the array). |
| `static void rl_rearm(void)` | `next = btstack_run_loop_base_get_time_until_timeout(now)` (`btstack_run_loop.c:148-159`). If `next < 0`: nothing. Else `deadline = now + next`; if not armed, or `deadline < tmr_deadline`: if armed `AbortIO`/`WaitIO`; `tr_time = { next/1000, (next%1000)*1000 }` (a 0 ms timeout becomes 1 µs); `SendIO`; `tmr_armed = TRUE; tmr_deadline = deadline`. |
| `void port_runloop_execute(void)` | The loop (pseudo-code below). |
| `void port_runloop_degraded(void)` | After FATAL: aborts the timer request, then loops `Wait(wake | sources)`, calls only the extra signal source handlers (P7 refuses requests in FATAL), returns on `exit_req`. |
| `void port_runloop_request_exit(void)` | `exit_req = 1` (BT task). |
| `void port_runloop_wake(void)` | `Signal(bt_task, 1L << wake_sig)`. |

```text
port_runloop_execute():
    sigs = 0
    loop:
        hw_service(sigs & hw_signals())                  // P1 completions -> port_uart callbacks
        for each source s: if (sigs & s.mask) s.handler(sigs & s.mask)
        if (sigs & timer_sig) { GetMsg(tmr_port); tmr_armed = FALSE;
                                late = now - tmr_deadline; update timer_late_max_ms }
        Disable(); move foreign_callbacks to base callback list; Enable()
        if (stop flag) port_sup_stop_requested()          // once
        poll_req = 0
        btstack_run_loop_base_process_timers(port_time_ms())
        btstack_run_loop_base_poll_data_sources()
        btstack_run_loop_base_execute_callbacks()
        if (exit_req) break
        rl_rearm()
        mask = hw_signals() | wake | timer | sources
        if (poll_req || foreign list non-empty) sigs = SetSignal(0, mask) & mask   // no sleep
        else sigs = Wait(mask)
```
`hw_service()` is called every iteration (with 0 when no hardware signal arrived) so P1 can do
opportunistic work; P1 makes its own signal fire when it needs servicing (polling cadence is P1's,
requirement R1.6).

### 5.4 `port_uart.c` — `btstack_uart_t` over P1

Data:
```c
static const btstack_uart_config_t *cfg;
static void (*block_received)(void), (*block_sent)(void);
static ULONG  baud_now;                  /* host UART */
static BOOL   is_open, park_enabled;
static UBYTE *rx_buf; static UWORD rx_len; static ULONG rx_since;   /* outstanding read */
static BOOL   tx_busy;
static BOOL   parking;                   /* callbacks routed to the park code */
static UBYTE  park_rx[8];
```

`port_uart_instance()` table (`btstack_uart.h` order):

| Field | Implementation |
|---|---|
| `init(config)` | Store `cfg`; `baud_now = cfg->baudrate`; `hw_uart_set_callbacks(pu_hw_sent, pu_hw_received)`. Returns 0. |
| `open()` | `hw_uart_open(baud_now)` (P1: 8N1, FIFO, RTS/CTS). On error: log, return −1 (BTstack emits `BTSTACK_EVENT_POWERON_FAILED`, `hci.c:6033-6039`). Else `is_open = TRUE`, clear rx/tx state, `port_sup_transport_opened()`, update `port_info.baud_current`, return 0. |
| `close()` | If `park_enabled && baud_now != 115200`: `pu_park()`. `hw_uart_close()` (no callbacks afterwards, R1.5). `is_open = FALSE`. Returns 0. |
| `set_block_received(fn)`, `set_block_sent(fn)` | Store. |
| `set_baudrate(b)` | Called by `hci.c` after the Command Complete of `0xFC18` (`hci.c:2766-2770`, `:2806-2811`) and when resetting to the init rate after the download (`hci.c:2190-2193`). `hw_uart_set_baud(b)`; on success `baud_now = b`, `port_info.baud_current = b`, `port_notify(PORT_NOTE_BAUD, b)`, return 0; on failure log, `port_sup_fault(PORT_FAULT_INIT_TIMEOUT, …)` is **not** raised here (the following command will time out and the step-down handles it), return −1. Preflight (§6.3) makes failure here practically impossible. |
| `set_parity(p)` | 0 for `BTSTACK_UART_PARITY_OFF`, −1 otherwise. |
| `set_flowcontrol(f)` | 0 if `f == 1`, −1 otherwise (RTS/CTS is always on). |
| `receive_block(buf, len)` | `rx_buf = buf; rx_len = len; rx_since = port_time_ms()`; `hw_uart_receive_block(buf, len)`. |
| `send_block(buf, len)` | `tx_busy = TRUE`; `port_info.tx_packets++` when `buf[0]` is an H4 packet type (the H4 layer always sends one whole packet per block); `hw_uart_send_block(buf, len)`. |
| `get_supported_sleep_modes()` | 0. |
| `set_sleep(mode)` | No-op (only `BTSTACK_UART_SLEEP_OFF` is ever requested without eHCILL). |
| `set_wakeup_handler(fn)` | Stored, never called. |
| H5 fields | NULL. |

| Function | Behaviour |
|---|---|
| `static void pu_hw_received(void)` | From `hw_service()` on the BT task. If `parking`: park code. Else `rx_len = 0`; if the completed block was an H4 packet-type byte: ACL, SCO or event → `port_info.rx_packets++`; any other value (a controller never sends it: H4 is out of step with the byte stream) → `bad_types++`, `bad_type_last = byte`; `block_received()` (H4 then calls `receive_block` again — P1 queues it; never recursion, §12.4). |
| `static void pu_hw_sent(void)` | If `parking`: park code. Else `tx_busy = FALSE`; `block_sent()`. |
| `ULONG port_uart_preflight(void)` | Before any power-on: `hw_uart_open(115200)`; for `r` in {3000000, 2000000, 1500000, 1000000, 921600, 460800, 230400}: if `hw_uart_set_baud(r) == BTERR_OK` remember the first (highest) one and stop; `hw_uart_set_baud(115200)`; `hw_uart_close()`. Returns the rate found (115200 if none). Requires R1.4. |
| `void port_uart_force_baud(ULONG b)` | Hunt only: `hw_uart_set_baud(b)`, `baud_now = b`. Does not notify listeners (the stack is not up). |
| `ULONG port_uart_rx_wait_ms(ULONG now)` | `rx_len > 1 ? now − rx_since : 0`. H4 asks for 1 byte while idle (packet type, `hci_transport_h4.c:185-189`); a pending read of more than 1 byte means the chip is in the middle of a packet. |
| `void port_uart_set_park(BOOL e)` | Set by the supervisor when the power line is shared and the link is healthy. |
| `UWORD port_uart_take_bad_types(UBYTE *last)` | Returns `bad_types` and the last bad value, and clears the count (also cleared at `open`). |
| `static void pu_park(void)` | Best effort, ≤ 100 ms, synchronous: `parking = TRUE`; if TX idle, send the prebuilt H4 command `01 18 FC 06 00 00 00 C2 01 00` (Broadcom Update_UART_Baud_Rate, 115200; same encoding as `chipset_set_baudrate_command`, `btstack_chipset_bcm.c:86-93`); pump `hw_service(Wait(hw_signals() | timer))` with a 100 ms `port_delay`-style timer until the send completed and a 7-byte reply arrived or the time ran out; then `hw_uart_set_baud(115200)`, `baud_now = 115200`, `parking = FALSE`. Failure is only logged; the baud hunt covers it at the next power-on. |

### 5.5 `port_control.c` — chip power (`btstack_control_t`)

Data: `static ULONG off_time; static BOOL off_known; static UBYTE failed_bringups;`

| Field / function | Behaviour |
|---|---|
| `init(config)` | Nothing. |
| `on()` | Called by `hci_power_control_on()` before the chipset init and transport open (`hci.c:6010-6025`). 1. If `failed_bringups >= 3`: state GAVEUP, log, return −1 (BTstack emits `BTSTACK_EVENT_POWERON_FAILED`; P3 reports the error). 2. `port_info.power_shared = hw_power_shared()`. 3. If not shared and the line was switched off less than 250 ms ago: `port_delay_ms(remaining)` (chip discharge; Linux uses 100–120 ms). 4. `hw_power(TRUE)`; error → return −1. 5. `port_delay_ms(120)` (power-on settle, research §4). 6. `port_info.bringups++`, `failed_bringups++` (cleared when WORKING is reached), state STARTING, `port_dump_cmd_reset()`. Return 0. |
| `off()` | `hw_power(FALSE)` (P1 ignores it on a shared line, STUDY §4.2). If not shared: `off_time = port_time_ms()`, `port_info.power_cycles++`. State OFF (or GAVEUP/FATAL unchanged). Return 0. |
| `sleep()`, `wake()` | Return 0 (never used: no `HCI_POWER_SLEEP` requests in BoingTooth). |
| `register_for_power_notifications` | Stores nothing (no notifications). |
| `void port_control_note_working(void)` | `failed_bringups = 0`. |
| `void port_control_clear_failure(void)` | `failed_bringups = 0`. |

### 5.6 `port_chipset.c` — Broadcom wrapper, firmware, BD_ADDR, baud cap

BTstack's Broadcom driver (`chipset/bcm/btstack_chipset_bcm.c`, non-`HAVE_POSIX_FILE_IO`
branch) streams an in-memory `.hcd` image: `chipset_init()` (`:238-251`) picks the custom image set
by `btstack_chipset_bcm_set_patchram()` (`:291-299`) or the linked-in `brcm_patchram_buf`;
`chipset_next_command()` (`:253-274`) sends `0xFC2E` (Download_Minidriver) first, then copies one
`opcode(2) len(1) params(len)` record per call. It cannot open files and cannot choose by chip.
P2 therefore wraps it:

```c
static btstack_chipset_t port_chipset = {
    "BCM-BoingTooth",
    pcs_init,                  /* our init */
    pcs_next_command,          /* our sequencing, delegates to the BCM driver */
    NULL, NULL                 /* filled at first use from btstack_chipset_bcm_instance():
                                  set_baudrate_command (0xFC18), set_bd_addr_command (0xFC01) */
};
const uint8_t brcm_patchram_buf[] = { 0 };   /* required by the non-POSIX branch (.h:58-60) */
const int     brcm_patch_ram_length = 0;     /* "no built-in image" */
const char    brcm_patch_version[] = "none";
```

Data:
```c
static UBYTE  *fw_buf; static ULONG fw_len;
static UBYTE   step;                /* PCS_READ_ADDR, PCS_W4_ADDR, PCS_LOAD, PCS_STREAM, PCS_DONE */
static BOOL    minidriver_sent, minidriver_waited;
static ULONG   fw_t0;
static UWORD   lmp_subver; static BOOL have_version;
static const struct ChipEntry *chip;
static UBYTE   seed_addr[6]; static UBYTE addr_kind;   /* candidate if the chip address is invalid */
static char    user_path[PORT_PATH_LEN];
static ULONG   step_down_cap;      /* 0 = none; cleared at each port_init by port_chipset_reset(), kept across the retries of one start */
```

Chip table (`lmp_subversion` → name, maximum UART rate):

| LMP subversion | Name (file stem) | Pi boards | Max baud | Status |
|---|---|---|---|---|
| `0x2209` | `BCM43430A1` | 3B, Zero W | 2000000 | chip id VERIFIED (btbcm.c); rate cap from Linux `bcm43430` data |
| `0x410C` | `BCM43430B0` | Zero 2 W | 2000000 | id VERIFIED; cap UNVERIFIED (same family) |
| `0x6119` | `BCM4345C0` | 3A+, 3B+, 4B, CM4 | 3000000 | id VERIFIED; > 3 Mbaud would need `0xFC45` (not used) |
| `0x6606` | `BCM4345C5` | Pi 400 | 3000000 | id VERIFIED |
| other | `BCM_xxxx` (hex subversion) | — | 921600 | unknown chip, conservative |

| Function | Behaviour |
|---|---|
| `static void pcs_init(const void *cfg)` | Called on every power-on (`hci.c:6022-6024`) and once by `hci_set_chipset`. Frees `fw_buf`; `step = PCS_READ_ADDR`; `minidriver_*` = FALSE; `have_version` kept FALSE until the event; `btstack_chipset_bcm_set_patchram(NULL, 0)`. Fills the two delegated function pointers from `btstack_chipset_bcm_instance()` on the first call. |
| `void port_chipset_local_version(const UBYTE *ev)` | From the supervisor's event handler for the Command Complete of `HCI_Read_Local_Version_Information` **during INITIALIZING and before the download** (the handler runs before `hci_run()` continues, `hci.c:5320-5339`). Stores HCI version/revision, LMP version/subversion, manufacturer into `port_info`; looks up `chip`; computes `main = min(port_info.baud_preflight_max, chip->max, current HWInfo.max_baud (P1 may have lowered it after the preflight: failed CTS probe), user cap, step_down_cap)`; if `main <= 115200` then `main = 0` (no baud change at all); writes it into `uart_config.baudrate_main` — BTstack reads it lazily (`hci_transport_uart_get_main_baud_rate`, `hci.c:1933-1937`) when it reaches `HCI_INIT_SEND_BAUD_CHANGE` right after Read_Local_Name (`hci.c:2079-2109`). `port_info.baud_main = main`. After the download (second version read, issued by the supervisor, §6.2) only the `fw_*` fields are updated. |
| `static btstack_chipset_result_t pcs_next_command(uint8_t *buf)` | Sequencer (§6.3). `PCS_READ_ADDR`: write `HCI_Read_BD_ADDR` (`09 10 00`), `step = PCS_W4_ADDR`, return `BTSTACK_CHIPSET_VALID_COMMAND`. `PCS_W4_ADDR` (address stored by `port_chipset_bd_addr`): decide the address (below); `step = PCS_LOAD`; fall through. `PCS_LOAD`: `pcs_load_firmware()`; on success `btstack_chipset_bcm_set_patchram(fw_buf, fw_len)`, call the BCM driver's `init(NULL)`, `step = PCS_STREAM`, state FIRMWARE, `fw_t0 = now`; on failure `step = PCS_DONE`, return `BTSTACK_CHIPSET_NO_INIT_SCRIPT` (BTstack then skips the BCM reset/delay branch, `hci.c:2182-2204`, and continues with Read_Local_Supported_Commands). `PCS_STREAM`: if the minidriver was sent and not waited yet: `port_delay_ms(50)` once (Linux `btbcm` waits 50 ms after `0xFC2E`); `r = bcm->next_command(buf)`; first VALID result is the minidriver (`2E FC 00`); count `fw_commands`; on `BTSTACK_CHIPSET_DONE`: `fw_time_ms = now − fw_t0`, `FreeVec(fw_buf)`, `btstack_chipset_bcm_set_patchram(NULL,0)`, state CONFIG, `port_notify(PORT_NOTE_FIRMWARE, PORT_FW_LOADED)`, `step = PCS_DONE`; return `r` (BTstack then restores 115200, waits 300 ms and sends HCI_Reset, `hci.c:2182-2203`, `:1980-1983`). `PCS_DONE`: return `BTSTACK_CHIPSET_DONE`. |
| `void port_chipset_bd_addr(const UBYTE *ev)` | Command Complete of `HCI_Read_BD_ADDR`. If `step == PCS_W4_ADDR`: store into `port_info.chip_bd_addr` (`reverse_bd_addr` from the little-endian event bytes). Later (BTstack's own read in `HCI_INIT_READ_BD_ADDR`, after the possible `0xFC01`): store into `port_info.bd_addr`; if it is still invalid → `BT_LOG(ERROR)`. |
| `static void pcs_decide_addr(void)` | If `pcs_addr_invalid(chip_bd_addr)`: `hci_set_bd_addr(candidate)`, `addr_source = SEED` or `STORED` (BTstack then sends `0xFC01` in `HCI_INIT_SET_BD_ADDR`, after the download, `hci.c:2060-2065`, `:2789-2800`). Else `addr_source = CHIP`. `hci_set_bd_addr` is sticky in BTstack (`custom_bd_addr_set`), which is consistent: the decision is the same at every bring-up. |
| `static BOOL pcs_addr_invalid(const UBYTE a[6])` | TRUE if all six bytes are equal (covers `00…00`, `AA:AA:AA:AA:AA:AA` of BCM43430A1, `FF…FF`), or `a` matches a Broadcom default pattern: first byte `0x43` with last two bytes `1F:AC` or `00:00` (`43:45:C0:00:1F:AC`, `43:43:A0:12:1F:AC`, `43:30:B1:00:00:00` …), or `20:70:02:A0:00`-style `00:20:70:02:A0:00`. (Linux btbcm keeps such a list; only `AA:…` is VERIFIED in our research — F5 logs the 3A+ value.) |
| `void port_chipset_prepare_addr(void)` | At `port_init`. `hw_get_bdaddr_seed(seed)` OK and seed not all-equal: candidate = `seed[0..2]`, `seed[3..5] ^ 0xAA` (the Raspberry Pi OS `btuart` convention of XOR-ing the low half with `0xAA`, so the BT address differs from the Wi-Fi/Ethernet MAC), `addr_kind = SEED`. Else: TLV tag `BTSTACK_TAG32('b','2','A','D')` if present (6 bytes); else generate 6 random bytes (E-clock low bits mixed over 64 `ReadEClock` calls with a 32-bit xorshift), force `a[0] &= 0xFC` (not multicast-like, not reserved-looking), store the tag, `addr_kind = STORED`. |
| `static BTErr pcs_load_firmware(void)` | Path order: (1) `user_path` if set; (2) `DEVS:Firmware/BoingTooth/<name>.hcd`; (3) the lexically greatest file in that directory whose name starts with `<name>` and ends with `.hcd` (case-insensitive, `Strnicmp`, `ExAll` or `Examine/ExNext`), as BTstack's POSIX lookup does for vendor-versioned names; (4) `DEVS:Firmware/BoingTooth/BCM_xxxx.hcd`. While searching `pr_WindowPtr = (APTR)-1` (no "insert volume" requesters), restored after. Open with `Lock`/`Examine` for the size, reject 0 or > 262144 bytes, `AllocVec(size, MEMF_ANY)`, `Read` fully, `pcs_validate()`. Sets `port_info.fw_status`, `fw_path`, `fw_size`. Missing → `PORT_FW_MISSING` (warning in the log and in `INFO`, controller still works with ROM firmware, which on these chips usually lacks fixes); bad → `PORT_FW_INVALID`; DOS error → `PORT_FW_IOERR`. |
| `static BOOL pcs_validate(const UBYTE *p, ULONG n)` | Walk records `opcode(LE16) len(1) params(len)`: each record must fit exactly (the BCM driver copies `3 + p[off+2]` bytes without bounds check, `btstack_chipset_bcm.c:270-272`), every opcode must be vendor (`OGF 0x3F`, i.e. `0xFCxx`), at least one `0xFC4C` (Write_RAM) and the last record `0xFC4E` (Launch_RAM). Counts the records into `fw_commands`. |
| `void port_chipset_set_path(const char *p)` | Copies into `user_path`. |
| `void port_chipset_step_down(void)` | After a failed bring-up that had switched baud (§6.5): `step_down_cap` = next lower rate in {3000000, 2000000, 1500000, 1000000, 921600, 460800} below the last `baud_main`; below 460800 → 115200 (no baud change). Reset to 0 (no cap) when WORKING is reached with the current cap? No: kept for the whole session, so a marginal rate is not retried (logged). |
| `ULONG port_chipset_main_baud(void)` | Last chosen main rate (hunt order uses it). |

### 5.7 `port_supervisor.c` — events, bring-up supervision, watchdogs

Data:
```c
static btstack_packet_callback_registration_t hci_cb;
static btstack_timer_source_t house;          /* 100 ms housekeeping */
static btstack_timer_source_t fault_tmr;      /* 0 ms: report faults outside BTstack call chains */
static UBYTE  pending_fault, pending_code;
static ULONG  t_poweron, t_first_event, t_last_event;
static BOOL   got_event, hunting, stopping, version_pending, fw_version_read;
static UBYTE  hunt_index; static ULONG hunt_t;
static ULONG  stop_t, snoop_flush_t;
```

| Function | Behaviour |
|---|---|
| `BTErr port_sup_init(void)` | `hci_cb.callback = sup_event_handler; hci_add_event_handler(&hci_cb)`; start `house` (100 ms, re-added every time). |
| `void port_sup_shutdown(void)` | `btstack_run_loop_remove_timer(&house)`, `(&fault_tmr)`. (BTstack has no `hci_remove_event_handler` for this list; `hci_close()` drops the stack.) |
| `void port_sup_transport_opened(void)` | `t_poweron = now; got_event = FALSE; hunting = FALSE; hunt_index = 0; version_pending = FALSE; fw_version_read = FALSE`; `port_uart_set_park(FALSE)`. |
| `static void sup_event_handler(uint8_t type, uint16_t ch, uint8_t *p, uint16_t size)` | Only `HCI_EVENT_PACKET`. Command Complete, Command Status and Hardware Error set `got_event` (an answer of the controller); other events do not, since a misframed byte stream can yield well-formed events that must not stop the baud hunt (issue #3). Cases: **`HCI_EVENT_COMMAND_COMPLETE`** — opcode `HCI_OPCODE_HCI_RESET` during a hunt: hunt succeeded at the current rate (log, `hunting = FALSE`); `HCI_OPCODE_HCI_READ_LOCAL_VERSION_INFORMATION`: if `!fw_version_read && state <= STARTING` → `port_chipset_local_version(p)`, else store `fw_*` fields; `HCI_OPCODE_HCI_READ_BD_ADDR` → `port_chipset_bd_addr(p)`; opcode `0xFC1C` → `port_info.sco_route_status = status`; opcode `0xFC18` with status ≠ 0 → log (the next command will fail and the watchdog acts). **`HCI_EVENT_HARDWARE_ERROR`** → `port_info.hw_errors++`, `last_fault = HW_ERROR`, code (P3's callback does the recovery). **`BTSTACK_EVENT_STATE`** → `HCI_STATE_WORKING`: state WORKING, `bringup_ms = now − t_poweron`, `port_control_note_working()`, `port_uart_set_park(port_info.power_shared)`, `version_pending = TRUE` (post-firmware version read in housekeeping, §6.2); `HCI_STATE_HALTING`: state HALTING; `HCI_STATE_OFF`: state OFF unless GAVEUP/FATAL; if `stopping` → `port_runloop_request_exit()`. **`BTSTACK_EVENT_POWERON_FAILED`** → log; if `stopping` exit. |
| `static void sup_house(btstack_timer_source_t *t)` | Every 100 ms (§6.4–§6.6): init timeout, baud hunt, command watchdog, RX-stall watchdog, post-firmware version read (`hci_can_send_command_packet_now()` → `hci_send_cmd(&hci_read_local_version_information)`, `fw_version_read = TRUE`), stop timeout, snoop flush every 1 s, stack high-water every 10 s. Re-adds itself. |
| `void port_sup_fault(UBYTE f, UBYTE code)` | Records `last_fault`, `faults++`; if a fault is already pending or the state is OFF/HALTING/GAVEUP/FATAL, ignores it; else `pending_* = …`, arms `fault_tmr` at 0 ms (so the handler never runs inside a BTstack call chain). |
| `static void sup_fault_fire(btstack_timer_source_t *t)` | If a fault handler is set (P3): `handler(f, code)` — P3 runs its RECOVERING path (`hci_power_control(OFF)` then ON). If none: `hci_power_control(HCI_POWER_OFF)` and, at OFF, `hci_power_control(HCI_POWER_ON)` after 250 ms (fallback so P2 is testable alone, F5 P2-T1). If the fault happened during bring-up after a baud change (`baud_current != 115200` or `baud_main != 0` and state ≥ STARTING): `port_chipset_step_down()` first. |
| `void port_sup_stop_requested(void)` | `stopping = TRUE; stop_t = now`. If HCI state is OFF → `port_runloop_request_exit()`; else `hci_power_control(HCI_POWER_OFF)` (normally P3's `core_shutdown` already did it) and wait for OFF; the housekeeping timer forces the exit after 3 s. |

### 5.8 `port_tlv.c` — TLV store on `ENV:`/`ENVARC:`

File format (identical to BTstack's `platform/posix/btstack_tlv_posix.c`, so files can be inspected
with the same tools): 8-byte header `"BTstack"` + status byte 0; then records `tag (BE32)`,
`len (BE32)`, `value[len]`; `len == 0` marks a deletion; a later record for the same tag replaces an
earlier one; `len > 2048` = corrupt (stop reading).

Data:
```c
struct TlvEntry { struct TlvEntry *next; ULONG tag; ULONG len; UBYTE value[]; };
static struct TlvEntry *entries;
static APTR pool;                                  /* CreatePool(MEMF_ANY, 2048, 256) */
static const char *const path_env    = "ENV:BoingTooth/btstack.tlv";
static const char *const path_envarc = "ENVARC:BoingTooth/btstack.tlv";
```

| Function | Behaviour |
|---|---|
| `BTErr port_tlv_open(void)` | `CreatePool`; ensure directories `ENV:BoingTooth` and `ENVARC:BoingTooth` (`Lock`, else `CreateDir`/`UnLock`); load the first **complete** file of `ENV:`, `ENVARC:`, then the `.new`/`.bak` leftovers of an interrupted save (§ below). A damaged file is not taken at once: its entries are dropped before the next file is parsed (no mixed entries); only if no file is complete is the damaged one with most entries (first in order on a tie) parsed again and used, so pairing keys survive. If the loaded copy came from anywhere but `ENV:` or had deletions/duplicates/corruption, save once (compaction, copy to `ENV:`). `pr_WindowPtr = -1` during DOS calls. No file at all is fine (empty store). Only a pool failure is an error (`BTERR_NO_RESOURCES`). Updates `tlv_entries`, `tlv_bytes`. |
| `void port_tlv_close(void)` | Nothing to flush (every change is written immediately); `DeletePool`. |
| `get_tag(ctx, tag, buf, size)` | Finds the entry; `buf == NULL` → returns `len`; else copies `min(size, len)` and returns that count (same contract as BTstack POSIX, `btstack_tlv_posix.c` get_tag). 0 if absent. |
| `store_tag(ctx, tag, data, size)` | `size > 2048` → returns −1 (BTstack asserts in POSIX; we refuse and log). Replaces/creates the entry in the pool, then `tlv_save()`. Returns 0 even if the files could not be written (data is kept in RAM; `tlv_error` and the log say why). |
| `delete_tag(ctx, tag)` | Removes the entry, `tlv_save()`. |
| `static void tlv_save(void)` | `ENV:` is rewritten **in place** (`MODE_NEWFILE` on the file itself): on AmigaOS 3.2 `RAM:ENV` is a link to `ENVARC:` and a `Rename` onto a name just deleted fails with `ERROR_OBJECT_EXISTS`. `ENVARC:` (the copy that survives a reboot) keeps the safe write: write the whole compacted store to `<file>.new` (`MODE_NEWFILE`, one `Write` of a buffer built in a stack-free static 8 KB block, several writes if larger), `Close`; `DeleteFile(<file>.bak)`; `Rename(<file>, <file>.bak)` (ignore "not found"); `Rename(<file>.new, <file>)`; `DeleteFile(<file>.bak)`. AmigaDOS `Rename` does not overwrite, hence the `.bak` step. On load, a missing main file with an existing `.bak` or `.new` is recovered (prefer `.new` if it parses completely). |

Tags in the store: BTstack's `'BTL'+n` (link keys, `btstack_link_key_db_tlv.c:70-75`),
`'BTD'+n` (LE device DB, `le_device_db_tlv.c:104-110`), `'SMER'`, `'SMIR'` (`sm.c`), ATT server CCC
and GATT client hashes; BoingTooth's own tags use a lowercase first byte `'b'` and the package
digit as second byte (`'b','2','A','D'` = stored random BD_ADDR). P3 stores device records in its
own file (P3 contract issue 4), not in the TLV.

### 5.9 `port_dump.c` — `hci_dump_t`, logs, btsnoop, command watchdog

```c
static const hci_dump_t port_dump = { pd_reset, pd_log_packet, pd_log_message };
static BPTR   snoop_fh; static UBYTE *snoop_buf;  /* 16 KB AllocVec while on */
static ULONG  snoop_fill, snoop_bytes, snoop_limit = 4 * 1024 * 1024;
static char   msg[HCI_DUMP_MAX_MESSAGE_LEN];       /* 256, static: not on the stack */
static UWORD  cmd_opcode; static ULONG cmd_time; static BOOL cmd_out;
static UBYTE  mask;
static ULONG  rl_window_start, rl_count;           /* rate limiter: 64 lines / 100 ms */
```

| Function | Behaviour |
|---|---|
| `pd_reset()` | Not used (`hci_dump_set_max_packets` is never called); truncates like the size limit below. |
| `pd_log_packet(type, in, p, len)` | Called by BTstack for every HCI packet in and out (`hci.c:1010,1139,5506,6644,8797`). **Watchdog:** outgoing `HCI_COMMAND_DATA_PACKET` with opcode ≠ `0x0C35` → `cmd_opcode`, `cmd_time = now`, `cmd_out = TRUE`; incoming `HCI_EVENT_COMMAND_COMPLETE`/`HCI_EVENT_COMMAND_STATUS` → `cmd_out = FALSE`. **Snoop:** if on: header from BTstack's `hci_dump_setup_header_btsnoop()` (`hci_dump.c:221-253`) with timestamp µs = `0x00DCDDB30F2F8000 + (secs_since_1970 × 10⁶ + µs)`, where `secs_since_1970 = GetSysTime().tv_secs + 252460800` (AmigaOS epoch 1978-01-01); append header + packet to `snoop_buf`; write out when more than 16 KB − 1 KB is used. When `snoop_bytes > snoop_limit`: close, reopen `MODE_NEWFILE`, rewrite the file header (log note "snoop file wrapped"). |
| `pd_log_message(level, fmt, va)` | `if (!(mask & bit(level))) return;` (`HCI_DUMP_LOG_LEVEL_PRINT` counts as INFO); rate limiter (excess → `log_dropped++`); `vsnprintf(msg, 256, fmt, va)`; `log_write(map(level), "BTS", msg)` (P7 R7.x); if snoop on, also as a `LOG_MESSAGE_PACKET` record (Wireshark shows it as a system note), as BTstack's POSIX back end does. |
| `BTErr port_dump_snoop_open(const char *path)` | `AllocVec(16 KB)`, `Open(path, MODE_NEWFILE)`, write the 16-byte file header `"btsnoop\0", version 1, datalink 2001` (same bytes as `hci_dump_posix_fs.c:186-194`). Errors → `BTERR_IO`/`BTERR_NO_RESOURCES`. |
| `void port_dump_snoop_close(void)` | Flush, `Close`, `FreeVec`. |
| `void port_dump_flush(void)` | Writes the buffer out (also from `port_fatal`). |
| `void port_dump_set_mask(UBYTE m)` | `mask = m`; also `hci_dump_enable_log_level(HCI_DUMP_LOG_LEVEL_INFO, m & INFO)` / `ERROR` so BTstack skips disabled calls early (`hci_dump.c:79-91`). |
| `ULONG port_dump_cmd_age_ms(ULONG now, UWORD *op)` | `cmd_out ? now − cmd_time : 0`. |
| `void port_dump_cmd_reset(void)` | `cmd_out = FALSE` (at power-on/off). |

---

## 6. State machines

### 6.1 Port state

```
            P3: hci_power_control(ON)            first pcs_next_command → .hcd found
 OFF ───────────── control.on() ──▶ STARTING ─────────────────────────────▶ FIRMWARE
  ▲  ▲                               │  (no .hcd: NO_INIT_SCRIPT)               │ BCM DONE
  │  │                               └──────────────────▶ CONFIG ◀───────────────┘
  │  │                                                      │ BTSTACK_EVENT_STATE WORKING
  │  │  HCI_STATE_OFF                                       ▼
  │  └──────────── HALTING ◀── hci_power_control(OFF) ── WORKING
  │                   ▲        (P3 user off, P3 recovery, stop)
  │                   └── fault during STARTING/FIRMWARE/CONFIG (P3 powers off)
  │
  └── port_clear_failure() ── GAVEUP ◀── control.on() with 3 failed bring-ups in a row
  any ── btstack_assert ──▶ FATAL (terminal until unload)
```

### 6.2 Bring-up sequence (who does what)

BTstack's `hci.c` drives the HCI sequence; P2 hooks in at the marked points. Substates from
`hci.h:861-1010`.

| # | Step | Actor | Code |
|---|---|---|---|
| 1 | `hci_power_control(ON)` | P3 | — |
| 2 | `control.on()`: budget check, `hw_power(TRUE)`, wait 120 ms | P2 `port_control.c` | `hci.c:6010-6020` |
| 3 | `chipset.init()` → `pcs_init` | P2 | `hci.c:6022-6024` |
| 4 | transport init/open → `port_uart` open at 115200 (`hw_uart_open`) | BTstack H4 → P2 | `hci_transport_h4.c:461-505` |
| 5 | `HCI_Reset`, resent every 200 ms until Command Complete | BTstack | `hci.c:2018-2026`, `:1943-1948` |
| 5a | no Command Complete / Command Status / Hardware Error within 1000 ms → **baud hunt** (§6.4) | P2 supervisor | — |
| 6 | `HCI_Read_Local_Version` → P2 picks chip, main rate, writes `baudrate_main` | BTstack / P2 | `hci.c:2027-2030`, `:3256-3271` |
| 7 | `HCI_Read_Local_Name` | BTstack | `hci.c:2067-2077` |
| 8 | `0xFC18` (main rate) at 115200; Command Complete; host UART → main | BTstack + `port_uart.set_baudrate` | `hci.c:2079-2109`, `:2762-2771` |
| 9 | Custom init: `pcs_next_command` → `HCI_Read_BD_ADDR` (ROM address) | P2 | `hci.c:2111-2178` |
| 10 | Address decision (`hci_set_bd_addr` if invalid); `.hcd` lookup and load | P2 | — |
| 11 | `0xFC2E` minidriver, 50 ms pause, every `.hcd` record (Write_RAM …, Launch_RAM) at main rate | BCM driver via P2 | `btstack_chipset_bcm.c:253-274` |
| 12 | DONE → host UART 115200, 300 ms delay, `HCI_Reset` | BTstack | `hci.c:2182-2203`, `:1980-1983` |
| 13 | `HCI_Read_Local_Supported_Commands` | BTstack | `hci.c:2207-2210` |
| 14 | `0xFC18` again (main rate), host UART → main | BTstack | `hci.c:2052-2058`, `:2806-2816` |
| 15 | `0xFC01` Set BD_ADDR (if chosen in step 10) | BTstack + BCM driver | `hci.c:2060-2065`, `btstack_chipset_bcm.c:96-101` |
| 16 | Read BD_ADDR, buffer sizes, features, event masks, SSP, SC, … | BTstack | `hci.c:2211-2300` |
| 17 | `Write_Synchronous_Flow_Control_Enable`, `Write_Default_Erroneous_Data_Reporting`, **`0xFC1C` route SCO over HCI** | BTstack (`ENABLE_SCO_OVER_HCI`, Broadcom) | `hci.c:2306-2340` |
| 18 | LE buffer size, LE host supported, LE event mask, data length, white list size | BTstack | `hci.h:953-973` |
| 19 | `HCI_STATE_WORKING` → P2: state WORKING, budget reset, park enabled if shared; then P2 reads the post-firmware version once | BTstack / P2 | — |
| 20 | P3 `core_on_working` (scan modes, reconnects) | P3 | — |

Without a `.hcd`: steps 11–12 and 14 are skipped by BTstack (`NO_INIT_SCRIPT`); the rate stays the
main rate from step 8.

### 6.3 Firmware download sub-machine (`pcs_next_command`)

```
PCS_READ_ADDR ─(return Read_BD_ADDR, VALID)─▶ PCS_W4_ADDR
PCS_W4_ADDR ─(next call: address known)─▶ decide addr ─▶ PCS_LOAD
PCS_LOAD ─ file OK ─▶ set_patchram, bcm.init ─▶ PCS_STREAM
         └ missing/invalid/IO error ─▶ PCS_DONE, return NO_INIT_SCRIPT
PCS_STREAM ─ bcm.next_command: VALID (minidriver, then records) ─▶ PCS_STREAM
           └ DONE ─▶ free buffer ─▶ PCS_DONE, return DONE
PCS_DONE ─▶ return DONE
```
`pcs_init` resets to `PCS_READ_ADDR` at every power-on, so recovery repeats the whole sequence
(firmware is downloaded again; on a shared line the chip may already run patched firmware — the
download is repeated anyway, as Linux does after a controller reset; F5 P2-T10).

### 6.4 Baud hunt (chip silent at 115200)

Why: on a shared power line (3A+) the chip is never switched off; after an unclean stop or a fault
it can still run at the old main rate. HCI_Reset at 115200 is then garbage to it.

```
transport opened ──1000 ms without an answer (Command Complete/Status, Hardware Error)──▶ HUNT(i = 0)
HUNT(i): port_uart_force_baud(list[i]); hunt_t = now; BTstack keeps resending HCI_Reset (200 ms)
   ├─ Command Complete (any) ──▶ hunting = FALSE; bring-up continues at list[i]
   │      (BTstack then sends Read_Local_Version, Read_Local_Name and, if a main rate is set,
   │       0xFC18 at this rate; after the download it switches to 115200 as usual)
   └─ 600 ms without event ──▶ i+1; after the last rate: fault PORT_FAULT_NO_REPLY
list = { last main rate, 3000000, 2000000, 1500000, 1000000, 921600, 460800, 230400, 115200 }
       (duplicates skipped; only rates ≤ preflight maximum)
```
When the rate changes the H4 receiver may be inside a garbage packet; the hunt therefore also
closes and reopens the UART driver through BTstack's transport (`hci_transport->close/open` would
reset `hci_transport_h4`'s state machine, `hci_transport_h4.c:490-516`) — implemented as
`hw_uart_close()` + `hw_uart_open(rate)` inside `port_uart_force_baud` followed by a fresh 1-byte
read request re-issued from the H4 layer: P2 calls the transport's `close()` and `open()` (the H4
instance pointer saved at `port_init`), which leaves `hci.c` untouched and resets
`h4_state/read_pos/bytes_to_read`.

### 6.5 Fault detection and recovery

| Detector (P2) | Condition | Report |
|---|---|---|
| Init timeout | state STARTING/FIRMWARE/CONFIG for > 20 s since power-on (download at 115200 of ~60 KB takes ≈ 6 s + round trips) | `PORT_FAULT_INIT_TIMEOUT`, code = state |
| No reply | baud hunt exhausted | `PORT_FAULT_NO_REPLY` |
| Command watchdog | a command without Complete/Status for > 2 s (WORKING) or > 5 s (bring-up); `HCI_Reset` in substate W4_SEND_RESET excluded (BTstack resends it) | `PORT_FAULT_CMD_TIMEOUT`, code = OGF |
| RX stall | `port_uart_rx_wait_ms() > 500` (a multi-byte read pending: chip stopped mid-packet, or desync) | first time: H4 resync (transport close/open, `rx_resyncs++`); second time within 10 s: `PORT_FAULT_RX_DESYNC` |
| Bad H4 type | `port_uart_take_bad_types() != 0`: a packet-type byte the controller never sends. Stray bytes at open can make H4 read every HCI_Reset answer one byte late; BTstack's resend every 200 ms keeps it there, below the 500 ms stall limit (issue #3) | bring-up (`HCI_STATE_INITIALIZING`): H4 resync, at most one per 250 ms, no fault (the init timeout bounds it); WORKING: as RX stall |
| HCI Hardware Error | event 0x10 | counted only; P3's callback (`hci_set_hardware_error_callback`, P3 issue 6) recovers |
| UART open failure | `hw_uart_open` error | BTstack emits `POWERON_FAILED`; counted as a failed bring-up |
| User | `port_force_recovery()` | `PORT_FAULT_USER` |

Recovery path (P3 executes, P2 shapes it):
```
fault ─▶ port_sup_fault (deferred 0 ms) ─▶ P3 fault handler ─▶ hci_power_control(OFF)
   ─▶ HALTING (BTstack 1 s watchdog if the controller is dead, hci.c:6157-6160) ─▶ uart.close()
        [shared line & link healthy: park chip at 115200] ─▶ control.off()
        [non-shared: power line low, off_time noted] ─▶ HCI_STATE_OFF
   ─▶ P3 hci_power_control(ON) ─▶ control.on(): budget? wait remaining 250 ms (non-shared) ─▶ bring-up
        (main rate lowered by port_chipset_step_down() if the fault hit after a baud change)
three bring-ups in a row without WORKING ─▶ control.on() returns −1 ─▶ GAVEUP (P3 reports
POWERON_FAILED); port_clear_failure() (P3, before a user BTCMD_POWER on) re-arms the budget.
```
On a shared line P2 never cuts power: recovery relies on the controller accepting HCI_Reset
(possibly after a hunt). If it does not, GAVEUP — the user must reboot (or `WiFiPi.device` re-powers
the chip). This follows STUDY §4.2.

### 6.6 Stop

```
P7: core_shutdown() (P3 powers off) … port_stop() (any task)
 ─▶ loop: port_sup_stop_requested(): HCI OFF? ─yes─▶ exit
                                     └no─▶ hci_power_control(OFF), wait for HCI_STATE_OFF (≤ 3 s)
 ─▶ port_run() returns ─▶ P7 shutdowns ─▶ port_shutdown()
```
The park (shared line) happens in `uart.close()` during the power-off, so the next `START` finds the
chip at 115200 without a hunt.

### 6.7 Fatal assertion

`btstack_assert_failed` → `port_fatal` → log + snoop flush + `BTEV_ERROR` + `hw_uart_close` →
`longjmp` to `port_run` → `port_runloop_degraded()` (serves only P7's/P4's signal sources; P7's
dispatcher refuses every command except `GETINFO`/`LOGREAD`/`SNOOP` off with `BTERR_HARDWARE`) →
`port_stop` ends it → `port_shutdown` skips `hci_close()`. The BTstack state is not touched again.

---

## 7. Timing

| What | Value | Source |
|---|---|---|
| Power-on settle after `hw_power(TRUE)` | 120 ms (blocking) | Linux `hci_bcm` 100–120 ms |
| Minimum power-off time (non-shared) | 250 ms | margin over Linux 100–120 ms |
| HCI_Reset resend | 200 ms | `hci.c:117-118` |
| Silence before hunting | 1000 ms (5 resets) | P2 |
| Per hunt rate | 600 ms (3 resets) | P2 |
| Pause after `0xFC2E` | 50 ms (blocking, once) | Linux `btbcm` |
| Pause after the last `.hcd` record | 300 ms (BTstack) | `hci.c:2195` |
| Init timeout | 20 s | P2 |
| Command watchdog | 2 s WORKING, 5 s bring-up | P2 |
| RX stall | 500 ms | P2 |
| Halting watchdog | 1 s | `hci.c:6157-6160` |
| Stop timeout | 3 s | P2 |
| Park | ≤ 100 ms | P2 |
| Housekeeping | 100 ms | P2 |
| Snoop flush | 1 s or buffer ≥ 15 KB | P2 |
| Timer resolution / accuracy | 1 ms counter; timer.device MICROHZ, measured lateness in INFO | P6 R2.5 (≤ 2 ms) |
| Failure budget | 3 bring-ups in a row | P2 |

---

## 8. Error handling

| Situation | Handling | Visible as |
|---|---|---|
| BT task not a process | `port_init` → `BTERR_NOT_READY` | device open fails (P7) |
| timer.device / signals / pool unavailable | `BTERR_NO_RESOURCES` | device open fails |
| No `.hcd` | Continue with ROM firmware | `INFO`: firmware MISSING; log WARN; `PORT_NOTE_FIRMWARE` |
| Bad `.hcd` | Reject before sending anything | `INFO`: INVALID |
| DOS error on `.hcd` | As missing | `INFO`: IOERR |
| Requested baud not reachable | Preflight caps it; step-down after failures | `INFO`: preflight max, main |
| Chip silent | Hunt, then fault, recovery, GAVEUP | log, `INFO` counters, P3 `BTEV_ERROR` |
| Command timeout / RX stall | Fault → P3 recovery | log, counters |
| Hardware Error event | P3 recovers; P2 counts | counters |
| Invalid chip BD_ADDR | Seed-derived (or stored random) address | `INFO`: addr source |
| TLV write failure | Keep in RAM, log, `tlv_error` | log ERROR; pairings lost at reboot |
| TLV store > 2048 bytes | Refused (−1) | log ERROR |
| Snoop open/write failure | Snoop off | `BTCMD_SNOOP` → `BTERR_IO` |
| Log flood | Rate limit 64 lines/100 ms | `log_dropped` |
| BTstack assert | FATAL, degraded loop | `BTEV_ERROR`, `INFO` FATAL |
| `port_add_signal_source` misuse | `BTERR_BADARG` / `BTERR_NO_SPACE` | caller |

---

## 9. BTstack APIs used by P2

| File (`third_party/btstack/…`) | Used |
|---|---|
| `src/btstack_run_loop.h/.c` | `btstack_run_loop_t`, `btstack_run_loop_init/deinit/execute`, `btstack_run_loop_base_init/add_timer/remove_timer/process_timers/get_time_until_timeout/dump_timer/add_data_source/remove_data_source/enable_data_source_callbacks/disable_data_source_callbacks/poll_data_sources/add_callback/execute_callbacks`, `btstack_run_loop_set_timer/add_timer/remove_timer/set_timer_handler` |
| `src/btstack_uart.h` | `btstack_uart_t`, `btstack_uart_config_t`, parity/flow/sleep constants |
| `src/hci_transport_h4.h/.c` | `hci_transport_h4_instance_for_uart()`, the transport's `close/open` (hunt/resync) |
| `src/hci_transport.h` | `hci_transport_config_uart_t`, `HCI_TRANSPORT_CONFIG_UART` |
| `src/hci.h/.c` | `hci_init`, `hci_close`, `hci_set_chipset`, `hci_set_control`, `hci_set_bd_addr`, `hci_add_event_handler`, `hci_power_control` (fallback/stop only), `hci_get_state`, `hci_can_send_command_packet_now`, `hci_send_cmd` |
| `src/hci_cmd.h/.c` | `hci_read_local_version_information` |
| `src/btstack_event.h` | `hci_event_command_complete_get_command_opcode`, `btstack_event_state_get_state`, `hci_event_hardware_error_get_hardware_code` |
| `src/btstack_chipset.h`, `chipset/bcm/btstack_chipset_bcm.h/.c` | `btstack_chipset_t`, `btstack_chipset_bcm_instance`, `btstack_chipset_bcm_set_patchram`, `brcm_patchram_buf/brcm_patch_ram_length/brcm_patch_version` (defined by P2) |
| `src/btstack_control.h` | `btstack_control_t` |
| `src/btstack_tlv.h/.c` | `btstack_tlv_t`, `btstack_tlv_set_instance` |
| `src/hci_dump.h/.c` | `hci_dump_t`, `hci_dump_init`, `hci_dump_enable_log_level`, `hci_dump_setup_header_btsnoop`, `HCI_DUMP_LOG_LEVEL_*`, `LOG_MESSAGE_PACKET` |
| `src/btstack_debug.h` | `btstack_assert_failed` hook, `log_*` |
| `src/btstack_memory.h/.c` | `btstack_memory_init` |
| `src/btstack_util.h` | `reverse_bd_addr`, `bd_addr_to_str`, `little_endian_read_16`, `BTSTACK_TAG32` |
| `src/btstack_linked_list.h` | `btstack_linked_list_add_tail` (foreign callbacks) |

---

## 10. Build: BTstack files compiled

### 10.1 `boingtooth.device`

Include directories: `src/port` (first, for `btstack_config.h`), `third_party/btstack/src`,
`third_party/btstack/src/ble`, `third_party/btstack/src/classic`, `third_party/btstack/chipset/bcm`,
`third_party/btstack/3rd-party/micro-ecc`, `third_party/btstack/platform/embedded` (header
`btstack_run_loop_embedded.h` only, harmless).

| Group | Files (relative to `third_party/btstack/`) | Requested by |
|---|---|---|
| Core | `src/ad_parser.c`, `src/btstack_crypto.c`, `src/btstack_linked_list.c`, `src/btstack_memory.c`, `src/btstack_memory_pool.c`, `src/btstack_run_loop.c`, `src/btstack_tlv.c`, `src/btstack_util.c`, `src/btstack_ltv_builder.c` (referenced by `btstack_chipset_bcm.c`), `src/btstack_ring_buffer.c` (P5/P6 byte FIFOs) | P2 |
| HCI | `src/hci.c`, `src/hci_cmd.c`, `src/hci_event.c`, `src/hci_event_builder.c` (used by `gatt_client.c`), `src/hci_dump.c`, `src/hci_transport_h4.c`, `src/l2cap.c`, `src/l2cap_signaling.c` | P2 |
| Chipset | `chipset/bcm/btstack_chipset_bcm.c` | P2 |
| Crypto | `3rd-party/micro-ecc/uECC.c` | P2 (LE SC) |
| LE | `src/ble/att_db.c`, `src/ble/att_dispatch.c`, `src/ble/att_server.c`, `src/ble/gatt_client.c`, `src/ble/gatt_service_client.c`, `src/ble/le_device_db_tlv.c`, `src/ble/sm.c` | P3 |
| LE services | `src/ble/gatt-service/hids_host.c`, `src/ble/gatt-service/device_information_service_client.c` | P4 |
| HID | `src/classic/hid_host.c`, `src/btstack_hid_parser.c`, `src/btstack_hid.c` | P4 |
| Classic core | `src/classic/btstack_link_key_db_tlv.c`, `src/classic/sdp_client.c`, `src/classic/sdp_client_rfcomm.c`, `src/classic/sdp_server.c`, `src/classic/sdp_util.c`, `src/classic/rfcomm.c` | P3 |
| Serial | `src/classic/spp_server.c` | P5 |
| Audio (transport side) | `src/classic/a2dp.c`, `src/classic/a2dp_source.c`, `src/classic/avdtp.c`, `src/classic/avdtp_acceptor.c`, `src/classic/avdtp_initiator.c`, `src/classic/avdtp_source.c`, `src/classic/avdtp_util.c`, `src/classic/avrcp.c`, `src/classic/avrcp_target.c`, `src/classic/avrcp_controller.c` (P6 C1), `src/classic/hfp.c`, `src/classic/hfp_ag.c`, `src/classic/hfp_gsm_model.c` | P6 |

Not compiled: `src/btstack_run_loop_base.c` (deprecated stub), `platform/**`, `port/**`,
`att_db_util.c`, codec files (§10.2), everything under `src/mesh`, `src/le-audio`. The function-pointer
links from `a2dp.c`/`avdtp.c`/`avrcp.c`/`hfp.c` to sink/HF/browsing roles are callbacks (no symbol
references), checked with `grep` for this pin; F4's link is the final check.

Compiler flags (P7): `-m68040 -std=gnu99 -O2 -fomit-frame-pointer -nostdlib -fno-builtin-printf`;
**never** `-mshort`, `-fshort-enums`, `-malign-int` (§12.1–12.3).

### 10.2 `boingtooth.audio` (codec files; list owned by P6, checked here)

`src/classic/btstack_sbc_bluedroid.c`, `src/classic/btstack_sbc_encoder_bluedroid.c`,
`src/classic/btstack_sbc_plc.c`, `src/classic/btstack_cvsd_plc.c`, `src/classic/hfp_codec.c`,
`3rd-party/bluedroid/encoder/srce/{sbc_analysis,sbc_dct,sbc_dct_coeffs,sbc_enc_bit_alloc_mono,sbc_enc_bit_alloc_ste,sbc_enc_coeffs,sbc_encoder,sbc_packing}.c`,
`3rd-party/bluedroid/decoder/srce/{alloc,bitalloc-sbc,bitalloc,bitstream-decode,decoder-oina,decoder-private,decoder-sbc,dequant,framing-sbc,framing,oi_codec_version,synthesis-8-generated,synthesis-dct8,synthesis-sbc}.c`.

**Required extra define for the decoder: `-D__BIG_ENDIAN__=1`** (or `-DOI_CPU_TYPE=8`) for every
file that includes `oi_cpu_dep.h`. Without it `oi_cpu_dep.h:116-126` falls back to
`OI_LITTLE_ENDIAN_BYTE_ORDER`, and `decoder-private.c:237-246` unpacks the 4-per-word scale
factors and bit allocations in the wrong order: mSBC microphone audio would decode to noise.
GCC for m68k defines `__BYTE_ORDER__`, not `__BIG_ENDIAN__` (F4 confirms with
`m68k-amigaos-gcc -dM -E - </dev/null | grep -i endian`). See §15 (P6, P7).

---

## 11. Minimal C library needs (for P7's `src/common/libc_min.c`)

Checked with `grep` over every file of §10.1 for this pin.

| Function | Used by | Notes |
|---|---|---|
| `memcpy` | 116 call sites in BTstack + P2; also emitted by GCC for struct copies | standard semantics |
| `memset` | 30 + GCC struct init | |
| `memmove` | 4 (`l2cap.c`, `rfcomm.c`, …) | overlapping copies |
| `memcmp` | 9 | |
| `strlen` | 2 + P2 | |
| `vsnprintf` | `btstack_util.c:740,748,761` (`btstack_snprintf_*`, used by `hci.c`/`gatt_client.c`), P2 `pd_log_message` | must support `%d %u %x %X %c %s %p %%`, flags `-` and `0`, field width (`%02x`, `%04X`, `%-15s`, `%16s`, `%0008x`), length modifiers `h`, `hh`, `l` (all treated as 32-bit except `h`/`hh` truncation), returns the full length like C99; `PRIu32/PRIx32/PRIX32` expand to `lu/lx/lX` or `u/x/X` depending on the toolchain's `<inttypes.h>` — both must work |
| `snprintf` | P2 (paths, messages) | via `vsnprintf` |
| `setjmp`, `longjmp` | P2 `port_fatal` | 68k: save d2–d7, a2–a7, return address (and fp0–fp7 not needed: no FPU in the device) |
| GCC/libgcc helpers | `uECC.c` (`uint64_t` arithmetic), P2 `port_time_ms`, snoop timestamps | link `libgcc.a` (`-lgcc` after the objects) |

Not needed: `printf`/`puts` (only under `ENABLE_TESTING_SUPPORT`, `ENABLE_PRINTF_HEXDUMP`,
`HID_PARSER_PRETTY_PRINT`, none defined), `malloc/free` (no `HAVE_MALLOC`), `abort` (`hci.c:5693`
only with `HAVE_MALLOC`), `strncasecmp` (`btstack_chipset_bcm.c` only with `HAVE_POSIX_FILE_IO`;
P2 uses `utility.library` `Strnicmp`), `assert` (no `HAVE_ASSERT`). Headers `<stdint.h> <inttypes.h>
<string.h> <stdio.h> <stdarg.h> <stdbool.h> <stddef.h> <stdlib.h>` come from the toolchain (only
declarations are used).

---

## 12. 68k audit of BTstack (pin `808474196`)

### 12.1 `int` size (must be 32 bits: never `-mshort`)
- `hci_cmd.c:121-141`: parameters read with `va_arg(argptr, int)` and `va_arg(argptr, uint32_t)`;
  callers pass `int` constants — correct only with 32-bit `int`.
- `btstack_link_key_db_tlv.c:74`, `le_device_db_tlv.c:110`: `(char << 24)` builds tags in `int`.
- Log formats use `%u` for `uint16_t`/`uint32_t` arguments (578 `%u` in the compiled files).
- `btstack_time_delta()` (`btstack_util.c:211-213`) relies on 32-bit two's-complement wrap — fine.

### 12.2 Enum size and taking the address of an enum (big-endian)
GCC m68k makes enums `int`-sized (4 bytes). Two places send 1 byte from the address of an enum,
which on a big-endian CPU is the **most significant** byte (always 0):
- `ble/gatt-service/hids_host.c:1005`: `(uint8_t *)&client->required_protocol_mode`. Reached only
  for boot mode (`:1344-1363`), and `HID_PROTOCOL_MODE_BOOT == 0` (`btstack_hid.h:96`) — **benign**.
  `hids_host_send_set_protocol_mode()` uses a `uint8_t` copy (`:1685`) — correct.
- `classic/avrcp_target.c:1584`: `(uint8_t *)&connection->target_battery_status` → the battery
  status notification always reports 0 (`NORMAL`) — **cosmetic**, accepted (BoingTooth reports no
  battery).
Do not use `-fshort-enums` to "fix" this: it changes struct layouts shared between files and
stored in the TLV.

### 12.3 Alignment and struct layout
- m68k GCC aligns 32-bit members to 2 bytes. `link_key_nvm_t` (`btstack_link_key_db_tlv.c:59-64`,
  comment says 27 bytes) is 30 bytes here (enum = 4), `le_device_db_entry_t`
  (`le_device_db_tlv.c:55-85`) also differs from ARM. They are stored raw in the TLV and read back
  with a size check (`size == sizeof(entry)`): consistent on one machine, but **changing
  `-malign-int`, enum size or `btstack_config.h` sizes makes stored pairings invalid** (silently
  ignored). The TLV files are not portable to other BTstack ports (not a goal).
- Unaligned 16/32-bit accesses are legal on the 68040 (and in Emu68); BTstack reads packet fields
  byte-wise (`little_endian_read_*`), so none is expected on hot paths.
- `hci_cmd.c:256` casts an `array_data` pointer to `const uint16_t *` — it points to a real
  `uint16_t` array; fine.

### 12.4 Little-endian assumptions
- **Bug:** `classic/avdtp_acceptor.c:304, 312, 319, 327` pass `(uint16_t *)&offset` where `offset`
  is `int` (`:235`) to `avdtp_acceptor_get_streamendpoint_from_packet(…, uint16_t *in_out_offset)`
  (`:203-233`). On 68k the pointer addresses the high 16 bits: the SEID is read from `packet[0]`
  instead of `packet[offset]` and the increment goes to bit 16, so the subsequent
  `avdtp_acceptor_handle_configuration_command(…, offset, …)` sees an offset ≥ 65536. Every
  AVDTP command initiated by the remote (sink) device is rejected or misparsed. Commands initiated
  by BoingTooth (initiator path) are not affected. Contract issue C1.
- **Build issue:** bluedroid decoder byte order, `oi_cpu_dep.h:116-126` + `decoder-private.c:237`
  (§10.2).
- Checked and fine: `uECC.c:1994-2012` converts big-endian byte strings explicitly;
  `btstack_cvsd_plc.c:75-89` / `btstack_sbc_plc.c:79-93` type-pun `int`↔`float` (same size, no byte
  order dependence); `sbc_analysis.c:160-200` copies pairs of `int16` as `int32` (order preserved);
  `hci_dump.c` and the TLV format use the explicit `big_endian_store_32`; no packed structs and no
  bit-fields in packet structures (grep over `src/*.h`, `src/classic/*.h`, `src/ble/*.h`).

### 12.5 Recursion and stack depth
- `hci_transport_h4.c:191-195` + `:381-384`: after each block the H4 layer requests the next read;
  if a UART driver completed `receive_block()` synchronously this would recurse once per byte
  (unbounded). P2/P1 never complete synchronously (R1.1); completions come from `hw_service()`.
- `classic/sdp_util.c:705-725`: `sdp_record_contains_UUID128()` recurses per nested data-element
  sequence; applied to BoingTooth's own SDP records (depth ≤ 4).
- Event chains (`hci.c` → `l2cap.c` → profile → `hci_send_*`) are bounded; `btstack_run_loop.c:122-131`
  removes a timer before calling it, so re-adding from the handler is safe.
- Largest locals on the hot paths: `hfp.c:495` 256 B, `hci.c:3090` 249 B, `avrcp_target.c:182`,
  `avdtp_util.c:882`; ECC in `uECC.c` uses a few hundred bytes. Estimated worst case < 6 KB; the BT
  process gets 32 KB and P2 measures the high-water mark (`stack_used_max`, F5 P2-T12).

### 12.6 Other
- `hci.c:474-482`: `btstack_run_loop_get_time_ms() > timestamp + HCI_CONNECTION_TIMEOUT_MS` is not
  wrap-safe — a spurious L2CAP timeout check once every 49.7 days of uptime; harmless.
- `uECC.c`: `uECC_PLATFORM = uECC_arch_other`, word size 4, 64-bit products (`mulu.l` 32×32→64 on
  the 68020–68040, implemented by Emu68; 68060 not targeted); `uECC_NO_DEFAULT_RNG`
  (`btstack_config_uECC.h`) so no `/dev/urandom` code.
- Floating point appears only in the audio codec files (68040 FPU, task context only — P6).
- `char` is signed on m68k GCC; BTstack's tag characters are ASCII < 0x80.

---

## 13. Memory budget (estimate, measured in F5)

| Item | Size |
|---|---|
| BTstack static pools (§4) + `hci_stack` + H4 buffer | ≈ 90–130 KB BSS (dominated by `hci_connection_t`, `l2cap_channel_t`, AVDTP/HFP connection objects) |
| BTstack + P2 code with `ENABLE_LOG_INFO` | ≈ 350–450 KB |
| Firmware buffer during download | ≈ 60 KB (`BCM4345C0.hcd`), freed after |
| TLV pool | < 8 KB (16 link keys × 30 B, 16 LE entries × ~80 B, SM keys, CCC) |
| Snoop buffer | 16 KB while on |
| BT process stack | 32 KB |

All in fast RAM (`MEMF_ANY`); DMA buffers, if any, are P1's.

---

## 14. F5 test points on the Pi 3A+ (P2)

Each item records measured values only (AGENTS.md). Tools: `C:BoingTooth INFO`, `LOG`, `SNOOP`
(Wireshark on the btsnoop file).

| # | Test | Pass criterion / what is recorded | STUDY F5 |
|---|---|---|---|
| P2-T1 | Power-up and HCI_Reset at 115200 (P2 alone: no fault handler → fallback recovery) | Command Complete for HCI_Reset; time from `hw_power` to first event; `manufacturer` 0x000F, `lmp_subversion` 0x6119, chip name BCM4345C0 | 1 |
| P2-T2 | Baud preflight | `baud_preflight_max` (expected 3000000 if P1 raises the UART clock); list of rates P1 accepted | 1/3 |
| P2-T3 | First baud change (before the download) | `0xFC18` Command Complete at 115200, next command OK at the main rate | 2 |
| P2-T4 | Firmware download | file used, size, `fw_commands`, `fw_time_ms`, post-firmware `fw_hci_revision`/`fw_lmp_subversion` differ from ROM values; no error events | 2 |
| P2-T5 | Download without firmware file | `PORT_FW_MISSING`, controller reaches WORKING with ROM firmware | 2 |
| P2-T6 | BD_ADDR | ROM address printed (record the 3A+ value), decision (CHIP/SEED), final address = expected, same after reboot | 2 |
| P2-T7 | SCO routing | `sco_route_status` = 0 (`0xFC1C` accepted) | 10 |
| P2-T8 | Run loop timing | `timer_late_max_ms` ≤ 2 ms under idle and under A2DP load | 3/9 |
| P2-T9 | TLV | pair a keyboard, reboot, reconnect without pairing; `btstack.tlv` in `ENV:` and `ENVARC:`, header `BTstack`, entries `BTL0`… | 5 |
| P2-T10 | Shared power line: `STOP`/`START` without reboot | park logged at stop; next bring-up without hunt; firmware downloaded again successfully | 1/11 |
| P2-T11 | Hunt | stop with park disabled (debug: kill the BT process path is not possible; instead `port_force_recovery()` while at 3 Mbaud with park off via `C:BoingTooth RESET NOPARK` (P7 debug option)) → hunt finds the rate, bring-up completes | 11 |
| P2-T12 | Stack high-water | `stack_used_max` after T9 + BLE + A2DP + HFP sessions (expect < 8 KB) | 11 |
| P2-T13 | Recovery | `C:BoingTooth RESET` → P3 recovery → WORKING again; devices reconnect; counters updated | 11 |
| P2-T14 | Snoop | Wireshark opens the file, shows commands/events/ACL/SCO and BTstack log lines; wrap at 4 MB | 3 |
| P2-T15 | WiFiPi coexistence | with `WiFiPi.device` active: bring-up works; if WiFiPi re-powers the chip, faults are detected and recovered (or GAVEUP reported) | 11 |
| P2-T16 | AVDTP acceptor (after C1 is resolved) | headphones that start the stream themselves (play button) work | 9 |

---

## 15. Requirements on other packages

**P1 (`src/hw/hw.h`)**
- R1.1 `hw_uart_send_block`, `hw_uart_receive_block`, `hw_uart_open`, `hw_uart_set_baud` never call
  the completion callbacks synchronously; callbacks run only inside `hw_service()` on the BT task.
- R1.2 `hw_service()` delivers several completions iteratively (no recursion) and serves a new
  request queued from inside a callback in the same call when data is already buffered.
- R1.3 At most one receive and one send outstanding (H4 guarantees it). Buffers have any address,
  alignment and length 1…1024+; they belong to BTstack (BSS); P1 must not keep the pointer after the
  completion. DMA bounce/flush is P1's business.
- R1.4 `hw_uart_set_baud(b)` returns an error **without changing the hardware** if `b` cannot be
  generated within ±2 % (with the UART clock P1 is allowed to raise); works while the chip is
  unpowered (preflight); waits until the transmitter is empty before changing the divisor; takes
  effect immediately.
- R1.5 `hw_uart_open(baud)` always 8N1 with FIFO and hardware RTS/CTS; callable with the chip
  unpowered. `hw_uart_close()` cancels pending transfers, delivers no callbacks afterwards, leaves
  RTS deasserted.
- R1.6 `hw_signals()` is stable after `hw_init()`; in polling mode P1 makes its own signal fire at
  the cadence it needs (≤ 1 ms while realtime, P6 R1.1); `hw_service(0)` is harmless.
- R1.7 `hw_power(FALSE)` applies the shared-line rule (no-op if shared); `hw_power_shared()` tells
  whether "off" cuts the chip's power; `hw_power(TRUE)` returns once the line is high.
- R1.8 `hw_get_bdaddr_seed()` returns 6 bytes, deterministic per board, or an error.
- R1.9 New: `void hw_set_realtime(BOOL on)` — shorten the polling period (no-op with DMA/IRQ).
  Called only through `port_set_realtime()` (P6). Contract issue C3.

**P3 (`src/core/`)**
- R3.1 Register `port_set_fault_handler(core_on_port_fault)` in `core_init`; treat P2 faults like
  the hardware-error callback (RECOVERING: power off, then on).
- R3.2 Call `port_clear_failure()` before a user-requested power-on (`BTCMD_POWER` on) so a GAVEUP
  state can be left.
- R3.3 Own `hci_set_link_key_db(btstack_link_key_db_tlv_get_instance(tlv, ctx))`,
  `le_device_db_tlv_configure`, `hci_set_hardware_error_callback`, `hci_power_control` (as P3 §13).
- R3.4 Provide the ATT server database (`att_server_init`, GAP + GATT services) since `att_server.c`
  is linked: peers that send ATT requests to the central must get answers, else they time out
  after 30 s and drop the link.
- R3.5 Own TLV tags start with `'b','3'` if P3 ever stores in the TLV.

**P4** — pools as requested (§4); note: the Device Information Service client is a singleton
(`device_information_service_client.c:90`): serialize DIS queries.

**P5** — pools as requested (§4); RFCOMM server channel allocation per P6 C8.

**P6**
- R6.1 Use `port_add_listener()` for `PORT_NOTE_BAUD` (P6 R2.6); transport type comes from P1's
  `hw_get_info()`, not from `PortInfo`.
- R6.2 Add `-D__BIG_ENDIAN__=1` (or `-DOI_CPU_TYPE=8`) for the bluedroid decoder files and
  `btstack_sbc_bluedroid.c` (§10.2).
- R6.3 `MAX_NR_AVRCP_CONNECTIONS` is 2 (controller + target objects per remote, §4).
- R6.4 Until C1 is resolved, A2DP must initiate stream configuration/start from BoingTooth
  (initiator path); remote-initiated AVDTP commands fail on 68k.
- R6.5 `ahi/btstack_config.h` keeps the feature set; it must not define `HAVE_MALLOC` or change
  any `MAX_NR_*`/`NVM_*` (they do not matter for codec files, but keep one truth).

**P7**
- R7.1 BT task: DOS process (`CreateNewProc`), stack 32768, priority 10 (between P6's 5 and
  `input.device` 20); `pr_WindowPtr` may be left default (P2 sets −1 around its DOS calls).
- R7.2 Call order §1; `port_stop()` may be called from any task; `port_shutdown()` after
  `port_run()` returns; `dev_post_event()` callable from the BT task.
- R7.3 Dispatcher: when `port_get_state() == PORT_STATE_FATAL`, reject every command except
  `BTCMD_GETINFO`, `BTCMD_LOGREAD`, `BTCMD_SNOOP` (off) with `BTERR_HARDWARE`.
- R7.4 `src/common/log.h`: `void log_write(UBYTE level, const char *module, const char *text)`
  (any task, non-blocking, no DOS) besides `BT_LOG`; levels ERROR/WARN/INFO/DEBUG.
- R7.5 `errors.h`: `BTERR_OK`, `BTERR_NOT_READY`, `BTERR_NO_RESOURCES`, `BTERR_NO_SPACE`,
  `BTERR_BADARG`, `BTERR_IO`, `BTERR_HARDWARE`, `BTERR_UNSUPPORTED`, `BTERR_BUSY` (names as in
  P3 §13). `BTEV_ERROR` with an error code and a detail byte (P2 uses it for `PORT_FAULT_ASSERT`).
- R7.6 `libc_min.c` per §11 (incl. `vsnprintf`, `setjmp/longjmp`), linked with `libgcc.a`.
- R7.7 CMake: file list §10.1, include order, flags (no `-mshort`, `-fshort-enums`, `-malign-int`);
  decoder define of §10.2 for `boingtooth.audio`.
- R7.8 `C:BoingTooth START` options `BAUD=<max>` → `port_set_max_baud`, `FIRMWARE=<path>` →
  `port_set_firmware_path`, `SNOOP[=<path>]` → `port_set_snoop_path` + `port_snoop(TRUE)`,
  `BTLOG=<mask>`; `RESET` (debug, → device command calling `port_force_recovery`, option `NOPARK`
  for P2-T11 → `port_uart_set_park(FALSE)` through a debug flag of the same command). `INFO` prints
  every `PortInfo` field.
- R7.9 `struct DevHandler` per P3/P4 (`UWORD command; UWORD flags; LONG (*handler)(struct IOBTReq *)`,
  `DEV_DONE`); `BTCMD_SNOOP` number assigned; P2's handler is in `port_dev_handlers[]`.

---

## 16. Contract issues (with the choice made)

| # | Issue | Choice |
|---|---|---|
| C1 | **BTstack big-endian bug at the pinned commit:** `avdtp_acceptor.c:304,312,319,327` (`(uint16_t *)&offset`, `int offset`). Remote-initiated AVDTP commands fail on 68k (A2DP with headphones that configure or start the stream themselves, AVDTP abort/close from the sink). D15/STUDY §5: BTstack is never modified; bugs are reported upstream and the pin is moved. | Report upstream with the one-line fix (`uint16_t` local copy of `offset`), then move the pin as a deliberate, separate change (user decision) before F5 test 9. No workaround in P2. P6 works initiator-first meanwhile (R6.4). |
| C2 | **Hardware-error ownership and recovery** (DESIGN §6.2 lets P2 own the bring-up; P3 contract issue 6 takes `hci_set_hardware_error_callback`). | Accepted: P3 owns power state and the callback. P2 detects the other faults and reports them through `port_set_fault_handler()` (new in `port.h`), and P2's control layer decides real power cycles, baud step-down and GAVEUP; `port_clear_failure()` (new) leaves GAVEUP. |
| C3 | **Polling cadence and "realtime" (DESIGN §6.1 silent; P6 R2.6 asks `port_set_realtime`).** | P1 drives its own polling (its signal); `port_set_realtime()` (new in `port.h`) forwards to a new P1 function `hw_set_realtime(BOOL)` (R1.9). |
| C4 | **Lifecycle names:** DESIGN §6.2 lists `port_init/port_run/port_stop`, §6.5 requires `pkg_shutdown()` and `pkg_dev_handlers[]`; P4 needs several signal sources. | `port_shutdown()` and `port_dev_handlers[]` added; `port_add_signal_source()` returns `BTErr` and accepts up to 8 sources; `port_remove_signal_source()` added. Meaning of the contract unchanged. |
| C5 | **Pool sizes requested by P6** (`MAX_NR_AVRCP_CONNECTIONS 1`) contradict BTstack's allocation of one connection object per role. | 2 (§4). Other requested sizes adopted (P3, P4, P5, P6). |
| C6 | **Init order differs from STUDY §4.3:** BTstack raises the baud rate **before** the download (step 8) and again after it, and issues `0xFC1C` itself (`ENABLE_SCO_OVER_HCI`); STUDY lists the baud change after the download and `0xFC1C` as a separate step owned by P2 (P6 R2.4). | Follow BTstack's proven sequence (no BTstack changes); P2 only observes `0xFC1C` (`sco_route_status`). If F5 P2-T3 shows the ROM rejects `0xFC18` before patching, the init timeout + step-down ends with a 115200 download and the post-download change only (no code change: `baudrate_main` is per bring-up) — but then the first change would be skipped only if `baudrate_main = 0`; F5 decides whether a later fix is needed. |
| C7 | **Audio build needs a config variant and a byte-order define** (DESIGN §3: one `btstack_config.h` owned by P2). | Accept P6 C2 (`ahi/btstack_config.h` includes P2's file). The decoder byte-order define (§10.2) is a build flag owned by P7/P6, not a config entry, because the bluedroid sources do not include `btstack_config.h`. |
