# P2 — BTstack port (`src/port/`, prefix `port_`)

Package P2 owns `src/port/` (including `btstack_config.h`). It depends on P1 (`src/hw/hw.h`),
BTstack (`third_party/btstack`, pinned at `808474196`, never modified) and `src/common/` (P7).
BTstack sources are cited with `file:line` of that pin.

Hardware unknowns are handled by run-time branches (baud preflight, baud hunt, shared or own power
line, firmware present or not).

---

## 0. Main choices

| Topic | Choice |
|---|---|
| Run loop | Own `btstack_run_loop_t` (`port_runloop.c`) on Exec signals, built on BTstack's `btstack_run_loop_base_*` list helpers (`src/btstack_run_loop.c`). One `Wait()` on: P1 hardware signals, one `timer.device` request (UNIT_MICROHZ) for the earliest BTstack timer, a private wake signal, and up to 8 extra signal sources (P7 message port, P4 input reply port, …). |
| Time source | `port_time_ms()` = E-clock ticks since `port_init` (`ReadEClock`) × 1000 / E-clock frequency (64-bit, libgcc). 1 ms resolution, monotonic. Exposed to BTstack as `btstack_run_loop_get_time_ms()`. |
| UART driver | Own `btstack_uart_t` (`port_uart.c`) mapped 1:1 onto P1's block API (`hw_uart_*`). Completions arrive from `hw_service()` on the BT task, never synchronously. H4 transport is BTstack's `hci_transport_h4.c`, unmodified. |
| Baud rates | Init 115200. Main rate = min(preflight maximum accepted by P1, per-chip maximum, user cap `port_set_max_baud`), chosen after `HCI_Read_Local_Version` and before BTstack sends `0xFC18`. Step-down on failed bring-ups; baud hunt when the chip does not answer at 115200 (shared power line, chip left at a high rate). Best-effort "park" of the chip at 115200 before the transport closes on a shared line. |
| Firmware | `.hcd` chosen by LMP subversion → chip name (`BCM4345C0`, `BCM43430A1`, …) and loaded from `DEVS:Firmware/BoingTooth/` into one `AllocVec` buffer, validated, then handed to BTstack's Broadcom driver with `btstack_chipset_bcm_set_patchram()`. Our chipset object wraps BTstack's: it injects one `HCI_Read_BD_ADDR`, loads the file lazily, delegates everything else. Without a file the port goes on with the ROM firmware; P7 makes that a failed start (§8). |
| BD_ADDR | Chip address read before the download; if it is a known Broadcom default/invalid address, `hci_set_bd_addr()` with the address of `hw_get_bdaddr_seed()` (fallback: random, persisted in the TLV), else with the chip's own: the download resets it to the default (§5.6). BTstack sends `0xFC01` after the download. |
| SCO | `ENABLE_SCO_OVER_HCI`: BTstack's `hci.c` itself sends `0xFC1C` (`hci_bcm_write_sco_pcm_int(1,0,0,0,0)`, `hci.c:2333-2340`) for Broadcom controllers. P2 records its status; it registers no SCO handler (P6 does). |
| Power | `btstack_control_t` (`port_control.c`) over `hw_power()`. P3 owns `hci_power_control` and the hardware-error callback. P2 detects the other faults (command timeout, init timeout, no reply, RX desync) and reports them to P3 through `port_set_fault_handler()`; P2's control layer decides real power cycles (never on a shared line), baud step-down and giving up. |
| TLV | Own `btstack_tlv_t` (`port_tlv.c`): entries in RAM (Exec pool), file format identical to BTstack's POSIX TLV (`"BTstack"` header, big-endian tag/len records). Read from `ENV:BoingTooth/btstack.tlv` (fallback `ENVARC:`), every change rewritten atomically (`.new` → rename) to both `ENV:` and `ENVARC:`. |
| hci_dump / logging | Own `hci_dump_t` (`port_dump.c`): BTstack `log_*` → P7 log ring (rate-limited); packets → btsnoop file (Linux-monitor datalink 2001, BTstack's own header helper), buffered 16 KB, on demand (`port_snoop`, behind P7's `BTCMD_SNOOP`). The packet hook also feeds the HCI command watchdog. |
| Memory | No `HAVE_MALLOC`: BTstack static pools sized for 7 devices (§4). Our own dynamic memory: one Exec pool (TLV) + one `AllocVec` (firmware, freed after download). |
| Asserts | `ENABLE_BTSTACK_ASSERT`; `btstack_assert_failed()` logs, flushes the snoop file, marks the port FATAL and `longjmp`s out of BTstack into a degraded loop that only serves the extra signal sources (requests are refused by P7's dispatcher). No BTstack call after that. |
| BTstack fixes | Two patches (D17): §12.4 and [P4](P4-hid-input.md) §5 fact 8. |

---

## 1. Place in the system

- Runs entirely on the **BT task** (start and stop order: [DESIGN.md](../DESIGN.md) §2). DOS is
  needed for firmware, TLV and snoop files.
- `port_init()` never powers on. P3's `core_init()` requests `hci_power_control(HCI_POWER_ON)`;
  the bring-up runs inside `port_run()`.
- P2 is the only package that touches the UART, the chip power line (through P1), the HCI
  transport, the chipset driver, `hci_dump` and the TLV back end. It serves no device command.

---

## 2. Files

| File | Kind | Job |
|---|---|---|
| `src/port/port.h` | public header | Interface for P3, P4, P6, P7 (§3). |
| `src/port/btstack_config.h` | public header | BTstack configuration for every binary (§4). Includes nothing. |
| `src/port/port_internal.h` | private header | Declarations shared by the `port_*.c` files. |
| `src/port/port_main.c` | C | Lifecycle (`port_init/run/stop/shutdown`), info snapshot, settings, assert containment. |
| `src/port/port_runloop.c` | C | `btstack_run_loop_t` on Exec signals, `timer.device`, time source, synchronous delay, signal sources, cross-task callbacks. |
| `src/port/port_uart.c` | C | `btstack_uart_t` over P1's `hw_uart_*`; baud preflight; RX-stall detection; park. |
| `src/port/port_control.c` | C | `btstack_control_t` (chip power) over `hw_power()`; power-cycle timing; failure budget. |
| `src/port/port_chipset.c` | C | Broadcom chipset wrapper: firmware lookup/load/validation, BD_ADDR check and choice, per-chip baud cap, `brcm_patchram_*` symbols. |
| `src/port/port_supervisor.c` | C | HCI event observer, bring-up supervision, baud hunt, watchdogs, keepalive, fault reporting, housekeeping timer. |
| `src/port/port_tlv.c` | C | `btstack_tlv_t` on `ENV:`/`ENVARC:` files. |
| `src/port/port_dump.c` | C | `hci_dump_t`: log routing, btsnoop file, command watchdog accounting. |
| `src/port/sources.cmake` | build | Our sources and the whole BTstack build list (§10). |
Nothing in `third_party/btstack` is modified, and none of its
`platform/` or `port/` files is compiled (our run loop, UART, TLV and dump replace them).

---

## 3. `src/port/port.h`

The header is the reference: port states, fault reasons, firmware and address status, listener
notes, `struct PortInfo` and the functions with their rules.

- `btstack_run_loop_execute_on_main_thread()` (BTstack API) is the way for another task to run a
  function on the BT task; P2's implementation is safe from any task (§5.3). No extra `port_`
  function is needed for it.
- `port_get_info()` and `port_get_state()` copy a snapshot under `Forbid()`; they never call
  BTstack, so they are quick-safe (`BTCMD_GETINFO`).

---

## 4. `src/port/btstack_config.h`

The file is the reference. It must stay includable alone: `ahi/btstack_config.h` (P6) and
`obex/btstack_config.h` (P8) include it and take out the logging and assert back ends. Changing a
size or a feature there changes the layout of the structures stored in the TLV (link keys, LE bonds):
never do it without a deliberate migration.

Why it is as it is:

| Item | Why |
|---|---|
| No `HAVE_MALLOC` | Deterministic memory, no allocator in the device; `btstack_memory.c` then uses the `MAX_NR_*` static pools. `att_db_util.c` and the `abort()` in `hci.c:5693` stay out. |
| `HAVE_EMBEDDED_TIME_MS` | BTstack's core only uses `btstack_run_loop_get_time_ms()` (no `HAVE_EMBEDDED_TICK`, so `hci.c:48-52` does not include `btstack_run_loop_embedded.h`). |
| `ENABLE_MICRO_ECC_FOR_LE_SECURE_CONNECTIONS` | The 43430 family is Bluetooth 4.1 (no LE P-256 in the controller). The old macro name is used because `hci.c`/`hci.h:96` test it for `HCI_CMD_PAYLOAD_SIZE_LE`; `btstack_crypto.c:75-77` maps it to `ENABLE_MICRO_ECC_P256`. |
| No `ENABLE_SOFTWARE_AES128` | AES-128 by the controller (`HCI_LE_Encrypt`), available on every Pi chip; one file less. |
| No `ENABLE_LE_PERIPHERAL` | BoingTooth is always LE central (HOGP host). `sm.c:68` accepts central alone. |
| No `ENABLE_PRINTF_*`, no `ENABLE_LOG_DEBUG`, no `ENABLE_TESTING_SUPPORT` | Keep `printf` out of the device (all `printf` calls in the compiled files are under these flags). |
| No `ENABLE_HCI_CONTROLLER_TO_HOST_FLOW_CONTROL` | H4 consumes each packet synchronously from one buffer; UART RTS/CTS is the back-pressure. |
| No `ENABLE_EHCILL`, no Broadcom sleep (0xFC27) | The chip stays awake (no host-wake GPIO on the Pi). |
| No `ENABLE_CYPRESS_BAUDRATE_CHANGE_FLOWCONTROL_BUG_WORKAROUND` | Pi chips report Broadcom (0x000F); the workaround targets other Cypress parts. |
| No `ENABLE_ATT_DELAYED_RESPONSE` | `att_server_init(db, NULL, NULL)` is safe only without it: `att_server.c` checks the read callback for NULL, its only assert on it needs that option. |
| No `ENABLE_SCO_OVER_PCM`, `ENABLE_BCM_PCM_WBS`, `ENABLE_A2DP_EXPLICIT_CONFIG`, `ENABLE_AVDTP_ACCEPTOR_EXPLICIT_START_STREAM_CONFIRMATION`, `ENABLE_AVRCP_COVER_ART` | P6 does not use them; the SCO routes exclude each other. |
| No `ENABLE_EXPLICIT_LINK_KEY_REPLY`, no `ENABLE_RFCOMM_L2CAP_ERTM` | P3 and P5 do not use them. |
| `MAX_NR_AVRCP_CONNECTIONS 2` | `avrcp.c:1210-1213` and `:1282-1283` allocate one `avrcp_connection_t` for the controller role **and** one for the target role of the same remote. |
| `MAX_NR_HCI_CONNECTIONS 10` | 7 ACL + 1 SCO + 2 transient. |
| `MAX_NR_RFCOMM_CHANNELS 10`, `MAX_NR_RFCOMM_SERVICES 4` | At least 8 serial channels + 1 HFP; SPP, HFP and OPP in use, one free. |
| `MAX_NR_L2CAP_CHANNELS 24` | Worst mixes of 7 devices: 1 headset (AVDTP signalling + media, AVCTP, RFCOMM = 4) + 6 classic HID (12) + SDP client 1 + SDP server 2 = 19; 7 serial devices = 7 RFCOMM multiplexers + SDP 3 = 10. LE uses fixed channels (no pool entry). |
| `MAX_NR_SM_LOOKUP_ENTRIES 7` | One address-resolution request per LE device that may connect at once (P3 asked ≥ 3). |
| `MAX_NUM_HID_SERVICES` | Default 3 (`hids_host.h:61-62`), enough (P4). |
| `HCI_INCOMING_PRE_BUFFER_SIZE`, `HCI_OUTGOING_PRE_BUFFER_SIZE` | Defaults (`hci.h:149-178`): 8 incoming (classic), 1 outgoing (H4 packet type byte, used by `hci_transport_h4.c:426-428`). |
| `HCI_RESET_RESEND_TIMEOUT_MS` | Default 200 ms (`hci.c:117-118`); the baud hunt (§6.4) is built around it. |
| Device Information Service client | No pool: it is a singleton (`device_information_service_client.c:90`), one query at a time. |

---

## 5. File-by-file design

`port_internal.h` has the prototypes shared by the files. Every function runs on the BT task unless
`port.h` says otherwise.

### 5.2 `port_main.c`

`port_init()`: the caller must be a process, else `BTERR_NOTREADY`. Order: run loop, BTstack memory
and run loop, `hci_dump`, TLV (ready before `core_init`), `port_chipset_reset()`, baud preflight,
`hci_init()` with our H4/UART configuration, chipset, control, candidate BD_ADDR, supervisor. Any
failure undoes the completed steps in reverse. It does **not** call `hci_power_control`,
`hci_set_link_key_db`, `le_device_db_tlv_configure` or `hci_set_hardware_error_callback`: P3 owns them.

`port_shutdown()` leaves the power line as P1/P3 left it and is idempotent. `port_set_realtime()`
nests and forwards to `hw_set_realtime()`. The default snoop path is `BT_SNOOP_DEFAULT`
(`RAM:BoingTooth.btsnoop`). The stack is painted and measured by P7 (`task_stack_used()`).

`port_fatal()` is described in §6.7.

### 5.3 `port_runloop.c` — run loop, time, signals

`port_runloop_instance()` returns:

| `btstack_run_loop_t` field | Implementation |
|---|---|
| `init` | `btstack_run_loop_base_init()` (`btstack_run_loop.c:67`). |
| `add_data_source`, `remove_data_source`, `enable_data_source_callbacks`, `disable_data_source_callbacks` | `btstack_run_loop_base_*` (only `DATA_SOURCE_CALLBACK_POLL` has a meaning here; no file descriptors on AmigaOS). P2 itself adds no data source. |
| `set_timer(ts, ms)` | `ts->timeout = port_time_ms() + ms + 1` (same "+1" rule as `btstack_run_loop_embedded.c` so a timer never fires early). |
| `add_timer(ts)` | `btstack_run_loop_base_add_timer(ts)` (sorted insert, asserts on double add: `btstack_run_loop.c:93-120`), then `rl_rearm()`. |
| `remove_timer(ts)` | `btstack_run_loop_base_remove_timer(ts)` (no re-arm: an early wake-up is harmless). |
| `execute` | `port_runloop_execute()`. |
| `dump_timer` | `btstack_run_loop_base_dump_timer()`. |
| `get_time_ms` | `port_time_ms()`. |
| `poll_data_sources_from_irq` | `poll_req = 1; Signal(bt_task, 1 << wake_sig)` (legal from interrupts). |
| `execute_on_main_thread(reg)` | On the BT task: `btstack_run_loop_base_add_callback(reg)`. From another task: `Disable(); btstack_linked_list_add_tail(&foreign_callbacks, reg); Enable(); Signal(...)`. Not from interrupts (documented in `port.h` note). |
| `trigger_exit` | `exit_req = 1`. |

BTstack timers and `port_delay_ms()` have a `timerequest` each (UNIT_MICROHZ). `port_time_ms()` wraps
after 49.7 days like every BTstack port; BTstack timers use `btstack_time_delta()` (wrap-safe,
`btstack_util.c:211-213`). `port_delay_ms()` blocks and is used only during power-on, for the
post-minidriver pause and the park. The timer request is re-armed only when the next timeout is
earlier than the armed one; an early wake-up is harmless.

The loop:

```text
port_runloop_execute():
    sigs = 0
    loop:
        hw_service(sigs & hw_signals())                  // P1 completions -> port_uart callbacks
        for each source s: if (sigs & s.mask) s.handler(sigs & s.mask)
        if (sigs & timer_sig) { GetMsg(tmr_port); tmr_armed = FALSE;
                                late = now - tmr_deadline; update timer_late_max_ms }
        Disable(); move foreign_callbacks to base callback list; Enable()
        if (stop flag) port_sup_stop_requested()          // once
        poll_req = 0
        btstack_run_loop_base_process_timers(port_time_ms())
        btstack_run_loop_base_poll_data_sources()
        btstack_run_loop_base_execute_callbacks()
        if (exit_req) break
        rl_rearm()
        mask = hw_signals() | wake | timer | sources
        if (poll_req || foreign list non-empty) sigs = SetSignal(0, mask) & mask   // no sleep
        else sigs = Wait(mask)
```
`hw_service()` is called every iteration (with 0 when no hardware signal arrived) so P1 can do
opportunistic work; P1 makes its own signal fire when it needs servicing.

After FATAL, `port_runloop_degraded()` aborts the timer request and serves only the extra signal
sources until `port_stop()`.

### 5.4 `port_uart.c` — `btstack_uart_t` over P1

`port_uart_instance()` table (`btstack_uart.h` order):

| Field | Implementation |
|---|---|
| `init(config)` | `baud_now = baudrate_init`; sets P1's callbacks. Returns 0. |
| `open()` | `hw_uart_open(baud_now)`. On error: log, return −1 (BTstack emits `BTSTACK_EVENT_POWERON_FAILED`, `hci.c:6033-6039`). Else clear rx/tx state, `port_sup_transport_opened()`, update `port_info.baud_current`, return 0. |
| `close()` | If the park is enabled and the rate is not 115200: `pu_park()`. `hw_uart_close()` (no callbacks afterwards). Returns 0. |
| `set_block_received(fn)`, `set_block_sent(fn)` | Store. |
| `set_baudrate(b)` | Called by `hci.c` after the Command Complete of `0xFC18` (`hci.c:2766-2770`, `:2806-2811`) and when resetting to the init rate after the download (`hci.c:2190-2193`). `hw_uart_set_baud(b)`; on success the listeners get `PORT_NOTE_BAUD`; on failure log and return −1, without a fault: the following command times out and the step-down handles it. The preflight makes failure here practically impossible. |
| `set_parity(p)` | 0 for `BTSTACK_UART_PARITY_OFF`, −1 otherwise. |
| `set_flowcontrol(f)` | 0 if `f == 1`, −1 otherwise (RTS/CTS is always on). |
| `receive_block(buf, len)` | `rx_buf = buf; rx_len = len; rx_since = port_time_ms()`; the first buffer after `open` is `type_buf`; `rx_is_type = len == 1 && buf == type_buf`; `hw_uart_receive_block(buf, len)`. |
| `send_block(buf, len)` | `tx_busy = TRUE`; `port_info.tx_packets++` when `buf[0]` is an H4 packet type (the H4 layer always sends one whole packet per block); `hw_uart_send_block(buf, len)`. |
| `get_supported_sleep_modes()` | 0. |
| `set_sleep(mode)` | No-op (only `BTSTACK_UART_SLEEP_OFF` is ever requested without eHCILL). |
| `set_wakeup_handler(fn)` | Stored, never called. |
| H5 fields | NULL. |

- **Packet types:** `pu_type_received()` decides about each packet-type octet (§5.4.1): ACL, SCO or
  event → counted, H4 gets it; a packet of Broadcom's own → passed over, H4 is not told; any other
  value (H4 is out of step with the byte stream) → `bad_types++`, and H4 gets it.
- **Preflight** (`port_uart_preflight()`, before any power-on): opens the UART at 115200 and asks P1
  for 3000000, 2000000, 1500000, 1000000, 921600, 460800, 230400; the first rate accepted is the
  maximum (115200 if none).
- **RX stall** (`port_uart_rx_wait_ms()`): 0 while H4 waits for a packet type (idle), else the age of
  the pending read: a header, a body (also of one octet) or the rest of a diagnostic packet means the
  chip is in the middle of a packet.
- **Park** (`pu_park()`), best effort, ≤ 100 ms, synchronous: if TX is idle, send the prebuilt H4
  command `01 18 FC 06 00 00 00 C2 01 00` (Broadcom Update_UART_Baud_Rate, 115200; same encoding as
  `chipset_set_baudrate_command`, `btstack_chipset_bcm.c:86-93`), pump `hw_service()` until it is out,
  give the chip 30 ms to answer and switch, then set the host to 115200. Failure is only logged; the baud hunt covers it at
  the next power-on.

#### 5.4.1 Broadcom's own H4 packets

Broadcom chips put packets on the H4 line that are not HCI: type `0x07` (link-manager diagnostics,
always 63 more octets) and the single octets `0x00`, `0x31` and `0x34`. BTstack's H4 knows none of
them: it logs an invalid type and takes the next octet as a type, so the body of a diagnostic packet
would be read as up to 63 types. They are therefore taken out below H4: the octet is not reported,
the 63 octets go into a buffer of our own, and H4's pending read of a type is started again.

- **What a type is.** Not every read of one octet: *Inquiry Complete* has a body of one octet, its
  status, normally `0x00`, and so has *Hardware Error*. H4 always reads the type into the first
  octet of its packet buffer, which is also the buffer of the first read after `open`; only a
  one-octet read to that address is a type. (Up to 2.2 the length alone decided. The end of every
  search was reported as "invalid H4 packet type 0x00" and the UART re-opened, seen on a 3A+.)
- **When it is a desync after all.** The same octets appear in a stream that is out of step, `0x00`
  above all. They are accepted on credit: each adds 2 to a debt, each ACL, SCO or event packet takes
  1 off, and an octet that brings the debt over the limit counts as a bad type. Limit 8 in
  `PORT_STATE_WORKING` (the 5th in a row), 3 in every other state (the 2nd in a row, or the 3rd when
  there is one before every answer, which is the pattern of issue #3). Any other unknown type is a
  bad type at once. A diagnostic packet that does not end is an RX stall (§6.5).
- One INFO line per `open` names the first such packet; `port_info.rx_vendor` counts them.

### 5.5 `port_control.c` — chip power (`btstack_control_t`)

- `on()`: called by `hci_power_control_on()` before the chipset init and transport open
  (`hci.c:6010-6025`). After 3 failed bring-ups in a row: state GAVEUP, return −1 (BTstack emits
  `BTSTACK_EVENT_POWERON_FAILED`). On an own line switched off less than 250 ms ago, wait the rest
  (chip discharge; Linux uses 100–120 ms). Then `hw_power(TRUE)`, which includes the 120 ms settle.
  Every attempt counts as failed until WORKING is reached.
- `off()`: `hw_power(FALSE)`; P1 ignores it on a shared line. On an own line it notes the time and
  counts a power cycle.
- `sleep()`, `wake()` and the power notifications are never used.

### 5.6 `port_chipset.c` — Broadcom wrapper, firmware, BD_ADDR, baud cap

BTstack's Broadcom driver (`chipset/bcm/btstack_chipset_bcm.c`, non-`HAVE_POSIX_FILE_IO`
branch) streams an in-memory `.hcd` image: `chipset_init()` (`:238-251`) picks the custom image set
by `btstack_chipset_bcm_set_patchram()` (`:291-299`) or the linked-in `brcm_patchram_buf`;
`chipset_next_command()` (`:253-274`) sends `0xFC2E` (Download_Minidriver) first, then copies one
`opcode(2) len(1) params(len)` record per call. It cannot open files and cannot choose by chip.
P2 therefore wraps it:

`brcm_patchram_buf`, `brcm_patch_ram_length` and `brcm_patch_version`, which that branch requires, are
defined empty: there is no built-in image.

Chip table (`lmp_subversion` → name, maximum UART rate):

| LMP subversion | Name (file stem) | Pi boards | Max baud | Status |
|---|---|---|---|---|
| `0x2209` | `BCM43430A1` | 3B, Zero W | 2000000 | chip id VERIFIED (btbcm.c); rate cap from Linux `bcm43430` data |
| `0x410C` | `BCM43430B0` | Zero 2 W | 2000000 | id VERIFIED; cap UNVERIFIED (same family) |
| `0x6119` | `BCM4345C0` | 3A+, 3B+, 4B, CM4 | 3000000 | id VERIFIED; > 3 Mbaud would need `0xFC45` (not used) |
| `0x6606` | `BCM4345C5` | Pi 400 | 3000000 | id VERIFIED |
| other | `BCM_xxxx` (hex subversion) | — | 921600 | unknown chip, conservative |

- **Main rate** (`port_chipset_local_version()`, on the Command Complete of
  `HCI_Read_Local_Version_Information` before the download): min(preflight maximum, chip maximum,
  the current `HWInfo.max_baud`, which P1 may have lowered after a failed CTS probe, user cap,
  step-down cap). ≤ 115200, or a controller that is not Broadcom's → 0, no baud change. It is written
  into `baudrate_main` of the UART configuration, which BTstack reads lazily
  (`hci_transport_uart_get_main_baud_rate`, `hci.c:1933-1937`) at `HCI_INIT_SEND_BAUD_CHANGE`
  (`hci.c:2079-2109`); the handler runs before `hci_run()` continues (`hci.c:5320-5339`).
- **Step-down** (`port_chipset_step_down()`): after a bring-up that failed at a raised rate, the next
  lower one of {3000000, 2000000, 1500000, 1000000, 921600, 460800}, then 115200. The cap is kept
  across the retries of one start, so a marginal rate is not retried; `port_init` clears it.
- **Address decision** (`pcs_decide_addr()`): invalid chip address → `hci_set_bd_addr(candidate)`.
  Valid → `hci_set_bd_addr(chip address)` too: the firmware download resets the chip to its default
  address (`43:45:C0:00:1F:AC` on the BCM4345C0), so the address it had before is written back.
  BTstack sends `0xFC01` after the download (`hci.c:2060-2065`, `:2789-2800`).
- **Invalid address:** all six bytes equal (covers `00…00`, `AA:AA:AA:AA:AA:AA` of BCM43430A1,
  `FF…FF`), or first byte `0x43` with last two bytes `1F:AC` or `00:00`, or `00:20:70:02:A0:00`.
- **Candidate address** (`port_chipset_prepare_addr()`): P1's seed (P1 §13 already applies the XOR
  rule); else TLV tag `'b2AD'`; else 6 random bytes from E-clock jitter, stored under that tag.
