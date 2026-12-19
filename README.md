# ColecoLoco

ColecoLoco is a portable C11 ColecoVision emulator core with a deterministic,
bounded machine. It is experimental. This repository contains the core, its
native tests, the original fixture generator, and a libretro adapter for
RetroArch and ES-DE. Released binaries are Linux x86_64.

**Preview status:** the libretro adapter is `0.8.0-preview.2`. It is not a
compatibility claim, not a public ABI promise, and not a retail-software
qualification. The core software version is `0.8.0`.

To embed the core in another host, see
[docs/native-api.md](docs/native-api.md). For a LibFuturo profile, which does
not exist yet, see [docs/libfuturo-onboarding.md](docs/libfuturo-onboarding.md).

## What works

- Full vendored Z80A CPU, 1 KiB RAM, and a deterministic machine.
- Graphics I and Graphics II VDP output, including sprites with fifth-sprite
  and pattern-bit collision status.
- Text (40x24 characters, no sprites) and Multicolor (64x48 color blocks, with
  sprites) output. Both follow the [TI TMS9918A data manual](https://www.bitsavers.org/components/ti/TMS9900/TMS9918A_TMS9928A_TMS9929A_Video_Display_Processors_Data_Manual_Nov82.pdf)
  and are not measured on hardware.
- The full sprite Y range: `$00–$DF` is a normal screen coordinate and only
  `$E0–$FF` is a negative top bleed-in.
- A declared 3-tone plus noise PSG model at 48 kHz mono PCM.
- Two standard logical controllers with directions, fire and keypad, plus the
  two extra Super Action fire buttons (purple and blue).
- Flat cartridges of any size from 1 to 32,768 bytes; reads at or above
  `$8000 + size` return `$FF`. This follows MAME's model and is not measured on
  hardware; what a real board returns above a 4 KiB chip is unverified.
- MegaCart cartridges of 64, 128, 256, 512 or 1024 KiB.
- Installed, relocated and archive-extracted native package proof.

## What is refused

The core refuses external video, mixed or illegal mode bits, mappers other
than MegaCart, non-admitted cartridge sizes, and unsupported profiles. A mode change that takes
two register writes can pass through a mixed setting, and a line that starts
between the two writes refuses the field. The R1 bit 7 4/16K VRAM selector is
accepted; the core models 16 KiB VRAM. A refused field presents black in the
libretro adapter and logs a warning. That is a refusal, not a compatibility
result.

## Linux x86_64 libretro preview

### Install

1. Download the release tarball and `SHA256SUMS` from GitHub Releases.
2. Verify the archive:
   ```sh
   shasum -a 256 -c SHA256SUMS
   ```
3. Copy `colecoloco_libretro.so` into RetroArch's `cores/` directory and
   `colecoloco_libretro.info` into RetroArch's `info/` directory. For ES-DE,
   point the ColecoVision system at the same RetroArch core.
4. Place an exactly **8,192-byte** ColecoVision BIOS named `colecovision.rom`
   in RetroArch's `system/` directory. **No BIOS is included.** You must supply
   a lawful copy. The adapter also tries `coleco.rom`, `bios.bin`,
   `coleco/bios.bin` and `firmware.bin`.
5. Load a cartridge (`.bin`, `.rom`, `.col` or `.cv`): a flat image of 1 to
   32,768 bytes, or a MegaCart image of 64, 128, 256, 512 or 1024 KiB. A
   truncated flat dump loads too.

The core name is `ColecoLoco`; the libretro core file is
`colecoloco_libretro.so`.

### Controls

| ColecoVision input | Controller | Keyboard (Port 1 only) |
| --- | --- | --- |
| P1/P2 directions | D-pad or left stick | No adapter binding |
| Left fire | B | No adapter binding |
| Right fire | A | No adapter binding |
| Purple fire, blue fire (Super Action) | L, R, while the keypad modifier is not held | No adapter binding |
| Keypad 0–9, `*`, `#` | Hold **L3**, then A/B/X/Y/L/R/L2/R2/D-pad | `0`–`9`, `*`, `#`, `-` or keypad multiply for `*`, and `=` for `#` |

The adapter reads the keyboard only for the keypad. Directions and fire come
from the RetroArch pad, so a keyboard reaches them only through RetroArch's own
keyboard-to-pad bindings.

Keypad 1 is **hold L3 + B** by default. The adapter normalizes opposite
directions and multiple keypad keys before calling the core, because the core
refuses those combinations. The keyboard keypad is the faithful path and is
**Port 1 only**; the L3 gamepad mapping is a convenience for Steam Deck and
other controllers. Physical controller wiring and multi-key keypad behavior are
not qualified.

L presses purple fire and R presses blue fire only while the keypad modifier is
not held; under the modifier they are keypad keys. The two buttons follow the
MAME and Gearcoleco models, are not measured on hardware, and are described in
[docs/native-api.md](docs/native-api.md).

#### Keypad options

The source tree and this preview ship three core options:

- `colecoloco_keypad_modifier` — `L3` (default), `R3` or `Disabled`.
- `colecoloco_keypad_layout` — `Shoulder` (default), `Select` or `Numeric`.
- `colecoloco_keypad_suppress` — `On` (default) or `Off`. When `On`, holding the
  modifier and selecting a keypad key sends only that keypad key with no
  direction or fire.

Hold the modifier, then press the listed button:

| Key | Shoulder (default) | Select | Numeric |
| --- | --- | --- | --- |
| 0 | A | A | Down |
| 1 | B | B | A |
| 2 | X | X | B |
| 3 | Y | Y | X |
| 4 | L | L | Y |
| 5 | R | R | L |
| 6 | L2 | Select | R |
| 7 | R2 | Start | L2 |
| 8 | Up | Up | R2 |
| 9 | Down | Down | Up |
| `*` | Left | Left | Left |
| `#` | Right | Right | Right |

At most one keypad key is submitted per port. If several are held, the lowest
key wins in the order 0,1,...,9,`*`,`#`. The keyboard `*`/`#` aliases are `*`,
`#`, `-` or keypad multiply for `*`, and `=` for `#`. On some layouts Shift+8
and Shift+3 arrive as keypad 8 and 3 rather than `*` and `#`.

#### Steam Deck, ES-DE and Steam Input collision checklist

See [docs/steamdeck-input.md](docs/steamdeck-input.md) for the full checklist,
the adapter's `input options` / `input active` / `keypad chord` diagnostics and
the one short physical check.

Before relying on the keypad chord:

- Confirm L3 and R3 are not bound to a RetroArch hotkey.
- Disable RetroArch's `input_menu_toggle_gamepad_combo`.
- Confirm Steam Input passes L3/R3 through to RetroArch.
- If the chord still does not reach the core, switch the modifier to `R3` or
  `Disabled` and use the keyboard path.

The completed observation is recorded privately and is not part of this public
document.

### Save states, rewind and cheats

The adapter implements `retro_serialize_size`, `retro_serialize` and
`retro_unserialize`. The state size is stable and exact: `retro_serialize_size`
returns `0` before a game is loaded and the core's exact envelope size after
load, and it does not grow across `retro_run` or `retro_reset`. Serialization is
allocation-free and returns `false` on a NULL or short buffer; unserialization
returns `false` on a NULL buffer, a wrong length, a different content identity or
any core refusal. A loaded state publishes fresh output, so the next field and
audio block are not stale.

New states are 8 bytes larger than states from 0.7.0. States saved by 0.7.0
are expected to load; this was not tried in a frontend. Older cores refuse new
states.

RetroArch owns the rewind buffer and calls serialize/unserialize; the core keeps
no rewind ring. The state is roughly 140 KiB, so RetroArch's default 20 MiB
rewind buffer holds roughly 140 states, or about two to three seconds at 59.92
fields per second. Raise `rewind_buffer_size` for a longer rewind window.

Cheats use the frontend's memory map. Only `RETRO_MEMORY_SYSTEM_RAM` is exposed:
1 KiB of system RAM through `retro_get_memory_data`/`retro_get_memory_size`.
`SAVE_RAM`, `RTC`, `VIDEO_RAM` and `ROM` return `NULL`/`0`; VRAM, firmware and
cartridge memory are never exposed. A RetroArch `.cht` entry addresses the flat
1 KiB span:

- `cheatN_address` is a flat decimal offset `0x0000`–`0x03FF` into system RAM
  (the guest sees the same bytes mirrored at `$6000`–`$7FFF`).
- `cheatN_value` is the decimal byte to write.
- Write `cheatN_handler = 1` and `cheatN_cheat_type = 1` for a
  RetroArch-handled raw RAM write. The `address` and `value` fields are
  decimal, not hexadecimal.

`handler = 0` (emulator-handled) cheats are ignored with one loud log, because
there is no core-side cheat engine. A RAM cheat changes guest state and therefore
later save states and replays. The core makes no netplay or runahead determinism
claim; `.info` declares `savestate_features = "serialized"`, not
`deterministic`.

### BIOS and content

- BIOS: exactly 8,192 bytes; supplied by you; never included in this repository
  or in a release artifact.
- Cartridges: flat 1 to 32,768 bytes and MegaCart 64/128/256/512/1024 KiB. SGM,
  ADAM, Atari expansion and other mappers are not supported.
- No protected BIOS, game or save bytes are committed or redistributed.

### Known limits

- Experimental preview; no retail compatibility, stock-BIOS qualification,
  physical-hardware, analog-audio or A/V-sync claim.
- No netplay or runahead determinism claim; the serialized state is host-local
  and not portable across schema versions or content changes.
- Flat sizes follow MAME's model and are not measured on hardware; behavior
  above a 4 KiB chip on a real board is unverified.
- External video and mixed mode fields are refused; the R1 bit 7 4/16K selector
  is accepted and the core models 16 KiB VRAM.
- Text and Multicolor output is not measured on hardware, and drawing a mode
  does not show that any game runs.
- Released binaries are Linux x86_64 only in this preview.
- The libretro adapter loads MegaCart images of 64, 128, 256, 512 or 1024 KiB,
  chosen by size alone. A 1 MiB file loads as MegaCart, although MAME treats a
  loose 1 MiB file as an X-in-1 multicart, which is not supported. A truncated
  dump whose length is one of the MegaCart sizes loads with the wrong fixed
  bank. No MegaCart game has been run and no MegaCart hardware measurement has
  been made. MegaCart behavior follows MAME and is not measured on hardware.
- Behavior revision 5 makes each PCM sample the average of the sound mix over
  its interval. It is a model of the digital output, not of analog sound, and
  is not measured on hardware. By computation from this rule, a period-1 tone
  is about 19 dB quieter than with one value per sample, but not silent;
  software that plays samples by stepping the volume of such a tone is
  affected, and no title was tested.
- Behavior revision 4 makes the first control-port write change the low VRAM
  address byte immediately.
- Behavior revision 3 changes two VDP behaviors: a register write sets the
  VRAM address with no read-ahead, and status bits 4-0 follow the last visited
  sprite entry. Both are model-derived and not measured on hardware. The sound
  noise generator did not change. F is set at the end of the last active line (tick 43776, line 192 dot 0) per the TI manual and Sean Young; the horizontal dot is not established by any source read and MAME sets F one line later; both are open unknowns. The noise start-up phase and sprite
  Y `$E0` are also open unknowns. A guest-observed oracle polls with a window of 43787 to 43835 ticks for the first observed F and an NMI counter 51 to 64 ticks after F, derived from Zilog instruction timings. Sources: the
  [TI TMS9918A data manual](https://www.bitsavers.org/components/ti/TMS9900/TMS9918A_TMS9928A_TMS9929A_Video_Display_Processors_Data_Manual_Nov82.pdf), the
  [Zilog Z80 User Manual](https://www.zilog.com/docs/z80/z80cpu_um.pdf) and the
  [MAME ColecoVision driver](https://github.com/mamedev/mame/blob/ca22ea616c031b9afeb5dad5533d419278c90c43/src/mame/coleco/coleco.cpp); see
  [docs/supported-behavior.md](docs/supported-behavior.md) and
  [docs/verification.md](docs/verification.md).
- Colors are the core's nominal palette, derived from the VDP data manual and
  not measured on any console or display.

## Owner probe

The release tarball also carries `colecoloco_probe`, a small statically linked
tool that checks your own BIOS and cartridge folder without a frontend. See
[docs/owner-probe.md](docs/owner-probe.md). The published `0.8.0-preview.2`
probe runs one no-input control and three held press trials per eligible
cartridge, and reports picture-change and non-zero PCM sample counts. A probe
built from this source also prints a `baseline` line for the BIOS alone and a
`window` line with the cartridge's `handoff` field and resolved press point;
the published `0.8.0-preview.2` probe does not contain those `baseline` and
`window` lines. These are model observations, not compatibility, playability or
audibility claims.

## Build from source

The library alone needs only a C11 compiler and CMake 3.21+:

```sh
cmake -S . -B build-library -DBUILD_TESTING=OFF -DCMAKE_BUILD_TYPE=Release
cmake --build build-library
```

The tests, the original fixtures and the libretro adapter also need Python
3.10+:

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
```

Libretro adapter:

```sh
make -C libretro
make -C libretro test
```

Windows support uses MinGW-w64. The core and adapter build and pass the adapter
tests on GitHub's Windows runner. They have **not been tried in a Windows
frontend**. Build from an MSYS2 UCRT64
shell, with these prerequisites:

```sh
pacman -Syu
pacman -S --needed make mingw-w64-ucrt-x86_64-gcc mingw-w64-ucrt-x86_64-python
make -C libretro CC=gcc        # colecoloco_libretro.dll
make -C libretro CC=gcc test   # adapter tests
```

No Windows binary is published, MSVC is not supported, and `tools/check.py` needs
POSIX.

The adapter test uses the original replacement firmware and Gem Grid fixture
generated by `fixtures/emit.py`; it needs no RetroArch, window or audio device.

## Release cadence

Releases happen at milestone boundaries: clean tree, tag, release notes and
`SHA256SUMS`. Patch releases are reserved for urgent fixes. Each release is
built and smoke-tested by CI before publication.

## License

Original ColecoLoco code is licensed under the Apache License, Version 2.0; see
`LICENSE`. The vendored Z80 core is zlib/libpng licensed (see
`third_party/NOTICE.z80`), and the libretro API header is MIT licensed (see
`libretro/libretro.h`). See `NOTICE` for the combined attribution.

## Reporting cartridge behavior

When reporting a cartridge, include the exact file size, the BIOS size, the
core version, the emulator log and what appeared on screen. Do not attach BIOS
or game bytes. A local observation is useful, but it is not a compatibility
claim.
