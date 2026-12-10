# P8 — File exchange (`C:BTObex`, OBEX Object Push)

Status: F2' design (second cycle). **Scope: OPP only (X14).** FTP was designed too and is kept in
Appendix A for a later cycle; it is not implemented now. Decisions X0–X14: [../STUDY-FILES.md](../STUDY-FILES.md),
approved 2026-12-10. Contract: [../DESIGN.md](../DESIGN.md) and
[INTEGRATION.md](INTEGRATION.md) §7, which is binding over this file. Device side:
[P5-serial.md](P5-serial.md) §16.

Owner of `obex/`. Function prefix `obx_`. BTstack references are to `third_party/btstack/src/` at
the pinned commit `808474196`, never modified.

---

## 1. Scope

`C:BTObex` is a separate program, like `btserial.device`: it uses only the public API of
`boingtooth.device` and never runs on the BT task. It does:

- **OPP server**: receives objects pushed by phones and PCs into the inbox (accept policy, names,
  dates, `.part` files).
- **OPP client**: pushes files to a device (Shell, AppIcon, Tools menu).
- **Workbench**: AppIcon, two Tools-menu items, accept requester, progress windows, device
  chooser, settings window.

Not included: FTP server and client (X14, Appendix A); (X9) GOEP 2.0/L2CAP/SRM, OBEX authentication, PBAP, MAP, BIP, IrMC, business-card
pull/exchange, more than one incoming session per service.

## 2. Files

| File | Contents |
|---|---|
| `obex/obex.h` | the package's internal interface: every structure, constant and prototype below |
| `obex/btstack_config.h` | BTstack configuration for the OBEX files (§13) |
| `obex/obx_main.c` | `app_main`, argument parsing, Shell commands, return codes, single-instance messages |
| `obex/obx_dev.c` | openers, request pool, claims, listeners, state watch, paired-device list |
| `obex/obx_loop.c` | the event loop shared by `SERVE` and the Shell commands, timers |
| `obex/obx_session.c` | OBEX session engine over one RFCOMM handle: packet in/out, parser glue, timeouts, abort |
| `obex/obx_opp.c` | OPP server and client |
| `obex/obx_names.c` | UTF-16 ↔ Latin-1, name sanitising, MIME types, ISO 8601 ↔ `DateStamp` |
| `obex/obx_fs.c` | inbox, `.part` files, unique names, free space |
| `obex/obx_ui.c` | accept requester, progress windows, device chooser, error requesters |
| `obex/obx_wb.c` | AppIcon, AppMenuItems, AppMessages, send queue |
| `obex/obx_prefs.c` | `BTObex.prefs` load/save, settings window |
| `obex/sources.cmake` | `OBX_SOURCES`, `OBX_BTSTACK_SOURCES`, `OBX_INCLUDE_DIRS` |
| `obex/BTObex.info` | tool icon, also the AppIcon image |

## 3. Run-time model

- One process. `SERVE` runs until `BTObex STOP`, Ctrl-C or a fatal error. Shell commands run the
  same engine for one job and exit.
- **No blocking waits** except short synchronous device commands (`DoIO` of `RFCSERVICE`,
  `LISTPAIRED`, `GETINFO`: answered by the BT task at once) and file I/O in 8 KB pieces.
- Stack 16 KB (`SERVE` checks `pr_Task.tc_SPUpper - tc_SPLower` and prints a warning below
  12 KB; the Shell's `Stack` default of 4 KB is not enough: the installer's `Run` line sets
  `Stack 16384`).
- Memory per session: 16 KB output packet + 4 KB read buffer + 8 KB file buffer + 512 bytes of
  header buffers ≈ 29 KB; at most 2 sessions (one incoming, one outgoing) ≈ 58 KB.
- Libraries: `dos` 37, `utility` 37 (startup), `intuition` 37, `gadtools` 37, `graphics` 37,
  `workbench` 37 and `icon` 37 (AppIcon; optional: without them no Workbench integration), `asl`
  37 (settings window only), `locale` 38 (optional: GMT offset for `Z` times).

## 4. Device usage (`obx_dev.c`)

### 4.1 Opener

`SERVE` must neither start the stack nor keep it running (X12): a plain `BoingTooth STOP` stops
Bluetooth even while `SERVE` runs. It uses **one weak opener** (`BTOPF_WEAK`, P7 §15) for its
whole life:

- `btc_open(BTOPF_WEAK, &err)` at start; it never starts the stack.
- **Running** (`bi_RunState == BTRUN_RUNNING` and `bi_CtrlState == BTCTRL_WORKING`): claim, post
  listeners, keep a `BTCMD_WAITEVENT` (`BTEVM_STATE`) pending.
- `BTEV_STATE` with `CtrlState` leaving `WORKING` (power off, recovery): end the sessions
  (`OBX_END_STOPPED`), keep the opener, re-claim on the next `WORKING` (claims are idempotent,
  P5 §16.3).
- A request ending with `BTIOERR_STOPPED`, or `BTEV_STATE` with `STOPPING`/`STOPPED`/`FAILED`:
  end every session, drop the claims (the stack forgot them), and **poll `BTCMD_GETINFO` (quick)
  every 2 s** until the stack runs again; then as *Running*. Message on the console: "Bluetooth
  stopped" / "Bluetooth running again".
- Shell commands (`SEND`) use a normal opener (`btc_open(0)`): they start the stack
  if needed, like every other client, and close it at the end.

### 4.2 Requests

