# P5 — Serial (`src/serial/`, `btserial/`, prefix `ser_`)

Package P5 of [DESIGN.md](../DESIGN.md): the RFCOMM/SPP side of `boingtooth.device` and the separate
`btserial.device`. BTstack references are to the pinned commit `808474196`; paths are relative to
`third_party/btstack/src/`.

---

## 1. Scope and overview

P5 delivers two things:

1. **`src/serial/`, linked into `boingtooth.device`, running only on the BT task.**
   Glue between BTstack RFCOMM and the public device API:
   - an SPP server (one RFCOMM server channel, SDP record handed to P3 through
     `core_register_profile`), with an incoming-connection policy;
   - outgoing connections (SDP query for the RFCOMM server channel, then RFCOMM connect);
   - per-channel receive ring, explicit RFCOMM credit management, transmit straight from the
     client's write buffers using `RFCOMM_EVENT_CAN_SEND_NOW`;
   - modem status (MSC), remote line status (RLS) and port configuration (RPN) in both
     directions;
   - device-command handlers for `BTCMD_RFCOPEN`, `BTCMD_RFCCLOSE`, `BTCMD_RFCSETPARAMS`,
     `BTCMD_RFCSERVICE`, `CMD_READ`, `CMD_WRITE` through `ser_dev_handlers[]`;
   - the events `BTEV_RFC_STATE` and `BTEV_RFC_INCOMING`;
   - the OBEX Object Push server channel for `C:BTObex` (§16).
2. **`btserial/`, the separate `btserial.device` in `DEVS:`.** A `serial.device`-compatible
   Exec device (AmigaOS 3.1 `devices/serial.h` semantics). Each unit maps to one remote serial
   port (configured address/channel, a paired device, or "listen"). It uses **only the public
   API of `boingtooth.device`** (opened like any client) and contains no BTstack code.

HFP (P6) uses BTstack RFCOMM directly with its own handlers. The only shared items are the server
channel numbers (`CORE_RFCOMM_CHANNEL_*` in `core.h`) and the BTstack RFCOMM pool sizes.

```
 Amiga program ──serial.device API──> btserial.device (unit process per open unit)
                                           │  IOBTReq: RFCOPEN/RFCCLOSE/RFCSETPARAMS/CMD_READ/CMD_WRITE
                                           v
                       boingtooth.device  BeginIO ──> P7 dispatch (BT task) ──> src/serial (ser_cmd_*)
                                                                                   │
                                     BTstack rfcomm.c / sdp_client_rfcomm.c / spp_server.c
```

---

## 2. Files

### 2.1 `src/serial/` (in `boingtooth.device`)

| File | Job |
|---|---|
| `ser.h` | Interface used by P7. |
| `ser_internal.h` | Private to `src/serial/`: `struct SerChannel`, `struct SerGlobals`, constants, cross-file prototypes. |
| `ser_ring.h` / `ser_ring.c` | Byte ring buffer used by both binaries. No BTstack, no device code; Exec `AllocMem`/`FreeMem` only. Not thread-safe: callers serialise. |
| `ser_channel.c` | Channel table and handles, the single BTstack RFCOMM packet handler, receive path and credits, transmit path, MSC/RLS/RPN, change notification, close/finish, BTstack timers. |
| `ser_spp.c` | SPP server (RFCOMM service registration, SDP record creator, `CoreProfile`), incoming policy and parking, outgoing SDP query and `rfcomm_create_channel_with_initial_credits`. |
| `ser_cmd.c` | Device-command handlers and abort, listener list, request queues, status fill-in. |
| `ser_obex.c` | The Object Push server channel, its claim and its profile (§16). |

### 2.2 `btserial/` (`btserial.device`)

| File | Job |
|---|---|
| `btserial.h` | Private header: `struct SerDevBase`, `struct SerUnit`, `struct SerUnitConf`, constants, prototypes. |
| `ser_dev.c` | ROMTag, `Init`, `Open`, `Close`, `Expunge`, `BeginIO`, `AbortIO`; caller-context fast paths (`SDCMD_QUERY`, `NSCMD_DEVICEQUERY`, satisfiable `CMD_READ`). |
| `ser_unit.c` | Unit process: creation, startup handshake with `Open`, main loop, teardown. |
| `ser_io.c` | Read/write/break queues, receive processing (bit masking, xON/xOFF, EOF mode), transmit scheduling, `serial.device` command semantics executed in the unit process. |
| `ser_link.c` | Link state machine towards `boingtooth.device`: `RFCOPEN`, receive pump, transmit requests, status-wait request, `RFCSETPARAMS`, `RFCCLOSE`, reconnect timer. |
| `ser_conf.c` | Reads `ENV:BoingTooth/btserial.config`; unit defaults; resolves `PAIRED=n` through `BTCMD_LISTPAIRED`. |

`btserial.device` is also built from `src/serial/ser_ring.c`. It is linked with `btcommon` and uses
no C library; no BTstack file is compiled into it.

To keep the two binaries' names apart, the device side uses `ser_chan_*`, `ser_spp_*`, `ser_obex_*`,
`ser_cmd_*`, and btserial `ser_dev_*`, `ser_unit_*`, `ser_link_*`, `ser_io_*`, `ser_conf_*`.

---

## 3. Data structures (device side)

`ser_internal.h`: `struct SerChannel` (one of 8 slots: 7 devices + 1, two ports to one device are
allowed), `struct SerGlobals`, the timeouts and credit constants.

Pending requests are linked through `io_Message.mn_Node` (free while the device holds the
request). All lists are touched only on the BT task: no locking.

---

## 4. Device-side behaviour (`src/serial/`)

### 4.1 Initialisation and shutdown

- `ser_init()` registers the RFCOMM service of channel 1 (`0xffff` lets L2CAP's MTU decide the frame
  size; explicit credits, 1 at first) and the profiles SPP and OPP with P3. `bc_SerialService` off →
  the SPP record is switched off (`core_profile_enable`) and incoming SPP connections are declined;
  `ser_config_changed()` does the same at run time.
- `ser_shutdown()` completes every request with `BTERR_ABORTED`, disconnects and unregisters the
  services. It runs before `port_stop`.

### 4.2 Handles

- 16 bits (`iobt_Handle`): generation in the high byte (1..254), slot + 1 in the low byte, so a valid
  handle is never 0 or `BT_NO_HANDLE`. A stale handle (slot reused) fails the generation check.
