# P7 — Device, tools, build

Package P7 owns `src/device/` (prefix `dev_`, settings `cfg_`), `src/common/`, `include/`, `tools/`,
`prefs/`, `install/`, `CMakeLists.txt`, `cmake/`, `.github/`, `LICENSE` and `README.md`
([DESIGN.md](../DESIGN.md) §4). The structure follows Emu68-tools and its drivers (`WiFiPi.device`,
`sdcard.device`, EmuControl).

---

## 1. Overview

```
 client tasks (prefs, C:BoingTooth, btserial.device, boingtooth.audio, apps)
     |  OpenDevice/BeginIO/AbortIO/CloseDevice  (caller's context)
     v
 src/device/device.c  -- quick-safe commands run here (GETINFO, GETCONFIG, SETCONFIG,
     |                   LOGREAD, PADREAD, NSCMD_DEVICEQUERY, RESIDENT front half)
     |  PutMsg(db_Port)
     v
 BT process "BoingTooth" (task.c)                   one DOS process, owns every signal
     inits, run loop and shutdown in the order of DESIGN §2
     port_run()   <- BTstack run loop (P2); dispatch.c routes commands to package tables
```

Key choices (details in the sections below):

1. **Lazy start, explicit residency.** `OpenDevice` (without `BTOPF_NOSTART` or `BTOPF_WEAK`) starts
   the BT process if it is not running and returns at once; it never waits. Commands sent while the
   stack is starting queue in the device port and are served after the inits. The stack stops when the
   last opener that counts closes (§15), unless it was made *resident* with `BTCMD_RESIDENT`
   (`C:BoingTooth START`). `BTCMD_RESIDENT` off (`STOP`) releases it.
2. **The BT task is a DOS process** (`CreateNewProc`), because P2 loads firmware, TLV and snoop
   files through AmigaDOS. All package inits run on it, so every signal the packages allocate
   belongs to the run-loop task.
3. **One command table indexed by command number**, built at device `Init` from the static
   tables of all packages; duplicates fail `Init` (the device does not load; T7.1 catches it).
4. **Handlers return `BTErr` or `DEV_HELD`.** A held request is completed later with
   `dev_reply()`. Every held request is abortable through the handler's abort function.
5. **Per-opener event queues** (64 events each); an opener's event mask is set by its
   `BTCMD_WAITEVENT` requests; nothing is queued for openers that never asked for events.
6. **Global settings** live in `ENV:`/`ENVARC:BoingTooth/BoingTooth.prefs` (text,
   `KEY=VALUE`), owned by `cfg.c`, read and written through `BTCMD_GETCONFIG`/`BTCMD_SETCONFIG`
   (quick-safe: they work even when the stack is stopped).
7. **Build:** one top-level CMake project in Emu68-tools style; each package lists its own
   files in a `sources.cmake` in its own directory; BTstack is compiled as a static library from
   P2's list; CI uses `amigadev/crosstools:m68k-amigaos` exactly as Emu68-tools does and checks
   that the BTstack pin is untouched.

---

## 2. Files

| Where | What |
|---|---|
| `include/devices/boingtooth.h` | Complete public API (§3) |
| `src/common/` | `compiler.h` (`REGARG`, `STATIC_ASSERT`), `config.h` (build-time constants), `mmio.h`, `errors`, `log`, `libc_min`, `setjmp` (§4) |
| `src/device/device.c`, `dev.h` | RomTag, Init, Open, Close, Expunge, BeginIO, AbortIO; `struct DevBase`, `struct DevOpener` |
| `src/device/dispatch.h`, `dispatch.c` | Interface for the packages; module table, command index, held list, aborts, ready gate |
| `src/device/events.c` | Event queues, `dev_post_event`, `BTCMD_WAITEVENT` |
| `src/device/task.c` | BT process: creation, run, shutdown, restart, stack measurement |
| `src/device/ctrl.c` | P7's own command handlers, controller state |
| `src/device/info.c` | `struct BTInfo` snapshot for the quick `BTCMD_GETINFO` |
| `src/device/cfg.h`, `cfg.c` | Global settings and one-shot START options |
| `src/device/abi_check.c` | Compile-time checks of public structure sizes and offsets |
| `src/device/start.c`, `end.c` | First and last object of the device |
| `tools/startup.c`, `entry.S` | `_start` for the programs (CLI and Workbench) |
| `tools/btclient.[ch]` | Open/close/DoIO helpers, error and state texts, shared by all our programs |
| `tools/boingtooth.c` | `C:BoingTooth` (§6) |
| `tools/obxprefs.[ch]` | File exchange settings and the message protocol of `C:BTObex` (§16) |
| `prefs/` | `SYS:Prefs/BoingTooth` (§7, §16) |
| `install/` | Installer script and icon, readme, sample `btserial.config`, licenses, WiFiPi notes |
| `CMakeLists.txt`, `cmake/`, `.github/workflows/build.yml` | Build and CI (§9) |
| `tests/host/` | Tests that run on a PC (§9) |
Every source file starts with the MPL-2.0 header.

---

## 3. Public header (`include/devices/boingtooth.h`)

