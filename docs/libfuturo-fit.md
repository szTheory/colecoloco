# LibFuturo fit report: ColecoVision profile

**Status:** Doc-only research report for the v1.4 release boundary. It selects no
requirement, authorizes no LibFuturo or ColecoLoco change, builds no adapter or
profile, and modifies no sibling checkout. It answers one bounded question: can
the current LibFuturo contract carry a ColecoVision profile, and what is the
smallest installed-consumer proof that would qualify the fit?

Original project-authored material in this report is licensed under the Apache
License, Version 2.0. The vendored Z80 core retains its zlib/libpng notice (see
`third_party/NOTICE.z80`).

**Inspected revisions (read-only):**
- LibFuturo source revision `eef282b6c4ebaece176e8a66f71a98881989345b`.
- ColecoLoco core `0.3.0` at the v1.4 release boundary.

The installed-consumer proof described below has **not** been run. It requires a
LibFuturo profile, which is a sibling change and needs separate owner
authorization. This report is analysis, not adoption evidence.

---

## Verdict

**Fit with a bounded sibling change; not fit as-is for the earlier NEXT-09 bar.**
The shared LibFuturo types can carry the ColecoVision transport surface — 256×192
`LF_VIDEO_INDEX8`, S16 mono 48 kHz audio, frame-unit advance, caller-owned A/V,
lifecycle, and profile-defined snapshot identity — with **one new profile** and
**no shared-header change**, provided firmware and cartridge travel in one
profile-defined content container and the keypad uses a packed one-key-per-port
code.

Two prerequisites changed since the original fit research:

1. The ColecoLoco-side snapshot prerequisite is **met**. Core `0.3.0` now
   publishes `cv_machine_get_state_size`, `cv_machine_save_state` and
   `cv_machine_load_state`, and advertises `CV_CAP_SAVE_STATE` and
   `CV_CAP_RAM_WRITE`. See `docs/native-api.md`.
2. The input representational limit is unchanged. The single 32-bit `buttons`
   field fits the qualified one-key-per-port model (20 packed bits) but **not**
   36 independent switches (two ports × 4 directions × 2 fire × 12 keypad keys).

| Question | Answer |
|---|---|
| Can the contract express the Coleco transport surface? | Yes, with a new profile; no shared-header change for the minimal route. |
| Independent 8 KiB firmware span? | No. Content is the only byte channel; a profile-defined container is the workaround. |
| Does 32-bit input suffice? | Yes for the qualified one-key-per-port model (20 packed bits); no for 36 independent switches. |
| Z80 T-state time? | No. `LF_TIME_FRAME` works; the only fine unit is NES-specific. |
| Snapshot contract? | Yes, profile-defined and opaque; the public ColecoLoco state API now exists. |
| Installed-consumer proof run? | No. Requires a sibling profile plus a relocated consumer. |
| Overall | **Fit with a bounded sibling change; not fit as-is for the earlier NEXT-09 bar.** |

---

## Profile mapping

### Identity

| LibFuturo field | Proposed value | Rationale |
|---|---|---|
| `profile_id` | `colecoloco-ntsc-v1` | Follows the existing `<core>-<region>-v1` convention. |
| `core_id` | `colecoloco` | Names the pinned core. |
| `build_id` | Pinned ColecoLoco source revision | Exact-build identity, not a compatibility promise. |
| `api_revision` | `1` | Adapter declaration revision. |
| `behavior_revision` | `1` | Initial profile behavior revision. |
| `effective_configuration_id` | `colecoloco-ntsc-default` | Normal-firmware route. A later `colecoloco-ntsc-diagnostic` configuration could expose the synthetic shim. |

### Work, time, and output

