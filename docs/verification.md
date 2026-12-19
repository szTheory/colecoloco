# Verification and evidence

## Commands and scope

Run the canonical local check from the repository root:

```sh
python3 tools/check.py
```

It verifies the pinned CPU source and license notice, regenerates the original
fixtures, configures and builds the normal CMake tree, checks the exact CTest
inventory, and admits the installed diagnostic payload against checked
expectations before guest execution. Eight independent C consumers use data
discovered from the installed package. The check then moves the full install
prefix, rediscovers the data, and repeats those consumers. It also runs causal
evidence controls and API, firmware boot, bus, VDP, input, PSG and replay
contracts under AddressSanitizer and UndefinedBehaviorSanitizer when the
compiler and runtime support them. Evidence is written to
`build/check/evidence.json`; package-specific results are written to
`build/installed-tracer.json`. These are generated local evidence, not source
inputs.

The eight independent consumer targets are `colecoloco_consumer`,
`colecoloco_video_consumer`, `colecoloco_input_consumer`,
`colecoloco_av_consumer`, `colecoloco_boot_consumer`,
`colecoloco_game_consumer`, `colecoloco_relay_consumer` and
`colecoloco_probe_fixture_consumer`. The extracted archive path uses their default
selection, one configure/build, extracted source copies and data discovered
from the extracted prefix; no build-tree fixture fallback is enabled.

The canonical check also runs the embedding checks. They work on scratch copies
of the source outside the repository, build a parent project that uses
`add_subdirectory` and a library-only install, and are not CTest cases. Run them
alone with:

```sh
python3 tools/check.py --embed
```

Every install, with or without diagnostics, places `LICENSE`, `NOTICE`,
`THIRD-PARTY-NOTICES.md` and `third_party/NOTICE.z80` under
`share/licenses/colecoloco` (the CMake data directory). A parent project that
adds the source installs none of them; it carries those terms into its own
package.

The focused harness checks and component loop are:

```sh
python3 tools/check.py --self-test-runner
cmake --build build
ctest --test-dir build --output-on-failure
```

The harness command checks fixed inventories, parser/refusal behavior,
symlink-safe fixture output, sanitizer reports/instrumentation and causal
runner/RAM/video/input/audio/boot/game controls. CTest executes the exact
native inventory, including installed and relocated public consumers. The
canonical check remains required for fixture provenance, package evidence and
sanitizer runs.

### PSG WAIT and VDP NMI order

`replay.contract` uses a project-authored cartridge assembled in memory by
the C11 replay test. It boots with the original diagnostic shim, enables VDP
interrupts, writes to the PSG, and reads VDP status in its RAM handler. The
source and generated guest bytes are Apache-2.0. The test requires no
assembler, external ROM, or BIOS image.

The emitter zero-fills a 32 KiB cartridge and writes 76 bytes starting at
`$8000`. The SHA-256 of the resulting bytes is
`244134dfd433367778704d6ba1ab0edf326022414829928aaaed004f8cc0a0f8`.
Build the `test_replay` and `colecoloco_fixtures` targets and run
`ctest --test-dir build -R '^replay\.contract$' --output-on-failure` from the
source root to reproduce the check.

The expected trace follows OUT at `$8044` through one PSG dispatch, CPU
WAIT, NMI entry after the instruction, the pushed return address, the status
read, and the resumed store at `$8046`. After RETN the store writes the
handler's status byte `$80` to `$60FE`. Saving and restoring with the CPU's
NMI already latched during WAIT reproduces the continuation. A test-only
control defers the pending NMI until after the store writes `$FF`, causing
the stacked return address check to reject `$8049`.

