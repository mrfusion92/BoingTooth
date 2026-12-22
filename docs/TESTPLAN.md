# BoingTooth — hardware test plan (Raspberry Pi 3A+)

This plan is what you follow at the Amiga. The only test board is a **Raspberry Pi 3A+** (BCM2837,
CYW43455 / BCM4345C0) in a PiStorm Amiga. What has already been seen working, by release and by Pi
model, is in the "Status" section of [README.md](../README.md); the changes made after 2.2 (tests 13
and 14) have not run on hardware yet. Host tests for a PC are in `tests/host/`.

Rules:

- A failure is recorded and reported.
- Record **measured** values only. If something cannot be measured, write "not measured".
- **Tests 1–3 carry the risk.** If one of them fails because of a hardware limit (the chip does not
  power up, the UART cannot be reached, no transfer path works) rather than a code bug, **stop and
  report before going on**: the design is reviewed first.
- IDs in brackets (e.g. [P1 T3], [P2-T10], [T3.5], [5c], [A2], [T7.4]) are the test points of the
  design packages in `docs/design/`; they let a finding be traced back to the design.

Every command, option, setting key and path in this plan exists in the code of this build. Design
test points that this build cannot run as written are listed in appendix A.

---

## 1. Setup

### 1.1 Package contents

`BoingTooth-X.Y.lha` (or `.zip`), or the drawer `dist/BoingTooth` of a local build; `Install-BoingTooth`
copies:

| Destination | Files |
|---|---|
| `DEVS:` | `boingtooth.device`, `btserial.device` |
| `DEVS:AHI` | `boingtooth.audio` (only if `DEVS:ahi.device` exists) |
| `DEVS:AudioModes` | `BOINGTOOTH` (modes "BoingTooth:HiFi 16 bit stereo++", "BoingTooth:16 bit stereo++") |
| `DEVS:Firmware/BoingTooth` | `BCM43430A1.hcd`, `BCM43430B0.hcd`, `BCM4345C0.hcd`, `BCM4345C5.hcd`, `LICENSE.cypress` |
| `DEVS:Networks` | `wifipi.device` with the 3A+ fix (offered only if WiFiPi.device is installed; the original is kept as `wifipi.device.orig`) |
| `C:` | `BoingTooth`, `BTObex` (+ icon) |
| `SYS:Prefs` | `BoingTooth` (+ icon) |
| `ENVARC:BoingTooth` | the sample `btserial.config` and `BTObex.prefs`, only if there are none yet |
| the chosen inbox (`SYS:BTInbox`) | created if missing |
| chosen drawer `/BoingTooth` | documents |

Files the driver creates at run time: `ENV:`/`ENVARC:BoingTooth/BoingTooth.prefs` (settings),
`ENV:`/`ENVARC:BoingTooth/btstack.tlv` (link keys), `ENV:`/`ENVARC:BoingTooth/Devices` (+
`Devices.bak`), `ENV:BoingTooth/StartOptions` (one-shot START options, deleted when read),
`RAM:BoingTooth.btsnoop` (default HCI snoop file).

### 1.2 Prerequisites

- PiStorm with Emu68 that provides `devicetree.resource` and `mailbox.resource` (without them the
  log says "mailbox.resource not found"). Write down the Emu68 version shown at boot.
- AmigaOS 3.1 or newer. AHI 4 or newer installed **before** the installer for tests 9–10.
- **`WiFiPi.device` off** until test 11: do not start the network stack or anything else that opens
  it (it re-powers the shared combo chip).
- Peers for the tests (whatever is available; record the models): a phone, a classic BT keyboard
  and mouse, BLE keyboard/mouse, gamepads (DualShock 4, 8BitDo, Switch Pro, Xbox BLE), stereo
  headphones with AVRCP, an HFP headset, a Linux PC with BlueZ (`bluetoothctl`, `sdptool`,
  `rfcomm`, `btmon`), Wireshark on a PC. For [P1 T13] the same Pi 3A+ booted once under
  Raspberry Pi OS.
- A CPU-load monitor for the Amiga (not in the package) for CPU % values.

### 1.3 Safety for the first runs

- Keep a copy of `S:User-Startup` and of the Emu68 SD card.
- In the installer answer **No** to "Add BoingTooth to S:User-Startup" (it would add
  `C:BoingTooth START QUIET`). Start by hand until test 5, so a hang at bring-up never blocks boot.
- A hang: wait 30 s, collect what you can (section 1.4), then reset. The driver installs a
  keyboard reset handler that stops DMA on Ctrl-Amiga-Amiga; if the log says "no keyboard reset
  handler: a reset may leave DMA running", power-cycle instead of resetting.

### 1.4 Logs and reports

Turn on full logging and the HCI snoop **before the first START** (settings are read at every
start; `ENV:` is lost at reboot, so this lasts until the next reboot):

```
Echo "LOGLEVEL=DEBUG*NSNOOP=1" >ENV:BoingTooth/BoingTooth.prefs
```

Later, the same is done in `SYS:Prefs/BoingTooth` → `Settings...`: "Log level" = Debug and
"HCI log at startup" (Save keeps it across reboots). `BoingTooth LOG LEVEL=DEBUG` changes the
level only of the running stack; the next START reads the file again.

Capture the log from a **second Shell** before starting (it works with the stack stopped, so the
whole bring-up is captured; the ring is 64 KB and wraps at DEBUG level):

```
BoingTooth LOG FOLLOW TO=RAM:bt.log        ; Ctrl-C ends it
```

For every report collect, then copy out of `RAM:` before any reboot:

```
BoingTooth INFO >RAM:info.txt
BoingTooth LOG TO=RAM:bt-now.log           ; if FOLLOW was not running
BoingTooth SNOOP OFF                       ; closes RAM:BoingTooth.btsnoop (Wireshark)
Copy RAM:info.txt RAM:bt#?.log RAM:BoingTooth.btsnoop TO <drawer on disk>
```