- Handles are private to the opener that got them (`BTERR_BADHANDLE` for others).

### 4.3 Channel state machine

```
                 RFCOPEN(connect)                      RFCOPEN(connect, Channel != 0)
 FREE ──alloc──> SDP_WAIT ──sdp ready cb──> SDP_QUERY ──channel found──> CONNECTING
                    │ (cancel: ZOMBIE until cb)  │ not found / error ──> finish(BTERR_NOTFOUND)
                                                                         │ CHANNEL_OPENED ok
 RFCOMM_EVENT_INCOMING_CONNECTION                                        v
 FREE ──alloc, policy accept──> ACCEPTING ──CHANNEL_OPENED ok──────────> OPEN <──┐
      └─policy decline / no slot: rfcomm_decline_connection                 │     │ parked channel
                                                                            │     │ adopted by
                     CHANNEL_OPENED status != 0 / timeout ──> finish(err)   │     │ RFCOPEN(listen)
                                                                            │
   OPEN ── RFCCLOSE ──> DRAINING (writes queued; ≤ 2 s) ──> CLOSING ──CHANNEL_CLOSED──> FREE
   OPEN ── RFCOMM_EVENT_CHANNEL_CLOSED (remote, link loss, power off) ──> CLOSED (owner set)
                                                                     └──> FREE   (parked)
   CLOSED ── RFCCLOSE ──> FREE (immediate)
   OPEN(parked) ── park timeout ──> CLOSING
   any state with a pending BTstack callback and no owner ──> ZOMBIE ──callback──> FREE
```

Notes:

- **Outgoing with `ro_Channel != 0`** skips SDP and goes FREE → CONNECTING.
- **Cancellation** (`AbortIO` of `RFCOPEN`, opener closed, timeout): SDP_WAIT → ZOMBIE (the
  `sdp_reg` stays linked in BTstack; when its callback runs it sees ZOMBIE and frees the slot
  without querying); SDP_QUERY → ZOMBIE (result ignored, slot freed on
  `SDP_EVENT_QUERY_COMPLETE`); CONNECTING/ACCEPTING with a cid → `rfcomm_disconnect(cid)`,
  CLOSING with owner NULL, freed on the final `CHANNEL_OPENED`(fail) or `CHANNEL_CLOSED`.
- **Public states** reported in `rp_State`: SDP_WAIT/SDP_QUERY/CONNECTING/ACCEPTING →
  `BTRFC_STATE_CONNECTING`; OPEN → `BTRFC_STATE_OPEN`; DRAINING/CLOSING →
  `BTRFC_STATE_CLOSING`; CLOSED → `BTRFC_STATE_CLOSED`.

### 4.4 BTstack packet handler (`ser_packet_handler`, `ser_channel.c`)

Registered both as the service handler and as the handler of every outgoing channel, so it gets
all events of P5's channels and nothing of P6's.

| Packet | Action |
|---|---|
| `RFCOMM_DATA_PACKET` | `ser_on_data(ch, packet, size)` (§4.6). Channel found by `channel` (= rfcomm_cid). |
| `RFCOMM_EVENT_INCOMING_CONNECTION` | `ser_spp_on_incoming(packet)` (§4.8). |
| `RFCOMM_EVENT_CHANNEL_OPENED` | Status ≠ 0 → `ser_chan_finish(ch, ser_map_status(status))`. Status 0 → store the frame size; ensure ring ≥ `2 * max_frame` (failure → disconnect, `BTERR_NOMEM`); state OPEN; send `modem_out` if it differs from BTstack's default; grant credits; complete `open_req` with handle, frame size, channel, service name, address; post `BTEV_RFC_STATE` (open). Parked (incoming, no listener): start park timer, post `BTEV_RFC_INCOMING`. |
| `RFCOMM_EVENT_CHANNEL_CLOSED` | `ser_chan_finish(ch, close_reason, else BTERR_NOTCONNECTED)`. |
| `RFCOMM_EVENT_CAN_SEND_NOW` | `can_send_requested = 0`; `ser_chan_send_frame(ch)` (§4.7). |
| `RFCOMM_EVENT_REMOTE_MODEM_STATUS` | `modem_in` = the FC, RTC, RTR, IC, DV bits of the getter; `ser_chan_changed(ch)`. May arrive before `CHANNEL_OPENED` (BTstack emits it for the setup MSC too); stored either way. Do **not** use `packet[1]` (§14 C8). |
| `RFCOMM_EVENT_REMOTE_LINE_STATUS` | overrun, parity and framing bits added to `line_in`; `ser_chan_changed(ch)`. |
| `RFCOMM_EVENT_PORT_CONFIGURATION` | `ser_rpn_to_cfg()` into `peer_cfg`; `ser_chan_changed(ch)`. |

`ser_map_status()`: page and connection timeouts → `BTERR_TIMEOUT`; authentication, missing key and
security refusals → `BTERR_AUTHFAIL`; refused PSM or resources (RFCOMM DM) → `BTERR_REJECTED`; no
memory → `BTERR_NOMEM`; multiplexer stopped → `BTERR_NOTCONNECTED`; anything else → `BTERR_CONNFAIL`.
The raw status is logged.

### 4.5 Finishing a channel (`ser_chan_finish`)

- Removes the timer. Completes `open_req` (if any) with `reason`.
- Pending `CMD_READ`s: those that can be served from the ring are completed with data and
  `0`; the rest complete with `BTERR_NOTCONNECTED`, `io_Actual = 0`.
- Pending `CMD_WRITE`s complete with `BTERR_NOTCONNECTED`, `io_Actual` = bytes sent.
- `waits` complete with status filled in (state CLOSED), `0`.
- `close_req` completes with `0`.
- Posts `BTEV_RFC_STATE` (closed, reason in `be_Status`/`be_Detail`) if the channel had been OPEN.
- Owner present and no `close_req` → state CLOSED (the ring is kept: unread data can still be
  read). Otherwise → `ser_chan_free`.

### 4.6 Receive path and credits

- `ser_on_data(ch, data, len)`:
  1. `if (ch->credits_out) ch->credits_out--` (one credit per non-empty frame, as
     `rfcomm.c:rfcomm_channel_packet_handler_uih`).
  2. If the head `CMD_READ` exists and the ring is empty, copy straight into it
     (`min(len, io_Length - io_Actual)`), complete it (stream semantics, §4.9), continue with
     the next read while data remains.
  3. Rest → `ser_ring_put`. If it does not fit (only possible if the remote ignores credits):
     drop the excess, `line_in |= BTRFC_LS_OVERRUN`, `rfcomm_send_local_line_status(cid,
     LINE_STATUS_OVERRUN_ERROR)` (if BTstack refuses with `ERROR_CODE_COMMAND_DISALLOWED`
     because one is pending, keep it in `line_out_pending` and retry on the next
     `CAN_SEND_NOW`), `ser_chan_changed`.
  4. `rx_bytes += len`; `ser_chan_grant_credits(ch)`.
