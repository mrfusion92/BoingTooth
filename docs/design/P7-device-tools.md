# P7 — Device, tools, build (detailed design, phase F2)

Package P7 owns `src/device/`, `src/common/`, `include/`, `tools/`, `prefs/`, `install/`,
`CMakeLists.txt`, `cmake/`, `.github/`, `.gitmodules`, `.gitignore`, `LICENSE`, `README.md`
(DESIGN §4). Prefixes: `dev_` (device), `cfg_` (global settings); the helper modules in
`src/common/` use `log_`, `err_`, `mmio`/`rd*`/`wr*` names as listed below.

Inputs: `docs/DESIGN.md` (contract), `docs/STUDY.md`, `docs/research/emu68.md`, `AGENTS.md`,
Emu68-tools (`michalsc/Emu68-tools` and its submodules `WiFiPi.device`, `devicetree.resource`,
`mailbox.resource`, `gic400.library`, `EmuControl`, `SetClockI2C`), `michalsc/Emu68-tools-old`
(`sdcard.device` structure, `cmake/toolchain.cmake`, `Install`), BTstack `src/Makefile.inc`,
`port/posix-h4/CMakeLists.txt`. No aga-storm or RGB2RTG code was read.

Everything here is final: F3 writes the headers exactly as given (§3, §4), F4 the `.c` files.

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
     cfg_load -> hw_init -> port_init -> core_init -> hid_init -> ser_init -> aud_init
     port_add_signal_source(port | control | CTRL-C, dev_signal)
     port_run()   <- BTstack run loop (P2); dispatch.c routes commands to package tables
     shutdown: aud/ser/hid/core_shutdown -> (HCI off or 3 s) -> port_stop
               -> port_shutdown -> hw_shutdown
```

Key choices (details in the sections below):

1. **Lazy start, explicit residency.** `OpenDevice` (without `BTOPF_NOSTART`) starts the BT
   process if it is not running and returns at once; it never waits. Commands sent while the
   stack is starting queue in the device port and are served after the inits. The stack stops
   when the last opener closes, unless it was made *resident* with `BTCMD_RESIDENT`
   (`C:BoingTooth START`). `BTCMD_RESIDENT` off (`STOP`) releases it.
2. **The BT task is a DOS process** (`CreateNewProc`), because P2 loads firmware, TLV and snoop
   files through AmigaDOS. All package inits run on it, so every signal the packages allocate
   belongs to the run-loop task.
3. **One command table indexed by command number**, built at device `Init` from the static
   tables of all packages; duplicates fail `Init` (the device does not load; F5 test T7.1
   catches it).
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

## 2. File list (everything P7 writes)

| File | Job |
|---|---|
| `include/devices/boingtooth.h` | Complete public API (§3) |
| `src/common/compiler.h` | `REGARG`, `UNUSED`, `STATIC_ASSERT`, `LIKELY` |
| `src/common/config.h` | Build-time constants (names, paths, sizes, priorities) |
| `src/common/mmio.h` | Little-endian MMIO access and barriers for Pi registers |
| `src/common/errors.h`, `errors.c` | `BTErr`, mapping to `io_Error`, HCI status mapping, names |
| `src/common/log.h`, `log.c` | `BT_LOG`, ring buffer, text reader for `BTCMD_LOGREAD`, assert hook |
| `src/common/libc_min.h`, `libc_min.c` | The libc subset BTstack and our code use (no C library is linked) |
| `src/device/start.c` | `_start` stub, first object of the device |
| `src/device/device.c` | RomTag, Init, Open, Close, Expunge, ExtFunc, BeginIO, AbortIO |
| `src/device/dev.h` | `struct DevBase`, `struct DevOpener`, internal prototypes |
| `src/device/dispatch.h` | Interface for the packages: handler tables, `dev_reply`, events, modules |
| `src/device/dispatch.c` | Module table, command index, routing, held list, aborts, ready gate |
| `src/device/events.c` | Event queues, `dev_post_event`, `BTCMD_WAITEVENT` |
| `src/device/task.c` | BT process: creation, init order, run, shutdown, restart |
| `src/device/ctrl.c` | P7's own command handlers, controller state tracking |
| `src/device/info.c` | `struct BTInfo` snapshot for the quick `BTCMD_GETINFO` |
| `src/device/cfg.h`, `cfg.c` | Global settings: defaults, parse, write, apply |
| `src/device/abi_check.c` | Compile-time checks of public structure sizes/offsets |
| `src/device/end.c` | `deviceEnd` symbol (RomTag end skip), last object |
| `src/device/sources.cmake` | `DEV_SOURCES` list (the P7 part of the device) |
| `tools/startup.c` | `_start` for the command and the prefs (CLI and Workbench) |
| `tools/btclient.h`, `btclient.c` | Open/close/DoIO helpers, error texts, address formatting (shared with prefs) |
| `tools/boingtooth.c` | `C:BoingTooth` START/STOP/INFO/LOG/SNOOP |
| `prefs/prefs.h` | Shared prefs structures and prototypes |
| `prefs/main.c` | Prefs entry: arguments, libraries, event loop, Save/Use/Cancel |
| `prefs/layout.c` | Font-sensitive layout helpers |
| `prefs/gui.c` | Main window: controller line, device list, buttons, menus |
| `prefs/devlist.c` | Device list model (paired + found), list texts, sorting |
| `prefs/btio.c` | Device communication: sync commands, async event/inquiry/long requests |
| `prefs/pairdlg.c` | Pairing dialogs (numeric comparison, passkey display/entry, PIN, just works/authorise) |
| `prefs/devwin.c` | Per-device settings window |
| `prefs/setwin.c` | Global settings window |
| `prefs/BoingTooth.info` | Prefs tool icon (binary DiskObject) |
| `install/Install-BoingTooth` | Amiga Installer script |
| `install/Install-BoingTooth.info` | Its project icon (default tool `Installer`) |
| `install/BoingTooth.readme` | Aminet-style readme shipped in the archive |
| `install/licenses/Apache-2.0.txt` | Apache 2.0 text (BTstack's bundled bluedroid SBC codec) |
| `CMakeLists.txt` | Top-level build |
| `cmake/verstring.cmake` | `$VER` strings |
| `cmake/m68k-amigaos.cmake` | Toolchain file for local builds outside the CI image |
| `.github/workflows/build.yml` | CI |
| `.gitmodules` | `third_party/btstack` + `third_party/devicetree.resource`, `mailbox.resource`, `gic400.library` |
| `.gitignore` | `build/`, `install/` output dirs of local builds (`/build*/`, `/out/`) |
| `LICENSE` | MPL-2.0 text + third-party notice section |
| `README.md` | User/developer README (plan in §11) |

Every source file starts with the MPL-2.0 header:

```c
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */
```

---

## 3. Public header — `include/devices/boingtooth.h` (complete F3 text)

Rules used by the header: NDK 3.1 types only, no compiler-specific syntax, every structure
explicitly padded to a multiple of 4 with no implicit padding (m68k compilers align `LONG` to 2;
the layout is the same with GCC, SAS/C and vbcc). All strings are **ISO-8859-1** (the Amiga
character set), NUL-terminated; the device converts to and from UTF-8 on the air (P3).
Bluetooth addresses are 6 bytes **in display order** (`[0]` is the most significant byte, as
printed `00:11:22:33:44:55`), which is also BTstack's `bd_addr_t` order.

```c
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef DEVICES_BOINGTOOTH_H
#define DEVICES_BOINGTOOTH_H

/*
 * boingtooth.device - Bluetooth for classic Amiga with PiStorm + Emu68.
 * Public interface, API version 1 (device version 1 or newer).
 *
 * Unit 0 only. Requests are struct IOBTReq (OpenDevice fails with a
 * smaller request). Open from a Process, not a plain Task.
 *
 * Quick-safe commands (served in the caller's context, IOF_QUICK honoured,
 * work while the Bluetooth stack is stopped or busy):
 *   NSCMD_DEVICEQUERY, BTCMD_GETINFO, BTCMD_GETCONFIG, BTCMD_SETCONFIG,
 *   BTCMD_LOGREAD, BTCMD_PADREAD.
 * All other commands are always replied (IOF_QUICK is cleared) and are
 * served by the device's Bluetooth task.
 */

#include <exec/types.h>
#include <exec/io.h>
#include <exec/errors.h>

#define BOINGTOOTH_NAME        "boingtooth.device"
#define BOINGTOOTH_API_VERSION 1        /* lib_Version needed for this header */

/* ---------------------------------------------------------------------- */
/* OpenDevice() flags                                                       */
/* ---------------------------------------------------------------------- */

#define BTOPB_NOSTART   0
#define BTOPF_NOSTART   (1UL << BTOPB_NOSTART)  /* do not start the stack; only
                                                   quick-safe commands, RESIDENT
                                                   and WAITEVENT state events */

/* ---------------------------------------------------------------------- */
/* Commands                                                                 */
/* ---------------------------------------------------------------------- */
/* Standard commands used: CMD_READ, CMD_WRITE (RFCOMM data, see below),
 * CMD_FLUSH (aborts every pending request of this opener), and
 * NSCMD_DEVICEQUERY (devices/newstyle.h). */

#define BTCMD_GETINFO          (CMD_NONSTD + 0)   /*  9 quick */
#define BTCMD_POWER            (CMD_NONSTD + 1)   /* 10 */
#define BTCMD_SETNAME          (CMD_NONSTD + 2)   /* 11 */
#define BTCMD_SETSCAN          (CMD_NONSTD + 3)   /* 12 */
#define BTCMD_GETCONFIG        (CMD_NONSTD + 4)   /* 13 quick */
#define BTCMD_SETCONFIG        (CMD_NONSTD + 5)   /* 14 quick */
#define BTCMD_RESIDENT         (CMD_NONSTD + 6)   /* 15 */
#define BTCMD_WAITEVENT        (CMD_NONSTD + 7)   /* 16 */
#define BTCMD_LOGREAD          (CMD_NONSTD + 8)   /* 17 quick */
#define BTCMD_SNOOP            (CMD_NONSTD + 9)   /* 18 */
                                                  /* 19..23 reserved */
#define BTCMD_INQUIRY          (CMD_NONSTD + 15)  /* 24 */
#define BTCMD_CANCELINQUIRY    (CMD_NONSTD + 16)  /* 25 */
#define BTCMD_PAIR             (CMD_NONSTD + 17)  /* 26 */
#define BTCMD_UNPAIR           (CMD_NONSTD + 18)  /* 27 */
#define BTCMD_LISTPAIRED       (CMD_NONSTD + 19)  /* 28 */
#define BTCMD_CONNECT          (CMD_NONSTD + 20)  /* 29 */
#define BTCMD_DISCONNECT       (CMD_NONSTD + 21)  /* 30 */
#define BTCMD_SETDEVICECONFIG  (CMD_NONSTD + 22)  /* 31 */
#define BTCMD_PAIRREPLY        (CMD_NONSTD + 23)  /* 32 */
                                                  /* 33..39 reserved */
#define BTCMD_PADREAD          (CMD_NONSTD + 31)  /* 40 quick */
#define BTCMD_PADPATCH         (CMD_NONSTD + 32)  /* 41 */
                                                  /* 42..47 reserved */
#define BTCMD_RFCOPEN          (CMD_NONSTD + 39)  /* 48 */
#define BTCMD_RFCCLOSE         (CMD_NONSTD + 40)  /* 49 */
#define BTCMD_RFCSETPARAMS     (CMD_NONSTD + 41)  /* 50 */
#define BTCMD_RFCSTATUS        (CMD_NONSTD + 42)  /* 51 */
                                                  /* 52..55 reserved */
#define BTCMD_STREAMOPEN       (CMD_NONSTD + 47)  /* 56 */
#define BTCMD_STREAMWRITE      (CMD_NONSTD + 48)  /* 57 */
#define BTCMD_STREAMREAD       (CMD_NONSTD + 49)  /* 58 */
#define BTCMD_STREAMCTRL       (CMD_NONSTD + 50)  /* 59 */
#define BTCMD_STREAMCLOSE      (CMD_NONSTD + 51)  /* 60 */
                                                  /* 61..63 reserved */
#define BTCMD_LAST             (CMD_NONSTD + 54)  /* 63 */

/*
 * Argument summary (fields of struct IOBTReq; "->" = returned).
 *
 * GETINFO      io_Data=struct BTInfo, io_Length=size (smaller copies a prefix)
 *              -> io_Actual bytes copied.
 * POWER        io_Length=0 off / 1 on. Replied when the controller reached
 *              the state (on: up to 30 s for the firmware download).
 * SETNAME      io_Data=name (STRPTR, <= BT_NAME_LEN-1 chars). Run-time only;
 *              the name at start comes from struct BTConfig.
 * SETSCAN      io_Length=BTSCAN_*, iobt_Arg1=timeout in s for BTSCAN_VISIBLE
 *              (0 = none, then back to BTSCAN_CONNECTABLE).
 * GETCONFIG    io_Data=struct BTConfig, io_Length=size,
 *              iobt_Arg1=0 current | BTCFGF_DEFAULTS | BTCFGF_SAVED
 *              -> io_Actual. BTCFGF_SAVED reads ENVARC:, caller must be a Process.
 * SETCONFIG    io_Data=struct BTConfig (bc_Version/bc_Size filled),
 *              iobt_Arg1=0 (run time only) | BTCFGF_USE (also ENV:)
 *              | BTCFGF_SAVE (also ENV: and ENVARC:). File writes need a Process.
 *              Out-of-range values are clamped -> io_Actual=1 if clamped.
 * RESIDENT     io_Length=1: keep the stack running without openers (starts it
 *              if needed; replied when the stack init finished, with its error).
 *              io_Length=0: release; iobt_Arg1=BTRESF_FORCE stops now even with
 *              other openers (their requests end with BTIOERR_STOPPED); without
 *              FORCE and with other openers -> BTIOERR_INUSE (the stack stops
 *              when they close). Replied when the stack has stopped.
 * WAITEVENT    io_Data=array of struct BTEvent, io_Length=bytes (>= one event),
 *              iobt_EventMask=BTEVM_* (becomes this opener's mask; events are
 *              queued only for set classes). Replied as soon as >= 1 event is
 *              queued -> io_Actual=bytes, iobt_Arg1=events still queued.
 *              One pending WAITEVENT per opener (else BTIOERR_BUSY).
 * LOGREAD      io_Data/io_Length=text buffer, io_Offset=first record number
 *              (0 = oldest kept) -> io_Actual bytes of text lines,
 *              iobt_Arg1=next record number, iobt_Arg2=records lost before it.
 * SNOOP        io_Length=0 off / 1 on, io_Data=file name or NULL (setting
 *              BTConfig.bc_SnoopFile). btsnoop format (Wireshark).
 * INQUIRY      iobt_Arg1=seconds (0 = 10, max 60), iobt_Arg2=BTINQF_*.
 *              Results come as BTEV_DEVICE_FOUND / BTEV_NAME events. Replied
 *              when the search ends (also after CANCELINQUIRY) -> io_Actual =
 *              devices found. One search at a time (BTIOERR_BUSY).
 * CANCELINQUIRY  no arguments.
 * PAIR         iobt_Addr/iobt_AddrType, iobt_Arg1=BTPAIRF_* request flags.
 *              Pairing questions arrive as BTEV_PAIR_REQUEST events (answer
 *              with PAIRREPLY). Replied when bonding ended (max 60 s).
 * PAIRREPLY    iobt_Addr, iobt_Arg1=BTPR_ACCEPT/BTPR_REJECT, iobt_Arg2=passkey
 *              (BTPAIRM_PASSKEY_ENTRY), io_Data/io_Length=PIN (BTPAIRM_PIN,
 *              1..16 chars).
 * UNPAIR       iobt_Addr/iobt_AddrType. Disconnects and forgets keys/record.
 * LISTPAIRED   io_Data=array of struct BTDeviceInfo, io_Length=bytes,
 *              iobt_Arg1=BTLISTF_* -> io_Actual bytes, iobt_Arg2=total count.
 * CONNECT      iobt_Addr/iobt_AddrType, iobt_Arg1=BTPROF_* mask (0 = every
 *              known profile). Replied when connected -> iobt_Handle (ACL/LE).
 * DISCONNECT   iobt_Addr/iobt_AddrType, iobt_Arg1=BTPROF_* (0 = whole link).
 * SETDEVICECONFIG iobt_Addr/iobt_AddrType, io_Data=struct BTDeviceConfig.
 * PADREAD      iobt_Arg1=slot 0..BT_MAX_PADS-1, io_Data=struct BTPadState,
 *              io_Length=size -> io_Actual.
 * PADPATCH     io_Length=0 off / 1 on (lowlevel.library ReadJoyPort patch)
 *              -> io_Actual=previous state. Run time; BTConfig.bc_PadPatch
 *              is the state at start.
 * RFCOPEN      iobt_Addr/iobt_AddrType, iobt_Arg1=server channel (0 = find
 *              SPP by SDP), iobt_Arg2=BTRFCF_*; BTRFCF_LISTEN waits for an
 *              incoming SPP connection (iobt_Addr returned).
 *              -> iobt_Handle=channel handle, io_Actual=max frame size.
 * RFCCLOSE     iobt_Handle.
 * RFCSETPARAMS iobt_Handle, io_Data=struct BTRfcParams.
 * RFCSTATUS    iobt_Handle, io_Data=struct BTRfcStatus -> io_Actual.
 * CMD_READ     iobt_Handle, io_Data/io_Length -> io_Actual (RFCOMM data).
 * CMD_WRITE    iobt_Handle, io_Data/io_Length -> io_Actual.
 * STREAMOPEN   iobt_Addr/iobt_AddrType, io_Data=struct BTStreamParams
 *              (sp_Kind and wishes in, negotiated values out)
 *              -> iobt_Handle=stream handle.
 * STREAMWRITE  iobt_Handle, io_Data/io_Length=encoded frames -> io_Actual.
 * STREAMREAD   iobt_Handle, io_Data/io_Length=buffer for encoded frames.
 * STREAMCTRL   iobt_Handle, iobt_Arg1=BTSCTL_*, iobt_Arg2=value.
 * STREAMCLOSE  iobt_Handle.
 */

/* ---------------------------------------------------------------------- */
/* The request                                                              */
/* ---------------------------------------------------------------------- */

struct IOBTReq {
    struct IOStdReq iobt_Req;          /*  0 standard part (48 bytes)       */
    UBYTE  iobt_Addr[6];               /* 48 Bluetooth address              */
    UBYTE  iobt_AddrType;              /* 54 BTADDR_*                       */
    UBYTE  iobt_Pad0;                  /* 55                                */
    UWORD  iobt_Handle;                /* 56 connection/channel/stream      */
    UWORD  iobt_Pad1;                  /* 58                                */
    ULONG  iobt_Arg1;                  /* 60 command argument               */
    ULONG  iobt_Arg2;                  /* 64 command argument               */
    ULONG  iobt_EventMask;             /* 68 BTEVM_* (WAITEVENT)            */
    LONG   iobt_BTError;               /* 72 detailed error (BTERR_*/HCI)   */
    APTR   iobt_Private;               /* 76 device private, do not touch   */
    ULONG  iobt_Internal;              /* 80 device private, do not touch   */
    ULONG  iobt_Reserved[3];           /* 84 must be 0                      */
};                                     /* 96                                */

