# BoingTooth — design (phase F2)

This file is the **contract** between the work packages. It fixes the architecture, the package
boundaries, which package owns which files, and the interfaces packages use to talk to each other.
Each package's detailed design lives in `docs/design/Pn-<name>.md`, written by that package.

Inputs: [STUDY.md](STUDY.md) (decisions in §2), [research/](research/), `AGENTS.md`.
Method reminder: every file is written once, final, with all features (STUDY §7).

## 1. Binaries

| Binary | Install path | Contents |
|---|---|---|
| `boingtooth.device` | `DEVS:` | Hardware layer, HCI, the whole host stack, HID/input injection, gamepad patch, public device API |
| `boingtooth.audio` | `DEVS:AHI/` | AHI driver: PCM in/out, SBC encoder, mSBC/CVSD codecs; talks to `boingtooth.device` through its public API |
| `btserial.device` | `DEVS:` | `serial.device`-compatible device on top of RFCOMM/SPP through the public API |
| `C:BoingTooth` | `C:` | Starts the driver (`START`), diagnostics (`INFO`), `STOP`, log control |
| `BoingTooth` (prefs) | `SYS:Prefs/` | GadTools preferences: search, pair, forget, per-device settings, gamepad patch on/off |
| `AHI/boingtooth.audio` mode file | `DEVS:AudioModes/` | AHI audio mode descriptions |
| Firmware | `DEVS:Firmware/BoingTooth/` | `.hcd` files (subject to the EULA, STUDY §9.8) |
| Installer | — | Amiga `Installer` script, adds the `S:User-Startup` line |

## 2. Run-time model

- **One stack task** inside `boingtooth.device` (the "BT task") runs every protocol layer.
  All layers are plain C called from this task only: **no locking inside the stack**.
- The BT task waits on Exec signals: transport RX/TX ready (from interrupt, DMA completion or the
  poll timer), the stack timer, and the device's message port (client IORequests).
- Downward calls are direct function calls. Upward delivery is by **callbacks registered at
  initialisation** (function pointer + `void *ctx`), never by a lower layer naming an upper one.
- Client programs (prefs, `boingtooth.audio`, `btserial.device`, `C:BoingTooth`, games using the
  gamepad API) use only the **public device API** (§5): IORequests to `boingtooth.device`.
  `BeginIO` runs in the caller's context and only queues the request to the BT task (except
  `IOF_QUICK` queries listed as quick-safe in §5).
- Input injection (`input.device`) and the `ReadJoyPort` patch state are handled from the BT task.
  The `ReadJoyPort` patch itself runs in the caller's context and reads a **lock-free snapshot**
  (double-buffered pad state) the BT task writes.
- Audio data path: `boingtooth.audio` encodes SBC itself and hands encoded frames to the device
  through the stream commands (§5); decoding mic data (mSBC/CVSD) is also done in
  `boingtooth.audio`. The device only moves frames.

## 3. Shared conventions (every package)

- **Language/toolchain:** C (gnu99), Bebbo `m68k-amigaos-gcc`, `-m68040`, OS 3.1 includes (NDK 3.1
  compatible), no C library in the device (`-nostdlib`), as Emu68-tools drivers. English everywhere.
- **Byte order:** Bluetooth is little-endian, the 68k big-endian, Pi registers little-endian.
  Only the helpers in `src/common/endian.h` are used (`bt_get_le16/le32`, `bt_put_le16/le32`,
  `rd32le/wr32le` for MMIO). Never cast packet bytes to multi-byte structs.
- **Buffers:** `struct BTBuf` from `src/common/buf.h` — one pool, fixed-size blocks, headroom so each
  layer prepends its header without copying. Owner frees. Pool sizes in `src/common/config.h`.
- **Errors:** `BTErr` (`src/common/errors.h`): 0 = OK, negative values per category. The public API
  maps them to `io_Error` values defined in `include/devices/boingtooth.h`.
- **Timers:** `src/common/timer.h` — one-shot software timers on the BT task (`bt_timer_start(t, ms,
  cb, ctx)`, `bt_timer_stop(t)`), driven by one `timer.device` request.
- **Logging:** `src/common/log.h` — `BT_LOG(level, module, fmt, ...)` to a ring buffer read by
  `C:BoingTooth LOG`; HCI packets also go to the btsnoop writer (P2).