- `ser_chan_grant_credits(ch)`: only in OPEN (also parked).
  `target = rx_paused ? 0 : min(ser_ring_free_space(&ch->rx) / max_frame, SER_MAX_CREDITS)`.
  If `target > credits_out` and (`target - credits_out >= SER_CREDIT_BATCH` or
  `credits_out == 0`): `rfcomm_grant_credits(cid, target - credits_out)`, `credits_out = target`.
  This guarantees the remote can never send more than the free space (each frame ≤
  `max_frame`). Called after every receive, after every read that drains the ring, on resume,
  on `CLEARRX`, on ring resize.
- `credits_out` starts at `SER_INITIAL_CREDITS` (incoming: the service's initial credits;
  outgoing: the value passed to `rfcomm_create_channel_with_initial_credits`).
- Parked channels receive into the ring too; when it is full the remote stalls (no credits).

### 4.7 Transmit path

- `ser_chan_kick_tx(ch)`: if OPEN/DRAINING, writes or
  `line_out_pending` exist, and `!can_send_requested`: set `can_send_requested = 1` **before**
  calling `rfcomm_request_can_send_now_event(cid)` (BTstack may emit `CAN_SEND_NOW` inside the
  call: `rfcomm.h` note).
- `ser_chan_send_frame(ch)` on `RFCOMM_EVENT_CAN_SEND_NOW`:
  1. If `line_out_pending != 0xff`: `rfcomm_send_local_line_status`; clear on success.
  2. `limit = min(max_frame, SER_TX_FRAME_MAX)`. `rfcomm_reserve_packet_buffer()`,
     `buf = rfcomm_get_outgoing_buffer()`; gather from the head write (`io_Data + tx_offset`)
     and following writes until `limit` bytes or no more writes (coalescing small writes into
     one frame); `rfcomm_send_prepared(cid, n)`.
  3. On `ERROR_CODE_SUCCESS`: advance; every write fully copied completes with `0`,
     `io_Actual = io_Length`; `tx_bytes += n`. On `BTSTACK_ACL_BUFFERS_FULL` or
     `RFCOMM_NO_OUTGOING_CREDITS` or `RFCOMM_AGGREGATE_FLOW_OFF` (BTstack released the buffer
     already): nothing consumed. Any other error: fail the head write with
     `BTERR_CONNFAIL`.
  4. If more writes remain: `ser_chan_kick_tx` (one frame per `CAN_SEND_NOW`, the pattern of
     `example/spp_streamer.c`).
  5. DRAINING and no writes left → `ser_chan_disconnect(ch)` (state CLOSING).
- The remote's credits gate sending inside BTstack (`CAN_SEND_NOW` is only emitted when
  `credits_outgoing > 0`). P5 does not gate on the remote's MSC RTR/FC: that is `btserial`'s
  job when `SERF_7WIRE` is set (transparent device layer).
- Write buffers are the client's memory, read by the BT task: the client must not touch them
  until the request completes (normal Exec rule).

### 4.8 SPP server, incoming policy and parking (`ser_spp.c`)

