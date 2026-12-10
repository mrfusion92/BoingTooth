# BoingTooth

Bluetooth for classic Amiga computers accelerated with PiStorm + Emu68.

BoingTooth drives the Raspberry Pi's own Bluetooth controller (BCM43xx, HCI over UART)
from **pure 68k AmigaOS code**. It needs nothing from Emu68 beyond what every 68k
driver already uses: no ARM-side code, no virtual hardware, no new control registers.

Status: study and decisions done, code written. It has not been compiled or run on real
hardware yet. See [docs/STUDY.md](docs/STUDY.md) and [docs/DESIGN.md](docs/DESIGN.md).

> **Non-commercial use only.** BoingTooth contains BTstack (BlueKitchen GmbH), whose license
> allows only personal, non-commercial use. The BoingTooth binaries may not be sold or bundled
> with products or SD card images for sale, unless BlueKitchen grants a commercial license.
> BoingTooth's own source code is MPL-2.0. See [LICENSE](LICENSE).

## What works

- Keyboards, mice and gamepads (classic Bluetooth HID and BLE HID), delivered to `input.device`;
  gamepads also as CD32 pads through `lowlevel.library` and through BoingTooth's own API.
- Bluetooth serial ports: `btserial.device`, compatible with `serial.device` (SPP/RFCOMM).
- Audio to Bluetooth headphones through AHI (`boingtooth.audio`, A2DP + SBC, AVRCP keys) and
  the headset microphone (HFP).
- Preferences program `SYS:Prefs/BoingTooth` and the command `C:BoingTooth`.
- File exchange with phones and computers (OBEX Object Push): `C:BTObex` receives the files
  they send into an inbox drawer, and sends files from the Shell or by dropping icons on its
  "Bluetooth" AppIcon. Browsing folders (OBEX File Transfer) is not included.
- Not included: the Amiga as a Bluetooth speaker (A2DP sink).

## Requirements

- A PiStorm with Emu68 (the package does nothing on other CPU cards).
- AmigaOS 3.1 (Kickstart 40) or newer; AHI 4 or newer for audio.
- A Raspberry Pi with Bluetooth. The Bluetooth chip firmware (`.hcd`, in [firmware/](firmware/))
  is included.

| Raspberry Pi | Status |
|---|---|
| 3A+ | tested (PiStorm, Amiga 500): Bluetooth mouse, audio through AHI and file exchange work; keyboards, pads and serial not tested yet |
| 3B+ | untested |
| 3B, Zero 2 W, 4B, CM4 | untested |

## Installation

With the Installer: unpack the archive and double-click `Install-BoingTooth`. It copies
`boingtooth.device` and `btserial.device` to `DEVS:`, the AHI driver and mode file (only if AHI is
installed), `C:BoingTooth`, `C:BTObex`, `SYS:Prefs/BoingTooth` and the documents, asks for the
drawer that receives files (default `SYS:BTInbox`), and offers to add these lines to
`S:User-Startup` (the last two only if you want the file exchange at boot):

    C:BoingTooth START QUIET
    Run >NIL: Stack 16384 +
    C:BTObex SERVE

By hand: copy the files of the archive drawers (`Devs`, `C`, `Prefs`) to the same places on your
system disk, create `ENVARC:BoingTooth` and the drawer `DEVS:Firmware/BoingTooth`, copy the `.hcd`
files of `Devs/Firmware/BoingTooth` into it, and add the line above to `S:User-Startup`.

Bluetooth devices work once `S:User-Startup` has run, not in the early startup menu.

## Use

**Preferences** (`SYS:Prefs/BoingTooth`): press Search, select a device, press Pair; the dialog
that appears asks for a confirmation, a code or a PIN depending on the device. Paired devices
reconnect by themselves. Device... sets an alias, the gamepad slot and the mouse options.
Settings... has the global options, for example "Ctrl+Alt+Del reboots" (Ctrl + Alt + Del
reboots the Amiga; switch it off there). File exchange... sets where received files go, who
may send them and the maximum size, and starts or stops receiving. Files are sent from Workbench (the "Bluetooth"
icon, Tools menu) or with `BTObex SEND`. Save keeps the settings in `ENVARC:`, Use only until
the next reboot.

**`C:BoingTooth`**:

    BoingTooth START [WAIT] [TIMEOUT=n] [QUIET] [BAUD=n] [FIRMWARE=file] [SNOOP]
                     [BTLOG=mask] [RESET] [NOPARK] [NODMA] [NOIRQ] [NOFLOW]
    BoingTooth STOP [FORCE]
    BoingTooth INFO
    BoingTooth LOG [FOLLOW] [TO=file] [LEVEL=error|warn|info|debug]
    BoingTooth SNOOP ON|OFF [FILE=path]

Return codes: 0 ok, 5 warning, 10 error, 20 the device cannot be opened. `START` keeps the
stack running; its options apply at the next start of the stack. `INFO` shows the Pi model,
chip, firmware, address, UART and transport in use, traffic counters, connections and the
paired devices.

