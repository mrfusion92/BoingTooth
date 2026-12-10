# BoingTooth — F2 integration

Integrator's resolution of every contract issue and cross-package requirement in
`docs/design/P1`–`P7`. Inputs: `AGENTS.md`, `docs/STUDY.md` (decisions D1–D15, never changed here),
`docs/DESIGN.md` (the contract), the seven package designs, and BTstack pinned at `808474196`
(never modified).

Rules applied:

- **R-A. Who decides what.** P7 owns the header conventions. These are the `IOBTReq` fields and
  their use (`iobt_Arg1/Arg2`, `io_Offset`, `iobt_Handle` as UWORD), structure layout and padding,
  names, the error list, the `BTMOD_*` log modules, the `struct DevHandler` shape, and the
  `BT_OK | BTERR_x | DEV_HELD` return convention. The package that serves a command owns its
  semantics and payload contents, written in P7's conventions.
- **R-B.** Where a provider and a consumer disagree, the provider's choice wins unless it breaks
  a consumer or a user decision.
- **R-C.** "Pn must change §x" means the package design document is amended before F3. The F3
  headers follow this file wherever a package design says otherwise.

Short names used below: `dispatch.h` = `src/device/dispatch.h`, `errors.h` =
`src/common/errors.h`, `log.h` = `src/common/log.h`, the header = `include/devices/boingtooth.h`.

---

## 1. Contract issues and cross-package requirements

IDs: `Pn-Cx` / `Pn-CI-x` / `Pn-#x` = contract issue x of package n; `Pn-Rx` = requirement of
package n. The "Resolution" column is binding. The "Document changes" column lists the edits
each package must make to its own design before F3.

### 1.1 Global conventions (affect every package)

