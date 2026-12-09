# Bluetooth firmware patches

These are the Broadcom/Cypress controller patch files used by the Raspberry Pi, unmodified,
from <https://github.com/RPi-Distro/bluez-firmware> commit
`924fde7d1f0613d796e4512ac44ac33e4b91c4e3` (`debian/firmware/broadcom/`).

| File | Chip (LMP subversion) | Boards | SHA-256 |
|---|---|---|---|
| `BCM43430A1.hcd` | 0x2209 | Pi 3B, Zero W | `c096ad4a5c3f06ed7d69eba246bf89ada9acba64a5b6f51b1e9c12f99bb1e1a7` |
| `BCM43430B0.hcd` | 0x410C | Zero 2 W | `338c2c6631131f516bfc7e64ef0872bd0402e1f98ef9d0c900eef0c814d90a25` |
| `BCM4345C0.hcd` | 0x6119 | Pi 3A+, 3B+, 4B, CM4 | `51c45e77ddad91a19e96dc8fb75295b2087c279940df2634b23baf71b6dea42c` |
| `BCM4345C5.hcd` | 0x6606 | Pi 400 | `fb9f4ec2df5301bd35f416384e103c012c5983024c49aa72fbbaf90177512caa` |

They are **not** covered by BoingTooth's MPL-2.0. They are distributed in object code form under
the Cypress Wireless Connectivity Devices Driver EULA (`LICENSE.cypress`), which allows
reproduction and distribution in object code form solely for use with Cypress integrated
circuits — the Bluetooth chips these files are made for. They must stay unmodified and must be
shipped together with `LICENSE.cypress`. The installer copies them to `DEVS:Firmware/BoingTooth/`.