**File exchange** (`C:BTObex`):

    BTObex SERVE [INBOX=dir]
    BTObex SEND TO=device FILES=file... [QUIET]
    BTObex STOP
    BTObex SETTINGS

`C:BTObex` is the program that runs in the background for the file exchange; its settings
are in the preferences (File exchange...). `SERVE` receives files: phones and computers find "BoingTooth Object Push" and their "Send via
Bluetooth" puts the file in the inbox. Files from devices marked as trusted are accepted
without asking, others show a requester (the setting "Accept files from" changes this).
`SERVE` follows Bluetooth by itself: it waits while Bluetooth is stopped and never keeps it
running, so `BoingTooth STOP` still stops it. On Workbench it adds a "Bluetooth" AppIcon
(drop files on it to send them) and two Tools menu items. `SEND` sends files to a paired
device (`TO` is its name, alias, the start of one, or its address). `SETTINGS` (or a
double-click on the AppIcon) opens the preferences at the File exchange window. The settings
are in `ENVARC:BoingTooth/BTObex.prefs`.
`SERVE` needs a 16 KB stack. Return codes as for `C:BoingTooth`.

**Serial:** `btserial.device` units are configured in `ENVARC:BoingTooth/btserial.config`;
a commented sample is in [install/btserial.config](install/btserial.config).

## Limits

- Games and demos that hit the hardware directly (most of them, WHDLoad included) read the
  keyboard and joysticks from the Amiga registers, not from the OS: Bluetooth devices do not
  work there. They work with Workbench and OS-friendly programs, and pads with games that use
  `lowlevel.library`.
- The mouse wheel is sent as NewMouse events: MUI programs scroll with it, Workbench and other
  programs need a commodity such as FreeWheel (Aminet util/mouse).
- Audio only for programs that play through AHI; Paula audio cannot be captured.
- A2DP latency is 150-250 ms: fine for music, not for games.
- The headset microphone is telephone quality, and playback quality drops while it is in use.
- With the Wi-Fi driver active the chip is shared and audio may stutter.
- Raspberry Pi 3A+: Wi-Fi and Bluetooth share one power line (BT_WL_ON). A Wi-Fi driver that
  switches it off and on when it starts, as WiFiPi.device does, restarts the Bluetooth chip and
  Bluetooth stops. The package has a WiFiPi.device with that pulse removed
  (`patches/wifipi/`, upstream commit 1752e4f); the installer offers it and keeps the original
  as `wifipi.device.orig`. Drivers derived from WiFiPi need the same change.

## Troubleshooting

Run `BoingTooth INFO` and `BoingTooth LOG`. For Bluetooth problems record the traffic with
`BoingTooth SNOOP ON FILE=RAM:bt.btsnoop` and open the file in Wireshark. A report should
contain the Pi model, the output of `INFO` and the log.

## Programmers

The public interface is [include/devices/boingtooth.h](include/devices/boingtooth.h): open
`boingtooth.device` unit 0 with an `IOBTReq`, send commands, and wait for events with
`BTCMD_WAITEVENT`.

## Building

Needs Bebbo's `m68k-amigaos-gcc` (the Docker image `amigadev/crosstools:m68k-amigaos` has it),
`cmake` 3.14 or newer, `patch`, `sfdc` and the AHI developer files.

    git clone --recursive <this repository>
    cmake -B build -DCMAKE_TOOLCHAIN_FILE=cmake/m68k-amigaos.cmake \
          -DAHI_SDK_INCLUDE_DIR=<dir containing devices/ahi.h>
    cmake --build build -j
    cmake --install build --prefix out        # the archive layout, drawer out/BoingTooth

The archive includes the firmware files of `firmware/`. BTstack (`third_party/btstack`) is never modified: the patches in
`patches/btstack/` are applied to copies in the build tree. GitHub Actions builds every push
(`.github/workflows/build.yml`).

## License

BoingTooth's own code: MPL-2.0 ([LICENSE](LICENSE)). The binaries contain BTstack (non-commercial
use only), the Bluedroid SBC codec (Apache-2.0) and micro-ecc (BSD); their texts are shipped as
`LICENSE.BTstack`, `LICENSE.Apache-2.0` and `LICENSE.micro-ecc`.

The Bluetooth chip firmware files (`firmware/*.hcd`) are not MPL-2.0: they are unmodified and
distributed in object code form under the Cypress Wireless Connectivity Devices Driver EULA
([firmware/LICENSE.cypress](firmware/LICENSE.cypress)), for use with Cypress chips.

AI use: the code was written with AI assistance (Claude Code). It has been tested on real
hardware only on a Raspberry Pi 3A+ with a PiStorm in an Amiga 500: a Bluetooth mouse, audio through AHI
and the file exchange work. Sending a file to a phone, the file arrives but one phone answered the end
of the transfer with "unsupported media type" (still being looked at). Keyboards, pads and the
serial ports are not tested yet. Only measured results are listed here.