The header is the reference for commands, arguments, structures, events and errors. Rules it follows:
NDK 3.1 types only, no compiler-specific syntax, every structure
explicitly padded to a multiple of 4 with no implicit padding (m68k compilers align `LONG` to 2;
the layout is the same with GCC, SAS/C and vbcc). All strings are **ISO-8859-1**, NUL-terminated; the
device converts to and from UTF-8 on the air (P3 only). Bluetooth addresses are 6 bytes **in display
order**, which is also BTstack's `bd_addr_t` order.

### 3.1 Notes on the API

- **Who serves what:** DESIGN §5. Command 51 and event 0x0503 stay reserved (they had a meaning in an
  early draft), so do the free command slots 19–23, 33–39, 42–47, 53–55, 62–63.
- **API version:** 2. New commands within a version are "optional" (reason in P6 §4.6a).
- **Clients must have no request pending when they call `CloseDevice`** (Exec rule). The device
  still copes: `Close` aborts what the opener left pending (§5.3).
- **Pairing agent:** an opener whose event mask contains `BTEVM_PAIRING` is a pairing UI (P3 §7.3).

---

## 4. `src/common/`

### 4.2 `config.h`

Names, paths, sizes, priorities and timeouts. `BT_TASK_PRI_DEFAULT` is 10: above applications and the
AHI driver's task (5), below `input.device` (20).

### 4.4 `errors.h`, `errors.c`

`BTErr` is a `LONG`: 0 = OK, negative = error. One `BTERR_x` = `-BTIOERR_x` per public code, the Exec
codes in a range of their own, and `BTERR_HCI(status)` for Bluetooth status codes. Packages use no other
names. `err_to_ioerr()` maps to `io_Error`, `err_from_status()` wraps a BTstack status.
HCI → `io_Error` table (from `third_party/btstack/src/bluetooth.h`): `PAGE_TIMEOUT`,
`CONNECTION_TIMEOUT`, `LMP_RESPONSE_TIMEOUT`, `CONNECTION_ACCEPT_TIMEOUT_EXCEEDED` → `TIMEOUT`;
`AUTHENTICATION_FAILURE`, `PAIRING_NOT_ALLOWED`, `INSUFFICIENT_SECURITY` → `AUTHFAIL`;
`PIN_OR_KEY_MISSING` → `NOTPAIRED`; `CONNECTION_REJECTED_*`, `REMOTE_USER_TERMINATED_CONNECTION`,
`UNSUPPORTED_REMOTE_FEATURE_*` → `REJECTED`; `MEMORY_CAPACITY_EXCEEDED`,
`BTSTACK_MEMORY_ALLOC_FAILED` → `NOMEM`; `CONNECTION_LIMIT_EXCEEDED`,
`ACL_CONNECTION_ALREADY_EXISTS` → `LIMIT`; `UNKNOWN_CONNECTION_IDENTIFIER` → `NOTCONNECTED`;
`COMMAND_DISALLOWED` → `BUSY`; `HARDWARE_FAILURE` → `HWFAIL`; others → `PROTOCOL`.
`errors.c` includes BTstack's `bluetooth.h`; it is linked into the device only.

### 4.5 `log.h`, `log.c`

`BT_LOG(level, BTMOD_x, fmt, …)` formats with `vsnprintf` and appends a record to a 64 KB ring under
`Forbid()`; when full the oldest records go. Never from interrupts. `log_read_text()` (behind
`BTCMD_LOGREAD`) returns whole records as text lines (time, level letter `E W I D`, module, message)
from a given record number on and says how many were lost. Modules: `DEV CFG HW PORT STACK CORE HID INPUT
PAD SER AUD`.

### 4.6 `libc_min.h`, `libc_min.c`

No C library is linked (`-nostdlib`). `libc_min.c` implements the functions of `<string.h>` and
`<stdio.h>` that BTstack and our code use, with the standard prototypes, `setjmp.S` implements
`setjmp`/`longjmp`. Built as the static library `btcommon`, linked into every binary. `vsnprintf`
supports the C99 conversions (`ll` via libgcc) and returns the would-be length.

---

## 5. `src/device/`

### 5.1 Data structures

`dev.h`: `struct DevBase` (the device base, with a comment on what `Forbid()` protects and what only the
BT task touches), `struct DevOpener` (event queue, mask, flags). `device.c` defines `SysBase`, `DOSBase`,
`UtilityBase`, `TimerBase` (UNIT_ECLOCK) and `DevBase` for every package; no other package defines them
(P4 owns `InputBase`). `btserial.device` and `boingtooth.audio` are separate binaries with their own.

### 5.2 `dispatch.h` — interface for the packages

The header is the reference; the contract is in DESIGN §6.5. `dev_reply()` does not touch `io_Actual`,
`io_Offset` or `iobt_Handle`: P6 returns results there.

### 5.3 `device.c`

- **RomTag** as WiFiPi (`RTF_AUTOINIT`). `Init` opens dos and utility 37 and `timer.device`, sets up the
  log and the default settings and builds the command index; it never touches hardware.