#define BTADDR_CLASSIC    0            /* BR/EDR                            */
#define BTADDR_LE_PUBLIC  1
#define BTADDR_LE_RANDOM  2

#define BT_NO_HANDLE      0xFFFF

/* ---------------------------------------------------------------------- */
/* Errors (io_Error). Exec's IOERR_* (negative) are also used:              */
/* IOERR_OPENFAIL, IOERR_ABORTED, IOERR_NOCMD, IOERR_BADLENGTH.             */
/* iobt_BTError holds the detailed code: -io_Error for these, or            */
/* BTERR_HCI_BASE - status for a Bluetooth (HCI/L2CAP/...) status code.     */
/* ---------------------------------------------------------------------- */

#define BTIOERR_NOTREADY      1   /* controller off or not initialised     */
#define BTIOERR_NOMEM         2   /* out of memory / stack pools full      */
#define BTIOERR_BADHANDLE     3   /* unknown handle                        */
#define BTIOERR_NOTFOUND      4   /* unknown device / address              */
#define BTIOERR_BUSY          5   /* operation already running             */
#define BTIOERR_TIMEOUT       6   /* no answer in time (page timeout ...)  */
#define BTIOERR_REJECTED      7   /* remote rejected                       */
#define BTIOERR_AUTHFAIL      8   /* authentication / pairing failed       */
#define BTIOERR_NOTCONNECTED  9   /* no connection                         */
#define BTIOERR_CONNFAIL     10   /* connection failed / lost              */
#define BTIOERR_UNSUPPORTED  11   /* not supported (remote, module, caller) */
#define BTIOERR_LIMIT        12   /* too many connections / streams        */
#define BTIOERR_HWFAIL       13   /* Pi hardware / chip does not respond   */
#define BTIOERR_FIRMWARE     14   /* firmware file missing or rejected     */
#define BTIOERR_INUSE        15   /* in use by other openers               */
#define BTIOERR_BADPARAM     16   /* invalid argument                      */
#define BTIOERR_OVERFLOW     17   /* data lost (buffer overrun)            */
#define BTIOERR_CANCELLED    18   /* cancelled by user or by the remote    */
#define BTIOERR_NOTPAIRED    19   /* no link key                           */
#define BTIOERR_PROTOCOL     20   /* protocol error from the remote        */
#define BTIOERR_STOPPED      21   /* stack stopped / stopping              */
#define BTIOERR_INTERNAL     22   /* internal error (see BoingTooth LOG)   */
#define BTIOERR_FILE         23   /* file I/O error (settings, snoop)      */

#define BTERR_HCI_BASE    (-0x100) /* iobt_BTError = BTERR_HCI_BASE - status */

/* ---------------------------------------------------------------------- */
/* Limits                                                                   */
/* ---------------------------------------------------------------------- */

#define BT_NAME_LEN       64       /* names incl. NUL                       */
#define BT_MAX_CONNECTIONS 7
#define BT_MAX_PADS       4

/* ---------------------------------------------------------------------- */
/* States                                                                   */
/* ---------------------------------------------------------------------- */

#define BTRUN_STOPPED     0        /* no Bluetooth task                     */
#define BTRUN_STARTING    1        /* task running the inits                */
#define BTRUN_RUNNING     2
#define BTRUN_STOPPING    3
#define BTRUN_FAILED      4        /* last start failed (bi_LastError)      */

#define BTCTRL_OFF          0
#define BTCTRL_INITIALIZING 1      /* reset, firmware download, setup       */
#define BTCTRL_WORKING      2
#define BTCTRL_HALTING      3
#define BTCTRL_SLEEPING     4
#define BTCTRL_ERROR        5      /* recovery failed; POWER on retries      */

#define BTSCAN_OFF          0      /* neither connectable nor visible       */
#define BTSCAN_CONNECTABLE  1      /* paired devices can reconnect          */
#define BTSCAN_VISIBLE      2      /* connectable and discoverable          */

/* ---------------------------------------------------------------------- */
/* Modules (log, BTInfo module masks, BTEV_ERROR)                           */
/* ---------------------------------------------------------------------- */

#define BTMOD_DEV     0
#define BTMOD_CFG     1
#define BTMOD_HW      2
#define BTMOD_PORT    3
#define BTMOD_STACK   4            /* BTstack's own log                     */
#define BTMOD_CORE    5
#define BTMOD_HID     6
#define BTMOD_INPUT   7
#define BTMOD_PAD     8
#define BTMOD_SERIAL  9
#define BTMOD_AUDIO  10
#define BTMOD_COUNT  11

#define BTLOG_ERROR   0
#define BTLOG_WARN    1
#define BTLOG_INFO    2
#define BTLOG_DEBUG   3

/* ---------------------------------------------------------------------- */
/* Profiles                                                                 */
/* ---------------------------------------------------------------------- */

#define BTPROFB_HID     0          /* classic HID host                      */
#define BTPROFB_HOGP    1          /* HID over GATT (BLE)                   */
#define BTPROFB_SPP     2
#define BTPROFB_A2DP    3          /* we are source                         */
#define BTPROFB_AVRCP   4          /* we are target                         */
#define BTPROFB_HFP     5          /* we are audio gateway                  */
#define BTPROFB_BAS     6          /* battery service (LE)                  */
#define BTPROFB_NONE    0xFF

#define BTPROF_HID      (1U << BTPROFB_HID)
#define BTPROF_HOGP     (1U << BTPROFB_HOGP)
#define BTPROF_SPP      (1U << BTPROFB_SPP)
#define BTPROF_A2DP     (1U << BTPROFB_A2DP)
#define BTPROF_AVRCP    (1U << BTPROFB_AVRCP)
#define BTPROF_HFP      (1U << BTPROFB_HFP)
#define BTPROF_BAS      (1U << BTPROFB_BAS)

/* Device kinds (from class of device / appearance / HID descriptor) */
#define BTKIND_OTHER      0
#define BTKIND_KEYBOARD   1
#define BTKIND_MOUSE      2
#define BTKIND_COMBO      3        /* keyboard with pointer                 */
#define BTKIND_GAMEPAD    4
#define BTKIND_HEADPHONES 5
#define BTKIND_HEADSET    6        /* with microphone                       */
#define BTKIND_SPEAKER    7
#define BTKIND_SERIAL     8
#define BTKIND_PHONE      9
#define BTKIND_COMPUTER  10

/* ---------------------------------------------------------------------- */
/* GETINFO                                                                  */
/* ---------------------------------------------------------------------- */

#define BTINFO_VERSION 1

/* bi_Transport bits */
#define BTTRF_POLL      0x01
#define BTTRF_IRQ       0x02
#define BTTRF_DMA_TX    0x04
#define BTTRF_DMA_RX    0x08

/* bi_AddrSource */
#define BTADDRSRC_UNKNOWN 0
#define BTADDRSRC_CHIP    1        /* valid address in the chip             */
#define BTADDRSRC_MAC     2        /* derived from the board MAC            */
#define BTADDRSRC_SERIAL  3        /* derived from the board serial         */

/* bi_PowerFlags */
#define BTPWF_FROM_DT   0x01       /* power pin read from the device tree   */
#define BTPWF_SHARED    0x02       /* line shared with Wi-Fi (never off)    */
#define BTPWF_WAS_ON    0x04       /* line was already on at start          */

struct BTInfo {
    UWORD bi_Version;          /*   0 BTINFO_VERSION                        */
    UWORD bi_Size;             /*   2 sizeof(struct BTInfo)                 */
    UWORD bi_DevVersion;       /*   4 device lib_Version                    */
    UWORD bi_DevRevision;      /*   6                                       */
    UBYTE bi_RunState;         /*   8 BTRUN_*                               */
    UBYTE bi_CtrlState;        /*   9 BTCTRL_*                              */
    UBYTE bi_ScanMode;         /*  10 BTSCAN_*                              */
    UBYTE bi_Transport;        /*  11 BTTRF_*                               */
    ULONG bi_Baud;             /*  12 current UART speed                    */
    ULONG bi_UartClock;        /*  16 PL011 clock, Hz                       */
    UBYTE bi_Addr[6];          /*  20 controller address                    */
    UBYTE bi_AddrSource;       /*  26 BTADDRSRC_*                           */
    UBYTE bi_PowerPin;         /*  27 expander pin, 0xFF unknown            */
    UBYTE bi_PowerFlags;       /*  28 BTPWF_*                               */
    UBYTE bi_DmaTx;            /*  29 DMA channel, 0xFF none                */
    UBYTE bi_DmaRx;            /*  30                                       */
    UBYTE bi_Connections;      /*  31 open ACL/LE links                     */
    UWORD bi_Irq;              /*  32 GIC interrupt id, 0 none              */
    UWORD bi_HciVersion;       /*  34                                       */
    UWORD bi_HciRevision;      /*  36                                       */
    UWORD bi_LmpVersion;       /*  38                                       */
    UWORD bi_LmpSubversion;    /*  40 identifies the chip                   */
    UWORD bi_Manufacturer;     /*  42 company id                            */
    ULONG bi_PeriphBase;       /*  44 CPU address of the peripherals        */
    ULONG bi_UartBase;         /*  48 CPU address of the PL011              */
    UBYTE bi_Paired;           /*  52 paired devices                        */
    UBYTE bi_MaxConnections;   /*  53                                       */
    UBYTE bi_Snoop;            /*  54 HCI snoop active                      */
    UBYTE bi_LogLevel;         /*  55 BTLOG_*                               */
    ULONG bi_ModulesUp;        /*  56 1 << BTMOD_* of running modules       */
    ULONG bi_ModulesFailed;    /*  60 1 << BTMOD_* that failed to init      */
    LONG  bi_LastError;        /*  64 last fatal error (iobt_BTError form)  */
    ULONG bi_RxBytes;          /*  68 UART bytes received                   */
    ULONG bi_TxBytes;          /*  72 UART bytes sent                       */
    ULONG bi_RxErrors;         /*  76 overrun/framing/parity                */
    ULONG bi_HwErrors;         /*  80 HCI hardware errors / chip resets     */
    ULONG bi_Uptime;           /*  84 seconds since the stack started       */
    ULONG bi_StackUsed;        /*  88 BT task stack high-water mark, bytes  */
    ULONG bi_StackSize;        /*  92                                       */
    char  bi_Model[48];        /*  96 Pi model (device tree)                */
    char  bi_Firmware[32];     /* 144 firmware file loaded, "" none         */
    char  bi_Name[BT_NAME_LEN];/* 176 local name                            */
    ULONG bi_Reserved[4];      /* 240                                       */
};                             /* 256                                       */

/* ---------------------------------------------------------------------- */
/* GETCONFIG / SETCONFIG                                                    */
/* ---------------------------------------------------------------------- */

#define BTCONFIG_VERSION 1

#define BTCFGF_USE       0x01      /* SETCONFIG: write ENV:                 */
#define BTCFGF_SAVE      0x02      /* SETCONFIG: write ENV: and ENVARC:     */
#define BTCFGF_DEFAULTS  0x10      /* GETCONFIG: built-in defaults          */
#define BTCFGF_SAVED     0x20      /* GETCONFIG: contents of ENVARC:        */

#define BTPAIRMODE_ASK   0         /* every pairing goes to the prefs       */
#define BTPAIRMODE_AUTO  1         /* accept "just works" without asking    */

#define BTAQ_STANDARD    0         /* SBC bitpool 35 (A2DP "middle")        */
#define BTAQ_HIGH        1         /* SBC bitpool 53                        */

#define BTTRANS_AUTO     0         /* best available                        */
#define BTTRANS_POLL     1         /* polling only                          */
#define BTTRANS_IRQ      2         /* interrupts, no DMA                    */
#define BTTRANS_DMA      3         /* DMA (with interrupts if available)    */

struct BTConfig {
    UWORD bc_Version;          /*   0 BTCONFIG_VERSION                      */
    UWORD bc_Size;             /*   2 sizeof(struct BTConfig)               */
    char  bc_Name[BT_NAME_LEN];/*   4 local name                            */
    UBYTE bc_ScanMode;         /*  68 BTSCAN_* at start                     */
    UBYTE bc_AutoReconnect;    /*  69 reconnect paired devices              */
    UWORD bc_VisibleTimeout;   /*  70 s, 0 = no limit                       */
    UBYTE bc_RebootKeys;       /*  72 Ctrl+LGUI+RGUI reboots                */
    UBYTE bc_PadPatch;         /*  73 ReadJoyPort patch at start            */
    UWORD bc_MouseSpeed;       /*  74 percent, 25..400                      */
    UBYTE bc_PairingMode;      /*  76 BTPAIRMODE_*                          */
    UBYTE bc_LegacyPin;        /*  77 allow PIN pairing (pre-2.1 devices)   */
    UBYTE bc_AudioQuality;     /*  78 BTAQ_*                                */
    UBYTE bc_Wideband;         /*  79 prefer mSBC for the microphone        */
    UBYTE bc_Transport;        /*  80 BTTRANS_* (next start)                */
    UBYTE bc_LogLevel;         /*  81 BTLOG_*                               */
    UBYTE bc_Snoop;            /*  82 HCI snoop at start                    */
    BYTE  bc_TaskPri;          /*  83 BT task priority (-5..30, next start) */
    ULONG bc_Baud;             /*  84 0 = automatic (next start)            */
    char  bc_SnoopFile[108];   /*  88                                       */
    UBYTE bc_Reserved[60];     /* 196 must be 0                             */
};                             /* 256                                       */

/* ---------------------------------------------------------------------- */
/* RESIDENT                                                                 */
/* ---------------------------------------------------------------------- */

#define BTRESF_FORCE     0x01

/* ---------------------------------------------------------------------- */
/* Inquiry, pairing, device list                                            */
/* ---------------------------------------------------------------------- */

#define BTINQF_CLASSIC   0x01
#define BTINQF_LE        0x02
#define BTINQF_NAMES     0x04      /* resolve names of found devices        */
#define BTINQF_ALL       (BTINQF_CLASSIC | BTINQF_LE | BTINQF_NAMES)

/* PAIR request flags (iobt_Arg1) and BTEV_PAIR_REQUEST flags (Pair.Flags) */
#define BTPAIRF_MITM      0x01     /* require protection against MITM       */
#define BTPAIRF_INCOMING  0x02     /* event: started by the remote          */
#define BTPAIRF_LE        0x04     /* event: LE (SMP) pairing               */
#define BTPAIRF_SC        0x08     /* event: secure connections             */
#define BTPAIRF_PIN16     0x10     /* event: remote needs a 16-digit PIN    */

/* Pairing methods (BTEV_PAIR_REQUEST Pair.Method) */
#define BTPAIRM_NUMERIC         1  /* confirm that Value is shown remotely  */
#define BTPAIRM_PASSKEY_DISPLAY 2  /* show Value; user types it remotely    */
#define BTPAIRM_PASSKEY_ENTRY   3  /* user enters the remote's passkey      */
#define BTPAIRM_PIN             4  /* legacy PIN                            */
#define BTPAIRM_JUSTWORKS       5  /* confirm pairing without a code        */
#define BTPAIRM_AUTHORIZE       6  /* allow a service connection            */

/* PAIRREPLY iobt_Arg1 */
#define BTPR_REJECT  0
#define BTPR_ACCEPT  1

/* LISTPAIRED iobt_Arg1 */
#define BTLISTF_PAIRED     0x01
#define BTLISTF_CONNECTED  0x02    /* also connected, not paired            */
#define BTLISTF_FOUND      0x04    /* found by the last inquiry, not paired */

/* bd_Flags / Found.Flags */
#define BTDF_PAIRED      0x0001
#define BTDF_BONDED      0x0002    /* keys stored                           */
#define BTDF_TRUSTED     0x0004
#define BTDF_CONNECTED   0x0008
#define BTDF_LE          0x0010
#define BTDF_SC          0x0020    /* secure connections                    */
#define BTDF_FOUND       0x0040
#define BTDF_LEGACY      0x0080    /* pre-2.1, PIN pairing                  */

/* dc_Flags */
#define BTDCF_AUTOCONNECT  0x0001  /* reconnect at start / when seen        */
#define BTDCF_TRUSTED      0x0002  /* services need no authorisation        */
#define BTDCF_INPUT        0x0004  /* deliver its input to input.device     */
#define BTDCF_AUDIO_DEFAULT 0x0008 /* default device of boingtooth.audio    */
#define BTDCF_SWAP_BUTTONS 0x0010  /* mouse: swap left/right                */
#define BTDCF_INVERT_WHEEL 0x0020

#define BTPADPORT_AUTO   (-1)      /* dc_PadPort: first free port           */
#define BTPADPORT_NONE   (-2)      /* never mapped to ReadJoyPort           */

#define BTPADMAP_AUTO    0         /* default button mapping                */
#define BTPADMAP_ALT     1         /* alternative mapping (swap A/B ...)    */

struct BTDeviceConfig {
    UWORD dc_Flags;            /*  0 BTDCF_*                                */
    BYTE  dc_PadPort;          /*  2 0..3, BTPADPORT_*                      */
    UBYTE dc_PadMap;           /*  3 BTPADMAP_*                             */
    UWORD dc_MouseSpeed;       /*  4 percent, 0 = global                    */
    UWORD dc_Pad;              /*  6                                        */
    char  dc_Alias[24];        /*  8 user's name, "" = device name          */
};                             /* 32                                        */

struct BTDeviceInfo {
    UBYTE bd_Addr[6];          /*   0                                       */
    UBYTE bd_AddrType;         /*   6 BTADDR_*                              */
    UBYTE bd_Kind;             /*   7 BTKIND_*                              */
    ULONG bd_ClassOfDevice;    /*   8 0 for LE                              */
    UWORD bd_Appearance;       /*  12 LE appearance, 0 unknown              */
    UWORD bd_Flags;            /*  14 BTDF_*                                */
    UWORD bd_Profiles;         /*  16 BTPROF_* supported                    */
    UWORD bd_ActiveProfiles;   /*  18 BTPROF_* connected                    */
    UWORD bd_Handle;           /*  20 link handle or BT_NO_HANDLE           */
    BYTE  bd_Rssi;             /*  22 dBm, 127 unknown                      */
    UBYTE bd_Battery;          /*  23 percent, 0xFF unknown                 */
    ULONG bd_LastSeen;         /*  24 s since 1-Jan-1978, 0 never           */
    char  bd_Name[BT_NAME_LEN];/*  28                                       */
    struct BTDeviceConfig bd_Config; /* 92                                  */
    ULONG bd_Reserved;         /* 124                                       */
};                             /* 128                                       */