| LibFuturo field | Proposed value | Evidence / rationale |
|---|---|---|
| `max_work_units` | `1` | One completed frame per positive call. |
| `max_guest_units` | `UINT32_MAX` | Completed-frame session bound. |
| `atomic_quantum_units` | `1` | One frame. |
| `max_overshoot_units` | `0` | The adapter controls the tick budget. |
| `time_unit` | `LF_TIME_FRAME` | ColecoLoco's native unit is T-states; LibFuturo's host-facing unit is the frame. |
| `input_sampling` | `LF_INPUT_AT_ADVANCE_START` | Matches ColecoLoco's atomic snapshot-at-advance model. |
| `frame_rate_numerator` / `denominator` | `3579545` / `59736` | Exact nominal field cadence; `3,579,545 / 59,736 ≈ 59.9227`. |
| `video_format` | `LF_VIDEO_INDEX8` | ColecoLoco returns palette indices, not RGB. |
| `video_width` / `video_height` | `256` / `192` | Native frame geometry. |
| `video_bytes_per_pixel` | `1` | One index byte per pixel. |
| `min_video_stride_bytes` | `256` | Packed row. |
| `audio_encoding` | `LF_AUDIO_S16_NATIVE` | Native-endian S16. |
| `audio_layout` | `LF_AUDIO_INTERLEAVED` | Mono is a degenerate interleaved layout. |
| `audio_rate_numerator` / `denominator` | `48000` / `1` | Native rate. |
| `audio_channels` | `1` | Mono. |
| `max_audio_samples_per_call` | `802` | A 59,736-tick field yields 801 samples, with 802 on roughly every 32nd field. |
| `media_extent_bytes` | `0` | No persistent cartridge media; flat ROM only. |
| `max_content_bytes` | `40972` for the container; `32768` if a separate firmware span is added | Container: 12-byte header + 8,192 firmware + 32,768 cartridge. |
| `core_ticks_valid` at run time | `0` (or a future Z80 unit) | No Z80 T-state enum exists today. |

### Firmware and cartridge content

**Option A — profile-defined container (no shared-header change).**

```
offset  size  field
0       4     magic "CVB1"
4       2     version = 1
6       2     firmware_size = 8192
8       4     cartridge_size = 8192 | 16384 | 24576 | 32768
12      8192  firmware bytes (opaque)
8204    N     cartridge bytes (N = 8192..32768)
```

- Total extent 16,396–40,972 bytes.
- The adapter validates magic, version, sizes and exact total, creates a
  candidate `cv_machine` with `CV_BOOT_NORMAL_FIRMWARE`, loads the flat
  cartridge, and swaps the active machine only on success.
- A failed candidate is destroyed; the prior session is preserved.
- The container digest binds firmware and cartridge for snapshot identity.
- This is a new profile convention, not a LibFuturo contract change. It is the
  smallest route to a proof.

**Option B — first-class firmware span (bounded sibling change).** Append
`const void *firmware_data` and `size_t firmware_size_bytes` to
`lf_load_request` (or an equivalent profile-scoped extension) and rebuild all
consumers. Because records are `struct_size`-checked, this is a source change,
not a binary-compatible extension. It is the honest way to satisfy NEXT-09's
"independent firmware span"; the container is not that.

**Option C — two-phase load or firmware-as-media (not recommended).** Two
`lf_load` calls replace rather than compose the active content, and
`lf_import_media` is defined for persistent media, not firmware. Overloading
either would be a contract reinterpretation, not a fit.

### Two-controller input encoding

The native contract is two ports, each with 4 directions, 2 fire buttons, and
one-of-12 keypad keys, with multiple keys refused. The proposed packed layout
uses 20 bits inside the current `uint32_t`:

| Bits | Port | Field |
|---:|---|---|
| 0–3 | 0 | Directions: N=1, E=2, S=4, W=8 |
| 4–5 | 0 | Fire: left=1, right=2 |
| 6–9 | 0 | Keypad code: 0 none, 1–10 keys 0–9, 11 `*`, 12 `#`; 13–15 invalid |
| 10–13 | 1 | Directions, same order |
| 14–15 | 1 | Fire, same order |
| 16–19 | 1 | Keypad code, same encoding |

