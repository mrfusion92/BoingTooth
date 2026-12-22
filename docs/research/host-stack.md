# BoingTooth: Bluetooth host stack research for AmigaOS 3.x (68k)

> Notes from before the code was written; kept for the sources. **Their recommendation was not
> followed:** they assume a GPL-2.0 project and suggest a stack written from scratch. The decisions in force are
> BTstack (D15) and MPL-2.0 for our code (D2), see [STUDY.md](../STUDY.md) §2 and §5.

Scope: find an existing Bluetooth host stack or a reusable base for a pure 68k AmigaOS 3.x driver that talks HCI over UART to the Raspberry Pi's BCM43xx chip. No ARM-side code. Everything above the transport must be 68k code.

Legend: VERIFIED = read in a fetched source or search snippet. UNVERIFIED = from memory or a secondary snippet, not confirmed.

---

## 0. Summary of key findings

- **BTstack is not usable in a GPL-compatible project.** Its public license is a BSD variant with a fourth clause limiting use to personal or non-commercial purposes. It is not OSI open source. Commercial use needs a paid license from BlueKitchen. The clause is also incompatible with GPL redistribution. VERIFIED (sources 2.1, 2.2).
- **No existing Bluetooth stack runs on AmigaOS 3.x or on a 68k Amiga.** AmigaOS 4 has no shipping stack (Hyperion forum, work stalled). Poseidon's public class list has no Bluetooth class. VERIFIED (sources 1.4, 1.5, 1.6).
- **Among the candidate bases, only BlueZ (GPL-2.0-or-later) is license-compatible with a GPL-2.0 project, and it is Linux-bound and too large to port.** Apache-2.0 stacks (NimBLE, Zephyr) cannot be combined into a GPLv2-only work. Their Classic support is missing or experimental. VERIFIED (sources 2.3, 2.4, 2.5, 2.6).
- **Recommendation: write a minimal host stack from scratch in 68k C (plus small asm), using the Bluetooth Core spec and HID profile spec as the reference.** Use BlueZ's HIDP/input code only as a reading reference, not as copied code, unless the project adopts GPL-2.0-or-later. Details in section 6.
- **A Bluetooth serial adapter on the classic Amiga serial port needs no Bluetooth stack on the Amiga side.** This is a real fallback path. Cloanto's Amiga Explorer KB says so (UNVERIFIED in detail, see 1.7).

---

## 1. Existing Bluetooth stacks for Amiga-like systems

### 1.1 AmigaOS 4 (Hyperion)

- A Hyperion forum thread "Any Bluetooth support?" (April 2022) says a core developer (Rigo) did some Bluetooth work years ago that "stalled due to other commitments". Another user suggested porting lwBT. No working stack is reported. VERIFIED.
  - Source: https://forum.hyperion-entertainment.com/viewtopic.php?p=55431
- A separate forum thread mentions a port offer that was not completed. The author moved on around 2005. UNVERIFIED (search snippet only).
  - Source: https://forum.hyperion-entertainment.com/viewtopic.php?p=52392
- Licence and reusability: none. Nothing released.

### 1.2 MorphOS

- Searches found no MorphOS Bluetooth stack information. UNVERIFIED that none exists. Needs a check on morphos-dev or the MorphOS developer site.

### 1.3 AROS

- Searches found no AROS Bluetooth HCI project. AROS's Poseidon-compatible HID and joystick code does handle Bluetooth HID interfaces (see section 4.2), but that depends on a Bluetooth transport that is not identified here. UNVERIFIED for the existence of any AROS Bluetooth transport.
  - Source: https://en.wikibooks.org/wiki/Aros/Developer/Docs/Libraries/LowLevel (search snippet, VERIFIED for the ReadJoyPort text)

### 1.4 Poseidon (Chris Hodges, USB stack for classic Amiga)

