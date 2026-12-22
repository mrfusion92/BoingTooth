# BoingTooth research: 68k driver access to Pi peripherals under Emu68 / PiStorm

> Notes from before the code was written; kept for the sources. Where they differ from the design,
> [P1](../design/P1-hardware.md) and the code decide. Superseded: the "cached" mapping of the peripherals
> (sections 0 and 1.4) is only the first boot-time map; Emu68 maps the `/soc` ranges again as device memory
> (P1 §1.2, source E1).

Scope: read-only investigation. Sources:

- Local Emu68 checkout (HEAD `9a0a032`). All `src/...` paths below are relative to it.
- Emu68-tools (public, `michalsc/Emu68-tools`, commit `fba8e51`). Its submodules were cloned (depth 1); paths below with `sub/...` refer to those submodule checkouts. `Emu68-tools-old` is the predecessor repo, also cloned there (it holds the sdcard/brcm-sdhc driver source and the 68040/cache helpers, which the new repo does not contain).
- aga-storm and RGB2RTG were NOT read.

Notation: "UNVERIFIED" = not confirmed in the repos read; it comes from general knowledge or inference.

---

## 0. Summary (answers to the 6 questions)

1. **Finding Pi peripherals.** Use `devicetree.resource` (`DT_OpenKey`, `DT_FindProperty`, `DT_GetPropValue`, ...). The CPU-side base is the `ranges` property of `/soc`, read as in `sub/i2c.library/src/main.c:156-184`. Fallback is the constant `0xF2000000`. Emu68 itself hard-codes `0xF2000000` (`src/pistorm/ps_protocol.h:38`, `src/raspi/support_rpi.c:132`). PL011 UART0 is at `base + 0x201000` (`include/support_rpi.h:16`). Peripheral memory is mapped with **cached** attributes at boot (see section 1.4). Registers are little endian; use the `rd32le`/`wr32le` helpers (`sub/i2c.library/include/common/endian.h:9-37`).
2. **mailbox.resource** exists and is usable from 68k. API is in `sub/mailbox.resource/sfd/mailbox_lib.sfd` (`MB_RawCommand`, `MB_StringCommand`, `MB_Get/SetClockRate`, `MB_Get/SetPowerState`, `MB_Get/SetGPIOState`). Buffers are copied into a 128-byte aligned MEMF_FAST buffer and wrapped in `CachePreDMA`/`CachePostDMA`. Example is `sub/mailbox.resource/src/setgpiostate.c`.
3. **Interrupts.** Two options. (a) On Pi4 (GIC-400), `gic400.library` can register a server for a GIC SPI via `AddIntServerEx`, and the ARM-side IRQ path reaches Exec INTB_EXTER. This is precedent in `sub/VideoCore.card/src/vblank.c`. (b) Otherwise, poll. The 68k drivers in the repos poll the System Timer at `0xF2003004` for delays and timeouts. No Pi UART IRQ is used by existing 68k code. Pi3 has no GIC path in the repo (UNVERIFIED for Pi3 wiring). Details in section 3.
4. **GPFSEL3 / GPIO 30-33 / UART0 / AUX.** Emu68 **never writes GPFSEL3**, never touches GPIO 30-33, and never touches the AUX mini-UART. On PiStorm builds it does not use PL011 at all (debug output is bit-banged on GPIO 5 and GPIO 27). PiStorm writes only GPFSEL0-2 (GPIO 0-29). Details in section 4. Conclusion: GPIO 30-33 are free from Emu68's side. The PiStorm board pinout for 30-33 is NOT in the repo (UNVERIFIED).
5. **Toolchain.** The Emu68-tools CI uses the Docker image `amigadev/crosstools:m68k-amigaos` and CMake with `-DM68K_CPU=custom -DM68K_FPU=custom -DM68K_CRT=custom`. The old repo's `cmake/toolchain.cmake` uses the Bebbo `m68k-amigaos-` GCC toolchain (`/opt/m68k-amigaos`), CRT `nix20` by default. Drivers are linked as ROM-style images with a custom ldscript and converted to binary with `objcopy -O binary`. The DEVS: install path is set in the `Install` script. Details in section 5.
6. **Existing serial/UART 68k driver.** None for PL011 or the AUX UART in either repo. The closest templates are `brcm-sdhc.device`/`emmc.device` (SD over the Arasan/EMMC controller, polling, mailbox) and `WiFiPi.device` (SDIO, timer polling, mailbox). Details in section 6.

Required tail of the GPIO question: the **`bcm_gpio.h` AF encoding has an error** (`GPIO_AF_3 = 0b110` duplicates ALT2, see 4.4). Do not copy it for UART ALT3.

---

## 1. Peripheral access from 68k

### 1.1 devicetree.resource API

Source: `sub/devicetree.resource/sfd/devicetree_lib.sfd` (bias 6, public functions):

```
APTR DT_OpenKey(CONST_STRPTR name) (A0)
void DT_CloseKey(APTR key) (A0)
APTR DT_GetChild(APTR key, APTR prev) (A0,A1)
APTR DT_FindProperty(APTR key, CONST_STRPTR property) (A0,A1)
APTR DT_GetProperty(APTR key, APTR prev) (A0,A1)
ULONG DT_GetPropLen(APTR property) (A0)
CONST_STRPTR DT_GetPropName(APTR property) (A0)
CONST_APTR DT_GetPropValue(APTR property) (A0)
APTR DT_GetParent(APTR key) (A0)
CONST_STRPTR DT_GetKeyName(APTR key) (A0)
APTR DT_FindPropertyRecursive(APTR key, CONST_STRPTR property) (A0,A1)
```