- **Open** (under Exec's Forbid) allocates a `DevOpener` and starts the stack as in §1; during STOPPING it
  asks for a restart. Never waits.
- **Close:** if the BT task runs it gets the request, aborts what the opener left pending, calls every
  module's opener-gone hook, frees the opener and replies. If no opener that counts is left and the stack
  is not resident, a second request stops it (replied when the task is about to exit, ≤ ~4 s).
- **Expunge** is refused (delayed) while the device is open, the stack is not stopped, or
  `hid_can_unload()` is FALSE. Never waits.
- **BeginIO:** quick commands run here if their module is up. Others: stack not running →
  `BTIOERR_STOPPED`; else `IOF_QUICK` is cleared and the request goes to the BT task.
- **AbortIO:** a request still in the port is removed and replied; one that is active or held is flagged
  and the BT task calls the handler's `dh_Abort`.

`NSCMD_DEVICEQUERY` is quick and lists the commands present in the index.

### 5.4 `dispatch.c`

The module table (`modules[]`) gives each package its init, shutdown, handler table, config hook and
opener-gone hook. dev, hw, port and core are fatal when their init fails; hid, serial and audio are not:
the stack runs without them and their commands answer `BTIOERR_UNSUPPORTED`. `mod_hw_init()` maps the
settings to `hw_set_policy()` (P1 §3), `mod_port_init()` passes baud, firmware path, snoop path and
BTstack log mask to P2 before `port_init()`.

- **Requests** (`dispatch_one`): `DHF_READY` while the controller is INITIALIZING → kept in the **gate**
  and replayed in order when it works; OFF, ERROR or HALTING → `BTERR_NOTREADY`. A handler that returns
  `DEV_HELD` keeps the request in `db_Held`; `dev_reply()` takes it out of there and replies.
- **The gate opens late:** P7's HCI handler runs before core's, so for WORKING the replay (and the reply
  to a waiting `BTCMD_POWER`) happens in `ctrl_core_working()`, which core calls once `core_is_powered()`
  is true.
- **Shutdown** (`dispatch_fail_all`): queued, gated and held requests end with `BTERR_STOPPED`; requests
  still held after the abort hooks are replied directly (the modules are down by then).
- **Fatal** (`dev_report_fatal(module, err, text)`): `db_LastError`, controller state `BTCTRL_ERROR`, the
  gate failed, `BTEV_ERROR` and `BTEV_STATE`. `POWER on` can retry.

`CMD_FLUSH` (P7 handler): `dispatch_flush_opener(opener, BTERR_ABORTED)` except itself.

### 5.5 `events.c`

- `dev_post_event()` (BT task) numbers and time-stamps the event and appends it to the queue of every
  opener with a matching mask (64 events each); when full the oldest is dropped and the next delivered
  event carries `BTEVF_LOST`.
- `BTCMD_WAITEVENT` sets the opener's mask, one request per opener. A new listener for the state class
  gets a state event first, so it learns the state.
- `dev_post_state()` builds `BTEV_STATE` from the run state and `core_get_info()`; P3 calls it on every
  power and scan change.

### 5.6 `task.c` — the BT process

- **Start** (`dev_stack_start()`): `CreateNewProcTags()` with 32 KB of stack, under `Forbid()` until
  `db_Task` is set: the new process must not run, fail and exit before, or a request would wait in a port
  nobody reads.
- The process paints its stack with `0xBB` for the high-water mark (`task_stack_used()`), takes over the
  device port (requests sent earlier are kept) and runs the stack once: `cfg_load()`, priority, log level,
  `modules_init()`, `core_load_records()`, signal sources, state RUNNING, then the requests that arrived
  while starting, then `port_run()`.
- **A fatal init** ends with `BTRUN_FAILED`; every queued request gets the error, so `BTCMD_RESIDENT` from
  `C:BoingTooth START` returns the cause.
- **Stop** (`task_stop_request()`, from RESIDENT 0, the last close or Ctrl-C): state STOPPING; phase 1
  shuts down aud, ser and hid, phase 2 core (HCI power off) and ctrl; `HCI_STATE_OFF` or 3 s →
  `port_stop()`; then port and hw. A stop cannot be aborted.
- **Restart:** an open or `RESIDENT 1` during STOPPING runs the stack again in the same process.
- The exit is atomic (`Forbid()` broken by the process's end). Once the state is FAILED another process
  may already have been started: the old one then frees only its own signals.

### 5.7 `ctrl.c` — P7's command handlers and controller state

- **`BTCMD_POWER`** is held until the controller reaches the state (30 s at most). Aborting it does not stop
  the power change. `io_Length` = `BT_POWER_RESET` is the debug command `C:BoingTooth RESET` (P2 §6.5).
- **`BTCMD_SETCONFIG`** is quick and runs in the caller's context: validate and clamp, store, write the
  files when asked (needs a Process), then signal the BT task, which calls every module's config hook.
- **`BTCMD_SNOOP`**: a file name changes `bc_SnoopFile` for this run only.
- **`BTCMD_RESIDENT`** without FORCE is refused with `BTIOERR_INUSE` while other openers count (§15).
- **Missing firmware file** (T7.4): a bring-up that ends in WORKING without a `.hcd` is turned into
  `BTCTRL_ERROR` with `BTERR_FIRMWARE`: a missing file is a failed start, not a silent run on the ROM
  firmware. STOP and START after the file is back works without a reboot.

### 5.8 `info.c`

`info_refresh()` (BT task, every second and on changes) builds a `BTInfo` from P1's, P2's and P3's
snapshots; `info_copy()` copies it under `Forbid()` in any context.

When the stack is not running `db_Info` keeps the last values with `bi_RunState` updated by
`task.c`, so `INFO` after a failed start still shows how far it got.

### 5.9 `cfg.c`, `cfg.h`

Settings file `ENV:BoingTooth/BoingTooth.prefs` (copy in `ENVARC:`), plain text, one
`KEY=VALUE` per line, `#` comments, keys case-insensitive, unknown keys ignored with a WARN. `NAME` and
`SNOOPFILE` are written quoted (`NAME="Amiga #2"`; escapes `\\ \" \n \r \t \xHH`; control bytes are
written as `\xHH`), so every character round-trips. A value that starts with `"` is read as quoted and
anything after the closing quote is a comment; other values are cut at ` #`, so old and hand-edited files
stay readable. Only `cfg.c` reads this file. The defaults:

```
# BoingTooth settings - written by SYS:Prefs/BoingTooth
VERSION=1
NAME="Amiga"
SCAN=CONNECTABLE          # OFF | CONNECTABLE | VISIBLE
VISIBLETIMEOUT=180        # seconds, 0 = no limit
AUTORECONNECT=1
REBOOTKEYS=1              # unused: per keyboard now (P4 §9.2)
MOUSESPEED=100
PADPATCH=0
PADPORTS=1,0,2,3          # Amiga port of slots 1-4, or NONE
PADMODES=MERGE,MERGE,MERGE,MERGE    # per port: MERGE | REPLACE
KEYREPEAT=1
PAIRING=ASK               # ASK | AUTO
LEGACYPIN=1
AUDIOQUALITY=HIGH         # LOW | STANDARD | HIGH
WIDEBAND=1
TRANSPORT=AUTO            # AUTO | POLL | IRQ | DMA
BAUD=0
LOGLEVEL=INFO             # ERROR | WARN | INFO | DEBUG
SNOOP=0
SNOOPFILE="RAM:BoingTooth.btsnoop"
TASKPRI=10
SERIALSERVICE=1
```

- **Load:** the `ENV:` file, else `ENVARC:` (then copied to `ENV:`), else defaults; a bad value → its
  default and a WARN.
- **Write:** `ENVARC:` through a temporary file and `Rename` (no half-written settings); a path under
  `ENV:` is rewritten in place, because on AmigaOS 3.2 `RAM:ENV` is a link to `ENVARC:` and a `Rename`
  onto it fails.
- The BT task works on its own copy (`cfg_get()`), refreshed when SETCONFIG signals it. Packages only read
  it and react in their config hook.
- **START options** (`cfg_start_opts()`): `C:BoingTooth START` writes them to
  `ENV:BoingTooth/StartOptions`; the next start uses them once and deletes the file.

Transport, baud and task priority apply at the next start (the prefs say so), everything else live.

### 5.10 `abi_check.c`

Compile-time checks of the size of every public structure, the offset of every annotated field and
`BTCMD_LAST`.

### 5.11 Error handling summary

| Situation | Result |
|---|---|
| No Bluetooth hardware / P1 or P2 init fails | `FAILED`, `bi_LastError`; START prints the cause, exit 10; queued requests get the error |
| P4/P5/P6 init fails | stack runs; that module's commands → `BTIOERR_UNSUPPORTED`; `BTEV_ERROR`; INFO shows the module failed |
| Controller init never reaches WORKING | P2/P3 report via `dev_report_fatal`; `BTCTRL_ERROR`; gated requests `NOTREADY`; `POWER on` retries |
| Event queue overflow | oldest dropped, `BTEVF_LOST` on the next delivered event |
| Client closes with requests pending | aborted by `Close` (§5.3) |
| Stop while requests pending | replied `BTIOERR_STOPPED` |
| Duplicate command in tables | `Init` fails: device not loadable (build/test error) |
| Settings file unreadable/bad lines | defaults for the bad keys, WARN in the log |
| Out of memory at `Open` | `IOERR_OPENFAIL` |

---

## 6. `tools/` — `C:BoingTooth`

The template and the usage text are in `tools/boingtooth.c`, the options are explained in the README and
in [TESTPLAN.md](../TESTPLAN.md) §1.5. Points of the implementation:

- `START` opens the device normally and sends `RESIDENT 1`, which returns when the inits are done, with
  their error. `WAIT` then waits for state events (15 s by default) → 5 on a timeout, 10 on an error. The
  options go to `StartOptions` (§5.9) and apply to the next start only.
- `STOP`, `INFO` and `LOG` open with `BTOPF_NOSTART`. `LOG` works with the stack stopped, so a whole
  bring-up can be captured. `LEVEL` changes the running level only.
- `RESET [NOPARK]` is a debug command (P2 §6.5).
- Return codes: 0 ok, 5 warning, 10 error, 20 device cannot be opened.

---

## 7. `prefs/` — GadTools preferences `SYS:Prefs/BoingTooth`

### 7.1 Program structure

`main.c`: template `PUBSCREEN/K,FILES/S`, the same as tooltypes (`FILES`: §16.3). Opens the device normally (starts the stack if
needed: the prefs need Bluetooth for searching). Main loop
`Wait(window sigs | device reply port | SIGBREAKF_CTRL_C)`.

`btio.c` keeps its requests on one opener (`btc_clone`), one reply port:

- `evReq` — always pending `WAITEVENT`,
- `inqReq` — `INQUIRY`, async;
- `longReq` — one long operation at a time: `PAIR`, `CONNECT`, `DISCONNECT`, `UNPAIR`, `POWER`;
- `cmdReq` — short synchronous commands (`DoIO`): `GETINFO`, `GETCONFIG`, `SETCONFIG`,
  `LISTPAIRED`, `PAIRREPLY`, `SETSCAN`, `SETDEVICECONFIG`, `CANCELINQUIRY`, `VOLUME`.

`devlist.c`: model = paired/connected records + found devices (events), sorted connected → paired →
found, then name. The listview labels are detached (`gui_list_detach()`) before any node changes and
attached again by `gui_refresh_list()`; an event that changes nothing leaves the list alone. The selection
and the first click of a double-click are kept by device address, the index is derived after every sort.

### 7.2 Main window (`gui.c`)

Font-sensitive: gadgets use the screen font for labels; the list view uses
`GfxBase->DefaultFont` (the system fixed-width font) so columns line up. Sizes come from `layout.c` in
units of the font. The window opens centred on the public screen, not sizeable
(`WFLG_DRAGBAR|DEPTHGADGET|CLOSEGADGET|ACTIVATE`), title "BoingTooth Preferences".

```
+-- BoingTooth Preferences ---------------------------------------------+
| Bluetooth: Working   Amiga   B8:27:EB:12:34:56                          |  TEXT (status)
| [x] Bluetooth on        [x] Visible to other devices                    |  CHECKBOX x2
| Devices                                                                 |
| +-------------------------------------------------------------------+   |
| | * Logitech K380           Keyboard   Connected ||   80%           |   |  LISTVIEW
| |   8BitDo SN30 Pro         Gamepad    Paired                       |   |  (10 rows,
| |   JBL Tune 500BT          Headphones Found     -54dBm             |   |  60 cols)
| +-------------------------------------------------------------------+   |
| [ Search ] [ Pair ] [ Connect ] [ Disconnect ] [ Forget ] [Device...]   |  BUTTON x6
| Searching... 3 devices found                                            |  TEXT (message)
| [x] Gamepads as CD32 pads (lowlevel.library) [File exchange...] [Settings...] |  CHECKBOX, BUTTON x2
|                                                                         |
| [ Save ]                     [ Use ]                       [ Cancel ]   |  BUTTON x3
+-------------------------------------------------------------------------+
```

| Gadget | Kind | Action |
|---|---|---|
| Status | TEXT | `bi_CtrlState`, name, address; "Bluetooth could not start: <text>. See BoingTooth LOG." on `FAILED` |
| Bluetooth on | CHECKBOX | `longReq POWER` (live, not a setting) |
| Visible | CHECKBOX | `SETSCAN VISIBLE` with `bc_VisibleTimeout` / `CONNECTABLE` (live) |
| Devices | LISTVIEW | selection enables buttons; double-click = Device... (paired) or Pair (found) |
| Search | BUTTON | toggles "Search"/"Stop"; clears found entries first |
| Pair | BUTTON | found/unpaired: `PAIR`; P3 connects the profiles after a success |
| Connect / Disconnect | BUTTON | paired-not-connected / connected |
| Forget | BUTTON | paired: confirmation requester (`EasyRequest`) then `UNPAIR` |
| Device... | BUTTON | paired: per-device window |
| Message | TEXT | progress and results (error texts from `btc_errtext`) |
| Gamepads as CD32 pads | CHECKBOX | `bc_PadPatch` (setting, applied on Save/Use) |
| File exchange... | BUTTON | §16.4 |
| Settings... | BUTTON | global settings window |
| Save / Use / Cancel | BUTTON | `SETCONFIG(BTCFGF_SAVE)` / `SETCONFIG(BTCFGF_USE)` / nothing; then quit. Close gadget = Cancel |

Buttons are disabled (`GA_Disabled`) when they do not apply or a long operation runs. Menus: Project —
Quit; Edit — Reset to Defaults (`GETCONFIG(DEFAULTS)`), Last Saved (`GETCONFIG(SAVED)`), Restore (config
at start).

An event with `BTEVF_LOST` makes the prefs read the whole list again.

### 7.3 Pairing dialogs (`pairdlg.c`)

One dialog at a time, in a small window titled "Pairing"; the main window is blocked meanwhile. A
`BTPAIRM_AUTHORIZE` question is closed when a pairing starts.

| Method | Content | Buttons / reply |
|---|---|---|
| `NUMERIC` | "Pair with <name> (<addr>)?" / "Check that this number is shown on the device:" / big `123456` (6 digits, zero-padded) | `Pair` → `ACCEPT`; `Cancel` → `REJECT` |
| `PASSKEY_DISPLAY` | "Type this code on <name> and press Return:" / `123456` / "Typed: ●●●○○○" (from `PAIR_KEYPRESS` Digits) | `Cancel` → `REJECT`; closes on `PAIR_DONE` |
| `PASSKEY_ENTRY` | "Enter the code shown on <name>:" | INTEGER gadget (6 digits) `OK` → `ACCEPT` + passkey; `Cancel` |
| `PIN` | "Enter the PIN for <name> (often 0000):" (+ "16 digits needed" if `BTPAIRF_PIN16`) | STRING gadget (max 16) `OK` → `ACCEPT` + PIN; `Cancel` |
| `JUSTWORKS` | "<name> wants to pair with this Amiga." | `Allow` / `Deny` |
| `AUTHORIZE` | "<name> wants to use <profile>." | `Allow` / `Deny` |

`PAIR_CANCEL` closes the dialog. 30 s without an answer → dialog closes, `REJECT`.

### 7.4 Device settings window (`devwin.c`)

Title "Device settings". Address and name (TEXT), Alias (STRING 23), `Connect automatically`, `Trusted`,
`Use as input device`, `Gamepad port` (the pad **slot**: Automatic, Slot 1–4, Never), `Gamepad layout`
(Automatic, Android, Sequential, DualShock), `Swap mouse buttons`, `Invert wheel`,
`Mouse speed (0 = global)`, `Ctrl+Alt+Del reboots` (keyboards, on by default) and `Default audio output`.
For audio devices the row of the mouse speed holds
`Volume` instead (SLIDER 0..127, shown in percent), the headphones' own volume through
`BTCMD_VOLUME` (P6 §4.6a): it is sent when the knob is released, not with `OK`, follows
`BTEV_STREAM_VOLUME`, and is disabled while the device is not connected or has no absolute volume.
Inapplicable gadgets are disabled. `OK` → `SETDEVICECONFIG` (P3 stores it at once); `Cancel`.

### 7.5 Settings window (`setwin.c`)

Title "BoingTooth Settings". Edits the prefs' working `BTConfig`; `OK` keeps, `Cancel` reverts;
applied by Save/Use of the main window.

| Gadget | Kind | Field |
|---|---|---|
| Bluetooth name | STRING 63 | `bc_Name` |
| At startup | CYCLE Hidden / Connectable / Visible | `bc_ScanMode` |
| Visible for | INTEGER s (0 = always) | `bc_VisibleTimeout` |
| Reconnect paired devices | CHECKBOX | `bc_AutoReconnect` |
| Mouse speed | SLIDER 25..400 % | `bc_MouseSpeed` |
| Pairing | CYCLE Always ask / Accept simple pairing | `bc_PairingMode` |
| Allow PIN pairing (old devices) | CHECKBOX | `bc_LegacyPin` |
| Audio quality | CYCLE Low / Standard / High | `bc_AudioQuality` |
| Wideband microphone (mSBC) | CHECKBOX | `bc_Wideband` |
| Transport * | CYCLE Automatic / Polling / Interrupts / DMA | `bc_Transport` |
| UART speed * | CYCLE Automatic / 115200 / 921600 / 2000000 / 3000000 | `bc_Baud` |
| Task priority * | INTEGER −5..30 | `bc_TaskPri` |
| Log level | CYCLE Errors / Warnings / Info / Debug | `bc_LogLevel` |
| HCI log at startup | CHECKBOX + STRING file | `bc_Snoop`, `bc_SnoopFile` |
| note | TEXT | "* takes effect after BoingTooth STOP and START" |

`bc_KeyRepeat`, `bc_PadSlotPort`, `bc_PadPortMode` and `bc_SerialService` have no gadget; they are edited
in the settings file. A task priority ≤ 5 starves the AHI driver's task, one ≥ 20 is above `input.device`.

---

## 8. `install/`

### 8.1 Archive layout

`cmake --install` writes the tree `BoingTooth/` ([CMakeLists.txt](../../CMakeLists.txt), last part), CI packs
it as `.lha` and `.zip`: `Devs/` (both devices, `AHI/`, `AudioModes/`, `Firmware/BoingTooth/`,
`Networks/wifipi.device`), `C/`, `Prefs/`, `Docs/` with README, licences and samples, and the installer.

### 8.2 `Install-BoingTooth`

Installer 42 dialect (AmigaOS 3.1). Points that are not obvious:

- No check for Emu68: `(getversion … (resource))` needs Installer 43.3. Without Emu68 the device says so.
- `copyfiles`, not `copylib`: `copylib` keeps an installed file of the same version, and every test build
  has the same version.
- The BTstack licence must be accepted. AHI files are copied only if AHI is installed. Existing settings
  files (`BTObex.prefs`, `btserial.config`) are kept.
- `wifipi.device` with the 3A+ fix is offered only when WiFiPi is installed; the replaced file is kept
  once as `.orig` (P1 §8).
- The `startup` block has one label, so running the installer again makes no duplicate. `BTObex SERVE` is
  added to it on request, started with a stack of 16 KB.

### 8.3 Other files

- `BoingTooth.readme`: Aminet header and a text version of the README, with the non-commercial notice.
- `licenses/Apache-2.0.txt`: the bluedroid SBC codec files carry only the Apache header, the text must
  accompany binaries.
- `WiFiPi-README.txt` and the patch go into `Docs/WiFiPi`: MPL-2.0 requires the source of the change.

---

## 9. Build

### 9.1 Structure

- Submodules, pinned like BTstack: `devicetree.resource`, `mailbox.resource`, `gic400.library` (only their
  headers and `.sfd` files are used) and `WiFiPi.device` (built with `patches/wifipi/`).
- Each package lists its sources in a `sources.cmake` in its own directory; `CMakeLists.txt` includes them.
- `cmake/btstack_patches.cmake` applies `patches/btstack/*.patch` to copies in the build tree (D17),
  `cmake/wifipi.cmake` does the same for WiFiPi, `cmake/sfd_headers.cmake` makes the resource headers
  with `sfdc`.

### 9.2 Flags

`-Os -m68040 -fomit-frame-pointer -fno-common -ffreestanding -std=gnu99` (BTstack uses C99); `-Wall -Wextra
-Werror` for our code only; every binary is `-nostdlib` and links `btcommon`, `amiga` and `gcc`. No
`-msmall-code`/`-mpcrel` (the device with BTstack exceeds 32 KB of code). No `-mregparm` (BTstack uses
function pointers everywhere); library entry points use `REGARG`. `boingtooth.audio` uses the FPU
(`-mhard-float`), because libgcc has no soft-float routines here and Emu68 always has an FPU.

The AHI mode file is the raw `.text` of the compiled constant `ahi/BOINGTOOTH.c`. The AHI driver needs the
AHI developer files (`AHI_SDK_INCLUDE_DIR`).

### 9.3 `cmake/verstring.cmake`

Derived from Emu68-tools' file (MPL-2.0, Michal Schulz's copyright kept). `bt_verstring(PREFIX NAME)` sets
the `$VER:` string with git hash, the device id string, `BT_VERSION`, `BT_REVISION` and `BT_DATE`. The
version of every binary is the project version (`project(BoingTooth VERSION …)`); a device's `lib_Version`
must not be lower than `BOINGTOOTH_API_VERSION`.

### 9.4 `cmake/m68k-amigaos.cmake`

Toolchain file for local builds outside the CI image: Bebbo's gcc in `M68K_TOOLCHAIN_PATH` (default
`/opt/amiga`).