```c
struct ObxReq {                    /* CreateIORequest(port, sizeof(struct ObxReq)) */
    struct IOBTReq io;
    UBYTE  kind;                   /* OBX_RQ_* */
    UBYTE  busy;                   /* sent, not yet replied */
    UWORD  pad;
    APTR   owner;                  /* struct ObxSession *, struct ObxListen *, ... */
};
#define OBX_RQ_EVENT   1           /* WAITEVENT (BTEVM_STATE) */
#define OBX_RQ_LISTEN  2           /* RFCOPEN listen */
#define OBX_RQ_OPEN    3           /* RFCOPEN connect */
#define OBX_RQ_READ    4
#define OBX_RQ_WRITE   5
#define OBX_RQ_CLOSE   6           /* RFCCLOSE */
#define OBX_RQ_SYNC    7           /* DoIO commands */
```

- All requests share **one reply port** (`obx_g.devport`); clones copy `io_Device`
  and `io_Unit` from the opener's base request (the same as `btc_clone()`, done here so that the
  reply port and size are ours; `tools/btclient.c` is not changed).
- `struct ObxReq *obx_req_new(struct IOBTReq *base, UBYTE kind, APTR owner)`,
  `void obx_req_free(struct ObxReq *)` (aborts and waits if busy),
  `void obx_req_send(struct ObxReq *)` (`SendIO`, `busy = 1`),
  `BYTE obx_req_do(struct ObxReq *, UWORD cmd, APTR data, ULONG len)` (sync),
  `void obx_dev_dispatch(void)` (event loop: `GetMsg` on the port, `busy = 0`, calls the owner's
  handler by `kind`).

### 4.3 Functions

| Function | Behaviour |
|---|---|
| `BOOL obx_dev_init(BOOL serve)` | creates the port; opens the device: `serve` → `BTOPF_WEAK` (§4.1), else a normal opener; `serve` also posts `WAITEVENT` (8-event buffer) when the stack runs |
| `void obx_dev_exit(void)` | ends everything, aborts and waits for every request, closes the opener, deletes the port |
| `void obx_dev_state(UBYTE run, UBYTE ctrl)` | §4.1 transitions, from `BTEV_STATE` or from the `GETINFO` poll |
| `void obx_dev_poll(APTR)` | timer callback while stopped: `GETINFO`, then `obx_dev_state` |
| `BTErr obx_dev_claim(BOOL on)` | `BTCMD_RFCSERVICE` with `BTRFC_SERVER_OPP` (sync); logs `BTERR_INUSE` as "another program receives files" |
| `void obx_dev_apply_prefs(void)` | claims/releases OPP (`ACCEPT != NEVER`) and posts/withdraws the listener to match; called after load and after *Use/Save* |
| `void obx_listen_post(void)` | `RFCOPEN` with `BTRFCF_LISTEN | BTRFCF_SERVER | BTRFCF_ANYADDR`, `ro_Channel = BTRFC_SERVER_OPP`, `ro_RxBufSize = 32768`, `ro_Timeout = 0` |
| `void obx_listen_done(struct ObxReq *)` | success → `obx_session_new(OBX_ROLE_SERVER, handle, addr)`; **no new listener until that session ends** (X9); `BTERR_ABORTED`/`STOPPED` → nothing; other errors → log, re-post after 2 s |
| `BTErr obx_dev_connect(const UBYTE addr[6], struct ObxSession *s)` | `RFCOPEN` connect, `ro_Uuid16 = 0x1105`, `ro_Channel = 0`, `ro_RxBufSize = 32768`, `ro_Timeout = 30000` |
| `LONG obx_dev_paired(struct BTDeviceInfo **out)` | `LISTPAIRED` (`BTLISTF_PAIRED`) into an allocated array (grows from 16 entries), returns the count or −1 |
| `BOOL obx_dev_trusted(const UBYTE addr[6], char *name, ULONG len)` | looks the address up in a fresh `LISTPAIRED`: `BTDF_TRUSTED`; fills the display name (alias, else name, else the address) |
| `BOOL obx_dev_resolve(const char *to, UBYTE addr[6], char *name, ULONG len)` | `TO`: address (`btc_straddr`), else case-insensitive prefix of alias or name among paired devices; ambiguous prefix → FALSE with "ambiguous" message listing the matches |

## 5. Event loop (`obx_loop.c`)

```c
ULONG obx_loop_run(ULONG extra_sigs, BOOL (*idle)(void));
```

`Wait()` on: `devport`, the public port (`SERVE`), AppMessage port, IDCMP port of the windows
(one shared `UserPort`, windows opened with `IDCMP` 0 then `ModifyIDCMP`), the requester's
signals, the timer port, `SIGBREAKF_CTRL_C`. After each wake-up: dispatch device replies, then
public-port messages, AppMessages, IntuiMessages, requester, timers. `idle()` decides whether to
go on (Shell commands return FALSE when their job is finished).

Timers: one `timer.device` `UNIT_VBLANK` request, a list of `struct ObxTimer { struct MinNode;
ULONG due_ticks; void (*fn)(APTR); APTR arg; }` sorted by due time; `obx_timer_set(t, ms)`,
`obx_timer_stop(t)`. Granularity 1/50 s is enough (timeouts in seconds, progress updates).

## 6. OBEX session engine (`obx_session.c`)

### 6.1 Structure

```c
struct ObxSession {
    struct MinNode node;
    UBYTE   role;                  /* OBX_ROLE_SERVER / OBX_ROLE_CLIENT */
    UBYTE   state;                 /* OBX_SS_* */
    UBYTE   end_reason;            /* OBX_END_* */
    UWORD   handle;                /* RFCOMM handle */
    UBYTE   addr[6];
    char    peer[64];              /* display name, Latin-1 */
    UWORD   peer_max;              /* peer's max OBEX packet (>= 255) */
    UWORD   pad;
    obex_parser_t parser;
    UBYTE   req_opcode;            /* request being parsed (server) / sent (client) */
    UBYTE   final;                 /* final bit of the request being parsed */
    UBYTE   resp_code;             /* response being parsed (client) */
    UBYTE   held;                  /* server: response delayed (accept requester) */
    struct ObxHeaders hdr;         /* headers of the current packet (6.3) */
    struct ObxReq *rd, *wr, *open, *close;
    UBYTE  *rbuf;                  /* 4096 */
    UBYTE  *obuf;                  /* OBX_MAX_PACKET */
    UWORD   olen;
    struct ObxTimer idle;          /* OBX_IDLE_S */
    struct ObxXfer *xfer;          /* current object transfer, NULL none */
    const struct ObxOps *ops;      /* OPP server or client callbacks */
    APTR    job;                   /* client: the job that owns the session */
};

#define OBX_MAX_PACKET   16384     /* offered in CONNECT; we never send more than min(ours, peer_max) */
#define OBX_IDLE_S       60
#define OBX_OBEX_VERSION 0x10      /* OBEX 1.0, as OPP 1.1 expects */
```

