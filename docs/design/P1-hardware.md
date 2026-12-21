# P1 — Pi hardware platform (`src/hw/`, prefix `hw_`) — detailed design (F2)

Package P1 of [DESIGN.md](../DESIGN.md) §4. It owns `src/hw/` and gives P2 the interface of
DESIGN §6.1 (`src/hw/hw.h`). Everything below is the final design: every file is written once,
with every branch (device tree or table, DMA or interrupts or polling, shared or own power line,
LPO already running or not) present from the start. Tests on the Pi 3A+ decide which branch runs.

Status words used in this file: **VERIFIED** (read in a source listed in §1.2), **DERIVED**
(follows from verified facts), **UNVERIFIED** (from datasheet knowledge or not confirmed; the code
handles it at run time and an F5 test point checks it).

---

## 0. Main choices (summary)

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
     interrupt controller and `INTB_EXTER`, as upstream `VideoCore.card` does (T2) — **contract
     issue CI-1**, it extends STUDY §4.4.
   - Polling: always available; timer-driven (`timer.device` UNIT_MICROHZ).
8. **Completions** run only inside `hw_service()` on the BT task; `send_block`/`receive_block`
   never call back synchronously (BTstack's H4 re-enters `receive_block` from its callback, B1).
9. **Reset safety:** `hw_quiesce()` stops DMA and interrupts; called from a `keyboard.device`
   reset handler and by P4 before `ColdReboot()`. The RX chain is linear, so even a crash leaves
   at most one armed chain (≤ 15 KiB) to be written.
10. **10 contract issues** (§21).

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

Emu68-tools (`michalsc/*`, clones in the scratchpad):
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

All files are in `src/hw/`, MPL-2.0 header, English, gnu99, `-m68040`, no C library.

| File | Job | Uses |
|---|---|---|
| `hw.h` | Public interface for P2 and P7 (§3, exact content) | `common/errors.h` |
| `hw_private.h` | `struct HWState`, `struct HWPlatform`, model entry, DMA/ring structures, internal prototypes, the global `hw` | `hw.h`, `hw_regs.h` |
| `hw_regs.h` | Register offsets and bit fields: PL011, GPIO, CPRMAN, DMA, ARMCTRL, system timer; mailbox tag ids; DMA DREQ numbers | — |
| `hw_main.c` | `hw_init`, `hw_shutdown`, `hw_set_policy`, `hw_get_info`, `hw_get_bdaddr_seed`, `hw_quiesce`, reset handler | all |
| `hw_models.c` | Per-model fallback table, revision decoding | — |
| `hw_dt.c` | Device-tree probe into `struct HWPlatform` | `devicetree.resource` |
| `hw_mbox.c` | Mailbox property tags over `MB_RawCommand` | `mailbox.resource` |
| `hw_time.c` | System-timer clock, busy delays, `timer.device` delays and the poll timer | `timer.device` |
| `hw_gpio.c` | Function select, pulls (BCM2835/2837 and BCM2711), SoC GPIO level, UART pin setup | `hw_time.c` |
| `hw_clock.c` | LPO on GPCLK2, UART clock, baud divisors | `hw_mbox.c`, `hw_gpio.c` |
| `hw_power.c` | `hw_power`, `hw_power_shared`, power-line drivers, CTS probe | `hw_mbox.c`, `hw_gpio.c`, `hw_clock.c` |
| `hw_uart.c` | PL011 core, public UART API, back-end selection, self-test, `hw_signals`/`hw_service` | `hw_pio.c`, `hw_irq.c`, `hw_dma.c` |
| `hw_pio.c` | Programmed I/O: FIFO drain/fill and the soft RX ring (polling and interrupt modes) | — |
| `hw_irq.c` | Interrupt back end: GIC via `gic400.library`, legacy ARMCTRL, the handler and its asm stub | `gic400.library` |
| `hw_dma.c` | DMA back end: channel claim, reachable buffers, control blocks, TX and RX chain | exec cache calls |

Dependency order for F4: `hw_regs.h`, `hw.h`, `hw_private.h`, then `hw_models.c`, `hw_time.c`,
`hw_mbox.c`, `hw_dt.c`, `hw_gpio.c`, `hw_clock.c`, `hw_pio.c`, `hw_irq.c`, `hw_dma.c`,
`hw_power.c`, `hw_uart.c`, `hw_main.c`.

Library bases: P1 keeps `DeviceTreeBase`, `MailboxBase`, `GIC400Base`, the timer and keyboard
requests in `struct HWState`; functions using them declare a local copy
(`APTR DeviceTreeBase = hw.dt_base;`) so the Emu68-tools inline headers work, as Emu68-tools
drivers do. `SysBase` is the global provided by P7 (§20).

---

## 3. `hw.h` — exact content

```c
/* SPDX-License-Identifier: MPL-2.0
 *
 * BoingTooth - Pi hardware platform (P1), interface for P2 and P7.
 * See docs/design/P1-hardware.md.
 */
#ifndef BOINGTOOTH_HW_H
#define BOINGTOOTH_HW_H

#include <exec/types.h>
#include "common/errors.h"

/* ---- Board models (HWInfo.model) ---- */
#define HW_MODEL_UNKNOWN    0
#define HW_MODEL_PI3B       1
#define HW_MODEL_PI3BPLUS   2
#define HW_MODEL_PI3APLUS   3
#define HW_MODEL_PIZERO2W   4
#define HW_MODEL_PI4B       5
#define HW_MODEL_CM4        6

/* ---- SoC (HWInfo.soc) ---- */
#define HW_SOC_UNKNOWN      0
#define HW_SOC_BCM2837      1   /* Pi 3B, 3B+, 3A+, RP3A0 of the Zero 2 W */
#define HW_SOC_BCM2711      2   /* Pi 4B, CM4 */

/* ---- Transport back ends (HWInfo.tx_mode, rx_mode) ---- */
#define HW_XFER_NONE        0   /* UART closed */
#define HW_XFER_POLL        1
#define HW_XFER_IRQ         2
#define HW_XFER_DMA         3

/* ---- Interrupt controller in use (HWInfo.irq_kind) ---- */
#define HW_IRQ_NONE         0
#define HW_IRQ_GIC          1   /* BCM2711 GIC-400 through gic400.library */
#define HW_IRQ_ARMCTRL      2   /* BCM2837 legacy ARM controller, INTB_EXTER server */

/* ---- Chip power line (HWInfo.power_kind) ---- */
#define HW_PWR_NONE         0
#define HW_PWR_EXPANDER     1   /* firmware GPIO expander, through the mailbox */
#define HW_PWR_SOCGPIO      2   /* SoC GPIO, direct register access */

/* ---- Power state (HWInfo.power_state) ---- */
#define HW_PSTATE_UNKNOWN   0
#define HW_PSTATE_OFF       1
#define HW_PSTATE_ON        2

/* ---- LPO 32.768 kHz state (HWInfo.lpo_state) ---- */
#define HW_LPO_UNCHECKED    0
#define HW_LPO_NOT_NEEDED   1   /* the model has no LPO on GPIO 43 (Pi 4, CM4) */
#define HW_LPO_RUNNING      2   /* found running, left alone */
#define HW_LPO_PROGRAMMED   3   /* programmed by BoingTooth */
#define HW_LPO_FAILED       4   /* programming did not take (GPCLK2 never busy) */

/* ---- BD_ADDR seed source (HWInfo.bdaddr_source) ---- */
#define HW_BDSRC_NONE       0
#define HW_BDSRC_DT         1   /* local-bd-address of the bluetooth node */
#define HW_BDSRC_MAC        2   /* board MAC, low 3 bytes XOR 0xAA */
#define HW_BDSRC_SERIAL     3   /* B8:27:EB + board serial low 3 bytes XOR 0xAA */

/* ---- HWInfo.flags ---- */
#define HWF_INIT            (1UL << 0)  /* hw_init() succeeded */
#define HWF_DT              (1UL << 1)  /* devicetree.resource was available */
#define HWF_DT_UART         (1UL << 2)  /* UART address from the device tree */
#define HWF_DT_POWER        (1UL << 3)  /* power line from shutdown-gpios */
#define HWF_DT_IRQ          (1UL << 4)  /* interrupt from the device tree */
#define HWF_DT_DMA          (1UL << 5)  /* DMA controller and mask from the device tree */
#define HWF_TABLE           (1UL << 6)  /* the per-model table supplied at least one value */
#define HWF_FLOW_WIRED      (1UL << 7)  /* CTS/RTS lines exist on this board */
#define HWF_FLOW_ACTIVE     (1UL << 8)  /* hardware RTS/CTS currently enabled */
#define HWF_FLOW_CONFIRMED  (1UL << 9)  /* CTS seen asserted by the powered chip */
#define HWF_POWER_SHARED    (1UL << 10) /* BT and Wi-Fi share the power line */
#define HWF_POWER_WAS_ON    (1UL << 11) /* line already high at our first power-on */
#define HWF_POWER_ALT       (1UL << 12) /* a second candidate line is driven (3A+) */
#define HWF_UART_OPEN       (1UL << 13)
#define HWF_UART_BUSY_AT_INIT (1UL << 14) /* PL011 was enabled before hw_init() */
#define HWF_SELFTEST_DONE   (1UL << 15)
#define HWF_ST_LOOPBACK     (1UL << 16) /* CPU loopback test passed */
#define HWF_ST_IRQ          (1UL << 17) /* interrupt test passed */
#define HWF_ST_DMA_TX       (1UL << 18) /* DMA TX test passed */
#define HWF_ST_DMA_RX       (1UL << 19) /* DMA RX test passed */
#define HWF_GIC400          (1UL << 20) /* gic400.library >= 1.3 present */
#define HWF_RESET_HANDLER   (1UL << 21) /* keyboard.device reset handler installed */
#define HWF_QUIESCED        (1UL << 22) /* hw_quiesce() ran; reopen needed */

/* ---- hw_set_policy() flags ---- */
#define HW_POLICY_NO_DMA        (1UL << 0)  /* never use DMA */
#define HW_POLICY_NO_IRQ        (1UL << 1)  /* never use interrupts */
#define HW_POLICY_NO_LEGACY_IRQ (1UL << 2)  /* no BCM2837 ARMCTRL interrupts (GIC still allowed) */
#define HW_POLICY_NO_FLOW       (1UL << 3)  /* never enable RTS/CTS */
#define HW_POLICY_DEFAULT       0UL

/* ---- Statistics (HWInfo.stats); counters only grow until hw_shutdown() ---- */
struct HWStats
{
    ULONG rx_bytes;         /* bytes delivered to receive_block buffers */
    ULONG tx_bytes;         /* bytes accepted by the transmitter */
    ULONG rx_overrun;       /* PL011 OE: bytes lost in the FIFO */
    ULONG rx_framing;       /* FE */
    ULONG rx_parity;        /* PE */
    ULONG rx_break;         /* BE (break characters dropped) */
    ULONG rx_ring_full;     /* soft ring full: RX interrupts masked / polling stalled */
    ULONG dma_errors;       /* DMA channel errors (each demotes the direction) */
    ULONG demotions;        /* back-end demotions at run time */
    ULONG irq_count;        /* UART interrupts served */
    ULONG service_calls;    /* hw_service() calls */
    ULONG tx_timeouts;      /* blocks abandoned after HW_TX_STALL_MS */
    ULONG proto_errors;     /* API misuse: send while busy, receive while pending */
};

/* ---- Board and driver information, filled by hw_get_info() ---- */
struct HWInfo
{
    ULONG          flags;           /* HWF_* */
    UBYTE          model;           /* HW_MODEL_* */
    UBYTE          soc;             /* HW_SOC_* */
    UBYTE          power_kind;      /* HW_PWR_* */
    UBYTE          power_state;     /* HW_PSTATE_* */
    ULONG          board_revision;  /* mailbox tag 0x00010002, 0 if unknown */
    CONST_STRPTR   model_name;      /* static string, valid while the device is loaded */
    ULONG          periph_cpu;      /* CPU address of the peripheral window (bus 0x7E000000) */
    ULONG          uart_cpu;        /* PL011 UART0 CPU address */
    ULONG          uart_bus;        /* PL011 UART0 bus address (DMA side) */
    ULONG          uart_clock;      /* Hz, mailbox clock 2 */
    ULONG          baud;            /* current baud, 0 if closed */
    ULONG          max_baud;        /* highest baud P2 should request with the current setup */
    UBYTE          power_pin;       /* expander offset (0..7) or SoC GPIO number */
    UBYTE          power_pin_alt;   /* second candidate (3A+), 0xFF if none */
    UBYTE          lpo_state;       /* HW_LPO_* */
    UBYTE          fifo_depth;      /* 16 or 32 */
    UBYTE          irq_kind;        /* HW_IRQ_* */
    UBYTE          tx_mode;         /* HW_XFER_* */
    UBYTE          rx_mode;         /* HW_XFER_* */
    UBYTE          bdaddr_source;   /* HW_BDSRC_* */
    UWORD          irq_number;      /* GIC id, or bank << 5 | bit for ARMCTRL; 0 if none */
    UWORD          dma_mask;        /* channels BoingTooth may use (after restrictions) */
    UBYTE          dma_tx_ch;       /* 0xFF if none */
    UBYTE          dma_rx_ch;       /* 0xFF if none */
    UBYTE          policy;          /* HW_POLICY_* in force */
    UBYTE          pad;
    struct HWStats stats;
};

typedef void (*HWUartCallback)(void);

/* Platform: locate peripherals (device tree, per-model table), identify the board.
   Touches no hardware register except reads. Any task. Idempotent. */
BTErr hw_init(void);

/* Undo hw_init(): closes the UART if still open, removes everything. Any task. */
void  hw_shutdown(void);

/* Restrict the back ends; takes effect at the next hw_uart_open(). Any task. */
void  hw_set_policy(ULONG policy);

/* Chip power line (BT_REG_ON). on=TRUE: LPO first, line(s) high, 120 ms settle.
   on=FALSE: line low and 50 ms hold, except on a shared line, which is left high
   (returns BTERR_OK; check hw_power_shared()). Any task; blocks. */
BTErr hw_power(BOOL on);
BOOL  hw_power_shared(void);

/* PL011. Must be called on the BT task (allocates signals there). */
BTErr hw_uart_open(ULONG baud);
BTErr hw_uart_set_baud(ULONG baud);
void  hw_uart_close(void);

/* Block transfers, BTstack style. Completion callbacks run only inside hw_service(),
   on the BT task, never from inside these calls. One send and one receive may be
   outstanding at a time. buf must stay valid until the callback. */
void  hw_uart_set_callbacks(HWUartCallback sent, HWUartCallback received);
void  hw_uart_send_block(const UBYTE *buf, UWORD len);
void  hw_uart_receive_block(UBYTE *buf, UWORD len);

/* Run-loop hooks: the signal mask to wait for (0 while closed), and the service
   routine to call with the signals received (any subset; extra bits are ignored). */
ULONG hw_signals(void);
void  hw_service(ULONG sigs);

/* Snapshot of the board and driver state. Any task (quick-safe). */
void  hw_get_info(struct HWInfo *info);

/* Six bytes, most significant first (BTstack bd_addr_t order). BTERR_NOTFOUND if no
   source gives one. Any task. */
BTErr hw_get_bdaddr_seed(UBYTE out[6]);

/* Stop DMA and interrupts at once, from any context including interrupts and reset
   handlers. No callbacks, no Wait(). The UART must be closed and reopened afterwards. */
void  hw_quiesce(void);

#endif /* BOINGTOOTH_HW_H */
```

Notes on `hw.h`:
- `BTErr` and the `BTERR_*` names used by P1 are listed in §20 (P7 defines them).
- `HWInfo` uses only fixed-size fields, so P7's `INFO` output and `BTCMD_GETINFO` can copy it.
- The callbacks match BTstack's `block_handler` shape (`void (*)(void)`, B1).

---

## 4. Internal data structures (`hw_private.h`)

### 4.1 Platform description (result of discovery)

```c
#define HW_SRC_NONE   0
#define HW_SRC_DT     1
#define HW_SRC_TABLE  2
#define HW_SRC_CONST  3

struct HWRange          /* one /soc ranges or dma-ranges entry, 32-bit view */
{
    ULONG child;        /* bus side */
    ULONG parent;       /* CPU (ranges) or physical (dma-ranges) side, low 32 bits */
    ULONG size;
};

struct HWMemRange { ULONG base; ULONG size; };   /* /memory reg entries below 4 GiB */

struct HWPowerLine
{
    UBYTE kind;         /* HW_PWR_* */
    UBYTE pin;          /* expander offset or SoC GPIO */
    UBYTE active_high;  /* from the GPIO flags cell: 0 = GPIO_ACTIVE_HIGH */
    UBYTE shared;       /* line also powers Wi-Fi */
};

struct HWPinCfg { UBYTE pin; UBYTE fsel; UBYTE pull; UBYTE valid; };  /* pull: DT encoding */

struct HWPlatform
{
    UBYTE  model, soc, src_uart, src_power, src_irq, src_dma, src_lpo, src_flow;
    ULONG  revision;
    CONST_STRPTR model_name;

    struct HWRange ranges[4];       UBYTE n_ranges;     /* /soc ranges (Emu68-rewritten) */
    struct HWRange dma_ranges[2];   UBYTE n_dma_ranges; /* /soc dma-ranges */
    struct HWMemRange mem[8];       UBYTE n_mem;        /* /memory reg */

    ULONG  periph_cpu;      /* CPU address of bus 0x7E000000 */
    ULONG  uart_bus, uart_cpu;
    ULONG  gpio_cpu, cprman_cpu, dma_bus, dma_cpu, stimer_cpu, armctrl_cpu;
    ULONG  osc_hz;          /* /clocks/clk-osc clock-frequency */
    UWORD  dma_mask;
    UBYTE  irq_kind; UWORD irq_number;
    UBYTE  fifo_depth;
    UBYTE  flow_wired;
    ULONG  dt_max_speed;    /* bluetooth node max-speed, 0 if absent */
    UBYTE  lpo_needed;      /* GPIO 43 GPCLK2 is the chip's LPO */
    struct HWPowerLine power, power_alt;   /* power_alt.kind == HW_PWR_NONE if absent */
    struct HWPinCfg pins[5];               /* 30 CTS, 31 RTS, 32 TXD, 33 RXD, 43 LPO */
    UBYTE  bd_dt[6]; UBYTE bd_dt_valid;    /* local-bd-address, converted to MSB-first */
};
```

### 4.2 Model table entry (`hw_models.c`)

```c
struct HWModelEntry
{
    UBYTE  rev_type;        /* board revision bits 11:4 (new-style codes) */
    UBYTE  model;           /* HW_MODEL_* */
    UBYTE  soc;
    CONST_STRPTR name;
    UBYTE  power_kind, power_pin, power_shared;
    UBYTE  power_alt_pin;   /* 0xFF if none */
    UBYTE  lpo_needed;
    UBYTE  flow_wired;
    UWORD  dma_mask;
    UBYTE  irq_kind; UWORD irq_number;
    UBYTE  fifo_depth;
    ULONG  max_speed;
};
```

Table (§5.3 gives the sources of every cell).

### 4.3 Driver state

```c
struct HWRxReq { UBYTE *buf; UWORD len; UWORD got; UBYTE pending; };
struct HWTxReq { const UBYTE *buf; UWORD len; UWORD off; UBYTE busy; volatile UBYTE done;
                 ULONG t_start; ULONG expect_us; };

#define HW_SOFTRING_SIZE  4096          /* power of two, bytes */
struct HWSoftRing { volatile UWORD head; volatile UWORD tail; UBYTE data[HW_SOFTRING_SIZE]; };

#define HW_DMA_SEGS       16
#define HW_DMA_SEG_WORDS  256           /* chars per RX segment, 1 KiB */
#define HW_DMA_TX_WORDS   1024          /* chars per TX DMA run, 4 KiB */

struct HWDmaCB          /* BCM DMA control block, 32 bytes, 32-byte aligned, stored LE */
{
    ULONG ti, source_ad, dest_ad, txfr_len, stride, nextconbk, reserved[2];
};

struct HWDma
{
    UBYTE  tx_ch, rx_ch;            /* 0xFF if not claimed */
    APTR   mem_raw; ULONG mem_size; APTR mem_mh;  /* allocation (mem_mh != NULL: Allocate()) */
    struct HWDmaCB *cb;             /* cb[0..15] RX segments, cb[16] TX */
    ULONG  cb_bus;                  /* bus address of cb[0] */
    ULONG *rx_ring;  ULONG rx_ring_bus;   /* HW_DMA_SEGS * HW_DMA_SEG_WORDS words */
    ULONG *tx_words; ULONG tx_words_bus;  /* HW_DMA_TX_WORDS words */
    UWORD  rx_cons;                 /* next word to consume, 0 .. SEGS*SEG_WORDS-1 */
    UBYTE  q[HW_DMA_SEGS]; UBYTE q_head, q_count;  /* armed segments in DMA order */
    UBYTE  tail;                    /* last armed segment (its nextconbk = 0) */
    UWORD  tx_chunk;                /* chars in the TX run in flight */
};

struct HWState
{
    ULONG  flags;                   /* HWF_* */
    ULONG  policy;
    struct HWPlatform plat;
    APTR   dt_base, mb_base;
    struct Library *gic_base;
    struct SignalSemaphore guard;   /* public "BoingTooth.hw", single instance */

    /* UART */
    struct Task *task;              /* BT task, set by hw_uart_open() */
    BYTE   sig_kick;                /* kick + interrupt signal */
    ULONG  baud, uart_clock, max_baud;
    UBYTE  tx_mode, rx_mode;
    UWORD  cr_base;                 /* CR value with UARTEN|TXE|RXE (+RTSEN|CTSEN) */
    HWUartCallback sent_cb, received_cb;
    struct HWRxReq rx;
    struct HWTxReq tx;
    struct HWSoftRing soft;         /* POLL and IRQ RX */
    volatile UBYTE rx_masked;       /* IRQ: RX interrupts masked because the soft ring is full */
    ULONG  last_rx_us;              /* system timer at the last received byte */

    /* poll timer (BT task) */
    struct MsgPort *tport; struct timerequest *treq; UBYTE t_armed; ULONG t_deadline;

    /* interrupts */
    struct Interrupt irq_int;       /* is_Code = hw_irq_stub, is_Data = &hw */
    UBYTE  irq_attached;

    /* DMA */
    struct HWDma dma;

    /* power */
    UBYTE  power_state, power_alt_raised, cts_probe_pending;
    UBYTE  lpo_state;

    /* reset handler */
    struct MsgPort *kport; struct IOStdReq *kreq; struct Interrupt reset_int;
    volatile UBYTE reset_pending;

    struct HWStats stats;
    UBYTE  bdaddr_source;
};

extern struct HWState hw;           /* defined in hw_main.c */
```

Single instance: one `struct HWState hw` in BSS. The ISR and the reset handler reach it through
`is_Data`.

---

## 5. Platform discovery (`hw_init`, `hw_dt.c`, `hw_models.c`)

### 5.1 Board identification

1. `MB_RawCommand` tag 0x00010002 (L2) → `revision`.
2. New-style code (bit 23 set): `type = (rev >> 4) & 0xFF`, `processor = (rev >> 12) & 0xF`
   (0 = BCM2835, 1 = BCM2836, 2 = BCM2837, 3 = BCM2711) (UNVERIFIED: Raspberry Pi revision-code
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

Phandle search: `hw_dt_find_by_phandle(parent_key, ph)` walks `DT_GetChild(parent, prev)` and
compares the `phandle` (or `linux,phandle`) property. Only the three parents above are searched,
so no full-tree walk is needed.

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
fetched; F5 test point T1 logs the real value).

Constants (last resort, `HW_SRC_CONST`): `periph_cpu = 0xF2000000` (Emu68's first mapping, E1;
same fallback as `i2c.library`), UART bus 0x7E201000, GPIO 0x7E200000, CPRMAN 0x7E101000,
DMA 0x7E007000, system timer 0x7E003000, ARMCTRL 0x7E00B200, `osc_hz` 19.2 MHz (2837) or
54 MHz (2711), DMA bus alias `0xC0000000`, window 1 GiB − 16 MiB (2837) / 1 GiB (2711).

### 5.4 Merge rules

- Each field: DT value if found, else table, else constant; `src_*` and `HWF_DT_*`/`HWF_TABLE`
  record the origin.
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
- Unsupported: no `uart_cpu` or no power line after merging → `BTERR_NOHW`.

### 5.5 Sanity checks in `hw_init`

1. PL011 identity: read PeriphID0..3 at UART + 0xFE0..0xFEC; part number
   `(ID1 & 0x0F) << 8 | ID0` must be 0x011 (Emu68 `PRIMECELLID_PL011 0x011`, E2; register
   offsets UNVERIFIED, PL011 TRM). Mismatch → `BTERR_NOHW`.
2. `CR.UARTEN` already set → `HWF_UART_BUSY_AT_INIT` and a warning (a previous BoingTooth after a
   warm reboot, or a foreign user). Not fatal.
3. Single instance: `FindSemaphore("BoingTooth.hw")` under `Forbid()`; present → `BTERR_BUSY`;
   else `AddSemaphore(&hw.guard)`.

---

## 6. Register reference (`hw_regs.h`)

Offsets relative to the CPU address of the block (from §5.2). All registers are 32-bit little
endian: accessed only with `rd32le`/`wr32le` (P7 `mmio.h`). After a group of writes that must be
ordered against DMA memory or other MMIO, `MMIO_BARRIER()` = 68k `nop`, which Emu68 turns into
`dsb sy` (E7). Peripheral space is device memory under Emu68 (E1).

### 6.1 PL011 UART0 (bus 0x7E201000)

| Reg | Off | Bits used | Source |
|---|---|---|---|
| DR | 0x00 | 7:0 data; 8 FE, 9 PE, 10 BE, 11 OE (read) | E2 offsets; bits UNVERIFIED (TRM) |
| RSRECR | 0x04 | write 0 clears errors | E2 / TRM |
| FR | 0x18 | 0 CTS (1 = nUARTCTS low = chip ready), 3 BUSY, 4 RXFE, 5 TXFF, 6 RXFF, 7 TXFE | E2; CTS meaning UNVERIFIED (TRM) |
| IBRD | 0x24 | 15:0 | E2, E3 |
| FBRD | 0x28 | 5:0 | E2, E3 |
| LCRH | 0x2C | 4 FEN, 6:5 WLEN (3 = 8 bit); write **after** IBRD/FBRD to latch them | E2; latch rule UNVERIFIED (TRM) |
| CR | 0x30 | 0 UARTEN, 7 LBE, 8 TXE, 9 RXE, 11 RTS, 14 RTSEN, 15 CTSEN | E2 (RTS bit 11 UNVERIFIED) |
| IFLS | 0x34 | 2:0 TXIFLSEL, 5:3 RXIFLSEL (0=1/8, 1=1/4, 2=1/2, 3=3/4, 4=7/8) | UNVERIFIED (TRM) |
| IMSC | 0x38 | 4 RXIM, 5 TXIM, 6 RTIM, 7 FEIM, 8 PEIM, 9 BEIM, 10 OEIM | same bit positions as ICR (E2) |
| RIS / MIS | 0x3C / 0x40 | as IMSC | E2 offsets |
| ICR | 0x44 | 0x7FF clears all | E2 (`PL011_ICR_FLAGS`) |
| DMACR | 0x48 | 0 RXDMAE, 1 TXDMAE, 2 DMAONERR (kept 0) | E2 offset; bits UNVERIFIED |
| PeriphID0..3 | 0xFE0..0xFEC | part 0x011 | TRM, UNVERIFIED |

Values used: `LCRH = 0x70` (WLEN8 | FEN); `IFLS = 0x12` (RX 1/2, TX 1/2); RTS flow control
deasserts at the RX watermark (TRM, UNVERIFIED), which leaves half a FIFO of headroom.

### 6.2 GPIO (bus 0x7E200000)

| Reg | Off | Use |
|---|---|---|
| GPFSEL3 | 0x0C | GPIO 30–39, 3 bits per pin: 30 = 2:0, 31 = 5:3, 32 = 8:6, 33 = 11:9 |
| GPFSEL4 | 0x10 | GPIO 40–49: 42 = 8:6, 43 = 11:9 |
| GPSET0 / GPSET1 | 0x1C / 0x20 | write 1 sets; GPIO 31 = GPSET0 bit 31, 32 = GPSET1 bit 0, 42 = GPSET1 bit 10 |
| GPCLR0 / GPCLR1 | 0x28 / 0x2C | write 1 clears |
| GPLEV0 / GPLEV1 | 0x34 / 0x38 | level |
| GPPUD (BCM2837) | 0x94 | 0 off, 1 down, 2 up |
| GPPUDCLK0 / 1 (BCM2837) | 0x98 / 0x9C | clock the pull into pins |
| GPIO_PUP_PDN_CNTRL_REG0..3 (BCM2711) | 0xE4..0xF0 | 2 bits per pin, 16 pins per register: 00 none, 01 up, 10 down; pin 30 = REG1 29:28, 31 = REG1 31:30, 32 = REG2 1:0, 33 = REG2 3:2, 43 = REG2 23:22 |

FSEL codes (E4): input 000, output 001, ALT0 100, ALT1 101, ALT2 110, **ALT3 111**, ALT4 011,
ALT5 010. `i2c.library`'s `GPIO_AF_3 = 0b110` is wrong and is not used (STUDY §11).
Register layout E4 (struct with `GPIO_PUP_PDN_CNTRL_REG0` at 0xE4); GPPUD/GPPUDCLK offsets and
the BCM2711 pull encoding E4 `:541-542` and T4 (01 = up); GPPUD encoding UNVERIFIED (datasheet).

### 6.3 CPRMAN, GPCLK2 (bus 0x7E101000)

| Reg | Off | Fields |
|---|---|---|
| CM_GP2CTL | 0x80 | 31:24 PASSWD = 0x5A, 10:9 MASH, 8 FLIP, 7 BUSY (RO), 5 KILL, 4 ENAB, 3:0 SRC (1 = oscillator) |
| CM_GP2DIV | 0x84 | 31:24 PASSWD, 23:12 DIVI, 11:0 DIVF |

GP0 at 0x70/0x74 with the same layout (E5), GP2 = GP0 + 0x10 (DERIVED; T4 uses 0x80/0x84 for
GPCLK2). MASH and DIVF positions UNVERIFIED (datasheet); T4's `0x5a249000` is DIVI 585 with
the oscillator, consistent.

### 6.4 DMA controller (bus 0x7E007000)

Channel n (0..14) at + n × 0x100. Global: INT_STATUS + 0xFE0, ENABLE + 0xFF0 (bit n = channel n).
All of §6.4 is from the BCM2835 datasheet §4 (UNVERIFIED in E/T sources; F5 test T6 checks it).

| Reg | Off | Bits |
|---|---|---|
| CS | 0x00 | 0 ACTIVE, 1 END (W1C), 2 INT (W1C), 3 DREQ, 4 PAUSED, 6 WAITING_FOR_OUTSTANDING_WRITES, 8 ERROR, 19:16 PRIORITY, 23:20 PANIC_PRIORITY, 28 WAIT_FOR_OUTSTANDING_WRITES, 30 ABORT, 31 RESET |
| CONBLK_AD | 0x04 | control block bus address (32-byte aligned) |
| TI | 0x08 | copy of CB TI |
| SOURCE_AD / DEST_AD / TXFR_LEN | 0x0C / 0x10 / 0x14 | current values (read only) |
| NEXTCONBK | 0x1C | |
| DEBUG | 0x20 | 0 READ_LAST_NOT_SET_ERROR, 1 FIFO_ERROR, 2 READ_ERROR (W1C), 28 LITE |

TI bits: 0 INTEN, 3 WAIT_RESP, 4 DEST_INC, 5 DEST_WIDTH (0 = 32 bit), 6 DEST_DREQ, 8 SRC_INC,
9 SRC_WIDTH, 10 SRC_DREQ, 15:12 BURST_LENGTH, 20:16 PERMAP, 26 NO_WIDE_BURSTS.
Control block: TI, SOURCE_AD, DEST_AD, TXFR_LEN, STRIDE, NEXTCONBK, 2 reserved words.
**DREQ 12 = UART0 TX, 14 = UART0 RX** (STUDY §4.4, datasheet table; UNVERIFIED on BCM2711).
Channels 7–14 (2837) / 7–10 (2711) are "lite": TXFR_LEN ≤ 65535, no 2D, enough here.
Widths are 32 or 128 bits only: one received character occupies one 32-bit word (DR read), one
transmitted character must be one 32-bit word written to DR.

TI values:
- TX: `WAIT_RESP | SRC_INC | DEST_DREQ | PERMAP(12) | NO_WIDE_BURSTS` = 0x0401_1148 … written
  out in `hw_regs.h` as an OR of the named bits, not as a literal.
- RX: `WAIT_RESP | DEST_INC | SRC_DREQ | PERMAP(14) | NO_WIDE_BURSTS`.
- CS start value: `ACTIVE | PRIORITY(8) | PANIC_PRIORITY(8) | WAIT_FOR_OUTSTANDING_WRITES`
  (priority values a choice, UNVERIFIED as optimal).

### 6.5 Legacy ARM interrupt controller (BCM2837, bus 0x7E00B200)

IRQ pending 2 at +0x08, ENABLE_1 +0x10, ENABLE_2 +0x14, DISABLE_1 +0x1C, DISABLE_2 +0x20; write 1
to act; register = `ENABLE_1 + ((irq >> 5) − 1) × 4`, bit = `irq & 31` (T2). UART0: bank 2 bit 25.

### 6.6 System timer (bus 0x7E003000)

CLO at +0x04, free-running 1 MHz (used by `mailbox.resource`, WiFiPi and brcm-sdhc at
`0xF2003004`, T1/T4).

### 6.7 Mailbox property tags used (L2)

| Tag | Name | Request words → response words |
|---|---|---|
| 0x00010002 | GET_BOARD_REVISION | — → rev |
| 0x00010003 | GET_BOARD_MAC_ADDRESS | — → 6 bytes in network order (2 words) |
| 0x00010004 | GET_BOARD_SERIAL | — → low, high |
| 0x00030001 / 0x00038001 | GET/SET_CLOCK_STATE | id[, state] → id, state (bit 0 on, bit 1 "does not exist") |
| 0x00030002 | GET_CLOCK_RATE | id → id, Hz |
| 0x00038002 | SET_CLOCK_RATE | id, Hz, skip_turbo=0 → id, Hz |
| 0x00030041 / 0x00038041 | GET/SET_GPIO_STATE | 128+pin[, state] → status (0 OK), state |
| 0x00030043 / 0x00038043 | GET/SET_GPIO_CONFIG | 128+pin[, dir, pol, term_en, term_pull_up, state] → status, … |
| 0x00060001 | GET_DMA_CHANNELS | — → mask |

Clock id 2 = UART (L2; Emu68 `get_clock_rate(2)`).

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

1. `hw_lpo_ensure()` (§9) — before the line goes high, as `hci_bcm` enables the LPO before
   shutdown (hardware.md §2).
2. For the primary line, then `power_alt` if present: read the current level (expander tag
   0x00030041 / GPLEV). First call ever: if already high → `HWF_POWER_WAS_ON`.
   If low → set high, `changed = TRUE`.
3. If `changed`: `hw_delay_ms(120)` (hci_bcm 100–120 ms, hardware.md §4).
4. `power_state = ON`; `cts_probe_pending = TRUE`; if the UART is open, run the CTS probe now
   (§8.4), else `hw_uart_open()` runs it.
5. Errors: mailbox failure on the primary line → `BTERR_IO` (state UNKNOWN); on the alt line →
   warning only.

### 8.3 `hw_power(FALSE)`

- Shared primary line (or any shared line): nothing is changed; log once; return `BTERR_OK`;
  `power_state` stays ON. P2 decides recovery with `hw_power_shared()` (§20).
- Own line: set low; `hw_delay_ms(50)` so a following power-on is a real power cycle (choice;
  Linux has no explicit off time, UNVERIFIED as minimum); `power_state = OFF`.
- `power_alt` (3A+) is shared by definition and never lowered.

### 8.4 CTS probe (flow-control confirmation)

Runs once per power-on when both the UART is open with `flow_wired` and the line is on (a power-on re-enables flow control first if an earlier failed probe had switched it off, even with the UART already open):
poll `FR.CTS` every 1 ms for up to 50 ms. Seen → `HWF_FLOW_CONFIRMED`. Never seen → CTSEN and
RTSEN cleared in `cr_base`, `HWF_FLOW_ACTIVE` cleared, warning logged, `max_baud` recomputed
(§10.5). A failed probe is remembered (`flow_failed`) across every re-open of the UART (baud hunt, resync, close/open) until the next `hw_power(TRUE)`, which clears it and arms a new probe; on shared-line boards `hw_power(FALSE)` leaves the chip on but the next `hw_power(TRUE)` still probes again. The chip asserts its RTS once it runs (UNVERIFIED; F5 T4). Policy `NO_FLOW` skips it.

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
   5. GPIO 43: pull none, FSEL ALT0.
   6. BUSY seen → `HW_LPO_PROGRAMMED`, else `HW_LPO_FAILED` (logged; power-on continues, the
      chip may still answer: F5 T2).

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
8. `CR = cr_base`; `MMIO_BARRIER()`. `baud = new`. Return `BTERR_OK`.

### 10.5 `max_baud`

| Flow active | RX back end | max_baud |
|---|---|---|
| yes | any | min(3000000, plat.dt_max_speed or table max_speed, uart_clock_max/16) |
| no | DMA | min(460800, above) |
| no | IRQ or POLL | 115200 |

460800 without flow control is what Raspberry Pi OS's `btuart` uses (recollection of the
`pi-bluetooth` script, UNVERIFIED); without flow control and without DMA a 16-byte FIFO lasts
1.4 ms at 115200, which polling at 0.5 ms covers. `uart_clock_max` = 48 MHz (a choice:
we never request more). P2 must not configure a higher `baudrate_main` (§20).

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
- GIC: `OpenLibrary("gic400.library", 1)`, version ≥ 1.3 (T2: 1.3 is the first that finds the GIC
  through `interrupt-parent`); `AddIntServerEx(irq, 0, FALSE /* level */, &irq_int)` = 0 (T3).
