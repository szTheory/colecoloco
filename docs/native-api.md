# Native API: qualified 0.8.0 subset

ColecoLoco exports a small C11 library and the CMake target
`ColecoLoco::core`. Include `<colecoloco.h>`. The binary interface is
experimental; no stable ABI is promised. Original project sources and
generated diagnostic bytes are licensed under the Apache License, Version 2.0.
The vendored Z80 core retains its zlib/libpng notice (see the
`NOTICE.z80` file installed with this package, `third_party/NOTICE.z80` in the
source tree).

The library software version is `0.8.0`, also given by `CV_VERSION_STRING` and
`CV_VERSION_MAJOR`, `CV_VERSION_MINOR` and `CV_VERSION_PATCH`. It is separate
from planning milestone labels. Package discovery accepts unversioned or
exact `0.8.0` requests, so a host pinned to exact 0.7.0 must change its
request. Callers should rebuild against the exact package version they use;
this policy does not promise ABI stability.

## Build and install

The library alone requires CMake 3.21 or newer and a C11 compiler, configured
with `-DBUILD_TESTING=OFF`. Python 3.10 or newer is needed only for tests,
fixtures and diagnostics; it is not a dependency of the installed library.
The library file is `libcolecoloco.a`, and the external symbols it defines start
with `cv_`.

A parent project that adds the source with `add_subdirectory` receives only the
library target `ColecoLoco::core`: no tests, tools, diagnostics or install rules.

With no install rules, the target belongs to no export set. A parent that links
it into its own static library and then calls `install(EXPORT ...)` on that
library gets a CMake generate error. Link it as
`$<BUILD_INTERFACE:ColecoLoco::core>`, in which case whoever links the installed
library must also link ColecoLoco, or use the installed package instead. A
parent that wants ColecoLoco installed with its own library can instead add the
target to its export set:

```cmake
include(GNUInstallDirs)
install(TARGETS colecoloco_core EXPORT yourTargets
  ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR})
```

The default top-level build has `BUILD_TESTING` on, so it also builds the
diagnostics and needs Python. To install diagnostics without the tests, add
`-DCOLECOLOCO_BUILD_DIAGNOSTICS=ON`.

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_INSTALL_PREFIX="$PWD/stage"
cmake --build build
cmake --install build
```

An installed consumer needs CMake 3.21 or newer and a C compiler; it does not
need Python. Its `CMakeLists.txt` can discover the exact package version and
imported target as follows. `ColecoLoco_DIAGNOSTIC_DIR` is set only by a package
that installed the diagnostics:

```cmake
cmake_minimum_required(VERSION 3.21)
project(host LANGUAGES C)

find_package(ColecoLoco 0.8.0 EXACT CONFIG REQUIRED)
add_executable(host main.c)
target_link_libraries(host PRIVATE ColecoLoco::core)
message(STATUS "Diagnostic data: ${ColecoLoco_DIAGNOSTIC_DIR}")

# For a host that accepts an image path and reads it itself:
enable_testing()
add_test(NAME diagnostic
  COMMAND host "${ColecoLoco_DIAGNOSTIC_DIR}/av.bin")
