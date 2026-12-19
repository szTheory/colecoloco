#!/usr/bin/env python3
"""Canonical local build, package relocation and evidence check."""

from __future__ import annotations

import argparse
from contextlib import contextmanager
import hashlib
import io
import json
import math
import os
from pathlib import Path, PurePosixPath, PureWindowsPath
import platform
import re
import shutil
import signal
import stat
import subprocess
import sys
import tarfile
import tempfile
import threading
import time
import xml.etree.ElementTree as ET


ROOT = Path(__file__).resolve().parents[1]
SOFTWARE_VERSION = "0.8.0"
# The request the installed package must refuse as newer: one patch ahead.
NEWER_VERSION = "{}.{}.{}".format(*SOFTWARE_VERSION.split(".")[:2],
                                  int(SOFTWARE_VERSION.split(".")[2]) + 1)
EXPECTED_CPU_SHA256 = "6ca70ffd91b1bdbaf00f7a41e7092b326145fd1c95dcdd7bb01183370de734f3"
CONSUMER_FILES = ("CMakeLists.txt", "main.c", "video.c", "input.c", "av.c", "boot.c", "game.c", "relay.c", "probe_fixtures.c")
BENCHMARK_CONSUMER_FILES = CONSUMER_FILES + ("benchmark.c",)
CONSUMER_TARGETS = (
    ("colecoloco_consumer", "", "ram"),
    ("colecoloco_video_consumer", "", "video"),
    ("colecoloco_input_consumer", "input.bin", "input"),
    ("colecoloco_av_consumer", "av.bin", "av"),
    ("colecoloco_boot_consumer", "", "boot"),
    ("colecoloco_game_consumer", "", "game"),
    ("colecoloco_relay_consumer", "", "relay"),
    ("colecoloco_probe_fixture_consumer", "", "probe_fixture"),
)
DIAGNOSTIC_IMAGES = (
    "shim.bin", "cartridge.bin", "video.bin", "input.bin", "adapter-input.bin",
    "adapter-refused.bin",
    "av.bin", "gem-grid.bin", "signal-relay.bin",
    "gem-grid-counter-wrap.bin",
    "cartridge-8k.bin", "cartridge-16k.bin", "cartridge-24k.bin",
    "cartridge-megacart-64k.bin",
    "video-sprites.bin", "video-graphics-ii.bin",
    "firmware.bin", "firmware-alt.bin", "boot-a.bin", "boot-b.bin",
    "firmware-loop.bin", "boot-bad-signature.bin", "boot-bad-pointer.bin",
    "boot-loop-entry.bin",
    "bios-like-firmware.bin", "bios-like-cart.bin",
    "bios-like-refused-firmware.bin", "bios-like-bad-header-cart.bin",
    "bios-like-no-nmi-firmware.bin", "bios-like-no-nmi-cart.bin",
    "probe-static.bin",
    "probe-responsive.bin",
    "probe-animated.bin",
)
BOOT_FIXTURE_NAMES = (
    "firmware.bin", "firmware-alt.bin", "boot-a.bin", "boot-b.bin",
    "firmware-loop.bin", "boot-bad-signature.bin", "boot-bad-pointer.bin",
    "boot-loop-entry.bin",
)
# Images introduced after the 0.1.0 qualification payload; a valid 0.1.0
# report may omit exactly these install-relative paths when it is replaced.
MULTI_SIZE_FIXTURE_IMAGES = (
    "cartridge-8k.bin", "cartridge-16k.bin", "cartridge-24k.bin",
    "video-sprites.bin", "video-graphics-ii.bin",
)
# Images introduced during the 0.2.0 development cycle after earlier 0.2.0
# qualification reports were written; a valid prior report may omit exactly
# these install-relative paths when it is replaced.
POST_QUALIFICATION_FIXTURE_IMAGES = (
    "adapter-input.bin",
    "adapter-refused.bin",
    "bios-like-firmware.bin",
    "bios-like-cart.bin",
    "bios-like-refused-firmware.bin",
    "bios-like-bad-header-cart.bin",
    "bios-like-no-nmi-firmware.bin",
    "bios-like-no-nmi-cart.bin",
    "cartridge-megacart-64k.bin",
    "probe-static.bin",
    "probe-responsive.bin",
    "probe-animated.bin",
)
# Image names that are no longer built. A valid prior report may still list
# exactly these install-relative basenames when it is replaced.
RETIRED_FIXTURE_IMAGES = (
    "adapter-text.bin",
    "bios-like-text-firmware.bin",
)
MAX_METADATA_BYTES = 1024 * 1024
MAX_DIAGNOSTIC_BYTES = 16 * 1024 * 1024
MAX_SUBPROCESS_OUTPUT_BYTES = MAX_METADATA_BYTES
MAX_ARCHIVE_ENTRIES = 256
MAX_ARCHIVE_FILE_BYTES = 32 * 1024 * 1024
MAX_ARCHIVE_TOTAL_BYTES = 64 * 1024 * 1024
MAX_ARCHIVE_BYTES = MAX_ARCHIVE_TOTAL_BYTES + MAX_ARCHIVE_ENTRIES * 1024
PACKAGE_INTEGRITY_CASES = (
    "missing_image", "changed_image", "changed_boot_image", "missing_boot_consumer_source",
    "missing_checked_manifest",
    "changed_checked_manifest", "missing_generated_manifest",
    "changed_generated_manifest", "altered_notice", "altered_cpu_provenance",
    "unexpected_payload", "diagnostic_symlink",
)
INCREMENTAL_SOURCE_FILES = (
    "CMakeLists.txt", "cmake/ColecoLocoConfig.cmake.in", "cmake/build-identity.json.in",
    "docs/gem-grid.md", "docs/signal-relay.md", "fixtures/emit.py", "tests/consumer/av.c", "tests/consumer/boot.c",
    "tests/consumer/game.c", "tests/consumer/relay.c", "src/core.c", "src/cpu_bus.c",
    "src/vdp.c", "src/input.c", "src/psg.c", "src/state.c", "tools/colecoloco_probe.c",
)
CONSUMER_SUCCESS = (
    "installed consumer: passed synthetic reset, literal RAM oracle, exact budget and HALT continuation"
)
MEGACART_PROOF = "MEGACART_PROOF bank-switching-state-and-reset:passed"
RELAY_PROOF = "RELAY_PROOF match-both-winners-draw-restart-two-ports-text-pcm:passed"
RELAY_CONTROLS = ("wrong-frame", "wrong-audio", "omit-proof")
CONSUMER_LIFECYCLE_SUCCESS = "installed consumer: passed public reset and two-machine isolation"
VIDEO_CONSUMER_SUCCESS = "VIDEO_PROOF palette-frame-and-vdp-nmi:passed"
INPUT_CONSUMER_SUCCESS = "INPUT_PROOF two-port-scans-and-pixels:passed"
AV_CONSUMER_SUCCESS = "AV_PROOF coordinated-av-tracer:passed"
AV_AUDIO_SUCCESS = "AUDIO_PROOF coordinated-av-and-replay:passed"
GAME_PROOF = "GAME_PROOF independent-state-pixels-audio:passed"
PROBE_FIXTURE_PROOF = "PROBE_FIXTURE_PROOF original-probe-fixtures:passed"
PROBE_FIXTURE_GUEST_TICKS = 11469312
PROBE_FIXTURE_RESULT_RE = re.compile(
    r"^PROBE_FIXTURE_RESULT responsive_fire=(none|\d+)/(\d+) "
    r"responsive_keypad1=(none|\d+)/(\d+) responsive_keypad2=(none|\d+)/(\d+) "
    r"responsive_control=(\d+) static=(\d+) animated=(\d+) "
    r"animated_self_changed=(\d+) nonzero_responsive=(\d+) nonzero_static=(\d+) "
    r"nonzero_animated=(\d+) opcodes=(\d+)/(\d+),(\d+)/(\d+),(\d+)/(\d+) "
    r"guest_ticks=(\d+)$",
    re.MULTILINE,
)
GAME_RESULT_NAMES = (
    "header_boot", "title", "start", "hold_release", "win", "loss", "restart_win",
    "restart_loss", "bounds", "priority", "terminal_freeze", "fire_history",
    "independent_pixels", "independent_audio",
    "fresh_replay", "split_replay", "interleaved_replay", "indexed_pcm",
    "stable_frames", "instance_isolation", "counter_rollover",
)
GAME_REPLAY_SCHEDULE_NAMES = (
    "fresh", "fresh_repeat", "split", "interleaved_primary", "interleaved_survivor",
)
GAME_CONTROL_NAMES = ("wrong_state", "wrong_input", "wrong_pixel", "wrong_audio", "missing_proof")
GAME_SCENARIO_CONTRACTS = (
    ("start", "FF-"), ("hold_release", "F-EEE-E"),
    ("win", "F-E-E-S-S-E-E-E-S-S"), ("loss", "F-E-E-E-E"),
    ("restart_win", "F-E-E-S-S-E-E-E-S-SFF-E"),
    ("restart_loss", "F-E-E-E-EFF-E"), ("bounds_north", "FN-N"),
    ("bounds_east", "FNE-E-E-E-E-E-E-E-E-E-E"),
    ("bounds_south", "F-W-S-S-S-S-S-S-S"), ("bounds_west", "F-W-W"),
    ("hazard_4_4", "F-E-E-S-S-S-E"),
    ("hazard_9_2", "F-E-S-E-E-E-E-E-E-E"),
    ("revisit_gem_1", "F-E-EW-E"), ("revisit_gem_2", "F-E-ES-SNS"),
    ("priority_ne", "F-E-S-A"), ("priority_nw", "F-E-S-B"),
    ("priority_es", "F-E-S-C"), ("priority_sw", "F-E-S-D"),
    ("ignored_controls", "IJI"),
    ("terminal_freeze", "F-E-E-E-EE-S-W--"), ("fire_history", "Hh_h_h_h_h-F"),
)
GAME_SCENARIO_NAMES = tuple(name for name, _ in GAME_SCENARIO_CONTRACTS)
GAME_REPLAY_SCENARIO_NAMES = GAME_SCENARIO_NAMES
GAME_INITIAL_TICKS = 238944
GAME_FIELD_TICKS = 59736
GAME_EPOCH_TICKS = 119472
GAME_CLOCK_HZ = 3579545
GAME_SAMPLE_RATE = 48000
GAME_RESULT_METADATA = (21, 4, 232, 32735328, 253, 438954, 49152)


def game_samples_at(tick: int) -> int:
    return tick * GAME_SAMPLE_RATE // GAME_CLOCK_HZ


def _game_split_targets(end: int, epochs: int) -> list[int]:
    targets: set[int] = set()

    def add(value: int) -> None:
        if 0 < value < end:
            targets.add(value)

    def add_sample_boundary(sample_number: int) -> None:
        tick = (sample_number * GAME_CLOCK_HZ + GAME_SAMPLE_RATE - 1) // GAME_SAMPLE_RATE
        if tick > 0:
            add(tick - 1)
        add(tick)
        add(tick + 1)

    def add_near_sample_boundaries(tick: int) -> None:
        first = game_samples_at(tick)
        add_sample_boundary(first + 1)
        add_sample_boundary(first + 2)

    add(1)
    add_near_sample_boundaries(0)
    for base in range(0, end, GAME_FIELD_TICKS):
        for offset in (43775, 43776, 43777, GAME_FIELD_TICKS - 1,
                       GAME_FIELD_TICKS, GAME_FIELD_TICKS + 1):
            add(base + offset)
    for epoch in range(epochs + 1):
        boundary = GAME_INITIAL_TICKS + epoch * GAME_EPOCH_TICKS
        add(boundary - 1)
        add(boundary)
        add(boundary + 1)
        add_near_sample_boundaries(boundary)
        add(boundary + GAME_EPOCH_TICKS - 1)
        add(boundary + GAME_EPOCH_TICKS)
        add_near_sample_boundaries(boundary + GAME_EPOCH_TICKS)
    return sorted(targets)


def _game_chunk_counts(ends: list[int], chunk_size: int) -> tuple[int, int]:
    blocks = 0
    empty = 0
    begin = 0
    for end in ends:
        while begin < end:
            next_tick = min(begin + chunk_size, end)
            if game_samples_at(next_tick) == game_samples_at(begin):
                empty += 1
            blocks += 1
            begin = next_tick
    return blocks, empty


def game_replay_result_metadata() -> tuple[tuple[object, ...], ...]:
    result: list[tuple[object, ...]] = []
    for scenario, script in GAME_SCENARIO_CONTRACTS:
        epochs = len(script)
        end = GAME_INITIAL_TICKS + (epochs + 1) * GAME_EPOCH_TICKS
        frame_count = epochs + 2
        sample_count = game_samples_at(end)
        fresh_blocks = 2 * frame_count
        one_tick_begins = [0, *(GAME_INITIAL_TICKS + index * GAME_EPOCH_TICKS
                                for index in range(epochs + 1))]
        fresh_empty = sum(game_samples_at(begin + 1) == game_samples_at(begin)
                          for begin in one_tick_begins)
        result.extend((
            (scenario, "fresh", end, frame_count, sample_count, fresh_blocks, fresh_empty),
            (scenario, "fresh_repeat", end, frame_count, sample_count, fresh_blocks, fresh_empty),
        ))
        targets = _game_split_targets(end, epochs)
        split_bounds = [0, *targets, end]
        split_empty = sum(game_samples_at(right) == game_samples_at(left)
                          for left, right in zip(split_bounds, split_bounds[1:]))
        result.append((scenario, "split", end, frame_count, sample_count,
                       len(split_bounds) - 1, split_empty))
        primary_end = GAME_INITIAL_TICKS + epochs * GAME_EPOCH_TICKS
        primary_frames = epochs + 1
        primary_samples = game_samples_at(primary_end)
        primary_blocks, primary_empty = _game_chunk_counts(
            [GAME_INITIAL_TICKS, *(GAME_INITIAL_TICKS + i * GAME_EPOCH_TICKS
                                   for i in range(1, epochs + 1))], 32768)
        survivor_blocks, survivor_empty = _game_chunk_counts(
            [GAME_INITIAL_TICKS, *(GAME_INITIAL_TICKS + i * GAME_EPOCH_TICKS
                                   for i in range(1, epochs + 2))], 65536)
        result.append((scenario, "interleaved_primary", primary_end, primary_frames,
                       primary_samples, primary_blocks, primary_empty))
        result.append((scenario, "interleaved_survivor", end, frame_count, sample_count,
                       survivor_blocks, survivor_empty))
    return tuple(result)


GAME_SCENARIO_RESULT_METADATA = tuple(
    (name, script, len(script), GAME_INITIAL_TICKS + len(script) * GAME_EPOCH_TICKS,
     len(script) + 1, game_samples_at(GAME_INITIAL_TICKS + len(script) * GAME_EPOCH_TICKS))
    for name, script in GAME_SCENARIO_CONTRACTS
)
GAME_REPLAY_RESULT_METADATA = game_replay_result_metadata()
PACKAGE_ARCHIVE_CONTROL_NAMES = (
    "missing_image", "changed_image", "missing_game_oracle",
    "changed_game_oracle", "missing_game_rules", "changed_game_rules",
)
# Source-derived installed A/V totals: main tracer (119472), public audio
# contracts (2 * 119472 + 324), literal probes (4 * 16600 + 2000), and five
# four-epoch replays (5 * 4 * 119472). The corpus is five 6408-sample captures
# plus four 13410-sample scratch blocks, all signed 16-bit mono.
AV_AUDIO_GUEST_TICKS = 119472 + (2 * 119472 + 324) + (4 * 16600 + 2000) + (5 * 4 * 119472)
AV_AUDIO_CORPUS_BYTES = (5 * 6408 * 2) + (4 * 13410 * 2)
VIDEO_RESULT_RE = re.compile(
    r"^VIDEO_RESULT frame_number=(\d+) completed_at_tick=(\d+) nmi_count=(\d+) pixel_bytes=(\d+)$",
    re.MULTILINE,
)
INPUT_RESULT_RE = re.compile(
    r"^INPUT_RESULT controls=(\d+) press=(\d+) hold=(\d+) release=(\d+) paired=(\d+) "
    r"setter_contracts=(\d+) pixel_bytes=(\d+) guest_ticks=(\d+)$",
    re.MULTILINE,
)
AV_RESULT_RE = re.compile(
    r"^AV_RESULT samples=(\d+) frame=(\d+) guest_ticks=(\d+) scans=(\d+) "
    r"nmi=(\d+) pixel_bytes=(\d+)$", re.MULTILINE,
)
AV_AUDIO_RESULT_RE = re.compile(
    r"^AUDIO_RESULT rate=(\d+) format=(\d+) replay_runs=(\d+) samples_per_run=(\d+) "
    r"final_tick=(\d+) frame=(\d+) nmi=(\d+) literal_cases=(\d+) "
    r"public_contracts=(\d+) guest_ticks=(\d+) corpus_bytes=(\d+)$", re.MULTILINE,
)
GAME_RESULT_RE = re.compile(
    r"^GAME_RESULT scenarios=(\d+) initial_fields=(\d+) epochs=(\d+) guest_ticks=(\d+) "
    r"frames=(\d+) samples=(\d+) pixel_bytes=(\d+) groups=([a-z0-9_,]+)$", re.MULTILINE,
)
GAME_SCENARIO_RE = re.compile(
    r"^GAME_SCENARIO name=([a-z0-9_]+) script=([A-Za-z0-9_-]+) epochs=(\d+) "
    r"ticks=(\d+) frames=(\d+) samples=(\d+):passed$", re.MULTILINE,
)
GAME_REPLAY_RE = re.compile(
    r"^GAME_REPLAY scenario=([a-z0-9_]+) schedule=([a-z0-9_]+) ticks=(\d+) "
    r"frames=(\d+) samples=(\d+) blocks=(\d+) empty_blocks=(\d+):passed$",
    re.MULTILINE,
)
GAME_COUNTER_ROLLOVER_RE = re.compile(
    r"^GAME_COUNTER_ROLLOVER seed=([a-f0-9]{4}) field2=([a-f0-9]{4}) "
    r"field3=([a-f0-9]{4}) field4=([a-f0-9]{4}) title_fields=(\d+) "
    r"final=([a-f0-9]{4}):passed$",
    re.MULTILINE,
)
BOOT_PROOF_RE = re.compile(r"^BOOT_PROOF normal-firmware:passed$", re.MULTILINE)
BOOT_RESULT_RE = re.compile(r"^BOOT_RESULT ([a-z0-9_]+):passed$", re.MULTILINE)
BOOT_TICKS_RE = re.compile(r"^BOOT_TICKS ([a-z0-9_]+):(\d+)$", re.MULTILINE)
BOOT_RESULT_NAMES = (
    "normal_copy",
    "reset_header_a",
    "reset_header_b",
    "source_copy",
    "two_handles",
    "reset_retention",
    "replacement_retention",
    "destroy_survivor",
    "bad_signature",
    "bad_pointer",
    "looping_entry",
    "looping_firmware",
    "control_isolation",
)
BOOT_TICK_CASES = tuple(
    f"{name}_{epoch}"
    for name in ("bad_signature", "bad_pointer", "looping_entry", "looping_firmware")
    for epoch in ("fresh", "reset", "replacement", "isolated")
)
BENCHMARK_RESULT_PREFIX = "COLECOLOCO_BENCHMARK_V1 "
BENCHMARK_RESULT_SCHEMA = "colecoloco.benchmark.v1"
BENCHMARK_CHECK_NAMES = (
    "literal_ram", "literal_input", "literal_pixels", "frame_metadata",
    "nmi_status", "setup_sound", "audio_formula", "fresh_replay", "bounds", "timing",
)
BENCHMARK_EXECUTION_NAMES = ("warmup", "measured-1", "measured-2", "measured-3")
BENCHMARK_EXPECTED_RAW = (
    (0x7F, 0x7F, 0x7F, 0x7F),
    (0x3E, 0x73, 0x7D, 0x36),
    (0x3C, 0x36, 0x3A, 0x31),
    (0x7F, 0x7F, 0x7F, 0x7F),
)
BENCHMARK_PCM_SAMPLE_COUNT = 6408
BENCHMARK_PCM_SHA256 = "4fd3239af9e71272c29fc747fe9d4b18d44b09cc51b21caa12dc3af3505f08f9"
BENCHMARK_SAMPLE_CORPUS_BYTES = 25632
BENCHMARK_SAMPLE_BYTES = 52452
BENCHMARK_OWNED_STORAGE_BYTES = 330980
BENCHMARK_RSS_UNAVAILABLE_REASONS = (
    "getrusage(RUSAGE_SELF) failed",
    "ru_maxrss is unavailable or nonpositive",
    "ru_maxrss units are unqualified on this host",
    "ru_maxrss exceeds representable byte range",
)
REQUIRED_EVIDENCE_IDS = (
    "package.installed",
    "package.relocated",
    "package.data_installed",
    "package.data_relocated",
    "package.version_exact",
    "package.provenance",
    "control.package_integrity",
    "package.archive_roundtrip",
    "boot.synthetic_reset",
    "ram.diagnostic",
    "advance.halt_budget",
    "source.admission",
    "api.lifecycle",
    "api.identities",
    "api.copy_reset_replace",
    "api.isolation_continuation",
    "bus.memory_map",
    "bus.io_decode",
    "cpu.reset",
    "cpu.read_write_io",
    "cpu.wait_once",
    "cpu.nmi",
    "cpu.halt_continuation",
    "timing.provisional_m1",
    "api.refusal_transaction",
    "advance.boundaries_overflow",
    "boot.firmware_refusals",
    "boot.normal_copy",
    "boot.installed",
    "boot.relocated",
    "game.contract",
    "game.installed",
    "game.relocated",
    "game.replay",
    "guest.exhaustion",
    "control.wrong_oracle",
    "control.missing_output",
    "control.runner_failure",
    "control.inventory",
    "vdp.contract",
    "video.installed",
    "video.relocated",
    "control.wrong_pixel",
    "control.missing_frame",
    "input.contract",
    "input.installed",
    "input.relocated",
    "control.wrong_input",
    "control.missing_input",
    "psg.contract",
    "replay.contract",
    "audio.installed",
    "audio.relocated",
    "control.wrong_audio",
    "control.missing_audio",
    "control.wrong_boot_oracle",
    "control.missing_boot_output",
    "control.game_wrong_state",
    "control.game_wrong_input",
    "control.game_wrong_pixel",
    "control.game_wrong_audio",
    "control.game_missing_proof",
    "benchmark.correctness",
    "state.contract",
    "vdp.work",
    "vdp.work_naive",
    "cartridge.admission",
    "cartridge.extent",
    "cartridge.refusal",
    "cartridge.capability",
    "vdp.graphics_ii",
    "vdp.sprites",
    "vdp.fifth_sprite_status",
    "vdp.collision",
    "cartridge.installed",
    "cartridge.relocated",
    "video.modes_installed",
    "video.modes_relocated",
    "control.cartridge_wrong_extent",
    "control.cartridge_wrong_size",
    "boot.bios_model",
    "embed.subproject",
    "control.embed_unguarded",
    "library.uninstrumented",
    "control.test_seam_detected",
    "library.c_only",
    "control.library_python",
    "library.names",
    "control.symbol_collision",
    "package.licenses",
    "control.license_missing",
    "rights.consistent",
    "control.rights_phrase",
    "host.installed",
    "host.relocated",
    "control.host_consumer",
)
HOST_PROOF_LINES = (
    "HOST_PROOF step-video-audio:passed",
    "HOST_PROOF packed-input:passed",
    "HOST_PROOF keypad-or-hazard:observed",
    "HOST_PROOF save-restore:passed",
    "HOST_PROOF refused-mode:passed",
)
# Each control changes one thing the host does. It names how many proof lines the
# host prints before it fails and the reason, which is its whole diagnostic.
HOST_CONTROLS = (
    ("diagnostic-route", 0, "boot: firmware and cartridge did not both run"),
    ("short-step", 0, "step: no video frame was ready"),
    ("long-step", 0, "audio: block does not end at the field boundary"),
    ("stale-frame", 0, "step: frame is not this step's field"),
    ("swap-channels", 0, "video: RGB probe mismatch"),
    ("short-audio-buffer", 0, "audio: block refused at field 32 (status 16)"),
    ("lost-audio-block", 0, "audio: block does not follow the previous one"),
    ("no-start", 0, "audio: PCM does not match the period-52 tone"),
    ("raw-shift", 1, "input: guest bytes mismatch"),
    ("keep-opposites", 1, "input: core refused controller state"),
    ("wrap-unused-code", 1, "input: an unused keypad code reached the guest"),
    ("read-reserved-bits", 1, "input: a reserved bit reached the guest"),
    ("compose-by-value", 2, "hazard: OR-ed keypad codes did not read as key 5"),
    ("skip-restore", 3, "restore: replayed video differs"),
    ("skip-restore-quiet", 3, "restore: replayed audio differs"),
    ("skip-new-session-restore", 3, "restore: new session video differs"),
    ("skip-new-session-restore-quiet", 3, "restore: new session audio differs"),
    ("blank-on-refusal", 4, "refused: presented frame is not the last good frame"),
    ("stop-on-refusal", 4, "refused: session did not continue"),
    ("latch-on-refusal", 4, "refused: returned frame was not presented"),
    ("mute-on-refusal", 4, "refused: audio did not continue"),
    ("drop-input-on-refusal", 4, "refused: input did not continue"),
)
REQUIRED_CTEST_NAMES = (
    "installed.tracer",
    "api.contract",
    "boot.contract",
    "game.contract",
    "bus.contract",
    "harness.contract",
    "vdp.contract",
    "input.contract",
    "psg.contract",
    "replay.contract",
    "state.contract", "state.fuzz",
    "vdp.work",
    "vdp.work_naive",
    "cartridge.contract",
    "bios.contract",
    "bios.small_stack",
    "probe.contract",
)
# Installed below the data directory; each path mirrors its place in the source tree
# relative to the notices file, so the relative links resolve.
LICENSE_DIR = "licenses/colecoloco"
LICENSE_FILES = {
    "LICENSE": "LICENSE",
    "NOTICE": "NOTICE",
    "THIRD-PARTY-NOTICES.md": "THIRD-PARTY-NOTICES.md",
    "third_party/NOTICE.z80": "third_party/NOTICE.z80",
}
LICENSE_REASON = "license: installed notices incomplete"
# Wording from before the Apache-2.0 decision. It must not reach a host again.
RIGHTS_PATHS = (
    "README.md", "NOTICE", "THIRD-PARTY-NOTICES.md", "docs", "fixtures", "include", "src",
    "cmake", "tools/colecoloco_probe.c", "tests/consumer", "tests/host_consumer",
)
STALE_RIGHTS_PHRASES = (
    "local-use only", "local-use status", "local use only", "local-use work",
    "local-use rights", "local-use images", "local-use guests", "local qualification only",
    "marked for local use", "no project distribution license",
    "has not selected a project distribution license", "no license to redistribute",
    "no license for distributing",
)
EMBED_SOURCE_DIRS = ("cmake", "include", "src", "third_party", "fixtures", "tests", "tools", "docs")
EMBED_OPTIONAL_FILES = ("LICENSE", "NOTICE", "THIRD-PARTY-NOTICES.md")
EMBED_LIBRARY_DIRS = ("cmake", "include", "src", "third_party")
EMBED_NO_PYTHON = "-DCMAKE_DISABLE_FIND_PACKAGE_Python3=ON"
EMBED_DIAGNOSTICS_LINE = "set(COLECOLOCO_DIAGNOSTICS OFF)"
EMBED_PYTHON_REASON = "find_package for module Python3 called with REQUIRED"
EMBED_NOTICE_LINE = '"${CMAKE_CURRENT_SOURCE_DIR}/NOTICE"'
EMBED_GUARD_LINE = "set(COLECOLOCO_TOP_LEVEL ${PROJECT_IS_TOP_LEVEL})"
EMBED_INVENTORY_REASON = "embed: parent test inventory is not parent-only"
TEST_SEAM_SYMBOLS = ("cv_test_seams_marker", "cv_vdp_work_total")
LIBRARY_FILE_NAME = "colecoloco.lib" if os.name == "nt" else "libcolecoloco.a"
TESTING_LIBRARY_FILE_NAME = ("colecoloco_testing.lib" if os.name == "nt"
                             else "libcolecoloco_testing.a")
SANITIZER_IDS = ("sanitizer.asan", "sanitizer.ubsan")
SANITIZER_CTEST_NAMES = (
    "api.contract", "boot.contract", "game.contract", "bus.contract", "vdp.contract", "input.contract",
    "psg.contract", "replay.contract", "state.contract", "state.fuzz", "vdp.work", "cartridge.contract",
    "bios.contract",
)
EVIDENCE_RE = re.compile(
    r"(?:\s*\d+:\s*)?EVIDENCE ([a-z0-9_.-]+):(passed|failed|skipped|unsupported)(?:\s+(.*))?$")
UBSAN_DIAGNOSTIC_RE = re.compile(r"runtime error:|UndefinedBehaviorSanitizer:", re.IGNORECASE)
CARTRIDGE_RESULT_RE = re.compile(
    r"^CARTRIDGE_RESULT sizes=(\d+) admitted=(\d+(?:,\d+)*) refused=(\d+) "
    r"capability_bits=(\d+(?:,\d+)*)$",
    re.MULTILINE)
VIDEO_MODES_RESULT_RE = re.compile(
    r"^VIDEO_MODES_RESULT sprite_status_first=(\d+) sprite_status_second=(\d+) "
    r"sprite_row=(\d+) graphics_ii_rows=(\d+)$",
    re.MULTILINE)
VIDEO_MODES_PROOF = "VIDEO_MODES_PROOF sprite-status-and-graphics-ii:passed"


class CheckFailure(RuntimeError):
    pass