/* ---------------------------------------------------------------------- */
/* Gamepads                                                                 */
/* ---------------------------------------------------------------------- */

#define BTPSF_CONNECTED  0x01
#define BTPSF_ANALOG     0x02      /* has analog axes                       */
#define BTPSF_MAPPED     0x04      /* served through ReadJoyPort ps_Port    */

#define BTHAT_CENTER     0xFF      /* ps_Hat: 0 = up, 1 = up-right, ... 7   */

#define BTAXIS_X   0
#define BTAXIS_Y   1
#define BTAXIS_Z   2
#define BTAXIS_RX  3
#define BTAXIS_RY  4
#define BTAXIS_RZ  5
#define BTAXIS_SLIDER 6
#define BTAXIS_DIAL   7

struct BTPadState {
    UBYTE ps_Slot;             /*  0                                        */
    UBYTE ps_Flags;            /*  1 BTPSF_*                                */
    BYTE  ps_Port;             /*  2 ReadJoyPort port or -1                 */
    UBYTE ps_NumButtons;       /*  3                                        */
    ULONG ps_Buttons;          /*  4 bit n = HID button n+1                 */
    UBYTE ps_Hat;              /*  8 BTHAT_*                                */
    UBYTE ps_NumAxes;          /*  9                                        */
    UWORD ps_Pad;              /* 10                                        */
    WORD  ps_Axis[8];          /* 12 BTAXIS_*, -32768..32767                */
    ULONG ps_JoyPort;          /* 28 value ReadJoyPort() returns (JP_*)     */
    ULONG ps_Seq;              /* 32 incremented on every report            */
    UBYTE ps_Addr[6];          /* 36                                        */
    UWORD ps_Pad2;             /* 42                                        */
    char  ps_Name[32];         /* 44                                        */
    ULONG ps_Reserved;         /* 76                                        */
};                             /* 80                                        */

/* ---------------------------------------------------------------------- */
/* RFCOMM / serial                                                          */
/* ---------------------------------------------------------------------- */

#define BTRFCF_LISTEN    0x01      /* RFCOPEN: wait for an incoming link    */

#define BTPAR_NONE   0
#define BTPAR_ODD    1
#define BTPAR_EVEN   2
#define BTPAR_MARK   3
#define BTPAR_SPACE  4

#define BTFLOW_RTSCTS   0x01
#define BTFLOW_XONXOFF  0x02

#define BTMODEM_DTR  0x01          /* out                                   */
#define BTMODEM_RTS  0x02          /* out                                   */
#define BTMODEM_CTS  0x10          /* in                                    */
#define BTMODEM_DSR  0x20          /* in                                    */
#define BTMODEM_RI   0x40          /* in                                    */
#define BTMODEM_DCD  0x80          /* in                                    */

#define BTRPF_BREAK  0x01          /* RFCSETPARAMS: send a break            */

struct BTRfcParams {
    ULONG rp_Baud;             /*  0 informational (RPN)                    */
    UBYTE rp_DataBits;         /*  4 5..8                                   */
    UBYTE rp_StopBits;         /*  5 1 or 2                                 */
    UBYTE rp_Parity;           /*  6 BTPAR_*                                */
    UBYTE rp_FlowCtl;          /*  7 BTFLOW_*                               */
    UBYTE rp_XOn;              /*  8                                        */
    UBYTE rp_XOff;             /*  9                                        */
    UBYTE rp_ModemOut;         /* 10 BTMODEM_DTR | BTMODEM_RTS              */
    UBYTE rp_Flags;            /* 11 BTRPF_*                                */
    ULONG rp_Reserved[2];      /* 12                                        */
};                             /* 20                                        */

#define BTRSF_OPEN      0x01
#define BTRSF_BREAK     0x02       /* break received                        */
#define BTRSF_OVERRUN   0x04       /* receive data lost                     */
#define BTRSF_REMSTOP   0x08       /* remote flow control stopped us        */

struct BTRfcStatus {
    UBYTE rs_ModemIn;          /*  0 BTMODEM_CTS|DSR|RI|DCD                 */
    UBYTE rs_Flags;            /*  1 BTRSF_*                                */
    UWORD rs_MaxFrame;         /*  2                                        */
    ULONG rs_RxQueued;         /*  4 bytes ready for CMD_READ               */
    ULONG rs_TxQueued;         /*  8 bytes not yet sent                     */
    ULONG rs_Baud;             /* 12 as negotiated                          */
    ULONG rs_Reserved[2];      /* 16                                        */
};                             /* 24                                        */

/* ---------------------------------------------------------------------- */
/* Audio streams (frame formats final in F3 by P6)                          */
/* ---------------------------------------------------------------------- */

#define BTSTREAM_A2DP    1         /* headphones, we are source             */
#define BTSTREAM_HFP     2         /* headset (microphone + speaker)        */

#define BTCODEC_SBC      1
#define BTCODEC_MSBC     2
#define BTCODEC_CVSD     3         /* 16-bit PCM 8 kHz over HCI             */

#define BTCHMODE_MONO    0
#define BTCHMODE_DUAL    1
#define BTCHMODE_STEREO  2
#define BTCHMODE_JOINT   3

#define BTSPF_NOWAIT     0x01      /* STREAMOPEN: fail if the remote is busy */

struct BTStreamParams {
    UBYTE sp_Kind;             /*  0 BTSTREAM_*                             */
    UBYTE sp_Codec;            /*  1 BTCODEC_* (out)                        */
    UBYTE sp_Channels;         /*  2 in: wish, out: negotiated              */
    UBYTE sp_ChannelMode;      /*  3 BTCHMODE_*                             */
    ULONG sp_SampleRate;       /*  4 Hz                                     */
    UBYTE sp_BlockLength;      /*  8 SBC                                    */
    UBYTE sp_Subbands;         /*  9 SBC                                    */
    UBYTE sp_Allocation;       /* 10 SBC: 0 loudness, 1 SNR                 */
    UBYTE sp_Bitpool;          /* 11 SBC                                    */
    UWORD sp_FrameBytes;       /* 12 encoded frame size                     */
    UWORD sp_FrameSamples;     /* 14 PCM samples per channel per frame      */
    UWORD sp_FramesPerPacket;  /* 16                                        */
    UWORD sp_MaxPacket;        /* 18                                        */
    UWORD sp_LatencyMs;        /* 20 estimate                               */
    UBYTE sp_Volume;           /* 22 0..127 (AVRCP absolute volume)         */
    UBYTE sp_Flags;            /* 23 BTSPF_*                                */
    ULONG sp_Reserved[4];      /* 24                                        */
};                             /* 40                                        */

#define BTSCTL_START     1         /* start streaming                       */
#define BTSCTL_SUSPEND   2
#define BTSCTL_VOLUME    3         /* iobt_Arg2 = 0..127                    */
#define BTSCTL_MICGAIN   4         /* HFP, iobt_Arg2 = 0..15                */

#define BTSS_CLOSED      0         /* stream states (Stream.State)          */
#define BTSS_OPENING     1
#define BTSS_OPEN        2
#define BTSS_STREAMING   3
#define BTSS_SUSPENDED   4

/* ---------------------------------------------------------------------- */
/* Events (BTCMD_WAITEVENT)                                                 */
/* ---------------------------------------------------------------------- */

/* Event class = high byte of be_Type; mask bit = 1 << class */
#define BTEVC_STATE      0
#define BTEVC_DISCOVERY  1
#define BTEVC_DEVICE     2
#define BTEVC_PAIRING    3
#define BTEVC_PAD        4
#define BTEVC_SERIAL     5
#define BTEVC_AUDIO      6
#define BTEVC_AVRCP      7
#define BTEVC_ERROR      8

#define BTEVM_STATE      (1UL << BTEVC_STATE)
#define BTEVM_DISCOVERY  (1UL << BTEVC_DISCOVERY)
#define BTEVM_DEVICE     (1UL << BTEVC_DEVICE)
#define BTEVM_PAIRING    (1UL << BTEVC_PAIRING)  /* also marks the opener as
                                                    a pairing agent (UI)    */
#define BTEVM_PAD        (1UL << BTEVC_PAD)
#define BTEVM_SERIAL     (1UL << BTEVC_SERIAL)
#define BTEVM_AUDIO      (1UL << BTEVC_AUDIO)
#define BTEVM_AVRCP      (1UL << BTEVC_AVRCP)
#define BTEVM_ERROR      (1UL << BTEVC_ERROR)
#define BTEVM_ALL        0x000001FFUL

#define BTEV_CLASS(t)    ((t) >> 8)

#define BTEV_STATE            0x0001 /* State: run/controller/scan state     */
#define BTEV_DEVICE_FOUND     0x0101 /* Found: inquiry/scan result           */
#define BTEV_NAME             0x0102 /* Name: remote name resolved           */
#define BTEV_INQUIRY_DONE     0x0103 /* be_Detail = devices found            */
#define BTEV_CONNECTED        0x0201 /* Conn: ACL/LE link up                 */
#define BTEV_DISCONNECTED     0x0202 /* Conn: link down, Reason              */
#define BTEV_PROFILE_UP       0x0203 /* Conn, be_Profile                     */
#define BTEV_PROFILE_DOWN     0x0204 /* Conn, be_Profile                     */
#define BTEV_DEVICE_CHANGED   0x0205 /* Device: record added/removed/changed */
#define BTEV_BATTERY          0x0206 /* Battery                              */
#define BTEV_PAIR_REQUEST     0x0301 /* Pair: answer with PAIRREPLY          */
#define BTEV_PAIR_KEYPRESS    0x0302 /* Pair: Digits typed on the remote     */
#define BTEV_PAIR_DONE        0x0303 /* be_Status = result                   */
#define BTEV_PAIR_CANCEL      0x0304 /* request withdrawn (close the dialog) */
#define BTEV_PAD_ATTACHED     0x0401 /* Pad                                  */
#define BTEV_PAD_DETACHED     0x0402 /* Pad                                  */
#define BTEV_RFC_STATE        0x0501 /* Rfc: channel opened/closed           */
#define BTEV_RFC_INCOMING     0x0502 /* Rfc: incoming SPP connection         */
#define BTEV_RFC_MODEM        0x0503 /* Rfc: modem lines changed             */
#define BTEV_STREAM_STATE     0x0601 /* Stream                               */
#define BTEV_STREAM_VOLUME    0x0602 /* Stream.Volume set by the remote      */
#define BTEV_HFP              0x0603 /* Hfp                                  */
#define BTEV_AVRCP_KEY        0x0701 /* Avrcp                                */
#define BTEV_ERROR            0x0801 /* Error                                */

#define BTEVF_LOST       0x0001    /* events were dropped before this one   */

/* Device.Change */
#define BTDEVCH_ADDED    1
#define BTDEVCH_REMOVED  2
#define BTDEVCH_UPDATED  3

/* Battery.Source */
#define BTBATT_HID       1
#define BTBATT_BAS       2
#define BTBATT_HFP       3

/* Rfc.State */
#define BTRFC_CLOSED     0
#define BTRFC_OPEN       1

/* Hfp.What */
#define BTHFP_SCO_UP     1
#define BTHFP_SCO_DOWN   2
#define BTHFP_SPK_GAIN   3         /* Value 0..15                           */
#define BTHFP_MIC_GAIN   4         /* Value 0..15                           */
#define BTHFP_BUTTON     5         /* headset button pressed                */

/* Avrcp.Op (AVRCP pass-through operation ids) */
#define BTAVRCP_VOLUP    0x41
#define BTAVRCP_VOLDOWN  0x42
#define BTAVRCP_PLAY     0x44
#define BTAVRCP_STOP     0x45
#define BTAVRCP_PAUSE    0x46
#define BTAVRCP_REWIND   0x48
#define BTAVRCP_FFWD     0x49
#define BTAVRCP_NEXT     0x4B
#define BTAVRCP_PREV     0x4C

struct BTEvent {
    UWORD be_Type;             /*  0 BTEV_*                                 */
    UWORD be_Flags;            /*  2 BTEVF_*                                */
    ULONG be_Seq;              /*  4 running event number                   */
    ULONG be_Time;             /*  8 ms since the stack started             */
    UBYTE be_Addr[6];          /* 12                                        */
    UBYTE be_AddrType;         /* 18 BTADDR_*                               */
    UBYTE be_Profile;          /* 19 BTPROFB_*                              */
    UWORD be_Handle;           /* 20                                        */
    WORD  be_Status;           /* 22 0 or BTIOERR_*                         */
    LONG  be_Detail;           /* 24 iobt_BTError form / count / reason     */
    union {                    /* 28, 68 bytes                              */
        struct { UBYTE RunState, CtrlState, ScanMode, Pad; LONG Error; } State;
        struct { ULONG ClassOfDevice; BYTE Rssi; UBYTE Flags; UWORD Appearance;
                 UWORD Profiles; UBYTE Kind; UBYTE Pad; char Name[56]; } Found;
        struct { char Name[BT_NAME_LEN]; UBYTE Pad[4]; } Name;
        struct { UWORD Profiles; UWORD Reason; ULONG ClassOfDevice; UBYTE Kind;
                 UBYTE Pad[3]; char Name[56]; } Conn;
        struct { UWORD Change; UWORD Flags; } Device;
        struct { UBYTE Percent; UBYTE Source; UWORD Pad; } Battery;
        struct { UBYTE Method; UBYTE Flags; UBYTE Digits; UBYTE Pad;
                 ULONG Value; ULONG ClassOfDevice; char Name[56]; } Pair;
        struct { UBYTE Slot; BYTE Port; UBYTE NumButtons; UBYTE NumAxes;
                 char Name[32]; } Pad;
        struct { UWORD State; UBYTE ModemIn; UBYTE Channel; ULONG RxQueued;
                 UWORD MaxFrame; UWORD Pad; } Rfc;
        struct { UBYTE Kind; UBYTE State; UBYTE Codec; UBYTE Volume;
                 ULONG SampleRate; UBYTE Channels; UBYTE Pad[3]; } Stream;
        struct { UBYTE What; UBYTE Value; UWORD Pad; } Hfp;
        struct { UBYTE Op; UBYTE Pressed; UBYTE Volume; UBYTE Pad; } Avrcp;
        struct { UBYTE Module; UBYTE Level; UWORD Pad; char Text[64]; } Error;
        UBYTE Raw[68];
    } be_U;
};                             /* 96                                        */

#endif /* DEVICES_BOINGTOOTH_H */
```

### 3.1 Notes on the API

- **Who serves what.** P7: `GETINFO`, `POWER`/`SETNAME`/`SETSCAN` (front end, calls P3),
  `GETCONFIG`, `SETCONFIG`, `RESIDENT`, `WAITEVENT`, `LOGREAD`, `SNOOP` (calls P2), `CMD_FLUSH`,
  `NSCMD_DEVICEQUERY`. P3: discovery, devices, pairing. P4: `PADREAD`, `PADPATCH`. P5: `RFC*`,
  `CMD_READ`, `CMD_WRITE`. P6: `STREAM*`.
- **Reserved command slots** (19–23, 33–39, 42–47, 52–55, 61–63) let F3 add a command a package
  finds missing without renumbering; any addition goes through the integrator.
- **Clients must have no request pending when they call `CloseDevice`** (Exec rule). The device
  still copes: `Close` aborts what the opener left pending (§5.3).
- **Pairing agent:** an opener whose event mask contains `BTEVM_PAIRING` is a pairing UI. P3
  asks `dev_have_listener(BTEVM_PAIRING)`; with no agent it applies the policy of
  `bc_PairingMode` (accept "just works" if `BTPAIRMODE_AUTO`, reject the rest).

---

## 4. `src/common/` (F3 headers, F4 sources)

### 4.1 `compiler.h`

```c
#define REGARG(arg, reg)   arg asm(reg)          /* as Emu68-tools common/compiler.h */
#define UNUSED(x)          ((void)(x))
#define LIKELY(x)          __builtin_expect(!!(x), 1)
#define UNLIKELY(x)        __builtin_expect(!!(x), 0)
#define STATIC_ASSERT(cond, name) typedef char static_assert_##name[(cond) ? 1 : -1]
```
`__INTELLISENSE__` variant of `REGARG` as in WiFiPi (`arg` only).

### 4.2 `config.h` (build-time constants)

| Macro | Value | Use |
|---|---|---|
| `BT_DEVICE_NAME` | `"boingtooth.device"` | RomTag name |
| `BT_TASK_NAME` | `"BoingTooth"` | BT process name |
| `BT_TASK_PRI_DEFAULT` | `10` | above applications, below `input.device` (20) |
| `BT_TASK_STACK` | `32768` | BT process stack; high-water mark in `bi_StackUsed` |
| `BT_EVQ_LEN` | `64` | events queued per opener |
| `BT_LOG_RING_SIZE` | `65536` | log ring bytes |
| `BT_LOG_LINE_MAX` | `200` | longest formatted log message |
| `BT_ENV_DIR` / `BT_ENVARC_DIR` | `"ENV:BoingTooth"` / `"ENVARC:BoingTooth"` | settings, TLV, records |
| `BT_SETTINGS_FILE` | `"BoingTooth.prefs"` | global settings file |
| `BT_FIRMWARE_DIR` | `"DEVS:Firmware/BoingTooth"` | `.hcd` files (P2) |
| `BT_SNOOP_DEFAULT` | `"RAM:BoingTooth.btsnoop"` | default snoop file |
| `BT_STOP_TIMEOUT_MS` | `3000` | wait for HCI off at shutdown |
| `BT_POWER_TIMEOUT_MS` | `30000` | `BTCMD_POWER` on, firmware download included |
| `BT_INFO_PERIOD_MS` | `1000` | `BTInfo` refresh |
| `BT_DEFAULT_NAME` | `"Amiga"` | default local name |
| `BT_VERSION`, `BT_REVISION`, `BT_DATE`, `VERSION_STRING`, `DEVICE_IDSTRING` | from CMake (§9.3) | |

### 4.3 `mmio.h`

All `static inline`, for Pi registers (little endian, mapped cached by Emu68 — research §1.4:
poll status bits, do not rely on write ordering).

| Function | Behaviour |
|---|---|
| `void mmio_barrier(void)` | `__asm__ volatile("nop" ::: "memory")` (68040 `nop` serialises) |
| `ULONG rd32le(volatile const void *a)` | barrier, 32-bit read, `__builtin_bswap32` |
| `void wr32le(volatile void *a, ULONG v)` | 32-bit write of `bswap32(v)`, barrier |
| `UWORD rd16le(...)`, `void wr16le(...)` | same, 16 bit |
| `UBYTE rd8(...)`, `void wr8(...)` | byte access with barrier |
| `void mmio_set32le(a, bits)` / `mmio_clr32le(a, bits)` | read-modify-write |
| `void mmio_mask32le(a, mask, val)` | `(r & ~mask) | (val & mask)` |
| `LE32(x)`, `LE16(x)` | byte swap macros for DMA control blocks in RAM |

### 4.4 `errors.h`, `errors.c`

```c
typedef LONG BTErr;                              /* 0 = OK, negative = error */
#define BT_OK              0
#define BTERR_NOTREADY     (-BTIOERR_NOTREADY)    /* one per BTIOERR_*, same names */
...                                               /* ... through BTERR_FILE */
#define BTERR_ABORTED      (-0x80 + IOERR_ABORTED)   /* Exec errors: -0x80 + IOERR_x */
#define BTERR_NOCMD        (-0x80 + IOERR_NOCMD)
#define BTERR_BADLENGTH    (-0x80 + IOERR_BADLENGTH)
#define BTERR_OPENFAIL     (-0x80 + IOERR_OPENFAIL)
#define BTERR_HCI(status)  (BTERR_HCI_BASE - (LONG)(status))   /* -0x101..-0x1FF */
#define BTERR_IS_HCI(e)    ((e) < BTERR_HCI_BASE && (e) >= BTERR_HCI_BASE - 0xFF)
```

| Function | Behaviour |
|---|---|
| `BYTE err_to_ioerr(BTErr e)` | `0`→0; `-1..-23`→`-e`; Exec range → `IOERR_x`; HCI → table below; anything else → `BTIOERR_INTERNAL` |
| `BTErr err_from_status(UBYTE status)` | `0`→`BT_OK`, else `BTERR_HCI(status)` (BTstack `ERROR_CODE_*` and its own `BTSTACK_*`/`L2CAP_*` status values from `bluetooth.h` share the byte range) |
| `const char *err_name(BTErr e)` | short constant name for logs (`"NOTREADY"`, `"HCI"`, ...) |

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

```c
extern volatile UBYTE log_level;                 /* current BTLOG_* */
#define BT_LOG(level, module, ...) \
    do { if ((level) <= log_level) log_write((level), (module), __VA_ARGS__); } while (0)