States `OBX_SS_*`: `OPENING` (client RFCOPEN running), `CONNECTING` (client: CONNECT sent),
`IDLE` (connected, no operation), `OP` (operation running), `DISCONNECTING` (DISCONNECT sent),
`CLOSING` (RFCCLOSE sent), `DEAD` (to free).

End reasons `OBX_END_*`: `DONE`, `REMOTE` (remote disconnected), `ABORTED` (user cancel),
`TIMEOUT`, `PROTOCOL` (bad packet), `REFUSED` (CONNECT refused), `STOPPED` (stack stop),
`IOERR` (device error), `NOMEM`.

### 6.2 Data path

- **In:** one `CMD_READ` of 4096 always pending while the state is `IDLE`/`OP`/`CONNECTING`/
  `DISCONNECTING`. Each reply: `obex_parser_process_data(&parser, rbuf, io_Actual)` in a loop
  that handles a packet end in the middle of the buffer (the parser stops at
  `OBEX_PARSER_OBJECT_STATE_COMPLETE`; the remaining bytes start the next packet after re-init).
  `INVALID` or `OVERRUN` → `OBX_END_PROTOCOL`. A read error `BTERR_NOTCONNECTED` →
  `OBX_END_REMOTE`; others → `OBX_END_IOERR`. The idle timer is restarted on every read reply.
- Packet boundaries: the parser reports `COMPLETE` once `packet_size` bytes went through it, so a
  peer sending more than our `OBX_MAX_PACKET` in one packet is only a problem for our memory if
  we buffered it; we never buffer whole packets (headers that matter are copied by size limit,
  Body goes straight to the file), so oversized packets are accepted.
- **Out:** `obx_out_begin(s, code)` (request opcode or response code) builds the 3-byte prefix
  (plus the CONNECT fields) in `obuf`; `obx_out_*` add headers with
  `obex_message_builder_header_add_*`; `obx_out_send(s)` patches the length and sends one
  `CMD_WRITE`. Only one write is in flight; OBEX is strictly request/response, so a second packet
  is never ready before the first is written.

### 6.3 Headers kept per packet (`struct ObxHeaders`)

| Header | Kept as |
|---|---|
| Name (0x01, UTF-16BE) | Latin-1, 256 bytes (`obx_utf16_to_latin1`); `has_name`, `empty_name` (present, length 0) |
| Type (0x42, ASCII) | 64 bytes, NUL-terminated |
| Length (0xC3) | `ULONG`, `has_length` |
| Time (0x44, ISO 8601) / (0xC4, 4-byte) | `struct DateStamp`, `has_time` |
| Target (0x46) | `has_target` only (its presence makes OPP refuse the CONNECT) |
| Connection-ID (0xCB) | `ULONG`, `has_conn_id` (OPP does not use it; a request that has one is answered normally) |
| Body (0x48) / End-of-Body (0x49) | **not stored**: each chunk is passed at once to `ops->body(s, data, len, end)` |
| anything else | ignored |

### 6.4 Server role

1. Session created by `obx_listen_done` → state `IDLE` (the RFCOMM channel is open), parser
   initialised for a request.
2. Every complete request packet → `obx_srv_request(s)`:
   - `CONNECT` (0x80): `peer_max = max(255, info.max_packet_length)`; a CONNECT with a Target header
     (a directed service such as FTP) → *Service Unavailable*; otherwise success + our version,
     flags 0, `OBX_MAX_PACKET`.
   - `DISCONNECT` (0x81): success, then `RFCCLOSE` and end `DONE` (also when the remote closes
     the channel without it).
   - `PUT` (0x02 / 0x82 final), `GET` (0x03 / 0x83): `ops->put(s)` / `ops->get(s)` with the
     headers; they answer through `obx_srv_respond(s, code)` and may set `held` (accept
     requester); while `held`, the next request is not read (the RFCOMM ring and credits back-
     pressure the sender).
   - `ABORT` (0xFF): `ops->abort(s)` (drops the transfer, deletes `.part`), success.
   - Anything else (`SETPATH` included): *Not Implemented* (0xD1).
3. Session end: `ops->end(s, reason)`, free buffers and requests, `obx_listen_post()`.

### 6.5 Client role

1. `obx_session_connect(job, addr)`: state `OPENING`, `obx_dev_connect`.
2. RFCOMM open → send `CONNECT` (version, flags 0, `OBX_MAX_PACKET`, no Target).
   Response success → `peer_max`, state `IDLE`, `ops->connected(s)`. Failure → `OBX_END_REFUSED`.
3. Operations are driven by the job (§7.2) through `obx_cli_request(s, opcode, final)` and
   the response callback `ops->response(s, code)`. After each request the client waits up to
   `OBX_RESPONSE_S` (300 s) for the response instead of `OBX_IDLE_S`: a phone may hold the
   response to the first `PUT` while its user decides whether to accept the file.
4. `obx_session_finish(s)`: `DISCONNECT`, wait for its response (5 s), `RFCCLOSE`.
5. User cancel during an operation: send `ABORT` (wait 5 s for its response), then step 4.