### 9.5 CI (`.github/workflows/build.yml`) and host tests

CI uses the image `amigadev/crosstools:m68k-amigaos` like Emu68-tools. It checks that BTstack is at the pin
and unmodified (`BTSTACK_PIN` changes together with the submodule), fetches the AHI developer files by
checksum, and uploads the `.lha` and the `.zip`. A tag `vX.Y` releases them. The `.lha` is written with
header level 1, because the Amiga's LhA does not open level 2.

A second job runs `make -C tests/host`: unit tests of the parts that need no hardware (settings file, device
store, HID reports and connections, keyboard, H4 framing, volume, OBEX names, Workbench menu, signal levels, resampler, `libc_min`,
serial ring), built with the PC's gcc and sanitizers from the real source files.

## 10. `LICENSE`

The MPL-2.0 text, followed by the notes on third-party components (BTstack and what it bundles, the
Emu68-tools headers, the chip firmware). The non-commercial condition comes from BTstack (D1).

---

## 12. Test points (Pi 3A+)

| # | Test | Pass condition |
|---|---|---|
| T7.1 | CI build; `Version DEVS:boingtooth.device FULL`, `C:BoingTooth`, prefs | green build, all `$VER` correct; device loads (no duplicate command) |
| T7.2 | `BoingTooth INFO` before START | device loads, `stack: stopped`; `Avail FLUSH` expunges it (`List`/`ShowConfig` no longer shows it) |
| T7.3 | Boot with the `User-Startup` line | `START QUIET` returns in < 1 s; `INFO` shows running/working; time to WORKING measured and written down |
| T7.4 | START failure: firmware drawer renamed | START prints the cause and returns 10; `LOG` explains; after renaming back, START works without reboot |
| T7.5 | STOP alone, STOP with prefs open, STOP FORCE | stack stops (`INFO` stopped, UART idle); `INUSE` warning, stops when prefs quits; prefs shows "stopped" |
| T7.6 | Lazy start: prefs without START, then quit | stack starts with prefs, stops when it quits |
| T7.7 | START/STOP 20 times, `Avail` before/after | no memory lost; no crash |
| T7.8 | Quick commands during firmware download | `INFO` and `LOG` answer immediately while controller is initializing |
| T7.9 | Abort: Stop search; quit prefs during search and during pairing | no hang; requests replied `IOERR_ABORTED`; no crash (no Enforcer under Emu68: check with repeated runs) |
| T7.10 | Event overflow: hold the prefs menu during a long search | after release, list refreshes (`BTEVF_LOST` path), no crash |
| T7.11 | Log: `LOG FOLLOW` while pairing; `LEVEL=DEBUG` for 10 min (ring wraps) | lines readable, record numbers continuous or "lost" notice; no corruption |
| T7.12 | `SNOOP ON`, pair a keyboard, `SNOOP OFF` | file opens in Wireshark |
| T7.13 | Settings: Save/Use/Cancel, Edit menu, reboot | `ENV:`/`ENVARC:` files as expected; values survive reboot; hand-broken file → defaults + WARN |
| T7.14 | Prefs layout with topaz 8 on 640×256 and with an 11-point screen font | everything fits and lines up |
| T7.15 | Pairing dialogs with real devices: phone (numeric), BT keyboard (passkey display), gamepad (just works), PIN device if available | each dialog appears, answer works, result in the status line |
| T7.16 | Installer on a clean 3.1 system; again on top; without AHI | files in place, one `User-Startup` block, AHI branch skipped with message |
| T7.17 | `bi_StackUsed` after TESTPLAN test 11 (everything at once) | < 24 KB of 32 KB (else raise `BT_TASK_STACK`) |
| T7.18 | Second client: `btserial.device` and prefs open together; close in either order | no crash, events reach both |