```

| Function | Behaviour |
|---|---|
| `void log_init(void)` | ring empty, `log_level = BTLOG_INFO`; called by device `Init` |
| `void log_set_level(UBYTE l)` / `UBYTE log_get_level(void)` | clamp to `BTLOG_DEBUG` |
| `void log_write(UBYTE level, UBYTE module, const char *fmt, ...)` | `log_vwrite` |
| `void log_vwrite(UBYTE level, UBYTE module, const char *fmt, va_list ap)` | formats with `vsnprintf` (C99 conversions, so BTstack's format strings work) into a `BT_LOG_LINE_MAX` stack buffer, takes the time (`ReadEClock` on `TimerBase`, converted to ms since `log_init`), then under `Forbid()` appends a record; when full, drops the oldest records. Never from interrupts. |
| `ULONG log_read_text(ULONG from, char *buf, ULONG len, ULONG *next, ULONG *lost)` | copies, under `Forbid()`, whole records starting at record number `from` (0 or older than the oldest → oldest; `*lost` = records skipped) as text lines `"%6lu.%03lu E CORE  message\n"` (time s.ms, level letter `E W I D`, module name padded to 5); stops at the first record that does not fit; returns bytes written |
| `void log_assert_fail(const char *file, int line)` | `BT_LOG(ERROR, STACK, "assert %s:%d")` and, on the BT task, `dev_post_error()`; execution continues (a device cannot abort) |
| `void log_hexdump(UBYTE level, UBYTE module, const void *p, ULONG n)` | 16 bytes per line, DEBUG diagnostics |

Record: `UWORD len; UBYTE level; UBYTE module; ULONG seq; ULONG time_ms; char text[len-12]`,
padded to an even size, kept in a static 64 KB array. Module names:
`DEV CFG HW PORT STACK CORE HID INPUT PAD SER AUD`.

### 4.6 `libc_min.h`, `libc_min.c`

No C library is linked (`-nostdlib`). BTstack's sources include `<string.h>`, `<stdio.h>`,
`<stdint.h>`, `<inttypes.h>`, `<stdarg.h>` from the toolchain; `libc_min.c` implements the
functions they use (checked with grep over `src/`, `src/classic/`, `src/ble/`, `chipset/bcm/`,
`platform/embedded/`, `3rd-party/micro-ecc`, `3rd-party/rijndael` at the pinned commit) with the
standard prototypes. `libc_min.h` includes those standard headers and documents the guaranteed
set. Built as the static library `btcommon`, linked into every binary (device, AHI driver,
`btserial.device`, command, prefs).

| Function | Notes |
|---|---|
| `memcpy`, `memmove`, `memset`, `memcmp`, `memchr` | longword loops when aligned; `memmove` handles overlap |
| `strlen`, `strnlen`, `strcmp`, `strncmp`, `strcpy`, `strncpy`, `strchr`, `strrchr`, `strcat` | standard |
| `vsnprintf`, `snprintf`, `sprintf`, `vsprintf` | `%d %i %u %x %X %o %c %s %p %%`, flags `- 0 + space #`, width, precision, `*`, modifiers `hh h l ll z j t` (`ll` via libgcc 64-bit division); returns the would-be length (C99) |
| `printf`, `vprintf`, `puts`, `putchar` | route to `log_vwrite(BTLOG_DEBUG, BTMOD_STACK, ...)` through a weak hook (`libc_print_hook`); no output in binaries without the hook |
| `abs`, `labs` | standard |
| `malloc`, `calloc`, `realloc`, `free` | `AllocVec(MEMF_ANY|MEMF_CLEAR)` with an 8-byte size header; task context only (not used by BTstack unless P2 sets `HAVE_MALLOC`) |

`assert` is not provided: P2 maps `btstack_assert` to `log_assert_fail` in `btstack_config.h`.

---

## 5. `src/device/`

### 5.1 Data structures (`dev.h`)

```c
struct DevOpener {
    struct MinNode   o_Node;          /* in db_Openers (Forbid)              */
    ULONG            o_Flags;         /* DOF_NOSTART                         */
    ULONG            o_EvMask;        /* BTEVM_* from the last WAITEVENT     */
    UWORD            o_EvHead;        /* oldest queued event                 */
    UWORD            o_EvCount;
    ULONG            o_EvLost;        /* dropped since last delivery         */
    struct IOBTReq  *o_Wait;          /* pending WAITEVENT or NULL           */
    struct Task     *o_Task;          /* opener task (diagnostics)           */
    struct BTEvent   o_Ev[BT_EVQ_LEN];
};

struct DevBase {
    struct Device    db_Device;
    UWORD            db_Pad;
    BPTR             db_SegList;
    struct Unit      db_Unit;          /* unit 0                              */
    struct MsgPort   db_Port;          /* command port; mp_SigTask = BT task  */
    struct MinList   db_Openers;       /* Forbid                              */
    struct MinList   db_Held;          /* BT task only                        */
    struct MinList   db_Gate;          /* BT task only: wait for WORKING      */
    struct Process  *db_Task;          /* BT process or NULL                  */
    volatile UBYTE   db_RunState;      /* BTRUN_*                             */
    volatile UBYTE   db_CtrlState;     /* BTCTRL_*                            */
    UBYTE            db_Resident;
    UBYTE            db_Restart;       /* Open during STOPPING                */
    BYTE             db_CtlSig;        /* control signal of the BT task       */
    UBYTE            db_StopPhase;     /* 0 none, 1 profiles down, 2 HCI off  */
    UWORD            db_Pad2;
    volatile ULONG   db_CtlFlags;      /* DCF_ABORT | DCF_CONFIG | DCF_STOP   */
    struct IOBTReq  *db_StopReq;       /* replied when stopped                */
    ULONG            db_EventSeq;
    BTErr            db_LastError;
    ULONG            db_ModUp, db_ModFailed;   /* 1 << BTMOD_*                */
    struct timerequest db_TimeReq;     /* opens TimerBase (UNIT_ECLOCK)       */
    struct BTInfo    db_Info;          /* snapshot, Forbid                    */
    const struct DevHandler *db_Index[BTCMD_LAST + 1];
    UBYTE            db_IndexMod[BTCMD_LAST + 1];  /* module index            */
};

/* IOBTReq.iobt_Internal (device private) */
#define IOBTI_STATE_MASK  0x03   /* IOBTS_IDLE / QUEUED / ACTIVE / HELD */
#define IOBTI_ABORT       0x04   /* abort requested                        */
#define IOBTI_GATED       0x08   /* in db_Gate                             */
```

Globals defined in `device.c` (used by every package; **no other package defines them**):
`struct ExecBase *SysBase`, `struct DosLibrary *DOSBase`, `struct Library *UtilityBase`,
`struct Device *TimerBase`, `struct DevBase *DevBase`.

### 5.2 `dispatch.h` — interface for the packages (F3 text, essential part)

```c
#include <devices/boingtooth.h>
#include "errors.h"

#define DEV_HELD  1                          /* handler kept the request       */

typedef LONG (*DevCmdFn)(struct IOBTReq *io);   /* BT_OK/BTERR_x or DEV_HELD   */
typedef void (*DevAbortFn)(struct IOBTReq *io); /* must end in dev_reply()     */

#define DHF_QUICK  0x0001   /* runs in the caller's context: reentrant, no
                               BTstack calls, no Wait(); P4's PADREAD only     */
#define DHF_READY  0x0002   /* needs BTCTRL_WORKING: held while INITIALIZING,
                               BTERR_NOTREADY when OFF/ERROR                   */
#define DHF_ANY    0x0004   /* accepted from BTOPF_NOSTART openers too         */

struct DevHandler {
    UWORD      dh_Command;                   /* 0 terminates the table        */
    UWORD      dh_Flags;
    DevCmdFn   dh_Fn;
    DevAbortFn dh_Abort;                     /* required if dh_Fn can hold    */
};

/* Each package exports (DESIGN §6.5): */
extern const struct DevHandler core_dev_handlers[];   /* P3 */
extern const struct DevHandler hid_dev_handlers[];    /* P4 */
extern const struct DevHandler ser_dev_handlers[];    /* P5 */
extern const struct DevHandler aud_dev_handlers[];    /* P6 */

void  dev_reply(struct IOBTReq *io, BTErr err);  /* complete a held request   */
APTR  dev_opener(const struct IOBTReq *io);      /* identity of the opener    */
void  dev_event_init(struct BTEvent *ev, UWORD type);
void  dev_event_addr(struct BTEvent *ev, const UBYTE addr[6], UBYTE type);
void  dev_post_event(const struct BTEvent *ev);  /* BT task only              */
BOOL  dev_have_listener(ULONG evmask);
void  dev_post_error(UBYTE module, BTErr err, const char *fmt, ...);
void  dev_report_fatal(BTErr err);               /* controller unusable       */
UBYTE dev_ctrl_state(void);                      /* BTCTRL_*                  */
```

`cfg.h` exports `const struct BTConfig *cfg_get(void)` (BT task view, stable during one run-loop
callback) and `void cfg_copy(struct BTConfig *out)` (any task).

### 5.3 `device.c`

RomTag as WiFiPi: `RTC_MATCHWORD`, `RTF_AUTOINIT`, version `BT_VERSION`, `NT_DEVICE`, priority 0,
name `BT_DEVICE_NAME`, id string `DEVICE_IDSTRING`, `InitTable = { sizeof(struct DevBase),
dev_functions, NULL, dev_init }`. A separate `static const char dev_verstring[] =
VERSION_STRING;` (`$VER:`). Function table: Open, Close, Expunge, ExtFunc, BeginIO, AbortIO, -1.

| Function | Behaviour |
|---|---|
| `struct DevBase *dev_init(REGARG(struct DevBase *db,"d0"), REGARG(BPTR seg,"a0"), REGARG(struct ExecBase *sb,"a6"))` | Under Forbid (Exec). Sets `SysBase`, `DevBase`; opens `dos.library` 37, `utility.library` 37, `timer.device` `UNIT_ECLOCK` into `db_TimeReq` (`TimerBase`); inits lists, `db_Port` (`NT_MSGPORT`, `PA_IGNORE`, no task yet), unit; `log_init()`; `cfg_defaults()`; `dispatch_build()` — on duplicate command or a table error returns NULL (device not added). Never touches hardware. |
| `void dev_open(REGARG(struct IOBTReq *io,"a1"), REGARG(ULONG unit,"d0"), REGARG(ULONG flags,"d1"), REGARG(struct DevBase *db,"a6"))` | Exec Forbid. Unit ≠ 0 → `IOERR_OPENFAIL`; `mn_Length < sizeof(struct IOBTReq)` → `IOERR_BADLENGTH`. Allocates a `DevOpener` (`MEMF_PUBLIC|MEMF_CLEAR`, ~6.2 KB), links it, `io->iobt_Private = opener`, `io_Unit = &db_Unit`, counts up, clears `LIBF_DELEXP`. Unless `BTOPF_NOSTART`: if `RUNNING`/`STARTING` nothing; if `STOPPED`/`FAILED` `dev_stack_start()` (failure → undo, `IOERR_OPENFAIL`); if `STOPPING` set `db_Restart`. Never waits. |
| `BPTR dev_close(REGARG(struct IOBTReq *io,"a1"), REGARG(struct DevBase *db,"a6"))` | If the BT task runs: `io_Command = DEVCMD_CLOSE`, `PutMsg(&db_Port)`, `WaitIO(io)` — the BT task aborts the opener's pending requests (`IOERR_ABORTED`), calls every module's opener-gone hook, unlinks and frees the opener, replies. Otherwise unlink/free directly. Counts down; `io_Device = io_Unit = (APTR)-1`. If the open count is now 0, not resident and the task runs: `io_Command = DEVCMD_STOP`, `PutMsg`, `WaitIO` (replied when the task is about to exit, ≤ ~4 s). Then if `LIBF_DELEXP` → `return dev_expunge(db)`. |
| `BPTR dev_expunge(REGARG(struct DevBase *db,"a6"))` | If open count > 0 or `db_RunState != STOPPED` → set `LIBF_DELEXP`, return 0. Else `Remove` node, close timer/utility/dos, free the base, return the seglist. Never waits. |
| `ULONG dev_extfunc(void)` | returns 0 |
| `void dev_beginio(REGARG(struct IOBTReq *io,"a1"), REGARG(struct DevBase *db,"a6"))` | `io_Error = 0`, `iobt_BTError = 0`, `ln_Type = NT_MESSAGE`. `NSCMD_DEVICEQUERY` → quick. Lookup in `db_Index` (unknown → `IOERR_NOCMD`). `DHF_QUICK` → if the owning module is up, call the handler here and reply unless `IOF_QUICK` (module down → `BTIOERR_STOPPED`). `BTCMD_RESIDENT` → `ctrl_resident_front()` (§5.7). Otherwise: if run state is not `STARTING`/`RUNNING` → reply `BTIOERR_STOPPED`; if the opener is `NOSTART` and the handler lacks `DHF_ANY` → `BTIOERR_STOPPED` unless the stack runs; else clear `IOF_QUICK`, state `QUEUED`, `PutMsg(&db_Port, io)`. |
| `LONG dev_abortio(REGARG(struct IOBTReq *io,"a1"), REGARG(struct DevBase *db,"a6"))` | `Forbid()`. State `QUEUED` and still `NT_MESSAGE` → `Remove`, `IOERR_ABORTED`, `ReplyMsg`. State `ACTIVE`/`HELD` → set `IOBTI_ABORT`, `db_CtlFlags |= DCF_ABORT`, `Signal(db_Task, 1 << db_CtlSig)`. `Permit()`. Returns 0. |

`NSCMD_DEVICEQUERY` returns `NSDEVTYPE_UNKNOWN` and the list of commands present in `db_Index`
(plus `NSCMD_DEVICEQUERY`), built once at `Init` into a static `UWORD[]`.

### 5.4 `dispatch.c`

Module table (static, in init order):

| idx | Module | init | shutdown | handlers | config hook | opener-gone hook | fatal |
|---|---|---|---|---|---|---|---|
| 0 | `dev` | `ctrl_init` | `ctrl_shutdown` | `dev_ctrl_handlers` | `ctrl_config_changed` | `evq_opener_gone` | yes |
| 1 | `hw` (P1) | `hw_init` | `hw_shutdown` | — | — | — | yes |
| 2 | `port` (P2) | `port_init` | `port_shutdown` | — | `port_config_changed` | — | yes |
| 3 | `core` (P3) | `core_init` | `core_shutdown` | `core_dev_handlers` | `core_config_changed` | `core_opener_gone` | yes |
| 4 | `hid` (P4) | `hid_init` | `hid_shutdown` | `hid_dev_handlers` | `hid_config_changed` | — | no |
| 5 | `serial` (P5) | `ser_init` | `ser_shutdown` | `ser_dev_handlers` | — | `ser_opener_gone` | no |
| 6 | `audio` (P6) | `aud_init` | `aud_shutdown` | `aud_dev_handlers` | `aud_config_changed` | `aud_opener_gone` | no |

Note: `ctrl_init` (module 0) runs **after** `port_init` (it registers a BTstack handler and timer);
the table order is the dispatch order, the init order is §5.6.

| Function | Behaviour |
|---|---|
| `BOOL dispatch_build(struct DevBase *db)` | Fills `db_Index`/`db_IndexMod` from all tables; command > `BTCMD_LAST` or already taken → `log` + FALSE |
| `const struct DevHandler *dispatch_lookup(UWORD cmd, UBYTE *mod)` | index lookup, any context |
| `void dispatch_port(void)` | BT task. Loop: `Forbid(); io = GetMsg(&db_Port); if (io) state = ACTIVE; Permit();` then `DEVCMD_CLOSE` → `dispatch_close_opener`; `DEVCMD_STOP` → `task_stop_request(io)`; else `dispatch_one(io)` |
| `static void dispatch_one(struct IOBTReq *io)` | abort flag already set → `IOERR_ABORTED`. Module of the command not up → `BTERR_UNSUPPORTED`. `DHF_READY`: state `INITIALIZING` → append to `db_Gate` (`IOBTI_GATED`, state `HELD`); `OFF`/`ERROR`/`HALTING` → `BTERR_NOTREADY`. Call handler; `DEV_HELD` → add to `db_Held`, state `HELD`; else `dev_reply(io, r)` |
| `void dev_reply(struct IOBTReq *io, BTErr err)` | remove from `db_Held`/`db_Gate` if there, `iobt_BTError = err`, `io_Error = err_to_ioerr(err)`, state `IDLE`, `ReplyMsg` |
| `void dispatch_ctl(void)` | BT task, on the control signal: atomically take `db_CtlFlags`; `DCF_ABORT` → for each request in `db_Held`/`db_Gate` with `IOBTI_ABORT`: gated → `dev_reply(ABORTED)`; held → its handler's `dh_Abort(io)`; `DCF_CONFIG` → `cfg_refresh()` then every module's config hook |
| `void dispatch_gate_run(UBYTE ctrl)` | on controller state change: `WORKING` → replay gated requests in order through `dispatch_one`; `OFF`/`ERROR` → `dev_reply(BTERR_NOTREADY)` each |
| `void dispatch_flush_opener(struct DevOpener *o, BTErr err)` | every queued/gated/held request of `o`: queued/gated → `dev_reply(err)`; held → `dh_Abort` (with `IOBTI_ABORT`); then `evq_opener_gone(o)` |
| `void dispatch_close_opener(struct IOBTReq *io)` | `dispatch_flush_opener(o, BTERR_ABORTED)`, module opener-gone hooks, `Forbid` unlink, `FreeMem`, `ReplyMsg(io)` |
| `void dispatch_fail_all(BTErr err)` | shutdown: every queued, gated and held request → abort hook or `dev_reply(err)`; held requests still present after the hooks are replied with `err` directly (the modules are shut down by then) |
| `BTErr modules_init(void)`, `void modules_shutdown(int from)`, `void modules_config_changed(void)`, `void modules_opener_gone(APTR o)` | loops over the table in §5.6 order |
| `APTR dev_opener(const struct IOBTReq *io)` | `io->iobt_Private` |
| `void dev_post_error(UBYTE m, BTErr e, const char *fmt, ...)` | `BT_LOG(ERROR, m)`, then a `BTEV_ERROR` event with the text (first 63 chars) |
| `void dev_report_fatal(BTErr e)` | `db_LastError = e`, controller state `BTCTRL_ERROR`, gate failed, `BTEV_STATE` |