Library base: `_DeviceTreeBase`, `devicetree.resource`. Obtain it with `OpenResource("devicetree.resource")`, as in `sub/mailbox.resource/src/init.c:~96` and `sub/i2c.library/src/main.c:153`.

Include headers: the public inline/proto/pragma headers are in the old repo at `Emu68-tools-old/devicetree.resource/include/{inline,proto,pragmas,clib}/devicetree.h`. The new `sub/devicetree.resource` repo only ships the SFD and `src/devicetree.h`. The old repo's `Emu68-tools-old/devicetree.resource/include/inline/devicetree.h` should be used when building. (UNVERIFIED that these headers are identical in the new repo.)

### 1.2 Finding the peripheral base: `/soc ranges`

Canonical pattern, `sub/i2c.library/src/main.c:156-184`:

```c
/* Find out peripheral base address - this is the first mapping of /soc */
if (DeviceTreeBase) {
    APTR key = DT_OpenKey("/soc");
    APTR prop = DT_FindProperty(key, "ranges");
    const ULONG *ranges = DT_GetPropValue(prop);
    if (ranges) {
        ULONG address_cells = *(ULONG*)DT_GetPropValue(DT_FindProperty(key, "#address-cells"));
        ULONG address_cells_parent = *(ULONG*)DT_GetPropValue(DT_FindProperty(DT_GetParent(key), "#address-cells"));
        ranges += address_cells;                  /* skip VC4-side base */
        uint64_t base = 0;
        while (address_cells_parent--) base = (base << 32) | *ranges++;   /* CPU-side base */
        I2cBase->PeripheralBase = (APTR)(ULONG)base;
    }
}
/* Fallback */
if (I2cBase->PeripheralBase == NULL) I2cBase->PeripheralBase = (APTR)0xf2000000;   /* main.c:182-184 */
```

The mailbox resource does the same translation (`sub/mailbox.resource/src/init.c:~137-165`): it reads `/soc` `ranges` (`phys_vc4 = reg[address_cells-1]`, `phys_cpu = reg[address_cells+cpu_address_cells-1]`) and rebases the mailbox address with `mb = mb - phys_vc4 + phys_cpu`.

Note the fallback value `0xF2000000` is the one Emu68 uses (see 1.3). The `/soc ranges` read should be preferred. The repos don't show a 0xFE000000 (BCM2711 "real" base) anywhere (UNVERIFIED that the Pi4 CPU-side base in this devicetree is 0xF2000000; both approaches are reasonable).

Also useful: `sub/mailbox.resource/src/init.c:101-129` reads `/aliases` (`mailbox` alias) and then the node's `reg` property. This is the alias pattern. An equivalent `serial0`/`uart0` alias lookup would be the natural way to find the UART node (UNVERIFIED: no UART alias code exists in the repos; `serial0` is a standard DT alias name).

### 1.3 Where Emu68 defines the peripheral base

- `src/pistorm/ps_protocol.h:38` `#define BCM2708_PERI_BASE 0xF2000000`; `:41` `GPIO_ADDR 0x200000`; `:44` `GPIO_BASE`; `:45` `GPCLK_BASE 0xF2101000`.
- `src/pistorm/ps_protocol.c:209-212` same defines; `:237` `GPIO` struct pointer `(BCM2708_PERI_BASE + GPIO_ADDR)`.
- `src/raspi/support_rpi.c:132` `#define ARM_PERIIOBASE 0xf2000000`; `:468` `GPIO_BASE (ARM_PERIIOBASE + 0x200000)`.
- `include/support_rpi.h:16` `#define PL011_0_BASE (ARM_PERIIOBASE + 0x201000)`. Hence **PL011 UART0 = 0xF2201000**. Register offsets are at `include/support_rpi.h:19-36` (DR 0x00, FR 0x18, IBRD 0x24, FBRD 0x28, LCRH 0x2C, CR 0x30, IFLS 0x34, IMSC 0x38, RIS 0x3C, MIS 0x40, ICR 0x44, DMACR 0x48).
- Timer: `0xF2003004` (System Timer CLO, microseconds) is used everywhere: `sub/mailbox.resource/src/mbox.c:22,32`, `sub/WiFiPi.device/src/packet.c:2500`, `sub/Emu68-tools-old/sdcard.device/src/init.c:95`.
- Mailbox register base in ARM terms: `ARM_PERIIOBASE + 0xB880` (`src/raspi/support_rpi.c:209-210`, `:235-236`; read at +0x00, status at +0x18, write at +0x20).
- Emu68 ExecutionLoop reads the PiStorm GPIO at `0xf2200000` (`src/ExecutionLoop.c:384`, `(gpio + 13)` = GPLEV0).

### 1.4 Cache attributes of peripheral space (important)