The snoop can also be switched during a test: `BoingTooth SNOOP ON [FILE=path]` /
`BoingTooth SNOOP OFF`, or turned on for one start with
`BoingTooth START SNOOP [FILE=path]`. Add `BTLOG=3` to START to copy BTstack's own error and info
messages into the log.

### 1.5 START options and how they apply

`BoingTooth START [WAIT] [TIMEOUT=n] [QUIET] [BAUD=n] [FIRMWARE=file] [SNOOP [FILE=path]]
[BTLOG=mask] [RESET] [NOPARK] [NODMA] [NOIRQ] [NOFLOW]` — return codes 0 ok, 5 warning (not ready after TIMEOUT,
default 15 s), 10 error, 20 device cannot be opened.

- Options are written to `ENV:BoingTooth/StartOptions` and used **once**, by the next start. If the
  stack is already running, START only says "already running, the options apply at the next
  start": always `BoingTooth STOP` first.
- `NODMA` = no DMA; `NOIRQ` = no interrupts (both the BCM2837 ARMCTRL path and the GIC path, D16);
  both = polling. `NOFLOW` = no RTS/CTS. `BAUD=n` caps the UART rate. `FIRMWARE=file` forces a
  `.hcd`. `RESET` forces a chip recovery right after start; `NOPARK` keeps the chip from being
  parked at 115200 at stop.
- `BoingTooth RESET [NOPARK]` does the same on the running stack, at once: a chip recovery
  (`NOPARK`: without parking the UART at 115200 first, so the next bring-up has to hunt the baud
  rate). It prints "Chip recovery started" or "cannot reset: …".
- Persistent equivalents in `Settings...`: "Transport" (Automatic/Polling/Interrupts/DMA) and
  "UART speed" (Automatic/115200/921600/2000000/3000000); keys `TRANSPORT=` and `BAUD=` in
  `BoingTooth.prefs`. Settings marked `*` apply at the next start.
- Settings without a gadget are edited in `ENV:BoingTooth/BoingTooth.prefs` (and `ENVARC:` to
  keep them), then STOP/START: `KEYREPEAT=`, `PADPORTS=`, `PADMODES=`, `SERIALSERVICE=`.

---

## 2. Stage 0 — installation and bring-up without the chip

| | |
|---|---|
| Goal | Package installs; the device loads and answers while the stack is stopped. |
| Steps | 1. Run `Install-BoingTooth` on the test system (No to User-Startup) [T7.16]. 2. `Version DEVS:boingtooth.device FULL`, `Version C:BoingTooth`, `Version SYS:Prefs/BoingTooth` [T7.1]. 3. `BoingTooth INFO` [T7.2]. 4. `Avail FLUSH`, then check the device is gone from the device list (e.g. a `ShowConfig`/system monitor). 5. Optional: run the installer again on top, and once on a system without AHI [T7.16]. 6. Open `SYS:Prefs/BoingTooth` with topaz 8 on 640×256 and with an 11-point screen font [T7.14]; quit. |
| Pass | All `$VER` strings present; INFO prints "stack: stopped" and "Stopped. Start it with: BoingTooth START"; `Avail FLUSH` expunges it; installer adds no second User-Startup block and skips AHI with the message when AHI is missing; prefs layout fits and lines up. |
| Record | Version strings, Emu68 version, AmigaOS version, AHI version, `Avail` before/after. |
| On failure | Device does not load → report `Version` output and the installer log. Opening the prefs starts the stack lazily [T7.6]: do it only after setting up logging (1.4). |

---

## 3. Tests

### Test 1 — Chip power-up and reply to `HCI_Reset` (RISK)

[P1 T1, T2, T3, T4, T5] [P2-T1, P2-T2] [T3.1] [T7.8]

**Goal:** `hw_init` finds the 3A+ hardware, powers the chip, opens the UART and the chip answers
`HCI_Reset` / `Read_Local_Version` at 115200.

**Steps**

1. Logging as in 1.4 (Shell 2 running `BoingTooth LOG FOLLOW TO=RAM:bt.log`).
2. Shell 1: `BoingTooth START WAIT TIMEOUT=30`.
3. While it is starting, run `BoingTooth INFO` once: it must answer at once (controller
   "initializing") [T7.8].
4. When it returns: `BoingTooth INFO`, then collect the report (1.4).

**Pass:** START prints "Bluetooth ready: <name> <address>"; INFO "stack: running controller:
working"; log line `controller BCM4345C0: manufacturer 0x000f, … LMP … sub 0x6119`; INFO
"Chip LMP subversion 0x6119, manufacturer 15".

**Record** (log lines from module `hw` / `port`):

- `board …, revision …(type …), SoC …, device tree …` — expected type 0x0E, BCM2837 [P1 T1].
- `UART bus … cpu … (…), FIFO …` — expected bus 0x7E201000 → cpu 0xF2201000, FIFO 16.
- `power: kind … pin … (…), second line …; LPO …; flow wired …` and INFO "Power expander pin N
  (device tree), shared with Wi-Fi, was on" [P1 T3] (STUDY §9.1, §9.5).
- `power: expander pins 0..7 before power-on: …` and `… after power-on: …` — which 3A+ line
  (0 or 1) changes [P1 T3].
- `interrupt: kind … number …; DMA mask 0x… ` — expected mask 0x7f35, irq 0x59 [P1 T1].
- LPO lines: `LPO: GP2CTL … GP2DIV … GPIO43 fsel …` (DEBUG) and `LPO: programmed …` or
  `LPO: GPCLK2 never became busy …` or `LPO: running at … Hz` [P1 T2] (STUDY §9.2).
- `CTS asserted after N ms: hardware flow control on` or `CTS never asserted …: flow control off,
  max baud …` [P1 T4].
- `UART clock raised to … Hz`, `UART open at … baud, TX …, RX …, flow control …`, INFO UART clock
  [P1 T5].
- `port ready, UART preflight max … baud` and `preflight: UART up to … baud` — expected 3000000
  [P2-T2].
