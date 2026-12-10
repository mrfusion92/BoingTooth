# BoingTooth — file exchange: feasibility study and design proposal

Date: 2026-12-10. Status: **decisions X0–X14 approved by the user (2026-12-10); F1', F2' and F3'
done, F4' (code) in progress.** **Scope of this cycle: OPP only (X14).** The FTP parts of this study
are kept for a later cycle and are not implemented now; where this file and X14 differ, X14 wins. No code yet. Detailed designs: [design/P8-obex.md](design/P8-obex.md) and
[design/P5-serial.md](design/P5-serial.md) §16; API in [design/INTEGRATION.md](design/INTEGRATION.md) §7.

Inputs: [STUDY.md](STUDY.md), [DESIGN.md](DESIGN.md), [design/INTEGRATION.md](design/INTEGRATION.md),
[design/P5-serial.md](design/P5-serial.md), the public header `include/devices/boingtooth.h`,
the current P5 sources (`src/serial/`), BTstack at the pinned commit `808474196`.

## 1. Goal

Exchange files between the Amiga and phones, PCs and other Amigas over Bluetooth, the way people
expect to:

- a phone or PC uses its own "Send via Bluetooth" and the file lands in a folder on the Amiga;
- the Amiga sends files to a phone or PC (from the Shell, or by dropping icons on Workbench);
- a PC browses a folder on the Amiga, and the Amiga browses a device that offers a folder.

Today this is possible only by hand, with a terminal program and XModem/ZModem over
`btserial.device` on both sides. That stays available and unchanged.

## 2. What the standards offer, what BTstack offers

| Profile | UUID | What it does | Who supports it |
|---|---|---|---|
| **OPP** Object Push | 0x1105 | push one object (file, vCard) to a device; no browsing | every Android phone, Windows (`fsquirt`, "Send or receive files via Bluetooth"), Linux (BlueZ `obexd`), macOS (Bluetooth File Exchange) |
| **FTP** File Transfer | 0x1106 | browse folders, get, put, delete, create folders | Linux (`obexd`, Blueman), older phones (Nokia, Sony Ericsson); not stock Android, not Windows 10/11 |
| PBAP, MAP, BIP, SYNC | — | phone book, messages, images, sync | out of scope (§3, X9) |

All of them run over **OBEX** (GOEP). GOEP 1.1 carries OBEX over **RFCOMM**; GOEP 2.0 (OPP 1.2,
FTP 1.3) over L2CAP in enhanced retransmission mode (ERTM), with SRM.

BTstack at our pin (checked in `third_party/btstack/src/classic/`):

- `obex_parser.c` (streaming parser for requests and responses), `obex_message_builder.c`
  (builds packets in a buffer), `obex.h` (opcodes, headers): self-contained, they need only
  `btstack_util.c` and the `log_*` macros. **Usable as they are.**
- `goep_server.c`, `goep_client.c`: GOEP on BTstack's own RFCOMM/L2CAP connections, used by
  `pbap_client.c`. Not used here (§4.1): they would put the OBEX session on the BT task.
- No OPP or FTP profile code and no SDP record helpers for them: the records are built with
  `de_*` (`sdp_util.c`, already in `boingtooth.device`).
- GOEP over L2CAP needs `ENABLE_L2CAP_ENHANCED_RETRANSMISSION_MODE`, which our
  `btstack_config.h` does not enable.

## 3. Decisions (approved 2026-12-10)

