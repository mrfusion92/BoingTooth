# BoingTooth — design (phase F2)

This file is the **contract** between the work packages. It fixes the architecture, the package
boundaries, which package owns which files, and the interfaces packages use to talk to each other.
Each package's detailed design lives in `docs/design/Pn-<name>.md`, written by that package.

Inputs: [STUDY.md](STUDY.md) (decisions in §2, BTstack in §5), [research/](research/), `AGENTS.md`,
BTstack in `third_party/btstack` (pinned; never modified).
Method reminder: every file is written once, final, with all features (STUDY §7).

## 1. Binaries

| Binary | Install path | Contents |
|---|---|---|
| `boingtooth.device` | `DEVS:` | Pi hardware layer, BTstack port, BTstack (HCI, L2CAP, SDP, SM, GATT client, RFCOMM, HID host, HIDS host, A2DP source, AVRCP target, HFP AG), Amiga glue (input injection, gamepads, serial and audio channels), public device API |
| `boingtooth.audio` | `DEVS:AHI/` | AHI driver: PCM in/out, SBC encoding and mSBC/CVSD coding using BTstack's codec files; talks to `boingtooth.device` only through the public API |
| `btserial.device` | `DEVS:` | `serial.device`-compatible device on top of RFCOMM/SPP through the public API |
| `C:BoingTooth` | `C:` | `START` (from `S:User-Startup`), `STOP`, `INFO`, `LOG`, `SNOOP` |
| `BoingTooth` (prefs) | `SYS:Prefs/` | GadTools preferences: search, pair, forget, per-device settings, gamepad patch on/off |
| AHI mode file | `DEVS:AudioModes/` | `boingtooth.audio` modes |
| Firmware | `DEVS:Firmware/BoingTooth/` | `.hcd` files (subject to the EULA, STUDY §9.8) |
| Installer | — | Amiga `Installer` script, adds the `S:User-Startup` line, ships BTstack's `LICENSE` |

## 2. Run-time model

- **One BT task** inside `boingtooth.device` runs BTstack's run loop. BTstack is single-threaded:
  every BTstack call happens on this task. **No locking inside the stack.**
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

- **Toolchain:** C (gnu99), Bebbo `m68k-amigaos-gcc`, `-m68040`, NDK 3.1 compatible includes,
  no C library inside `boingtooth.device` (`-nostdlib`; BTstack's few libc needs — `memcpy`,
  `memset`, `strlen`, `snprintf`-like — are provided by `src/common/libc_min.c`, owned by P7).
  English everywhere. Our files: MPL-2.0 header.
- **BTstack configuration:** one `btstack_config.h` (owned by P2) enables exactly the features of
  STUDY D1; buffer and pool sizes for 7 connections; `HAVE_EMBEDDED_TIME_MS` style time source from
  our port.
- **Byte order:** use BTstack's `little_endian_*` / `big_endian_*` helpers for packets;
  `src/common/mmio.h` (`rd32le`/`wr32le`, barriers) for Pi registers. Never cast packet bytes to
  multi-byte structs.
- **Errors:** `src/common/errors.h` (`BTErr`, 0 = OK, negative codes); the public API maps them to
  `io_Error` values in `include/devices/boingtooth.h`.
- **Logging:** `src/common/log.h` `BT_LOG(level, module, fmt, ...)` into a ring buffer read by
  `C:BoingTooth LOG`; BTstack's own `log_*` is routed into the same buffer by P2.
- **Persistence:** `ENVARC:BoingTooth/` (copied to `ENV:`): BTstack TLV (link keys, LE bonds) and
  device records — P2 provides the TLV back end, P3 owns the records; global settings — P7.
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
| P7 | Device, tools, build | `dev_`, `cfg_` | `src/device/`, `src/common/`, `include/`, `tools/`, `prefs/`, `install/`, `CMakeLists.txt`, `cmake/`, `.github/`, `LICENSE`, `README.md` | hosts all |

## 5. Public device API (`include/devices/boingtooth.h`, written by P7)

`boingtooth.device`, unit 0, standard Exec device. Requests use `struct IOBTReq` (extends
`IOStdReq` with address, handle and event fields; layout fixed by P7). Command numbers are
assigned by P7; semantics are fixed here:

| Group | Commands | Served by |
|---|---|---|
| Controller | `BTCMD_GETINFO` (quick-safe), `BTCMD_POWER`, `BTCMD_SETNAME`, `BTCMD_SETSCAN` | P7 → P3 |
| Discovery | `BTCMD_INQUIRY` (classic inquiry + LE scan, results as events), `BTCMD_CANCELINQUIRY` | P3 |
| Devices | `BTCMD_PAIR`, `BTCMD_UNPAIR`, `BTCMD_LISTPAIRED`, `BTCMD_CONNECT`, `BTCMD_DISCONNECT`, `BTCMD_SETDEVICECONFIG` | P3 (profile connect delegated to P4/P5/P6) |
| Pairing UI | pairing requests arrive as events; `BTCMD_PAIRREPLY` answers (confirm, passkey, PIN) | P3 |
| Events | `BTCMD_WAITEVENT`: queued event stream (device found, connected, disconnected, pairing request/result, stream state, AVRCP keys, errors) | P7 dispatches, every package posts |
| Gamepads | `BTCMD_PADREAD` (quick-safe), `BTCMD_PADPATCH` | P4 |
| Serial | `BTCMD_RFCOPEN`, `BTCMD_RFCCLOSE`, `BTCMD_RFCSETPARAMS`, `CMD_READ`/`CMD_WRITE` on an RFCOMM handle | P5 |
| Audio | `BTCMD_STREAMOPEN` (A2DP sink device or HFP headset; returns negotiated codec params), `BTCMD_STREAMWRITE`, `BTCMD_STREAMREAD`, `BTCMD_STREAMCTRL` (start/suspend), `BTCMD_STREAMCLOSE` | P6 |
| Diagnostics | `BTCMD_LOGREAD`, `BTCMD_SNOOP` | P7, P2 |

`struct BTEvent`: type, address, handle, small union — full list fixed by P7 from the needs of all
packages.

## 6. Internal interfaces

Providers write these headers in F3. Names and meaning are fixed here; argument details may be
refined by the provider without changing meaning.

### 6.1 P1 → P2 (`src/hw/hw.h`)
- `BTErr hw_init(void)` — locate peripherals (device tree, per-model fallback), select transport.
- `BTErr hw_power(BOOL on)`, `BOOL hw_power_shared(void)` — chip power line, shared-line rules (STUDY §4.2).
- `BTErr hw_uart_open(ULONG baud)`, `BTErr hw_uart_set_baud(ULONG baud)`, `void hw_uart_close(void)`.
- Block transfers, BTstack-style: `hw_uart_send_block(const UBYTE *buf, UWORD len)` and
  `hw_uart_receive_block(UBYTE *buf, UWORD len)`, completion through callbacks set with
  `hw_uart_set_callbacks(void (*sent)(void), void (*received)(void))`, called **on the BT task**.
- `ULONG hw_signals(void)` / `void hw_service(ULONG sigs)` — signals for the run loop and the service
  routine that runs completions.
- `void hw_get_info(struct HWInfo *)`, `BTErr hw_get_bdaddr_seed(UBYTE out[6])`.

### 6.2 P2 → P3/P6/P7 (`src/port/port.h`)
- `BTErr port_init(void)` — run loop, UART driver, `hci_init` with H4 transport and the Broadcom
  chipset driver, firmware lookup in `DEVS:Firmware/BoingTooth/`, BD_ADDR handling, TLV and
  `hci_dump` back ends. Does not power on.
- `void port_run(void)` — enters the run loop (returns on shutdown); `void port_stop(void)`.
- `void port_add_signal_source(ULONG sigmask, void (*handler)(ULONG sigs))` — lets P7 hook the
  device message port into the run loop.
- `void port_snoop(BOOL on)`, `void port_get_info(struct PortInfo *)`.
- SCO: P2 configures SCO-over-HCI (STUDY §4.3 step 9) so `hfp_ag` SCO packets flow through HCI.

### 6.3 P3 → P4/P5/P6/P7 (`src/core/core.h`)
- `BTErr core_init(void)` — `l2cap_init`, `sdp_init`, `sm_init`, `rfcomm_init`, `gatt_client_init`,
  LE device DB on TLV, GAP defaults (name, class of device, SSP, IO capabilities, scan modes),
  then powers on. Called after `port_init`, before profile packages' init.
- `core_register_profile(const struct CoreProfile *)` — profiles declare their name, SDP record
  creator, and connect/disconnect callbacks so `BTCMD_CONNECT` and auto-reconnect can reach them.
- Device records (name, address, type, paired, trusted, profiles, per-device settings) and the
  auto-reconnect policy.
- Pairing: turns BTstack SSP/SM events into public pairing events and applies `BTCMD_PAIRREPLY`.

### 6.4 P2 → P6 SCO, P6 ↔ `boingtooth.audio`
- SCO packets reach `hfp_ag` through BTstack's normal HCI path; P6 moves them to/from the stream
  commands. Frame formats are defined by P6 in the public header section it gives P7.

### 6.5 Device dispatch (`src/device/dispatch.h`, P7)
- Each package exports `const struct DevHandler pkg_dev_handlers[]` (`{ command, handler }`) and
  `pkg_init()` / `pkg_shutdown()`. P7 calls inits in order: P1, P2, P3, then P4, P5, P6, and routes
  commands. Events: `dev_post_event(const struct BTEvent *)`.

## 7. Phases inside the packages

- **F2 (now):** each package writes `docs/design/Pn-<name>.md`: every file and function, data
  structures, state machines, which BTstack APIs it uses (with file names in
  `third_party/btstack/src`), timing, error handling, F5 test points on a Pi 3A+, "Requirements on
  other packages", "Contract issues".
- **F3:** headers. P7 first (`src/common/`, public header), then the others.
- **F4:** `.c` files, in dependency order (Sonnet agents).
- The integrator reviews every design for conflicts with this contract before F3.