- `controller … : manufacturer …, HCI … rev …, LMP … sub …` (ROM values) [P2-T1].
- `controller working after N ms` (time from power-on to working) [P2-T1, T3.1].

**On failure**

- `mailbox.resource not found`, `no usable Bluetooth hardware …`, `no PL011 at …` → the board or
  device tree is not what the design expects: **stop and report** (log + INFO).
- `power: cannot raise the power line` → **stop and report** (STUDY §9.1).
- `CTS never asserted` and then no answer → `BoingTooth STOP`, `BoingTooth START WAIT TIMEOUT=30
  NOFLOW`; then `… NOFLOW BAUD=115200`; then `… NODMA NOIRQ NOFLOW BAUD=115200` (polling).
- `baud hunt: no answer at any rate`, `power-on failed`, `giving up after N failed bring-ups` in
  every combination above → chip not powered or UART pins not reachable: **stop and report**
  (this answers STUDY §9.1/§9.3/§9.5 negatively; it is a hardware question, not a code fix).
- START returns 5 ("not ready after 30 seconds") but the log shows progress → repeat with
  `TIMEOUT=60` and report the timings.

### Test 2 — Firmware load and correct version (RISK)

[P2-T3, P2-T4, P2-T5, P2-T6] [P1 T8, T13] [T7.4]

**Goal:** the patch RAM file is downloaded, the chip switches to the main rate, BD_ADDR is valid
and stable.

**Steps**

1. From the test 1 log (same run).
2. BD_ADDR: INFO "Address … (source)". Reboot, start again, compare. Boot the same Pi once in
   Raspberry Pi OS and note the address shown by `bluetoothctl show` (or `hciconfig`) [P1 T13].
3. Missing firmware: `BoingTooth STOP`, `Rename DEVS:Firmware/BoingTooth DEVS:Firmware/BoingTooth.off`,
   `BoingTooth START WAIT TIMEOUT=30` (note the return code: `Echo $RC`), `BoingTooth INFO`; then `BoingTooth STOP`, rename back,
   `BoingTooth START WAIT` (no reboot) [P2-T5, T7.4].
4. Forced file: `BoingTooth STOP`, `BoingTooth START WAIT FIRMWARE=DEVS:Firmware/BoingTooth/BCM4345C0.hcd`.
5. Idle stability: leave it running 10 minutes, then INFO [P1 T8, substitute — see appendix A];
   INFO "Timing run loop timer late, worst N ms" [P2-T8].

**Pass**

- `firmware DEVS:Firmware/BoingTooth/BCM4345C0.hcd: N bytes, M commands`, `firmware downloaded in
  N ms`, `running firmware: HCI rev 0x…, LMP sub 0x…` with values different from the ROM values of
  test 1; INFO "Firmware" names the file [P2-T4].
- `UART now 3000000 baud` (or the preflight max) and no `UART baud change refused by the
  controller` [P2-T3].
- BD_ADDR not flagged `… looks like a default address`; same after reboot; source printed
  [P2-T6].
- Missing firmware: ERROR `no firmware BCM4345C0.hcd in DEVS:Firmware/BoingTooth`, START WAIT
  returns 10, INFO shows the controller in error ("Bluetooth chip firmware file missing"); after
  renaming back, STOP + START WAIT downloads it again without reboot [T7.4].
- After 10 min: INFO "Traffic … 0 errors, 0 chip resets"; Timing worst well under 100 ms.

**Record:** file, size, commands, download ms; ROM vs patched HCI rev / LMP sub; main baud; ROM
BD_ADDR (`controller BD_ADDR …`), address in use, INFO source (chip/MAC/serial), Raspberry Pi OS
address; return code of START without firmware; Timing worst ms.

**On failure**

- `UART baud change refused` or bring-up fails after the change → `BoingTooth STOP`,
  `BoingTooth START WAIT BAUD=921600`, then `BAUD=115200` (record which works) [P2 §6.2, §6.5].
- `firmware … rejected` / `unusable` → report the log; try step 4.
- Download errors that repeat with every BAUD and transport → **stop and report**.

### Test 3 — Transfer path: DMA, interrupts or polling (RISK)

[P1 T6, T7] [P2-T14] [T7.12] (STUDY §9.4; load parts in tests 9 and 11: [P1 T9, T10])

**Goal:** each back end either passes its self-test and carries HCI traffic, or is rejected and
the driver falls back.

**Steps** — for each line: `BoingTooth STOP`, the START line, then `BoingTooth INFO`, a device
search in the prefs (`Search`), INFO again:

| Run | Command |
|---|---|
| 3a default | `BoingTooth START WAIT` |
| 3b no DMA | `BoingTooth START WAIT NODMA` |
| 3c no IRQ | `BoingTooth START WAIT NOIRQ` |
| 3d polling | `BoingTooth START WAIT NODMA NOIRQ` |

Then snoop: `BoingTooth SNOOP ON`, run a search, `BoingTooth SNOOP OFF`; open
`RAM:BoingTooth.btsnoop` in Wireshark [P2-T14, T7.12].

**Pass:** every run reaches "controller: working"; no `self-test: …` warning in 3a (if one
appears, the failing back end must not be in use); the search finds devices in every run;
Wireshark shows commands, events and ACL.

**Record per run:** INFO UART line (`DMA tx N / rx N`, `interrupts (irq N)` or `polling`), log
`DMA: TX channel …, RX channel …, buffers at bus …`, `UART open at … TX …, RX …, flow control …`,
any `self-test: …` line, Traffic errors. Answer STUDY §9.4: any rx errors, `TX stalled`,
`DMA … error: continuing with …` lines.

**On failure**

- A self-test warning with automatic fallback is a **pass** for this test (record it).
- `DMA transmit/receive error: continuing with …` during traffic → record; repeat 3b to confirm.
- Only 3d works → continue, but mark it: audio (test 9) may be limited; report.
- No run works → **stop and report**.
- Keep the default for the following tests unless a run failed; if 3a failed, use the best
  working run as "Transport" in `Settings...` (Use) so later starts keep it.