| # | Topic | Proposal |
|---|---|---|
| **X0** | **Method** | File exchange is a **second design cycle** (F1'–F6', §8). The rule "an existing file changes only to fix a bug" is **suspended once, for this cycle only, and only for the files listed in §7.2**: each of them is changed once, in its final form, in one commit. Every other existing file stays untouched. `AGENTS.md` gets one line recording the exception. |
| X1 | Profiles | *(Narrowed by X14: OPP only in this cycle.)* **OPP server and client, FTP server and client.** OPP is the one phones and Windows use; FTP server lets Linux/macOS browse an Amiga folder; FTP client costs little once the OBEX client exists and reaches Linux and older phones. |
| X2 | Transport | **GOEP 1.1 over RFCOMM only.** No L2CAP/ERTM, no SRM. SDP records announce OPP 1.1 (0x0101) and FTP 1.2 (0x0102) without the GOEP L2CAP PSM attribute, so every client falls back to RFCOMM. Enabling ERTM would change P2's configuration and L2CAP behaviour for every profile: not worth it for this. |
| X3 | Where OBEX runs | **Outside `boingtooth.device`, in a new client program**, like the codecs run in `boingtooth.audio` and not in the device. The device only gives RFCOMM channels (P5, already there) plus the two new server channels and their SDP records (§5). Reasons: file I/O never blocks the BT task (A2DP and HID keep their timing); the device grows by a few hundred lines, not by an OBEX stack; a crash in a file transfer cannot take down Bluetooth. |
| X4 | New binary | **`C:BTObex`**, one program: a resident server (`BTObex SERVE`, started from `S:User-Startup` after `BoingTooth START`) and Shell commands for sending and browsing. Workbench integration (AppIcon, Tools menu) lives in the server. |
| X5 | Incoming files | Saved in an **inbox folder**, default `SYS:BTInbox` (the installer asks; created if missing). Policy `ACCEPT=TRUSTED` by default: files from devices marked *trusted* are accepted silently; from other devices a requester asks *Accept / Refuse* (30 s, then refused). `ACCEPT=ASK` always asks; `ACCEPT=ALL` never asks; `ACCEPT=NEVER` turns OPP receiving off. |
| X6 | FTP server security *(deferred, X14)* | **Off by default** (`FTP=OFF`). `FTP=READ` or `FTP=WRITE` serves **one root folder** (`FTPROOT=`, default the inbox), never above it (`/` and `..` stop at the root, assigns and `:` in names are refused). Only **paired and trusted** devices may connect; others are declined at the RFCOMM level. |
| X7 | SDP records only while served | The OPP and FTP SDP records exist only while `BTObex SERVE` runs (and, for FTP, only when `FTP` is not `OFF`). A phone never sees a service that would then refuse it. |
| X8 | File names | OBEX names are UTF-16: converted to ISO-8859-1, unmappable characters become `_`, `/ : *` and control characters become `_`. The name is first created as it is; if the file system refuses it (`ERROR_INVALID_COMPONENT_NAME`, OFS/FFS 30-character limit), it is shortened to 30 characters keeping the extension. A name that exists gets `_2`, `_3`, … before the extension. Objects without a name (vCards) are saved as `contact.vcf`. The OBEX `Time` header sets the file date. Outgoing names: Latin-1 → UTF-16. |
| X9 | Not included | GOEP 2.0 / L2CAP / SRM, OBEX authentication (the Bluetooth link is already authenticated and encrypted), PBAP, MAP, BIP, IrMC sync, OPP business-card pull/exchange (answered *Not Found*), more than one session at a time per service. |
| X10 | Settings | Text file `ENVARC:BoingTooth/BTObex.prefs` (`KEY=VALUE`, copied to `ENV:`), owned by `BTObex`; a small GadTools settings window in `BTObex` (Workbench Tools menu "Bluetooth file exchange…"). The preferences program `SYS:Prefs/BoingTooth` is not extended (it only learns the names of the two new profile bits). *(The settings window moved to the preferences: X15.)* |
| X12 | Stopping Bluetooth | (User's answer, 2026-12-10.) `BTObex SERVE` steps aside: a plain `BoingTooth STOP` stops the stack even while it runs. New opener flag `BTOPF_WEAK` in `boingtooth.device` (P7 §15): such an opener never starts the stack and does not keep it running. |
| X13 | Defaults confirmed | (User's answers, 2026-12-10.) Inbox `SYS:BTInbox`; `ACCEPT=TRUSTED`; the installer proposes starting `BTObex SERVE` at boot (default yes). |
| X14 | Scope (user's decision, 2026-12-10) | **This cycle implements OPP only** (receive and send). FTP (server and client) stays studied here and in [design/P8-obex.md](design/P8-obex.md) Appendix A, for a possible later cycle. Reason: public BTstack has no OPP/FTP profile code (its README lists OPP and MAP, but the sources are not in the public repository), so the profile logic is ours; FTP is most of it, OPP covers what phones and Windows use. The device reserves FTP's numbers without implementing them: profile bit 8 and RFCOMM channel 4 stay unused, `BTCMD_RFCSERVICE` accepts only the OPP channel. |
| X15 | Settings and sending in the preferences (user's decision, 2026-12-10; replaces the settings window of X10) | Everything the user sets or starts by hand is in **`SYS:Prefs/BoingTooth`**: a *File exchange…* window (inbox, who may send, maximum size, AppIcon, progress windows, receiving on/off); sending is not in the preferences (removed the same day, user's decision). `C:BTObex` stays as the resident process (`SERVE`: receiving, AppIcon, Tools menu, progress and accept requesters) and keeps the Shell commands; it has no settings window any more: `BTObex SETTINGS`, the AppIcon double-click and the Tools menu item open the preferences at the File exchange window. The settings file and the message protocol are shared code, `tools/obxprefs.[ch]`. Details: [design/P7-device-tools.md](design/P7-device-tools.md) §16, [design/P8-obex.md](design/P8-obex.md) §20. |
| X11 | License | `BTObex` compiles BTstack's OBEX files, so it falls under the same non-commercial terms as the rest of the package (D2). Our own files: MPL-2.0. |

### 3.1 What X14 changes in the rest of this study

| Section | In this cycle |
|---|---|
| §5 device side | channel 3, profile `"OPP"`, `BTPROF_OPP` (bit 7) only; no channel-4 service, no `"FTP"` profile, no `BTPROF_FTP` |
| §5.3 limits | RFCOMM services 3 of 4, SDP records 6 of 8, profiles 6 of 8, SDP pool 1324 of 2048 |
| §6 `BTObex` | commands `SERVE`, `STOP`, `SEND` (OPP), `SETTINGS`; no `LIST`, `GET`, `DELETE`, `MAKEDIR`, no `FTP`/`DIR`/`NAME`/`AS`; settings without `FTP`/`FTPROOT`; no `obx_ftp.c`, no `obx_xml.c` |
| §7.2 files | as listed, minus the FTP items |
| §9 test 12 | FTP steps dropped; the binding test is TESTPLAN test 12 (OPP only) |

## 4. Architecture

### 4.1 Split

```
 phone / PC                    boingtooth.device (BT task)                 BTObex (own process)
 ----------                    ---------------------------                 --------------------
 SDP query 0x1105  ------->    P3 SDP server: OPP/FTP records (while claimed)
 RFCOMM ch 3 / 4   ------->    P5: RFCOMM server channels 3 (OPP), 4 (FTP)
                               listener with BTRFCF_SERVER for that ch.  <-- BTCMD_RFCOPEN (listen)
 OBEX packets      <------>    P5 ring buffers, credits  <-- CMD_READ/CMD_WRITE -->  OBEX parser/builder
                                                                                   file I/O, requesters
```

- **Device side** (inside `boingtooth.device`, package P5): two more RFCOMM server channels, two
  more profiles with SDP records, a way for one opener to *claim* a server channel, and listeners
  bound to a server channel. Data goes through the existing channel machinery (ring buffer,
  credits, `CMD_READ`/`CMD_WRITE`, `RFCCLOSE`), unchanged.
- **Client side** (new package P8, `BTObex`): OBEX sessions, OPP/FTP semantics, folder listings,
  file system, requesters, progress, Workbench. It uses only the public device API, like
  `btserial.device`.

Why not BTstack's `goep_server`/`goep_client` inside the device: they own the RFCOMM channel and
call back on the BT task, so every received block would have to cross to a client program
anyway, through a new command set that duplicates `CMD_READ`/`CMD_WRITE`. Running the parser
in the client gives the same result with no new data path.

### 4.2 Outgoing connections need no device change

`BTCMD_RFCOPEN` already connects to a remote service by SDP lookup: `ro_Uuid16 = 0x1105` (OPP)
or `0x1106` (FTP), `ro_Channel = 0`. The OBEX client works today on top of it; only the server
side needs P5 changes.

## 5. Device-side changes (P5, P3 constant, public header)

### 5.1 Public API (`include/devices/boingtooth.h`)

| Item | Value | Meaning |
|---|---|---|
| `BTPROFB_OPP` / `BTPROF_OPP` | bit 7 | device supports / is connected with Object Push |
| `BTPROFB_FTP` / `BTPROF_FTP` | bit 8 | same for File Transfer (`bd_Profiles` is a `UWORD`: room up to bit 15) |
| `BTRFCF_SERVER` | `0x0008` | with `BTRFCF_LISTEN`: `ro_Channel` names **our** server channel to listen on. Without the flag a listener waits on SPP (channel 1) exactly as today, so `btserial.device` and existing programs are unaffected |
| `BTRFC_SERVER_SPP` / `_OPP` / `_FTP` | 1 / 3 / 4 | our RFCOMM server channels (2 stays HFP AG) |
| `BTCMD_RFCSERVICE` | `CMD_NONSTD + 43` (52) | claim or release a server channel: `iobt_Arg1` = `BTRFC_SERVER_OPP` or `_FTP`, `iobt_Arg2` = 1 claim / 0 release. While claimed, that service's SDP record is registered and incoming connections on that channel are offered only to the claimer's listeners. One claimer per channel (`BTERR_INUSE` otherwise). Released automatically when the opener closes the device. Channel 1 (SPP) cannot be claimed (`BTERR_BADPARAM`): it stays governed by `bc_SerialService`. `DHF_READY`, not quick, never held. Number 51 (old RFCSTATUS) stays unused. |

No structure changes: `struct BTRfcOpen`, `BTRfcParams`, `BTConfig` and `BTDeviceInfo` keep
their layout. `BTEV_RFC_INCOMING` keeps meaning "incoming SPP connection" (OBEX channels are never
parked, so they never post it).

### 5.2 P5 behaviour

- `ser_init` also registers RFCOMM services on channels 3 and 4 (same initial credits as SPP) and
  two `CoreProfile`s, `"OPP"` (`BTPROF_OPP`, remote UUID 0x1105) and `"FTP"` (`BTPROF_FTP`, remote
  UUID 0x1106), each with one SDP record of at most 150 bytes and class-of-device service bit
  0x00100000 (Object Transfer), **registered disabled** (`core_profile_enable(FALSE)`
  right after registration). `connect` returns `BTERR_UNSUPPORTED` (passive, like SPP).
- SDP records (built with `de_*`): ServiceClassIDList {0x1105} or {0x1106}; ProtocolDescriptorList
  L2CAP, RFCOMM channel 3 or 4, OBEX (0x0008); BluetoothProfileDescriptorList {0x1105, 0x0101} or
  {0x1106, 0x0102}; ServiceName "BoingTooth Object Push" / "BoingTooth File Transfer"; OPP also
  SupportedFormatsList {0xFF} (any object). No GOEP L2CAP PSM (X2).
- `BTCMD_RFCSERVICE` claim → `core_profile_enable(TRUE)`; release or `ser_opener_gone` of the
  claimer → `core_profile_enable(FALSE)`, its listeners completed with `IOERR_ABORTED`, open
  channels on that server keep running until closed.
- Incoming connection on channel 3 or 4: accepted only if the channel is claimed **and** a
  listener of the claimer with `BTRFCF_SERVER` for that channel matches the address (or has
  `BTRFCF_ANYADDR`). Otherwise declined: **never parked**. P5 does not apply trust rules to
  OBEX channels; `BTObex` does (X5, X6), because it knows the user's policy.
- Listeners without `BTRFCF_SERVER` only ever match channel 1. Today's matching code takes any
  listener for any incoming channel; with three server channels it must filter by channel.
- `ser_get_info` / `BoingTooth INFO` already show the server channel of each open channel:
  nothing to add.

### 5.3 Limits (checked against `src/port/btstack_config.h` and `src/core/`)

| Limit | Now used | After | Max | Change needed |
|---|---|---|---|---|
| `MAX_NR_RFCOMM_SERVICES` | 2 (SPP, HFP) | 4 | 4 | none (exactly full) |
| `MAX_NR_SERVICE_RECORD_ITEMS` | 5 (SPP, A2DP, AVRCP ×2, HFP) | 7 | 8 | none |
| `CORE_MAX_PROFILES` | 5 (HID, HOGP, SPP, A2DP, HFP) | 7 | 8 | none |
| `CORE_SDP_POOL` (reserved by `sdp_record_size` × records) | 1174 (audio 4 × 256, SPP 150) | 1474 (OPP, FTP 150 each) | 2048 | none |
| `SER_MAX_CHANNELS` | shared by SPP and OBEX | — | 8 | none: `BTObex` uses at most 2 at a time (one OPP, one FTP session) plus 1 outgoing |

## 6. `BTObex` (package P8, prefix `obx_`, directory `obex/`)

### 6.1 Commands

```
BTObex SERVE [INBOX=dir] [QUIET]                 resident server (Run >NIL: from User-Startup)
BTObex STOP                                      stops a running server (Ctrl-C to it)
BTObex SEND FILES/M/A TO/A [FTP] [DIR=remote]    push files (OPP, or FTP put into DIR)
BTObex LIST TO/A [DIR=remote]                    FTP folder listing
BTObex GET TO/A NAME/A [DIR=remote] [AS=file]    FTP get
BTObex DELETE TO/A NAME/A [DIR=remote]           FTP delete
BTObex MAKEDIR TO/A NAME/A [DIR=remote]          FTP create folder
BTObex SETTINGS                                  opens the settings window
```

`TO` is an address `00:11:22:33:44:55`, or the alias/name (case-insensitive prefix) of a paired
device. The Shell commands open the device themselves and work whether or not the server runs.
Return codes: 0 done, 5 refused by the remote, 10 error (text on stderr, `btc_errtext` for device
errors), 20 bad arguments.

### 6.2 Server (`BTObex SERVE`)

One process, one event loop (`Wait` on: device reply port, AppMessage port, settings/progress
window ports, requester, `SIGBREAKF_CTRL_C`). Single instance (a public message port
`BTObex`; `STOP` and `SETTINGS` talk to it).

1. Opens `boingtooth.device` as a **weak opener** (`BTOPF_WEAK`, X12): it never starts the stack
   and never keeps it running; it serves while the stack runs.
2. Claims OPP (unless `ACCEPT=NEVER`) and FTP (unless `FTP=OFF`) with `BTCMD_RFCSERVICE`.
3. Keeps one `BTCMD_RFCOPEN` listener per claimed service (`BTRFCF_LISTEN | BTRFCF_SERVER |
   BTRFCF_ANYADDR`). When a connection arrives the session starts and **no new listener is
   posted until it ends** (X9: one session per service; a second sender is declined by P5).
4. Workbench (when `workbench.library` ≥ 37 is available and the server was not started with
   `QUIET`): an **AppIcon** "Bluetooth" (drop files → device chooser → OPP push), and two
   Tools-menu **AppMenuItems**: "Send to Bluetooth device…" (selected icons) and
   "Bluetooth file exchange…" (settings).
5. If the stack stops, sessions end and the server waits (polling) until it runs again, then
   re-claims. It never keeps the stack running: a plain `BoingTooth STOP` stops Bluetooth (X12).

### 6.3 OBEX engine

- Packets: up to **16 KB** (`OBEX max packet length` offered and accepted, min(ours, theirs));
  the RFCOMM listener asks for a 32 KB device ring (`ro_RxBufSize`).
- Reading: `CMD_READ` on the channel handle feeds `obex_parser` (request parser on the server,
  response parser on the client) until a full packet is parsed; headers are taken in the
  parser callback (Name, Type, Length, Time, Body, End-of-Body, Connection-ID, Target, Who).
- Writing: `obex_message_builder` into one 16 KB buffer, then `CMD_WRITE`.
- Each session is a small state machine: `CONNECT` → (`PUT`… | `GET`… | `SETPATH`) →
  `DISCONNECT` / channel closed. `ABORT` is honoured in every state. Inactivity timeout 60 s.
- FTP uses Target/Who = the FTP folder-browsing UUID `F9EC7BC4-953C-11D2-984E-525400DC9E09` and
  Connection-ID; folder listings are `x-obex/folder-listing` XML (generated by the server from
  `Examine`/`ExNext`, parsed by the client with a small tag scanner: `folder`, `file`, `name`,
  `size`, `modified`).
- File data is written to disk as it arrives (no whole file in memory); free space is checked
  against the `Length` header when present (*Insufficient Storage* answered early).
- An incoming file is written to a temporary `.part` file and renamed when complete; a cancelled or broken
  transfer deletes the `.part` file.

### 6.4 Policy and user interface

- **Accept** (X5): device trust is read from `BTCMD_LISTPAIRED` (`BTDF_TRUSTED`). The requester
  (`BuildEasyRequest` + `SysReqHandler`, so the event loop keeps running and the 30 s timeout
  works): *"Phone 'Pixel 7' sends 'IMG_0412.jpg' (2.4 MB). Accept / Refuse"*. Before the answer
  the OBEX `PUT` is held (the response is simply delayed; OBEX allows it).
- **Progress window** (GadTools, one per transfer, *Cancel* button): only for transfers started
  from Workbench or accepted through the requester; Shell commands print progress on one line
  instead (none with `QUIET`).
- **Settings window**: Inbox (ASL drawer requester), Accept policy (cycle), FTP server
  (Off / Read / Read and write), FTP root, Maximum file size (0 = no limit), *Save / Use / Cancel*
  like other preferences (`ENVARC:` + `ENV:` / `ENV:` only).
- **Log**: errors and one line per finished transfer go to the server's console when it has one,
  and to a requester only for failures of transfers the user started.

### 6.5 Settings file `BTObex.prefs`

| Key | Values | Default |
|---|---|---|
| `INBOX` | path | `SYS:BTInbox` |
| `ACCEPT` | `TRUSTED` `ASK` `ALL` `NEVER` | `TRUSTED` |
| `FTP` | `OFF` `READ` `WRITE` | `OFF` |
| `FTPROOT` | path | the inbox |
| `MAXSIZE` | bytes, 0 = no limit | 0 |
| `APPICON` | `ON` `OFF` | `ON` |
| `PROGRESS` | `ON` (every transfer) `OFF` (only asked or started ones) | `OFF` |
| `LOGFILE` | path, empty = none | empty |

### 6.6 Files of P8 (each written once)

| File | Job |
|---|---|
| `obex/obex.h` | internal interface of the package |
| `obex/btstack_config.h` | parser-only BTstack configuration (as `ahi/btstack_config.h`: includes P2's, no logging, non-fatal assert) |
| `obex/obx_main.c` | argument parsing, Shell commands, return codes |
| `obex/obx_server.c` | `SERVE`: event loop, claims, listeners, single instance, `STOP` |
| `obex/obx_session.c` | OBEX session state machine over one RFCOMM handle (server and client roles), packet I/O, timeouts, abort |
| `obex/obx_opp.c` | OPP push (client) and receive (server) |
| `obex/obx_ftp.c` | FTP server (root jail, listing generation, get/put/delete/mkdir/setpath) and FTP client |
| `obex/obx_xml.c` | folder-listing XML writer and scanner |
| `obex/obx_names.c` | UTF-16 ↔ Latin-1, name sanitising, collision suffixes, 30-character fallback, ISO 8601 ↔ `DateStamp` |
| `obex/obx_fs.c` | inbox, `.part` files, free-space check, directory scans |
| `obex/obx_ui.c` | accept requester, progress windows, device chooser |
| `obex/obx_wb.c` | AppIcon, AppMenuItems, AppMessage handling |
| `obex/obx_prefs.c` | `BTObex.prefs` load/save, settings window |
| `obex/sources.cmake` | sources, plus BTstack's `obex_parser.c`, `obex_message_builder.c`, `btstack_util.c` (never modified) |
| `obex/BTObex.info` | icon for the AppIcon |

It links `btcommon` (P7) and reuses `tools/btclient.c` (unchanged) for open/close, commands and
error texts.

## 7. Impact on existing files

### 7.1 Not touched

Everything in `src/hw/`, `src/port/` (including `btstack_config.h`, §5.3), `src/hid/`,
`src/input/`, `src/audio/`, `ahi/`, `btserial/`, `src/device/` except the X12 files, `tools/`, `src/common/`,
`third_party/btstack`. `btserial.device` keeps working exactly as today (§5.1, `BTRFCF_SERVER`).

### 7.2 Changed once (exception X0)

| File | Owner | Change |
|---|---|---|
| `include/devices/boingtooth.h` | P7 | `BTPROF_OPP`, `BTPROF_FTP`, `BTRFCF_SERVER`, `BTRFC_SERVER_*`, `BTCMD_RFCSERVICE` and its argument summary; `BOINGTOOTH_API_VERSION` + 1 |
| `src/core/core.h` | P3 | `CORE_RFCOMM_CHANNEL_OPP 3`, `CORE_RFCOMM_CHANNEL_FTP 4` |
| `src/serial/ser_internal.h`, `ser_channel.c`, `ser_cmd.c`, `ser_spp.c`, `sources.cmake` | P5 | §5.2 (details in P5 §16); new file `src/serial/ser_obex.c` (services, profiles, SDP records, claims) |
| `prefs/devwin.c` | P7 | profile name table gets `"OPP"`, `"FTP"` |
| `prefs/prefs.h`, `prefs/main.c`, `prefs/gui.c` | P7 | X15: File exchange window (P7 §16); new files `prefs/obxwin.c`, `tools/obxprefs.c`, `tools/obxprefs.h` |
| `src/device/dev.h`, `device.c`, `ctrl.c`, `dispatch.c`, `task.c` | P7 | weak openers, X12 (P7 §15) |
| `CMakeLists.txt` | P7 | target `BTObex` (C/), archive layout |
| `install/Install-BoingTooth` | P7 | copies `C:BTObex`, asks for the inbox, optional `Run >NIL: BTObex SERVE` line in `S:User-Startup` |
| `README.md`, `install/BoingTooth.readme` | P7 | feature list, usage |
| `docs/STUDY.md`, `docs/DESIGN.md`, `docs/design/INTEGRATION.md`, `docs/TESTPLAN.md`, `AGENTS.md` | docs | decisions X0–X14, binary and package P8, API addendum, test 12, the X0 note |


## 8. Phases of this cycle

| # | Phase | Output | Done when |
|---|---|---|---|
| F1' | Decisions | §3 approved or amended by the user | X0–X14 closed |
| F2' | Design | `docs/design/P8-obex.md` (every function, state machines, packet formats, error mapping), P5 addendum in `docs/design/P5-serial.md`, API addendum in INTEGRATION §4 | every file of §6.6 and §7.2 is fully described |
| F3' | Interfaces | public header changes, `core.h`, `ser.h`/`ser_internal.h`, `obex/obex.h` | everything compiles together |
| F4' | Implementation | P5 changes, then P8 files | everything compiles |
| F5' | Testing on the Pi 3A+ | test 12 (§9), plus tests 8 (serial) and 11 (everything at once) again | all pass |
| F6' | Release | README, installer, archive | package ready |

## 9. Test 12 — file exchange (summary; the full test is in TESTPLAN.md)

Peers: an Android phone, a Windows 10/11 PC, a Linux PC with BlueZ (`obexctl`, `obexftp` or
Blueman). Record only measured results.

1. `sdptool browse <amiga>` with `BTObex SERVE` running: "BoingTooth Object Push" on channel 3;
   with `FTP=READ` also "BoingTooth File Transfer" on channel 4. After `BTObex STOP` both gone.
2. Android "Share → Bluetooth → Amiga": trusted device → file in the inbox, size and checksum
   equal; untrusted device → requester; *Refuse* → phone reports failure, no file left.
3. Windows "Send a file" → Amiga; Windows "Receive a file" ← `BTObex SEND`.
4. `BTObex SEND` of 3 files to Android; Workbench drop on the AppIcon; Tools menu on selected icons.
5. Names: UTF-8 accented name, 60-character name on an FFS partition (30-character fallback),
   name already present (`_2`), vCard without name.
6. FTP from Linux: list, get, put (`FTP=WRITE`), delete, mkdir; `..` above the root refused;
   `FTP=READ` refuses put; an untrusted device is refused.
7. FTP client against Linux `obexd`: `LIST`, `GET`, `SEND FTP DIR=…`, `DELETE`, `MAKEDIR`.
8. 10 MB each way: checksum equal, record the rate; *Cancel* during the transfer on both sides
   (no `.part` left on the Amiga).
9. A2DP playing during a 10 MB receive: record any audio dropouts. HID typing at the same time.
10. Second phone pushing during a running OPP session: declined, first transfer unaffected.
11. Stack `STOP`/`START` while the server runs: it re-claims, step 2 works again; `btserial.device`
    unit 0 still gets SPP connections only.

## 10. Open points for F2' (technical, not user decisions) — all closed in P8 §19

1. Exact SDP record bytes (must fit the 150-byte buffer).
2. Whether to answer `CONNECT` on OPP with a `Who` header (not required by OPP 1.1).
3. Behaviour when the inbox volume is missing at `SERVE` (proposal: create it once, else refuse
   OPP with *Service Unavailable* and post one requester).
4. Character conversion tables (Latin-1 only, or the current `locale.library` code page when
   available).
5. Exact stack size of `BTObex` and memory use per session (16 KB packet + 16 KB parser state +
   file buffer).
