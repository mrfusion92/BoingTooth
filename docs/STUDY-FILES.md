# BoingTooth — file exchange: decisions

The decisions behind `C:BTObex` (D19), approved by the user on 2026-12-10, and their reasons. The design is
in [design/P8-obex.md](design/P8-obex.md) (program), [design/P5-serial.md](design/P5-serial.md) §16 (device
side) and [design/P7-device-tools.md](design/P7-device-tools.md) §15 and §16 (weak openers, preferences).
**Only Object Push is implemented (X14)**: what the table says about FTP is for a possible later cycle.

## 1. Goal

A phone or PC uses its own "Send via Bluetooth" and the file lands in a folder on the Amiga; the Amiga
sends files to a phone or PC, from the Shell or by dropping icons on Workbench.

## 2. What the standards offer, what BTstack offers

| Profile | UUID | What it does | Who supports it |
|---|---|---|---|
| **OPP** Object Push | 0x1105 | push one object (file, vCard) to a device; no browsing | every Android phone, Windows (`fsquirt`, "Send or receive files via Bluetooth"), Linux (BlueZ `obexd`), macOS (Bluetooth File Exchange) |
| **FTP** File Transfer | 0x1106 | browse folders, get, put, delete, create folders | Linux (`obexd`, Blueman), older phones (Nokia, Sony Ericsson); not stock Android, not Windows 10/11 |
| PBAP, MAP, BIP, SYNC | — | phone book, messages, images, sync | out of scope (X9) |

All of them run over **OBEX** (GOEP). GOEP 1.1 carries OBEX over **RFCOMM**; GOEP 2.0 (OPP 1.2,
FTP 1.3) over L2CAP in enhanced retransmission mode (ERTM), with SRM.

BTstack at our pin (checked in `third_party/btstack/src/classic/`):

- `obex_parser.c` (streaming parser for requests and responses), `obex_message_builder.c`
  (builds packets in a buffer), `obex.h` (opcodes, headers): self-contained, they need only
  `btstack_util.c` and the `log_*` macros. **Usable as they are.**
- `goep_server.c`, `goep_client.c`: GOEP on BTstack's own RFCOMM/L2CAP connections, used by
  `pbap_client.c`. Not used (X3): they would put the OBEX session on the BT task, and
  every received block would have to cross to a client program through a new command set that duplicates
  `CMD_READ`/`CMD_WRITE`.
- No OPP or FTP profile code and no SDP record helpers for them: the records are built with
  `de_*` (`sdp_util.c`, already in `boingtooth.device`).
- GOEP over L2CAP needs `ENABLE_L2CAP_ENHANCED_RETRANSMISSION_MODE`, which our
  `btstack_config.h` does not enable.

## 3. Decisions