### Test 4 — Device search and visibility

[T3.2, T3.3, T3.4] [T3.14, T3.16] [T7.9, T7.10]

**Steps**

1. Prefs: tick "Visible to other devices"; on the phone search for Bluetooth devices; wait for
   the visible window to end (default 180 s) [T3.2].
2. Prefs: `Search` with the phone, a classic keyboard and a BLE device in pairing mode [T3.3,
   T3.4]; a dual-mode device if available.
3. Press `Search` again during a search (stop); quit the prefs during a search [T7.9].
4. Long search while holding the prefs menu (right mouse button) for 20 s, then release [T7.10].
5. With the window closed (not visible, not pairable), let an unknown phone try to pair [T3.14].

**Pass:** phone sees the name ("Amiga" by default) with a computer icon, which disappears after
the window; devices listed with names (classic, LE, one merged entry for dual-mode); stopping and
quitting never hang; the list refreshes after the menu is released; the unknown phone is rejected
(log).

**Record:** devices found, name source, search duration; role of incoming links if logged
(`role switch request refused` or none) [T3.16].

**On failure:** no results while INFO is "working" → `BoingTooth LOG` around `discovery started …`,
`inquiry start failed …`; send log + snoop.

### Test 5 — Classic keyboard and mouse, pairing, reconnection, reboot keys

[5a–5h] [T3.5, T3.6, T3.7, T3.8, T3.10, T3.11, T3.13, T3.19, T3.20] [P2-T9] [P1 T11] [T7.3,
T7.5, T7.6, T7.11, T7.13, T7.15]

**Steps**