- Boot-time 1:1 map: `src/aarch64/start.c:117-120`. Comment: "Prepare 1:1 cached map of the address space from 0x0 at 0xffffff9000000000 (first 320GB)", with attribute `MMU_ISHARE|MMU_ACCESS|MMU_ATTR_CACHED|MMU_PAGE`. Hence `0xF2xxxxxx` is first mapped **cached** (`MMU_ATTR(1)`, `include/A64.h:97`).
- The RAM blocks are capped below `0xF2000000` (`src/aarch64/start.c:1069-1084`). `start.c:1106-1113` makes a hole for the debug port.
- Attribute encodings: `include/A64.h:85-100` (`MMU_ATTR_CACHED`=1, `MMU_ATTR_DEVICE`=0, `MMU_ATTR_UNCACHED`=2, `MMU_ATTR_WRITETHROUGH`=3).
- Emu68 sets `MMU_ATTR_UNCACHED` only for `unicam-mem`/`cma` (`start.c:1131`, `:1140`) and `WRITETHROUGH` for `vc4-mem` (`start.c:1122`). **No code remaps the peripheral range to device memory** (grep for `ATTR_DEVICE`/`DEVICE_nGnRE` finds nothing outside `A64.h`).
- Consequence for BoingTooth (UNVERIFIED impact): MMIO accesses to PL011/GPIO from 68k code run through the same cached mapping that Emu68's own ARM code uses (e.g. `support_rpi.c` PL011 writes). Emu68's own serial code works with this, so plain `volatile` reads/writes with a `nop` barrier (the pattern in `mbox.c`) are the existing practice. For safety, put explicit `nop`s around UART register accesses and poll status bits rather than relying on write ordering.
- 68k-side caches: 68040 `CACR`/`cpushl`/`cinvl` are handled by the emulator. Cache helpers in the old repo: `Emu68-tools-old/68040.library/src/cachepredma.c:4-15` (`cpushl dc` per 32-byte line) and `cachepostdma.c` (`cinvl dc`). These are for DMA buffers, not MMIO.

### 1.5 Endianness

- Pi registers are little endian (BCM datasheet convention). Existing 68k code converts with `__builtin_bswap32`:
  - `sub/i2c.library/include/common/endian.h:9-37`: `LE32/LE16/LE64`, `BE*` (identity), `rd32le(addr)`, `wr32le(addr,val)`, `rd32be`, `wr32be`.
  - `sub/mailbox.resource/src/mailbox.h:37-44`: local `LE32` and `wr32le` (same bswap approach).
  - `Emu68-tools-old/sdcard.device/src/init.c:95-101` reads `LE32(*(volatile ULONG*)0xf2003004)`.
- Example of 16/32-bit register access done as LE on 68k: `sub/i2c.library/src/gpio.c:27-47` (`wr32le(&pGpio->GPFSEL[idx], ...)`, `rd32le`).
- A byte-wide access to a PL011 DR register is also possible; the existing `WiFiPi` uses byte UART regs only for the ChipCommon core (not Pi).

### 1.6 Driver-side register structs

- `sub/i2c.library/include/common/bcm_gpio.h`: `tGpioRegs` with `GPFSEL[6]`, `GPSET[2]`, `GPCLR[2]`, `GPLEV[2]`, `GPEDS`, `GPREN`, `GPFEN`, `GPHEN`, `GPLEN`, `GPAREN`, `GPAFEN`, `GPPUD`, `GPPUDCLK[2]`, `TEST`.
- `sub/i2c.library/src/bcm_peripheral.h`: `BCM2708_PERI_BASE (i2cBase->PeripheralBase)`, `BCM_GPIO = base + 0x200000`. (Note the trailing `;` on those macros, which breaks use in expressions.)
- Emu68's own full GPIO struct: `src/pistorm/ps_protocol.c:215-237` (includes `GPIO_PUP_PDN_CNTRL_REG0..3`, which is the BCM2711 pull mechanism; offsets 0xE4-0xF0).

---

## 2. mailbox.resource

### 2.1 API

From `sub/mailbox.resource/sfd/mailbox_lib.sfd` (bias 6):

```
VOID MB_RawCommand(ULONG *command) (A0)
ULONG MB_StringCommand(STRPTR command, STRPTR reply, ULONG reply_capacity) (A0,A1,D0)
ULONG MB_GetClockRate(ULONG clock_id) (D0)
ULONG MB_SetClockRate(ULONG clock_id, ULONG speed) (D0,D1)
ULONG MB_GetClockState(ULONG clock_id) (D0)
ULONG MB_SetClockState(ULONG clock_id, ULONG state) (D0,D1)
ULONG MB_GetPowerState(ULONG id) (D0)
ULONG MB_SetPowerState(ULONG id, ULONG state) (D0,D1)
ULONG MB_GetGPIOState(ULONG gpio) (D0)
ULONG MB_SetGPIOState(ULONG gpio, ULONG state) (D0,D1)
```

Resource name `mailbox.resource`, base `_MailboxBase`. Source of the prototypes: `sub/mailbox.resource/src/mailbox.h:46-57`. Priority `MB_PRIORITY 119`, init priority 120 (`init.c`). Resource is added with `AddResource` (`init.c:~167`).

### 2.2 Property-tag mechanics (`RawCommand`)

`sub/mailbox.resource/src/rawcommand.c`:

- `command[0]` = total length in bytes (including header). Words are big endian in the caller's buffer; each word is converted with `LE32` into the request buffer (`:28`).
- Max 480 words (`:17-20`), otherwise `command[0] = 0xFFFFFFFF`.
- Semaphore: `ObtainSemaphore(&mb_Lock)` (`:24`).
- Cache: `CachePreDMA(FBReq, &len, 0)` (`:31`), `mbox_send(8, FBReq)`, `mbox_recv(8)`, `CachePostDMA(...)`. `FBReq` is `mb_Request`, allocated as `AllocMem(512*4, MEMF_FAST)` and aligned to 128 bytes (`init.c:~113-116`).
- Error: response `0xFFFFFFFF` → first word set to `0xFFFFFFFF`.
- Channel 8 = property tags (`mbox_send(8, ...)`).