`input_mask = 0x000FFFFF`. The profile rejects unknown bits, keypad codes 13–15,
and opposite direction pairs per port; both ports are validated before either is
copied, matching the native atomic rule. This preserves the *qualified* native
surface: one keypad key per port. It cannot express simultaneous keypad
closure, which ColecoLoco already refuses and does not qualify.

**Why 32 bits is not enough for the naive representation:** two ports ×
(4 directions + 2 fire + 12 one-hot keypad bits) = 36 independent bits, which
exceeds `uint32_t`. The packed code is the minimal no-header-change route; a
widened `buttons_hi`/`uint64_t` would preserve independent bits but is a bounded
sibling change.

### Snapshot mapping

- **The ColecoLoco-side prerequisite is met.** Core `0.3.0` publishes
  `cv_machine_get_state_size`, `cv_machine_save_state` and
  `cv_machine_load_state`, and advertises `CV_CAP_SAVE_STATE` (bit 9) and
  `CV_CAP_RAM_WRITE` (bit 10). The state envelope is fixed-width little-endian,
  identity-bound by profile, boot route, cartridge kind/size and firmware and
  cartridge digests, and loads in a two-pass validate-then-commit operation.
  Every refusal leaves the live machine byte-identical. See
  `docs/native-api.md` for the exact schema, refusal mapping and the 1 KiB
  borrowed system-RAM span.
- A LibFuturo profile can therefore offer `LF_CAP_SNAPSHOT`; the profile owns the
  envelope identity. This does not create a LibFuturo adapter or profile.
- `lf_get_snapshot_size` after every successful load; capture/restore use
  caller-owned spans; short capacity returns `LF_BUFFER_TOO_SMALL` without
  writing.
- Envelope identity must bind: LibFuturo build ID, ColecoLoco build/source,
  profile and configuration, boot route, firmware digest, cartridge digest and
  extent, native state format/version, and adapter continuation (pending input,
  cumulative frames/ticks, halt flags).
- Refusals: malformed/truncated/mismatched state returns
  `LF_INVALID_ARGUMENT`; out-of-bounds returns `LF_LIMIT_EXCEEDED`; a
  well-formed unsupported route returns `LF_UNSUPPORTED`; the active machine
  and continuation are unchanged.
- No shared-contract change is needed; the profile owns the identity and
  envelope, as the existing profiles do.

---

## Gaps and blockers