- Poseidon's class list (from Aminet page) covers HID (hid.class, bootkeyboard.class, bootmouse.class), serial (cdcacm.class, serialpl2303.class), hub, massstorage, printer, and rawwrap. No Bluetooth class is listed. VERIFIED.
  - Source: https://aminet.net/package/driver/other/PoseidonMain
- One search snippet says Poseidon 3.2 added a Bluetooth class and that the announcement says the stack is not included. UNVERIFIED (snippet only).
  - Source: https://os4.aminet.net/package/driver/other/PoseidonMain (search results list); see also https://amiga-news.de/en/news/AN-2005-12-00079-EN.html (UNVERIFIED content)
- Minimum hardware is disputed. An Aminet page says 68020 plus Kickstart 3.0. An older amiga-news item says OS 3.1 or higher. Either way, a 68000 machine is likely unsupported. UNVERIFIED which is correct.
  - Sources: https://os4.aminet.net/package/driver/other/PoseidonMain ; https://amiga-news.de/en/news/AN-2002-04-00065-EN.html
- Poseidon needs a USB host controller card (Highway, Subway, Algor, or compatible). It is a USB stack, not a Bluetooth stack. VERIFIED per snippet.
- Licence: Poseidon is commercial shareware with a user licence scheme (V1.28), registrations via IOSpirit. Not GPL. VERIFIED (Aminet page).
- Reusability for BoingTooth: its HID class is a possible model for a HID-level design, but it is closed source. Not reusable as code.

### 1.5 Classic 68k Amiga Bluetooth efforts

- No classic 68k AmigaOS Bluetooth stack was found.
- NetBSD/amiga (2011, port-amiga list): a patch adds Bluetooth using the btuart driver. The author noted transmission throttling was needed because the 68k is slow. This is NetBSD, not AmigaOS. VERIFIED that the mail exists; details UNVERIFIED.
  - Source: https://mail-index.netbsd.org/port-amiga/2011/06/26/msg007572.html (snippet)
- NetBSD's stack reportedly builds on the Amiga port "with almost any changes". UNVERIFIED.
  - Source: https://mail-index.netbsd.org/port-amiga/2011/06/08/msg007570.html

### 1.6 Atari and other retro bare-metal stacks

- No Atari ST Bluetooth stack was found. The ST has an MFP and serial ports, so a UART-based HCI transport (H4) is the natural route. UNVERIFIED that nobody has done it; AtariAge forums not searched.
- Academic reference: ETH Zurich thesis on a BTnode stack (Nut/OS), a small host stack with HCI, L2CAP, SDP, RFCOMM. Useful as a layering reference. Source: https://www.nebelwelt.net/files/04thesis-payerm.pdf (snippet, UNVERIFIED content).
- Pure-Rust bare-metal HCI crate exists (lib.rs bluetooth-hci) with a trait-based I/O model. Shows that HCI command/event encoding alone is small. Source: https://lib.rs/crates/bluetooth-hci (snippet)

### 1.7 Serial-port Bluetooth adapter route (important fallback)

- Cloanto's Amiga Explorer knowledge base says Bluetooth serial (RS-232) adapters are architecture-neutral and work on the Amiga serial port, with no Bluetooth software on the Amiga. Source: https://cloanto.com/kb/13-193 (snippet, UNVERIFIED in detail).
- Implication: a classic Bluetooth SPP adapter on the serial port would not need BoingTooth's HID stack, but it is not what BoingTooth is for. It is a useful comparison and a possible fallback for serial-data use cases.

---

## 2. Portable embedded host stacks

### 2.1 BTstack (BlueKitchen GmbH)

- **License: NOT open source for commercial use.** The public version is a "modified BSD" license with a fourth clause. Clause 4 limits use to "personal benefit" and excludes "any commercial purpose or for monetary gain". Commercial use requires a separate license from BlueKitchen (contact@bluekitchen-gmbh.com; price not published). VERIFIED.
  - Source: https://github.com/bluekitchen/btstack/blob/master/LICENSE (fetched)
  - Source: https://groups.google.com/g/btstack-dev/c/nLZzs7tPUhI (2012 license change; the fourth clause was added in May 2012 to target embedded systems; critics say it is not open source and would block open-source projects) VERIFIED.