- **File lookup** (`pcs_load_firmware()`): (1) the user's path; (2)
  `DEVS:Firmware/BoingTooth/<name>.hcd`; (3) the lexically greatest file in that directory whose name
  starts with `<name>` and ends with `.hcd`, as BTstack's POSIX lookup does for vendor-versioned
  names; (4) `BCM_xxxx.hcd`. No "insert volume" requesters. Files over 256 KB are refused.
- **Validation** (`pcs_validate()`): each record `opcode(LE16) len(1) params(len)` must fit exactly
  (the BCM driver copies `3 + p[off+2]` bytes without bounds check, `btstack_chipset_bcm.c:270-272`),
  every opcode must be a vendor one, at least one `0xFC4C` (Write_RAM), the last record `0xFC4E`
  (Launch_RAM). `0xFC2E` records in the file are dropped: the driver sends its own.

### 5.7 `port_supervisor.c` — events, bring-up supervision, watchdogs

- **Events** (`sup_event_handler()`): Command Complete, Command Status and Hardware Error count as an
  answer of the controller; other events do not, since a misframed byte stream can yield well-formed
  events that must not stop the baud hunt (issue #3). It feeds the chipset wrapper (version, address),
  records the status of `0xFC1C` and a refused `0xFC18`, and follows `BTSTACK_EVENT_STATE`.
- **Housekeeping** (`sup_house()`, every 100 ms): init timeout, baud hunt, command watchdog, RX stall
  and bad types (§6.4, §6.5), keepalive, version read after the firmware download, stop timeout, snoop
  flush every 1 s, stack high-water every 10 s.
- **Keepalive:** a controller that loses power without us (3A+: `WiFiPi.device` pulses the shared
  line) comes back in ROM at 115200 and says nothing. After 3 s in WORKING without a received byte P2
  sends `HCI_Read_Local_Version_Information`; without an answer the command watchdog raises the fault.
- **Faults** (`port_sup_fault()`): one at a time, ignored in OFF, HALTING, GAVEUP and FATAL, delivered
  through a 0 ms timer so the handler never runs inside a BTstack call chain. A fault during bring-up
  at a raised rate steps the rate down first. Without a handler (P2 alone) P2 powers off and on itself.
- `port_sup_stop_requested()`: §6.6.

### 5.8 `port_tlv.c` — TLV store on `ENV:`/`ENVARC:`

File format (identical to BTstack's `platform/posix/btstack_tlv_posix.c`, so files can be inspected
with the same tools): 8-byte header `"BTstack"` + status byte 0; then records `tag (BE32)`,
`len (BE32)`, `value[len]`; `len == 0` marks a deletion; a later record for the same tag replaces an
earlier one; `len > 2048` = corrupt (stop reading).

- **Load** (`port_tlv_open()`): the first **complete** file of `ENV:`, `ENVARC:`, then the
  `.new`/`.bak` leftovers of an interrupted save. A damaged file is not taken at once: its entries are
  dropped before the next file is parsed (no mixed entries); only if no file is complete is the
  damaged one with most entries used, so pairing keys survive. A copy from anywhere but `ENV:`, or
  one with deletions, duplicates or corruption, is saved once (compaction, copy to `ENV:`). No file at
  all is an empty store.
- **`get_tag`** follows BTstack's POSIX contract (`buf == NULL` → the length). **`store_tag`** refuses
  more than 2048 bytes (−1) and returns 0 even if the files could not be written: the data stays in
  RAM, `tlv_error` and the log say why. Every change is written at once.
- **Save** (`tlv_save()`): `ENV:` is rewritten **in place**: on AmigaOS 3.2 `RAM:ENV` is a link to
  `ENVARC:` and a `Rename` onto a name just deleted fails with `ERROR_OBJECT_EXISTS`. `ENVARC:` (the
  copy that survives a reboot) keeps the safe write: `<file>.new`, `DeleteFile(<file>.bak)`,
  `Rename(<file>, <file>.bak)`, `Rename(<file>.new, <file>)`, `DeleteFile(<file>.bak)`. AmigaDOS
  `Rename` does not overwrite, hence the `.bak` step.

Tags in the store: BTstack's `'BTL'+n` (link keys, `btstack_link_key_db_tlv.c:70-75`),
`'BTD'+n` (LE device DB, `le_device_db_tlv.c:104-110`), `'SMER'`, `'SMIR'` (`sm.c`), ATT server CCC
and GATT client hashes; BoingTooth's own tags use a lowercase first byte `'b'` and the package
digit as second byte (`'b','2','A','D'` = stored random BD_ADDR). P3 stores device records in its
own file, not in the TLV; P4 stores HID descriptors there ([P4](P4-hid-input.md) §7.3).

### 5.9 `port_dump.c` — `hci_dump_t`, logs, btsnoop, command watchdog

- **Watchdog:** the packet hook notes each outgoing command (except `0x0C35`, which has no Command
  Complete) and clears it at Command Complete/Status.
- **Snoop:** record headers from BTstack's `hci_dump_setup_header_btsnoop()` (`hci_dump.c:221-253`)
  with timestamp µs = `0x00DCDDB30F2F8000` + Unix time (AmigaOS time + 252460800 s). The file starts
  again when it reaches 4 MB (log note). BTstack log lines are written too, as `LOG_MESSAGE_PACKET`
  records (system notes in Wireshark).
- **Log:** `mask` selects error and info lines; at most 64 lines per 100 ms, the rest counts in
  `log_dropped`. Lines go to P7's log with `BTMOD_STACK`.

---

## 6. State machines

### 6.1 Port state

```
            P3: hci_power_control(ON)            first pcs_next_command → .hcd found
 OFF ───────────── control.on() ──▶ STARTING ─────────────────────────────▶ FIRMWARE
  ▲  ▲                               │  (no .hcd: NO_INIT_SCRIPT)               │ BCM DONE
  │  │                               └──────────────────▶ CONFIG ◀───────────────┘
  │  │                                                      │ BTSTACK_EVENT_STATE WORKING
  │  │  HCI_STATE_OFF                                       ▼
  │  └──────────── HALTING ◀── hci_power_control(OFF) ── WORKING
  │                   ▲        (P3 user off, P3 recovery, stop)
  │                   └── fault during STARTING/FIRMWARE/CONFIG (P3 powers off)
  │
  └── port_clear_failure() ── GAVEUP ◀── control.on() with 3 failed bring-ups in a row
  any ── btstack_assert ──▶ FATAL (terminal until unload)
```

### 6.2 Bring-up sequence (who does what)

BTstack's `hci.c` drives the HCI sequence; P2 hooks in at the marked points. Substates from
`hci.h:861-1010`.

| # | Step | Actor | Code |
|---|---|---|---|
| 1 | `hci_power_control(ON)` | P3 | — |
| 2 | `control.on()`: budget check, `hw_power(TRUE)` with its 120 ms | P2 `port_control.c` | `hci.c:6010-6020` |
| 3 | `chipset.init()` → `pcs_init` | P2 | `hci.c:6022-6024` |
| 4 | transport init/open → `port_uart` open at 115200 (`hw_uart_open`) | BTstack H4 → P2 | `hci_transport_h4.c:461-505` |
| 5 | `HCI_Reset`, resent every 200 ms until Command Complete | BTstack | `hci.c:2018-2026`, `:1943-1948` |
| 5a | no Command Complete / Command Status / Hardware Error within 1000 ms → **baud hunt** (§6.4) | P2 supervisor | — |
| 6 | `HCI_Read_Local_Version` → P2 picks chip, main rate, writes `baudrate_main` | BTstack / P2 | `hci.c:2027-2030`, `:3256-3271` |
| 7 | `HCI_Read_Local_Name` | BTstack | `hci.c:2067-2077` |
| 8 | `0xFC18` (main rate) at 115200; Command Complete; host UART → main | BTstack + `port_uart.set_baudrate` | `hci.c:2079-2109`, `:2762-2771` |
| 9 | Custom init: `pcs_next_command` → `HCI_Read_BD_ADDR` (ROM address) | P2 | `hci.c:2111-2178` |
| 10 | Address decision (`hci_set_bd_addr`); `.hcd` lookup and load | P2 | — |
| 11 | `0xFC2E` minidriver, 50 ms pause, every `.hcd` record (Write_RAM …, Launch_RAM) at main rate | BCM driver via P2 | `btstack_chipset_bcm.c:253-274` |
| 12 | DONE → host UART 115200, 300 ms delay, `HCI_Reset` | BTstack | `hci.c:2182-2203`, `:1980-1983` |
| 13 | `HCI_Read_Local_Supported_Commands` | BTstack | `hci.c:2207-2210` |
| 14 | `0xFC18` again (main rate), host UART → main | BTstack | `hci.c:2052-2058`, `:2806-2816` |
| 15 | `0xFC01` Set BD_ADDR (step 10) | BTstack + BCM driver | `hci.c:2060-2065`, `btstack_chipset_bcm.c:96-101` |
| 16 | Read BD_ADDR, buffer sizes, features, event masks, SSP, SC, … | BTstack | `hci.c:2211-2300` |
| 17 | `Write_Synchronous_Flow_Control_Enable`, `Write_Default_Erroneous_Data_Reporting`, **`0xFC1C` route SCO over HCI** | BTstack (`ENABLE_SCO_OVER_HCI`, Broadcom) | `hci.c:2306-2340` |
| 18 | LE buffer size, LE host supported, LE event mask, data length, white list size | BTstack | `hci.h:953-973` |
| 19 | `HCI_STATE_WORKING` → P2: state WORKING, budget reset, park enabled if shared; then P2 reads the post-firmware version once | BTstack / P2 | — |
| 20 | P3: scan modes, reconnects | P3 | — |

Without a `.hcd`: steps 11–12 and 14 are skipped by BTstack (`NO_INIT_SCRIPT`); the rate stays the
main rate from step 8. BTstack raises the rate before the download and again after it; P2 follows that
sequence and only observes `0xFC1C`.

### 6.3 Firmware download sub-machine (`pcs_next_command`)

```
PCS_READ_ADDR ─(return Read_BD_ADDR, VALID)─▶ PCS_W4_ADDR
PCS_W4_ADDR ─(next call: address known)─▶ decide addr ─▶ PCS_LOAD
PCS_LOAD ─ file OK ─▶ set_patchram, bcm.init ─▶ PCS_STREAM
         └ missing/invalid/IO error ─▶ PCS_DONE, return NO_INIT_SCRIPT
PCS_STREAM ─ bcm.next_command: VALID (minidriver, then records) ─▶ PCS_STREAM
           └ DONE ─▶ free buffer ─▶ PCS_DONE, return DONE
PCS_DONE ─▶ return DONE
```
`pcs_init` resets to `PCS_READ_ADDR` at every power-on, so recovery repeats the whole sequence
(firmware is downloaded again; on a shared line the chip may already run patched firmware — the
download is repeated anyway, as Linux does after a controller reset; P2-T10).

### 6.4 Baud hunt (chip silent at 115200)

Why: on a shared power line (3A+) the chip is never switched off; after an unclean stop or a fault
it can still run at the old main rate. HCI_Reset at 115200 is then garbage to it.

```
transport opened ──1000 ms without an answer (Command Complete/Status, Hardware Error)──▶ HUNT(i = 0)
HUNT(i): transport re-opened at list[i]; hunt_t = now; BTstack keeps resending HCI_Reset (200 ms)
   ├─ Command Complete (any) ──▶ hunting = FALSE; bring-up continues at list[i]
   │      (BTstack then sends Read_Local_Version, Read_Local_Name and, if a main rate is set,
   │       0xFC18 at this rate; after the download it switches to 115200 as usual)
   └─ 600 ms without event ──▶ i+1; after the last rate: fault PORT_FAULT_NO_REPLY
list = { last main rate, 3000000, 2000000, 1500000, 1000000, 921600, 460800, 230400, 115200 }
       (duplicates skipped; only rates ≤ preflight maximum)
```
When the rate changes the H4 receiver may be inside a garbage packet. The hunt therefore closes the
H4 transport, sets the rate and opens it again (`sup_reopen()`), which resets
`h4_state/read_pos/bytes_to_read` (`hci_transport_h4.c:490-516`) and leaves `hci.c` untouched. The
resync of §6.5 is the same re-open at the same rate.

### 6.5 Fault detection and recovery

| Detector (P2) | Condition | Report |
|---|---|---|
| Init timeout | state STARTING/FIRMWARE/CONFIG for > 20 s since power-on (download at 115200 of ~60 KB takes ≈ 6 s + round trips) | `PORT_FAULT_INIT_TIMEOUT`, code = state |
| No reply | baud hunt exhausted | `PORT_FAULT_NO_REPLY` |
| Command watchdog | a command without Complete/Status for > 2 s (WORKING) or > 5 s (bring-up); `HCI_Reset` in substate W4_SEND_RESET excluded (BTstack resends it) | `PORT_FAULT_CMD_TIMEOUT`, code = OGF |
| RX stall | `port_uart_rx_wait_ms() > 500` (a multi-byte read pending: chip stopped mid-packet, or desync) | first time: H4 resync (transport close/open, `rx_resyncs++`); second time within 10 s: `PORT_FAULT_RX_DESYNC` |
| Bad H4 type | `port_uart_take_bad_types() != 0`: a packet-type byte the controller never sends, or more of Broadcom's own than the credit allows (§5.4.1). Stray bytes at open can make H4 read every HCI_Reset answer one byte late; BTstack's resend every 200 ms keeps it there, below the 500 ms stall limit (issue #3) | bring-up (`HCI_STATE_INITIALIZING`): H4 resync, at most one per 250 ms, no fault (the init timeout bounds it); WORKING: as RX stall |
| HCI Hardware Error | event 0x10 | counted only; P3's callback (`hci_set_hardware_error_callback`) recovers |
| UART open failure | `hw_uart_open` error | BTstack emits `POWERON_FAILED`; counted as a failed bring-up |
| User | `port_force_recovery()`: the debug command `C:BoingTooth RESET [NOPARK]`, `BTCMD_POWER` with `BT_POWER_RESET`; `NOPARK` leaves the chip at the high rate, so the next bring-up must hunt | `PORT_FAULT_USER` |

Recovery path (P3 executes, P2 shapes it):

```
fault ─▶ port_sup_fault (deferred 0 ms) ─▶ P3 fault handler ─▶ hci_power_control(OFF)
   ─▶ HALTING (BTstack 1 s watchdog if the controller is dead, hci.c:6157-6160) ─▶ uart.close()
        [shared line & link healthy: park chip at 115200] ─▶ control.off()
        [non-shared: power line low, off_time noted] ─▶ HCI_STATE_OFF
   ─▶ P3 hci_power_control(ON) ─▶ control.on(): budget? wait remaining 250 ms (non-shared) ─▶ bring-up
        (main rate lowered by port_chipset_step_down() if the fault hit after a baud change)
three bring-ups in a row without WORKING ─▶ control.on() returns −1 ─▶ GAVEUP (P3 reports
POWERON_FAILED); port_clear_failure() (P3, before a user BTCMD_POWER on) re-arms the budget.
```
On a shared line P2 never cuts power: recovery relies on the controller accepting HCI_Reset
(possibly after a hunt). If it does not, GAVEUP — the user must reboot (or `WiFiPi.device` re-powers
the chip). This follows STUDY §4.2.

### 6.6 Stop

```
P7: core_shutdown() (P3 powers off) … port_stop() (any task)
 ─▶ loop: port_sup_stop_requested(): HCI OFF? ─yes─▶ exit
                                     └no─▶ hci_power_control(OFF), wait for HCI_STATE_OFF (≤ 3 s)
 ─▶ port_run() returns ─▶ P7 shutdowns ─▶ port_shutdown()
```
The park (shared line) happens in `uart.close()` during the power-off, so the next `START` finds the
chip at 115200 without a hunt.

### 6.7 Fatal assertion

`btstack_assert_failed` → `port_fatal` → log + snoop flush + `BTEV_ERROR` + `hw_uart_close` →
`btstack_assert_failed` → `port_fatal` → log + snoop flush + `hw_uart_close` +
`dev_report_fatal(BTMOD_PORT, BTERR_HWFAIL, text)` → `longjmp` to `port_run` →
`port_runloop_degraded()` (P7's dispatcher refuses the commands that need the controller) →
`port_stop` ends it → `port_shutdown` skips `hci_close()`. The BTstack state is not touched again. An
assertion inside `port_init` or `port_shutdown` returns there through its own `jmp_buf`.

---

## 7. Timing

| What | Value | Source |
|---|---|---|
| Power-on settle in `hw_power(TRUE)` | 120 ms (blocking) | P1 §16 |
| Minimum power-off time (non-shared) | 250 ms | margin over Linux 100–120 ms |
| HCI_Reset resend | 200 ms | `hci.c:117-118` |
| Silence before hunting | 1000 ms (5 resets) | P2 |
| Per hunt rate | 600 ms (3 resets) | P2 |
| Pause after `0xFC2E` | 50 ms (blocking, once) | Linux `btbcm` |
| Pause after the last `.hcd` record | 300 ms (BTstack) | `hci.c:2195` |
| Init timeout | 20 s | P2 |
| Command watchdog | 2 s WORKING, 5 s bring-up | P2 |
| RX stall | 500 ms | P2 |
| Keepalive | command after 3 s without a received byte | P2 |
| Halting watchdog | 1 s | `hci.c:6157-6160` |
| Stop timeout | 3 s | P2 |
| Park | ≤ 100 ms | P2 |
| Housekeeping | 100 ms | P2 |
| Snoop flush | 1 s or buffer ≥ 15 KB | P2 |
| Timer resolution / accuracy | 1 ms counter; timer.device MICROHZ, measured lateness in INFO | P6 needs ≤ 2 ms |
| Failure budget | 3 bring-ups in a row | P2 |

---

## 8. Error handling

| Situation | Handling | Visible as |
|---|---|---|
| BT task not a process | `port_init` → `BTERR_NOTREADY` | start fails (P7) |
| timer.device / signals / pool unavailable | `BTERR_NOMEM` | start fails |
| No `.hcd` | P2 continues with the ROM firmware; P7's `ctrl.c` puts the controller in the error state | `BTERR_FIRMWARE`, log WARN, `PORT_NOTE_FIRMWARE` |
| Bad `.hcd` | Reject before sending anything | `INFO`: INVALID |
| DOS error on `.hcd` | As missing | `INFO`: IOERR |
| Requested baud not reachable | Preflight caps it; step-down after failures | `INFO`: preflight max, main |
| Chip silent | Hunt, then fault, recovery, GAVEUP | log, `INFO` counters, P3 `BTEV_ERROR` |
| Command timeout / RX stall | Fault → P3 recovery | log, counters |
| Hardware Error event | P3 recovers; P2 counts | counters |
| Invalid chip BD_ADDR | Seed-derived (or stored random) address | `INFO`: addr source |
| TLV write failure | Keep in RAM, log, `tlv_error` | log ERROR; pairings lost at reboot |
| TLV store > 2048 bytes | Refused (−1) | log ERROR |
| Snoop open/write failure | Snoop off | log ERROR |
| Log flood | Rate limit 64 lines/100 ms | `log_dropped` |
| BTstack assert | FATAL, degraded loop | `BTEV_ERROR`, `INFO` FATAL |
| `port_add_signal_source` misuse | `BTERR_BADPARAM` / `BTERR_LIMIT` | caller |

---

## 10. Build

`src/port/sources.cmake` has the BTstack files of `boingtooth.device`, `ahi/sources.cmake` the codec
files of `boingtooth.audio`, `obex/sources.cmake` the OBEX files of `C:BTObex`. Files changed by
`patches/btstack/` are compiled from a patched copy in the build tree (D17,
`cmake/btstack_patches.cmake`). Not compiled: `platform/**`, `port/**`, `att_db_util.c`, `src/mesh`,
`src/le-audio`.

Compiler flags: **never** `-mshort`, `-fshort-enums`, `-malign-int` (§12.1–12.3).

**The bluedroid decoder needs `-D__BIG_ENDIAN__=1`** (`AHI_DEFINES`). `oi_cpu_dep.h:116-126` tests
`__BIG_ENDIAN__` / `__LITTLE_ENDIAN__` and otherwise falls back to little-endian; m68k gcc defines
neither, and `decoder-private.c:237-246` would then unpack the scale factors in the wrong order: mSBC
microphone audio would decode to noise. The encoder takes native `int16_t` PCM. No other BTstack file
tests these macros.

---

## 11. C library needs (`src/common/libc_min.c`)

BTstack needs `memcpy`, `memset`, `memmove`, `memcmp`, `strlen` and `vsnprintf` with `%d %u %x %X %c
%s %p %%`, flags `-` and `0`, field width and the length modifiers `h`, `hh`, `l`, returning the full
length like C99. P2 also needs `setjmp`/`longjmp` (`src/common/setjmp.S`: d2–d7, a2–a7, fp2–fp7, FPCR,
return address) and the 64-bit helpers of `libgcc.a`. `printf`, `malloc` and `assert` are not needed
with our configuration.

## 12. 68k audit of BTstack (pin `808474196`)

### 12.1 `int` size (must be 32 bits: never `-mshort`)

- `hci_cmd.c:121-141`: parameters read with `va_arg(argptr, int)` and `va_arg(argptr, uint32_t)`;
  callers pass `int` constants — correct only with 32-bit `int`.
- `btstack_link_key_db_tlv.c:74`, `le_device_db_tlv.c:110`: `(char << 24)` builds tags in `int`.
- Log formats use `%u` for `uint16_t`/`uint32_t` arguments (578 `%u` in the compiled files).
- `btstack_time_delta()` (`btstack_util.c:211-213`) relies on 32-bit two's-complement wrap — fine.

### 12.2 Enum size and taking the address of an enum (big-endian)

GCC m68k makes enums `int`-sized (4 bytes). Two places send 1 byte from the address of an enum,
which on a big-endian CPU is the **most significant** byte (always 0):

- `ble/gatt-service/hids_host.c:1005`: `(uint8_t *)&client->required_protocol_mode`. Reached only
  for boot mode (`:1344-1363`), and `HID_PROTOCOL_MODE_BOOT == 0` (`btstack_hid.h:96`) — **benign**.
- `classic/avrcp_target.c:1584`: `(uint8_t *)&connection->target_battery_status` → the battery
  status notification always reports 0 (`NORMAL`) — **cosmetic**, accepted (BoingTooth reports no
  battery).
Do not use `-fshort-enums` to "fix" this: it changes struct layouts shared between files and
stored in the TLV.

### 12.3 Alignment and struct layout

- m68k GCC aligns 32-bit members to 2 bytes. `link_key_nvm_t` (`btstack_link_key_db_tlv.c:59-64`,
  comment says 27 bytes) is 30 bytes here (enum = 4), `le_device_db_entry_t`
  (`le_device_db_tlv.c:55-85`) also differs from ARM. They are stored raw in the TLV and read back
  with a size check (`size == sizeof(entry)`): consistent on one machine, but **changing
  `-malign-int`, enum size or `btstack_config.h` sizes makes stored pairings invalid** (silently
  ignored). The TLV files are not portable to other BTstack ports (not a goal).
- Unaligned 16/32-bit accesses are legal on the 68040 (and in Emu68); BTstack reads packet fields
  byte-wise (`little_endian_read_*`), so none is expected on hot paths.
- `hci_cmd.c:256` casts an `array_data` pointer to `const uint16_t *` — it points to a real
  `uint16_t` array; fine.

### 12.4 Little-endian assumptions

- **Bug, patched** (`patches/btstack/0001-avdtp-acceptor-big-endian-offset.patch`):
  `classic/avdtp_acceptor.c:304, 312, 319, 327` pass `(uint16_t *)&offset` where `offset` is `int`
  (`:235`) to `avdtp_acceptor_get_streamendpoint_from_packet(…, uint16_t *in_out_offset)`
  (`:203-233`). On 68k the pointer addresses the high 16 bits: every AVDTP command initiated by the
  remote (sink) device would be rejected or misparsed.
- Bluedroid decoder byte order: §10.
- Checked and fine: `uECC.c:1994-2012` converts big-endian byte strings explicitly;
  `btstack_cvsd_plc.c:75-89` / `btstack_sbc_plc.c:79-93` type-pun `int`↔`float` (same size, no byte
  order dependence); `sbc_analysis.c:160-200` copies pairs of `int16` as `int32` (order preserved);
  `hci_dump.c` and the TLV format use the explicit `big_endian_store_32`; no packed structs and no
  bit-fields in packet structures (grep over `src/*.h`, `src/classic/*.h`, `src/ble/*.h`).

### 12.5 Recursion and stack depth

- `hci_transport_h4.c:191-195` + `:381-384`: after each block the H4 layer requests the next read;
  if a UART driver completed `receive_block()` synchronously this would recurse once per byte
  (unbounded). P2/P1 never complete synchronously; completions come from `hw_service()`.
- `classic/sdp_util.c:705-725`: `sdp_record_contains_UUID128()` recurses per nested data-element
  sequence; applied to BoingTooth's own SDP records (depth ≤ 4).
- Event chains (`hci.c` → `l2cap.c` → profile → `hci_send_*`) are bounded; `btstack_run_loop.c:122-131`
  removes a timer before calling it, so re-adding from the handler is safe.
- Largest locals on the hot paths: `hfp.c:495` 256 B, `hci.c:3090` 249 B, `avrcp_target.c:182`,
  `avdtp_util.c:882`; ECC in `uECC.c` uses a few hundred bytes. Estimated worst case < 6 KB; the BT
  process gets 32 KB and P7 measures the high-water mark (`stack_used_max`, P2-T12).

### 12.6 Other

- `hci.c:474-482`: `btstack_run_loop_get_time_ms() > timestamp + HCI_CONNECTION_TIMEOUT_MS` is not
  wrap-safe — a spurious L2CAP timeout check once every 49.7 days of uptime; harmless.
- `uECC.c`: `uECC_PLATFORM = uECC_arch_other`, word size 4, 64-bit products (`mulu.l` 32×32→64 on
  the 68020–68040, implemented by Emu68; 68060 not targeted); `uECC_NO_DEFAULT_RNG`
  (`btstack_config_uECC.h`) so no `/dev/urandom` code.
- Floating point appears only in the audio codec files (68040 FPU, task context only — P6).
- `char` is signed on m68k GCC; BTstack's tag characters are ASCII < 0x80.

---

## 13. Memory budget (estimate, not measured)

| Item | Size |
|---|---|
| BTstack static pools (§4) + `hci_stack` + H4 buffer | ≈ 90–130 KB BSS (dominated by `hci_connection_t`, `l2cap_channel_t`, AVDTP/HFP connection objects) |
| BTstack + P2 code with `ENABLE_LOG_INFO` | ≈ 350–450 KB |
| Firmware buffer during download | ≈ 60 KB (`BCM4345C0.hcd`), freed after |
| TLV pool | < 8 KB (16 link keys × 30 B, 16 LE entries × ~80 B, SM keys, CCC) |
| Snoop buffer | 16 KB while on |
| BT process stack | 32 KB |

All in fast RAM (`MEMF_ANY`); DMA buffers, if any, are P1's.

---

## 14. Test points on the Pi 3A+

[TESTPLAN.md](../TESTPLAN.md) says when and how to run them; the last column is its test number.

| # | Test | Pass criterion / what is recorded | Test |
|---|---|---|---|
| P2-T1 | Power-up and HCI_Reset at 115200 | Command Complete for HCI_Reset; time from `hw_power` to first event; `manufacturer` 0x000F, `lmp_subversion` 0x6119, chip name BCM4345C0 | 1 |
| P2-T2 | Baud preflight | `baud_preflight_max` (expected 3000000 if P1 raises the UART clock); list of rates P1 accepted | 1/3 |
| P2-T3 | First baud change (before the download) | `0xFC18` Command Complete at 115200, next command OK at the main rate | 2 |
| P2-T4 | Firmware download | file used, size, `fw_commands`, `fw_time_ms`, post-firmware `fw_hci_revision`/`fw_lmp_subversion` differ from ROM values; no error events | 2 |
| P2-T5 | Start without firmware file | `PORT_FW_MISSING`, start fails with `BTERR_FIRMWARE`; after the file is back STOP/START works | 2 |
| P2-T6 | BD_ADDR | ROM address printed (record the 3A+ value), decision (CHIP/SEED), final address = expected, same after reboot | 2 |
| P2-T7 | SCO routing | `sco_route_status` = 0 (`0xFC1C` accepted) | 10 |
| P2-T8 | Run loop timing | `timer_late_max_ms` ≤ 2 ms under idle and under A2DP load | 3/9 |
| P2-T9 | TLV | pair a keyboard, reboot, reconnect without pairing; `btstack.tlv` in `ENV:` and `ENVARC:`, header `BTstack`, entries `BTL0`… | 5 |
| P2-T10 | Shared power line: `STOP`/`START` without reboot | park logged at stop; next bring-up without hunt; firmware downloaded again successfully | 1/11 |
| P2-T11 | Hunt | `C:BoingTooth RESET NOPARK` while at 3 Mbaud → hunt finds the rate, bring-up completes | 11 |
| P2-T12 | Stack high-water | `stack_used_max` after T9 + BLE + A2DP + HFP sessions (expect < 8 KB) | 11 |
| P2-T13 | Recovery | `C:BoingTooth RESET` → P3 recovery → WORKING again; devices reconnect; counters updated | 11 |
| P2-T14 | Snoop | Wireshark opens the file, shows commands/events/ACL/SCO and BTstack log lines; wrap at 4 MB | 3 |
| P2-T15 | WiFiPi coexistence | with `WiFiPi.device` active: bring-up works; if WiFiPi re-powers the chip, faults are detected and recovered (or GAVEUP reported) | 11 |
| P2-T16 | AVDTP acceptor (patch 0001) | headphones that start the stream themselves (play button) work | 9 |