| # | Topic | Decision |
|---|---|---|
| X0 | Method | File exchange was a second design cycle, after the rest of BoingTooth. |
| X1 | Profiles | *(Narrowed by X14: OPP only in this cycle.)* **OPP server and client, FTP server and client.** OPP is the one phones and Windows use; FTP server lets Linux/macOS browse an Amiga folder; FTP client costs little once the OBEX client exists and reaches Linux and older phones. |
| X2 | Transport | **GOEP 1.1 over RFCOMM only.** No L2CAP/ERTM, no SRM. SDP records announce OPP 1.1 (0x0101) and FTP 1.2 (0x0102) without the GOEP L2CAP PSM attribute, so every client falls back to RFCOMM. Enabling ERTM would change P2's configuration and L2CAP behaviour for every profile: not worth it for this. |
| X3 | Where OBEX runs | **Outside `boingtooth.device`, in a new client program**, like the codecs run in `boingtooth.audio` and not in the device. The device only gives RFCOMM channels (P5, already there) plus the OPP server channel and its SDP record. Reasons: file I/O never blocks the BT task (A2DP and HID keep their timing); the device grows by a few hundred lines, not by an OBEX stack; a crash in a file transfer cannot take down Bluetooth. |
| X4 | New binary | **`C:BTObex`**, one program: a resident server (`BTObex SERVE`, started from `S:User-Startup` after `BoingTooth START`) and a Shell command for sending. Workbench integration (menu items, optional AppIcon) lives in the server. |
| X5 | Incoming files | Saved in an **inbox folder**, default `SYS:BTInbox` (the installer asks; created if missing). Policy `ACCEPT=TRUSTED` by default: files from devices marked *trusted* are accepted silently; from other devices a requester asks *Accept / Refuse* (30 s, then refused). `ACCEPT=ASK` always asks; `ACCEPT=ALL` never asks; `ACCEPT=NEVER` turns OPP receiving off. |
| X6 | FTP server security *(deferred, X14)* | **Off by default** (`FTP=OFF`). `FTP=READ` or `FTP=WRITE` serves **one root folder** (`FTPROOT=`, default the inbox), never above it (`/` and `..` stop at the root, assigns and `:` in names are refused). Only **paired and trusted** devices may connect; others are declined at the RFCOMM level. |
| X7 | SDP records only while served | The OPP and FTP SDP records exist only while `BTObex SERVE` runs (and, for FTP, only when `FTP` is not `OFF`). A phone never sees a service that would then refuse it. |
| X8 | File names | OBEX names are UTF-16: converted to ISO-8859-1, unmappable characters become `_`, `/ : *` and control characters become `_`. The name is first created as it is; if the file system refuses it (`ERROR_INVALID_COMPONENT_NAME`, OFS/FFS 30-character limit), it is shortened to 30 characters keeping the extension. A name that exists gets `_2`, `_3`, … before the extension. Objects without a name (vCards) are saved as `contact.vcf`. The OBEX `Time` header sets the file date. Outgoing names: Latin-1 → UTF-16. |
| X9 | Not included | GOEP 2.0 / L2CAP / SRM, OBEX authentication (the Bluetooth link is already authenticated and encrypted), PBAP, MAP, BIP, IrMC sync, OPP business-card pull/exchange (answered *Not Found*), more than one session at a time per service. |
| X10 | Settings | Text file `ENVARC:BoingTooth/BTObex.prefs` (`KEY=VALUE`, copied to `ENV:`). The settings window, planned in `BTObex`, is in the preferences (X15). |
| X11 | License | `BTObex` compiles BTstack's OBEX files, so it falls under the same non-commercial terms as the rest of the package (D2). Our own files: MPL-2.0. |
| X12 | Stopping Bluetooth | (User's answer, 2026-12-10.) `BTObex SERVE` steps aside: a plain `BoingTooth STOP` stops the stack even while it runs. New opener flag `BTOPF_WEAK` in `boingtooth.device` (P7 §15): such an opener never starts the stack and does not keep it running. |
| X13 | Defaults confirmed | (User's answers, 2026-12-10.) Inbox `SYS:BTInbox`; `ACCEPT=TRUSTED`; the installer proposes starting `BTObex SERVE` at boot (default yes). |
| X14 | Scope (user's decision, 2026-12-10) | **OPP only** (receive and send). FTP (server and client) is designed in P8 Appendix A, for a possible later cycle. Reason: public BTstack has no OPP/FTP profile code (its README lists OPP and MAP, but the sources are not in the public repository), so the profile logic is ours; FTP is most of it, OPP covers what phones and Windows use. The device reserves FTP's numbers without implementing them: profile bit 8 and RFCOMM channel 4 stay unused, `BTCMD_RFCSERVICE` accepts only the OPP channel. |
| X15 | Settings in the preferences (user's decision, 2026-12-10) | Everything the user sets or starts by hand is in **`SYS:Prefs/BoingTooth`**: a *File exchange...* window (inbox, who may send, maximum size, AppIcon, progress windows, receiving on/off). Sending is not in the preferences (user's decision, same day). `C:BTObex` stays as the resident process (`SERVE`: receiving, Workbench menu, AppIcon, progress and accept requesters) and keeps the Shell commands; `BTObex SETTINGS`, the AppIcon double-click and the menu item open the preferences at that window. Details: P7 §16, P8 §20. |
| X16 | Workbench (user's decision, 2026-12-22) | The AppIcon is **off by default**. The two menu items are always there while `SERVE` runs, in a **"Bluetooth"** menu where Workbench allows it (`workbench.library` 45 or newer), else in Tools. Details: P8 §11.4. |