- BR/EDR vs BLE: dual-mode. Manual says it supports both BR/EDR and LE. VERIFIED (search snippet).
  - Source: https://github.com/bluekitchen/btstack/blob/50f3b808a0cd402301853749b9907bb67feffa78/doc/manual/docs/protocols.md
- HID host: Classic HID example exists (HID Keyboard Classic is an example section). A user report says Classic HID needs authentication during pairing. HID host feature completeness UNVERIFIED (the protocols.md fetch returned 404 for a second URL attempt; the manual page was not fully read).
- Footprint: marketed as small, "ultra small memory footprint", suitable for 8/16-bit systems. VERIFIED marketing claim, not measured. Exact numbers UNVERIFIED.
- Endianness: unknown, UNVERIFIED. Written in C for little-endian ARM/MIPS targets mainly; big-endian 68k would need auditing of every packed-struct and byte-order use.
- OS abstraction: has a run-loop and timer abstraction (platform "run loop" port). Porting to AmigaOS would require a custom run-loop on top of Exec signals or a dedicated task. UNVERIFIED effort estimate.
- Raspberry Pi note: Raspberry Pi Ltd negotiated its own deal for the Pico SDK. This does NOT extend to other projects. VERIFIED (search snippets: hackaday, cnx-software).
- **Verdict: not usable** under GPL-2.0 or for any distributed open project.

### 2.2 NimBLE (Apache Mynewt)

- **License: Apache-2.0.** VERIFIED.
  - Source: https://github.com/apache/mynewt-nimble (fetched)
- **BR/EDR (Classic): NOT supported.** Scope is BLE only (Bluetooth 5.4 features, all four roles, up to 32 connections, LE SMP legacy and Secure Connections, Mesh). Espressif's docs say the NimBLE stack in ESP-IDF is BLE only. VERIFIED.
  - Source: https://docs.espressif.com/projects/esp-idf/en/latest/esp32s31/api-reference/bluetooth/index.html (snippet)
- HID: BLE HID over GATT (HOGP) is a possible fit, but NimBLE's GATT HOGP client is UNVERIFIED.
- Endianness: unknown. UNVERIFIED.
- Licence compatibility: Apache-2.0 is not compatible with GPL-2.0-only. Compatible with GPL-3.0 only. UNVERIFIED against the FSF compatibility list (this is standard FSF position; check before relying on it).
- **Verdict: not suitable for BR/EDR HID keyboards and mice.** Possible only for a future BLE-HOGP extension, and then only if the project uses GPL-3.0 or a compatible license.

### 2.3 Zephyr Bluetooth host

- **License: Apache-2.0.** UNVERIFIED on the exact repository files; standard for Zephyr.
- **BR/EDR:** A Classic HID Host API exists in the Zephyr 4.5.0-rc1 docs (bt_hid_host, connect, SET_REPORT, suspend, virtual cable unplug). VERIFIED that the API page exists. Maturity: the feature pages list only basic BR/EDR, GAP, L2CAP and RFCOMM; BR/EDR Classic was marked EXPERIMENTAL in 2.7.0, and the features page says conformance tests run on all layers except Classic. VERIFIED.
  - Sources: https://docs.zephyrproject.org/latest/doxygen/html/group__bt__hid__host.html ; https://docs.zephyrproject.org/latest/connectivity/bluetooth/features.html ; https://docs.zephyrproject.org/2.7.0/reference/kconfig/CONFIG_BT_BREDR.html
- Endianness: Zephyr is little-endian-first with explicit sys_get_le16 helpers; big-endian builds are possible but UNVERIFIED for Classic.
- OS abstraction: heavy (kernel, k_work, device tree). Porting to AmigaOS would mean reimplementing the Zephyr kernel subset. Effort: HIGH. UNVERIFIED estimate.
- Memory footprint: typically hundreds of KB flash for the host. UNVERIFIED.
- **Verdict: reference only.** Too large and too immature for Classic on an accelerated classic Amiga.