def sha256(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def load_json(path: Path) -> dict:
    try:
        return json.loads(path.read_text(encoding="utf-8"))
    except (OSError, json.JSONDecodeError) as error:
        raise CheckFailure(f"could not read valid JSON from {path.name}: {error}") from error


def validate_inventory_contract(inventory: dict) -> None:
    """Keep the planned inventory independent from observed test output."""
    if not isinstance(inventory, dict):
        raise CheckFailure("test inventory must be a JSON object")
    if inventory.get("required_ids") != list(REQUIRED_EVIDENCE_IDS):
        raise CheckFailure("required evidence IDs do not match the current closed inventory")
    if inventory.get("required_ctest") != list(REQUIRED_CTEST_NAMES):
        raise CheckFailure("required CTest names do not match the current closed inventory")
    if inventory.get("boot_result_groups") != list(BOOT_RESULT_NAMES):
        raise CheckFailure("boot result groups do not match the current closed inventory")
    if inventory.get("boot_tick_cases") != list(BOOT_TICK_CASES):
        raise CheckFailure("boot tick cases do not match the current closed inventory")
    if inventory.get("game_result_groups") != list(GAME_RESULT_NAMES):
        raise CheckFailure("game result groups do not match the current closed inventory")
    expected_game_scenarios = [
        {"name": name, "script": script, "epochs": len(script)}
        for name, script in GAME_SCENARIO_CONTRACTS
    ]
    if inventory.get("game_scenarios") != expected_game_scenarios:
        raise CheckFailure("game scenarios do not match the current frozen inventory")
    if inventory.get("game_replay_scenarios") != list(GAME_REPLAY_SCENARIO_NAMES):
        raise CheckFailure("game replay scenarios do not match the current frozen inventory")
    if inventory.get("game_replay_schedules") != list(GAME_REPLAY_SCHEDULE_NAMES):
        raise CheckFailure("game replay schedules do not match the current exact inventory")
    if inventory.get("game_control_cases") != list(GAME_CONTROL_NAMES):
        raise CheckFailure("game controls do not match the current exact inventory")
    if inventory.get("package_integrity_cases") != list(PACKAGE_INTEGRITY_CASES):
        raise CheckFailure("package-integrity subcases do not match the closed twelve-case contract")
    if inventory.get("package_archive_control_cases") != list(PACKAGE_ARCHIVE_CONTROL_NAMES):
        raise CheckFailure("package archive controls do not match the closed six-case contract")
    if inventory.get("benchmark_subcases") != list(BENCHMARK_CHECK_NAMES):
        raise CheckFailure("benchmark subcases do not match the closed ten-case contract")
    if inventory.get("host_control_cases") != [name for name, _, _ in HOST_CONTROLS]:
        raise CheckFailure("host controls do not match the current exact inventory")


def validate_ctest_names(actual: list[str], required: list[str] | tuple[str, ...]) -> None:
    if not actual:
        raise CheckFailure("CTest inventory is empty")
    if actual != list(required):
        raise CheckFailure(f"CTest inventory mismatch: expected {list(required)}, got {actual}")


def validate_evidence_records(records: list[dict], required: list[str] | tuple[str, ...]) -> None:
    if not isinstance(records, list) or any(
        not isinstance(record, dict) or not isinstance(record.get("id"), str) or
        not isinstance(record.get("status"), str) for record in records
    ):
        raise CheckFailure("evidence contains a malformed record")
    ids = [record.get("id") for record in records]
    duplicates = sorted({item for item in ids if ids.count(item) > 1})
    if duplicates:
        raise CheckFailure(f"evidence contains duplicate IDs: {duplicates}")
    missing = sorted(set(required) - set(ids))
    unexpected = sorted(set(ids) - set(required))
    if missing or unexpected:
        raise CheckFailure(f"evidence inventory mismatch: missing {missing}, unexpected {unexpected}")
    unsuccessful = [record.get("id") for record in records if record.get("status") != "passed"]
    if unsuccessful:
        raise CheckFailure(f"required evidence is missing, skipped, unsupported or failed: {unsuccessful}")


def parse_evidence_records(output: str) -> list[dict]:
    records = []
    for line in output.splitlines():
        match = EVIDENCE_RE.fullmatch(line)
        if match is not None:
            record = {"id": match.group(1), "status": match.group(2)}
            reason = match.group(3)
            if reason:
                record["reason"] = reason
            records.append(record)
    return records


def capture_process(command: list[str], *, cwd: Path, timeout: float = 60,
                    env: dict[str, str] | None = None,
                    output_limit: int | None = None
                    ) -> subprocess.CompletedProcess[str]:
    """Capture a child process with a combined stdout/stderr memory limit."""
    if output_limit is None:
        output_limit = MAX_SUBPROCESS_OUTPUT_BYTES
    if output_limit < 0:
        raise ValueError("subprocess output limit must be nonnegative")
    if os.name != "posix":
        raise CheckFailure(
            "subprocess capture requires POSIX process-group supervision; "
            "canonical checks are unsupported on this host")
    try:
        process = subprocess.Popen(
            command, cwd=cwd, env=env, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
            start_new_session=(os.name == "posix"),
        )
    except OSError as error:
        raise CheckFailure(f"command could not launch: {' '.join(command)}: {error}") from error

    captured = {"stdout": [], "stderr": []}
    captured_bytes = 0
    capture_lock = threading.Lock()
    output_limit_hit = threading.Event()
    capture_failed = threading.Event()
    readers_done = [threading.Event(), threading.Event()]
    reader_errors: list[OSError] = []

    def drain(stream, key: str, done: threading.Event) -> None:
        nonlocal captured_bytes
        try:
            while True:
                chunk = stream.read(65536)
                if not chunk:
                    break
                with capture_lock:
                    remaining = output_limit - captured_bytes
                    if len(chunk) > remaining:
                        output_limit_hit.set()
                    else:
                        captured[key].append(chunk)
                        captured_bytes += len(chunk)
        except OSError as error:
            with capture_lock:
                reader_errors.append(error)
            capture_failed.set()
        finally:
            done.set()

    readers = [
        threading.Thread(target=drain, args=(process.stdout, "stdout", readers_done[0]), daemon=True),
        threading.Thread(target=drain, args=(process.stderr, "stderr", readers_done[1]), daemon=True),
    ]
    for reader in readers:
        reader.start()

    deadline = time.monotonic() + timeout
    timed_out = False
    while True:
        if output_limit_hit.is_set() or capture_failed.is_set():
            break
        if process.poll() is not None and all(done.is_set() for done in readers_done):
            break
        remaining = deadline - time.monotonic()
        if remaining <= 0:
            timed_out = True
            break
        output_limit_hit.wait(min(0.01, remaining))

    if output_limit_hit.is_set() or capture_failed.is_set() or timed_out:
        try:
            if os.name == "posix":
                os.killpg(process.pid, signal.SIGTERM)
            elif process.poll() is None:
                process.terminate()
        except ProcessLookupError:
            pass
        except OSError as error:
            with capture_lock:
                reader_errors.append(error)
            capture_failed.set()
        try:
            process.wait(timeout=0.25)
        except subprocess.TimeoutExpired:
            pass
        try:
            if os.name == "posix":
                os.killpg(process.pid, signal.SIGKILL)
            elif process.poll() is None:
                process.kill()
        except ProcessLookupError:
            pass
        except OSError as error:
            with capture_lock:
                reader_errors.append(error)
            capture_failed.set()
        try:
            process.wait()
        except OSError as error:
            with capture_lock:
                reader_errors.append(error)
            capture_failed.set()

    for reader in readers:
        reader.join(timeout=1)
    if any(reader.is_alive() for reader in readers):
        for stream in (process.stdout, process.stderr):
            if stream is not None:
                stream.close()
        for reader in readers:
            reader.join(timeout=1)

    stdout = b"".join(captured["stdout"]).decode("utf-8", errors="replace")
    stderr = b"".join(captured["stderr"]).decode("utf-8", errors="replace")
    command_text = " ".join(command)
    if output_limit_hit.is_set():
        raise CheckFailure(
            f"command exceeded combined stdout/stderr output bound of {output_limit} bytes: "
            f"{command_text}")
    if timed_out:
        raise CheckFailure(f"command timed out after {timeout}s: {command_text}")
    if capture_failed.is_set() or reader_errors or any(reader.is_alive() for reader in readers):
        detail = str(reader_errors[0]) if reader_errors else "pipe reader did not stop"
        raise CheckFailure(f"subprocess harness failed collecting output for {command_text}: {detail}")
    return subprocess.CompletedProcess(command, process.returncode, stdout, stderr)


def run(command: list[str], *, cwd: Path, timeout: float = 60,
        env: dict[str, str] | None = None) -> subprocess.CompletedProcess[str]:
    result = capture_process(command, cwd=cwd, timeout=timeout, env=env)
    if result.returncode != 0:
        details = (result.stdout + result.stderr).strip()
        raise CheckFailure(f"command exited {result.returncode}: {' '.join(command)}\n{details}")
    return result


def _is_symlink_path(path: Path) -> bool:
    """Reject a requested path that is itself a symlink without rejecting system path aliases."""
    return Path(os.path.abspath(path)).is_symlink()


def guard_build_output(build_dir: Path, output_path: Path, label: str) -> Path:
    """Require a checker output path to stay inside the validated build tree without symlinks."""
    build_root = build_dir.resolve()
    requested = Path(output_path)
    if requested.is_absolute():
        lexical = Path(os.path.abspath(requested))
        if _is_symlink_path(requested):
            raise CheckFailure(f"{label} output is a symlink")
        if lexical.is_relative_to(build_root):
            relative = lexical.relative_to(build_root)
        else:
            resolved = requested.resolve()
            if not resolved.is_relative_to(build_root):
                raise CheckFailure(f"{label} output escapes the validated build directory")
            relative = resolved.relative_to(build_root)
    else:
        relative = requested
    if any(part == ".." for part in relative.parts):
        raise CheckFailure(f"{label} output escapes the validated build directory")

    candidate = build_root
    for part in relative.parts:
        if part in ("", "."):
            continue
        candidate = candidate / part
        if candidate.is_symlink():
            raise CheckFailure(f"{label} output path contains a symlink")
    resolved_candidate = candidate.resolve()
    if resolved_candidate == build_root or not resolved_candidate.is_relative_to(build_root):
        raise CheckFailure(f"{label} output escapes the validated build directory")
    return candidate


def read_cmake_cache(build_dir: Path) -> dict[str, str]:
    cache = build_dir / "CMakeCache.txt"
    if not cache.is_file():
        raise CheckFailure("build directory is not an existing CMake build tree")
    values: dict[str, str] = {}
    for line in cache.read_text(encoding="utf-8", errors="replace").splitlines():
        if line.startswith("//") or line.startswith("#") or ":" not in line or "=" not in line:
            continue
        key, assignment = line.split(":", 1)
        _, value = assignment.split("=", 1)
        values[key] = value
    return values


def validate_build_dir(build_dir: Path) -> Path:
    """Require a dedicated build path, and verify existing trees belong to this source."""
    if _is_symlink_path(build_dir):
        raise CheckFailure("build directory is a symlink")
    resolved = build_dir.resolve()
    root = ROOT.resolve()
    if resolved == root or root.is_relative_to(resolved):
        raise CheckFailure("build directory must not be the source tree or one of its ancestors")
    if resolved.is_relative_to(root) and not resolved.is_relative_to(root / "build"):
        raise CheckFailure("build directory inside the source tree must be under build/")
    if resolved.exists():
        if not resolved.is_dir():
            raise CheckFailure("build path exists but is not a directory")
        cache = read_cmake_cache(resolved)
        home = cache.get("CMAKE_HOME_DIRECTORY")
        if not home or Path(home).resolve() != root:
            raise CheckFailure("existing build directory is not owned by this source tree")
    return resolved


def validate_legacy_install_prefix(build_dir: Path, install_prefix: Path | None) -> None:
    """Reject unsafe legacy prefix arguments; installs use a fresh private staging directory."""
    if install_prefix is None:
        return
    if _is_symlink_path(install_prefix):
        raise CheckFailure("installed tracer prefix is a symlink")
    prefix = install_prefix.resolve()
    if prefix == build_dir or not prefix.is_relative_to(build_dir):
        raise CheckFailure("installed tracer prefix must be a new child of its validated build directory")
    if prefix.exists():
        raise CheckFailure("installed tracer refuses an existing caller-owned prefix")


def relative_install_dir(value: str | None, name: str, staging_prefix: Path) -> Path:
    if not value:
        raise CheckFailure(f"configured {name} is missing from the CMake cache")
    relative = Path(value)
    windows_path = PureWindowsPath(value)
    if (relative.is_absolute() or windows_path.is_absolute() or windows_path.drive or
            any(part == ".." for part in relative.parts) or
            any(part == ".." for part in windows_path.parts)):
        raise CheckFailure(f"configured {name} must stay inside the install staging prefix")
    resolved = (staging_prefix / relative).resolve()
    if not resolved.is_relative_to(staging_prefix.resolve()):
        raise CheckFailure(f"configured {name} escapes the install staging prefix")
    candidate = staging_prefix
    for part in relative.parts:
        if part in ("", "."):
            continue
        candidate = candidate / part
        if candidate.is_symlink():
            raise CheckFailure(f"configured {name} contains a symlink path component")
    return relative


def verify_cpu_source() -> str:
    manifest = load_json(ROOT / "third_party/manifest.json")
    source = ROOT / manifest["vendored_path"]
    source_hash = sha256(source.read_bytes())
    if manifest.get("source_commit") != "7ef8776f637a6424ac615da64de6b968b06de791":
        raise CheckFailure("vendored CPU commit does not match the reviewed pin")
    if manifest.get("sha256") != EXPECTED_CPU_SHA256 or source_hash != EXPECTED_CPU_SHA256:
        raise CheckFailure("vendored CPU source digest does not match the reviewed pin")
    text = source.read_text(encoding="utf-8")
    if "zlib/libpng license" not in text or "Copyright (c) 2021 Andre Weissflog" not in text:
        raise CheckFailure("vendored CPU source is missing its upstream license notice")
    if manifest.get("review", {}).get("altered") is not False:
        raise CheckFailure("vendored CPU source is not declared unchanged")
    return source_hash


def require_checked_in_shim(generated_include: bytes) -> None:
    """The library compiles the checked-in shim, so it must be the emitter's output."""
    if (ROOT / "src/shim.inc").read_bytes() != generated_include:
        raise CheckFailure(
            "checked-in src/shim.inc differs from fixtures/emit.py output; regenerate with: "
            "python3 fixtures/emit.py --out-dir <scratch-dir> --include src/shim.inc")


def generate_and_verify_fixtures(build_dir: Path) -> dict:
    expected = load_json(ROOT / "fixtures/manifest.json")
    artifact_names = expected.get("generated")
    if not isinstance(artifact_names, dict) or any(
        not isinstance(name, str) or Path(name).name != name or name in (".", "..")
        for name in artifact_names
    ):
        raise CheckFailure("fixture manifest contains an unsafe generated artifact path")

    guard_build_output(build_dir, Path("generated"), "generated fixture")
    generated_dir = guard_build_output(build_dir, Path("generated/fixtures"), "generated fixture")
    include_path = guard_build_output(build_dir, Path("generated/shim.inc"), "generated shim include")
    for name in (*artifact_names.keys(), "manifest.generated.json"):
        guard_build_output(build_dir, Path("generated/fixtures") / name, "generated fixture")
    generated_dir.mkdir(parents=True, exist_ok=True)
    run([sys.executable, str(ROOT / "fixtures/emit.py"), "--out-dir", str(generated_dir),
         "--include", str(include_path)], cwd=ROOT)
    require_checked_in_shim(include_path.read_bytes())

    generated = load_json(generated_dir / "manifest.generated.json")
    emitter = ROOT / "fixtures/emit.py"
    emitter_hash = sha256(emitter.read_bytes())
    if expected["source"]["sha256"] != emitter_hash or generated["source_sha256"] != emitter_hash:
        raise CheckFailure("fixture emitter source digest does not match its manifest")
    if generated["invocation"] != expected["emitter"]["invocation"]:
        raise CheckFailure("fixture generation invocation differs from the recorded recipe")
    relay_sources = expected.get("signal_relay", {}).get("expectation_sources")
    if relay_sources != {
        path: sha256((ROOT / path).read_bytes())
        for path in ("docs/signal-relay.md", "tests/consumer/relay.c")
    }:
        raise CheckFailure("Signal Relay oracle provenance differs from its admitted sources")
    expected_av_evidence = expected.get("av_oracle", {}).get("test_evidence")
    if not isinstance(expected_av_evidence, dict) or generated.get("av_test_evidence") != expected_av_evidence:
        raise CheckFailure("generated A/V probe or replay ancestry differs from the fixture manifest")
    expected_boot_oracle = expected.get("boot_oracle")
    if not isinstance(expected_boot_oracle, dict) or generated.get("boot_oracle") != expected_boot_oracle:
        raise CheckFailure("generated firmware boot oracle differs from the checked fixture manifest")
    expected_probe_static = expected.get("probe_static_oracle")
    if (not isinstance(expected_probe_static, dict) or
            generated.get("probe_static_oracle") != expected_probe_static):
        raise CheckFailure("generated static probe oracle differs from the checked fixture manifest")
    expected_probe_responsive = expected.get("probe_responsive_oracle")
    if (not isinstance(expected_probe_responsive, dict) or
            generated.get("probe_responsive_oracle") != expected_probe_responsive):
        raise CheckFailure("generated responsive probe oracle differs from the checked fixture manifest")
    expected_probe_animated = expected.get("probe_animated_oracle")
    if (not isinstance(expected_probe_animated, dict) or
            generated.get("probe_animated_oracle") != expected_probe_animated):
        raise CheckFailure("generated animated probe oracle differs from the checked fixture manifest")
    expected_game_oracle = expected.get("game_oracle")
    if (not isinstance(expected_game_oracle, dict) or
            expected_game_oracle.get("scenario_names") != list(GAME_SCENARIO_NAMES) or
            expected_game_oracle.get("scenario_scripts") != [
                {"name": name, "script": script, "epochs": len(script)}
                for name, script in GAME_SCENARIO_CONTRACTS
            ] or
            expected_game_oracle.get("result_groups") != list(GAME_RESULT_NAMES) or
            expected_game_oracle.get("replay_scenario_names") != list(GAME_REPLAY_SCENARIO_NAMES) or
            expected_game_oracle.get("replay_schedules") != list(GAME_REPLAY_SCHEDULE_NAMES) or
            expected_game_oracle.get("counter_rollover") != {
                "fixture": "gem-grid-counter-wrap.bin",
                "initial_poll_count": "fffc",
                "field2_poll_count": "fffe",
                "transition": ["ffff", "0000"],
                "observed_at_fields": [3, 4],
                "title_settle_fields": 4,
                "seed_recipe": (
                    "emit_gem_grid_fixture(0xFFFC); two source-audited startup polls advance "
                    "to FFFE before the fixed third/fourth field observations; all normal "
                    "guest increment code remains shared with gem-grid.bin"
                ),
            } or
            generated.get("game_oracle") != expected_game_oracle):
        raise CheckFailure("generated game oracle differs from the checked fixture manifest")
    game_source = expected_game_oracle.get("consumer_source")
    if (not isinstance(game_source, dict) or
            game_source.get("path") != "tests/consumer/game.c" or
            not isinstance(game_source.get("sha256"), str) or
            sha256((ROOT / "tests/consumer/game.c").read_bytes()) != game_source["sha256"]):
        raise CheckFailure("game consumer source identity does not match its recorded oracle ancestry")
    boot_source = expected_boot_oracle.get("consumer_source")
    if (not isinstance(boot_source, dict) or
            boot_source.get("path") != "tests/consumer/boot.c" or
            not isinstance(boot_source.get("sha256"), str) or
            sha256((ROOT / "tests/consumer/boot.c").read_bytes()) != boot_source["sha256"]):
        raise CheckFailure("boot consumer source identity does not match its recorded oracle ancestry")
    consumer_source = expected_av_evidence.get("consumer_source")
    if (not isinstance(consumer_source, dict) or
            consumer_source.get("path") != "tests/consumer/av.c" or
            not isinstance(consumer_source.get("sha256"), str) or
            sha256((ROOT / "tests/consumer/av.c").read_bytes()) != consumer_source["sha256"]):
        raise CheckFailure("A/V consumer source identity does not match its recorded oracle ancestry")
    probe_consumer = expected.get("probe_fixture_consumer")
    if (not isinstance(probe_consumer, dict) or
            probe_consumer.get("path") != "tests/consumer/probe_fixtures.c" or
            not isinstance(probe_consumer.get("sha256"), str) or
            sha256((ROOT / "tests/consumer/probe_fixtures.c").read_bytes()) !=
            probe_consumer["sha256"]):
        raise CheckFailure(
            "probe fixture consumer source identity does not match its recorded oracle ancestry")
    for name, record in expected["generated"].items():
        artifact = generated["artifacts"].get(name)
        path = generated_dir / name
        if artifact is None or not path.is_file():
            raise CheckFailure(f"fixture artifact missing: {name}")
        actual_digest = sha256(path.read_bytes())
        if artifact["sha256"] != record["sha256"] or actual_digest != record["sha256"]:
            raise CheckFailure(f"fixture digest mismatch: {name}")
        if artifact["size"] != record["size"] or path.stat().st_size != record["size"]:
            raise CheckFailure(f"fixture size mismatch: {name}")
    shim = (generated_dir / "shim.bin").read_bytes()
    if shim[:3] != bytes((0xC3, 0x00, 0x80)) or shim[0x66:0x69] != bytes((0xC3, 0x00, 0x60)):
        raise CheckFailure("synthetic shim reset or NMI vector does not match the route")
    if any(shim[index] != 0 for index in range(len(shim)) if index not in (0, 1, 2, 0x66, 0x67, 0x68)):
        raise CheckFailure("synthetic shim contains bytes outside its two original vectors")
    return generated


def verify_vdp_oracle_manifest() -> None:
    """Regenerate each independent VDP oracle manifest and require exact bytes."""
    oracle = ROOT / "tools/vdp_oracle.py"
    manifests = (
        ROOT / "tests/fixtures/vdp-oracle-v1.json",
        ROOT / "tests/fixtures/sprite-oracle-v1.json",
        ROOT / "tests/fixtures/sprite-stress-v1.json",
        ROOT / "tests/fixtures/graphics-ii-oracle-v1.json",
    )
    if not oracle.is_file():
        raise CheckFailure("VDP oracle is missing")
    for manifest in manifests:
        if not manifest.is_file():
            raise CheckFailure(f"VDP oracle frozen manifest is missing: {manifest.name}")
        result = capture_process(
            [sys.executable, str(oracle), "--check", str(manifest)],
            cwd=ROOT, timeout=60, output_limit=MAX_METADATA_BYTES)
        combined = (result.stdout + result.stderr).strip()
        if result.returncode != 0:
            raise CheckFailure(
                f"VDP oracle manifest check failed for {manifest.name}: {combined}")


def assert_no_source_build_leak(prefix: Path, build_dir: Path) -> None:
    forbidden = (str(ROOT.resolve()), str(build_dir.resolve()))
    cmake_files = list(prefix.rglob("*.cmake"))
    if not cmake_files:
        raise CheckFailure("installed package contains no CMake interface files")
    for path in cmake_files:
        content = path.read_text(encoding="utf-8", errors="replace")
        if any(value in content for value in forbidden):
            raise CheckFailure("installed CMake interface leaks a source or build path")


def verify_installed_public_surface(prefix: Path, include_dir: Path, lib_dir: Path) -> None:
    headers = sorted(prefix.rglob("*.h"))
    expected_header = prefix / include_dir / "colecoloco.h"
    if headers != [expected_header] or not expected_header.is_file():
        header_names = [path.relative_to(prefix).as_posix() for path in headers]
        raise CheckFailure(f"installed header inventory is not the single native API: {header_names}")
    public_header = expected_header.read_text(encoding="utf-8", errors="replace")
    private_tokens = ("z80_t", "Z80_", "cv_test_", "COLECO_ENABLE_TEST_SEAMS", "test_bus_trace")
    if any(token in public_header for token in private_tokens):
        raise CheckFailure("installed public header exposes upstream CPU state or private test seams")
    configs = sorted(prefix.rglob("ColecoLocoConfig.cmake"))
    expected_config = prefix / lib_dir / "cmake/ColecoLoco/ColecoLocoConfig.cmake"
    if configs != [expected_config] or not expected_config.is_file():
        raise CheckFailure("installed package config is missing from its configured GNUInstallDirs path")
    for path in prefix.rglob("*.cmake"):
        text = path.read_text(encoding="utf-8", errors="replace")
        if any(token in text for token in ("COLECO_ENABLE_TEST_SEAMS", "test_bus_trace", "test_input_pins")):
            raise CheckFailure("installed CMake target exports a private test seam")


def discover_diagnostic_dir(prefix: Path, work: Path, label: str) -> Path:
    """Resolve diagnostic data through the installed CMake package, inside its prefix."""
    probe_source = work / "data-discovery-source"
    probe_build = work / "data-discovery-build"
    probe_source.mkdir(parents=True, exist_ok=True)
    (probe_source / "CMakeLists.txt").write_text(
        "cmake_minimum_required(VERSION 3.21)\n"
        "project(ColecoLocoDataProbe LANGUAGES C)\n"
        "find_package(ColecoLoco CONFIG REQUIRED)\n"
        "if(NOT DEFINED ColecoLoco_DIAGNOSTIC_DIR)\n"
        "  message(FATAL_ERROR \"package data directory is missing\")\n"
        "endif()\n"
        "foreach(name shim.bin cartridge.bin video.bin input.bin av.bin manifest.json)\n"
        "  if(NOT EXISTS \"${ColecoLoco_DIAGNOSTIC_DIR}/${name}\")\n"
        "    message(FATAL_ERROR \"package diagnostic data is incomplete: ${name}\")\n"
        "  endif()\n"
        "endforeach()\n"
        "message(STATUS \"COLECOLOCO_DIAGNOSTIC_DIR=${ColecoLoco_DIAGNOSTIC_DIR}\")\n",
        encoding="utf-8")
    package_configs = sorted(prefix.rglob("ColecoLocoConfig.cmake"))
    if len(package_configs) != 1:
        raise CheckFailure(f"installed package config missing for {label} data discovery")
    try:
        result = capture_process(
            ["cmake", "-S", str(probe_source), "-B", str(probe_build),
             f"-DColecoLoco_DIR={package_configs[0].parent}",
             f"-DCMAKE_PREFIX_PATH={prefix}",
             "-DCMAKE_FIND_USE_PACKAGE_REGISTRY=FALSE",
             "-DCMAKE_FIND_USE_SYSTEM_PACKAGE_REGISTRY=FALSE",
             "-DCMAKE_FIND_USE_CMAKE_ENVIRONMENT_PATH=FALSE"],
            cwd=work, timeout=30, output_limit=MAX_METADATA_BYTES)
    except CheckFailure as error:
        raise CheckFailure(f"installed data discovery command failed for {label}: {error}") from error
    output = result.stdout + result.stderr
    if result.returncode != 0:
        raise CheckFailure(f"installed data discovery failed for {label}: {output.strip()}")
    matches = re.findall(r"^-- COLECOLOCO_DIAGNOSTIC_DIR=(.+)$", result.stdout, re.MULTILINE)
    if len(matches) != 1:
        raise CheckFailure(f"installed data discovery returned malformed output for {label}")
    reported = Path(matches[0])
    if not reported.is_absolute():
        reported = prefix / reported
    lexical = Path(os.path.abspath(reported))
    if lexical != prefix.resolve() and not lexical.is_relative_to(prefix.resolve()):
        raise CheckFailure(f"installed diagnostic data escapes the {label} package prefix")
    candidate = prefix.resolve()
    for part in lexical.relative_to(prefix.resolve()).parts:
        candidate = candidate / part
        if candidate.is_symlink():
            raise CheckFailure(f"installed {label} diagnostic data path contains a symlink")
    data_dir = lexical.resolve()
    if not data_dir.is_relative_to(prefix.resolve()):
        raise CheckFailure(f"installed diagnostic data escapes the {label} package prefix")
    return data_dir


def _bounded_bytes(path: Path, label: str, limit: int = MAX_METADATA_BYTES) -> bytes:
    try:
        size = path.stat().st_size
    except OSError as error:
        raise CheckFailure(f"could not stat installed {label}: {error}") from error
    if size > limit:
        raise CheckFailure(f"installed {label} exceeds its {limit}-byte bound")
    try:
        data = path.read_bytes()
    except OSError as error:
        raise CheckFailure(f"could not read installed {label}: {error}") from error
    if len(data) != size:
        raise CheckFailure(f"installed {label} changed while being read")
    return data


def _load_bounded_json(path: Path, label: str) -> dict:
    try:
        value = json.loads(_bounded_bytes(path, label), object_pairs_hook=_unique_json_object)
    except (ValueError, UnicodeDecodeError) as error:
        raise CheckFailure(f"installed or generated {label} is malformed JSON") from error
    if not isinstance(value, dict):
        raise CheckFailure(f"installed or generated {label} must be a JSON object")
    return value


def _unique_json_object(pairs: list[tuple[str, object]]) -> dict:
    """Reject duplicate keys instead of silently retaining the final value."""
    result = {}
    for key, value in pairs:
        if key in result:
            raise ValueError(f"duplicate JSON object key: {key}")
        result[key] = value
    return result


def _walk_regular_payload(root: Path) -> tuple[set[str], set[str], int]:
    files: set[str] = set()
    directories: set[str] = set()
    total = 0
    for current, dirnames, filenames in os.walk(root, followlinks=False):
        current_path = Path(current)
        for name in list(dirnames):
            path = current_path / name
            if path.is_symlink() or not path.is_dir():
                raise CheckFailure(f"installed diagnostic contains a symlink or special directory: {name}")
            directories.add(path.relative_to(root).as_posix())
        for name in filenames:
            path = current_path / name
            relative = path.relative_to(root).as_posix()
            if path.is_symlink() or not path.is_file():
                raise CheckFailure(f"installed diagnostic contains a symlink or special file: {relative}")
            files.add(relative)
            total += path.stat().st_size
            if total > MAX_DIAGNOSTIC_BYTES:
                raise CheckFailure("installed diagnostic exceeds the 16 MiB aggregate data bound")
    return files, directories, total


def verify_installed_source_copy(data_dir: Path, installed_name: str,
                                source_path: Path) -> str:
    """Require one installed source document to match its checked repository bytes."""
    installed = _bounded_bytes(data_dir / installed_name, installed_name)
    source = source_path.read_bytes()
    if installed != source:
        raise CheckFailure(f"installed source recipe differs from its admitted source: {installed_name}")
    return sha256(installed)


def verify_installed_game_rules(data_dir: Path, checked_manifest: dict) -> None:
    """Admit installed Gem Grid rules against their checked source and digest."""
    rules = checked_manifest.get("game_oracle", {}).get("rules", {})
    source = ROOT / "docs/gem-grid.md"
    if (not isinstance(rules, dict) or rules.get("path") != "docs/gem-grid.md" or
            rules.get("sha256") != sha256(source.read_bytes())):
        raise CheckFailure("checked Gem Grid rules digest differs from the admitted repository document")
    if verify_installed_source_copy(data_dir, "docs/gem-grid.md", source) != rules["sha256"]:
        raise CheckFailure("installed Gem Grid rules digest differs from checked game oracle provenance")


DOC_FIXTURE_HASH_ROW_RE = re.compile(
    r"^\|\s*`([^`]+)`\s*\|\s*([^|]+?)\s*\|\s*`([0-9a-f]{64})`\s*\|\s*$")


def verify_version_sources(root: Path) -> None:
    """Require the public header, the CMake project and this checker to agree on one version."""
    header = _bounded_bytes(root / "include/colecoloco.h", "public header").decode("utf-8")
    cmake = _bounded_bytes(root / "CMakeLists.txt", "CMakeLists.txt").decode("utf-8")
    parts = [re.search(rf"^#define CV_VERSION_{name} ([0-9]+)$", header, re.MULTILINE)
             for name in ("MAJOR", "MINOR", "PATCH")]
    string = re.search(r'^#define CV_VERSION_STRING "([^"]*)"$', header, re.MULTILINE)
    project = re.search(r"^project\(ColecoLoco VERSION ([^ )]+) LANGUAGES C\)$",
                        cmake, re.MULTILINE)
    if (not all(parts) or string is None or project is None or
            {".".join(part.group(1) for part in parts), string.group(1),
             project.group(1)} != {SOFTWARE_VERSION}):
        raise CheckFailure("version: header, CMake project and checker disagree")


INSTALLED_STALE_CLAIMS = (
    "Multicolor, which remain refused",
    "Text (R1 bit 4), Multicolor (R1 bit 3), external video",
    "Supported output is Graphics I or Graphics II.",
    "Qualified video is Graphics I or Graphics II with",
    "with the Text mode and Text reason",
    "sprites unsupported", "sprites are not supported",
    "physical controls, sprites, other VDP modes",
    "pure function of the schema", "adapter does not support MegaCart")

PUBLIC_STALE_CLAIMS = (
    "Text, Multicolor and external video are refused",
    "Text, Multicolor and external video refused",
    "Text and Multicolor are refused",
    "Text and Multicolor remain refused",
)
PUBLIC_TEXT_FILES = ("README.md", "CHANGELOG.md", "libretro/colecoloco_libretro.info",
                     "docs/libfuturo-onboarding.md")
PROBE_HOWTO_PHRASES = ("colecoloco_probe --dir", "never prints", "LC_ALL=C ls -A1",
                       "Result template", "exit code 3", "not a compatibility claim", "8192", "core_version", "behavior_revision", "preview tag",
                       "indexed pixel above 1", "MegaCart", "no-input control", "nonsilent", "responded", "--press-after", "first_changed",
                       "control_nonzero", "not a playability claim", "control_first", "control_total",
                       "`changed` counts the fields at or after the press point", "`trials` is the number of press lines",
                       "for a one-field run, which has no press point", "A cartridge is eligible when", "the last field drew visible pixels",
                       "the last field drew nothing visible", "`0.8.0-preview.2` or later", "stage=press", "not an audibility claim",
                       "A `baseline` line follows a found BIOS.", "with a built-in original one-byte cartridge that never starts, and no input",
                       "baseline frames=<n> drawn=<field|none> nonzero=<n> first_nonzero=<field|none>",
                       "A baseline the core refused is not trustworthy", "An eligible cartridge also gets one `window` line when the scan is not `--no-input`.",
                       "`handoff` is the first 1-based guest field where the cartridge's input-free picture or audio differs from the BIOS-only baseline",
                       "`status=after-handoff` means the press point is at or after the handoff field", "`window handoff=<field|none> press_after=<n|none> status=after-handoff|ended-before-handoff`",
                       "`cart_changed` counts the fields at or after", "Both are zero and `none` when `handoff` is `none`.",
                       "the default sets `press_after` to `handoff + 2` (0-based)", "the published `0.8.0-preview.2` probe does not print them")

VERIFICATION_DOC_PHRASES = ("noise start-up phase", "end of the last active line",
                            "hosted run of the check workflow passed",
                            "owner-local counts-only scan", "two 24 KiB cartridges",
                            "Nine of the twenty-one named probe mutations",
                            "the `0.8.0-preview.1` probe's adaptive default",
                            "with the probe and docs as they stood at that tag",
                            "the published probe does not print the baseline and window lines",
                            "stage=press", "sixteen hex digits", "probe.contract",
                            "non-token entry name such as `.DS_Store`",
                            "compatibility, playability or audibility claim")


def _probe_howto_forbidden() -> tuple:
    """Patterns built from fragments so this file carries none of the literals itself."""
    return (
        ("home-directory path", re.compile("/(?:Us" + "ers|ho" + "me)/[A-Za-z0-9._-]+")),
        ("temp-directory path", re.compile("/(?:pri" + "vate/t" + "mp|var/fol" + "ders)/")),
        ("windows user path", re.compile("[A-Za-z]:\\\\{1,2}Us" + "ers\\\\")),
        ("planning directory", re.compile("\\.pla" + "nning")),
        ("phase reference", re.compile("Pha" + "se\\s*[0-9]")),
    )


def verify_probe_howto(path: Path) -> None:
    """Require the owner how-to claims and reject personal-path or planning text in it."""
    text = _bounded_bytes(path, "owner probe how-to").decode("utf-8")
    normalized = " ".join(text.split())
    for phrase in PROBE_HOWTO_PHRASES:
        if phrase not in normalized:
            raise CheckFailure(f"probe how-to omits the required claim: {phrase}")
    for label, pattern in _probe_howto_forbidden():
        if pattern.search(normalized):
            raise CheckFailure(f"probe how-to contains forbidden text: {label}")


def _top_changelog_section(text: str) -> str:
    sections = re.split(r"^## ", text, flags=re.MULTILINE)
    return sections[1] if len(sections) > 1 else ""


def verify_public_text_tree(root: Path, require_all: bool = False) -> None:
    """Reject stale wording in the README, top CHANGELOG section, .info notes and onboarding guide."""
    for name in PUBLIC_TEXT_FILES:
        path = root / name
        if not path.is_file():
            if require_all:
                raise CheckFailure(f"public text is missing: {name}")
            continue
        text = _bounded_bytes(path, name).decode("utf-8")
        if name == "CHANGELOG.md":
            text = _top_changelog_section(text)
        normalized = " ".join(text.split())
        for stale in INSTALLED_STALE_CLAIMS + PUBLIC_STALE_CLAIMS:
            if stale in normalized:
                raise CheckFailure(f"public text {name} retains a stale claim: {stale}")


def verify_docs_claims(docs_dir: Path) -> None:
    """Reject stale or missing installed documentation claims and drifted fixture hashes."""
    docs = {}
    for name in ("supported-behavior.md", "native-api.md", "verification.md"):
        docs[name] = _bounded_bytes(docs_dir / name, f"docs/{name}").decode("utf-8")
    for name, text in docs.items():
        if SOFTWARE_VERSION not in text:
            raise CheckFailure(f"installed {name} does not state the {SOFTWARE_VERSION} version")
        # Only these sentences may still name an older version; every other mention is stale.
        remainder = " ".join(text.split())
        for historical in ("state saved by version 0.3.0 or 0.4.0",
                           "state saved by version 0.3.0, 0.4.0, 0.5.0 or 0.6.0",
                           "state saved by version 0.3.0, 0.4.0, 0.5.0, 0.6.0 or 0.7.0",
                           "pinned to exact 0.5.0",
                           "pinned to exact 0.6.0",
                           "pinned to exact 0.7.0",
                           "state saved by the published 0.7.0 core",
                           "v0.6.0-preview.1"):
            remainder = remainder.replace(historical, "")
        for superseded in ("0.1.0", "0.2.0", "0.3.0", "0.4.0", "0.5.0", "0.6.0", "0.7.0"):
            if superseded in remainder:
                raise CheckFailure(
                    f"installed {name} still states the superseded {superseded} version")
    supported = docs["supported-behavior.md"]
    for needle in ("1 to 32,768 bytes", "above a 4 KiB chip",
                   "CV_CAP_VIDEO_SPRITES", "CV_CAP_VIDEO_COLLISION_STATUS",
                   "CV_CAP_VIDEO_GRAPHICS_II", "CV_CAP_FLAT_CARTRIDGE_MULTI_SIZE",
                   "CV_CAP_VIDEO_TEXT", "CV_CAP_VIDEO_MULTICOLOR",
                   "cartridge_size_bytes", "$FF", "synthetic", "retail"):
        if needle not in supported:
            raise CheckFailure(
                f"installed supported-behavior.md omits the required claim: {needle}")
    for name, text in docs.items():
        # Line wrapping must not hide an old claim.
        normalized = " ".join(text.split())
        for stale in INSTALLED_STALE_CLAIMS:
            if stale in normalized:
                raise CheckFailure(
                    f"installed {name} retains a stale claim: {stale}")
    for doc_name, phrases in (
            ("supported-behavior.md", ("behavior revision 5",
                                       "behavior revision 4",
                                       "the first control-port write changes the low VRAM address byte immediately",
                                       "A register write sets the VRAM address",
                                       "model-derived")),
            ("native-api.md", ("Revision 3", "Revision 4", "a pending command")),
            ("verification.md", VERIFICATION_DOC_PHRASES)):
        normalized_doc = " ".join(docs[doc_name].split())
        for phrase in phrases:
            if phrase not in normalized_doc:
                raise CheckFailure(
                    f"installed {doc_name} omits the required claim: {phrase}")
    native = docs["native-api.md"]
    for needle in ("CV_CAP_VIDEO_SPRITES", "CV_CAP_VIDEO_COLLISION_STATUS",
                   "CV_CAP_VIDEO_GRAPHICS_II", "CV_CAP_FLAT_CARTRIDGE_MULTI_SIZE",
                   "CV_CAP_VIDEO_TEXT", "CV_CAP_VIDEO_MULTICOLOR",
                   "cartridge_size_bytes", "cv_get_palette_rgb888", "nominal",
                   "not measured", "CV_NTSC_FIELD_TICKS"):
        if needle not in native:
            raise CheckFailure(f"installed native-api.md omits the required claim: {needle}")
    for name, needles in (
            ("native-api.md", ("cv_machine_load_megacart", "CV_CAP_MEGACART",
                               "CV_STATE_SCHEMA_VERSION_MEGACART")),
            ("supported-behavior.md", ())):
        normalized_doc = " ".join(docs[name].split())
        for needle in needles + (
                "MegaCart behavior follows MAME and is not measured on hardware.",
                "The libretro adapter loads MegaCart images of 64, 128, 256, 512 or "
                "1024 KiB, chosen by size alone.",
                "A 1 MiB file loads as MegaCart, although MAME treats a loose 1 MiB "
                "file as an X-in-1 multicart, which is not supported.",
                "A truncated dump whose length is one of the MegaCart sizes loads with "
                "the wrong fixed bank.",
                "No MegaCart game has been run and no MegaCart hardware measurement "
                "has been made."):
            if needle not in normalized_doc:
                raise CheckFailure(f"installed {name} omits the required claim: {needle}")
    combined_docs = "\n".join(docs.values())
    for needle in ("cv_machine_get_state_size", "cv_machine_save_state",
                   "cv_machine_load_state", "cv_machine_get_memory_span",
                   "CV_CAP_SAVE_STATE", "CV_CAP_RAM_WRITE",
                   "CV_STATUS_STATE_MISMATCH", "CV_STATUS_STATE_INVALID",
                   "handler = 1"):
        if needle not in combined_docs:
            raise CheckFailure(
                f"installed documentation omits the required state/memory claim: {needle}")
    if "decimal" not in combined_docs.lower():
        raise CheckFailure("installed documentation omits the decimal .cht field convention")
    verification = docs["verification.md"]
    manifest = load_json(ROOT / "fixtures/manifest.json")
    rows = {}
    for line in verification.splitlines():
        match = DOC_FIXTURE_HASH_ROW_RE.match(line)
        if match is not None:
            rows[match.group(1)] = (match.group(2).strip(), match.group(3))
    emit_row = rows.get("fixtures/emit.py")
    if (emit_row is None or emit_row[0] != "Source" or
            emit_row[1] != manifest["source"]["sha256"]):
        raise CheckFailure(
            "installed verification.md fixture table does not match the emitter provenance")
    for name, (size_label, digest) in rows.items():
        if name == "fixtures/emit.py":
            continue
        record = manifest["generated"].get(name)
        if record is None:
            raise CheckFailure(
                f"installed verification.md fixture table names an unknown artifact: {name}")
        if size_label != f"{record['size']} bytes" or digest != record["sha256"]:
            raise CheckFailure(
                f"installed verification.md fixture table row drifts from the manifest: {name}")


def verify_installed_diagnostic(data_dir: Path, prefix: Path, build_dir: Path,
                                cache: dict[str, str], generated: dict,
                                generated_manifest_bytes: bytes) -> dict:
    """Admit every installed byte against checked source and generated expectations."""
    if data_dir.is_symlink() or not data_dir.is_dir():
        raise CheckFailure("installed diagnostic data directory is missing or a symlink")
    expected_files = {
        *DIAGNOSTIC_IMAGES,
        "manifest.json", "manifest.generated.json", "third_party/manifest.json",
        "NOTICE.z80", "LOCAL-USE.md", "build-identity.json",
        "docs/native-api.md", "docs/verification.md", "docs/supported-behavior.md",
        "docs/gem-grid.md", "docs/signal-relay.md",
        "sources/fixtures/emit.py",
        *(f"sources/tests/consumer/{name}" for name in CONSUMER_FILES),
    }
    files, directories, total = _walk_regular_payload(data_dir)
    expected_directories = {
        parent.as_posix()
        for relative in expected_files
        for parent in Path(relative).parents
        if parent.as_posix() != "."
    }
    if files != expected_files or directories != expected_directories:
        raise CheckFailure(
            "installed diagnostic payload inventory mismatch: "
            f"missing={sorted(expected_files-files)}, unexpected={sorted(files-expected_files)}, "
            f"unexpected_dirs={sorted(directories-expected_directories)}")

    text_files = {path for path in expected_files if Path(path).suffix in (".json", ".md", ".py", ".c", ".txt")}
    payload: dict[str, dict[str, object]] = {}
    private_tokens = (str(ROOT.resolve()), str(build_dir.resolve()))
    for relative in sorted(expected_files):
        path = data_dir / relative
        limit = MAX_METADATA_BYTES if relative in text_files else MAX_DIAGNOSTIC_BYTES
        content = _bounded_bytes(path, relative, limit)
        payload[relative] = {"type": "file", "size": len(content), "sha256": sha256(content)}
        if relative in text_files:
            try:
                text = content.decode("utf-8")
            except UnicodeDecodeError as error:
                raise CheckFailure(f"installed text metadata is not UTF-8: {relative}") from error
            if any(token in text for token in private_tokens):
                raise CheckFailure(f"installed diagnostic text leaks a private source or build path: {relative}")

    checked_manifest = load_json(ROOT / "fixtures/manifest.json")
    installed_checked = _bounded_bytes(data_dir / "manifest.json", "manifest.json")
    if installed_checked != (ROOT / "fixtures/manifest.json").read_bytes():
        raise CheckFailure("installed checked fixture manifest differs from the admitted source manifest")
    installed_generated = _bounded_bytes(data_dir / "manifest.generated.json", "manifest.generated.json")
    if installed_generated != generated_manifest_bytes:
        raise CheckFailure("installed generated fixture manifest differs from the admitted generated manifest")
    cpu_manifest = ROOT / "third_party/manifest.json"
    if _bounded_bytes(data_dir / "third_party/manifest.json", "third_party/manifest.json") != cpu_manifest.read_bytes():
        raise CheckFailure("installed CPU provenance manifest differs from its admitted source")

    for name, record in checked_manifest["generated"].items():
        content = _bounded_bytes(data_dir / name, name, MAX_DIAGNOSTIC_BYTES)
        generated_record = generated.get("artifacts", {}).get(name)
        if (len(content) != record.get("size") or sha256(content) != record.get("sha256") or
                not isinstance(generated_record, dict) or
                generated_record.get("size") != record.get("size") or
                generated_record.get("sha256") != record.get("sha256")):
            raise CheckFailure(f"installed diagnostic image differs from independent fixture admission: {name}")

    source_pairs = [("sources/fixtures/emit.py", ROOT / "fixtures/emit.py")]
    source_pairs.extend((f"sources/tests/consumer/{name}", ROOT / "tests/consumer" / name)
                        for name in CONSUMER_FILES)
    for installed_name, source_path in source_pairs:
        verify_installed_source_copy(data_dir, installed_name, source_path)
    verify_installed_game_rules(data_dir, checked_manifest)
    verify_installed_source_copy(data_dir, "docs/signal-relay.md", ROOT / "docs/signal-relay.md")
    if sha256((data_dir / "sources/fixtures/emit.py").read_bytes()) != checked_manifest["source"]["sha256"]:
        raise CheckFailure("installed fixture emitter identity differs from checked provenance")
    av_source = checked_manifest.get("av_oracle", {}).get("test_evidence", {}).get("consumer_source", {})
    if (av_source.get("path") != "tests/consumer/av.c" or
            sha256((data_dir / "sources/tests/consumer/av.c").read_bytes()) != av_source.get("sha256")):
        raise CheckFailure("installed A/V consumer identity differs from checked oracle ancestry")
    game_source = checked_manifest.get("game_oracle", {}).get("consumer_source", {})
    if (game_source.get("path") != "tests/consumer/game.c" or
            sha256((data_dir / "sources/tests/consumer/game.c").read_bytes()) != game_source.get("sha256")):
        raise CheckFailure("installed game consumer identity differs from checked oracle ancestry")

    third_party = load_json(cpu_manifest)
    notice_source = (ROOT / "third_party/chips/z80.h").read_text(encoding="utf-8")
    lines = notice_source.splitlines()
    start = next((i for i, line in enumerate(lines) if line.strip() == "zlib/libpng license"), None)
    end = next((i for i in range(start or 0, len(lines)) if lines[i].strip() == "*/"), None)
    if start is None or end is None:
        raise CheckFailure("vendored CPU notice block could not be extracted")
    upstream_notice = "\n".join(lines[start:end]) + "\n"
    notice = _bounded_bytes(data_dir / "NOTICE.z80", "NOTICE.z80")
    if (notice.decode("utf-8") != upstream_notice or
            third_party.get("source_url") != "https://github.com/floooh/chips/blob/7ef8776f637a6424ac615da64de6b968b06de791/chips/z80.h" or
            third_party.get("source_commit") != "7ef8776f637a6424ac615da64de6b968b06de791" or
            third_party.get("sha256") != EXPECTED_CPU_SHA256 or
            third_party.get("license") != "zlib/libpng license" or
            third_party.get("review", {}).get("notice_retained") is not True):
        raise CheckFailure("installed CPU provenance or verbatim upstream notice is altered")

    for relative, source_path in (
        ("LOCAL-USE.md", ROOT / "fixtures/LOCAL-USE.md"),
        ("docs/native-api.md", ROOT / "docs/native-api.md"),
        ("docs/verification.md", ROOT / "docs/verification.md"),
        ("docs/supported-behavior.md", ROOT / "docs/supported-behavior.md"),
    ):
        if _bounded_bytes(data_dir / relative, relative) != source_path.read_bytes():
            raise CheckFailure(f"installed public documentation differs from its checked source: {relative}")
    verify_docs_claims(ROOT / "docs")

    identity = _load_bounded_json(data_dir / "build-identity.json", "build-identity.json")
    required_identity = {"project", "version", "cmake_version", "compiler_id",
                         "compiler_version", "generator", "configuration",
                         "target_os", "target_architecture"}
    if not isinstance(identity, dict) or set(identity) != required_identity:
        raise CheckFailure("installed build identity is malformed or incomplete")
    compiler_files = sorted(build_dir.glob("CMakeFiles/*/CMakeCCompiler.cmake"))
    if len(compiler_files) != 1:
        raise CheckFailure("configured C compiler identity file is missing or ambiguous")
    compiler_text = compiler_files[0].read_text(encoding="utf-8", errors="replace")
    configured_id = re.search(r'^set\(CMAKE_C_COMPILER_ID "([^"]+)"\)$', compiler_text, re.MULTILINE)
    configured_version = re.search(
        r'^set\(CMAKE_C_COMPILER_VERSION "([^"]+)"\)$', compiler_text, re.MULTILINE)
    if configured_id is None or configured_version is None:
        raise CheckFailure("configured C compiler identity file is malformed")
    system_files = sorted(build_dir.glob("CMakeFiles/*/CMakeSystem.cmake"))
    if len(system_files) != 1:
        raise CheckFailure("configured target-system identity file is missing or ambiguous")
    system_text = system_files[0].read_text(encoding="utf-8", errors="replace")
    configured_os = re.search(r'^set\(CMAKE_SYSTEM_NAME "([^"]+)"\)$', system_text, re.MULTILINE)
    configured_arch = re.search(
        r'^set\(CMAKE_SYSTEM_PROCESSOR "([^"]+)"\)$', system_text, re.MULTILINE)
    if configured_os is None or configured_arch is None:
        raise CheckFailure("configured target-system identity file is incomplete")
    if (identity.get("project") != "ColecoLoco" or identity.get("version") != SOFTWARE_VERSION or
            identity.get("configuration") != "Release" or
            identity.get("configuration") != cache.get("CMAKE_BUILD_TYPE") or
            identity.get("compiler_id") != configured_id.group(1) or
            identity.get("compiler_version") != configured_version.group(1) or
            identity.get("generator") != cache.get("CMAKE_GENERATOR") or
            identity.get("target_os") != configured_os.group(1) or
            identity.get("target_architecture") != configured_arch.group(1) or
            not isinstance(identity.get("cmake_version"), str) or not identity["cmake_version"]):
        raise CheckFailure("installed build identity does not match the configured Release build")
    cmake_version = run(["cmake", "--version"], cwd=ROOT).stdout.splitlines()[0].split()[-1]
    if identity["cmake_version"] != cmake_version:
        raise CheckFailure("installed build identity has the wrong CMake version")
    return {"status": "passed", "directory": data_dir.relative_to(prefix).as_posix(), "identity": identity,
            "payload": payload, "total_bytes": total}


def installed_package_integrity_controls(prefix: Path, data_dir: Path, work: Path,
                                         build_dir: Path, cache: dict[str, str],
                                         generated: dict, generated_manifest_bytes: bytes) -> list[dict]:
    """Refuse one named installed-data corruption per fresh package copy before guest launch."""
    work.mkdir(parents=True, exist_ok=True)
    data_relative = data_dir.relative_to(prefix.resolve())
    cases = (
        ("missing_image", "av.bin", lambda path: path.unlink(), "payload inventory mismatch"),
        ("changed_image", "cartridge.bin", lambda path: path.write_bytes(bytes([path.read_bytes()[0] ^ 1]) + path.read_bytes()[1:]),
         "image differs from independent fixture admission"),
        ("changed_boot_image", "boot-bad-pointer.bin",
         lambda path: path.write_bytes(bytes([path.read_bytes()[0] ^ 1]) + path.read_bytes()[1:]),
         "image differs from independent fixture admission"),
        ("missing_boot_consumer_source", "sources/tests/consumer/boot.c",
         lambda path: path.unlink(), "payload inventory mismatch"),
        ("missing_checked_manifest", "manifest.json", lambda path: path.unlink(),
         "payload inventory mismatch"),
        ("changed_checked_manifest", "manifest.json", lambda path: path.write_bytes(path.read_bytes() + b" "),
         "checked fixture manifest differs"),
        ("missing_generated_manifest", "manifest.generated.json", lambda path: path.unlink(),
         "payload inventory mismatch"),
        ("changed_generated_manifest", "manifest.generated.json", lambda path: path.write_bytes(path.read_bytes() + b" "),
         "generated fixture manifest differs"),
        ("altered_notice", "NOTICE.z80", lambda path: path.write_bytes(b"!" + path.read_bytes()[1:]),
         "CPU provenance or verbatim upstream notice is altered"),
        ("altered_cpu_provenance", "third_party/manifest.json",
         lambda path: path.write_bytes(path.read_bytes().replace(b"6ca70", b"7ca70", 1)),
         "CPU provenance manifest differs"),
        ("unexpected_payload", "unexpected.bin", lambda path: path.write_bytes(b"unadmitted"),
         "payload inventory mismatch"),
        ("diagnostic_symlink", "video.bin", None, "symlink or special file"),
    )
    if tuple(case[0] for case in cases) != PACKAGE_INTEGRITY_CASES:
        raise CheckFailure("package integrity controls are not registered in the required order")
    results: list[dict] = []
    for name, relative, mutate, expected_reason in cases:
        case_root = guard_build_output(build_dir, work / name, f"package integrity {name}")
        case_root.mkdir(parents=True)
        case_prefix = guard_build_output(build_dir, case_root / "prefix", f"package integrity {name}")
        shutil.copytree(prefix, case_prefix, symlinks=True)
        case_data = discover_diagnostic_dir(case_prefix, case_root / "baseline-discovery", name)
        if case_data.relative_to(case_prefix.resolve()) != data_relative:
            raise CheckFailure(f"valid package positive control resolved the wrong data directory for {name}")
        verify_installed_diagnostic(case_data, case_prefix, build_dir, cache, generated,
                                    generated_manifest_bytes)
        target = case_data / relative
        protected = case_root / "symlink-sentinel.bin"
        if name == "diagnostic_symlink":
            protected.write_bytes(b"preserve external sentinel")
            target.unlink()
            target.symlink_to(protected)
        else:
            assert mutate is not None
            mutate(target)
        launches = 0
        try:
            verify_installed_diagnostic(case_data, case_prefix, build_dir, cache, generated,
                                        generated_manifest_bytes)
        except CheckFailure as error:
            if expected_reason not in str(error):
                raise CheckFailure(f"package corruption {name} refused for the wrong cause: {error}") from error
        else:
            launches += 1
            raise CheckFailure(f"package corruption {name} passed admission and reached the guest launch gate")
        if launches != 0:
            raise CheckFailure(f"package corruption {name} launched guest code before refusal")
        if name == "diagnostic_symlink" and protected.read_bytes() != b"preserve external sentinel":
            raise CheckFailure("diagnostic symlink control changed its outside sentinel")
        results.append({"case": name, "status": "passed", "refusal": expected_reason,
                        "guest_launches": launches})
    if [result["case"] for result in results] != list(PACKAGE_INTEGRITY_CASES):
        raise CheckFailure("package integrity evidence omitted or reordered a named mutation")
    return results


def omit_fixture_dependency(cmake_text: str, relative: str) -> str:
    """Remove one source file from the fixture custom command's DEPENDS list."""
    segments = list(re.finditer(r"^[ \t]*DEPENDS[ \t]*\n(.*?)^[ \t]*VERBATIM\b",
                                cmake_text, re.MULTILINE | re.DOTALL))
    if len(segments) != 1:
        raise CheckFailure("incremental negative control could not isolate the fixture DEPENDS list")
    segment = segments[0]
    lines = segment.group(1).splitlines(keepends=True)
    dependency = f'"${{CMAKE_CURRENT_SOURCE_DIR}}/{relative}"'
    matches = [index for index, line in enumerate(lines) if line.strip() == dependency]
    if len(matches) != 1:
        raise CheckFailure(
            f"incremental negative control could not remove the dependency line for {relative}")
    del lines[matches[0]]
    return cmake_text[:segment.start(1)] + "".join(lines) + cmake_text[segment.end(1):]


def copied_source_incremental_probe(build_dir: Path, work: Path) -> dict:
    """Prove the copied AV source is a real input to the fixture-generation target."""
    work = guard_build_output(build_dir, work, "incremental source probe")
    work.mkdir(parents=True, exist_ok=True)

    def make_source(name: str, *, omit_av_dependency: bool = False) -> tuple[Path, Path]:
        source = guard_build_output(build_dir, work / f"{name}-source", "incremental copied source")
        source.mkdir(parents=True)
        for relative in INCREMENTAL_SOURCE_FILES:
            source_file = ROOT / relative
            if not source_file.is_file() or source_file.is_symlink():
                raise CheckFailure(f"incremental source allowlist input is missing or unsafe: {relative}")
            destination = source / relative
            destination.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(source_file, destination)
        copied = {path.relative_to(source).as_posix() for path in source.rglob("*") if path.is_file()}
        if copied != set(INCREMENTAL_SOURCE_FILES):
            raise CheckFailure("incremental source probe copied files outside its closed allowlist")
        if omit_av_dependency:
            cmake_file = source / "CMakeLists.txt"
            text = cmake_file.read_text(encoding="utf-8")
            cmake_file.write_text(omit_fixture_dependency(text, "tests/consumer/av.c"),
                                  encoding="utf-8")
        return source, source / "tests/consumer/av.c"

    def configure_and_generate(name: str, *, omit_av_dependency: bool = False) -> tuple[Path, Path]:
        source, av_source = make_source(name, omit_av_dependency=omit_av_dependency)
        output = guard_build_output(build_dir, work / f"{name}-build", "incremental fixture build")
        run(["cmake", "-S", str(source), "-B", str(output),
             "-DBUILD_TESTING=OFF", "-DCOLECOLOCO_BUILD_DIAGNOSTICS=ON",
             "-DCMAKE_BUILD_TYPE=Release"], cwd=work, timeout=60)
        run(["cmake", "--build", str(output), "--target", "colecoloco_fixtures"],
            cwd=work, timeout=60)
        return output, av_source

    def generated(output: Path) -> tuple[dict, dict[str, str]]:
        report = _load_bounded_json(output / "generated/fixtures/manifest.generated.json",
                                    "incremental generated manifest")
        artifacts = report.get("artifacts")
        if not isinstance(artifacts, dict) or set(artifacts) != set(DIAGNOSTIC_IMAGES):
            raise CheckFailure("incremental fixture target returned an incomplete image manifest")
        hashes = {}
        for image in DIAGNOSTIC_IMAGES:
            content = _bounded_bytes(output / "generated/fixtures" / image, image, MAX_DIAGNOSTIC_BYTES)
            record = artifacts.get(image)
            if not isinstance(record, dict) or record.get("size") != len(content) or record.get("sha256") != sha256(content):
                raise CheckFailure(f"incremental fixture target emitted invalid image metadata: {image}")
            hashes[image] = sha256(content)
        return report, hashes

    def source_hash(report: dict) -> str:
        try:
            return report["av_test_evidence"]["consumer_source"]["sha256"]
        except (KeyError, TypeError) as error:
            raise CheckFailure("incremental generated manifest omitted AV source identity") from error

    def remove_source_hash(report: dict) -> dict:
        normalized = json.loads(json.dumps(report))
        try:
            del normalized["av_test_evidence"]["consumer_source"]["sha256"]
        except (KeyError, TypeError) as error:
            raise CheckFailure("incremental metadata has no AV consumer identity") from error
        return normalized

    output, av_source = configure_and_generate("incremental-positive")
    before, image_hashes = generated(output)
    initial_source_hash = source_hash(before)
    old_timestamp = max(path.stat().st_mtime_ns for path in (output / "generated/fixtures").iterdir())
    av_source.write_bytes(av_source.read_bytes() + b"\n/* copied-source dependency probe */\n")
    changed_source_hash = sha256(av_source.read_bytes())
    newer = max(time.time_ns(), old_timestamp + 3_000_000_000)
    os.utime(av_source, ns=(newer, newer))
    run(["cmake", "--build", str(output), "--target", "colecoloco_fixtures"], cwd=work, timeout=60)
    after, after_image_hashes = generated(output)
    if source_hash(after) != changed_source_hash or changed_source_hash == initial_source_hash:
        raise CheckFailure("fixture target did not refresh AV source identity after copied-source edit")
    if image_hashes != after_image_hashes:
        raise CheckFailure("copied AV source identity edit changed diagnostic image bytes")
    if remove_source_hash(before) != remove_source_hash(after):
        raise CheckFailure("incremental AV identity update changed independent oracle metadata")

    omitted_output, omitted_source = configure_and_generate("incremental-omission", omit_av_dependency=True)
    omitted_before, _ = generated(omitted_output)
    omitted_old_hash = source_hash(omitted_before)
    omitted_source.write_bytes(omitted_source.read_bytes() + b"\n/* omitted dependency negative control */\n")
    omitted_new_hash = sha256(omitted_source.read_bytes())
    omitted_newer = max(time.time_ns(),
                        max(path.stat().st_mtime_ns for path in
                            (omitted_output / "generated/fixtures").iterdir()) + 3_000_000_000)
    os.utime(omitted_source, ns=(omitted_newer, omitted_newer))
    run(["cmake", "--build", str(omitted_output), "--target", "colecoloco_fixtures"],
        cwd=work, timeout=60)
    omitted_after, _ = generated(omitted_output)
    omission_detected = (source_hash(omitted_after) == omitted_old_hash and
                         source_hash(omitted_after) != omitted_new_hash)
    if not omission_detected:
        raise CheckFailure("incremental copied-source probe failed to detect its omitted-dependency control")
    return {
        "status": "passed",
        "source_path": "tests/consumer/av.c",
        "before_sha256": initial_source_hash,
        "after_sha256": changed_source_hash,
        "image_hashes_unchanged": image_hashes == after_image_hashes,
        "oracle_metadata_unchanged": remove_source_hash(before) == remove_source_hash(after),
        "omitted_dependency_detected": omission_detected,
    }


def _copy_embedding_source(destination: Path,
                           directories: tuple[str, ...] = EMBED_SOURCE_DIRS) -> Path:
    """Copy the source a parent project would consume to a scratch directory."""
    destination.mkdir(parents=True)
    ignore = shutil.ignore_patterns("__pycache__", ".DS_Store")
    for name in directories:
        shutil.copytree(ROOT / name, destination / name, ignore=ignore)
    shutil.copyfile(ROOT / "CMakeLists.txt", destination / "CMakeLists.txt")
    for name in EMBED_OPTIONAL_FILES:
        if (ROOT / name).is_file():
            shutil.copyfile(ROOT / name, destination / name)
    return destination


def _tree_digests(root: Path) -> dict[str, str]:
    return {path.relative_to(root).as_posix(): sha256(path.read_bytes())
            for path in sorted(root.rglob("*")) if path.is_file()}


def _configure_embedding_parent(source: Path, build: Path, *options: str) -> None:
    run(["cmake", "-S", str(source / "tests/embed"), "-B", str(build),
         f"-DCOLECOLOCO_SOURCE_DIR={source}", "-DCMAKE_BUILD_TYPE=Release", *options],
        cwd=build.parent, timeout=60)


def _embedding_parent_tests(build: Path) -> list[str]:
    listing = run(["ctest", "--test-dir", str(build), "--show-only=json-v1"], cwd=build)
    try:
        return [entry["name"] for entry in json.loads(listing.stdout)["tests"]]
    except (json.JSONDecodeError, KeyError, TypeError) as error:
        raise CheckFailure(f"embed: parent CTest inventory is unusable: {error}") from error


def _require_parent_only_tests(names: list[str]) -> None:
    if names != ["parent.smoke"]:
        raise CheckFailure(f"{EMBED_INVENTORY_REASON}: {', '.join(names) or '<none>'}")


def _defined_symbols(build: Path, archive_root: Path, name: str) -> set[str]:
    """Return the external symbols one built static library defines."""
    archives = sorted(path for path in archive_root.rglob(name) if path.is_file())
    if len(archives) != 1:
        raise CheckFailure(f"library: expected exactly one {name}, found {len(archives)}")
    nm = read_cmake_cache(build).get("CMAKE_NM")
    if not nm:
        raise CheckFailure("library: build cache does not identify nm")
    listing = run([nm, "-g", str(archives[0])], cwd=build)
    symbols = set()
    for line in listing.stdout.splitlines():
        fields = line.split()
        if len(fields) != 3 or fields[1] == "U":
            continue
        symbol = fields[2]
        if sys.platform == "darwin" and symbol.startswith("_"):
            symbol = symbol[1:]
        symbols.add(symbol)
    return symbols


def _require_uninstrumented(symbols: set[str]) -> None:
    if "cv_machine_create" not in symbols:
        raise CheckFailure("library: symbol listing does not contain cv_machine_create")
    found = sorted(symbols.intersection(TEST_SEAM_SYMBOLS))
    if found:
        raise CheckFailure(
            f"library: installed library contains test instrumentation: {', '.join(found)}")


def _require_project_names(build: Path, prefix: Path) -> None:
    """The installed library file and every symbol it defines must be project-specific."""
    archives = sorted(path for path in prefix.rglob("*")
                      if path.is_file() and path.suffix in (".a", ".lib"))
    if len(archives) != 1:
        raise CheckFailure(f"library: expected one installed library, found {len(archives)}")
    violations = []
    if archives[0].name != LIBRARY_FILE_NAME:
        violations.append(
            f"library: installed library file is {archives[0].name}, not {LIBRARY_FILE_NAME}")
    foreign = sorted(symbol for symbol in _defined_symbols(build, prefix, archives[0].name)
                     if not symbol.startswith("cv_"))
    if foreign:
        violations.append(
            f"library: external symbols without the cv_ prefix: {', '.join(foreign)}")
    if violations:
        raise CheckFailure("\n".join(violations))


def _require_installed_notices(prefix: Path) -> None:
    """An install must carry the license and notices, byte for byte."""
    installed = prefix / "share" / LICENSE_DIR
    wrong = sorted(name for name, source in LICENSE_FILES.items()
                   if not (installed / name).is_file()
                   or (installed / name).read_bytes() != (ROOT / source).read_bytes())
    if wrong:
        raise CheckFailure(f"{LICENSE_REASON}: {', '.join(wrong)}")


def _missing_license_control(work: Path) -> dict:
    """Must fail: without NOTICE in the install rule the notices check refuses."""
    source = _copy_embedding_source(work / "license-source", EMBED_LIBRARY_DIRS)
    cmake_file = source / "CMakeLists.txt"
    lines = cmake_file.read_text(encoding="utf-8").split("\n")
    kept = [line for line in lines if line.strip() != EMBED_NOTICE_LINE]
    if len(lines) - len(kept) != 1:
        raise CheckFailure("license: control needs exactly one NOTICE install line")
    cmake_file.write_text("\n".join(kept), encoding="utf-8")
    build = work / "license-build"
    prefix = work / "license-prefix"
    run(["cmake", "-S", str(source), "-B", str(build), "-DBUILD_TESTING=OFF",
         "-DCMAKE_BUILD_TYPE=Release", EMBED_NO_PYTHON], cwd=work, timeout=60)
    run(["cmake", "--build", str(build)], cwd=work, timeout=120)
    run(["cmake", "--install", str(build), "--prefix", str(prefix)], cwd=work, timeout=60)
    try:
        _require_installed_notices(prefix)
    except CheckFailure as error:
        if str(error) != f"{LICENSE_REASON}: NOTICE":
            raise CheckFailure(f"license: control failed for an unrelated reason: {error}") from error
    else:
        raise CheckFailure("license: missing-notice control was not detected")
    return {"id": "control.license_missing", "status": "passed"}


def verify_rights_text(root: Path) -> None:
    """Reject local-use and unselected-license wording in product files."""
    hits = []
    for entry in RIGHTS_PATHS:
        top = root / entry
        if not top.exists():
            raise CheckFailure(f"rights: scanned path is missing: {entry}")
        for path in sorted(top.rglob("*")) if top.is_dir() else (top,):
            if not path.is_file() or "__pycache__" in path.parts:
                continue
            content = path.read_bytes()
            if b"\0" in content:
                continue
            name = path.relative_to(root).as_posix()
            try:
                decoded = content.decode("utf-8")
            except UnicodeDecodeError:
                hits.append(f"rights: scanned text is not UTF-8: {name}")
                continue
            text = " ".join(decoded.lower().split())
            hits.extend(f"rights: stale term in {name}: {phrase}"
                        for phrase in STALE_RIGHTS_PHRASES if phrase in text)
    if hits:
        raise CheckFailure("\n".join(hits))


def _rights_phrase_control(work: Path) -> dict:
    """Must fail: a phrase wrapped across two lines, and a file that cannot be read."""
    scratch = work / "rights-source"
    for entry in RIGHTS_PATHS:
        source, destination = ROOT / entry, scratch / entry
        destination.parent.mkdir(parents=True, exist_ok=True)
        if source.is_dir():
            shutil.copytree(source, destination, ignore=shutil.ignore_patterns("__pycache__"))
        else:
            shutil.copyfile(source, destination)
    for name, addition, reason in (
        ("README.md", b"\nThese files are Local-use\nonly.\n",
         "rights: stale term in README.md: local-use only"),
        # A Latin-1 copyright sign must not drop the file from the scan.
        ("NOTICE", b"\n\xa9 local-use only\n", "rights: scanned text is not UTF-8: NOTICE"),
    ):
        target = scratch / name
        original = target.read_bytes()
        target.write_bytes(original + addition)
        try:
            verify_rights_text(scratch)
        except CheckFailure as error:
            if str(error) != reason:
                raise CheckFailure(
                    f"rights: control failed for an unrelated reason: {error}") from error
        else:
            raise CheckFailure(f"rights: control was not detected: {reason}")
        target.write_bytes(original)
    return {"id": "control.rights_phrase", "status": "passed"}


def _symbol_collision_control(work: Path) -> dict:
    """Must fail: without the renaming header the second Z80 object collides."""
    source = _copy_embedding_source(work / "collision-source")
    header = source / "src/cv_z80.h"
    lines = header.read_text(encoding="utf-8").split("\n")
    kept = [line for line in lines if not line.startswith("#define z80_")]
    if len(lines) - len(kept) != 5:
        raise CheckFailure("library: control needs exactly five Z80 renaming macros")
    header.write_text("\n".join(kept), encoding="utf-8")
    build = work / "collision-build"
    _configure_embedding_parent(source, build, EMBED_NO_PYTHON)
    linked = capture_process(["cmake", "--build", str(build)], cwd=work, timeout=180)
    output = linked.stdout + linked.stderr
    if linked.returncode == 0:
        raise CheckFailure("library: symbol collision control was not detected")
    if "z80_" not in output or not ("duplicate symbol" in output or
                                    "multiple definition" in output):
        raise CheckFailure(f"library: control failed for an unrelated reason: {output}")
    return {"id": "control.symbol_collision", "status": "passed"}


def _library_only_checks(work: Path, consumer_source: Path) -> list[dict]:
    """Prove a fixture-free copy builds, installs and is consumed without Python."""
    source = _copy_embedding_source(work / "c-only-source", EMBED_LIBRARY_DIRS)
    build = work / "c-only-build"
    prefix = work / "c-only-prefix"
    run(["cmake", "-S", str(source), "-B", str(build), "-DBUILD_TESTING=OFF",
         "-DCMAKE_BUILD_TYPE=Release", EMBED_NO_PYTHON], cwd=work, timeout=60)
    run(["cmake", "--build", str(build)], cwd=work, timeout=120)
    run(["cmake", "--install", str(build), "--prefix", str(prefix)], cwd=work, timeout=60)
    if (build / "generated/fixtures").exists():
        raise CheckFailure("library: library-only build generated fixtures")
    _require_project_names(build, prefix)
    _require_installed_notices(prefix)
    consumer = work / "c-only-consumer"
    run(["cmake", "-S", str(consumer_source), "-B", str(consumer), "-DCMAKE_BUILD_TYPE=Release",
         f"-DCMAKE_PREFIX_PATH={prefix}",
         f"-DCOLECOLOCO_CHIPS_DIR={source / 'third_party/chips'}", EMBED_NO_PYTHON],
        cwd=work, timeout=60)
    run(["cmake", "--build", str(consumer)], cwd=work, timeout=120)
    run(["ctest", "--test-dir", str(consumer), "--output-on-failure", "--no-tests=error"],
        cwd=consumer, timeout=60)

    # Must-fail control: with diagnostics forced on, the same configure needs Python.
    forced = _copy_embedding_source(work / "python-source", EMBED_LIBRARY_DIRS)
    cmake_file = forced / "CMakeLists.txt"
    lines = cmake_file.read_text(encoding="utf-8").split("\n")
    if lines.count(EMBED_DIAGNOSTICS_LINE) != 1:
        raise CheckFailure("library: control needs exactly one diagnostics default assignment")
    lines[lines.index(EMBED_DIAGNOSTICS_LINE)] = "set(COLECOLOCO_DIAGNOSTICS ON)"
    cmake_file.write_text("\n".join(lines), encoding="utf-8")
    refused = capture_process(
        ["cmake", "-S", str(forced), "-B", str(work / "python-build"), "-DBUILD_TESTING=OFF",
         "-DCMAKE_BUILD_TYPE=Release", EMBED_NO_PYTHON], cwd=work, timeout=60)
    # CMake wraps long messages, so compare with whitespace collapsed.
    output = " ".join((refused.stdout + refused.stderr).split())
    if refused.returncode == 0:
        raise CheckFailure("library: forced-diagnostics control was not detected")
    if EMBED_PYTHON_REASON not in output:
        raise CheckFailure(f"library: control failed for an unrelated reason: {output}")

    return [{"id": "library.c_only", "status": "passed"},
            {"id": "control.library_python", "status": "passed"},
            {"id": "library.names", "status": "passed"}]


def embedding_checks(work: Path) -> list[dict]:
    """Prove a parent project that adds this source gets only the library."""
    work = work.resolve()
    if work == ROOT or ROOT in work.parents:
        raise CheckFailure("embed: scratch directory must be outside the repository")

    source = _copy_embedding_source(work / "source")
    before = _tree_digests(source)
    build = work / "parent-build"
    prefix = work / "parent-prefix"
    _configure_embedding_parent(source, build, EMBED_NO_PYTHON)
    run(["cmake", "--build", str(build)], cwd=work, timeout=180)
    names = _embedding_parent_tests(build)
    tested = capture_process(["ctest", "--test-dir", str(build), "--output-on-failure"],
                             cwd=build, timeout=300)
    run(["cmake", "--install", str(build), "--prefix", str(prefix)], cwd=work, timeout=60)

    violations = []
    try:
        _require_parent_only_tests(names)
    except CheckFailure as error:
        violations.append(str(error))
    if tested.returncode != 0:
        failed = [line.strip() for line in tested.stdout.splitlines() if " - " in line]
        violations.append(f"embed: parent tests failed: {'; '.join(failed)}")
    prefixes = (build / "prefix.txt").read_text(encoding="utf-8").splitlines()
    if len(prefixes) != 2 or prefixes[0] != prefixes[1]:
        violations.append(f"embed: parent install prefix changed: {' -> '.join(prefixes)}")
    installed = sorted(path.relative_to(prefix).as_posix()
                       for path in prefix.rglob("*") if not path.is_dir())
    if installed != ["bin/parent_app"]:
        violations.append(f"embed: unexpected installed files: {', '.join(installed)}")
    after = _tree_digests(source)
    if after != before:
        changed = sorted(name for name in before.keys() | after.keys()
                         if before.get(name) != after.get(name))
        violations.append(f"embed: source tree changed: {', '.join(changed)}")
    if violations:
        raise CheckFailure("\n".join(violations))

    # Must-fail control: the same inventory assertion, with the guard forced open.
    unguarded = _copy_embedding_source(work / "unguarded-source")
    cmake_file = unguarded / "CMakeLists.txt"
    lines = cmake_file.read_text(encoding="utf-8").split("\n")
    if lines.count(EMBED_GUARD_LINE) != 1:
        raise CheckFailure("embed: control needs exactly one top-level guard assignment")
    lines[lines.index(EMBED_GUARD_LINE)] = "set(COLECOLOCO_TOP_LEVEL ON)"
    cmake_file.write_text("\n".join(lines), encoding="utf-8")
    control_build = work / "unguarded-build"
    _configure_embedding_parent(unguarded, control_build)
    control_names = _embedding_parent_tests(control_build)
    try:
        _require_parent_only_tests(control_names)
    except CheckFailure as error:
        if not str(error).startswith(EMBED_INVENTORY_REASON):
            raise CheckFailure(f"embed: control failed for an unrelated reason: {error}") from error
    else:
        raise CheckFailure("embed: unguarded control was not detected")

    # The library an installing consumer or an embedding parent links has no seams.
    library_build = work / "library-build"
    library_prefix = work / "library-prefix"
    run(["cmake", "-S", str(source), "-B", str(library_build),
         "-DBUILD_TESTING=ON", "-DCMAKE_BUILD_TYPE=Release"], cwd=work, timeout=60)
    run(["cmake", "--build", str(library_build), "--target", "colecoloco_core", "colecoloco_fixtures"],
        cwd=work, timeout=120)
    run(["cmake", "--install", str(library_build), "--prefix", str(library_prefix)],
        cwd=work, timeout=60)
    _require_uninstrumented(_defined_symbols(library_build, library_prefix, LIBRARY_FILE_NAME))
    _require_uninstrumented(_defined_symbols(build, build, LIBRARY_FILE_NAME))

    # Positive control: the same lookup finds both symbols in the test library.
    run(["cmake", "--build", str(library_build), "--target", "colecoloco_core_testing"],
        cwd=work, timeout=120)
    testing = _defined_symbols(library_build, library_build, TESTING_LIBRARY_FILE_NAME)
    if not testing.issuperset(TEST_SEAM_SYMBOLS):
        raise CheckFailure("library: test library lacks the seam symbols the absence check looks for")

    library_records = _library_only_checks(work, source / "tests/embed")
    library_records.append(_symbol_collision_control(work))
    library_records.append({"id": "package.licenses", "status": "passed"})
    library_records.append(_missing_license_control(work))
    verify_rights_text(ROOT)
    library_records.append({"id": "rights.consistent", "status": "passed"})
    library_records.append(_rights_phrase_control(work))

    return [{"id": "embed.subproject", "status": "passed"},
            {"id": "control.embed_unguarded", "status": "passed"},
            {"id": "library.uninstrumented", "status": "passed"},
            {"id": "control.test_seam_detected", "status": "passed"},
            *library_records]


def require_host_pass(result: subprocess.CompletedProcess[str]) -> None:
    if (result.returncode != 0 or result.stdout.splitlines() != list(HOST_PROOF_LINES)
            or result.stderr):
        raise CheckFailure(f"host: proof failed (exit {result.returncode}): "
                           f"{(result.stdout + result.stderr).strip()}")


def require_host_control(name: str, stage: int, reason: str,
                         result: subprocess.CompletedProcess[str]) -> None:
    """A control passes only when the host refuses at its own stage for its own reason."""
    if result.returncode == 0:
        raise CheckFailure(f"host: control was not detected: {name}")
    if result.returncode != 1 or result.stderr != f"host consumer: {reason}\n":
        raise CheckFailure(f"host: control failed for an unrelated reason: {name} "
                           f"(exit {result.returncode}): {result.stderr.strip()}")
    if result.stdout.splitlines() != list(HOST_PROOF_LINES[:stage]):
        raise CheckFailure(f"host: control failed at the wrong stage: {name}: "
                           f"{result.stdout.strip()}")


def _build_host_consumer(prefix: Path, build: Path) -> Path:
    """Build the host consumer against one installed prefix and nothing else."""
    run(["cmake", "-S", str(ROOT / "tests/host_consumer"), "-B", str(build),
         "-DCMAKE_BUILD_TYPE=Release", f"-DCMAKE_PREFIX_PATH={prefix}",
         "-DCMAKE_FIND_USE_PACKAGE_REGISTRY=FALSE",
         "-DCMAKE_FIND_USE_SYSTEM_PACKAGE_REGISTRY=FALSE",
         "-DCMAKE_FIND_USE_CMAKE_ENVIRONMENT_PATH=FALSE"], cwd=build.parent, timeout=60)
    found = read_cmake_cache(build).get("ColecoLoco_DIR", "")
    if not found or not Path(found).resolve().is_relative_to(prefix):
        raise CheckFailure("host: consumer did not use the package under the prefix")
    run(["cmake", "--build", str(build)], cwd=build.parent, timeout=60)
    return build / ("colecoloco_host.exe" if os.name == "nt" else "colecoloco_host")


def host_consumer_checks(work: Path) -> list[dict]:
    """Prove the thinnest host path through an installed, then relocated, package."""
    work = work.resolve()
    if work == ROOT or ROOT in work.parents:
        raise CheckFailure("host: scratch directory must be outside the repository")
    build = work / "library-build"
    prefix = work / "prefix"
    run(["cmake", "-S", str(ROOT), "-B", str(build), "-DBUILD_TESTING=OFF",
         "-DCOLECOLOCO_BUILD_DIAGNOSTICS=ON", "-DCMAKE_BUILD_TYPE=Release"],
        cwd=work, timeout=60)
    run(["cmake", "--build", str(build)], cwd=work, timeout=120)
    run(["cmake", "--install", str(build), "--prefix", str(prefix)], cwd=work, timeout=60)
    shutil.rmtree(build)

    fixtures = Path("share/colecoloco/diagnostic")
    host = _build_host_consumer(prefix, work / "consumer-build")
    require_host_pass(capture_process([str(host), str(prefix / fixtures)], cwd=work))
    for name, stage, reason in HOST_CONTROLS:
        require_host_control(name, stage, reason, capture_process(
            [str(host), str(prefix / fixtures), name], cwd=work))

    moved = work / "moved-prefix"
    shutil.move(prefix, moved)
    host = _build_host_consumer(moved, work / "relocated-consumer-build")
    require_host_pass(capture_process([str(host), str(moved / fixtures)], cwd=work))
    return [{"id": "host.installed", "status": "passed"},
            {"id": "host.relocated", "status": "passed"},
            {"id": "control.host_consumer", "status": "passed"}]


def version_compatibility_controls(prefix: Path, work: Path) -> list[dict]:
    work.mkdir(parents=True, exist_ok=True)
    package_configs = sorted(prefix.rglob("ColecoLocoConfig.cmake"))
    if len(package_configs) != 1:
        raise CheckFailure("version control cannot resolve one installed package config")
    records = []
    cases = ((None, True, "unversioned"), (f"{SOFTWARE_VERSION} EXACT", True, "exact"),
             ("0.7.0", False, "older"), (NEWER_VERSION, False, "newer"))
    for request, should_pass, label in cases:
        source = work / f"version-{label}-source"
        build = work / f"version-{label}-build"
        source.mkdir(parents=True)
        request_line = "find_package(ColecoLoco CONFIG REQUIRED)" if request is None else (
            f"find_package(ColecoLoco {request} CONFIG REQUIRED)")
        (source / "CMakeLists.txt").write_text(
            "cmake_minimum_required(VERSION 3.21)\nproject(ColecoLocoVersionProbe LANGUAGES C)\n" +
            request_line + "\n", encoding="utf-8")
        try:
            result = capture_process(
                ["cmake", "-S", str(source), "-B", str(build),
                 f"-DColecoLoco_DIR={package_configs[0].parent}",
                 "-DCMAKE_FIND_USE_PACKAGE_REGISTRY=FALSE",
                 "-DCMAKE_FIND_USE_SYSTEM_PACKAGE_REGISTRY=FALSE",
                 "-DCMAKE_FIND_USE_CMAKE_ENVIRONMENT_PATH=FALSE"],
                cwd=work, timeout=30, output_limit=MAX_METADATA_BYTES)
        except CheckFailure as error:
            raise CheckFailure(f"installed package version probe could not run: {label}: {error}") from error
        combined = result.stdout + result.stderr
        if should_pass:
            if result.returncode != 0:
                raise CheckFailure(f"installed package refused {label} version control: {combined.strip()}")
        elif (result.returncode == 0 or
              "Could not find a configuration file for package \"ColecoLoco\"" not in combined or
              request not in combined or SOFTWARE_VERSION not in combined):
            raise CheckFailure(f"installed package did not specifically reject {label} version request")
        records.append({"request": request or "unversioned", "status": "passed"})
    return records


@contextmanager
def quarantine_generated_fixtures(build_dir: Path):
    """Hide build fixtures for every positive installed runtime, restoring in all outcomes."""
    source = guard_build_output(build_dir, Path("generated/fixtures"), "generated fixture quarantine")
    if not source.is_dir():
        raise CheckFailure("generated fixture directory is missing before dependency-denial proof")
    suffix = f"{os.getpid()}-{time.monotonic_ns()}"
    held = guard_build_output(build_dir, Path(f"generated/.fixtures-quarantine-{suffix}"),
                              "generated fixture quarantine")
    conflict = guard_build_output(build_dir, Path(f"generated/.fixtures-unexpected-{suffix}"),
                                  "generated fixture restoration")
    os.replace(source, held)
    try:
        if source.exists():
            raise CheckFailure("generated fixtures remained visible during runtime proof")
        yield
    finally:
        if source.exists() or source.is_symlink():
            os.replace(source, conflict)
        os.replace(held, source)
        if not source.is_dir():
            raise CheckFailure("generated fixture quarantine did not restore its source directory")


def validate_consumer_output(stdout: str, stderr: str, label: str) -> str:
    if stderr.strip():
        raise CheckFailure(f"installed consumer wrote to stderr for {label} run: {stderr.strip()}")
    if CONSUMER_SUCCESS not in stdout:
        raise CheckFailure(f"installed consumer omitted semantic success output for {label} run")
    if CONSUMER_LIFECYCLE_SUCCESS not in stdout:
        raise CheckFailure(f"installed consumer omitted lifecycle success output for {label} run")
    return stdout.strip()


def validate_boot_consumer_output(stdout: str, stderr: str, label: str) -> dict:
    if stderr.strip():
        raise CheckFailure(f"installed boot consumer wrote to stderr for {label} run: {stderr.strip()}")
    expected_lines = ["BOOT_PROOF normal-firmware:passed"] + [
        f"BOOT_RESULT {name}:passed" for name in BOOT_RESULT_NAMES
    ] + [
        f"BOOT_TICKS {name}:8192" for name in BOOT_TICK_CASES
    ]
    lines = stdout.splitlines()
    if lines != expected_lines:
        raise CheckFailure(
            f"installed boot consumer output did not match its closed literal proof for {label} run: "
            f"expected={expected_lines}, got={lines}")
    proof = BOOT_PROOF_RE.findall(stdout)
    results = BOOT_RESULT_RE.findall(stdout)
    tick_records = BOOT_TICKS_RE.findall(stdout)
    if (len(proof) != 1 or results != list(BOOT_RESULT_NAMES) or
            [(name, int(ticks)) for name, ticks in tick_records] !=
            [(name, 8192) for name in BOOT_TICK_CASES]):
        raise CheckFailure(f"installed boot consumer returned missing or duplicate proof records for {label} run")
    return {
        "package": label,
        "status": "passed",
        "proof": "normal-firmware",
        "results": {name: "passed" for name in results},
        "guest_ticks": {name: int(ticks) for name, ticks in tick_records},
    }


def validate_video_consumer_output(stdout: str, stderr: str, label: str) -> dict:
    if stderr.strip():
        raise CheckFailure(f"installed video consumer wrote to stderr for {label} run: {stderr.strip()}")
    if VIDEO_CONSUMER_SUCCESS not in stdout:
        raise CheckFailure(f"installed video consumer omitted semantic proof for {label} run")
    results = VIDEO_RESULT_RE.findall(stdout)
    if len(results) != 1:
        raise CheckFailure(f"installed video consumer returned missing or duplicate structured results for {label} run")
    frame_number, completed_at_tick, nmi_count, pixel_bytes = (int(value) for value in results[0])
    if (frame_number, completed_at_tick, nmi_count, pixel_bytes) != (2, 119472, 2, 49152):
        raise CheckFailure(
            f"installed video consumer reported wrong frame/NMI result for {label} run: "
            f"frame={frame_number}, tick={completed_at_tick}, NMI={nmi_count}, bytes={pixel_bytes}")
    return {
        "package": label,
        "status": "passed",
        "frame_number": frame_number,
        "completed_at_tick": completed_at_tick,
        "nmi_count": nmi_count,
        "pixel_bytes": pixel_bytes,
        "proof": VIDEO_CONSUMER_SUCCESS,
    }


def validate_cartridge_consumer_output(stdout: str, stderr: str, label: str) -> dict:
    if stderr.strip():
        raise CheckFailure(f"installed consumer wrote to stderr for {label} run: {stderr.strip()}")
    results = CARTRIDGE_RESULT_RE.findall(stdout)
    if len(results) != 1:
        raise CheckFailure(
            f"installed cartridge consumer returned missing or duplicate structured results "
            f"for {label} run")
    sizes, admitted_text, refused, capability_text = results[0]
    admitted = [int(value) for value in admitted_text.split(",")]
    capability_bits = [int(value) for value in capability_text.split(",")]
    if (int(sizes) != 4 or admitted != [8192, 16384, 24576, 32768] or
            int(refused) != 0 or capability_bits != [5, 6, 7, 8]):
        raise CheckFailure(
            f"installed cartridge consumer reported a wrong size/refusal/capability result "
            f"for {label} run: sizes={sizes}, admitted={admitted_text}, "
            f"refused={refused}, capability_bits={capability_text}")
    if stdout.splitlines().count(MEGACART_PROOF) != 1:
        raise CheckFailure(
            f"installed consumer omitted megacart bank-switching proof for {label} run")
    return {
        "package": label,
        "status": "passed",
        "sizes": 4,
        "admitted": [8192, 16384, 24576, 32768],
        "refused": 0,
        "capability_bits": [5, 6, 7, 8],
    }


def validate_video_modes_consumer_output(stdout: str, stderr: str, label: str) -> dict:
    if stderr.strip():
        raise CheckFailure(f"installed video consumer wrote to stderr for {label} run: {stderr.strip()}")
    if stdout.splitlines().count(VIDEO_MODES_PROOF) != 1:
        raise CheckFailure(
            f"installed video consumer returned missing or duplicate mode proof for {label} run")
    results = VIDEO_MODES_RESULT_RE.findall(stdout)
    if len(results) != 1:
        raise CheckFailure(
            f"installed video consumer returned missing or duplicate mode results for {label} run")
    sprite_status_first, sprite_status_second, sprite_row, graphics_ii_rows = (
        int(value) for value in results[0])
    if (sprite_status_first, sprite_status_second, sprite_row, graphics_ii_rows) != (100, 4, 32, 6):
        raise CheckFailure(
            f"installed video consumer reported wrong sprite/Graphics II literals for {label} run: "
            f"first={sprite_status_first}, second={sprite_status_second}, "
            f"row={sprite_row}, graphics_ii_rows={graphics_ii_rows}")
    return {
        "package": label,
        "status": "passed",
        "sprite_status_first": 100,
        "sprite_status_second": 4,
        "sprite_row": 32,
        "graphics_ii_rows": 6,
        "proof": "sprite-status-and-graphics-ii:passed",
    }


def validate_input_consumer_output(stdout: str, stderr: str, label: str) -> dict:
    if stderr.strip():
        raise CheckFailure(f"installed input consumer wrote to stderr for {label} run: {stderr.strip()}")
    results = INPUT_RESULT_RE.findall(stdout)
    if len(results) != 1:
        raise CheckFailure(
            f"installed input consumer returned missing or duplicate structured results for {label} run")
    controls, press, hold, release, paired, setters, pixel_bytes, guest_ticks = (
        int(value) for value in results[0])
    if (controls, press, hold, release, paired, setters, pixel_bytes) != (48, 48, 48, 48, 2, 1, 49152):
        raise CheckFailure(
            f"installed input consumer reported incomplete control counts for {label} run: "
            f"controls={controls}, press={press}, hold={hold}, release={release}, "
            f"paired={paired}, setter_contracts={setters}, pixel_bytes={pixel_bytes}")
    if guest_ticks <= 0 or guest_ticks > 25000000:
        raise CheckFailure(
            f"installed input consumer reported invalid aggregate guest work for {label} run: "
            f"{guest_ticks}")
    if stdout.splitlines().count(INPUT_CONSUMER_SUCCESS) != 1:
        if INPUT_CONSUMER_SUCCESS not in stdout.splitlines():
            raise CheckFailure(f"installed input consumer omitted semantic proof for {label} run")
        raise CheckFailure(f"installed input consumer returned duplicate semantic proof for {label} run")
    return {
        "package": label,
        "status": "passed",
        "controls": controls,
        "press": press,
        "hold": hold,
        "release": release,
        "paired": paired,
        "setter_contracts": setters,
        "pixel_bytes": pixel_bytes,
        "guest_ticks": guest_ticks,
        "proof": INPUT_CONSUMER_SUCCESS,
    }


def validate_probe_fixture_consumer_output(stdout: str, stderr: str, label: str) -> dict:
    if stderr.strip():
        raise CheckFailure(
            f"installed probe fixture consumer wrote to stderr for {label} run: {stderr.strip()}")
    lines = stdout.splitlines()
    results = PROBE_FIXTURE_RESULT_RE.findall(stdout)
    if sum(line.startswith("PROBE_FIXTURE_RESULT") for line in lines) != 1 or len(results) != 1:
        raise CheckFailure(
            f"installed probe fixture consumer returned missing or duplicate structured results for {label} run")
    if lines.count(PROBE_FIXTURE_PROOF) != 1:
        if PROBE_FIXTURE_PROOF not in lines:
            raise CheckFailure(
                f"installed probe fixture consumer omitted semantic proof for {label} run")
        raise CheckFailure(
            f"installed probe fixture consumer returned duplicate semantic proof for {label} run")
    (fire_first, fire_changed, keypad1_first, keypad1_changed,
     keypad2_first, keypad2_changed, control_changed, static_changed,
     animated_changed, animated_self_changed, nonzero_responsive,
     nonzero_static, nonzero_animated, psg_responsive, read_responsive,
     psg_static, read_static, psg_animated, read_animated, guest_ticks) = results[0]
    observed = {
        "responsive_fire": (fire_first, int(fire_changed)),
        "responsive_keypad1": (keypad1_first, int(keypad1_changed)),
        "responsive_keypad2": (keypad2_first, int(keypad2_changed)),
        "responsive_control": int(control_changed),
        "static": int(static_changed),
        "animated": int(animated_changed),
        "animated_self_changed": int(animated_self_changed),
        "nonzero_responsive": int(nonzero_responsive),
        "nonzero_static": int(nonzero_static),
        "nonzero_animated": int(nonzero_animated),
        "opcodes": [int(psg_responsive), int(read_responsive), int(psg_static),
                    int(read_static), int(psg_animated), int(read_animated)],
        "guest_ticks": int(guest_ticks),
    }
    if observed["responsive_fire"] != ("5", 4):
        raise CheckFailure(
            f"installed probe fixture consumer reported wrong responsive fire result for {label} run: "
            f"{observed['responsive_fire']}")
    if observed["responsive_keypad1"] != ("5", 4):
        raise CheckFailure(
            f"installed probe fixture consumer reported wrong responsive keypad-1 result for {label} run: "
            f"{observed['responsive_keypad1']}")
    if observed["responsive_keypad2"] != ("none", 0):
        raise CheckFailure(
            f"installed probe fixture consumer reported wrong responsive keypad-2 result for {label} run: "
            f"{observed['responsive_keypad2']}")
    if observed["responsive_control"] != 0 or observed["static"] != 0 or observed["animated"] != 0:
        raise CheckFailure(
            f"installed probe fixture consumer reported a non-zero control or static/animated change "
            f"for {label} run")
    if observed["animated_self_changed"] != 6:
        raise CheckFailure(
            f"installed probe fixture consumer reported wrong animated self-change count for {label} run: "
            f"{observed['animated_self_changed']}")
    if observed["nonzero_responsive"] <= 0:
        raise CheckFailure(
            f"installed probe fixture consumer reported no audible responsive samples for {label} run")
    if observed["nonzero_static"] != 0 or observed["nonzero_animated"] != 0:
        raise CheckFailure(
            f"installed probe fixture consumer reported audible static or animated samples for {label} run")
    if observed["opcodes"] != [4, 2, 0, 0, 0, 0]:
        raise CheckFailure(
            f"installed probe fixture consumer reported wrong opcode pair counts for {label} run: "
            f"{observed['opcodes']}")
    if observed["guest_ticks"] != PROBE_FIXTURE_GUEST_TICKS:
        raise CheckFailure(
            f"installed probe fixture consumer reported unexpected aggregate guest work for {label} run: "
            f"{observed['guest_ticks']}")
    return {
        "package": label,
        "status": "passed",
        **observed,
        "proof": PROBE_FIXTURE_PROOF,
    }


def validate_av_consumer_output(stdout: str, stderr: str, label: str) -> dict:
    if stderr.strip():
        raise CheckFailure(f"installed A/V consumer wrote to stderr for {label} run: {stderr.strip()}")
    lines = stdout.splitlines()
    proofs = lines.count(AV_CONSUMER_SUCCESS)
    results = AV_RESULT_RE.findall(stdout)
    if sum(line.startswith("AV_RESULT") for line in lines) != 1 or len(results) != 1:
        raise CheckFailure(
            f"installed A/V consumer returned missing or duplicate structured results for {label} run")
    if proofs != 1:
        if proofs == 0:
            raise CheckFailure(f"installed A/V consumer omitted semantic proof for {label} run")
        raise CheckFailure(f"installed A/V consumer returned duplicate semantic proof for {label} run")
    samples, frame, guest_ticks, scans, nmis, pixel_bytes = (int(value) for value in results[0])
    if (samples, frame, guest_ticks, scans, nmis, pixel_bytes) != (1602, 2, 119472, 2, 2, 49152):
        raise CheckFailure(
            f"installed A/V consumer reported incomplete coordinated result for {label} run: "
            f"samples={samples}, frame={frame}, ticks={guest_ticks}, scans={scans}, "
            f"NMI={nmis}, pixel_bytes={pixel_bytes}")
    audio_proofs = lines.count(AV_AUDIO_SUCCESS)
    if audio_proofs != 1:
        if audio_proofs == 0:
            raise CheckFailure(f"installed A/V consumer omitted audio/replay proof for {label} run")
        raise CheckFailure(f"installed A/V consumer returned duplicate audio/replay proof for {label} run")
    audio_results = AV_AUDIO_RESULT_RE.findall(stdout)
    if sum(line.startswith("AUDIO_RESULT") for line in lines) != 1 or len(audio_results) != 1:
        raise CheckFailure(
            f"installed A/V consumer returned missing, malformed or duplicate audio results for {label} run")
    (rate, audio_format, replay_runs, samples_per_run, final_tick, final_frame,
     final_nmis, literal_cases, public_contracts, audio_guest_ticks, corpus_bytes) = (
        int(value) for value in audio_results[0])
    if (rate, audio_format, replay_runs, samples_per_run, final_tick, final_frame,
            final_nmis, literal_cases, public_contracts) != (
            48000, 1, 5, 6408, 477888, 8, 8, 5, 1):
        raise CheckFailure(
            f"installed A/V consumer reported incomplete audio/replay result for {label} run")
    if audio_guest_ticks != AV_AUDIO_GUEST_TICKS:
        raise CheckFailure(
            f"installed A/V consumer reported invalid aggregate audio guest work for {label} run: "
            f"{audio_guest_ticks}")
    if corpus_bytes != AV_AUDIO_CORPUS_BYTES:
        raise CheckFailure(
            f"installed A/V consumer reported invalid copied audio corpus size for {label} run: "
            f"{corpus_bytes}")
    return {
        "package": label,
        "status": "passed",
        "samples": samples,
        "frame_number": frame,
        "guest_ticks": guest_ticks,
        "scans": scans,
        "nmi_count": nmis,
        "pixel_bytes": pixel_bytes,
        "proof": AV_CONSUMER_SUCCESS,
        "audio": {
            "status": "passed",
            "sample_rate_hz": rate,
            "format": audio_format,
            "replay_runs": replay_runs,
            "samples_per_run": samples_per_run,
            "final_tick": final_tick,
            "frame_number": final_frame,
            "nmi_count": final_nmis,
            "literal_cases": literal_cases,
            "public_contracts": public_contracts,
            "guest_ticks": audio_guest_ticks,
            "corpus_bytes": corpus_bytes,
            "proof": AV_AUDIO_SUCCESS,
        },
    }


def validate_game_consumer_output(stdout: str, stderr: str, label: str) -> dict:
    if stderr:
        raise CheckFailure(f"installed game consumer wrote to stderr for {label} run: {stderr[:256]!r}")
    lines = stdout.splitlines()
    metadata = dict(zip(
        ("scenarios", "initial_fields", "epochs", "guest_ticks", "frames", "samples", "pixel_bytes"),
        GAME_RESULT_METADATA,
        strict=True,
    ))
    result_line = (
        f"GAME_RESULT scenarios={metadata['scenarios']} initial_fields={metadata['initial_fields']} "
        f"epochs={metadata['epochs']} guest_ticks={metadata['guest_ticks']} "
        f"frames={metadata['frames']} samples={metadata['samples']} "
        f"pixel_bytes={metadata['pixel_bytes']} groups=" + ",".join(GAME_RESULT_NAMES)
    )
    scenario_lines = [
        f"GAME_SCENARIO name={name} script={script} epochs={epochs} ticks={ticks} "
        f"frames={frames} samples={samples}:passed"
        for name, script, epochs, ticks, frames, samples in GAME_SCENARIO_RESULT_METADATA
    ]
    replay_lines = [
        f"GAME_REPLAY scenario={scenario} schedule={schedule} ticks={ticks} frames={frames} "
        f"samples={samples} blocks={blocks} empty_blocks={empty}:passed"
        for scenario, schedule, ticks, frames, samples, blocks, empty
        in GAME_REPLAY_RESULT_METADATA
    ]
    counter_line = (
        "GAME_COUNTER_ROLLOVER seed=fffc field2=fffe field3=ffff field4=0000 "
        "title_fields=4 final=0000:passed"
    )
    expected_lines = [*scenario_lines, *replay_lines, counter_line, GAME_PROOF, result_line,
                      "EVIDENCE game.contract:passed"]
    if lines != expected_lines:
        raise CheckFailure(
            f"installed game consumer output did not match its closed literal proof for {label} run: "
            f"expected={expected_lines}, got={lines}")
    results = GAME_RESULT_RE.findall(stdout)
    scenario_results = GAME_SCENARIO_RE.findall(stdout)
    replay_results = GAME_REPLAY_RE.findall(stdout)
    counter_results = GAME_COUNTER_ROLLOVER_RE.findall(stdout)
    if (lines.count(GAME_PROOF) != 1 or
            sum(line.startswith("GAME_RESULT") for line in lines) != 1 or
            sum(line.startswith("GAME_SCENARIO") for line in lines) != len(GAME_SCENARIO_NAMES) or
            scenario_results != [tuple(str(value) for value in record)
                                 for record in GAME_SCENARIO_RESULT_METADATA] or
            sum(line.startswith("GAME_REPLAY") for line in lines) !=
                len(GAME_REPLAY_RESULT_METADATA) or
            counter_results != [("fffc", "fffe", "ffff", "0000", "4", "0000")] or
            len(results) != 1 or
            replay_results != [tuple(str(value) for value in record)
                               for record in GAME_REPLAY_RESULT_METADATA] or
            results[0] != tuple(str(value) for value in GAME_RESULT_METADATA) +
            (",".join(GAME_RESULT_NAMES),)):
        raise CheckFailure(f"installed game consumer returned incomplete or duplicate proof for {label} run")
    return {
        "package": label,
        "status": "passed",
        **metadata,
        "scenario_names": list(GAME_SCENARIO_NAMES),
        "scenario_scripts": [
            {"name": name, "script": script, "epochs": epochs, "ticks": ticks,
             "frames": frames, "samples": samples, "status": "passed"}
            for name, script, epochs, ticks, frames, samples
            in GAME_SCENARIO_RESULT_METADATA
        ],
        "replay_scenarios": list(GAME_REPLAY_SCENARIO_NAMES),
        "replay_schedules": list(GAME_REPLAY_SCHEDULE_NAMES),
        "replay_results": [
            {"scenario": record[0], "schedule": record[1], "ticks": record[2],
             "frames": record[3], "samples": record[4], "blocks": record[5],
             "empty_blocks": record[6], "status": "passed"}
            for record in GAME_REPLAY_RESULT_METADATA
        ],
        "groups": {name: "passed" for name in GAME_RESULT_NAMES},
        "counter_rollover": {
            "seed": "fffc", "field2": "fffe", "field3": "ffff", "field4": "0000",
            "title_fields": 4, "final": "0000", "status": "passed",
        },
        "proof": GAME_PROOF,
    }


def benchmark_pcm_sha256() -> str:
    """Hash the independent 6408-sample PSG oracle as little-endian signed-16 PCM."""
    pcm = bytearray()
    for sample_number in range(1, BENCHMARK_PCM_SAMPLE_COUNT + 1):
        first_tick = ((sample_number - 1) * 3579545 + 48000 - 1) // 48000 + 1
        event_tick = (sample_number * 3579545 + 48000 - 1) // 48000
        total = sum(4096 if (tick // 832) % 2 else -4096
                    for tick in range(first_tick, event_tick + 1) if tick >= 193)
        magnitude = abs(total) // (event_tick - first_tick + 1)
        sample = -magnitude if total < 0 else magnitude
        pcm.extend(int(sample).to_bytes(2, "little", signed=True))
    digest = sha256(bytes(pcm))
    if digest != BENCHMARK_PCM_SHA256:
        raise CheckFailure("independent benchmark PCM formula disagrees with its frozen digest")
    return digest


def _benchmark_exact_keys(value: object, expected: tuple[str, ...], label: str) -> dict:
    if not isinstance(value, dict) or set(value) != set(expected):
        raise CheckFailure(f"benchmark {label} has missing or unexpected fields")
    return value


def _benchmark_int(value: object, expected: int | None, label: str) -> int:
    if type(value) is not int or (expected is not None and value != expected):
        raise CheckFailure(f"benchmark {label} is not the required integer value")
    return value


def _benchmark_sha256(value: object, label: str, expected: str) -> None:
    if (not isinstance(value, str) or re.fullmatch(r"[0-9a-f]{64}", value) is None or
            value != expected):
        raise CheckFailure(f"benchmark {label} does not match the independent PCM oracle")


def validate_benchmark_payload(value: object) -> dict:
    """Validate every closed V1 semantic, resource, and timing result group."""
    result = _benchmark_exact_keys(value, (
        "schema", "execution", "checks", "semantic", "advance_timing",
        "process_peak_rss", "owned_storage_bytes",
    ), "result")
    if result["schema"] != BENCHMARK_RESULT_SCHEMA:
        raise CheckFailure("benchmark result schema is unsupported")

    execution = _benchmark_exact_keys(result["execution"], (
        "warmup_runs", "measured_runs", "fresh_replay_comparisons", "epochs_per_run",
        "epoch_ticks", "measured_ticks", "aggregate_guest_ticks", "advance_calls_total",
        "measured_advance_calls", "sample_bytes", "sample_corpus_bytes", "sample_bytes_limit",
        "sample_count_per_run", "deadline_ms",
    ), "execution")
    for field, expected in {
        "warmup_runs": 1,
        "measured_runs": 3,
        "fresh_replay_comparisons": 3,
        "epochs_per_run": 4,
        "epoch_ticks": 119472,
        "measured_ticks": 1433664,
        "aggregate_guest_ticks": 1911552,
        "advance_calls_total": 16,
        "measured_advance_calls": 12,
        "sample_bytes": BENCHMARK_SAMPLE_BYTES,
        "sample_corpus_bytes": BENCHMARK_SAMPLE_CORPUS_BYTES,
        "sample_bytes_limit": 1048576,
        "sample_count_per_run": BENCHMARK_PCM_SAMPLE_COUNT,
        "deadline_ms": 30000,
    }.items():
        _benchmark_int(execution[field], expected, f"execution.{field}")
    if (execution["sample_bytes"] > execution["sample_bytes_limit"] or
            execution["sample_corpus_bytes"] > execution["sample_bytes_limit"] or
            execution["aggregate_guest_ticks"] > 5000000):
        raise CheckFailure("benchmark execution exceeded its fixed guest-work or sample-storage bound")

    checks = _benchmark_exact_keys(result["checks"], BENCHMARK_CHECK_NAMES, "check inventory")
    if any(check_result is not True for check_result in checks.values()):
        raise CheckFailure("benchmark omitted or failed a named correctness/resource/timing check")

    expected_pcm = benchmark_pcm_sha256()
    semantic = _benchmark_exact_keys(result["semantic"], (
        "sample_encoding", "executions", "fresh_replay",
    ), "semantic results")
    if semantic["sample_encoding"] != "little-endian-s16":
        raise CheckFailure("benchmark PCM sample encoding is not the declared little-endian S16 format")
    executions = semantic["executions"]
    if not isinstance(executions, list) or len(executions) != len(BENCHMARK_EXECUTION_NAMES):
        raise CheckFailure("benchmark must contain exactly one warmup and three measured executions")
    for run_index, (execution_result, expected_name) in enumerate(
            zip(executions, BENCHMARK_EXECUTION_NAMES, strict=True)):
        execution_result = _benchmark_exact_keys(execution_result, (
            "name", "epochs", "audio_sample_count", "audio_sha256",
        ), f"semantic execution {run_index}")
        if execution_result["name"] != expected_name:
            raise CheckFailure("benchmark execution order or name differs from the fixed run schedule")
        _benchmark_int(execution_result["audio_sample_count"], BENCHMARK_PCM_SAMPLE_COUNT,
                       f"semantic {expected_name}.audio_sample_count")
        _benchmark_sha256(execution_result["audio_sha256"],
                          f"semantic {expected_name}.audio_sha256", expected_pcm)
        epochs = execution_result["epochs"]
        if not isinstance(epochs, list) or len(epochs) != 4:
            raise CheckFailure(f"benchmark {expected_name} omitted one or more guest-time epochs")
        for epoch_index, epoch_result in enumerate(epochs):
            epoch_result = _benchmark_exact_keys(epoch_result, (
                "raw_input", "scan_count", "nmi_count", "status", "sound_marker",
                "setup_marker", "frame_number", "tick", "pixel_bytes",
            ), f"semantic {expected_name} epoch {epoch_index}")
            raw_input = epoch_result["raw_input"]
            if (not isinstance(raw_input, list) or len(raw_input) != 4 or
                    any(type(byte) is not int for byte in raw_input) or
                    raw_input != list(BENCHMARK_EXPECTED_RAW[epoch_index])):
                raise CheckFailure(f"benchmark {expected_name} epoch {epoch_index} has false controller RAM")
            expected_epoch = {
                "scan_count": 2 * (epoch_index + 1),
                "nmi_count": 2 * (epoch_index + 1),
                "status": 128,
                "sound_marker": 52,
                "setup_marker": 165,
                "frame_number": 2 * (epoch_index + 1),
                "tick": 119472 * (epoch_index + 1),
                "pixel_bytes": 49152,
            }
            for field, expected in expected_epoch.items():
                _benchmark_int(epoch_result[field], expected,
                               f"semantic {expected_name} epoch {epoch_index}.{field}")

    fresh_replay = _benchmark_exact_keys(semantic["fresh_replay"], (
        "matching_measured_runs", "audio_sample_count", "audio_sha256", "equal",
    ), "fresh replay")
    _benchmark_int(fresh_replay["matching_measured_runs"], 3,
                   "semantic fresh_replay.matching_measured_runs")
    _benchmark_int(fresh_replay["audio_sample_count"], BENCHMARK_PCM_SAMPLE_COUNT,
                   "semantic fresh_replay.audio_sample_count")
    _benchmark_sha256(fresh_replay["audio_sha256"],
                      "semantic fresh_replay.audio_sha256", expected_pcm)
    if fresh_replay["equal"] is not True:
        raise CheckFailure("benchmark fresh replay did not match all measured PCM runs")

    timing = _benchmark_exact_keys(result["advance_timing"], (
        "scope", "total_seconds", "throughput_tstates_per_second", "latency_p50_seconds",
        "latency_p95_seconds", "latency_max_seconds", "latency_samples", "percentile_method",
    ), "advance-only timing")
    if timing["scope"] != "cv_machine_advance only":
        raise CheckFailure("benchmark timing includes work outside cv_machine_advance")
    if timing["percentile_method"] != "nearest-rank":
        raise CheckFailure("benchmark latency percentile method is undeclared")
    _benchmark_int(timing["latency_samples"], 12, "advance_timing.latency_samples")
    timing_values: dict[str, float] = {}
    for field in (
        "total_seconds", "throughput_tstates_per_second", "latency_p50_seconds",
        "latency_p95_seconds", "latency_max_seconds",
    ):
        number = timing[field]
        if (isinstance(number, bool) or not isinstance(number, (int, float)) or
                not math.isfinite(number) or number <= 0):
            raise CheckFailure(f"benchmark timing {field} is nonfinite or nonpositive")
        timing_values[field] = float(number)
    if not (timing_values["latency_p50_seconds"] <= timing_values["latency_p95_seconds"] <=
            timing_values["latency_max_seconds"]):
        raise CheckFailure("benchmark latency percentiles are not ordered")
    expected_throughput = 1433664 / timing_values["total_seconds"]
    if not math.isclose(timing_values["throughput_tstates_per_second"], expected_throughput,
                        rel_tol=1e-6, abs_tol=0.0):
        raise CheckFailure("benchmark throughput does not match the measured guest work/time")

    rss = result["process_peak_rss"]
    if not isinstance(rss, dict):
        raise CheckFailure("benchmark process peak RSS is malformed")
    if set(rss) == {"value", "unit"}:
        if rss["unit"] != "bytes":
            raise CheckFailure("benchmark process peak RSS is not normalized to bytes")
        _benchmark_int(rss["value"], None, "process_peak_rss.value")
        if rss["value"] <= 0:
            raise CheckFailure("benchmark process peak RSS is unavailable or nonpositive")
    elif set(rss) == {"value", "unit", "unavailable_reason"}:
        if (rss["value"] is not None or rss["unit"] is not None or
                rss["unavailable_reason"] not in BENCHMARK_RSS_UNAVAILABLE_REASONS):
            raise CheckFailure("benchmark process peak RSS unavailable form is invalid")
    else:
        raise CheckFailure("benchmark process peak RSS has missing or unexpected fields")
    owned_storage = _benchmark_int(result["owned_storage_bytes"], BENCHMARK_OWNED_STORAGE_BYTES,
                                   "owned_storage_bytes")
    if owned_storage > 1048576:
        raise CheckFailure("benchmark owned storage exceeded the 1 MiB sample-work ceiling")
    return result


def _benchmark_unique_object(pairs: list[tuple[str, object]]) -> dict:
    result = {}
    for key, value in pairs:
        if key in result:
            raise CheckFailure(f"benchmark JSON contains duplicate field {key!r}")
        result[key] = value
    return result


def _benchmark_reject_constant(value: str) -> object:
    raise CheckFailure(f"benchmark JSON contains non-standard numeric value {value}")


def validate_benchmark_output(stdout: str, stderr: str) -> dict:
    if stderr:
        raise CheckFailure("benchmark emitted unexpected stderr")
    lines = stdout.splitlines()
    if len(lines) != 1 or not lines[0].startswith(BENCHMARK_RESULT_PREFIX):
        raise CheckFailure("benchmark must emit exactly one versioned result line")
    payload_text = lines[0][len(BENCHMARK_RESULT_PREFIX):]
    try:
        payload = json.loads(payload_text, object_pairs_hook=_benchmark_unique_object,
                             parse_constant=_benchmark_reject_constant)
    except (json.JSONDecodeError, UnicodeError, ValueError) as error:
        raise CheckFailure("benchmark result line contains malformed JSON") from error
    try:
        return validate_benchmark_payload(payload)
    except CheckFailure:
        raise
    except (KeyError, TypeError, IndexError, OverflowError) as error:
        raise CheckFailure("benchmark result has missing or malformed nested fields") from error


def validate_relay_output(stdout: str, stderr: str, label: str) -> dict:
    if stdout.splitlines() != [RELAY_PROOF] or stderr:
        raise CheckFailure(f"Signal Relay proof missing or invalid for {label}")
    return {"package": label, "status": "passed", "proof": RELAY_PROOF}


def check_source_relay(build: Path) -> dict:
    consumer = build / ("Release/test_relay.exe" if sys.platform == "win32" else "test_relay")
    command = [str(consumer), str(build / "generated/fixtures")]
    positive = run(command, cwd=build)
    proof = validate_relay_output(positive.stdout, positive.stderr, "source")
    controls = []
    for control, diagnostic in zip(RELAY_CONTROLS, (
        "signal relay: title pixel mismatch at 0,0",
        "signal relay: both-score PCM mismatch at sample 0",
    )):
        result = capture_process([*command, f"--{control}"], cwd=build, timeout=60)
        if result.returncode != 1 or result.stdout or result.stderr.splitlines() != [diagnostic]:
            raise CheckFailure(f"Signal Relay {control} control failed for an unexpected reason")
        controls.append(control)
    omitted = run([*command, "--omit-proof"], cwd=build)
    if omitted.stdout or omitted.stderr:
        raise CheckFailure("Signal Relay omit-proof control did not omit just the proof")
    try:
        validate_relay_output(omitted.stdout, omitted.stderr, "omission control")
    except CheckFailure:
        controls.append("omit-proof")
    else:
        raise CheckFailure("Signal Relay accepted a run without proof")
    return {"run": proof, "controls": controls}


def configure_and_run_consumer(consumer_source: Path, fixture: Path, prefix: Path,
                               work: Path, label: str,
                               video_fixture: Path | None = None,
                               input_fixture: Path | None = None,
                               av_fixture: Path | None = None,
                               source_override: Path | None = None,
                               selected_target: str | None = None) -> str | dict:
    if selected_target is not None and (
            not isinstance(selected_target, str) or
            selected_target not in {target for target, _, _ in CONSUMER_TARGETS}):
        raise CheckFailure(f"unknown installed diagnostic target selection: {selected_target!r}")
    del consumer_source, fixture, video_fixture, input_fixture, av_fixture
    data_dir = discover_diagnostic_dir(prefix, work / "data-discovery", label).resolve()
    package_sources = source_override or data_dir / "sources/tests/consumer"
    source_copy = work / "consumer-source"
    build = work / "consumer-build"
    source_copy.mkdir(parents=True)
    for name in CONSUMER_FILES:
        source = package_sources / name
        if not source.is_file():
            raise CheckFailure(f"installed consumer source is missing {name}")
        shutil.copyfile(source, source_copy / name)
    copied = {path.name for path in source_copy.iterdir()}
    if copied != set(CONSUMER_FILES):
        raise CheckFailure("isolated consumer contains unexpected source files")

    package_configs = sorted(prefix.rglob("ColecoLocoConfig.cmake"))
    if len(package_configs) != 1:
        raise CheckFailure(f"installed package config missing for {label} consumer")
    package_dir = package_configs[0].parent
    configure = [
        "cmake", "-S", str(source_copy), "-B", str(build),
        "-DCMAKE_BUILD_TYPE=Release",
        f"-DColecoLoco_DIR={package_dir}",
        f"-DCMAKE_PREFIX_PATH={prefix}",
        "-DCMAKE_FIND_USE_PACKAGE_REGISTRY=FALSE",
        "-DCMAKE_FIND_USE_SYSTEM_PACKAGE_REGISTRY=FALSE",
        "-DCMAKE_FIND_USE_CMAKE_ENVIRONMENT_PATH=FALSE",
    ]
    run(configure, cwd=work)
    if selected_target is None:
        run(["cmake", "--build", str(build)], cwd=work)
        consumers = CONSUMER_TARGETS
    else:
        run(["cmake", "--build", str(build), "--target", selected_target], cwd=work)
        consumers = tuple(item for item in CONSUMER_TARGETS if item[0] == selected_target)
    outputs: dict[str, object] = {}
    for target, fixture_name, result_key in consumers:
        executable_fixture = data_dir if not fixture_name else data_dir / fixture_name
        if not executable_fixture.is_relative_to(prefix.resolve()):
            raise CheckFailure(
                f"installed {result_key} consumer received data outside its prefix: "
                f"{executable_fixture} (prefix {prefix.resolve()})")
        if (not executable_fixture.is_dir() if not fixture_name
                else not executable_fixture.is_file()):
            raise CheckFailure(f"installed {result_key} data is missing from its package prefix")
        executable = build / target
        if sys.platform == "win32":
            executable = build / f"Debug/{target}.exe"
        if not executable.is_file():
            candidates = list(build.rglob(target)) + list(build.rglob(f"{target}.exe"))
            if len(candidates) != 1:
                raise CheckFailure(f"{target} executable missing or ambiguous for {label} run")
            executable = candidates[0]
        result = run([str(executable), str(executable_fixture)], cwd=work)
        if result_key == "ram":
            outputs[result_key] = validate_consumer_output(result.stdout, result.stderr, label)
            outputs["cartridge_result"] = validate_cartridge_consumer_output(
                result.stdout, result.stderr, label)
        elif result_key == "relay":
            outputs["relay_result"] = validate_relay_output(result.stdout, result.stderr, label)
        elif result_key == "boot":
            outputs[result_key] = result.stdout.strip()
            outputs["boot_result"] = validate_boot_consumer_output(result.stdout, result.stderr, label)
        elif result_key == "probe_fixture":
            outputs[result_key] = result.stdout.strip()
            outputs["probe_fixture_result"] = validate_probe_fixture_consumer_output(
                result.stdout, result.stderr, label)
        else:
            if result_key == "video":
                outputs[result_key] = result.stdout.strip()
                outputs["video_result"] = validate_video_consumer_output(
                    result.stdout, result.stderr, label)
                outputs["video_modes_result"] = validate_video_modes_consumer_output(
                    result.stdout, result.stderr, label)
            elif result_key == "input":
                outputs[result_key] = result.stdout.strip()
                outputs["input_result"] = validate_input_consumer_output(
                    result.stdout, result.stderr, label)
            elif result_key == "game":
                outputs[result_key] = result.stdout.strip()
                outputs["game_result"] = validate_game_consumer_output(
                    result.stdout, result.stderr, label)
            else:
                outputs[result_key] = result.stdout.strip()
                outputs["av_result"] = validate_av_consumer_output(
                    result.stdout, result.stderr, label)
    return outputs


def configure_and_run_benchmark(prefix: Path, data_dir: Path, package_sources: Path,
                                work: Path, package_identity: dict) -> dict:
    """Build the optional public-only Release benchmark from an explicit source allowlist."""
    source_copy = work / "benchmark-source"
    build = work / "benchmark-build"
    source_copy.mkdir(parents=True)
    for name in BENCHMARK_CONSUMER_FILES:
        source = (ROOT / "tests/consumer" / name) if name == "benchmark.c" else package_sources / name
        if not source.is_file():
            raise CheckFailure(f"installed benchmark source is missing {name}")
        shutil.copyfile(source, source_copy / name)
    if {path.name for path in source_copy.iterdir()} != set(BENCHMARK_CONSUMER_FILES):
        raise CheckFailure("isolated benchmark consumer contains sources outside its closed allowlist")

    package_configs = sorted(prefix.rglob("ColecoLocoConfig.cmake"))
    if len(package_configs) != 1:
        raise CheckFailure("installed benchmark cannot resolve one package config")
    package_dir = package_configs[0].parent
    configure = [
        "cmake", "-S", str(source_copy), "-B", str(build),
        f"-DColecoLoco_DIR={package_dir}",
        f"-DCMAKE_PREFIX_PATH={prefix}",
        "-DCMAKE_BUILD_TYPE=Release",
        "-DCOLECO_BUILD_BENCHMARK=ON",
        "-DCMAKE_FIND_USE_PACKAGE_REGISTRY=FALSE",
        "-DCMAKE_FIND_USE_SYSTEM_PACKAGE_REGISTRY=FALSE",
        "-DCMAKE_FIND_USE_CMAKE_ENVIRONMENT_PATH=FALSE",
    ]
    run(configure, cwd=work)
    run(["cmake", "--build", str(build), "--config", "Release", "--target",
         "colecoloco_benchmark"], cwd=work, timeout=90)

    executable = build / "colecoloco_benchmark"
    if sys.platform == "win32":
        executable = build / "Release/colecoloco_benchmark.exe"
    if not executable.is_file():
        candidates = list(build.rglob("colecoloco_benchmark")) + list(
            build.rglob("colecoloco_benchmark.exe"))
        if len(candidates) != 1:
            raise CheckFailure("installed benchmark executable is missing or ambiguous")
        executable = candidates[0]

    av_fixture = data_dir / "av.bin"
    if (not av_fixture.is_relative_to(prefix.resolve()) or not av_fixture.is_file()):
        raise CheckFailure("installed benchmark must use the admitted av.bin inside its package prefix")
    fixture_bytes = _bounded_bytes(av_fixture, "installed benchmark av.bin", 32768)
    if len(fixture_bytes) != 32768:
        raise CheckFailure("installed benchmark A/V fixture is not the admitted 32768-byte image")
    benchmark_source = ROOT / "tests/consumer/benchmark.c"
    benchmark_source_bytes = _bounded_bytes(benchmark_source, "benchmark source", MAX_METADATA_BYTES)
    consumer_cmake_bytes = _bounded_bytes(
        package_sources / "CMakeLists.txt", "installed benchmark CMake source", MAX_METADATA_BYTES)
    result = run([str(executable), str(av_fixture)], cwd=work, timeout=30)
    parsed = validate_benchmark_output(result.stdout, result.stderr)
    return {
        "status": "passed",
        "target": "colecoloco_benchmark",
        "cmake_target": "ColecoLoco::core",
        "build_configuration": "Release",
        "package_build_identity": package_identity,
        "fixture": {
            "name": "av.bin",
            "size": len(fixture_bytes),
            "sha256": sha256(fixture_bytes),
        },
        "source": {
            "name": "tests/consumer/benchmark.c",
            "sha256": sha256(benchmark_source_bytes),
            "consumer_cmake_sha256": sha256(consumer_cmake_bytes),
        },
        "result": parsed,
    }


def validate_benchmark_evidence(tracer: dict, build_dir: Path,
                                generated: dict) -> dict:
    """Bind canonical benchmark semantics to the installed package and checked inputs."""
    benchmark = _benchmark_exact_keys(tracer.get("benchmark"), (
        "status", "target", "cmake_target", "build_configuration", "package_build_identity",
        "fixture", "source", "result",
    ), "installed-tracer evidence")
    if (benchmark["status"] != "passed" or
            benchmark["target"] != "colecoloco_benchmark" or
            benchmark["cmake_target"] != "ColecoLoco::core" or
            benchmark["build_configuration"] != "Release"):
        raise CheckFailure("canonical installed benchmark target or configuration is inconsistent")
    package_data = tracer.get("package_data")
    installed = package_data.get("installed") if isinstance(package_data, dict) else None
    if (not isinstance(installed, dict) or
            benchmark["package_build_identity"] != installed.get("identity")):
        raise CheckFailure("canonical benchmark is not bound to the installed package build identity")
    av_artifact = generated.get("artifacts", {}).get("av.bin", {})
    if benchmark["fixture"] != {
            "name": "av.bin", "size": av_artifact.get("size"),
            "sha256": av_artifact.get("sha256")}:
        raise CheckFailure("canonical benchmark did not use the admitted installed A/V fixture")
    payload = installed.get("payload", {})
    installed_cmake = payload.get("sources/tests/consumer/CMakeLists.txt", {})
    source = benchmark["source"]
    if (not isinstance(source, dict) or set(source) != {
            "name", "sha256", "consumer_cmake_sha256"} or
            source.get("name") != "tests/consumer/benchmark.c" or
            source.get("sha256") != sha256(_bounded_bytes(
                ROOT / "tests/consumer/benchmark.c", "benchmark source", MAX_METADATA_BYTES)) or
            not isinstance(installed_cmake, dict) or
            source.get("consumer_cmake_sha256") != installed_cmake.get("sha256")):
        raise CheckFailure("canonical benchmark source or installed consumer recipe identity changed")
    validate_benchmark_payload(benchmark["result"])
    benchmark_path = guard_build_output(
        build_dir, Path("qualification/benchmark.json"), "benchmark result")
    if _load_bounded_json(benchmark_path, "canonical benchmark result") != benchmark:
        raise CheckFailure("canonical standalone benchmark result differs from installed-tracer evidence")
    return benchmark["result"]


def package_tree_map(prefix: Path) -> dict[str, dict[str, object]]:
    """Return a bounded, closed regular-file/directory map for an install prefix."""
    files, directories, total = _walk_regular_payload(prefix)
    if len(files) + len(directories) > MAX_ARCHIVE_ENTRIES:
        raise CheckFailure("installed package exceeds the archive entry-count bound")
    if total > MAX_ARCHIVE_TOTAL_BYTES:
        raise CheckFailure("installed package exceeds the archive aggregate byte bound")
    result: dict[str, dict[str, object]] = {
        relative: {"type": "directory", "size": 0, "sha256": ""}
        for relative in directories
    }
    counted = 0
    for relative in files:
        content = _bounded_bytes(prefix / relative, relative, MAX_ARCHIVE_FILE_BYTES)
        counted += len(content)
        if counted > MAX_ARCHIVE_TOTAL_BYTES:
            raise CheckFailure("installed package exceeds the archive aggregate byte bound")
        result[relative] = {"type": "file", "size": len(content), "sha256": sha256(content)}
    if counted != total:
        raise CheckFailure("installed package changed while its bounded payload map was built")
    return dict(sorted(result.items()))


def _expected_license_files(data_relative: Path) -> set[str]:
    """License paths share the data directory that holds colecoloco/diagnostic."""
    license_dir = data_relative.parents[1] / LICENSE_DIR
    return {(license_dir / name).as_posix() for name in LICENSE_FILES}


def expected_package_tree_map(prefix: Path, include_dir: Path, lib_dir: Path,
                              data_relative: Path, diagnostic_payload: dict) -> dict[str, dict[str, object]]:
    """Close the archive to the public API, one static library, package config, licenses and data."""
    observed = package_tree_map(prefix)
    files = {name for name, record in observed.items() if record["type"] == "file"}
    data_files = {
        (data_relative / name).as_posix()
        for name, record in diagnostic_payload.items()
        if isinstance(record, dict) and record.get("type") == "file"
    }
    cmake_base = (lib_dir / "cmake/ColecoLoco").as_posix()
    cmake_files = {
        f"{cmake_base}/ColecoLocoConfig.cmake",
        f"{cmake_base}/ColecoLocoConfigVersion.cmake",
        f"{cmake_base}/ColecoLocoTargets.cmake",
        f"{cmake_base}/ColecoLocoTargets-release.cmake",
    }
    header = (include_dir / "colecoloco.h").as_posix()
    library = (lib_dir / LIBRARY_FILE_NAME).as_posix()
    if library not in files:
        raise CheckFailure(f"installed package does not contain the static library {library}")
    license_files = _expected_license_files(data_relative)
    expected_files = data_files | cmake_files | license_files | {header, library}
    if files != expected_files:
        raise CheckFailure(
            "installed package closed inventory mismatch: "
            f"missing={sorted(expected_files-files)}, unexpected={sorted(files-expected_files)}")
    expected_directories = {
        parent.as_posix()
        for relative in expected_files
        for parent in Path(relative).parents
        if parent.as_posix() != "."
    }
    observed_directories = {
        name for name, record in observed.items() if record["type"] == "directory"
    }
    if observed_directories != expected_directories:
        raise CheckFailure(
            "installed package directory inventory mismatch: "
            f"missing={sorted(expected_directories-observed_directories)}, "
            f"unexpected={sorted(observed_directories-expected_directories)}")
    return observed


def normalized_package_archive(payload_root: Path,
                               expected: dict[str, dict[str, object]]) -> bytes:
    """Serialize an already admitted prefix with stable POSIX metadata."""
    actual = package_tree_map(payload_root)
    if actual != expected:
        raise CheckFailure("installed package changed before deterministic archive creation")
    if len(expected) > MAX_ARCHIVE_ENTRIES:
        raise CheckFailure("installed package archive exceeds the entry-count bound")
    output = io.BytesIO()
    try:
        with tarfile.open(fileobj=output, mode="w", format=tarfile.USTAR_FORMAT) as archive:
            directories = [name for name, record in expected.items()
                           if record["type"] == "directory"]
            files = [name for name, record in expected.items() if record["type"] == "file"]
            for name in sorted(directories, key=lambda item: (item.count("/"), item)):
                info = tarfile.TarInfo(name)
                info.type = tarfile.DIRTYPE
                info.size = 0
                info.mode = 0o755
                info.uid = 0
                info.gid = 0
                info.uname = ""
                info.gname = ""
                info.mtime = 0
                archive.addfile(info)
            for name in sorted(files):
                content = _bounded_bytes(payload_root / name, name, MAX_ARCHIVE_FILE_BYTES)
                record = expected[name]
                if len(content) != record["size"] or sha256(content) != record["sha256"]:
                    raise CheckFailure(f"installed package changed while archiving {name}")
                info = tarfile.TarInfo(name)
                info.type = tarfile.REGTYPE
                info.size = len(content)
                info.mode = 0o644
                info.uid = 0
                info.gid = 0
                info.uname = ""
                info.gname = ""
                info.mtime = 0
                archive.addfile(info, io.BytesIO(content))
    except (OSError, tarfile.TarError) as error:
        raise CheckFailure(f"could not create normalized package archive: {error}") from error
    result = output.getvalue()
    if len(result) > MAX_ARCHIVE_BYTES:
        raise CheckFailure("normalized package archive exceeds its bounded archive size")
    return result


def preflight_package_archive(archive_bytes: bytes,
                              expected: dict[str, dict[str, object]]) -> dict[str, bytes]:
    """Validate every tar header and payload before returning bytes for any extraction write."""
    if len(archive_bytes) > MAX_ARCHIVE_BYTES:
        raise CheckFailure("package archive exceeds its bounded archive size")
    if len(expected) > MAX_ARCHIVE_ENTRIES:
        raise CheckFailure("expected package map exceeds the archive entry-count bound")
    expected_total = 0
    for name, record in expected.items():
        if (not isinstance(name, str) or not isinstance(record, dict) or
                record.get("type") not in ("file", "directory")):
            raise CheckFailure("expected package payload map is malformed")
        if record["type"] == "file":
            size = record.get("size")
            if not isinstance(size, int) or size < 0 or size > MAX_ARCHIVE_FILE_BYTES:
                raise CheckFailure(f"expected package member exceeds its per-file bound: {name}")
            expected_total += size
        elif record.get("size") != 0:
            raise CheckFailure(f"expected package directory has a nonzero size: {name}")
    if expected_total > MAX_ARCHIVE_TOTAL_BYTES:
        raise CheckFailure("expected package payload exceeds its aggregate byte bound")

    seen: set[str] = set()
    payloads: dict[str, bytes] = {}
    total = 0
    try:
        with tarfile.open(fileobj=io.BytesIO(archive_bytes), mode="r:") as archive:
            while True:
                member = archive.next()
                if member is None:
                    break
                if len(seen) >= MAX_ARCHIVE_ENTRIES:
                    raise CheckFailure("package archive exceeds the entry-count bound")
                name = member.name
                windows_name = PureWindowsPath(name)
                posix_name = Path(name)
                parts = name.split("/")
                if (not name or "\\" in name or "\x00" in name or ":" in name or
                        name.startswith("/") or windows_name.drive or windows_name.is_absolute() or
                        posix_name.is_absolute() or any(part in ("", ".", "..") for part in parts) or
                        PureWindowsPath(name).parts != tuple(parts) or
                        member.pax_headers or member.linkname):
                    raise CheckFailure(f"package archive contains an unsafe member name: {name!r}")
                if name in seen:
                    raise CheckFailure(f"package archive contains a duplicate member: {name}")
                seen.add(name)
                if member.isdir():
                    kind = "directory"
                elif member.isfile():
                    kind = "file"
                else:
                    raise CheckFailure(f"package archive contains a link or special member: {name}")
                record = expected.get(name)
                if not isinstance(record, dict) or record.get("type") != kind:
                    raise CheckFailure(f"package archive contains an unexpected path or type: {name}")
                expected_mode = 0o755 if kind == "directory" else 0o644
                if (member.mode != expected_mode or member.uid != 0 or member.gid != 0 or
                        member.uname != "" or member.gname != "" or member.mtime != 0):
                    raise CheckFailure(f"package archive metadata is not normalized: {name}")
                if kind == "directory":
                    if member.size != 0:
                        raise CheckFailure(f"package archive directory has data: {name}")
                    continue
                if member.size < 0 or member.size > MAX_ARCHIVE_FILE_BYTES:
                    raise CheckFailure(f"package archive member exceeds its per-file bound: {name}")
                if member.size != record.get("size"):
                    raise CheckFailure(f"package archive payload size changed: {name}")
                total += member.size
                if total > MAX_ARCHIVE_TOTAL_BYTES:
                    raise CheckFailure("package archive exceeds its aggregate payload bound")
                stream = archive.extractfile(member)
                if stream is None:
                    raise CheckFailure(f"package archive member has no readable payload: {name}")
                content = stream.read(member.size + 1)
                if (len(content) != member.size or
                        sha256(content) != record.get("sha256")):
                    raise CheckFailure(f"package archive payload digest changed: {name}")
                payloads[name] = content
    except CheckFailure:
        raise
    except (OSError, EOFError, tarfile.TarError) as error:
        raise CheckFailure(f"package archive preflight failed: {error}") from error
    if seen != set(expected):
        raise CheckFailure(
            "package archive member inventory mismatch: "
            f"missing={sorted(set(expected)-seen)}, unexpected={sorted(seen-set(expected))}")
    return payloads


def extract_preflighted_package(payloads: dict[str, bytes], expected: dict[str, dict[str, object]],
                                destination: Path) -> None:
    """Write preflighted members into a new private staging root without tarfile extraction."""
    if destination.exists() or destination.is_symlink():
        raise CheckFailure("package extraction destination is not fresh")
    destination.mkdir(mode=0o700)
    for name, record in sorted(expected.items(), key=lambda item: (item[0].count("/"), item[0])):
        path = destination / name
        if record["type"] == "directory":
            path.mkdir(mode=0o755)
    for name, content in payloads.items():
        path = destination / name
        with path.open("xb") as output:
            output.write(content)
        path.chmod(0o644)
    for name, record in expected.items():
        if record["type"] == "directory":
            (destination / name).chmod(0o755)
    if package_tree_map(destination) != expected:
        raise CheckFailure("extracted package bytes differ from the tested prefix")


def _owned_regular_file(path: Path, label: str) -> bytes:
    try:
        info = path.lstat()
    except OSError as error:
        raise CheckFailure(f"{label} is missing or cannot be inspected") from error
    if not path.is_file() or path.is_symlink():
        raise CheckFailure(f"existing {label} is not a regular owned file")
    if hasattr(os, "getuid") and info.st_uid != os.getuid():
        raise CheckFailure(f"existing {label} is owned by a different user")
    return _bounded_bytes(path, label, MAX_ARCHIVE_BYTES)


def _owned_report_snapshot(path: Path, label: str) -> tuple[bytes, tuple[int, int, int]]:
    """Read a report through one checked inode and return its filesystem identity."""
    try:
        before = path.lstat()
        fd = os.open(path, os.O_RDONLY | getattr(os, "O_NOFOLLOW", 0))
    except OSError as error:
        raise CheckFailure(f"{label} is missing or changed during inspection") from error
    try:
        opened = os.fstat(fd)
        identity = (opened.st_dev, opened.st_ino, opened.st_uid)
        if (not stat.S_ISREG(before.st_mode) or not stat.S_ISREG(opened.st_mode) or
                (before.st_dev, before.st_ino, before.st_uid) != identity):
            raise CheckFailure(f"existing {label} is not the admitted regular file")
        if hasattr(os, "getuid") and opened.st_uid != os.getuid():
            raise CheckFailure(f"existing {label} is owned by a different user")
        with os.fdopen(fd, "rb", closefd=False) as source:
            data = source.read(MAX_ARCHIVE_BYTES + 1)
        after_open = os.fstat(fd)
        after_path = path.lstat()
        if ((after_open.st_dev, after_open.st_ino, after_open.st_uid) != identity or
                (after_path.st_dev, after_path.st_ino, after_path.st_uid) != identity):
            raise CheckFailure(f"{label} changed while being read")
        if len(data) > MAX_ARCHIVE_BYTES or len(data) != after_open.st_size:
            raise CheckFailure(f"{label} changed while being read or exceeds its size bound")
        return data, identity
    except OSError as error:
        raise CheckFailure(f"could not read {label}: {error}") from error
    finally:
        os.close(fd)


def _atomic_create_or_verify(path: Path, content: bytes, label: str) -> None:
    if path.exists() or path.is_symlink():
        if _owned_regular_file(path, label) != content:
            raise CheckFailure(f"existing {label} differs; refusing to replace user data")
        return
    fd, temp_name = tempfile.mkstemp(prefix=".colecoloco-qualification-", dir=path.parent)
    temporary = Path(temp_name)
    try:
        os.fchmod(fd, 0o644)
        with os.fdopen(fd, "wb") as output:
            output.write(content)
            output.flush()
            os.fsync(output.fileno())
        try:
            os.link(temporary, path)
        except FileExistsError:
            if _owned_regular_file(path, label) != content:
                raise CheckFailure(f"existing {label} differs; refusing to replace user data")
    finally:
        temporary.unlink(missing_ok=True)


def _validate_exact_json_value(actual: object, expected: object, description: str) -> None:
    """Compare a JSON value recursively without treating booleans as numbers."""
    if isinstance(expected, dict):
        if type(actual) is not dict or set(actual) != set(expected):
            raise CheckFailure(f"{description} has missing, extra, or malformed keys")
        for key, expected_value in expected.items():
            _validate_exact_json_value(actual[key], expected_value, f"{description}.{key}")
        return
    if isinstance(expected, list):
        if type(actual) is not list or len(actual) != len(expected):
            raise CheckFailure(f"{description} has a missing, extra, or malformed record")
        for index, (actual_value, expected_value) in enumerate(zip(actual, expected, strict=True)):
            _validate_exact_json_value(actual_value, expected_value, f"{description}[{index}]")
        return
    if type(actual) is not type(expected) or actual != expected:
        raise CheckFailure(f"{description} does not match its admitted value")


def _expected_archive_boot_result() -> dict:
    return {
        "package": "archive",
        "status": "passed",
        "proof": "normal-firmware",
        "results": {name: "passed" for name in BOOT_RESULT_NAMES},
        "guest_ticks": {name: 8192 for name in BOOT_TICK_CASES},
    }


def _expected_archive_game_result() -> dict:
    metadata = dict(zip(
        ("scenarios", "initial_fields", "epochs", "guest_ticks", "frames", "samples", "pixel_bytes"),
        GAME_RESULT_METADATA,
        strict=True,
    ))
    return {
        "package": "archive",
        "status": "passed",
        **metadata,
        "scenario_names": list(GAME_SCENARIO_NAMES),
        "scenario_scripts": [
            {"name": name, "script": script, "epochs": epochs, "ticks": ticks,
             "frames": frames, "samples": samples, "status": "passed"}
            for name, script, epochs, ticks, frames, samples in GAME_SCENARIO_RESULT_METADATA
        ],
        "replay_scenarios": list(GAME_REPLAY_SCENARIO_NAMES),
        "replay_schedules": list(GAME_REPLAY_SCHEDULE_NAMES),
        "replay_results": [
            {"scenario": record[0], "schedule": record[1], "ticks": record[2],
             "frames": record[3], "samples": record[4], "blocks": record[5],
             "empty_blocks": record[6], "status": "passed"}
            for record in GAME_REPLAY_RESULT_METADATA
        ],
        "groups": {name: "passed" for name in GAME_RESULT_NAMES},
        "counter_rollover": {
            "seed": "fffc", "field2": "fffe", "field3": "ffff", "field4": "0000",
            "title_fields": 4, "final": "0000", "status": "passed",
        },
        "proof": GAME_PROOF,
    }


def _validate_archive_av_result(result: object) -> None:
    top_keys = {
        "package", "status", "samples", "frame_number", "guest_ticks", "scans",
        "nmi_count", "pixel_bytes", "proof", "audio",
    }
    if type(result) is not dict or set(result) != top_keys:
        raise CheckFailure("archive A/V proof has missing, extra, or malformed keys")
    if (result.get("package") != "archive" or result.get("status") != "passed" or
            result.get("proof") != AV_CONSUMER_SUCCESS):
        raise CheckFailure("archive A/V proof has the wrong package namespace or proof marker")
    expected_top_numbers = {
        "samples": 1602, "frame_number": 2, "guest_ticks": 119472,
        "scans": 2, "nmi_count": 2, "pixel_bytes": 49152,
    }
    for key, expected in expected_top_numbers.items():
        value = result.get(key)
        if type(value) is not int or value != expected:
            raise CheckFailure(f"archive A/V proof has invalid {key}")

    audio = result.get("audio")
    audio_keys = {
        "status", "sample_rate_hz", "format", "replay_runs", "samples_per_run",
        "final_tick", "frame_number", "nmi_count", "literal_cases", "public_contracts",
        "guest_ticks", "corpus_bytes", "proof",
    }
    if type(audio) is not dict or set(audio) != audio_keys:
        raise CheckFailure("archive A/V replay proof has missing, extra, or malformed keys")
    expected_audio_numbers = {
        "sample_rate_hz": 48000, "format": 1, "replay_runs": 5,
        "samples_per_run": 6408, "final_tick": 477888, "frame_number": 8,
        "nmi_count": 8, "literal_cases": 5, "public_contracts": 1,
    }
    if audio.get("status") != "passed" or audio.get("proof") != AV_AUDIO_SUCCESS:
        raise CheckFailure("archive A/V replay proof is incomplete")
    for key, expected in expected_audio_numbers.items():
        value = audio.get(key)
        if type(value) is not int or value != expected:
            raise CheckFailure(f"archive A/V replay proof has invalid {key}")
    for key, expected in (("guest_ticks", AV_AUDIO_GUEST_TICKS),
                          ("corpus_bytes", AV_AUDIO_CORPUS_BYTES)):
        value = audio.get(key)
        if type(value) is not int or value != expected:
            raise CheckFailure(f"archive A/V replay proof has invalid {key}")


def _expected_archive_cartridge_result() -> dict:
    return {
        "package": "archive",
        "status": "passed",
        "sizes": 4,
        "admitted": [8192, 16384, 24576, 32768],
        "refused": 0,
        "capability_bits": [5, 6, 7, 8],
    }


def _expected_archive_video_modes_result() -> dict:
    return {
        "package": "archive",
        "status": "passed",
        "sprite_status_first": 100,
        "sprite_status_second": 4,
        "sprite_row": 32,
        "graphics_ii_rows": 6,
        "proof": "sprite-status-and-graphics-ii:passed",
    }


def _validate_archive_roundtrip(roundtrip: object, software_version: str, prior: bool = False) -> None:
    base_keys = {
        "status", "boot_result", "game_result", "av_result", "controls", "duration_seconds",
    }
    if software_version == "0.1.0":
        expected_keys = base_keys
    elif software_version in ("0.2.0", "0.3.0", "0.4.0", "0.5.0", "0.6.0", "0.7.0", "0.8.0"):
        expected_keys = base_keys | {"cartridge_result", "video_modes_result"}
    else:
        raise CheckFailure(f"archive round-trip software version is not admitted: {software_version!r}")
    if type(roundtrip) is not dict or set(roundtrip) != expected_keys:
        raise CheckFailure("archive round-trip proof has missing, extra, or malformed keys")
    if roundtrip.get("status") != "passed":
        raise CheckFailure("archive round-trip proof is not passed")
    _validate_exact_json_value(roundtrip["boot_result"], _expected_archive_boot_result(),
                               "archive boot proof")
    _validate_exact_json_value(roundtrip["game_result"], _expected_archive_game_result(),
                               "archive game proof")
    _validate_archive_av_result(roundtrip["av_result"])
    _validate_exact_json_value(
        roundtrip["controls"], {name: "passed" for name in PACKAGE_ARCHIVE_CONTROL_NAMES},
        "archive refusal controls")
    if software_version in ("0.2.0", "0.3.0", "0.4.0", "0.5.0", "0.6.0", "0.7.0", "0.8.0"):
        old = _expected_archive_cartridge_result() | {"refused": 12288}  # before sizes 1..32768
        _validate_exact_json_value(roundtrip["cartridge_result"], old if prior and roundtrip[
                                   "cartridge_result"] == old else _expected_archive_cartridge_result(),
                                   "archive cartridge proof")
        _validate_exact_json_value(roundtrip["video_modes_result"],
                                   _expected_archive_video_modes_result(),
                                   "archive video-mode proof")
    duration = roundtrip.get("duration_seconds")
    if (type(duration) not in (int, float) or
            not math.isfinite(duration) or duration <= 0):
        raise CheckFailure("archive round-trip duration must be finite, positive numeric evidence")


def _validate_package_target(target: object) -> dict:
    target_keys = {
        "target_os", "target_architecture", "compiler_id", "compiler_version",
        "generator", "configuration", "cmake_version",
    }
    if (type(target) is not dict or set(target) != target_keys or
            any(type(value) is not str or not value.strip() for value in target.values())):
        raise CheckFailure("package archive target provenance is incomplete")
    safe_target = re.compile(r"^[A-Za-z0-9_.+-]+$")
    if (not safe_target.fullmatch(target["target_os"]) or
            not safe_target.fullmatch(target["target_architecture"])):
        raise CheckFailure("package archive target identity cannot safely name its artifact")
    return target


def _validate_archive_payload_map(payload: object) -> dict:
    if type(payload) is not dict or not payload or len(payload) > MAX_ARCHIVE_ENTRIES:
        raise CheckFailure("package archive payload map is missing or exceeds its entry bound")
    aggregate = 0
    for name, item in payload.items():
        if (type(name) is not str or not name or "\\" in name or name.startswith("/") or
                PureWindowsPath(name).drive or any(part in ("", ".", "..") for part in name.split("/"))):
            raise CheckFailure("package archive payload map contains an unsafe path")
        if type(item) is not dict or set(item) != {"type", "size", "sha256"}:
            raise CheckFailure("package archive payload record is malformed")
        kind = item.get("type")
        size = item.get("size")
        digest = item.get("sha256")
        if type(size) is not int or size < 0:
            raise CheckFailure("package archive payload size is not an integer")
        if kind == "directory":
            if size != 0 or digest != "":
                raise CheckFailure("package archive directory payload record is malformed")
        elif kind == "file":
            if (size > MAX_ARCHIVE_FILE_BYTES or type(digest) is not str or
                    not re.fullmatch(r"[0-9a-f]{64}", digest)):
                raise CheckFailure("package archive file payload record is malformed")
            aggregate += size
        else:
            raise CheckFailure("package archive payload has an unknown entry type")
    if aggregate > MAX_ARCHIVE_TOTAL_BYTES:
        raise CheckFailure("package archive payload exceeds its aggregate byte bound")
    return payload


def _validate_archive_payload_shape(payload: dict, expected_payload: dict,
                                    allowed_missing: set[str] | tuple[str, ...] = (),
                                    allowed_extra: set[str] | tuple[str, ...] = ()) -> None:
    _validate_archive_payload_map(expected_payload)
    payload_keys = set(payload)
    expected_keys = set(expected_payload)
    # A prior report may omit exactly the allowed new artifacts, but it may also
    # already contain them when it was written after their introduction. Every
    # prior path must still exist in the current tree unless it is a retired
    # fixture, and only allowed paths may be absent.
    if (not (payload_keys - expected_keys) <= set(allowed_extra) or
            not (expected_keys - payload_keys) <= set(allowed_missing)):
        raise CheckFailure("previous package qualification payload has an unexpected path inventory")
    for name, item in payload.items():
        if name not in expected_payload:
            continue
        if item["type"] != expected_payload[name]["type"]:
            raise CheckFailure("previous package qualification payload has an unexpected path type")


ALLOWED_PRIOR_VERSIONS = ("0.1.0", "0.2.0", "0.3.0", "0.4.0", "0.5.0", "0.6.0", "0.7.0", "0.8.0")


def _expected_archive_name(target: dict, digest: str, version: str) -> str:
    return (f"colecoloco-{version}-{target['target_os']}-{target['target_architecture']}-"
            f"{digest[:16]}.tar")


def validate_existing_qualification_report(report_path: Path, qualification: Path,
                                          observed_target: dict,
                                          expected_payload: dict | None = None
                                          ) -> tuple[int, int, int, str] | None:
    """Authorize pointer replacement only for a fully validated owned legacy/current report."""
    if not report_path.exists() and not report_path.is_symlink():
        return None
    raw, identity = _owned_report_snapshot(report_path, "package qualification package.json")
    try:
        previous = json.loads(raw, object_pairs_hook=_unique_json_object)
    except (ValueError, UnicodeDecodeError) as error:
        raise CheckFailure("existing package qualification package.json is malformed") from error
    report_keys = {
        "schema", "software_version", "archive", "archive_sha256", "archive_bytes",
        "observed_target", "payload", "roundtrip",
    }
    if (type(previous) is not dict or set(previous) != report_keys or
            type(previous.get("schema")) is not int or previous["schema"] not in (1, 2) or
            previous.get("software_version") not in ALLOWED_PRIOR_VERSIONS):
        raise CheckFailure("existing package qualification package.json does not prove ownership")
    version = previous["software_version"]
    target = _validate_package_target(previous.get("observed_target"))
    if target != observed_target:
        raise CheckFailure("existing package qualification package.json does not prove ownership")
    payload = _validate_archive_payload_map(previous.get("payload"))
    if expected_payload is not None:
        allowed_missing = {key for key in expected_payload
                           if PurePosixPath(key).name in POST_QUALIFICATION_FIXTURE_IMAGES}
        allowed_missing |= {
            key for key in expected_payload if PurePosixPath(key).name in
            ("signal-relay.bin", "signal-relay.md", "relay.c", "probe_fixtures.c")
        }
        if version == "0.1.0":
            allowed_missing |= {key for key in expected_payload
                                if PurePosixPath(key).name in MULTI_SIZE_FIXTURE_IMAGES}
        allowed_extra = {key for key in payload
                         if PurePosixPath(key).name in RETIRED_FIXTURE_IMAGES}
        _validate_archive_payload_shape(payload, expected_payload, allowed_missing, allowed_extra)
    digest = previous.get("archive_sha256")
    archive_size = previous.get("archive_bytes")
    archive_name = previous.get("archive")
    if (type(digest) is not str or not re.fullmatch(r"[0-9a-f]{64}", digest) or
            type(archive_size) is not int or archive_size <= 0 or
            type(archive_name) is not str or
            archive_name != _expected_archive_name(target, digest, version)):
        raise CheckFailure("existing package qualification package.json has invalid artifact identity")
    if previous["schema"] == 1:
        roundtrip = previous.get("roundtrip")
        if (type(roundtrip) is not dict or set(roundtrip) != {"status", "av_result"} or
                roundtrip.get("status") != "passed"):
            raise CheckFailure("existing schema-1 package qualification proof is malformed")
        _validate_archive_av_result(roundtrip["av_result"])
    else:
        _validate_archive_roundtrip(previous.get("roundtrip"), version, prior=True)
    previous_archive = _owned_regular_file(qualification / archive_name,
                                           "previous package qualification archive")
    if len(previous_archive) != archive_size or sha256(previous_archive) != digest:
        raise CheckFailure("existing package qualification archive does not match package.json")
    preflight_package_archive(previous_archive, payload)
    return (*identity, sha256(raw))


def atomic_write_report(path: Path, content: bytes, *,
                        replace_admission: tuple[int, int, int, str] | None) -> None:
    """Replace only the exact owned report bytes and inode admitted by validation."""
    prior = None
    if replace_admission is not None:
        try:
            current_bytes, current_identity = _owned_report_snapshot(
                path, "previous qualification report")
        except CheckFailure as error:
            raise CheckFailure("previous qualification report changed before atomic replacement") from error
        if (current_identity != replace_admission[:3] or
                sha256(current_bytes) != replace_admission[3]):
            raise CheckFailure("previous qualification report changed before atomic replacement")
        prior = replace_admission
    fd, temp_name = tempfile.mkstemp(prefix=".colecoloco-package-report-", dir=path.parent)
    temporary = Path(temp_name)
    try:
        os.fchmod(fd, 0o644)
        with os.fdopen(fd, "wb") as output:
            output.write(content)
            output.flush()
            os.fsync(output.fileno())
        if prior is None:
            try:
                os.link(temporary, path)
            except FileExistsError as error:
                raise CheckFailure("package qualification report appeared during atomic creation") from error
        else:
            try:
                current_bytes, current_identity = _owned_report_snapshot(
                    path, "previous qualification report")
            except CheckFailure as error:
                raise CheckFailure("previous qualification report changed before atomic replacement") from error
            if (current_identity != prior[:3] or sha256(current_bytes) != prior[3]):
                raise CheckFailure("previous qualification report changed before atomic replacement")
            os.replace(temporary, path)
    finally:
        temporary.unlink(missing_ok=True)


def extracted_package_refusal_controls(data_dir: Path, prefix: Path, build_dir: Path,
                                       cache: dict[str, str], generated: dict,
                                       generated_manifest_bytes: bytes,
                                       admitted_payload: dict) -> dict[str, str]:
    """Prove missing/changed extracted game inputs refuse and restore before launch."""
    cases = (
        ("missing_image", "gem-grid.bin", "missing", "missing=['gem-grid.bin']",
         MAX_DIAGNOSTIC_BYTES),
        ("changed_image", "gem-grid.bin", "changed",
         "image differs from independent fixture admission: gem-grid.bin", MAX_DIAGNOSTIC_BYTES),
        ("missing_game_oracle", "sources/tests/consumer/game.c", "missing",
         "missing=['sources/tests/consumer/game.c']", MAX_METADATA_BYTES),
        ("changed_game_oracle", "sources/tests/consumer/game.c", "changed",
         "installed source recipe differs from its admitted source: sources/tests/consumer/game.c",
         MAX_METADATA_BYTES),
        ("missing_game_rules", "docs/gem-grid.md", "missing",
         "missing=['docs/gem-grid.md']", MAX_METADATA_BYTES),
        ("changed_game_rules", "docs/gem-grid.md", "changed",
         "installed source recipe differs from its admitted source: docs/gem-grid.md",
         MAX_METADATA_BYTES),
    )
    outcomes: dict[str, str] = {}
    for name, relative, mutation, expected_error, limit in cases:
        path = data_dir / relative
        original = _bounded_bytes(path, relative, limit)
        try:
            if mutation == "missing":
                path.unlink()
            elif relative == "gem-grid.bin":
                path.write_bytes(bytes([original[0] ^ 1]) + original[1:])
            else:
                path.write_bytes(original + b"\npackage archive refusal control\n")
            try:
                verify_installed_diagnostic(
                    data_dir, prefix, build_dir, cache, generated, generated_manifest_bytes)
            except CheckFailure as error:
                if expected_error not in str(error):
                    raise CheckFailure(
                        f"extracted {name} control failed for an unexpected admission reason") from error
            else:
                raise CheckFailure(f"extracted {name} control did not refuse the mutated package")
            outcomes[name] = "passed"
        finally:
            path.write_bytes(original)

    restored = verify_installed_diagnostic(
        data_dir, prefix, build_dir, cache, generated, generated_manifest_bytes)
    if restored.get("status") != "passed" or restored.get("payload") != admitted_payload:
        raise CheckFailure("extracted package did not readmit its exact restored payload")
    if tuple(outcomes) != PACKAGE_ARCHIVE_CONTROL_NAMES:
        raise CheckFailure("extracted package refusal-control inventory is incomplete")
    return outcomes


def package_archive_roundtrip(build_dir: Path, relocated_prefix: Path,
                              include_dir: Path, lib_dir: Path,
                              data_relative: Path, diagnostic_payload: dict,
                              identity: dict, cache: dict[str, str], generated: dict,
                              generated_manifest_bytes: bytes) -> dict:
    """Retain the exact relocated archive and prove extracted boot, play, and A/V."""
    roundtrip_started = time.perf_counter()
    expected = expected_package_tree_map(relocated_prefix, include_dir, lib_dir,
                                         data_relative, diagnostic_payload)
    archive_bytes = normalized_package_archive(relocated_prefix, expected)
    extracted_payloads = preflight_package_archive(archive_bytes, expected)
    archive_digest = sha256(archive_bytes)
    target_os = identity.get("target_os")
    target_arch = identity.get("target_architecture")
    safe_target = re.compile(r"^[A-Za-z0-9_.+-]+$")
    if (not isinstance(target_os, str) or not safe_target.fullmatch(target_os) or
            not isinstance(target_arch, str) or not safe_target.fullmatch(target_arch)):
        raise CheckFailure("observed target identity cannot safely name the local qualification artifact")
    base_name = f"colecoloco-{SOFTWARE_VERSION}-{target_os}-{target_arch}-{archive_digest[:16]}"
    archive_name = base_name + ".tar"
    archive_relative = f"qualification/{archive_name}"
    report_relative = "qualification/package.json"
    observed_target = {
        key: identity[key]
        for key in ("target_os", "target_architecture", "compiler_id", "compiler_version",
                    "generator", "configuration", "cmake_version")
    }
    stage_name = tempfile.mkdtemp(prefix=".colecoloco-package-roundtrip-", dir=build_dir)
    stage = Path(stage_name)
    try:
        stage_info = stage.stat()
        if hasattr(os, "getuid") and stage_info.st_uid != os.getuid():
            raise CheckFailure("package extraction staging directory is not owned by the current user")
        extracted_prefix = stage / "prefix"
        extract_preflighted_package(extracted_payloads, expected, extracted_prefix)
        assert_no_source_build_leak(extracted_prefix, build_dir)
        verify_installed_public_surface(extracted_prefix, include_dir, lib_dir)
        extracted_data = discover_diagnostic_dir(extracted_prefix, stage / "data-probe", "archive")
        if extracted_data.relative_to(extracted_prefix.resolve()) != data_relative:
            raise CheckFailure("extracted package resolved its diagnostic directory outside the expected relative path")
        extracted_admission = verify_installed_diagnostic(
            extracted_data, extracted_prefix, build_dir, cache, generated, generated_manifest_bytes)
        if extracted_admission.get("payload") != diagnostic_payload:
            raise CheckFailure("extracted diagnostic data differs from the exact tested prefix")
        controls = extracted_package_refusal_controls(
            extracted_data, extracted_prefix, build_dir, cache, generated,
            generated_manifest_bytes, diagnostic_payload)
        consumer_output = configure_and_run_consumer(
            extracted_data / "sources/tests/consumer", extracted_data / "cartridge.bin",
            extracted_prefix, stage / "all-consumers", "archive",
            source_override=extracted_data / "sources/tests/consumer")
        if type(consumer_output) is not dict:
            raise CheckFailure("archive extracted consumers did not return structured results")
        roundtrip = {
            "status": "passed",
            "boot_result": consumer_output.get("boot_result"),
            "game_result": consumer_output.get("game_result"),
            "av_result": consumer_output.get("av_result"),
            "cartridge_result": consumer_output.get("cartridge_result"),
            "video_modes_result": consumer_output.get("video_modes_result"),
            "controls": controls,
            "duration_seconds": time.perf_counter() - roundtrip_started,
        }
        _validate_archive_roundtrip(roundtrip, SOFTWARE_VERSION)
    finally:
        shutil.rmtree(stage)

    report = {
        "schema": 2,
        "software_version": SOFTWARE_VERSION,
        "archive": archive_name,
        "archive_sha256": archive_digest,
        "archive_bytes": len(archive_bytes),
        "observed_target": observed_target,
        "payload": expected,
        "roundtrip": roundtrip,
    }
    report_bytes = (json.dumps(report, indent=2, sort_keys=True) + "\n").encode("utf-8")
    qualification = guard_build_output(build_dir, Path("qualification"), "package qualification artifacts")
    if qualification.exists():
        if qualification.is_symlink() or not qualification.is_dir():
            raise CheckFailure("existing package qualification destination is not a regular directory")
        if hasattr(os, "getuid") and qualification.stat().st_uid != os.getuid():
            raise CheckFailure("existing package qualification directory is owned by a different user")
    else:
        qualification.mkdir(mode=0o755)
    archive_path = qualification / archive_name
    report_path = qualification / "package.json"
    replace_admission = validate_existing_qualification_report(
        report_path, qualification, observed_target, expected)
    _atomic_create_or_verify(archive_path, archive_bytes, "package qualification archive")
    atomic_write_report(report_path, report_bytes, replace_admission=replace_admission)
    return {
        "status": "passed", "archive": archive_relative, "report": report_relative,
        "archive_sha256": archive_digest, "archive_bytes": len(archive_bytes),
        "software_version": SOFTWARE_VERSION, "observed_target": observed_target,
        "payload": expected,
        "boot_result": roundtrip["boot_result"],
        "game_result": roundtrip["game_result"],
        "av_result": roundtrip["av_result"],
        "cartridge_result": roundtrip["cartridge_result"],
        "video_modes_result": roundtrip["video_modes_result"],
        "controls": roundtrip["controls"],
        "duration_seconds": roundtrip["duration_seconds"],
    }


def verify_package_archive_artifact(build_dir: Path, archive_record: dict,
                                    data_relative: Path, diagnostic_payload: dict,
                                    include_dir: Path, lib_dir: Path) -> None:
    """Reopen the retained local artifact and check its report, closed paths and hashes."""
    record_keys = {
        "status", "archive", "report", "archive_sha256", "archive_bytes", "software_version",
        "observed_target", "payload", "boot_result", "game_result", "av_result",
        "cartridge_result", "video_modes_result", "controls", "duration_seconds",
    }
    if (type(archive_record) is not dict or set(archive_record) != record_keys or
            archive_record.get("status") != "passed" or
            archive_record.get("software_version") != SOFTWARE_VERSION):
        raise CheckFailure("installed package archive round-trip evidence is malformed")
    archive_ref = archive_record.get("archive")
    report_ref = archive_record.get("report")
    expected_target = _validate_package_target(archive_record.get("observed_target"))
    digest = archive_record.get("archive_sha256")
    archive_size = archive_record.get("archive_bytes")
    if (type(digest) is not str or not re.fullmatch(r"[0-9a-f]{64}", digest) or
            type(archive_size) is not int or archive_size <= 0 or
            archive_ref != f"qualification/{_expected_archive_name(expected_target, digest, SOFTWARE_VERSION)}" or
            report_ref != "qualification/package.json"):
        raise CheckFailure("installed package archive paths are not bounded relative qualification paths")
    payload = _validate_archive_payload_map(archive_record.get("payload"))
    _validate_archive_payload_map(diagnostic_payload)
    archive_files = {name for name, item in payload.items() if item["type"] == "file"}
    data_files = {
        (data_relative / name).as_posix()
        for name in diagnostic_payload
    }
    for name, item in diagnostic_payload.items():
        if payload.get((data_relative / name).as_posix()) != item:
            raise CheckFailure("retained archive data differs from the exact admitted diagnostic payload")
    cmake_base = (lib_dir / "cmake/ColecoLoco").as_posix()
    cmake_files = {
        f"{cmake_base}/ColecoLocoConfig.cmake",
        f"{cmake_base}/ColecoLocoConfigVersion.cmake",
        f"{cmake_base}/ColecoLocoTargets.cmake",
        f"{cmake_base}/ColecoLocoTargets-release.cmake",
    }
    expected_files = data_files | cmake_files | _expected_license_files(data_relative) | {
        (include_dir / "colecoloco.h").as_posix(), (lib_dir / LIBRARY_FILE_NAME).as_posix()}
    expected_directories = {
        parent.as_posix()
        for relative in expected_files
        for parent in Path(relative).parents
        if parent.as_posix() != "."
    }
    actual_directories = {name for name, item in payload.items() if item["type"] == "directory"}
    if (archive_files != expected_files or
            actual_directories != expected_directories or
            len(payload) != len(archive_files) + len(actual_directories)):
        raise CheckFailure("retained archive payload inventory is not the closed installed package")
    archive_path = guard_build_output(build_dir, Path(archive_ref), "package qualification archive")
    report_path = guard_build_output(build_dir, Path(report_ref), "package qualification report")
    archive_bytes = _owned_regular_file(archive_path, "package qualification archive")
    if len(archive_bytes) != archive_size or sha256(archive_bytes) != digest:
        raise CheckFailure("retained package archive size or digest changed")
    roundtrip = {
        "status": archive_record["status"],
        "boot_result": archive_record["boot_result"],
        "game_result": archive_record["game_result"],
        "av_result": archive_record["av_result"],
        "cartridge_result": archive_record["cartridge_result"],
        "video_modes_result": archive_record["video_modes_result"],
        "controls": archive_record["controls"],
        "duration_seconds": archive_record["duration_seconds"],
    }
    _validate_archive_roundtrip(roundtrip, archive_record["software_version"])
    report = _load_bounded_json(report_path, "package qualification report")
    expected_report = {
        "schema": 2,
        "software_version": SOFTWARE_VERSION,
        "archive": Path(archive_ref).name,
        "archive_sha256": digest,
        "archive_bytes": archive_size,
        "observed_target": expected_target,
        "payload": payload,
        "roundtrip": roundtrip,
    }
    _validate_exact_json_value(report, expected_report, "retained package qualification report")
    preflight_package_archive(archive_bytes, payload)


def installed_tracer(build_dir: Path, install_prefix: Path | None, fixture: Path,
                     consumer_source: Path, evidence_path: Path | None,
                     video_fixture: Path | None = None,
                     input_fixture: Path | None = None,
                     av_fixture: Path | None = None,
                     benchmark_enabled: bool = False) -> dict:
    build_dir = validate_build_dir(build_dir)
    validate_legacy_install_prefix(build_dir, install_prefix)
    if evidence_path is not None:
        evidence_path = guard_build_output(build_dir, evidence_path, "installed tracer evidence")
    fixture = guard_build_output(build_dir, fixture, "generated cartridge fixture")
    if not fixture.is_file():
        raise CheckFailure("generated cartridge fixture is missing")
    if video_fixture is not None:
        video_fixture = guard_build_output(build_dir, video_fixture, "generated video fixture")
        if not video_fixture.is_file():
            raise CheckFailure("generated video fixture is missing")
    if input_fixture is not None:
        input_fixture = guard_build_output(build_dir, input_fixture, "generated input fixture")
        if not input_fixture.is_file():
            raise CheckFailure("generated input fixture is missing")
    else:
        raise CheckFailure("installed tracer needs a generated input fixture")
    if av_fixture is not None:
        av_fixture = guard_build_output(build_dir, av_fixture, "generated A/V fixture")
        if not av_fixture.is_file():
            raise CheckFailure("generated A/V fixture is missing")
    else:
        raise CheckFailure("installed tracer needs a generated A/V fixture")
    cache = read_cmake_cache(build_dir)
    generated_manifest_bytes = _bounded_bytes(
        build_dir / "generated/fixtures/manifest.generated.json", "generated fixture manifest")
    try:
        generated_manifest = json.loads(generated_manifest_bytes)
    except json.JSONDecodeError as error:
        raise CheckFailure("generated fixture manifest is malformed JSON") from error

    benchmark_result = None
    with tempfile.TemporaryDirectory(prefix=".colecoloco-installed-tracer-", dir=build_dir) as stage_name:
        stage = Path(stage_name)
        prefix = stage / "installed-prefix"
        include_dir = relative_install_dir(cache.get("CMAKE_INSTALL_INCLUDEDIR"),
                                           "CMAKE_INSTALL_INCLUDEDIR", prefix)
        lib_dir = relative_install_dir(cache.get("CMAKE_INSTALL_LIBDIR"),
                                       "CMAKE_INSTALL_LIBDIR", prefix)
        configured_data_dir = cache.get("CMAKE_INSTALL_DATADIR") or cache.get("CMAKE_INSTALL_DATAROOTDIR")
        data_base = relative_install_dir(configured_data_dir,
                                         "CMAKE_INSTALL_DATADIR", prefix)
        run(["cmake", "--install", str(build_dir), "--prefix", str(prefix)], cwd=ROOT)
        assert_no_source_build_leak(prefix, build_dir)
        verify_installed_public_surface(prefix, include_dir, lib_dir)
        installed_data_dir = discover_diagnostic_dir(prefix, stage / "data-probe", "installed")
        expected_relative_data = data_base / "colecoloco/diagnostic"
        if installed_data_dir.relative_to(prefix.resolve()) != expected_relative_data:
            raise CheckFailure("installed data directory does not honor the configured GNUInstallDirs path")
        package_data = verify_installed_diagnostic(
            installed_data_dir, prefix, build_dir, cache, generated_manifest,
            generated_manifest_bytes)
        incremental_probe = copied_source_incremental_probe(build_dir, stage / "incremental-probe")
        version_cases = version_compatibility_controls(prefix, stage / "version-controls")
        package_integrity = installed_package_integrity_controls(
            prefix, installed_data_dir, stage / "package-integrity", build_dir, cache,
            generated_manifest, generated_manifest_bytes)

        work_root = stage
        archive_result = None
        with quarantine_generated_fixtures(build_dir):
            if fixture.exists() or video_fixture.exists() or input_fixture.exists() or av_fixture.exists():
                raise CheckFailure("original generated fixtures remain visible during installed runtime proof")
            installed_output = configure_and_run_consumer(
                consumer_source, fixture, prefix, work_root / "installed", "installed",
                video_fixture, input_fixture, av_fixture)
            if any(path.exists() for path in (fixture, video_fixture, input_fixture, av_fixture)):
                raise CheckFailure("installed runtime regenerated source-tree fixture paths")
            control_result = run([
                sys.executable,
                str(ROOT / "tests/test_runner.py"),
                "--consumer-controls",
                "--install-prefix", str(prefix),
                "--fixture", str(fixture),
                "--video-fixture", str(video_fixture),
                "--input-fixture", str(input_fixture),
                "--av-fixture", str(av_fixture),
                "--consumer-source", str(consumer_source),
                "--work-dir", str(work_root / "consumer-controls"),
            ], cwd=ROOT, timeout=120)
            consumer_controls = parse_evidence_records(control_result.stdout)
            validate_evidence_records(consumer_controls, (
                "control.wrong_oracle", "control.missing_output",
                "control.wrong_pixel", "control.missing_frame",
                "control.wrong_input", "control.missing_input",
                "control.wrong_audio", "control.missing_audio",
                "control.wrong_boot_oracle", "control.missing_boot_output",
                "control.game_wrong_state", "control.game_wrong_input",
                "control.game_wrong_pixel", "control.game_wrong_audio",
                "control.game_missing_proof",
                "control.cartridge_wrong_extent", "control.cartridge_wrong_size"))
            print(control_result.stdout, end="")
            if benchmark_enabled:
                benchmark_result = configure_and_run_benchmark(
                    prefix, installed_data_dir,
                    installed_data_dir / "sources/tests/consumer",
                    work_root / "benchmark", package_data["identity"])
                print("EVIDENCE benchmark.correctness:passed")
            relocated = work_root / "relocated-prefix"
            shutil.move(str(prefix), str(relocated))
            assert_no_source_build_leak(relocated, build_dir)
            verify_installed_public_surface(relocated, include_dir, lib_dir)
            relocated_data_dir = discover_diagnostic_dir(relocated, stage / "relocated-data-probe", "relocated")
            if relocated_data_dir.relative_to(relocated.resolve()) != expected_relative_data:
                raise CheckFailure("relocated data directory did not recalculate from the moved prefix")
            relocated_package_data = verify_installed_diagnostic(
                relocated_data_dir, relocated, build_dir, cache, generated_manifest,
                generated_manifest_bytes)
            if package_data["payload"] != relocated_package_data["payload"]:
                raise CheckFailure("installed diagnostic payload changed during prefix relocation")
            relocated_output = configure_and_run_consumer(
                consumer_source, fixture, relocated, work_root / "relocated", "relocated",
                video_fixture, input_fixture, av_fixture)
            if any(path.exists() for path in (fixture, video_fixture, input_fixture, av_fixture)):
                raise CheckFailure("relocated runtime regenerated source-tree fixture paths")
            archive_result = package_archive_roundtrip(
                build_dir, relocated, include_dir, lib_dir, expected_relative_data,
                relocated_package_data["payload"], relocated_package_data["identity"],
                cache, generated_manifest, generated_manifest_bytes)

    evidence = {
        "schema": 1,
        "runner": "tools/check.py",
        "runs": [
            {"package": "installed", "status": "passed"},
            {"package": "relocated", "status": "passed"},
        ],
        "guest": {
            "status": "passed",
            "route": "synthetic-diagnostic-v1",
            "reset_vector": "JP $8000 at $0000",
            "ram_literals": {"080": "37", "081": "c4", "082": "6d", "0ff": "a5"},
            "halt_budget_continuation": "passed",
            "core_marker_detection": False,
        },
        "consumer_output": [installed_output, relocated_output],
        "signal_relay": [output["relay_result"]
                         for output in (installed_output, relocated_output)],
        "normal_firmware": {
            "fixtures": {
                name: generated_manifest["artifacts"][name]
                for name in BOOT_FIXTURE_NAMES
            },
            "runs": [
                output["boot_result"] for output in (installed_output, relocated_output)
                if isinstance(output, dict) and "boot_result" in output
            ],
        },
        "game": {
            "fixture": {
                "name": "gem-grid.bin",
                **generated_manifest["artifacts"]["gem-grid.bin"],
            },
            "counter_rollover_fixture": {
                "name": "gem-grid-counter-wrap.bin",
                **generated_manifest["artifacts"]["gem-grid-counter-wrap.bin"],
            },
            "runs": [
                output["game_result"] for output in (installed_output, relocated_output)
                if isinstance(output, dict) and "game_result" in output
            ],
        },
        "video": {
            "fixture": {
                "name": "video.bin",
                "size": video_fixture.stat().st_size if video_fixture is not None else None,
                "sha256": sha256(video_fixture.read_bytes()) if video_fixture is not None else None,
            },
            "runs": [
                output["video_result"] for output in (installed_output, relocated_output)
                if isinstance(output, dict) and "video_result" in output
            ],
        },
        "input": {
            "fixture": {
                "name": "input.bin",
                "size": input_fixture.stat().st_size,
                "sha256": sha256(input_fixture.read_bytes()),
            },
            "runs": [
                output["input_result"] for output in (installed_output, relocated_output)
                if isinstance(output, dict) and "input_result" in output
            ],
        },
        "av": {
            "fixture": {
                "name": "av.bin",
                "size": av_fixture.stat().st_size,
                "sha256": sha256(av_fixture.read_bytes()),
            },
            "runs": [
                output["av_result"] for output in (installed_output, relocated_output)
                if isinstance(output, dict) and "av_result" in output
            ],
        },
        "audio": {
            "fixture": {
                "name": "av.bin",
                "size": av_fixture.stat().st_size,
                "sha256": sha256(av_fixture.read_bytes()),
            },
            "runs": [
                {"package": output["av_result"]["package"], **output["av_result"]["audio"]}
                for output in (installed_output, relocated_output)
                if isinstance(output, dict) and "av_result" in output
            ],
        },
        "cartridge": {
            "fixtures": {
                name: generated_manifest["artifacts"][name]
                for name in ("cartridge-8k.bin", "cartridge-16k.bin", "cartridge-24k.bin")
            },
            "runs": [
                output["cartridge_result"] for output in (installed_output, relocated_output)
                if isinstance(output, dict) and "cartridge_result" in output
            ],
        },
        "video_modes": {
            "fixtures": {
                name: generated_manifest["artifacts"][name]
                for name in ("video-sprites.bin", "video-graphics-ii.bin")
            },
            "runs": [
                output["video_modes_result"] for output in (installed_output, relocated_output)
                if isinstance(output, dict) and "video_modes_result" in output
            ],
        },
        "package_data": {
            "installed": package_data,
            "relocated": relocated_package_data,
            "version_cases": version_cases,
            "incremental_probe": incremental_probe,
        },
        "package_integrity": package_integrity,
        "package_archive": archive_result,
        "controls": consumer_controls,
    }
    if benchmark_result is not None:
        evidence["benchmark"] = benchmark_result
        benchmark_path = guard_build_output(
            build_dir, Path("qualification/benchmark.json"), "benchmark result")
        benchmark_path.parent.mkdir(parents=True, exist_ok=True)
        benchmark_path.write_text(
            json.dumps(benchmark_result, indent=2, sort_keys=True) + "\n", encoding="utf-8")
    if evidence_path is not None:
        evidence_path.parent.mkdir(parents=True, exist_ok=True)
        evidence_path.write_text(json.dumps(evidence, indent=2, sort_keys=True) + "\n", encoding="utf-8")
    print("EVIDENCE package.data_installed:passed")
    print("EVIDENCE package.data_relocated:passed")
    print("EVIDENCE package.version_exact:passed")
    print("EVIDENCE package.provenance:passed")
    print("EVIDENCE control.package_integrity:passed")
    print("EVIDENCE package.archive_roundtrip:passed")
    print("EVIDENCE boot.installed:passed")
    print("EVIDENCE boot.relocated:passed")
    print("EVIDENCE game.installed:passed")
    print("EVIDENCE game.relocated:passed")
    print("EVIDENCE game.replay:passed")
    return evidence


def check_ctest_inventory(build_dir: Path, required: list[str]) -> None:
    listing = run(["ctest", "--test-dir", str(build_dir), "--show-only=json-v1"], cwd=ROOT)
    try:
        payload = json.loads(listing.stdout)
        actual = [entry["name"] for entry in payload["tests"]]
    except (json.JSONDecodeError, KeyError, TypeError) as error:
        raise CheckFailure(f"CTest did not return a usable test inventory: {error}") from error
    validate_ctest_names(actual, required)


def configured_c_compiler(build_dir: Path) -> str:
    compiler = read_cmake_cache(build_dir).get("CMAKE_C_COMPILER")
    if compiler:
        return compiler
    raise CheckFailure("normal build cache does not identify its C compiler")


def sanitizer_probe(compiler: str, sanitizer: str) -> tuple[bool, str | None]:
    """Separate unsupported instrumentation from failures in instrumented project tests."""
    with tempfile.TemporaryDirectory(prefix="colecoloco-sanitizer-probe-") as temp_name:
        temp = Path(temp_name)
        source = temp / "probe.c"
        executable = temp / "probe"
        source.write_text("int main(void) { return 0; }\n", encoding="utf-8")
        flags = [f"-fsanitize={sanitizer}"]
        if sanitizer == "undefined":
            flags.append("-fno-sanitize-recover=undefined")
        try:
            compiled = capture_process(
                [compiler, *flags, str(source), "-o", str(executable)],
                cwd=temp, timeout=30)
        except CheckFailure as error:
            raise CheckFailure(f"sanitizer compiler capability probe failed: {error}") from error
        if compiled.returncode != 0:
            diagnostics = (compiled.stdout + compiled.stderr).lower()
            unsupported_flag = re.search(
                r"(unsupported|unrecognized|unknown|invalid).{0,80}(-fsanitize|sanitizer)|"
                r"(-fsanitize|sanitizer).{0,80}(unsupported|unrecognized|unknown|invalid)|"
                r"cannot find.{0,40}-l(?:asan|ubsan)", diagnostics)
            if unsupported_flag:
                return False, "compiler or sanitizer runtime is unavailable for this flag"
            raise CheckFailure("sanitizer capability compilation failed for an unexpected reason")
        try:
            executed = capture_process([str(executable)], cwd=temp, timeout=30)
        except CheckFailure as error:
            raise CheckFailure(f"sanitizer runtime capability probe failed: {error}") from error
        if executed.returncode != 0:
            return False, "sanitizer runtime did not execute the isolated capability probe successfully"
    return True, None


def validate_sanitizer_ctest_report(result: subprocess.CompletedProcess[str], junit_path: Path,
                                    option: str) -> None:
    try:
        report = ET.parse(junit_path).getroot()
    except (OSError, ET.ParseError) as error:
        raise CheckFailure(f"{option} CTest did not produce a valid execution report: {error}") from error
    cases = report.findall(".//testcase")
    case_names = [case.get("name") for case in cases]
    if sorted(map(str, case_names)) != sorted(SANITIZER_CTEST_NAMES):  # -j and COST reorder cases
        raise CheckFailure(f"{option} CTest did not execute all required contracts: {case_names}")
    if any(case.find("failure") is not None or case.find("error") is not None or
           case.find("skipped") is not None for case in cases):
        raise CheckFailure(f"{option} CTest reported a failed or skipped native contract")
    if option == "COLECO_ENABLE_UBSAN":
        output = result.stdout + result.stderr + ET.tostring(report, encoding="unicode")
        if UBSAN_DIAGNOSTIC_RE.search(output):
            raise CheckFailure("UBSan emitted a runtime diagnostic while CTest reported success")


def run_fault_control(instrumented_build: Path, sanitizer: str) -> dict:
    """Run one planted fault; the sanitizer must report it and the run must fail."""
    name, arguments, diagnostic = {
        "address": ("fuzz_state", ["--plant-overread"], "heap-buffer-overflow"),
        "undefined": ("test_ubsan_fault_control", [], "runtime error: signed integer overflow"),
    }[sanitizer]
    candidates = sorted(path for path in instrumented_build.rglob(name) if path.is_file())
    if len(candidates) != 1:
        raise CheckFailure(f"{sanitizer} sanitizer build did not produce one {name} executable")
    try:
        result = capture_process([str(candidates[0]), *arguments], cwd=instrumented_build, timeout=30)
    except CheckFailure as error:
        raise CheckFailure(f"{sanitizer} sanitizer fault control failed: {error}") from error
    if result.returncode == 0:
        raise CheckFailure(f"{sanitizer} sanitizer fault control exited successfully")
    if diagnostic not in result.stdout + result.stderr:
        raise CheckFailure(f"{sanitizer} sanitizer fault control failed without {diagnostic}")
    return {"status": "passed", "diagnostic": diagnostic, "exit_code": result.returncode}


def validate_sanitizer_instrumentation(build_dir: Path, sanitizer: str) -> dict:
    """Verify the firmware boot path and audio-facing contracts were instrumented."""
    compile_database = build_dir / "compile_commands.json"
    try:
        entries = json.loads(compile_database.read_text(encoding="utf-8"))
    except (OSError, json.JSONDecodeError) as error:
        raise CheckFailure(f"sanitizer build has no usable compile database: {error}") from error
    if not isinstance(entries, list):
        raise CheckFailure("sanitizer compile database is not an entry list")

    required_sources = {
        (ROOT / "src/core.c").resolve(): "src/core.c",
        (ROOT / "src/psg.c").resolve(): "src/psg.c",
        (ROOT / "tests/test_api.c").resolve(): "tests/test_api.c",
        (ROOT / "tests/test_bios.c").resolve(): "tests/test_bios.c",
        (ROOT / "tests/test_cartridge.c").resolve(): "tests/test_cartridge.c",
        (ROOT / "tests/consumer/boot.c").resolve(): "tests/consumer/boot.c",
        (ROOT / "tests/consumer/game.c").resolve(): "tests/consumer/game.c",
        (ROOT / "tests/test_psg.c").resolve(): "tests/test_psg.c",
        (ROOT / "tests/test_replay.c").resolve(): "tests/test_replay.c",
        (ROOT / "tests/test_state.c").resolve(): "tests/test_state.c",
        (ROOT / "tests/fuzz_state.c").resolve(): "tests/fuzz_state.c",
        (ROOT / "tests/state_support.c").resolve(): "tests/state_support.c",
        (ROOT / "tests/test_vdp_work.c").resolve(): "tests/test_vdp_work.c",
    }
    observed: dict[Path, bool] = {}
    flag = f"-fsanitize={sanitizer}"
    for entry in entries:
        if not isinstance(entry, dict) or not isinstance(entry.get("file"), str):
            continue
        try:
            source = Path(entry["file"]).resolve()
        except OSError:
            continue
        label = required_sources.get(source)
        if label is None:
            continue
        command = entry.get("command")
        arguments = entry.get("arguments")
        command_text = command if isinstance(command, str) else (
            " ".join(str(argument) for argument in arguments)
            if isinstance(arguments, list) else "")
        observed[source] = observed.get(source, True) and flag in command_text
    missing_compile = [label for source, label in required_sources.items()
                       if observed.get(source) is not True]
    if missing_compile:
        raise CheckFailure(
            f"{sanitizer} sanitizer did not instrument required source files: "
            f"{', '.join(missing_compile)}")

    link_records = {}
    generator = read_cmake_cache(build_dir).get("CMAKE_GENERATOR")
    for target in ("test_api", "test_boot", "test_game", "test_psg", "test_replay", "test_state",
                   "test_vdp_work", "test_cartridge", "test_bios", "fuzz_state"):
        link_file = build_dir / "CMakeFiles" / f"{target}.dir" / "link.txt"
        if link_file.is_file():
            link_text = link_file.read_text(encoding="utf-8", errors="replace")
        elif generator == "Ninja" and (build_dir / "build.ninja").is_file():
            ninja_lines = (build_dir / "build.ninja").read_text(
                encoding="utf-8", errors="replace").splitlines()
            target_block = ""
            for index, line in enumerate(ninja_lines):
                if not line.startswith("build "):
                    continue
                output_spec = line[6:].split(":", 1)[0].split()
                if any(Path(output).name in (target, f"{target}.exe")
                       for output in output_spec):
                    target_block = "\n".join(ninja_lines[index:index + 12])
                    break
            link_text = target_block
        else:
            raise CheckFailure(
                f"{sanitizer} sanitizer build has no inspectable {target} link command "
                f"for generator {generator!r}")
        if flag not in link_text:
            raise CheckFailure(f"{sanitizer} sanitizer did not instrument the {target} link")
        link_records[target] = "instrumented"
    return {
        "compile_sources": [required_sources[source] for source in required_sources],
        "linked_contracts": link_records,
    }


def run_sanitizer(sanitizer: str, build_dir: Path, compiler: str) -> dict:
    started = time.perf_counter()
    supported, reason = sanitizer_probe(compiler, sanitizer)
    evidence_id = "sanitizer.asan" if sanitizer == "address" else "sanitizer.ubsan"
    if not supported:
        return {"id": evidence_id, "status": "unsupported", "reason": reason,
                "duration_seconds": round(time.perf_counter() - started, 3)}

    instrumented_build = validate_build_dir(build_dir / "check" / sanitizer)
    option = "COLECO_ENABLE_ASAN" if sanitizer == "address" else "COLECO_ENABLE_UBSAN"
    other_option = "COLECO_ENABLE_UBSAN" if sanitizer == "address" else "COLECO_ENABLE_ASAN"
    run(["cmake", "-S", str(ROOT), "-B", str(instrumented_build),
         "-DCMAKE_BUILD_TYPE=Debug", "-DBUILD_TESTING=ON",
         "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON",
         f"-D{option}=ON", f"-D{other_option}=OFF",
         f"-DCMAKE_INSTALL_PREFIX={instrumented_build / 'install'}"], cwd=ROOT)
    cache_text = (instrumented_build / "CMakeCache.txt").read_text(encoding="utf-8", errors="replace")
    if f"{option}:BOOL=ON" not in cache_text:
        raise CheckFailure(f"instrumented build did not enable {option}")
    run(["cmake", "--build", str(instrumented_build)], cwd=ROOT, timeout=180)
    instrumentation = validate_sanitizer_instrumentation(instrumented_build, sanitizer)
    ctest_listing = run(["ctest", "--test-dir", str(instrumented_build), "--show-only=json-v1"], cwd=ROOT)
    try:
        discovered = [entry["name"] for entry in json.loads(ctest_listing.stdout)["tests"]]
    except (json.JSONDecodeError, KeyError, TypeError) as error:
        raise CheckFailure(f"instrumented CTest inventory is unusable: {error}") from error
    if not set(SANITIZER_CTEST_NAMES).issubset(discovered):
        raise CheckFailure(f"{option} build did not discover all required native contracts")
    sanitizer_junit = guard_build_output(
        instrumented_build, Path("check/ctest.xml"), "sanitizer CTest report")
    sanitizer_junit.parent.mkdir(parents=True, exist_ok=True)
    sanitizer_contract_regex = "^(" + "|".join(SANITIZER_CTEST_NAMES) + ")$"
    ctest_result = run(["ctest", "--test-dir", str(instrumented_build), "-j4", "--verbose", "--output-on-failure",
                        "--output-junit", str(sanitizer_junit), "-R", sanitizer_contract_regex],
                       cwd=ROOT, timeout=120)
    validate_sanitizer_ctest_report(ctest_result, sanitizer_junit, option)
    record = {"id": evidence_id, "status": "passed",
              "tests": list(SANITIZER_CTEST_NAMES),
              "instrumentation": instrumentation,
              "duration_seconds": round(time.perf_counter() - started, 3)}
    record["fatal_control"] = run_fault_control(instrumented_build, sanitizer)
    return record


@contextmanager
def timed_stage(name: str, durations: dict[str, float]):
    """Record and print one stage's elapsed time and outcome, also when the stage fails."""
    stage = {"outcome": "passed"}
    completed = False
    started = time.perf_counter()
    try:
        yield stage
        completed = True
    finally:
        if not completed:
            stage["outcome"] = "failed"
        durations[name] = round(time.perf_counter() - started, 3)
        # Flushed so the line precedes the failure message on stderr when output is piped.
        print(f"STAGE {name} {durations[name]:.3f}s {stage['outcome']}", flush=True)


def print_ctest_seconds(report_path: Path) -> None:
    """Print each CTest case's seconds, slowest first, so a failed run shows them too."""
    try:
        cases = ET.parse(report_path).getroot().findall(".//testcase")
    except (OSError, ET.ParseError):
        return print(f"TEST seconds unavailable: no readable {report_path.name}", flush=True)
    for case in sorted(cases, key=lambda case: -float(case.get("time", 0))):
        print(f"TEST {case.get('name')} {float(case.get('time', 0)):.3f}s {case.get('status')}", flush=True)


def canonical_check(build_dir: Path) -> dict:
    build_dir = validate_build_dir(build_dir)
    evidence_dir = guard_build_output(build_dir, Path("check"), "checker evidence directory")
    ctest_report = guard_build_output(build_dir, Path("check/ctest.xml"), "CTest report")
    evidence_json = guard_build_output(build_dir, Path("check/evidence.json"), "checker evidence")
    evidence_path = guard_build_output(build_dir, Path("installed-tracer.json"), "installed tracer evidence")
    evidence_dir.mkdir(parents=True, exist_ok=True)
    evidence_path.unlink(missing_ok=True)
    started = time.perf_counter()

    durations: dict[str, float] = {}

    with timed_stage("source_and_fixture", durations):
        # Cheap consistency checks first, so a wording or inventory mistake fails within seconds.
        inventory = load_json(ROOT / "tests/inventory.json")
        validate_inventory_contract(inventory)
        verify_docs_claims(ROOT / "docs")
        verify_version_sources(ROOT)
        verify_probe_howto(ROOT / "docs/owner-probe.md")
        verify_public_text_tree(ROOT)
        cpu_hash = verify_cpu_source()
        generated = generate_and_verify_fixtures(build_dir)
        verify_vdp_oracle_manifest()
    with timed_stage("normal_configure_build", durations):
        run(["cmake", "-S", str(ROOT), "-B", str(build_dir),
             "-DCMAKE_BUILD_TYPE=Release", "-DBUILD_TESTING=ON",
             f"-DCMAKE_INSTALL_PREFIX={build_dir / 'install'}"], cwd=ROOT)
        run(["cmake", "--build", str(build_dir)], cwd=ROOT, timeout=90)
    with timed_stage("source_relay_and_inventory", durations):
        source_relay = check_source_relay(build_dir)
        check_ctest_inventory(build_dir, inventory["required_ctest"])
    with timed_stage("normal_ctest", durations):
        ctest_report.unlink(missing_ok=True)  # never print an earlier run's seconds
        try:
            ctest_result = run(["ctest", "--test-dir", str(build_dir), "-j4", "--verbose", "--output-on-failure",
                                "--output-junit", str(ctest_report)], cwd=ROOT,
                               # A hang guard, not a speed gate. Measured 2026-12-17: serial runs took
                               # 205-329 s at load averages of 6-72 on 18 cores, nearly all in
                               # harness.contract (~150 s) and installed.tracer (~55 s); 360 s also timed
                               # out once. CMakeLists.txt keeps the tracer off the fixture readers under -j.
                               timeout=600)
        finally:
            print_ctest_seconds(ctest_report)
        if "No tests were found" in (ctest_result.stdout + ctest_result.stderr):
            raise CheckFailure("CTest reported an empty test run")
    with timed_stage("embedding", durations):
        with tempfile.TemporaryDirectory(prefix="colecoloco-embed-") as temp_name:
            embed_records = embedding_checks(Path(temp_name))
    with timed_stage("host", durations):
        with tempfile.TemporaryDirectory(prefix="colecoloco-host-") as temp_name:
            host_records = host_consumer_checks(Path(temp_name))
    if not evidence_path.is_file():
        raise CheckFailure("installed tracer did not write its required evidence record")
    tracer = load_json(evidence_path)
    if [entry.get("status") for entry in tracer.get("runs", [])] != ["passed", "passed"]:
        raise CheckFailure("installed and relocated package evidence is incomplete")
    installed_relay = tracer.get("signal_relay")
    expected_relay = [
        {"package": label, "status": "passed", "proof": RELAY_PROOF}
        for label in ("installed", "relocated")
    ]
    if installed_relay != expected_relay or source_relay["controls"] != list(RELAY_CONTROLS):
        raise CheckFailure("Signal Relay proof or causal control inventory is incomplete")
    guest = tracer.get("guest", {})
    if guest.get("status") != "passed" or guest.get("core_marker_detection") is not False:
        raise CheckFailure("installed guest evidence is missing or core owns diagnostic completion")
    if guest.get("ram_literals") != {"080": "37", "081": "c4", "082": "6d", "0ff": "a5"}:
        raise CheckFailure("installed guest evidence does not contain the literal RAM oracle")
    boot = tracer.get("normal_firmware")
    expected_boot_fixtures = {
        name: generated.get("artifacts", {}).get(name) for name in BOOT_FIXTURE_NAMES
    }
    if not isinstance(boot, dict) or boot.get("fixtures") != expected_boot_fixtures:
        raise CheckFailure("installed boot evidence does not identify every admitted firmware and control image")
    boot_runs = boot.get("runs")
    if not isinstance(boot_runs, list) or [run.get("package") for run in boot_runs] != [
            "installed", "relocated"]:
        raise CheckFailure("installed boot proof is incomplete for both package locations")
    expected_boot_results = {name: "passed" for name in BOOT_RESULT_NAMES}
    expected_boot_ticks = {name: 8192 for name in BOOT_TICK_CASES}
    for boot_run in boot_runs:
        if (not isinstance(boot_run, dict) or boot_run.get("status") != "passed" or
                boot_run.get("proof") != "normal-firmware" or
                boot_run.get("results") != expected_boot_results or
                boot_run.get("guest_ticks") != expected_boot_ticks):
            package = boot_run.get("package", "<unknown>") if isinstance(boot_run, dict) else "<unknown>"
            raise CheckFailure(
                f"installed boot result or exact tick inventory is incomplete for "
                f"{package} package")
    game_evidence = tracer.get("game", {})
    game_artifact = generated.get("artifacts", {}).get("gem-grid.bin", {})
    game_counter_artifact = generated.get("artifacts", {}).get("gem-grid-counter-wrap.bin", {})
    if game_evidence.get("fixture") != {"name": "gem-grid.bin", **game_artifact}:
        raise CheckFailure("installed game evidence does not identify the generated game fixture")
    if game_evidence.get("counter_rollover_fixture") != {
            "name": "gem-grid-counter-wrap.bin", **game_counter_artifact}:
        raise CheckFailure("installed game evidence does not identify the admitted counter-rollover image")
    game_runs = game_evidence.get("runs")
    if not isinstance(game_runs, list) or [run.get("package") for run in game_runs] != [
        "installed", "relocated"
    ]:
        raise CheckFailure("installed game proof is incomplete for both package locations")
    expected_game_groups = {name: "passed" for name in GAME_RESULT_NAMES}
    for game_run in game_runs:
        if (not isinstance(game_run, dict) or
                any(game_run.get(field) != value for field, value in {
                    "status": "passed",
                    "scenarios": 21,
                    "initial_fields": 4,
                    "epochs": 232,
                    "guest_ticks": 32735328,
                    "frames": 253,
                    "samples": 438954,
                    "pixel_bytes": 49152,
                    "scenario_names": list(GAME_SCENARIO_NAMES),
                    "scenario_scripts": [
                        {"name": name, "script": script, "epochs": epochs,
                         "ticks": ticks, "frames": frames, "samples": samples,
                         "status": "passed"}
                        for name, script, epochs, ticks, frames, samples
                        in GAME_SCENARIO_RESULT_METADATA
                    ],
                    "replay_scenarios": list(GAME_REPLAY_SCENARIO_NAMES),
                    "replay_schedules": list(GAME_REPLAY_SCHEDULE_NAMES),
                    "replay_results": [
                        {"scenario": record[0], "schedule": record[1],
                         "ticks": record[2], "frames": record[3],
                         "samples": record[4], "blocks": record[5],
                         "empty_blocks": record[6], "status": "passed"}
                        for record in GAME_REPLAY_RESULT_METADATA
                    ],
                    "counter_rollover": {
                        "seed": "fffc", "field2": "fffe", "field3": "ffff",
                        "field4": "0000",
                        "title_fields": 4, "final": "0000", "status": "passed",
                    },
                    "groups": expected_game_groups,
                    "proof": GAME_PROOF,
                }.items())):
            package = game_run.get("package", "<unknown>") if isinstance(game_run, dict) else "<unknown>"
            raise CheckFailure(f"installed game proof is incomplete for {package} package")
    package_data = tracer.get("package_data")
    if not isinstance(package_data, dict):
        raise CheckFailure("installed diagnostic package evidence is missing")
    benchmark_result = validate_benchmark_evidence(tracer, build_dir, generated)
    multiple = benchmark_result["advance_timing"]["throughput_tstates_per_second"] / GAME_CLOCK_HZ
    print(f"OBSERVATION real_time_multiple {multiple:.1f}x (cv_machine_advance only, no threshold)")
    installed_data = package_data.get("installed")
    relocated_data = package_data.get("relocated")
    if (not isinstance(installed_data, dict) or not isinstance(relocated_data, dict) or
            installed_data.get("status") != "passed" or relocated_data.get("status") != "passed" or
            installed_data.get("directory") != relocated_data.get("directory") or
            Path(str(installed_data.get("directory", ""))).is_absolute() or
            ".." in Path(str(installed_data.get("directory", ""))).parts or
            installed_data.get("payload") != relocated_data.get("payload") or
            not isinstance(installed_data.get("identity"), dict) or
            installed_data.get("identity") != relocated_data.get("identity") or
            installed_data.get("total_bytes", MAX_DIAGNOSTIC_BYTES + 1) > MAX_DIAGNOSTIC_BYTES):
        raise CheckFailure("installed and relocated diagnostic payload identities differ or are malformed")
    for name, record in generated.get("artifacts", {}).items():
        actual = installed_data.get("payload", {}).get(name)
        if (not isinstance(actual, dict) or actual.get("type") != "file" or
                actual.get("size") != record.get("size") or actual.get("sha256") != record.get("sha256")):
            raise CheckFailure(f"installed package evidence lost independent image identity for {name}")
    expected_version_requests = [
        "unversioned", f"{SOFTWARE_VERSION} EXACT", "0.7.0", NEWER_VERSION]
    version_cases = package_data.get("version_cases")
    if (not isinstance(version_cases, list) or
            [case.get("request") for case in version_cases if isinstance(case, dict)] != expected_version_requests or
            any(not isinstance(case, dict) or case.get("status") != "passed" for case in version_cases)):
        raise CheckFailure("installed exact-version request/rejection evidence is incomplete")
    incremental = package_data.get("incremental_probe")
    if (not isinstance(incremental, dict) or incremental.get("status") != "passed" or
            incremental.get("source_path") != "tests/consumer/av.c" or
            incremental.get("before_sha256") == incremental.get("after_sha256") or
            incremental.get("image_hashes_unchanged") is not True or
            incremental.get("oracle_metadata_unchanged") is not True or
            incremental.get("omitted_dependency_detected") is not True):
        raise CheckFailure("installed package provenance lacks causal copied-source dependency evidence")
    package_integrity = tracer.get("package_integrity")
    if (not isinstance(package_integrity, list) or
            [case.get("case") for case in package_integrity if isinstance(case, dict)] !=
                list(PACKAGE_INTEGRITY_CASES) or
            any(not isinstance(case, dict) or case.get("status") != "passed" or
                case.get("guest_launches") != 0 or not isinstance(case.get("refusal"), str)
                for case in package_integrity)):
        raise CheckFailure("installed package corruption controls did not all refuse before guest launch")
    archive_record = tracer.get("package_archive")
    cache = read_cmake_cache(build_dir)
    include_dir = relative_install_dir(cache.get("CMAKE_INSTALL_INCLUDEDIR"),
                                       "CMAKE_INSTALL_INCLUDEDIR", build_dir)
    lib_dir = relative_install_dir(cache.get("CMAKE_INSTALL_LIBDIR"),
                                   "CMAKE_INSTALL_LIBDIR", build_dir)
    verify_package_archive_artifact(
        build_dir, archive_record, Path(str(installed_data["directory"])),
        installed_data.get("payload", {}), include_dir, lib_dir)
    controls = tracer.get("controls")
    validate_evidence_records(controls if isinstance(controls, list) else [],
                              ("control.wrong_oracle", "control.missing_output",
                               "control.wrong_pixel", "control.missing_frame",
                               "control.wrong_input", "control.missing_input",
                               "control.wrong_audio", "control.missing_audio",
                               "control.wrong_boot_oracle", "control.missing_boot_output",
                               "control.game_wrong_state", "control.game_wrong_input",
                               "control.game_wrong_pixel", "control.game_wrong_audio",
                               "control.game_missing_proof",
                               "control.cartridge_wrong_extent", "control.cartridge_wrong_size"))
    video = tracer.get("video", {})
    video_artifact = generated.get("artifacts", {}).get("video.bin", {})
    if video.get("fixture") != {
        "name": "video.bin",
        "size": video_artifact.get("size"),
        "sha256": video_artifact.get("sha256"),
    }:
        raise CheckFailure("installed video evidence does not identify the generated fixture")
    video_runs = video.get("runs")
    if not isinstance(video_runs, list) or [run.get("package") for run in video_runs] != [
        "installed", "relocated"
    ]:
        raise CheckFailure("installed video proof is incomplete for both package locations")
    for video_run in video_runs:
        if any(video_run.get(field) != value for field, value in {
            "status": "passed",
            "frame_number": 2,
            "completed_at_tick": 119472,
            "nmi_count": 2,
            "pixel_bytes": 49152,
            "proof": VIDEO_CONSUMER_SUCCESS,
        }.items()):
            raise CheckFailure(
                f"installed video semantic result is incomplete for {video_run.get('package')} package")
    video_records = [
        {"id": f"video.{video_run['package']}", "status": "passed"}
        for video_run in video_runs
    ]

    cartridge_evidence = tracer.get("cartridge", {})
    expected_cartridge_fixtures = {
        name: generated.get("artifacts", {}).get(name)
        for name in ("cartridge-8k.bin", "cartridge-16k.bin", "cartridge-24k.bin")
    }
    if cartridge_evidence.get("fixtures") != expected_cartridge_fixtures:
        raise CheckFailure("installed cartridge evidence does not identify every generated sized fixture")
    cartridge_runs = cartridge_evidence.get("runs")
    if not isinstance(cartridge_runs, list) or [run.get("package") for run in cartridge_runs] != [
        "installed", "relocated"
    ]:
        raise CheckFailure("installed cartridge proof is incomplete for both package locations")
    for cartridge_run in cartridge_runs:
        if (not isinstance(cartridge_run, dict) or
                any(cartridge_run.get(field) != value for field, value in {
                    "status": "passed",
                    "sizes": 4,
                    "admitted": [8192, 16384, 24576, 32768],
                    "refused": 0,
                    "capability_bits": [5, 6, 7, 8],
                }.items())):
            package = cartridge_run.get("package", "<unknown>") if isinstance(
                cartridge_run, dict) else "<unknown>"
            raise CheckFailure(f"installed cartridge semantic result is incomplete for {package} package")
    cartridge_records = [
        {"id": f"cartridge.{cartridge_run['package']}", "status": "passed"}
        for cartridge_run in cartridge_runs
    ]

    video_modes_evidence = tracer.get("video_modes", {})
    expected_video_modes_fixtures = {
        name: generated.get("artifacts", {}).get(name)
        for name in ("video-sprites.bin", "video-graphics-ii.bin")
    }
    if video_modes_evidence.get("fixtures") != expected_video_modes_fixtures:
        raise CheckFailure("installed video-mode evidence does not identify every generated scene fixture")
    video_modes_runs = video_modes_evidence.get("runs")
    if not isinstance(video_modes_runs, list) or [run.get("package") for run in video_modes_runs] != [
        "installed", "relocated"
    ]:
        raise CheckFailure("installed video-mode proof is incomplete for both package locations")
    for video_modes_run in video_modes_runs:
        if (not isinstance(video_modes_run, dict) or
                any(video_modes_run.get(field) != value for field, value in {
                    "status": "passed",
                    "sprite_status_first": 100,
                    "sprite_status_second": 4,
                    "sprite_row": 32,
                    "graphics_ii_rows": 6,
                    "proof": "sprite-status-and-graphics-ii:passed",
                }.items())):
            package = video_modes_run.get("package", "<unknown>") if isinstance(
                video_modes_run, dict) else "<unknown>"
            raise CheckFailure(f"installed video-mode semantic result is incomplete for {package} package")
    video_modes_records = [
        {"id": f"video.modes_{video_modes_run['package']}", "status": "passed"}
        for video_modes_run in video_modes_runs
    ]

    input_evidence = tracer.get("input", {})
    input_artifact = generated.get("artifacts", {}).get("input.bin", {})
    if input_evidence.get("fixture") != {
        "name": "input.bin",
        "size": input_artifact.get("size"),
        "sha256": input_artifact.get("sha256"),
    }:
        raise CheckFailure("installed input evidence does not identify the generated fixture")
    input_runs = input_evidence.get("runs")
    if not isinstance(input_runs, list) or [run.get("package") for run in input_runs] != [
        "installed", "relocated"
    ]:
        raise CheckFailure("installed input proof is incomplete for both package locations")
    for input_run in input_runs:
        if (not isinstance(input_run, dict) or
                any(input_run.get(field) != value for field, value in {
                    "status": "passed",
                    "controls": 48,
                    "press": 48,
                    "hold": 48,
                    "release": 48,
                    "paired": 2,
                    "setter_contracts": 1,
                    "pixel_bytes": 49152,
                    "proof": INPUT_CONSUMER_SUCCESS,
                }.items()) or not isinstance(input_run.get("guest_ticks"), int) or
                not 0 < input_run["guest_ticks"] <= 25000000):
            raise CheckFailure(
                f"installed input semantic result is incomplete for {input_run.get('package')} package")
    input_records = [
        {"id": f"input.{input_run['package']}", "status": "passed"}
        for input_run in input_runs
    ]

    av_evidence = tracer.get("av", {})
    av_artifact = generated.get("artifacts", {}).get("av.bin", {})
    if av_evidence.get("fixture") != {
        "name": "av.bin",
        "size": av_artifact.get("size"),
        "sha256": av_artifact.get("sha256"),
    }:
        raise CheckFailure("installed A/V evidence does not identify the generated fixture")
    av_runs = av_evidence.get("runs")
    if not isinstance(av_runs, list) or [run.get("package") for run in av_runs] != [
        "installed", "relocated"
    ]:
        raise CheckFailure("installed A/V proof is incomplete for both package locations")
    for av_run in av_runs:
        if (not isinstance(av_run, dict) or
                any(av_run.get(field) != value for field, value in {
                    "status": "passed",
                    "samples": 1602,
                    "frame_number": 2,
                    "guest_ticks": 119472,
                    "scans": 2,
                    "nmi_count": 2,
                    "pixel_bytes": 49152,
                    "proof": AV_CONSUMER_SUCCESS,
                }.items())):
            raise CheckFailure(
                f"installed A/V semantic result is incomplete for {av_run.get('package')} package")

    audio_evidence = tracer.get("audio")
    if not isinstance(audio_evidence, dict) or audio_evidence.get("fixture") != {
        "name": "av.bin",
        "size": av_artifact.get("size"),
        "sha256": av_artifact.get("sha256"),
    }:
        raise CheckFailure("installed audio evidence does not identify the coordinated av.bin fixture")
    audio_runs = audio_evidence.get("runs")
    if not isinstance(audio_runs, list) or [run.get("package") for run in audio_runs] != [
        "installed", "relocated"
    ]:
        raise CheckFailure("installed audio proof is incomplete for both package locations")
    for audio_run in audio_runs:
        if (not isinstance(audio_run, dict) or
                any(audio_run.get(field) != value for field, value in {
                    "status": "passed",
                    "sample_rate_hz": 48000,
                    "format": 1,
                    "replay_runs": 5,
                    "samples_per_run": 6408,
                    "final_tick": 477888,
                    "frame_number": 8,
                    "nmi_count": 8,
                    "literal_cases": 5,
                    "public_contracts": 1,
                    "proof": AV_AUDIO_SUCCESS,
                }.items()) or not isinstance(audio_run.get("guest_ticks"), int) or
                not 0 < audio_run["guest_ticks"] <= 10000000 or
                not isinstance(audio_run.get("corpus_bytes"), int) or
                not 0 < audio_run["corpus_bytes"] <= 1048576):
            raise CheckFailure(
                f"installed audio/replay semantic result is incomplete for {audio_run.get('package')} package")
    audio_records = [
        {"id": f"audio.{audio_run['package']}", "status": "passed"}
        for audio_run in audio_runs
    ]

    fixed_records = [
        {"id": "package.installed", "status": "passed"},
        {"id": "package.relocated", "status": "passed"},
        {"id": "boot.synthetic_reset", "status": "passed"},
        {"id": "ram.diagnostic", "status": "passed"},
        {"id": "advance.halt_budget", "status": "passed"},
        {"id": "source.admission", "status": "passed", "sha256": cpu_hash},
    ]
    ctest_output = ctest_result.stdout + ctest_result.stderr
    observed_records = parse_evidence_records(ctest_output)
    records = (fixed_records + video_records + input_records + audio_records +
               cartridge_records + video_modes_records + observed_records + embed_records +
               host_records)
    validate_evidence_records(records, REQUIRED_EVIDENCE_IDS)
    record_by_id = {record["id"]: record for record in records}
    records = [record_by_id[evidence_id] for evidence_id in REQUIRED_EVIDENCE_IDS]

    compiler = configured_c_compiler(build_dir)
    sanitizer_records = []
    for sanitizer in ("address", "undefined"):
        with timed_stage(f"sanitizer_{sanitizer}", durations) as stage:
            record = run_sanitizer(sanitizer, build_dir, compiler)
            stage["outcome"] = record["status"]
        sanitizer_records.append(record)
    durations["sanitizers"] = round(
        durations["sanitizer_address"] + durations["sanitizer_undefined"], 3)
    if tuple(record.get("id") for record in sanitizer_records) != SANITIZER_IDS:
        raise CheckFailure("sanitizer evidence inventory is incomplete or duplicated")
    for record in sanitizer_records:
        if record.get("status") == "unsupported" and not record.get("reason"):
            raise CheckFailure(f"{record.get('id')} lacks an unsupported-host reason")
        if record.get("status") not in ("passed", "unsupported"):
            raise CheckFailure(f"{record.get('id')} has no honest sanitizer outcome")

    result = {
        "schema": 1,
        "runner": "python3 tools/check.py",
        "status": "passed",
        "records": records + sanitizer_records,
        "signal_relay": {
            "runs": [source_relay["run"], *installed_relay],
            "controls": source_relay["controls"],
        },
        "sanitizers": sanitizer_records,
        "ctest": {"required": inventory["required_ctest"], "status": "passed"},
        "cpu_sha256": cpu_hash,
        "fixture_source_sha256": generated["source_sha256"],
        "fixture_emitter": generated["emitter"],
        "fixture_runtime": generated["runtime"],
        "fixture_invocation": generated["invocation"],
        "fixture_artifacts": generated["artifacts"],
        "runner_runtime": f"{platform.python_implementation()} {platform.python_version()}",
        "durations_seconds": durations,
        "duration_seconds": round(time.perf_counter() - started, 3),
        "remote_ci": "not configured",
    }
    evidence_json.write_text(json.dumps(result, indent=2, sort_keys=True) + "\n", encoding="utf-8")
    sanitizer_summary = ", ".join(f"{record['id']}={record['status']}" for record in sanitizer_records)
    print(f"canonical check passed: {len(records)} normal/control evidence records, installed and relocated "
          f"consumer, exact CTest inventory, {sanitizer_summary}; {result['duration_seconds']:.3f}s")
    return result


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--installed-tracer", action="store_true",
                        help="run the non-recursive install and relocated C consumer probe")
    parser.add_argument("--self-test-runner", action="store_true",
                        help="run focused result-parser and fault-injection tests without CTest")
    parser.add_argument("--embed", action="store_true",
                        help="run only the parent-project embedding checks")
    parser.add_argument("--host", action="store_true",
                        help="run only the installed-package host consumer checks")
    parser.add_argument("--build-dir", type=Path, default=ROOT / "build")
    parser.add_argument("--install-prefix", type=Path)
    parser.add_argument("--fixture", type=Path)
    parser.add_argument("--video-fixture", type=Path)
    parser.add_argument("--input-fixture", type=Path)
    parser.add_argument("--av-fixture", type=Path)
    parser.add_argument("--consumer-source", type=Path, default=ROOT / "tests/consumer")
    parser.add_argument("--evidence", type=Path)
    args = parser.parse_args()
    os.environ.setdefault("CMAKE_BUILD_PARALLEL_LEVEL", str(os.cpu_count() or 1))
    try:
        if args.self_test_runner:
            result = run([sys.executable, str(ROOT / "tests/test_runner.py"), "--unit"],
                         cwd=ROOT, timeout=600)
            print(result.stdout, end="")
            print(result.stderr, end="")
        elif args.embed:
            with tempfile.TemporaryDirectory(prefix="colecoloco-embed-") as temp_name:
                for record in embedding_checks(Path(temp_name)):
                    print(f"EVIDENCE {record['id']}:{record['status']}")
        elif args.host:
            with tempfile.TemporaryDirectory(prefix="colecoloco-host-") as temp_name:
                for record in host_consumer_checks(Path(temp_name)):
                    print(f"EVIDENCE {record['id']}:{record['status']}")
        elif args.installed_tracer:
            if args.fixture is None:
                raise CheckFailure("installed tracer needs --fixture")
            if args.video_fixture is None:
                raise CheckFailure("installed tracer needs --video-fixture")
            if args.input_fixture is None:
                raise CheckFailure("installed tracer needs --input-fixture")
            if args.av_fixture is None:
                raise CheckFailure("installed tracer needs --av-fixture")
            build_root = Path(os.path.abspath(args.build_dir))
            requested_evidence = Path(args.evidence) if args.evidence is not None else None
            if requested_evidence is not None and not requested_evidence.is_absolute():
                requested_evidence = build_root / requested_evidence
            benchmark_enabled = (
                requested_evidence is not None and
                Path(os.path.abspath(requested_evidence)) == build_root / "installed-tracer.json"
            )
            installed_tracer(args.build_dir, args.install_prefix, args.fixture,
                             args.consumer_source, args.evidence, args.video_fixture,
                             args.input_fixture, args.av_fixture, benchmark_enabled)
        else:
            canonical_check(args.build_dir)
    except CheckFailure as error:
        print(f"check failed: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