### 6.6 Response codes

| Name (`obex.h`, ours where BTstack has none) | Code | Used for |
|---|---|---|
| `OBEX_RESP_CONTINUE` | 0x90 | more packets of the operation |
| `OBEX_RESP_SUCCESS` | 0xA0 | done |
| `OBEX_RESP_BAD_REQUEST` | 0xC0 | missing Name where required, malformed headers |
| `OBEX_RESP_FORBIDDEN` | 0xC3 | refused by the user or the policy, delete requests |
| `OBEX_RESP_NOT_FOUND` | 0xC4 | default-object GET (business card pull) |
| `OBEX_RESP_ENTITY_TOO_LARGE` | 0xCD | `MAXSIZE` exceeded, not enough free space |
| `OBEX_RESP_NOT_IMPLEMENTED` | 0xD1 | unknown opcode |
| `OBX_RESP_INTERNAL_ERROR` | 0xD0 | file system error other than the above |
| `OBX_RESP_SERVICE_UNAVAILABLE` | 0xD3 | inbox unusable, CONNECT with a Target |

Client side: any code other than 0x90/0xA0 ends the operation; `obx_resp_text(code)` gives the
English text for messages ("refused by the device", "too large", …).

## 7. OPP (`obx_opp.c`)

### 7.1 Server

`struct ObxXfer`: `BPTR fh`, `char path[256]` (final), `char part[264]`,
`ULONG done`, `ULONG total` (0 unknown), `struct DateStamp date`, `UBYTE dir` (in/out),
`UBYTE accepted`, `struct ObxProgress *pw`, `UBYTE *pending` / `UWORD pending_len` (body
received before the accept decision, ≤ 16 KB), `char name[108]` (display).

- `CONNECT` → success. No Who/Target.
- First `PUT` packet of an object (no transfer running):
  1. Name: missing or empty → `contact.vcf` if Type is `text/x-vcard`, `calendar.vcs` for
     `text/x-vcalendar`, else `object.bin`. Sanitised (§9).
  2. Policy (§10 `ACCEPT`): `NEVER` cannot happen (OPP not claimed); `ALL` → accept;
     `TRUSTED` → accept if `obx_dev_trusted(addr)`, else ask; `ASK` → ask.
  3. `MAXSIZE` and free space: if Length is known and exceeds `MAXSIZE` (when non-zero) or the
     inbox volume's free bytes minus 64 KB → *Entity Too Large*, no file, no requester.
  4. Ask: `held = 1`, body chunks of this packet go to `pending`, `obx_ui_ask(s)` opens the
     requester (§11.1). Answer *Accept* → create the file, write `pending`, respond *Continue*
     (or *Success* if the packet was final), open the progress window; *Refuse* or 30 s →
     *Forbidden*, nothing written.
  5. Accept without asking: create the file (`obx_fs_create_in_inbox`), respond as above; no
     progress window unless `PROGRESS=ON` (§10).
- Next `PUT` packets: chunks appended through the 8 KB file buffer; *Continue*; the final `PUT`
  (0x82, End-of-Body) → flush, close, `SetFileDate`, rename `.part` → final, *Success*, log
  line "Received 'name' (n bytes) from peer".
- A `PUT` with no Body and no End-of-Body on OPP (delete request) → *Forbidden*.
- `GET` (default object, business card pull) → *Not Found*.
- `ABORT`, channel loss, idle timeout, write error → close and delete the `.part` file; write
  errors answer *Internal Error* (disk full: *Entity Too Large*).

### 7.2 Client (job `OBX_JOB_SEND`)

```c
struct ObxJob {
    struct MinNode node;
    UBYTE  type;                   /* OBX_JOB_SEND (the only job of this cycle) */
    UBYTE  pad;
    UBYTE  ui;                     /* OBX_UI_SHELL / OBX_UI_WB */
    UBYTE  rc;                     /* RETURN_OK / WARN / ERROR */
    UBYTE  addr[6];
    char   peer[64];
    char **files;                  /* SEND: NULL-terminated, full Amiga paths */
    ULONG  index;                  /* next file */
    ULONG  refused, failed, sent;
};
```