`CMD_FLUSH` (P7 handler): `dispatch_flush_opener(opener, BTERR_ABORTED)` except itself.

### 5.5 `events.c`

| Function | Behaviour |
|---|---|
| `void dev_event_init(struct BTEvent *ev, UWORD type)` | zero, `be_Type`, `be_Profile = BTPROFB_NONE`, `be_Handle = BT_NO_HANDLE` |
| `void dev_event_addr(struct BTEvent *ev, const UBYTE a[6], UBYTE t)` | copy |
| `void dev_post_event(const struct BTEvent *ev)` | BT task. Sets `be_Seq = ++db_EventSeq`, `be_Time = btstack_run_loop_get_time_ms()`. `Forbid()`; for each opener with `o_EvMask & (1 << BTEV_CLASS(type))`: if full, drop the oldest and `o_EvLost++`; append; mark the next delivered event `BTEVF_LOST` when `o_EvLost`. Then `evq_deliver(o)` for openers with `o_Wait`. `Permit()`. |
| `static void evq_deliver(struct DevOpener *o)` | copies as many queued events as fit (`io_Length / 96`) into `o_Wait->io_Data`, `io_Actual`, `iobt_Arg1` = remaining, `dev_reply(o_Wait, BT_OK)`, `o_Wait = NULL` |
| `LONG evq_cmd_waitevent(struct IOBTReq *io)` | `io_Length < 96` → `BTERR_BADLENGTH`; `o_Wait` set → `BTERR_BUSY`; `o_EvMask = iobt_EventMask & BTEVM_ALL`; if a pending `BTEV_STATE` is wanted and the opener has just set the mask, a state event is queued first (so a new listener learns the state); queued events → deliver now, else `o_Wait = io`, `DEV_HELD`. Flags `DHF_ANY`. |
| `void evq_abort_wait(struct IOBTReq *io)` | `o_Wait = NULL`, `dev_reply(io, BTERR_ABORTED)` |
| `void evq_opener_gone(APTR o)` | pending wait aborted, mask 0 |
| `BOOL dev_have_listener(ULONG mask)` | any opener with a matching mask |
| `void evq_post_state(void)` | builds `BTEV_STATE` from `db_RunState`, `db_CtrlState`, scan mode, `db_LastError` |

### 5.6 `task.c` — BT process, init order, shutdown

**Start** — `BOOL dev_stack_start(struct DevBase *db)` (caller context, under Forbid from
`Open`/`RESIDENT`): `db_RunState = STARTING`, `db_LastError = 0`, then

```c
CreateNewProcTags(NP_Entry, dev_task_entry, NP_Name, BT_TASK_NAME,
                  NP_Priority, BT_TASK_PRI_DEFAULT, NP_StackSize, BT_TASK_STACK,
                  NP_Input, 0, NP_Output, 0, NP_CloseInput, FALSE, NP_CloseOutput, FALSE,
                  NP_CurrentDir, 0, NP_HomeDir, 0, NP_CopyVars, FALSE,
                  NP_WindowPtr, (APTR)-1, NP_Cli, FALSE, TAG_DONE);
```
NULL → `db_RunState = FAILED`, `db_LastError = BTERR_NOMEM`, FALSE.

**`static void dev_task_entry(void)`** (runs in the new process):

1. `db_Task = FindTask(NULL)`; fill the unused part of the own stack with `0xBB` (from
   `tc_SPLower` to the current SP − 256) for the high-water mark.
2. `db_CtlSig = AllocSignal(-1)`; port: `Forbid(); mp_SigBit = AllocSignal(-1);
   mp_SigTask = me; mp_Flags = PA_SIGNAL; if (!IsListEmpty(mp_MsgList)) SetSignal(portbit,
   portbit); Permit();`. Messages sent before this point are kept and served after the inits.
3. `stack_run_once()` (below), then the restart check: `Forbid(); if (db_Restart && openers > 0)
   { db_Restart = 0; Permit(); goto 3; }`.
4. Exit: `Forbid()`; port back to `PA_IGNORE`, free both signals, `db_RunState = STOPPED`
   (or `FAILED`), `db_Task = NULL`, `ReplyMsg(db_StopReq)` if set; return (Forbid is broken by
   the process's end; nothing runs from our segment after the return).

**`static void stack_run_once(void)`**

| Step | Call | On failure |
|---|---|---|
| a | `cfg_load()`; `SetTaskPri(me, bc_TaskPri)`; `log_set_level(bc_LogLevel)` | defaults used, WARN logged |
| b | `hw_init()` (P1) | fatal |
| c | `port_init()` (P2) — run loop, UART, `hci_init`, TLV, hci_dump | fatal: `hw_shutdown` |
| d | `ctrl_init()` — `hci_add_event_handler(&ctrl_hci_reg)` for `BTSTACK_EVENT_STATE` and `HCI_EVENT_HARDWARE_ERROR`; 1 s info timer | fatal |
| e | `core_init()` (P3) — L2CAP/SDP/SM/RFCOMM/GATT, GAP defaults, power on (asynchronous: the HCI exchange only runs once the run loop runs) | fatal: `ctrl_shutdown`, `port_shutdown`, `hw_shutdown` |
| f | `hid_init()` (P4), `ser_init()` (P5), `aud_init()` (P6) | not fatal: bit in `db_ModFailed`, `dev_post_error`, module's commands → `BTIOERR_UNSUPPORTED` |
| g | `port_add_signal_source(portmask, dev_on_port)`; `port_add_signal_source(1 << db_CtlSig, dev_on_ctl)`; `port_add_signal_source(SIGBREAKF_CTRL_C, dev_on_break)` | — |
| h | `db_RunState = RUNNING`, `info_refresh()`, `evq_post_state()` | — |
| i | `port_run()` — returns after `port_stop()` | — |
| j | `port_shutdown()`, `hw_shutdown()`; `info_refresh()` (final counters); `dispatch_fail_all(BTERR_STOPPED)` | — |

A fatal failure: `db_LastError = err`, `db_RunState = FAILED`, `BT_LOG(ERROR)`, all queued
requests (port list) are replied with `err` — so `RESIDENT` from `C:BoingTooth START` returns the
cause — and the process exits (step 4).

**Shutdown** (`void task_stop_request(struct IOBTReq *stopreq)`; also on `SIGBREAKF_CTRL_C`):
1. `db_RunState = STOPPING`, `db_StopReq = stopreq` (a second stop request is queued behind and
   replied together), `evq_post_state()`; queued and gated requests → `BTERR_STOPPED`.
2. Phase 1: `aud_shutdown()`, `ser_shutdown()`, `hid_shutdown()` (only modules that are up):
   they close streams/channels, remove the `ReadJoyPort` patch and input handlers, and reply
   their held requests (`BTERR_STOPPED`).
3. Phase 2: `core_shutdown()` (P3 starts `hci_power_control(HCI_POWER_OFF)`), `ctrl_shutdown()`
   keeps only the state handler; start a `BT_STOP_TIMEOUT_MS` BTstack timer.
4. `BTSTACK_EVENT_STATE == HCI_STATE_OFF` or the timer → `port_stop()`; continue at step (j).

`RESIDENT` with `BTRESF_FORCE` and `DEVCMD_STOP` both end here. Stack-usage measurement:
`ULONG task_stack_used(void)` scans for the first non-`0xBB` byte from `tc_SPLower`.

### 5.7 `ctrl.c` — P7's command handlers and controller state

`const struct DevHandler dev_ctrl_handlers[]`:

| Command | Flags | Handler behaviour |
|---|---|---|
| `BTCMD_GETINFO` | QUICK | `info_copy(io_Data, io_Length)` → `io_Actual` |
| `BTCMD_GETCONFIG` | QUICK | `cfg_get_for_client(io)`: current (Forbid copy), defaults, or `ENVARC:` file (caller must be a Process: `ln_Type == NT_PROCESS`, else `BTERR_UNSUPPORTED`) |
| `BTCMD_SETCONFIG` | QUICK | `cfg_set(io_Data, iobt_Arg1)` in the caller's context: validate/clamp, store under Forbid, write files when asked (Process check), `log_set_level`, then if the stack runs `db_CtlFlags |= DCF_CONFIG` + control signal |
| `BTCMD_LOGREAD` | QUICK | `log_read_text(io_Offset, io_Data, io_Length, &Arg1, &Arg2)` |
| `BTCMD_WAITEVENT` | ANY | `evq_cmd_waitevent`, abort `evq_abort_wait` |
| `BTCMD_RESIDENT` | ANY | back half on the BT task: `1` → `BT_OK` (inits are done when the task reads its port); `0` → `task_stop_request(io)` (`DEV_HELD`, abort = no-op: a stop cannot be aborted) |
| `BTCMD_POWER` | — | `core_power(io_Length != 0)`; error → reply; already in the wanted state → `BT_OK`; else held in `ctrl_power_waiters` until `WORKING`/`OFF` (`BT_OK`), `ERROR` (`BTERR_HWFAIL` or `db_LastError`) or `BT_POWER_TIMEOUT_MS` (`BTERR_TIMEOUT`); abort → remove, `BTERR_ABORTED` (the power change goes on) |
| `BTCMD_SETNAME` | READY | copy ≤ 63 chars from `io_Data`, `core_set_name(name)` |
| `BTCMD_SETSCAN` | READY | `io_Length` ≤ `BTSCAN_VISIBLE` else `BADPARAM`; `core_set_scan(mode, iobt_Arg1)` |
| `BTCMD_SNOOP` | — | `cfg_set_snoop_file(io_Data)` if given (run time only), `port_snoop(io_Length != 0)` |
| `CMD_FLUSH` | ANY | `dispatch_flush_opener(opener, BTERR_ABORTED)` |

`void ctrl_resident_front(struct IOBTReq *io)` (caller context, from `BeginIO`, under Forbid):
`io_Length == 1` → `db_Resident = 1`; stack `RUNNING` → reply `BT_OK` at once; `STOPPED`/
`FAILED` → `dev_stack_start()` then queue `io`; `STARTING` → queue `io`; `STOPPING` →
`db_Restart = 1`, queue `io` (served by the restarted stack). `io_Length == 0` →
`db_Resident = 0`; stack not running → `BT_OK`; other openers present (open count > 1) and no
`BTRESF_FORCE` → `BTIOERR_INUSE`; else queue `io` (stop).

| Function | Behaviour |
|---|---|
| `BTErr ctrl_init(void)` | registers `ctrl_hci_handler`, starts the info timer |
| `void ctrl_shutdown(void)` | stops the info timer (the state handler stays until `port_shutdown`) |
| `static void ctrl_hci_handler(uint8_t type, uint16_t ch, uint8_t *pkt, uint16_t size)` | `BTSTACK_EVENT_STATE`: maps `HCI_STATE_OFF/INITIALIZING/WORKING/HALTING/SLEEPING/FALLING_ASLEEP` to `BTCTRL_*`, `dispatch_gate_run`, power waiters, `info_refresh`, `evq_post_state`; during shutdown phase 2 `HCI_STATE_OFF` → `port_stop()`. `HCI_EVENT_HARDWARE_ERROR`: counts `bi_HwErrors` (recovery belongs to P2/P3) |
| `static void ctrl_info_timer(btstack_timer_source_t *t)` | `info_refresh()`, re-arm |
| `void ctrl_config_changed(void)` | `log_set_level` (already done), nothing else |

BTstack APIs used by P7: `hci_add_event_handler`, `btstack_packet_callback_registration_t`
(`src/hci.h`), `hci_event_packet_get_type`, `btstack_event_state_get_state`
(`src/btstack_event.h`), `HCI_STATE` (`src/hci.h`), `btstack_run_loop_set_timer`,
`btstack_run_loop_set_timer_handler`, `btstack_run_loop_add_timer`,
`btstack_run_loop_remove_timer`, `btstack_run_loop_get_time_ms` (`src/btstack_run_loop.h`).

### 5.8 `info.c`

| Function | Behaviour |
|---|---|
| `void info_refresh(void)` | BT task. Builds a local `BTInfo`: version fields, run/controller state, `hw_get_info(&hwi)` (P1), `port_get_info(&pi)` (P2), `core_get_info(&ci)` (P3) when those modules are up, config log level, module masks, `db_LastError`, uptime, `task_stack_used()`; then `Forbid(); db_Info = local; Permit();` |
| `void info_copy(APTR dst, ULONG len)` | any context: `Forbid()` copy of `min(len, 256)` bytes |

When the stack is not running `db_Info` keeps the last values with `bi_RunState` updated by
`task.c`, so `INFO` after a failed start still shows how far it got.

### 5.9 `cfg.c`, `cfg.h`

Settings file `ENV:BoingTooth/BoingTooth.prefs` (copy in `ENVARC:`), plain text, one
`KEY=VALUE` per line, `#` comments, keys case-insensitive, unknown keys ignored with a WARN:

```
# BoingTooth settings - written by SYS:Prefs/BoingTooth
VERSION=1
NAME=Amiga
SCAN=CONNECTABLE          # OFF | CONNECTABLE | VISIBLE
VISIBLETIMEOUT=0
AUTORECONNECT=1
REBOOTKEYS=1
MOUSESPEED=100
PADPATCH=0
PAIRING=ASK               # ASK | AUTO
LEGACYPIN=1
AUDIOQUALITY=HIGH         # STANDARD | HIGH
WIDEBAND=1
TRANSPORT=AUTO            # AUTO | POLL | IRQ | DMA
BAUD=0
LOGLEVEL=INFO             # ERROR | WARN | INFO | DEBUG
SNOOP=0
SNOOPFILE=RAM:BoingTooth.btsnoop
TASKPRI=10
```

| Function | Behaviour |
|---|---|
| `void cfg_defaults(struct BTConfig *c)` | the values above |
| `BTErr cfg_load(void)` | BT task: `ENV:` file, else `ENVARC:` file (then copied to `ENV:`), else defaults; result into the shared copy and the task copy |
| `BTErr cfg_read_file(CONST_STRPTR path, struct BTConfig *c)` | starts from defaults; `Open`/`FGets` line by line (≤ 255 chars); bad values → default + WARN |
| `BTErr cfg_write_file(CONST_STRPTR path, const struct BTConfig *c)` | creates the directory if needed (`CreateDir`), writes to `path.tmp`, `Rename` over the old file (no half-written settings) |
| `BOOL cfg_validate(struct BTConfig *c)` | clamps every field, NUL-terminates strings, TRUE if anything changed |
| `BTErr cfg_set(const struct BTConfig *in, ULONG flags)` | caller context (SETCONFIG) as in §5.7 |
| `void cfg_copy(struct BTConfig *out)` | Forbid copy of the shared copy |
| `const struct BTConfig *cfg_get(void)` | the BT task copy |
| `void cfg_refresh(void)` | BT task: shared → task copy (on `DCF_CONFIG`) |
| `void cfg_set_snoop_file(CONST_STRPTR f)` | run-time change of `bc_SnoopFile` in both copies |

Which setting applies when: name, scan mode at start, reconnect, reboot keys, mouse speed, pad
patch, pairing mode, legacy PIN, audio quality, wideband, log level — live through the config
hooks; transport, baud, task priority — next start (prefs says so).

### 5.10 `start.c`, `end.c`, `abi_check.c`

`int __attribute__((no_reorder)) _start(void) { return -1; }` (first object);
`const char deviceEnd = 0;` (last object, `rt_EndSkip`). `abi_check.c`: `STATIC_ASSERT`s on
`sizeof` (`IOBTReq` 96, `BTEvent` 96, `BTInfo` 256, `BTConfig` 256, `BTDeviceInfo` 128,
`BTDeviceConfig` 32, `BTPadState` 80, `BTRfcParams` 20, `BTRfcStatus` 24, `BTStreamParams` 40)
and `offsetof` of every field annotated in §3, plus `BTCMD_LAST == 63`.

### 5.11 Error handling summary

| Situation | Result |
|---|---|
| No Bluetooth hardware / P1 or P2 init fails | `FAILED`, `bi_LastError`; START prints the cause, exit 10; queued requests get the error |
| P4/P5/P6 init fails | stack runs; that module's commands → `BTIOERR_UNSUPPORTED`; `BTEV_ERROR`; INFO shows the module failed |
| Firmware download/controller init never reaches WORKING | P2/P3 report via `dev_report_fatal`; `BTCTRL_ERROR`; gated requests `NOTREADY`; `POWER on` retries |
| Event queue overflow | oldest dropped, `BTEVF_LOST` on the next delivered event |
| Client closes with requests pending | aborted by `Close` (§5.3) |
| Stop while requests pending | replied `BTIOERR_STOPPED` |
| Duplicate command in tables | `Init` fails: device not loadable (build/test error) |
| Settings file unreadable/bad lines | defaults for the bad keys, WARN in the log |
| Out of memory at `Open` | `IOERR_OPENFAIL` |

---

## 6. `tools/` — `C:BoingTooth`

### 6.1 Files

- `startup.c`: `_start` as Emu68-tools' EmuControl (`pr_CLI == 0` → wait for the `WBStartup`
  message; call `main(wb)`; reply under `Forbid`). Used by the command and the prefs.
- `btclient.h/.c` (shared with prefs):