- ARMCTRL: `ARMCTRL` node compatible checked (§5.2 step 7) and policy allows legacy IRQs;
  `AddIntServer(INTB_EXTER, &irq_int)`, then write the ENABLE_2 bit (T2 order: server first,
  then controller). The UART raises nothing while `IMSC = 0`.

Detach: `IMSC = 0`; GIC → `RemIntServerEx`, `CloseLibrary`; ARMCTRL → DISABLE_2 bit, then
`RemIntServer(INTB_EXTER, …)`.

Handler `ULONG hw_irq_handler(REGARG(struct HWState *hs, "a1"))`, interrupt context (no Wait,
no allocation):
```
mis = rd(MIS); if (mis == 0) return 0;            /* shared INTB_EXTER chain */
stats.irq_count++;
if (mis & (RXIM|RTIM|OEIM|BEIM|FEIM|PEIM)) hw_pio_rx_drain(); /* counts flags */
    if ring full: IMSC &= ~(RXIM|RTIM); rx_masked = 1; stats.rx_ring_full++;
if (mis & TXIM) { if (hw_pio_tx_fill(0)) { IMSC &= ~TXIM; tx.done = 1; } }
ICR = mis & (RTIM|OEIM|BEIM|FEIM|PEIM);           /* RX/TX clear by level */
Signal(hs->task, 1UL << hs->sig_kick);
return 0;
```
`hw_irq_stub` (asm): `jsr _hw_irq_handler; moveq #0,d0; rts` — Z set so the `INTB_EXTER` chain
continues (T2); `gic400.library` ignores the return value (T3). Same stub for both controllers.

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
(CI-7). Fewer than 2 idle channels → DMA unavailable.