Per file: open (`MODE_OLDFILE`; a directory → skipped with a message, rc 5), `Examine` for size
and date, `PUT` with Name (file part, Latin-1 → UTF-16), Type (§9.4), Length, Time (ISO 8601 local,
no `Z`), and as much Body as fits `min(OBX_MAX_PACKET, peer_max)`; then `PUT` packets with Body
on *Continue*, the last one final with End-of-Body. Response not *Continue*/*Success* → the file
is counted as refused (`Forbidden`, `Not Acceptable`, `Unsupported Media Type`, `Entity Too
Large`) or failed (others), and the job goes on with the next file over the same session. Channel
loss → the remaining files fail.

All files of one job use one OBEX session. Return code: 0 all sent, 5 any refused or skipped, 10
any failed or no connection.

## 8. FTP

Not in this cycle (X14). The complete FTP design is kept in Appendix A.

## 9. Names, character sets, dates (`obx_names.c`)

### 9.1 Conversions

- `UWORD obx_utf16_to_latin1(const UBYTE *be, UWORD bytes, char *out, UWORD size)`: code points
  0x0000–0x00FF kept, surrogate pairs and others → `_`; stops at the UTF-16 NUL.
- `UWORD obx_latin1_to_utf16(const char *in, UBYTE *out, UWORD size)`: adds the terminating NUL
  (OBEX Name headers are NUL-terminated UTF-16).
- Latin-1 only: AmigaOS 3.x uses ISO-8859-1; other code pages are not handled.

### 9.2 Sanitising (incoming names)

1. Path part removed (anything up to the last `/` or `\`): phones sometimes send paths.
2. `:` `/` `*` `?` `#` `"` and characters < 0x20 or 0x7F–0x9F → `_`. Leading and trailing spaces
   and dots removed. Empty → the default name of §7.1.
3. Over 107 bytes → shortened keeping the extension (the last `.` and up to 16 characters after
   it).

### 9.3 Creating the file (`obx_fs_create`)

1. **Temporary file:** `BTObex_NNNN.part` in the target folder (`NNNN` = 4 hex digits of a
   counter kept by the process; the next number if that name exists). 16 characters: valid on
   every file system, OFS included.
2. **Final name** chosen at the start: the sanitised name if no object of that name exists, else
   `base_2.ext`, `base_3.ext`, … up to `_99` (then *Internal Error*).
3. **At the end:** `Rename(part, final)`. If it fails with `ERROR_INVALID_COMPONENT_NAME` (OFS/FFS
   30-character limit), the base is shortened so that the name is ≤ 30 characters (extension
   kept, at most 4 characters after the dot) and the uniqueness check of step 2 is repeated. If
   the final name appeared meanwhile (`ERROR_OBJECT_EXISTS`), the next `_n` is used.
4. On any failure the `.part` file is deleted.

### 9.4 MIME types (outgoing Type header, `obx_mime_of(name)`)

`jpg jpeg` image/jpeg, `png` image/png, `gif` image/gif, `bmp` image/bmp, `iff ilbm` image/x-ilbm,
`txt doc` text/plain, `vcf` text/x-vcard, `vcs ics` text/x-vcalendar, `html htm` text/html,
`pdf` application/pdf, `zip` application/zip, `lha lzh` application/x-lha, `mp3`
audio/mpeg, `wav` audio/wav, `mod` audio/x-mod, `mp4` video/mp4; anything else
application/octet-stream. Matching is case-insensitive.

### 9.5 Dates

- ISO 8601 `YYYYMMDDTHHMMSS` (local) or with `Z` (UTC). `Z` is converted with
  `locale.library` `loc_GMTOffset` when available, else taken as local.
- 4-byte Time (0xC4): seconds since 1970-01-01 UTC, same conversion.
- Outgoing: local time without `Z`.
- `DateStamp` ↔ calendar through `utility.library` `Amiga2Date`/`Date2Amiga`.

## 10. Settings (`obx_prefs.c`)

File `ENV:BoingTooth/BTObex.prefs` (read; `ENVARC:` copy on *Save*), one `KEY=VALUE` per line,
`;` comments. *Save* rewrites the whole file from the structure (comments and unknown keys are
not kept).

```c
struct ObxPrefs {
    char  inbox[256];              /* INBOX, default "SYS:BTInbox" */
    UBYTE accept;                  /* ACCEPT: OBX_ACC_TRUSTED (default), ASK, ALL, NEVER */
    UBYTE appicon;                 /* APPICON: 1 (default) */
    UBYTE progress;                /* PROGRESS: 0 = only for asked/started transfers (default), 1 = always */
    ULONG maxsize;                 /* MAXSIZE in bytes, 0 = no limit (default) */
    char  logfile[256];            /* LOGFILE, default "" = none */
};
```

- `void obx_prefs_defaults(struct ObxPrefs *)`, `BOOL obx_prefs_load(struct ObxPrefs *)` (missing
  file = defaults; bad values = default for that key and a warning on the console),
  `BOOL obx_prefs_save(const struct ObxPrefs *, BOOL envarc)`.
- `SERVE INBOX=dir` overrides the setting for that run only.
- **Settings window** (`obx_prefs_window(void)`, GadTools, font-sensitive layout like the
  preferences program): *Inbox* (string + *Choose…* ASL drawer requester), *Accept files from*
  (cycle: trusted devices without asking / always ask / everyone without asking / nobody),
  *Maximum size (KB)* (integer, 0 = no limit), *AppIcon on Workbench* (checkbox),
  *Progress for every transfer* (checkbox), buttons *Save*, *Use*, *Cancel*. *Save/Use* write the
  file(s) and, in `SERVE`, apply at once (`obx_dev_apply_prefs`, AppIcon on/off); started
  standalone, the window only writes the files and tells a running server to reload
  (`OBX_MSG_RELOAD`).

## 11. User interface (`obx_ui.c`, `obx_wb.c`)

### 11.1 Accept requester

`BuildEasyRequest(NULL, &es, IDCMP_NONE, …)` on the default public screen, polled with
`SysReqHandler(req, NULL, FALSE)` from the event loop (its window's UserPort signal is in the
wait mask):

```
Title:   Bluetooth file exchange
Body:    %s wants to send you
         '%s' (%s).
