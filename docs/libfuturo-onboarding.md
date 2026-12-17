# LibFuturo onboarding: ColecoVision

For a LibFuturo maintainer deciding whether, and how, to add a ColecoVision
profile on ColecoLoco 0.8.0.

This document keeps three kinds of statement apart: what an installed consumer
checks on every run, what was observed once in a trial, and what is only
proposed.

## Status

- LibFuturo has no ColecoVision profile. Nothing has been adopted.
- ColecoLoco is licensed under the Apache License, Version 2.0. Its vendored
  Z80 core keeps its zlib/libpng license. See [LICENSE](../LICENSE),
  [NOTICE](../NOTICE) and
  [THIRD-PARTY-NOTICES.md](../THIRD-PARTY-NOTICES.md).
- The library has no stable ABI. Build the host and the library from the same
  version.

## Source to pin

This profile is written for version 0.8.0. Version 0.7.0 is published at tag
`v0.7.0-preview.1` and does not have the two extra fire buttons. Pin the tag
below; while that line is blank, 0.8.0 is not published.

Source tag to pin: (blank until the owner approves publication)

To pin by commit instead, run `git rev-list -n 1` on that tag and use the hash
it prints.

## Get the library

A library build needs a C11 compiler and CMake 3.21 or newer, and nothing else.

Add the source to your build, which gives only the library target:

```cmake
add_subdirectory(colecoloco)
target_link_libraries(your_target PRIVATE ColecoLoco::core)
```

If `your_target` is a static library that you export with `install(EXPORT ...)`,
CMake stops with an error saying the ColecoLoco target is not in an export set.
Add it to your export set, so that it is installed with yours:

```cmake
include(GNUInstallDirs)
install(TARGETS colecoloco_core EXPORT yourTargets
  ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR})
```

Or install it and find the package:

```sh
cmake -S colecoloco -B build -DBUILD_TESTING=OFF -DCMAKE_BUILD_TYPE=Release
cmake --build build
cmake --install build --prefix "$PWD/stage"
```

```cmake
find_package(ColecoLoco 0.8.0 EXACT CONFIG REQUIRED)
target_link_libraries(your_target PRIVATE ColecoLoco::core)
```

Only unversioned and exact `0.8.0` requests are accepted, so a host pinned to
exact 0.7.0 must change its request. There is no stable ABI: rebuild the host
against the version you pin. The public header is `colecoloco.h`;
[native-api.md](native-api.md) is the reference.

## What a host must do

These rules hold in 0.7.0 and 0.8.0; 0.8.0 only adds two fire bits to the
accepted ones.

- **Neutralise opposite directions.** Before calling
  `cv_machine_set_controller_inputs`, make North with South, and East with West,
  neutral. Otherwise the call returns `CV_STATUS_INPUT_INVALID`, copies neither
  port and keeps the previous inputs. A host that treats that status as fatal
  will stop.
- **Send only accepted values.** More than one keypad key on a port, or an
  unknown bit, is refused the same way.
- **Carry what you want to reach.** The guest sees a keypad, or port 2, only if
  the host's input mask carries it.
- **Zero-initialise `cv_controller_state`,** so that no button is pressed by
  accident.

**Checked on every run** of `python3 tools/check.py`: the library's
`input.contract` test sees opposite directions and two keys on one port refused,
with the previous inputs kept.

## Extra fire buttons in 0.8.0

