# Changelog

## 0.8.0-preview.2 — 2026-12-18

- Core `0.8.0`; behavior revision 5 is unchanged. A host pinned to an exact
  version must change its request.
- The owner probe folder scan now runs one no-input control and three held
  press trials (left fire, keypad 1, keypad 2) per eligible cartridge, and
  reports picture-change and non-zero PCM sample counts. The existing `row`
  line is unchanged; new `audio` and `press` lines follow it, and the summary
  gains `nonsilent`, `responded` and `trials`. These are model observations,
  not compatibility, playability or audibility claims.
- `--press-after N` overrides the adaptive press point, and `--no-input` keeps
  a control-only scan. The header prints the resolved `press_after`.
- The rungs are proven by named failing mutations and a press-enabled
  paste-safety case. The owner how-to and verification docs describe the new
  fields and their limits.
- The published `0.8.0-preview.1` probe does not contain these rungs; use the
  `0.8.0-preview.2` probe or a build from this source.

### Unreleased baseline and press window

- The folder scan now prints a `baseline` line after a found BIOS. It describes
  a run of the same BIOS and frame budget with a built-in original one-byte
  cartridge that never starts, and no input: the first field that drew a visible
  pixel and the non-zero PCM sample count.
- Each eligible cartridge also gets a `window` line with `handoff` and the
  resolved `press_after`. The default header prints `press_after=auto`; the
  per-cartridge point resolves to `handoff + 2` when it fits.
- Each `press` line also carries `cart_changed` and `cart_first`, and
  `responded` counts a trial only when both `changed` and `cart_changed` are
  non-zero.
- These are model observations, not compatibility, playability or audibility
  claims.
- The published `0.8.0-preview.2` probe does not contain the `baseline` or
  `window` lines or the `cart_changed` fields, so a build from this source is
  needed.

## 0.8.0-preview.1 — 2026-12-17

- Core `0.8.0`. A host pinned to an exact version must change its request.
- Adds a MinGW-w64 build of the core and libretro adapter for Windows. A release
  depends on a Windows job that runs the adapter tests on GitHub's runner. It was
  not tried in a Windows frontend. No Windows binary is published.
- On Windows, the adapter opens BIOS and cartridge files by their UTF-8 path, so
  that paths with non-ASCII characters load.
- Flat cartridges of 1 to 32,768 bytes now load, in the core, the libretro
  adapter and the owner probe; a truncated dump loads too. Addresses past the
  end read `$FF`. This follows MAME's model and is not measured on hardware;
  what a real board returns above a 4 KiB chip is unverified.
- The libretro adapter now resends the rest of an audio batch the frontend
  accepts only in part, and stops when none is accepted.
- The owner probe folder scan skips names that start with `.`, such as
  `.DS_Store`, and counts them as `skipped_other`.
- Adds `CV_FIRE_PURPLE` and `CV_FIRE_BLUE`, the two extra buttons of the Super
  Action controller, on both ports.
- In the libretro adapter, L presses purple and R presses blue unless the
  keypad modifier is held.
- Behavior revision 5: each PCM sample is now the average of the sound mix over
  its interval instead of one instantaneous value, which lowers modelled
  aliasing. Audio output bytes change. It is a model, not measured on
  hardware. By computation from this rule, a period-1 tone is about 19 dB
  quieter than with one value per sample, but not silent; software that plays
  samples by stepping the volume of such a tone is affected, and no title was
  tested.
- Save states: new states use schema 3 (flat) or 4 (MegaCart) and are 8 bytes
  larger. Schema 1 and 2 states still load; after such a load at most the first
  audio sample differs from an uninterrupted run. Cores before 0.8.0 refuse
  new states. One 0.7.0 state from a blank cartridge was loaded once, before
  averaged audio was added.
