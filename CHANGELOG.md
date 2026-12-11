# Changelog

## 0.3.0-preview.1 — 2026-12-11

Add save states, rewind and a truthful frontend memory map.

- Core `0.3.0` adds `cv_machine_get_state_size`, `cv_machine_save_state` and
  `cv_machine_load_state` into caller-owned storage, plus a borrowed mutable
  1 KiB system-RAM span (`cv_machine_get_memory_span`, `CV_CAP_RAM_WRITE`).
- The state is a fixed-width little-endian envelope with FNV-1a content identity,
  CRC-32 integrity, a canonical PSG sample block and a two-pass
  validate-then-commit loader; every refusal leaves the live machine
  byte-identical and a loaded state publishes fresh output.
- Adapter `0.3.0-preview.1` implements `retro_serialize_size`,
  `retro_serialize`, `retro_unserialize`, `retro_get_memory_data` and
  `retro_get_memory_size` for `RETRO_MEMORY_SYSTEM_RAM` only. The callbacks are
  allocation-free, return `false` on refusal and never expose VRAM, firmware or
  cartridge memory.
- `retro_cheat_set` logs one loud refusal explaining that only RetroArch-handled
  raw RAM cheats (`handler = 1`) work, that only 1 KiB of system RAM at offsets
  `0x0000`–`0x03FF` is exposed, and that there is no core-side cheat engine.
- Document save states, rewind, the `.cht` decimal address/value convention,
  rewind sizing and the no-netplay/runahead claim boundary.
- No protected BIOS, ROM or save bytes are included.

## 0.2.0-preview.3 — 2026-12-10

Fix lower-half sprite loss. The TMS9918A sprite Y is the top minus one:
`$00–$DF` is a normal screen coordinate, and only `$E0–$FF` is a negative top
bleed-in. The core used a `0x80` mask, so every sprite at `$80–$DF` was treated
as negative and hidden — the Donkey Kong Mario, Q*bert and low-altitude Zaxxon
symptoms from the Deck clips.

- Correct the sprite Y range in the C renderer and the independent Python oracle.
- Add a lower-half Y regression (`$90` and `$BE`) and re-emit the frozen
  manifests.
- Keep the preview.2 stock-BIOS 16K selector fix.
- No protected BIOS, ROM or save bytes are included.

## 0.2.0-preview.2 — 2026-12-10

Fix the stock-BIOS boot blocker: R1 bit 7 is the 4/16K VRAM selector, where 1
selects the ColecoVision's normal 16 KiB VRAM. The core previously required bit
7 = 0 and refused every BIOS field as "4 KiB VRAM", leaving the display black.

- Accept the 4/16K selector; the core models 16 KiB VRAM.
- Add a BIOS-style R1=$C0 Graphics I regression test and a 16K display-off
  backdrop test.
- Keep Text, Multicolor and external video refusals unchanged.
- Correct the libretro refusal warning and docs.
- No protected BIOS, ROM or save bytes are included.

## 0.2.0-preview.1 — 2026-12-10

First public Linux x86_64 libretro preview.

- Deterministic C11 core: vendored Z80A, 1 KiB RAM, Graphics I and II, sprites
  with fifth-sprite and collision status, declared PSG/PCM, two standard
  logical controllers and flat 8/16/24/32 KiB cartridges.
- Libretro adapter: RGB565 video from the core's index-8 frame, S16 mono to
  stereo audio, keyboard and gamepad controller/keypad mapping, and honest
  black-frame refusals for unsupported modes.
- Headless adapter smoke test: four fields, 3,204 audio frames, non-black
  TITLE, no RetroArch or display required.
- Requires an exactly 8,192-byte ColecoVision BIOS supplied by the user. No
  BIOS, retail cartridge or save bytes are included.
- No save states. No retail compatibility, stock-BIOS, physical-hardware,
  analog-audio or A/V-sync claim.