---

## 15. Weak openers (X12)

A program that only *serves* while Bluetooth runs (`C:BTObex SERVE`, P8) must neither start the stack nor
keep it running: a plain `BoingTooth STOP` must stop it. It opens with `BTOPF_WEAK`:

- While the stack is not running it behaves like `BTOPF_NOSTART`.
- `db_Strong` counts the openers without `DOF_WEAK`. The stack stops when `db_Strong` is 0 and it is not
  resident; `BTCMD_RESIDENT` release without `BTRESF_FORCE` ignores weak openers; a restart after STOPPING
  needs a strong opener. `lib_OpenCnt` still counts everybody, so the expunge rules do not change.
- When the stack stops, a weak opener's pending requests end with `BTIOERR_STOPPED`. The opener stays open
  and can use the stack again after the next start.

### 15.3 Test points (TESTPLAN test 12)

1. `BTObex SERVE` running, `BoingTooth STOP` (no `FORCE`): the stack stops; `SERVE` reports
   "Bluetooth stopped" and stays loaded; `BoingTooth START` → `SERVE` serves again.
2. With only `SERVE` open and the stack not resident, nothing keeps the stack running: closing the
   last strong opener (e.g. a terminal on `btserial.device`) stops it.
3. A strong opener (btserial unit open) still makes plain `STOP` answer "in use".