Example (`sub/mailbox.resource/src/setgpiostate.c`, tag `0x00038041` SET_GPIO_STATE):

```c
FBReq[0] = LE32(4*8);        // length
FBReq[1] = 0;                // request code
FBReq[2] = LE32(0x00038041); // tag
FBReq[3] = LE32(8);          // value buffer size
FBReq[4] = 0;                // request size / reserved
FBReq[5] = LE32(128 + gpio); // gpio number (+128 = 'gpio' node id in VC firmware)
FBReq[6] = LE32(state);
FBReq[7] = 0;                // end tag
CachePreDMA(FBReq, &len, 0);
mbox_send(8, (ULONG)FBReq, MBBase);
ULONG resp = mbox_recv(8, MBBase);
CachePostDMA(FBReq, &len, 0);
```

Note: the GPIO-state tag wants `128 + gpio`. Tag IDs seen in the repos: `0x00030047` get clock rate, `0x00038041` set GPIO state (mailbox.resource), `0x00030041` get GPIO state (`Emu68-tools-old/common/src/bcm_mbox.c:35`), `0x00038002` set clock rate, `0x00020001/0x00028001` power, `0x00010005` ARM memory (`src/raspi/support_rpi.c:200-203` and `bcm_mbox.c:26-36` list).

### 2.3 Polling and timeouts

`sub/mailbox.resource/src/mbox.c`:

- `MBOX_TX_FULL = 1<<31`, `MBOX_RX_EMPTY = 1<<30`, `MBOX_CHANMASK = 0xF` (`:10-12` approx).
- Status at `mb+0x18`, write at `mb+0x20`, read at `mb+0x00`.
- Timeout: 3,000,000 µs measured on `0xF2003004` (`mbox.c:22,32`). Both send and receive are polled, not interrupt-driven.
- `mbox_recv` loops until the channel matches (`(response & 0xF) == channel`).

### 2.4 Using it from a driver

Open: `OpenResource("mailbox.resource")` → `MB_SetGPIOState(...)` etc. Mailbox resource is *not* required for GPIO function-select (see section 4 — GPFSEL is direct MMIO). Mailbox is useful for clocks (e.g., UART clock: `MB_GetClockRate(2)` is what Emu68 uses for the PL011 clock, `src/raspi/support_rpi.c:515`, `get_clock_rate(2)`; clock ID 2 = UART per the VC property interface, UNVERIFIED from the spec but consistent with usage) and for `MB_SetClockRate`.

---

## 3. Interrupts vs polling

### 3.1 Is there any IRQ path to the 68k side?

Yes, on Pi4/GIC-400 only (per the repos):

1. ARM side: `src/aarch64/vectors.c:2425-2480` `IRQHandler`. On core 0 it does `gic_read_iar()`, then `M68kReportInterrupt(1)` and `gic_write_eoir(id)`. For timer IRQs on core 3 it calls `PPCReportInterrupt(0x900)`.
2. `src/ExecutionLoop.c:799-806` `M68kReportInterrupt(irq)`: sets `ctx->INTF.ARM = 1` (`irq==1`) or `INTF.ARM_err` (`irq==2`). This becomes an Amiga-side interrupt for the 68k context. How the 68k side consumes `INTF.ARM` (presumably via `INT_shadow.ARMPending` in `vectors.c`/`ExecutionLoop.c`) was NOT traced in detail: UNVERIFIED.
3. Amiga side: `sub/gic400.library/src/gic400_api.c:162-164` installs `gic400_exec_dispatcher` as an Exec interrupt server on **INTB_EXTER** (`AddIntServer(INTB_EXTER, &dispatcher_interrupt)`). The dispatcher (`gic400_api.c:499-530`) reads IAR, looks up `gicBase->handlers[irq]`, calls it, and EOIs.
4. Driver API: `gic400.library` functions (`sub/gic400.library/include/clib/gic400_protos.h:36-51`): `AddIntServerEx(irq, priority, edge, Interrupt*)` (`gic400_api.c:545`), `RemIntServerEx`, `EnableInt`, `DisableInt`, `SetIntPriority`, `SetIntTriggerEdge/Level`, `RouteIntToCpu`, `GetIntStatus`, etc. `AddIntServerEx` fails if a different server already owns the IRQ (`gic400_api.c:~555-570`).
5. Precedent: `sub/VideoCore.card/src/vblank.c:293` `AddIntServerEx(irq, 0, FALSE, &bi->HardInterrupt)` with the IRQ number derived from devicetree: `vblank.c:95-125`. For VC4, SPI number = `cells[1] + 32` when `cells[0]==0` (`:109`) on VC6; on VC4 `irq = (bank<<5)|bit` (`:119`). The `gic400.library` version check is `vblank.c` ~`:280`. The driver closes gic400 only when unregistering.
6. Pi4 UART0 IRQ number (UNVERIFIED, from general knowledge of the bcm2711 dtsi, not from the repos): `uart0` `interrupts = <0 121 4>` → SPI 121 → GIC ID 153 (= 121+32). Read it from the devicetree `interrupts` property of the UART node instead of hard-coding it, using the same logic as `vblank.c:95-125`.
7. Pi3 (no GIC): `src/aarch64/intc.c:144-170` `legacy_local_init()` programs the Pi3 "local" interrupt controller. The repo shows no Pi3 peripheral-IRQ forwarding to Exec (only PMU/CNT/mailbox local IRQs, `intc.c:144-160`). Treat Pi3 peripheral IRQs as **not available** (UNVERIFIED).