**Memory** (`hw_dma_alloc_reachable(size)`): `size` = 17 CB × 32 + 16 KiB RX ring + 4 KiB TX words
+ 64 alignment. Try `AllocMem(size, MEMF_PUBLIC | MEMF_FAST)`; reachable if `bus_for_dma()`
(§5.2) is non-zero for the whole block. Else free it and, under `Forbid()`, walk
`SysBase->MemList` for `MEMF_FAST` headers overlapping a `mem[] ∩ dma_ranges` window and try
`Allocate(mh, size)` in each; keep the first reachable result (`mem_mh` remembers the header for
`Deallocate`). Else DMA unavailable. CBs at a 64-byte boundary, ring and word buffer at 64-byte
boundaries (whole cache lines owned, §11.4.4).

**Cache maintenance:** Exec `CachePreDMA(addr, &len, DMA_ReadFromRAM)` after CPU writes that DMA
will read (clean), `CachePostDMA(addr, &len, 0)` before CPU reads of DMA-written memory
(invalidate). Under Emu68 these are `68040.library` routines that become ARM `dc civac`/`dc ivac`
by line plus `dsb` (T6, E7). Buffers own whole lines, so invalidating never loses CPU data.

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

Start: `rx_cons = 0`; arm segments 0..14; `DMACR |= RXDMAE`.