```

Configure and build that consumer with the install prefix:

```sh
cmake -S host -B host-build -DCMAKE_PREFIX_PATH="$PWD/stage"
cmake --build host-build
```

After moving the installed prefix, reconfigure the consumer with the new prefix
so CMake reloads the relocated package config:

```sh
mv stage stage-moved
cmake -S host -B host-build -DCMAKE_PREFIX_PATH="$PWD/stage-moved"
cmake --build host-build
```

Unversioned discovery and exact `0.8.0` discovery are supported. Exact
`0.8.0` is the only supported versioned request until a compatibility policy
is chosen; an older and a newer versioned request are refused. The installed
CMake config exports `ColecoLoco_DIAGNOSTIC_DIR`,
resolved relative to the current package prefix; use this variable instead of
constructing a data path from the default `share/colecoloco/diagnostic`
layout. The package contains the original diagnostic images, their manifests,
source recipes, rights statement, retained upstream notice and these public
documents. A host reads any required bytes and passes them through the native
API; the machine does not access files. Reconfigure the host project after
moving an install prefix so CMake rediscovers it at its new location.

## Machine ownership

An adopter links the exported target:

```cmake
find_package(ColecoLoco CONFIG REQUIRED)
target_link_libraries(my_emulator_host PRIVATE ColecoLoco::core)
```

The only qualified profile is `CV_PROFILE_BASE_NTSC`. Available boot routes
are `CV_BOOT_ORIGINAL_DIAGNOSTIC_SHIM`, named `synthetic-diagnostic-v1` in the
fixture manifest, and `CV_BOOT_NORMAL_FIRMWARE`. The original 8 KiB shim
executes from `$0000`, then jumps to the cartridge at `$8000`; it is not a
retail BIOS boot. Normal firmware must be exactly `CV_FIRMWARE_SIZE_BYTES`
(8192) bytes. A successful create copies those bytes into machine-owned
storage before returning, so the caller may change or release its input buffer
immediately. Creation checks the span length and selected route, not whether
the bytes contain executable firmware. The machine does not access files. The
synthetic route requires an empty firmware span; routes never fall back to one
another.

The original asset-free firmware fixture qualifies a polling startup through a
ColecoVision `$55AA` cartridge header and its bounded entry address. It writes
VDP register 1 with the interrupt-enable bit clear. CPU `DI` masks CPU
interrupts but does not disable a VDP-generated NMI, so this fixture disables
VDP IE explicitly and needs no cartridge NMI forwarding. This behavior
describes the named original fixture only; it does not claim stock BIOS or
retail software compatibility.

The caller owns each returned `cv_machine *` and must serialize operations on
that handle. Separate handles own independent CPU, RAM, VDP, time, cartridge,
and frame state. Destroy each live handle once; `cv_machine_destroy(NULL)` is
safe. New machines start with zero RAM, a reset CPU and no cartridge. A normal
route retains its owned firmware across reset and cartridge replacement;
replacement clears RAM and device/output epochs while preserving that firmware
and the selected route.

## Operation and refusal contract

Every operation below uses caller-provided storage. A byte span describes its
length and input pointer; it does not prove that an arbitrary address is mapped
or writable. Passing valid C objects and writable output regions is the
caller's responsibility. Refusals leave output objects and guest state
unchanged, except `cv_machine_create`: when `out` is non-NULL it is set to
`NULL` before the configuration is checked.

| Operation | Refusal statuses | Successful/refused postcondition |
| --- | --- | --- |
| `cv_machine_create` | `INVALID_ARGUMENT`, `UNSUPPORTED_PROFILE`, `FIRMWARE_REQUIRED`, `UNSUPPORTED_BOOT_ROUTE`, `CONTENT_INVALID`, `CONTENT_TOO_LARGE`, `NO_MEMORY` | Clears a provided output handle before validation; successful normal-route creation copies exactly 8192 firmware bytes. |
| `cv_machine_destroy` | None; `NULL` is safe | Destroys a live handle and its owned state. |
| `cv_machine_reset` | `INVALID_ARGUMENT` | Success resets CPU/time and devices while retaining cartridge, RAM and VRAM. |
| `cv_machine_set_controller_inputs` | `INVALID_ARGUMENT`, `INPUT_INVALID` | Validates both ports before copying; refusal preserves both logical snapshots and guest state. |
| `cv_machine_load_flat_cartridge` | `INVALID_ARGUMENT`, `CONTENT_TOO_LARGE`, `CONTENT_INVALID`, `NO_MEMORY` | Success copies 1 to 32,768 bytes and starts a fresh session; refusal preserves the prior session. |
| `cv_machine_load_megacart` | `INVALID_ARGUMENT`, `CONTENT_TOO_LARGE`, `CONTENT_INVALID`, `NO_MEMORY` | Success copies exactly 65,536, 131,072, 262,144, 524,288 or 1,048,576 bytes and starts a fresh session with bank 0 selected; refusal preserves the prior session. |
| `cv_machine_get_profile_info` | `INVALID_ARGUMENT` | Writes the complete result only on success. |
| `cv_machine_get_capabilities` | `INVALID_ARGUMENT` | Writes the complete mask only on success. |
| `cv_machine_get_video_status` | `INVALID_ARGUMENT`, `VIDEO_NOT_READY` | Reports the latest completed field; writes the complete result only on success and leaves the output untouched before the first field. |
| `cv_machine_peek_ram` | `INVALID_ARGUMENT`, `NOT_RAM` | Writes the byte only for the mirrored RAM window `$6000–$7FFF`. |
| `cv_machine_advance` | `INVALID_ARGUMENT`, `CARTRIDGE_REQUIRED`, `TIME_OVERFLOW` | Validates the entire budget before work; refusal leaves result, guest time and devices unchanged. |
| `cv_machine_copy_video_frame` | `INVALID_ARGUMENT`, `BUFFER_TOO_SMALL`, `VIDEO_NOT_READY`, `VIDEO_UNSUPPORTED` | Refusal leaves pixel bytes, metadata and machine continuation unchanged. |
| `cv_machine_copy_audio_block` | `INVALID_ARGUMENT`, `AUDIO_NOT_READY`, `AUDIO_BUFFER_TOO_SMALL` | Refusal leaves sample bytes, metadata and machine continuation unchanged. |
| `cv_machine_get_state_size` | `INVALID_ARGUMENT` | Reports the exact, nonzero envelope size; writes the output only on success. |
| `cv_machine_save_state` | `INVALID_ARGUMENT`, `BUFFER_TOO_SMALL` | Writes exactly the reported size into caller-owned storage; saving is a pure read. |
| `cv_machine_load_state` | `INVALID_ARGUMENT`, `STATE_MISMATCH`, `STATE_INVALID` | Validates the whole envelope and identity before committing; refusal leaves the guest state and saved bytes unchanged. |
| `cv_machine_get_memory_span` | `INVALID_ARGUMENT` | Writes the borrowed 1 KiB system-RAM span only for `CV_MEMORY_SYSTEM_RAM`; an unknown region or NULL argument leaves the output untouched. |

Status values are part of the public contract: `OK=0`, `INVALID_ARGUMENT=1`,
`UNSUPPORTED_PROFILE=2`, `FIRMWARE_REQUIRED=3`, `UNSUPPORTED_BOOT_ROUTE=4`,
`CONTENT_INVALID=5`, `CONTENT_TOO_LARGE=6`, `CARTRIDGE_REQUIRED=7`,
`NOT_RAM=8`, `TIME_OVERFLOW=9`, `NO_MEMORY=10`, `VIDEO_NOT_READY=11`,
`BUFFER_TOO_SMALL=12`, `VIDEO_UNSUPPORTED=13`, `INPUT_INVALID=14`,
`AUDIO_NOT_READY=15`, `AUDIO_BUFFER_TOO_SMALL=16`, `STATE_MISMATCH=17` and
`STATE_INVALID=18`. Status names and values
are declared in the installed header.

Create refusal precedence is fixed: a missing output pointer is
`INVALID_ARGUMENT`; otherwise `*out` is cleared, then a missing config or an
inconsistent span (`size > 0` with `data == NULL`) returns
`INVALID_ARGUMENT`. An unsupported profile takes precedence over route and
firmware-size checks. For the normal route, size zero returns
`FIRMWARE_REQUIRED` even when `data` is non-NULL, a size below 8192 returns
`CONTENT_INVALID`, a size above 8192 returns `CONTENT_TOO_LARGE`, and exactly
8192 bytes are admitted without interpreting their contents. The synthetic
route accepts only an empty span; nonempty input and unknown routes return
`UNSUPPORTED_BOOT_ROUTE`.

`cv_machine_load_flat_cartridge` accepts 1 to 32,768 bytes of raw, headerless
content and copies it before returning. An empty image is
`CV_STATUS_CONTENT_INVALID` and more than 32,768 bytes is
`CV_STATUS_CONTENT_TOO_LARGE`. The file bytes start at `$8000` and the machine
stores the admitted extent; every cartridge read at or above `$8000 + size`
returns `$FF`, and the image is never padded, trimmed, mirrored or
header-interpreted. A 24 KiB image occupies `$8000–$DFFF`, so `$E000` and
`$FFFF` read `$FF`. The mapping follows MAME's model and is not measured on
hardware; what a real board returns
above a 4 KiB chip is unverified. A truncated dump now loads. The
`CV_CARTRIDGE_SIZE_8K_BYTES`, `16K` and `24K` constants remain. Successful replacement starts a fresh session with zero RAM
and VRAM, reset VDP state and no completed frame. A refused replacement
preserves the active session. `cv_machine_reset` resets the CPU and guest tick
count while preserving the cartridge, RAM and VRAM; it clears VDP registers,
address/read/control phases, status, raster phase, completed-frame availability
and frame counters.

### MegaCart

`cv_machine_load_megacart` accepts exactly 65,536, 131,072, 262,144, 524,288 or
1,048,576 bytes, in 16 KiB banks, and copies them before returning. A size
above 1,048,576 bytes is `CONTENT_TOO_LARGE`; any other size is
`CONTENT_INVALID`. The host chooses this call: neither loader detects the
board from the bytes. The last 16 KiB bank is fixed at `$8000-$BFFF`.
`$C000-$FFFF` shows the selected bank, which is bank 0 after load and after
`cv_machine_reset`. A guest read or opcode fetch of `$FFC0-$FFFF` selects bank
`address AND (banks - 1)` and returns that bank's byte. Writes there do
nothing. Replacement and refusal behave as for the flat loader.
`cv_machine_get_profile_info` reports cartridge kind
`CV_CARTRIDGE_MEGACART` and the image size. MegaCart behavior follows MAME and
is not measured on hardware.
The libretro adapter loads MegaCart images of 64, 128, 256, 512 or 1024 KiB,
chosen by size alone. A 1 MiB file loads as MegaCart, although MAME treats a
loose 1 MiB file as an X-in-1 multicart, which is not supported. A truncated
dump whose length is one of the MegaCart sizes loads with the wrong fixed
bank. No MegaCart game has been run and no MegaCart hardware measurement has
been made.

## Guest time and capabilities

`cv_machine_get_profile_info` reports CPU T-states, nominally
`3579545/1` ticks per second, and a maximum advance of `1000000` ticks per call.
That rate is a model value rather than a measured board clock. It also reports
a trailing `uint32_t cartridge_size_bytes`, the admitted flat or MegaCart image size,
or zero when no cartridge is loaded. The hardware
inventory names the Z80A, base RAM, VDP, PSG and two controller ports; the list
does not claim every device is implemented.

The header states the base NTSC values so that a host does not copy numbers:

| Name | Value | Meaning |
| --- | ---: | --- |
| `CV_NTSC_CPU_CLOCK_HZ` | `3579545` | CPU T-states per second (model value) |
| `CV_NTSC_FIELD_TICKS` | `59736` | T-states in one field |
| `CV_NTSC_MAX_FIELD_AUDIO_SAMPLES` | `802` | Most samples from an advance of one field (801 or 802) |
| `CV_STATE_SCHEMA_VERSION` | `3` | Schema written by `cv_machine_save_state` for a flat or empty session |
| `CV_STATE_SCHEMA_VERSION_MEGACART` | `4` | Schema written for a MegaCart session |
| `CV_BEHAVIOR_REVISION` | `5` | Rises when guest-visible output for the same content and inputs changes. Revision 5 makes each PCM sample the average of the sound mix over its interval instead of one instantaneous value. Revision 4 applies the low VRAM address byte on the first VDP control write. Revision 3 applied the address on a completed VDP register write and updated status bits 4–0 from the last visited sprite entry while 5S is clear. |

`CV_AUDIO_MAX_SAMPLES_PER_ADVANCE` (13410) remains the buffer bound for any
accepted advance.

`cv_machine_get_capabilities` currently returns these known bits:

| Capability | Value |
| --- | ---: |
| `CV_CAP_FLAT_CARTRIDGE` | `1` |
| `CV_CAP_RAM_PEEK` | `2` |
| `CV_CAP_VIDEO_INDEXED_FRAME` | `4` |
| `CV_CAP_STANDARD_CONTROLLER_INPUT` | `8` |
| `CV_CAP_AUDIO_PCM_S16_MONO` | `16` |
| `CV_CAP_VIDEO_SPRITES` | `32` |
| `CV_CAP_VIDEO_COLLISION_STATUS` | `64` |
| `CV_CAP_VIDEO_GRAPHICS_II` | `128` |
| `CV_CAP_FLAT_CARTRIDGE_MULTI_SIZE` | `256` |
| `CV_CAP_SAVE_STATE` | `512` |
| `CV_CAP_RAM_WRITE` | `1024` |
| `CV_CAP_VIDEO_TEXT` | `2048` |
| `CV_CAP_VIDEO_MULTICOLOR` | `4096` |
| `CV_CAP_MEGACART` | `8192` |

Consumers should test required known bits and tolerate unknown future bits.
The input capability qualifies the logical snapshot and CPU-visible port
contract documented below; it does not qualify physical controller wiring.

## Two standard controller snapshots

`cv_controller_inputs` is one caller-owned value containing two independent
`cv_controller_state` values. Its `directions`, `fire_buttons` and
`keypad_keys` fields are active-high logical masks: one means pressed. Submit
both ports together:

```c
cv_controller_inputs inputs = {0};
inputs.ports[0].directions = CV_DIRECTION_NORTH;
inputs.ports[0].fire_buttons = CV_FIRE_LEFT;
inputs.ports[0].keypad_keys = CV_KEYPAD_1;
inputs.ports[1].directions = CV_DIRECTION_SOUTH | CV_DIRECTION_WEST;
inputs.ports[1].fire_buttons = CV_FIRE_RIGHT;
inputs.ports[1].keypad_keys = CV_KEYPAD_HASH;

