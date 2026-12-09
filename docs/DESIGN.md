# BoingTooth — design (phase F2)

This file is the **contract** between the work packages. It fixes the architecture, the package
boundaries, which package owns which files, and the interfaces packages use to talk to each other.
Each package's detailed design lives in `docs/design/Pn-<name>.md`, written by that package.
**[design/INTEGRATION.md](design/INTEGRATION.md) is binding over the package designs**: where a
package design says otherwise, INTEGRATION.md wins (its §1 lists every resolution, §4 the final
public API, §5 the user's decisions D16–D18).

Inputs: [STUDY.md](STUDY.md) (decisions in §2, BTstack in §5), [research/](research/), `AGENTS.md`,
BTstack in `third_party/btstack` (pinned; never modified).
Method reminder: every file is written once, final, with all features (STUDY §7).

## 1. Binaries

| Binary | Install path | Contents |
|---|---|---|
| `boingtooth.device` | `DEVS:` | Pi hardware layer, BTstack port, BTstack (HCI, L2CAP, SDP, SM, GATT client, RFCOMM, HID host, HIDS host, A2DP source, AVRCP target, HFP AG), Amiga glue (input injection, gamepads, serial and audio channels), public device API |
| `boingtooth.audio` | `DEVS:AHI/` | AHI driver: PCM in/out, SBC encoding and mSBC/CVSD coding using BTstack's codec files; talks to `boingtooth.device` only through the public API |
| `btserial.device` | `DEVS:` | `serial.device`-compatible device on top of RFCOMM/SPP through the public API |
| `C:BTObex` | `C:` | OBEX file exchange (Object Push, receive and send; FTP studied but deferred) on top of RFCOMM channels through the public API; compiles BTstack's OBEX parser/builder (second cycle, [STUDY-FILES.md](STUDY-FILES.md), [design/P8-obex.md](design/P8-obex.md)) |
| `C:BoingTooth` | `C:` | `START` (from `S:User-Startup`), `STOP`, `INFO`, `LOG`, `SNOOP` |
| `BoingTooth` (prefs) | `SYS:Prefs/` | GadTools preferences: search, pair, forget, per-device settings, gamepad patch on/off |
| AHI mode file | `DEVS:AudioModes/` | `boingtooth.audio` modes |
| Firmware | `DEVS:Firmware/BoingTooth/` | `.hcd` files (subject to the EULA, STUDY §9.8) |
| Installer | — | Amiga `Installer` script, adds the `S:User-Startup` line, ships BTstack's `LICENSE` |

## 2. Run-time model

- **One BT task** inside `boingtooth.device` runs BTstack's run loop. It is a **DOS process**
  (it needs AmigaDOS for firmware, TLV, device records and snoop) with a 32 KB stack and priority
  `bc_TaskPri` (default 10). BTstack is single-threaded: every BTstack call happens on this task.
  **No locking inside the stack.** Start order on the task: `cfg_load` → `hw_set_policy` →
  `hw_init` → `port_init` → `ctrl_init` → `core_init` → `hid_init` → `ser_init` → `aud_init` →
  `port_add_signal_source` → `port_run`. Stop order: `aud/ser/hid_shutdown` → `core_shutdown`
  (HCI power off, 3 s timeout) → `port_stop` → `port_shutdown` → `hw_shutdown`.
- The run loop (our port, P2) waits on Exec signals: UART/DMA/interrupt/poll events from the
  hardware layer, `timer.device` for BTstack timers, and the device's message port.
- Client programs use only the **public device API** (§5). `BeginIO` runs in the caller's
  context and only queues the request to the BT task (except the quick-safe commands of §5).
- Each package registers its own BTstack packet handlers (`hci_add_event_handler`, profile
  `*_register_packet_handler`) and its device-command handlers (§6.5). Packages never call each
  other's BTstack handlers.
- Input injection (`input.device`) is done from the BT task. The `ReadJoyPort` patch runs in the
  caller's context and reads a **lock-free double-buffered snapshot** written by the BT task.
- **Audio data path:** `boingtooth.audio` does the codec work (SBC encode for A2DP, mSBC/CVSD for
  HFP) by compiling BTstack's codec files into the AHI driver; it exchanges *encoded* frames with
  the device through the stream commands. The device only moves frames (`a2dp_source` media
  packets, SCO packets).

## 3. Shared conventions (every package)

- **Toolchain:** C (gnu99), Bebbo `m68k-amigaos-gcc`, `-m68040 -Os`, NDK 3.1 compatible
  includes, `-nostdlib`. `src/common/` (P7) builds the static library `btcommon`, which is linked
  into every binary. It contains `libc_min` (`mem*`, `str*`, `vsnprintf`, `setjmp`/`longjmp`,
  allocator), logging, errors and settings access. Assembly sources are GNU as `.S`, assembled
  by gcc; there is no other assembler. English everywhere. Our files carry an MPL-2.0 header.
- **BTstack configuration:** one `btstack_config.h` (owned by P2) enables exactly the features of
  STUDY D1; buffer and pool sizes for 7 connections; `HAVE_EMBEDDED_TIME_MS` style time source from
  our port.
- **Byte order:** use BTstack's `little_endian_*` / `big_endian_*` helpers for packets;
  `src/common/mmio.h` (`rd32le`/`wr32le`, barriers) for Pi registers. Never cast packet bytes to
  multi-byte structs.
- **Errors:** `src/common/errors.h`: `BTErr` is a `LONG`, `BT_OK` = 0, and failures are negative.
  The only codes are P7's `BTERR_*` list (`BTERR_x = -BTIOERR_x`), the Exec `IOERR_*` codes and
  `BTERR_HCI(status)`. Packages use no other names. `io_Error`/`iobt_BTError` follow the public
  header.
- **Logging:** `src/common/log.h` `BT_LOG(level, BTMOD_x, fmt, ...)` writes into a ring buffer
  read by `C:BoingTooth LOG`. Modules are numeric: DEV, CFG, HW, PORT, STACK, CORE, HID, INPUT,
  PAD, SER, AUD. BTstack's own `log_*` is routed by P2 with `BTMOD_STACK`.
- **Persistence:** `ENVARC:BoingTooth/`, copied to `ENV:`:
  - `btstack.tlv`: link keys and LE bonds (P2 back end);
  - `Devices`: device records and per-device settings (P3);
  - `BoingTooth.prefs`: global settings, `KEY=VALUE` text (P7). Every global setting lives in
    `struct BTConfig`. Packages read it with `cfg_get()` and react in `pkg_config_changed()`;
    only P7 writes it (`BTCMD_SETCONFIG`).
  - `btserial.config`: btserial unit table (format P5, edited by users).

  Run-time commands (`SETNAME`, `SETSCAN`, `PADPATCH`, `SNOOP`) do not persist anything.
- **Naming:** functions `pkg_verb_noun` with the package prefix (§4); public symbols prefixed `BT`.

## 4. Work packages

Each package owns its files exclusively. No package edits another's files or anything in
`third_party/btstack`. Needs not covered here go in the package design's "Requirements on other
packages"; the integrator resolves them in this contract.

| Pkg | Name | Prefix | Owns | Depends on |
|---|---|---|---|---|
| P1 | Pi hardware platform | `hw_` | `src/hw/` | common |
| P2 | BTstack port | `port_` | `src/port/` (incl. `btstack_config.h`) | P1, BTstack, common |
| P3 | Stack core: GAP, pairing, devices | `core_` | `src/core/` | P2, BTstack |
| P4 | HID and input | `hid_`, `inp_`, `pad_` | `src/hid/`, `src/input/` | P3, BTstack |
| P5 | Serial | `ser_` | `src/serial/`, `btserial/` | P3, BTstack, public API |
| P6 | Audio | `aud_` | `src/audio/`, `ahi/` | P3, P2 (SCO), BTstack, public API |
| P8 | File exchange (second cycle) | `obx_` | `obex/` | public API, `tools/btclient.c` (unchanged), BTstack OBEX files, common |
| P7 | Device, tools, build | `dev_`, `cfg_` | `src/device/`, `src/common/`, `include/`, `tools/`, `prefs/`, `install/`, `CMakeLists.txt`, `cmake/`, `.github/`, `LICENSE`, `README.md` | hosts all |

## 5. Public device API (`include/devices/boingtooth.h`, written by P7)

`boingtooth.device`, unit 0, standard Exec device. Requests use `struct IOBTReq` (extends
`IOStdReq` with address, handle and event fields; layout fixed by P7). Command numbers are
assigned by P7; semantics are fixed here:

| Group | Commands | Served by |
|---|---|---|
| Controller | `BTCMD_GETINFO` (quick), `BTCMD_POWER`, `BTCMD_SETNAME`, `BTCMD_SETSCAN`, `BTCMD_GETCONFIG` (quick), `BTCMD_SETCONFIG` (quick), `BTCMD_RESIDENT` | P7 (calls `core_power`, `core_set_name`, `core_set_scan`, `core_get_info`) |
| Discovery | `BTCMD_INQUIRY`, `BTCMD_CANCELINQUIRY` | P3 |
| Devices | `BTCMD_PAIR`, `BTCMD_UNPAIR`, `BTCMD_LISTPAIRED`, `BTCMD_CONNECT`, `BTCMD_DISCONNECT`, `BTCMD_SETDEVICECONFIG` | P3 (profile connect delegated to P4/P5/P6 through `CoreProfile`) |
| Pairing UI | pairing requests arrive as events; `BTCMD_PAIRREPLY` answers | P3 |
| Events | `BTCMD_WAITEVENT` | P7 queues; packages post with `dev_post_event` |
| Gamepads | `BTCMD_PADREAD` (quick), `BTCMD_PADPATCH` | P4 |
| Serial | `BTCMD_RFCOPEN`, `BTCMD_RFCCLOSE`, `BTCMD_RFCSETPARAMS` (actions, status, change wait), `BTCMD_RFCSERVICE` (claim the OPP server channel, second cycle), `CMD_READ`/`CMD_WRITE` on an RFCOMM handle | P5 |
| Audio | `BTCMD_STREAMOPEN`, `BTCMD_STREAMWRITE`, `BTCMD_STREAMREAD`, `BTCMD_STREAMCTRL`, `BTCMD_STREAMCLOSE` | P6 |
| Diagnostics | `BTCMD_LOGREAD` (quick), `BTCMD_SNOOP` | P7 (snoop through `port_snoop`) |

Command numbers, argument fields, structures, events and error codes are listed in
`docs/design/INTEGRATION.md` §4. P7 writes the header from it. Every command is served by exactly
one package.

## 6. Internal interfaces

Providers write these headers in F3. Names and meaning are fixed here; argument details may be
refined by the provider without changing meaning.

### 6.1 P1 → P2 (`src/hw/hw.h`)
- `BTErr hw_init(void)` — locate peripherals (device tree, per-model fallback), select transport: DMA, then interrupts by SoC (legacy controller on BCM2837, GIC-400 via `gic400.library` on BCM2711, STUDY D16), polling as fallback.
- `BTErr hw_power(BOOL on)`, `BOOL hw_power_shared(void)` — chip power line, shared-line rules (STUDY §4.2).
- `BTErr hw_uart_open(ULONG baud)`, `BTErr hw_uart_set_baud(ULONG baud)`, `void hw_uart_close(void)`.
- Block transfers, BTstack-style: `hw_uart_send_block(const UBYTE *buf, UWORD len)` and
  `hw_uart_receive_block(UBYTE *buf, UWORD len)`, completion through callbacks set with
  `hw_uart_set_callbacks(void (*sent)(void), void (*received)(void))`, called **on the BT task**.
- `ULONG hw_signals(void)` / `void hw_service(ULONG sigs)` — signals for the run loop and the service
  routine that runs completions.
- `void hw_get_info(struct HWInfo *)`, `BTErr hw_get_bdaddr_seed(UBYTE out[6])`.
- `void hw_shutdown(void)`, `void hw_set_policy(ULONG)` (before `hw_init`), `void hw_quiesce(void)`
  (any context, before `ColdReboot`), `void hw_set_realtime(BOOL)` (BT task; RX poll period ≤ 1 ms
  while SCO is active). `hw_init` reads no settings.

### 6.2 P2 → P3/P6/P7 (`src/port/port.h`)
- `BTErr port_init(void)` — run loop, UART driver, `hci_init` with H4 transport and the Broadcom
  chipset driver, firmware lookup in `DEVS:Firmware/BoingTooth/`, BD_ADDR handling, TLV and
  `hci_dump` back ends. Does not power on.
- `void port_run(void)`, `void port_stop(void)`, `void port_shutdown(void)`.
- `BTErr port_add_signal_source(ULONG sigmask, void (*handler)(ULONG sigs))` (up to 8),
  `port_remove_signal_source`.
- `port_set_snoop_path()`, `port_snoop(BOOL)`, `port_get_info(struct PortInfo *)`,
  `port_add_listener()` (state/baud changes), `port_set_fault_handler()` (P3),
  `port_clear_failure()`, `port_set_realtime(BOOL)` (forwards to `hw_set_realtime`).
- SCO: BTstack's `ENABLE_SCO_OVER_HCI` (including its own `0xFC1C`); P6 owns the single SCO
  packet handler.
- P2 serves no device command.

### 6.3 P3 → P4/P5/P6/P7 (`src/core/core.h`)
- `BTErr core_init(void)` — `l2cap_init`, `sdp_init`, `sm_init`, `rfcomm_init`, `gatt_client_init`,
  LE device DB on TLV, GAP defaults (name, class of device, SSP, IO capabilities, scan modes),
  then powers on. Called after `port_init`, before profile packages' init.
- `core_register_profile(const struct CoreProfile *)`: a profile declares its name (≤ 7
  characters), one `BTPROF` bit, its transport, an indexed SDP record creator, and the callbacks
  `connect(addr, type, connf)`, `disconnect`, `device_removed`, `unpairing` and `power`. Profiles
  report states with `core_profile_state()` and link-power demand with `core_link_power_mode()`.
  `core_profile_enable()` switches a profile's SDP records on or off. Controller functions
  (`core_power`, `core_set_name`, `core_set_scan`, `core_get_info`) are called by P7's dispatch.
  RFCOMM server channels: `CORE_RFCOMM_CHANNEL_SPP` 1, `CORE_RFCOMM_CHANNEL_HFP_AG` 2,
  `CORE_RFCOMM_CHANNEL_OPP` 3 (P5, second cycle; 4 reserved for FTP). Every SDP
  client query starts from `sdp_client_register_query_callback`.
- Device records (name, address, type, paired, trusted, profiles, per-device settings) and the
  auto-reconnect policy.
- Pairing: turns BTstack SSP/SM events into public pairing events and applies `BTCMD_PAIRREPLY`.

### 6.4 P2 → P6 SCO, P6 ↔ `boingtooth.audio`
- SCO packets pass through HCI (`ENABLE_SCO_OVER_HCI`). P6 registers the only
  `hci_register_sco_packet_handler` and moves the packets to and from the stream commands. Frame
  formats (`BTAudioChunk`, `BTScoRecord`, CVSD little-endian PCM, mSBC H2 frames) are P6's, as
  listed in INTEGRATION §4.

### 6.5 Device dispatch (`src/device/dispatch.h`, P7)
- `struct DevHandler { UWORD dh_Command; UWORD dh_Flags; DevCmdFn dh_Fn; DevAbortFn dh_Abort; }`,
  with flags `DHF_QUICK`, `DHF_READY` and `DHF_ANY`, and terminated by `{ 0 }`.
- Handlers return `BT_OK`, `BTERR_*` or `DEV_HELD`. A held request ends with `dev_reply(io, err)`;
  `dh_Abort` is required for held requests and runs on the BT task.
- A duplicate command number in two tables is a fatal Init error.
- Packages with commands export `pkg_init`, `pkg_shutdown`, `pkg_dev_handlers[]` and, where they
  need them, `pkg_config_changed()` and `pkg_opener_gone(APTR)`. The packages are core (P3),
  hid (P4), ser (P5) and aud (P6); P1 and P2 export no handlers.
- Events: `dev_event_init`, `dev_event_addr`, `dev_post_event`, `dev_post_state`,
  `dev_post_error`, `dev_report_fatal`. Opener identity: `dev_opener(io)`.

## 7. Phases inside the packages

- **F2 (now):** each package writes `docs/design/Pn-<name>.md`: every file and function, data
  structures, state machines, which BTstack APIs it uses (with file names in
  `third_party/btstack/src`), timing, error handling, F5 test points on a Pi 3A+, "Requirements on
  other packages", "Contract issues".
- **F3:** headers. P7 first (`src/common/`, public header), then the others.
- **F4:** `.c` files, in dependency order (Sonnet agents).
- The integrator reviews every design for conflicts with this contract before F3.