`hw_dma_rx_collect(dst, max)` → bytes:
1. Current segment `s = rx_cons / 256`; end of readable words: if the channel is active and
   `CONBLK_AD == bus(cb[s])`, `(DEST_AD − rx_ring_bus) / 4`; otherwise the segment end.
2. `CachePostDMA` over the lines from `rx_cons` to that end, **only if** `rx_cons` is at or above
   `rx_known`, the write front seen by the last look (words below it were read after an
   invalidate and found written, so they are final); the front is then searched again from
   `rx_cons`. Reads served below the front (the 1-byte / header / payload reads of H4) do no
   cache operation and no register access; `rx_known` is reset when a segment is re-armed, at
   start, stop and setup. Reasoning in the comment above `hw_dma_rx_collect()`.
3. For each word: sentinel → stop; `flags = (w >> 8) & 0xF` → stats (FE, PE, BE, OE); BE → drop;
   else `*dst++ = w & 0xFF`. `rx_cons++`.
4. When `rx_cons` crosses into the next segment, the finished segment is popped from `q` and
   re-armed (`hw_dma_seg_arm`), so it goes to the chain's tail.
5. Loop over segments until `max` bytes or a sentinel.
The sentinel makes correctness independent of when `DEST_AD` is updated relative to the write
landing in memory; `DEST_AD` only bounds the invalidate range.