| # | Gap | Expressible today? | Needs a LibFuturo sibling change? | Notes |
|---:|---|---|---|---|
| 1 | Firmware as a separate 8 KiB span | **No** — content is the only byte channel | **Yes** for the earlier NEXT-09 bar; **No** for a container proof | Container is a profile convention, not a firmware span. |
| 2 | Input width / keypad semantics | **Yes** for packed one-key-per-port (20 bits); **No** for 36 independent switches | **Optional** (`buttons_hi`/`uint64_t`) | The profile must document field grouping and code validation. |
| 3 | Z80 T-state time unit | **No** — `LF_TIME_FRAME` only; the fine unit is NES-specific | **Yes** for Z80 ticks; **No** for frame-only | Frame cadence is exact; `core_ticks_valid=0` is honest. |
| 4 | Palette ownership | **Yes** — INDEX8 is raw color, host applies palette | **No** | ColecoLoco's byte is the resolved TMS9918 palette index 0–15. |
| 5 | Snapshot identity | **Yes** — profile-defined | **No** on the LibFuturo side; **met** on the ColecoLoco side | Core `0.3.0` publishes the state API. |
| 6 | Reset / restart | **Partial** — restart by reloading content; RAM-preserving reset is not exposed | **Optional** | Reload is a fresh session, not the native reset. |
| 7 | Profile registry | **No** — static compiled-in dispatch | **Yes** — add the profile and adapter | The unavoidable sibling change for any proof. |
| 8 | Persistent media | **Yes** — report `LF_UNSUPPORTED`; `media_extent_bytes=0` | **No** | Flat ROM only; no EEPROM/SGM media. |
| 9 | Boot-route selection | **Yes** — `configuration_id` selects normal vs diagnostic | **No** | The profile must bind the route in snapshot identity. |
| 10 | Error mapping | **Yes** — map `cv_status` to `lf_status`; preserve active session | **No** | Example: `CONTENT_TOO_LARGE` → `LF_LIMIT_EXCEEDED`; `CONTENT_INVALID` → `LF_INVALID_ARGUMENT`; `NO_MEMORY` → `LF_RESOURCE_EXHAUSTED`. |
| 11 | Frame alignment after snapshot restore | **Yes** — adapter tracks cumulative ticks and advances to the next completion | **No** | The public API has no current-tick getter, so the adapter must own the counter. |
| 12 | PCM accumulation across internal sub-steps | **Yes** — adapter accumulates blocks up to the 802-sample bound | **No** | ColecoLoco publishes the latest advance's block, so multiple advances must be summed. |
| 13 | Package identity / colocation | **No** — the profile must be built into LibFuturo | **Yes** — CMake option, pinned source, install rules, notices | Existing real profiles colocate their pinned core. |
| 14 | License/notice for colocating ColecoLoco | **Yes** — public ColecoLoco is Apache-2.0; the vendored Z80 keeps its zlib/libpng notice | **Yes** (owner/legal decision) | Resolve before redistribution. |
| 15 | In-process trust boundary | **N/A** — inherited | **No** | LibFuturo links cores in-process; no sandbox or crash isolation. |
| 16 | Installed-consumer evidence | **No** — no profile exists | **Yes** | The proof is blocked on #7. |