The Zilog, Coleco and TI manuals
establish the CPU and device ordering. Guest-tick alignment is specific to
the base-NTSC model. It provides no measurement of the physical board's
signal timing or the VDP assertion dot.
[Zilog Z80 CPU User’s Manual](https://sm0vpo.com/_pdf/Z/Z80_cpu.pdf) ·
[ColecoVision Technical Manual](https://www.colecovisionaddict.com/manuals/Colecovision_Technical_Manual.pdf#page=4) ·
[TI VDP Data Manual](https://www.bitsavers.org/components/ti/TMS9900/TMS9918A_TMS9928A_TMS9929A_Video_Display_Processors_Data_Manual_Nov82.pdf)

## Claim ladder

The evidence in this document supports exactly three tiers of claim.

**What the synthetic/model and canonical evidence proves.** The machine is a
deterministic, bounded C11 core: the same inputs and advance schedule reproduce
the same outputs. It admits flat cartridges of 1 to
32,768 bytes and MegaCart images of 64, 128, 256, 512 or 1024 KiB, renders Graphics I,
Graphics II, Text, Multicolor and sprites, saves and restores
state with deterministic rewind, exposes exactly the 1 KiB system-RAM map to a
host, and works through both an installed and a relocated consumer package. Flat
sizes follow MAME's model and are not measured on hardware; what a real board
returns above a 4 KiB chip is unverified. The
causal must-fail controls show the oracles can fail for their named reasons. Sound and timing items are model-derived or cited as stated, and the noise cross-check changed nothing. The installed and relocated
consumers exercise a 64 KiB MegaCart image only, including one mid-run save
restored into a fresh machine; the other MegaCart sizes and the rest of the
MegaCart save-state behavior are covered by source-level tests only.

**What it cannot prove.** The evidence cannot prove stock BIOS boot, retail
cartridge behavior, physical controller behavior, hardware accuracy, analog
audio, or broad ColecoVision compatibility. Text and Multicolor are checked
against literals derived from TI documentation, with original test inputs only.
It is model-derived digital evidence, not a recording or measurement from a
physical console.
MegaCart behavior follows MAME and is not measured on hardware. The libretro
adapter loads MegaCart images of 64, 128, 256, 512 or 1024 KiB, chosen by size
alone. A 1 MiB file loads as MegaCart, although MAME treats a loose 1 MiB file
as an X-in-1 multicart, which is not supported. A truncated dump whose length
is one of the MegaCart sizes loads with the wrong fixed bank. No MegaCart game
has been run and no MegaCart hardware measurement has been made. The public
repository's `libretro/test_adapter_megacart.c`, which is not a CTest case,
checks the five sizes, refusals, reset, replay after restore and cross-kind
refusal through the adapter, with synthetic images above 64 KiB.

**Over-claim boundary.** No result extends into a retail-compatibility claim, a
netplay or runahead determinism claim, a claim about other mappers, SGM, ADAM or PAL, or a claim
that a full LibFuturo adapter exists. The LibFuturo onboarding document in the
source tree (`docs/libfuturo-onboarding.md`) makes proposals and selects no
adapter.

## Exact evidence inventory

The normal evidence inventory is fixed independently from observed output. It
is listed in `tests/inventory.json` in the source tree; each ID must occur once
with status `passed`. Missing, duplicate, unexpected, skipped or unsupported
records fail the canonical check. CTest discovery must match the names listed
there, in registration order.

`state.fuzz` first loads one out-of-range value for each of a listed set of
checked fields; each must be refused. It then loads a fixed number of mutated
states from a fixed seed, changing one field at a time in most cases and
repairing the checksum so the parser sees the change. A wrong length, a stale
checksum or a changed identity must be refused, and a minimum number of changed
fields must load. A range check that is not in the list is tested only by the
random values. The test fails if it runs for more than 120 seconds.

| ID | Evidence source |
| --- | --- |
| `package.installed` | Independent consumer linked to the installed package |
| `package.relocated` | Same consumer after moving the install prefix |
| `package.data_installed` | Eight diagnostic consumers use admitted data from the installed prefix |
| `package.data_relocated` | The eight consumers repeat after the prefix moves and package data is rediscovered |
| `package.version_exact` | Unversioned and exact 0.8.0 discovery succeeds; an older and a newer versioned request are refused |
| `package.provenance` | Installed source records, notices, build identity and data match checked expectations |
| `control.package_integrity` | Each of 12 named package corruptions, including a boot image digest and boot consumer source, is refused before guest execution |
| `package.archive_roundtrip` | The exact qualified prefix archive passes bounded preflight and byte/hash checks, six extracted refusal controls, and actual boot/game/A/V proof |
| `benchmark.correctness` | Installed Release benchmark passes literal/replay correctness, work/storage bounds and finite ordered measurements |
| `boot.synthetic_reset` | CPU fetches the original synthetic reset vector |
| `ram.diagnostic` | Consumer reads literal instruction-derived RAM results |
| `advance.halt_budget` | Exact bounded work and HALT continuation remain separate |
| `source.admission` | Pinned CPU source commit, digest and notice check |
| `api.lifecycle` | Create, advance refusal and output postconditions |
| `api.identities` | Profile, route, capability and device identities |
| `api.copy_reset_replace` | Copied cartridge, reset preservation and replacement session |
| `api.isolation_continuation` | Per-machine state and split-advance continuation |
| `bus.memory_map` | Memory-region edges, RAM aliases and ignored writes |
| `bus.io_decode` | I/O windows, directions, low-byte decode and mirrors |
| `cpu.reset` | Real reset fetch order through the synthetic shim |
| `cpu.read_write_io` | Selected CPU reads, writes and port cycles through the adapter |
| `cpu.wait_once` | Held transaction, preserved read value and once-only dispatch |
| `cpu.nmi` | Isolated injected NMI fetches `$0066`, reaches the RAM handler and returns |
| `cpu.halt_continuation` | HALT and split-call CPU continuation |
| `timing.provisional_m1` | Isolated one-extra-wait-per-M1 model assumption |
| `api.refusal_transaction` | Invalid operations preserve caller outputs and live state |
| `advance.boundaries_overflow` | Accepted budget edges and refused cumulative overflow |
| `boot.firmware_refusals` | Invalid normal firmware admission is refused without diagnostic shim fallback |
| `boot.normal_copy` | Public API creates a machine from the exact original firmware fixture |
| `boot.installed` | Installed package proves positive and negative firmware/header boot routes |
| `boot.relocated` | Relocated package repeats the exact firmware/header boot inventory |
| `game.contract` | Source-built guest proves all 21 scenarios, complete state/pixels/audio and public counter rollover |
| `game.installed` | Installed game consumer repeats the admitted scenarios and complete media checks |
| `game.relocated` | Relocated package repeats the same installed game proof |
| `game.replay` | All 21 scripts pass fresh, repeat, split and interleaved captures with exact indexed PCM and full-frame comparisons |
| `guest.exhaustion` | Bounded loop/HALT are not mistaken for guest completion |
| `control.wrong_oracle` | Installed consumer rejects a wrong RAM literal |
| `control.missing_output` | Installed consumer rejects omitted required success output |
| `control.wrong_boot_oracle` | Wrong expected header entry is rejected at the guest RAM literal |
| `control.missing_boot_output` | Successful child with a missing boot result is rejected by the closed inventory |
| `control.game_wrong_state` | Mutated guest state fails at the named scenario and input epoch |
| `control.game_wrong_input` | Altered logical direction input fails the independent game-state assertion |
| `control.game_wrong_pixel` | Mutated expected pixel fails the complete-frame comparison |
| `control.game_wrong_audio` | Mutated expected PCM fails the independent audio assertion |
| `control.game_missing_proof` | A successful child without the complete game proof is rejected |
| `control.runner_failure` | Nonzero child runner cannot become success evidence |
| `control.inventory` | Missing, duplicate, unknown or skipped evidence and missing CTest fail |
| `vdp.contract` | CPU ports, raster timing, F/NMI edge behavior and field lifecycle |
| `video.installed` | Installed public consumer proves frame pixels, metadata and VDP NMI RAM |
| `video.relocated` | Relocated package independently proves the same public video contract |
| `control.wrong_pixel` | Wrong literal pixel is rejected after package and fixture setup succeeds |
| `control.missing_frame` | A false-ready expectation at tick 59735 detects `VIDEO_NOT_READY` |
| `input.contract` | CPU scans, mask validation, selector aliases, held reads, lifecycle and guest strobe timing |
| `input.installed` | Installed consumer proves 48 controls, setter promises, raw scans and full pixels |
| `input.relocated` | Relocated package independently proves the complete controller contract |
| `control.wrong_input` | A changed P1 joystick byte fails with a port/mode/expected/actual diagnostic |
| `control.missing_input` | A valid structured result without the proof marker is rejected |
| `psg.contract` | Literal tone/noise/gain/PCM vectors, register latches and READY edge behavior |
| `replay.contract` | Five same-machine timelines, CPU/VDP/NMI WAIT boundary, complete indexed PCM oracle and the two-part named-tick future-output oracle |
| `audio.installed` | Installed package passes public audio lifecycle and five-run replay proof |
| `audio.relocated` | Relocated package independently passes public audio lifecycle and replay |
| `control.wrong_audio` | One wrong literal PCM sample fails at its named sample/tick expectation |
| `control.missing_audio` | Valid structured results without the audio/replay proof are rejected |
| `state.contract` | Machine-envelope identity/CRC, two-pass transactional refusal, full hostile-import matrix, canonical PSG sample block and coverage/poison/reset/precision/adjacency |
| `vdp.work` | Frozen sprite-stress normal, display-off and terminator work counters and totals |
| `vdp.work_naive` | Must-fail per-pixel control: frozen naive counters, exact SAT-scan attribution and the frozen margin |
| `vdp.graphics_ii` | Graphics II block-boundary rows, table bases, masks and name extent match the frozen oracle |
| `vdp.sprites` | Sprite placement, size, magnification, priority and terminator behavior match the frozen oracle |
| `vdp.fifth_sprite_status` | Fifth-sprite 5S/FS latch and persistence match the frozen status oracle |
| `vdp.collision` | Pattern-bit collision C latching, transparency and persistence match the frozen oracle |
| `cartridge.admission` | Flat images of 1 to 32,768 bytes are admitted; empty and larger sizes are refused by the flat loader |
| `cartridge.extent` | Reads at or above `$8000 + size` return `$FF`, including the 24 KiB `$E000`/`$FFFF` boundaries; 12 KiB and 20 KiB guests built in the tests run and restore. The libretro adapter test runs the same sizes separately |
| `cartridge.refusal` | A refused replacement preserves RAM, ticks, VDP, PSG, controller and profile state |
| `cartridge.capability` | Bits 5–8 and the trailing `cartridge_size_bytes` are reported without changing bits 0–4; MegaCart admission, banking, reset and refused loads behave as documented |
| `cartridge.installed` | Installed consumer proves admission and extent of the four sized guests, and refusal, plus MegaCart bank switching, a mid-run save and restore, and reset, through the public API |
| `cartridge.relocated` | Relocated package independently proves the same sized-guest cartridge contract and MegaCart bank-switching and restore proof |
| `video.modes_installed` | Installed video consumer proves sprite 5S/C status and six Graphics II row literals |
| `video.modes_relocated` | Relocated package independently proves the same sprite and Graphics II scenes |
| `control.cartridge_wrong_extent` | Mutated above-extent expectation fails at the named cartridge extent comparison |
| `control.cartridge_wrong_size` | Mutated 16 KiB profile size expectation fails at the named cartridge size comparison |
| `boot.bios_model` | Synthetic BIOS-like startup model regression with four causal must-fail controls; model test, not stock-BIOS evidence |
| `embed.subproject` | A parent that adds the source sees only its own test, installs only its own file, keeps its prefix and leaves the source tree unchanged |
| `control.embed_unguarded` | With the top-level guard forced open, the parent test inventory is rejected as not parent-only |
| `library.uninstrumented` | The installed and parent-built libraries define no test-seam symbols |
| `control.test_seam_detected` | The same symbol lookup finds both seam symbols in the separate test library |
| `library.c_only` | A fixture-free copy configures, builds, installs and is consumed with Python discovery disabled |
| `control.library_python` | With diagnostics forced on, the same configure is refused because Python discovery is disabled |
| `library.names` | The installed file is the project-named static library and every external symbol it defines starts with `cv_` |
| `control.symbol_collision` | Without the renaming macros, a second Z80 object in the parent fails to link with duplicate symbols |
| `package.licenses` | The library-only install holds the license and three notice files, byte-identical to the source files |
| `control.license_missing` | An install rule without `NOTICE` is rejected as an incomplete set of notices |
| `rights.consistent` | The scanned product files are UTF-8 (binary files aside) and contain none of the listed local-use or unselected-license phrases |
| `control.rights_phrase` | A listed phrase appended to a README copy, wrapped across two lines, is rejected by file and phrase; a copy with a non-UTF-8 byte is refused by name |
| `host.installed` | A host built only from the installed package loads firmware and cartridge and gets one frame, its RGB and one audio block per field |
| `host.relocated` | A second build of that host against the moved package repeats the proof |
| `control.host_consumer` | Twenty-two named changes to the host's own behavior each make it fail for that change's exact reason |

Result text is not substituted for an executed assertion. The CTest names are a
separate exact inventory. ASan and UBSan are separate runs of the native
contracts; the installed benchmark is not built or repeated in sanitizer lanes.

The host consumer in `tests/host_consumer` installs a fixture-bearing package,
builds against it with only the public `cv_` API, and repeats the build and run
after moving the prefix. It runs outside CTest, as part of the canonical check,
and alone with `python3 tools/check.py --host`. Each claim below has at least one
named change to the host that must make it fail.

| Claim | What the host does |
| --- | --- |
| One step is one field | Loads firmware and cartridge and gets one checked frame, its RGB from the public palette and one audio block per field |
| One input word drives both controllers | Unpacks directions, fire buttons and keypad codes for two ports and compares the bytes the guest reads; opposite directions, reserved bits and keypad codes 13 to 15 act as neutral |
| OR-ed keypad codes are a hazard | Shows that the codes for keys 1 and 3, OR-ed together, read as key 5 |
| A restored state replays | Saves, then reproduces the next four frames and audio blocks byte for byte, in the same session and in a new one |
| A refused video mode does not end the session | Keeps stepping with audio and input, repeats the last good frame and presents a new one when the mode returns |

The limits of that proof:

- It uses only the project's original fixtures.
- The layout of the input word is a proposal made by this consumer. The library
  does not define it.
- Repeating the last good frame is the consumer's choice. A host may instead
  flag that there is no valid video. The repeated frame is not part of the saved
  state.
- The library cannot tell an OR-ed keypad code from the key it spells. A player
  must compose a key by value, with one source winning, before building the word.
- Part of the refused-mode proof boots by the synthetic route and replaces the
  guest's interrupt handler by writing system RAM.
- Restore was tried at field boundaries, in one process.
- Input and sound during a refused mode are checked only on the part whose guest
  reads both controllers and plays a tone. Its sound is checked for level and
  both polarities, not for phase. The guest that selects external video from the start
  does neither.
- The new frame after the mode returns is recognized by one pixel, three fields
  later. The proof does not say which field first shows it.
- The check does not build or run the host consumer under sanitizers.
- Nothing here claims conformance with, or adoption by, any host SDK.

## State serializer boundary

The production serializer is `src/state.c`:
`cv_machine_get_state_size`, `cv_machine_save_state` and
`cv_machine_load_state` are part of the installed library and cover the whole
machine. The fixed-width envelope binds content by FNV-1a profile/route/
cartridge/firmware identity and CRC-32 integrity, serializes the CPU, RAM, bus,
VDP, PSG and input blocks with a canonical PSG sample block, and loads in two
passes (validate, then commit), so every refusal leaves the guest state and
saved bytes unchanged. A flat or empty session uses schema 3; a MegaCart session
uses schema 4, which adds the selected bank, so its state size is larger. Schema
1 and 2 states, which lack the trailing audio partial sum, still load; the
contract compares them with bytes recorded from the core before averaging. `state.contract` exercises the complete hostile-import
matrix
(truncated, oversized, bad magic, schema/identity mismatch, per-field and range
errors, boolean and input-mask errors, bad CRC, aliased buffers and short/exact
save boundaries), the CRC-corrected guest-data bit-flip policy, and the
coverage, poison, reset, precision and adjacency suites.

The public repository's libretro adapter state test
(`libretro/test_adapter_state.c`), which is not one of the CTest cases, checks
the `retro_serialize`/`retro_unserialize` path over a real machine, including
rewind determinism and refusal without mutation.

The VDP state visitor (`CV_VDP_STATE_FIELDS(X)` in `src/internal.h` and
`tests/state_support.c`) remains a test-only seam. It is compiled only into
test targets, has no declaration in `include/colecoloco.h`, and is not part of
the installed package; it is not a second production serializer. The exact
evidence, CTest and sanitizer inventories include `state.contract` and
`cartridge.contract`.

## Future-output oracle

`replay.contract` proves save-state determinism in two parts. Part A runs one
machine uninterrupted from reset and validates its full timeline against the
existing independent literals: the first 13 PCM samples at their sample ticks
and the epoch frame/RAM/pixel oracle at ticks 119472, 238944, 358416 and
477888. Part B saves at named ticks — an instruction boundary, a genuine
mid-instruction micro-step, a mid-bus-cycle tick, a mid-field tick, a tick with
a published output epoch, a tick before the first completed field, a tick after
reset and a second-epoch tick — loads the state into a fresh machine, requires
the immediate video/audio copies to return `VIDEO_NOT_READY`/`AUDIO_NOT_READY`,
and then requires every subsequent frame, PCM block, RAM byte and frame number
to match the uninterrupted run up to the next independent epoch boundary. A
three-cycle save/load loop reproduces the same future. Runtime must-fail
controls zero the CPU micro-step, drop the serialized bus continuation state,
increment `vdp.completed_frame_number` and `psg.sample_index` with a recomputed
CRC, corrupt identity, corrupt the CRC and invalidate a later field; each must
fail for its named reason, so the oracle is causally live. These literals are
asserted only at their own reset-relative ticks; no mid-run tick is compared to
a reset-relative literal.

## Deterministic renderer work gate

`tools/vdp_oracle.py` derives four independent frozen manifests. The Graphics I
manifest (`tests/fixtures/vdp-oracle-v1.json`) freezes literal pixels, rows and
status facts. The sprite manifest (`tests/fixtures/sprite-oracle-v1.json`) freezes
independent sprite frames, placements and fifth-sprite/collision facts. The
sprite-stress manifest (`tests/fixtures/sprite-stress-v1.json`) freezes named
renderer work counters and totals for a documented recipe. The Graphics II
manifest (`tests/fixtures/graphics-ii-oracle-v1.json`) freezes block-boundary,
table-base, mask, name-extent, display-off and sprite-composite literals plus
refusal and status facts. None of the manifests
is produced from the C renderer or an emulator capture, and none is part of the
installed payload. The canonical check runs `--check` on all four and requires
each to match its recomputed manifest byte-for-byte, naming the manifest and
first differing case on failure.

The work counters are `sat_scans`, `sprite_pattern_bytes`, `occupancy_tests`,
`background_samples` and `composite_slots`; the total is their sum. The
`vdp.work` CTest seeds the normal, display-off, terminator, Text and Multicolor
recipes directly
from the frozen manifest and compares every counter and the total after exactly
one field. The normal recipe has 32 SAT entries with no `$D0` terminator, so it
reports 6,144 `sat_scans`, 32 `sprite_pattern_bytes`, 128 `occupancy_tests`,
49,152 `background_samples`, 49,152 `composite_slots` and 104,608 total, and the
field publishes. The display-off recipe reports zero for every counter and
publishes a backdrop frame. The terminator recipe reports 192 `sat_scans` and
98,496 total and publishes a supported frame, proving the scan stops at `$D0`.
The Phase 10 delta is recorded in the manifest: sprite pattern bytes and
occupancy tests enter the counted path while the five-counter schema and the
recipe stay unchanged. Phase 11 corrected the `background_samples` definition
text to name the latched mode's sampler (Graphics I or Graphics II) and
re-emitted all four manifests; the numeric counters and totals did not change.
The release that added Text and Multicolor drawing added two cases without changing the earlier ones: Text totals
95,232 (no sprite work and 240 background samples per line) and Multicolor
totals 104,608, the same as the normal Graphics I recipe.

The `vdp.work_naive` CTest is the must-fail control. A test-only seam skips the
per-line prepass and scans up to 32 SAT entries at every active display pixel.
It reports 1,572,864 `sat_scans` and 1,671,168 total, while its background and
composite counters stay equal to the normal values; the entire excess is
therefore attributed to `sat_scans`, and the total clears the frozen 15x margin
(15.975x the normal total, 1,671,168 / 104,608). The seam is a work-only
control: it publishes a field rather than refusing, and it is not used for
rendered-pixel evidence. Because the seam skips the per-line prepass, it also
skips sprite rendering and collision latching, so `sprite_pattern_bytes` and
`occupancy_tests` stay zero; the control asserts counters and total only and
never asserts refusal.

If a later phase changes counted work for the same workload, the manifest is
re-frozen deliberately with the delta recorded; it is never loosened, widened or
silently replaced. Wall time and any fields-per-second rate are observations for
a host, never a pass threshold; the deterministic exact count is the only work
gate.

## Installed benchmark and artifact observations

The canonical check runs the optional public-header-only benchmark once against
the installed Release package. The benchmark is not part of the eight positive
diagnostic consumers, relocated repetitions, archive round-trip or sanitizer
runs. It performs one warm-up and three fresh measured runs; each run uses four
119,472-T-state epochs (477,888 guest ticks). All runs together are bounded to
5,000,000 guest ticks, at most 1 MiB of owned PCM sample storage, and a 30-second
child deadline. It reuses fixed buffers, validates RAM/input/full pixels/frame
and NMI, setup/sound/status, every indexed PCM sample and fresh replay outside
the timed section. Only `cv_machine_advance` calls are timed with a monotonic
host clock.

`build/qualification/benchmark.json` is generated local evidence. Its throughput
and p50/p95/maximum advance-call latency are observations for that host, with
finite/ordering/sanity checks and no speed threshold. The process peak RSS is
reported in bytes when the host's `ru_maxrss` units are qualified. If the query
fails, returns no positive value, or uses unqualified units, the result records a
closed unavailable reason instead of failing otherwise-valid benchmark evidence.
RSS remains distinct from the benchmark's owned PCM sample bytes. The JSON records
the installed package/tool/target and fixture/source identity so results can be
interpreted with their inputs. These figures do not establish a cross-platform
performance guarantee.

The schema-2 archive report in `build/qualification/package.json` points to the
current content-addressed `.tar` under `build/qualification/` and records its
SHA-256, byte count, software version, observed target, closed payload and
round-trip result. That result retains parsed `boot_result`, `game_result` and
`av_result` values labelled for the archive, the six named refusal outcomes,
and a finite positive `duration_seconds` measurement. Boot records close the
normal-firmware groups and 8,192-tick controls; game records close all 21
scenarios, 105 replays, 21 groups and the seeded `FFFC → FFFE → FFFF → 0000`
poll-counter rollover; A/V records retain coordinated frame and audio replay
fields. The checker reopens the report and archive, checks the current target,
hash, size and payload, then validates every nested proof field. Status markers
or copied installed results cannot substitute for extracted execution.

The extracted path uses only data and copied consumer sources from the package
archive extraction. Before its one configure/build of the eight default consumer
targets, it separately removes or changes `gem-grid.bin`, the admitted
`tests/consumer/game.c` oracle and `docs/gem-grid.md`. Each mutation must fail
the expected admission check before a consumer launch; the exact saved bytes
are restored and the full payload is readmitted before the positive run. The
closed names are also required by `tests/inventory.json`. An exact owned
schema-1 AV-only report with its matching archive may authorize atomic pointer
replacement after legacy-shape, target and payload checks, but cannot satisfy
schema-2 boot/game proof. Unknown, malformed or foreign files remain untouched.

A later build may produce different library bytes and therefore a different
archive digest; the report is an identity for that qualification, not a
bit-reproducible-build claim or permission to redistribute the archive.

For the qualification re-run on 2026-12-14 (the 2026-11-10 environment
observation was re-confirmed), the locally observed source/build
environment was CMake 4.4.3, AppleClang 21.0.0.21000101, Unix Makefiles,
Release, Darwin arm64 and Python 3.14.4 (the interpreter CMake found; the
`tools/check.py` runner itself ran under Python 3.15.2). These are observations,
not source minimums or qualification of another platform. The source floors for the library
alone (`BUILD_TESTING=OFF`) are CMake 3.21 and a C11 compiler. Tests, fixtures
and diagnostics also need Python 3.10. An installed library consumer needs CMake
and C only.

The canonical `tools/check.py` runner requires POSIX process-group supervision
to enforce bounded output and clean up timed-out subprocesses. This qualification
harness restriction is separate from the portable C11 core and CMake build floors.

## Hosted workflows

Pull requests and pushes to `main` run `.github/workflows/linux-libretro.yml`,
on Linux only: the canonical `tools/check.py`, then the libretro build, adapter
smoke test, package and a load of the packaged core. The one job named
`ci-required` fails unless every other job succeeded. A Linux pass is not
evidence for macOS.

`.github/workflows/check.yml` runs `python3 tools/check.py` on one `macos-26`
arm64 job. It runs weekly when `main` has no successful run yet, by hand, and as
a release gate. `.github/workflows/release.yml` publishes only after the macOS,
Linux and Windows gates succeed for the tagged commit, and publishes the Linux
artifact that was tested. A manual run of it rehearses the gates and publishes
nothing.

`.github/workflows/windows.yml` runs weekly, by hand and as a release gate on one
`windows-2025` job. With the MinGW-w64 UCRT64 toolchain of the runner's MSYS2 it
builds the core library, the adapter DLL and the probe, runs the adapter tests,
including BIOS and cartridge loading from non-ASCII paths, and loads the DLL.
The toolchain packages are not version pinned. It also configures the core with
`BUILD_TESTING=ON` in a separate `build-tests` tree, builds the native test
executables, and runs the sixteen native CTest contracts that build under
MinGW-w64. `harness.contract` and `installed.tracer` are excluded by name
because they need POSIX process supervision, symlinks and FIFOs, and a renamed
or missing name fails the job. `bios.small_stack` is reported as skipped, not
passed. The job records the CTest wall time and fails above a 600-second budget.
It runs no `tools/check.py` and no frontend, and uploads nothing. No Windows
binary is published. The canonical `tools/check.py` runner, the sanitizer lanes,
the two excluded contracts and the probe's POSIX-only folder scan remain Linux-
and macOS-only. A hosted run on `windows-2025` passed on 2026-12-17; it covered
the library and adapter path, not a Windows frontend. A hosted run of the
extended native-contract job passed on 2026-12-18: all sixteen selected
contracts ran, `bios.small_stack` was reported as skipped, the CTest stage took
7.1 seconds and the job 2 minutes 27 seconds, well inside the 25-minute timeout.

Each action is pinned to a commit. A hosted run of the check workflow passed on
the commit of the previous public preview; none is recorded for this version
before publication. Run `actionlint` locally when changing a workflow, and
verify any action version update against its public release and commit before
changing a pin.

References: [GitHub's reusable workflows](https://docs.github.com/en/actions/using-workflows/reusing-workflows),
[workflow token permissions](https://docs.github.com/en/actions/security-for-github-actions/security-guides/automatic-token-authentication),
and [actions/checkout v7.0.1](https://github.com/actions/checkout/releases/tag/v7.0.1).

## Installed package and relocation proof

Before positive guest runs, the checker verifies the closed installed data
payload against checked expectations for image sizes and hashes, fixture
recipes, generated metadata, CPU provenance and retained notices. Consumers
discover the data directory from `ColecoLoco_DIAGNOSTIC_DIR` in the installed
CMake config; they do not guess the default
`share/colecoloco/diagnostic` path. Eight independent consumers use only
allowlisted consumer sources and data inside the installed prefix. The whole
prefix is moved, the relocated CMake config resolves the data again, and the
same eight consumers run from that package. The checker then creates and extracts
one normalized package archive, admits the same source and data bytes, runs the
six extracted refusal controls and executes the default consumer set once. All
three package locations use installed-prefix discovery and allowlisted copied
consumer sources; original source/build fixture paths are unavailable during
guest runs. This establishes content admission and repeatable API-controlled
boot/play for the declared original fixtures, not broader hardware accuracy,
stock firmware or retail-title compatibility, hosted CI, physical hardware,
or redistribution rights.

`sanitizer.asan` and `sanitizer.ubsan` are reported separately from the
normal records. When supported, each instrumented build checks sanitizer flags
in the compile database for `src/core.c`, `src/psg.c`, `tests/test_api.c`,
`tests/consumer/boot.c`, `tests/consumer/game.c`, `tests/test_cartridge.c`,
`tests/test_psg.c`,
`tests/test_replay.c`, `tests/test_state.c`, `tests/state_support.c`,
`tests/test_vdp_work.c`, `tests/fuzz_state.c`, and `tests/test_bios.c`, and in
the link commands for `test_api`, `test_boot`, `test_game`, `test_cartridge`,
`test_psg`, `test_replay`, `test_state`, `test_vdp_work`, `fuzz_state`, and `test_bios`. It then executes
`api.contract`,
`boot.contract`, `game.contract`, `bus.contract`, `vdp.contract`,
`input.contract`, `psg.contract`, `replay.contract`, `state.contract`,
`state.fuzz`, `vdp.work`, `cartridge.contract`, and `bios.contract` in
registration order. A minimal compiler or
runtime probe that cannot execute produces an `unsupported` record with a
reason; it is not counted as a pass. AddressSanitizer also runs a planted
out-of-bounds read that must be reported. UBSan also runs a signed-overflow fault
control and rejects recoverable runtime diagnostics. A failure in an enabled
project contract blocks the canonical check.

The video consumer uses the installed public header and imported CMake target.
It checks capability/constants, not-ready timing, exact and oversized copies,
canaries, null/overlap/short refusals, immutable caller storage, reset and
replacement behavior, unsupported-field refusal and recovery, split replay,
two-handle isolation, the complete literal pixel image and guest NMI RAM
progress. The checker requires one structured video result and one semantic
proof from each package run, and rejects runtime stderr even if the process
printed a success marker.

The input consumer uses only the installed public header and imported CMake
target. It checks all eight directions, all four fire buttons and twelve keypad keys on
each port through press, unchanged hold and release; two combined-input
scenarios; copied ownership, atomic refusals, lifecycle, read sampling and two
machine isolation; four literal guest RAM bytes; and all 49,152 pixels. Each
package run stays within a 25,000,000 guest T-state aggregate bound. The
wrong-input control mutates one
expected scan byte after setup; the missing-input control removes only the
proof line after the full consumer returns a valid structured result.

The installed A/V consumer checks PCM capability and units; initial
unavailability; valid empty output and silence; full-block literal boot-tone,
tone-continuation, periodic-noise, white-noise and tone-mute probes; exact rate,
sample indexes and guest-tick intervals; metadata padding, sample capacity,
null/overlap/canary behavior; latest-block overwrite and repeat-copy side
effects; reset, replacement, refusal and independent-handle continuation. Its
`literal_cases` count is derived from those five named groups after each full
oracle passes; the positive-length reset-silence probe is an extra case. It then
runs the same original
`av.bin` through five fresh, split and two-handle interleaved timelines, each
with four 119,472-T-state input epochs and 6,408 samples through tick 477,888.
At each epoch it checks four literal controller RAM bytes, complete indexed
pixels, frame metadata and real guest NMI/scan progress. Every indexed PCM
sample is compared with a separate literal tone oracle. Different advance
block boundaries are allowed; the concatenated samples and indexes must
match. Each package consumer has a 10,000,000-T-state work limit, a 60-second
process deadline and a 1-MiB owned-sample corpus limit. The checker requires a
single exact `AUDIO_RESULT` and `AUDIO_PROOF` from both installed and relocated
package runs. Its wrong-audio control changes one independent sample value;
its missing-audio control removes only the final proof after all assertions.

The installed boot consumer uses the original 8 KiB firmware route. It checks
the `$55AA` header signature at `$8000`, reads the little-endian pointer at
`$800A`, accepts the `$8000`–`$FFFF` range, and proves separate `$8120` and
`$8350` entries. Four admitted controls reject a bad signature, `$7FFF`
pointer, looping cartridge entry and looping firmware. Their independent RAM
oracles require the `$A1` firmware marker and `$E1`/`$E2` error marker at
`$6004` for the two header errors, startup without entry for the looping
cartridge, and no startup for reset-loop firmware. No failure may set the
`$A5` completion marker. The `$6004` address matches the existing firmware
image and manifest; the image bytes remain unchanged.

The closed boot output contains 13 `BOOT_RESULT` groups and 16 `BOOT_TICKS`
records: each failure route is observed fresh, after reset, after replacement,
and alongside a separate positive handle. Each negative attempt consumes
exactly 8,192 guest ticks in 256-tick API slices. `CV_STATUS_OK` means the API
accepted the bounded advance, and `CV_ADVANCE_BUDGET_EXHAUSTED` means that
slice's allowance ended; neither is treated as guest completion. Literal RAM
state decides whether boot succeeded. The causal wrong-oracle control changes
the expected header-entry marker and must fail at that RAM comparison; the
missing-output control leaves the guest process successful but removes one
named result, which the checker must reject.

## Fixture and CPU provenance

`fixtures/emit.py` is original project-authored source. The checker regenerates
the artifacts and validates source, recipe, exact sizes and SHA-256 digests
against `fixtures/manifest.json`.

`tools/vdp_oracle.py` is an independent standard-library model of Graphics I and
Graphics II name/pattern/color addressing, the declared status facts and the
deterministic
renderer work counters, derived from the TI data manual and the documented
counter rules rather than the C renderer or emulator captures. The canonical
check runs `--check` and requires all four of
`tests/fixtures/vdp-oracle-v1.json`, `tests/fixtures/sprite-oracle-v1.json`,
`tests/fixtures/sprite-stress-v1.json` and
`tests/fixtures/graphics-ii-oracle-v1.json` to match their recomputed manifests
byte-for-byte, naming the first differing case on failure. The frozen literals
and counts are committed before the corresponding renderer changes, and all four
manifests are test-only, so they are not part of the installed payload.

| Artifact | Size | SHA-256 |
| --- | ---: | --- |
| `fixtures/emit.py` | Source | `52acea3019943c2dd8089c0a0d631594fd4d4e4a131ec55d7ee1ec1ed67867aa` |
| `shim.bin` | 8192 bytes | `b7ae87171c8c3170545301326e0ab2296ac1c9a3250fe1151038dd2c24f8753f` |
| `cartridge.bin` | 32768 bytes | `eaae50dd35642fe2fec25bbdb09fb257608785a0241c672d505d485abb550cc8` |
| `cartridge-8k.bin` | 8192 bytes | `6f49d6a11cf1441a5d8d4adb98dbde1e933999217590347b419ff4154aaacea1` |
| `cartridge-16k.bin` | 16384 bytes | `bde2e5a776c30905a6b765fb5f1673789b9f05f8122388df56837b7ab3e4a567` |
| `cartridge-24k.bin` | 24576 bytes | `10aa796447658ec8f6161d15ed16522e45c143d88a03078aedecdc3bc1395cc5` |
| `cartridge-megacart-64k.bin` | 65536 bytes | `a4b8b8c29dd303ae25f533449d1a839c98092c5c1bcbbd1a71502bc41bfde7d7` |
| `video.bin` | 32768 bytes | `ce54d978ad24a5bb0ab6bc14c967aa853a5d961437410c2a90f6016a4f792528` |
| `video-sprites.bin` | 32768 bytes | `cc9fc598d15953248bc85c76fd731fae4c86f04b0d3e527a3219253999edae5a` |
| `video-graphics-ii.bin` | 32768 bytes | `43256b8fad25532efc7c68ea2c44c4fbbf49734e9fec9f4a63f0f081110b2f4c` |
| `input.bin` | 32768 bytes | `04d59d643cdfec41d838a252d1979be3f2b9fcffa3e1e6f5f6ec490c62f80f9d` |
| `adapter-input.bin` | 32768 bytes | `4fb3360b62f80bcb8b415c909d0c58055e754cd565dfa2efd69e5c96a192d2ef` |
| `adapter-refused.bin` | 32768 bytes | `4573eac22aea23aa011cd111b5987de922fc0c57be47861c7c53e57ac64ff79e` |
| `bios-like-firmware.bin` | 8192 bytes | `15e186835650dd8bf8dd32b1fbee0e014a75fccfcc4714999a40e4488785db36` |
| `bios-like-cart.bin` | 32768 bytes | `302654a88d331c477d73c9fbf7574f5bcb8ba0435862fe9afc4e4ca8a85da0b5` |
| `bios-like-refused-firmware.bin` | 8192 bytes | `3cfd68e2fef419585a955a9c2c8d4ff629add49f02e386135bc7a185b35c0b1a` |
| `bios-like-bad-header-cart.bin` | 32768 bytes | `2feed56c85d6d5983f59ba05972db57f1716cf73ca9ebea7f8c13c11f734425a` |
| `bios-like-no-nmi-firmware.bin` | 8192 bytes | `d97fc6d4a7347241af408d8700d630dc26f92744b9a0eafdbc9944058248371a` |
| `bios-like-no-nmi-cart.bin` | 32768 bytes | `8fbccfc0e0759f51840adfa4dea638d1a13ccfbcac862eecf7172d2cf5b6cb28` |
| `av.bin` | 32768 bytes | `9367408e3948eaaf04e8b15c83324e6e9bea85be19d077318bd4e41455360bbd` |
| `signal-relay.bin` | 8192 bytes | `a284006a7f30e51e459802db706aaf808505a050e1a1066def0350b3e9cba010` |
| `gem-grid.bin` | 32768 bytes | `c926aaac8c3b75651e9352c3817457115bc786a0b6cf15387289393a53f05a47` |
| `gem-grid-counter-wrap.bin` | 32768 bytes | `152c1d22a0351673f68ff803b30c042ea41b9f30230541c8b5882c208fcf0c0f` |
| `probe-static.bin` | 32768 bytes | `b77def44093eb337922e06103a4c0bf01e7e7ec2771a3fef382beeb896c16ae1` |
| `probe-responsive.bin` | 32768 bytes | `1c3b5007819dc378a5bb16a94d833468e57d11d592cbf409a92d43718f28767f` |
| `probe-animated.bin` | 32768 bytes | `51ec917f86d34ab752f9e211dc1a1b88dbeb501ad14e93a80b5c1dc4d1913375` |
| `firmware.bin` | 8192 bytes | `efd161ed96b5fe1a789452a447d5ccb6b994da098dde414e82a397ddc538a9c3` |
| `firmware-alt.bin` | 8192 bytes | `983c07f0f570d2dc40c7268d0b4d5029b8490fa54058d92cad9d472c63eb37de` |
| `boot-a.bin` | 32768 bytes | `4953e6676d6af7df2c62b39ac04131c9c87f531353d0068ab13e1fe85596e3e6` |
| `boot-b.bin` | 32768 bytes | `6edf13e9f0e6ced8d74bb6f86aaa4b568d72cbb1beaef49c088d3a5f88e96655` |
| `firmware-loop.bin` | 8192 bytes | `0df1fd7f8c2810c355bdbf2d39248f1e3ce148eff11608c0aea904594c17935e` |
| `boot-bad-signature.bin` | 32768 bytes | `ed44f047a473cf1ceb82550f9c7ac4182232490baf9e6e1551285ec6cbe0e523` |
| `boot-bad-pointer.bin` | 32768 bytes | `4ef71c14123f9d3127024013ed7946909d17d20a001d3de5ef2aee7e28b93624` |
| `boot-loop-entry.bin` | 32768 bytes | `848d10220b959f218888b7c6e872b3374bb8aafefff76c5fae90f047516814af` |

The original RAM fixture remains byte-for-byte unchanged: its `$6080=$37`,
`$6081=$C4` (also visible at `$7C81` through the RAM mirror), `$6082=$6D`,
and `$60FF=$A5` expectations derive from its emitted Z80 instructions.
`video.bin` is a separate original guest. It initializes Graphics I registers,
768 name bytes selecting pattern zero, eight `$F0` pattern rows, color byte
`$24`, and a sprite attribute table whose first Y byte is `$D0`. Its RAM NMI
handler at `$6000` reads status port
`$A1` and increments `$6080`. The second-field oracle is index 2 for x modulo
8 below 4, index 4 otherwise, for all 192 rows. Both pixel and RAM expectations
are derived from the fixture recipe and hardware protocol, not emulator output.

The three sized cartridge guests use the deterministic filler
`(index * 37 + (size >> 8) + $5A) & $FF`, a `JP $8010` entry, and literal Z80
reads of `$8000`, the last admitted address and one address above the extent.
The 24 KiB guest also reads `$DFFF`, `$E000` and `$FFFF`. The last-byte oracle
is `$55`, `$75` and `$95` for 8, 16 and 24 KiB; `$6082` is `$FF` for all three,
and `$6083`/`$6084`/`$6085` are `$95`/`$FF`/`$FF`. `video-sprites.bin` sets
Graphics I background pattern zero, five solid sprite patterns at `$1000`, and
five SAT entries at `$1B00` with Y `$1F`; entries 0 and 1 overlap at x=4..7.
The guest polls `$A1` and stores the first `$64` (5S+C+FS 4) and second `$04`
(FS kept until the next scanned line) status bytes. Row 32 is colors 10, 12, 4, 13, 14, 4 across
x=0..39 and index 4 elsewhere. `video-graphics-ii.bin` writes six
block-boundary pattern/color rows and enables display last; rows 0, 63, 64,
127, 128 and 191 are the six independent literals `2`, `10`, `(x&7)<4 ? 3 : 4`,
`7`, `(x&7)<4 ? 6 : 5` and `11`.

`input.bin` is an original guest that strobes both modes, reads both ports,
stores four raw bytes at `$6080–$6083`, updates four Graphics I patterns and
increments scan progress at `$6084/$6085`. Ten NOPs (40 nominal guest
T-states) follow each strobe; the native contract checks recorded CPU bus
timestamps. For every input transition, the independent image oracle derives
the four raw bytes from the submitted logical vector and documented active-low
table, then applies the fixed pattern/name/color layout. It does not derive
expected values from guest RAM or emulator pixels. The complete recipe is in
`fixtures/README.md` and `fixtures/manifest.json`.

`adapter-input.bin` is the same original scan guest placed at `$8100` behind the
validated `$55AA`/`$800A` normal-firmware header. It boots through
`firmware.bin`, so the libretro adapter exercises the real normal-firmware entry
route rather than a direct-entry shortcut. The four raw bytes and image layout
are identical to `input.bin`; only the header and entry address differ.

`adapter-refused.bin` is a separate header-bearing 32 KiB guest. It sets R0=`$01`
and R1=`$40` (external video, Graphics I, display on) and halts, so the adapter's
query-driven refusal diagnostic can be exercised without protected content. Its
first completed field is refused at tick 59,736 with the Graphics I mode and the
ExternalVideo reason.

The `bios-like-*` fixtures are a synthetic BIOS-like startup model regression,
not stock-BIOS evidence. `bios-like-firmware.bin` sets SP=`$73F0`, clears VDP
interrupt enable, sets R1=`$C0` (16 KiB selector plus display on), writes a
documented Graphics I title pattern and color byte, validates `55 AA` and the
little-endian `$800A` entry pointer, then jumps through it. Its `$0066` vector
runs an original handler that reads status `$A1`, stores it at `$6080`,
increments a 16-bit counter at `$6081/$6082` and returns with `RETN`.
`bios-like-cart.bin` sets entry and completion markers, sets R1=`$E0` (VDP IE
on) and loops; frames publish at 59,736 and 119,472 with the first NMI at
43,776. The four controls fail causally: `bios-like-refused-firmware.bin` sets
R0=`$01` and R1=`$40` (external video, ExternalVideo reason) and loops without
entering a cartridge; `bios-like-bad-header-cart.bin`
carries `00 AA`, so the positive firmware writes `$E1` and never enters;
`bios-like-no-nmi-firmware.bin` plus `bios-like-no-nmi-cart.bin` set the
firmware, entry and completion markers but leave VDP IE off, so the NMI counter
stays zero.

`bios.contract` also runs the save/load round trip against the shipped library;
the internal state contracts link the test-seam build. It saves `av.bin`
mid-field, compares the bytes with a pinned digest, loads them into a fresh
machine, and requires equal RAM, frame and audio after one more field. Its
controls require an altered byte to miss the digest and a machine that never
loaded the state to differ in all three outputs. For behavior revision 5 the
pinned save digest was re-derived from the bytes the earlier core wrote for the
same save, with the samples averaged and the partial sum appended, and the
pinned audio of the next field was computed from the averaging rule. The pinned
frame did not change.

`bios.small_stack` loads states, one of them refused, on a thread with a 64 KiB
stack against the shipped library. It is written to report skipped, not passed,
where it cannot create that thread: on Windows, which has no POSIX threads, and
with a library whose smallest thread stack is larger. It cannot skip on macOS. It is not part of the
sanitizer runs, which inflate stack frames.

`av.bin` is the coordinated original guest. Its first CPU PSG writes are
`$3F,$84,$03,$90`, independently scheduled at guest ticks `40,91,142,193`.
The sample oracle follows the declared period-52 tone and gain model: the
first two rational 48-kHz boundaries are zero, the sample at tick 224 is
`-1771`, samples at ticks 299 through 821 are `-4096`, the sample at 895 is
`2988` and the one at 970 is `+4096`, each being the average over its interval. The manifest also
records the tone continuation and noise/mute probe recipes, literal expected
results, and the four epoch input vectors. These are model-derived digital
expectations, not recordings or measurements from a console.

The shim, RAM, video, input and A/V guests use original project-authored code
and generated bytes under the Apache License, Version 2.0. No protected
firmware, game bytes or external assets are included. The manifest records the
Apache-2.0 rights.

The CPU adapter uses the unchanged `floooh/chips` Z80 header from commit
[`7ef8776f637a6424ac615da64de6b968b06de791`](https://github.com/floooh/chips/blob/7ef8776f637a6424ac615da64de6b968b06de791/chips/z80.h).
Its SHA-256 is
`6ca70ffd91b1bdbaf00f7a41e7092b326145fd1c95dcdd7bb01183370de734f3`; the
upstream zlib/libpng notice remains in the header. CPU internals and injected
NMI test seams are private and not installed.

## Timing sources and qualification limits

The [TI TMS9918A/TMS9928A/TMS9929A data
manual](https://www.bitsavers.org/components/ti/TMS9900/TMS9918A_TMS9928A_TMS9929A_Video_Display_Processors_Data_Manual_Nov82.pdf)
documents the port protocol, Graphics I name/pattern/color addressing, palette,
and nominal VDP clock/raster counts. The [ColecoVision technical
manual](https://www.colecovisionaddict.com/manuals/Colecovision_Technical_Manual.pdf)
describes the VDP interrupt path to Z80 NMI. The [available console
schematic](https://www.colecovisionadam.com/Coleco/adam/Documents/Manual/Console-Schematic.pdf)
is an unattributed redraw, not the original sheet. The pinned [MAME ColecoVision
driver](https://github.com/mamedev/mame/blob/ca22ea616c031b9afeb5dad5533d419278c90c43/src/mame/coleco/coleco.cpp)
is an implementation cross-check, not hardware qualification. The [Zilog Z80
User Manual](https://www.zilog.com/docs/z80/z80cpu_um.pdf) supports selected
CPU bus behavior but does not establish Coleco board wiring. The [TI
SN76489AN manual](https://ftp.whtech.com/datasheets%20and%20manuals/Datasheets%20-%20TI/SN76489.pdf)
documents its tone divider, attenuation and noise-control register protocol.
Coleco's technical manual identifies the platform clock and audio circuit.
The console sheet is the available evidence for the write decoder and READY
connection, while MAME's `$E4`-based write mirror differs from the model's
`$E0–$FF` range. That range, 10-bit zero-period alias, deterministic reset
phase, gain table, LFSR seed/taps/output polarity, and exact 32-edge READY
release are documented model policies where the manuals or surviving schematic
do not establish the detail. Noise feedback is cross-checked against the
[SMS Power SN76489 analysis](https://www.smspower.org/Development/SN76489?from=Development.PSG),
an implementation-oriented secondary source rather than primary silicon
qualification.

The noise cross-check changed nothing. The TI datasheet states XOR feedback, clear on noise-control write and the rates, but no width, taps or seed. SMS Power lists 15 bits with taps 0 and 1 for ColecoVision, equal to the core. MAME's SN76489A constants and SMS Power's sample code differ from the core only by one shift of noise start-up phase (computed locally, not measured). The Sega 16-bit, 15-bit taps 0/3 and Tandy tap variants are excluded by frozen controls.

The emulator's declared model uses a nominal 10.738635 MHz VDP master, 3:1
master-to-CPU ratio and master/2 pixel events. It models 342 dot positions per
line, 262 lines per field, 228 CPU ticks per line and a reset origin at pixel
`(0,0)`. CPU/bus service precedes three VDP master ticks in each CPU T-state;
the measured test guest's active-raster data OUT was serviced at tick 21899.
F occurs at tick 43776 and then every 59736 ticks; full fields publish at
59736, 119472 and later field boundaries. These are source-supported nominal
counts and deterministic project phase/order policies, not measurements of
board-level fetch arbitration or reset phase. F is set at the end of the last active line (tick 43776, line 192 dot 0) per the TI manual and Sean Young. MAME sets F one line later and the horizontal dot is not pinned by any source read; both are open unknowns, as are sprite Y `$E0` and FS on display-off or Text lines. A guest-observed oracle polls with a window of 43787 to 43835 ticks for the first observed F and an NMI counter 51 to 64 ticks after F, derived from Zilog instruction timings; it passes against the unchanged F position.

Sound and timing items are model-derived or cited as stated: a VDP register write sets the VRAM address and FS tracks the last visited sprite entry, both model-derived (behavior revision 3). No replay or PCM golden was re-emitted for this revision. For behavior revision 3 the four VDP oracle manifests were re-emitted: vdp-oracle-v1.json and graphics-ii-oracle-v1.json because status facts were added, the other two only because the oracle's source digest changed, with no pixel or counter change.

Qualified video is Graphics I, Graphics II, Text or Multicolor with external
video off when display is enabled. Graphics I, Graphics II and Multicolor
include sprites, fifth-sprite status and pattern-bit collision; Text has no
sprites and sets no new 5S or C. A supported display-off field publishes the
backdrop. External video (R0 bit 0) and mixed or illegal mode bits remain
refused, and a line starting between two mode writes that pass through a mixed
setting refuses the field. R1 bit 7 is the 4/16K VRAM selector and is accepted; the core models 16 KiB VRAM.
Physical fetch/reset timing, RGB/presentation, ordinary BIOS boot, physical
controller wiring, analog sound quality, other boards/profiles and commercial
software are outside this evidence. The PCM
tests qualify only the declared integer digital PSG model. The isolated CPU
NMI tests continue to use a private injection seam; installed video evidence
separately observes a real VDP F/IE level, CPU `$0066` handler and status
acknowledgement.

## Averaged PCM qualification

Behavior revision 5 averages the sound mix over each sample interval. Every PCM
literal, formula and digest that changed was re-derived from that rule, written
again in each test or in `fixtures/emit.py`, and not copied from core output:
the `psg.contract`, `replay.contract` and `state.contract` expectations, the
installed audio, game, relay and benchmark consumers, the host consumer, the
probe and replay formulas in `fixtures/manifest.json` and the benchmark PCM
digest. Guest images did not change. The write ticks those formulas use were
corrected to 40, 91, 142, 193 and 244 after checking them against the bus trace.
No result here is a hardware or listening
result.

## Causal probe controls and owner observations

The owner probe's folder scan reports an additive `audio` line and one `press`
line per held-press trial. The `audio` line carries the control run's total and
non-zero PCM sample counts and its first non-zero field, then the same three
values for the `fire`, `keypad1` and `keypad2` trials. A `press` line names the
folder ordinal, the input, the count of fields whose picture differs from the
control at the same field number, and the first such field. The header's
`press_after` is a 0-based field index; `first_changed` and `first_drawn` are
1-based field numbers. Under `--no-input` the probe runs the no-input control
only and prints no press lines. A trial that refuses, or whose picture already
diverged before the press point, is an error row with `stage=press`.

The causal controls show these oracles can fail for their named reasons. Nine
of the twenty-one named probe mutations edit one site each in the probe source at
test time: never apply the press, compare the wrong field, count capacity
instead of `sample_count`, derive `responded` from audio, use a cartridge
counter instead of the folder ordinal, print a path, allow `press_after >=
frames`, increment the run counter per machine run, and emit an ungrammatical
press line. Each mutation must fail its own named case set. A press-enabled
leak case runs the same scan over token-named and hidden files and checks every
line for the token, the folder paths, a non-token entry name such as
`.DS_Store`, or a run of sixteen hex digits, while the cartridge keeps its
folder ordinal (4) on the row and every press line. `probe.contract` checks the
three original probe fixtures: animated, responsive and static.

An owner-local counts-only scan on 2026-12-17, at core 0.8.0 and behavior
revision 5, read 193 entries: all `ok`, with no refusals, black results, errors
or skips. The source did not record a field count for that run, so the default
900-field setting is not attributed to it. `ok` can be the BIOS screen for a
file without a cartridge header, so the scan does not show that each game
starts.

The published 0.8.0-preview.1 probe accepted two 24 KiB cartridges on the
existing BIOS for 180 fields each without refusal. The result class and
`first_drawn` were not recorded, so "accepted" means admitted and run, not a
stated `ok`. The installed core loaded and unloaded one of them in RetroArch
Flatpak; MegaCart and physical controls were outside that pass, and the audio
and input rungs did not exist in that build. At 180 fields the
`0.8.0-preview.1` probe's adaptive default resolved to a 90-field press point,
so reaching the 300 maximum needed at least 600 fields, or an explicit
`--press-after` above 300 with more than 300 fields; the current source resolves
a per-cartridge `press_after=auto` point after the BIOS handoff instead. These
are model observations, not a
compatibility, playability or audibility claim.

`0.8.0-preview.2` was published on 2026-12-18 with the probe and docs as they
stood at that tag. The baseline and window lines were added to the source after
that tag, so the published probe does not print the baseline and window lines.
The released artifact is `colecoloco-libretro-linux-x86_64-0.8.0-preview.2.tar.gz`;
its `SHA256SUMS` verified after download. The core is unchanged at 0.8.0 with
behavior revision 5.

## VDP control-port qualification

Behavior revision 4 applies the first control byte to the low VRAM address
immediately. The [TMS-family hardware report](https://mametesters.org/view.php?id=2729)
grounds this model behavior. ColecoVision board timing and retail software
impact remain outside this qualification.

The installed video consumer builds an original zero-padded 32 KiB cartridge
in C11 and starts its Z80 program at `$8000` through the base NTSC diagnostic
shim. The fixture code and generated bytes are project-authored and available
under Apache-2.0. The 32,768-byte buffer has SHA-256
`cc7aada8bc53eee72318fda9471a696905ea468980c10d1b69aea3d5b0f844ba`.
To reproduce it, compile this wrapper as C11 with the repository root on
the include path and link it to the installed `ColecoLoco::core`. Hash the
wrapper's standard output.

```c
#define main video_consumer_main
#include "tests/consumer/video.c"
#undef main

int main(void) {
    uint8_t *cartridge = NULL;
    if (!make_vdp_control_guest(&cartridge)) return 1;
    size_t written = fwrite(cartridge, 1, CV_CARTRIDGE_SIZE_BYTES, stdout);
    free(cartridge);
    return written == CV_CARTRIDGE_SIZE_BYTES ? 0 : 1;
}
```

The guest seeds distinct bytes at `$2A10`, `$2A11` and
`$2AC3`, sets up a buffered read of `$2A10`, then sends only `$C3` to the
control port. Two data reads return the original prefetch `$A6` followed by
`$D7` from `$2AC3`. The former behavior returns `$39` from `$2A11` on the
second read. Literal destination data distinguishes the two behaviors.

The installed consumer checks continuation from a save taken between the
control write and data transfer. The native state contract constructs the
previous schema 1 pending-command representation and verifies its load under
revision 4. It also checks that refusal preserves the live machine. The
canonical command, `python3 tools/check.py`, runs the video consumer from both
the installed and relocated package.

## Compare native preview sources

From a ColecoLoco checkout with Python 3.10+, Git, tar, CMake and a C compiler,
supply local Git repositories containing the two annotated preview tags. A
single repository with both tags works for both arguments.

```sh
python3 tools/check_compatibility.py --old path/to/old-clone --new path/to/new-clone --controls
```

The command verifies the peeled preview commits and builds isolated CMake
installs from those Git trees. It generates and checks one set of original
firmware and Gem Grid bytes and publishes the source and workload identities in
its JSON result. It collects all ten complete indexed fields and each complete
PCM block in the Gem Grid start schedule. The report includes output
availability and counts. Exit 0 means agreement, 1 means a difference (with
the first differing metadata value, pixel coordinates or absolute PCM sample
index), and 2 means the run was invalid or incomplete. `--controls` also checks
that changed video, changed PCM and truncated output are detected. Temporary
installs and capture data are removed after the run.

The result applies to this guest schedule on the installed native source
builds. Released binaries, frontend behavior and physical hardware require
evidence at their own boundaries.

### Resume a historical checkpoint

```sh
python3 tools/check_compatibility.py --old path/to/old-clone --state
```

The installed core built from the source pinned to exact 0.5.0 saves Gem Grid
in play at field 8. Its
uninterrupted fields 9–10 provide the expected indexed video and field
metadata. They do not provide the expected PCM: the producer point-samples, and
behavior revision 5 averages each sample interval. The expected PCM comes from
an uninterrupted run of the current core over the same schedule. The current
installed core starts at the title, loads the checkpoint, and must match both
and the literal end-of-scenario guest RAM expectations. `producer_pcm` in the
result says whether the PCM also equals the producer's output; `different` is
expected and does not fail the run. The result identifies the producer, the current installed library and the
generated checkpoint. The command also checks a missing checkpoint, a
same-tick title checkpoint, and an identity mismatch with alternate original
firmware. It verifies byte-for-byte preservation of the live state on the
identity refusal. All checkpoint bytes stay in temporary storage. This
qualifies the named forward case with the original fixtures.

See [Signal Relay](signal-relay.md) for the full two-player match, Text frame
and PSG checks in the source, installed and relocated diagnostic runs.

## Headless libretro Gem Grid replay

On macOS arm64, provide a local Git clone of the public ColecoLoco release
source at `v0.6.0-preview.1`. The opt-in check builds the shared library and
existing adapter tests in an isolated temporary source tree, compiles a small
C frontend against the release's `libretro.h`, then opens the built library
through its exported C ABI.

```sh
python3 tools/check_libretro_replay.py \
  --source-repo path/to/public-checkout \
  --evidence path/to/49-EVIDENCE.json
```

After reviewing another source revision, the same check accepts an explicit
full commit ID with `--commit` and records that choice in its report.
Run `python3 tools/check_libretro_replay.py --self-test-supervision` to verify
that a timed-out frontend subprocess also terminates its child process group.

The check admits the generated original replacement firmware and Gem Grid
image against the fixture manifest. It runs an 18-field input schedule from a
fresh process, repeats it in another process, and restores the four-field
gameplay suffix from a field-14 save. It reads the ten game markers at system
RAM offset `0x100`, verifies title and gem-cell RGB565 landmarks derived from
the written board rules, and compares every video frame, stereo PCM sample,
and callback boundary across the repeat and restored suffix.
The expected PCM frame count comes from the absolute 59,736-tick field
boundaries at 3,579,545 ticks per second and the 48 kHz output rate. An input
perturbation leaves the player at `(2,1)` with no gem at the field-16 epoch
checkpoint. A separately changed late right-channel PCM sample must be
reported at its exact field, frame and channel. Truncated capture data is
rejected before comparison.

The report includes the source commit, shared-library digest, fixture identity,
target, callback counts and build/replay durations. Checkpoint state and raw
captures are removed with the temporary run. The result qualifies the named
macOS arm64 source-built adapter boundary. It does not exercise RetroArch's
presentation, the published Linux archive, stock firmware, retail games or
physical hardware. The frontend callbacks, frame cadence, serialization and
input flow follow the [Libretro core development contract](https://docs.libretro.com/development/cores/developing-cores/).