#### 11.4.3 Stop (`hw_dma_abort(ch)`)

`CS = 0` (pause: ACTIVE cleared), wait `!(CS & WAITING_FOR_OUTSTANDING_WRITES)` ≤ 1 ms,
`CS = RESET`, `CONBLK_AD = 0`. Order at close: `DMACR = 0` first (no more DREQs), then both
channels. All busy-waits use the system timer, so `hw_quiesce()` can call it.

### 11.5 Self-test (`hw_uart_selftest()`, first `hw_uart_open()` after `hw_init()`)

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
Results are cached (`HWF_SELFTEST_DONE`) until `hw_shutdown()`; a later open re-uses them.
Total time ≤ 25 ms.

### 11.6 Selection

```
dma_ok_tx = !NO_DMA && dma_setup_ok && ST_DMA_TX
dma_ok_rx = !NO_DMA && dma_setup_ok && ST_DMA_RX
irq_ok    = !NO_IRQ && attached && ST_IRQ && !(kind == ARMCTRL && NO_LEGACY_IRQ)
tx_mode = dma_ok_tx ? DMA : irq_ok ? IRQ : POLL
rx_mode = dma_ok_rx ? DMA : irq_ok ? IRQ : POLL
```
DMA first for both (bulk audio TX; RX back-pressure without depending on the interrupt path),
interrupts next, polling always (STUDY §4.4 order). Resources not used are released (channel not
needed → reset and dropped; no IRQ user → detach). Then:
`cr_base = UARTEN | TXE | RXE | (flow_active ? RTSEN | CTSEN : 0)`, `flow_active = flow_wired &&
!NO_FLOW`; `DMACR` = `TXDMAE` if TX is DMA | `RXDMAE` if RX is DMA; IRQ RX → `IMSC = RXIM |
RTIM | OEIM | BEIM`; DMA RX → chain armed; `CR = cr_base`.

### 11.7 Demotion at run time

- DMA error on TX (CS.ERROR or DEBUG errors, or no progress for `HW_TX_STALL_MS`): channel
  aborted; resume from `(SOURCE_AD − tx_words_bus)/4` chars into the current run (best effort:
  up to one FIFO of characters may be repeated or lost; logged); `tx_mode` = IRQ if `irq_ok` else
  POLL; `TXDMAE` cleared; `stats.demotions++`.
- DMA error on RX: collect everything up to the first sentinel, abort, `RXDMAE` cleared,
  `rx_mode` = IRQ or POLL.
- No demotion from IRQ to POLL at run time (the self-test already proved the path); a missing
  interrupt is covered by the TX stall rule (§11.8) and P2's HCI timeouts.

### 11.8 `hw_service(sigs)` and the API functions

```
hw_service(sigs):
  if !open: return
  stats.service_calls++
  if sigs & poll-port: hw_timer_collect()
  if reset_pending: DoIO(KBD_RESETHANDLERDONE); reset_pending = 0; return
  for (i = 0; i < 32; i++):
      progress = FALSE
      /* TX */
      if tx.busy && !tx.done:
          DMA:  if hw_dma_tx_poll() -> tx.done = 1
          POLL: if hw_pio_tx_fill(2000) -> tx.done = 1
          IRQ:  (handler sets tx.done)
          if !tx.done && now - tx.t_start > HW_TX_STALL_MS: abandon (stats.tx_timeouts++, log), tx.done = 1
      if tx.done: tx.busy = tx.done = 0; stats.tx_bytes += tx.len; sent_cb(); progress = TRUE
      /* RX */
      if rx_mode == POLL: hw_pio_rx_drain()
      if rx.pending:
          n = (rx_mode == DMA) ? hw_dma_rx_collect(rx.buf + rx.got, rx.len - rx.got)
                               : hw_pio_rx_copy(rx.buf + rx.got, rx.len - rx.got)
          rx.got += n; stats.rx_bytes += n
          if rx.got == rx.len: rx.pending = 0; received_cb(); progress = TRUE
          else if n: progress = TRUE
      if rx_mode == IRQ && rx_masked && soft ring free >= 1/4: unmask
      if !progress: break
  if i == 32: Signal(task, kick)            /* yield to the rest of the run loop */
  if cts_probe_pending && power on: CTS probe (§8.4)
  hw_timer_schedule()
```
Callbacks may call `send_block`/`receive_block`; those only set state (and start TX hardware),
so the loop picks the new request up in the same call.