**Bottom line:** the *transport* has no hard contract blocker for a minimal
proof. The *earlier NEXT-09 bar* still has two hard gaps (#1 firmware span, #3
Z80 time) plus one representational limit (#2, 36 independent switches). The
snapshot half's ColecoLoco-side prerequisite (#5) is now met. The profile
registry (#7) is the unavoidable sibling change.

---

## Smallest installed-consumer proof

**What it is:** one default-off `colecoloco-ntsc-v1` profile in LibFuturo, one
relocated installed consumer, one project-authored firmware + cartridge fixture
pair, 32 frames, literal A/V/status comparison, and one snapshot round-trip. It
is a **fit proof**, not an adapter: no support matrix, no release, no public
compatibility claim.

**Why 32 frames:** a 59,736-tick field yields 801 samples, with 802 on
approximately every 32nd field. Thirty-two frames exercise the maximum audio
capacity and the cadence transition, not just the steady 801-sample case.

**Procedure:**

1. Build LibFuturo with the Coleco profile default-off and pinned to the exact
   ColecoLoco source revision; install to a prefix.
2. Build a consumer with `find_package(libfuturo CONFIG REQUIRED)` against the
   installed prefix; no source-tree or build-tree fallback.
3. Query `lf_get_profile("colecoloco-ntsc-v1", "colecoloco-ntsc-default")` and
   compare every declared value in the mapping table.
4. Query `lf_get_capability` for logical input, bounded execution, software
   video, audio, and snapshot; compare the exact supported/unsupported answers.
5. `lf_create`; `lf_load` the profile-defined container (8,192-byte
   project-authored firmware + 32,768-byte original Gem Grid); check `loaded=1`,
   content extent, and effective configuration.
6. `lf_set_input` with a known two-port mask (P1 north + left fire + keypad 1;
   P2 neutral); advance 32 frames, one frame per call.
7. For every frame, compare all 49,152 index bytes against the independent Gem
   Grid oracle, each PCM block against the independent PSG arithmetic, and the
   complete metadata/status tuple (`lf_status`, `stop_reason`, `actual_units`,
   `cumulative_units`, `sampled_buttons`, validity flags, extents, formats,
   dimensions, rates, channels, sample counts).
8. Snapshot round-trip: capture at frame 4; advance to frame 8; restore; advance
   to frame 8 again; compare frame 8 and its PCM block to the control. Check
   `lf_get_snapshot_size` exactness and a short-capacity refusal.
9. Move the LibFuturo install prefix; reconfigure the consumer with the new
   `CMAKE_PREFIX_PATH`; repeat steps 3–8 with source and build trees unavailable.
10. Record exact identities (source revisions, package/executable digests,
    fixture provenance, toolchain) and the limits. Hashes prove repeatability,
    not hardware accuracy.

**Must-fail controls (each records exact command, expected diagnostic, observed
exit status; a control failing for the wrong reason is not evidence):**

| Control | Expected result |
|---|---|
| `wrong_firmware_size` (8191 or 8193) | `LF_INVALID_ARGUMENT` / `LF_LIMIT_EXCEEDED`; prior session preserved. |
| `wrong_cartridge_size` (8191 or 40960) | `LF_INVALID_ARGUMENT` / `LF_LIMIT_EXCEEDED`; prior session preserved. |
| `wrong_container_magic` | `LF_INVALID_ARGUMENT`. |
| `wrong_input_bit` (bit 31) | `LF_INVALID_ARGUMENT`; pending input unchanged. |
| `wrong_keypad_code` (13–15) | `LF_INVALID_ARGUMENT`; pending input unchanged. |
| `wrong_pixel` (mutate one expected frame byte) | The comparator fails with the exact pixel; proves the oracle is live. |
| `wrong_pcm` (mutate one expected sample) | The comparator fails with the exact sample. |
| `wrong_status` (expect `LF_STOP_BUDGET_REACHED`, compare to `LF_STOP_REJECTED`) | The metadata comparator fails. |
| `short_video` (49,151 bytes) | `LF_BUFFER_TOO_SMALL`; buffers and continuation unchanged. |
| `short_audio` (801 samples on the 802-sample frame) | `LF_BUFFER_TOO_SMALL`; buffers and continuation unchanged. |
| `snapshot_truncated` (one byte short) | `LF_INVALID_ARGUMENT`; continuation unchanged. |
| `snapshot_wrong_content` (different firmware or cartridge digest) | `LF_INVALID_ARGUMENT`; continuation unchanged. |
| `snapshot_before_load` | `LF_INVALID_ARGUMENT`. |
| `relocation_source_fallback` (source/build tree available) | The consumer's route check rejects it; the relocated run must not use source fallback. |
| `wrong_oracle` (mutate the expected literal) | The comparator fails; the meta-control proves the check can fail. |

**What this would qualify:** the profile seam for the *qualified* ColecoLoco
surface — Graphics I/II + sprites, flat 8/16/24/32 KiB cartridges, two standard
controllers, 256×192 INDEX8, 48 kHz mono PCM, frame advance, save states and
rewind, and snapshot round-trip. It would **not** qualify stock BIOS boot,
retail cartridges, Text/Multicolor, mappers/SGM/ADAM/PAL, physical controllers,
analog audio, hardware accuracy, or broad compatibility.

---

## Placement and recommendation

**Recommendation: v1.4 release-phase fit report, doc-only.** The v1.4 release
includes a bounded LibFuturo fit report and excludes a full adapter. Do not
build an adapter in v1.4. A full adapter belongs to the v1.6 LibFuturo
host/native-player horizon, with a pinned public release, a support matrix, and
owner authorization for sibling changes.

**Prerequisites:**

1. ~~A stable, versioned public snapshot/state layout~~ — **met in core 0.3.0**:
   the public state API covers CPU, RAM, VDP, PSG, input and ticks, with a schema
   version, identity binding and refused-import postconditions.
2. A pinned public ColecoLoco source/release for LibFuturo to depend on.
3. Owner authorization for the LibFuturo sibling change (new profile, optional
   load field, optional time/input extension, CMake/package wiring).
4. A license/notice review for colocating ColecoLoco in LibFuturo's package.
5. Rights-cleared fixtures with exact provenance; no protected bytes.

**Fit report vs full adapter:**

| | Fit report | Full adapter |
|---|---|---|
| Purpose | Answer "can the contract carry it?" | Ship and maintain an integration |
| Changes | Read-only analysis; no sibling change | New profile, adapter source, CMake, package, notices |
| Evidence | Contract inspection + proposed proof | Installed/relocated consumers, support matrix, controls |
| Claims | Scoped to the qualified surface | Release/support claims for named rows |
| Authority | Research input only | Owner-authorized sibling change and release decision |

This document authorizes neither the profile nor the adapter.

---

## Unknowns and risks

- **LibFuturo public availability and version identity.** The inspected checkout
  is local; no public release/profile documentation was independently verified.
- **Owner appetite for LibFuturo adoption.** No requirement is selected. The
  native API remains primary; LibFuturo remains optional.
- **LibFuturo maintainers' preference on input encoding.** A packed keypad code
  is legal under the current contract but diverges from the existing
  independent-bit masks. A widened `buttons_hi`/`uint64_t` may be preferred.
- **Whether a container is acceptable** or whether the project insists on a
  first-class firmware span for any fit claim.
- **Frame alignment after restore.** The adapter must own a cumulative tick
  counter and step to the next completion; this is an implementation inference.
- **Package/licensing.** LibFuturo's package would redistribute ColecoLoco code.
  Public ColecoLoco is Apache-2.0; the vendored Z80 keeps its zlib/libpng notice.
  Resolve before any sibling package.
- **Over-claiming compatibility.** A project-authored firmware + Gem Grid proof
  does not prove stock BIOS boot, retail cartridges, or hardware accuracy. Keep
  the claim ladder explicit.
- **Coupling to an experimental API.** LibFuturo has no stable ABI. A Coleco
  profile in LibFuturo couples the core to a sibling's experimental surface.
- **Sibling authorization.** The profile, any load-field addition, any time or
  input extension, and any CMake/package change are LibFuturo writes. Sibling
  checkouts are read-only unless the owner separately authorizes specific
  changes. This report authorizes none.
- **Trust boundary.** LibFuturo links cores in-process; an in-process core
  failure can affect its host. The fit proof inherits this; it is not a sandbox.

---

## Sources

**Inspected sources (repo-relative):**

- ColecoLoco: `include/colecoloco.h`, `docs/native-api.md`,
  `docs/supported-behavior.md`, `docs/verification.md`, `src/core.c`,
  `src/input.c`.
- LibFuturo: `include/libfuturo/libfuturo.h`, `docs/contract.md`,
  `docs/development.md`, `docs/synthetic-profile.md`,
  `docs/nesturbator-profile.md`, `docs/muhtari-profile.md`,
  `docs/gabbaboy-profile.md`, `src/synthetic.c`, `src/muhtari_adapter.c`,
  `src/nesturbator_adapter.c`, `src/gabbaboy_adapter.c`, `CMakeLists.txt`,
  `tests/installed-consumer/CMakeLists.txt`, `README.md`, `AGENTS.md`.
  Source revision `eef282b6c4ebaece176e8a66f71a98881989345b`.

**Public references:**

- ColecoVision Technical Manual (public scan).
- TI TMS9918A/TMS9928A/TMS9929A Video Display Processors Data Manual,
  November 1982 (public scan).
- Zilog Z80 CPU User Manual (public PDF).
- TI SN76489AN data manual (public PDF).
- ColecoLoco public repository and release pages:
  `https://github.com/szTheory/colecoloco`.

**Evidence limits:**

- This is a read-only contract-fit inspection. No LibFuturo profile was added,
  no installed consumer was built, and no ColecoLoco source or test was
  modified.
- The LibFuturo checkout's public release identity is unverified; the source
  revision above identifies the inspected tree only.
- No protected BIOS or cartridge bytes, names, hashes, or private paths are
  included. No retail compatibility, hardware accuracy, or release claim is
  made.