- The SDP record comes from BTstack's `spp_create_sdp_record()`: channel 1, name "BoingTooth Serial";
  150 bytes are enough (BTstack's own examples use 150).
- `ser_spp_on_incoming()`: a pending listen `RFCOPEN` for the server channel that matches the address
  (or has `BTRFCF_ANYADDR`) takes the connection. Without one an SPP connection is accepted and
  **parked** if `core_profile_accept()` agrees (paired and trusted) and fewer than 2 channels are
  parked; otherwise it is declined, as with the service off or without a free slot or ring. The
  Object Push channel has its own rules (§16).
  Pairing/authentication happens below (L2CAP security level set by P3) before this event.
- Adoption: `RFCOPEN` with `BTRFCF_LISTEN` first looks for a parked OPEN channel with a
  matching address: if found, the channel's owner becomes the opener, the park timer is
  removed, the request completes at once (handle, address, max frame). The data received while
  parked is in the ring.
- Park timeout → `ser_chan_disconnect` with `close_reason = BTERR_TIMEOUT`.
- The SPP profile (`ser_spp_profile`) has no auto-reconnect. `connect` answers `BTERR_UNSUPPORTED`: an
  RFCOMM channel without an owner is useless; serial links are opened with `BTCMD_RFCOPEN` (§14 C5).
  `disconnect` closes every SPP channel to the device.

### 4.9 Outgoing connection (`ser_spp.c`)

- `BTERR_NOTREADY` unless `HCI_STATE_WORKING`. With `ro_Channel` the RFCOMM channel is created at once.
- Else an SDP query for the service class (`sdp_client_query_rfcomm_channel_and_name_for_*`), started
  from the callback of `sdp_client_register_query_callback()`: the SDP client is shared with P3/P4/P6.
  BTstack may run that callback before the registration returns. The first result wins; no result →
  `BTERR_NOTFOUND`.
- Open timer (`ro_Timeout`, 0 = `SER_OPEN_TIMEOUT_MS`) covers SDP + paging + pairing + DLC
  setup. Expiry → cancellation as in §4.3, `open_req` completes with `BTERR_TIMEOUT`.

### 4.10 Command handlers (`ser_cmd.c`)

The arguments are in the public header. Every completion goes through `ser_reply()`: BTstack may call
back into the packet handler while a command handler is still running, and a reply issued for the
request being handled is turned into the handler's return value.

- **Open:** a listener first adopts a parked channel (§4.8), else it stays pending until an incoming
  connection, abort, opener close, or its timeout. The absolute deadline is kept in `ro_Deadline` and
  checked by one shared 1-second timer, armed only while listeners with deadlines exist. Connect: no
  free slot → `BTERR_LIMIT`.
- **Close:** connecting states → cancel (§4.3), completed at once. OPEN with queued writes → DRAINING
  (2 s, then the writes complete `BTERR_ABORTED`).
- **Set parameters:** all of `rp_Set` is validated first, so nothing is applied on an error. Order:
  ring size, clear, pause/resume, modem, port, query peer, line. Data bits are passed as the raw RPN
  code (§14 C9). Then the status is returned, or with `BTRFCP_WAIT` the request is held until
  `ch->seq` changes (each change of modem, line, port or state increments it).
- **Read:** stream semantics: completes as soon as at least one byte is available (§14 C2).
- **Write:** queued, sent as in §4.7. No NUL-terminated mode at this level.
- **Abort:** reads, waits, listeners and writes are removed (`io_Actual` of a write = bytes sent); an
  open is cancelled (§4.3); a close is not abortable, it finishes quickly.
- **Opener gone:** its channels are closed without drain, its listeners and requests end with
  `BTERR_ABORTED`. Without this a client exiting with open channels would leak them.

### 4.11 Events posted (`dev_post_event`, P7)

| Event | When | Fields |
|---|---|---|
| `BTEV_RFC_INCOMING` | an incoming SPP channel was accepted and parked (no listener) | address, `Rfc.Channel` |
| `BTEV_RFC_STATE` | a channel reached OPEN with an owner, or an OPEN channel closed | address, handle, `Rfc.State`, `Channel`, `Incoming`, `MaxFrame`; close reason in `be_Status`/`be_Detail` |

Modem/line/port changes are **not** events: they are per-handle and reported through
`BTRFCP_WAIT` (§14 C1). Events let the preferences program and `C:BoingTooth` show serial
activity and let a program notice an incoming caller.

Payload bytes are never logged.

---

## 5. `btserial.device`

### 5.1 Unit mapping and configuration (`ser_conf.c`)

File `ENV:BoingTooth/btserial.config` (copied from `ENVARC:` at boot like the rest of
`ENVARC:BoingTooth/`), plain text, one line per unit, `;` or `#` starts a comment. Each line is
parsed with `ReadArgs` on a `CSource` (dos.library V36+) with the template:

```
UNIT/A/N,ADDRESS/K,PAIRED/K/N,LISTEN/S,CHANNEL/K/N,UUID/K,TIMEOUT/K/N,RECONNECT/K/N,
RXBUF/K/N,LINKBUF/K/N,CD/K
```

| Key | Meaning | Default |
|---|---|---|
| `UNIT` | unit number 0..15 | required |
| `ADDRESS` | `xx:xx:xx:xx:xx:xx` remote address, or `ANY` (only with `LISTEN`) | — |
| `PAIRED` | 1-based index into `BTCMD_LISTPAIRED` classic devices (alternative to `ADDRESS`) | — |
| `LISTEN` | wait for the remote to connect to our SPP server instead of connecting | off |
| `CHANNEL` | remote RFCOMM server channel 1..30; 0 = SDP lookup | 0 |
| `UUID` | SDP service class: 4 hex digits (16-bit) or 32 hex digits (128-bit) | `1101` |
| `TIMEOUT` | connect timeout, seconds | 30 |
| `RECONNECT` | seconds between automatic reconnect attempts after the link drops; 0 = reconnect only when a write arrives | 0 |
| `RXBUF` | default `io_RBufLen` | 4096 |
| `LINKBUF` | device-side ring (`ro_RxBufSize`) | 16384 |
| `CD` | `LINK` = CD active while connected; `DV` = CD follows remote DV | `LINK` |

Defaults for units without a line: **unit 0** = `LISTEN ADDRESS=ANY`; **unit n (1..7)** =
`PAIRED=n` (connect). A unit that resolves to nothing (no n-th paired device, bad line) fails
`OpenDevice` with `IOERR_OPENFAIL`.

`PAIRED=n` counts all classic records of `BTCMD_LISTPAIRED` in its order (pairing order, the same as
the list in the preferences), whether or not they advertise SPP, so the index does not change when SDP
data is missing. A missing file means the defaults.

### 5.2 Structures

`btserial.h`: `struct SerUnit` (guarded by its `lock` where `BeginIO`/`AbortIO` touch it, else used by
the unit process only), `struct SerUnitConf`, `struct SerDevBase`.

### 5.3 Device vectors (`ser_dev.c`)

- `Open`: `io_Message.mn_Length < sizeof(struct IOExtSer)` or `unit >= SER_MAX_UNITS` →
  `IOERR_OPENFAIL`. Under `base->lock`:
  - unit not open: the unit process is started (§5.4) and Open waits for it to be
    ready; failure → `IOERR_OPENFAIL` (or the error the process reported).
  - unit open exclusively, or this open is not `SERF_SHARED` → `io_Error = SerErr_DevBusy`.
  - otherwise the unit's current parameters are copied into the request, with the caller's
    `SERF_SHARED`/`SERF_7WIRE`.
  Open blocks while the unit process starts (it waits on a reply, which breaks the Forbid that
  Exec holds around the Open vector: accepted practice for devices that start a task).
- `Close`: the last one stops the unit process (drops RTC, closes the link, frees everything).
- `BeginIO`, in the caller's context:
  - **immediate** (done here, honouring `IOF_QUICK`: if quick, return without `ReplyMsg`):
    `SDCMD_QUERY`, `NSCMD_DEVICEQUERY`, `CMD_INVALID`/unknown (`IOERR_NOCMD`), `CMD_UPDATE`
    (`IOERR_NOCMD`, as the ROM `serial.device`), `CMD_READ` when it can be satisfied entirely
    from the ring and no read is queued (`ser_io_try_read` under `lock`).
  - everything else: clear `IOF_QUICK`, `PutMsg(&u->unit.unit_MsgPort, io)`; the port is
    `PA_SIGNAL` to the unit process.
- `AbortIO` — under `lock`: if the
  request is in `reads`/`writes`/`breaks` and is not active → `Remove`, `IOERR_ABORTED`,
  `ReplyMsg`. If active (head write with chunks at `boingtooth.device`, a timed break):
  set `IOSERF_ABORT` in `io_Flags`, `Signal(proc, sig_wake)`; the process aborts its
  `IOBTReq`/timer and replies. Still in the unit port (not yet seen) → `Remove` from the port
  list under `Forbid`, reply `IOERR_ABORTED`. Returns 0.

`NSCMD_DEVICEQUERY` returns `nsdqr_DeviceType = NSDEVTYPE_SERIAL` and the supported command list
(`CMD_RESET, CMD_READ, CMD_WRITE, CMD_CLEAR, CMD_STOP, CMD_START, CMD_FLUSH, SDCMD_QUERY,
SDCMD_BREAK, SDCMD_SETPARAMS, NSCMD_DEVICEQUERY`).

### 5.4 Unit process (`ser_unit.c`)

- A Process is needed because the configuration is read with dos.library. Open sends it a startup
  message and waits for its reply (0 or the error). It opens `boingtooth.device` once and uses copies
  of that request for the others, as usual. The loop:
  ```
  for (;;) {
      sigs = Wait(unitport | btport | timerport | sig_wake | SIGBREAKF_CTRL_C);
      if (sigs & SIGBREAKF_CTRL_C) break;          /* ser_unit_destroy */
      ser_io_handle_requests(u);                     /* GetMsg from unit port */
      ser_link_handle_replies(u);                    /* GetMsg from btport */
      ser_io_handle_timer(u);                        /* break end, reconnect */
      ser_io_handle_aborts(u);                       /* IOSERF_ABORT flags */
      ser_io_schedule(u);                            /* start tx / pump / xON-xOFF / RTR */
  }
  ```
- Last close: `SIGBREAKF_CTRL_C`; the process completes every request with `IOERR_ABORTED`, hangs up
  (§5.5) and exits after a handshake.

### 5.5 Link state machine (`ser_link.c`)

```
 IDLE ──ser_link_open──> OPENING ──RFCOPEN ok──> UP ──RFCOPEN fail──> IDLE (pending writes fail SerErr_NoDSR)
   ^                                              │ pump/tx/wait reply BTERR_NOTCONNECTED,
   │                                              │ or wait shows BTRFC_STATE_CLOSED
   │                                              v
   └──────────── RFCCLOSE reply ──────────── DOWN (issue RFCCLOSE, abort pump/wait/tx)
```

- At unit start LISTEN units open at once (listen `RFCOPEN` without timeout); connect units too, so
  `OpenDevice` followed by a write finds the link coming up.
- On `RFCOPEN` reply: success → state UP, `modem_out =
  BTRFC_MS_RTC | BTRFC_MS_RTR | BTRFC_MS_DV` (RTR cleared if `rts_off`), send it with
  `BTRFCP_MODEM`, then `BTRFCP_PORT` from current parameters (§5.7),
  start the pump and the wait. Failure → IDLE; queued writes complete with `SerErr_NoDSR`;
  LISTEN units re-open immediately; connect units arm the reconnect timer if `RECONNECT > 0`.
- **Receive pump** — if UP, no pump outstanding, not `stopped`, and
  `ser_ring_free_space(&u->ring) >= SER_PUMP_MIN`: `CMD_READ`, `io_Length = min(free, SER_PUMP_MAX)`,
  `io_Data = pump_buf`, `SendIO`. On reply with data → `ser_io_receive(u, pump_buf,
  io_Actual)` then pump again. `BTERR_NOTCONNECTED` → `ser_link_down(u)`.
- **Status wait** — `RFCSETPARAMS` with `rp_Set = BTRFCP_WAIT`,
  `rp_Seq` = last seen; on reply: update `modem_in`; `rp_LineIn`: `BTRFC_LS_OVERRUN` →
  `status |= IO_STATF_OVERRUN`, `BTRFC_LS_PARITY` → `pending_rx_error = SerErr_ParityErr`,
  `BTRFC_LS_FRAMING` → `pending_rx_error = SerErr_LineErr`; `rp_State == BTRFC_STATE_CLOSED`
  → `ser_link_down`; 7-wire: CTS may have become active → `ser_io_schedule`; re-issue.
- Actions (port, modem, clear, open, close) go through one request; while it is busy they are kept in a
  small bit set and executed in order when it returns.
- **Link down** — abort pump, wait and tx requests
  (`AbortIO` + `WaitIO` when they come back), queued client writes: the active one completes
  with `SerErr_LineErr` (`io_Actual` = sent), the others stay queued for the next connection
  (connect units) or complete `SerErr_NoDSR` (LISTEN units). Client reads stay pending (as with
  an unplugged cable). Issue `RFCCLOSE`; on its reply → IDLE, then: LISTEN → re-open;
  connect → reconnect timer if `RECONNECT > 0`, else wait for a write.
- **Hang-up** (unit teardown), synchronous: `BTRFCP_MODEM` with RTC/RTR cleared, `RFCCLOSE`, wait for
  all outstanding requests.

### 5.6 `serial.device` command mapping (`ser_io.c`)

| Command | btserial behaviour |
|---|---|
| `CMD_READ` | Completes when `io_Length` bytes are delivered, or (request `SERF_EOFMODE` set) when a byte in the unit's term array arrives (`io_Actual` includes it), or with `pending_rx_error` (`SerErr_ParityErr`/`SerErr_LineErr`) and the bytes so far. FIFO. Served from the ring, then directly from the pump data. `io_Length == 0` → immediate. Reads stay pending while the link is down. |
| `CMD_WRITE` | `io_Length == -1` → length = `strlen(io_Data)` (the NUL is not sent). Sent in `SER_TX_CHUNK` pieces, at most `SER_TX_INFLIGHT` outstanding at `boingtooth.device`. Bytes are masked to `io_WriteLen` bits (copied into a chunk buffer only when `io_WriteLen < 8`; otherwise zero copy). Held while `stopped`, `tx_xoff`, a break is timed, or (7-wire) CTS is inactive. Link IDLE (connect unit) → `ser_link_open`, the write waits; open failure → `SerErr_NoDSR`; link lost mid-write → `SerErr_LineErr`. Completes when `boingtooth.device` completed the last chunk. |
| `SDCMD_QUERY` | Immediate. `io_Actual` = ring count. `io_Status` from §5.8. Clears `IO_STATF_OVERRUN`, `IO_STATF_WROTEBREAK`, `IO_STATF_READBREAK`. |
| `SDCMD_SETPARAMS` | Validates the request (`io_ReadLen`/`io_WriteLen` 5..8, `io_StopBits` 1..2, `io_Baud ≥ 1`, `io_RBufLen ≥ SER_RBUF_MIN` and ≤ `SER_RBUF_MAX`, term array kept as given) → `SerErr_InvParam`. New `io_RBufLen` → `ser_ring_resize`; failure → `SerErr_BufErr`, old buffer kept, other parameters still applied (as the ROM driver). Applies `io_CtlChar`, `io_ExtFlags`, `io_Baud`, `io_BrkTime`, term array (bitmap rebuilt), lengths, stop bits, `io_SerFlags` (except `SERF_SHARED`/`SERF_7WIRE`, fixed at open). Any baud is accepted (no `SerErr_BaudMismatch`: the link has no physical rate); RPN is sent with the baud code if the value is one of the RPN rates, else with the previous code (§5.7). Accepted while I/O is pending (terminal programs do this with a read outstanding). Executed in the unit process; completes after the RPN request was issued (not answered). |
| `SDCMD_BREAK` | Request `SERF_QUEUEDBRK` → queued behind the writes (in `writes`, marked as break); else immediate. Holds transmission for `io_BrkTime` µs (timer.device `UNIT_MICROHZ`), sets `IO_STATF_WROTEBREAK`, completes 0. **No break is transmitted** over RFCOMM (BTstack limitation, §14 C7). |
| `CMD_CLEAR` | Empties the ring, clears overrun and `pending_rx_error`, sends `BTRFCP_CLEARRX` so data buffered in `boingtooth.device` is dropped too; data already inside an outstanding pump read is kept (arrived after the clear). |
| `CMD_FLUSH` | All queued, not active reads/writes/breaks complete with `IOERR_ABORTED`. Active ones (head read with data, write with chunks out, timed break) continue. |
| `CMD_RESET` | All requests (active too) complete with `IOERR_ABORTED`; ring cleared and reallocated at the configured default size; parameters back to defaults (shared/7-wire kept); `stopped`/`tx_xoff` cleared; xON sent if `rx_xoff_sent`; RPN with defaults sent if UP. The link stays up. |
| `CMD_STOP` | `stopped = 1`: transmission and the receive pump pause (the device grants no new credits when its ring fills, so the remote stops). If xON/xOFF is on, an xOFF character is sent. |
| `CMD_START` | Reverses `CMD_STOP`; sends xON if xON/xOFF is on and an xOFF was sent. |
| `NSCMD_DEVICEQUERY` | §5.3. |
| `CMD_UPDATE`, others | `IOERR_NOCMD`. |

Receive processing (`ser_io_receive()`), under
`lock`, per byte while a read is pending or an xON/xOFF is met; with no read pending the bytes up
to the next xON/xOFF go to the ring with one `ser_ring_put()` (masked through a small stack
buffer when `io_ReadLen` < 8):

1. `b &= readmask` (`io_ReadLen` 5..8 → 0x1f..0xff).
2. xON/xOFF on (`SERF_XDISABLED` clear): `b == xOFF` → `tx_xoff = 1`, dropped; `b == xON` →
   `tx_xoff = 0`, dropped (then `ser_io_schedule`). `xON = io_CtlChar >> 24`,
   `xOFF = (io_CtlChar >> 16) & 0xff` (default `SER_DEFAULT_CTLCHAR` 0x11130000).
3. Head read pending → store into it; EOF match or full → complete, next read.
4. Else → ring. The pump never requests more than the free space, so the ring cannot overflow;
   defensive overflow → `IO_STATF_OVERRUN`, byte dropped.
5. Thresholds: ring above 3/4: xON/xOFF on → send xOFF (`rx_xoff_sent`); 7-wire → RTR off
   (`BTRFCP_MODEM`, `rts_off`). Below 1/4 → xON / RTR on.

xON/xOFF characters we send go through the normal write path as one-byte `CMD_WRITE`s ahead of
pending client chunks not yet sent (they cannot overtake chunks already at
`boingtooth.device`).

`SERF_RAD_BOOGIE` is stored and has no further effect (there are no per-byte checks to skip
beyond what xON/xOFF, EOF and masking already require, and RAD_BOOGIE requires those off).

### 5.7 Parameters → RFCOMM RPN (`ser_link_send_port`)

| serial.device | RPN (`BTRfcParams.rp_Port`) |
|---|---|
| `io_Baud` ∈ {2400, 4800, 7200, 9600, 19200, 38400, 57600, 115200, 230400} | `pc_Baud` = `BTRFC_BAUD_*` code 0..8; other rates keep the last code (initially 9600) |
| `io_WriteLen` 5..8 | `pc_DataBits` 5..8 (device converts to RPN code 0..3) |
| `io_StopBits` 1 / 2 | `pc_StopBits` 1 / 2 (RPN "1.5" bit) |
| `SERF_PARTY_ON` + `SERF_PARTY_ODD`; `SEXTF_MSPON` + `SEXTF_MARK` | `BTRFC_PARITY_ODD/EVEN/MARK/SPACE`, else `NONE` |
| `SERF_XDISABLED` clear | `pc_FlowCtl |= BTRFC_FC_XONXOFF_IN | BTRFC_FC_XONXOFF_OUT` |
| `SERF_7WIRE` | `pc_FlowCtl |= BTRFC_FC_RTR_IN | BTRFC_FC_RTR_OUT` |

RPN is advisory: a PC's virtual COM port ignores it; an SPP-to-UART bridge may apply it to its
physical port. BTstack sends XON/XOFF characters as 0 with the mask excluding them
(`rfcomm_send_port_configuration`), so custom control characters stay local.

### 5.8 Modem lines ↔ MSC and `io_Status`

RFCOMM MSC signals (`bluetooth.h`: `MODEM_STATUS_RTC` 0x04, `_RTR` 0x08, `_IC` 0x40, `_DV`
0x80, `_FC` 0x02). btserial is a DTE: local DTR → RTC, local RTS → RTR; remote RTC → DSR,
remote RTR → CTS, remote IC → RI, remote DV → CD (with `CD=DV`).

| `io_Status` bit | Meaning | Value |
|---|---|---|
| 2 RI (active high) | ring indicator | remote IC |
| 3 DSR (active low) | data set ready | 0 if UP and remote RTC |
| 4 CTS (active low) | clear to send | 0 if UP and remote RTR |
| 5 CD (active low) | carrier detect | `CD=LINK`: 0 if UP; `CD=DV`: 0 if UP and remote DV |
| 6 RTS (active low) | our RTS | 0 unless `rts_off` |
| 7 DTR (active low) | our DTR | 0 while the unit is open and UP |
| 8 overrun | sticky, cleared by query | ring overflow or remote RLS overrun |
| 9 wrote break | sticky, cleared by query | after `SDCMD_BREAK` |
| 10 read break | — | never set (§14 C7) |
| 11 xOFF write | transmit stopped by received xOFF | `tx_xoff` |
| 12 xOFF read | we sent xOFF | `rx_xoff_sent` |

Our MSC: RTC on while open and connected (dropped just before `RFCCLOSE` on last close: a
"hang-up" the peer sees as DSR off), RTR on unless 7-wire throttling, DV on. FC is never set
(credit-based flow control makes it meaningless: RFCOMM 1.1+).

### 5.9 Timeouts and timing (btserial)

- Connect: `TIMEOUT` (default 30 s) passed as `ro_Timeout`; listen: none.
- Break: `io_BrkTime` µs (default 250 000).
- Reconnect: `RECONNECT` s, timer.device in the unit process.
- No read/write timeouts (none in `serial.device`; programs use `AbortIO`).
- Latency: one extra Exec message hop per direction (unit process ↔ `boingtooth.device`), not measured.

---

## 6. Flow control summary

| Direction | Mechanism |
|---|---|
| Remote → device ring | RFCOMM credits granted only for free ring space (§4.6). Ring full → remote stops. |
| Device ring → btserial ring | Pump reads only when the btserial ring has ≥ 64 bytes free; none while `CMD_STOP`. |
| btserial ring → program | `CMD_READ`. When the program does not read, the chain stops back to the remote: no data loss. |
| Program → remote | Writes complete when handed to BTstack; BTstack sends only with remote credits (`CAN_SEND_NOW`). btserial holds writes on xOFF received, `CMD_STOP`, break, and (7-wire) CTS off. |
| In-band / modem signalling | xOFF/xON and RTR sent at 3/4 / 1/4 ring thresholds for peers that bridge to a real UART. |

---

## 8. Error handling summary

- Every BTstack call's status is checked; mapping in §4.4.
- Out of memory for a ring → request fails `BTERR_NOMEM`; nothing half-allocated.
- Remote ignoring credits → overrun handling (§4.6), never a buffer overrun.
- Power off/HCI reset → BTstack closes the L2CAP channels; channels finish normally; listeners stay
  pending (they work again after power on).
- btserial: `boingtooth.device` absent → `OpenDevice` of a unit fails `IOERR_OPENFAIL`; link
  errors never crash a request: they map to `SerErr_NoDSR` / `SerErr_LineErr` as above.

Error mapping btserial ← boingtooth (`io_Error` values of `devices/boingtooth.h`):

| boingtooth | btserial result |
|---|---|
| `RFCOPEN`: any error | pending/new writes `SerErr_NoDSR`; LISTEN re-arms |
| `CMD_WRITE`: `BTERR_NOTCONNECTED`, `BTERR_CONNFAIL` | `SerErr_LineErr` for the active write |
| `CMD_READ` (pump): `BTERR_NOTCONNECTED` | link down; reads stay pending |
| `RFCSETPARAMS`: `BTERR_BADPARAM` | `SerErr_InvParam` (cannot happen after btserial validation) |
| `IOERR_ABORTED` | internal (own aborts) |

---

## 14. Reasons behind the main choices

- **C1 — Status, modem and flush.** `BTCMD_RFCSETPARAMS` takes an action mask, always returns the
  channel status, and has a `BTRFCP_WAIT` mode as per-handle change notification. Modem/line changes
  are therefore not `BTEvent`s. (Command 51 was a separate status command and stays reserved.)
- **C2 — `CMD_READ` on a handle** has stream semantics (complete with ≥ 1 byte). Exact-count and EOF
  semantics live in `btserial.device`.
- **C5 — SPP profile.** `BTCMD_CONNECT` cannot open a serial link with no owner; btserial owns the
  reconnection.
- **C7 — Break cannot be sent or received.** BTstack (pinned) sends MSC without the optional
  break octet and ignores it on reception (`rfcomm.c`, `rfcomm_send_uih_msc_cmd` and the MSC
  parser). Choice: `SDCMD_BREAK` is timed locally and sets "wrote break"; "read break" and
  `SerErr_DetectedBreak` never occur. No public API field for break (it would have no
  implementation).
- **C8 — BTstack `RFCOMM_EVENT_REMOTE_MODEM_STATUS` length byte is wrong** (`sizeof(event) - 2`
  with `event` a pointer). Harmless; P5 uses only the getters. No change to BTstack.
- **C9 — BTstack `rpn_data_bits_t` values are all 0** (`bluetooth.h`). Choice: P5 passes the
  raw RPN code (0..3) cast to `rpn_data_bits_t`; never uses the enum names.
- **C11 — `btserial.config`.** The format and the parser belong to P5. The preferences do not edit the
  file; users edit it, and the installer puts a commented sample in place.

---

## 15. Test points (Pi 3A+, TESTPLAN test 8)

Peers: a Linux PC (BlueZ `sdptool`/`bluetoothctl`, `rfcomm`, `minicom`), an Android phone with
a serial terminal app, and an HC-05 class SPP-to-UART module if available. Amiga side: a
terminal program using `btserial.device` unit 0/1 and a small test program using the
`boingtooth.device` API directly.

1. **SDP record:** `sdptool browse <amiga addr>` shows "BoingTooth Serial", SPP, RFCOMM 1; with
   the setting off it is absent.
2. **Incoming, listen:** Linux `rfcomm connect` to channel 1; `BTEV_RFC_STATE` open; text both ways
   in the terminal on unit 0. Unpaired PC → pairing event first, then connect.
3. **Incoming, parked:** connect with no listener; `BTEV_RFC_INCOMING`; open unit 0 within
   30 s: data typed before the open is delivered; after 30 s without open the link closes.
4. **Outgoing with SDP:** unit configured with the PC address (`rfcomm listen` on the PC);
   channel found by SDP; with `CHANNEL=n` SDP is skipped. Wrong UUID → open fails, writes get
   `SerErr_NoDSR`.
5. **Integrity and throughput:** 1 MB random file each direction, checksum compared; measure
   the rate (report measured values only). Repeat with the Amiga program not reading for 60 s:
   no loss, the PC sender blocks (credits), resumes.
6. **XModem/ZModem** transfer with `SERF_XDISABLED`; and a text transfer with xON/xOFF on where
   the PC sends ^S/^Q (`IO_STATF_XOFFWRITE` toggles, characters not delivered).
7. **EOF mode:** read with term array `\r` completes on CR, `io_Actual` includes it.
8. **Modem lines:** `SDCMD_QUERY` CD/DSR/CTS low while connected, high after the PC hangs up;
   RTC drop seen on the PC (`rfcomm` / BlueZ MSC log via `btmon`) when the unit is closed.
9. **7-wire:** with `SERF_7WIRE`, fill the ring: RTR off visible in `btmon`, back on after
   reading.
10. **SETPARAMS:** baud 115200, 7E1 → RPN seen in `btmon`; odd baud 31250 accepted without
    error; `io_RBufLen` 1 MB and 32 bytes (→ `SerErr_InvParam`).
11. **Break:** `SDCMD_BREAK` with `io_BrkTime` 500 ms takes ~500 ms, sets bit 9 once.
12. **Abort:** `AbortIO` of a pending read, of a long write mid-way (`io_Actual` partial), of an
    `RFCOPEN` during SDP and during paging (no leaked slot: `C:BoingTooth INFO`).
13. **Client crash path:** program opens a channel and calls `CloseDevice` without
    `RFCCLOSE`: channel closes, slot freed.
14. **Link loss:** walk the phone out of range / power it off: pending write → `SerErr_LineErr`,
    CD high, reconnect with `RECONNECT=5`.
15. **Power:** `BTCMD_POWER` off with an open channel: requests complete, no hang; power on:
    LISTEN units accept again.
16. **Coexistence:** SPP from the phone while the same phone is connected for HFP (shared RFCOMM
    multiplexer); 4+ channels at once; together with HID and A2DP (TESTPLAN test 11).
17. **Shared/exclusive opens:** second exclusive open → `SerErr_DevBusy`; two `SERF_SHARED`
    opens work.
18. **Overrun path:** not reproducible with compliant peers; checked by code review only.

---

## 16. The OBEX Object Push server channel

P5 offers one more RFCOMM server channel, for Object Push (OPP, decision X14), whose SDP record
exists only while one opener has *claimed* it (X7). The OBEX protocol itself runs in `C:BTObex` (P8,
[P8-obex.md](P8-obex.md)); for P5 an OPP channel is an ordinary RFCOMM channel (ring, credits,
`CMD_READ`/`CMD_WRITE`, `RFCCLOSE`). RFCOMM channel 4 and profile bit 8 are reserved for File Transfer
and unused.

### 16.3 Claim and profile (`ser_obex.c`)

- `ser_obex_init()` registers RFCOMM service 3 and the profile `"OPP"` (`BTPROF_OPP`, class-of-device
  bit Object Transfer, passive like SPP), and switches the profile off at once.
- **`BTCMD_RFCSERVICE`** (never held): claim → owner = the caller, `core_profile_enable(TRUE)`;
  claiming twice is `BT_OK` (`C:BTObex` re-claims after every stack start), another owner →
  `BTERR_INUSE`. Release → `core_profile_enable(FALSE)`; the claimer's listeners on channel 3 end with
  `BTERR_ABORTED`; open OPP channels are left alone (their owner closes them).
- The claim ends when the opener closes the device or the stack stops; `ser_init` starts unclaimed.
- The service helpers (`ser_service_of_channel()` etc.) are written for a list of services, so that
  File Transfer would add an entry rather than a new mechanism.

### 16.4 SDP record (`de_*`, `classic/sdp_util.h`)

Attributes in ascending order:

| Attribute | Value |
|---|---|
| 0x0000 ServiceRecordHandle | `DE_UINT 32` handle |
| 0x0001 ServiceClassIDList | sequence { `DE_UUID 16` 0x1105 } |
| 0x0004 ProtocolDescriptorList | sequence { {`DE_UUID` 0x0100 L2CAP}, {`DE_UUID` 0x0003 RFCOMM, `DE_UINT 8` 3}, {`DE_UUID` 0x0008 OBEX} } |
| 0x0005 BrowseGroupList | sequence { `DE_UUID 16` 0x1002 } |
| 0x0009 BluetoothProfileDescriptorList | sequence { { `DE_UUID 16` 0x1105, `DE_UINT 16` 0x0101 } } |
| 0x0100 ServiceName | `DE_STRING` "BoingTooth Object Push" |
| 0x0303 SupportedFormatsList | sequence { `DE_UINT 8` 0xFF } (any object) |

No 0x0200 GOEP L2CAP PSM (X2). The record is under 120 bytes; the 150-byte buffer is checked
with `de_get_len`. Pool check: P3 reserves `sdp_record_size × sdp_records` — 4 × 256 (audio) +
150 (SPP) + 150 (OPP) = 1324 of `CORE_SDP_POOL` 2048. Records in the SDP server: 6 of
`MAX_NR_SERVICE_RECORD_ITEMS` 8. RFCOMM services: 3 of `MAX_NR_RFCOMM_SERVICES` 4.

### 16.5 Behaviour

- **`RFCOPEN` listen** with
  `BTRFCF_SERVER`, `ro_Channel` must be 1 or 3 (else `BTERR_BADPARAM`); for 3 the caller must be
  the claimer (unclaimed → `BTERR_NOTREADY`, claimed by another → `BTERR_INUSE`). Without the flag,
  or with channel 1, a listener is an SPP listener. Parked-channel adoption is done for
- **Listener matching:** only listeners of the server channel of the connection are considered (exact
  address first, then `BTRFCF_ANYADDR`), so `btserial.device` never gets an OPP connection and
  `C:BTObex` never an SPP one.
- **Incoming OPP:** declined if not claimed or no listener of channel 3 matches. **Never parked, never
  `BTEV_RFC_INCOMING`.** No trust check here (P8 applies the user's policy); pairing and encryption
  are enforced below by P3's security level 2.
- **Outgoing:** a connect to UUID 0x1105 reports the OPP profile, not SPP.
- **Profile reports:** the "first up / last down per device" rule counts only channels of the same
  service, and a profile disconnect closes only channels of its own service.

### 16.7 Test points (part of TESTPLAN test 12)

1. Without a claimer: `sdptool browse` shows no OPP record; an OPP connect to channel 3 is
   declined (BlueZ: connection refused).
2. Claim → record present, class of device has bit 20; release / `CloseDevice` → gone.
3. Second opener claiming → `BTERR_INUSE`; same opener twice → `BT_OK`; `iobt_Arg1` 4 →
   `BTERR_BADPARAM`.
4. A listener on channel 3 does not take an SPP connection, and a `btserial.device` LISTEN unit
   does not take an OPP connection.
5. `BTEV_PROFILE_UP/DOWN` carries `BTPROFB_OPP` for OPP channels, incoming and outgoing
   (`ro_Uuid16 = 0x1105`).
6. `BTCMD_DISCONNECT` with `BTPROF_SPP` leaves an OPP channel to the same device open.