| Function | Behaviour |
|---|---|
| `struct IOBTReq *btc_open(ULONG flags, BYTE *err)` | `CreateMsgPort`, `CreateIORequest(sizeof(struct IOBTReq))`, `OpenDevice(BOINGTOOTH_NAME, 0, flags)`; checks `lib_Version >= BOINGTOOTH_API_VERSION` |
| `void btc_close(struct IOBTReq *io)` | `CloseDevice`, delete request and port |
| `struct IOBTReq *btc_clone(struct IOBTReq *io)` | second request on the same opener (own port), for async use |
| `BYTE btc_do(struct IOBTReq *io, UWORD cmd, APTR data, ULONG len)` | clears arguments, sets fields, `DoIO` |
| `CONST_STRPTR btc_errtext(BYTE ioerr)` | English text for every `IOERR_*`/`BTIOERR_*` |
| `void btc_addrstr(const UBYTE a[6], char out[18])` / `BOOL btc_straddr(CONST_STRPTR s, UBYTE a[6])` | `"00:11:22:33:44:55"` |
| `CONST_STRPTR btc_runstate(UBYTE)`, `btc_ctrlstate(UBYTE)`, `btc_kind(UBYTE)`, `btc_scan(UBYTE)` | texts |

### 6.2 `boingtooth.c`

`$VER: BoingTooth 1.0 (dd.mm.yyyy)`. Template:

```
START/S,STOP/S,INFO/S,LOG/S,SNOOP/S,WAIT/S,TIMEOUT/K/N,FORCE/S,FOLLOW/S,TO/K,LEVEL/K,ON/S,OFF/S,FILE/K,QUIET/S
```
Exactly one of START/STOP/INFO/LOG/SNOOP (else usage, `RETURN_ERROR`). Ctrl-C checked in all
loops. Return codes: 0 ok, 5 warning, 10 error, 20 device cannot be opened.

| Action | Steps |
|---|---|
| `START [WAIT] [TIMEOUT=n] [QUIET]` | `btc_open(0)`; `RESIDENT 1` (returns when the inits are done, with their error). With `WAIT`: `GETINFO`; until `bi_CtrlState == WORKING`: `WAITEVENT(BTEVM_STATE)` with a `timer.device` timeout (default 15 s) → timeout 5, `ERROR` 10. Prints `"BoingTooth started"` / `"Bluetooth ready: <name> <addr>"` unless `QUIET`; errors always: `"BoingTooth: cannot start: <text> (see BoingTooth LOG)"`. Closes (stack stays: resident). |
| `STOP [FORCE]` | `btc_open(BTOPF_NOSTART)`; `RESIDENT 0` (+FORCE) → `INUSE` prints "still in use by N programs; stops when they close" (5); then close |
| `INFO` | `btc_open(BTOPF_NOSTART)`; `GETINFO`; prints (example below); with the stack running also `LISTPAIRED(PAIRED|CONNECTED)` one line per device |
| `LOG [FOLLOW] [TO=file] [LEVEL=lvl]` | `btc_open(BTOPF_NOSTART)`; `LEVEL` → `GETCONFIG`, set `bc_LogLevel`, `SETCONFIG(0)` (run time only); then `LOGREAD` loop from 0 with a 4 KB buffer, write to `Output()` or `TO` file; `FOLLOW`: when no new records, `Delay(5)` and repeat until Ctrl-C; prints `"*** N records lost ***"` when `Arg2 > 0` |
| `SNOOP ON\|OFF [FILE=path]` | `btc_open(0)`; `SNOOP` with `io_Length`, `io_Data = FILE`; prints the file used |

INFO output (format, values illustrative):
```
BoingTooth 1.0 (09.12.2026)     stack: running   controller: working
Board      Raspberry Pi 3 Model A Plus Rev 1.0
Chip       BCM4345C0 (LMP subversion 0x6119, manufacturer 305), HCI 9.0
Firmware   BCM4345C0.hcd
Address    B8:27:EB:xx:xx:xx (from serial)   Name: Amiga
UART       PL011 at 0xF2201000, clock 48000000 Hz, 3000000 baud, DMA tx 4 / rx 5, polling
Power      expander pin 1 (device tree, shared with Wi-Fi, was on)
Traffic    rx 123456 tx 23456 bytes, 0 errors, 0 chip resets
Scan       connectable        Connections 2/7   Paired 3
Modules    dev hw port core hid serial audio (failed: none)
Stack      5120 of 32768 bytes used        Uptime 0:12:34
```

---

## 7. `prefs/` — GadTools preferences `SYS:Prefs/BoingTooth`

### 7.1 Program structure

`main.c`: libraries `intuition` 39, `gadtools` 39, `graphics` 39, `dos` 39, `utility` 39,
`icon` 37 (Workbench tooltypes). Template `PUBSCREEN/K`; tooltype `PUBSCREEN`. Opens the device
with flags 0 (starts the stack if needed: the prefs need Bluetooth for searching). Main loop
`Wait(window sigs | device reply port | SIGBREAKF_CTRL_C)`.

`btio.c` keeps four requests on one opener (`btc_clone`), one reply port:
- `evReq` — always pending `WAITEVENT`, mask `STATE|DISCOVERY|DEVICE|PAIRING|PAD|ERROR`,
  buffer of 8 events; re-sent after each reply;
- `inqReq` — `INQUIRY` (10 s, `BTINQF_ALL`), async;
- `longReq` — one long operation at a time: `PAIR`, `CONNECT`, `DISCONNECT`, `UNPAIR`, `POWER`;
- `cmdReq` — short synchronous commands (`DoIO`): `GETINFO`, `GETCONFIG`, `SETCONFIG`,
  `LISTPAIRED`, `PAIRREPLY`, `SETSCAN`, `SETDEVICECONFIG`, `CANCELINQUIRY`.

| Function (btio.c) | Behaviour |
|---|---|
| `BOOL bio_open(void)` / `void bio_close(void)` | open, send `evReq`; close aborts and waits pending requests first |
| `void bio_handle(void)` | drains the reply port: events → `gui_on_event(ev)`; `inqReq` done → search ended; `longReq` done → `gui_on_long_done(cmd, err)` |
| `BOOL bio_search(BOOL on)` | `INQUIRY` / `CANCELINQUIRY` |
| `BOOL bio_long(UWORD cmd, const UBYTE a[6], UBYTE t, ULONG arg)` | starts a long op if none is running |
| `BYTE bio_pairreply(const UBYTE a[6], ULONG accept, ULONG passkey, CONST_STRPTR pin)` | `PAIRREPLY` |
| `BYTE bio_list(void)` | `LISTPAIRED(PAIRED|CONNECTED)`, grows the buffer when `Arg2` > capacity |
| `BYTE bio_getconfig(struct BTConfig *, ULONG which)` / `bio_setconfig(const struct BTConfig *, ULONG flags)` | |

`devlist.c`: model = paired/connected records + found devices (events). Each entry: address,
type, kind, name/alias, flags, battery, RSSI. Sorted connected → paired → found, then name.
List line (fixed-width font, 60 columns):
`"* Logitech K380           Keyboard   Connected  80%"` — mark (`*` connected), name 24, kind 10,
state (`Connected`/`Paired`/`Found`), battery `NN%` or RSSI `-54dBm` for found devices.
Functions: `dl_clear_found()`, `dl_update_from_list(const struct BTDeviceInfo *, ULONG n)`,
`dl_on_event(const struct BTEvent *)`, `struct DLEntry *dl_get(LONG index)`,
`struct List *dl_exec_list(void)` (nodes for `GTLV_Labels`; detached with `~0` while changed).

### 7.2 Main window (`gui.c`)

Font-sensitive: gadgets use the screen font for labels; the list view uses
`GfxBase->DefaultFont` (the system fixed-width font) so columns line up. Sizes in units of
font width `fw` / height `fh` (`layout.c`: `lay_init(screen)`, `lay_x(cols)`, `lay_y(rows)`,
`lay_button_w(label)`); the window opens centred on the public screen, not sizeable
(`WFLG_DRAGBAR|DEPTHGADGET|CLOSEGADGET|ACTIVATE`), title "BoingTooth Preferences".