Gadgets: Accept|Refuse
```

Size as "2.4 MB", "830 KB", "512 bytes", or "unknown size". One requester at a time; a second
incoming object cannot need one (one OPP session at a time). Timeout 30 s
(`obx_timer`) → `FreeSysRequest`, refuse. If the requester cannot open (no screen): refuse.

### 11.2 Progress window

`struct ObxProgress`: a small GadTools window (title "Receiving" / "Sending"), texts *File*,
*Device*, a bar drawn with `RectFill` (pens from `DrawInfo`), "1.2 MB of 2.4 MB", button *Cancel*.
Updated at most every 0.25 s and at the end; closes 1 s after success, stays open with the error
text after a failure until *Close*. *Cancel*: receiving → respond *Forbidden* to the next `PUT`
(OPP) and end the session; sending → `ABORT` (§6.5). `void obx_progress_open/update/done/close`.

### 11.3 Device chooser (Workbench sends)

GadTools window: ListView of paired classic devices (display name, address; devices whose
`bd_Profiles` has `BTPROF_OPP` first), string gadget *Address* (filled by the selection, may be
typed), buttons *Send* and *Cancel*. Double-click = *Send*.

### 11.4 Workbench integration (`obx_wb.c`, `SERVE` only, `APPICON=ON`, Workbench running)

- **AppIcon** "Bluetooth" (`AddAppIconA`, image from `GetDiskObject("PROGDIR:BTObex")`, else
  `GetDefDiskObject(WBTOOL)`): files dropped → device chooser → `OBX_JOB_SEND` (OPP). Double-click
  → settings window. Drawers in the drop are skipped (only files: X9).
- **Tools menu** (`AddAppMenuItemA`): "Send to Bluetooth device…" (the selected icons, same as a
  drop) and "Bluetooth file exchange…" (settings).
- **Send queue:** jobs from Workbench run one after the other on one outgoing session at a time;
  the queue holds up to 8 jobs (more → requester "busy, try again later").
- `obx_wb_init(void)`, `obx_wb_exit(void)`, `obx_wb_message(struct AppMessage *)`,
  `obx_wb_refresh(void)` (AppIcon on/off after a settings change).

### 11.5 Messages and log

- Shell commands: progress on one line (`\r` updates, every 0.5 s) unless `QUIET`; errors as
  `BTObex: <text>` on `Output()`; device errors with `btc_errtext`.
- `SERVE`: one line per finished transfer and per error to `Output()` when it is not `NIL:`, and
  appended to `LOGFILE` when set (`[2026-12-10 15:30:02] Received 'x.jpg' (2457600 bytes) from
  Pixel 7`). Error requesters only for transfers started from Workbench.

## 12. Commands (`obx_main.c`)

`ReadArgs` template:

```
SERVE/S,STOP/S,SEND/S,SETTINGS/S,TO/K,INBOX/K,QUIET/S,FILES/M
```

Exactly one action switch (else usage, rc 20). Checks: `SEND` needs `TO` and `FILES`; `FILES` patterns are expanded with
`MatchFirst`/`MatchNext` (directories skipped with a note).

- **Single instance:** public port `"BTObex"` (`FindPort` under `Forbid`). `SERVE` with a port
  present → "already running", rc 5. `STOP` → `PutMsg` of `OBX_MSG_QUIT` and wait for the reply
  (10 s), or "not running", rc 5. `SETTINGS` → `OBX_MSG_SETTINGS` to the server if present (it
  opens its window), else the window in this process.
- **Return codes:** 0 OK; 5 nothing to do / refused / skipped / not running; 10 failure
  (connection, device, file); 20 bad arguments. Ctrl-C ends a Shell command with rc 10 after an
  `ABORT`.
- `app_main(struct WBStartup *wb)`: started from Workbench (double-click on `C:BTObex`) =
  `SETTINGS`.

## 13. Build (`obex/sources.cmake`, `obex/btstack_config.h`)

```cmake
set(OBX_SOURCES
    ${CMAKE_CURRENT_LIST_DIR}/obx_main.c  ${CMAKE_CURRENT_LIST_DIR}/obx_dev.c
    ${CMAKE_CURRENT_LIST_DIR}/obx_loop.c  ${CMAKE_CURRENT_LIST_DIR}/obx_session.c
    ${CMAKE_CURRENT_LIST_DIR}/obx_opp.c   ${CMAKE_CURRENT_LIST_DIR}/obx_names.c
    ${CMAKE_CURRENT_LIST_DIR}/obx_fs.c    ${CMAKE_CURRENT_LIST_DIR}/obx_ui.c
    ${CMAKE_CURRENT_LIST_DIR}/obx_wb.c    ${CMAKE_CURRENT_LIST_DIR}/obx_prefs.c)
set(OBX_BTSTACK_SOURCES               # compiled, never modified
    ${BTSTACK_DIR}/src/classic/obex_parser.c
    ${BTSTACK_DIR}/src/classic/obex_message_builder.c
    ${BTSTACK_DIR}/src/btstack_util.c)
set(OBX_INCLUDE_DIRS                  # obex/ first: its btstack_config.h wins
    ${CMAKE_CURRENT_LIST_DIR} ${CMAKE_CURRENT_LIST_DIR}/../tools
    ${CMAKE_CURRENT_LIST_DIR}/../src/common ${CMAKE_CURRENT_LIST_DIR}/../include
    ${BTSTACK_DIR}/src)
