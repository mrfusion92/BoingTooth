# BoingTooth

Bluetooth for classic Amiga computers accelerated with PiStorm + Emu68.

BoingTooth drives the Raspberry Pi's own Bluetooth controller (BCM43xx, HCI over UART)
from **pure 68k AmigaOS code**. It needs nothing from Emu68 beyond what every 68k
driver already uses: no ARM-side code, no virtual hardware, no new control registers.

Status: study and decisions done; full design next. See [docs/STUDY.md](docs/STUDY.md).