1. Pairing with each method [T7.15]: phone numeric comparison, both directions (Amiga-initiated,
   and phone-initiated with "Visible" on) [T3.5]; classic keyboard: passkey shown, typed on the
   keyboard [T3.6]; mouse/headset Just Works [T3.7]; old PIN device if any ("Allow PIN pairing
   (old devices)") [T3.8]; leave one request unanswered [T3.20].
2. Keyboard in a Shell and in a raw-key viewer, `BoingTooth LOG LEVEL=DEBUG` [5a]: every key;
   Shift, Ctrl, both Alts, both GUI, Menu (acts as Right Amiga), per-device Alt/GUI swap [5b];
   hold a key 3 s [5c]; Caps Lock from both keyboards [5d].
3. Mouse: move, three buttons, wheel, button 4 in a NewMouse program, Workbench double-click [5f].
4. Reboot combination on the BT keyboard: **Ctrl + Alt + Del** (setting "Ctrl+Alt+Del reboots" in the keyboard's Device settings, on by default)
   [5e]. Also Ctrl-Amiga-Amiga on the Amiga keyboard [P1 T11].
5. Persistence: add `C:BoingTooth START QUIET` to `S:User-Startup`; reboot; time to working
   (`BoingTooth INFO`, log `controller working after N ms`) [T7.3]; press a key on the BT keyboard
   [T3.10, 5g]; check `ENVARC:BoingTooth/btstack.tlv` and `ENVARC:BoingTooth/Devices` exist
   (`List ENVARC:BoingTooth`) [P2-T9]; power the keyboard off and on [5g]; device paired and on
   before boot reconnects alone [T3.11].
6. Settings: `Save` / `Use` / `Cancel`, Edit menu, reboot; break `ENVARC:BoingTooth/BoingTooth.prefs`
   by hand (a bad value) [T7.13]; truncate `ENVARC:BoingTooth/Devices` and reboot, then delete it
   and reboot [T3.19].
7. `BoingTooth STOP` with the prefs open, then `BoingTooth STOP FORCE`; open the prefs with the
   stack stopped and quit [T7.5, T7.6].
8. `Forget` the keyboard in the prefs; re-pair [5h, T3.13].
9. `BoingTooth LOG FOLLOW` while pairing; DEBUG for 10 min [T7.11].

**Pass:** each dialog appears and its answer works; unanswered request fails after ~29 s with a
timeout; all keys give their raw keys and qualifiers; key repeat not doubled; Caps LED follows;
Ctrl+Alt+Del reboots (log `Ctrl+Alt+Del: rebooting`) cleanly, and the next cold start works;
mouse events and double-click work; after reboot the keyboard works after a key press without
pairing; `START QUIET` returns in < 1 s; STOP with prefs open returns 5 ("still in use …") and the
stack stops when prefs quits; FORCE stops at once; broken settings → defaults + WARN `bad value
for …`; `Devices.bak` used / records rebuilt; forget drops the link and the keyboard forgets the
Amiga; log readable, gaps only as `*** N records lost ***`.

**Record:** devices and their pairing method; time to working at boot; `Stack … of 32768 bytes
used`; repeat rate; anything unmapped (`unmapped usage 0x..`).

**On failure:** doubled key repeat → set `KEYREPEAT=0` in `BoingTooth.prefs` (no code change)
[5c]; stuck keys or crash → log + snoop; reboot leaves the next boot broken → report at once
(reset path, [P1 T11]).

### Test 6 — Gamepads (ReadJoyPort and the BoingTooth API)

[6a–6f]

**Steps**

1. Pair each available pad (DualShock 4, 8BitDo in D-input and Switch mode, Switch Pro). Prefs
   device settings: "Gamepad port", "Gamepad layout".
2. Main window: tick "Gamepads as CD32 pads (lowlevel.library)" (log `ReadJoyPort patch
   installed`).
3. A lowlevel game or joystick tester: BT pad slot → port 1 with a native joystick in port 1
   (`PADMODES=` MERGE) [6c]; patch on, pad off: ports 0/1 identical to unpatched [6d]; two pads
   on ports 1 and 2 [6e]; untick while a game polls, and untick after another program patched
   `ReadJoyPort` [6f].

**Pass:** log `pad slot N attached, port P`; every button and axis works in the game; DS4 light
bar shows the slot colour [6a]; layouts right or fixed by "Gamepad layout" [6b]; merge works,
unpatched behaviour unchanged; no crash on removal; second case logs `ReadJoyPort patch is
covered by another patch: staying as pass-through`.

**Record:** pad models, mode, layout chosen, `identify …:… quirk … layout …` lines, battery value
if shown.

**On failure:** `lowlevel.library V40 not available: no ReadJoyPort patch` → install lowlevel V40.
The `BTCMD_PADREAD` part of 6a needs an API test program not in the package (appendix A): mark
"blocked" if none is available.

### Test 7 — BLE devices

[7a, 7b] [T3.4, T3.9, T3.18]

**Steps:** pair a BLE keyboard and mouse (HOGP): repeat 5a–5f [7a]; LE passkey entry/display,
LE legacy with an older BLE device [T3.9]; reboot and reconnect (device with a private address)
[T3.18]; Xbox Wireless Controller in BLE mode if available [7b].

**Pass:** same as test 5 for keys and mouse; pairing completes; reconnects after reboot; Xbox
triggers work.

**Record:** devices, LE pairing method, reconnect result per device (privacy).

**On failure:** `LE re-encryption failed`, `Device ID query timed out` → log + snoop.

### Test 8 — Bluetooth serial (`btserial.device`)

[P5 §15 items 1–18] [T3.17]

**Setup:** the installer puts the sample `btserial.config` in `ENVARC:BoingTooth/` (only if none
is there yet); copy it to `ENV:BoingTooth/btserial.config` (or reboot) and edit units (keys
`UNIT ADDRESS PAIRED LISTEN CHANNEL UUID TIMEOUT RECONNECT RXBUF LINKBUF CD`). Unit 0 listens by
default. Amiga side: a terminal program on `btserial.device`; PC: BlueZ tools.

**Steps / pass**

1. `sdptool browse <amiga addr>` shows "BoingTooth Serial", SPP, RFCOMM 1; with `SERIALSERVICE=0`
   in `BoingTooth.prefs` (STOP/START) it is absent [1].
2. `rfcomm connect` from the PC to channel 1 → text both ways on unit 0; unpaired PC → pairing
   first [2]. Connect with no listener, open unit 0 within 30 s → early data delivered; after 30 s
   link closes [3].
3. Unit with `ADDRESS=` the PC (PC runs `rfcomm listen`): channel found by SDP; with `CHANNEL=n`
   SDP skipped; wrong `UUID=` → open fails, writes `SerErr_NoDSR` [4].
4. 1 MB random file each way, checksums equal; record rate; Amiga not reading for 60 s → no loss,
   sender blocks and resumes [5]. XModem/ZModem; xON/xOFF text [6]; EOF mode on CR [7].
5. Modem lines, 7-wire, SETPARAMS (115200 7E1, 31250, `io_RBufLen` limits), break 500 ms, abort
   cases, `CloseDevice` without close, power off with an open channel (prefs "Bluetooth on") — as
   in P5 §15 [8–15]; after aborts `BoingTooth INFO` shows no leaked connection.
6. Link loss with `RECONNECT=5` [14]; idle SPP link 5 s → sniff in `btmon`/snoop, data → active
   [T3.17].
7. Second exclusive open → `SerErr_DevBusy`; two shared opens work [17]. Item 18 (overrun) is
   code review only: write that in the report.

**Record:** throughput both ways, peers used, which items were not runnable.

**On failure:** log + snoop + `btmon` capture from the PC.

### Test 9 — Audio to headphones through AHI, AVRCP

[A1–A11] [P2-T16] [P1 T9, T10] [T3.12]

**Steps**

1. Pair stereo headphones; device setting "Default audio output"; INFO lists them [A1]. From a
   PC/phone SDP browser: A2DP source, AVRCP, HFP AG records.
2. AHI prefs: select `BoingTooth:HiFi 16 bit stereo++`; play 44.1 kHz audio for 5 min [A2]; then
   48 kHz, 22050, 8000 [A3]; snoop during play [A4].
3. Transport/rate matrix [A5]: `BoingTooth STOP` + `START WAIT BAUD=921600`, then default
   (3000000); and with `NODMA NOIRQ` (polling). Note which combinations play continuously.
4. Load: CPU-load monitor while playing; log lines `client: load N permille, M underruns`
   (every 10 s) [A6, P1 T9]. Latency by click test if possible [A7].
5. Stop playback 5 s, resume [A8]; headphones off/on during play [A9]; out of range and back
   [T3.12]; play/pause/volume buttons, AHI volume [A10].
6. Headphones that start the stream themselves (play button on the headphones) [P2-T16] (this
   build includes the BTstack AVDTP acceptor fix, `patches/btstack/0001-…`).
7. After 10 min of HID + audio: INFO Traffic errors [P1 T10].

**Pass:** clean audio, no underruns in 5 min; log `A2DP stream: N Hz, bitpool a..b, n frames per
packet`; suspend/resume and reconnect automatic; AVRCP buttons logged, volume follows; 0 rx
errors after 10 min.

**Record:** rate, bitpool, frames per packet, load permille, underruns, CPU %, latency ms, restart
delay, which baud/transport combinations work, reconnect back-off times (2/10/30 s).

**On failure:** underruns → repeat at `BAUD=921600` and with "Audio quality" Standard/Low;
`A2DP stream setup failed …` → snoop; only polling available and audio breaks → report (hardware
limit question from test 3).

### Test 10 — Headset microphone through AHI

[H1–H7] [P2-T7] (STUDY §9.7)

**Steps**

1. Pair an HFP headset. Uncheck "Wideband microphone (mSBC)" (CVSD); record with an AHI recorder
   on the BoingTooth mode, save a WAV [H1]. Check log `SCO routed over HCI, status 0x..` [P2-T7]
   and `HFP audio up: …, N bytes per SCO packet`.
2. Check "Wideband microphone (mSBC)", record again [H2].
3. Play a 1 kHz tone while recording [H3]; playback continues during recording [H4]; stop
   recording, A2DP resumes [H5]; a headset that refuses SCO without a call [H6]; mic/speaker gain
   via AHI → `+VGM`/`+VGS` in the snoop [H7].

**Pass:** 8 kHz (CVSD) and 16 kHz (mSBC, or logged fallback to CVSD) speech intact; clean tone;
SCO released and A2DP back.

**Record:** SCO route status (0x00 = accepted), codec used, SCO packet size, A2DP resume time,
per-headset results. **STUDY §9.7 answer:** SCO over the UART on BCM4345C0 yes/no.

**On failure:** route status ≠ 0 or no SCO data with every transport → hardware limit: record
and report.

### Test 11 — Everything at once, with and without `WiFiPi.device`

[11 (P4)] [X1, X2, A11] [P5 16] [P1 T12, T14] [P2-T10, P2-T11, P2-T12, P2-T13, P2-T15] [T3.15,
T3.21] [T7.7, T7.17, T7.18]

**Steps**

1. Keyboard + mouse + pad + headphones (+ SPP link from the phone that also has HFP) at once,
   30 min [11, X1, P5 16]; up to 7 links, then an 8th [T3.15].
2. `BoingTooth INFO`: Stack used [T7.17, P2-T12]; prefs and a `btserial.device` client open
   together, closed in both orders [T7.18].
3. Prefs "Bluetooth on" off/on 10 times [T3.21].
4. 20 times `BoingTooth STOP` / `BoingTooth START WAIT`, `Avail` before and after [P1 T14, T7.7,
   P2-T10]: log `chip parked at 115200` at stop, firmware downloaded again at start.
5. Recovery: `BoingTooth RESET` on the running stack → recovery, back to working, devices
   reconnect [P2-T13]; also `BoingTooth STOP`, `BoingTooth START WAIT RESET`. Hunt:
   `BoingTooth RESET NOPARK` (or `BoingTooth STOP`, `BoingTooth START WAIT NOPARK`, then
   `BoingTooth STOP`, `BoingTooth START WAIT RESET`) → `baud hunt: trying …` /
   `baud hunt: controller answers at … baud` [P2-T11].
6. Start the network stack so that `WiFiPi.device` initialises **after** BoingTooth [P1 T12,
   P2-T15]; then repeat step 1 with Wi-Fi traffic [X2, A11], on a 2.4 GHz and on a 5 GHz network. The
   log must have `A2DP link priority high, status 0x00`; keep its `device: ...` lines.

**Pass:** no lost key-ups, input latency subjectively unchanged; 8th link rejected; stack used
< 24 KB of 32 KB; no crash with two clients; power cycles reconnect each time; no memory lost
after 20 STOP/START; recovery and hunt reach working; with WiFiPi: a chip reset (if any) is
detected (`HCI hardware error …`, `fault … in state …`) and recovered, or GAVEUP reported; audio
bitpool steps down/up instead of hanging.

**Record:** stack used, `Avail` delta, chip resets (INFO), recovery time, whether `WiFiPi.device`
re-powered the chip, Wi-Fi + BT behaviour (stutter, errors), CPU %.

**On failure:** memory loss → `Avail` numbers + log; GAVEUP with WiFiPi → report as coexistence
result (STUDY §9.6), not as a test 1 failure.

---

### Test 12 — File exchange (`C:BTObex`, Object Push)

[P5 §16.7 items 1–6] [P8 §17 items 1–7]

**Setup:** installer with "Start file exchange at boot" (inbox `SYS:BTInbox`), or by hand
`Stack 16384` then `Run >NIL: C:BTObex SERVE`. Peers: an Android phone, a Windows 10/11 PC, a Linux PC
with BlueZ (`obexctl` or Blueman). The phone and the Linux PC are paired; mark one of
them *trusted* in the preferences.

**Steps / pass**

1. `sdptool browse <amiga addr>` with `SERVE` running: "BoingTooth Object Push" on RFCOMM 3,
   no File Transfer record; after `BTObex STOP` it is gone and an OPP connect is refused
   [P5 1, 2].
2. Android "Share → Bluetooth → Amiga": from the trusted phone the file lands in the inbox
   without a question, size and checksum equal; untrusted → requester; *Refuse* → the phone
   reports failure, no file; no answer for 30 s → refused.
3. Windows "Send or receive files via Bluetooth": send to the Amiga; "Receive a file" while
   `BTObex SEND FILES=… TO=<pc>` runs.
4. `BTObex SEND` of 3 files to Android; new installation: no AppIcon, but the menu
   items are there, also after a boot with `SERVE` in `S:User-Startup`: in a "Bluetooth" menu on
   AmigaOS 3.5 or newer, in Tools on 3.1. "Send to Bluetooth device…" with selected icons. Tick
   ""Bluetooth" icon on Workbench" in the preferences: the AppIcon appears, the menu stays; drop
   3 files and a drawer on it (drawer skipped); two drops queued [P8 6]. `BTObex STOP`: menu and
   icon are gone.
5. Names and limits [P8 2, 3]: accented name, 60-character name on an FFS partition (shortened),
   same name twice (`_2`), vCard without name, name with `:`; `MAXSIZE` and a full volume →
   refused, no `.part` left.
6. An FTP client from Linux (`obexctl` `connect <amiga> ftp`) is refused: no record, and a
   forced connect to channel 3 gets *Service Unavailable* [P8 4].
7. 10 MB each way: checksums equal, record the rate. *Cancel* in the progress window during
   receive and send; walk out of range during a transfer: no `.part` left [P8 1].
8. A2DP playing and typing on a Bluetooth keyboard during a 10 MB receive: record any audio
   dropouts or key delays.
9. A second phone pushing during a running OPP session is declined; the first transfer goes on.
10. Plain `BoingTooth STOP` while `SERVE` runs: the stack stops (`BoingTooth INFO`: stopped),
    `SERVE` stays loaded; `BoingTooth START`: step 2 works again without restarting `BTObex`; the
    same after `BTCMD_POWER` off/on. With a `btserial.device` unit open, plain `STOP` still says
    "in use" [P8 5] [P7 §15.3].
11. Separation [P5 3–6]: `btserial.device` unit 0 (LISTEN) gets an SPP connection but not an OPP
    one, and `SERVE` never gets an SPP connection; a second `BTObex SERVE` says "already
    running"; `BTEV_PROFILE_UP/DOWN` shows OPP; `BoingTooth INFO` shows the channel numbers.
12. `Avail` before and after 20 transfers: no growth [P8 7].

**Record:** peers and OS versions, rates both ways, Android/Windows behaviour with the requester
pending (their own timeouts), items not runnable.

**On failure:** `BoingTooth LOG`, snoop file, `BTObex` `LOGFILE`, `btmon` from the Linux PC.

### Test 13 — Fixes and optimizations after 2.2

These changes come from a review of the code and have been compiled and, where a host test exists
(`tests/host/`), tested on a PC only. None has run on hardware. Do steps 1–5 first: they touch the
transfer path and the files that hold the pairings. **Back up `ENVARC:BoingTooth` before step 1.**

**Steps / pass**

1. Transfer path, DMA receive (default START): connect, type, 10 MB file exchange with checksum,
   A2DP for 10 minutes. No receive or DMA errors and no `HCI hardware error` in the log. Repeat the
   file exchange with `NODMA` for comparison [P1 11].
2. CPU load and rate with DMA receive, 2.2 against this build: idle, A2DP, file exchange. The ring
   is now polled every 1 ms (was 4 ms) while data arrives and during headset audio [P1 11.9].
3. Settings and pairings on AmigaOS 3.2 **and** 3.1: *Use*, *Save*, pair a device; `ENV:` and
   `ENVARC:` hold `BoingTooth.prefs` and `btstack.tlv`, no `.tmp`/`.new` file is left, no save error
   in the log; all still there after a reboot (issue 4).
4. Truncate `ENV:BoingTooth/btstack.tlv` with the stack stopped, leave `ENVARC:` alone, `START`: the
   paired devices reconnect and both files are complete again.
5. Requests during start-up: a script with `BoingTooth START` followed at once by the commands that
   list, search and connect; and a `btserial.device` unit with `PAIRED=n` opened at once. The list is
   complete, the others wait for the controller instead of "not ready". Repeat after `STOP`/`START`.
   With the firmware file renamed, the same requests end with an error and do not hang.
6. Local name `Amiga #2`, *Save*, reboot: unchanged. A hand-written `NAME=Amiga # comment` still
   reads as `Amiga`.
7. Gamepad that reports its battery: hold a button and a stick direction for two minutes, nothing is
   released. Keyboard with N-key rollover or media keys: hold a key, press others, use the volume
   keys; no key released early or stuck. Mouse: drag with a button held while using the wheel.
   Switch each device off with a key or button held: it is released.
8. Preferences: select a device in the middle of the list and start a search; the selection stays on
   the same device while the list is re-sorted. Double-click, *Connect* and *Forget* act on it.
   Removing the selected device clears the selection.
9. While an "Allow connection?" question is open, start pairing another device: the question closes
   and the pairing works.
10. AHI: start and stop playback at once, several times, also with an immediate new start: the
    headphones do not keep an open stream (their own indicator, or `A2DP` state in `INFO`). An HFP
    call during playback still pauses and resumes it.
11. Audio driver: compare CPU load with 2.2 for A2DP (codec built with `-O2`, new mixing loops) and
    listen for artefacts at 44.1 and 48 kHz, volume below 100 %, mono and stereo modes.
    Setting the AHI output volume and the input gain from a program takes effect.
12. `btserial.device`: a 1 MB transfer each way with checksum, with and without xON/xOFF.
13. Pair during a reconnection: with a headset paired and switched off, reboot and pair another
    classic device within the first 30 s: it pairs (log: "pairing waits for another connection
    attempt"), and the headset is tried again afterwards. *Forget* a paired device that is not
    connected: the preferences go on working.
14. `BoingTooth STOP` while another program holds the device: "still in use" text, return code 5.
15. Only if a board without flow control lines is at hand (not the 3A+): the log shows the failed CTS
    check once, later UART opens say "flow control off", and the main rate stays within the reduced
    limit [P1 8].

**Record:** load and rates of steps 2 and 11 for both builds, OS version for step 3.

**On failure:** `BoingTooth LOG`, snoop file, copies of the files in `ENV:`/`ENVARC:BoingTooth`.

### Test 14 — Volume, reconnection, Broadcom packets, rollover (after test 13)

Tested on a PC only (`make -C tests/host`: `h4`, `kbd`, `hidconn`, `hidhost`, `volume`, `pacing`). None has run on
hardware. **Back up `ENVARC:BoingTooth` first**: `btstack.tlv` gets new records. Log level Info,
Debug for step 5.

**Steps / pass**

1. Search with music playing (A2DP), three times, to the end of each search. No `invalid H4 packet
   type(s)` line, no UART re-open, no gap in the music at the end of the search, `INFO` counts no new
   errors [P2 §5.4.1]. A line `H4 packet type 0x.. of the chip's own: passed over` is fine: write
   down the type.
2. `STOP` / `START` ten times and one cold boot: always up; on a board of issue #3 this is the test
   that a wrong offset is still found.
3. Headphones: set a low volume with their buttons, switch them off, reboot, let them connect. The
   volume is the same [P6 §4.6a]. Preferences → *Device...*: the slider shows it; moving the slider
   while AHI plays changes it at once, their buttons move the slider. Switch them off with the
   window open: the slider is ghosted, and comes back about a second after they reconnect.
4. Headphones or speaker without absolute volume, if at hand: slider ghosted, AHI volume works.
5. Classic mouse (and keyboard, if at hand), paired before: connect once (log at Debug:
   `descriptor stored`), switch off and on. The log says `ready: ... stored descriptor`; the pointer
   moves, and the first key arrives, at once. The Caps Lock LED is right within a few
   seconds. Repeat after a
   reboot. Record the time from switching on to the first reaction, 2.2 against this build.
6. *Forget* that device and pair it again: works; the first connection does not say `stored
   descriptor`. Forget a connected and a disconnected device: no freeze.
7. Keyboard: hold five or six letters until no more are accepted, then press and release Shift and
   Ctrl: the qualifiers follow (`Keyshow` or an editor), the held keys do not change, nothing sticks.
8. Disconnect during the connection: switch a paired classic mouse or keyboard on and press
   *Disconnect*, next time *Forget*, within the first second; several times, also with music playing.
   Bluetooth goes on working, no `assert` line in the log, the device can connect or be paired again
   [P4 §5 fact 8].
9. DualShock 4, if at hand: reconnect; light bar and battery as after pairing.
10. Music with Wi-Fi connected to a 2.4 GHz network, 10 min idle and 10 min with a download, this
    build against 2.2; then a 5 GHz network. Log at Info: `A2DP link priority high, status 0x00`
    after the start, `normal` after a pause [P6 §4.4]. Count the interruptions and keep the
    `device: ...` lines.
11. Mouse during music, Wi-Fi off and on: the pointer is as smooth as without music, and the music has
    no gaps. Log at Info after the start: `link 0x....: mode 2, interval N slots, status 0x00` (N 12
    to 18) for the mouse; `mode 0` after a pause. Keep the `we are master/slave` lines [P3, sniff policy].
12. Signal: connect a classic device and, if at hand, an LE one. Within a few seconds the preferences show
    one to three bars next to "Connected". Note `BoingTooth INFO` ("signal good (0 dB)") next to the Pi, at
    5 m and behind a wall; the bars follow within 5 s and disappear at disconnection. Repeat with music
    playing: no gaps [T3.22].

**Record:** packet types of step 1, headphone models with and without absolute volume, times of step 5,
signal values of step 12 (they decide whether the limits between the levels are right).

**On failure:** `BoingTooth LOG` at Debug, snoop file, copy of `ENVARC:BoingTooth/btstack.tlv`
(it contains the pairing keys: do not publish it).

## 4. STUDY §9 questions → tests

| §9 | Question | Answered by |
|---|---|---|
| 1 | Does tag 0x00038041 on pin 128+n power Bluetooth? | Test 1 ([P1 T3]: INFO Power line, chip answers) |
| 2 | Is the LPO clock (GPIO 43 / GPCLK2) already running? | Test 1 ([P1 T2]: `LPO: …` lines) |
| 3 | Does PiStorm use GPIO 30–33? | Tests 1 and 3 (UART works in every back end, no Amiga-side problems), test 11 (long run) |
| 4 | Is peripheral access reliable for the UART? | Test 3 (self-tests, rx errors, TX stalls), tests 9 and 11 (load) |
| 5 | Which expander pin on the 3A+, shared with Wi-Fi? (Zero 2 W/3B) | Test 1 (INFO Power pin and flags), test 11 (WiFiPi). Zero 2 W and 3B: not testable on the 3A+ |
| 6 | Coexistence with `WiFiPi.device` | Test 11 (steps 6) |
| 7 | SCO over the UART (`0xFC1C`) on BCM4345C0 | Test 10 ([H1], [P2-T7]) |

---

## 5. Results

Fill one row per run; add rows for sub-runs (e.g. 3a–3d, per device).

| Test ID | Result (pass/fail/blocked) | Recorded values | Notes |
|---|---|---|---|
| 0 Install / load | | versions, Emu68 version, Avail | |
| 1 Power-up, HCI_Reset | | revision/type, SoC, UART bus/cpu, FIFO, power pin + flags, LPO, CTS, UART clock, preflight max, ROM HCI/LMP, ms to working | |
| 2 Firmware | | file, bytes, commands, ms; patched HCI/LMP; main baud; BD_ADDR + source; RPi OS address | |
| 3a default | | INFO UART line, DMA channels, self-test lines, errors | |
| 3b NODMA | | | |
| 3c NOIRQ | | | |
| 3d polling | | | |
| 4 Search | | devices found, duration | |
| 5 Keyboard/mouse | | pairing methods, boot time to working, stack used, repeat | |
| 6 Gamepads | | models, layouts, ports | |
| 7 BLE | | devices, LE method, privacy reconnect | |
| 8 Serial | | throughput in/out, peers, items run | |
| 9 Audio | | rate, bitpool, frames, load ‰, underruns, CPU %, latency, baud/transport matrix | |
| 10 Microphone | | SCO route status, codec, SCO packet size, §9.7 yes/no | |
| 11 All at once / WiFiPi | | stack used, Avail delta, resets, recovery, WiFiPi behaviour | |
| 12 File exchange | | peers, rates in/out, dropouts during A2DP, items run | |
| 13 Fixes after 2.2 | | load and rates against 2.2, OS versions, items run | |
| 14 Volume, reconnection | | H4 types seen, headphone models, reconnection times, items run | |

---

## Appendix A — design test points this build cannot run as written

| Design item | What the code has | Use in this plan |
|---|---|---|
| 1000 × `Read_Local_Version` [P1 T8] | No tool | 10 minutes idle + error counters (test 2 step 5) |
| Firmware, preflight and SCO values [P2-T2, P2-T4, P2-T7], self-test results [P1 T6, T7] | INFO shows a summary; the preflight maximum, firmware commands and time and the SCO route status are only in the log; self-test results only as warnings and as the chosen TX/RX mode; rx overrun and framing only as one error count; TX timeouts only as `TX stalled` lines | read the log lines named in each test |
| Audio values in INFO [A2] | INFO "Audio" line: A2DP/HFP state, codec, bitpool max, rate, underruns, drops; SCO and congestion values only in the log (`A2DP stream: …`, `client: load …`) | INFO plus log lines |
| `BTCMD_PADREAD` check [6a], stream actions such as `BTSCTL_FORCECVSD` | Device commands only; no CLI tool in the package | needs an API test program, else "blocked" |
