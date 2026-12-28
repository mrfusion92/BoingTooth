# BoingTooth

Bluetooth for classic Amiga computers with a PiStorm and Emu68.

BoingTooth uses the Bluetooth chip that is already on the Raspberry Pi. It is plain 68k
AmigaOS software: it needs no ARM code, no virtual hardware and no changes to Emu68.

With it you can use:

- **keyboards, mice and gamepads** (classic Bluetooth and Bluetooth LE). They work like the
  Amiga's own devices, and gamepads can also act as CD32 pads;
- **headphones and headsets**: sound from AHI programs, the headset's play/pause keys and its
  microphone;
- **a Bluetooth serial port** (`btserial.device`, which works like `serial.device`);
- **file exchange** with phones and computers: you can receive files and send them.

> **Non-commercial use only.** BoingTooth includes BTstack (BlueKitchen GmbH). Its license
> allows only personal, non-commercial use. BoingTooth may not be sold, and it may not be bundled
> with products or SD card images that are sold, unless BlueKitchen grants a commercial license.
> See [License](#license).

## Contents

- [Status](#status)
- [Requirements](#requirements)
- [Installation](#installation)
- [Getting started](#getting-started)
- [Preferences](#preferences)
- [Commands](#commands)
- [Limits](#limits)
- [Known problems](#known-problems)
- [Troubleshooting](#troubleshooting)
- [For programmers](#for-programmers)
- [Building](#building)
- [License](#license)

## Status

The current release is **2.4** ([Releases](https://github.com/mrfusion92/BoingTooth/releases)).

The table lists only results that were actually measured.

| Raspberry Pi | Result |
|---|---|
| 3A+ | Works (PiStorm in an Amiga 500 and an Amiga 2000). Tested: Bluetooth mouse, audio through AHI, file exchange, reconnecting a paired device, `STOP` and `START` again in the same boot (2.2), mouse and music together with Wi-Fi active (2.3). Not tested yet: keyboards, gamepads, the serial port. |
| 4B, CM4 | Bluetooth starts and the chip works (AmigaOS 3.9, Emu68 1.1.0-beta.2; measured on a build of the fix that is in 2.1). Pairing a device is not tested yet. Needs 2.1 or newer: 2.0 stops with `no PL011 ... (part 0x000)`. `START` after `STOP` in the same boot failed up to 2.1.1 ([#3](https://github.com/mrfusion92/BoingTooth/issues/3)); 2.2 contains a fix that is not tested yet on these models. |
| CM5 Lite | Works since 2.4, still experimental. Needs an Emu68 with BCM2712 support: 26.0 or newer, or an earlier test build. The start with the address map of Emu68 26.0 was confirmed on a test build of 2.4. Reported by the author of the port ([#6](https://github.com/mrfusion92/BoingTooth/issues/6)), on a branch based on 2.2 and an earlier Emu68 test build: firmware load, 3 Mbaud, pairing, audio through AHI to two speakers. |
| 5, CM5, 500 | Not tested. Same experimental support as the CM5 Lite. |
| 3B, 3B+, Zero 2 W | Not tested. |

If you test a model or a device type marked "not tested", please report the result in an
[issue](https://github.com/mrfusion92/BoingTooth/issues).

## Requirements

- A PiStorm with Emu68. BoingTooth does nothing on other CPU cards.
- A Raspberry Pi with Bluetooth (see the table above).
- AmigaOS 3.1 (Kickstart 40) or newer.
- AHI 4 or newer, if you want audio.

The package includes the firmware for the Bluetooth chip.

## Installation

Download `BoingTooth-X.Y.lha` (or `.zip`) from [Releases](https://github.com/mrfusion92/BoingTooth/releases) and unpack it.

### With the Installer

Double-click `Install-BoingTooth`. It:

1. asks you to accept the BTstack license (non-commercial use);
2. copies `boingtooth.device` and `btserial.device` to `DEVS:`, and the chip firmware to
   `DEVS:Firmware/BoingTooth/`;
3. copies the AHI driver to `DEVS:AHI/` and its mode file to `DEVS:AudioModes/`. It skips this
   step if AHI is not installed;
4. copies `C:BoingTooth`, `C:BTObex` and `SYS:Prefs/BoingTooth`;
5. asks which drawer receives files (default `SYS:BTInbox`), and whether to start the file
   exchange at boot;
6. offers its own version of WiFiPi.device, if WiFiPi.device is installed (see [Limits](#limits));
7. copies the documents to a drawer that you choose (default `SYS:Docs/BoingTooth`);
8. offers to add these lines to `S:User-Startup` (the second and third only if you chose to
   start the file exchange at boot):

       C:BoingTooth START QUIET
       Run >NIL: Stack 16384 +
       C:BTObex SERVE

   The `+` at the end of the second line continues the command on the next line.

Reboot when it is done.

### By hand

From the unpacked `BoingTooth` drawer:

| Copy | To |
|---|---|
| `Devs/boingtooth.device`, `Devs/btserial.device` | `DEVS:` |
| `Devs/Firmware/BoingTooth/` (all files) | `DEVS:Firmware/BoingTooth/` |
| `Devs/AHI/boingtooth.audio` (only with AHI) | `DEVS:AHI/` |
| `Devs/AudioModes/BOINGTOOTH` (only with AHI) | `DEVS:AudioModes/` |
| `C/BoingTooth`, `C/BTObex` (+ `.info`) | `C:` |
| `Prefs/BoingTooth` (+ `.info`) | `SYS:Prefs/` |
| `Docs/btserial.config` | `ENVARC:BoingTooth/` |

Create the drawer `ENVARC:BoingTooth` if it does not exist. Then add the lines shown above to
`S:User-Startup`. Received files go to `SYS:BTInbox`; create that drawer, or choose another one
in `SYS:Prefs/BoingTooth` → File exchange...

Bluetooth devices work only after `S:User-Startup` has run. They do not work in the early
startup menu.

## Getting started

1. Open `SYS:Prefs/BoingTooth`.
2. Put the device in pairing mode, then press **Search**.
3. Select the device in the list and press **Pair**. Depending on the device, a window asks you
   to confirm a number, type a code on the keyboard, or enter a PIN.

Paired devices connect again by themselves after a reboot. A keyboard may need a key press first.

## Preferences

`SYS:Prefs/BoingTooth`. **Save** keeps the settings after a reboot (`ENVARC:`); **Use** keeps
them only until the next reboot.

In the list, connected devices show their signal as one to three bars (weak, fair, good), followed by the
battery charge if the device reports it.

- **Device...**: settings of the selected device:
  - its alias, and whether it connects automatically and is trusted (trusted devices can send
    files without asking);
  - whether it is used as an input device;
  - for gamepads: which pad port it uses and its button layout;
  - for mice: swap the buttons, invert the wheel;
  - for keyboards: **Ctrl+Alt+Del reboots**. This is on by default: Ctrl + Alt + Del on the
    Bluetooth keyboard reboots the Amiga. Switch it off here if you do not want that;
  - for headphones: whether they are the default audio output, and their **Volume**. It is the
    headphones' own volume, which BoingTooth leaves as it is when they connect; moving the slider
    changes it at once. The slider is ghosted while the headphones are not connected, and for
    headphones that cannot be controlled this way: use their buttons or the volume in AHI.
- **Settings...**: global settings:
  - the Amiga's Bluetooth name, and whether it is visible to other devices at startup and for
    how long;
  - reconnecting paired devices, mouse speed, how pairing is confirmed, audio quality;
  - for troubleshooting: transport, UART speed, task priority, log level, HCI log.
- **File exchange...**: settings for receiving files: the drawer that receives them, who may
  send files, the maximum size and the AppIcon (off by default: a "Bluetooth" icon on
  Workbench; files dropped on it are sent). You can also start and stop receiving here.

## Commands

### `C:BoingTooth`: start, stop, information

    BoingTooth START [WAIT] [TIMEOUT=n] [QUIET] [BAUD=n] [FIRMWARE=file] [SNOOP]
                     [BTLOG=mask] [RESET] [NOPARK] [NODMA] [NOIRQ] [NOFLOW]
    BoingTooth STOP [FORCE]
    BoingTooth INFO
    BoingTooth LOG [FOLLOW] [TO=file] [LEVEL=error|warn|info|debug]
    BoingTooth SNOOP ON|OFF [FILE=path]

- `START` starts Bluetooth. With `WAIT`, the command waits until the chip is ready (at most
  `TIMEOUT` seconds, default 15). The other options are for troubleshooting.
- `STOP` stops Bluetooth.
- `INFO` shows the Pi model, the chip and its firmware, the Bluetooth address, the UART, the
  traffic counters, and the paired devices with the signal of the connected ones.
- `LOG` shows the log. `SNOOP` records the Bluetooth traffic to a file that Wireshark can open.

Return codes: 0 ok, 5 warning, 10 error, 20 the device cannot be opened.

### `C:BTObex`: file exchange

    BTObex SERVE [INBOX=dir]
    BTObex SEND TO=device FILES=file... [QUIET]
    BTObex STOP
    BTObex SETTINGS

- `SERVE` receives files and runs in the background, usually started from `S:User-Startup`. It
  needs a 16 KB stack (`Stack 16384`).
  - Phones and computers find the Amiga as "BoingTooth Object Push", and their "Send via
    Bluetooth" puts the file in the inbox drawer.
  - Trusted devices can send files without asking. For other devices, the Amiga asks you
    first.
  - On Workbench, `SERVE` adds a **Bluetooth** menu with two items (on AmigaOS 3.1 they are in
    the Tools menu). "Send to Bluetooth device..." sends the selected icons; with none
    selected (or with a Workbench replacement such as Directory Opus) it asks for the files.
  - `SERVE` never keeps Bluetooth running: `BoingTooth STOP` still stops Bluetooth. `SERVE`
    then waits, and receives again after the next `BoingTooth START`.
- `SEND` sends files to a paired device. `TO` is the device's name, its alias, the start of
  either, or its address.
- `STOP` ends `SERVE`.
- `SETTINGS` opens the preferences at the File exchange window. Double-clicking the AppIcon does
  the same.

The settings are in `ENVARC:BoingTooth/BTObex.prefs`. Return codes as for `C:BoingTooth`.

Only sending single files is supported (OBEX Object Push). You cannot browse the folders of
another device (OBEX File Transfer).

### Bluetooth serial port

The units of `btserial.device` are set up in `ENVARC:BoingTooth/btserial.config`. A sample with
comments is in [install/btserial.config](install/btserial.config).

## Limits

- **Games and demos that use the hardware directly** (most of them, WHDLoad included) read the
  keyboard and joysticks from the Amiga's own hardware, not through AmigaOS, so Bluetooth devices
  do not work there. They work on Workbench and in programs that use AmigaOS. Gamepads also
  work in games that use `lowlevel.library`.
- **Mouse wheel**: it is sent as NewMouse events. MUI programs scroll with it. Workbench and
  other programs need a commodity such as FreeWheel (Aminet `util/mouse`).
- **Audio**: only programs that play through AHI. Sound played directly through Paula cannot
  be sent to Bluetooth. Audio arrives 150-250 ms late: fine for music, not for games.
- **Bluetooth LE keyboards and mice**: when one reconnects, what you type in the first moment is
  lost while its services are read again. Classic Bluetooth devices that have been connected once
  work from the first key.
- **Headset microphone**: telephone quality. While it is in use, playback quality drops too.
- **Wi-Fi**: Wi-Fi and Bluetooth share the same chip. With a Wi-Fi driver active, audio may
  stutter; since 2.3 it played without gaps in a test on a Pi 3A+. A 5 GHz network, on the models that have it, leaves the 2.4 GHz band to Bluetooth.
- **Raspberry Pi 3A+ and WiFiPi.device**: on the 3A+, Wi-Fi and Bluetooth share one power line.
  WiFiPi.device switches that line off and on when it starts, and that stops Bluetooth. The
  package includes a WiFiPi.device without that step (`patches/wifipi/`, based on upstream
  commit 1752e4f). The Installer offers it, and keeps the original as `wifipi.device.orig`.
  Drivers derived from WiFiPi need the same change.
- **Not included**: the Amiga as a Bluetooth speaker (A2DP sink).

## Known problems

- Up to 2.1, `BoingTooth START` (with or without `WAIT`) does not return if the start fails at
  once, and the process may stay in memory until a reset
  ([#1](https://github.com/mrfusion92/BoingTooth/issues/1)). 2.1.1 and later contain a fix that
  is not tested yet in that case.
- Up to 2.1.1, `BoingTooth START` after `BoingTooth STOP` in the same boot fails
  ([#3](https://github.com/mrfusion92/BoingTooth/issues/3)), and `STOP` can crash when a paired
  headset connects or fails to connect at that moment. Both are fixed in 2.2 (tested on a Pi 3A+).
- When a file is sent to a phone, the file arrives, but one phone reported "unsupported media
  type" at the end of the transfer.

## Troubleshooting

1. `BoingTooth INFO` shows whether Bluetooth is running and the chip is working.
2. `BoingTooth LOG` shows what went wrong. For more detail, set Log level to Debug in
   Settings...
3. For problems with a particular device, record the Bluetooth traffic with
   `BoingTooth SNOOP ON FILE=RAM:bt.btsnoop` and open the file in Wireshark.

When you report a problem, include the Raspberry Pi model, the output of `BoingTooth INFO` and
the log.

## For programmers

The public interface is [include/devices/boingtooth.h](include/devices/boingtooth.h). Open
`boingtooth.device` unit 0 with an `IOBTReq`, send commands, and wait for events with
`BTCMD_WAITEVENT`.

The design documents are in [docs/](docs/): [STUDY.md](docs/STUDY.md) (decisions),
[DESIGN.md](docs/DESIGN.md) (structure) and [TESTPLAN.md](docs/TESTPLAN.md) (tests).

## Building

You need:

- `m68k-amigaos-gcc` 16.2 from
  [AmigaPorts](https://github.com/AmigaPorts/m68k-amigaos-gcc), the compiler that GitHub Actions
  uses. It includes `sfdc`;
- CMake 3.14 or newer and `patch`;
- the AHI developer files.

To build the compiler from source (no container needed; its
[manual](https://github.com/AmigaPorts/m68k-amigaos-gcc/blob/master/doc/build.md) lists the
packages it needs):

    git clone https://github.com/AmigaPorts/m68k-amigaos-gcc
    cd m68k-amigaos-gcc
    make update
    make -j$(nproc) binutils gcc sfdc ndk libnix libgcc PREFIX=$HOME/m68k-amigaos
    make sdk-ahi                              # the AHI developer files

The Docker image `amigadev/crosstools:m68k-amigaos` has the same compiler ready to use.

To build BoingTooth:

    git clone --recursive <this repository>
    cd BoingTooth
    cmake -B build -DCMAKE_TOOLCHAIN_FILE=cmake/m68k-amigaos.cmake \
          -DM68K_TOOLCHAIN_PATH=$HOME/m68k-amigaos \
          -DAHI_SDK_INCLUDE_DIR=$HOME/m68k-amigaos/m68k-amigaos/include
    cmake --build build -j
    cmake --install build --prefix out        # the archive layout, in out/BoingTooth

BTstack (`third_party/btstack`) is never modified: the build applies the patches in
`patches/btstack/` to copies of the files in the build tree.

GitHub Actions builds every push (`.github/workflows/build.yml`). A tag `vX.Y` creates a release
with `BoingTooth-X.Y.lha` and `.zip`.

## License

- BoingTooth's own code: MPL-2.0 ([LICENSE](LICENSE)).
- The program files also contain BTstack (non-commercial use only), the Bluedroid SBC codec
  (Apache-2.0) and micro-ecc (BSD). Their license texts are included as `LICENSE.BTstack`,
  `LICENSE.Apache-2.0` and `LICENSE.micro-ecc`.
- The Bluetooth chip firmware (`firmware/*.hcd`) is not MPL-2.0. It is included without changes,
  under the Cypress Wireless Connectivity Devices Driver EULA
  ([firmware/LICENSE.cypress](firmware/LICENSE.cypress)), for use with Cypress chips.

BoingTooth was written with AI assistance (Claude Code).