cv_status status = cv_machine_set_controller_inputs(machine, &inputs);
```

Directions are `CV_DIRECTION_NORTH`, `CV_DIRECTION_EAST`,
`CV_DIRECTION_SOUTH` and `CV_DIRECTION_WEST` at bits 0–3.
Neutral and each one of the eight direction/adjacent-diagonal combinations
are valid. Opposite pairs and unknown bits are refused. `CV_FIRE_LEFT`
(bit 0), `CV_FIRE_RIGHT` (bit 1), `CV_FIRE_PURPLE` (bit 2) and `CV_FIRE_BLUE`
(bit 3) are independent fire bits; any combination can be held. Zero-initialise
every `cv_controller_state`, so that no button is pressed by accident. The keypad
accepts zero or one of `CV_KEYPAD_0` through `CV_KEYPAD_9`, `CV_KEYPAD_STAR`
or `CV_KEYPAD_HASH`. Unknown keypad bits and multiple keys are refused. These
limits leave simultaneous keypad closure behavior unqualified.

The setter returns `CV_STATUS_INVALID_ARGUMENT` (`1`) for a null machine or
input pointer and `CV_STATUS_INPUT_INVALID` (`14`) for an unqualified mask or
combination. It validates both ports before changing either, copies named
scalar fields, and does not retain the caller's pointer. A refused update
leaves both snapshots unchanged. An accepted update advances no guest time
and changes no CPU, VDP, bus selector or held read. Existing guest reads keep
the byte sampled for their current bus transaction; the next new read sees
the latest accepted snapshot. Inputs persist until replaced by another
accepted update or neutralized by create, reset or successful cartridge
replacement. A refused cartridge replacement preserves the current inputs
and selector.

Writes whose low byte is `$80–$9F` select keypad/right-fire mode; `$C0–$DF`
select joystick/left-fire mode. Write data is ignored and one shared selector
applies to both ports. Writes `$E0–$FF` do not change the selector. Reads
`$E0–$FF` select port 1 when address bit 1 is clear and port 2 when it is set;
A0, bits 2–4 and the high address byte alias within the window. The raw
controller contacts are active-low in bits D0–D3, selected fire is active-low
in D6, D4/D5 are held high by model policy, and D7 is held low by model policy.

| Logical input | Raw D3:D0 nibble | Byte, fire released | Byte, selected fire pressed |
| --- | ---: | ---: | ---: |
| Neutral / no key | `F` | `7F` | `3F` |
| N / NE / E / SE | `E / C / D / 9` | `7E / 7C / 7D / 79` | `3E / 3C / 3D / 39` |
| S / SW / W / NW | `B / 3 / 7 / 6` | `7B / 73 / 77 / 76` | `3B / 33 / 37 / 36` |
| Key 0 / 1 / 2 / 3 | `A / D / 7 / C` | `7A / 7D / 77 / 7C` | `3A / 3D / 37 / 3C` |
| Key 4 / 5 / 6 / 7 | `2 / 3 / E / 5` | `72 / 73 / 7E / 75` | `32 / 33 / 3E / 35` |
| Key 8 / 9 / * / # | `1 / B / 9 / 6` | `71 / 7B / 79 / 76` | `31 / 3B / 39 / 36` |

`CV_FIRE_PURPLE` and `CV_FIRE_BLUE` are the two extra buttons of the Super
Action controller. They work the same on both ports and are seen only under the
keypad strobe; the joystick-mode byte ignores them. Blue has the 4-bit code
`0x4` and purple `0x8`. Each held code is ANDed into the D3:D0 nibble together
with the code of a held keypad key.

| Extra buttons held, no key | Byte, right fire released | Byte, right fire pressed |
| --- | ---: | ---: |
| Blue | `74` | `34` |
| Purple | `78` | `38` |
| Both | `70` | `30` |

Several combinations therefore read the same as another input. For example,
blue with key `1` reads like blue alone, and blue with key `0` reads like both
buttons. The core reports the AND and does not resolve such collisions or give
either input priority. This follows the MAME and Gearcoleco models and has not
been measured on hardware:
[MAME sac.cpp](https://raw.githubusercontent.com/mamedev/mame/master/src/devices/bus/coleco/controller/sac.cpp)
gives the two codes (it calls them BUTTON3 and BUTTON4 and names no colors), and
the color names come from Gearcoleco's
[definitions.h](https://raw.githubusercontent.com/drhelius/Gearcoleco/main/src/definitions.h)
and [Input.cpp](https://raw.githubusercontent.com/drhelius/Gearcoleco/main/src/Input.cpp).

The two buttons did not change the save-state layout. Averaged audio did: new
states use schemas 3 and 4 and are 8 bytes longer (see the save-state section).
Cores before 0.8.0 refuse a state that holds an extra fire button with
`CV_STATUS_STATE_INVALID`.

The [ColecoVision technical manual, printed p. III-6](https://www.colecovisionaddict.com/manuals/Colecovision_Technical_Manual.pdf)
describes the two strobe functions and active-low signals. The single-key
values above come from the archived [OS 7′ listing reproduced in the Coding
Guide, printed pp. 138–140](https://cdn.hackaday.io/files/1959548383695936/COLECOVISION%20CODING%20GUIDE.pdf);
they are software-listing evidence, not a surviving controller-interface
schematic. The full mirrored address decode is an inference from a [later
console-logic redraw, sheet 6/9](https://www.colecovisionadam.com/Coleco/adam/Documents/Manual/Console-Schematic.pdf)
and a [MAME implementation cross-check](https://github.com/mamedev/mame/blob/master/src/mame/coleco/coleco.cpp).
The unused-bit values, reset selector, and atomic update rules are explicit
model policies. None of this evidence establishes physical-board settling,
multi-key behavior or revision-to-revision wiring.

`cv_machine_advance` accepts `1..1000000` CPU T-states, checks cumulative
`uint64_t` overflow before changing the machine, executes the full requested
budget and reports the exact ticks consumed. HALT is reported separately from
`CV_ADVANCE_BUDGET_EXHAUSTED`; a halted CPU does not stop VDP or guest time.

## Copied indexed-frame API

The public declarations are `cv_video_frame_info` and
`cv_machine_copy_video_frame`. The fixed values are:

| Constant | Value |
| --- | ---: |
| `CV_VIDEO_WIDTH` | `256` |
| `CV_VIDEO_HEIGHT` | `192` |
| `CV_VIDEO_ROW_BYTES` | `256` |
| `CV_VIDEO_PIXEL_BYTES` | `49152` |
| `CV_VIDEO_FORMAT_PALETTE_INDEX8` | `1` |

Each pixel is one final four-bit palette index stored in a byte. The metadata
contains `uint32_t width`, `height`, `row_bytes`, `pixel_bytes`, and `format`,
then `uint64_t frame_number` and `completed_at_tick`.

```c
cv_status cv_machine_copy_video_frame(const cv_machine *machine,
                                      uint8_t *pixels,
                                      size_t capacity,
                                      cv_video_frame_info *out_info);
