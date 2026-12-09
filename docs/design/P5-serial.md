# P5 — Serial (RFCOMM/SPP glue and `btserial.device`)

Status: F2 design. Contract: [../DESIGN.md](../DESIGN.md) (§2, §4, §5, §6.3, §6.5).
Owner of `src/serial/` and `btserial/`. Function prefix `ser_` (both parts; see §11 for the
sub-prefixes that keep the two binaries' names apart).

BTstack references are to `third_party/btstack` at the pinned commit `808474196` and are never
modified. Paths below are relative to `third_party/btstack/src/`.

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
     `CMD_READ`, `CMD_WRITE` exported through `ser_dev_handlers[]` (DESIGN §6.5);
   - public events `BTEV_RFC_*`.
2. **`btserial/`, the separate `btserial.device` in `DEVS:`.** A `serial.device`-compatible
   Exec device (AmigaOS 3.1 `devices/serial.h` semantics). Each unit maps to one remote serial
   port (configured address/channel, a paired device, or "listen"). It uses **only the public
   API of `boingtooth.device`** (opened like any client) and contains no BTstack code.

HFP (P6) uses BTstack RFCOMM directly with its own handlers; P5 offers no internal `rfc_` API.
The only shared items with P6 are the RFCOMM server channel numbers (§12, R3) and the BTstack
RFCOMM pool sizes (§12, R6).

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
| `ser.h` | Interface used by P7 (`ser_init`, `ser_shutdown`, `ser_dev_handlers[]`, `ser_opener_closed`, `ser_get_info`). Exact text in §9.1. |
| `ser_internal.h` | Private to `src/serial/`: `struct SerChannel`, `struct SerGlobals`, constants, cross-file prototypes (§9.2). |
| `ser_ring.h` / `ser_ring.c` | Byte ring buffer used by both binaries (§9.3). No BTstack, no device code; Exec `AllocMem`/`FreeMem` only. |
| `ser_channel.c` | Channel table and handles, the single BTstack RFCOMM packet handler, receive path and credits, transmit path, MSC/RLS/RPN, change notification, close/finish, BTstack timers. |
| `ser_spp.c` | SPP server (RFCOMM service registration, SDP record creator, `CoreProfile`), incoming policy and parking, outgoing SDP query and `rfcomm_create_channel_with_initial_credits`. |
| `ser_cmd.c` | Device-command handlers and abort, listener list, request queues, status fill-in. |

### 2.2 `btserial/` (`btserial.device`)

| File | Job |
|---|---|
| `btserial.h` | Private header: `struct SerDevBase`, `struct SerUnit`, `struct SerUnitConf`, constants, prototypes (§9.4). |
| `ser_dev.c` | ROMTag, `Init`, `Open`, `Close`, `Expunge`, `BeginIO`, `AbortIO`; caller-context fast paths (`SDCMD_QUERY`, `NSCMD_DEVICEQUERY`, satisfiable `CMD_READ`). |
| `ser_unit.c` | Unit process: creation, startup handshake with `Open`, main loop, teardown. |
| `ser_io.c` | Read/write/break queues, receive processing (bit masking, xON/xOFF, EOF mode), transmit scheduling, `serial.device` command semantics executed in the unit process. |
| `ser_link.c` | Link state machine towards `boingtooth.device`: `RFCOPEN`, receive pump, transmit requests, status-wait request, `RFCSETPARAMS`, `RFCCLOSE`, reconnect timer. |
| `ser_conf.c` | Reads `ENV:BoingTooth/btserial.config`; unit defaults; resolves `PAIRED=n` through `BTCMD_LISTPAIRED`. |

`btserial.device` is also built from `src/serial/ser_ring.c`. P5 writes no CMake files; P7 builds
both targets from the source lists in §13.

---

## 3. Data structures (device side, `ser_internal.h`)

```c
#define SER_MAX_CHANNELS        8      /* 7 devices (D14) + 1: two ports to one device allowed */
#define SER_SPP_SERVER_CHANNEL  CORE_RFCOMM_CHANNEL_SPP   /* = 1, from core.h (R3) */
#define SER_INITIAL_CREDITS     1      /* granted by BTstack before we know max_frame_size */
#define SER_MAX_CREDITS         32     /* cap on credits outstanding at the remote */
#define SER_CREDIT_BATCH        2      /* grant only in batches of >= 2 (or when remote has 0) */
#define SER_RXBUF_DEFAULT       16384
#define SER_RXBUF_MIN           2048
#define SER_RXBUF_MAX           65536
#define SER_TX_FRAME_MAX        1025   /* rfcomm.c RFCOMM_USE_OUTGOING_BUFFER: 1030-byte buffer - 5 */
#define SER_OPEN_TIMEOUT_MS     30000  /* default outgoing connect timeout (SDP + page + pairing) */
#define SER_PARK_TIMEOUT_MS     30000  /* incoming channel kept without owner */
#define SER_DRAIN_TIMEOUT_MS    2000   /* RFCCLOSE waits this long for queued writes */
#define SER_HANDLE_TAG          0x52000000UL  /* 'R' in the top byte */

enum SerChanState {
    SER_CS_FREE = 0,
    SER_CS_SDP_WAIT,      /* registered with sdp_client_register_query_callback */
    SER_CS_SDP_QUERY,     /* our SDP query is running */
    SER_CS_CONNECTING,    /* rfcomm_create_channel_with_initial_credits issued */
    SER_CS_ACCEPTING,     /* incoming: rfcomm_accept_connection issued */
    SER_CS_OPEN,          /* data flows; owner may be NULL ("parked") */
    SER_CS_DRAINING,      /* RFCCLOSE: sending queued writes before disconnect */
    SER_CS_CLOSING,       /* rfcomm_disconnect issued, waiting RFCOMM_EVENT_CHANNEL_CLOSED */
    SER_CS_CLOSED,        /* link gone, handle still held by its owner */
    SER_CS_ZOMBIE         /* no owner, waiting for a BTstack callback before FREE */
};

struct SerChannel {
    enum SerChanState state;
    UBYTE    slot;                 /* index in table */
    UWORD    gen;                  /* generation, part of the handle, never 0 */
    ULONG    handle;               /* SER_HANDLE_TAG | gen << 8 | (slot + 1) */
    const void *owner;             /* P7 opener identity; NULL = parked */
    bd_addr_t addr;
    UBYTE    server_channel;       /* remote (outgoing) or ours (incoming) */
    UBYTE    incoming;             /* 1 = accepted from our SPP server */
    UWORD    rfcomm_cid;           /* 0 until known */
    UWORD    max_frame;            /* from RFCOMM_EVENT_CHANNEL_OPENED */
    UWORD    uuid16;               /* outgoing SDP search; 0 if uuid128 used */
    UBYTE    uuid128[16];
    UBYTE    use_uuid128;
    char     service_name[32];     /* from SDP or "" */

    struct SerRing rx;             /* received bytes not yet read */
    UBYTE    credits_out;          /* credits the remote still holds (our accounting) */
    UBYTE    rx_paused;            /* BTRFCP_RXPAUSE: grant no credits */
    UBYTE    can_send_requested;   /* rfcomm_request_can_send_now_event outstanding */

    UBYTE    modem_out;            /* our MSC signals (BTRFC_MS_*) */
    UBYTE    modem_in;             /* last remote MSC */
    UBYTE    line_in;              /* sticky remote RLS bits + local overrun, cleared on report */
    UBYTE    line_out_pending;     /* RLS to send when BTstack is free (0xff = none) */
    struct BTRfcPortCfg peer_cfg;  /* last RPN seen (either direction), see §9.5 */
    UWORD    seq;                  /* change sequence for BTRFCP_WAIT */

    struct MinList reads;          /* pending CMD_READ (IOBTReq) */
    struct MinList writes;         /* pending CMD_WRITE; head may be partially sent */
    struct MinList waits;          /* pending RFCSETPARAMS with BTRFCP_WAIT */
    struct IOBTReq *open_req;      /* pending RFCOPEN (outgoing or adopted listen) */
    struct IOBTReq *close_req;     /* pending RFCCLOSE */
    ULONG    tx_offset;            /* bytes of head write already sent */
    ULONG    rx_bytes, tx_bytes;   /* counters for status and INFO */

    btstack_timer_source_t timer;  /* open / park / drain timeout */
    btstack_context_callback_registration_t sdp_reg;  /* must stay valid while queued */
    BTErr    close_reason;
};

struct SerGlobals {
    struct SerChannel chan[SER_MAX_CHANNELS];
    struct MinList    listeners;   /* pending RFCOPEN with BTRFCF_LISTEN */
    struct SerChannel *sdp_active; /* the slot whose SDP query runs (BTstack runs one at a time) */
    UBYTE  sdp_found_channel;      /* first RFCOMM channel seen in the current query */
    UWORD  next_gen;
    UBYTE  service_registered;
    UBYTE  sdp_record[150];        /* SPP record buffer (size as spp_counter.c) */
};
```

Pending requests are linked through `io_Message.mn_Node` (free while the device holds the
request; DESIGN §2 says `BeginIO` only queues to the BT task, so the request already left P7's
port). All lists are touched only on the BT task: no locking.

---

## 4. Device-side behaviour (`src/serial/`)

### 4.1 Initialisation and shutdown — `ser_init` / `ser_shutdown` (`ser_channel.c`, `ser_spp.c`)

- `BTErr ser_init(void)` — called by P7 after `core_init` (DESIGN §6.5 order P1, P2, P3, P4,
  **P5**, P6). Clears `SerGlobals`, `next_gen = 1`, then `ser_spp_init()`. Returns the error of
  `ser_spp_init`. No allocation of ring buffers here (they are per channel).
- `BTErr ser_spp_init(void)` (`ser_spp.c`):
  1. `rfcomm_register_service_with_initial_credits(ser_packet_handler, SER_SPP_SERVER_CHANNEL,
     0xffff, SER_INITIAL_CREDITS)` (`classic/rfcomm.h`). `0xffff` lets L2CAP's MTU decide the
     frame size. Explicit credit management (incoming flow control) is on for every channel
     of the service. Error → `BTERR_NORESOURCES` (status `BTSTACK_MEMORY_ALLOC_FAILED`) or
     `BTERR_BUSY` (`RFCOMM_CHANNEL_ALREADY_REGISTERED`: a channel-number clash with P6, a bug).
  2. `core_register_profile(&ser_spp_profile)` (P3, §6.3). The profile carries the SDP record
     creator `ser_spp_create_sdp_record`; P3 registers the record with `sdp_register_service`
     if the global setting "serial port service" (P7 `cfg_`, default on) is on.
- `void ser_shutdown(void)` — for each channel not FREE: complete all its requests with
  `IOERR_ABORTED` (pending `RFCOPEN` with `IOERR_ABORTED`), `rfcomm_disconnect` if it has a cid
  and is OPEN/DRAINING/ACCEPTING, `rfcomm_decline_connection` if INCOMING is still undecided,
  remove timers (`btstack_run_loop_remove_timer`), free rings. Listeners complete with
  `IOERR_ABORTED`. `rfcomm_unregister_service(SER_SPP_SERVER_CHANNEL)`. The SDP record is
  removed by P3 (`sdp_unregister_service`) as part of profile teardown. Runs on the BT task
  before `port_stop`.

### 4.2 Handles

- `handle = SER_HANDLE_TAG | (gen << 8) | (slot + 1)`; `gen` is a 16-bit counter skipping 0,
  taken from `next_gen++` at allocation. A stale handle (slot reused) fails the `gen` check.
- `struct SerChannel *ser_chan_by_handle(ULONG handle, const void *opener)` returns NULL if
  the tag, slot or generation do not match **or** the channel's owner is not `opener`
  (`BTERR_BADHANDLE` for the caller). Handles are private to the opener that got them.
- `struct SerChannel *ser_chan_by_cid(UWORD cid)` — linear search over 8 slots.
- `struct SerChannel *ser_chan_alloc(void)` — first FREE slot; sets `gen`, `handle`,
  `line_out_pending = 0xff`, `modem_out = BTRFC_MS_DEFAULT` (RTC|RTR|DV, the BTstack default
  `0x8d` without the EA bit), lists empty. NULL if none free.
- `void ser_chan_free(struct SerChannel *ch)` — frees ring, removes timer, state FREE.

### 4.3 Channel state machine

```
                 RFCOPEN(connect)                      RFCOPEN(connect, Channel != 0)
 FREE ──alloc──> SDP_WAIT ──sdp ready cb──> SDP_QUERY ──channel found──> CONNECTING
                    │ (cancel: ZOMBIE until cb)  │ not found / error ──> finish(BTERR_NOSERVICE)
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

### 4.4 BTstack packet handler — `void ser_packet_handler(uint8_t type, uint16_t channel, uint8_t *packet, uint16_t size)` (`ser_channel.c`)

Registered both as the service handler and as the handler of every outgoing channel, so it gets
all events of P5's channels and nothing of P6's.

| Packet | Action |
|---|---|
| `RFCOMM_DATA_PACKET` | `ser_on_data(ch, packet, size)` (§4.6). Channel found by `channel` (= rfcomm_cid). |
| `RFCOMM_EVENT_INCOMING_CONNECTION` | `ser_spp_on_incoming(packet)` (§4.8). |
| `RFCOMM_EVENT_CHANNEL_OPENED` | `ser_on_opened(packet)`: find by cid (getter `rfcomm_event_channel_opened_get_rfcomm_cid`, `btstack_event.h`). Status ≠ 0 → `ser_chan_finish(ch, ser_map_status(status))`. Status 0 → store `max_frame` (`..._get_max_frame_size`), server channel, address; ensure ring ≥ `2 * max_frame` (`ser_ring_resize`; failure → disconnect, `BTERR_NORESOURCES`); state OPEN; remove timer; if `modem_out` differs from the BTstack default send it (`rfcomm_send_modem_status`); `ser_chan_grant_credits`; complete `open_req` with handle, `ro_MaxFrame`, `ro_Channel`, `ro_ServiceName`, address; post `BTEV_RFC_OPENED`; `ser_chan_kick_tx`. Parked (incoming, no listener): start park timer, post `BTEV_RFC_INCOMING`. |
| `RFCOMM_EVENT_CHANNEL_CLOSED` | `ser_on_closed(ch)`: `ser_chan_finish(ch, ch->close_reason ? ch->close_reason : BTERR_DISCONNECTED)`. |
| `RFCOMM_EVENT_CAN_SEND_NOW` | `can_send_requested = 0`; `ser_chan_send_frame(ch)` (§4.7). |
| `RFCOMM_EVENT_REMOTE_MODEM_STATUS` | `modem_in = rfcomm_event_remote_modem_status_get_modem_status(p) & 0xce` (FC, RTC, RTR, IC, DV); `ser_chan_changed(ch)`. May arrive before `CHANNEL_OPENED` (BTstack emits it for the setup MSC too); stored either way. Do **not** use `packet[1]` (BTstack writes `sizeof(event)-2` with `event` a pointer, a harmless bug: §14 C8). |
| `RFCOMM_EVENT_REMOTE_LINE_STATUS` | `line_in |= map(line_status)`: `LINE_STATUS_OVERRUN_ERROR` → `BTRFC_LS_OVERRUN`, `LINE_STATUS_PARITY_ERORR` → `BTRFC_LS_PARITY`, `LINE_STATUS_FRAMING_ERROR` → `BTRFC_LS_FRAMING` (`bluetooth.h`); `ser_chan_changed(ch)`. |
| `RFCOMM_EVENT_PORT_CONFIGURATION` | `ser_rpn_to_cfg(packet, &ch->peer_cfg)` with the getters of `classic/rfcomm.h` (`..._get_baud_rate`, `_data_bits`, `_stop_bits`, `_parity`, `_flow_control`, `_xon`, `_xoff`, `_remote`); `ser_chan_changed(ch)`. |

`BTErr ser_map_status(uint8_t status)`: `ERROR_CODE_PAGE_TIMEOUT`,
`ERROR_CODE_CONNECTION_TIMEOUT`, `L2CAP_CONNECTION_RESPONSE_RESULT_RTX_TIMEOUT` →
`BTERR_TIMEOUT`; `ERROR_CODE_AUTHENTICATION_FAILURE`, `ERROR_CODE_PIN_OR_KEY_MISSING`,
`L2CAP_CONNECTION_RESPONSE_RESULT_REFUSED_SECURITY` → `BTERR_AUTH`;
`ERROR_CODE_CONNECTION_REJECTED_DUE_TO_LIMITED_RESOURCES` (RFCOMM DM),
`L2CAP_CONNECTION_RESPONSE_RESULT_REFUSED_PSM`, `..._REFUSED_RESOURCES` → `BTERR_REFUSED`;
`BTSTACK_MEMORY_ALLOC_FAILED` → `BTERR_NORESOURCES`; `RFCOMM_MULTIPLEXER_STOPPED` →
`BTERR_DISCONNECTED`; anything else → `BTERR_CONNFAIL`. The raw status is logged
(`BT_LOG(LOG_INFO, "SER", ...)`).

### 4.5 Finishing a channel — `void ser_chan_finish(struct SerChannel *ch, BTErr reason)`

- Removes the timer. Completes `open_req` (if any) with `reason`.
- Pending `CMD_READ`s: those that can be served from the ring are completed with data and
  `0`; the rest complete with `BTERR_NOTCONNECTED`, `io_Actual = 0`.
- Pending `CMD_WRITE`s complete with `BTERR_NOTCONNECTED`, `io_Actual` = bytes sent.
- `waits` complete with status filled in (state CLOSED), `0`.
- `close_req` completes with `0`.
- Posts `BTEV_RFC_CLOSED` (handle, address, reason) if the channel had been OPEN.
- Owner present and no `close_req` → state CLOSED (the ring is kept: unread data can still be
  read). Otherwise → `ser_chan_free`.

### 4.6 Receive path and credits

- `void ser_on_data(struct SerChannel *ch, const UBYTE *data, UWORD len)`:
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
- `void ser_chan_grant_credits(struct SerChannel *ch)`: only in OPEN (also parked).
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

- `void ser_chan_kick_tx(struct SerChannel *ch)`: if OPEN/DRAINING, writes or
  `line_out_pending` exist, and `!can_send_requested`: set `can_send_requested = 1` **before**
  calling `rfcomm_request_can_send_now_event(cid)` (BTstack may emit `CAN_SEND_NOW` inside the
  call: `rfcomm.h` note).
- `void ser_chan_send_frame(struct SerChannel *ch)` on `RFCOMM_EVENT_CAN_SEND_NOW`:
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

- `void ser_spp_create_sdp_record(UBYTE *buffer, UWORD size, ULONG record_handle)` — called by
  P3: `memset(buffer, 0, size)`;
  `spp_create_sdp_record(buffer, record_handle, SER_SPP_SERVER_CHANNEL, "BoingTooth Serial")`
  (`classic/spp_server.h`); asserts `de_get_len(buffer) <= size` (`classic/sdp_util.h`).
  Record: SPP UUID 0x1101, L2CAP + RFCOMM channel 1, public browse group, SPP 1.2 descriptor,
  name. `size` = 150 is enough (BTstack's own examples use 150).
- `void ser_spp_on_incoming(const UBYTE *packet)` (`RFCOMM_EVENT_INCOMING_CONNECTION`):
  1. Address, server channel, cid from the getters `rfcomm_event_incoming_connection_get_*`.
  2. `ser_cmd_find_listener(addr)`: first pending listen `RFCOPEN` whose address matches or
     has `BTRFCF_ANYADDR`.
  3. Policy: accept if a listener matches; otherwise accept and park if
     `core_device_is_paired(addr)` (P3, R2) and fewer than 2 parked channels exist; otherwise
     `rfcomm_decline_connection(cid)`.
  4. Accept: `ch = ser_chan_alloc()` (none → decline), allocate ring (`ro_RxBufSize` of the
     listener or `SER_RXBUF_DEFAULT`; failure → decline), state ACCEPTING, `incoming = 1`,
     owner = listener's opener (or NULL = parked), `open_req` = listener (removed from the
     listener list); `rfcomm_accept_connection(cid)`; open timer `SER_OPEN_TIMEOUT_MS`.
  Pairing/authentication happens below (L2CAP security level set by P3 via
  `gap_set_security_level`) before this event.
- Adoption: `RFCOPEN` with `BTRFCF_LISTEN` first looks for a parked OPEN channel with a
  matching address: if found, the channel's owner becomes the opener, the park timer is
  removed, the request completes at once (handle, address, max frame). The data received while
  parked is in the ring.
- Park timeout → `ser_chan_disconnect` with `close_reason = BTERR_TIMEOUT`.
- `const struct CoreProfile ser_spp_profile`: name `"SPP"`, SDP record creator above, service
  class `0x1101`, `connect = ser_spp_profile_connect`, `disconnect =
  ser_spp_profile_disconnect`, no auto-reconnect.
  - `BTErr ser_spp_profile_connect(const bd_addr_t addr)` → `BTERR_UNSUPPORTED`: an RFCOMM
    channel without an owner is useless; serial links are opened with `BTCMD_RFCOPEN` (§14 C5).
  - `void ser_spp_profile_disconnect(const bd_addr_t addr)` → every channel to `addr`:
    `close_reason = BTERR_DISCONNECTED`, `ser_chan_disconnect`.

### 4.9 Outgoing connection (`ser_spp.c`)

- `BTErr ser_spp_connect(struct SerChannel *ch)` — preconditions checked by `ser_cmd_open`:
  `hci_get_state() == HCI_STATE_WORKING` (`hci.h`) else `BTERR_POWEROFF`.
  - `ch->server_channel != 0` → `ser_spp_create(ch)`.
  - else: `ch->sdp_reg.callback = ser_spp_sdp_ready; ch->sdp_reg.context = ch;`
    `sdp_client_register_query_callback(&ch->sdp_reg)` (`classic/sdp_client.h`), state
    SDP_WAIT. The SDP client is shared with P3/P4/P6; registering the callback is the only
    queue-safe way (R4).
- `static void ser_spp_sdp_ready(void *context)`: ZOMBIE → free, return. Else
  `g.sdp_active = ch; g.sdp_found_channel = 0;` then
  `sdp_client_query_rfcomm_channel_and_name_for_service_class_uuid(ser_spp_sdp_handler, addr,
  uuid16)` or `..._for_uuid128(..., uuid128)` (`classic/sdp_client_rfcomm.h`); state
  SDP_QUERY. A non-zero return (`SDP_QUERY_BUSY` cannot happen inside the callback, but any
  error) → `ser_chan_finish(ch, BTERR_CONNFAIL)`.
- `static void ser_spp_sdp_handler(uint8_t type, uint16_t chn, uint8_t *packet, uint16_t size)`:
  - `SDP_EVENT_QUERY_RFCOMM_SERVICE`: first result wins: `g.sdp_found_channel =
    sdp_event_query_rfcomm_service_get_rfcomm_channel(p)`, copy
    `sdp_event_query_rfcomm_service_get_name(p)` (truncated to 31 chars).
  - `SDP_EVENT_QUERY_COMPLETE`: `ch = g.sdp_active; g.sdp_active = NULL`. ZOMBIE → free.
    Status ≠ 0 → finish `BTERR_CONNFAIL` (`ERROR_CODE_PAGE_TIMEOUT` etc. through
    `ser_map_status`). No channel → finish `BTERR_NOSERVICE`. Else `ser_spp_create(ch)`.
- `static void ser_spp_create(struct SerChannel *ch)`:
  `rfcomm_create_channel_with_initial_credits(ser_packet_handler, addr, server_channel,
  SER_INITIAL_CREDITS, &cid)` (`classic/rfcomm.h`); store cid; state CONNECTING. Non-zero
  status → `ser_chan_finish(ch, ser_map_status(status))`. BTstack emits the opened event
  from the run loop, never inside this call; `ser_on_opened` still falls back to
  `g.creating` (the slot being created) if the cid is unknown, for safety.
- Open timer (`ro_Timeout`, 0 = `SER_OPEN_TIMEOUT_MS`) covers SDP + paging + pairing + DLC
  setup. Expiry → cancellation as in §4.3, `open_req` completes with `BTERR_TIMEOUT`.

### 4.10 Command handlers (`ser_cmd.c`)

All run on the BT task, called by P7's dispatcher with a request already validated as an
`IOBTReq` (R1). Completion through `dev_reply(io, BTErr)` (P7; maps `BTErr` to `io_Error`).
`opener` = `dev_req_opener(io)` (R1).

- `void ser_cmd_open(struct IOBTReq *io)` — `io_Data` → `struct BTRfcOpen`,
  `io_Length >= sizeof` else `IOERR_BADLENGTH`; `ro_Version != BTRFC_OPEN_VERSION` →
  `BTERR_BADPARAM`.
  - `BTRFCF_LISTEN`: try adoption (§4.8); else append to `listeners`. It stays pending until
    an incoming connection, `AbortIO`, opener close, or `ro_Timeout` (if non-zero) expires:
    the deadline is kept in `ro_Deadline` and checked by one shared 1-second BTstack timer
    (§9.5 note).
  - Connect: `ser_chan_alloc` (none → `BTERR_NORESOURCES`), `ser_ring_alloc` with
    `ro_RxBufSize` clamped to `[SER_RXBUF_MIN, SER_RXBUF_MAX]` (0 → default; failure →
    `BTERR_NOMEM`), copy address (`iobt_Address`), uuid/channel, owner, `open_req = io`, start
    open timer, `ser_spp_connect`.
- `void ser_cmd_close(struct IOBTReq *io)` — handle from `iobt_Handle`; unknown →
  `BTERR_BADHANDLE`. Pending reads complete `IOERR_ABORTED`; waits complete with status.
  CLOSED → free, complete `0`. Connecting states → cancel (§4.3), complete `0` at once (the
  slot becomes ZOMBIE). OPEN → `close_req = io`; writes pending → DRAINING with drain timer;
  else `ser_chan_disconnect`. Drain timer expiry → pending writes complete `IOERR_ABORTED`,
  disconnect. Before disconnecting, if the client cleared RTC, the MSC is already sent.
- `void ser_cmd_setparams(struct IOBTReq *io)` — `io_Data` → `struct BTRfcParams` (§9.5).
  Applies `rp_Set` in this order: `BTRFCP_RXBUF` (`ser_ring_resize`, keeps data; smaller than
  data or `< 2*max_frame` → `BTERR_BADPARAM`), `BTRFCP_CLEARRX` (`ser_ring_clear`, clears
  `BTRFC_LS_OVERRUN`), `BTRFCP_RXPAUSE`/`BTRFCP_RXRESUME` (both set → `BTERR_BADPARAM`),
  `BTRFCP_MODEM` (`modem_out = rp_ModemOut & BTRFC_MS_MASK_OUT`;
  `rfcomm_send_modem_status(cid, modem_out | 0x01)` — bit 0 is the EA bit),
  `BTRFCP_PORT` (`rfcomm_send_port_configuration(cid, baud, databits, stop, parity, flow)`;
  values validated, data bits passed as the raw RPN code 0..3 because BTstack's
  `RPN_DATA_BITS_*` enum is all zeros: §14 C9), `BTRFCP_QUERYPEER`
  (`rfcomm_query_port_configuration`; the answer arrives later as a change), `BTRFCP_LINE`
  (`rp_LineOut` → `LINE_STATUS_*`, `rfcomm_send_local_line_status`; if BTstack has one pending,
  stored in `line_out_pending`). Port/modem/line actions on a channel that is not OPEN →
  `BTERR_NOTCONNECTED` (after nothing was applied: validation first). Then:
  - without `BTRFCP_WAIT`: `ser_fill_status(ch, rp)` and complete `0`;
  - with `BTRFCP_WAIT`: if `ch->seq != rp_Seq` or state is CLOSED → fill and complete now;
    else append to `waits`.
  `rp_Set == 0` is a pure status query.
- `void ser_fill_status(struct SerChannel *ch, struct BTRfcParams *rp)` — `rp_State`,
  `rp_ModemIn`, `rp_ModemOut`, `rp_LineIn` (then `ch->line_in = 0`), `rp_Peer`
  (`peer_cfg`), `rp_MaxFrame`, `rp_RxAvail = ser_ring_count`, `rp_TxPending` (bytes in
  `writes` not yet sent), `rp_RxBytes`, `rp_TxBytes`, `rp_Seq = ch->seq`, `rp_RxBufSize`.
- `void ser_chan_changed(struct SerChannel *ch)` (`ser_channel.c`) — `seq++` (skip 0), fill and
  complete every request in `waits`.
- `void ser_cmd_read(struct IOBTReq *io)` — handle check; `io_Length == 0` → complete `0`.
  Ring not empty → copy `min(count, io_Length)` (`ser_ring_get`), complete `0`,
  `ser_chan_grant_credits`. Ring empty: CLOSED → `BTERR_NOTCONNECTED`; else append to
  `reads`. **Stream semantics:** a read completes as soon as at least one byte is available,
  with `io_Actual` ≤ `io_Length` (§14 C2).
- `void ser_cmd_write(struct IOBTReq *io)` — handle check; `io_Length == 0` → complete `0`;
  `io_Length == (ULONG)-1` → `IOERR_BADLENGTH` (no NUL-terminated mode at this level);
  not OPEN → `BTERR_NOTCONNECTED`; append to `writes`, `io_Actual = 0`, `ser_chan_kick_tx`.
- `void ser_cmd_abort(struct IOBTReq *io)` — the abort hook (R1), on the BT task. Finds the
  request in listeners / `open_req` / `reads` / `writes` / `waits` / `close_req`:
  read/wait/listener → remove, `IOERR_ABORTED`; write → remove, `IOERR_ABORTED`, `io_Actual` =
  bytes sent (if it is the head and partly sent, `tx_offset = 0` for the next write);
  `open_req` → cancel the channel (§4.3), `IOERR_ABORTED`; `close_req` → not abortable
  (ignored: the close finishes quickly). Not found → nothing (already completed).
- `void ser_opener_closed(const void *opener)` (R1) — every channel owned by `opener`:
  requests complete `IOERR_ABORTED`, then as `RFCCLOSE` without drain (disconnect, owner NULL,
  freed on close). Listeners of that opener are removed with `IOERR_ABORTED`.
- `const struct DevHandler ser_dev_handlers[]` — `{ BTCMD_RFCOPEN, ser_cmd_open,
  ser_cmd_abort }`, `{ BTCMD_RFCCLOSE, ser_cmd_close, ser_cmd_abort }`, `{ BTCMD_RFCSETPARAMS,
  ser_cmd_setparams, ser_cmd_abort }`, `{ CMD_READ, ser_cmd_read, ser_cmd_abort }`,
  `{ CMD_WRITE, ser_cmd_write, ser_cmd_abort }`, `{ 0, NULL, NULL }`.
- `void ser_get_info(struct SerInfo *info)` — for `C:BoingTooth INFO` / `BTCMD_GETINFO`
  (P7): number of channels per state, per channel address, server channel, state, incoming,
  rx/tx byte counters, ring fill, `credits_out`.

### 4.11 Events posted (`dev_post_event`, P7)

| Event | When | Fields |
|---|---|---|
| `BTEV_RFC_INCOMING` | an incoming channel was accepted and parked (no listener) | address, `rfc.Channel` (our server channel), `rfc.Handle = 0` |
| `BTEV_RFC_OPENED` | a channel reached OPEN with an owner (outgoing, listen, adoption) | address, handle, `rfc.Channel`, `rfc.Incoming`, `rfc.MaxFrame` |
| `BTEV_RFC_CLOSED` | an OPEN channel closed (any reason) | address, handle, `rfc.Reason` (`BTErr`) |

Modem/line/port changes are **not** events: they are per-handle and reported through
`BTRFCP_WAIT` (§14 C1). Events let the preferences program and `C:BoingTooth` show serial
activity and let a program notice an incoming caller.

### 4.12 Logging

Module tag `"SER"`. INFO: open/close/accept/decline with address and reason; DEBUG: credits
granted, frames sent; ERROR: unexpected BTstack status. Never logs payload bytes.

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

Functions:
- `BOOL ser_conf_load(struct SerUnitConf *conf, ULONG unit)` — opens the file (missing file →
  defaults), finds the line for `unit`, fills `conf`. Bad syntax on that line → logs nothing
  (no console), returns FALSE.
- `BOOL ser_conf_resolve_paired(struct SerUnit *u)` — for `PAIRED=n`: `BTCMD_LISTPAIRED`
  (synchronous `DoIO` in the unit process), picks the n-th classic (BR/EDR) record, preferring
  the order P3 returns (stable, R7). Records that advertise SPP (if P3 reports profiles) are
  not filtered: the index counts all classic records, so it does not change when SDP data is
  missing.
- `BOOL ser_conf_parse_addr(CONST_STRPTR s, UBYTE addr[6])`,
  `BOOL ser_conf_parse_uuid(CONST_STRPTR s, struct SerUnitConf *conf)`.

### 5.2 Structures (`btserial.h`)

```c
#define SER_MAX_UNITS        16
#define SER_RBUF_MIN         64
#define SER_RBUF_MAX         (1024UL * 1024UL)
#define SER_PUMP_MAX         1024    /* bytes per receive-pump CMD_READ */
#define SER_PUMP_MIN         64      /* pump only if this much ring space is free */
#define SER_TX_CHUNK         1024    /* bytes per CMD_WRITE to boingtooth.device */
#define SER_TX_INFLIGHT      2       /* concurrent CMD_WRITEs towards boingtooth.device */
#define SER_DEFAULT_BAUD     9600
#define SER_DEFAULT_BRKTIME  250000
#define SER_UNIT_PRI         3       /* unit process priority */

enum SerLinkState { SER_LS_IDLE, SER_LS_OPENING, SER_LS_UP, SER_LS_CLOSING, SER_LS_DOWN };

struct SerUnitConf {
    UBYTE  addr[6]; UBYTE any_addr; UBYTE listen; UBYTE channel; UBYTE use_uuid128;
    UWORD  uuid16;  UBYTE uuid128[16];
    UWORD  paired_index; UBYTE cd_mode; UBYTE pad;
    ULONG  timeout_s, reconnect_s, rxbuf, linkbuf;
};

struct SerUnit {
    struct Unit        unit;          /* MsgPort used for queued client requests */
    struct SignalSemaphore lock;      /* guards everything below touched by BeginIO/AbortIO */
    ULONG              number;
    UWORD              opencnt;
    UBYTE              exclusive, sevenwire;
    struct Process    *proc;
    struct SerUnitConf conf;
    /* serial parameters (current) */
    ULONG  ctlchar, rbuflen, extflags, baud, brktime;
    struct IOTArray termarray; UBYTE term_bitmap[32];
    UBYTE  readlen, writelen, stopbits, serflags;
    /* receive */
    struct SerRing ring;
    struct MinList reads, writes, breaks;   /* client requests (IOExtSer) */
    UWORD  status;            /* sticky IO_STATF_OVERRUN / WROTEBREAK, cleared by QUERY */
    UBYTE  pending_rx_error;  /* SerErr_ParityErr / SerErr_LineErr for the next read */
    UBYTE  tx_xoff;           /* remote sent xOFF (IO_STATF_XOFFWRITE) */
    UBYTE  rx_xoff_sent;      /* we sent xOFF (IO_STATF_XOFFREAD) */
    UBYTE  stopped;           /* CMD_STOP in force */
    UBYTE  rts_off;           /* 7-wire: RTR dropped by us */
    UBYTE  break_active;      /* a break is being timed */
    /* link (unit process only) */
    enum SerLinkState link;
    struct MsgPort  *btport;          /* replies from boingtooth.device */
    struct IOBTReq  *ctl_req;         /* RFCOPEN / RFCCLOSE / RFCSETPARAMS (actions) */
    struct IOBTReq  *wait_req;        /* RFCSETPARAMS with BTRFCP_WAIT */
    struct IOBTReq  *pump_req;        /* CMD_READ */
    struct IOBTReq  *tx_req[SER_TX_INFLIGHT];
    struct BTRfcOpen   open_args;
    struct BTRfcParams ctl_params, wait_params;
    UBYTE  *pump_buf;
    ULONG   handle;
    UBYTE   modem_in, modem_out;      /* cached for SDCMD_QUERY */
    struct timerequest *timer_req;    /* break, reconnect */
    struct MsgPort  *timerport;
    ULONG   sig_wake;                 /* BeginIO/AbortIO -> unit process */
    ULONG   rx_bytes, tx_bytes;
};

struct SerDevBase {
    struct Library     lib;
    BPTR               seglist;
    struct ExecBase   *sysbase;
    struct Library    *dosbase, *utilitybase;
    struct SignalSemaphore lock;      /* unit table, open/close */
    struct SerUnit    *units[SER_MAX_UNITS];
};
```

### 5.3 Device vectors (`ser_dev.c`)

- ROMTag: `RTF_AUTOINIT`, `NT_DEVICE`, name `"btserial.device"`, version/revision from P7's
  common version header, `idString` with date. `-nostartfiles`, no C library.
- `struct Library *ser_dev_init(struct SerDevBase *base, BPTR seglist, struct ExecBase *sys)` —
  stores bases, opens `dos.library` 37 and `utility.library` 37 (OS 3.1), `InitSemaphore`.
- `void ser_dev_open(struct IOExtSer *io, ULONG unit, ULONG flags, struct SerDevBase *base)` —
  `io_Message.mn_Length < sizeof(struct IOExtSer)` → `IOERR_OPENFAIL`. `unit >= SER_MAX_UNITS` → `IOERR_OPENFAIL`. Under `base->lock`:
  - unit not open: `ser_unit_create(base, unit, io)` (§5.4) waits for the unit process to be
    ready; failure → `IOERR_OPENFAIL` (or the error the process reported).
  - unit open exclusively, or this open is not `SERF_SHARED` → `io_Error = SerErr_DevBusy`.
  - `opencnt++`, `lib_OpenCnt++`, clear `LIBF_DELEXP`; copy the unit's current parameters into
    the request (`io_CtlChar`, `io_RBufLen`, `io_ExtFlags`, `io_Baud`, `io_BrkTime`,
    `io_TermArray`, `io_ReadLen`, `io_WriteLen`, `io_StopBits`, `io_SerFlags` with the caller's
    `SERF_SHARED`/`SERF_7WIRE` kept), `io_Unit = &u->unit`, `io_Error = 0`.
  Open blocks while the unit process starts (it waits on a reply, which breaks the Forbid that
  Exec holds around the Open vector: accepted practice for devices that start a task).
- `BPTR ser_dev_close(struct IOExtSer *io, struct SerDevBase *base)` — `opencnt--`; last close:
  `ser_unit_destroy(u)` (process drops RTC, closes the link, frees everything, exits).
  `lib_OpenCnt--`; delayed expunge if flagged.
- `BPTR ser_dev_expunge(struct SerDevBase *base)` — only with `lib_OpenCnt == 0`.
- `void ser_dev_beginio(struct IOExtSer *io, struct SerDevBase *base)` — caller context.
  `io_Message.mn_Node.ln_Type = NT_MESSAGE; io_Error = 0;` then:
  - **immediate** (done here, honouring `IOF_QUICK`: if quick, return without `ReplyMsg`):
    `SDCMD_QUERY`, `NSCMD_DEVICEQUERY`, `CMD_INVALID`/unknown (`IOERR_NOCMD`), `CMD_UPDATE`
    (`IOERR_NOCMD`, as the ROM `serial.device`), `CMD_READ` when it can be satisfied entirely
    from the ring and no read is queued (`ser_io_try_read` under `lock`).
  - everything else: clear `IOF_QUICK`, `PutMsg(&u->unit.unit_MsgPort, io)`; the port is
    `PA_SIGNAL` to the unit process.
- `LONG ser_dev_abortio(struct IOExtSer *io, struct SerDevBase *base)` — under `lock`: if the
  request is in `reads`/`writes`/`breaks` and is not active → `Remove`, `IOERR_ABORTED`,
  `ReplyMsg`. If active (head write with chunks at `boingtooth.device`, a timed break):
  set `IOSERF_ABORT` in `io_Flags`, `Signal(proc, sig_wake)`; the process aborts its
  `IOBTReq`/timer and replies. Still in the unit port (not yet seen) → `Remove` from the port
  list under `Forbid`, reply `IOERR_ABORTED`. Returns 0.

`NSCMD_DEVICEQUERY` returns `nsdqr_DeviceType = NSDEVTYPE_SERIAL` and the supported command list
(`CMD_RESET, CMD_READ, CMD_WRITE, CMD_CLEAR, CMD_STOP, CMD_START, CMD_FLUSH, SDCMD_QUERY,
SDCMD_BREAK, SDCMD_SETPARAMS, NSCMD_DEVICEQUERY`). `devices/newstyle.h` values are defined in
`btserial.h` if the NDK 3.1 headers lack them.

### 5.4 Unit process (`ser_unit.c`)

- `struct SerUnit *ser_unit_create(struct SerDevBase *base, ULONG unit, struct IOExtSer *io)` —
  allocates `SerUnit` (`MEMF_PUBLIC|MEMF_CLEAR`), sets defaults, `CreateNewProcTags(NP_Entry,
  ser_unit_main, NP_Name, "btserial.device unit N", NP_Priority, SER_UNIT_PRI, NP_StackSize,
  8192)`. A Process is needed because configuration is read with dos.library. Startup message
  (`struct SerStartup`: unit pointer, open flags, result) is sent to the process port; Open
  waits for its reply.
- `void ser_unit_main(void)` — gets the startup message; `ser_conf_load`; creates `btport`,
  `timerport`, opens `timer.device` `UNIT_MICROHZ`, `OpenDevice("boingtooth.device", 0, ...)`
  for each `IOBTReq` (one open, then copies of the request for the other IOBTReqs with
  `io_Device`/`io_Unit` copied, as usual); resolves `PAIRED`; allocates the ring (`RXBUF`) and
  `pump_buf`; initialises the unit port (`PA_SIGNAL`, `sig_wake`); replies the startup with
  0 or the error (failure → cleans up and exits); then `ser_link_start(u)` and the loop:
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
- `void ser_unit_destroy(struct SerUnit *u)` — called by `ser_dev_close` on last close:
  `Signal(proc, SIGBREAKF_CTRL_C)` and waits for the exit handshake (a reply on a temporary
  port, sent with `Forbid` before the process ends). The process: completes every request with
  `IOERR_ABORTED`, `ser_link_shutdown` (MSC with RTC off, `RFCCLOSE`, waits for it, aborts and
  waits for pump/wait/tx), closes devices, frees memory.

### 5.5 Link state machine (`ser_link.c`)

```
 IDLE ──ser_link_open──> OPENING ──RFCOPEN ok──> UP ──RFCOPEN fail──> IDLE (pending writes fail SerErr_NoDSR)
   ^                                              │ pump/tx/wait reply BTERR_NOTCONNECTED,
   │                                              │ or wait shows BTRFC_STATE_CLOSED
   │                                              v
   └──────────── RFCCLOSE reply ──────────── DOWN (issue RFCCLOSE, abort pump/wait/tx)
```

- `void ser_link_start(struct SerUnit *u)` — at unit start: LISTEN units open at once (listen
  `RFCOPEN` with address or `BTRFCF_ANYADDR`, `ro_Timeout = 0`); connect units open at once
  too (so `OpenDevice` followed by a write finds the link coming up).
- `void ser_link_open(struct SerUnit *u)` — fills `open_args` (`BTRFC_OPEN_VERSION`, flags,
  channel, UUID, `ro_Timeout = timeout_s * 1000`, `ro_RxBufSize = linkbuf`), address in
  `iobt_Address`, `SendIO(ctl_req)`, state OPENING.
- On `RFCOPEN` reply: success → `handle = iobt_Handle`, state UP, `modem_out =
  BTRFC_MS_RTC | BTRFC_MS_RTR | BTRFC_MS_DV` (RTR cleared if `rts_off`), send it with
  `BTRFCP_MODEM`, then `ser_link_send_port(u)` (`BTRFCP_PORT` from current parameters, §5.7),
  start the pump and the wait. Failure → IDLE; queued writes complete with `SerErr_NoDSR`;
  LISTEN units re-open immediately; connect units arm the reconnect timer if `RECONNECT > 0`.
- `void ser_link_pump(struct SerUnit *u)` — if UP, no pump outstanding, not `stopped`, and
  `ser_ring_free_space(&u->ring) >= SER_PUMP_MIN`: `CMD_READ`, `io_Length = min(free, SER_PUMP_MAX)`,
  `io_Data = pump_buf`, `SendIO`. On reply with data → `ser_io_receive(u, pump_buf,
  io_Actual)` then pump again. `BTERR_NOTCONNECTED` → `ser_link_down(u)`.
- `void ser_link_wait(struct SerUnit *u)` — `RFCSETPARAMS` with `rp_Set = BTRFCP_WAIT`,
  `rp_Seq` = last seen; on reply: update `modem_in`; `rp_LineIn`: `BTRFC_LS_OVERRUN` →
  `status |= IO_STATF_OVERRUN`, `BTRFC_LS_PARITY` → `pending_rx_error = SerErr_ParityErr`,
  `BTRFC_LS_FRAMING` → `pending_rx_error = SerErr_LineErr`; `rp_State == BTRFC_STATE_CLOSED`
  → `ser_link_down`; 7-wire: CTS may have become active → `ser_io_schedule`; re-issue.
- `void ser_link_send_port(struct SerUnit *u)`, `void ser_link_send_modem(struct SerUnit *u)`,
  `void ser_link_clear_rx(struct SerUnit *u)` — action requests through `ctl_req` (queued in a
  small pending-action bit set if `ctl_req` is busy; executed in order when it returns).
- `void ser_link_write(struct SerUnit *u, int slot, const UBYTE *data, ULONG len)` —
  `CMD_WRITE` on the handle with `tx_req[slot]`.
- `void ser_link_down(struct SerUnit *u)` — state DOWN: abort pump, wait and tx requests
  (`AbortIO` + `WaitIO` when they come back), queued client writes: the active one completes
  with `SerErr_LineErr` (`io_Actual` = sent), the others stay queued for the next connection
  (connect units) or complete `SerErr_NoDSR` (LISTEN units). Client reads stay pending (as with
  an unplugged cable). Issue `RFCCLOSE`; on its reply → IDLE, then: LISTEN → re-open;
  connect → reconnect timer if `RECONNECT > 0`, else wait for a write.
- `void ser_link_shutdown(struct SerUnit *u)` — synchronous: `BTRFCP_MODEM` with RTC/RTR
  cleared ("hang up"), `RFCCLOSE`, waits for all outstanding requests.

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

Receive processing — `void ser_io_receive(struct SerUnit *u, const UBYTE *p, ULONG n)`, under
`lock`, per byte (bulk `CopyMem` when no masking/xON-xOFF/EOF applies to the head read):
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

| serial.device | RPN (`BTRfcParams`) |
|---|---|
| `io_Baud` ∈ {2400, 4800, 7200, 9600, 19200, 38400, 57600, 115200, 230400} | `rp_Baud` = `BTRFC_BAUD_*` code 0..8; other rates keep the last code (initially 9600) |
| `io_WriteLen` 5..8 | `rp_DataBits` 5..8 (device converts to RPN code 0..3) |
| `io_StopBits` 1 / 2 | `rp_StopBits` 1 / 2 (RPN "1.5" bit) |
| `SERF_PARTY_ON` + `SERF_PARTY_ODD`; `SEXTF_MSPON` + `SEXTF_MARK` | `BTRFC_PARITY_ODD/EVEN/MARK/SPACE`, else `NONE` |
| `SERF_XDISABLED` clear | `rp_FlowCtl |= BTRFC_FC_XONXOFF_IN | BTRFC_FC_XONXOFF_OUT` |
| `SERF_7WIRE` | `rp_FlowCtl |= BTRFC_FC_RTR_IN | BTRFC_FC_RTR_OUT` |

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
- Latency: one extra Exec message hop per direction (unit process ↔ `boingtooth.device`),
  measured in F5 (no numbers before then).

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

## 7. BTstack APIs and events used (device side only)

| File (`third_party/btstack/src/`) | Used |
|---|---|
| `classic/rfcomm.h` / `.c` | `rfcomm_register_service_with_initial_credits`, `rfcomm_unregister_service`, `rfcomm_accept_connection`, `rfcomm_decline_connection`, `rfcomm_create_channel_with_initial_credits`, `rfcomm_disconnect`, `rfcomm_grant_credits`, `rfcomm_request_can_send_now_event`, `rfcomm_reserve_packet_buffer`, `rfcomm_get_outgoing_buffer`, `rfcomm_send_prepared`, `rfcomm_send_modem_status`, `rfcomm_send_local_line_status`, `rfcomm_send_port_configuration`, `rfcomm_query_port_configuration`, `rfcomm_get_max_frame_size`, `rfcomm_event_port_configuration_get_*` |
| `btstack_defines.h`, `btstack_event.h` | `RFCOMM_DATA_PACKET`, `HCI_EVENT_PACKET`, `RFCOMM_EVENT_CHANNEL_OPENED/CLOSED/INCOMING_CONNECTION/REMOTE_LINE_STATUS/REMOTE_MODEM_STATUS/PORT_CONFIGURATION/CAN_SEND_NOW`, `SDP_EVENT_QUERY_RFCOMM_SERVICE`, `SDP_EVENT_QUERY_COMPLETE` and their getters |
| `classic/spp_server.h` | `spp_create_sdp_record` |
| `classic/sdp_util.h` | `de_get_len` |
| `classic/sdp_client.h` | `sdp_client_register_query_callback` |
| `classic/sdp_client_rfcomm.h` | `sdp_client_query_rfcomm_channel_and_name_for_service_class_uuid`, `..._for_uuid128` |
| `btstack_run_loop.h` | `btstack_run_loop_set_timer`, `_set_timer_handler`, `_set_timer_context`, `_add_timer`, `_remove_timer`, `_get_time_ms` |
| `hci.h` | `hci_get_state` |
| `bluetooth.h` | `LINE_STATUS_*`, `MODEM_STATUS_*`, `RPN_*`, error codes |
| `bluetooth_sdp.h` | `BLUETOOTH_SERVICE_CLASS_SERIAL_PORT` |

Not used: `rfcomm_send` (we coalesce with the prepared-buffer API), ERTM, `rfcomm_init` (P3).

---

## 8. Error handling summary

- Every BTstack call's status is checked; mapping in §4.4.
- Out of memory for a ring → request fails `BTERR_NOMEM`; nothing half-allocated.
- Remote ignoring credits → overrun handling (§4.6), never a buffer overrun.
- Opener vanishing → `ser_opener_closed` (R1).
- Power off/HCI reset → BTstack closes the L2CAP channels and emits
  `RFCOMM_EVENT_CHANNEL_CLOSED`/`_OPENED(status)`; channels finish normally; listeners stay
  pending (they work again after power on). `RFCOPEN` connect while not `HCI_STATE_WORKING` →
  `BTERR_POWEROFF`.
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

## 9. Headers

### 9.1 `src/serial/ser.h` (exact)

```c
/* SPDX-License-Identifier: MPL-2.0 */
#ifndef BT_SER_H
#define BT_SER_H

#include <exec/types.h>
#include "common/errors.h"
#include "device/dispatch.h"

struct SerChanInfo {
    UBYTE  Address[6];
    UBYTE  ServerChannel;
    UBYTE  State;          /* BTRFC_STATE_* */
    UBYTE  Incoming;
    UBYTE  Parked;
    UBYTE  CreditsOut;
    UBYTE  Pad;
    ULONG  RxBytes, TxBytes, RxBuffered, RxBufSize;
};

#define SER_INFO_MAX 8

struct SerInfo {
    UWORD  NumChannels;
    UWORD  NumListeners;
    struct SerChanInfo Chan[SER_INFO_MAX];
};

BTErr ser_init(void);
void  ser_shutdown(void);
void  ser_opener_closed(const void *opener);
void  ser_get_info(struct SerInfo *info);

extern const struct DevHandler ser_dev_handlers[];

#endif
```

### 9.2 `src/serial/ser_internal.h`

Contains §3 verbatim plus the prototypes of §4 (`ser_chan_*`, `ser_spp_*`, `ser_cmd_*`,
`ser_packet_handler`, `ser_map_status`, `ser_fill_status`, `ser_rpn_to_cfg`), `extern struct
SerGlobals ser_g;`. Includes `btstack.h` pieces: `classic/rfcomm.h`, `classic/sdp_client.h`,
`classic/sdp_client_rfcomm.h`, `classic/spp_server.h`, `btstack_run_loop.h`, `hci.h`,
`core/core.h`, `devices/boingtooth.h`, `ser_ring.h`.

### 9.3 `src/serial/ser_ring.h` (exact)

```c
/* SPDX-License-Identifier: MPL-2.0 */
#ifndef BT_SER_RING_H
#define BT_SER_RING_H

#include <exec/types.h>

struct SerRing {
    UBYTE *buf;
    ULONG  size;   /* bytes allocated */
    ULONG  head;   /* next write position */
    ULONG  tail;   /* next read position */
    ULONG  count;  /* bytes stored */
};

BOOL  ser_ring_alloc(struct SerRing *r, ULONG size);     /* AllocMem MEMF_PUBLIC */
void  ser_ring_free(struct SerRing *r);
BOOL  ser_ring_resize(struct SerRing *r, ULONG size);    /* keeps data; FALSE: unchanged */
void  ser_ring_clear(struct SerRing *r);
ULONG ser_ring_put(struct SerRing *r, const UBYTE *src, ULONG len);  /* returns bytes stored */
ULONG ser_ring_get(struct SerRing *r, UBYTE *dst, ULONG len);        /* returns bytes taken */
ULONG ser_ring_contig(const struct SerRing *r, UBYTE **p);           /* readable run at tail */
void  ser_ring_skip(struct SerRing *r, ULONG len);

#define ser_ring_count(r) ((r)->count)
#define ser_ring_free_space(r) ((r)->size - (r)->count)

#endif
```

`ser_ring_free` frees the memory; free space is `ser_ring_free_space`. Not thread-safe: callers serialise (BT task; btserial unit lock).

### 9.4 `btserial/btserial.h`

Contains §5.2 verbatim, the startup message `struct SerStartup { struct Message msg; struct
SerUnit *unit; struct IOExtSer *io; LONG result; }`, `newstyle.h` fallbacks (`NSCMD_DEVICEQUERY
0x4000`, `NSDEVTYPE_SERIAL 11`, `struct NSDeviceQueryResult`), and prototypes of §5.1, §5.3–5.6
(`ser_dev_*`, `ser_unit_*`, `ser_link_*`, `ser_io_*`, `ser_conf_*`). Includes
`devices/serial.h`, `devices/timer.h`, `devices/boingtooth.h`, `../src/serial/ser_ring.h`.

### 9.5 Section for `include/devices/boingtooth.h` (text P7 pastes; command numbers, `BTEV_*` codes and `BTERR_*` values are P7's)

```c
/* ---- RFCOMM / serial (P5) ------------------------------------------------ */

/* BTCMD_RFCOPEN: io_Data = struct BTRfcOpen, io_Length = sizeof(struct BTRfcOpen).
   In:  iobt_Address (connect: remote; listen: remote filter unless BTRFCF_ANYADDR).
   Out: iobt_Handle, iobt_Address (the peer), fields marked "out". */
#define BTRFC_OPEN_VERSION   1

#define BTRFCF_LISTEN        0x0001   /* wait for an incoming connection to our SPP server */
#define BTRFCF_ANYADDR       0x0002   /* listen: accept any (paired or newly paired) address */
#define BTRFCF_UUID128       0x0004   /* connect: SDP search uses ro_Uuid128 */

struct BTRfcOpen {
    UWORD ro_Version;        /* BTRFC_OPEN_VERSION */
    UWORD ro_Flags;          /* BTRFCF_* */
    UBYTE ro_Channel;        /* in: remote server channel, 0 = SDP lookup; out: channel used */
    UBYTE ro_Pad0;
    UWORD ro_Uuid16;         /* SDP service class, 0 = 0x1101 (SPP) */
    UBYTE ro_Uuid128[16];
    ULONG ro_Timeout;        /* ms; 0 = default (connect 30000, listen: none) */
    ULONG ro_RxBufSize;      /* device-side receive ring; 0 = 16384; 2048..65536 */
    UWORD ro_MaxFrame;       /* out: RFCOMM max frame size */
    UBYTE ro_Incoming;       /* out: 1 if the remote connected to us */
    UBYTE ro_Pad1;
    char  ro_ServiceName[32];/* out: SDP service name, NUL-terminated, may be empty */
    ULONG ro_Deadline;       /* private to boingtooth.device (listen timeout), set to 0 */
};

/* BTCMD_RFCCLOSE: iobt_Handle. Queued writes are sent first (at most 2 s), then the
   channel is closed. The handle is invalid afterwards. */

/* CMD_READ on iobt_Handle: completes as soon as >= 1 byte is available, io_Actual <=
   io_Length. Error BTERR_NOTCONNECTED when the channel closed and nothing is buffered.
   CMD_WRITE on iobt_Handle: completes when all bytes are handed to the stack.
   io_Length == -1 is not supported (IOERR_BADLENGTH). */

/* BTCMD_RFCSETPARAMS: iobt_Handle, io_Data = struct BTRfcParams.
   Applies the actions in rp_Set, then returns the channel status (always).
   rp_Set == 0 is a pure status query. With BTRFCP_WAIT the request completes only when
   the channel's change sequence differs from rp_Seq (modem/line/port change, close). */
#define BTRFC_PARAMS_VERSION 1

#define BTRFCP_PORT      0x0001  /* send RPN with rp_Port */
#define BTRFCP_MODEM     0x0002  /* send MSC with rp_ModemOut */
#define BTRFCP_LINE      0x0004  /* send RLS with rp_LineOut */
#define BTRFCP_RXBUF     0x0008  /* resize device ring to rp_RxBufSize */
#define BTRFCP_CLEARRX   0x0010  /* discard buffered received data */
#define BTRFCP_RXPAUSE   0x0020  /* stop granting credits */
#define BTRFCP_RXRESUME  0x0040  /* grant credits again */
#define BTRFCP_QUERYPEER 0x0080  /* ask the remote for its port configuration (RPN query) */
#define BTRFCP_WAIT      0x8000  /* complete on change (see above) */

/* RPN baud codes (= RFCOMM / BTstack rpn_baud_t) */
#define BTRFC_BAUD_2400   0
#define BTRFC_BAUD_4800   1
#define BTRFC_BAUD_7200   2
#define BTRFC_BAUD_9600   3
#define BTRFC_BAUD_19200  4
#define BTRFC_BAUD_38400  5
#define BTRFC_BAUD_57600  6
#define BTRFC_BAUD_115200 7
#define BTRFC_BAUD_230400 8

#define BTRFC_PARITY_NONE  0
#define BTRFC_PARITY_ODD   1
#define BTRFC_PARITY_EVEN  2
#define BTRFC_PARITY_MARK  3
#define BTRFC_PARITY_SPACE 4

#define BTRFC_FC_XONXOFF_IN  0x01   /* = RPN flow-control bits */
#define BTRFC_FC_XONXOFF_OUT 0x02
#define BTRFC_FC_RTR_IN      0x04
#define BTRFC_FC_RTR_OUT     0x08
#define BTRFC_FC_RTC_IN      0x10
#define BTRFC_FC_RTC_OUT     0x20

/* modem signals (= RFCOMM MSC bits, EA bit excluded) */
#define BTRFC_MS_FC   0x02
#define BTRFC_MS_RTC  0x04   /* DTR/DSR */
#define BTRFC_MS_RTR  0x08   /* RTS/CTS */
#define BTRFC_MS_IC   0x40   /* RI */
#define BTRFC_MS_DV   0x80   /* DCD */
#define BTRFC_MS_DEFAULT (BTRFC_MS_RTC | BTRFC_MS_RTR | BTRFC_MS_DV)

/* line status */
#define BTRFC_LS_OVERRUN 0x01
#define BTRFC_LS_PARITY  0x02
#define BTRFC_LS_FRAMING 0x04

#define BTRFC_STATE_CONNECTING 1
#define BTRFC_STATE_OPEN       2
#define BTRFC_STATE_CLOSING    3
#define BTRFC_STATE_CLOSED     4

struct BTRfcPortCfg {
    UBYTE pc_Baud;       /* BTRFC_BAUD_* */
    UBYTE pc_DataBits;   /* 5..8 */
    UBYTE pc_StopBits;   /* 1 or 2 (2 means 1.5 with 5 data bits) */
    UBYTE pc_Parity;     /* BTRFC_PARITY_* */
    UBYTE pc_FlowCtl;    /* BTRFC_FC_* */
    UBYTE pc_Xon, pc_Xoff;
    UBYTE pc_Valid;      /* 0: nothing received yet; 1: set by remote RPN command;
                            2: remote's answer to BTRFCP_QUERYPEER */
};

struct BTRfcParams {
    UWORD rp_Version;          /* BTRFC_PARAMS_VERSION */
    UWORD rp_Set;              /* BTRFCP_* */
    struct BTRfcPortCfg rp_Port;   /* in, for BTRFCP_PORT (pc_Valid ignored) */
    UBYTE rp_ModemOut;         /* in (BTRFCP_MODEM) and out: our signals */
    UBYTE rp_LineOut;          /* in (BTRFCP_LINE): BTRFC_LS_* */
    UWORD rp_Seq;              /* in (BTRFCP_WAIT): last seen; out: current */
    ULONG rp_RxBufSize;        /* in (BTRFCP_RXBUF) and out */
    /* out */
    UBYTE rp_State;            /* BTRFC_STATE_* */
    UBYTE rp_ModemIn;          /* remote signals */
    UBYTE rp_LineIn;           /* remote RLS + local overrun since last report */
    UBYTE rp_Pad;
    UWORD rp_MaxFrame;
    UWORD rp_Pad2;
    struct BTRfcPortCfg rp_Peer;   /* last port configuration from the remote */
    ULONG rp_RxAvail;          /* bytes buffered in boingtooth.device */
    ULONG rp_TxPending;        /* bytes in queued writes not yet sent */
    ULONG rp_RxBytes, rp_TxBytes;
};

/* events (struct BTEvent union member "rfc"; codes chosen by P7) */
/* BTEV_RFC_INCOMING: Address, rfc.Channel                                    */
/* BTEV_RFC_OPENED:   Address, Handle, rfc.Channel, rfc.Incoming, rfc.MaxFrame */
/* BTEV_RFC_CLOSED:   Address, Handle, rfc.Reason                              */
struct BTEventRfc {
    UBYTE Channel;
    UBYTE Incoming;
    UWORD MaxFrame;
    LONG  Reason;        /* BTERR_* */
};
```

`ro_Deadline` exists so a listen timeout needs no per-request timer: `ser_cmd_open` stores the
absolute `btstack_run_loop_get_time_ms()` deadline there and one 1-second BTstack timer, armed
only while listeners with deadlines exist, completes expired ones with `BTERR_TIMEOUT`.

---

## 10. Required `BTErr` / `io_Error` codes (P7, `src/common/errors.h`)

`BTERR_BADPARAM`, `BTERR_BADHANDLE`, `BTERR_NOMEM`, `BTERR_NORESOURCES`, `BTERR_NOTCONNECTED`,
`BTERR_DISCONNECTED`, `BTERR_TIMEOUT`, `BTERR_AUTH`, `BTERR_REFUSED`, `BTERR_CONNFAIL`,
`BTERR_NOSERVICE`, `BTERR_POWEROFF`, `BTERR_UNSUPPORTED`, `BTERR_BUSY`; plus Exec
`IOERR_ABORTED`, `IOERR_BADLENGTH`, `IOERR_NOCMD`.

---

## 11. Naming

DESIGN §3: prefix `ser_`. To keep the two binaries apart (both link `ser_ring.c`):
device side `ser_chan_*`, `ser_spp_*`, `ser_cmd_*`, `ser_packet_handler`, `ser_map_status`,
`ser_fill_status`, `ser_rpn_to_cfg`, `ser_init/shutdown/opener_closed/get_info`;
btserial side `ser_dev_*`, `ser_unit_*`, `ser_link_*`, `ser_io_*`, `ser_conf_*`; shared
`ser_ring_*`. No name exists in both binaries except `ser_ring_*`.

---

## 12. Requirements on other packages

- **R1 (P7, dispatch — §6.5):** `struct DevHandler { UWORD Command; void (*Handler)(struct
  IOBTReq *); void (*Abort)(struct IOBTReq *); }`; `AbortIO` on `boingtooth.device` is passed to
  the owning package's `Abort` on the BT task. `dev_reply(struct IOBTReq *, BTErr)`;
  `const void *dev_req_opener(struct IOBTReq *)` giving a per-`OpenDevice` identity;
  `pkg_opener_closed(opener)` called for P4/P5/P6 on `CloseDevice` (on the BT task, before the
  close returns). Dispatch routes **all** `CMD_READ`/`CMD_WRITE` to P5 (no other package uses
  them), and never treats them as quick.
- **R2 (P3):** `BOOL core_device_is_paired(const bd_addr_t addr)`; `core_register_profile`
  accepting `ser_spp_profile` (name, service class, SDP record creator with
  `(UBYTE *buf, UWORD size, ULONG handle)`, connect/disconnect callbacks, auto-reconnect
  flag); registers/unregisters the SDP record according to the P7 setting "serial port
  service" (default on); security level for incoming RFCOMM: authentication required
  (`gap_set_security_level(LEVEL_2)`), pairing triggered by outgoing connects handled by P3's
  pairing events.
- **R3 (P3 + P6):** RFCOMM server channel numbers in `core.h`: `CORE_RFCOMM_CHANNEL_SPP = 1`,
  `CORE_RFCOMM_CHANNEL_HFP_AG = 2`. P6 uses its constant for `hfp_ag_init` and its SDP record.
- **R4 (P3, P4, P6):** every SDP client query starts from a `sdp_client_register_query_callback`
  callback (never directly), otherwise concurrent packages get `SDP_QUERY_BUSY`.
- **R5 (P7, public header):** paste §9.5; IOBTReq has `iobt_Handle` (ULONG) and `iobt_Address`
  (6 bytes, BTstack order: as printed, MSB first); `struct BTEvent` union gets `struct
  BTEventRfc rfc`; event codes `BTEV_RFC_INCOMING/OPENED/CLOSED`; error codes of §10;
  `BTCMD_GETINFO`/`C:BoingTooth INFO` show `ser_get_info`.
- **R6 (P2, `btstack_config.h`):** `ENABLE_CLASSIC`; `MAX_NR_RFCOMM_MULTIPLEXERS ≥ 7`;
  `MAX_NR_RFCOMM_SERVICES ≥ 2`; `MAX_NR_RFCOMM_CHANNELS ≥ 8 + MAX_NR_HFP_CONNECTIONS`;
  L2CAP/ACL sizes such that RFCOMM frames up to ~1 KB are possible (`HCI_ACL_PAYLOAD_SIZE ≥
  1021` recommended); `ENABLE_RFCOMM_L2CAP_ERTM` not defined.
- **R7 (P3):** `BTCMD_LISTPAIRED` returns records in a stable order (e.g. pairing order) with
  address and a classic/LE type flag.
- **R8 (P7, settings and prefs):** global boolean "serial port service" (`cfg_`); the
  preferences program may edit `ENVARC:BoingTooth/btserial.config` (format §5.1, owned by P5);
  if it does not, users edit the text file.
- **R9 (P7, build):** target `boingtooth.device` includes `src/serial/ser_channel.c`,
  `ser_spp.c`, `ser_cmd.c`, `ser_ring.c`; target `btserial.device` (installs to `DEVS:`) from
  `btserial/ser_dev.c` (first: ROMTag), `ser_unit.c`, `ser_io.c`, `ser_link.c`, `ser_conf.c`
  and `src/serial/ser_ring.c`, `-nostdlib -nostartfiles`, no C library and no `libamiga`
  (Exec/DOS/utility calls through the library bases only). Installer copies `btserial.device` and a commented sample
  `btserial.config`.

---

## 13. Build summary

See R9. No BTstack file is compiled into `btserial.device`.

---

## 14. Contract issues (with the choice made)

- **C1 — No status/modem/flush commands for RFCOMM in §5.** Choice: no new commands;
  `BTCMD_RFCSETPARAMS` takes an action mask, always returns the channel status, and has a
  `BTRFCP_WAIT` mode as per-handle change notification. Modem/line changes are therefore not
  `BTEvent`s.
- **C2 — `CMD_READ` semantics on a handle are not defined.** Choice: stream semantics
  (complete with ≥ 1 byte). Exact-count and EOF semantics live in `btserial.device`.
- **C3 — §6.5 has no abort path and no opener lifecycle.** Choice: `Abort` member in
  `DevHandler`, `dev_req_opener`, `pkg_opener_closed` (R1). Without them a client exiting with
  open channels leaks them.
- **C4 — RFCOMM server channel numbers are not allocated between P5 and P6.** Choice: constants
  in `core.h` (R3): SPP 1, HFP AG 2.
- **C5 — `core_register_profile` connect callbacks (§6.3) for SPP.** Choice: SPP's connect
  callback returns `BTERR_UNSUPPORTED` (`BTCMD_CONNECT` cannot open a serial link with no
  owner); disconnect closes all P5 channels to the device; no auto-reconnect (btserial owns
  reconnection).
- **C6 — The SDP client is a single shared resource** (BTstack runs one query at a time).
  Choice: all packages use `sdp_client_register_query_callback` (R4).
- **C7 — Break cannot be sent or received.** BTstack (pinned) sends MSC without the optional
  break octet and ignores it on reception (`rfcomm.c`, `rfcomm_send_uih_msc_cmd` and the MSC
  parser). Choice: `SDCMD_BREAK` is timed locally and sets "wrote break"; "read break" and
  `SerErr_DetectedBreak` never occur. No public API field for break (it would have no
  implementation).
- **C8 — BTstack `RFCOMM_EVENT_REMOTE_MODEM_STATUS` length byte is wrong** (`sizeof(event) - 2`
  with `event` a pointer). Harmless; P5 uses only the getters. No change to BTstack.
- **C9 — BTstack `rpn_data_bits_t` values are all 0** (`bluetooth.h`). Choice: P5 passes the
  raw RPN code (0..3) cast to `rpn_data_bits_t`; never uses the enum names.
- **C10 — Build files.** §4 gives `CMakeLists.txt`/`cmake/` to P7 but `btserial/` to P5.
  Choice: P5 writes no CMake files; P7 builds both targets from R9.
- **C11 — `btserial.config` ownership** (prefs are P7's). Choice: format and parser are P5's;
  P7 may edit it from the preferences (R8).
- **C12 — Prefix collision between two P5 binaries.** Choice: sub-prefixes of §11.

---

## 15. F5 test points (Pi 3A+; part of DESIGN F5 test 8)

Peers: a Linux PC (BlueZ `sdptool`/`bluetoothctl`, `rfcomm`, `minicom`), an Android phone with
a serial terminal app, and an HC-05 class SPP-to-UART module if available. Amiga side: a
terminal program using `btserial.device` unit 0/1 and a small test program using the
`boingtooth.device` API directly.

1. **SDP record:** `sdptool browse <amiga addr>` shows "BoingTooth Serial", SPP, RFCOMM 1; with
   the setting off it is absent.
2. **Incoming, listen:** Linux `rfcomm connect` to channel 1; `BTEV_RFC_OPENED`; text both ways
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
    multiplexer); 4+ channels at once; together with HID and A2DP (DESIGN F5 test 11).
17. **Shared/exclusive opens:** second exclusive open → `SerErr_DevBusy`; two `SERF_SHARED`
    opens work.
18. **Overrun path:** not reproducible with compliant peers; checked by code review only (state
    so in the F5 report).

---

## 16. Addendum, second cycle: OBEX server channels (file exchange)

Approved 2026-12-10 (decisions X0–X13 in [../STUDY-FILES.md](../STUDY-FILES.md)). P5 offers two
more RFCOMM server channels, for Object Push (OPP) and File Transfer (FTP), whose SDP records
exist only while one opener has *claimed* them. The OBEX protocol itself runs in `C:BTObex`
(P8, [P8-obex.md](P8-obex.md)); for P5 an OBEX channel is an ordinary RFCOMM channel (ring,
credits, `CMD_READ`/`CMD_WRITE`, `RFCCLOSE`, all unchanged). `btserial.device` is not touched and
behaves exactly as before. This section is binding over §1–§15 where they differ.

### 16.1 Files

| File | Change |
|---|---|
| `src/serial/ser_obex.c` | **new**: OBEX RFCOMM services, the `OPP` and `FTP` profiles, SDP records, claims, `BTCMD_RFCSERVICE`, service helpers |
| `src/serial/ser_internal.h` | constants, `service` field, claim state, prototypes of `ser_obex.c`, new `ser_cmd_find_listener` signature |
| `src/serial/ser_channel.c` | `ser_init`/`ser_shutdown` call `ser_obex_init`/`ser_obex_shutdown`; profile report and `BTEV_RFC_STATE` per service; `ser_opener_gone` releases claims |
| `src/serial/ser_spp.c` | incoming policy per server channel; `service` of outgoing channels; SPP-only parking and profile disconnect |
| `src/serial/ser_cmd.c` | listen with `BTRFCF_SERVER`; listener matching by server channel; handler table entry |
| `src/serial/sources.cmake` | adds `ser_obex.c` |

`ser.h`, `ser_ring.[ch]` and all of `btserial/` are unchanged.

### 16.2 Constants (`ser_internal.h`)

```c
#define SER_SVC_SPP             0      /* SerChannel.service */
#define SER_SVC_OPP             1
#define SER_SVC_FTP             2
#define SER_OPP_SERVER_CHANNEL  CORE_RFCOMM_CHANNEL_OPP   /* 3 */
#define SER_FTP_SERVER_CHANNEL  CORE_RFCOMM_CHANNEL_FTP   /* 4 */
#define SER_OPP_UUID16          0x1105
#define SER_FTP_UUID16          0x1106
#define SER_OPP_SERVICE_NAME    "BoingTooth Object Push"
#define SER_FTP_SERVICE_NAME    "BoingTooth File Transfer"
#define SER_OPP_VERSION         0x0101 /* OPP 1.1: GOEP 1.1 over RFCOMM, no L2CAP PSM (X2) */
#define SER_FTP_VERSION         0x0102 /* FTP 1.2: same reason                              */
#define SER_COD_OBJECT_TRANSFER 0x00100000UL
```

`struct SerChannel`: the byte `pad0` becomes `UBYTE service;` (`SER_SVC_*`, 0 = SPP, so zeroed
slots stay SPP). `struct SerGlobals` gains:

```c
    APTR   obex_owner[2];      /* claimer of OPP [0] and FTP [1]; NULL = not claimed */
    UBYTE  obex_registered;    /* bit 0: RFCOMM service 3, bit 1: service 4 */
    UBYTE  obex_pad[3];
```

`sdp_record[]` is reused as scratch for the OBEX records (P3 calls the creators one at a time).

### 16.3 `ser_obex.c`

| Function | Behaviour |
|---|---|
| `BTErr ser_obex_init(void)` | `rfcomm_register_service_with_initial_credits(ser_packet_handler, 3 / 4, 0xffff, SER_INITIAL_CREDITS)` for both channels (`RFCOMM_CHANNEL_ALREADY_REGISTERED` → `BTERR_BUSY`, memory → `BTERR_NOMEM`, else `err_from_status`); sets `obex_registered` bits; `core_register_profile(&ser_opp_profile)` and `(&ser_ftp_profile)`, each followed at once by `core_profile_enable(p, FALSE)` (X7). Any failure: undo what was done (`ser_obex_shutdown`) and return the error; `ser_init` then fails as for SPP. |
| `void ser_obex_shutdown(void)` | `rfcomm_unregister_service` for each registered channel; claims cleared (`obex_owner[] = NULL`). |
| `LONG ser_cmd_service(struct IOBTReq *io)` | `BTCMD_RFCSERVICE`. `iobt_Arg1` = 3 or 4 (else `BTERR_BADPARAM`; 1 is refused with `BTERR_BADPARAM`), `iobt_Arg2` = 1 claim / 0 release (else `BTERR_BADPARAM`). **Claim:** owner NULL → owner = `dev_opener(io)`, `core_profile_enable(p, TRUE)`, log INFO; owner = caller → `BT_OK` (idempotent: `C:BTObex` re-claims after every stack start); other owner → `BTERR_INUSE`. **Release:** owner = caller → `ser_obex_release(svc)`; not claimed → `BT_OK`; other owner → `BTERR_INUSE`. Never held. |
| `static void ser_obex_release(UBYTE svc)` | `core_profile_enable(p, FALSE)`; every listener with `BTRFCF_SERVER` on that channel is removed and completed with `BTERR_ABORTED`; `obex_owner = NULL`. Open channels on that server are left alone (their owner closes them). |
| `void ser_obex_opener_gone(APTR opener)` | releases every service whose owner is `opener`. Called by `ser_opener_gone` **before** the opener's listeners and channels are handled. |
| `APTR ser_obex_owner(UBYTE svc)` | the claimer, NULL for SPP or unclaimed. |
| `UBYTE ser_service_of_channel(UBYTE server_channel)` | 3 → OPP, 4 → FTP, else SPP. |
| `UBYTE ser_service_of_uuid(UWORD uuid16)` | 0x1105 → OPP, 0x1106 → FTP, else SPP. |
| `UBYTE ser_server_channel_of(UBYTE svc)` | SPP → 1, OPP → 3, FTP → 4. |
| `const struct CoreProfile *ser_profile_of(UBYTE svc)` | `&ser_spp_profile`, `&ser_opp_profile`, `&ser_ftp_profile`. |
| `UBYTE ser_profb_of(UBYTE svc)` | `BTPROFB_SPP`, `BTPROFB_OPP`, `BTPROFB_FTP`. |
| `UWORD ser_opp_create_sdp_record(UBYTE *buf, UWORD size, UBYTE index, ULONG handle)`, `ser_ftp_create_sdp_record(...)` | index 0 only (else 0). Build in `ser_g.sdp_record` (§16.4), `de_get_len` ≤ `size` and ≤ 150 else return 0 (P3 logs and skips the record), copy to `buf`. |
| `BTErr ser_obex_profile_connect(addr, type, connf)` | `BTERR_UNSUPPORTED` (passive, as SPP). |
| `void ser_opp_profile_disconnect(addr, type)`, `ser_ftp_profile_disconnect(addr, type)` | every channel of that service to `addr`: `close_reason = BTERR_DISCONNECTED`, `ser_chan_disconnect`. |

Profiles:

| Field | `ser_opp_profile` | `ser_ftp_profile` |
|---|---|---|
| `name` | `"OPP"` | `"FTP"` |
| `mask` | `BTPROF_OPP` | `BTPROF_FTP` |
| `flags` | 0 | 0 |
| `transport` / `priority` | classic / 3 | classic / 4 |
| `cod_service` | `SER_COD_OBJECT_TRANSFER` | `SER_COD_OBJECT_TRANSFER` |
| `sdp_record_size` / `sdp_records` | `SER_SDP_RECORD_SIZE` (150) / 1 | same |
| `remote_uuids` | `{ 0x1105, 0 }` | `{ 0x1106, 0 }` |
| callbacks | creator above, `ser_obex_profile_connect`, `ser_opp_profile_disconnect`, others NULL | same with FTP |

### 16.4 SDP records (`de_*`, `classic/sdp_util.h`)

Attributes in ascending order; `X` = 0x1105 / 0x1106, `ch` = 3 / 4, `v` = version, `name` from §16.2:

| Attribute | Value |
|---|---|
| 0x0000 ServiceRecordHandle | `DE_UINT 32` handle |
| 0x0001 ServiceClassIDList | sequence { `DE_UUID 16` X } |
| 0x0004 ProtocolDescriptorList | sequence { {`DE_UUID` 0x0100 L2CAP}, {`DE_UUID` 0x0003 RFCOMM, `DE_UINT 8` ch}, {`DE_UUID` 0x0008 OBEX} } |
| 0x0005 BrowseGroupList | sequence { `DE_UUID 16` 0x1002 } |
| 0x0009 BluetoothProfileDescriptorList | sequence { { `DE_UUID 16` X, `DE_UINT 16` v } } |
| 0x0100 ServiceName | `DE_STRING` name |
| 0x0303 SupportedFormatsList (OPP only) | sequence { `DE_UINT 8` 0xFF } (any object) |

No 0x0200 GOEP L2CAP PSM (X2). Both records are under 120 bytes; the 150-byte buffer is checked
with `de_get_len`. Pool check: P3 reserves `sdp_record_size × sdp_records` — 4 × 256 (audio) +
150 (SPP) + 150 + 150 = 1474 of `CORE_SDP_POOL` 2048. Records in the SDP server: 7 of
`MAX_NR_SERVICE_RECORD_ITEMS` 8. RFCOMM services: 4 of `MAX_NR_RFCOMM_SERVICES` 4.

### 16.5 Changes to existing behaviour

- **`RFCOPEN` listen** (`ser_open_impl`): accepted flags add `BTRFCF_SERVER`. With
  `BTRFCF_SERVER`, `ro_Channel` must be 1, 3 or 4 (else `BTERR_BADPARAM`); for 3 and 4 the
  caller must be the claimer (`ser_obex_owner(svc) == dev_opener(io)`; unclaimed →
  `BTERR_NOTREADY`, claimed by another → `BTERR_INUSE`). Without the flag, or with channel 1, a
  listener is an SPP listener as before. Parked-channel adoption is done for SPP listeners only.
- **Listener matching** — `struct IOBTReq *ser_cmd_find_listener(const bd_addr_t addr, UBYTE
  server_channel)`: a listener's channel is `ro_Channel` with `BTRFCF_SERVER`, else 1; only
  listeners of `server_channel` are considered (exact address first, then `BTRFCF_ANYADDR`, as
  before).
- **Incoming** (`ser_spp_on_incoming`): `svc = ser_service_of_channel(channel)`.
  - SPP: unchanged (listener of channel 1, else park under the existing rules).
  - OPP/FTP: declined if the service is not claimed or no listener of that channel matches.
    **Never parked, never `BTEV_RFC_INCOMING`.** No trust check here (P8 applies the user's
    policy). Accept path as for SPP (ring size from the listener), `ch->service = svc`.
- **Outgoing** (`ser_open_impl`, connect): `ch->service = use_uuid128 ? SER_SVC_SPP :
  ser_service_of_uuid(ch->uuid16)`, so an OPP push reports the OPP profile, not SPP.
- **Profile reports** (`ser_report` in `ser_channel.c`): `core_profile_state(ser_profile_of(
  ch->service), …)`; the "first up / last down per device" rule counts only channels of the same
  service. `ser_post_state`: `be_Profile = ser_profb_of(ch->service)`.
- **SPP profile disconnect** (`ser_spp_profile_disconnect`) and `ser_spp_find_parked` /
  `ser_spp_parked_count`: SPP channels only.
- **`ser_opener_gone`**: first `ser_obex_opener_gone(opener)`, then the existing steps.
- **`ser_dev_handlers[]`**: `{ BTCMD_RFCSERVICE, DHF_READY, ser_cmd_service, NULL }` (never
  held, so no abort).
- **Stack restart:** `ser_init` starts with nothing claimed. P8 re-claims on `BTEV_STATE`
  (§16.3 claim is idempotent).

### 16.6 Public header text (for `include/devices/boingtooth.h`)

```c
#define BTCMD_RFCSERVICE       (CMD_NONSTD + 43)  /* 52 */

#define BTPROFB_OPP     7          /* OBEX Object Push                      */
#define BTPROFB_FTP     8          /* OBEX File Transfer                    */
#define BTPROF_OPP      (1U << BTPROFB_OPP)
#define BTPROF_FTP      (1U << BTPROFB_FTP)

#define BTRFCF_SERVER        0x0008   /* listen: ro_Channel = our server channel (BTRFC_SERVER_*) */

#define BTRFC_SERVER_SPP     1        /* our RFCOMM server channels */
#define BTRFC_SERVER_OPP     3
#define BTRFC_SERVER_FTP     4

/* BTCMD_RFCSERVICE: iobt_Arg1 = BTRFC_SERVER_OPP or BTRFC_SERVER_FTP,
   iobt_Arg2 = 1 claim / 0 release. While claimed, the service's SDP record
   is offered and incoming connections on that channel go only to the
   claimer's listeners (RFCOPEN with BTRFCF_LISTEN | BTRFCF_SERVER). One
   claimer per channel (BTERR_INUSE); claiming twice is not an error; the
   claim ends when the opener closes the device or the stack stops. */
```

Argument summary line: `RFCSERVICE   iobt_Arg1=BTRFC_SERVER_OPP/FTP, iobt_Arg2=1 claim / 0 release.`
`BOINGTOOTH_API_VERSION` becomes 2; `C:BTObex` requires it, older clients are unaffected.

### 16.7 F5 test points (part of TESTPLAN test 12)

1. Without a claimer: `sdptool browse` shows no OPP/FTP record; an OPP connect to channel 3 is
   declined (BlueZ: connection refused).
2. Claim → record present, class of device has bit 20; release / `CloseDevice` → gone.
3. Second opener claiming → `BTERR_INUSE`; same opener twice → `BT_OK`.
4. Listener on channel 3 does not take an SPP connection, and a `btserial.device` LISTEN unit does
   not take an OPP connection.
5. `BTEV_PROFILE_UP/DOWN` carries `BTPROFB_OPP` / `BTPROFB_FTP` for OBEX channels, both
   incoming and outgoing (`ro_Uuid16 = 0x1105`).
6. `BTCMD_DISCONNECT` with `BTPROF_SPP` leaves an OBEX channel to the same device open.
