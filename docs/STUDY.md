# BoingTooth — feasibility study

Date: 2026-12-08. Status: study and decisions done (phase F1); no code yet.
Full research notes with sources are in [research/](research/):
[hardware.md](research/hardware.md) (the Pi's Bluetooth chip),
[emu68.md](research/emu68.md) (peripheral access from 68k under Emu68),
[host-stack.md](research/host-stack.md) (Bluetooth host stacks and AmigaOS integration).
Anything marked UNVERIFIED there must be checked before code relies on it.

## 1. Goal

Bluetooth for classic Amigas with PiStorm + Emu68, using the Bluetooth controller already on the
Raspberry Pi (BCM43xx). Bluetooth keyboards, mice and gamepads (classic and BLE), Bluetooth serial,
and audio to Bluetooth headphones with their microphone.

Standalone project: it does not depend on aga-storm or RGB2RTG and uses none of their code.

## 2. Decisions (phase F1)

| # | Topic | Decision |
|---|---|---|
| D1 | Features | All of them, written together: classic HID (keyboards, mice, gamepads), BLE HID, Bluetooth serial (RFCOMM/SPP), audio to headphones (A2DP source + SBC, AVRCP), headset microphone (HFP + SCO). Not included: Amiga as a Bluetooth speaker (A2DP sink). |
| D2 | License | BoingTooth's own code: **MPL-2.0** (as Emu68). It links BTstack (D15), whose license allows only non-commercial use, so the **distributed package is for non-commercial use only** (no bundling in sold kits or SD images unless BlueKitchen grants a license). Replaces the earlier GPL-2.0-or-later choice. |
| D3 | Minimum OS | AmigaOS 3.1 (Kickstart 40) |
| D4 | Preferences GUI | GadTools |
| D5 | Gamepads | Both: optional `lowlevel.library` `ReadJoyPort` patch, enabled in the preferences, plus BoingTooth's own API for pads with more buttons and analog axes |
| D6 | Gamepad type under ReadJoyPort | CD32 pad (7 buttons + directions) |
| D7 | Chip firmware | Shipped in the package. **EULA checked (2026-12-09):** the Cypress Wireless Connectivity Devices Driver EULA allows reproducing and distributing the `.hcd` files in object code form solely for use with Cypress chips, which is our case. Files unmodified in `firmware/` with `LICENSE.cypress`, source and hashes in `firmware/README.md`. |
| D8 | Startup | A command line added to `S:User-Startup` by the installer |
| D9 | Reboot key combination | **Ctrl + Alt + Del** on a Bluetooth keyboard reboots the Amiga (`ColdReboot()`), like Ctrl-Amiga-Amiga. (Replaces the earlier Ctrl + left GUI + right GUI.) |
| D10 | Testing | Only on the Pi 3A+; no PC test harness |
| D11 | Language | Everything in English: code, comments, documentation |
| D12 | File names | `boingtooth.device`, `boingtooth.audio` (AHI), `btserial.device`, `C:BoingTooth`, preferences `BoingTooth` |
| D13 | Emu68-tools | The project is written to be proposed to Emu68-tools: its toolchain, CMake layout and style; the PR states AI use and the hardware it was tested on. Acceptance of a non-commercial component (BTstack) is the maintainer's call. |
| D14 | Simultaneous devices | Up to 7 (the Bluetooth classic limit for one master) |
| D16 | UART interrupts | Interrupts on **both** Pi 3 and Pi 4: the driver detects the SoC and uses the matching controller — the BCM2835-family legacy ARM interrupt controller on Pi 3 / Zero 2 W (BCM2837), the GIC-400 through `gic400.library` on Pi 4 / CM4 (BCM2711). Polling stays as the fallback if the interrupt path fails its self-test. |
| D17 | BTstack fixes | Bugs in the pinned BTstack that block BoingTooth are fixed with `.patch` files in `patches/btstack/`, applied by the build to **copies** of the affected files in the build tree; the submodule itself is never changed. First patch: the big-endian `offset` bug in `src/classic/avdtp_acceptor.c`. |
| D18 | AHI SDK | The AHI driver is built against the AHI SDK headers installed by Bebbo's toolchain (to be confirmed); CI installs them the same way. |
| D19 | File exchange (second cycle) | OBEX file exchange, Object Push only (receive and send, GOEP 1.1 over RFCOMM; FTP studied but deferred, X14) in a new program `C:BTObex`; P5 gains the OPP server channel; weak openers (`BTOPF_WEAK`) in the device. Decisions X0–X14 and design in [STUDY-FILES.md](STUDY-FILES.md); approved 2026-12-10. |
| D15 | Host stack | **BTstack** (BlueKitchen), not a stack written from scratch. Git submodule `third_party/btstack`, pinned to commit `808474196` (v1.8.3+42). BTstack files are never modified; everything Amiga-specific is in our port layer. |

## 3. Compliance with Emu68's rules

Reference: `AGENTS.md` in the Emu68 repository.

| Rule | How BoingTooth complies |
|---|---|
| 1. Final instruction set, no control channel | No new instructions, no `MOVEC`, no magic addresses. Plain 68k code. |
| 2. No native code | Not one line of ARM code. Everything runs as 68k. |
| 3. No hardware emulation | It emulates nothing of the Amiga; it adds a real Pi peripheral. |
| 4. No ARM-side virtual devices | The Bluetooth chip is real hardware; Emu68 implements nothing. |
| 5. Pure 68k drivers | That is exactly what it is: AmigaOS drivers talking to the PL011, GPIO and DMA. |
| 6–7. EL2 and cores reserved | Touches neither EL2 nor core assignment. |

The drivers install from disk (`DEVS:`), not inside the Emu68 ROM: adding them to `src/boards/`
would touch the boot path, which needs the maintainer's approval first.

Besides the UART, GPIO and DMA registers, BoingTooth uses only existing Emu68-tools components:
`mailbox.resource` (chip power and clocks, the use rule 2 foresees), `devicetree.resource` and,
on Pi 4, `gic400.library` for interrupts.

## 4. Hardware

### 4.1 Boards and chips

| Board | BT chip | Firmware (.hcd) | Notes |
|---|---|---|---|
| Pi Zero 2 W | BCM43430B0 | `BCM43430B0.hcd` | verified |
| Pi 3B | BCM43430 family | probably `BCM43430A1.hcd` | to verify |
| Pi 3A+ | CYW43455 (= BCM4345C0) | `BCM4345C0.hcd` | from the mainline device tree; **test board** |
| Pi 3B+ | BCM4345C0 | `BCM4345C0.hcd` | verified |
| Pi 4B | BCM4345C0 | `BCM4345C0.hcd` | very likely |
| CM4 wireless | as Pi 4 | as Pi 4 | CM4 without wireless has no Bluetooth |

The firmware is chosen at run time: after `HCI_Reset`, `HCI_Read_Local_Version` returns the LMP
subversion that identifies the chip (0x2209 = 43430A1, 0x410C = 43430B0, 0x6119 = 4345C0).
Files go in `DEVS:Firmware/BoingTooth/`.

### 4.2 Wiring

- **UART:** the chip is on GPIO 30–33, internal to the board, not on the header PiStorm uses.
  - GPIO 30 = CTS, 31 = RTS, 32 = TXD, 33 = RXD, function ALT3 → **PL011 UART0** (0xF2201000 in Emu68's map).
  - Alternative: the mini UART on ALT5, but its FIFO is only 8 bytes deep. Not used.
- **The UART is free:** in PiStorm builds Emu68 never writes the PL011, GPFSEL3, GPIO 30–33 or the
  mini UART. Its debug log is bit-banged on GPIO 5/27.
- **Power (BT_REG_ON):** on the 3B+ (Raspberry Pi device tree), 4B and CM4 it is pin 0 of the
  VideoCore firmware GPIO expander, driven through the mailbox: `MB_SetGPIOState(128 + 0, 1)`.
  Pin 1 is WL_ON (Wi-Fi).
  **Pi 3A+:** the mainline device tree (`bcm2837-rpi-3-a-plus.dts`) says BT_REG_ON and WL_REG_ON
  share **one** expander line, `BT_WL_ON` (pin 1). Therefore:
  - the pin is never hard-coded: it is read from `shutdown-gpios` of the `bluetooth` node in the
    device tree the firmware passes (`devicetree.resource`), with a per-model table as fallback;
  - where the line is shared, BoingTooth never switches it off; if it is already high (because
    `WiFiPi.device` powered the Wi-Fi), it leaves it alone. Switching it off would reset the Wi-Fi.
  - Zero 2 W and 3B: mechanism to verify.
- **32.768 kHz LPO clock:** the device trees put it on GPIO 43, function GPCLK2. To verify whether the
  firmware already enables it; if not, BoingTooth programs GPCLK2.
- **UART clock:** read with `MB_GetClockRate(2)`. With the default 3 MHz the PL011 cannot reach
  3 Mbaud; BoingTooth raises the clock through the mailbox when it needs more than 921600 baud.

### 4.3 Initialisation sequence (from Linux `btbcm.c` / `hci_bcm.c`)

1. GPFSEL3: GPIO 30–33 to ALT3. Pulls with `GPIO_PUP_PDN_CNTRL_REG` on Pi 4, `GPPUD` on Pi 3.
2. PL011: disable, 115200 8N1, FIFO and hardware RTS/CTS on, enable.
3. BT power line high through the mailbox, wait 100–120 ms.
4. `HCI_Reset`, wait 100 ms; `HCI_Read_Local_Version` to choose the `.hcd`.
5. `0xFC2E` Download_Minidriver, wait 50 ms; send every command in the `.hcd`; wait 250 ms.
6. `HCI_Reset` and `HCI_Read_Local_Version` again (now with the firmware loaded).
7. `0xFC18` to raise the baud rate, then the same rate on the PL011.
8. BD_ADDR: if the chip reports an invalid address (e.g. `AA:AA:AA:AA:AA:AA`), set one with `0xFC01`,
   derived from the board MAC (mailbox tag `0x00010003`). The 3A+ has no Ethernet: if that tag gives
   nothing usable, derive it from the board serial (tag `0x00010004`).
9. `0xFC1C` (Write_SCO_PCM_Int_Param) to route SCO audio over the UART instead of the PCM pins
   (needed for the headset microphone).

### 4.4 Interrupts, polling and DMA

- **Pi 4 / CM4:** `gic400.library` hooks a GIC interrupt to an Exec server (`AddIntServerEx`, as
  `VideoCore.card` does for VBlank). The UART0 IRQ number comes from the device tree.
- **Pi 3 / Zero 2 W:** the BCM2837 legacy ARM interrupt controller (the path upstream
  `VideoCore.card` uses on Pi 3) delivers the UART interrupt (D16). Polling, as `brcm-sdhc.device`
  and `WiFiPi.device` do, is the fallback if that path fails its self-test.
- With hardware RTS/CTS, polling loses no data: if we don't read, the chip stops. The PL011 FIFO is
  32 bytes; a task reading every 1–2 ms is plenty for HID.
- **DMA:** every model has the SoC DMA controller (the 3A+'s BCM2837 has the BCM2835's):
  - 16 channels at bus 0x7E007000 (CPU: peripheral base + 0x7000); 0–6 full, 7–14 "lite" (enough for the UART);
  - PL011 DMA requests: **DREQ 12 = TX**, **DREQ 14 = RX**, enabled in the PL011 `DMACR` register;
  - channels the firmware leaves free: `brcm,dma-channel-mask = 0x7f35` in the device tree
    (channels 0, 2, 4, 5, 8–14), read at run time from the `dma` node;
  - Emu68 does not use DMA (no reference in its source);
  - addresses: DMA sees bus addresses. Emu68-tools precedent: `unicam.resource` gives the VideoCore
    `0xC0000000 | address` for 68k buffers (verified on Pi 3; Pi 4 to verify). Buffers are flushed
    from the cache before the transfer (`CachePreDMA`, as `mailbox.resource` does);
  - risk: Linux on the Pi does not use DMA for UART0 (no `dmas` on the node), so the path is little
    tested.
- **Order of preference in the driver:** DMA for bulk traffic (audio), interrupts if
  `gic400.library` is present, polling always available as the fallback. All three are in the code
  from the start; the test on the hardware decides which runs.

## 5. Bluetooth host stack

**No Bluetooth stack exists for AmigaOS 3.x**, so one is ported. **Decision (D15): BTstack**
(`third_party/btstack`, pinned). NimBLE (BLE only), Zephyr (Classic experimental, kernel-bound) and
BlueZ (Linux-bound) were rejected; a stack written from scratch was the first plan and was dropped
because BTstack already has every layer BoingTooth needs. The price is the license (D2).

What BTstack provides (all used, all compiled in from the start):

| Need | BTstack module |
|---|---|
| H4 transport, HCI, Broadcom bring-up and `.hcd` download | `hci_transport_h4`, `hci`, `chipset/bcm` |
| GAP classic and LE, L2CAP, SDP client/server | `gap`, `l2cap`, `sdp_client`, `sdp_server` |
| Pairing: SSP, legacy PIN, LE SMP | `hci` (SSP), `sm` |
| Classic HID host, BLE HID host (HOGP), report descriptor parser | `hid_host`, `hids_host`, `btstack_hid_parser` |
| RFCOMM, SPP | `rfcomm`, `spp_server`, `sdp_client_rfcomm` |
| A2DP source, AVDTP, SBC encoder | `a2dp_source`, `avdtp_*`, `btstack_sbc_encoder_bluedroid` |
| AVRCP target | `avrcp`, `avrcp_target` |
| HFP Audio Gateway, mSBC, CVSD with packet-loss concealment | `hfp_ag`, `hfp_msbc`, `btstack_cvsd_plc`, `btstack_sbc_plc` |
| Link-key and LE bonding storage | `btstack_tlv` (+ our file back end) |
| HCI packet log | `hci_dump` (+ our btsnoop file back end) |

Portability notes (checked in the source): multi-byte fields are read and written byte by byte
(`little_endian_read_16` etc.), no packed structs, a single-threaded run loop — consistent with the
big-endian 68k and with BoingTooth's single BT task. Still to audit during the port: `int` size
assumptions, stack usage, memory pool sizes (`btstack_config.h`).

What BoingTooth writes (the **port layer** and the Amiga side):

- **Run loop** on Exec signals (the BT task), with timers from `timer.device`.
- **UART driver** implementing BTstack's block UART interface (`btstack_uart_block` /
  `hal_uart_dma` shape) on top of the Pi hardware layer: DMA, interrupts or polling.
- **Time, TLV storage** (files in `ENVARC:BoingTooth/`), **firmware loading** through AmigaDOS,
  **hci_dump** to a btsnoop file, `btstack_config.h`.
- **SCO transport** for the headset microphone if SCO runs over HCI.
- Everything AmigaOS: `boingtooth.device` and its API, input injection, `ReadJoyPort` patch,
  `btserial.device`, `boingtooth.audio` (AHI), preferences, `C:BoingTooth`, installer.

Rule: **BTstack files are never modified.** Anything that does not fit is solved in the port layer;
if a BTstack bug blocks us, the fix is reported upstream and the submodule pin is moved.

## 6. AmigaOS integration

- **`boingtooth.device`:** owns the UART and the chip, contains the stack, runs its own task.
- **Keyboard and mouse:** `IECLASS_RAWKEY` / `IECLASS_RAWMOUSE` events sent to `input.device` with
  `IND_WRITEEVENT`, from a task (never from an interrupt). A hand-written table maps HID usages to
  Amiga raw keys. Mouse wheel and extra buttons follow the NewMouse convention.
  Ctrl + Alt + Del calls `ColdReboot()` (D9).
- **Gamepads:** optional patch of `lowlevel.library` `ReadJoyPort` presenting a CD32 pad (D5, D6); it
  must not break the native joystick ports. Plus BoingTooth's own API for all buttons and axes.
- **Serial:** `btserial.device`, compatible with `serial.device`, on top of RFCOMM/SPP.
- **Audio:** `boingtooth.audio` AHI driver in `DEVS:AHI/`: playback to headphones (A2DP, 44.1/48 kHz
  stereo) and recording from the headset microphone (HFP, 8/16 kHz mono).
- **Preferences:** a GadTools program to search, pair, forget and configure devices. Link keys are
  stored in `ENVARC:BoingTooth/`.
- **Command:** `C:BoingTooth` starts the driver from `S:User-Startup` (D8) and prints diagnostics
  (`BoingTooth INFO`: Pi model, chip, firmware version, pins, baud, transport in use).

### Limits to state to users

- **Games and demos that hit the hardware directly** (most of them, WHDLoad included) read joystick
  and keyboard from the Amiga's registers, not from the OS. Bluetooth keyboards and pads do not work
  there; making them work would mean emulating those registers, which rule 3 forbids. They work with
  Workbench and OS-friendly programs, and pads with games that use `lowlevel.library`.
- **Audio:** only programs that play through AHI. Paula audio cannot be captured (rule 3).
- **A2DP latency:** 150–250 ms. Fine for music, not for games.
- **Headset microphone:** telephone quality (8–16 kHz); while it is in use the headphones leave
  A2DP for HFP, so playback quality drops too.
- **Startup:** Bluetooth devices work once `S:User-Startup` has run: not in the early startup menu.
- **Wi-Fi and Bluetooth** share the chip: with `WiFiPi.device` active, audio streaming may stutter.

## 7. Development method and phases

### Rule

BoingTooth is **not** developed feature by feature. Everything is designed first; every file, when
it is written, is already in its final form with all planned features. A file that exists is changed
only to fix bugs found in testing, never to add a feature of a later phase.

Consequences:

- All decisions are closed before the first code file is written (done: §2).
- Hardware unknowns (power pin, LPO clock, DMA on the UART, interrupts) are not resolved by waiting
  for a test: the code handles every case from the start. The test decides which branch runs; it
  never forces a rewrite.
- Interfaces between modules (headers, structures, device commands) are written first and complete:
  they are the contract that lets each file be written once.
- No stubs, no "TODO: later phase", no temporary files.

### Phases

| # | Phase | Output | Done when |
|---|---|---|---|
| F1 | Decisions | §2 of this study | every open point has an answer — **done** |
| F2 | Full design | `docs/DESIGN.md`: architecture, list of **every** file with its job and dependencies, device APIs, data formats, error handling | every file to write is described and no function is left without a file |
| F3 | Interfaces | every header (`include/`), final | they compile together without errors |
| F4 | Implementation | every `.c` file, written in dependency order, each complete | everything compiles |
| F5 | Testing on the Pi 3A+ | fixes for the bugs found, nothing else | the tests below pass |
| F6 | Release | installer, README listing tested and untested models, Emu68-tools proposal | package ready |

F5 tests (checks, not development steps; ordered by dependency):

1. Chip power-up and reply to `HCI_Reset`.
2. Firmware load and correct version.
3. DMA on the UART: works, or the driver falls back to interrupts/polling.
4. Device search.
5. Classic keyboard and mouse, pairing, reconnection after reboot, Ctrl-Alt-Del reboot.
6. Gamepads through `ReadJoyPort` and through the BoingTooth API.
7. BLE devices.
8. Bluetooth serial.
9. Audio to headphones through AHI, AVRCP buttons.
10. Headset microphone through AHI.
11. Everything at once, including with `WiFiPi.device` active.

Tests 1–3 carry the risk: if one fails because of a hardware limit rather than a code bug, the design
is reviewed before going on.

## 8. All models, one test board

Goal: one set of drivers that works on every Pi with Bluetooth used with PiStorm (Zero 2 W, 3B,
3A+, 3B+, 4B, CM4 wireless). The only test board is a **Pi 3A+**.

Design rules so the code is not tied to the 3A+:

1. **Nothing hard-coded:** peripheral base, UART node, power pin, DMA channels and IRQ number come
   from the device tree. Fallback values live in one per-model table in one file.
2. **The chip identifies itself:** `HCI_Read_Local_Version` after reset picks the `.hcd`. The chip is
   never inferred from the Pi model.
3. **Interrupt method by SoC (D16):** BCM2837 (Pi 3, Zero 2 W) → legacy ARM interrupt controller;
   BCM2711 (Pi 4, CM4) → GIC-400 via `gic400.library`. Polling is always available as the fallback,
   so everything must also work without interrupts.
4. **Pi 3 / Pi 4 differences in one place:** GPIO pulls (`GPPUD` vs `GPIO_PUP_PDN_CNTRL_REGn`), UART
   clock and DMA addressing, behind a small set of functions.
5. **Diagnostics:** `BoingTooth INFO` gives testers on other models what a useful report needs.

| Model | Expected status |
|---|---|
| Pi 3A+ | tested by us |
| Pi 3B+ | same chip and SoC: low risk (only the power pin differs) |
| Pi 3B, Zero 2 W | different chip (43430 family): medium risk, testers needed |
| Pi 4B, CM4 | different SoC (BCM2711): medium risk, testers needed |

Untested models are listed as "untested" in the README until someone confirms them.

For audio the 3A+ is the hardest case (slowest board; its interrupt path is the less-trodden
legacy controller), so DMA is the preferred path there. If it works there, it works everywhere.

## 9. To check on the hardware (F5 tests; the code already handles every case)

1. Does mailbox tag `0x00038041` with pin 128 (+ the device-tree pin) really power Bluetooth? The
   firmware wiki calls it "onboard LED"; Linux's `gpio-raspberrypi-exp` uses it for the expander.
2. Is the LPO clock on GPIO 43 / GPCLK2 already running after the firmware boots?
3. Does PiStorm use GPIO 30–33 in any way? (They are internal to the board, so it should not; no
   schematic available.)
4. Is peripheral access through Emu68's cached mapping reliable for the UART? (It works for SDHC and
   Wi-Fi; to be safe: poll status flags and avoid combined accesses.)