```
+-- BoingTooth Preferences ---------------------------------------------+
| Bluetooth: Working   Amiga   B8:27:EB:12:34:56                          |  TEXT (status)
| [x] Bluetooth on        [x] Visible to other devices                    |  CHECKBOX x2
| Devices                                                                 |
| +-------------------------------------------------------------------+   |
| | * Logitech K380           Keyboard   Connected  80%               |   |  LISTVIEW
| |   8BitDo SN30 Pro         Gamepad    Paired                       |   |  (10 rows,
| |   JBL Tune 500BT          Headphones Found     -54dBm             |   |  60 cols)
| +-------------------------------------------------------------------+   |
| [ Search ] [ Pair ] [ Connect ] [ Disconnect ] [ Forget ] [Device...]   |  BUTTON x6
| Searching... 3 devices found                                            |  TEXT (message)
| [x] Gamepads as CD32 pads (lowlevel.library)          [ Settings... ]   |  CHECKBOX, BUTTON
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
| Pair | BUTTON | found/unpaired: `PAIR` (`BTPAIRF_MITM` off: devices choose); on success `CONNECT` all profiles |
| Connect / Disconnect | BUTTON | paired-not-connected / connected |
| Forget | BUTTON | paired: confirmation requester (`EasyRequest`) then `UNPAIR` |
| Device... | BUTTON | paired: per-device window |
| Message | TEXT | progress and results (error texts from `btc_errtext`) |
| Gamepads as CD32 pads | CHECKBOX | `bc_PadPatch` (setting, applied on Save/Use) |
| Settings... | BUTTON | global settings window |
| Save / Use / Cancel | BUTTON | `SETCONFIG(BTCFGF_SAVE)` / `SETCONFIG(BTCFGF_USE)` / nothing; then quit. Close gadget = Cancel |

Buttons are disabled (`GA_Disabled`) when they do not apply or a long operation runs. Menus
(GadTools `NewMenu`, 3.1 prefs style): Project — Quit; Edit — Reset to Defaults
(`GETCONFIG(DEFAULTS)`), Last Saved (`GETCONFIG(SAVED)`), Restore (config at start); Settings —
Create Icons? is not used (no files written by the prefs other than through the device).

Event handling (`gui_on_event`): `STATE` → status line, checkboxes; `DEVICE_FOUND`/`NAME`/
`CONNECTED`/`DISCONNECTED`/`PROFILE_*`/`DEVICE_CHANGED`/`BATTERY`/`PAD_*` → `devlist` + list
refresh (detach/attach labels once per batch of events); `PAIR_REQUEST`/`PAIR_KEYPRESS`/
`PAIR_CANCEL`/`PAIR_DONE` → `pairdlg`; `ERROR` → message line; `BTEVF_LOST` → full
`LISTPAIRED` refresh.

### 7.3 Pairing dialogs (`pairdlg.c`)

One dialog at a time (a second request while one is open is rejected with `BTPR_REJECT` and a
message). While open, the main window is blocked with an empty `Requester` (`InitRequester`/
`Request`) and `WA_BusyPointer` (`SetWindowPointer`, V39). Small window titled "Pairing", centred
on the main window; text lines are TEXT gadgets.

| Method | Content | Buttons / reply |
|---|---|---|
| `NUMERIC` | "Pair with <name> (<addr>)?" / "Check that this number is shown on the device:" / big `123456` (6 digits, zero-padded) | `Pair` → `ACCEPT`; `Cancel` → `REJECT` |
| `PASSKEY_DISPLAY` | "Type this code on <name> and press Return:" / `123456` / "Typed: ●●●○○○" (from `PAIR_KEYPRESS` Digits) | `Cancel` → `REJECT`; closes on `PAIR_DONE` |
| `PASSKEY_ENTRY` | "Enter the code shown on <name>:" | INTEGER gadget (6 digits) `OK` → `ACCEPT` + passkey; `Cancel` |
| `PIN` | "Enter the PIN for <name> (often 0000):" (+ "16 digits needed" if `BTPAIRF_PIN16`) | STRING gadget (max 16) `OK` → `ACCEPT` + PIN; `Cancel` |
| `JUSTWORKS` | "<name> wants to pair with this Amiga." | `Allow` / `Deny` |
| `AUTHORIZE` | "<name> wants to use <profile>." | `Allow` / `Deny` |

`PAIR_CANCEL` closes the dialog with "Pairing cancelled by the device". 30 s without an answer
→ dialog closes, `REJECT`. Functions: `pd_open(const struct BTEvent *)`, `pd_on_event(...)`,
`pd_handle_idcmp(...)`, `pd_close(void)`, `ULONG pd_sigmask(void)`.

### 7.4 Device settings window (`devwin.c`)

Title "Device settings". Gadgets: Address/Type/Profiles (TEXT), Name (TEXT), Alias (STRING 23),
`Connect automatically` (CHECKBOX, `BTDCF_AUTOCONNECT`), `Trusted` (`BTDCF_TRUSTED`),
`Use as input device` (`BTDCF_INPUT`; keyboards, mice, pads), `Gamepad port` (CYCLE: Automatic,
Port 0, Port 1, Port 2, Port 3, Never; pads only), `Swap mouse buttons` / `Invert wheel`
(mice), `Mouse speed` (SLIDER 0..400 step 25, 0 shown "Global"; mice), `Default audio output`
(`BTDCF_AUDIO_DEFAULT`; headphones/headsets). Inapplicable gadgets are disabled. `OK` →
`SETDEVICECONFIG` (P3 stores it at once); `Cancel`. Functions `dw_open(const struct DLEntry *)`,
`dw_handle_idcmp`, `dw_close`.

### 7.5 Settings window (`setwin.c`)

Title "BoingTooth Settings". Edits the prefs' working `BTConfig`; `OK` keeps, `Cancel` reverts;
applied by Save/Use of the main window.

| Gadget | Kind | Field |
|---|---|---|
| Bluetooth name | STRING 63 | `bc_Name` |
| At startup | CYCLE Hidden / Connectable / Visible | `bc_ScanMode` |
| Visible for | INTEGER s (0 = always) | `bc_VisibleTimeout` |
| Reconnect paired devices | CHECKBOX | `bc_AutoReconnect` |
| Ctrl+Amiga+Amiga reboots | CHECKBOX | `bc_RebootKeys` |
| Mouse speed | SLIDER 25..400 % | `bc_MouseSpeed` |
| Pairing | CYCLE Always ask / Accept simple pairing | `bc_PairingMode` |
| Allow PIN pairing (old devices) | CHECKBOX | `bc_LegacyPin` |
| Audio quality | CYCLE Standard / High | `bc_AudioQuality` |
| Wideband microphone (mSBC) | CHECKBOX | `bc_Wideband` |
| Transport * | CYCLE Automatic / Polling / Interrupts / DMA | `bc_Transport` |
| UART speed * | CYCLE Automatic / 115200 / 921600 / 2000000 / 3000000 | `bc_Baud` |
| Task priority * | INTEGER −5..30 | `bc_TaskPri` |
| Log level | CYCLE Errors / Warnings / Info / Debug | `bc_LogLevel` |
| HCI log at startup | CHECKBOX + STRING file | `bc_Snoop`, `bc_SnoopFile` |
| note | TEXT | "* takes effect after BoingTooth STOP and START" |

### 7.6 Icon

`prefs/BoingTooth.info`: `WBTOOL` DiskObject, 4-colour (3.1 palette), a red/white ball with a
blue "B" rune, 46×24, tooltype `PUBSCREEN=Workbench` commented out (`(PUBSCREEN=Workbench)`).
Written as a binary file in F4 (generated once with a script in the agent's scratchpad, not kept
in the repo). `install/Install-BoingTooth.info`: `WBPROJECT`, default tool `SYS:Utilities/Installer`
— no, Installer lives in `C:` on 3.1: default tool `Installer`, tooltypes `APPNAME=BoingTooth`,
`MINUSER=AVERAGE`, `DEFUSER=AVERAGE`.

---

## 8. `install/`

### 8.1 Archive layout (built by `cmake --install`, zipped by CI)

```
BoingTooth/
  Install-BoingTooth  Install-BoingTooth.info
  Devs/boingtooth.device  Devs/btserial.device
  Devs/AHI/boingtooth.audio  Devs/AudioModes/BOINGTOOTH
  Devs/Firmware/BoingTooth/*.hcd   (only in builds with BT_FIRMWARE_DIR, D7)
  C/BoingTooth
  Prefs/BoingTooth  Prefs/BoingTooth.info
  Docs/BoingTooth.readme  Docs/README.md  Docs/LICENSE
  Docs/LICENSE.BTstack  Docs/LICENSE.micro-ecc  Docs/LICENSE.Apache-2.0
```

### 8.2 `Install-BoingTooth` (Installer 42+ dialect, complete logic)

```lisp
; BoingTooth installer
(set @app-name "BoingTooth")
(set @default-dest "SYS:")
(if (< (/ (getversion) 65536) 40)
    (abort "BoingTooth needs AmigaOS 3.1 (Kickstart 40) or newer."))
(welcome "BoingTooth: Bluetooth for Amiga with PiStorm + Emu68.")
(if (= (getversion "devicetree.resource" (resource)) 0)
    (message "Emu68 was not detected. BoingTooth works only under Emu68 on a PiStorm. "
             "Installation can continue."))
(if (= 0 (askbool
      (prompt "BoingTooth uses BTstack (BlueKitchen GmbH). Its license allows only "
              "personal, non-commercial use: BoingTooth may not be sold or bundled with "
              "products for sale. Full texts are in the Docs drawer.\n\nDo you accept?")
      (help "See Docs/LICENSE.BTstack.") (choices "Accept" "Cancel")))
    (abort "Installation cancelled."))
(copylib (prompt "") (help @copylib-help) (source "Devs/boingtooth.device") (dest "DEVS:") (confirm))
(copylib (prompt "") (help @copylib-help) (source "Devs/btserial.device") (dest "DEVS:") (confirm))
(if (exists "DEVS:ahi.device")
    ((copylib (prompt "") (help @copylib-help) (source "Devs/AHI/boingtooth.audio") (dest "DEVS:AHI"))
     (copyfiles (source "Devs/AudioModes/BOINGTOOTH") (dest "DEVS:AudioModes")))
    (message "AHI is not installed: Bluetooth audio is skipped. Install AHI and run this "
             "installer again to add it."))
(copylib (prompt "") (help @copylib-help) (source "C/BoingTooth") (dest "C:"))
(copyfiles (source "Prefs/BoingTooth") (dest "SYS:Prefs") (infos))
(makedir "ENVARC:BoingTooth") (makedir "ENV:BoingTooth")
(makedir "DEVS:Firmware/BoingTooth")
(if (exists "Devs/Firmware/BoingTooth")
    (copyfiles (source "Devs/Firmware/BoingTooth") (dest "DEVS:Firmware/BoingTooth") (all))
    (message "The Bluetooth chip firmware is not included. Copy the .hcd file for your "
             "board (BCM4345C0.hcd for Pi 3A+/3B+/4B/CM4, BCM43430A1.hcd for Pi 3B, "
             "BCM43430B0.hcd for Zero 2 W) from the Raspberry Pi OS package bluez-firmware "
             "into DEVS:Firmware/BoingTooth/."))
(set #docs (askdir (prompt "Where should the BoingTooth documents go? A drawer "
                           "\"BoingTooth\" is created there.") (help @askdir-help)
                   (default @default-dest)))
(copyfiles (source "Docs") (dest (tackon #docs "BoingTooth")) (all))
(startup "BoingTooth" (prompt "Add BoingTooth to S:User-Startup so Bluetooth starts at boot?")
         (help @startup-help) (command "C:BoingTooth START QUIET\n"))
(exit "BoingTooth is installed. Reboot, then pair devices with SYS:Prefs/BoingTooth.")
```

(F4 writes it with Installer's exact syntax and `(complete n)` progress steps, as Emu68-tools'
`Install`.) Re-running replaces files (`copylib` version check) and the `startup` block (same
label, no duplicate).

### 8.3 Other files

- `BoingTooth.readme`: Aminet header (`Short:`, `Author:`, `Type: comm/misc`, `Version:`,
  `Architecture: m68k-amigaos >= 3.1`, `Requires: Emu68, PiStorm, Raspberry Pi with Bluetooth`),
  then a text version of README sections 1–6 (§11) including the non-commercial notice.
- `licenses/Apache-2.0.txt`: verbatim Apache License 2.0 (the bluedroid SBC codec files carry
  only the Apache header, the text must accompany binaries).

---

## 9. Build

### 9.1 Repository additions

- Submodules (`.gitmodules`), pinned like BTstack:
  `third_party/devicetree.resource` (`michalsc/devicetree.resource`),
  `third_party/mailbox.resource` (`michalsc/mailbox.resource`),
  `third_party/gic400.library` (`michalsc/gic400.library`, branch `emu68rom` as in Emu68-tools).
  Only their headers/SFDs are used (P1 calls the resources).
- Each package lists its sources in a `sources.cmake` in its own directory (it owns the file):

| File (owner) | Variables (absolute paths via `${CMAKE_CURRENT_LIST_DIR}`) |
|---|---|
| `src/device/sources.cmake` (P7) | `DEV_SOURCES` (without `start.c`/`end.c`), `COMMON_DEVICE_SOURCES` (`log.c`, `errors.c`) |
| `src/hw/sources.cmake` (P1) | `HW_SOURCES` |
| `src/port/sources.cmake` (P2) | `PORT_SOURCES`, `BTSTACK_SOURCES`, `BTSTACK_INCLUDE_DIRS`, `BTSTACK_DEFINES` |
| `src/core/sources.cmake` (P3) | `CORE_SOURCES` |
| `src/hid/sources.cmake`, `src/input/sources.cmake` (P4) | `HID_SOURCES`, `INPUT_SOURCES` |
| `src/serial/sources.cmake`, `btserial/sources.cmake` (P5) | `SER_SOURCES`; `BTSERIAL_SOURCES` |
| `src/audio/sources.cmake`, `ahi/sources.cmake` (P6) | `AUD_SOURCES`; `AHI_SOURCES`, `AHI_CODEC_SOURCES`, `AHI_INCLUDE_DIRS`, `AHI_DEFINES`, `AHI_MODEFILE_SOURCE` (`.S`) |

### 9.2 `CMakeLists.txt`

```cmake
cmake_minimum_required(VERSION 3.14.0)
project(BoingTooth VERSION 1.0.0 LANGUAGES C ASM)

include(cmake/verstring.cmake)
set(BT_FIRMWARE_DIR "" CACHE PATH "Directory with .hcd files to ship (EULA permitting)")

# Emu68-tools components: headers only
if(NOT TARGET devicetree)
    add_subdirectory(third_party/devicetree.resource EXCLUDE_FROM_ALL)
endif()
if(NOT TARGET mailbox)
    add_subdirectory(third_party/mailbox.resource EXCLUDE_FROM_ALL)
endif()
if(NOT TARGET bt_gic400_headers)
    add_library(bt_gic400_headers INTERFACE)
    target_include_directories(bt_gic400_headers INTERFACE
        ${CMAKE_CURRENT_SOURCE_DIR}/third_party/gic400.library/include)
endif()

set(BT_CFLAGS  -Os -m68040 -fomit-frame-pointer -std=gnu99 -fno-common)
set(BT_WARN    -Wall -Wextra -Werror)
set(BT_LDFLAGS -s -ffreestanding -nostdlib -nostartfiles -Wl,-e,__start)

include(src/device/sources.cmake)
include(src/hw/sources.cmake)
include(src/port/sources.cmake)
include(src/core/sources.cmake)
include(src/hid/sources.cmake)
include(src/input/sources.cmake)
include(src/serial/sources.cmake)
include(src/audio/sources.cmake)
include(btserial/sources.cmake)
include(ahi/sources.cmake)

# libc subset for every binary
add_library(btcommon STATIC src/common/libc_min.c)
target_compile_options(btcommon PRIVATE ${BT_CFLAGS} ${BT_WARN})
target_include_directories(btcommon PUBLIC src/common include)

# BTstack (never modified; warnings not fatal)
add_library(btstack STATIC ${BTSTACK_SOURCES})
target_compile_options(btstack PRIVATE ${BT_CFLAGS} -Wall)
target_compile_definitions(btstack PUBLIC ${BTSTACK_DEFINES})
target_include_directories(btstack PUBLIC ${BTSTACK_INCLUDE_DIRS} src/port src/common include)

# boingtooth.device
bt_verstring(DEV_VER "boingtooth.device")
add_executable(boingtooth.device
    src/device/start.c ${DEV_SOURCES} ${COMMON_DEVICE_SOURCES}
    ${HW_SOURCES} ${PORT_SOURCES} ${CORE_SOURCES} ${HID_SOURCES} ${INPUT_SOURCES}
    ${SER_SOURCES} ${AUD_SOURCES}
    src/device/end.c)
target_compile_options(boingtooth.device PRIVATE ${BT_CFLAGS} ${BT_WARN})
target_compile_definitions(boingtooth.device PRIVATE ${DEV_VER_DEFINES})
target_include_directories(boingtooth.device PRIVATE src src/device src/common include)
target_link_options(boingtooth.device PRIVATE ${BT_LDFLAGS})
target_link_libraries(boingtooth.device btstack btcommon devicetree mailbox
                      bt_gic400_headers amiga gcc)

# btserial.device (P5), boingtooth.audio (P6): same pattern with their lists,
#   ${AHI_INCLUDE_DIRS}/${AHI_DEFINES}, linked with btcommon amiga gcc.
# AHI mode file:
add_custom_command(OUTPUT BOINGTOOTH
    COMMAND ${CMAKE_C_COMPILER} -c ${AHI_MODEFILE_SOURCE} -o modefile.o
    COMMAND ${CMAKE_OBJCOPY} -O binary -j .text modefile.o BOINGTOOTH
    DEPENDS ${AHI_MODEFILE_SOURCE})
add_custom_target(ahi_modefile ALL DEPENDS BOINGTOOTH)

# C:BoingTooth and the prefs (same output name: separate directories)
add_executable(bt_cli tools/startup.c tools/boingtooth.c tools/btclient.c)
set_target_properties(bt_cli PROPERTIES OUTPUT_NAME BoingTooth
                      RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/C)
add_executable(bt_prefs tools/startup.c tools/btclient.c prefs/main.c prefs/layout.c
               prefs/gui.c prefs/devlist.c prefs/btio.c prefs/pairdlg.c prefs/devwin.c
               prefs/setwin.c)
set_target_properties(bt_prefs PROPERTIES OUTPUT_NAME BoingTooth
                      RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/Prefs)
#   both: BT_CFLAGS BT_WARN, their bt_verstring, include tools/ include/,
#   BT_LDFLAGS, libraries btcommon amiga gcc.

# Installation tree = the archive layout of section 8.1 (prefix BoingTooth/)
install(PROGRAMS $<TARGET_FILE:boingtooth.device> $<TARGET_FILE:btserial.device>
        DESTINATION BoingTooth/Devs)
install(PROGRAMS $<TARGET_FILE:boingtooth.audio> DESTINATION BoingTooth/Devs/AHI)
install(FILES ${CMAKE_BINARY_DIR}/BOINGTOOTH DESTINATION BoingTooth/Devs/AudioModes)
install(PROGRAMS $<TARGET_FILE:bt_cli> DESTINATION BoingTooth/C)
install(PROGRAMS $<TARGET_FILE:bt_prefs> DESTINATION BoingTooth/Prefs)
install(FILES prefs/BoingTooth.info DESTINATION BoingTooth/Prefs)
install(FILES install/Install-BoingTooth install/Install-BoingTooth.info DESTINATION BoingTooth)
install(FILES README.md LICENSE install/BoingTooth.readme DESTINATION BoingTooth/Docs)
install(FILES third_party/btstack/LICENSE DESTINATION BoingTooth/Docs RENAME LICENSE.BTstack)
install(FILES third_party/btstack/3rd-party/micro-ecc/LICENSE.txt
        DESTINATION BoingTooth/Docs RENAME LICENSE.micro-ecc)
install(FILES install/licenses/Apache-2.0.txt DESTINATION BoingTooth/Docs
        RENAME LICENSE.Apache-2.0)
if(BT_FIRMWARE_DIR)
    install(DIRECTORY ${BT_FIRMWARE_DIR}/ DESTINATION BoingTooth/Devs/Firmware/BoingTooth
            FILES_MATCHING PATTERN "*.hcd" PATTERN "LICEN*")
endif()
```

Flag notes: no `-msmall-code`/`-mpcrel` (the device with BTstack exceeds 32 KB of code);
no `-mregparm` (BTstack uses function pointers everywhere; stack calling convention); library
entry points use `REGARG`. `-std=gnu99` because BTstack uses C99. The project builds both
standalone and as a subdirectory of Emu68-tools (guards on existing targets; install paths under
`BoingTooth/`).

### 9.3 `cmake/verstring.cmake`

Derived from Emu68-tools' file (MPL-2.0, Michal Schulz's copyright kept), extended:
`bt_verstring(PREFIX NAME)` sets `${PREFIX}_DEFINES` to
`VERSION_STRING="$VER: NAME 1.0 (dd.mm.yyyy) git:<hash>[,dirty]"`,
`DEVICE_IDSTRING="NAME 1.0 (dd.mm.yyyy)\r\n"`, `BT_VERSION=1`, `BT_REVISION=0`,
`BT_DATE="dd.mm.yyyy"` from `PROJECT_VERSION_MAJOR/MINOR`, `string(TIMESTAMP)` and `git`.
Device `lib_Version.lib_Revision` = package version major.minor.

### 9.4 `cmake/m68k-amigaos.cmake`

Toolchain file for local builds outside the CI image (`cmake -DCMAKE_TOOLCHAIN_FILE=
cmake/m68k-amigaos.cmake`): `CMAKE_SYSTEM_NAME Generic`, processor `m68k`, compilers
`${M68K_TOOLCHAIN_PATH}/bin/m68k-amigaos-gcc` (default path `/opt/amiga`), `CMAKE_OBJCOPY`,
`CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY`, find-root modes as Emu68-tools-old. No CRT
flags (all binaries are `-nostdlib`).

### 9.5 `.github/workflows/build.yml`

```yaml
name: Build
on: [push, pull_request]
env:
  BUILD_TYPE: Release
  BTSTACK_PIN: 80847419689c627717684551d3dde0e8c47299cf
jobs:
  build:
    runs-on: ubuntu-latest
    container:
      image: amigadev/crosstools:m68k-amigaos
    steps:
    - uses: actions/checkout@v4
      with:
        submodules: 'recursive'
    - name: Whitelist the repo
      run: git config --global --add safe.directory '*'
    - name: Check the BTstack pin and that it is unmodified
      shell: bash
      run: |
        test "$(git -C third_party/btstack rev-parse HEAD)" = "$BTSTACK_PIN"
        test -z "$(git -C third_party/btstack status --porcelain)"
    - name: Configure
      shell: bash
      run: cmake -B${{runner.workspace}}/build -S$GITHUB_WORKSPACE -DM68K_CPU=custom
           -DM68K_FPU=custom -DM68K_CRT=custom -DCMAKE_BUILD_TYPE=$BUILD_TYPE
           -DCMAKE_INSTALL_PREFIX:PATH=${{runner.workspace}}/install
    - name: Build
      shell: bash
      run: cmake --build ${{runner.workspace}}/build --config $BUILD_TYPE -j$(nproc)
    - name: Install
      shell: bash
      run: cmake --build ${{runner.workspace}}/build --config $BUILD_TYPE --target install
    - name: Sizes
      shell: bash
      run: find ${{runner.workspace}}/install -type f -exec ls -l {} \;
    - name: Archive
      shell: bash
      run: cd ${{runner.workspace}}/install && zip -r ../BoingTooth.zip BoingTooth
    - uses: actions/upload-artifact@v4
      with:
        name: BoingTooth
        path: ${{runner.workspace}}/BoingTooth.zip
        retention-days: 7
  release:
    runs-on: ubuntu-latest
    needs: build
    if: github.ref_type == 'tag'
    permissions:
      contents: write
    steps:
    - uses: actions/download-artifact@v4
      with:
        name: BoingTooth
        path: ${{runner.workspace}}/uploads
    - uses: softprops/action-gh-release@v2
      with:
        files: "${{runner.workspace}}/uploads/**"
        body: "Non-commercial use only (BTstack license). Firmware not included."
```

Moving the BTstack pin means changing `BTSTACK_PIN` too: deliberate, as AGENTS.md wants.

---

## 10. `LICENSE`

Verbatim Mozilla Public License 2.0 text, followed by a section:

```
-----------------------------------------------------------------------------
Third-party components in BoingTooth binaries
-----------------------------------------------------------------------------
BTstack (third_party/btstack), Copyright (C) 2009 BlueKitchen GmbH. Its license
(third_party/btstack/LICENSE, shipped as LICENSE.BTstack) permits redistribution
and use only for personal benefit and not for any commercial purpose or monetary
gain. Therefore the BoingTooth binaries, which contain BTstack, may be used and
redistributed for non-commercial purposes only (no sale, no bundling with
products or SD images for sale) unless BlueKitchen grants a commercial license.
BTstack bundles: the Bluedroid SBC codec (Apache License 2.0, LICENSE.Apache-2.0)
and micro-ecc (BSD 2-clause, LICENSE.micro-ecc).
Headers from devicetree.resource, mailbox.resource and gic400.library (Emu68-tools,
Michal Schulz) are used under the MPL-2.0.
Bluetooth chip firmware (.hcd) is Cypress/Infineon property under its own license
and is not covered by this file.
```

---

## 11. README plan (`README.md`, final in F6; written in F4 with the then-known content)

1. Title, one-paragraph summary, **non-commercial notice** (box at the top).
2. What works: keyboards, mice, gamepads (classic + BLE), serial (`btserial.device`), audio
   (A2DP via AHI, AVRCP keys), headset microphone (HFP via AHI).
3. Requirements: PiStorm + Emu68, Pi models table (tested: Pi 3A+; others "untested" until
   confirmed), AmigaOS 3.1+, AHI 4+ for audio, firmware files.
4. Installation (Installer; manual steps; firmware; `S:User-Startup` line).
5. Use: prefs walkthrough (search, pair, dialogs), `C:BoingTooth` reference (template, return
   codes, INFO fields), gamepads (CD32 pad through `ReadJoyPort`, own API), serial, audio.
6. Limits (STUDY §6): games hitting hardware/WHDLoad, Paula audio, A2DP latency, mic quality,
   only after `User-Startup`, Wi-Fi coexistence.
7. Troubleshooting: `BoingTooth INFO`, `LOG`, `SNOOP` + Wireshark, what to send in a report.
8. Programmers: link to `include/devices/boingtooth.h`, command overview, event loop example.
9. Building: submodules, CMake commands, CI, `BT_FIRMWARE_DIR`.
10. License: MPL-2.0 for BoingTooth code, BTstack terms, third-party list; AI-use statement
    and tested hardware (Emu68 AGENTS.md requirement).

---

## 12. F5 test points (Pi 3A+)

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
| T7.17 | `bi_StackUsed` after STUDY test 11 (everything at once) | < 24 KB of 32 KB (else raise `BT_TASK_STACK`) |
| T7.18 | Second client: `btserial.device` and prefs open together; close in either order | no crash, events reach both |

---

## 13. Requirements on other packages

**All:** use the globals `SysBase`, `DOSBase`, `UtilityBase`, `TimerBase` from `device.c`
(define none); open other libraries/devices in `*_init`, close in `*_shutdown`; never call
`BT_LOG` from interrupt code; inits run on the BT process (allocate signals there); provide
`sources.cmake` (§9.1); every handler that returns `DEV_HELD` has an abort function and ends in
`dev_reply`; quick handlers (`DHF_QUICK`) are reentrant and never touch BTstack; strings in
events/records are ISO-8859-1; `be_Time`/`be_Seq` are filled by `dev_post_event`.

**P1 (`src/hw/`):**
- `void hw_shutdown(void)` — release UART/DMA/interrupt/pins; power off only when not shared.
- `struct HWInfo` must provide: Pi model string, peripheral base, UART base, UART clock,
  transport bits (`BTTRF_*`), DMA tx/rx channels (0xFF none), GIC interrupt id (0 none), power
  pin and flags (`BTPWF_*`), UART rx/tx byte counts and rx error count.
- `hw_init` reads `cfg_get()->bc_Transport` (force polling/IRQ/DMA).

**P2 (`src/port/`):**
- `void port_shutdown(void)` — after `port_run` returned: close transport, flush TLV, close
  snoop; safe after a failed `port_init`.
- `port_add_signal_source` accepts at least three registrations before `port_run`;
  `port_stop()` may be called from a signal handler or a BTstack callback.
- `void port_config_changed(void)` (may be empty) and `port_snoop(BOOL)` take the file from
  `cfg_get()->bc_SnoopFile`; `port_init` uses `bc_Baud` (0 = automatic) and `bc_Snoop`.
- Route BTstack logging to `log_vwrite(level, BTMOD_STACK, ...)` (BTstack info → `BTLOG_DEBUG`);
  `btstack_assert` → `log_assert_fail(__FILE__, __LINE__)`; `ENABLE_PRINTF_TO_LOG` or the
  `libc_print_hook`.
- `struct PortInfo` must provide: baud, HCI version/revision, LMP version/subversion,
  manufacturer, firmware file name, BD_ADDR and its source (`BTADDRSRC_*`), HCI hardware error
  count, snoop on/off.
- `src/port/sources.cmake` with the BTstack file list, include dirs and defines.

**P3 (`src/core/`):**
- `BTErr core_power(BOOL on)`, `BTErr core_set_name(CONST_STRPTR latin1)`,
  `BTErr core_set_scan(UBYTE mode, ULONG timeout_s)`, `void core_get_info(struct CoreInfo *)`
  (name, scan mode, connections, paired count), `void core_shutdown(void)` (starts HCI power
  off; safe without a running loop after a failed init), `void core_config_changed(void)`,
  `void core_opener_gone(APTR opener)`.
- `core_dev_handlers[]`: `INQUIRY`, `CANCELINQUIRY`, `PAIR`, `UNPAIR`, `LISTPAIRED`, `CONNECT`,
  `DISCONNECT`, `SETDEVICECONFIG`, `PAIRREPLY` with the semantics of §3 (`DHF_READY` where the
  controller is needed; `LISTPAIRED` without).
- Posts `BTEV_DEVICE_FOUND`, `NAME`, `INQUIRY_DONE`, `CONNECTED`, `DISCONNECTED`,
  `PROFILE_UP/DOWN` (on behalf of profiles or through them), `DEVICE_CHANGED`, `PAIR_*`;
  pairing policy without agent per `bc_PairingMode`/`bc_LegacyPin`; reconnect per
  `bc_AutoReconnect` and `BTDCF_AUTOCONNECT`; start scan mode `bc_ScanMode`; UTF-8 ⇄ Latin-1.
- Calls `dev_report_fatal()` when controller recovery fails.

**P4 (`src/hid/`, `src/input/`):** one entry for both directories: `hid_init`, `hid_shutdown`,
`hid_dev_handlers[]` (`PADREAD` with `DHF_QUICK`, `PADPATCH`), `hid_config_changed`
(`bc_PadPatch`, `bc_MouseSpeed`, `bc_RebootKeys`); per-device `BTDCF_INPUT`,
`dc_PadPort`, `dc_PadMap`, `dc_MouseSpeed`, `BTDCF_SWAP_BUTTONS`, `BTDCF_INVERT_WHEEL`; posts
`BTEV_PAD_ATTACHED/DETACHED`, `BTEV_BATTERY`.

**P5 (`src/serial/`, `btserial/`):** `ser_init`, `ser_shutdown`, `ser_dev_handlers[]`
(`RFCOPEN`, `RFCCLOSE`, `RFCSETPARAMS`, `RFCSTATUS`, `CMD_READ`, `CMD_WRITE`),
`ser_opener_gone`; posts `BTEV_RFC_*`; `btserial.device` is a separate binary with its own
RomTag, linked with `btcommon`.

**P6 (`src/audio/`, `ahi/`):** `aud_init`, `aud_shutdown`, `aud_dev_handlers[]` (`STREAM*`),
`aud_config_changed` (`bc_AudioQuality`, `bc_Wideband`), `aud_opener_gone`; posts
`BTEV_STREAM_*`, `BTEV_HFP`, `BTEV_AVRCP_KEY`; confirms or refines `struct BTStreamParams` and
the frame formats in F3 (integrator merges into the header); provides `AHI_MODEFILE_SOURCE`
(assembler data for the `BOINGTOOTH` mode file) and the AHI build lists; uses
`BTDCF_AUDIO_DEFAULT`.

---

## 14. Contract issues (with the choice made here)

1. **No way to stop the stack or keep it running without an opener** (DESIGN §5 has no such
   command, yet `C:BoingTooth START/STOP` exist). Choice: `BTCMD_RESIDENT` + `BTOPF_NOSTART`
   open flag; lazy start on `Open`, stop on last `Close` unless resident.
2. **Global settings have no API** (DESIGN §3 gives them to P7). Choice: `BTCMD_GETCONFIG`/
   `BTCMD_SETCONFIG` with `struct BTConfig`; P7 owns the file; packages read `cfg_get()` and get
   `*_config_changed()` hooks.
3. **Quick-safe list extended** beyond `GETINFO`, `PADREAD`: also `GETCONFIG`, `SETCONFIG`,
   `LOGREAD`, `NSCMD_DEVICEQUERY` (needed when the stack is stopped or hung).
4. **`BTCMD_RFCSTATUS` added** (P5 needs modem lines/queue sizes for `SDCMD_QUERY`).
5. **Missing shutdown functions in §6.1/§6.2:** `hw_shutdown()` and `port_shutdown()` are
   required; module table also needs `*_config_changed()` and `*_opener_gone()` hooks (P2–P6).
6. **P4 has three prefixes** but §6.5 wants one `pkg_init`: choice `hid_init`, `hid_shutdown`,
   `hid_dev_handlers` cover `src/hid/` and `src/input/`.
7. **The "BT task" must be a DOS process** (P2 needs AmigaDOS for firmware/TLV/snoop); all
   inits run on it so signals belong to the run-loop task. DESIGN says "task".
8. **How P7 compiles other packages' files is not specified.** Choice: each package writes a
   `sources.cmake` in its own directory (P2's includes the BTstack list).
9. **New submodules** `third_party/devicetree.resource`, `mailbox.resource`, `gic400.library`
   (headers for P1) and ownership of `.gitmodules`/`.gitignore` → P7.
10. **Shared Amiga globals** (`SysBase`, `DOSBase`, `UtilityBase`, `TimerBase`) are defined once
    by P7; no package defines them.
11. **`port_snoop(BOOL)` has no file name.** Choice: keep the signature; the file comes from
    `cfg_get()->bc_SnoopFile`, set by `BTCMD_SNOOP` at run time.
12. **License files:** BTstack's bundled Bluedroid SBC (Apache-2.0) and micro-ecc (BSD) also need
    their notices in the distribution; P7 ships them (`install/licenses/`, LICENSE section).
13. **`core_init` powers on before P4–P6 init** (DESIGN §6.3). Kept: harmless because power-on
    is asynchronous and the run loop starts only after all inits; P3 must not wait for
    `HCI_STATE_WORKING` inside `core_init`.
14. **Strings in the public API** are ISO-8859-1, converted by P3 (not stated in DESIGN).

---

## 15. Addendum, second cycle: weak openers (file exchange)

Approved 2026-12-10 with the file exchange ([../STUDY-FILES.md](../STUDY-FILES.md), X12). A
program that only *serves* while Bluetooth runs (`C:BTObex SERVE`, P8) must neither start the
stack nor keep it running: a plain `BoingTooth STOP` must stop it. Binding over §1–§14 where they
differ.

### 15.1 Public header

```c
#define BTOPB_WEAK      1
#define BTOPF_WEAK      (1UL << BTOPB_WEAK)     /* never starts the stack and never keeps it
                                                   running; every command while it runs */
