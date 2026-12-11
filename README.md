# ColecoLoco

ColecoLoco is a portable C11 ColecoVision emulator core with a deterministic,
bounded machine. It is experimental. This repository contains the core, its
native tests, the original fixture generator, and a Linux x86_64 libretro
adapter for RetroArch and ES-DE.

**Preview status:** the libretro adapter is `0.2.0-preview.3`. It is not a
compatibility claim, not a public ABI promise, and not a retail-software
qualification. The core software version is `0.2.0`.

## What works

- Full vendored Z80A CPU, 1 KiB RAM, and a deterministic machine.
- Graphics I and Graphics II VDP output, including sprites with fifth-sprite
  and pattern-bit collision status.
- The full sprite Y range: `$00–$DF` is a normal screen coordinate and only
  `$E0–$FF` is a negative top bleed-in.
- A declared 3-tone plus noise PSG model at 48 kHz mono PCM.
- Two standard logical controllers with directions, fire and keypad.
- Flat cartridges of exactly 8,192, 16,384, 24,576 or 32,768 bytes; reads at or
  above `$8000 + size` return `$FF`.
- Installed, relocated and archive-extracted native package proof.

## What is refused

The core refuses Text and Multicolor modes, external video, mixed or illegal
mode bits, mappers, non-admitted cartridge sizes, and unsupported profiles. The
R1 bit 7 4/16K VRAM selector is accepted; the core models 16 KiB VRAM. A refused
field presents black in the libretro adapter and logs a warning. That is a
refusal, not a compatibility result.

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
5. Load a flat cartridge (`.bin`, `.rom`, `.col` or `.cv`) whose size is exactly
   8,192, 16,384, 24,576 or 32,768 bytes.

The core name is `ColecoLoco`; the libretro core file is
`colecoloco_libretro.so`.

### Controls

| ColecoVision input | Controller | Keyboard (Port 1 only) |
| --- | --- | --- |
| P1/P2 directions | D-pad or left stick | Arrow keys or WASD |
| Left fire | B | `Z` or Left Ctrl |
| Right fire | A | `X` or Right Ctrl |
| Keypad 0–9, `*`, `#` | Hold **L3**, then A/B/X/Y/L/R/L2/R2/D-pad | `0`–`9`, `*`, `#`, `-` or keypad multiply for `*`, and `=` for `#` |

Keypad 1 is **hold L3 + B** by default. The adapter normalizes opposite
directions and multiple keypad keys before calling the core, because the core
refuses those combinations. The keyboard keypad is the faithful path and is
**Port 1 only**; the L3 gamepad mapping is a convenience for Steam Deck and
other controllers. Physical controller wiring and multi-key keypad behavior are
not qualified.

#### Keypad options (next preview, source)

The source tree adds three core options for the next preview; the published
`0.2.0-preview.3` artifact predates them.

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

### BIOS and content

- BIOS: exactly 8,192 bytes; supplied by you; never included in this repository
  or in a release artifact.
- Cartridges: flat 8/16/24/32 KiB only. Megacart, SGM, ADAM, Atari expansion and
  other mappers are not supported.
- No protected BIOS, game or save bytes are committed or redistributed.

### Known limits

- Experimental preview; no retail compatibility, stock-BIOS qualification,
  physical-hardware, analog-audio or A/V-sync claim.
- No save states or rewind; `retro_serialize` returns false.
- Text, Multicolor and external video fields are refused; the R1 bit 7 4/16K
  selector is accepted and the core models 16 KiB VRAM.
- The libretro adapter is Linux x86_64 only in this preview. The native macOS
  viewer is a separate, paused milestone.
- The RGB565 palette is a documented host-side approximation, not a
  hardware-calibrated colour measurement.

## Build from source

Requirements: C11 compiler, CMake 3.21+, Python 3.10+ for fixture generation.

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