## 16. File exchange in the preferences (X15)

Everything the user sets or starts by hand for the file exchange is in `SYS:Prefs/BoingTooth`.
`C:BTObex` (P8) stays the resident process.

### 16.2 `tools/obxprefs.[ch]`

Shared by `C:BTObex` and the preferences; dos, exec and utility only. The header is the reference for the
settings structure, the messages and the functions.

- Two public message ports: `BTObex` (the server: QUIT, RELOAD, SEND) and `BoingTooth Prefs` (the
  preferences: OPENFILES, FRONT). The receiver replies at once and copies what it needs first.
- `obp_load()` starts from the defaults; a bad value keeps the default of its key; unknown keys and `;`
  comments are ignored. The keys are in P8 §10.
- `obp_server_start()` starts the server asynchronously with a 16 KB stack and waits up to 5 s for its port.
- `obp_prefs_open()` uses a running copy of the preferences, or starts one with `FILES`.

### 16.3 Main window and program

- *File exchange...* opens the window of 16.4. The preferences do not send files (user's decision,
  2026-12-10): sending is the Workbench menu, the AppIcon and `BTObex SEND`.
- **Save / Use** also write the file exchange settings if they changed and send RELOAD to the server; a write
  failure is a message and the window stays open. The Edit menu covers these settings too.
