# BoingTooth – rules for contributors and AI coding agents

## Development method: design first, every file final

- BoingTooth is **not** developed feature by feature. The whole design is done first
  (`docs/STUDY.md`, then `docs/DESIGN.md`), and every file is written once, already in its
  final form with every planned feature.
- A file that already exists is changed **only** to fix a bug found by testing. Never change it
  to add a feature, never leave stubs, "TODO: later phase" markers or temporary files.
- Interfaces (headers in `include/`) are written first and complete; implementation files follow
  in dependency order.
- **Exception, second cycle (file exchange, approved 2026-12-10):** the files listed in
  `docs/STUDY-FILES.md` §7.2 are changed once, in final form, to add OBEX file exchange (decision
  X0; X15 adds the preferences files of §7.2, approved the same day). No other existing file
  changes for it, and the rule above applies again afterwards.
- Hardware unknowns are handled in code from the start (read the device tree, try DMA and fall
  back to polling, pick the interrupt controller by SoC: legacy on Pi 3, GIC on Pi 4). Tests decide which
  branch runs; they must not require rewriting a file.

## Emu68 rules

BoingTooth runs under Emu68 and must follow Emu68's `AGENTS.md`: pure 68k AmigaOS code only,
no ARM code, no new opcodes or `MOVEC` registers, no hardware emulation, no virtual devices,
no EL2, no core changes. It talks only to real Raspberry Pi hardware (PL011 UART, GPIO, DMA)
and to existing Emu68-tools components (`mailbox.resource`, `devicetree.resource`,
`gic400.library`). Never read or reuse code from aga-storm or RGB2RTG.

## Language and style

Everything is in English: code, comments, documentation. The project is written to be proposed to
Emu68-tools: use its toolchain (Bebbo m68k-amigaos-gcc, `amigadev/crosstools` CI), its CMake layout
and its style. License of our code: MPL-2.0. Minimum OS: AmigaOS 3.1. The decisions are in
`docs/STUDY.md` §2; do not change them without the user.

## BTstack

The host stack is BTstack, a git submodule in `third_party/btstack`, pinned to one commit.
- **Never modify files under `third_party/btstack`.** Adapt in our port layer (`src/port/`).
  A BTstack bug that blocks us is fixed with a `.patch` in `patches/btstack/`, which the build
  applies to a copy of the file in the build tree (STUDY D17).
- BTstack's license allows only non-commercial use; the combined package inherits that. Keep
  BTstack's license file and notices in every distribution.
- Moving the pin is a deliberate, separate change.

## Testing

The only test board available is a Raspberry Pi 3A+. Code must work on every Pi model with
Bluetooth; models that were not tested are listed as untested. Report only results that were
actually measured.