```

The caller supplies writable pixel storage for at least 49152 bytes and a
writable metadata object. The compared pixel region is exactly the 49152 bytes
written; unused capacity is not part of overlap checking. That written extent
must be disjoint from `sizeof(cv_video_frame_info)` bytes at `out_info`. Address
range overflow for either checked region also returns `INVALID_ARGUMENT`. The
operation writes exactly the 49152 pixel bytes and the complete metadata object;
bytes outside those two output spans remain unchanged. Since overlap checking
uses written extents, metadata can occupy advertised pixel capacity beyond the
pixel bytes when the output spans are disjoint. It does not retain caller
pointers. Calls on a given machine must
be serialized with other operations on that machine.

The function returns these appended statuses without changing caller outputs
or machine continuation on refusal:

| Status | Value | Meaning |
| --- | ---: | --- |
| `CV_STATUS_VIDEO_NOT_READY` | `11` | No complete field has been published in this session. |
| `CV_STATUS_BUFFER_TOO_SMALL` | `12` | Pixel capacity is less than 49152 bytes. |
| `CV_STATUS_VIDEO_UNSUPPORTED` | `13` | The latest completed field is outside the qualified subset. |

Refusal order is null pointers, copied-extent overlap or address overflow,
short capacity, unavailable frame, then unsupported completed field. Each
refusal returns the corresponding status and leaves caller outputs and guest
state unchanged. Null pointers, overlap or address-range overflow return
`CV_STATUS_INVALID_ARGUMENT` (`1`). The existing status values remain unchanged:
`OK=0`, `INVALID_ARGUMENT=1`, `UNSUPPORTED_PROFILE=2`,
`FIRMWARE_REQUIRED=3`, `UNSUPPORTED_BOOT_ROUTE=4`, `CONTENT_INVALID=5`,
`CONTENT_TOO_LARGE=6`, `CARTRIDGE_REQUIRED=7`, `NOT_RAM=8`,
`TIME_OVERFLOW=9`, and `NO_MEMORY=10`.
The controller setter appends `CV_STATUS_INPUT_INVALID` (`14`) for an
unqualified controller snapshot.

Each nominal field is 59736 CPU T-states. Frame 1 is published at tick 59736
and frame 2 at tick 119472. A copy before the first completion returns
`VIDEO_NOT_READY`; a partial next field leaves the previous pixels and metadata
available and unchanged. A long advance may complete several fields; the API
returns only the latest completed field. The F status flag and NMI event happen
at different times from frame publication: first F at tick 43776 and next F at
tick 103512, while completed fields publish at 59736 and 119472.

## Video status query

`cv_machine_get_video_status` is an additive, non-mutating query. It writes only
on success and never changes guest state, pixels or continuation. Before the
first completed field it returns `CV_STATUS_VIDEO_NOT_READY` and leaves the
caller output byte-identical; a NULL machine or output returns
`CV_STATUS_INVALID_ARGUMENT`. After a completed field it returns
`CV_STATUS_OK` and writes a complete `cv_video_status_info`:

| Field | Meaning |
| --- | --- |
| `uint32_t supported` | `1` for a published field, `0` for a refused field. |
| `uint32_t latched_mode` | Latest completed field's first unsupported latched mode, or its last active line's mode when supported. A field already refused in a loaded state, with no further cause after the load, also reports its last active line's mode, which may be a supported mode. |
| `uint32_t refusal_reason` | `CV_VIDEO_REFUSAL_NONE` for a supported field; otherwise the first refusal cause. It is also `NONE` for a field already refused in a loaded state, with no further cause after the load. Test `supported`, not the reason. |
| `uint64_t frame_number` | Completed-field counter, starting at `1`. |
| `uint64_t completed_at_tick` | Exact guest tick of completion (59736 for frame 1, 119472 for frame 2). |

The public enums are `cv_video_mode` (`GRAPHICS_I=0`, `GRAPHICS_II=1`,
`MULTICOLOR=2`, `TEXT=3`, `ILLEGAL=4`) and `cv_video_refusal` (`NONE=0`,
`TEXT=1`, `MULTICOLOR=2`, `EXTERNAL_VIDEO=3`, `ILLEGAL_MODE=4`). `TEXT` and
`MULTICOLOR` are reserved refusal values: they keep their numbers and are no
longer reported. Refusal precedence is illegal mode first, then external video:
an Illegal mode reports `ILLEGAL_MODE` even when R0 bit 0 is also set; a
Graphics I, Graphics II, Text or Multicolor field with R0 bit 0 set reports
`EXTERNAL_VIDEO` with that mode. The refusal
cause is captured once at the first active-line latch or per-pixel external
video observation and published when the field completes.

The diagnostic fields `completed_mode`, `completed_refusal` and the
`field_refused*` members are internal and diagnostic-only. They are deliberately
excluded from the machine save-state schema, so the query's mode and reason are
not preserved by a state round-trip; a state import still reproduces the same
supported/refused frame output because the frame buffers and completion
metadata are part of the schema. After a successful import `has_completed_field`
is cleared, so `completed_mode`/`completed_refusal` are unobservable and are
recomputed at the next field completion. The loader also resets
`field_refused`, `field_refused_mode` and `field_refused_reason` to their
`cv_vdp_reset` defaults, so no destination attribution leaks. Supported content
never sets `field_refused`; an unsupported-field mid-field save is therefore
outside the supported-content oracle and is not claimed to resume that
attribution. `cv_video_frame_info` and `cv_machine_copy_video_frame` are
unchanged by this query.

## Save-state API

The three functions are additive and use caller-owned storage:

```c
cv_status cv_machine_get_state_size(const cv_machine *machine, size_t *out_size);
cv_status cv_machine_save_state(const cv_machine *machine, uint8_t *buffer,
                                size_t capacity, size_t *out_len);