| ID | Issue | Packages | Resolution | Document changes |
|---|---|---|---|---|
| G-1 (P3-#2, P4-#1, P5-C3/R1, P6-R7.3, P2-R7.9) | Dispatch handler shape. P3 uses `DEV_DONE/DEV_PENDING`. P4 uses `{cmd, flags, fn}` with `DEVH_QUICK`. P5 uses `{cmd, fn, abort}` with void handlers. P6 uses `{cmd, fn}` plus `dev_set_abort()`. | P2–P7 | P7's form is final: `struct DevHandler { UWORD dh_Command; UWORD dh_Flags; DevCmdFn dh_Fn; DevAbortFn dh_Abort; }`, where `DevCmdFn` is `LONG fn(struct IOBTReq *)`. A handler returns `BT_OK`, a negative `BTERR_*`, or `DEV_HELD` (=1). A held request is completed later with `dev_reply(io, err)`. Flags: `DHF_QUICK`, `DHF_READY`, `DHF_ANY`. Tables end with `{ 0 }`. Every handler that can return `DEV_HELD` must name a `dh_Abort` function, which is called on the BT task. There is no `dev_set_abort()`, no `DEV_DONE` and no `DEV_PENDING`. `dev_reply()` does not touch `io_Actual`, `io_Offset` or `iobt_Handle`; P6 relies on this. | P3 §14.2 and its handler table: `DEV_DONE`→`BT_OK`, `DEV_PENDING`→`DEV_HELD`, abort through `dh_Abort = core_cmd_abort`. P4 §19.1: `DEVH_QUICK`→`DHF_QUICK`, 4-field entries. P5 §12 R1 and §9.1: handlers return `LONG`, entries have 4 fields. P6 §4.7: handlers return `LONG`; `aud_abort` goes in `dh_Abort` of every STREAM entry; `dev_set_abort` is removed. |
| G-2 | Opener identity and lifecycle hooks. P5 names them `dev_req_opener` and `ser_opener_closed`; P6 defines no hooks. | P5, P6, P7 | `APTR dev_opener(struct IOBTReq *)`. The hooks are `void pkg_opener_gone(APTR opener)` and `void pkg_config_changed(void)`. The module table is: `core` (config + opener), `hid` (config), `serial` (config, see P5-R8, + opener), `audio` (config + opener). | P5 §9.1: `ser_opener_closed` → `ser_opener_gone(APTR)`; add `void ser_config_changed(void)`. P6 §4.1: add `void aud_config_changed(void)` (re-reads `bc_AudioQuality` and `bc_Wideband`, then calls `aud_a2dp_update_caps()`) and `void aud_opener_gone(APTR)` (closes that opener's streams). P7 §5.6 module table: `ser_config_changed` in the serial row. |
| G-3 | Error names. Each package invented its own: P1 `NOHW/NORESOURCE/STATE/IO`; P2 `NOT_READY/NO_RESOURCES/NO_SPACE/BADARG/IO/HARDWARE`; P3 `NOT_POWERED/NO_SPACE/AUTH_FAILED/KEY_MISSING/SECURITY/NOT_ACTIVE/HCI/IO/HARDWARE`; P4 `NOINPUT/NOLIB/NOSLOT/AUTH/PROTO/BADARG`; P5 `NORESOURCES/NOSERVICE/AUTH/REFUSED/DISCONNECTED/POWEROFF`; P6 `NODEVICE/NOTSUPPORTED/BANDWIDTH/STREAM_SUSPENDED/STREAM_CLOSED`. | all | P7's list is canonical and has no aliases: `BTERR_NOTREADY, NOMEM, BADHANDLE, NOTFOUND, BUSY, TIMEOUT, REJECTED, AUTHFAIL, NOTCONNECTED, CONNFAIL, UNSUPPORTED, LIMIT, HWFAIL, FIRMWARE, INUSE, BADPARAM, OVERFLOW, CANCELLED, NOTPAIRED, PROTOCOL, STOPPED, INTERNAL, FILE`, plus the Exec errors and `BTERR_HCI(s)`. Mapping table §1.1a. `core_err_from_hci()` is replaced by P7's single mapper `err_from_status()` in `errors.h`. | Every package replaces its names using table §1.1a. P1 §hw.h, P2 §port.h/§10, P3 §core.h, P4 §hid.h, P5 §10 and §8, P6 §3 and §8. |
| G-4 | Logging. P1 uses `"hw"`, P2 `"BTS"`, P5 `"SER"`, P6 `"aud"`, P4 `LOG_HID/LOG_INP`. | all | `BT_LOG(level, BTMOD_x, fmt, ...)`, where the module is a numeric `BTMOD_*`: DEV, CFG, HW, PORT, STACK, CORE, HID, INPUT, PAD, SER, AUD. BTstack's `log_*` goes through `log_vwrite(level, BTMOD_STACK, ...)`. P2's `btstack_assert_failed()` stays in P2 and logs with `BTMOD_STACK` before `port_fatal()`. | P1, P2, P4, P5, P6: replace the string tags. |
| G-5 (P7-#10) | Shared Amiga globals. P2 has a `static TimerBase` in `port_runloop.c`; P4 defines `TimerBase` and `InputBase` in `inp_inject.c`. | P2, P4, P7 | P7 defines `SysBase`, `DOSBase`, `UtilityBase` and `TimerBase` (UNIT_ECLOCK) once. P2 and P4 use the extern. P4 keeps `InputBase` (the input package owns it). `btserial.device` and `boingtooth.audio` are separate binaries and keep their own bases. | P2 §runloop: remove the static. P4 §inp_inject: remove `TimerBase`. |
| G-6 | Stack painting. P2 paints the stack with 0xB7, P7 with 0xBB. | P2, P7 | P7 creates the process and paints with 0xBB. `port_get_info()` reports `task_stack_used()` from P7. | P2: remove the painting. |
| G-7 (P2-R7.1–R7.3, P7-#7) | The BT task: process type, stack size, priority. | P2, P6, P7 | It is a DOS process with a 32 KB stack. `bc_TaskPri` defaults to 10; the allowed range stays −5..30. The prefs warn when the value is ≤ 5 (that starves P6's driver task, P6-R2.8) or ≥ 20 (above `input.device`). | P7 §BTConfig defaults and prefs help text. |
| G-8 (P2 libc) | P2's `port_fatal` needs `setjmp`/`longjmp`. | P2, P7 | `libc_min` adds `setjmp`/`longjmp`: 68k assembly that saves d2–d7/a2–a7, and fp2–fp7 when built with `-m68040`. | P7 §libc_min: add `setjmp.h` and `setjmp.S`. |
| G-9 | Strings | P3, P7 | The public API uses ISO-8859-1 (P7-#14). Only P3 converts to and from UTF-8. | — |
| G-10 (P7-#8, P5-C10, P6-C13) | Build files. P6 wanted to write `ahi/CMakeLists.txt`; P5 writes no CMake files. | P5, P6, P7 | Each package writes only `sources.cmake` files: `src/port`, `src/core`, `src/hid`, `src/input`, `src/serial`, `btserial`, `src/audio`, `ahi`. P7 owns every `CMakeLists.txt`. | P6 §2.2 and C13: `ahi/CMakeLists.txt` → `ahi/sources.cmake` with `AHI_SOURCES`, `AHI_CODEC_SOURCES`, `AHI_INCLUDE_DIRS`, `AHI_DEFINES`, `AHI_MODEFILE_SOURCE`. |

#### 1.1a Error mapping (G-3)

| Package name(s) | Canonical code |
|---|---|
| `OK` | `BT_OK` |
| `NOHW`, `HARDWARE`, `IO` (mailbox/MMIO) | `BTERR_HWFAIL` |
| `NORESOURCE`, `NO_RESOURCES`, `NORESOURCES` (pools, DMA channel) | `BTERR_NOMEM` |
| `NO_SPACE`, `NOSLOT`, more than 7 links | `BTERR_LIMIT` |
| `BANDWIDTH` (A2DP below 460800 baud) | `BTERR_LIMIT` |
| `STATE`, `NOT_READY`, `NOT_POWERED`, `POWEROFF` | `BTERR_NOTREADY` |
| `STREAM_SUSPENDED` | `BTERR_NOTREADY` (on a stream handle it means "not streaming") |
| `STREAM_CLOSED`, `DISCONNECTED` | `BTERR_NOTCONNECTED` |
| `IO` (file) | `BTERR_FILE` |
| `BADARG` | `BTERR_BADPARAM` |
| `AUTH`, `AUTH_FAILED`, `SECURITY` | `BTERR_AUTHFAIL` |
| `KEY_MISSING` | `BTERR_NOTPAIRED` |
| `PROTO` | `BTERR_PROTOCOL` |
| `NOLIB`, `NOINPUT`, `NOTSUPPORTED` | `BTERR_UNSUPPORTED` |
| `NOSERVICE`, `NODEVICE` | `BTERR_NOTFOUND` |
| `REFUSED` | `BTERR_REJECTED` |
| `NOT_ACTIVE` | `BT_OK` (nothing to do) |
| `HCI` with status s | `BTERR_HCI(s)` |
| P2 `BTERR_HARDWARE` in `BTEV_ERROR` | `dev_report_fatal(BTMOD_PORT, BTERR_HWFAIL, text)` |

### 1.2 P1 — hardware

| ID | Issue | Packages | Resolution | Document changes |
|---|---|---|---|---|
| P1-CI-1 | Legacy ARMCTRL interrupts on Pi 3 conflict with STUDY §4.4 / AGENTS.md | P1 | **Decided (D16):** legacy ARMCTRL on BCM2837 and GIC on BCM2711, both on by default; STUDY and AGENTS.md updated. `HW_POLICY_NO_LEGACY_IRQ` stays in `hw.h` (set only by `NOIRQ`, together with `HW_POLICY_NO_IRQ`); there is no separate START switch. | P1: default on. |
| P1-CI-2 | Additive functions (`hw_shutdown`, `hw_set_policy`, `hw_quiesce`, `HWInfo`) | P1, P2, P4, P7 | Accepted. | DESIGN §6.1 (§3 below). |
| P1-CI-3 | P1 serves no device command | P1, P7 | Accepted. P1 is not in the dispatch module table. | — |
| P1-CI-4 | Which task each function runs on | P1, P2, P7 | Accepted as P1 wrote it. Init order is in G-11. | — |
| G-11 (P1/P7) | P7 wanted `hw_init` to read `cfg_get()->bc_Transport`. P1 wants `hw_init` independent of the config. | P1, P7 | P7 maps the settings before `hw_init`: `hw_set_policy(map(bc_Transport) \| START flags)`, then `hw_init()`. The map is `AUTO`→`HW_POLICY_DEFAULT`, `POLL`→`NO_DMA\|NO_IRQ`, `IRQ`→`NO_DMA`, `DMA`→`0`. START switches `NODMA`, `NOIRQ` and `NOFLOW` OR in their bits. `NOIRQ` sets both IRQ bits (D16); no separate legacy switch. `hw_init` never calls `cfg_*`. | P7 §startup and START template. |
| P1-CI-5 | STUDY §4.2 text for `MB_SetGPIOState` is wrong | — | Editorial fix to STUDY §4.2: "P1 uses `MB_RawCommand` with tag 0x00038041, pin 128+n, and checks the status word". This does not touch §2. | STUDY §4.2 (editorial, by the maintainer of STUDY). |
| P1-CI-6, CI-7, CI-8, CI-10 | 3A+ power line, flow control/FIFO 16, BD_ADDR seed order, DMA channel claim | P1 | Accepted. These are F5 checks. | — |
| P1-CI-9 | Reset safety: `hw_quiesce()` before `ColdReboot()` | P1, P4 | Accepted. P4 calls `hw_quiesce()` immediately before `ColdReboot()` on the D9 combination. | P4 §reboot. |
| P1-R (MMIO) | `MMIO_BARRIER()` | P1, P7 | P7's `src/common/mmio.h` provides `MMIO_BARRIER()`, defined as `asm volatile("nop" ::: "memory")`, the 68040 bus synchronisation point. It also provides `rd32le`/`wr32le`. | P7 §common. |
| P1-R (INFO) | `C:BoingTooth INFO` prints every `HWInfo` field | P1, P7 | Accepted. INFO also prints `PortInfo`, `CoreInfo`, `SerInfo` and `AudInfo`. | P7 §INFO. |
| P1-R (headers) | Build headers for mailbox (generated from SFD), devicetree, gic400 | P1, P7 | P7's submodules, header-only. See V-1 (§6). | — |
| P1-R (P2) | `hw_power(FALSE)` before `hw_uart_close()`; HCI_Reset recovery on a shared power line | P1, P2 | Accepted by P2. | — |

### 1.3 P2 — BTstack port

| ID | Issue | Packages | Resolution | Document changes |
|---|---|---|---|---|
| P2-C1 | `avdtp_acceptor.c` big-endian bug at the pin | P2, P6 | **User decision U-2.** Meanwhile P6 works initiator-first. Sinks that configure or start the stream themselves fail until the pin moves. | — |
| P2-C2 / P3-#6 | Hardware-error callback owner | P2, P3 | P3 owns `hci_set_hardware_error_callback` and the power state. P2 reports its other faults through `port_set_fault_handler()`, which P3 registers in `core_init`. When recovery fails, P3 calls `dev_report_fatal()`. | — |
| P2-C3 / P6-R2.6 / P2-R1.9 | Realtime polling while SCO is active | P1, P2, P6 | P1 adds `void hw_set_realtime(BOOL on)`, callable on the BT task. When on, the RX poll period is ≤ 1 ms; with DMA or IRQ receive it does nothing. `port_set_realtime()` forwards to it. P6 calls `port_set_realtime(TRUE)` when SCO is established and `FALSE` when it is released. | P1 hw.h and §hw_service. P6 §4.6 (two calls). |
| P2-C4 / P4-#4 | Lifecycle names; several signal sources | P2, P7 | `port_shutdown()` is accepted. `port_add_signal_source()` returns `BTErr` and accepts up to 8 sources. **`port_dev_handlers[]` is removed** (see P2-SNOOP). | P2 port.h. |
| P2-SNOOP / P7-#11 | `BTCMD_SNOOP` is in both P2's and P7's tables. Duplicate commands make device Init fail. | P2, P7 | P7 serves it: `ctrl.c` calls `port_set_snoop_path(cfg->bc_SnoopFile)` and then `port_snoop(on)`. The default path is P7's `RAM:BoingTooth.btsnoop`. P2's default `T:` is dropped. | P2 port.h (no `port_dev_handlers`), §snoop default. |
| P2-C5 | AVRCP pool size | P2, P6 | 2, P2's choice. P6's request for 1 was wrong because BTstack allocates per role. | P6 R2.2. |
| P2-C6 | STUDY §4.3 init order differs from BTstack's | P2 | BTstack's order wins, and so does its own `0xFC1C`. P2 must not send `0xFC1C` separately, so P6-R2.4's request for it is already met. | P6 R2.4: drop "send 0xFC1C". |
| P2-C7 / P6-C2 | Audio config variant; decoder byte-order define | P2, P6, P7 | `ahi/btstack_config.h` (P6) includes P2's file. P2's `btstack_config.h` must be includable on its own (P6-R2.7). P6's `ahi/sources.cmake` puts `-D__BIG_ENDIAN__=1` in `AHI_DEFINES`; see V-4. | — |
| P2-R7.4–R7.8 | START options | P2, P1, P7 | P7's START template merges P2's `BAUD/K/N, FIRMWARE/K, SNOOP/S, BTLOG/K/N, RESET/S, NOPARK/S` and P1's `NODMA/S, NOIRQ/S, NOFLOW/S` (no legacy-IRQ switch, D16). P7 calls `port_set_max_baud`, `port_set_firmware_path` and `port_set_btstack_log` before `port_init`. | P7 §tools START. |
| P2-R7.x (FATAL) | Refuse commands in the FATAL state | P2, P7 | P7's run state `ERROR` makes dispatch answer `BTERR_NOTREADY`. P2's fault path ends in `dev_report_fatal()`. | — |
| P2-R3.x | P3 registers the fault handler, calls `port_clear_failure()` on power-on, calls `att_server_init` | P2, P3 | Accepted. `core_power(TRUE)` calls `port_clear_failure()` first. `core_init` calls `att_server_init(core_att_db, NULL, NULL)` with a minimal GAP/GATT database. | P3 §core_init, §core_power. |
| P2-R6.x | P6 uses the baud listener, the decoder define, AVRCP 2 and initiator-first | P2, P6 | P6 registers a `PortListener` (`port_add_listener`) and calls `aud_a2dp_update_caps()` on a baud change. This replaces "port_baud_changed" in P6-R2.6. | P6 §4.4 `aud_a2dp_update_caps`, R2.6. |
| P2 build | BTstack file list | P2, P4 | `src/port/sources.cmake` owns the whole BTstack list. It adds `src/ble/gatt-service/device_information_service_client.c` (P4-#5) and `src/classic/avrcp_controller.c` (P6-C1). | P2 §10.1. |

### 1.4 P3 — stack core

| ID | Issue | Packages | Resolution | Document changes |
|---|---|---|---|---|
| P3-#1 / P7-#13 | `core_init` and power-on | P3, P7 | `core_init` only requests power-on. Power-on completes in the run loop after every `pkg_init`. A late `core_register_profile` works. | — |
| P3-CTRL (P7) | P3's table also serves `POWER`, `SETNAME` and `SETSCAN`, which duplicates P7. | P3, P7 | P7 serves them. P3 removes them from `core_dev_handlers` and provides `BTErr core_power(BOOL)`, `BTErr core_set_name(CONST_STRPTR latin1)`, `BTErr core_set_scan(UBYTE mode, ULONG timeout_s)`, `void core_get_info(struct CoreInfo *)` (any context, double-buffered, P3-#3), `void core_config_changed(void)` and `void core_opener_gone(APTR)`. | P3 core.h, handler table. |
| P3-#5 | Name and connectable default: P3 calls `cfg_get_local_name`, `cfg_set_*` and other functions that do not exist | P3, P7 | P3 reads `cfg_get()->bc_Name`, `bc_ScanMode` and `bc_VisibleTimeout` at power-on and in `core_config_changed`. P3 never writes settings. `SETNAME`/`SETSCAN` act only at run time; the prefs persist them with `SETCONFIG`. | P3 §14.5 and every `cfg_*` call. |
| P3-SCAN | Scan flags `CONNECTABLE/DISCOVERABLE/PAIRABLE` versus P7's modes | P3, P7 | P7's modes: `BTSCAN_OFF` 0, `BTSCAN_CONNECTABLE` 1 (paired devices may connect; remote-initiated pairing refused), `BTSCAN_VISIBLE` 2 (connectable + discoverable + pairable window). P3-#10 maps the "pairable window" to `VISIBLE`. Timeout: 0 means no limit, and other values are clamped to 3600 s. `bc_VisibleTimeout` defaults to 180, which keeps P3's default behaviour. When the window expires, `VISIBLE` drops to `CONNECTABLE`. | P3 §scan. P7 §BTConfig default 180. |
| P3-EVENTS | P3's own event names `BTEV_POWER`, `SCANMODE`, `DEVICE_NAME`, `PAIR_RESULT`, `PROFILE` and `BTDEVCHG_*` | P3, P7 | Power and scan-mode changes: P3 calls the new `void dev_post_state(void)` (P7, dispatch.h), which builds `BTEV_STATE` from `core_get_info()` and the run state. `DEVICE_NAME`→`BTEV_NAME`, `PAIR_RESULT`→`BTEV_PAIR_DONE`, `PROFILE`→`BTEV_PROFILE_UP` / `BTEV_PROFILE_DOWN` (a failure is `DOWN` with `be_Status`), `BTDEVCHG_*`→`BTDEVCH_*`. | P3 §events. P7 dispatch.h: add `dev_post_state`. |
| P3-INQ | Inquiry flags `BTINQ_CLASSIC/LE/LIMITED/NONAMES` | P3, P7 | P7's `BTINQF_CLASSIC 1, LE 2, NAMES 4` plus a new `BTINQF_LIMITED 0x08`. Names are resolved only with `BTINQF_NAMES`. | P3 §inquiry. P7 header. |
| P3-PAIR | PAIR flags, `BTPairReply`, `AUTHORIZE` | P3, P7 | `BTPAIRF_MITM 1, INCOMING 2, LE 4, SC 8, PIN16 0x10`, plus new `BTPAIRF_PIN0000 0x20` and `BTPAIRF_NOCONNECT 0x40`. P3 connects the device's profiles after a successful PAIR unless `NOCONNECT` is set, so the prefs no longer send their own CONNECT. `PAIRREPLY` uses `iobt_Addr`, `Arg1` = `BTPR_ACCEPT/REJECT`, `Arg2` = passkey, `io_Data`/`io_Length` = PIN, and `io_Offset` = request id (0 = no check). `BTPairReply` is dropped. Pair events carry the request id in `be_Detail` and the flag `BTPAIRF_TYPEONDEVICE 0x80` in `Pair.Flags`. `BTPAIRM_AUTHORIZE` stays: P3 posts it for an incoming connection from an untrusted paired device to a profile service (P5 SPP, P6 HFP) inside the visible window. | P3 §pairing, §13. P7 header and prefs (remove the CONNECT after PAIR). |
| P3-UNPAIR / LIST | `BTUNPAIRF_ALL`; `LISTPAIRED` contents and order (P5-R7) | P3, P5, P7 | `UNPAIR`: `Arg1 = BTUNPAIRF_ALL (1)` forgets every device. `LISTPAIRED` returns `struct BTDeviceInfo` records in pairing order, which is stable (P5-R7), with `bd_AddrType`. With a short buffer it returns `BT_OK` and partial data; `Arg2` is the total count. `BTLISTF_FOUND` and `BTLISTF_CONNECTED` are supported. | P3 §LISTPAIRED. |
| P3-#4, #13 | Records file; 16 paired at most | P3 | Accepted (`ENVARC:BoingTooth/Devices`). 16 equals P2's NVM sizes. | — |
| P3-#7 | BTstack options | P2, P3 | Already in P2's config (§7 of P2). | — |
| P3-#8 | 7 links in total | P3 | Accepted. The 8th link gets `BTERR_LIMIT`. | — |
| P3-#9, #10 | "Trusted"; remote pairing policy | P3 | Accepted, with the scan modes of P3-SCAN. | — |
| P3-#11 | LE: P3 creates the link | P3, P4 | Accepted. See P4-#3. | — |
| P3-#12 / DEVCONF | Device structures | P3, P4, P6, P7 | P7's `BTDeviceInfo` (128) and `BTDeviceConfig` (32) are final, with the field changes in §4.4. P3 stores `BTDeviceConfig` fields as 4CC settings `'DCFL'` (flags), `'DCPS'` (pad slot), `'DCPM'` (pad layout) and `'DCMS'` (mouse speed). The alias is stored in the record. `BTDCF_TRUSTED` and `BTDCF_AUTOCONNECT` map onto the record's trusted and autoconnect fields. New P3 functions: `BTErr core_device_get_config(const bd_addr_t, UBYTE type, struct BTDeviceConfig *)`, `BOOL core_device_get_name(const bd_addr_t, UBYTE type, char *latin1, ULONG len)`, `void core_device_set_battery(const bd_addr_t, UBYTE type, UBYTE percent)` (fills `bd_Battery`), `BTErr core_device_unpair(const bd_addr_t, UBYTE type)`, `BOOL core_profile_accept(const struct CoreProfile *, const bd_addr_t, UBYTE type)` (TRUE if paired and trusted, or a connect for this profile is pending), and `BTErr core_find_audio_device(UBYTE kind, bd_addr_t out)` (P6-R3.2). Records get a last-connected counter. | P3 core.h, §records. |
| P3-PROFILE | The `CoreProfile` callback signatures and SDP creator differ between packages | P3–P6 | `connect(addr, type, connf)` is P3's (P4 uses `core_link_handle()`; P5 and P6 adapt). New optional callback `void (*unpairing)(const bd_addr_t, UBYTE type)` is called before the bond is dropped (P4 uses it for virtual-cable unplug). The SDP creator becomes `UWORD (*create_sdp_record)(UBYTE *buf, UWORD size, UBYTE index, ULONG handle)`, which returns the record length, 0 meaning "no more". P3 calls it for index 0, 1, … so a profile can register several records (P6: A2DP + AVRCP TG + AVRCP CT; P5: SPP). `sdp_record_size` is the size per record. New `BTErr core_profile_enable(const struct CoreProfile *, BOOL on)` registers or unregisters the profile's SDP records and updates the Class of Device (P5-R8). | P3 core.h §13, §register. P5 §4 `ser_spp_profile`. P6 §4.3 (`aud_sdp_*` become creators; no direct `sdp_register_service`). |
| P3-RFCOMM | RFCOMM server channels (P5-C4, P5-R3, P6-C8) | P3, P5, P6 | `core.h`: `#define CORE_RFCOMM_CHANNEL_SPP 1` and `#define CORE_RFCOMM_CHANNEL_HFP_AG 2`. P6 uses the constant instead of `AUD_HFP_RFCOMM_CHANNEL`. | P3 core.h. P6 §4.3. |
| P5-R2 | Incoming RFCOMM security | P3 | P3 sets `gap_set_security_level(LEVEL_2)` for classic. | P3 §GAP defaults. |
| P5-R4 / P5-C6 | One shared SDP client | P3, P4, P5, P6 | Every SDP query starts from a `sdp_client_register_query_callback` callback. | P3, P4, P6 designs: state this rule wherever they query. |

### 1.5 P4 — HID and input

| ID | Issue | Packages | Resolution | Document changes |
|---|---|---|---|---|
| P4-#1 | Quick flag | P4, P7 | `DHF_QUICK` (G-1). | P4 §hid.h. |
| P4-#2 | Entry names | P4, P7 | `hid_init`, `hid_shutdown`, `hid_dev_handlers`, `hid_config_changed`, and `BOOL hid_can_unload(void)`. P7's `dev_expunge` refuses while `hid_can_unload()` is FALSE. | P7 §expunge. |
| P4-#3 | `CoreProfile` too thin for HID | P3, P4 | Two profiles: `"HID"` (`BTPROFB_HID`, classic) and `"HOGP"` (`BTPROFB_HOGP`, LE). Connect is `connect(addr, type, connf)`; for LE, `connf` has `CORE_CONNF_LINK_UP` and the handle comes from `core_link_handle()`. Results go through `core_profile_state()`. The accept predicate is `core_profile_accept()`, the unpair hook is `unpairing`, the "device unplugged" path is `core_device_unpair()`, and per-device settings come from `core_device_get_config()`. The identity cache uses `core_device_get/set_setting` with keys `'HVID'` (vendor<<16 \| product) and `'HVER'` (version); there is no blob API. | P4 §15 P3.1–P3.6 replaced by this row. |
| P4-#4 | Second signal source | P2 | Up to 8 (P2-C4). | — |
| P4-#5 | DIS client added | P2 | In P2's list (§1.3 build row). | — |
| P4-#6 / P4-cfg | Persisting the gamepad patch and key repeat. P4 wanted `cfg_get/cfg_set(CFG_PADPATCH \| CFG_KEYREPEAT, ...)`. | P4, P7 | Stored in `struct BTConfig` (§4.4): `bc_PadPatch` (existing), `bc_PadSlotPort[4]`, `bc_PadPortMode[4]`, `bc_KeyRepeat`. Prefs keys `PADPORTS`, `PADMODES`, `KEYREPEAT`. `BTCMD_PADPATCH` changes run-time state only. The prefs persist with `SETCONFIG`, and P4 applies changes in `hid_config_changed()`. P4 reads `cfg_get()` and has no `cfg_set` calls. | P4 §pad_init, §15 P7.4. P7 §BTConfig, prefs file keys. |
| P4-#7 | Menu key also counts as Right GUI for D9 | P4 | **User decision U-3.** | — |
| P4-#8 | Seqlock for PADREAD/ReadJoyPort | P4 | Accepted. | — |
| P4-PAD | Two `BTPadState` layouts: P4's 44 bytes, P7's 80 | P4, P7 | One merged 80-byte layout (§4.4). `PADREAD`: `Arg1` = slot (not `io_Offset`). `PADPATCH`: `io_Data` = P4's `struct BTPadPatch` (16 bytes), `Arg1` = `BTPP_GET/SET`. | P4 §hid.h. P7 header. |
| P4-EVENTS | `BTEV_HID_CONNECTED/DISCONNECTED/ERROR/UNPLUGGED/PAD_SLOT` | P4, P7 | Connected/disconnected → `BTEV_PROFILE_UP/DOWN`, posted by P3 from `core_profile_state()`. Pad slot → `BTEV_PAD_ATTACHED/DETACHED` with the extended `Pad` member. Unplugged → `BTEV_DEVICE_CHANGED` `BTDEVCH_REMOVED`, posted by P3 inside `core_device_unpair()`. Error → `dev_post_error(BTMOD_HID, err, text)`. Battery → `BTEV_BATTERY`, `Source = BTBATT_HID` or `BTBATT_BAS`, plus `core_device_set_battery()`. | P4 §events. |
| P4-FEATURES | P7's per-device fields are not implemented by P4 | P4 | P4 implements `dc_MouseSpeed` (multiplied with `bc_MouseSpeed`), `BTDCF_SWAP_BUTTONS`, `BTDCF_INVERT_WHEEL`, `BTDCF_INPUT` (clear = the device's HID reports are ignored), and `BTDCF_SWAP_ALTGUI` / `BTDCF_PAD_SWAP_AB` (replacing P4's `kbd_swap_alt_gui` / `pad_swap_ab`). D9 is honoured only when `bc_RebootKeys` is set, and P4 calls `hw_quiesce()` before `ColdReboot()`. | P4 §9, §reboot. |

### 1.6 P5 — serial

| ID | Issue | Packages | Resolution | Document changes |
|---|---|---|---|---|
| P5-C1 / P7-#4 | No RFCOMM status command. P7 added `RFCSTATUS`; P5 uses `RFCSETPARAMS` with an action mask and `BTRFCP_WAIT`. | P5, P7 | P5's design is final (it serves the command). `BTCMD_RFCSTATUS` is **removed**; number 51 becomes reserved. P7's `struct BTRfcParams` (20 bytes) and `struct BTRfcStatus`, and the constants `BTPAR_*`, `BTFLOW_*`, `BTMODEM_*`, `BTRPF_BREAK`, `BTRSF_*`, are dropped. The header uses P5 §9.5 verbatim, with `iobt_Address` renamed `iobt_Addr`. | P7 header §RFCOMM. |
| P5-RFCOPEN | Arguments: P7 put the channel in `Arg1` and flags in `Arg2`; P5 uses `io_Data = struct BTRfcOpen`. | P5, P7 | P5's form: `io_Data`/`io_Length` = `struct BTRfcOpen`, address in `iobt_Addr`/`iobt_AddrType`, result handle in `iobt_Handle`. `BTRFCF_LISTEN` is 0x0001 in both. | P7 header comment block. |
| P5-HANDLE | P5 wants `iobt_Handle` ULONG; P7's is UWORD | P5, P7 | UWORD (P7 layout). P5 handles are channel index + 8-bit generation, packed in 16 bits; `BT_NO_HANDLE` = 0xFFFF. | P5 §9.5 R5, §3 handle encoding. |
| P5-C2 | `CMD_READ` stream semantics | P5 | Accepted. | — |
| P5-C3 / R1 | Abort and opener hooks; routing `CMD_READ/WRITE` | P5, P7 | G-1/G-2. P7 routes every `CMD_READ`/`CMD_WRITE` to `ser_dev_handlers`; they are never quick. They have `DHF_READY`, so they are held while the controller initialises. | — |
| P5-C4 | Channel numbers | P3 | P3-RFCOMM. | — |
| P5-C5 | SPP `connect` returns `BTERR_UNSUPPORTED` | P3, P5 | Accepted. `BTCMD_CONNECT` with `BTPROF_SPP` answers `BTERR_UNSUPPORTED`. | — |
| P5-C7 | No break | P5, P7 | Accepted. The header has no break field. | — |
| P5-C8, C9 | BTstack quirks | P5 | Accepted. Nothing changes in BTstack. | — |
| P5-C11, R8 | `btserial.config` ownership; "serial port service" setting | P5, P7 | The format and parser belong to P5. Prefs do not edit the file in this release; users edit the text file, and the installer copies a commented sample. New setting `bc_SerialService` (UBYTE, default 1, prefs key `SERIALSERVICE`). `ser_config_changed()` calls `core_profile_enable(&ser_spp_profile, on)`. | P7 §BTConfig, prefs. P5 §12 R8. |
| P5-C12 | Sub-prefixes | P5 | Accepted. | — |
| P5-EVENTS | P5 has `RFC_OPENED/CLOSED/INCOMING`; P7 has `RFC_STATE/INCOMING/MODEM` | P5, P7 | `BTEV_RFC_STATE` (0x0501): `Rfc.State` = `BTRFC_STATE_OPEN` (opened) or `BTRFC_STATE_CLOSED` (closed; reason in `be_Status`/`be_Detail`). `BTEV_RFC_INCOMING` (0x0502). `BTEV_RFC_MODEM` is removed, because modem changes reach clients through `BTRFCP_WAIT` (P5-C1); 0x0503 becomes reserved. `struct BTEventRfc` folds into the union (§4.3). P7's `BTRFC_CLOSED/OPEN` are dropped in favour of P5's `BTRFC_STATE_*`. | P5 §9.5. P7 header. |
| P5-R6 | Pools | P2 | P2 confirms `MAX_NR_RFCOMM_MULTIPLEXERS ≥ 7`, `MAX_NR_RFCOMM_SERVICES ≥ 2`, `MAX_NR_RFCOMM_CHANNELS` 10 (≥ 8 + 1 HFP), `HCI_ACL_PAYLOAD_SIZE ≥ 1021`, and no `ENABLE_RFCOMM_L2CAP_ERTM`. | P2 §7 (state the values). |
| P5-R9 | Build | P7 | Accepted, with `btserial/sources.cmake` (G-10). `btserial.device` is linked with `btcommon` as P7 plans. This keeps P5's rule of no C library and no `libamiga`, because `btcommon` depends on neither. | — |
| P5-INFO | `ser_get_info()` in INFO | P7 | Accepted. | P7 §INFO. |

### 1.7 P6 — audio

| ID | Issue | Packages | Resolution | Document changes |
|---|---|---|---|---|
| P6-C1 | AVRCP controller role for absolute volume | P2, P6 | Accepted (D1 "all features"). The AVRCP controller is compiled and its SDP record registered. | P2 §10.1. |
| P6-C2, C3 | Driver config and libc | P2, P6, P7 | Accepted. The driver links `btcommon` (libc_min) and `bta_glue.c`. | — |
| P6-C4 | Wider `STREAMCTRL` | P6, P7 | P6's `struct BTStreamCtrl` and `BTSCTL_*` values are final. P7's `BTSCTL_VOLUME 3` / `BTSCTL_MICGAIN 4` (argument in `Arg2`) are dropped. | P7 header. |
| P6-C5 | AHI SDK and vasm as new build dependencies | P6, P7 | **vasm is dropped:** the mode file is written as `ahi/BOINGTOOTH.S` in GNU as syntax, assembled with `m68k-amigaos-gcc -c` and extracted with `objcopy -O binary` (P7's existing rule). The `AHIDB_*` tag values are given as `.equ` constants, copied from the AHI SDK's `devices/ahi.h` (the F3 header lists them). The AHI SDK C headers are still needed for `ahi_sub.h`: **user decision U-4**. | P6 §2.2, §5.6, R7.6. |
| P6-C6, C7 | AHI audio ID 0x0B70; library version 4 | P6 | Accepted for F3/F4. Confirm the ID with the AHI maintainers before release; this does not block F3/F4. | — |
| P6-C8, C9 | HFP channel 2; P6 owns the SCO packet handler | P2, P3, P6 | Accepted (P3-RFCOMM). P2 registers no SCO handler. | — |
| P6-C10 / R7.1 | Events | P6, P7 | `BTEVT_STREAMSTATE`→`BTEV_STREAM_STATE`, `BTEVT_AUDIOVOLUME`→`BTEV_STREAM_VOLUME`, `BTEVT_HFPKEY`→`BTEV_HFP`, `BTEVT_AVRCPKEY`→`BTEV_AVRCP_KEY`, `BTEVT_BATTERY`→`BTEV_BATTERY`. The union members are extended (§4.3). The handle goes in `be_Handle` and the reason in `be_Status`/`be_Detail`. | P6 §3, §4.8. |
| P6-C11 / R3.2–R3.3 | P3 functions for audio | P3, P6 | `core_find_audio_device()` is new in P3 (P3-#12 row). `core_get_acl_handle(a)` → the existing `core_link_handle(a, BTADDR_CLASSIC)`. `core_set_link_busy(h, on)` → the existing `core_link_power_mode(&profile, h, on ? CORE_LPM_ACTIVE : CORE_LPM_IDLE)`. The "default audio" flag is `BTDCF_AUDIO_DEFAULT` in `dc_Flags` (P7). | P6 §4.3, §4.4, R3. |
| P6-C12, C14, C15 | Realtime attribute; one A2DP and one HFP stream at a time; AVRCP keys are events only | P6 | Accepted. One audio sink at a time does not change D14 (7 connected devices). | — |
| P6-PARAMS | `struct BTStreamParams` differs: P7's is 40 bytes with `sp_`; P6's is 36 bytes with `bsp_` | P6, P7 | P6's fields and meaning are final, renamed to P7's `sp_` prefix and padded to 40 bytes with `ULONG sp_Reserved2` at 36. Codecs: P6's values (`NONE 0, SBC 1, CVSD 2, MSBC 3`). P7's `MSBC 2 / CVSD 3` and `BTCHMODE_*` are dropped for `BTSBC_*`. P7's `BTSPF_NOWAIT` is dropped for P6's `BTSOF_CONNECT/WAIT/ABSVOLUME/DELAYREP`. Stream states: P6's 8 states (`BTSS_CLOSED` … `BTSS_LOST`). `BTAudioChunk`, `BTScoRecord` and `BTWS_*` come from P6 §3 verbatim. | P7 header §audio. P6 §3 (prefix). |
| P6-HANDLE | P6 handle `(gen << 8) \| slot` is a ULONG | P6, P7 | UWORD (G-1, P7 layout): the generation is 8 bits, so the handle fits. | P6 §4.2 (`UWORD handle`). |
| P6-SETTINGS (R7.5) | `AudioQuality` High/Medium/Low and `HFPWideband` as separate ENVARC keys; P7 has `bc_AudioQuality` (STANDARD 0 = 35, HIGH 1 = 53) and `bc_Wideband` | P6, P7 | Stored in `BTConfig`: `bc_AudioQuality` gets `BTAQ_STANDARD 0` (bitpool cap 35), `BTAQ_HIGH 1` (53) and a new `BTAQ_LOW 2` (24); the default is `BTAQ_HIGH`. `bc_Wideband` defaults to 1. The prefs cycle is Low / Standard / High. There are no separate ENVARC keys. | P6 §6.1, R7.5. P7 §BTConfig, prefs. |
| P6-R2.1–R2.3 | BTstack options and pools | P2 | Already in P2's config: `MAX_NR_HCI_CONNECTIONS` 10 counts the SCO link, and L2CAP channels are 24. | — |
| P6-R2.5 | 1 ms run-loop time | P2 | Accepted (P2's timer design). | — |
| P6-R2.8 | BT task priority | P7 | G-7. | — |
| P6-R7.4, R7.8 | Init order; no expunge while open | P7 | Accepted (`lib_OpenCnt`). `aud_get_info()` appears in INFO. | — |
| P6-R7.7 | Installer requires AHI 4 | P7 | Accepted (P7 installer skips audio without AHI). | — |
| P6-LOG | `BT_LOG(..., "aud", ...)` | P6 | `BTMOD_AUD` (G-4). | P6 §8. |
| P5-R1.1 / P6-R5.1 | P5 must avoid channel 2 | P5 | P5 uses `CORE_RFCOMM_CHANNEL_SPP` (1). | — |

### 1.8 P7 — device, tools, build

| ID | Issue | Packages | Resolution | Document changes |
|---|---|---|---|---|
| P7-#1 | `RESIDENT`, `BTOPF_NOSTART` | P7 | Accepted. | — |
| P7-#2 | `GETCONFIG`/`SETCONFIG` | P7 | Accepted. Packages only read `cfg_get()`. | — |
| P7-#3 | Quick list | P7 | Accepted: `GETINFO`, `GETCONFIG`, `SETCONFIG`, `LOGREAD`, `PADREAD`, `NSCMD_DEVICEQUERY`. | — |
| P7-#4 | `RFCSTATUS` | P5, P7 | Removed (P5-C1). | P7 header. |
| P7-#5 | Shutdown and hooks | all | Accepted (G-2). | — |
| P7-#6 | P4 single entry | P4 | Accepted. | — |
| P7-#7 | DOS process | P2, P3 | Accepted (G-7). | — |
| P7-#8 | `sources.cmake` | all | Accepted (G-10). | — |
| P7-#9 | Submodules | P1, P7 | Accepted. See V-1. | — |
| P7-#10 | Globals | P2, P4 | G-5. | — |
| P7-#11 | `port_snoop` file | P2 | P2-SNOOP. | — |
| P7-#12 | License notices | P7 | Accepted. | — |
| P7-#13 | Power-on order | P3 | P3-#1. | — |
| P7-#14 | Latin-1 | P3 | Accepted. | — |

---

## 2. Conflicts that no package raised

| ID | Conflict | Resolution |
|---|---|---|
| X-1 | Duplicate command registrations make device Init fail (P7 rule): `BTCMD_SNOOP` is in P2 and P7; `POWER`, `SETNAME` and `SETSCAN` are in P3 and P7. | P2-SNOOP and P3-CTRL: P7 serves all four. |
| X-2 | Codec numbers swapped: P6 has `CVSD 2 / MSBC 3`, P7 has `MSBC 2 / CVSD 3`. | P6's values (P6-PARAMS). |
| X-3 | `BTSCTL_*` values clash (P7 3 = VOLUME, P6 3 = GETSTATE) and the arguments sit in different places. | P6's (P6-C4). |
| X-4 | `BTSS_*` sets differ (P7 has 5 states, P6 has 8; `STREAMING` is 3 in P7 and 4 in P6). | P6's 8 states. |
| X-5 | `struct BTRfcParams` is defined twice with different layouts (P7 20 bytes, P5 about 76). | P5's (P5-C1). |
| X-6 | `iobt_Handle` is UWORD in P7; P5 and P6 assume ULONG. | UWORD everywhere, 8-bit generation (P5-HANDLE, P6-HANDLE). |
| X-7 | AHI mode file build: P6 uses vasm on `.s`, P7 uses gcc `-c` on `.S` plus objcopy. P6 also wanted its own CMakeLists. | gcc `.S` (P6-C5), `sources.cmake` (G-10). |
| X-8 | Snoop default path `T:` (P2) versus `RAM:` (P7). | `RAM:BoingTooth.btsnoop`. |
| X-9 | Stack paint byte 0xB7 (P2) versus 0xBB (P7). | 0xBB, painted by P7 only (G-6). |
| X-10 | `TimerBase` is defined three times (P2 static, P4 global, P7 global). A `static` after P7's `extern` does not compile. | G-5. |
| X-11 | Audio quality: P6 has 3 levels, P7 has 2. | 3 levels in `bc_AudioQuality` (P6-SETTINGS). |
| X-12 | Visible/pairable timeout default: P3 0 → 180 s, P7 0 = no limit. | 0 = no limit; default value 180 (P3-SCAN). |
| X-13 | Profile `connect` signatures: P4 `(addr, type, handle)`, P5 `(addr)`, P6 `(addr, ULONG profile)`, P3 `(addr, type, connf)`. | P3's (P3-PROFILE). |
| X-14 | SDP creator: P3 `(buf, handle)`, P5 `(buf, size, handle)`; P6 needs 4 records and calls `sdp_register_service` itself. | Indexed creator (P3-PROFILE). |
| X-15 | Battery sources: P6 needs `BTBATT_APPLE`; P7 has HID/BAS/HFP. | Add `BTBATT_APPLE 4`. |
| X-16 | HFP event contents: P7 `Hfp.What` = SCO up/down/gains/button; P6 `action` = answer/hangup/VR/dial/DTMF. SCO up/down and gains already have `STREAM_STATE`/`STREAM_VOLUME`. | `BTEV_HFP` carries P6's actions only: `BTHFP_ANSWER 1, HANGUP 2, VR_ON 3, VR_OFF 4, DIAL 5, DTMF 6`, with `Hfp.Arg`. P7's `BTHFP_SCO_*`, `SPK_GAIN`, `MIC_GAIN` and `BUTTON` are dropped. |
| X-17 | `dc_PadPort` (P7: Amiga port 0–3, AUTO −1, NONE −2) versus P4's slot model (slot 0–4, slot→port mapping in the patch). | `dc_PadSlot` (BYTE): 0 = auto, 1–4 = slot, −1 = never. The slot→port mapping is `bc_PadSlotPort[]`. Prefs cycle: Auto / Slot 1–4 / Never (§4.4). |
| X-18 | `dc_PadMap` (P7 AUTO/ALT) versus P4's `pad_layout`. | `dc_PadLayout`: `BTPADL_AUTO 0, ANDROID 1, SEQUENTIAL 2, DS 3` (P4's layouts). |
| X-19 | P6's `aud_config_changed`/`aud_opener_gone` and P5's `ser_config_changed` are in P7's module table or needed by it, but neither package designed them. | G-2. |
| X-20 | P6 asks P3 for `core_get_acl_handle` and `core_set_link_busy`, which duplicate P3's existing `core_link_handle` and `core_link_power_mode`. | Use the existing ones (P6-C11). |
| X-21 | P2's `port_fatal` posts `BTEV_ERROR` itself with `BTERR_HARDWARE`, bypassing P7's run state. | `dev_report_fatal()` (§1.1a last row). |
| X-22 | P7 wanted `hw_init` to read config; P1 is config-free. | G-11. |
| X-23 | Two different "paired device order" notions: P5's `PAIRED=n` index and the prefs list. | Both use the `LISTPAIRED` pairing order (P3-UNPAIR/LIST). The prefs list shows the same order, so users can count. |
| X-24 | P6 wanted a `port_baud_changed` notification; P2 provides `PortListener`. | P2-R6.x. |

---

## 3. Amendments to `docs/DESIGN.md`

Each block below replaces the whole named section or bullet.

**§2, first bullet — replace with:**

> - **One BT task** inside `boingtooth.device` runs BTstack's run loop. It is a **DOS process**
>   (it needs AmigaDOS for firmware, TLV, device records and snoop) with a 32 KB stack and priority
>   `bc_TaskPri` (default 10). BTstack is single-threaded: every BTstack call happens on this task.
>   **No locking inside the stack.** Start order on the task: `cfg_load` → `hw_set_policy` →
>   `hw_init` → `port_init` → `ctrl_init` → `core_init` → `hid_init` → `ser_init` → `aud_init` →
>   `port_add_signal_source` → `port_run`. Stop order: `aud/ser/hid_shutdown` → `core_shutdown`
>   (HCI power off, 3 s timeout) → `port_stop` → `port_shutdown` → `hw_shutdown`.

**§3, "Toolchain" bullet — replace with:**

> - **Toolchain:** C (gnu99), Bebbo `m68k-amigaos-gcc`, `-m68040 -Os`, NDK 3.1 compatible
>   includes, `-nostdlib`. `src/common/` (P7) builds the static library `btcommon`, which is linked
>   into every binary. It contains `libc_min` (`mem*`, `str*`, `vsnprintf`, `setjmp`/`longjmp`,
>   allocator), logging, errors and settings access. Assembly sources are GNU as `.S`, assembled
>   by gcc; there is no other assembler. English everywhere. Our files carry an MPL-2.0 header.

**§3, "Errors" bullet — replace with:**

> - **Errors:** `src/common/errors.h`: `BTErr` is a `LONG`, `BT_OK` = 0, and failures are negative.
>   The only codes are P7's `BTERR_*` list (`BTERR_x = -BTIOERR_x`), the Exec `IOERR_*` codes and
>   `BTERR_HCI(status)`. Packages use no other names. `io_Error`/`iobt_BTError` follow the public
>   header.

**§3, "Logging" bullet — replace with:**

> - **Logging:** `src/common/log.h` `BT_LOG(level, BTMOD_x, fmt, ...)` writes into a ring buffer
>   read by `C:BoingTooth LOG`. Modules are numeric: DEV, CFG, HW, PORT, STACK, CORE, HID, INPUT,
>   PAD, SER, AUD. BTstack's own `log_*` is routed by P2 with `BTMOD_STACK`.

**§3, "Persistence" bullet — replace with:**

> - **Persistence:** `ENVARC:BoingTooth/`, copied to `ENV:`:
>   - `btstack.tlv`: link keys and LE bonds (P2 back end);
>   - `Devices`: device records and per-device settings (P3);
>   - `BoingTooth.prefs`: global settings, `KEY=VALUE` text (P7). Every global setting lives in
>     `struct BTConfig`. Packages read it with `cfg_get()` and react in `pkg_config_changed()`;
>     only P7 writes it (`BTCMD_SETCONFIG`).
>   - `btserial.config`: btserial unit table (format P5, edited by users).
>
>   Run-time commands (`SETNAME`, `SETSCAN`, `PADPATCH`, `SNOOP`) do not persist anything.

**§5 — replace the table and the paragraph after it with:**

> | Group | Commands | Served by |
> |---|---|---|
> | Controller | `BTCMD_GETINFO` (quick), `BTCMD_POWER`, `BTCMD_SETNAME`, `BTCMD_SETSCAN`, `BTCMD_GETCONFIG` (quick), `BTCMD_SETCONFIG` (quick), `BTCMD_RESIDENT` | P7 (calls `core_power`, `core_set_name`, `core_set_scan`, `core_get_info`) |
> | Discovery | `BTCMD_INQUIRY`, `BTCMD_CANCELINQUIRY` | P3 |
> | Devices | `BTCMD_PAIR`, `BTCMD_UNPAIR`, `BTCMD_LISTPAIRED`, `BTCMD_CONNECT`, `BTCMD_DISCONNECT`, `BTCMD_SETDEVICECONFIG` | P3 (profile connect delegated to P4/P5/P6 through `CoreProfile`) |
> | Pairing UI | pairing requests arrive as events; `BTCMD_PAIRREPLY` answers | P3 |
> | Events | `BTCMD_WAITEVENT` | P7 queues; packages post with `dev_post_event` |
> | Gamepads | `BTCMD_PADREAD` (quick), `BTCMD_PADPATCH` | P4 |
> | Serial | `BTCMD_RFCOPEN`, `BTCMD_RFCCLOSE`, `BTCMD_RFCSETPARAMS` (actions, status, change wait), `CMD_READ`/`CMD_WRITE` on an RFCOMM handle | P5 |
> | Audio | `BTCMD_STREAMOPEN`, `BTCMD_STREAMWRITE`, `BTCMD_STREAMREAD`, `BTCMD_STREAMCTRL`, `BTCMD_STREAMCLOSE` | P6 |
> | Diagnostics | `BTCMD_LOGREAD` (quick), `BTCMD_SNOOP` | P7 (snoop through `port_snoop`) |
>
> Command numbers, argument fields, structures, events and error codes are listed in
> `docs/design/INTEGRATION.md` §4. P7 writes the header from it. Every command is served by exactly
> one package.

**§6.1 — append after the last bullet:**

> - `void hw_shutdown(void)`, `void hw_set_policy(ULONG)` (before `hw_init`), `void hw_quiesce(void)`
>   (any context, before `ColdReboot`), `void hw_set_realtime(BOOL)` (BT task; RX poll period ≤ 1 ms
>   while SCO is active). `hw_init` reads no settings.

**§6.2 — replace the bullets from `port_run` on with:**

> - `void port_run(void)`, `void port_stop(void)`, `void port_shutdown(void)`.
> - `BTErr port_add_signal_source(ULONG sigmask, void (*handler)(ULONG sigs))` (up to 8),
>   `port_remove_signal_source`.
> - `port_set_snoop_path()`, `port_snoop(BOOL)`, `port_get_info(struct PortInfo *)`,
>   `port_add_listener()` (state/baud changes), `port_set_fault_handler()` (P3),
>   `port_clear_failure()`, `port_set_realtime(BOOL)` (forwards to `hw_set_realtime`).
> - SCO: BTstack's `ENABLE_SCO_OVER_HCI` (including its own `0xFC1C`); P6 owns the single SCO
>   packet handler.
> - P2 serves no device command.

**§6.3 — replace the second bullet with:**

> - `core_register_profile(const struct CoreProfile *)`: a profile declares its name (≤ 7
>   characters), one `BTPROF` bit, its transport, an indexed SDP record creator, and the callbacks
>   `connect(addr, type, connf)`, `disconnect`, `device_removed`, `unpairing` and `power`. Profiles
>   report states with `core_profile_state()` and link-power demand with `core_link_power_mode()`.
>   `core_profile_enable()` switches a profile's SDP records on or off. Controller functions
>   (`core_power`, `core_set_name`, `core_set_scan`, `core_get_info`) are called by P7's dispatch.
>   RFCOMM server channels: `CORE_RFCOMM_CHANNEL_SPP` 1, `CORE_RFCOMM_CHANNEL_HFP_AG` 2. Every SDP
>   client query starts from `sdp_client_register_query_callback`.

**§6.4 — replace with:**

> - SCO packets pass through HCI (`ENABLE_SCO_OVER_HCI`). P6 registers the only
>   `hci_register_sco_packet_handler` and moves the packets to and from the stream commands. Frame
>   formats (`BTAudioChunk`, `BTScoRecord`, CVSD little-endian PCM, mSBC H2 frames) are P6's, as
>   listed in INTEGRATION §4.

**§6.5 — replace with:**

> - `struct DevHandler { UWORD dh_Command; UWORD dh_Flags; DevCmdFn dh_Fn; DevAbortFn dh_Abort; }`,
>   with flags `DHF_QUICK`, `DHF_READY` and `DHF_ANY`, and terminated by `{ 0 }`.
> - Handlers return `BT_OK`, `BTERR_*` or `DEV_HELD`. A held request ends with `dev_reply(io, err)`;
>   `dh_Abort` is required for held requests and runs on the BT task.
> - A duplicate command number in two tables is a fatal Init error.
> - Packages with commands export `pkg_init`, `pkg_shutdown`, `pkg_dev_handlers[]` and, where they
>   need them, `pkg_config_changed()` and `pkg_opener_gone(APTR)`. The packages are core (P3),
>   hid (P4), ser (P5) and aud (P6); P1 and P2 export no handlers.
> - Events: `dev_event_init`, `dev_event_addr`, `dev_post_event`, `dev_post_state`,
>   `dev_post_error`, `dev_report_fatal`. Opener identity: `dev_opener(io)`.

---

## 4. Consolidated public API (input for P7's header)

### 4.1 Request conventions

`struct IOBTReq` is 96 bytes, as P7 laid it out: `iobt_Addr[6]`, `iobt_AddrType`, `iobt_Handle`
(UWORD, `BT_NO_HANDLE` 0xFFFF), `iobt_Arg1`, `iobt_Arg2`, `iobt_EventMask`, `iobt_BTError`, and the
private fields. `io_Offset`, where a command uses it, is documented per command.

### 4.2 Commands

| Cmd (`CMD_NONSTD+`) | Name | Owner | Arguments → results |
|---|---|---|---|
| 9 | `BTCMD_GETINFO` (quick) | P7 | `io_Data` = `BTInfo` (256) |
| 10 | `BTCMD_POWER` | P7→P3 | `io_Length` 0/1 |
| 11 | `BTCMD_SETNAME` | P7→P3 | `io_Data` = Latin-1 name |
| 12 | `BTCMD_SETSCAN` | P7→P3 | `io_Length` = `BTSCAN_OFF 0 / CONNECTABLE 1 / VISIBLE 2`; `Arg1` = timeout in s (0 = no limit, max 3600) |
| 13 | `BTCMD_GETCONFIG` (quick) | P7 | `BTConfig`; `Arg1` = 0 / `BTCFGF_DEFAULTS` / `BTCFGF_SAVED` |
| 14 | `BTCMD_SETCONFIG` (quick) | P7 | `BTConfig`; `Arg1` = 0 / `BTCFGF_USE` / `BTCFGF_SAVE` |
| 15 | `BTCMD_RESIDENT` | P7 | `io_Length` 0/1; `Arg1` = `BTRESF_FORCE` |
| 16 | `BTCMD_WAITEVENT` | P7 | `iobt_EventMask`, `io_Data` = `BTEvent[]` → `io_Actual`; `Arg1` = events still queued |
| 17 | `BTCMD_LOGREAD` (quick) | P7 | → `Arg1` = next record, `Arg2` = records lost |
| 18 | `BTCMD_SNOOP` | P7→P2 | `io_Length` 0/1; `io_Data` = path or NULL (`bc_SnoopFile`) |
| 24 | `BTCMD_INQUIRY` | P3 | `Arg1` = s (0 = 10, max 60); `Arg2` = `BTINQF_CLASSIC 1, LE 2, NAMES 4, LIMITED 8` |
| 25 | `BTCMD_CANCELINQUIRY` | P3 | — |
| 26 | `BTCMD_PAIR` | P3 | addr; `Arg1` = `BTPAIRF_MITM 1, INCOMING 2, LE 4, SC 8, PIN16 0x10, PIN0000 0x20, NOCONNECT 0x40` |
| 27 | `BTCMD_UNPAIR` | P3 | addr; `Arg1` = `BTUNPAIRF_ALL 1` |
| 28 | `BTCMD_LISTPAIRED` | P3 | `Arg1` = `BTLISTF_PAIRED/CONNECTED/FOUND`; `BTDeviceInfo[]` → `io_Actual`, `Arg2` = total; pairing order |
| 29 | `BTCMD_CONNECT` | P3 | addr; `Arg1` = `BTPROF` mask (0 = all known) → `iobt_Handle` |
| 30 | `BTCMD_DISCONNECT` | P3 | addr; `Arg1` = `BTPROF` mask (0 = whole link) |
| 31 | `BTCMD_SETDEVICECONFIG` | P3 | addr; `io_Data` = `BTDeviceConfig` |
| 32 | `BTCMD_PAIRREPLY` | P3 | addr; `Arg1` = `BTPR_ACCEPT/REJECT`; `Arg2` = passkey; `io_Data` = PIN; `io_Offset` = request id |
| 40 | `BTCMD_PADREAD` (quick) | P4 | `Arg1` = slot 0..3; `io_Data` = `BTPadState` (80) |
| 41 | `BTCMD_PADPATCH` | P4 | `Arg1` = `BTPP_GET 0 / SET 1`; `io_Data` = `BTPadPatch` (16) |
| 48 | `BTCMD_RFCOPEN` | P5 | addr; `io_Data` = `BTRfcOpen` → `iobt_Handle` |
| 49 | `BTCMD_RFCCLOSE` | P5 | `iobt_Handle` |
| 50 | `BTCMD_RFCSETPARAMS` | P5 | `iobt_Handle`; `io_Data` = `BTRfcParams` (P5 §9.5) |
| 52 | `BTCMD_RFCSERVICE` | P5 | `Arg1` = `BTRFC_SERVER_OPP` 3; `Arg2` = 1 claim / 0 release (second cycle, §7) |
| — | `CMD_READ` / `CMD_WRITE` | P5 | `iobt_Handle`; stream semantics |
| 56 | `BTCMD_STREAMOPEN` | P6 | addr (zero = default); `io_Data` = `BTStreamParams` (40) → `iobt_Handle` |
| 57 | `BTCMD_STREAMWRITE` | P6 | A2DP: one `BTAudioChunk`; HFP: SCO bytes → `io_Actual`, `io_Offset` = `BTWS_*` |
| 58 | `BTCMD_STREAMREAD` | P6 | HFP: `BTScoRecord`s → `io_Actual` |
| 59 | `BTCMD_STREAMCTRL` | P6 | `io_Data` = `BTStreamCtrl`; `BTSCTL_START 1 … REPORTSTATS 9` |
| 60 | `BTCMD_STREAMCLOSE` | P6 | `iobt_Handle` |

Reserved: 19–23, 33–39, 42–47, **51 (was RFCSTATUS)**, 53–55, 61–63. `BTCMD_LAST` = 63.
`NSCMD_DEVICEQUERY` is quick and served by P7.

### 4.3 Events

| Type | Name | Posted by | Union member |
|---|---|---|---|
| 0x0001 | `BTEV_STATE` | P7 (`dev_post_state`, called by P3 on power and scan changes) | `State` |
| 0x0101 | `BTEV_DEVICE_FOUND` | P3 | `Found` |
| 0x0102 | `BTEV_NAME` | P3 | `Name` |
| 0x0103 | `BTEV_INQUIRY_DONE` | P3 | `be_Detail` = count |
| 0x0201 | `BTEV_CONNECTED` | P3 | `Conn` |
| 0x0202 | `BTEV_DISCONNECTED` | P3 | `Conn` |
| 0x0203 | `BTEV_PROFILE_UP` | P3 (from `core_profile_state`) | `Conn`, `be_Profile` |
| 0x0204 | `BTEV_PROFILE_DOWN` | P3 | `Conn`, `be_Profile`, `be_Status` |
| 0x0205 | `BTEV_DEVICE_CHANGED` | P3 | `Device` (`BTDEVCH_ADDED 1, REMOVED 2, UPDATED 3`) |
| 0x0206 | `BTEV_BATTERY` | P4, P6 | `Battery` (`BTBATT_HID 1, BAS 2, HFP 3, APPLE 4`) |
| 0x0301 | `BTEV_PAIR_REQUEST` | P3 | `Pair`, `be_Detail` = request id |
| 0x0302 | `BTEV_PAIR_KEYPRESS` | P3 | `Pair` |
| 0x0303 | `BTEV_PAIR_DONE` | P3 | `be_Status` |
| 0x0304 | `BTEV_PAIR_CANCEL` | P3 | `be_Detail` = request id |
| 0x0401 | `BTEV_PAD_ATTACHED` | P4 | `Pad` |
| 0x0402 | `BTEV_PAD_DETACHED` | P4 | `Pad` |
| 0x0501 | `BTEV_RFC_STATE` | P5 | `Rfc` |
| 0x0502 | `BTEV_RFC_INCOMING` | P5 | `Rfc` |
| 0x0601 | `BTEV_STREAM_STATE` | P6 | `Stream`, `be_Handle` |
| 0x0602 | `BTEV_STREAM_VOLUME` | P6 | `Stream` (volume fields) |
| 0x0603 | `BTEV_HFP` | P6 | `Hfp` |
| 0x0701 | `BTEV_AVRCP_KEY` | P6 | `Avrcp` |
| 0x0801 | `BTEV_ERROR` | P7 (`dev_post_error`, `dev_report_fatal`) | `Error` |

0x0503 is reserved (was `RFC_MODEM`). The event classes and masks are unchanged.

Pairing methods: `BTPAIRM_NUMERIC 1, PASSKEY_DISPLAY 2, PASSKEY_ENTRY 3, PIN 4, JUSTWORKS 5,
AUTHORIZE 6`. Pairing flag (event): `BTPAIRF_TYPEONDEVICE 0x80`.

Union members that change (all others stay as P7 wrote them; the union stays 68 bytes):

```c
struct { UBYTE Slot; BYTE Port; UBYTE NumButtons; UBYTE NumAxes; UBYTE Layout; UBYTE Pad;
         UWORD Vendor; UWORD Product; UWORD Pad2; char Name[32]; } Pad;
struct { UBYTE State; UBYTE Channel; UBYTE Incoming; UBYTE Pad; UWORD MaxFrame; UWORD Pad2; } Rfc;
               /* State = BTRFC_STATE_*; close reason in be_Status/be_Detail */
struct { UBYTE Kind; UBYTE State; UBYTE Codec; UBYTE Channels; ULONG SampleRate;
         UBYTE What; UBYTE Volume; UBYTE VolMax; UBYTE Pad; } Stream;
               /* What: 0 speaker/A2DP volume, 1 microphone; VolMax 127 or 15 */
struct { UBYTE What; UBYTE Arg; UWORD Pad; } Hfp;      /* BTHFP_ANSWER 1 .. DTMF 6 */
struct { UBYTE Op; UBYTE Pressed; UWORD Pad; } Avrcp;  /* AVRCP operation id */
```

### 4.4 Structure changes

- **`struct BTConfig`** (256 bytes): replace `bc_Reserved[60]` at 196 with:

  | Offset | Field | Meaning |
  |---|---|---|
  | 196 | `UBYTE bc_PadSlotPort[4]` | slot → Amiga port |
  | 200 | `UBYTE bc_PadPortMode[4]` | merge / replace |
  | 204 | `UBYTE bc_KeyRepeat` | default 1 |
  | 205 | `UBYTE bc_SerialService` | default 1 |
  | 206 | `UBYTE bc_Pad[2]` | |
  | 208 | `UBYTE bc_Reserved[48]` | must be 0 |

  Other changes:
  - `BTAQ_LOW 2` added; `bc_AudioQuality` defaults to `BTAQ_HIGH`.
  - `bc_VisibleTimeout` defaults to 180.
  - `bc_TaskPri` defaults to 10.
  - New prefs-file keys: `PADPORTS`, `PADMODES`, `KEYREPEAT`, `SERIALSERVICE`.
- **`struct BTDeviceConfig`** (32 bytes): the fields are unchanged except two renames:
  - `dc_PadPort` → `BYTE dc_PadSlot` (0 auto, 1–4, −1 never);
  - `dc_PadMap` → `UBYTE dc_PadLayout` (`BTPADL_AUTO 0, ANDROID 1, SEQUENTIAL 2, DS 3`).

  New flags `BTDCF_SWAP_ALTGUI` and `BTDCF_PAD_SWAP_AB` are added after P7's existing flags.
- **`struct BTPadState`** (80 bytes):

  | Offset | Field |
  |---|---|
  | 0 | `UBYTE ps_Slot` |
  | 1 | `UBYTE ps_Flags` (connected, …) |
  | 2 | `BYTE ps_Port` |
  | 3 | `UBYTE ps_Layout` |
  | 4 | `ULONG ps_Buttons` (`BTPAD_B_*` normalised, from P4) |
  | 8 | `UBYTE ps_Hat` |
  | 9 | `UBYTE ps_Battery` |
  | 10 | `UWORD ps_Vendor` |
  | 12 | `UWORD ps_Product` |
  | 14 | `UWORD ps_Pad` |
  | 16 | `WORD ps_Axes[6]` |
  | 28 | `UWORD ps_JoyPort` |
  | 30 | `UWORD ps_Seq` |
  | 32 | `UBYTE ps_Addr[6]` |
  | 38 | `UWORD ps_Pad2` |
  | 40 | `char ps_Name[32]` |
  | 72 | `ULONG ps_Reserved[2]` |

- **`struct BTPadPatch`** (16 bytes): P4's layout, verbatim.
- **RFCOMM:** P5 §9.5 verbatim (`BTRfcOpen`, `BTRfcParams`, `BTRfcPortCfg`, `BTRFC*`).
- **Audio:** P6 §3 verbatim, with the `sp_` prefix for `BTStreamParams` and `ULONG
  sp_Reserved2` at offset 36 (40 bytes in total).
- **Errors:** P7's list 1..23 as is; no new codes.

---

## 5. Items needing a user decision

**Decided by the user (2026-12-09) — these override the recommendations below:**

- **U-1 → D16:** interrupts on both Pi 3 and Pi 4, chosen by detected SoC (legacy ARM interrupt
  controller on BCM2837, GIC-400 via `gic400.library` on BCM2711), enabled by default; polling
  remains the fallback when the interrupt self-test fails. No `LEGACYIRQ` switch. P1 builds both paths.
- **U-2 → D17:** a local `.patch` (`patches/btstack/0001-avdtp-acceptor-big-endian-offset.patch`),
  applied by the build to a copy of `avdtp_acceptor.c` in the build tree; the submodule stays
  untouched and the pin does not move. P7's CMake applies every patch in `patches/btstack/`.
- **U-3 → D9 changed:** the reboot combination is **Ctrl + Alt + Del** (either Ctrl, either Alt,
  Delete). The GUI-key combination is dropped. P4 updates its key handling; `bc_RebootKeys` still
  turns it off.
- **U-4 → D18:** AHI SDK headers from Bebbo's toolchain (option (a)); V-2 must confirm it exists.

**U-1 — Legacy ARMCTRL interrupts on Pi 3 (P1-CI-1).**
STUDY §4.4 and AGENTS.md allow interrupts only with `gic400.library`. P1 found that upstream
`VideoCore.card` takes GPU interrupts through the BCM2837 legacy controller on Pi 3.

Options:
- (a) Keep the rule: polling or DMA only on Pi 3, and the code is not built.
- (b) Build the path, off by default. A `START LEGACYIRQ` switch enables it for F5 tests on the
  3A+; it becomes the default only after the user approves it on the evidence.
- (c) Enable it by default with P1's self-test fallback.

**Recommendation: (b).** The rule holds by default, and the hardware question gets answered in F5.

**U-2 — BTstack pin move for the `avdtp_acceptor.c` big-endian bug (P2-C1, D15).**

Options:
- (a) Report the bug upstream with the one-line fix, and move the pin as a separate deliberate
  change once it is merged, before F5 test 9.
- (b) Stay on `808474196` and accept that sinks which configure or start the stream themselves
  fail (P6 is initiator-first).
- (c) Patch BTstack locally. This breaks D15 and is not recommended.

**Recommendation: (a).** Use (b) until the fix is merged.

**U-3 — Menu/Application key also completes the D9 reboot combination (P4-#7).**

Options:
- (a) Accept it: Ctrl + Left GUI + (Right GUI or Menu). This works on keyboards with no Right GUI
  key.
- (b) Veto it: only 0xE7 counts as Right GUI.

**Recommendation: (a).** The documented combination does not change, and `bc_RebootKeys` can still
turn it off.

**U-4 — AHI SDK headers as a build dependency (P6-C5).**
The AHI driver needs `devices/ahi.h` and `libraries/ahi_sub.h`. vasm is no longer needed (P6-C5
resolution).

Options:
- (a) Require Bebbo's toolchain with its AHI SDK option; CI installs it the same way.
- (b) Vendor the AHI SDK headers as a new submodule.
- (c) Write our own minimal header with the needed constants and structures.

**Recommendation: (a)**, if V-2 confirms that the option exists. Otherwise use (b), after the AHI
license check.

---

## 6. UNVERIFIED items that block F3/F4

These are not F5 hardware questions; each must be settled before the header or `.c` work that
depends on it.

- **V-1 — Emu68-tools resource headers.** Confirm that `mailbox.resource`, `devicetree.resource`
  and `gic400.library` provide SFD/FD and proto files that Bebbo's `sfdc` (or `fd2pragma`) turns
  into inline headers. Also confirm the exact names of `MB_RawCommand` and the devicetree
  functions that P1 uses. This blocks P1's F3 `hw_*` headers and P7's CMake.
- **V-2 — AHI SDK.** Confirm that the toolchain option exists, and get the exact values of the
  `AHIDB_*` / `AHIST_*` / `AHISF_*` constants and the `AHIAudioCtrlDrv` layout P6 uses. This
  blocks P6's `ahi/` F3 headers, `BOINGTOOTH.S`, and U-4.
- **V-3 — BTstack API names at `808474196`.** Several functions named in the P3–P6 designs must be
  checked by grep before the F3 headers are written:
  - P6: `avrcp_target_set_now_playing_info`, `a2dp_source_reconfigure_stream_sampling_frequency`,
    `avdtp_source_register_delay_reporting_category`, `hfp_ag_init_*` argument lists,
    `hci_get_sco_packet_length_for_connection`;
  - P5: `rfcomm_query_port_configuration`, `rfcomm_event_port_configuration_get_*`;
  - P3: `att_server_init` with a NULL callback, `gap_set_security_level`;
  - P4: the DIS client entry points;
  - the `ENABLE_EXPLICIT_*` option names in P2's config.

  Any mismatch is fixed in the owning package's design, not in BTstack.
- **V-4 — Bluedroid decoder byte order.** Confirm that `-D__BIG_ENDIAN__=1` is the define the
  decoder's `oi_cpu_dep.h` / `oi_stddefs.h` actually test, and that the encoder needs nothing.
  This blocks `ahi/sources.cmake` `AHI_DEFINES`.
- **V-5 — `setjmp`/`longjmp` in `libc_min`.** Confirm the register set for Bebbo's ABI (a5 frame
  pointer, a6 library base, FPU registers with `-m68040`), so `port_fatal` restores the run-loop
  context correctly. This blocks P7's `libc_min` F3/F4 and P2's `port_fatal`.

### Results of V-1..V-5 (checked 2026-12-09) — all resolved, F3 unblocked

- **V-1 — resolved.** Emu68-tools pins: `mailbox.resource` `b6ed22d` and `devicetree.resource`
  `064095a` ship `sfd/*.sfd` only (P7 generates `proto`/`inline`/`clib` with `sfdc`);
  `gic400.library` `b9b0b00` (branch `emu68rom`, MPL-2.0) ships `sfd/gic400.sfd` and ready
  `include/{proto,inline,clib}`. Every name P1 uses exists with these registers:
  `MB_RawCommand(A0)`, `MB_GetClockRate(D0)`, `MB_SetGPIOState(D0,D1)`, `DT_OpenKey(A0)`,
  `DT_CloseKey(A0)`, `DT_GetChild(A0,A1)`, `DT_FindProperty(A0,A1)`, `DT_GetPropLen(A0)`,
  `DT_GetPropValue(A0)`, `AddIntServerEx(D0,D1,D2,A1)`, `RemIntServerEx(D0,A1)`, `DisableInt(D0)`,
  `EnableInt(D0)`. The Pi 3 path (D16) matches upstream `VideoCore.card` `src/vblank.c`: ARMCTRL at
  bus 0x7E00B200, ENABLE_1 +0x10 / DISABLE_1 +0x1C, bank 2 at +4, IRQ number `bank << 5 | bit`,
  handler on `INTB_EXTER` returning with Z set (chain shared with CIA-B). UART0 = `<2 25>` = 0x59.
- **V-2 — resolved.** Bebbo's amiga-gcc has `sdk/ahi.sdk` (AHI 6.0, from Aminet
  `driver/audio/m68k-amigaos-ahidev.lha`, sha256 `de357187…a7ec`), installed with `make sdk=ahi`.
  It provides `devices/ahi.h`, `libraries/ahi_sub.h`, `clib`/`defines`/`pragmas`, and the asm
  `devices/ahi.i`, `libraries/ahi_sub.i`. Every AHI name P6 uses (`AHIDB_*` ×27, `AHIC_*` ×5,
  `AHISF_*` ×8, `AHIST_S16S`, `AHIS_UNKNOWN`, `AHIE_OK`, the `ahiac_*` fields) exists in AHI 6.
  Values are **not** copied into our files: they always come from the SDK headers. CI: the
  `amigadev/crosstools` image is not known to include the AHI SDK, so the CI job runs the
  toolchain's `sdk=ahi` step (or unpacks the same Aminet archive, checked against the sha256)
  before configuring. The mode file is C/`.S` through gcc using `devices/ahi.h` (no vasm).
- **V-3 — resolved, no mismatch.** At `808474196` these exist: `avrcp_target_set_now_playing_info`,
  `a2dp_source_reconfigure_stream_sampling_frequency`,
  `avdtp_source_register_delay_reporting_category`, `hci_get_sco_packet_length_for_connection`,
  `rfcomm_query_port_configuration`, `rfcomm_event_port_configuration_get_{rfcomm_cid, remote,
  baud_rate, data_bits, stop_bits, parity, flow_control, xon, xoff}`, `gap_set_security_level`
  (`gap.h`), `device_information_service_client_query`. `hfp_ag_init(uint8_t rfcomm_channel_nr)`,
  `hfp_ag_init_codecs(uint8_t, const uint8_t *)`, `hfp_ag_init_supported_features(uint32_t)`,
  `hfp_ag_init_ag_indicators(int, const hfp_ag_indicator_t *)`,
  `hfp_ag_init_hf_indicators(int, const hfp_generic_status_indicator_t *)`,
  `hfp_ag_init_call_hold_services(int, const char *[])`. `att_server_init(db, NULL, NULL)` is safe:
  `att_server.c` checks the read callback for NULL; the only assert on it needs
  `ENABLE_ATT_DELAYED_RESPONSE`, which P2's config must **not** define. All four
  `ENABLE_EXPLICIT_*` names used by the designs exist.
- **V-4 — resolved.** `oi_cpu_dep.h` tests `__BIG_ENDIAN__` / `__LITTLE_ENDIAN__` and otherwise
  **falls back to little-endian**; m68k gcc defines neither, so `-D__BIG_ENDIAN__=1` is required.
  It is used once (`decoder-private.c:237`). It is needed by the mSBC decoder (HFP microphone),
  not only by A2DP. The encoder has no byte-order switch and takes native `int16_t` PCM. No other
  BTstack file tests these macros, so the define is limited to the bluedroid decoder sources.
- **V-5 — resolved.** Bebbo's m68k ABI: scratch `d0-d1`, `a0-a1`, `fp0-fp1`; preserved `d2-d7`,
  `a2-a6` (a5 frame pointer when used, a6 library base), `fp2-fp7`; `a7` = SP. `-m68040` means
  hard float, so gcc may keep values in `fp2-fp7`. `jmp_buf` = return PC, `d2-d7`, `a2-a7`
  (`movem.l`), `fp2-fp7` (`fmovem.x`, 6 × 12 bytes) and `fpcr`; `longjmp` returns `val ? val : 1`
  in `d0`. P2's note "fp registers not needed" is superseded (G-8).

---

## 7. Second cycle: file exchange (approved 2026-12-10)

Decisions X0–X14 (X14: OPP only in this cycle, FTP deferred): [../STUDY-FILES.md](../STUDY-FILES.md). Package designs:
[P5-serial.md](P5-serial.md) §16 (server channels), [P7-device-tools.md](P7-device-tools.md) §15
(weak openers) and [P8-obex.md](P8-obex.md) (`C:BTObex`). This
section is binding over both, as §1–§6 are over the first-cycle designs.

### 7.1 Public API additions (`include/devices/boingtooth.h`, P7 writes them from P5 §16.6)

| Item | Value | Owner |
|---|---|---|
| `BTCMD_RFCSERVICE` | `CMD_NONSTD + 43` (52), `DHF_READY`, never held | P5 |
| `BTPROFB_OPP` | 7 (`BTPROF_OPP` = 0x0080); bit 8 reserved for FTP (X14) | P5 |
| `BTRFCF_SERVER` | `0x0008` in `ro_Flags` (listen only) | P5 |
| `BTRFC_SERVER_SPP` / `_OPP` | 1 / 3 (channel 4 reserved for FTP, X14) | P5 |
| `BTOPB_WEAK` / `BTOPF_WEAK` | open flag bit 1: never starts the stack, never keeps it running (P7 §15, X12) | P7 |
| `BOINGTOOTH_API_VERSION` | 2 | P7 |

No structure, event or error code is added or changed. `BTEV_PROFILE_UP/DOWN` and
`BTEV_RFC_STATE` carry the new profile bits for OBEX channels; `BTEV_RFC_INCOMING` stays SPP only.

### 7.2 Internal additions

- `src/core/core.h` (P3): `CORE_RFCOMM_CHANNEL_OPP 3` (and a comment: 4 reserved for FTP). The
  comment of `CORE_MAX_PROFILES` lists `opp` among the 8 (6 used). Nothing else in P3 changes.
- `prefs/devwin.c` (P7): the profile name table gains `"OPP"`.
- `src/device/dev.h`, `device.c`, `ctrl.c`, `dispatch.c`, `task.c` (P7): weak openers, P7 §15.
- `CMakeLists.txt` (P7): `include(obex/sources.cmake)`, target `bt_obex` (output `C/BTObex`),
  installed with the other programs.
- `install/Install-BoingTooth` (P7): P8 §11.
- P8 links `btcommon` and compiles `tools/btclient.c` and `tools/startup.c`/`tools/entry.S` as
  `C:BoingTooth` does; those files are not changed.

### 7.3 Resolutions

| ID | Issue | Resolution |
|---|---|---|
| X-1 | A program that is not `btserial.device` must not get SPP connections, and vice versa. | Listener matching by server channel (P5 §16.5). |
| X-2 | Who applies trust to OBEX connections. | P8, from `BTCMD_LISTPAIRED` (`BTDF_TRUSTED`); P5 only checks claim and listener. Pairing and encryption are still enforced below by P3's security level 2. |
| X-3 | Claims lost at a stack STOP/START while the client stays open. | Claim is idempotent; P8 re-claims on every `BTEV_STATE` with `BTCTRL_WORKING`. |
| X-4 | `BTCMD_DISCONNECT` with `BTPROF_SPP` closing OBEX channels. | Profile disconnects act on channels of their own service only. |
| X-6 | `btc_open` refuses a device whose `lib_Version` is below `BOINGTOOTH_API_VERSION`; with API 2 every client built from the new header would refuse a version 1 device. | Project version 2.0.0 (`CMakeLists.txt`): `boingtooth.device` and `btserial.device` report `lib_Version` 2. |
| X-5 | A resident server would block a plain `BoingTooth STOP` (`BTIOERR_INUSE`) and keep the stack alive. | Weak openers (P7 §15); `SERVE` opens weak and polls `GETINFO` while stopped (P8 §4.1). |