Caveats: the INTB_EXTER dispatcher runs at Exec interrupt level; the handler must be short and must not call Exec functions that are forbidden in interrupts. `gic400.library` also has a `Kprintf`-based debug path (not to be used in production).

### 3.2 Polling patterns that existing drivers use

- Delay/timeout by polling the 1 MHz system timer `0xF2003004`:
  - `sub/WiFiPi.device/src/packet.c:2497-2506` `delay_us()`: `end = now + us`, then spin with `nop`.
  - `sub/WiFiPi.device/src/sdio.c:23-32` same pattern.
  - `Emu68-tools-old/sdcard.device/src/init.c:92-102` `delay()`, stored as `SDCardBase->sd_Delay` (`init.c:241`). It also opens `timer.device` UNIT_MICROHZ (`init.c:206`) as an alternative, but the driver uses the raw timer.
  - `Emu68-tools-old/emmc.device/src/emmc.c` uses `delay(1)`, `delay(10)`, `delay(500000)` (lines 16, 42, 56, 203, 450-467).
- Mailbox waits: bounded spin on status register with 3 s timeout (`sub/mailbox.resource/src/mbox.c:20-35`).
- Command wait in brcm-sdhc: polls the EMMC/SDHOST interrupt status register in a loop (`Emu68-tools-old/sdcard.device/src/sdhost.c:375`, `nop` loop); IRQ hooking is commented out (`init.c:638-639`, `sdhost.c:151-165`) — so the SD driver is pure polling.
- `timer.device` with `Wait()` is also used (`WiFiPi.device/src/packet.c:841-853`, `:1543-1556`; `init.c:615` in sdcard). Use `UNIT_MICROHZ` for sub-second delays and `UNIT_VBLANK` for frame-scale waits (`WiFiPi.device/src/device.c:81`).

Recommendation for BoingTooth: poll PL011 FR (TXFF/RXFE) with the timer-based timeout, as the existing drivers do. Use gic400 `AddIntServerEx` only if the Pi4 SPI number is confirmed from the devicetree (UNVERIFIED), and only after checking that gic400.library is present (`OpenLibrary("gic400.library")`).

---

## 4. GPIO / UART / AUX conflicts on PiStorm

### 4.1 What Emu68 writes on PiStorm builds

PiStorm Pi3 and Pi4 bus code (`src/pistorm/ps_protocol.c`):

- Pin map: `ps_protocol.c:136-165` (PIN_D(x)=8+x, PIN_A(x)=24+x, PIN_RD 6, PIN_WR 7, PIN_RESET 5, PIN_TXN 3, PIN_IPL0-2 = 0..2, **SER_OUT_BIT 5 (debug, `:141`)**, **SER_OUT_CLK 27 (debug, `:146`)**, **PIN_RGMII_MDIO 28 (`:149`)**, **PIN_RGMII_MDC 29 (`:150`)**, PIN_CSI 27, PIN_CCK 22, PIN_CBUS0/1/2 14/15/18, PIN_CDI0 10 etc.).
- Function-select words: `ps_protocol.c:167-181` `GPFSEL0_INPUT_PI3`, `GPFSEL1_*`, `GPFSEL2_*`, and the `_PI4` variants. **Only GPFSEL0, GPFSEL1, GPFSEL2 are ever defined or written.** Pi4 uses `PF(AF5, PIN_RGMII_MDC/MDIO)` in GPFSEL2 (`ps_protocol.c:177,181`) → GPIO 28/29 are set to ALT5 on Pi4.
- Writes: `ps_protocol.c:258-267` (`GPIO->GPFSEL0..2 = INPUT[]/OUTPUT[]`), `:420-422` (CRESET/CBUS setup, `GPFSEL0..2` again, labelled "GPIO 0..9", "GPIO 10..19").
- Set/clear/level: `ps_protocol.c` uses `GPSET0/GPCLR0/GPLEV0` (bit 0-31 only). The struct (`:215-237`) has the full register file, but the code never indexes `GPFSEL3`, `GPSET1`, `GPCLR1`, `GPLEV1`.
- Pi4 pull-up/down: `ps_protocol.c` struct includes `GPIO_PUP_PDN_CNTRL_REG0..3`, but the code does not write them (grep finds only the declaration). Leave them to BoingTooth.

ps_classic_protocol.c (PiStorm-classic, used on Pi3/Pi4 PiStorm-classic):

- `ps_classic_protocol.c:21-30`: `gpfsel0/1/2` (+ `_o` copies). `:352-370` `OUTPUT[0..2]` / `INPUT[0..2]` only. `:375-377` writes `gpio+0,+1,+2`. Set/clear use `gpio+7` and `gpio+10` with `TXD_BIT (1<<26)` (`:98`) and `FS_*` bits 25-27 (`:138-140`). **Nothing above GPIO 29.** `gpio+3`..`gpio+6` (GPFSEL3..GPFSEL6) are never indexed.

`src/pistorm/cpld.c` (PiStorm classic programming via GPIO 20-29, `:58-63`, `:416`, `:429`): GPIO 20-29 only.