```

Comment text for the header: *"A weak opener behaves as `BTOPF_NOSTART` while the stack is not
running. It does not count when the device decides whether the stack stays up: the stack stops
when no other opener is left and it is not resident, and `BTCMD_RESIDENT` release without
`BTRESF_FORCE` ignores weak openers. When the stack stops, a weak opener's pending requests end
with `BTIOERR_STOPPED`; the opener stays open and may use the stack again after the next
start."*

### 15.2 Changes

| File | Change |
|---|---|
| `src/device/dev.h` | `DOF_WEAK` (next free `DOF_*` bit); `UWORD db_Strong` in `struct DevBase`: openers without `DOF_WEAK` |
| `src/device/device.c` | `dev_open`: `BTOPF_WEAK` sets `DOF_WEAK | DOF_NOSTART` and skips the start; otherwise `db_Strong++`. `dev_close`: read the opener's flags before it is freed, `db_Strong--` for a strong one; the stop condition becomes `db_Strong == 0 && !db_Resident` (instead of `lib_OpenCnt == 0`). `lib_OpenCnt` keeps counting every opener (expunge rules unchanged). |
| `src/device/ctrl.c` | `ctrl_resident_front` release: `BTERR_INUSE` only if `db_Strong` minus the caller (1 if the caller's opener is strong) is > 0. |
| `src/device/dispatch.c` | `DEVCMD_STOP`: `busy = db_Strong > 0 || db_Resident`. |
| `src/device/task.c` | restart after STOPPING only if `db_Strong > 0`. |

Everything else (event queues, `dispatch_fail_all(BTERR_STOPPED)`, `NOSTART` gating in BeginIO)
already does what a weak opener needs.

### 15.3 F5 test points (TESTPLAN test 12 step 10)

1. `BTObex SERVE` running, `BoingTooth STOP` (no `FORCE`): the stack stops; `SERVE` reports
   "Bluetooth stopped" and stays loaded; `BoingTooth START` → `SERVE` serves again.
2. With only `SERVE` open and the stack not resident, nothing keeps the stack running: closing the
   last strong opener (e.g. a terminal on `btserial.device`) stops it.
3. A strong opener (btserial unit open) still makes plain `STOP` answer "in use".

## 16. Addendum, second cycle: file exchange in the preferences (X15)

Approved 2026-12-10 ([../STUDY-FILES.md](../STUDY-FILES.md), X15). Everything the user sets or
starts by hand for the file exchange is in `SYS:Prefs/BoingTooth`. `C:BTObex` (P8) stays the
resident process. Binding over §1–§15 and over P8 §10–§12 where they differ (P8 §20).

### 16.1 Files

| File | Change |
|---|---|
| `tools/obxprefs.h`, `tools/obxprefs.c` | **new**, shared by `C:BTObex` and the preferences: settings file, server messages, starting the server and the preferences (16.2) |
| `prefs/obxwin.c` | **new**: the *File exchange* window and *Send files* (16.4, 16.5) |
| `prefs/prefs.h` | `PrefsState` gains `ps_Obx`, `ps_ObxStart`; prototypes of `obxwin.c` |
| `prefs/main.c` | `FILES/S` argument, single instance port, loads the file exchange settings at start |
| `prefs/gui.c` | buttons *Send files…* and *File exchange…*; Save/Use and the Edit menu cover the file exchange settings |
| `CMakeLists.txt` | `bt_prefs` adds `prefs/obxwin.c tools/obxprefs.c`; `bt_obex` adds `tools/obxprefs.c` |

### 16.2 `tools/obxprefs.h` (shared)

```c
#define OBX_PORT_NAME       "BTObex"            /* public port of BTObex SERVE   */
#define OBP_PREFS_PORT_NAME "BoingTooth Prefs"  /* public port of the preferences */
#define OBX_PREFS_ENV       "ENV:BoingTooth/BTObex.prefs"
#define OBX_PREFS_ENVARC    "ENVARC:BoingTooth/BTObex.prefs"
#define OBX_INBOX_DEFAULT   "SYS:BTInbox"
#define OBX_SERVER_CMD      "C:BTObex SERVE"
#define OBX_PREFS_CMD       "SYS:Prefs/BoingTooth FILES"
#define OBX_SERVER_STACK    16384

#define OBX_ACC_TRUSTED 0 / OBX_ACC_ASK 1 / OBX_ACC_ALL 2 / OBX_ACC_NEVER 3

struct ObxPrefs {                  /* as P8 §10 */
    char  inbox[256];
    UBYTE accept, appicon, progress, pad;
    ULONG maxsize;                 /* bytes, 0 = no limit */
    char  logfile[256];
};

/* Messages to "BTObex" (and to "BoingTooth Prefs": OBX_MSG_OPENFILES, OBX_MSG_FRONT) */
#define OBX_MSG_QUIT       1       /* BTObex STOP, preferences Stop               */
#define OBX_MSG_RELOAD     3       /* settings file changed: read it and apply   */
#define OBX_MSG_SEND       4       /* queue a send job (preferences Send files)  */
#define OBX_MSG_OPENFILES  5       /* to the preferences: open File exchange     */
#define OBX_MSG_FRONT      6       /* to the preferences: main window to front   */

struct ObxMsg {
    struct Message msg;
    ULONG  cmd;                    /* OBX_MSG_*                                  */
    LONG   result;                 /* OBX_R_*, set by the receiver               */
    UBYTE  addr[6];                /* SEND                                       */
    UWORD  pad;
    char   peer[64];               /* SEND: display name, Latin-1                */
    char **files;                  /* SEND: NULL-terminated full paths; the
                                      receiver copies them before replying       */
};
#define OBX_R_OK         0
#define OBX_R_BUSY       1         /* send queue full                            */
#define OBX_R_STOPPED    2         /* Bluetooth not running                      */
#define OBX_R_NOMEM      3
#define OBX_R_NOSERVER  (-1)       /* no port (obp_server_cmd only)              */
```

Functions (`obp_` prefix; dos, exec and utility only, no Intuition):

| Function | Behaviour |
|---|---|
| `void obp_defaults(struct ObxPrefs *)` | inbox `SYS:BTInbox`, `TRUSTED`, AppIcon on, progress off, no limit, no log |
| `BOOL obp_load(struct ObxPrefs *, BOOL saved, void (*bad)(const char *key, const char *val))` | defaults, then the file: `saved` FALSE → `ENV:` (else `ENVARC:`), `saved` TRUE → `ENVARC:` only. Missing file → defaults, TRUE. Bad value → default for that key and `bad(key, val)` when non-NULL. Keys and values as P8 §10 (`ACCEPT=TRUSTED|ASK|ALL|NEVER`, `APPICON`/`PROGRESS` `ON|OFF`, `MAXSIZE` bytes with optional `K`/`M`, `LOGFILE`, `INBOX`); unknown keys and `;` comments ignored |
| `BOOL obp_save(const struct ObxPrefs *, BOOL envarc)` | writes `ENV:` (creating `ENV:BoingTooth`), and `ENVARC:` too when `envarc` |
| `BOOL obp_equal(const struct ObxPrefs *, const struct ObxPrefs *)` | field by field |
| `BOOL obp_server_running(void)` | `FindPort(OBX_PORT_NAME)` under `Forbid` |
| `LONG obp_server_cmd(struct ObxMsg *m)` | own reply port; `Forbid`, `FindPort`, `PutMsg`, `Permit`; `WaitPort` and returns `m->result` (the server always replies at once); no port → `OBX_R_NOSERVER` |
| `BOOL obp_server_start(void)` | already running → TRUE. `SystemTags(OBX_SERVER_CMD, SYS_Asynch TRUE, SYS_Input Open("NIL:"), SYS_Output NULL, NP_StackSize OBX_SERVER_STACK)`, then waits up to 5 s (`Delay(10)` steps) for the port |
| `BOOL obp_prefs_open(void)` | `FindPort(OBP_PREFS_PORT_NAME)` → `OBX_MSG_OPENFILES` (the running preferences open the window and come to front); else `SystemTags(OBX_PREFS_CMD, SYS_Asynch TRUE, NIL: in/out)` |

### 16.3 Main window and program (`gui.c`, `main.c`)

- The row with *Gamepads as CD32 pads* and *Settings…* becomes: checkbox, then right-aligned
  *Send files…*, *File exchange…*, *Settings…* (same height, `lay_button_w` widths; the window
  grows if the row does not fit).
- *Send files…* is enabled when the selected entry is a paired classic device
  (`de_AddrType == BTADDR_CLASSIC`, `BTDF_PAIRED`); it calls `ow_send_files(e)`.
- *File exchange…* calls `ow_open()`.
- **Save / Use** (`do_save`): as before, then if `!obp_equal(&ps_Obx, &ps_ObxStart)` →
  `obp_save(&ps_Obx, save)` and `OBX_MSG_RELOAD` to the server (if running); a write failure is
  a message and the window stays open. **Cancel**: nothing is written.
- Edit menu: *Reset to Defaults* also `obp_defaults(&ps_Obx)`; *Last Saved* also
  `obp_load(&ps_Obx, TRUE, NULL)`; *Restore* also `ps_Obx = ps_ObxStart`. An open File exchange
  window shows the new values (`ow_refresh()`).
- `main.c`: CLI template `PUBSCREEN/K,FILES/S` (Workbench: tooltype `FILES` likewise); at start
  `obp_load(&ps_Obx, FALSE, NULL)`, `ps_ObxStart = ps_Obx`. **Single instance:** public port
  `OBP_PREFS_PORT_NAME` (`FindPort` under `Forbid`): if present, send it `OBX_MSG_OPENFILES`
  when `FILES` was given, else `OBX_MSG_FRONT`, and exit rc 0 (the running copy is used); if
  absent, create it (priority 0) and add its signal to the main `Wait`. Received
  `OBX_MSG_FRONT` → `WindowToFront` + `ActivateWindow` of the main window;
  `OBX_MSG_OPENFILES` → the same, then `ow_open()`; both replied at once. With `FILES` the window is opened right
  after the main window. The port is removed (and drained, replying) at exit.

### 16.4 File exchange window (`obxwin.c`)

GadTools, font sensitive, like `setwin.c`; edits a copy of `prefs.ps_Obx`; *OK* copies it back
(`ps_Dirty`-like flag not needed: `do_save` compares with `ps_ObxStart`), *Cancel* drops it.

```
Receiving files     [status text: "on (BTObex is running)" / "off"]  [Start] / [Stop]
Inbox               [string.......................] [Choose...]
Accept files from   [cycle: Trusted devices without asking | Always ask | Everyone without asking | Nobody]
Maximum size (KB)   [integer, 0 = no limit]
[x] "Bluetooth" icon on Workbench
[ ] Progress window for every transfer
[OK]                                                   [Cancel]
```

- Status: `obp_server_running()`, refreshed by `ow_tick()` (called from `main.c`'s `on_tick`)
  and after Start/Stop. *Start* → `obp_server_start()` (failure: message "C:BTObex cannot be
  started"); *Stop* → `OBX_MSG_QUIT`. The button text follows the state (one button).
- *Choose…* → ASL drawer requester (`ASLFR_DrawersOnly`, initial drawer from the string) when
  `asl.library` 37 opens; else the button is disabled.
- Starting and stopping act at once; the settings act on *Save*/*Use* of the main window.
- Functions: `BOOL ow_open(void)`, `void ow_close(void)`, `BOOL ow_is_open(void)`,
  `ULONG ow_sigmask(void)`, `void ow_handle_idcmp(void)`, `void ow_refresh(void)`,
  `void ow_tick(void)`, `void ow_send_files(const struct DLEntry *e)`,
  `ULONG ow_port_sigmask(void)`, `void ow_port_handle(void)` (the single-instance port, created
  by `ow_port_init()` / removed by `ow_port_exit()`).

### 16.5 Send files (`ow_send_files`)

1. ASL file requester, multi-select (`ASLFR_DoMultiSelect`, title "Send to <name>"); cancelled →
   nothing.
2. Full paths: `NameFromLock` of `fr_ArgList[i].wa_Lock` (or `fr_Drawer`) + `AddPart`; one
   `AllocVec` array, NULL-terminated, freed after the message is replied.
3. `obp_server_start()` if not running (message "Starting the file exchange…"); failure →
   requester "C:BTObex cannot be started".
4. `OBX_MSG_SEND` with address, display name (alias, else name) and the files. Result:
   `OK` → message "Sending n files to <name>" (the server shows progress windows and errors);
   `BUSY` → "The file exchange is busy, try again later"; `STOPPED` → "Bluetooth is not
   running"; `NOMEM` → "Not enough memory".

### 16.6 F5 test points (TESTPLAN test 12)

1. Prefs *File exchange…*: change inbox and accept policy, *Save*: `ENVARC:` and `ENV:` files
   written, the running server uses them at once (next incoming file); *Cancel* writes nothing.
2. *Start* / *Stop* with and without `BTObex SERVE` from `S:User-Startup`; status follows.
3. *Send files…* with 2 files to a phone, server not running before: started, progress shown.
4. AppIcon double-click, Tools menu item and `BTObex SETTINGS`: preferences open at the File
   exchange window; with the preferences already open, the window comes up in that copy.