5. On the 3A+: which expander pin powers the chip with the device tree the firmware really passes to
   Emu68 (0 or 1), and whether it is shared with Wi-Fi. On Zero 2 W and 3B: how it is powered and
   which `.hcd` it uses.
6. Coexistence with `WiFiPi.device` (same combo chip; separate or shared power depending on the
   model): Wi-Fi and Bluetooth together, and what happens if `WiFiPi.device` re-powers the chip.
7. Whether SCO over the UART (`0xFC1C`) works on BCM4345C0 for the headset microphone.
8. **D7 firmware EULA — checked, resolved (2026-12-09):** redistribution in object code form is
   allowed for use with Cypress chips; the files ship unmodified with `LICENSE.cypress`.

## 10. Design points left for F2

Technical choices that belong in `docs/DESIGN.md`, not user decisions:

1. `boingtooth.device` API used by the preferences, `boingtooth.audio`, `btserial.device` and the
   gamepad API (commands, structures, notifications).
2. Key repeat for injected keyboard events, Caps Lock LED, GUI keys mapped to the Amiga keys.
3. Pairing UI: how the numeric comparison and passkey are shown and entered.
4. Device names, discoverability and automatic reconnection policy.
5. Error recovery: chip hang, hardware error event, reset when the power line is shared.
6. Coordination with `WiFiPi.device` over chip power and reset.
7. HCI traffic log in btsnoop format (readable by Wireshark) for debugging.
8. Build (Emu68-tools CMake + `amigadev/crosstools` CI), installer, versioning, `LICENSE` file.

## 11. Note for the Emu68-tools proposal

`i2c.library/include/common/bcm_gpio.h` defines `GPIO_AF_3 = 0b110`, the same as ALT2; ALT3 is
`0b111`. It must not be reused for the UART. On Pi 4, pulls are set with `GPIO_PUP_PDN_CNTRL_REGn`,
not `GPPUD`.