- **Addresses:** `struct BTAddr { UBYTE b[6]; UBYTE type; }` (type: BR/EDR, LE public, LE random).
- **Configuration and persistence:** `ENVARC:BoingTooth/` (copied to `ENV:`), owned by P3 for keys
  and device records, by P7 for global settings. Text formats, documented by the owner.
- **Naming:** functions `pkg_verb_noun` with prefix per package (§4); public symbols prefixed `BT`.

## 4. Work packages

Each package owns its files exclusively. No package edits another's files. If a package needs
something another does not provide, it lists it in the "Requirements on other packages" section of
its design document; the integrator (main session) resolves it in this contract.

| Pkg | Name | Prefix | Owns | Depends on |
|---|---|---|---|---|
| P1 | Hardware platform | `hw_` | `src/hw/` | common |
| P2 | HCI core | `hci_` | `src/hci/` | P1, common |
| P3 | Links and security | `gap_`, `l2c_`, `sdp_`, `att_`, `gatt_`, `sm_`, `keys_` | `src/gap/`, `src/l2cap/`, `src/sdp/`, `src/att/`, `src/sec/` | P2, common |
| P4 | HID and input | `hid_`, `inp_`, `pad_` | `src/hid/`, `src/input/` | P3, common |
| P5 | RFCOMM and serial | `rfc_`, `spp_` | `src/rfcomm/`, `btserial/` | P3 (and public API for `btserial.device`) |
| P6 | Audio | `avdtp_`, `a2dp_`, `avrcp_`, `hfp_`, `sco_` | `src/audio/`, `ahi/` | P3, P5 (RFCOMM for HFP), P2 (SCO), public API |
| P7 | Device, tools, build | `dev_`, `cfg_` | `src/device/`, `src/common/`, `include/`, `tools/`, `prefs/`, `install/`, `CMakeLists.txt`, `cmake/`, `.github/` | everything (it hosts them) |

P7 owns `src/common/` and the public header `include/devices/boingtooth.h`, but their **content is
fixed by this contract** (§3, §5); P7 writes them, other packages use them.

## 5. Public device API (`include/devices/boingtooth.h`)

`boingtooth.device`, unit 0, standard Exec device. Requests use `struct IOBTReq` (extends
`IOStdReq` with `iobt_Addr`, `iobt_Handle`, `iobt_Event` fields; layout fixed by P7 in F3).

Command groups (exact numbers assigned by P7 in F3; semantics fixed here):

| Group | Commands | Served by |
|---|---|---|
| Controller | `BTCMD_GETINFO` (quick-safe), `BTCMD_POWER`, `BTCMD_SETNAME`, `BTCMD_SETSCAN` (discoverable/connectable) | P7 → P2/P3 |
| Discovery | `BTCMD_INQUIRY` (classic + LE scan, results as events), `BTCMD_CANCELINQUIRY` | P3 |
| Devices | `BTCMD_PAIR`, `BTCMD_UNPAIR`, `BTCMD_LISTPAIRED`, `BTCMD_CONNECT`, `BTCMD_DISCONNECT`, `BTCMD_SETDEVICECONFIG` | P3 (+ P4/P6 for profile connect) |
| Pairing UI | `BTCMD_WAITEVENT` delivers pairing requests (numeric compare, passkey, PIN); `BTCMD_PAIRREPLY` answers | P3 |
| Events | `BTCMD_WAITEVENT`: queued event stream (device found, connected, disconnected, pairing, stream state, errors) | P7 dispatches, all packages post |
| Gamepads | `BTCMD_PADREAD` (quick-safe, full state: buttons, axes), `BTCMD_PADPATCH` (ReadJoyPort patch on/off) | P4 |
| Serial | `BTCMD_RFCOPEN`, `BTCMD_RFCCLOSE`, `CMD_READ`, `CMD_WRITE` on an RFCOMM handle, `BTCMD_RFCSETPARAMS` | P5 |
| Audio streams | `BTCMD_STREAMOPEN` (A2DP sink device or HFP headset; returns negotiated codec params), `BTCMD_STREAMWRITE` (encoded frames out), `BTCMD_STREAMREAD` (voice frames in), `BTCMD_STREAMCLOSE`, `BTCMD_STREAMCTRL` (start/suspend) | P6 |
| Diagnostics | `BTCMD_LOGREAD`, `BTCMD_SNOOP` (btsnoop on/off) | P7, P2 |