cv_status cv_machine_load_state(cv_machine *machine, const uint8_t *buffer,
                                size_t length);
```

`cv_machine_get_state_size` reports an exact, nonzero size that depends on the
loaded cartridge kind: a MegaCart session is 5 bytes larger than a flat or
empty one. Query it after every cartridge load. It is fixed for a session and
does not change across advance, reset, video/audio copies or a save/load
cycle. `cv_machine_save_state` writes exactly that size
into the caller buffer and sets `*out_len`; saving is a pure read and never
mutates the machine. A one-byte-short buffer returns `CV_STATUS_BUFFER_TOO_SMALL`,
writes no bytes and leaves `*out_len` unchanged. A NULL machine, buffer or
output returns `CV_STATUS_INVALID_ARGUMENT`; a buffer overlapping the machine
struct or its cartridge storage also returns `CV_STATUS_INVALID_ARGUMENT`.

The capability bits `CV_CAP_SAVE_STATE` (value `512`, bit 9) and
`CV_CAP_RAM_WRITE` (value `1024`, bit 10) are advertised. The new statuses are
`CV_STATUS_STATE_MISMATCH` (17) and `CV_STATUS_STATE_INVALID` (18); a short save
reuses `CV_STATUS_BUFFER_TOO_SMALL` and a NULL/aliased buffer reuses
`CV_STATUS_INVALID_ARGUMENT`.

The envelope is fixed-width little-endian with no struct `memcpy` and no
padding. The header is an 8-byte magic `CVMSTA01`, a `uint32_t` schema version
(3 for a flat or empty session, 4 for MegaCart), a `uint32_t` block count (six,
or seven for MegaCart), a `uint32_t` payload length, a `uint32_t`
flags field, a `uint64_t` guest tick and a CRC-32 over the rest. The identity
block carries the profile, boot route, cartridge kind, admitted cartridge size,
an 8-byte FNV-1a firmware digest and an 8-byte FNV-1a cartridge digest (zero
when no cartridge is loaded). The six state blocks cover CPU micro-step and bus
continuation state, RAM, VRAM and both frame buffers, VDP registers, latches and
status, PSG registers, phase, noise and sample counters, guest time, frame
numbers, boot route, the input snapshot and output epochs. Pointers, padding,
host clocks, test seams, renderer work counters and output-only bytes are
excluded. The PSG sample block is canonical: only the meaningful
`block_sample_count` prefix is serialized, the unused fixed-width tail is zero,
and a nonzero tail is refused.

The seventh MegaCart block holds the selected bank. Loading a flat state into
a MegaCart session, or the reverse, returns `CV_STATUS_STATE_MISMATCH`.

The envelope ends with one more length-prefixed field, not counted in the block
count: the 4-byte partial sum of the unfinished PCM sample. Its magnitude may
not exceed 16384 for each tick of that interval; a larger value is refused.
Schemas 1 and 2 are the flat and MegaCart layouts without this field. They
still load and are never written. Such a state holds no partial sum, so the
loader assumes the mix has had its restored value for the whole unfinished
interval. If the output changed inside that interval, the first sample after
the load can differ from an uninterrupted run; later samples are the same.
New states are 8 bytes larger. Older cores refuse them with
`CV_STATUS_STATE_INVALID`; this follows from the older loader's length check
and was not run against a published binary. Loading an older RetroArch save
file has not been tried in a frontend.

The digests are identity, not authentication, and are not rights. The envelope
never embeds firmware or cartridge bytes; the caller reloads the same content
and the identity check refuses anything else. A state is host-local: it is not
portable to a core that does not know its schema, and it is refused after a
content change.

Loading is a two-pass validate-then-commit operation with no heap allocation.
The loader validates magic, schema, block count, payload and field lengths,
flags, CRC-32, identity equality, field ranges (including every stored color
index) and input masks before writing anything. Every refusal leaves the guest
state unchanged, so the machine saves the same bytes as before.

Loading decodes into scratch storage held in the machine. It allocates nothing
at load time and needs little stack, which is checked on a thread with a 64 KiB
stack where the host can create one. That storage makes each machine about 139 KiB larger.

Schema 1 still loads, so a flat-cartridge state saved by version 0.3.0, 0.4.0, 0.5.0, 0.6.0 or 0.7.0 is expected to load. States
saved by builds of the first two were loaded once, with original fixtures, and
a 0.8.0 build from before averaged audio loaded one state saved by the
published 0.7.0 core from a blank cartridge, once;
no automated test in this repository loads a state saved by an older version.
A state saved before behavior revision 3 keeps its stored status bits 4-0 on load and the next scanned line rewrites them while 5S is clear; a pending register write completes from the stored latch. The repository tests load states of that shape built through the current code, and no older binary is run.
Revision 4 also applies the saved first control byte to the low VRAM address
when a schema 1 or 2 state contains a pending command. The loader does this after
validation. An intervening data access then follows revision 4 addressing.
The state contract tests a constructed prior representation. The installed
consumer checks continuation from a checkpoint written by the corrected core.
Continuation follows the behavior revision of the loading core. A state saved
by version 0.3.0 or 0.4.0 part way through a Text or Multicolor field refuses that one field
(`supported` is `0`, reason `NONE`) and then publishes. A state saved exactly
on a field boundary carries no refused field. The repository tests check that
continuation with states built through test seams, using original fixtures.

Saving immediately after a load differs from the loaded bytes only in the two
output-availability fields that a load clears and in the CRC-32. Loading and
saving again then gives identical bytes.

The exact refusal mapping is:

| Condition | Status |
| --- | --- |
| NULL machine or buffer, or a buffer overlapping the machine struct or its cartridge storage | `CV_STATUS_INVALID_ARGUMENT` |
| Empty, truncated, oversized, bad magic, a length that does not belong to the schema, wrong block count, wrong payload or per-field length, invalid boolean byte, out-of-range field (including the partial sum), non-canonical PSG tail, invalid input mask or direction pair, or wrong CRC-32 | `CV_STATUS_STATE_INVALID` |
| A schema of the other cartridge kind, an unknown schema at the current length, or any identity difference (profile, boot route, cartridge kind, admitted size, firmware digest, cartridge digest) | `CV_STATUS_STATE_MISMATCH` |
| `cv_machine_save_state` with a one-byte-short buffer | `CV_STATUS_BUFFER_TOO_SMALL` |

The CRC-32 is an integrity check, not authentication. A bit flip in guest data
(RAM, VRAM or frame pixels) presented with a recomputed CRC is accepted as a
different valid state by design; the same flip with the original CRC is refused
as `CV_STATUS_STATE_INVALID`. A state saved before a cartridge replacement or on
a different boot route is refused as `CV_STATUS_STATE_MISMATCH`, while reset
preserves identity so a pre-reset state still loads after reset.
A successful load restores every serialized field, then clears
`has_completed_field` and `psg.block_available`, so the next
`cv_machine_copy_video_frame` and `cv_machine_copy_audio_block` return
`CV_STATUS_VIDEO_NOT_READY` and `CV_STATUS_AUDIO_NOT_READY` until fresh output
exists. The next advance matches the uninterrupted run. This is proven at named
ticks including an instruction boundary, a mid-instruction micro-step, a
mid-bus-cycle tick, a mid-field tick, a tick with a published output epoch and
a tick before the first completed field, with each future endpoint anchored to
an independent epoch boundary. Reset preserves the machine identity, so a
pre-reset state still loads after reset; cartridge replacement changes the
identity, so older states are refused.

## Borrowed system-RAM span and frontend cheats

`cv_machine_get_memory_span` returns a borrowed mutable span over the machine's
1,024-byte system RAM for `CV_MEMORY_SYSTEM_RAM` only:

```c
cv_mutable_byte_span span;
cv_status status = cv_machine_get_memory_span(machine, CV_MEMORY_SYSTEM_RAM, &span);
```

On success `span.data` points at the machine's `ram` array and `span.size` is
exactly `CV_RAM_SIZE_BYTES` (1,024). The pointer is stable until
`cv_machine_destroy` and is never reallocated by reset, cartridge replacement or
state import; a write through the span is a guest-state mutation visible to the
next guest read and captured by the next state save. The span exposes only
system RAM: VRAM, firmware, cartridge and host memory are never exposed. A NULL
machine or output, or any region other than `CV_MEMORY_SYSTEM_RAM`, returns
`CV_STATUS_INVALID_ARGUMENT` without writing the output. `CV_CAP_RAM_WRITE`
(value `1024`, bit 10) is advertised.

The libretro adapter exposes the same 1 KiB through
`retro_get_memory_data(RETRO_MEMORY_SYSTEM_RAM)` and
`retro_get_memory_size(RETRO_MEMORY_SYSTEM_RAM)`; `SAVE_RAM`, `RTC`, `VIDEO_RAM`
and `ROM` return `NULL`/`0`. RetroArch `.cht` cheats address this flat span:
`cheatN_address` is a flat decimal offset `0x0000`–`0x03FF` into the 1 KiB
system RAM (the guest sees it mirrored at `$6000`–`$7FFF`), and `cheatN_value`
is the decimal byte to write. Use `cheatN_handler = 1` and
`cheatN_cheat_type = 1` for a RetroArch-handled raw RAM write; the `address` and
`value` fields are decimal, not hexadecimal. `handler = 0` (emulator-handled)
cheats are refused with a single loud log, because there is no core-side cheat
engine. A RAM cheat changes guest state and therefore later save states and
replays; the core makes no netplay or runahead determinism claim.

## Declared video subset and timing model

Supported output is Graphics I, Graphics II, Text or Multicolor, all with
external video disabled. Graphics I is selected with all mode bits clear,
Graphics II with only R0 bit 1 set, Multicolor with only R1 bit 3 set and Text
with only R1 bit 4 set. R1 bit 7
is the 4/16K VRAM selector and is accepted; the core models 16 KiB VRAM, so a
4 KiB guest that relies on 12-bit address wrap is not qualified. Graphics II
renders 32 × 24 cells of 8 × 8 pixels: the name table is
at R2 low four bits × `$400`, the screen third selects the pattern/color block, R4 bit 2 and
R3 bit 7 select the pattern and color bases, R4 bits 1:0 and R3 bits 6:0 mask
the character code, and eight per-row color bytes color each row. When display
is enabled, Graphics I sprites are rendered from the
32-entry sprite attribute table with 8 × 8 and 16 × 16 sizes, magnification,
early clock, Y+1 placement where `$00–$DF` is a normal screen coordinate and
`$E0–$FF` is a negative top bleed-in, and raw X placement; only `$D0` terminates the scan and
`$C0` hides only its own sprite; the four lowest-index sprites draw on a line and
the lowest index wins overlaps. Graphics II composites the same sprites with the
same priority and transparency.

Text renders 40 × 24 cells of 6 × 8 pixels, with a 6 pixel left and a 10 pixel
right backdrop border. The name table is at R2 low four bits × `$400`, 40 names
per row, and the pattern table at R4 low three bits × `$800`. Pattern bits 7 to
2 are the six pixels; R7 high nibble colors set bits and R7 low nibble clear
bits. Text draws no sprites and sets no new 5S or C, while latched status bits,
F and NMI behave as in the other modes.

Multicolor renders 64 × 48 blocks of 4 × 4 pixels. Each name (R2 low four bits
× `$400`, 32 per row) selects a pattern at R4 low three bits × `$800`; its byte
`(y / 4) % 8` colors two blocks, the high nibble on the left. R3 is not used.
Sprites, fifth-sprite status and collision behave as in Graphics I. Text and
Multicolor follow TI documentation and are not measured on hardware.

The status byte exposes fifth-sprite 5S/FS and
pattern-bit collision C, and a non-zero sprite color composites over the live
background. A display-off field publishes the backdrop only when its
configuration is supported. A source
color nibble of zero resolves through Register 7; backdrop zero resolves to
palette index `1` (black).

The nominal profile model uses a 10.738635 MHz VDP master clock, three master
ticks per CPU T-state, and one pixel event per two master ticks. It models 342
pixel positions by 262 lines, giving 228 CPU T-states per line and 59736 per
field. Reset places pixel `(0,0)` at the origin with zero line/dot subphase.
For each CPU T-state, CPU/bus service occurs first, then three VDP master ticks
run; pixel samples occur on the resulting pixel-clock events. Thus a CPU write
affects later samples. This ordering and reset phase are deterministic project
policies, not measurements of console bus/fetch arbitration or hardware reset
phase.

The VDP sets F after the last active line regardless of interrupt enable. Its
interrupt output is modeled as the current level `F AND R1.IE`; the CPU's NMI
edge detector observes that level on later CPU ticks. Enabling IE while F is
pending asserts the level. A status-port read returns and clears F and resets
the two-byte control-write phase. An unchanged asserted level does not create a
new NMI edge on every tick. The installed original guest reads status in its
`$0066` handler and increments RAM, proving the VDP-to-CPU path for this
declared model.

The returned field is qualified only for the four display rules above. External
video (R0 bit 0) and mixed or illegal mode bits are refused with
`CV_STATUS_VIDEO_UNSUPPORTED`. A change between modes that takes two register
writes can pass through a mixed setting: a line starting between the two mode
writes refuses the field. Refusal is evaluated at each active line's start
for mode bits, while external video (R0 bit 0) is additionally re-checked at
every active pixel; a mode-bit write after the final active line's latch does
not taint the field. The R1 bit 7 4/16K selector is accepted. RGB conversion
(see [Nominal palette](#nominal-palette) for the reference colors), ordinary
BIOS boot, physical controller wiring, analog sound quality, other profiles
and broader hardware accuracy remain unqualified. Raw digital PCM for the
declared diagnostic PSG model is qualified below. The available
[TI TMS9918A/TMS9928A/TMS9929A data manual](https://www.bitsavers.org/components/ti/TMS9900/TMS9918A_TMS9928A_TMS9929A_Video_Display_Processors_Data_Manual_Nov82.pdf)
supports the port protocol, mode/table layout, palette and nominal clock/raster
counts. The [ColecoVision technical
manual](https://www.colecovisionaddict.com/manuals/Colecovision_Technical_Manual.pdf)
describes the platform's VDP interrupt as a Z80 NMI. Those sources do not
qualify every console revision, VDP fetch slot or reset-to-raster phase.

## Nominal palette

```c
cv_status cv_get_palette_rgb888(cv_profile_id profile, uint8_t *rgb, size_t capacity);
```

Frames stay palette indices. A host that wants colors copies 16 RGB888 entries,
`CV_PALETTE_RGB888_BYTES` (48) bytes in R, G, B order, entry 0 first. No machine
is needed and `CV_PROFILE_BASE_NTSC` is the only admitted profile. A refusal
writes nothing and is checked in this order:

| Condition | Status |
| --- | --- |
| `rgb` is NULL | `CV_STATUS_INVALID_ARGUMENT` |
| Any other profile | `CV_STATUS_UNSUPPORTED_PROFILE` |
| `capacity` below 48 | `CV_STATUS_BUFFER_TOO_SMALL` |

The colors are "nominal", computed from the data manual and
"not measured" on any console or display, and a host may use its own. The source
is Table 2-3 of the
[TI TMS9918A/TMS9928A/TMS9929A data manual](https://www.bitsavers.org/components/ti/TMS9900/TMS9918A_TMS9928A_TMS9929A_Video_Display_Processors_Data_Manual_Nov82.pdf),
which gives Y, R-Y and B-Y for the TMS9928A/9929A with zero difference at 0.47.
Red is Y plus the R-Y difference, blue is Y plus the B-Y difference, and green
solves the [BT.601](https://www.itu.int/rec/R-REC-BT.601) luma weights. Values
are clamped to 0..1 and scaled to 0..255, rounding half up. No gamma correction
is applied.

Entry 0 is transparent and is given as black. The core resolves color 0 to the
backdrop, and a color 0 backdrop to black, so frames the core draws do not
contain index 0. A loaded state can carry index 0, which the table shows as
black. Every frame index is below 16: loading refuses a state with a larger
color.

## Copied mono PCM API

`CV_CAP_AUDIO_PCM_S16_MONO` advertises copied, signed 16-bit mono PCM. It does
not promise host playback, resampling, analog output, or physical-console
sound quality. The fixed values are:

| Constant | Value |
| --- | ---: |
| `CV_AUDIO_SAMPLE_RATE_HZ` | `48000` samples/second |
| `CV_AUDIO_FORMAT_S16_MONO` | `1` |
| `CV_AUDIO_MAX_SAMPLES_PER_ADVANCE` | `13410` `int16_t` elements |
| `CV_STATUS_AUDIO_NOT_READY` | `15` |
| `CV_STATUS_AUDIO_BUFFER_TOO_SMALL` | `16` |

The statuses are appended after the existing video and input statuses.
`cv_audio_block_info` reports sample rate, format, sample count, reserved zero,
the first session-wide sample index, and the guest-tick interval of the last
accepted advance. The destination capacity is measured in `int16_t` elements;
only `sample_count` elements are copied.

```c
int16_t pcm[CV_AUDIO_MAX_SAMPLES_PER_ADVANCE];
cv_audio_block_info block;
cv_status status = cv_machine_copy_audio_block(
    machine, pcm, CV_AUDIO_MAX_SAMPLES_PER_ADVANCE, &block);