Debug/diag serial on PiStorm builds (`src/raspi/support_rpi.c:473-505`, `#ifdef PISTORM_ANY_MODEL`): **no PL011 access**. Output is bit-banged (`bitbang_putByte`) on GPIO 5 (`SER_OUT_BIT`) and GPIO 27 (`SER_OUT_CLK`), or a "fast serial" path (`fastSerial_init`) in the same file. Lines `support_rpi.c:62-124` (`putByte`).

### 4.2 Where PL011 IS used by Emu68

- Only in the **non-PiStorm** raspi64 build: `src/raspi/support_rpi.c:507-550` `setup_serial()` (`#else` branch of line ~473/`#ifdef PISTORM_ANY_MODEL`). It sets GPFSEL1 for GPIO 14/15 to ALT0 (`:517-524`), disables then re-enables PL011 (`:517`, `:543`), baud 115200 (`:510`), 8N1 FIFO (`:542`). `PL011_0_BASE` = 0xF2201000 (`include/support_rpi.h:16`).
- Hence: a PiStorm build leaves PL011 alone (Emu68 writes nothing to 0xF2201000 there). **BoingTooth using PL011 would conflict only with the non-PiStorm Emu68 debug output**, which is not a PiStorm configuration.
- `Emu68` itself does not touch the AUX mini-UART (no `AUX_` / `0x215040` references; grep found none in `src/`).
- Emu68 does not reference `0x7E201000`/`0xFE201000` (bus addresses) either; it always uses the CPU-side `0xF2xxxxxx`.

### 4.3 GPFSEL3 / GPIO 30-33

- Grep over `src/pistorm`, `src/raspi`, `src/boards`, `src/aarch64`, `include`: **no reference to GPFSEL3, GPSET1, GPCLR1, GPLEV1 or pins 30-33** other than the struct field `ps_protocol.c:220`.
- GPFSEL3 governs GPIO 30-39 (3 bits per pin; GPIO 30 = bits 0-2, 31 = bits 3-5, 32 = bits 6-8, 33 = bits 9-11) (standard BCM2711/BCM2835 layout, UNVERIFIED from repo).
- So nothing in Emu68 changes GPIO 30-33. Writing GPFSEL3 from a 68k driver does not collide with Emu68's own PiStorm bus or debug pins. The remaining question (whether PiStorm hardware uses 30-33 on the Pi header) is UNVERIFIED: the PiStorm pinout/PCB is not in the repos (`src/pistorm/ps_protocol.c` comments only cover GPIO 0-29).

### 4.4 Alternate-function encoding (ALT3 for UART0 on GPIO 30-33)

Standard BCM encoding (UNVERIFIED from datasheet, not from repo): ALT0=100, ALT1=101, ALT2=110, ALT3=111, ALT4=011, ALT5=010. UART0 on GPIO 30-33 is ALT3 on Pi3/Pi4 (UNVERIFIED).

`sub/i2c.library/include/common/bcm_gpio.h:24-37` encodes:
```
GPIO_AF_0 = 0b100, GPIO_AF_1 = 0b101, GPIO_AF_2 = 0b110, GPIO_AF_3 = 0b110 (!), GPIO_AF_4 = 0b011, GPIO_AF_5 = 0b010
```
`GPIO_AF_3` duplicates `GPIO_AF_2` and is **wrong** for ALT3 (should be 0b111). Do not use this enum for UART ALT3. Fix it locally or write the bits directly.

`sub/i2c.library/src/gpio.c:29-44` `gpioSetAlternate()`: `reg = pin/10`, `shift = (pin%10)*3`, read-modify-write. This is correct for GPFSELn and can be reused with a corrected AF value.

Pull control: `sub/i2c.library/src/gpio.c:15-27` uses the BCM2835-style GPPUD/GPPUDCLK sequence. On BCM2711 (Pi4) the pull control is `GPIO_PUP_PDN_CNTRL_REGn` (offsets 0xE4-0xF0, see `src/pistorm/ps_protocol.c:215-237`), and the legacy GPPUD path is not the right one. Use the BCM2711 register on Pi4 (UNVERIFIED that the legacy path does nothing on Pi4).

### 4.5 Summary for GPIO 30-33

- Emu68 never writes GPFSEL3 or GPIO 30-33 → safe from Emu68's point of view.
- Emu68 never touches PL011 on PiStorm builds → the UART is free there.
- The AUX mini-UART is never touched.
- Risks left: (a) PiStorm hardware pinout for 30-33 (UNVERIFIED), (b) the Pi4 PUP/PDN register must be used for pulls, (c) the ALT3 AF value must be corrected (`bcm_gpio.h`).

---

## 5. Build toolchain and packaging

### 5.1 Toolchain

