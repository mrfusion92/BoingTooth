# BoingTooth research: Raspberry Pi built-in Bluetooth, per board

> Notes from before the code was written; kept for the sources. Where they differ from the design,
> [STUDY.md](../STUDY.md) §4, [P1](../design/P1-hardware.md) and the code decide.

Status legend: VERIFIED = read in a fetched source; DERIVED = inferred from verified facts; UNVERIFIED = not confirmed.
Note: DTS findings were extracted by a summarizing model from fetched file contents; exact text should be re-checked against the raw files before code is written.

## 0. Corrections and gaps found while researching

- Circle (rsta2/circle): the README (https://github.com/rsta2/circle) lists "Bluetooth" under "Not supported". The path lib/bt does NOT exist at https://raw.githubusercontent.com/rsta2/circle/master/lib/bt/btlibrary.cpp (404), and https://github.com/rsta2/circle/tree/master/lib/bt returned 404. So there is NO verified Circle Bluetooth reference. Do not rely on Circle as a BT reference.
- A bare-metal Pi 4 tutorial (git.telodendria.io/jordan/rpi4-osdev, part7-bluetooth) was not readable: the fetched URLs returned placeholder pages. Its existence and the "embeds BCM4345C0.hcd via linker symbols, sends over UART" description come only from a search snippet. UNVERIFIED in detail.
- No source found for SET_GPIO_STATE semantics for BT power on any board. The tag name in kernel patches is SET_GPIO_STATE (0x00038041), but the firmware wiki names the same ID "Set onboard LED status" (see section 2).

## 1. Chips and firmware files (per board)

Sources:

- Rocky Linux packaging of RPi-Distro bluez-firmware: https://git.rockylinux.org/codedude/rpi-firmware-bluez/-/raw/4af565d22461ef42f60b40a845727146e46574c7/SPECS/rpi-firmware-bluez.spec
- Upstream firmware repo: https://github.com/RPi-Distro/bluez-firmware (commit a6d4105d0989103ea6384b65940c76add1914127 per the spec)
- Linux btbcm.c chip table: https://raw.githubusercontent.com/torvalds/linux/master/drivers/bluetooth/btbcm.c
- Victron community (Pi Zero 2 W log shows BCM43430B0): https://communityarchive.victronenergy.com/questions/144249/no-wifi-on-pi-zero-2w-venus-os-v29016-and-14%EF%B9%96childToView=161065.html
- Pi Zero 2 W wireless PCN (Wi-Fi 43436P): https://pip-assets.raspberrypi.com/categories/1163-pcn/documents/RP-009258-PC-2-PCN38,%20Raspberry%20Pi%20Zero%202W%20Change%20to%20use%20the%2043436P%20wireless%20device.pdf

| Board | BT chip | HCD file (installed by RPi-Distro) | Status |
|---|---|---|---|
| Pi Zero 2 W | BT is BCM43430B0 (Wi-Fi is BCM43436P per PCN) | BCM43430B0.hcd ("Bluetooth for RPi Zero 2W") | BT chip VERIFIED via spec + Victron log; Wi-Fi/BT split: Wi-Fi 43436P VERIFIED by PCN |
| Pi 3B | BCM43438 (Wi-Fi) with BT in BCM43430 family | not listed in spec | UNVERIFIED which hcd (likely BCM43430A1.hcd, not confirmed) |
| Pi 3A+ | UNVERIFIED (not listed in spec) | not listed | UNVERIFIED |
| Pi 3B+ | BCM4345C0 family (CYW43455 per a packaging note in search, UNVERIFIED) | BCM43430A1.hcd and BCM4345C0.hcd both listed "for RPi 3B+, 4, 5" | VERIFIED that both files are listed for 3B+ |
| Pi 4B | BCM4345C0 family | BCM43430A1.hcd and BCM4345C0.hcd, "for RPi 3B+, 4, 5" | VERIFIED listing; which one a given Pi 4 uses is UNVERIFIED (Gentoo forum snippet says BCM4345C0 loads on Pi 4 — search snippet only) |
| CM4 (wireless) | same family as Pi 4 | same as Pi 4 | UNVERIFIED which hcd; CM4 Lite has no wireless (general knowledge, UNVERIFIED here) |
| Pi 400 | BCM4345C5 | BCM4345C5.hcd ("for RPi 400") | VERIFIED listing |
| Pi 5 | BCM4345C0 | symlink BCM4345C0.raspberrypi,5-model-b.hcd -> BCM4345C0.hcd | VERIFIED (not a target here) |

Chip IDs (UART HCI subversion table in btbcm.c, VERIFIED): 0x2209 BCM43430A1 (-> brcm/BCM43430A1.hcd), 0x410c BCM43430B0, 0x6119 BCM4345C0 (-> brcm/BCM4345C0.hcd), 0x6606 BCM4345C5. The hcd is chosen by the local read of the HCI version; a BCM43430B0 log entry is consistent with the Zero 2 W spec line.

Firmware name construction (btbcm.c, VERIFIED): for UART there is no postfix; names tried are brcm/<board-name><...>.hcd, then brcm/BCM<chip>.<board>.hcd, then brcm/BCM<chip>.hcd. Board name is the first root DT compatible with '/' replaced by '-'. No "-hci" suffix.

Redistribution license (VERIFIED from spec):

- Spec header: License "CYPRESS-WIRELESS-CONNECTIVITY-DEVICES-DRIVER-END-USER-LICENSE-AGREEMENT", installed from debian/copyright.
- The bluez-firmware debian/copyright (https://raw.githubusercontent.com/RPi-Distro/bluez-firmware/master/debian/copyright) was NOT the right file: it is about old BCM2033 firmware 2.16 (Broadcom 2000-2003) and says it may be distributed with the BCM-LEGAL notice. Its license text for the 43430/4345 blobs is UNVERIFIED. Action: read the Cypress EULA text shipped with the firmware package before redistributing a blob in BoingTooth; do not assume GPL/free redistribution.

## 2. BT power and 32 kHz LPO

Sources:

- Raspberry Pi 3B+ DTS (bcm2710-rpi-3-b-plus.dts): https://raw.githubusercontent.com/raspberrypi/linux/rpi-6.1.y/arch/arm/boot/dts/bcm2710-rpi-3-b-plus.dts
- Raspberry Pi 4B DTS: https://raw.githubusercontent.com/raspberrypi/linux/rpi-6.1.y/arch/arm/boot/dts/bcm2711-rpi-4-b.dts
- CM4 DTSI: https://raw.githubusercontent.com/raspberrypi/linux/rpi-6.1.y/arch/arm/boot/dts/bcm2711-rpi-cm4.dtsi
- Firmware mailbox wiki: https://github.com/raspberrypi/firmware/wiki/Mailbox-property-interface
- Linux gpio-raspberrypi-exp mailbox patch discussion: https://lore.kernel.org/linux-gpio/270296838.55631.1516387948370@email.1und1.de/T/
- btbcm/hci_bcm power logic: https://raw.githubusercontent.com/torvalds/linux/master/drivers/bluetooth/hci_bcm.c

Findings:

- VERIFIED (DTS, 3B+, 4B, CM4): the BT shutdown (BT_REG_ON) is NOT a SoC GPIO. It is firmware expander pin 0, named BT_ON: `shutdown-gpios = <&expgpio 0 GPIO_ACTIVE_HIGH>;` on the `&bt` node. expgpio is `compatible = "raspberrypi,firmware-gpio"` under &firmware, i.e. it is reached through the VideoCore mailbox, not MMIO.
- VERIFIED: WL_ON is expander pin 1 (reset-gpios of wifi_pwrseq on 4B).
- VERIFIED (3B+ DTS): expander line 0 = BT_ON, line 1 = WL_ON, line 2 = PWR_LED_R, line 3 = LAN_RUN, line 5 = CAM_GPIO0, line 6 = CAM_GPIO1 (line 7 on 4B is different; the 4B file lists 7 as pwr_led).
- VERIFIED: mailbox tag ID 0x00038041 (set) and 0x00030041 (get) exist in kernel patches as RPI_FIRMWARE_SET_GPIO_STATE / GET_GPIO_STATE, used by gpio-raspberrypi-exp to set expander pins (lore.kernel.org thread above). Pin numbering: expander pins are offset (EDK2 uses +128 for expander pins; UNVERIFIED for Linux).
- CONFLICT: the firmware mailbox wiki (fetched) lists 0x00038041 as "Set onboard LED status" (pin 42 = status LED, 130 = power LED), and 0x00030041 as "Get onboard LED status". The wiki did not show a SET_GPIO_STATE entry. So the tag semantics for expander pin 0 must be confirmed by experiment (or by reading the kernel gpio-raspberrypi-exp driver source), e.g. try set on pin 128 (expander base offset) and read back. UNVERIFIED.
- VERIFIED: Linux hci_bcm.c power sequence (bcm_gpio_set_power): enable vbat/vddio if present; set LPO clock 32768 Hz; enable LPO then TXCO; drive shutdown high; drive device-wakeup high; usleep_range(100000,120000). Power-off reverses it. On Pi the shutdown line is the expander pin, so the firmware call is the "shutdown" action.
- DERIVED: the 32 kHz LPO clock is supplied by GPIO 43 in GPCLK2 mode (alt0), per the `bt_pins` node (`brcm,pins = <43>; brcm,function = <4>` = ALT0 GPCLK2) in the 3B+ and 4B DTS. So the LPO is the Pi's own GPCLK2 at 32.768 kHz, not the expander. The 32.768 kHz frequency itself is the LPO requirement from hci_bcm; the GPCLK2 divider setup is UNVERIFIED (not in fetched sources; the Pi GPCLK register setup must be done from BCM2837/2711 datasheet, not yet read).
- UNVERIFIED: who sets GPCLK2 frequency on the Pi firmware side (VC firmware might own clocks; the mailbox clock tags include SET_CLOCK_RATE 0x00038002 but GPCLK2 is not confirmed as a mailbox clock id).

## 3. UART wiring

Sources: same DTS files as section 2 (3B+ / 4B / CM4 DTSI), plus firmware mailbox wiki.

- VERIFIED (4B DTS, and CM4 DTSI): on Pi 4 and CM4 the BT module is on PL011 `uart0` with CTS/RTS: `uart0_ctsrts_gpio30` (GPIO 30 CTS, 31 RTS) and `uart0_gpio32` (GPIO 32 TXD, 33 RXD), `uart-has-rtscts;`, comment "uart0 communicates with the BT module". Pin functions: GPIO 30-33 = ALT3 (function 7 in brcm,function encoding; BCM2835_FSEL_ALT3) for PL011 UART0.
- VERIFIED (3B+ DTS): `uart0_pins` = GPIO 32,33 alt3 (pull 0,2), `&uart0 { pinctrl-0 = <&uart0_pins &bt_pins>; }`, `bt_pins` = GPIO 43 ALT0 (GPCLK2). The 3B+ DTS also defines `uart1_bt_pins` = GPIO 32,33,30,31 ALT5 (mini UART on the BT pins), not referenced in the file. So on 3B+ the mini-UART ALT5 mapping is the alternative.
- VERIFIED: `uart1` (mini UART, aux) normally on GPIO 14/15 (uart1_gpio14), and the pin header is on uart1 with Emu68 debug stdout options elsewhere (not relevant here).
- VERIFIED: on 4B, `stdout-path = "serial1:115200n8"` with uart1 as serial1 and `8250.nr_uarts=1` in bootargs, i.e. the Pi 4 Linux console uses the aux UART and PL011 uart0 is for BT. This matches the PiStorm note that UART0 is free for BoingTooth.
- VERIFIED (general): BCM2837 peripheral base 0x3F000000; BCM2711 peripheral base 0xFE000000 (not re-verified in this session; UNVERIFIED for this research).
- Initial baud: 115200 (btbcm.c `init_speed` default, VERIFIED). Operational baud: DTS `max-speed = <921600>` on &bt (4B and 3B+ fetch), VERIFIED. For btbcm, bcm43430 device data caps max_speed = 2000000 (VERIFIED). 3 Mbaud is NOT in any verified DTS; hci_bcm switches to a 48 MHz UART clock (opcode 0xfc45, BCM_UART_CLOCK_48MHZ) before 0xfc18 when speed > 3000000 (VERIFIED from hci_bcm.c summary). So 3 Mbaud on PL011 requires a UART clock sized for it: PL011 divisor = UARTCLK / (16 * baud), with the Pi's UART clock from the mailbox clock id 2 (UART), which the firmware wiki lists with base rate 3 MHz (VERIFIED from firmware wiki snippet). 3 MHz / (16*3e6) < 1, so 3 Mbaud is NOT reachable with a 3 MHz UART clock; the clock must be raised (e.g. 48 MHz). That is a DERIVED conclusion; the firmware clock-rate setting (SET_CLOCK_RATE 0x00038002, clock id 2) must be verified on hardware.
- UNVERIFIED: exact mailbox clock ids for the 4B PL011 (may be a different clock); whether firmware leaves the UART clock at 48 MHz on Pi 4.

## 4. HCI init sequence

Sources: btbcm.c and hci_bcm.c (raw files as above).

Verified order in Linux (bcm_setup + btbcm_initialize):

1. Power on: shutdown high (expander pin 0 on Pi), wait 100-120 ms (usleep_range 100000,120000).
2. HCI_Reset (HCI_OP_RESET), then msleep(100).
3. HCI_Read_Local_Version (extract hci_rev / lmp_subver to choose the hcd).
4. Optional info reads: 0xfc79 (read verbose config), 0xfc6e (controller features), local name (only if not using autobaud).
5. If firmware not loaded yet: download patch:
   - 0xfc2e Download_Minidriver, wait 50 ms.
   - For each command in the hcd: send, then wait 250 ms after the last command (btbcm_patchram).
   (Opcodes 0xfc4c Write_RAM and 0xfc4e Launch_RAM are NOT in the fetched btbcm.c excerpt; they are the usual Broadcom hcd "write RAM / launch" sequence used by the hcd itself. UNVERIFIED for exact per-chunk timings.)
6. Re-run btbcm_initialize with firmware loaded (btbcm_finalize -> btbcm_initialize again).
7. Set host UART to 115200; if oper speed differs: bcm_set_baudrate sends (for >3 Mbaud) 0xfc45 with 48 MHz, then 0xfc18 with target speed; host UART changed only after success.
8. Read/check BD address; set via 0xfc01 (btbcm_set_bdaddr) if needed.
9. Sleep mode 0xfc27 (bcm_setup_sleep) after IRQ setup (Linux only; optional for BoingTooth).

- Timings VERIFIED: 100 ms power-on settle; 100 ms after HCI_Reset; 50 ms after 0xfc2e; 250 ms after the patch; 100-120 ms power cycle. "Delay after launch RAM" as such is not a separate value in btbcm.c (the 250 ms after patchram covers it).
- Vendor opcodes VERIFIED in btbcm.c: 0xfc01 (set BD address), 0xfc2e (download minidriver), 0xfc18 (UART baud, from comment), 0xfc45 (48 MHz UART clock select), 0xfc27 (sleep, from hci_bcm), 0xfc6e, 0xfc79, 0xfc5a, 0xfc1c/1d (PCM).
- Not verified: 0xfc4c and 0xfc4e in source; Write_RAM chunk size; launch-RAM address (both in the hcd's own data, UNVERIFIED).

BD_ADDR:

- VERIFIED (btbcm.c): no BT MAC from firmware in Linux; BD address comes from EFI variable "BDADDR" or the controller's OTP; default invalid address (e.g. aa:aa:aa:aa:aa:aa for BCM43430A1) triggers HCI_QUIRK_INVALID_BDADDR.
- VERIFIED (firmware wiki): mailbox tag 0x00010003 GET_BOARD_MAC_ADDRESS returns the board (Ethernet/Wi-Fi base) MAC in network byte order. Whether BT uses the same MAC or an OTP value is UNVERIFIED. Board serial: tag 0x00010004.
- UNVERIFIED: the Linux btbcm OTP read path; the BD_ADDR must be unique to avoid BT conflicts, so BoingTooth can either read the OTP (chip-specific, not verified) or derive from board MAC (UNVERIFIED).

## 5. Gotchas

- VERIFIED: Pi 3B+ / 4B / CM4 BT uses the expander for shutdown; BoingTooth must call firmware mailbox (not a GPIO write) for BT_ON. The expander is not in the SoC GPIO block.
- VERIFIED: Pi 3B+ bt_pins (GPIO43 GPCLK2) is a placeholder on some DTS variants ("to keep btuart happy"), so the LPO clock setup is not visible in DTS (the actual GPCLK2 frequency is set by the driver). UNVERIFIED how the Pi configures GPCLK2 in firmware.
- VERIFIED: Pi Zero 2 W BT firmware is BCM43430B0.hcd; Linux expects brcm/BCM.hcd; Ubuntu bug report says wrong extension for the Zero 2W BT blob (https://lists.snapcraft.io/archives/foundations-bugs/2025-October/542835.html). Do not copy the wrong extension.
- VERIFIED: Zero 2 W Wi-Fi moved to 43436P (PCN). BT chip not changed by that PCN in the source (UNVERIFIED that BT stayed 43430B0 on all revisions).
- VERIFIED: Pi 4 Linux console uses aux UART (serial1 / 8250) and PL011 uart0 is BT, so UART0 is free on PiStorm builds only if Emu68 keeps its log off UART0 (per project note).
- UNVERIFIED: CM4 without wireless has no BT chip or no shutdown expander line in use.
- DERIVED: on PiStorm the Pi may boot without the expander reachable if VC firmware is not running; Emu68 runs on the VC firmware, so mailbox is available.
- Circle: no verified Bluetooth code (see section 0).

## 6. Open items to verify on hardware

1. Mailbox SET/GET_GPIO_STATE semantics and expander pin numbering (0x00038041 conflict with "onboard LED" meaning).
2. GPCLK2 setup for 32.768 kHz LPO on the Pi (register or firmware clock tag).
3. Exact hcd per board (3B, 3A+, 4B, CM4), and redistribution EULA text.
4. Mailbox clock id and rate for the BT-facing PL011 UART; whether 3 Mbaud is reachable.
5. BD_ADDR source (OTP vs board MAC).