- The two buttons follow the MAME and Gearcoleco models and are not measured on
  hardware. See the [native API](docs/native-api.md#two-standard-controller-snapshots).

## 0.7.0-preview.1 — 2026-12-16

- Core `0.7.0`.
- The libretro adapter loads MegaCart images of 64, 128, 256, 512 or 1024 KiB,
  chosen by size alone. A 1 MiB file loads as MegaCart, although MAME treats a
  loose 1 MiB file as an X-in-1 multicart, which is not supported. A truncated
  dump whose length is one of the MegaCart sizes loads with the wrong fixed
  bank. No MegaCart game has been run and no MegaCart hardware measurement has
  been made.
- MegaCart behavior follows MAME and is not measured on hardware.
- Save states: flat cartridges keep schema 1 unchanged; MegaCart sessions use
  schema 2.
- Behavior revision 4: the first control-port write changes the low VRAM
  address byte immediately.
- The owner probe runs the MegaCart sizes.
- Adds [Signal Relay](docs/signal-relay.md), an original two-player cartridge
  with a headless native consumer.
- Adds an opt-in headless Gem Grid replay for libretro.

## 0.6.0-preview.1 — 2026-12-15

Change two VDP behaviors, fix a misleading adapter log line and ship the owner probe.

- Core `0.6.0` has behavior revision `3`. A register write sets the VRAM address
  from the stored first byte and the low six bits of the second byte, with no
  read-ahead. Status bits 4-0 follow the index of the last sprite-attribute
  entry the line's scan visited while 5S is clear. Both are model-derived and
  not measured on hardware.
- The sound noise generator did not change. The cross-check against the
  [SMS Power SN76489 analysis](https://www.smspower.org/Development/SN76489?from=Development.PSG) found the same 15 bits with taps 0 and 1,
  and a difference of one shift of noise start-up phase that was computed
  locally, not measured.
- F is set at the end of the last active line (tick 43776, line 192 dot 0) per the TI manual and Sean Young; the horizontal dot is not established by any source read and MAME sets F one line later; both are open unknowns. The noise start-up phase and sprite Y `$E0` are also open unknowns.
- A guest-observed oracle polls with a window of 43787 to 43835 ticks for the first observed F and an NMI counter 51 to 64 ticks after F, derived from Zilog instruction timings.
- Sources: the [TI TMS9918A data manual](https://www.bitsavers.org/components/ti/TMS9900/TMS9918A_TMS9928A_TMS9929A_Video_Display_Processors_Data_Manual_Nov82.pdf), the
  [Zilog Z80 User Manual](https://www.zilog.com/docs/z80/z80cpu_um.pdf) and the
  [MAME ColecoVision driver](https://github.com/mamedev/mame/blob/ca22ea616c031b9afeb5dad5533d419278c90c43/src/mame/coleco/coleco.cpp). Details are in
  [docs/supported-behavior.md](docs/supported-behavior.md) and
  [docs/verification.md](docs/verification.md).
- The save-state schema stays 1, and states saved by `0.3.0`, `0.4.0` and `0.5.0`
  load. A state saved before behavior revision 3 keeps its stored status bits
  4-0 on load, and the next scanned line rewrites them while 5S is clear. A
  pending register write completes from the stored latch. The older-state tests
  load states of that shape built through the current code, and no older binary
  is run.
- A host that asks for exact version `0.5.0` must change its request.
- Adapter `0.6.0-preview.1` logs the first non-black pixel line only for a drawn
  pixel (palette index above 1), so an all-black frame no longer reports one.
  The adapter tests now check Text and Multicolor pixels.
- The release tarball now carries a statically linked `colecoloco_probe`,
  `docs/owner-probe.md` and `THIRD-PARTY-NOTICES.md`. The package script checks
  that the probe is statically linked, that every required file exists and that
  every relative link in the packaged documents resolves. The CI artifact action
  is pinned to a commit.
- Not claimed: no retail compatibility. This release has not been tried in
  RetroArch or on a Steam Deck, and the probe has run only on original synthetic
  folders.

## 0.5.0-preview.1 — 2026-12-15

Draw the Text and Multicolor display modes.

- Core `0.5.0` draws Text (40x24 characters, two colors, no sprites) and
  Multicolor (64x48 color blocks, with sprites). The expected pixels are derived
  from the [TI TMS9918A data manual](https://www.bitsavers.org/components/ti/TMS9900/TMS9918A_TMS9928A_TMS9929A_Video_Display_Processors_Data_Manual_Nov82.pdf)
  and are not measured on hardware.
- There are new capability bits, `CV_CAP_VIDEO_TEXT` and
  `CV_CAP_VIDEO_MULTICOLOR`, and the behavior revision is `2`.
- `CV_VIDEO_REFUSAL_TEXT` and `CV_VIDEO_REFUSAL_MULTICOLOR` keep their numbers
  and are no longer reported.
- External video and mixed or illegal mode bits are still refused. A mode change
  that takes two register writes can refuse one field.
- A host that asks for exact version `0.4.0` must change its request.
- In the installed diagnostic data, `adapter-text.bin` and
  `bios-like-text-firmware.bin` are gone. `adapter-refused.bin` and
  `bios-like-refused-firmware.bin` replace them and select external video.
- The save-state schema stays 1, and states saved by `0.3.0` and `0.4.0` load.
  This was observed once, by loading states saved by builds of both with
  original fixtures, and no automated test repeats it.
- A state that `0.3.0` or `0.4.0` saved part way through a Text or Multicolor
  field refuses that one field and then publishes.
- Adapter `0.5.0-preview.1` draws both modes.
- No retail compatibility claim is made.

## 0.4.0-preview.1 — 2026-12-14

Make the core easier to embed, and take the adapter colors from the core.

- Core `0.4.0` adds `cv_get_palette_rgb888`, a nominal palette derived from the
  VDP data manual and not measured on hardware.
- The header states the version (`CV_VERSION_STRING` and its parts), the base
  NTSC clock, field length and per-field sample maximum
  (`CV_NTSC_CPU_CLOCK_HZ`, `CV_NTSC_FIELD_TICKS`,
  `CV_NTSC_MAX_FIELD_AUDIO_SAMPLES`), the state schema version and the behavior
  revision.
- State load needs little stack. The scratch storage now lives in the machine,
  which makes each machine about 139 KiB larger.
- The library file is `libcolecoloco.a` and its external symbols start with
  `cv_`.
- A parent project that uses `add_subdirectory` gets only the library target
  `ColecoLoco::core`.
- A library build with `-DBUILD_TESTING=OFF` needs no Python. Unlike `0.3.0`,
  such a build no longer installs the diagnostic data, and its package does not
  set `ColecoLoco_DIAGNOSTIC_DIR`. Add `-DCOLECOLOCO_BUILD_DIAGNOSTICS=ON`,
  which needs Python, to keep both. A default build still installs them.
- Every install carries the license and notices.
- Adapter `0.4.0-preview.1` takes its colors from the core. Cyan changes by one
  green step, from `42 EB F5` to `42 EC F5`.
- A host that asks for exact version `0.3.0` must change its request.
- The save-state schema stays 1, and states saved by `0.3.0` load. This is
  checked for original fixtures only.

### Fixed

- State load now refuses frame color values above 15, which `0.3.0` accepted.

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