`CV_FIRE_PURPLE` and `CV_FIRE_BLUE` are the two extra buttons of the Super
Action controller, on both ports. The guest sees them only under the keypad
strobe. Their 4-bit codes are ANDed with each other and with a held keypad key,
so several combinations read the same as another input. This follows the MAME
and Gearcoleco models and has not been measured on hardware; the
[native API reference](native-api.md#two-standard-controller-snapshots) gives
the values and sources.

The buttons did not change the saved-state layout. Averaged audio did:
`CV_BEHAVIOR_REVISION` is 5, new states use schemas 3 and 4 and are 8 bytes
longer, and schema 1 and 2 states are expected to load. Cores before 0.8.0
refuse a state holding a new button, and any new state, with
`CV_STATUS_STATE_INVALID`.

- **Checked on every run** of `python3 tools/check.py`: the installed input
  consumer presses each button on each port, and restores a state holding
  purple on port 1 and blue on port 2 into a second machine.
- **Observed once, before averaged audio**, on macOS arm64, with a small probe
  on a blank cartridge by the diagnostic route and a 0.8.0 build at behavior
  revision 4: the published 0.7.0 core loaded a state from that build with no
  extra button held, and refused one holding purple and one holding blue with
  `CV_STATUS_STATE_INVALID`. That build loaded a state saved by the published
  0.7.0 core. The current core's states are longer and 0.7.0 is expected to
  refuse all of them. No repository test builds an older core, and no core
  older than 0.7.0 was tried.

## Profile values

### From the library

| Value | 0.8.0 |
|---|---|
| Profile | `CV_PROFILE_BASE_NTSC` |
| Video | 256x192, one palette index per byte (INDEX8), stride 256 |
| Audio | 48000 Hz, mono, signed 16-bit |
| Audio samples per field | at most `CV_NTSC_MAX_FIELD_AUDIO_SAMPLES` = 802 (801 or 802) |
| Field length | `CV_NTSC_FIELD_TICKS` = 59736 CPU ticks |
| CPU clock | `CV_NTSC_CPU_CLOCK_HZ` = 3579545, a model value and not a measurement |
| Field rate | 3579545/59736, about 59.9227 per second |
| Palette | `cv_get_palette_rgb888`: 16 RGB888 entries; nominal, derived from the VDP data manual, not measured |
| Firmware | exactly 8192 bytes, supplied by the host |
| Cartridge | flat image of 1 to 32768 bytes, or MegaCart image of exactly 65536, 131072, 262144, 524288 or 1048576 bytes through `cv_machine_load_megacart` |
| Behavior revision | `CV_BEHAVIOR_REVISION` = 5 |
| State schema | `CV_STATE_SCHEMA_VERSION` = 3 for flat, `CV_STATE_SCHEMA_VERSION_MEGACART` = 4 for MegaCart; size from `cv_machine_get_state_size`, queried after loading |

Behavior revision 4 applies the first VDP control byte to the low VRAM
address immediately. Hosts can use `CV_BEHAVIOR_REVISION` to distinguish
this correction. Revision 5 averages each PCM sample over its interval.
Schema 1 saves remain loadable, including a pending control
command, as described in the [native API reference](native-api.md#save-state-api).

### Proposed LibFuturo declarations

Everything in this table is a proposal. LibFuturo has not chosen any of these
identifiers or limits. The `lf_` and `LF_` names were read from LibFuturo source;
check them against the version you build.

| Field | Proposed value |
|---|---|
| `profile_id` | `colecoloco-ntsc-v1` |
| `core_id` | `colecoloco` |
| `effective_configuration_id` | `colecoloco-ntsc-default` (normal firmware route) |
| `build_id` | the pinned ColecoLoco source revision |
| `api_revision`, `behavior_revision` | `1`, `1` (the profile's own first revision, not `CV_BEHAVIOR_REVISION`) |
| `time_unit` | `LF_TIME_FRAME` |
| frame rate numerator / denominator | `3579545` / `59736` |
| `max_work_units`, `atomic_quantum_units`, `max_overshoot_units` | `1`, `1`, `0` |
| `input_sampling` | at advance start |
| `input_mask` | `0x00FFF3F3` (the layout below) |
| video format, size, stride | `LF_VIDEO_INDEX8`, 256x192, 256 |
| audio encoding, layout, rate, channels | `LF_AUDIO_S16_NATIVE`, interleaved, `48000` / `1`, `1` |
| `max_audio_samples_per_call` | `802` |
| `media_extent_bytes` | `0` (no persistent media) |
| `max_content_bytes` | depends on the firmware decision below |

## Test fixtures

These are original project-authored images under Apache-2.0. None is a console
BIOS or a retail game. `fixtures/manifest.json` records their sizes and digests.
This table describes 0.5.0. In 0.4.0, `adapter-refused.bin`
did not exist; `adapter-text.bin` selected Text mode, which 0.4.0 refused.
The images are unchanged in 0.8.0.

| File | Bytes | Use |
|---|---:|---|
| `firmware.bin` | 8192 | Replacement firmware for the normal firmware route; checks the cartridge header and enters the cartridge |
| `gem-grid.bin` | 32768 | Small game: video, controller 1 play and tone cues |
| `adapter-input.bin` | 32768 | Scans both controllers and stores four bytes at guest `$6080`-`$6083` |
| `adapter-refused.bin` | 32768 | Selects external video, which is refused |
| `av.bin` | 32768 | Plays a tone, scans input and draws it; boots by the diagnostic route |

To build and install them with the library, add
`-DCOLECOLOCO_BUILD_DIAGNOSTICS=ON`. This needs Python 3.10 or newer. They
install under `share/colecoloco/diagnostic`, and the package sets
`ColecoLoco_DIAGNOSTIC_DIR` to that directory.

The option works only when ColecoLoco is the top-level project. In a parent
build it produces nothing and reports no error, so build the fetched source on
its own to get the fixtures.

## Suggested input layout

This is the layout of the host consumer in `tests/host_consumer/host.c`. It is a
ColecoLoco proposal. The library knows nothing about it.

| Bits | Meaning |
|---|---|
| 0, 1 | Port 1 left fire, right fire |
| 4, 5, 6, 7 | Port 1 Up, Down, Left, Right |
| 8, 9 and 12-15 | Port 2, the same fields shifted by 8 |
| 16-19 | Port 1 keypad code |
| 20-23 | Port 2 keypad code |
| all others | reserved |

This layout does not carry purple or blue. Bits 2, 3, 10 and 11 stay reserved
and act as neutral, and the proposed `input_mask` `0x00FFF3F3` excludes them. A
host that wants the two buttons has to choose a layout that carries them.

Keypad codes are values, not bit sets: 1 to 10 are digits 0 to 9, 11 is star,
12 is hash, and 0 and 13 to 15 are no key.

Example: `0x00C26211` is port 1 Up, left fire and key 1; port 2 Down, Left,
right fire and hash.

Hazard: OR-ing two keypad codes can give a third, valid key. Codes 2 and 4 (keys
1 and 3) OR to code 6, which reads as key 5. No adapter or library can detect
this. Whoever builds the word must pick one key by value first.

## Verified by an installed consumer

This section describes the 0.5.0 consumer. The 0.4.0 consumer used a Text field
as its refused field. In 0.8.0 only the consumer's expected audio changed, because
each sample is now an average.

`tests/host_consumer/host.c` uses only the installed package and the fixtures
above. Reproduce it from the source root with CMake, a C compiler and Python:

```sh
python3 tools/check.py --host
```

The command installs the package, builds and runs the consumer, then moves the
install prefix and does it again. It also runs controls that each change one
thing the host does and must fail for a named reason. It has been observed on
macOS arm64 and, as part of `tools/check.py`, on Linux arm64 in an Ubuntu 24.04
container. It has not been observed on Linux x86_64.

It asserts the following and no more.

- **Boot.** `firmware.bin` plus `gem-grid.bin` boot by the normal firmware
  route, and both write their markers.
- **Video.** One advance of `CV_NTSC_FIELD_TICKS` completes exactly one new
  frame. Every pixel is a valid index into the palette from
  `cv_get_palette_rgb888`. On the fourth field, chosen pixels have their
  expected RGB values and 1760 pixels are white.
- **Audio.** Blocks follow each other without gaps and end on field boundaries.
  Fields 1 to 31 give 801 samples, field 32 gives 802, and 32 fields total
  25633. The output is silent through field 4; from field 6, after fire is
  pressed on field 5, it equals the expected tone sample for sample.
- **Input.** The layout above reaches the guest on both ports: each direction
  and fire bit, keypad codes 1 to 12, and `0x00C26211` giving guest bytes
  `3E 73 7D 36` (player 1 joystick, player 2 joystick, player 1 keypad,
  player 2 keypad). Opposite directions, unused codes and reserved bits act as
  neutral, which is the consumer's own unpacking rule. The OR hazard is
  observed.
- **Save and restore.** After restoring a saved state, four further fields
  repeat the same RGB frames and PCM, both in the session that saved it and in a
  new one. The host keeps its own field and sample counters beside the state.
- **Refused video mode.** A field with external video selected returns
  `CV_STATUS_VIDEO_UNSUPPORTED` and reports the external-video refusal. Frame
  numbers, audio and input carry on, and frames are presented again when the
  guest switches external video off. Showing the last good frame meanwhile
  (black if there is none) is the consumer's choice.

## Observed once in a trial

An unpublished adapter was run once on macOS arm64 against a scratch copy of an
unpublished LibFuturo development revision. That copy was patched first: trial
dispatch code for a ColecoVision profile, and one extra function to pass the
firmware, were inserted into its implementation source. An unmodified LibFuturo
was not shown to accept the adapter, and LibFuturo itself was not changed.
Neither that revision, the inserted code nor the adapter is public, so this
cannot be reproduced from this repository. It is not a conformance result and
not adoption.

The adapter used only public ColecoLoco 0.4.0 calls and constants. It was built
with AddressSanitizer and UndefinedBehaviorSanitizer; the installed core library
was not instrumented. In that run:

- Profile and capability queries answered as intended: input, bounded execution,
  software video, audio and snapshot supported; media copy, hardware video and
  concurrent use unsupported.
- Create, destroy, load (a wrong size was refused and the session kept running)
  and input worked. Adapter allocations balanced to zero.
- Eight frames matched a direct run of the library in every indexed pixel and
  PCM sample, and `0x00C26211` gave the same guest bytes.
- A snapshot restored and replayed four equal frames; a short capture was
  refused. A control that skipped the restore failed.
- A Text-mode guest, which 0.4.0 refused, returned `LF_OK` with solid black
  video marked valid, and 801 audio samples.

Not done:

- LibFuturo's own tests, build system and conformance suite were not run.
- No web or Linux build.
- No allocation-failure injection and no leak detection of core memory.
- No interleaved instances, cross-instance restore or configuration other than
  the default.
- No LibFuturo profile exists and nothing was adopted.

## Decisions LibFuturo would need to make

Each "Proposal" is ColecoLoco's suggestion. The decision is LibFuturo's. None of
these needs a change to ColecoLoco 0.8.0.

1. **BIOS plus cartridge.** A game needs two inputs, and `lf_load_request`
   carries one content span. The choices are a second span, which changes the
   load record (its `struct_size` must match exactly, so consumers rebuild), or
   a defined container that the adapter parses. The trial used an extra
   function to mark the gap.
   *Proposal:* a second firmware span. If the shared header must not change,
   define a container with a magic value, a version, both sizes, then the
   firmware and cartridge bytes, and check the exact total.
2. **Dispatch sites.** A profile needs an owner kind, a state pointer and a
   branch in every public operation and in payload release. In the revision
   tried, a missed input, load, advance or media branch falls into the synthetic
   implementation instead of refusing.
   *Proposal:* have every operation refuse an owner kind it does not handle.
3. **Capability answers.** The capability query needs the profile in its
   known-profile check and its own answer table; the shared fallback gave wrong
   media-copy and snapshot answers for this profile.
   *Proposal:* a table for this profile with no shared fallback.
4. **Create fall-through.** A profile added to the create check without its own
   branch would create an instance of another core.
   *Proposal:* add the branch first and make the fall-through an error.
5. **Input layout and keypad composition.** Choose the bit layout and state who
   composes the keypad code. Opposite directions need a rule too.
   *Proposal:* the layout above; the party that merges input sources picks one
   key by value; the adapter makes opposite directions neutral.
6. **Palette delivery.** Output is INDEX8 and the shared header has no palette
   channel. The host can call `cv_get_palette_rgb888` or copy the table, or
   LibFuturo can add a palette query or convert to RGB24.
   *Proposal:* keep INDEX8 and add a palette query, so hosts need no core call.
7. **Video validity on a refused field.** The trial repeated the last good frame
   as valid. That frame is outside the snapshot, so after a restore a refused
   field can show the frame from before the restore.
   *Proposal:* mark video invalid and keep audio valid.
8. **Snapshot envelope identity.** The native state binds schema, profile, boot
   route, cartridge kind and size, and digests of firmware and cartridge. It
   binds no build. The envelope needs the LibFuturo build ID, core revision,
   behavior revision, content digest and size, instance ID and load epoch.
   *Proposal:* the adapter owns that envelope around the unchanged native state,
   together with its pending input and frame count.
9. **Build wiring.** A pinned ColecoLoco source or package, a feature guard like
   other cores have, a link to `ColecoLoco::core`, profile documentation and
   conformance tests. A web build of the core has not been tried.
   *Proposal:* default-off until the conformance tests pass.

**Allocator statement.** The core calls `calloc`, `malloc` and `free` directly,
so LibFuturo's allocator hooks never see machine or cartridge memory, and a load
holds two machines at its peak. The trial found no shared contract rule that
requires the hooks. A profile should say that the core owns these allocations
and map `CV_STATUS_NO_MEMORY` to `LF_RESOURCE_EXHAUSTED`. LibFuturo may instead
require hooks for this profile.

## Limits

- No stock-BIOS or retail-software compatibility claim.
- 0.8.0 draws Text and Multicolor, as 0.5.0 did, following the
  [TI TMS9918A data manual](https://www.bitsavers.org/components/ti/TMS9900/TMS9918A_TMS9928A_TMS9929A_Video_Display_Processors_Data_Manual_Nov82.pdf)
  and not measured on hardware. It refuses external video and mixed or illegal
  mode bits. 0.4.0 refused Text and Multicolor.
- No cartridge mappers other than MegaCart, and no Super Game Module, ADAM or
  PAL. MegaCart behavior follows MAME and is not measured on hardware.
  The libretro adapter loads MegaCart images of 64, 128, 256, 512 or 1024 KiB,
  chosen by size alone. A 1 MiB file loads as MegaCart, although MAME treats a
  loose 1 MiB file as an X-in-1 multicart, which is not supported. A truncated
  dump whose length is one of the MegaCart sizes loads with the wrong fixed
  bank. No MegaCart game has been run and no MegaCart hardware measurement has
  been made.
- No hardware-accuracy claim: video, audio, timing and the extra fire buttons
  are model behavior.
- No stable ABI.
- A saved state is host-local. It is tied to its firmware and cartridge and
  carries no promise across versions.