```

The function copies the latest accepted advance's block and never consumes it.
It writes the complete metadata object on success, with all padding initialized
to zero and `reserved` set to zero. Repeating a copy returns the same block
without advancing time or changing device state. Before the first accepted
advance after create, reset, or successful cartridge replacement, audio is
unavailable and the call returns `CV_STATUS_AUDIO_NOT_READY`. Every accepted
advance publishes a block, including an empty block when no sample boundary
falls inside that interval. A ready-empty block has valid metadata and copies
zero samples; an all-zero block is valid silence. The next accepted advance
replaces the prior block. Refused advance/content operations preserve the
existing block and machine continuation.

Boundary `n` is guest T-state `ceil(n * 3579545 / 48000)`. For a nonempty
block, sample `i` is the average of the sound mix over the T-states after
boundary `first_sample_index + i` up to and including boundary
`first_sample_index + i + 1` (74 or 75 of them), truncated toward zero. The
metadata tick range is `(guest_tick_begin, guest_tick_end]` and sample indexes
continue from zero until reset or successful content replacement. At the
reset-origin phase, boundaries occur at ticks `75, 150, 224, 299, 373, 448,
523, 597, 672, 746, 821, 895, 970, ...`. This integer cadence does not use a
host clock or floating-point arithmetic.

Refusals follow a fixed order: null machine/info or null samples with nonzero
capacity returns `CV_STATUS_INVALID_ARGUMENT`; then unavailable audio returns
`CV_STATUS_AUDIO_NOT_READY`; then a ready nonempty block with null samples
returns `CV_STATUS_INVALID_ARGUMENT`; then insufficient capacity returns
`CV_STATUS_AUDIO_BUFFER_TOO_SMALL`; finally copied-extent overlap or address
overflow returns `CV_STATUS_INVALID_ARGUMENT`. Overlap is checked against only
`sample_count * sizeof(int16_t)` bytes actually copied, not the unused portion
of `sample_capacity`, and `sizeof(cv_audio_block_info)` bytes at `out_info`.
Every refused call preserves all caller outputs and machine state. Ready-empty
copies accept null samples with zero capacity and write metadata only.
Successful copies write exactly the sample bytes and the complete metadata
object; bytes outside both output spans remain unchanged. Since overlap checking
uses copied extents, metadata can occupy advertised sample capacity beyond the
sample bytes when the output spans are disjoint. Calls on a given handle must be serialized with other
operations on that handle.

## Declared PSG and PCM model

The profile's nominal input is 3,579,545 CPU/PSG clocks per second. The original
coordinated `av.bin` guest writes `$3F,$84,$03,$90` through the real CPU to the
PSG window. Its accepted-write ticks are `40,91,142,193`; the
independent tone oracle uses period 52, a /16 divider, zero attenuation, a
first toggle at tick 832, and integer Q12 bipolar output. The samples ending at
ticks 75 and 150 are silent, the one at 224 is `-1771`, those at 299 through
821 are `-4096`, the one at 895 is `2988` and the one at 970 is `+4096`. The consumer also exercises literal tone continuation, periodic and
white-noise vectors, mute, and gain/sample endpoints. These values qualify the
declared digital model, not listening quality or analog output.

Each T-state advances in this order: the Z80 consumes the prior bus WAIT and
VDP NMI; CPU pins advance; the bus services a request once and recomposes
current WAIT causes; the VDP advances three master clocks; the PSG advances
one input clock; then the mix is added to the sample's partial sum, a due PCM
sample is emitted as the average and guest time increments. A
write accepted on its T-state counts that PSG clock as READY edge one; the
32nd modeled edge releases READY for the following CPU sample. Independent
M1 and other WAIT causes remain live across the PSG release and are cleared
from their own sources, never from a saved combined WAIT pin. TI documents the
SN76489AN tone divider, attenuation and register protocol, while exact Coleco
bus decode and cycle phase remain model decisions. The console logic sheet is
a later redraw, and MAME implements a narrower PSG write mirror; the project
uses all low-byte writes `$E0–$FF` based on the redraw's decoder. Noise seed,
LFSR taps/output polarity, period-zero behavior, mixer gains, reset phase and
exact READY timing are explicit compatibility policies where the manufacturer
documentation does not specify them. See the cited [TI SN76489AN data
manual](https://ftp.whtech.com/datasheets%20and%20manuals/Datasheets%20-%20TI/SN76489.pdf),
[ColecoVision technical manual](https://www.colecovisionaddict.com/manuals/Colecovision_Technical_Manual.pdf),
[console logic redraw](https://www.colecovisionadam.com/Coleco/adam/Documents/Manual/Console-Schematic.pdf),
[Zilog Z80 CPU manual](https://www.zilog.com/docs/z80/um0080.pdf), and
[MAME Coleco driver](https://github.com/mamedev/mame/blob/ca22ea616c031b9afeb5dad5533d419278c90c43/src/mame/coleco/coleco.cpp).

The average is a model of the digital mix, not of the analog output, and has
not been compared with hardware. With tone period 1 a single value per sample
gave a 15.9 kHz tone and the average mostly cancels it. By computation from
this rule, a period-1 tone is about 19 dB quieter than with one value per
sample, but not silent; software that plays samples by stepping the volume of
such a tone is affected, and no title was tested.

The coordinated diagnostic handles real VDP F/NMI events: guest code reads
status and scans both controller strobe modes during blanking before drawing
the four raw input bytes into the first row of the indexed image. Five runs of
the same guest and four 119,472-T-state input epochs produce 6,408 samples per
run through tick 477,888, with matching RAM, frame, scan and NMI observations.
Fresh, split and two-handle interleaved runs compare every indexed sample to
the independent oracle; block segmentation may differ while the stream and
session indexes must match. Each installed consumer is bounded to 10,000,000
guest T-states, 60 seconds and 1 MiB of owned sample storage. The canonical
checker repeats this public proof after installation and relocation. The
fixture recipe, byte identity, expected inputs and limits are recorded in
[`fixtures/README.md`](../fixtures/README.md) and
[`fixtures/manifest.json`](../fixtures/manifest.json).
