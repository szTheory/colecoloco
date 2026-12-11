# Supported behavior

This is the concise installed reference for the current ColecoLoco 0.2.0
qualification. It describes the single model and diagnostic route exercised by
the package checks. A capability bit reports an available API surface; it does
not establish broad hardware compatibility. Software version 0.2.0 is distinct
from the GSD milestone label v1.2, and exact-version package discovery does not
promise a stable ABI.

| Area | Qualified behavior | Outside the qualified scope or explicitly refused |
| --- | --- | --- |
| Profile and boot | `CV_PROFILE_BASE_NTSC` supports the retained `CV_BOOT_ORIGINAL_DIAGNOSTIC_SHIM` and the exact-size copied `CV_BOOT_NORMAL_FIRMWARE` route. The synthetic shim starts at `$0000` and transfers to a flat cartridge at `$8000`. The original asset-free firmware fixture starts at `$0000`, polls the `$55AA` header and bounded entry pointer, then transfers to the selected flat cartridge. It writes VDP register 1 with IE clear. | Other profiles are unsupported. Normal firmware requires exactly `CV_FIRMWARE_SIZE_BYTES` (8192) bytes and is copied before create returns. CPU `DI` alone does not disable VDP NMI; this guest explicitly clears VDP IE and does not require cartridge NMI forwarding. The fixture does not qualify stock BIOS, retail-game or broad firmware compatibility. Neither route falls back to the other. |
| Original Gem Grid guest | The exact-size asset-free `gem-grid.bin` header guest boots through the named replacement firmware and exercises Graphics I board rendering over `x=0..11`, `y=0..7`, logical P1 movement, gem collection, hazards, restart, poll state and reset-origin PSG cues. `game.contract` and installed/relocated `game.installed` check all 21 named scenarios, all ten guest state bytes, complete indexed frames and copied PCM literals. `game.replay` repeats every named timeline under five schedules and compares indexed samples and full publications; a separately admitted counter variant proves public `FFFF→0000` rollover through the guest increment path. | This original Gem Grid guest does not exercise sprites; it does not qualify stock firmware, retail software, physical controls, other VDP modes, analog audio or broad compatibility. See [Gem Grid rules and evidence](gem-grid.md) and [fixture provenance](../fixtures/README.md#original-gem-grid-game). |
| Cartridge and execution | Flat admission accepts exactly 8,192, 16,384, 24,576 or 32,768 raw bytes and stores the admitted extent. Reads at or above `$8000 + size` return `$FF`; the 24 KiB image occupies `$8000–$DFFF` and `$E000–$FFFF` reads `$FF`. No padding, trimming, mirroring or header interpretation is performed. `cv_machine_advance` accepts 1 to 1,000,000 CPU T-states per call and consumes the full accepted budget; HALT is reported separately. | Mappers and non-admitted sizes are refused with `CV_STATUS_CONTENT_INVALID` (over 32 KiB with `CV_STATUS_CONTENT_TOO_LARGE`). A refused replacement preserves the current session transactionally. |
| Machine state and RAM | Each caller-owned handle has independent guest state. Operations on one handle must be serialized. Reset preserves the selected route, owned firmware, cartridge, RAM and VRAM while resetting CPU/time and devices. Replacing the flat cartridge retains normal firmware and resets RAM/device/output epochs. | Host clocks, filesystem access, presentation, physical devices and durable writes are outside the machine. `cv_machine_peek_ram` refuses non-RAM addresses with `CV_STATUS_NOT_RAM`. |
| Controllers | Two caller-supplied standard logical snapshots, with active-high directions, fire buttons and one keypad key per port. The accepted masks and CPU-visible active-low scan values are documented in [the native API reference](native-api.md#two-standard-controller-snapshots). | Physical controller wiring, settling, simultaneous keypad closure, accessories and other controller types are not qualified. Opposite directions, unknown bits and multiple keypad keys are refused with `CV_STATUS_INPUT_INVALID`. |
| Video | Copied 256 × 192 palette-indexed frames for Graphics I or Graphics II. Mode identity is decoded only from R0 bit 1, R1 bit 3 and R1 bit 4; the mode is latched per active line, so a register write affects the next line rather than pixels already sampled. Display-enabled fields qualify when the latched mode is Graphics I or Graphics II; a display-off field publishes the backdrop only when its configuration is supported. Graphics II renders 32 × 24 cells of 8 × 8 pixels with the name table at R2 low four bits × `$400`: the screen third selects the pattern/color block, R4 bit 2 and R3 bit 7 select the pattern and color bases, R4 bits 1:0 and R3 bits 6:0 mask the character code, and eight per-row color bytes color each row (high nibble for set bits, low nibble for clear bits, color zero through the R7 backdrop). Graphics I sprites are drawn from the 32-entry sprite attribute table with 8 × 8 and 16 × 16 sizes, magnification, early clock, Y+1 placement where `$00–$DF` is a normal screen coordinate and `$E0–$FF` is a negative top bleed-in, and raw X placement; only `$D0` terminates the scan and `$C0` hides only its own sprite; the four lowest-index qualifying sprites draw on a line and the lowest index wins overlaps. Graphics II composites the same sprite layer with the same priority and transparency. Status exposes F (bit 7), 5S (bit 6), C (bit 5) and FS (bits 4–0): 5S sets on the first line with a fifth qualifying sprite while F is clear and FS holds that index; C latches on overlapping sprite pattern 1-bits, including a color-0 sprite; both persist until a status read or reset. A status read returns the byte, clears F/5S/C and the control-port latch, and preserves FS. A data-port read or write also clears the control latch, and a data write updates the read-ahead buffer. VDP access is immediate with no WAIT states. | Text (R1 bit 4), Multicolor (R1 bit 3), external video (R0 bit 0) and mixed or illegal mode bits are refused; the R1 bit 7 4/16K selector is accepted and the core models 16 KiB VRAM, so a 4 KiB guest that relies on 12-bit address wrap is not qualified. RGB conversion, presentation, cycle-exact VRAM access windows and physical fetch/reset timing are not qualified. Refusal is evaluated at each active line's start (the per-line mode latch), and external video (R0 bit 0) is additionally re-checked at every active pixel; a mode-bit write after the final active line's latch does not taint the field. A field with a refused configuration latched for an active line, or visible at an active pixel, publishes no frame and returns `CV_STATUS_VIDEO_UNSUPPORTED`. The copy API can report `CV_STATUS_VIDEO_NOT_READY`, `CV_STATUS_VIDEO_UNSUPPORTED` or `CV_STATUS_BUFFER_TOO_SMALL`. |
| Audio | Copied 48 kHz signed 16-bit mono PCM for the declared deterministic PSG model. Each successful advance publishes its latest sample block, including an empty block when no sample boundary falls within that interval. | Host playback, resampling, analog output and physical-console sound quality are not qualified. Audio copies can report `CV_STATUS_AUDIO_NOT_READY` or `CV_STATUS_AUDIO_BUFFER_TOO_SMALL`. |

Renderer work counting is a test-only diagnostic. The machine exposes no public
work metric; the deterministic named counters and their frozen manifests are
checked only by the native work-gate tests. Wall time and any fields-per-second
rate are observations for a host, never a pass threshold. These checks do not
claim a performance result or a new VDP mode.

The installed libretro adapter uses `cv_machine_get_video_status` to name a
refused field's latched mode, refusal reason, frame and tick once per distinct
cause, and to report the first field and first non-black pixel. The query is
diagnostic only; it does not change the qualified subset or the frame-copy
contract.

## Refusal and evidence summary

| Public operation | Refusal behavior | Evidence |
| --- | --- | --- |
| Create/destroy/reset | A non-NULL create handle output becomes NULL on refusal; destroy accepts NULL; reset refuses a NULL handle. Both boot routes retain their selected route and copied firmware across reset and cartridge replacement. | `api.lifecycle`, `api.copy_reset_replace`, `api.refusal_transaction`, `boot.firmware_refusals`, `boot.normal_copy`, installed boot lifecycle records |
| Load cartridge | Refuses inconsistent/null spans, non-admitted sizes, oversized content or allocation failure; refused replacement preserves the active machine session. | `api.copy_reset_replace`, `api.refusal_transaction` |
| Query profile/capabilities and peek RAM | Null arguments are refused without writing output; RAM peek also refuses addresses outside `$6000–$7FFF`. `cv_profile_info` reports a trailing `cartridge_size_bytes` (zero before a load), and the capability mask appends `CV_CAP_VIDEO_SPRITES` (bit 5), `CV_CAP_VIDEO_COLLISION_STATUS` (bit 6), `CV_CAP_VIDEO_GRAPHICS_II` (bit 7) and `CV_CAP_FLAT_CARTRIDGE_MULTI_SIZE` (bit 8) after bits 0–4. | `api.identities`, `api.refusal_transaction`, `ram.diagnostic` |
| Set controller inputs | Unknown masks, opposite directions and multiple keypad keys return `CV_STATUS_INPUT_INVALID`; both ports are validated atomically. | `input.contract`, `input.installed`, `control.wrong_input` |
| Advance | Zero/oversized budgets, missing cartridge and guest-time/sample-index overflow are refused before work; accepted budgets are fully consumed. | `advance.boundaries_overflow`, `advance.halt_budget`, `api.refusal_transaction` |
| Copy video | Null/overlapping/address-overflow outputs, short pixel capacity, unavailable frame and unsupported field are refused in that order. An unsupported field includes Text (R1 bit 4), Multicolor (R1 bit 3), external video (R0 bit 0) and mixed or illegal mode bits; the refusal leaves caller outputs unchanged. The overlap extent is the 49,152 pixels actually written, regardless of unused capacity. | `vdp.contract`, `video.installed`, `video.relocated`, `control.wrong_pixel`, `control.missing_frame` |
| Copy audio | Nulls, unavailable output, a null destination for ready nonempty samples, short capacity and overlap/address overflow are refused in the documented order. Overlap uses only `sample_count * sizeof(int16_t)` copied bytes, regardless of unused capacity. | `psg.contract`, `audio.installed`, `audio.relocated`, `control.wrong_audio`, `control.missing_audio` |

All caller output storage must be valid and writable C storage. Span lengths
bound the bytes the API reads or writes; they cannot establish that an arbitrary
pointer is mapped or safe. Except for `cv_machine_create` setting a supplied
handle output to `NULL`, refusals preserve caller outputs and machine state.
See [the native API reference](native-api.md) for status numbers, exact
precedence and operation-level postconditions, and [verification and
evidence](verification.md) for all 80 normal records, fourteen CTest cases,
eleven-contract ASan/UBSan runs, corruption controls, archive round-trip and the
bounded installed Release benchmark. The archive qualification runs one
default six-consumer build from extracted package data after six named missing
or changed game image/oracle/rules controls refuse and exact bytes are restored
and readmitted. Its schema-2 local report retains actual archive-labelled boot,
game and A/V records plus measured elapsed time; it is not a public API or
release-compatibility promise.

The synthetic diagnostic guests and generated images are original
project-authored material licensed under the Apache License, Version 2.0. The
installed package contains no protected firmware or retail game bytes. The
retained upstream CPU notice applies to that vendored source as described in
the installed notice.