### 2.4 BlueZ (Linux)

- **License: GPL-2.0-or-later** for the input profile (HID) code. SPDX headers in profiles/input/*.c say GPL-2.0-or-later. The kernel HIDP module is GPL-2.0. VERIFIED from source-file headers on mirrors (not a LICENSE file).
  - Sources: https://sources.debian.org/src/bluez/5.85-3/profiles/input/manager.c ; https://sources.debian.org/src/linux/6.1.4-1/net/bluetooth/hidp/core.c
- BR/EDR: full, including HID host (input profile), SDP, RFCOMM, SSP, SMP.
- Endianness: Linux is little-endian; big-endian 68k port would need an audit of every packed struct. UNVERIFIED.
- Footprint: far too large; tied to the Linux kernel's socket and HID layers. Porting effort: VERY HIGH.
- **Verdict: best GPL-compatible reference for protocol logic (HIDP, SSP state machine, SDP records).** Read it, do not copy it blindly; any copied code makes BoingTooth GPL-2.0-or-later.

### 2.5 Circle (Raspberry Pi bare metal, rsta2)

- **License: GPL-3.0.** VERIFIED.
- Bluetooth: marked "Not supported" in Circle's features table. VERIFIED.
- Not a stack source. Circle is still a useful reference for the BCM43xx UART and bare-metal Pi setup (not verified in detail).
  - Source: https://github.com/rsta2/circle (fetched)

### 2.6 lwBT (lightweight Bluetooth, lwalkera fork)

- Described as an open-source lightweight Bluetooth protocol stack for embedded systems, originally used as a network interface for lwIP. Ported to Renesas M16C (Mulle platform), Linux and Windows. Last update around 2009 per a third-party aggregator. Scope (Classic vs BLE, HID support) UNVERIFIED.
- **License: UNVERIFIED** (not found in any result). Must check the LICENSE file before use.
- Sources: https://github.com/lwalkera/lwBT ; https://jira.reactos.org/browse/CORE-6782 (snippet)
- Suggested by the AmigaOS 4 forum as a porting target. Old C code, small footprint. Worth a direct look, mainly as a size reference.

### 2.7 Summary table

| Stack | License | BR/EDR | BLE | HID host | Usable for GPL-2.0 project | Notes |
|---|---|---|---|---|---|---|
| BTstack | BSD + non-commercial clause; commercial license paid | Yes | Yes | Classic HID example; host completeness UNVERIFIED | No | Non-commercial clause; not OSI open source |
| NimBLE | Apache-2.0 | No | Yes | BLE HOGP UNVERIFIED | No (Apache-2.0 vs GPLv2) | BLE only |
| Zephyr host | Apache-2.0 | Yes (experimental) | Yes | Classic HID Host API exists, maturity low | No (Apache-2.0 vs GPLv2) | Heavy kernel dependency |
| BlueZ | GPL-2.0-or-later (input profile) | Yes | Yes | Yes (full) | Yes (if project is GPL-2.0-or-later) | Linux-bound; reference only |
| Circle | GPL-3.0 | Not supported | No | No | N/A | Pi bare-metal reference, no BT |
| lwBT | UNVERIFIED | UNVERIFIED | UNVERIFIED | UNVERIFIED | UNVERIFIED | Old, small, possible size reference |

---

## 3. Profiles that matter for an Amiga user

### 3.1 HID host over BR/EDR (classic keyboards, mice, gamepads)

- Requirements: L2CAP PSM 0x0011 (HID Control) and PSM 0x0013 (HID Interrupt), SDP lookup of the device's HID record, HIDP report parsing using the device's HID report descriptor. Authentication is often required by devices (VERIFIED from user report in BTstack-dev snippet; device-specific behaviour UNVERIFIED).
- Spec: Bluetooth HID Profile 1.1.2. Sources: https://files.bluetooth.com/download/hid_v1-1-2 (spec download); https://www.bluetooth.com/specifications/specs/human-interface-device-profile-1-0/ (1.0 adopted). The spec PDF was not read in full.
- DualShock 4 over Bluetooth Classic: Linux kernel driver hid-playstation.c (GPL-2.0-or-later, VERIFIED from SPDX header) handles the controller. Input data is on report 0x01 by default and switches to report 0x11 (extended, with touchpad and motion) after the host sends output report 0x11 or feature report 0x02. Output report 0x11 needs a CRC32 that includes a constant 0xA2 header byte. VERIFIED per search snippets from kernel commit messages and Chromium source.
  - Sources: https://raw.githubusercontent.com/torvalds/linux/master/drivers/hid/hid-playstation.c ; https://chromium.googlesource.com/chromium/src.git/+/main/device/gamepad/dualshock4_controller.cc ; https://dsremap.readthedocs.io/en/latest/reverse.html
- 8BitDo and Wii Remote: UNVERIFIED. Wii Remote over Classic Bluetooth uses HID with a Nintendo-specific report set and a pairing sequence over the sync button. Not researched further.

### 3.2 HID over GATT (BLE keyboards, mice, Xbox controllers)

- Spec: HOGP 1.0 (HID over GATT Profile). PICS: https://files.bluetooth.com/download/hogp-ics-p8-pdf (listed, not read).
- BLE-only; needs a BLE link layer. The BCM43xx supports BLE (VERIFIED by the chip family; exact chip per Pi model UNVERIFIED).
- Xbox controllers use BLE HOGP. UNVERIFIED for detail.
- Priority: lower than BR/EDR HID for the classic Amiga user base, but a single HOGP client covers many modern controllers.

### 3.3 SPP / RFCOMM (serial)

- Requires: L2CAP, RFCOMM (multiplexer, DLC, credit flow), SDP registration for SPP (UUID 0x1101). Moderate work, about the same as HIDP. VERIFIED that RFCOMM is in Zephyr's basic BR/EDR scope (features page). Size UNVERIFIED.
- Useful for a serial.device-compatible Bluetooth link (see section 4.4).

### 3.4 Pairing and security

- BR/EDR Secure Simple Pairing (SSP): P-256 ECDH, numeric comparison, passkey entry, just works, OOB. Legacy PIN pairing (pre-2.1) needs E0/E1 and SAFER+ based key generation.
- LE Secure Connections: P-256 ECDH, AES-CMAC.
- Crypto cost: P-256 scalar multiplication in software on a 68000 is very slow (seconds to minutes; UNVERIFIED). On the BCM43xx the HCI commands "Read Local P-256 Public Key" and "LE Generate DHKey" (from Core spec HCI, UNVERIFIED from memory) can run the ECDH in the controller, so the host only does the link-key derivation (AES-CMAC, h4/h5 functions). That makes pairing affordable on the host side.
- Public key validation requirement: the peer public key must lie on the curve; if not, do not use the LTK. VERIFIED (Nordic erratum summary).
  - Source: https://docs.nordicsemi.com/r/hCs0HyxweR4p3N3S9qqzaA/xEktxSAp6v17LWrnGQSJVw
- CVE-2020-26558 (passkey impersonation): Core 5.4 recommends rejecting a peer key with the same X coordinate, and Core 6.0 makes the check mandatory. VERIFIED.
  - Source: https://www.bluetooth.com/?p=230932 (Bluetooth SIG security notice)
- Link key storage: a bonded key is stored per device address. Recommended location on AmigaOS: ENVARC:BoingTooth/ with one file per peer, plus a hash of the address. UNVERIFIED design choice, not from a source.
- Priority: SSP with numeric comparison or just works is required for most modern HID devices. Legacy PIN is needed for older mice and keyboards only.

---

## 4. AmigaOS 3.x integration points

### 4.1 Keyboard injection (input.device)

- Use IND_WRITEEVENT on input.device with an InputEvent whose ie_Class is IECLASS_RAWKEY. The event is then passed through the input handler chain. VERIFIED.
  - Source: https://wiki.amigaos.net/wiki/Input_Device ; https://discmaster.textfiles.com/... (Devices Manual, not fetched)
- Key-up is encoded by ORing IECODE_UP_PREFIX ($80) into the code byte. VERIFIED (Free Pascal inputevent binding snippet).
  - Source: https://www.freepascal.org/daily/packages/amunits/inputevent/ieclass_rawkey.html
- IND_WRITEEVENT cannot be issued from interrupt code. The BoingTooth HID path must run in a task, not in an interrupt. VERIFIED (Devices Manual snippet).
- HID usage to Amiga raw keycode mapping: HID Keyboard/Keypad usage page 0x07 must be mapped to the Amiga raw key table (the Amiga keyboard matrix codes, e.g. 0x00 = A on US layout, etc.). The table is NOT found in the search results. UNVERIFIED mapping; must be built by hand from the Amiga Hardware Manual and the HID usage tables (USB HID Usage Tables 1.4, section 10). HID usage table: https://usb.org/document-library/hid-usage-tables-15 (UNVERIFIED URL).
- Mouse: IECLASS_RAWMOUSE events with ie_X/ie_Y deltas and IECODE_LBUTTON etc. Not researched in detail; UNVERIFIED.

### 4.2 Joysticks and gamepads (lowlevel.library ReadJoyPort)

- lowlevel.library ReadJoyPort is the standard API. AROS docs say ReadJoyPort is patched for USB and Bluetooth HID interfaces through Poseidon's HID class. VERIFIED (AROS wikibooks snippet).
- Analogue axes: ReadJoyPort(unit + JP_TYPE_ANALOGUE) returns two 8-bit axis counters. Only Poseidon's HID class supports it today. VERIFIED (snippet).
- Known gap: buttons 8-12 are ignored by ReadJoyPort in AROS. VERIFIED (snippet).
- Options for feeding BoingTooth gamepads into ReadJoyPort without patching the system:
  1. Patch the lowlevel.library ReadJoyPort vector (what the ANAIIS USB stack does on Workbench 1.3). This is a system patch; must be made optional and documented.
  2. Provide a dedicated input device that the user selects in Preferences (Input). UNVERIFIED that Preferences allows third-party devices in 3.x.
  3. Use a game-specific bridge (BoingTooth library exposes a joystick read API). Least invasive, but needs app changes.
  - Recommendation: option 1 is standard for USB HID on classic Amiga (ANAIIS, Poseidon). Must not break the native joyport.
- SDL's AmigaOS backend uses ReadJoyPort on ports 0 and 1 and opens lowlevel.library v37 or later. VERIFIED (SDL source snippet).
  - Source: https://hg.libsdl.org/SDL/file/f6ffac90895c/src/joystick/amigaos/SDL_sysjoystick.c

### 4.3 Serial (serial.device-compatible)

- A BoingTooth serial device (for example "btserial.device") implementing the Exec serial device interface would let existing terminal programs use SPP. Requires RFCOMM (section 3.3). UNVERIFIED design; not researched in source form.
- Alternative: keep the Amiga serial port for an external Bluetooth serial adapter (section 1.7).

### 4.4 Preferences and pairing tool

- A Prefs-style tool (Workbench icon, GadTools UI) for scan, pair, trust, forget. Scan uses HCI Inquiry; pairing uses SSP. UNVERIFIED for the exact commands (from Core spec HCI, memory).
- PIN entry for legacy devices needs a requester (Intuition).

### 4.5 Link-key storage in ENVARC:

- Proposed layout: ENVARC:BoingTooth/pairs.dat (or one file per peer). Keys stored in plain text are a security concern; document it. UNVERIFIED design choice.
- Note the Emu68 AGENTS.md rule: no custom MOVEC/control registers, no new opcodes. Not relevant to ENVARC storage, but the stack must not add any special instruction or A-line/F-line hook. VERIFIED from the project rules.

---

## 5. Hardware path on the Raspberry Pi (BCM43xx over UART)

- Pi 3 / Pi Zero W: BCM43438 on PL011 (ttyAMA0), console moved to the mini-UART (ttyS0). Newer kernels use a serdev/hci_bcm driver path; hciattach is the older userspace path. VERIFIED from search snippets (kernel lore, Yocto list). Current official Raspberry Pi docs not read; UNVERIFIED for current defaults.
- Mini-UART route (no flow control) needs a 3-wire BCM variant in hciattach. VERIFIED (2020 patch snippet).
- Default UART speed 4000000 is not supported by some firmware; a reviewer reported this. VERIFIED (snippet). BoingTooth must negotiate or use a lower default baud rate.
- Transport: H4 (HCI UART) is the simplest. H5 is more robust but more code. UNVERIFIED which the BCM43438 firmware uses by default; typically H4 with Broadcom vendor init (HCI_VS_Update_UART_HCI_Baudrate and firmware download). UNVERIFIED.
- Note: the BCM firmware patchram download happens before HCI works. BoingTooth must include or load the firmware blob (licence: Broadcom redistributable blob; UNVERIFIED terms). Flag this for the user.
- Pi model matrix (Pi 4 uses BCM4345C0 via UART too; Pi 5 differs) UNVERIFIED.

Sources: https://lore.kernel.org/all/392e6d51-33d6-1585-6582-1397a0c64852@gmail.com/T/ ; https://www.yoctoproject.org/pipermail/yocto/2018-March/040404.html

---

## 6. Recommendation

### Options

1. **Build own minimal stack in 68k C/asm.** Scope: HCI H4 over serial, L2CAP (basic mode), SDP (client, minimal server), RFCOMM (optional phase 2), HIDP host, SSP pairing via controller ECDH commands, link-key store, input.device and lowlevel.library glue. Estimated size: low tens of thousands of lines of C (UNVERIFIED estimate). Full control over licence, endianness, memory, and 68k timing.
2. **Port BTstack.** Rejected: non-commercial clause is incompatible with GPL and with open distribution; commercial license cost; unknown HID host completeness.
3. **Port Zephyr host.** Rejected for now: Apache-2.0 (incompatible with GPL-2.0-only), heavy kernel dependency, Classic immature.
4. **Port BlueZ.** Rejected: Linux-bound (kernel sockets, D-Bus), huge, no practical path to AmigaOS 3.x.
5. **Port NimBLE.** Rejected: BLE only, Apache-2.0.
6. **Port lwBT.** Possible only after checking its license and Classic scope. Keep as a size reference.

### Recommended path

- Option 1. Write the stack from scratch in 68k C, using the Bluetooth Core spec (HCI, L2CAP, SDP, SMP, SSP) and the HID profile spec as the reference. Read BlueZ's input profile and kernel HIDP for protocol behaviour (it is GPL-2.0-or-later; read, do not copy, unless the project licence is GPL-2.0-or-later and the copy is intended).
- License compatibility: BoingTooth can be GPL-2.0 or GPL-2.0-or-later if written from scratch. BlueZ code can be used only if the project is GPL-2.0-or-later. Apache-2.0 and the BTstack license cannot be used.
- Phase plan (suggested): (1) H4 transport and HCI init with BCM firmware load; (2) inquiry and connection; (3) HIDP host for BR/EDR keyboards and mice to input.device; (4) SSP pairing with link-key store; (5) gamepads via ReadJoyPort patch; (6) BLE HOGP; (7) RFCOMM/SPP serial.device.

### Open questions (UNVERIFIED, need checks)

- Exact BTstack HID host feature list (check source tree in bluekitchen/btstack under src/classic/hid_host.c or similar).
- lwBT license and Classic scope.
- Broadcom firmware blob redistribution terms on the Pi.
- MorphOS Bluetooth status (not checked in depth).
- Poseidon Bluetooth class existence (conflicting snippets).
- Real 68000 timing for H4 at 115200 and 921600 baud.
- Whether the BCM43438 firmware defaults to H4 or H5 for UART.

---

## 7. Source list

- https://github.com/bluekitchen/btstack/blob/master/LICENSE (fetched)
- https://groups.google.com/g/btstack-dev/c/nLZzs7tPUhI (fetched)
- https://github.com/bluekitchen/btstack/blob/50f3b808a0cd402301853749b9907bb67feffa78/doc/manual/docs/protocols.md (snippet)
- https://github.com/apache/mynewt-nimble (fetched)
- https://docs.espressif.com/projects/esp-idf/en/latest/esp32s31/api-reference/bluetooth/index.html (snippet)
- https://docs.zephyrproject.org/latest/doxygen/html/group__bt__hid__host.html (snippet)
- https://docs.zephyrproject.org/latest/connectivity/bluetooth/features.html (snippet)
- https://docs.zephyrproject.org/2.7.0/reference/kconfig/CONFIG_BT_BREDR.html (snippet)
- https://sources.debian.org/src/bluez/5.85-3/profiles/input/manager.c (snippet)
- https://sources.debian.org/src/linux/6.1.4-1/net/bluetooth/hidp/core.c (snippet)
- https://github.com/rsta2/circle (fetched)
- https://github.com/lwalkera/lwBT (snippet)
- https://jira.reactos.org/browse/CORE-6782 (snippet)
- https://forum.hyperion-entertainment.com/viewtopic.php?p=55431 (fetched)
- https://forum.hyperion-entertainment.com/viewtopic.php?p=52392 (snippet)
- https://aminet.net/package/driver/other/PoseidonMain (fetched)
- https://os4.aminet.net/package/driver/other/PoseidonMain (snippet)
- https://amiga-news.de/en/news/AN-2002-04-00065-EN.html (snippet)
- https://amiga-news.de/en/news/AN-2005-12-00079-EN.html (snippet)
- https://cloanto.com/kb/13-193 (snippet)
- https://mail-index.netbsd.org/port-amiga/2011/06/26/msg007572.html (snippet)
- https://mail-index.netbsd.org/port-amiga/2011/06/08/msg007570.html (snippet)
- https://en.wikibooks.org/wiki/Aros/Developer/Docs/Libraries/LowLevel (snippet)
- https://hg.libsdl.org/SDL/file/f6ffac90895c/src/joystick/amigaos/SDL_sysjoystick.c (snippet)
- https://wiki.amigaos.net/wiki/Input_Device (snippet)
- https://www.freepascal.org/daily/packages/amunits/inputevent/ieclass_rawkey.html (snippet)
- https://files.bluetooth.com/download/hid_v1-1-2 (snippet)
- https://files.bluetooth.com/download/hogp-ics-p8-pdf (snippet)
- https://raw.githubusercontent.com/torvalds/linux/master/drivers/hid/hid-playstation.c (snippet)
- https://chromium.googlesource.com/chromium/src.git/+/main/device/gamepad/dualshock4_controller.cc (snippet)
- https://dsremap.readthedocs.io/en/latest/reverse.html (snippet)
- https://docs.nordicsemi.com/r/hCs0HyxweR4p3N3S9qqzaA/xEktxSAp6v17LWrnGQSJVw (snippet)
- https://www.bluetooth.com/?p=230932 (snippet)
- https://lore.kernel.org/all/392e6d51-33d6-1585-6582-1397a0c64852@gmail.com/T/ (snippet)
- https://www.yoctoproject.org/pipermail/yocto/2018-March/040404.html (snippet)
- https://lib.rs/crates/bluetooth-hci (snippet)
- https://www.nebelwelt.net/files/04thesis-payerm.pdf (snippet)