- `hw_uart_send_block(buf, len)`: not open → log, `proto_errors++`, return. `tx.busy` → log,
  `proto_errors++`, return (BTstack never does this: H4 waits for `block_sent`, B1).
  Set `tx`; `len == 0` → `tx.done = 1`. Else start: DMA → `hw_dma_tx_start`; IRQ → fill under
  `Disable()`, TXIM if needed; POLL → `hw_pio_tx_fill(200)`. `t_start = now`. Kick.
- `hw_uart_receive_block(buf, len)`: pending already → replaced, `proto_errors++`, logged. Set
  `rx`, kick.
- `hw_signals()`: `1 << sig_kick | 1 << tport->mp_SigBit` when open, else 0.

`HW_TX_STALL_MS` = 2000: with flow control a chip that stops reading would otherwise freeze
BTstack forever; the block is reported as sent and P2's HCI command timeout recovers.

### 11.9 Poll timer (`hw_time.c`)

One `timerequest` on `UNIT_MICROHZ`, port signal on the BT task. Needed when:
- RX is DMA or POLL (always while open): interval 1 ms if a byte arrived in the last 50 ms or a
  receive has partial data, else 4 ms; POLL without flow control: 0.5 ms always. `last_rx_us` is
  set by the PIO drain and, in DMA mode, when `hw_dma_rx_collect()` finds new words. While
  `hw_set_realtime(TRUE)` (SCO) the interval is at most 1 ms in DMA and POLL mode.
- TX is DMA or POLL with a block in flight: DMA → remaining expected time (≥ 250 µs);
  POLL → 250 µs.
`hw_timer_schedule()` takes the earliest need; if a request is armed with a deadline later than
the new one by more than 500 µs it is aborted (`AbortIO`/`WaitIO`) and re-armed. With RX and TX
both on IRQ the timer is idle.

---

## 12. Reset safety (`hw_main.c`)

- `hw_quiesce()`: if open and not quiesced: `IMSC = 0`; `DMACR = 0`; abort both DMA channels
  (§11.4.3); ARMCTRL → DISABLE_2 bit; GIC → `DisableInt(irq)`; `CR = 0`; set `HWF_QUIESCED`.
  Register writes and system-timer waits only; safe in interrupts, reset handlers and with
  `Disable()`. Idempotent.
- Reset handler: `hw_uart_open()` opens `keyboard.device` and adds `KBD_ADDRESETHANDLER` with
  `reset_int` (`is_Code` = asm stub calling `hw_reset_handler_c(hs)`): `hw_quiesce()`,
  `reset_pending = 1`, `Signal(task, kick)`. `hw_service()` answers with
  `KBD_RESETHANDLERDONE`; if the BT task is stuck, keyboard.device's own timeout reboots anyway —
  the hardware is already quiet. Failure to install → warning only.
- Why: the DMA engine and the interrupt line survive a 68k reset; a running DMA would write into
  memory the next boot reuses, and `gic400.library` documents a hang after soft reset with
  interrupts enabled (T3).
- `ColdReboot()` (D9, P4) does not run reset handlers: P4 calls `hw_quiesce()` first (§20).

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

## 14. Functions by file

Conventions: `static` = file-local. Return `BTErr` where failure matters; `BOOL` for internal
probes. All functions except those marked "any context" run on a task.

### 14.1 `hw_main.c`

| Function | Behaviour |
|---|---|
| `BTErr hw_init(void)` | §5: idempotent (`HWF_INIT` → OK). Open `mailbox.resource` (missing → `BTERR_NORESOURCE`), `devicetree.resource` (missing → table only). Revision, model entry, `hw_dt_probe`, merge, restrictions, sanity checks, guard semaphore. Clears stats. No hardware writes. Logs a one-line summary. |
| `void hw_shutdown(void)` | Close the UART if open; `RemSemaphore(&guard)`; forget caches (self-test results, model); clear `HWF_INIT`. Does not change the power line (P2 decides before). |
| `void hw_set_policy(ULONG policy)` | Store; masked to known bits; effective at next open. |
| `void hw_get_info(struct HWInfo *)` | §13. |
| `BTErr hw_get_bdaddr_seed(UBYTE out[6])` | §13. |
| `void hw_quiesce(void)` | §12, any context. |
| `static BTErr hw_reset_handler_add(void)` / `static void hw_reset_handler_remove(void)` | `keyboard.device` `KBD_ADDRESETHANDLER` / `KBD_REMRESETHANDLER`; called by `hw_uart_open`/`close` through `hw_private.h` prototypes. |
| `ULONG hw_reset_handler_c(REGARG(struct HWState *, "a1"))` + `hw_reset_stub` | Interrupt-context handler, §12. |
| `struct HWState hw` | The global state. |

### 14.2 `hw_models.c`

| Function | Behaviour |
|---|---|
| `const struct HWModelEntry *hw_model_lookup(ULONG revision)` | New-style code → table row by type, else NULL. |
| `UBYTE hw_model_soc_from_revision(ULONG revision)` | Processor field → `HW_SOC_*`. |
| `CONST_STRPTR hw_model_name(UBYTE model)` | Static names: "Raspberry Pi 3 Model B", "… B+", "… A+", "Raspberry Pi Zero 2 W", "Raspberry Pi 4 Model B", "Compute Module 4", "unknown". |

### 14.3 `hw_dt.c`

| Function | Behaviour |
|---|---|
| `BTErr hw_dt_probe(struct HWPlatform *p)` | §5.2 steps 1–14; returns `BTERR_NOTFOUND` only if `/soc` is missing; partial results are normal. |
| `ULONG hw_dt_bus_to_cpu(const struct HWPlatform *, ULONG bus)` | §5.2. |
| `ULONG hw_dt_bus_for_dma(const struct HWPlatform *, ULONG cpu, ULONG len)` | §5.2; 0 if not reachable. |
| `static BOOL hw_dt_u32(APTR key, CONST_STRPTR name, ULONG idx, ULONG *out)` | Bounds-checked cell read (`DT_GetPropLen`). |
| `static BOOL hw_dt_has_string(APTR key, CONST_STRPTR prop, CONST_STRPTR s)` | String-list membership (`compatible`). |
| `static BOOL hw_dt_list_string(APTR key, CONST_STRPTR prop, ULONG idx, char *buf, ULONG max)` | n-th string of a list (`gpio-line-names`). |
| `static APTR hw_dt_find_by_phandle(APTR parent, ULONG ph)` | Child with `phandle`/`linux,phandle` = ph. |
| `static void hw_dt_read_ranges(...)`, `hw_dt_read_memory(...)`, `hw_dt_find_uart(...)`, `hw_dt_read_pinctrl(...)`, `hw_dt_read_power(...)`, `hw_dt_read_irq(...)`, `hw_dt_read_dma(...)` | One step group each; every key opened is closed with `DT_CloseKey`. |

### 14.4 `hw_mbox.c`

Generic: `static BOOL hw_mbox_tag(ULONG tag, ULONG *val, UWORD n_in, UWORD n_buf)` builds
`[size, 0, tag, n_buf×4, 0, val[0..n_buf-1], 0]` in a stack buffer (host order;
`MB_RawCommand` converts, T1), calls `MB_RawCommand`, and succeeds if `cmd[0] != 0xFFFFFFFF`,
`cmd[1] == 0x80000000` and `cmd[4] & 0x80000000`; copies the response values back into `val`.
The expander functions use the same call without the `cmd[4]` check (§8.1); the request puts
128 + pin in the status word, so status 0 also shows that the firmware wrote the answer.

| Function | Behaviour |
|---|---|
| `BOOL hw_mbox_open(void)` / `void hw_mbox_close(void)` | `OpenResource("mailbox.resource")` (resources are not closed). |
| `BOOL hw_mbox_get_revision(ULONG *rev)` | 0x00010002. |
| `BOOL hw_mbox_get_mac(UBYTE mac[6])` | 0x00010003; bytes in network order from the two words (byte order of the packed words UNVERIFIED; F5 T13 compares with the printed MAC). |
| `BOOL hw_mbox_get_serial(ULONG *hi, ULONG *lo)` | 0x00010004. |
| `BOOL hw_mbox_get_clock_state(ULONG id, ULONG *state)` / `hw_mbox_set_clock_state(ULONG id, ULONG on)` | 0x00030001 / 0x00038001. |
| `BOOL hw_mbox_get_clock_rate(ULONG id, ULONG *hz)` | 0x00030002. |
| `BOOL hw_mbox_set_clock_rate(ULONG id, ULONG hz, ULONG *actual)` | 0x00038002, skip_turbo 0. |
| `BOOL hw_mbox_get_dma_channels(ULONG *mask)` | 0x00060001. |
| `BOOL hw_mbox_exp_get(UBYTE pin, ULONG *state)` | 0x00030041 with 128 + pin; status word must be 0. |
| `BOOL hw_mbox_exp_set(UBYTE pin, ULONG state)` | 0x00038041; status 0; else read-back, then config path and read-back of §8.1. |
| `static BOOL hw_mbox_exp_set_output(UBYTE pin, ULONG state)` | 0x00030043 then 0x00038043 (direction 1, polarity kept, term 0). |
| `static BOOL hw_mbox_exp_readback(UBYTE pin, ULONG want)` | 0x00030041 up to 3 times, 1 ms apart; TRUE when the pin reads `want`. |