```

`obex/btstack_config.h`: includes `../src/port/btstack_config.h`, then undefines `ENABLE_LOG_*`,
`ENABLE_PRINTF_HEXDUMP`, `HAVE_ASSERT`, and defines `btstack_assert(x)` as a no-op-with-flag
(`obx_g.assert_hits++`), as `ahi/btstack_config.h` does. No BTstack run loop or memory pools are
linked.

CMake target (in `CMakeLists.txt`, P7, INTEGRATION §7.2): `add_executable(bt_obex
tools/entry.S tools/startup.c tools/btclient.c ${OBX_SOURCES} ${OBX_BTSTACK_SOURCES})`, the usual
`bt_options`, `BT_WARN` (BTstack files with the same flags `boingtooth.device` uses for them),
`btcommon amiga gcc`, output `C/BTObex`, version string "BTObex".

## 14. Installer and documentation (P7 files, INTEGRATION §7.2)

- Installer: copy `C:BTObex` and `C:BTObex.info`; ask for the inbox (default `SYS:BTInbox`,
  created); write `ENVARC:BoingTooth/BTObex.prefs` with `INBOX=` if the file does not exist; ask
  "Start file exchange at boot?" (default yes) → add after the `BoingTooth START` line in
  `S:User-Startup`, in the same BoingTooth block the installer already manages:
  `Run >NIL: Stack 16384 +` and `C:BTObex SERVE` on the next line (the `+` continues the
  `Run`, so the larger stack applies only to the new process, never to the boot shell).
- README: "File exchange" section (send, receive, settings; `SERVE` follows `BoingTooth
  STOP`/`START` by itself), the non-commercial note covering `BTObex`.

## 15. BTstack APIs used

| File (`src/`) | Functions / definitions |
|---|---|
| `classic/obex_parser.h` | `obex_parser_init_for_request`, `obex_parser_init_for_response`, `obex_parser_process_data`, `obex_parser_get_operation_info`, `obex_parser_header_store` |
| `classic/obex_message_builder.h` | `obex_message_builder_request_create_connect/disconnect/put/abort`, `…_response_create_connect`, `…_response_update_code`, `…_header_add_name/type/length/variable/body/end_of_body`, `…_get_message_length` |
| `classic/obex.h` | opcodes, header IDs, `OBEX_RESP_*` |
| `btstack_util.h` | `big_endian_read_16/32`, `big_endian_store_16/32` |

Not used: `goep_client`, `goep_server`, `pbap_*`, `obex_srm_*`, anything that needs the run loop.

## 16. Error handling summary

| Situation | Effect |
|---|---|
| Device not present / API < 2 (`btc_open` refuses) | "boingtooth.device 2 or newer needed": `SERVE` rc 20, Shell commands rc 10 |
| Stack stopped (`SERVE`) | sessions ended with `STOPPED`; polls every 2 s; re-claims when running again; never keeps the stack up |
| `RFCSERVICE` → `BTERR_INUSE` | "another program receives files": receiving off, sending still works |
| Inbox missing at `SERVE` | `CreateDir` once; failure → OPP answers *Service Unavailable*, one requester |
| Disk full during receive | *Entity Too Large*, `.part` deleted, logged |
| Remote refuses a file | counted, next file, rc 5 |
| Protocol error | session ends, logged with opcode and position |
| Out of memory | the session ends (`NOMEM`); the server keeps listening |

## 17. F5 test points (TESTPLAN test 12)

Listed in [../TESTPLAN.md](../TESTPLAN.md) test 12; this package adds:

1. `.part` never left behind after cancel, abort, link loss (walk away), disk full.
2. Names: accented UTF-8, 60 characters on FFS (shortened), existing name (`_2`), vCard
   without name, a name with `:` and `/`.
3. `ACCEPT` four values; requester timeout 30 s; `MAXSIZE`.
4. A CONNECT with a Target (e.g. an FTP client) is refused with *Service Unavailable*.
5. `SERVE` across a plain `BoingTooth STOP` / `START` (the stack really stops), and across
   `BTCMD_POWER` off/on.
6. Workbench: drop of 3 files and a drawer, Tools menu with selected icons, queue of 2 jobs.
7. Memory: `Avail` before and after 20 transfers with `SERVE` running (no growth).

## 18. Requirements on other packages

| Package | Requirement | Where resolved |
|---|---|---|
| P5 | server channels 3/4, claims, listener by channel, per-service profile reports | P5 §16 |
| P7 | header additions, API version 2, weak openers (`BTOPF_WEAK`), devwin names, CMake target, installer, README | INTEGRATION §7, P7 §15 |
| P3 | `CORE_RFCOMM_CHANNEL_OPP` | INTEGRATION §7.2 |

## 19. Points closed in F2' (STUDY-FILES §10)

1. SDP record bytes: P5 §16.4.
2. No `Who` header on OPP `CONNECT`.
3. Inbox missing: §16 above.
4. Character set: Latin-1 only (§9.1).
5. Stack 16 KB, memory per session ≈ 29 KB (§3).

## 20. Changes by X15: settings and sending in the preferences

Approved 2026-12-10 ([../STUDY-FILES.md](../STUDY-FILES.md), X15; preferences side:
[P7-device-tools.md](P7-device-tools.md) §16). Binding over §2, §10, §11 and §12 where they differ.

- **Files:** `obex/obx_prefs.c` is removed. The settings file code moves to the shared
  `tools/obxprefs.c` (`obp_*`, P7 §16.2), the settings window to `prefs/obxwin.c`.
  `obex/sources.cmake` lists `../tools/obxprefs.c` instead of `obx_prefs.c`.
- **`obex.h`:** `struct ObxPrefs`, `OBX_ACC_*`, `struct ObxMsg`, `OBX_MSG_*`, `OBX_PORT_NAME`,
  `OBX_PREFS_ENV`, `OBX_PREFS_ENVARC` and `OBX_INBOX_DEFAULT` come from `tools/obxprefs.h`
  (included by `obex.h`); `OBX_MSG_SETTINGS` and the `obx_prefs_*` prototypes go;
  `obx_g.prefs_win` goes. New: `void obx_settings_reload(void)` (obx_main.c).
- **Settings in BTObex** are read only: `obp_load(&obx_g.prefs, FALSE, bad)` at start (`bad`
  prints the §10 warning) and on `OBX_MSG_RELOAD` through `obx_settings_reload()`: load, reopen
  `LOGFILE` if it changed, `obx_fs_check_inbox()`, `obx_dev_apply_prefs()`, `obx_wb_refresh()`.
  `SERVE INBOX=` still overrides the inbox for the run.
- **Opening the settings:** `BTObex SETTINGS`, a Workbench start of `C:BTObex`, the AppIcon
  double-click and the Tools menu item "Bluetooth file exchange..." call `obp_prefs_open()`
  (P7 §16.2). `SETTINGS` needs no server and returns 0 (10 if the preferences cannot be started).
- **`OBX_MSG_SEND`** (`obx_pub_message`): copies `files` (and the address and name) into a new
  `OBX_UI_WB` job and queues it with `obx_wb_queue()`; result `OBX_R_STOPPED` when
  `!obx_g.running`, `OBX_R_BUSY` when the queue is full, `OBX_R_NOMEM`; replied at once. The
  queue, progress windows and error requesters work without `workbench.library`
  (`obx_wb_queue` does not need the AppIcon).
- **`OBX_MSG_QUIT`** and **`OBX_MSG_RELOAD`** unchanged; `STOP` uses `obp_server_cmd()`.

---

## Appendix A — FTP (designed, deferred by X14, not implemented)

This appendix keeps the FTP design made before X14, so that a later cycle can start from it. It
is **not** part of this cycle and nothing here is implemented. A later FTP cycle would also bring
back, beyond the text below:

- device side (P5): RFCOMM channel 4 service, profile `"FTP"` with `BTPROF_FTP` (bit 8), SDP
  record (FTP UUID 0x1106, version 0x0102, name "BoingTooth File Transfer"), `BTRFC_SERVER_FTP`
  4 accepted by `BTCMD_RFCSERVICE`; the P5 §16 service list gets an FTP entry;
- `C:BTObex`: files `obx_ftp.c` and `obx_xml.c`; `struct ObxSession` fields `service` and
  `conn_id`; Target/Who/Connection-ID handling in the session engine; `SETPATH`; response
  *Conflict* (0xC9); UTF-8 ↔ Latin-1 conversions; the FTP `PUT` rule "replace the existing
  name"; settings `FTP=OFF|READ|WRITE` (default `OFF`) and `FTPROOT=` (default the inbox) with
  their gadgets; commands `LIST`, `GET`, `DELETE`, `MAKEDIR` and the `FTP`, `DIR`, `NAME`, `AS`
  arguments; `struct ObxJob` fields `remote_dir`, `name`, `as`;
- tests: TESTPLAN test 12 FTP steps (server from Linux, client against `obexd`, root jail).

### A.1 Server

- **Who may connect:** `CONNECT` with Target = FTP UUID
  `F9EC7BC4-953C-11D2-984E-525400DC9E09`, from a device for which `obx_dev_trusted()` is TRUE
  (X6). Otherwise *Forbidden* and the session ends after the response. `FTP=OFF` never gets here
  (not claimed).
- **Connection:** response carries `Connection-ID` (a counter, never 0) and `Who` = the UUID.
- **Current folder:** `struct ObxFtpPath { UBYTE depth; char comp[16][108]; }` relative to
  `FTPROOT`; the lock is never kept across requests: every operation builds
  `FTPROOT/comp/.../name` and locks it fresh. Depth is limited to 16.
- **Name checks** (`obx_fs_name_ok`): reject empty, `.`, `..`, names with `/`, `:`, control
  characters, or longer than 107 bytes after conversion → *Forbidden* / *Bad Request*.
- `SETPATH` (flags bit 0 *backup*, bit 1 *don't create*):
  - backup: depth 0 → *Not Found*; else depth − 1 (a Name with backup then descends into it).
  - no Name or empty Name, no backup: back to the root.
  - Name: existing folder → enter; missing and bit 1 clear and `FTP=WRITE` → `CreateDir`, enter;
    missing otherwise → *Not Found*; a file → *Not Found*; depth 16 → *Forbidden*.
- `GET` with Type `x-obex/folder-listing` (Name empty or absent = current folder; a Name =
  that subfolder): listing generated into a temporary memory buffer (§A.3, growing in 4 KB steps,
  cap 256 KB → *Internal Error* beyond), then sent like a file body (*Continue* + Body packets,
  last *Success* + End-of-Body, Length header in the first response).
- `GET` with a Name: file below the current folder → Length, Time, Type, then the body in
  packets (file read in 8 KB pieces). Folder → *Forbidden*; missing → *Not Found*.
- `PUT` with Body (`FTP=WRITE` only, else *Forbidden*): like OPP receive (§7.1) into the current
  folder, **no requester** (trusted device, explicit setting); an existing name is **replaced**
  (FTP semantics: the client asked for that name); `.part` file, then the old file is deleted
  and the `.part` renamed (§9.3).
- `PUT` without Body/End-of-Body = delete (`FTP=WRITE` only): file → `DeleteFile`; empty folder →
  `DeleteFile`; non-empty folder → *Conflict*; missing → *Not Found*.
- Every change is logged ("FTP: peer deleted 'x'").

### A.2 Client (jobs `LIST`, `GET`, `SEND FTP`, `DELETE`, `MKDIR`)

- After `CONNECT`, `remote_dir` is entered component by component with `SETPATH` (flags 0x02,
  *don't create*); any failure → error "remote folder not found", rc 10.
- `LIST`: `GET` Type `x-obex/folder-listing`, body collected in memory (cap 256 KB), parsed by
  `obx_xml_scan` and printed: `<dir>` or size, date `YYYY-MM-DD HH:MM`, name.
- `GET`: `GET` with Name, body written to `AS` (default: the name in the current directory),
  `.part` + rename, date from Time.
- `SEND FTP`: as OPP push (§7.2) but over the FTP session in `remote_dir`; the remote replaces
  existing files.
- `DELETE`: `PUT` final with Name only. `MKDIR`: `SETPATH` flags 0 with Name (creates and enters),
  then `SETPATH` backup.

### A.3 Folder listing (`obx_xml.c`)

Writer (`obx_xml_begin`, `obx_xml_entry`, `obx_xml_end`), UTF-8 output, attribute values escaped
(`& < > " '`):

```xml
<?xml version="1.0"?>
<!DOCTYPE folder-listing SYSTEM "obex-folder-listing.dtd">
<folder-listing version="1.0">
<parent-folder/>
<folder name="Pictures" modified="20261210T153000"/>
<file name="readme.txt" size="1234" modified="20261209T101500"/>
</folder-listing>
```

`<parent-folder/>` only below the root. Entries from `Examine`/`ExNext` of the folder, folders
first, both in directory order. `user-perm` attributes are not written.

Scanner (`obx_xml_scan(buf, len, cb, user)`): finds `<folder` and `<file` tags, reads the
attributes `name`, `size`, `modified` (both quote kinds), decodes the five entities and numeric
`&#n;`, converts UTF-8 → Latin-1; everything else is skipped. No DTD, no nesting beyond that.