- **Single instance:** if the port `BoingTooth Prefs` exists, the second copy sends FRONT, or OPENFILES
  when started with `FILES`, and exits with 0.

### 16.4 File exchange window (`obxwin.c`)

Edits a copy of the file exchange settings; *OK* copies it back, *Cancel* drops it.

```
Receiving files     [status text: "on (BTObex is running)" / "off"]  [Start] / [Stop]
Inbox               [string.......................] [Choose...]
Accept files from   [cycle: Trusted devices without asking | Always ask | Everyone without asking | Nobody]
Maximum size (KB)   [integer, 0 = no limit]
[x] "Bluetooth" icon on Workbench
[ ] Progress window for every transfer
[OK]                                                   [Cancel]
```

- One button starts or stops the server and follows its state, which is read every tick. *Stop* sends QUIT.
- *Choose...* is an ASL drawer requester; without `asl.library` 37 the button is disabled.
- Starting and stopping act at once; the settings act on *Save*/*Use* of the main window.

### 16.5 Test points (TESTPLAN test 12)

1. Prefs *File exchange…*: change inbox and accept policy, *Save*: `ENVARC:` and `ENV:` files
   written, the running server uses them at once (next incoming file); *Cancel* writes nothing.
2. *Start* / *Stop* with and without `BTObex SERVE` from `S:User-Startup`; status follows.
3. AppIcon double-click, menu item and `BTObex SETTINGS`: preferences open at the File
   exchange window; with the preferences already open, the window comes up in that copy.
