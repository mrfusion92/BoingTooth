# P1 — Pi hardware platform (`src/hw/`, prefix `hw_`)

Package P1 of [DESIGN.md](../DESIGN.md) §4. It owns `src/hw/` and gives P2 the interface of
`src/hw/hw.h`. Every branch (device tree or table, DMA or interrupts or polling, shared or own
power line, LPO already running or not) is in the code; the hardware decides which one runs.

Status words used in this file: **VERIFIED** (read in a source listed in §1.2), **DERIVED**
(follows from verified facts), **UNVERIFIED** (from datasheet knowledge or not confirmed; the code
handles it at run time and a test point of §19 checks it).

---

## 0. Main choices

1. **Discovery:** device tree first (`devicetree.resource`), per-model table second (board
   revision from the mailbox), constants last. Every value records where it came from (`HWInfo`).
2. **Addresses:** CPU addresses of peripherals come from `/soc` `ranges`, which Emu68 rewrites
   to its own `0xF2000000`-based window mapped as **device memory** (E1). DMA bus addresses come
   from `/soc` `dma-ranges` (Pi 3: `0xC0000000` alias, Pi 4: same alias, first GiB only).
3. **Power:** the BT_REG_ON line is read from `shutdown-gpios` (expander pin through the mailbox,
   or a SoC GPIO). A shared BT/WL line is never switched off. On the 3A+ the firmware passes the
   **3B+ device tree** (no 3A+ dtb exists in the firmware, F1), so the table adds the mainline
   `BT_WL_ON` line 1 as a second candidate; both candidates are raised, neither is ever lowered.
4. **Mailbox:** all mailbox traffic goes through `MB_RawCommand()` so the firmware status word of
   each tag can be checked (`MB_SetGPIOState()` adds 128 itself and returns the state echo, not
   the status, T1/L1).
5. **LPO:** GPCLK2 on GPIO 43 is checked; it is programmed (oscillator ÷ 585.9375 on Pi 3,
   ÷ 1647.949 on Pi 4, MASH 1, exact 32768 Hz) only if the model needs it and it is not running.
   Pi 4/CM4 need nothing (downstream `bt_pins` is empty).
6. **UART:** PL011 UART0, 8N1, FIFO on, hardware RTS/CTS when the board has the lines; the
   UART clock (mailbox clock 2) is raised to 48 MHz when the requested baud needs it.
7. **Transports, chosen per direction at `hw_uart_open()`:** DMA > interrupts > polling, after a
   **loopback self-test** (PL011 `LBE`, the TXD pin held as a GPIO output high so nothing reaches
   the chip). A direction that fails at run time is demoted to the next back end.
   - DMA: one lite channel per direction from the free mask; RX uses a **linear chain of 16
     segments** with sentinel-filled words (back-pressure: the chain stops instead of
     overwriting), TX expands bytes to 32-bit words (the BCM DMA has no 8-bit width).
   - Interrupts: Pi 4 GIC through `gic400.library` ≥ 1.3; Pi 3/Zero 2 W through the legacy ARM
     interrupt controller and `INTB_EXTER`, as upstream `VideoCore.card` does (T2; decision D16).
   - Polling: always available; timer-driven (`timer.device` UNIT_MICROHZ).