- Emu68-tools CI (`emu68-tools/.github/workflows/cmake.yml:16-17`): Docker container `amigadev/crosstools:m68k-amigaos`, `runs-on: ubuntu-latest`. Configure: `cmake -B... -S... -DM68K_CPU=custom -DM68K_FPU=custom -DM68K_CRT=custom -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX:PATH=...`; then build, then `--target install`, then zip (`cmake.yml` steps).
- `Emu68-tools-old/cmake/toolchain.cmake:1-50`: `TOOLCHAIN_OS=AmigaOS`, `CMAKE_SYSTEM_PROCESSOR m68k`, prefix `m68k-amigaos`, `M68K_COMPILER "Bebbo"`, `M68K_CPU` default `68000` (types 68000/68010/68020/68040/68060/68080), `M68K_FPU` soft/hard, `M68K_CRT` nix20 (default) / nix13 / clib2 / ixemul / newlib, `TOOLCHAIN_PATH_DEFAULT /opt/m68k-amigaos`. So the Bebbo `m68k-amigaos-gcc` is the compiler (UNVERIFIED whether the new repo uses the same file; the new repo's CI passes `M68K_CPU=custom`, so it likely has a different toolchain file in the `amigadev/crosstools` image).
- Driver CMake example, `Emu68-tools-old/sdcard.device/CMakeLists.txt`:
  - `:5` link options `-ffreestanding -nostdlib -nostartfiles -s -Wl,-e_rom_start -Wl,-T<ldscript>`.
  - `:6` compile options `-Os -m68040 -msmall-code -mpcrel -mregparm=4 -fomit-frame-pointer`.
  - `:9` `main.c` uses `-mno-pcrel`.
  - `:11-25` sources: main, expunge, extfunc, open, close, init, beginio, abortio, mbox, emmc, sdhost, unit_task, findtoken.
  - `:27-32` post-build `objcopy -O binary` to `brcm-sdhc.bin`.
  - `:37` `target_link_libraries(... devicetree)`.
- Same flags in `Emu68-tools-old/network/wifipi.device/CMakeLists.txt` (not read in full; UNVERIFIED).
- `Emu68-tools-old/cmake/` also has `verstring.cmake`. Each contrib gets `get_verstring(VERSTRING)`.
- Libraries use `Emu68-tools-old/devicetree.resource`, `common/`, `68040.library` for cache helpers.
- Emu68-tools-old `.github/workflows/cmake.yml` uses the same `amigadev/crosstools:m68k-amigaos` image.

### 5.2 Driver shape: expansion ROM vs DEVS:

Two packaging models are used:

1. **Boot-time driver embedded in Emu68 ROM** (what `src/boards/*.h` contains). `Emu68-tools-old/sdcard.device/ldscript.lds`: a ROM-style image with an `ExpansionRom` header (`_type = 0x91`, `_pID = 0x22`, `_flags = 0x50`, `_mID = 0x6d73`, `_serial`), `.text 0x0`, `MEMORY { rom org=0x0 l=64K; ram org=0xdeaddead }`, `ENTRY(_rom_start)`. These are loaded by Emu68 via the virtual Zorro III board (rule in AGENTS.md "virtual Zorro III board"). Emu68's `src/boards/brcm-sdhc.device.h` is that binary; `src/boards/mailbox.resource.h`, `devicetree.resource.h`, `gic400.library.h`, `unicam.resource.h`, `68040.library.h`, `powerpc.library.h`, `cma.resource.h`, `brcm-emmc.device.h` likewise. Source for the list: `src/boards/`.
   - Caution: AGENTS.md rule 3 allows the "virtual Zorro III board used to inject boot-time drivers". A BoingTooth device in this model is consistent with the rules, but it is an "Ask first"-category item only if it touches the boot path (`src/boards/*`, boot path, memory map). Check with the maintainer before adding a board entry (UNVERIFIED against CONTRIBUTING.md; not read).
2. **Plain DEVS: file** (what the user has in mind). `Emu68-tools-old/Install:56-70`: `(copyfiles (dest "DEVS:Firmware") ...)` and `(dest "Devs:Networks") (choices "Emu68-WiFi/Devs/Networks/wifipi.device")`. So a standalone `.device` is placed in `DEVS:Networks/` or `DEVS:` by the installer. The Emu68-tools-old installer is an Amiga `Installer` script (`Install` file).

### 5.3 Pure-68k rule reminders (AGENTS.md)

- No ARM code, no new MOVEC, no EL2, no mailbox-based trap/magic addresses. Use only `OpenResource("devicetree.resource")`, `mailbox.resource`, `gic400.library`, `timer.device`, and direct PL011/GPIO MMIO. These are real Pi hardware, consistent with rules 4 and 5.
- Pure 68k driver; drivers in `Emu68-tools` are welcome (AGENTS.md "Welcome without asking": "Pure 68k drivers for Raspberry Pi hardware").
- Mention AI use and test on hardware in the PR (AGENTS.md "Requirements for AI-assisted contributions").

---

## 6. Existing serial/UART 68k drivers

- **None found for PL011 or the AUX mini-UART** in `michalsc/Emu68-tools`, `Emu68-tools-old`, `i2c.library`, `mailbox.resource`, `devicetree.resource`, `unicam.resource`, `gic400.library`, `WiFiPi.device`, `VideoCore.card`, `SetClockI2C`, `EmuControl`. A GitHub code search for `PL011` under `michalsc` returned only Emu68 headers and AROS-old; nothing in a 68k driver. A search for `GPFSEL` under `michalsc` returned `i2c.library`, `unicam.resource`, `Emu68-tools-old/i2c.library` and `WiFiPi.device` only (`gh search code`, 2026-12-08).
- Closest templates in repo:
  - `sub/i2c.library/` (only repo with GPIO alt-function helpers + BCM register struct + `peripheral base from /soc ranges`): `src/gpio.c`, `include/common/bcm_gpio.h`, `src/bcm_peripheral.h`, `src/main.c:156-184`.
  - `Emu68-tools-old/sdcard.device/` (`brcm-sdhc.device`): full device skeleton (`src/init.c`, `src/beginio.c`, `src/abortio.c`, `src/unit_task.c`, `src/open.c`, `src/close.c`, `src/expunge.c`, `src/extfunc.c`), polled timer delay, mailbox GPIO/clock usage, `devicetree` lookups, `CacheClear` usage. Good device template for BoingTooth's `.device` structure.
  - `sub/WiFiPi.device/` (`src/device.c`, `src/packet.c`, `src/sdio.c`): a newer 68k device with `timer.device` requests and polled timer delays; good for a device that does async I/O with a task.
  - `sub/VideoCore.card/src/vblank.c`: best example of `gic400.library` IRQ registration (`AddIntServerEx`), IRQ number from devicetree.
  - `Emu68-tools-old/emmc.device/` and `sdcard.device/src/emmc.c` for waiting-on-hardware loops with `delay()`.
- Emu68 itself has a PL011 driver for its own debug output on non-PiStorm builds (`src/raspi/support_rpi.c:507-550`, `putByte` at `:113-126`). That is a reference for PL011 init sequence (disable, flush, baud via `get_clock_rate(2)`, LCRH 8N1+FIFO, enable TX/RX), but it is ARM code (AArch64 build) and must not be copied verbatim. It is only a register-sequence reference.

Suggested PL011 init sequence (from `support_rpi.c:517-543`, translated to 68k):

1. `CR = 0` (disable UART).
2. Select ALT3 on GPIO 30-33 in GPFSEL3 (read-modify-write, bits 0-11 for pins 30-33; see 4.4 for the corrected encoding).
3. Clear pending interrupts: `ICR = PL011_ICR_FLAGS` (`support_rpi.c:537`; flags defined at `:460`).
4. Baud: `IBRD = ((clk*4)/baud) >> 6`, `FBRD = ((clk*4)/baud) & 0x3F` (`support_rpi.c:464-466`, clock from `MB_GetClockRate(2)`, `:515`).
5. `LCRH = WLEN8 | FEN` (`:542`).
6. `CR = UARTEN | TXE | RXE` (`:543`).
7. Poll FR for TXFF / RXFE (`include/support_rpi.h:38-46` shows the FR bit names).

Caveats: the PL011 clock depends on the VC clock (mailbox clock ID 2), so the mailbox must be up first. Step 2 must not run on PiStorm if the GPIO 30-33 pins are needed elsewhere (UNVERIFIED pinout).

---

## 7. Open points / UNVERIFIED list

1. PiStorm pinout for GPIO 30-33 (is any of them wired to PiStorm logic?). Not in repo.
2. The exact Pi4 UART0 interrupt number (I believe SPI 121 → GIC ID 153, UNVERIFIED). Read from devicetree at runtime.
3. Whether the Pi3 has any peripheral IRQ path to 68k (repo shows none).
4. Whether the 68k JIT treats `0xF2xxxxxx` with cached attributes in a way that breaks MMIO ordering. Only inference from `start.c:117-120`; no device-memory mapping found. Recommend `nop` barriers and polling status registers.
5. Whether the new Emu68-tools repo uses the same Bebbo toolchain file as the old one (the CI image name is the same; the `toolchain.cmake` file was read only from the old repo).
6. Whether `gic400.library` is present on all Pi4 boots (it is in `src/boards/gic400.library.h` per the board list; not checked at runtime).
7. BCM2711 pull registers (GPIO_PUP_PDN_CNTRL_REGn) vs legacy GPPUD: the repo declares both but writes neither on Pi4 for UART pins.
8. Whether `EmuControl`/`WiFiPi`/`brcm-sdhc` on Pi4 use the same PeripheralBase 0xF2000000 (they do: `sdcard.device` and `i2c.library` fall back to it; `packet.c:2500` uses it directly).
9. The `bcm_gpio.h` AF3 error (4.4) and the Pi4-specific pull issue (4.4) should be checked against the BCM2711 datasheet before use.

## 8. Files read (for reproducibility)

Emu68 (local): `AGENTS.md`, `src/pistorm/ps_protocol.c`, `src/pistorm/ps_protocol.h`, `src/pistorm/ps_classic_protocol.c`, `src/pistorm/cpld.c`, `src/raspi/support_rpi.c`, `include/support_rpi.h`, `src/ExecutionLoop.c`, `src/aarch64/start.c`, `src/aarch64/mmu.c`, `src/aarch64/intc.c`, `src/aarch64/vectors.c`, `include/A64.h`, `CMakeLists.txt`, `src/overlays/pistorm.dts`, `src/boards/*.h` (listing).

Emu68-tools (GitHub): `CMakeLists.txt`, `.gitmodules`, `.github/workflows/cmake.yml`, `README.md`, `Install.info`; submodules `devicetree.resource`, `mailbox.resource`, `unicam.resource`, `i2c.library`, `gic400.library`, `WiFiPi.device`, `VideoCore.card`, `SetClockI2C`, `EmuControl`; old repo `Emu68-tools-old` (`cmake/toolchain.cmake`, `sdcard.device/{CMakeLists.txt,ldscript.lds,src/init.c,src/emmc.c,src/sdhost.c,src/mbox.c}`, `68040.library/src/cache*.c`, `common/include/common/bcm_gpio.h`, `common/src/bcm_mbox.c`, `Install`).

No file under aga-storm or RGB2RTG was read.