### 14.5 `hw_time.c`

| Function | Behaviour |
|---|---|
| `ULONG hw_time_us(void)` | `rd32le(stimer_cpu + 4)`; any context. |
| `void hw_delay_us(ULONG us)` | Busy wait on `hw_time_us` with `nop`; used only for ≤ 2000 µs; any context. |
| `BTErr hw_delay_ms(ULONG ms)` | `CreateMsgPort`, `CreateIORequest`, `OpenDevice(TIMERNAME, UNIT_MICROHZ)`, `DoIO(TR_ADDREQUEST)`, cleanup; works on any task; failure → busy wait fallback. |
| `BOOL hw_timer_open(void)` / `void hw_timer_close(void)` | Poll timer on the BT task (§11.9). |
| `void hw_timer_schedule(void)` | Arms/re-arms per §11.9. |
| `void hw_timer_collect(void)` | `GetMsg` the reply, `t_armed = 0`. |

### 14.6 `hw_gpio.c`

`hw_gpio_set_function(UBYTE pin, UBYTE fsel)`, `UBYTE hw_gpio_get_function(UBYTE pin)`,
`hw_gpio_set_pulls(const UBYTE *pins, const UBYTE *pulls, UBYTE n)`,
`hw_gpio_write(UBYTE pin, BOOL high)`, `BOOL hw_gpio_read(UBYTE pin)`,
`hw_gpio_setup_uart(BOOL flow)`, `hw_gpio_isolate_tx(BOOL isolate)` — behaviour in §7.

### 14.7 `hw_clock.c`

| Function | Behaviour |
|---|---|
| `BTErr hw_lpo_ensure(void)` | §9; returns `BTERR_OK` also when it failed (state tells); `BTERR_STATE` before `hw_init`. |
| `UBYTE hw_lpo_check(void)` | Read-only classification (running / not running), used by `hw_lpo_ensure` and INFO. |
| `BTErr hw_uart_clock_ensure(ULONG baud, ULONG *clock)` | §10.2. |
| `BOOL hw_baud_divisors(ULONG clock, ULONG baud, UWORD *ibrd, UBYTE *fbrd, ULONG *actual)` | §10.1. |

### 14.8 `hw_power.c`

| Function | Behaviour |
|---|---|
| `BTErr hw_power(BOOL on)` | §8.2, §8.3. `BTERR_STATE` before `hw_init`. |
| `BOOL hw_power_shared(void)` | §8.5. |
| `static BTErr hw_power_line_set(const struct HWPowerLine *, BOOL on)` / `static BOOL hw_power_line_get(const struct HWPowerLine *, BOOL *on)` | §8.1. |
| `void hw_power_cts_probe(void)` | §8.4; called by `hw_power` and `hw_uart_open`/`hw_service`. |

### 14.9 `hw_uart.c`

| Function | Behaviour |
|---|---|
| `BTErr hw_uart_open(ULONG baud)` | Not init → `BTERR_STATE`; open → `BTERR_BUSY`. `task = FindTask(NULL)`; `AllocSignal` kick (fail → `BTERR_NORESOURCE`); poll timer; reset handler; `hw_gpio_setup_uart`; `hw_pl011_init(baud)` (`BTERR_UNSUPPORTED` / `BTERR_TIMEOUT` → undo); if DMA allowed → `hw_dma_setup`; if IRQ allowed → `hw_irq_attach`; self-test if not done; selection §11.6; start RX; `HWF_UART_OPEN`; CTS probe if pending. Every failure undoes the steps done, in reverse. |
| `BTErr hw_uart_set_baud(ULONG baud)` | §10.4. |
| `void hw_uart_close(void)` | Drop requests (no callbacks); `IMSC = 0`, `DMACR = 0`; `hw_dma_teardown` (abort, free); `hw_irq_detach`; wait TX FIFO empty ≤ 10 ms; `CR = 0`; timer close; reset handler remove; `FreeSignal`; `HWF_UART_OPEN`, `HWF_QUIESCED` cleared; modes NONE; `baud = 0`. Safe after `hw_quiesce`. |
| `void hw_uart_set_callbacks(HWUartCallback, HWUartCallback)` | Store (NULL allowed: completion then only clears state). |
| `void hw_uart_send_block(const UBYTE *, UWORD)` / `void hw_uart_receive_block(UBYTE *, UWORD)` | §11.8. |
| `ULONG hw_signals(void)` / `void hw_service(ULONG)` | §11.8. |
| `static BTErr hw_pl011_init(ULONG baud)` | §10.3. |
| `static void hw_uart_selftest(void)` | §11.5. |
| `static void hw_uart_select(void)` | §11.6. |
| `static void hw_uart_demote(BOOL tx)` | §11.7. |
| `static void hw_uart_kick(void)` | `Signal(task, 1 << sig_kick)`. |
| `static BOOL hw_tx_progress(void)` | TX part of the service loop, also used by `set_baud`. |

### 14.10 `hw_pio.c`

`void hw_pio_rx_drain(struct HWState *)` (any context), `BOOL hw_pio_tx_fill(struct HWState *,
ULONG budget_us)` (any context; budget 0 = no spinning), `UWORD hw_pio_rx_copy(UBYTE *, UWORD)`,
`UWORD hw_pio_rx_free(void)`, `void hw_pio_rx_reset(void)` — §11.2. Soft ring: single producer
(handler or POLL drain), single consumer (task); indices are `volatile UWORD`, masked by
`HW_SOFTRING_SIZE − 1`; one slot kept free.

### 14.11 `hw_irq.c`

`BOOL hw_irq_attach(void)`, `void hw_irq_detach(void)`, `void hw_irq_set_mask(UWORD imsc)`
(under `Disable()`), `ULONG hw_irq_handler(REGARG(struct HWState *, "a1"))`, `hw_irq_stub` (asm),
`void hw_irq_quiesce(void)` (controller disable for `hw_quiesce`, any context) — §11.3.

### 14.12 `hw_dma.c`

| Function | Behaviour |
|---|---|
| `BOOL hw_dma_setup(void)` | Claim channels, allocate reachable memory, build CB templates; FALSE → DMA unavailable (logged why). |
| `void hw_dma_teardown(void)` | Abort channels, free memory (`FreeMem` or `Deallocate` under `Forbid`). |
| `void hw_dma_rx_start(void)` / `void hw_dma_rx_stop(void)` | §11.4.2 start; abort RX channel. |
| `UWORD hw_dma_rx_collect(UBYTE *dst, UWORD max)` | §11.4.2. Sets an error flag for demotion. |
| `BOOL hw_dma_tx_start(const UBYTE *buf, UWORD len)` / `BOOL hw_dma_tx_poll(void)` | §11.4.1. |
| `UWORD hw_dma_tx_sent_chars(void)` | From `SOURCE_AD`, for demotion. |
| `void hw_dma_abort_all(void)` | Both channels, any context (used by `hw_quiesce`). |
| `static void hw_dma_seg_arm(UBYTE s)`, `static void hw_dma_abort(UBYTE ch)`, `static BOOL hw_dma_chan_idle(UBYTE ch)`, `static APTR hw_dma_alloc_reachable(ULONG size, ULONG *bus)` | §11.4. |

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
| `mailbox.resource` missing | `OpenResource` | `hw_init` fails | `BTERR_NORESOURCE` |
| `devicetree.resource` missing | `OpenResource` | table + constants | `HWF_DT` clear |
| Unknown board and no DT data | merge | `hw_init` fails | `BTERR_NOHW` |
| Not a PL011 at the address | PeriphID | `hw_init` fails | `BTERR_NOHW` |
| Second instance | semaphore | `hw_init` fails | `BTERR_BUSY` |
| Mailbox tag failure (power) | status words | `hw_power` fails | `BTERR_IO` |
| LPO not starting | BUSY never 1 | continue | `HW_LPO_FAILED`, log |
| Baud not reachable | divisors, clock read-back | nothing changed | `BTERR_UNSUPPORTED` |
| TX does not drain before baud change | timeout | nothing changed | `BTERR_TIMEOUT` |
| No signal / timer | alloc | open fails, undone | `BTERR_NORESOURCE` |
| DMA memory not reachable / no channel | §11.4 | no DMA | log, `dma_*_ch = 0xFF` |
| `gic400.library` missing/old, `AddIntServerEx` fails | §11.3 | no IRQ | log |
| Self-test failure | §11.5 | next back end | `HWF_ST_*` |
| DMA error at run time | CS/DEBUG | demote | `dma_errors`, `demotions` |
| RX overrun / framing / parity / break | DR flags, DMA word flags | count (break dropped) | stats |
| Soft ring full | drain | mask RX IRQ / stop draining | `rx_ring_full` |
| TX stalled 2 s | service loop | report sent, continue | `tx_timeouts`, log error |
| API misuse | state | ignore / replace | `proto_errors`, log |
| CTS never asserted | probe | flow off | flags, log |

All logging through P7's `BT_LOG(level, "hw", …)`, never from interrupt context (the handler only
counts).

---

## 18. Compliance with Emu68 `AGENTS.md`

- Rules 1–2: plain 68k C; no new opcodes, no `MOVEC`, no ARM code. Cache maintenance only through
  Exec `CachePreDMA`/`CachePostDMA` (the sanctioned Emu68 cache encoding lives inside
  `68040.library`, E7/T6; P1 emits none itself).