8. **Completions** run only inside `hw_service()` on the BT task; `send_block`/`receive_block`
   never call back synchronously (BTstack's H4 re-enters `receive_block` from its callback, B1).
9. **Reset safety:** `hw_quiesce()` stops DMA and interrupts; called from a `keyboard.device`
   reset handler and by P4 before `ColdReboot()`. The RX chain is linear, so even a crash leaves
   at most one armed chain (≤ 15 KiB) to be written.

---

## 1. Scope and sources

### 1.1 Scope

In: device-tree lookup and per-model fallback; board identification; GPIO function select and
pulls; chip power (expander or SoC GPIO) with shared-line rules; LPO 32.768 kHz; UART clock;
PL011 driver; three transport back ends (DMA, interrupts, polling) with self-test, selection and
demotion; block send/receive API with completions on the BT task; board info; BD_ADDR seed;
reset safety.

Out: anything HCI (P2: H4, chipset driver, firmware download, `0xFC18`, `0xFC01`), the run loop
(P2), the device and tools (P7).

### 1.2 Sources (cited as [Xn])

Emu68 (local checkout, read-only):

- [E1] `src/raspi/start_rpi64.c:444-505, 610-621` — `map_peripheral_ranges()`: every `/soc` and
  `/scb` `ranges` entry is mapped from `0xF2000000` upwards in 2 MiB steps with
  `MMU_ATTR_DEVICE`, and the CPU address in the device tree is **rewritten** to the new address.
- [E2] `include/support_rpi.h:16-80` — PL011 register offsets and FR/LCRH/CR/ICR bits.
- [E3] `src/raspi/support_rpi.c:455-466` — divisor formula `(clock*4)/baud`, IBRD = bits 31:6,
  FBRD = bits 5:0.
- [E4] `src/pistorm/ps_protocol.c:122-133` (FSEL codes AF0=4 … AF3=7, AF4=3, AF5=2),
  `:215-237` (GPIO register file, `GPIO_PUP_PDN_CNTRL_REG0` at 0xE4), `:541-542` (BCM2711 pull
  encoding 01 = up).
- [E5] `src/pistorm/ps_protocol.h:42-49`, `src/pistorm/ps_classic_protocol.c:309-333` — CPRMAN at
  peripheral base + 0x101000, `CLK_PASSWD 0x5A000000`, GP0CTL 0x70 / GP0DIV 0x74, ENAB bit 4,
  KILL bit 5, BUSY bit 7, DIVI at bit 12, stop/wait-not-busy/divider/start/wait-busy sequence.
- [E6] `src/aarch64/intc.c:144-150` (Pi 3 local controller: GPU IRQ routed to core 0),
  `src/aarch64/vectors.c:2425-2484` (core 0 IRQ → `M68kReportInterrupt(1)`, GIC IAR/EOIR around
  it), `src/ExecutionLoop.c:799-806`.
- [E7] `src/M68k_LINEF.c:5031-5100` — 68k data-cache maintenance becomes ARM `dc ivac/civac/cvac`
  plus `dsb sy`; "an m68k NOP (a bare dsb sy)".
- [E8] `src/aarch64/mmu.c:657-664` (PiStorm: RAM blocks start at ≥ 0x01000000 and the DT
  `/memory` node is updated), `src/aarch64/start.c:1068-1090` (RAM mapped 1:1, cached).

Emu68-tools (`michalsc/*`):

- [T1] `mailbox.resource` `src/rawcommand.c`, `setgpiostate.c`, `getgpiostate.c`,
  `getclockrate.c` (tag **0x00030047**, the *measured* rate), `setclockrate.c`, `mbox.c`.
- [T2] `VideoCore.card` `src/vblank.c` (commit 2016d83, 2026-10-23): VC4 interrupt through the
  BCM2836/2837 ARM controller (`/soc/interrupt-controller@7e00b200`, compatible
  `brcm,bcm2836-armctrl-ic`, ENABLE_1 at +0x10, DISABLE_1 at +0x1C, bank<<5|bit) as an
  `INTB_EXTER` server returning with Z set; VC6 through `gic400.library` ≥ 1.3,
  `AddIntServerEx(irq, 0, FALSE, …)`, `irq = cells[1] + 32` when `cells[0] == 0`.
- [T3] `gic400.library` `src/gic400_api.c:475-570` — dispatcher on `INTB_EXTER`, handler called
  with A1 = `is_Data`, D0 = irq, A6 = SysBase, EOI after the handler; `AddIntServerEx` fails when
  another server owns the IRQ. README: "system will hang after a soft reset if interrupts were
  enabled".
- [T4] `WiFiPi.device` `src/init.c:802-893` — GPFSEL3 read-modify-write preserving GPIO 30–33,
  pulls via `0xEC`, GPCLK2 setup present but `#if 0`, **pulses expander pin 1 (0 then 1)** at init;
  `src/mbox.c:229-276`.
- [T5] `unicam.resource` `src/unicam.c:216`, `constructdl.c` — bus address `0xC0000000 | addr`.
- [T6] `Emu68-tools-old` `68040.library/src/cachepredma.c`, `cachepostdma.c`.

Linux, device trees, firmware:

- [L1] `drivers/gpio/gpio-raspberrypi-exp.c` (scratchpad `rpiexp.c`): expander pin = offset + 128,
  first value word is the status (0 = OK) for GET/SET_GPIO_STATE and GET/SET_GPIO_CONFIG.
  `drivers/firmware/raspberrypi.c` checks only the answer code of the buffer (`buf[1]`); the
  tag's response bit (bit 31 of its length word) is never read (rpi-6.6.y, read 2026-12-11).
- [L2] `include/soc/bcm2835/raspberrypi-firmware.h`: tags 0x00010002 revision, 0x00010003 MAC,
  0x00010004 serial, 0x00030001/0x00038001 clock state, 0x00030002/0x00038002 clock rate,
  0x00030041/0x00038041 GPIO state, 0x00030043/0x00038043 GPIO config, 0x00060001 DMA channels;
  clock id 2 = UART.
- [D1] Raspberry Pi downstream DTS (rpi-6.6.y): `bcm2710-rpi-3-b-plus.dts`, `bcm2710-rpi-3-b.dts`,
  `bcm2710-rpi-zero-2-w.dts`, `bcm271x-rpi-bt.dtsi`, `bcm2708-rpi-bt.dtsi`,
  `bcm2711-rpi-4-b.dts`, `bcm2711-rpi-cm4.dtsi`, `bcm2711.dtsi`, `bcm2711-rpi-ds.dtsi`,
  `bcm2835-common.dtsi`, `bcm283x.dtsi`, `bcm2837.dtsi`.
- [D2] mainline `bcm2837-rpi-3-a-plus.dts`, `bcm2837-rpi-3-b(-plus).dts`,
  `bcm2837-rpi-zero-2-w.dts`.
- [F1] `raspberrypi/firmware` `boot/` listing: `bcm2710-rpi-3-b.dtb`, `-3-b-plus.dtb`,
  `-zero-2-w.dtb`, `bcm2711-rpi-4-b.dtb`, `-cm4.dtb`; **no `-3-a-plus.dtb`**.
- [B1] BTstack (pinned) `src/hci_transport_h4.c:185-195, 301-385, 480-500`, `src/hci.c:1933-2195`,
  `src/btstack_uart.h`, `platform/embedded/hal_uart_dma.h`, `src/btstack_uart_block.h`.
- [DS] BCM2835 ARM Peripherals, BCM2711 ARM Peripherals, ARM PL011 TRM (DDI 0183). Not fetched in
  this package; values taken from them and not also present in E/T sources are marked UNVERIFIED.

aga-storm and RGB2RTG were not read.

---

## 2. Files

All files are in `src/hw/`; no C library.

| File | Job | Uses |
|---|---|---|
| `hw.h` | Public interface for P2 and P7 (§3) | `common/errors.h` |
| `hw_private.h` | `struct HWState`, `struct HWPlatform`, model entry, DMA/ring structures, internal prototypes, the global `hw` | `hw.h`, `hw_regs.h` |
| `hw_regs.h` | Register offsets and bit fields: PL011, GPIO, CPRMAN, DMA, ARMCTRL, system timer; mailbox tag ids; DMA DREQ numbers | — |
| `hw_main.c` | `hw_init`, `hw_shutdown`, `hw_set_policy`, `hw_get_info`, `hw_get_bdaddr_seed`, `hw_quiesce`, reset handler | all |
| `hw_models.c` | Per-model fallback table, revision decoding | — |
| `hw_pl011.c` | PL011 behind `struct HWUartOps` (BCM2837, BCM2711) | `hw_clock.c` |
| `hw_ns16550.c` | 16550 behind `struct HWUartOps` (BCM2712) | — |
| `hw_bcm2712.c` | BCM2712 pin controller and gio block (§23) | — |
| `hw_dt.c` | Device-tree probe into `struct HWPlatform` | `devicetree.resource` |
| `hw_mbox.c` | Mailbox property tags over `MB_RawCommand` | `mailbox.resource` |
| `hw_time.c` | System-timer clock, busy delays, `timer.device` delays and the poll timer | `timer.device` |
| `hw_gpio.c` | Function select, pulls (BCM2835/2837 and BCM2711), SoC GPIO level, UART pin setup | `hw_time.c` |
| `hw_clock.c` | LPO on GPCLK2, UART clock, baud divisors | `hw_mbox.c`, `hw_gpio.c` |
| `hw_power.c` | `hw_power`, `hw_power_shared`, power-line drivers, CTS probe | `hw_mbox.c`, `hw_gpio.c`, `hw_clock.c` |
| `hw_uart.c` | Transport over `hw.u` (§23.2), public UART API, back-end selection, self-test, `hw_signals`/`hw_service` | `hw_pio.c`, `hw_irq.c`, `hw_dma.c` |
| `hw_pio.c` | Programmed I/O: FIFO drain/fill and the soft RX ring (polling and interrupt modes) | — |
| `hw_irq.c` | Interrupt back end: GIC via `gic400.library`, legacy ARMCTRL, the handler and its asm stub | `gic400.library` |
| `hw_dma.c` | DMA back end: channel claim, reachable buffers, control blocks, TX and RX chain | exec cache calls |

Library bases: P1 keeps `devicetree.resource`, `mailbox.resource`, the timer and keyboard requests
in `struct HWState`; `hw_irq.c` keeps the `gic400.library` base for its inline calls. `SysBase` is
the global of P7.

---

## 3. `hw.h` — the public interface

The header is the reference: `struct HWInfo` / `struct HWStats`, the `HW_*` constants, the
`hw_set_policy()` flags, the functions with their rules (task, blocking, callbacks) and the errors
each one returns.

- `HWInfo` uses only fixed-size fields, so INFO and `BTCMD_GETINFO` can copy it.
- The callbacks match BTstack's `block_handler` shape (`void (*)(void)`, B1).
- `hw_init()` reads no settings. P7 maps them before it: `hw_set_policy(map(bc_Transport) | START
  switches)`, with AUTO → `HW_POLICY_DEFAULT`, POLL → `NO_DMA | NO_IRQ`, IRQ → `NO_DMA`, DMA → 0.
  The switches `NODMA`, `NOIRQ` (both interrupt bits) and `NOFLOW` OR in theirs.

How P2 must use it:

1. `hw_uart_open()` on the BT task, before `hw_power(TRUE)`; `hw_uart_set_callbacks()` with
   BTstack's block handlers. Open at 115200.
2. Wait on `hw_signals()` (re-read the mask after open and close) and call `hw_service()` whenever
   any of them is set.
3. Choose the main baud rate ≤ `HWInfo.max_baud`, read after `hw_power(TRUE)`: the CTS probe can
   lower it.
4. One send and one receive at a time.
5. If `hw_power_shared()` is TRUE a power cycle is not available: recover with `HCI_Reset`. Expect
   chip resets nobody asked for when `WiFiPi.device` initialises on a board with a shared line (T4).
6. At shutdown `hw_power(FALSE)` comes before `hw_uart_close()`.

---

## 4. Internal data structures

`hw_private.h` defines them, with the internal prototypes and which of them may run in any context:
`struct HWPlatform` (the result of discovery, with the source of each value), `struct HWModelEntry`
(a row of the table of §5.3) and `struct HWState`, the single instance `hw` in BSS. The interrupt
handler and the reset handler reach it through `is_Data`.

---

## 5. Platform discovery (`hw_init`, `hw_dt.c`, `hw_models.c`)

### 5.1 Board identification

1. `/system` `linux,revision`, else `MB_RawCommand` tag 0x00010002 (L2) → `revision`.
2. New-style code (bit 23 set): `type = (rev >> 4) & 0xFF`, `processor = (rev >> 12) & 0xF`
   (0 = BCM2835, 1 = BCM2836, 2 = BCM2837, 3 = BCM2711, 4 = BCM2712) (UNVERIFIED: Raspberry Pi revision-code
   documentation, not fetched). Old-style codes (bit 23 clear) are Pi 1/2: no Bluetooth →
   `model = UNKNOWN`.
3. `hw_model_lookup(rev)` → table entry or NULL. The SoC comes from the DT root `compatible`
   (`brcm,bcm2711` → BCM2711, `brcm,bcm2837`/`brcm,bcm2710` → BCM2837) when the table has no entry.

### 5.2 Device-tree probe (`hw_dt_probe`)

All cells are big-endian in the tree, which is native order on the 68k: read as `ULONG`. Every
step that fails leaves the field at "not found" and records nothing; the table fills it in §5.4.

| Step | Lookup | Result |
|---|---|---|
| 1 | `/soc` `#address-cells` (child), `/` `#address-cells` (parent), `/soc` `#size-cells`; `/soc` `ranges` | `ranges[]`: child = last child cell, parent = **last** parent cell (Emu68 rewrites only that cell, E1), size = last size cell. Up to 4 entries. |
| 2 | `/soc` `dma-ranges` (same cell counts) | `dma_ranges[]` (Pi 3: `<0xc0000000 0x00000000 0x3f000000>`, Pi 4: `<0xc0000000 0x0 0x00000000 0x40000000>`, D1) |
| 3 | `/memory` (and `/memory@0`) `reg`, root cell counts | `mem[]` entries below 4 GiB (Emu68 updates them, E8) |
| 4 | `bus_to_cpu(0x7E000000)` | `periph_cpu`; then GPIO 0x7E200000, CPRMAN 0x7E101000, system timer 0x7E003000, ARMCTRL 0x7E00B200 translated the same way |
| 5 | UART node: `/aliases` `bluetooth` → path of the bt node; its parent is the UART. Else `/soc/serial@7e201000`. Check `compatible` contains `arm,pl011`. | `uart_bus` = first `reg` cell; `uart_cpu = bus_to_cpu(uart_bus)` |
| 6 | UART `arm,primecell-periphid` | revision = bits 23:20; `fifo_depth = rev < 3 ? 16 : 32` (Linux amba-pl011 rule; BCM2837 DT says 0x00241011 → 16, BCM2711 0x00341011 → 32, D1) |
| 7 | UART `interrupts` | 3 cells and cell0 == 0 → `HW_IRQ_GIC`, `irq = cell1 + 32` (T2); 2 cells and cell0 ∈ {1,2}, cell1 < 32 → `HW_IRQ_ARMCTRL`, `irq = cell0 << 5 | cell1` (T2). Pi 3: `<2 25>` → 0x59; Pi 4: `<0 121 4>` → 153 (D1). For ARMCTRL also check `/soc/interrupt-controller@7e00b200` `compatible` = `brcm,bcm2836-armctrl-ic` (T2), else no IRQ. |
| 8 | UART `pinctrl-0` (list of phandles) → children of the GPIO node (`/soc/gpio@7e200000`) with matching `phandle`; each has `brcm,pins`, `brcm,function`, `brcm,pull` | `pins[]` for 30–33 and 43; `flow_wired` if 30 and 31 appear with function 7; `lpo_needed` if 43 appears with function 4 |
| 9 | UART `uart-has-rtscts` | sets `flow_wired` too |
| 10 | bt node `shutdown-gpios` = `<phandle pin flags>` | find the phandle among: children of `/soc/firmware` with `compatible` = `raspberrypi,firmware-gpio` → `HW_PWR_EXPANDER`; `/soc/gpio@7e200000` → `HW_PWR_SOCGPIO`. `active_high = (flags & 1) == 0`. |
| 11 | expander `gpio-line-names` (NUL-separated list), entry `pin`; and `/wifi-pwrseq` `reset-gpios` | `power.shared` if the name contains `WL`, or if `reset-gpios` names the same phandle and pin |
| 12 | bt node `max-speed`, `local-bd-address` (6 bytes, little-endian per the Linux binding, UNVERIFIED whether the firmware fills it) | `dt_max_speed`; `bd_dt` reversed to MSB-first, valid if not all 0 and not all 0xFF |
| 13 | DMA node: `/soc/dma@7e007000`, `compatible` contains `brcm,bcm2835-dma` | `dma_bus` = `reg`; `dma_mask` = `brcm,dma-channel-mask` (Pi 3 0x7f35, Pi 4 0x07f5, D1) |
| 14 | `/clocks/clk-osc` `clock-frequency` | `osc_hz` (19200000 Pi 3, 54000000 Pi 4, D1) |

`bus_to_cpu(bus)`: for each `ranges` entry with `child ≤ bus < child + size` → `bus − child +
parent`; none → 0 (not found). Under Emu68 the result is `0xF2xxxxxx` (E1).

`bus_for_dma(cpu, len)` (used by `hw_dma.c`): the buffer must lie inside one `mem[]` entry (Pi
DRAM, E8) **and** inside one `dma_ranges` entry: `bus = cpu − parent + child`. Otherwise 0.
Without `dma-ranges`, fallback `0xC0000000 | cpu` for `cpu < 0x3F000000` (T5, Pi 3 practice).

Phandle search: `dt_find_by_phandle(parent, ph)` walks the children of the parent and compares the
`phandle` (or `linux,phandle`) property. Only the three parents above are searched, so no full-tree
walk is needed.

### 5.3 Per-model fallback table (`hw_models.c`)

| rev type | Model | SoC | Power (kind, pin) | Shared | Alt pin | LPO 43 | Flow wired | DMA mask | IRQ | FIFO | max-speed |
|---|---|---|---|---|---|---|---|---|---|---|---|
| 0x08 | Pi 3B | 2837 | expander 0 | no | — | yes | **no** | 0x7f35 | ARMCTRL 0x59 | 16 | 921600 |
| 0x0D | Pi 3B+ | 2837 | expander 0 | no | — | yes | yes | 0x7f35 | ARMCTRL 0x59 | 16 | 3000000 |
| 0x0E | Pi 3A+ | 2837 | expander 0 | **yes** | **1** | yes | yes | 0x7f35 | ARMCTRL 0x59 | 16 | 3000000 |
| 0x12 | Zero 2 W | 2837 | SoC GPIO 42 | no | — | yes | yes | 0x7f35 | ARMCTRL 0x59 | 16 | 3000000 |
| 0x11 | Pi 4B | 2711 | expander 0 | no | — | no | yes | 0x07f5 | GIC 153 | 32 | 3000000 |
| 0x14 | CM4 | 2711 | expander 0 | no | — | no | yes | 0x07f5 | GIC 153 | 32 | 3000000 |

Sources: power pins and names D1 (3B, 3B+, 4B, CM4 `expgpio 0` "BT_ON"; Zero 2 W `gpio 42`,
WL_ON on GPIO 41) and D2 (3A+ single `BT_WL_ON` line 1 with the "driven by a single GPIO"
comment). LPO D1 (`bt_pins` 43 ALT0 on 3B/3B+/Zero 2 W; empty on Pi 4). Flow: D2 (mainline 3B uses
only `uart0_gpio32`; 3B+, 3A+ and Zero 2 W use `uart0_ctsrts_gpio30`; D1 Pi 4 and CM4 use
`uart0_ctsrts_gpio30` before the downstream override). DMA masks, IRQ cells, periphid D1.
max-speed D1 (`bcm271x-rpi-bt.dtsi` 3000000, 3B overrides 921600; Zero 2 W via
`bcm2708-rpi-bt.dtsi` 3000000). Revision type codes UNVERIFIED (Raspberry Pi documentation, not
fetched; test point T1 logs the real value).

Constants (last resort, `HW_SRC_CONST`): `periph_cpu = 0xF2000000` (Emu68's first mapping, E1;
same fallback as `i2c.library`), UART bus 0x7E201000, GPIO 0x7E200000, CPRMAN 0x7E101000,
DMA 0x7E007000, system timer 0x7E003000, ARMCTRL 0x7E00B200, `osc_hz` 19.2 MHz (2837) or
54 MHz (2711), DMA bus alias `0xC0000000`, window 1 GiB − 16 MiB (2837) / 1 GiB (2711).

### 5.4 Merge rules

- Each field: DT value if found, else table, else constant; `src_*` and the `HWF_DT*` / `HWF_TABLE`
  flags record the origin.
- `flow_wired = DT(step 8 or 9) OR table.flow_wired`. The downstream 3B+ and Pi 4 trees list only
  pins 32/33 (D1) although the lines exist (D2), so the table may turn flow on; the run-time CTS
  probe (§8.4) turns it off again if CTS never asserts.
- `power.shared = DT(step 11) OR table.power_shared`. The table wins for the 3A+, whose firmware
  tree is the 3B+ one (F1) and names line 0 "BT_ON".
- `power_alt`: only from the table (3A+: expander 1), only if it differs from `power.pin`;
  it is always treated as shared.
- `dma_mask`: DT → mailbox tag 0x00060001 (L2) → table. Then restricted: bit 15 cleared
  (channel 15 is elsewhere), on BCM2711 bits 11–14 cleared (DMA4 channels with another register
  layout, D1 `bcm2711-rpi-ds.dtsi`).
- `max_speed = DT max-speed` if present, else table; it only caps `HWInfo.max_baud` (§10.5).
- No `uart_cpu` or no power line after merging → `BTERR_HWFAIL`.

### 5.5 Sanity checks in `hw_init`

1. PL011 identity: read PeriphID0/1 at UART + 0xFE0, 0xFE4; the part number
   `(ID1 & 0x0F) << 8 | ID0` must be 0x011 (E2; register offsets UNVERIFIED, PL011 TRM). On the
   BCM2711 (Pi 4B, CM4) these registers read 0 while the UART itself answers: there the UART node's
   `arm,primecell-periphid` decides, as it does for Linux. A part number other than 0 is never
   overridden. Mismatch → `BTERR_HWFAIL`.
2. `CR.UARTEN` already set → `HWF_UART_BUSY_AT_INIT` and a warning (a previous BoingTooth after a
   warm reboot, or a foreign user). Not fatal.
3. Single instance: `FindSemaphore("BoingTooth.hw")` under `Forbid()`; present → `BTERR_BUSY`;
   else `AddSemaphore(&hw.guard)`.

---

## 6. Registers (`hw_regs.h`)

`hw_regs.h` has the offsets, bits and mailbox tags. All registers are 32-bit little endian: accessed
only with `rd32le`/`wr32le` (`src/common/mmio.h`). After a group of writes that must be ordered
against DMA memory or other MMIO, `MMIO_BARRIER()` = 68k `nop`, which Emu68 turns into `dsb sy` (E7).
Peripheral space is device memory under Emu68 (E1).

What is not obvious from the header:

- **PL011:** `LCRH` is written after `IBRD`/`FBRD`, it latches them (TRM). `FR.CTS` = 1 means
  nUARTCTS low, chip ready. `IFLS` = 1/2 for both FIFOs: RTS deasserts at the RX watermark, which
  leaves half a FIFO of headroom (TRM, UNVERIFIED).
- **GPIO:** FSEL codes (E4): input 000, output 001, ALT0 100, ALT1 101, ALT2 110, **ALT3 111**,
  ALT4 011, ALT5 010. `i2c.library`'s `GPIO_AF_3 = 0b110` is wrong and is not used (STUDY §11).
  The pull encodings differ: `GPPUD` 1 down, 2 up; BCM2711 registers 01 up, 10 down.
- **GPCLK2** = GP0's registers + 0x10, same layout (E5, DERIVED; T4 uses the same offsets).
- **DMA:** from the BCM2835 datasheet §4 (UNVERIFIED in E/T sources; the self-test checks it).
  DREQ 12 = UART0 TX, 14 = UART0 RX. Widths are 32 or 128 bits only: one received character occupies
  one 32-bit word (a DR read), one transmitted character must be one 32-bit word written to DR.
  Channels 7–14 (BCM2837) / 7–10 (BCM2711) are "lite": TXFR_LEN ≤ 65535, no 2D, enough here.
- **ARMCTRL** (BCM2837): enable register = `ENABLE_1 + ((irq >> 5) − 1) × 4`, bit = `irq & 31` (T2).
  UART0 is bank 2 bit 25 = 0x59.
- **System timer:** CLO, free-running 1 MHz (also used by `mailbox.resource` and WiFiPi, T1/T4).
- **Mailbox:** clock id 2 = UART; expander pins are 128 + pin; the first response word of the GPIO
  tags is the status, 0 = OK (L1, L2).

`hw_mbox.c` builds each request in host order (`MB_RawCommand` converts, T1). A tag succeeds if the
buffer's answer code is 0x80000000 and the tag's response bit is set; the expander tags do without
the response bit (§8.1). The request puts 128 + pin in the status word, so status 0 also shows that
the firmware wrote the answer.

---

## 7. GPIO (`hw_gpio.c`)

### 7.1 Function select

`hw_gpio_set_function(pin, fsel)`: `reg = GPFSEL0 + (pin / 10) × 4`, `shift = (pin % 10) × 3`;
read-modify-write inside `Disable()`/`Enable()` (other drivers write GPFSEL3/4 too, e.g. WiFiPi
for 34–39, T4; Disable keeps our RMW atomic against interrupts and task switches on this CPU).

### 7.2 Pulls

`hw_gpio_set_pulls(pins[], pulls[], n)`, pull in DT encoding (0 none, 1 down, 2 up):

- **BCM2711:** per pin, RMW of `GPIO_PUP_PDN_CNTRL_REG(pin/16)` bits `(pin%16)×2`, value
  none → 00, up → 01, down → 10, inside `Disable()`.
- **BCM2837:** for each distinct pull value v among the pins: `GPPUD = v`; wait 2 µs;
  `GPPUDCLKn = mask of pins with v` (n per bank); wait 2 µs; `GPPUD = 0`; `GPPUDCLKn = 0`.
  The datasheet asks for 150 core cycles each (≤ 0.6 µs at ≥ 250 MHz); 2 µs on the system timer
  covers it. Whole sequence inside `Disable()` (≤ 10 µs).
- SoC from `plat.soc`; never both mechanisms.

### 7.3 UART pin setup (`hw_gpio_setup_uart(BOOL flow)`)

| GPIO | Signal | Function | Pull |
|---|---|---|---|
| 30 | CTS (input from chip RTS) | ALT3 if `flow_wired`, else untouched | up (deasserted when floating) |
| 31 | RTS (output to chip CTS) | ALT3 if `flow_wired`, else untouched | none |
| 32 | TXD | ALT3 | none |
| 33 | RXD | ALT3 | up |

DT `brcm,pull` values override the table when present (Zero 2 W DT: 30 up, 31 none, 32 none,
33 up; 3B+ DT: 32 none, 33 up — D1). Order: pulls first, then functions, so no pin floats as an
ALT3 input.

### 7.4 Other helpers

- `hw_gpio_write(pin, high)`: GPSET/GPCLR bank `pin/32`, bit `pin%32`.
- `hw_gpio_read(pin)`: GPLEV.
- `hw_gpio_isolate_tx(BOOL isolate)` (self-test): isolate → GPIO 32 and (if flow) 31 set high
  through GPSET, then function output (idle mark level on TXD, RTS deasserted, so nothing
  reaches the chip and the chip is asked not to send); restore → ALT3.

---

## 8. Chip power (`hw_power.c`)

### 8.1 Lines

- `HW_PWR_EXPANDER`: `hw_mbox_exp_set(pin, level)` with tag 0x00038041, value `128 + pin` (L1;
  **not** `MB_SetGPIOState(128 + pin, …)`, which would give 256 + pin, T1). Success = answer
  code OK and status word 0; the tag's response bit is not required for the GPIO tags (L1). On
  the CM4 and the Pi 4 B a set took effect while its answer failed that bit check (issue #3).
  Otherwise: read the pin back with 0x00030041 (up to 3 tries, 1 ms apart) and accept the set if
  it shows the wanted state. Still not: the line may be configured as input, so read its config
  (0x00030043) and set it as output with the existing polarity and the wanted state (0x00038043),
  as Linux does for `direction_output` (L1); then read back again. Every failed call logs the
  answer code, the tag length word and the status.
- `HW_PWR_SOCGPIO`: `hw_gpio_write(pin, level)` then `hw_gpio_set_function(pin, OUTPUT)` (level
  before function, no glitch).
- Level = `on ^ !active_high`.

### 8.2 `hw_power(TRUE)`

While the UART is open, RTS is held deasserted (`HW_UM_HOLD`) until the line is up: a Broadcom chip
that sees RTS asserted at power-on starts in its autobaud boot mode and answers only HCI_Reset and
the download commands (reported on a CM5 Lite, issue #6; Linux `bcm_open()` does the same). This
applies to every model and has not been tested on the Pi 3 and Pi 4 yet.

1. `hw_lpo_ensure()` (§9) — before the line goes high, as `hci_bcm` enables the LPO before
   shutdown (hardware.md §2).
2. For the primary line, then `power_alt` if present: read the current level (expander tag
   0x00030041 / GPLEV). First call ever: if already high → `HWF_POWER_WAS_ON`.
   If low → set high, `changed = TRUE`.
3. If `changed`: `hw_delay_ms(120)` (hci_bcm 100–120 ms, hardware.md §4).
4. `power_state = ON`; `cts_probe_pending = TRUE`; if the UART is open, run the CTS probe now
   (§8.4), else `hw_uart_open()` runs it.
5. Errors: mailbox failure on the primary line → `BTERR_HWFAIL` (state UNKNOWN); on the alt line →
   warning only. Around a power-on the state of expander pins 0–7 is logged (T3).

### 8.3 `hw_power(FALSE)`

- Shared primary line (or any shared line): nothing is changed; log once; return `BT_OK`;
  `power_state` stays ON. P2 decides recovery with `hw_power_shared()`.
- Own line: set low; `hw_delay_ms(50)` so a following power-on is a real power cycle (choice;
  Linux has no explicit off time, UNVERIFIED as minimum); `power_state = OFF`.
- `power_alt` (3A+) is shared by definition and never lowered.

### 8.4 CTS probe (flow-control confirmation)

Runs once per power-on when the UART is open with `flow_wired` and the line is on: poll `FR.CTS`
every 1 ms for up to 50 ms. The chip asserts its RTS once it runs (UNVERIFIED; T4).

- Seen → `HWF_FLOW_CONFIRMED`.
- Never seen → automatic flow control off in `umode`, our RTS held asserted for a chip that does look
  at it, `HWF_FLOW_ACTIVE` cleared, warning logged, `max_baud` recomputed (§10.5). The failure is
  remembered (`flow_failed`) across every re-open of the UART (baud hunt, resync) until the next
  `hw_power(TRUE)`, which turns the lines on again and arms a new probe, even with the UART already
  open. On a shared line `hw_power(FALSE)` leaves the chip on, but the next `hw_power(TRUE)` still
  probes again.
- Policy `NO_FLOW` skips the probe.

### 8.5 State machine

```
UNKNOWN --hw_power(TRUE) ok--> ON --hw_power(FALSE), own line--> OFF --hw_power(TRUE)--> ON
UNKNOWN/ON/OFF --mailbox failure--> UNKNOWN (error returned)
ON --hw_power(FALSE), shared--> ON (no change)
```

`hw_power_shared()` = `plat.power.shared || plat.power_alt.kind != HW_PWR_NONE`.

---

## 9. LPO 32.768 kHz (`hw_clock.c`)

`hw_lpo_ensure()`:

1. `lpo_needed` false → `HW_LPO_NOT_NEEDED`, return OK (Pi 4/CM4).
2. Check: `CTL = rd(CM_GP2CTL)`; running if `ENAB && BUSY`, and GPIO 43 FSEL = ALT0. If running
   and `SRC == 1`: compute `osc / (DIVI + DIVF/4096)`; outside 32768 ± 1 % → warning only (the
   firmware or WiFiPi owns it). Running → `HW_LPO_RUNNING`, leave alone (never reprogram a
   running clock other software may rely on).
3. Not running → program (E5 sequence, GP2 offsets):
   1. `CTL = PASSWD | (CTL & 0xFFFFFF & ~ENAB)`; wait BUSY = 0 (≤ 1 ms, else KILL bit 5 once and
      wait again).
   2. `DIV = PASSWD | DIVI << 12 | DIVF`: 19.2 MHz → DIVI 585, DIVF 3840 (585.9375, exact
      32768 Hz); 54 MHz → DIVI 1647, DIVF 3888 (1647.94921875, exact); other `osc_hz` →
      `div×4096 = osc×4096/32768` rounded.
   3. `CTL = PASSWD | MASH(1) | SRC(1)`; wait 10 µs.
   4. `CTL = PASSWD | MASH(1) | SRC(1) | ENAB`; wait BUSY = 1 (≤ 1 ms).
      (Datasheet: do not change SRC/MASH while BUSY nor together with ENAB — E5 does the same
      two-step write.)
   5. GPIO 43: pull from the device tree, else none; FSEL ALT0.
   6. BUSY seen → `HW_LPO_PROGRAMMED`, else `HW_LPO_FAILED` (logged; power-on continues, the
      chip may still answer: T2).

---

## 10. UART clock and PL011 core (`hw_clock.c`, `hw_uart.c`)

### 10.1 Divisors

`hw_baud_divisors(clock, baud, &ibrd, &fbrd, &actual)`: `div64 = (clock × 4 + baud/2) / baud`
(E3 with rounding); `ibrd = div64 >> 6`, `fbrd = div64 & 63`; valid if `1 ≤ ibrd ≤ 65535`;
`actual = clock × 4 / div64`; accepted if `|actual − baud| ≤ baud × 15/1000`.
Examples at 48 MHz: 115200 → 26/3 (−0.02 %), 921600 → 3/16 (+0.16 %), 2000000 → 1/32,
3000000 → 1/0 (exact).

### 10.2 UART clock (`hw_uart_clock_ensure(baud, &clock)`)

1. Clock state (tag 0x00030001, id 2); off → set on (0x00038001).
2. Rate: tag 0x00030002 (the programmed rate; `MB_GetClockRate` returns the *measured* rate,
   0x00030047, T1, so it is not used for divisors).
3. Divisors valid at that rate → done.
4. Else `SET_CLOCK_RATE(2, 48000000)` (Linux `init_uart_clock` value; 48 MHz is what the
   PL011 needs for 3 Mbaud, hardware.md §3); read back with 0x00030002; recompute. Still invalid →
   `BTERR_UNSUPPORTED`. The PL011 is disabled (CR.UARTEN = 0) around the change (§10.4).
5. Requests above `HW_BAUD_LIMIT = 3000000` → `BTERR_UNSUPPORTED` without touching anything.

### 10.3 PL011 init (`hw_pl011_init(baud)`, inside `hw_uart_open`)

1. `IMSC = 0`, `DMACR = 0`.
2. `CR = 0`; wait `FR.BUSY = 0` (≤ 10 ms).
3. `LCRH = 0` (flushes both FIFOs), `ICR = 0x7FF`, `RSRECR = 0`.
4. Clock ensure + divisors (§10.2); `IBRD`, `FBRD`, then `LCRH = 0x70`.
5. `IFLS = 0x12`.
6. `CR = UARTEN | TXE | RXE` (flow bits added after the self-test, §11.6).

### 10.4 `hw_uart_set_baud(baud)` sequence

Precondition: open. BTstack changes the host baud only after the command complete event of
`0xFC18` (B1 `hci.c:2081-2195`), so TX is normally idle.

1. Validate and compute divisors at the current clock; note whether a clock change is needed
   (no hardware touched if the request is invalid → `BTERR_UNSUPPORTED`).
2. Drain TX: if `tx.busy`, run the TX progress function (§11.8) with `hw_delay_us(100)` steps,
   ≤ 100 ms; then wait `FR.TXFE && !FR.BUSY` ≤ 10 ms. Timeout → `BTERR_TIMEOUT`, nothing changed.
3. Hold the peer (flow active): `CR = cr_base & ~(RTSEN | RTS)` (nUARTRTS high); wait 2
   character times at the old baud (≥ 100 µs).
4. Empty the RX FIFO into the current back end: DMA → wait `FR.RXFE` ≤ 1 ms; PIO → drain under
   `Disable()`.
5. `CR = 0`; wait `!BUSY` ≤ 1 ms.
6. Clock change if needed (mailbox), recompute.
7. `IBRD`, `FBRD`, `LCRH = 0x70` (latch).
8. `CR = cr_base`; `MMIO_BARRIER()`. `baud = new`. If step 6 or 7 fails, the old divisors are
   restored and the error is returned.

### 10.5 `max_baud`

| Flow active | RX back end | max_baud |
|---|---|---|
| yes | any | min(3000000, plat.dt_max_speed or table max_speed, uart_clock_max/16) |
| no | DMA | min(460800, above) |
| no | IRQ or POLL | 115200 |

460800 without flow control is what Raspberry Pi OS's `btuart` uses (recollection of the
`pi-bluetooth` script, UNVERIFIED); without flow control and without DMA a 16-byte FIFO lasts
1.4 ms at 115200, which polling at 0.5 ms covers. `uart_clock_max` = 48 MHz (a choice:
we never request more).

---

## 11. Transports

### 11.1 Common model

- One outstanding send (`hw.tx`) and one outstanding receive (`hw.rx`). `send_block` starts the
  hardware at once; `receive_block` only records the request. Completion = flags evaluated in
  `hw_service()`, which calls `sent_cb`/`received_cb`.
- Never synchronous: BTstack's H4 calls `receive_block` from inside its `block_read` callback
  and checks `hci_transport_h4_read_active` afterwards (B1 `:185-195, 375-385`); a synchronous
  completion would recurse per packet fragment. Both API calls `Signal(task, kick)` so a call made
  outside `hw_service()` is picked up at the next run-loop turn.
- RX data path (the receive buffer is filled progressively, so ring space frees early):
  - POLL/IRQ: PL011 FIFO → soft ring (4 KiB) → `rx.buf`.
  - DMA: PL011 FIFO → DMA ring (16 × 256 words) → `rx.buf`.
- TX data path: `tx.buf` → FIFO (POLL/IRQ) or → word buffer → DMA → FIFO.
- H4 block sizes (B1): 1 byte (packet type), 2–4 bytes (header), payload ≤ the ACL/event size
  configured by P2 (≤ about 1 KiB). Sends are whole H4 packets (type byte + packet).

### 11.2 Polling back end (`hw_pio.c`)

- `hw_pio_rx_drain()`: `while (!(FR & RXFE) && ring not full) { d = DR; count flags; if (!BE)
  ring[head++] = d & 0xFF; }`. Ring full → stop (with flow control the FIFO fills and RTS
  deasserts; without it, OE is counted later). `last_rx_us` updated when bytes moved.
- `hw_pio_tx_fill(budget_us)`: `while (tx.off < tx.len && !(FR & TXFF)) DR = tx.buf[tx.off++];`
  in POLL mode it spins on TXFF up to `budget_us` (2000 µs per service call) to avoid one timer
  tick per 16 bytes; returns TRUE when the whole block is in the FIFO.
- `hw_pio_rx_copy(dst, max)`: copy from the soft ring; returns bytes copied.
- Poll timer intervals (§11.9).

### 11.3 Interrupt back end (`hw_irq.c`)

Attach (`hw_irq_attach()`), only if `irq_kind != NONE`, policy allows, and:

- GIC: `gic400.library` ≥ 1.3 (T2: 1.3 is the first that finds the GIC
  through `interrupt-parent`); `AddIntServerEx(irq, 0, FALSE /* level */, &irq_int)` = 0 (T3).
- ARMCTRL: `ARMCTRL` node compatible checked (§5.2 step 7) and policy allows legacy IRQs;
  `AddIntServer(INTB_EXTER, &irq_int)`, then write the ENABLE_2 bit (T2 order: server first,
  then controller). The UART raises nothing while `IMSC = 0`.

Detach: `IMSC = 0`; GIC → `RemIntServerEx`, `CloseLibrary`; ARMCTRL → DISABLE_2 bit, then
`RemIntServer(INTB_EXTER, …)`.

The handler returns at once when `MIS` is 0 (the `INTB_EXTER` chain is shared), drains the RX FIFO
into the soft ring (ring full → RX interrupts masked, `rx_masked`), refills the TX FIFO, clears the
error and timeout interrupts and signals the BT task. No Wait, no allocation, no log.
`hw_irq_stub` (asm) returns with Z set so the `INTB_EXTER` chain continues (T2); `gic400.library`
ignores the return value (T3). Same stub for both controllers.

IMSC in IRQ mode: `RXIM | RTIM | OEIM | BEIM` while RX is active; `TXIM` only while a block is
being sent. TX start: under `Disable()`: fill FIFO; if not complete, `IMSC |= TXIM` (the TX
interrupt fires when the level falls through the watermark, so the FIFO is filled first).
The task re-enables RX interrupts (`Disable(); IMSC |= RXIM|RTIM; rx_masked = 0; Enable();`)
when the soft ring has ≥ 1/4 free.

### 11.4 DMA back end (`hw_dma.c`)

**Channel claim** (`hw_dma_setup()`): candidates = `dma_mask` bits; for each candidate, highest
number first, lite channels before full ones (DEBUG.LITE): idle if `CS.ACTIVE == 0 &&
CONBLK_AD == 0`. TX takes the first idle, RX the second. Each claimed channel: `CS = RESET`,
wait 10 µs, `DEBUG = 7` (clear errors), `ENABLE |= 1 << ch` (RMW in `Disable()`, other bits
untouched). No system-wide allocator exists; picking high channels avoids low-first allocators
(§21 CI-10). Fewer than 2 idle channels → DMA unavailable.

**Memory** (`hw_dma_alloc_reachable()`): 17 control blocks, 16 KiB RX ring, 4 KiB TX words, on 64-byte
boundaries (whole cache lines owned). Try `AllocMem(MEMF_PUBLIC | MEMF_FAST)`; reachable if
`bus_for_dma()` (§5.2) is non-zero for the whole block. Else free it and, under `Forbid()`, try
`Allocate()` in each `MEMF_FAST` header of `SysBase->MemList`; keep the first reachable result
(`mem_mh` remembers the header for `Deallocate`). Else DMA unavailable.

**Cache maintenance:** Exec `CachePreDMA(addr, &len, DMA_ReadFromRAM)` after CPU writes that DMA
will read (clean), `CachePostDMA(addr, &len, 0)` before CPU reads of DMA-written memory
(invalidate). Under Emu68 these are `68040.library` routines that become ARM `dc civac`/`dc ivac`
by line plus `dsb` (T6, E7). Buffers own whole lines, so invalidating never loses CPU data.
The two calls are always made as a pair, one directly after the other with the same range and
flags (`hw_dma_clean()`, `hw_dma_invalidate()`): `mmu.library` counts the transfers between them
and does not change the MMU tables while one is open. Below, `CachePreDMA` stands for
`hw_dma_clean()` and `CachePostDMA` for `hw_dma_invalidate()`.

#### 11.4.1 TX

`hw_dma_tx_start(buf, len)` (len ≤ 65535, sent in runs of ≤ 1024 chars):

1. For the next run of n chars: `tx_words[i] = LE32(buf[off + i])`; `CachePreDMA(tx_words, 4n)`.
2. `cb[16] = { TI_TX, tx_words_bus, uart_bus + DR, 4n, 0, 0 }` (LE32); `CachePreDMA(cb[16])`.
3. `MMIO_BARRIER()`; `CONBLK_AD = cb_bus + 16×32`; `CS = CS_START`.
4. `tx.expect_us = n × 10 × 1000000 / baud + 50`.

`hw_dma_tx_poll()`: `cs = CS`; `cs & ERROR` or DEBUG errors → demote (§11.7); `cs & END` →
`CS = END` (W1C), advance `tx.off += n`; more → next run; else TRUE (done). Bytes reaching the
FIFO is enough for `sent` (BTstack only needs "can send again").

#### 11.4.2 RX chain

Segments s = 0..15, each `cb[s] = { TI_RX, uart_bus + DR, rx_ring_bus + s×1024, 1024, 0, next }`.
The chain is **linear**: at most 15 segments are armed, the last one has `nextconbk = 0`. When
the chain runs out, the DMA stops, the FIFO fills, RTS deasserts (flow) — nothing is
overwritten. After a crash the DMA writes at most the armed segments and stops.

Arming segment s (`hw_dma_seg_arm(s)`):

1. Fill its 256 words with the sentinel `0xFFFFFFFF` (a DR read has bits 31:12 = 0, so any word
   with those bits set has not been written by the DMA); `CachePreDMA` the segment.
2. `cb[s].nextconbk = 0`; `CachePreDMA(cb[s])`.
3. If a tail exists: `cb[tail].nextconbk = LE32(bus(cb[s]))`; `CachePreDMA(cb[tail])`.
4. Append s to `q`; `tail = s`; `MMIO_BARRIER()`.
5. If the channel is idle (`CS.ACTIVE == 0`): restart at the first armed segment whose last word
   is still the sentinel (after `CachePostDMA` of that line): `CONBLK_AD = bus(cb[that])`,
   `CS = CS_START`. (The DMA only stops at the end of a CB, so a stopped chain has no partial
   segment; a CB loaded before step 3 ends the chain early, which this step repairs.)

Start: arm segments 0..14; `DMACR |= RXDMAE`.

`hw_dma_rx_collect(dst, max)` → bytes, from the segment at the head of the queue:

1. Reads below `rx_known`, the write front seen by the last look, are served at once: those words
   were read after an invalidate and found written, so they are final. The 1-byte / header / payload
   reads of H4 therefore mostly touch neither the caches nor a register.
2. At the front, everything from its cache line to the end of the segment is invalidated and the
   front is searched again up to the first sentinel. New words refresh `last_rx_us` (§11.9).
3. The error bits of each word are counted (FE, PE, BE, OE); break characters are dropped.
4. A consumed segment is re-armed and goes to the chain's tail; `rx_known` starts again at 0.
5. After any look at the ring a stopped chain is restarted and the channel errors are checked.

The sentinel makes correctness independent of the DMA status registers. The full reasoning about
stale cache lines is in the comment above `hw_dma_rx_collect()`.

#### 11.4.3 Stop (`hw_dma_abort(ch)`)

`CS = 0` (pause: ACTIVE cleared), wait `!(CS & WAITING_FOR_OUTSTANDING_WRITES)` ≤ 1 ms,
`CS = RESET`, `CONBLK_AD = 0`. Order at close: `DMACR = 0` first (no more DREQs), then both
channels. All busy-waits use the system timer, so `hw_quiesce()` can call it.

### 11.5 Self-test (`hw_uart_selftest()`, at `hw_uart_open()`)

Runs with flow control off and `IMSC = 0`, at the open baud (115200 normally):

1. `hw_gpio_isolate_tx(TRUE)`; `CR |= LBE`; drain the FIFO.
2. **CPU loopback:** write 0xA5, read it back within 2 ms → `HWF_ST_LOOPBACK`. Fails → no further
   tests; all modes POLL (and a warning: loopback not working says the UART itself is suspect).
3. **IRQ** (if attached): `IMSC = RXIM | RTIM`; write 0x5A; wait ≤ 5 ms for `irq_count` to grow
   and the byte to appear in the soft ring → `HWF_ST_IRQ`. Then `IMSC = 0`, ring cleared.
   On Pi 3 this also proves that Emu68 forwards the GPU interrupt to the 68k (E6, T2).
4. **DMA RX:** start the RX chain; CPU writes the 7-byte pattern `A5 5A 00 FF 01 80 7E`; within
   5 ms all 7 must arrive with clean flags → `HWF_ST_DMA_RX`. Fewer (e.g. 6: the DMA only reacts
   to burst requests) → fail. Then stop the chain.
5. **DMA TX:** TX DMA of the same pattern, CPU drains RX; within 5 ms `END` and all 7 bytes →
   `HWF_ST_DMA_TX`.
6. `CR &= ~LBE`; drain; `hw_gpio_isolate_tx(FALSE)`; `ICR = 0x7FF`.
Results are cached until `hw_shutdown()`; a later open tests only a back end not tested before.
Total time ≤ 25 ms.

### 11.6 Selection

Per direction: DMA if the policy allows it, the channels and memory are there and its self-test
passed; else interrupts under the same conditions; else polling. DMA is first for both (bulk audio
TX; RX back-pressure without depending on the interrupt path). What no direction uses is released
(channels, interrupt server). RTS/CTS are switched on here if `flow_wired` and the policy allows.

### 11.7 Demotion at run time

- DMA error on TX (CS.ERROR or DEBUG errors): channel aborted; the rest of the block goes out from
  the character `SOURCE_AD` had reached (best effort: up to one FIFO of characters may be repeated or
  lost; logged); `tx_mode` = IRQ if attached, else POLL; `TXDMAE` cleared; `stats.demotions++`.
- DMA error on RX: what was collected is kept, the channel aborted, `RXDMAE` cleared,
  `rx_mode` = IRQ or POLL.
- No demotion from IRQ to POLL at run time (the self-test already proved the path); a missing
  interrupt is covered by the TX stall rule (§11.8) and P2's HCI timeouts.

### 11.8 `hw_service(sigs)` and the API functions

`hw_service()`, up to 32 rounds while there is progress:

1. Collect the poll timer. After a reset handler ran, only answer `KBD_RESETHANDLERDONE` (§12).
2. TX: advance the block in flight; when it is done, `sent_cb()`.
3. RX: drain the FIFO when polling, move bytes into the pending buffer; when it is full,
   `received_cb()`. Callbacks may call `send_block`/`receive_block`: those only set state (and start
   the TX hardware), so the next round picks the new request up.
4. IRQ mode: unmask RX when the soft ring has ≥ 1/4 free.
5. After 32 rounds signal itself, to yield to the rest of the run loop. Then a pending CTS probe,
   then the poll timer (§11.9).

A send while one is pending is refused, a second receive replaces the first; both are logged and
counted in `proto_errors` (BTstack does neither: H4 waits for `block_sent`, B1).

`HW_TX_STALL_MS` = 2000: with flow control a chip that stops reading would otherwise freeze
BTstack forever; the block is reported as sent and P2's HCI command timeout recovers.

### 11.9 Poll timer (`hw_time.c`)

One `timerequest` on `UNIT_MICROHZ`, port signal on the BT task. Interval:

- RX is DMA or POLL (always while open): interval 1 ms if a byte arrived in the last 50 ms or a
  receive has partial data, else 4 ms; POLL without flow control: 0.5 ms always. `last_rx_us` is
  set by the PIO drain and, in DMA mode, when `hw_dma_rx_collect()` finds new words. While
  `hw_set_realtime(TRUE)` (SCO) the interval is at most 1 ms in DMA and POLL mode.
- TX is DMA or POLL with a block in flight: DMA → remaining expected time (≥ 250 µs);
  POLL → 250 µs. TX by interrupt: 5 ms, a safety net for stalls and a lost interrupt.
`hw_timer_schedule()` takes the earliest need; if a request is armed with a deadline later than
the new one by more than 500 µs it is aborted (`AbortIO`/`WaitIO`) and re-armed. With RX by
interrupt and no send in flight the timer is idle.

---

## 12. Reset safety (`hw_main.c`)

- `hw_quiesce()`: if open and not quiesced: `IMSC = 0`; `DMACR = 0`; abort both DMA channels
  (§11.4.3); ARMCTRL → DISABLE_2 bit; GIC → `DisableInt(irq)`; `CR = 0`; set `HWF_QUIESCED`.
  Register writes and system-timer waits only; safe in interrupts, reset handlers and with
  `Disable()`. Idempotent.
- Reset handler: `hw_uart_open()` opens `keyboard.device` and adds `KBD_ADDRESETHANDLER` with
  `reset_int` (`is_Code` = asm stub calling `hw_reset_handler_c(hs)`): `hw_quiesce()`,
  `reset_pending = 1`, `Signal(task, sig_kick)`. `hw_service()` answers with
  `KBD_RESETHANDLERDONE`; if the BT task is stuck, keyboard.device's own timeout reboots anyway —
  the hardware is already quiet. Failure to install → warning only.
- Why: the DMA engine and the interrupt line survive a 68k reset; a running DMA would write into
  memory the next boot reuses, and `gic400.library` documents a hang after soft reset with
  interrupts enabled (T3).
- `ColdReboot()` (D9, P4) does not run reset handlers: P4 calls `hw_quiesce()` first.

---

## 13. BD_ADDR seed and board info

`hw_get_bdaddr_seed(out)` (MSB first):

1. `bd_dt_valid` → DT `local-bd-address` (`HW_BDSRC_DT`).
2. Mailbox MAC (0x00010003) valid (not all 0, not all FF): `out = MAC`, `out[3..5] ^= 0xAA`
   (`HW_BDSRC_MAC`). On a Pi 3 the MAC is `B8:27:EB` + serial low 24 bits, so this equals the
   Raspberry Pi OS `btuart` formula `b8:27:eb:(serial bytes XOR 0xaa)` (UNVERIFIED recollection),
   and it differs from the Ethernet/Wi-Fi MAC.
3. Serial (0x00010004): `B8:27:EB`, `(lo >> 16 & 0xFF) ^ 0xAA`, `(lo >> 8 & 0xFF) ^ 0xAA`,
   `(lo & 0xFF) ^ 0xAA` (`HW_BDSRC_SERIAL`).
4. Else `BTERR_NOTFOUND`.
P2 decides whether to use it (only when the chip reports an invalid address, STUDY §4.3 step 8)
and sends it with `0xFC01`.

`hw_get_info(info)`: `Forbid()`; copy flags, platform fields, modes, power/LPO state, stats;
`Permit()`. Callable from any task (P7 quick-safe `BTCMD_GETINFO`).

---

## 15. State machines

UART driver:

```
CLOSED --hw_uart_open ok--> OPEN --hw_uart_close--> CLOSED
OPEN --hw_quiesce--> QUIESCED (requests dead, signals stay) --hw_uart_close--> CLOSED
```
TX request: `IDLE --send_block--> BUSY --hardware done | stall--> DONE --hw_service: sent_cb--> IDLE`.
RX request: `NONE --receive_block--> WAIT(got < len) --data--> WAIT … --got == len, hw_service:
received_cb--> NONE` (the callback normally issues the next `receive_block`).
RX DMA segment: `FREE --arm--> ARMED --DMA loads CB--> FILLING --CB end--> FILLED --consumed-->
FREE --arm--> …` (at most 15 ARMED/FILLING/FILLED at once).
Back end per direction: `NONE --open--> DMA | IRQ | POLL`; `DMA --error--> IRQ | POLL`.
Power: §8.5. LPO: `UNCHECKED --ensure--> NOT_NEEDED | RUNNING | PROGRAMMED | FAILED`.

---

## 16. Timing

| What | Value | Source / reason |
|---|---|---|
| Power-on settle | 120 ms | hci_bcm 100–120 ms (hardware.md §4) |
| Power-off hold | 50 ms | choice (UNVERIFIED minimum) |
| CTS probe | ≤ 50 ms, 1 ms steps | choice |
| GPPUD set-up/hold | 2 µs each | datasheet 150 cycles |
| GPCLK BUSY waits | ≤ 1 ms | E5 waits without limit; bounded here |
| PL011 disable (`!BUSY`) | ≤ 10 ms (open), ≤ 1 ms (baud) | one character at 115200 = 87 µs |
| Baud change TX drain | ≤ 100 ms + 10 ms | longest ACL at 115200 ≈ 90 ms |
| Peer hold before baud change | 2 characters, ≥ 100 µs | |
| Self-test windows | 2 ms / 5 ms per test, ≤ 25 ms total | 7 chars at 115200 = 0.6 ms |
| DMA abort wait | ≤ 1 ms | |
| Poll interval RX | 1 ms active, 4 ms idle, 0.5 ms without flow | §11.9 |
| Poll interval TX | expected time (DMA), 250 µs (POLL) | §11.9 |
| POLL TX spin budget | 2 ms per service call | |
| TX stall | 2000 ms | §11.8 |
| Mailbox | 3 s timeout inside `mailbox.resource` (T1) | |

---

## 17. Error handling

| Condition | Detection | Action | Reported |
|---|---|---|---|
| `mailbox.resource` missing (not on the BCM2712, which does not need it) | `OpenResource` | `hw_init` fails | `BTERR_NOMEM` |
| `devicetree.resource` missing | `OpenResource` | table + constants | `HWF_DT` clear |
| Unknown board and no DT data | merge | `hw_init` fails | `BTERR_HWFAIL` |
| BCM2712: Emu68 maps no address for the UART or the power line | merge | `hw_init` fails, ranges and windows logged (§23.1) | `BTERR_HWFAIL` |
| Not a PL011 at the address | PeriphID | `hw_init` fails | `BTERR_HWFAIL` |
| Second instance | semaphore | `hw_init` fails | `BTERR_BUSY` |
| Mailbox tag failure (power) | status words | `hw_power` fails | `BTERR_HWFAIL` |
| LPO not starting | BUSY never 1 | continue | `HW_LPO_FAILED`, log |
| Baud not reachable | divisors, clock read-back | nothing changed | `BTERR_UNSUPPORTED` |
| TX does not drain before baud change | timeout | nothing changed | `BTERR_TIMEOUT` |
| No signal / timer | alloc | open fails, undone | `BTERR_NOMEM` |
| DMA memory not reachable / no channel | §11.4 | no DMA | log, `dma_*_ch = 0xFF` |
| `gic400.library` missing/old, `AddIntServerEx` fails | §11.3 | no IRQ | log |
| Self-test failure | §11.5 | next back end | `HWF_ST_*` |
| DMA error at run time | CS/DEBUG | demote | `dma_errors`, `demotions` |
| RX overrun / framing / parity / break | DR flags, DMA word flags | count (break dropped) | stats |
| Soft ring full | drain | mask RX IRQ / stop draining | `rx_ring_full` |
| TX stalled 2 s | service loop | report sent, continue | `tx_timeouts`, log error |
| API misuse | state | ignore / replace | `proto_errors`, log |
| CTS never asserted | probe | flow off | flags, log |

The interrupt handler only counts; it never logs.

---

## 19. Test points on the Pi 3A+

[TESTPLAN.md](../TESTPLAN.md) says when and how to run them. Each point is a log line or an `INFO`
field; "expected" is what the design assumes. Record the measured value, not the expectation.

| # | Check | Expected on 3A+ | If different |
|---|---|---|---|
| T1 | `hw_init` summary: revision, type, SoC, DT model, `/soc` ranges, UART bus/CPU, periphid, FIFO, IRQ cells, DMA mask, shutdown-gpios, line names, flow source | type 0x0E, BCM2837, 3B+ tree (F1), UART 0x7E201000 → 0xF2201000, `<2 25>` → 0x59, mask 0x7f35, expander 0 "BT_ON", pinctrl 32/33 only | table row or merge rule fixed |
| T2 | LPO: GP2CTL/GP2DIV and GPIO 43 FSEL before `hw_power(TRUE)`; state after | unknown: RUNNING or PROGRAMMED | if FAILED and the chip still works, LPO not needed |
| T3 | Expander GET_GPIO_STATE of pins 0..7 before and after power-on (logged); which line brings the chip up (CTS asserted / HCI_Reset answered) | line 1 (mainline), line 0 unknown | candidate list in the table |
| T4 | CTS probe result | asserted within 50 ms (lines exist per mainline) | flow off: max_baud 460800 (DMA) |
| T5 | UART clock (0x00030002 and measured 0x00030047) at open; after `set_baud(3000000)` | 48 MHz | clock raise path exercised |
| T6 | Self-test flags with default policy, then with `NODMA`, `NOIRQ`, both | LOOPBACK, IRQ (ARMCTRL), DMA_TX, DMA_RX all set | the failing back end is not used |
| T7 | P2 `HCI_Reset` + `Read_Local_Version` with each forced back-end combination | answers in all combinations | back-end bug |
| T8 | Firmware download and switch to 3 Mbaud (P2), then 1000 × `Read_Local_Version` | no errors, stats zero | lower max_baud |
| T9 | Sustained TX (A2DP or ACL echo): throughput, `tx_timeouts`, CPU idle (Executive/`Monitor`) | no stalls | adjust intervals |
| T10 | Error counters after 10 min of HID + audio | 0 overrun, 0 framing | ring sizes / watermark |
| T11 | Ctrl-Amiga-Amiga during audio, then cold-start test of the next boot; Ctrl+Alt+Del on the Bluetooth keyboard (P4) | clean reboot, no corruption | reset path |
| T12 | `WiFiPi.device` started after BoingTooth (it pulses expander pin 1, T4) | BT chip resets; P2/P3 recover | coordination |
| T13 | BD seed source and value vs. `hciconfig` under Raspberry Pi OS on the same board | MAC-derived, equal | seed rule |
| T14 | `BoingTooth STOP`/`START` 20 times (close/shutdown/init/open) | no leak (`AvailMem`), channels reclaimed | teardown bug |

---

## 21. Reasons behind the main choices

| # | Fact | Choice |
|---|---|---|
| CI-1 | `VideoCore.card` (T2) uses the BCM2837 legacy ARM controller and `INTB_EXTER`, and Emu68 routes GPU IRQs to core 0 and the 68k (E6). | Interrupts on Pi 3 too (D16), used if the self-test passes. `HW_POLICY_NO_LEGACY_IRQ` disables them; there is no START switch of its own. |
| CI-4 | Signals are allocated by the task that opens the UART. | All `hw_uart_*`, `hw_signals`, `hw_service`: BT task only. `hw_quiesce`: any context. The rest: any task. |
| CI-5 | `MB_SetGPIOState` adds 128 itself and returns the state echo, not the firmware status (T1, L1). | `MB_RawCommand` with `128 + pin`, and the status word is checked. |
| CI-6 | The firmware has no 3A+ dtb and passes the 3B+ one (F1), whose expander line 0 "BT_ON" contradicts the mainline 3A+ tree (line 1 "BT_WL_ON", shared, D2). | Both lines are raised at power-on, both treated as shared, never lowered on the 3A+; T3 records which one matters. |
| CI-7 | The 3B has no CTS/RTS (D2), the downstream trees of 3B+/3A+/Pi 4 list no CTS/RTS pins (D1), and the BCM2837 PL011 FIFO is 16 deep (periphid rule). | Flow control = table OR DT, confirmed by a CTS probe; `HWInfo.max_baud` tells P2 the safe rate (§10.5); FIFO depth from periphid. |
| CI-8 | A chip without its own address needs a stable one. | Seed order of §13 (matches Raspberry Pi OS, keeps BD_ADDR ≠ Ethernet/Wi-Fi MAC). |
| CI-9 | A running DMA survives a 68k reboot and `gic400.library` hangs after reset with interrupts on (T3). | §12: keyboard reset handler, and `hw_quiesce()` before `ColdReboot()`. |
| CI-10 | No allocator exists in AmigaOS/Emu68-tools for Pi DMA channels. | The highest idle lite channels in the mask, checked to be idle, shown in `INFO`. Another driver picking the same channel later is not detectable. |

`MB_GetClockRate` returns the measured rate (tag 0x00030047, T1), not the programmed one.

---

## 22. Remaining UNVERIFIED items (all handled at run time)

BoingTooth runs on the 3A+, and on the Pi 4B and CM4 the chip starts (results in the
[README](../../README.md#status)); the values asked by §19 have not been recorded.

1. DMA register/bit layout, DREQ 12/14 and single-request behaviour of the PL011 RX DMA
   (self-test §11.5, T6).
2. Interrupt delivery on Pi 3 through ARMCTRL for the UART (self-test, T6).
3. Which expander line powers the 3A+ chip; whether line 0 on the 3A+ is harmless (T3).
4. Whether the firmware leaves GPCLK2 running (T2).
5. CTS/RTS wiring on 3B+/3A+ (probe, T4); `btuart` 460800 no-flow figure.
6. Revision type codes; MAC byte order in tag 0x00010003 (T1, T13).
7. Whether the firmware fills `local-bd-address`.
8. Pi 4: DMA addressing through `dma-ranges` and the legacy channels; GIC IRQ 153 (testers).
9. PiStorm32 configurations where Amiga-bus memory overlaps Pi DRAM addresses: the `/memory`
   check assumes Emu68 lists only Pi DRAM there.

---

## 23. BCM2712 (Pi 5, CM5, CM5 Lite, Pi 500) — experimental

From issue #6 (Philippe Carpentier). It needs an Emu68 with BCM2712 support: mainline has it since
26.0. The measurements in this section are those reported in issue #6 on a CM5 Lite with an earlier
test build of Emu68; the project's own test board is a 3A+. The address lookup for Emu68 26.0 comes
from its source (`src/bcm2712/start_bcm2712.c`); a test build with it was reported to work.

### 23.1 Discovery

- The peripherals are above 4 GiB for the ARM. Where the 68k sees them depends on the Emu68:
  - **26.0 and later** (Emu68 commit `9147b82`): the `soc` `ranges` are rewritten to 68k addresses,
    parent high cell 0, several entries: bus 0x7C000000 → 0xF4000000 (32 MiB, holds the UART, gio,
    pin controller and timer), the GIC, bus 0 → 0xF6000000 (32 MiB). The result is used as it is.
  - **earlier BCM2712 builds**: `ranges` keeps the 40-bit ARM addresses (parent high cell 0x10), and
    `/emu68/bcm2712-mmio` has one 16-byte property per window: CPU address high, low, 68k address,
    size. The ARM address is looked up in the windows.

  `dt_bus_to_m68k()` decides per entry by the parent high cell; 26.0 still publishes the windows, so
  their presence says nothing. Host test: `tests/host/test_dt2712.c`.
- The UART is the parent of `/aliases` `bluetooth` (`brcm,bcm7271-uart`, bus 0x7D50C000); BT_ON is
  `shutdown-gpios` on the `brcmstb-gpio` block (pin 29); the pin controller and the system timer
  are found by `compatible` among the children of `soc`.
- `mailbox.resource` is not used. The board revision comes from `/system` `linux,revision`.
- UART or power line without an address → `BTERR_HWFAIL`; `hw_dt_log_bcm2712()` then logs the `soc`
  `ranges` and the windows.

### 23.2 UART

`hw_uart.c`, `hw_pio.c` and `hw_irq.c` reach the registers through `hw.u`, a `struct HWUartOps`
(`hw_private.h`) chosen by SoC in `hw_init()`. The line mode is `hw.umode` (`HW_UM_*`). Where the
sections above name PL011 registers (`CR`, `IMSC`, `ICR`, `FR`), that is what `hw_pl011.c` does
with the operation. Only the DMA back end writes PL011 registers directly.

The 16550 has 32-byte FIFOs, automatic RTS/CTS (`MCR.AFE`) and a fixed clock from the device tree
(96 MHz): 3, 2, 1.5 and 1 Mbaud and 460800 are exact, 921600 is out of tolerance. Interrupts come
through the GIC (id 308), polling is the fallback, there is no DMA.

### 23.3 Pins

GPIO 24..27 carry RTS, CTS, TXD, RXD. The C0 and D0 steppings place the mux and pull fields in
different registers and the device tree may name the wrong stepping, so `hw_bcm2712_init()` checks
the layout on the Wi-Fi SDIO pins 30 and 31, which the firmware leaves on `sd2`.
`tools/btprobecm5.c` (`C:BTProbeCM5`, built but not installed) prints this hardware for testers.