Event records (`struct BTEvent`): type, address, handle, and a small union; listed in full by P7.

## 6. Internal interfaces between packages

Each provider writes its interface header in F3; the functions below are the agreed shape (names
final, argument details refined by the provider without changing meaning).

### P1 → P2 (`src/hw/hw.h`)
- `BTErr hw_init(void)` — locate peripherals from the device tree, model table fallback.
- `BTErr hw_power(BOOL on)` — chip power line (shared-line rules of STUDY §4.2); `hw_power_shared()`.
- `BTErr hw_uart_open(ULONG baud)`, `hw_uart_set_baud(ULONG)`, `hw_uart_close()`.
- Byte stream: `hw_uart_write(const UBYTE*, ULONG len, cb_done, ctx)` (DMA or FIFO feeding),
  RX delivered through `hw_uart_set_rx(cb(const UBYTE*, ULONG len, ctx))` from the BT task.
- `ULONG hw_signals(void)` / `void hw_service(ULONG sigs)` — signals the BT task waits for and the
  service routine (poll / IRQ / DMA completion).
- `hw_get_board_info(struct HWInfo*)` — model, SoC, transport mode in use, pins, clocks.
- `BTErr hw_get_bdaddr_seed(UBYTE out[6])` — board MAC or serial-derived bytes.

### P2 → P3/P6/P7 (`src/hci/hci.h`)
- `BTErr hci_init(void)` — power, firmware load, baud raise, BD_ADDR, SCO routing (STUDY §4.3).
- `hci_cmd(opcode, params, len, cb_complete, ctx)` — queued command, credit-based.
- `hci_register_event(evcode, cb, ctx)`, `hci_register_le_event(subevent, cb, ctx)`.
- ACL: `hci_acl_send(handle, BTBuf*)`, `hci_register_acl(cb(handle, BTBuf*, ctx))`, controller buffer
  credits handled inside P2.
- SCO: `hci_sco_send(handle, BTBuf*)`, `hci_register_sco(cb)`.
- `hci_get_info(struct HCIInfo*)`, `hci_snoop_enable(BOOL)`.

### P3 → P4/P5/P6/P7 (`src/gap/gap.h`, `src/l2cap/l2cap.h`, `src/sdp/sdp.h`, `src/att/gatt.h`, `src/sec/sec.h`)
- GAP: inquiry/scan, connect/disconnect (classic and LE), connection events to registered listeners,
  local name, scan modes, device records.
- L2CAP: `l2c_register_psm(psm, struct L2CServer*)`, `l2c_connect(addr, psm, struct L2CChanCb*, ctx)`,
  `l2c_send(chan, BTBuf*)`, `l2c_close(chan)`; callbacks: opened, data, closed; MTU negotiation.
- SDP: server record registration (`sdp_add_record`), client queries (`sdp_search_attr`).
- ATT/GATT client: discover services/characteristics, read, write, notifications.
- Security: `sec_pair(addr)`, `sec_set_io_caps`, pairing UI requests raised as public events and
  answered through `sec_user_reply`; link-key/LTK storage in `ENVARC:BoingTooth/`;
  `sec_require(conn, level, cb)` used by profiles before opening protected channels.

### P5 → P6 (`src/rfcomm/rfcomm.h`)
- `rfc_register_server(channel, cb)`, `rfc_connect(addr, server_channel, cb, ctx)`, `rfc_send`,
  `rfc_close`, credit flow control. HFP (P6) uses it for AT commands.

### P4, P5, P6 → P7 (`src/device/dispatch.h`)
- Each package exports `pkg_dev_handlers[]`: table of `{ command, handler(struct IOBTReq*) }` and a
  `pkg_init()` / `pkg_shutdown()` pair. P7 calls them in dependency order and routes commands.
- Events to clients: `dev_post_event(const struct BTEvent*)`.

## 7. Phases inside the packages

- **F2 (now):** each package writes `docs/design/Pn-<name>.md` with: file list (every file, its job,
  its functions), data structures, state machines, timing, error handling, test points for F5,
  requirements on other packages. Nothing else is written.
- **F3:** each package writes its headers; P7 writes `src/common/` and the public header first.
- **F4:** each package writes its `.c` files, in dependency order.
- The integrator reviews every design for conflicts with this contract before F3 starts.