- Rule 3: nothing of the Amiga is emulated; P1 drives Pi peripherals only.
- Rules 4–5: no virtual device; the BT chip is real hardware reached by a 68k driver.
- Rule 6–7: no EL2, no cores. Interrupts use what Emu68 already delivers (E6) through
  `gic400.library` or Exec's `INTB_EXTER` chain, as `VideoCore.card` does (T2).
- Nothing touches the boot path or `src/boards/`.

---

## 19. F5 test points on the Pi 3A+

Each point is a log line or an `INFO` field; "expected" is what the design assumes. Record the
measured value, not the expectation.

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
| T11 | Ctrl-Amiga-Amiga during audio, then cold-start test of the next boot; Ctrl-LGUI-RGUI (P4) | clean reboot, no corruption | reset path |
| T12 | `WiFiPi.device` started after BoingTooth (it pulses expander pin 1, T4) | BT chip resets; P2/P3 recover | coordination (§20) |
| T13 | BD seed source and value vs. `hciconfig` under Raspberry Pi OS on the same board | MAC-derived, equal | seed rule |
| T14 | `BoingTooth STOP`/`START` 20 times (close/shutdown/init/open) | no leak (`AvailMem`), channels reclaimed | teardown bug |

---

## 20. Requirements on other packages

**P7 (common, device, tools, build):**
1. `src/common/errors.h`: `BTErr` (LONG) with `BTERR_OK = 0` and at least `BTERR_NOMEM`,
   `BTERR_NOHW`, `BTERR_NORESOURCE`, `BTERR_BUSY`, `BTERR_STATE`, `BTERR_TIMEOUT`,
   `BTERR_UNSUPPORTED`, `BTERR_IO`, `BTERR_NOTFOUND` (negative).
2. `src/common/mmio.h`: `rd32le(addr)`, `wr32le(addr, v)` (volatile 32-bit access with byte
   swap), `LE32(x)` for memory words (DMA control blocks), `MMIO_BARRIER()` = `asm volatile("nop")`.
3. `src/common/log.h`: `BT_LOG(level, module, fmt, …)` callable from tasks (P1 never calls it
   from interrupts).
4. Global `SysBase`; `REGARG` macro (Emu68-tools `common/compiler.h` style).
5. Build: include paths and inline/proto headers for `devicetree.resource`, `mailbox.resource`
   (generated from its SFD, the repository ships only the SFD, T1) and `gic400.library`;
   `src/hw/*.c` compiled into `boingtooth.device` with the same flags; `hw_irq.c` and
   `hw_main.c` contain small asm stubs.
6. Init order (DESIGN §6.5): `hw_init()` first; `hw_shutdown()` last, after P2 has closed the UART.
   `hw_init` may run on any task.
7. `C:BoingTooth START` options `NODMA`, `NOIRQ`, `NOLEGACYIRQ`, `NOFLOW` → `hw_set_policy()`
   before P2 opens the UART (needed by F5 T6/T7). `INFO` prints every `HWInfo` field.
8. `dispatch.h`: P1 exports no device-command handlers (CI-3).

**P2 (port):**
1. Call `hw_uart_open()` on the BT task, before `hw_power(TRUE)`; `hw_uart_set_callbacks()`
   with BTstack's block handlers (from `set_block_sent` / `set_block_received`).
2. Wait on `hw_signals()` in the run loop (re-read the mask after open/close) and call
   `hw_service(received_sigs)` whenever any of them is set.
3. Open at 115200 (`baudrate_init`); choose `baudrate_main ≤ HWInfo.max_baud` (read after
   `hw_power(TRUE)`, because the CTS probe can lower it); `set_baudrate` → `hw_uart_set_baud`.
4. Do not call `hw_uart_send_block` while a send is pending, nor `receive_block` while one is
   pending (BTstack H4 already behaves this way).
5. Recovery: if `hw_power_shared()` is TRUE, a power cycle is not available — use `HCI_Reset`.
6. Expect unsolicited chip resets when `WiFiPi.device` initialises on boards with a shared line
   (3A+), T4: treat a stalled HCI exchange or a hardware-error event as a reason to re-run init.
7. Implement the `btstack_uart_t` adapter (`src/port/`) on top of §3; `set_flowcontrol`,
   sleep modes and H5 frame functions are not provided by P1 (flow control is chosen by P1).
8. Turn the chip off with `hw_power(FALSE)` before `hw_uart_close()` at shutdown.

**P4 (input):** call `hw_quiesce()` immediately before `ColdReboot()` (D9).

**P3, P5, P6:** none.

---

## 21. Contract issues

| # | Issue | Choice |
|---|---|---|
| CI-1 | STUDY §4.4 and AGENTS.md ("use interrupts only when `gic400.library` is present") say Pi 3 has no interrupt path to the 68k. Upstream `VideoCore.card` (T2, Oct 2026) uses the BCM2837 legacy ARM controller and `INTB_EXTER`, and Emu68 routes GPU IRQs to core 0 and the 68k (E6). | P1 includes the ARMCTRL interrupt back end, used only if its loopback self-test passes and DMA is not available for that direction. `HW_POLICY_NO_LEGACY_IRQ` disables it; if the user does not accept the extension of the AGENTS.md rule, the integrator sets `HW_POLICY_DEFAULT` to `HW_POLICY_NO_LEGACY_IRQ` in `hw.h` before F3 — no other change. **Needs the user's decision.** |
| CI-2 | DESIGN §6.1 lists the functions; P1 adds `hw_shutdown`, `hw_set_policy`, `hw_quiesce`, the `HWInfo` layout and `HWUartCallback`. | Additive; names and meaning of §6.1 functions unchanged. |
| CI-3 | DESIGN §6.5: every package exports `pkg_dev_handlers[]`. P1 serves no device command. | P1 exports none; P7 leaves P1 out of the routing table. |
| CI-4 | DESIGN §6.1 does not say on which task the functions run. | `hw_init`, `hw_power`, `hw_get_info`, `hw_get_bdaddr_seed`, `hw_set_policy`: any task. All `hw_uart_*`, `hw_signals`, `hw_service`: BT task only (signals are allocated there). `hw_quiesce`: any context. |
| CI-5 | STUDY §4.2: "`MB_SetGPIOState(128 + 0, 1)`". `mailbox.resource` adds 128 itself and returns the state echo, not the firmware status (T1, L1). | P1 uses `MB_RawCommand` with `128 + pin` and checks the status word. STUDY text to be corrected by the integrator. |
| CI-6 | STUDY §4.2 assumes the 3A+ tree says where BT_REG_ON is. The firmware has no 3A+ dtb and passes the 3B+ one (F1), whose expander line 0 "BT_ON" contradicts mainline 3A+ (line 1 "BT_WL_ON", shared, D2). | Both lines are raised at power-on, both treated as shared, never lowered on the 3A+; F5 T3 records which one matters. |
| CI-7 | STUDY §4.4: "polling loses no data" and "FIFO is 32 bytes". The 3B has no CTS/RTS (D2), the downstream trees of 3B+/3A+/Pi 4 list no CTS/RTS pins (D1), and the BCM2837 PL011 FIFO is 16 deep (periphid rule). | Flow control = table OR DT, confirmed by a CTS probe; `HWInfo.max_baud` tells P2 the safe rate (§10.5); FIFO depth from periphid. |
| CI-8 | STUDY §4.3 step 8 derives BD_ADDR from MAC, then serial. | Seed order DT `local-bd-address` → MAC with low 3 bytes XOR 0xAA → `B8:27:EB` + serial XOR 0xAA (matches Raspberry Pi OS, keeps BD_ADDR ≠ Ethernet/Wi-Fi MAC). |
| CI-9 | DESIGN/STUDY have no reset-safety rule; a running DMA survives a 68k reboot and `gic400.library` hangs after reset with interrupts on (T3). | P1 installs a keyboard reset handler; P4 must call `hw_quiesce()` before `ColdReboot()` (new requirement on P4). |
| CI-10 | DMA channels: no allocator exists in AmigaOS/Emu68-tools for Pi DMA channels; STUDY assumes the firmware mask is enough. | P1 takes the highest idle lite channels in the mask and checks they are idle; documents them in `INFO`. Another driver picking the same channel later is not detectable. |

Corrections to the research files (no contract change): Emu68 maps peripherals as **device**
memory through the rewritten `/soc` ranges (E1; `emu68.md` §1.4 described only the early cached
1:1 map); `MB_GetClockRate` returns the measured rate (tag 0x00030047, T1); `WiFiPi.device`
already sets pulls with the BCM2711 register and keeps GPIO 30–33 intact in GPFSEL3 (T4).

---

## 22. Remaining UNVERIFIED items (all handled at run time)

1. DMA register/bit layout, DREQ 12/14 and single-request behaviour of the PL011 RX DMA
   (self-test §11.5, T6).
2. Interrupt delivery on Pi 3 through ARMCTRL for the UART (self-test, T6).
3. Which expander line powers the 3A+ chip; whether line 0 on the 3A+ is harmless (T3).
4. Whether the firmware leaves GPCLK2 running; GP2 field positions (T2).
5. CTS/RTS wiring on 3B+/3A+ (probe, T4); `btuart` 460800 no-flow figure.
6. Revision type codes; MAC byte order in tag 0x00010003 (T1, T13).
7. Whether the firmware fills `local-bd-address`.
8. Pi 4: DMA addressing through `dma-ranges` and the legacy channels; GIC IRQ 153 (testers).
9. PiStorm32 configurations where Amiga-bus memory overlaps Pi DRAM addresses: the `/memory`
   check assumes Emu68 lists only Pi DRAM there.
