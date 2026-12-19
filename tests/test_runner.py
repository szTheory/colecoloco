#!/usr/bin/env python3
"""Focused fault injection for the canonical result and consumer paths."""

from __future__ import annotations

import argparse
import io
import json
import os
import re
import shlex
import shutil
import subprocess
import sys
import tempfile
import tarfile
import unittest
from pathlib import Path
from unittest import mock


ROOT = Path(__file__).resolve().parents[1]
sys.dont_write_bytecode = True
sys.path.insert(0, str(ROOT))

from tools import check  # noqa: E402


EXPECTED_IDS = (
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
EXPECTED_CTEST = (
    "installed.tracer", "api.contract", "boot.contract", "game.contract", "bus.contract", "harness.contract",
    "vdp.contract", "input.contract", "psg.contract", "replay.contract", "state.contract", "state.fuzz",
    "vdp.work",
    "vdp.work_naive", "cartridge.contract", "bios.contract", "bios.small_stack",
    "probe.contract",
)
EXPECTED_GAME_SCENARIOS = tuple(
    {"name": name, "script": script, "epochs": len(script)}
    for name, script in check.GAME_SCENARIO_CONTRACTS
)
EXPECTED_GAME_REPLAY_SCENARIOS = tuple(name for name, _ in check.GAME_SCENARIO_CONTRACTS)
EXPECTED_GAME_REPLAY_SCHEDULES = (
    "fresh", "fresh_repeat", "split", "interleaved_primary", "interleaved_survivor",
)
EXPECTED_GAME_CONTROL_CASES = (
    "wrong_state", "wrong_input", "wrong_pixel", "wrong_audio", "missing_proof",
)
EXPECTED_PACKAGE_ARCHIVE_CONTROL_CASES = (
    "missing_image", "changed_image", "missing_game_oracle", "changed_game_oracle",
    "missing_game_rules", "changed_game_rules",
)
EXPECTED_PACKAGE_INTEGRITY_CASES = (
    "missing_image", "changed_image", "changed_boot_image", "missing_boot_consumer_source",
    "missing_checked_manifest",
    "changed_checked_manifest", "missing_generated_manifest",
    "changed_generated_manifest", "altered_notice", "altered_cpu_provenance",
    "unexpected_payload", "diagnostic_symlink",
)
EXPECTED_BENCHMARK_SUBCASES = (
    "literal_ram", "literal_input", "literal_pixels", "frame_metadata",
    "nmi_status", "setup_sound", "audio_formula", "fresh_replay", "bounds", "timing",
)
EXPECTED_INCREMENTAL_SOURCE_FILES = (
    "CMakeLists.txt", "cmake/ColecoLocoConfig.cmake.in", "cmake/build-identity.json.in",
    "docs/gem-grid.md", "docs/signal-relay.md", "fixtures/emit.py", "tests/consumer/av.c", "tests/consumer/boot.c",
    "tests/consumer/game.c", "tests/consumer/relay.c", "src/core.c", "src/cpu_bus.c",
    "src/vdp.c", "src/input.c", "src/psg.c", "src/state.c", "tools/colecoloco_probe.c",
)
EXPECTED_BENCHMARK_CHECKS = (
    "literal_ram", "literal_input", "literal_pixels", "frame_metadata",
    "nmi_status", "setup_sound", "audio_formula", "fresh_replay", "bounds", "timing",
)
EXPECTED_BENCHMARK_PCM_SHA256 = (
    "4fd3239af9e71272c29fc747fe9d4b18d44b09cc51b21caa12dc3af3505f08f9"
)


def valid_benchmark_result() -> dict:
    raw_epochs = (
        (0x7F, 0x7F, 0x7F, 0x7F),
        (0x3E, 0x73, 0x7D, 0x36),
        (0x3C, 0x36, 0x3A, 0x31),
        (0x7F, 0x7F, 0x7F, 0x7F),
    )
    epochs = [
        {
            "raw_input": list(raw),
            "scan_count": 2 * (index + 1),
            "nmi_count": 2 * (index + 1),
            "status": 128,
            "sound_marker": 52,
            "setup_marker": 165,
            "frame_number": 2 * (index + 1),
            "tick": 119472 * (index + 1),
            "pixel_bytes": 49152,
        }
        for index, raw in enumerate(raw_epochs)
    ]
    executions = [
        {
            "name": name,
            "epochs": [dict(epoch) for epoch in epochs],
            "audio_sample_count": 6408,
            "audio_sha256": EXPECTED_BENCHMARK_PCM_SHA256,
        }
        for name in ("warmup", "measured-1", "measured-2", "measured-3")
    ]
    return {
        "schema": "colecoloco.benchmark.v1",
        "execution": {
            "warmup_runs": 1,
            "measured_runs": 3,
            "fresh_replay_comparisons": 3,
            "epochs_per_run": 4,
            "epoch_ticks": 119472,
            "measured_ticks": 1433664,
            "aggregate_guest_ticks": 1911552,
            "advance_calls_total": 16,
            "measured_advance_calls": 12,
            "sample_bytes": 52452,
            "sample_corpus_bytes": 25632,
            "sample_bytes_limit": 1048576,
            "sample_count_per_run": 6408,
            "deadline_ms": 30000,
        },
        "checks": {name: True for name in EXPECTED_BENCHMARK_CHECKS},
        "semantic": {
            "sample_encoding": "little-endian-s16",
            "executions": executions,
            "fresh_replay": {
                "matching_measured_runs": 3,
                "audio_sample_count": 6408,
                "audio_sha256": EXPECTED_BENCHMARK_PCM_SHA256,
                "equal": True,
            },
        },
        "advance_timing": {
            "scope": "cv_machine_advance only",
            "total_seconds": 0.01,
            "throughput_tstates_per_second": 143366400.0,
            "latency_p50_seconds": 0.001,
            "latency_p95_seconds": 0.002,
            "latency_max_seconds": 0.002,
            "latency_samples": 12,
            "percentile_method": "nearest-rank",
        },
        "process_peak_rss": {"value": 2621440, "unit": "bytes"},
        "owned_storage_bytes": 330980,
    }


def benchmark_output(payload: dict) -> str:
    return check.BENCHMARK_RESULT_PREFIX + json.dumps(payload, separators=(",", ":")) + "\n"
EXPECTED_UNIT_TESTS = (
    ("DocsContractControls", "test_probe_howto_claims_are_current"),
    ("DocsContractControls", "test_public_text_stale_claims_fail_per_file"),
    ("VersionControls", "test_version_sources_agree"),
    ("BuildSafetyControls", "test_existing_nonowned_build_tree_is_rejected_before_checker_writes"),
    ("BuildSafetyControls", "test_existing_nonowned_prefix_is_preserved_and_rejected"),
    ("BuildSafetyControls", "test_repository_root_and_planning_prefix_are_rejected_without_writes"),
    ("BuildSafetyControls", "test_symlink_prefix_is_preserved_and_rejected"),
    ("BuildIdentityControls", "test_generated_identity_matches_debug_and_release_configurations"),
    ("ChildRunnerFaultControl", "test_nonzero_runner_child_is_not_successful_evidence"),
    ("ChildRunnerFaultControl", "test_runner_bounds_output_and_separates_timeout_and_launch_failures"),
    ("ChildRunnerFaultControl", "test_non_posix_process_supervision_refuses_before_launch"),
    ("FixtureOutputSafetyControls", "test_emitter_file_symlinks_are_rejected_without_writing_sentinels"),
    ("FixtureOutputSafetyControls", "test_generated_directory_symlinks_are_rejected_without_writing_sentinels"),
    ("FixtureOutputSafetyControls", "test_fixture_quarantine_restores_originals_after_failure"),
    ("FixtureOutputSafetyControls", "test_drifted_checked_in_shim_is_rejected"),
    ("InstalledDataAdmissionControls", "test_malformed_installed_metadata_json_is_rejected"),
    ("InstalledDataAdmissionControls", "test_oversized_installed_metadata_and_notice_are_rejected"),
    ("InstalledDataAdmissionControls", "test_incremental_source_copy_allowlist_is_closed"),
    ("InstalledDataAdmissionControls", "test_altered_installed_game_rules_are_rejected"),
    ("PackageArchiveControls", "test_normalized_archive_roundtrip_preserves_exact_payload"),
    ("PackageArchiveControls", "test_archive_roundtrip_retains_actual_boot_game_and_av_results"),
    ("PackageArchiveControls", "test_archive_roundtrip_validator_rejects_nested_tampering_and_bad_duration"),
    ("PackageArchiveControls", "test_archive_roundtrip_validator_is_version_aware"),
    ("PackageArchiveControls", "test_extracted_archive_refusal_controls_restore_and_readmit_bytes"),
    ("PackageArchiveControls", "test_owned_schema1_archive_is_replaceable_only_with_valid_av_proof"),
    ("PackageArchiveControls", "test_prior_version_report_is_replaceable_by_current_version"),
    ("PackageArchiveControls", "test_prior_report_may_list_only_retired_fixture_extras"),
    ("PackageArchiveControls", "test_admitted_report_replacement_refuses_inode_and_content_races"),
    ("PackageArchiveControls", "test_duplicate_json_keys_are_rejected_for_package_reports_and_metadata"),
    ("PackageArchiveControls", "test_unsafe_archive_names_are_rejected_before_extraction_writes"),
    ("PackageArchiveControls", "test_duplicate_links_and_special_members_are_rejected"),
    ("PackageArchiveControls", "test_unexpected_changed_and_non_normalized_members_are_rejected"),
    ("PackageArchiveControls", "test_archive_entry_file_and_aggregate_bounds_are_enforced"),
    ("PackageArchiveControls", "test_existing_qualification_file_is_never_replaced"),
    ("PackageArchiveControls", "test_malformed_package_report_is_preserved_and_rejected"),
    ("InstalledConsumerOutputControls", "test_success_records_do_not_hide_assertion_stderr"),
    ("BootLifecycleOutputControls", "test_boot_output_requires_the_closed_lifecycle_group_set"),
    ("InstalledConsumerOutputControls", "test_video_success_marker_does_not_hide_missing_proof"),
    ("InstalledConsumerOutputControls", "test_video_proof_does_not_hide_assertion_stderr"),
    ("InstalledConsumerOutputControls", "test_input_success_marker_does_not_hide_missing_proof"),
    ("InstalledConsumerOutputControls", "test_input_proof_does_not_hide_assertion_stderr"),
    ("InstalledConsumerOutputControls", "test_input_structured_result_requires_exact_single_record"),
    ("InstalledConsumerOutputControls", "test_input_aggregate_work_is_bounded"),
    ("InstalledConsumerOutputControls", "test_probe_fixture_aggregate_work_is_exact"),
    ("InstalledConsumerOutputControls", "test_probe_fixture_success_marker_does_not_hide_missing_proof"),
    ("InstalledConsumerOutputControls", "test_probe_fixture_proof_does_not_hide_assertion_stderr"),
    ("InstalledConsumerOutputControls", "test_probe_fixture_structured_result_requires_exact_single_record"),
    ("InstalledConsumerOutputControls", "test_probe_fixture_proof_must_appear_exactly_once"),
    ("InstalledConsumerOutputControls", "test_av_success_marker_does_not_hide_missing_proof"),
    ("InstalledConsumerOutputControls", "test_av_proof_does_not_hide_assertion_stderr"),
    ("InstalledConsumerOutputControls", "test_av_structured_result_requires_exact_single_record"),
    ("InstalledConsumerOutputControls", "test_av_audio_success_requires_one_proof"),
    ("InstalledConsumerOutputControls", "test_av_audio_result_requires_exact_single_record"),
    ("InstalledConsumerOutputControls", "test_av_audio_work_and_corpus_are_bounded"),
    ("InstalledConsumerOutputControls", "test_game_success_marker_does_not_hide_missing_proof"),
    ("InstalledConsumerOutputControls", "test_game_result_requires_exact_single_record"),
    ("ConsumerFaultTargetControls", "test_fault_controls_select_only_the_mutated_diagnostic_target"),
    ("DocsContractControls", "test_installed_docs_claims_are_current"),
    ("SourceMutationControls", "test_noise_wrong_variants_fail_their_vectors"),
    ("SourceMutationControls", "test_f_position_one_line_off_fails_guest_oracle"),
    ("SourceMutationControls", "test_register_write_latch_control"),
    ("SourceMutationControls", "test_fs_tracking_control"),
    ("SourceMutationControls", "test_megacart_banking_control"),
    ("SourceMutationControls", "test_old_state_load_control"),
    ("SourceMutationControls", "test_super_action_button_control"),
    ("CoreStackControls", "test_shipped_sources_have_small_stack_frames"),
    ("InstalledConsumerSelectionControls", "test_selected_target_builds_and_launches_only_it"),
    ("InstalledConsumerSelectionControls", "test_default_positive_builds_and_launches_all_six"),
    ("InstalledConsumerSelectionControls", "test_unknown_target_refuses_before_discovery_or_commands"),
    ("InstalledLayoutControls", "test_custom_gnu_install_dirs_are_used_for_package_surface"),
    ("FirmwareAdmissionControls", "test_public_firmware_size_constant_is_8192"),
    ("InventoryFaultControls", "test_empty_or_dropped_ctest_registration_is_rejected"),
    ("InventoryFaultControls", "test_missing_duplicate_and_unknown_required_ids_are_rejected"),
    ("InventoryFaultControls", "test_missing_duplicate_unexpected_and_skipped_evidence_fail_closed"),
    ("InventoryFaultControls", "test_ctest_prefixed_evidence_lines_are_parsed_exactly"),
    ("InventoryFaultControls", "test_repository_inventory_matches_independent_contract"),
    ("InventoryFaultControls", "test_package_integrity_subcase_inventory_is_closed"),
    ("InventoryFaultControls", "test_package_archive_control_inventory_is_closed"),
    ("InventoryFaultControls", "test_benchmark_correctness_is_required_by_inventory"),
    ("InventoryFaultControls", "test_benchmark_subcase_inventory_is_closed"),
    ("HostConsumerControls", "test_host_control_requires_its_exact_refusal"),
    ("HostConsumerControls", "test_host_pass_requires_every_proof_line"),
    ("BenchmarkResultControls", "test_valid_benchmark_result_matches_literal_contract"),
    ("BenchmarkResultControls", "test_benchmark_parser_accepts_only_closed_unavailable_rss_forms"),
    ("BenchmarkResultControls", "test_benchmark_parser_rejects_missing_duplicate_and_malformed_results"),
    ("BenchmarkResultControls", "test_benchmark_parser_rejects_nonfinite_and_inconsistent_timing"),
    ("BenchmarkResultControls", "test_benchmark_parser_rejects_false_semantics_and_bounds"),
    ("BenchmarkResultControls", "test_benchmark_source_copy_allowlist_is_separate_and_closed"),
    ("SanitizerControls", "test_missing_audio_sanitizer_instrumentation_is_rejected"),
    ("SanitizerControls", "test_missing_game_sanitizer_instrumentation_is_rejected"),
    ("SanitizerControls", "test_recoverable_ubsan_diagnostic_in_successful_ctest_is_rejected"),
    ("SanitizerControls", "test_instrumented_report_order_is_free_but_duplicates_are_rejected"),
    ("SanitizerControls", "test_instrumented_report_missing_vdp_contract_is_rejected"),
    ("SanitizerControls", "test_instrumented_report_missing_input_contract_is_rejected"),
    ("SanitizerControls", "test_instrumented_report_missing_psg_contract_is_rejected"),
    ("SanitizerControls", "test_instrumented_report_missing_replay_contract_is_rejected"),
    ("SanitizerControls", "test_instrumented_report_missing_or_skipped_boot_contract_is_rejected"),
    ("ProbeScanControls", "test_scan_reports_each_synthetic_case"),
    ("ProbeScanControls", "test_scan_output_is_paste_safe"),
    ("ProbeScanControls", "test_scan_refuses_links_special_files_and_bounds"),
    ("ProbeScanControls", "test_existing_pair_mode_still_works"),
    ("ProbeScanControls", "test_scan_mutations_fail_their_own_case"),
    ("StageTimingControls", "test_failing_stage_prints_once_and_stops_later_stages"),
    ("StageTimingControls", "test_ctest_seconds_print_after_a_failed_run_and_never_from_a_stale_report"),
    ("StageTimingControls", "test_stage_reports_its_own_outcome"),
)


EXPECTED_HOST_CONTROL_CASES = (
    "diagnostic-route", "short-step", "long-step", "stale-frame", "swap-channels",
    "short-audio-buffer", "lost-audio-block", "no-start", "raw-shift", "keep-opposites",
    "wrap-unused-code", "read-reserved-bits", "compose-by-value", "skip-restore",
    "skip-restore-quiet", "skip-new-session-restore", "skip-new-session-restore-quiet",
    "blank-on-refusal", "stop-on-refusal", "latch-on-refusal", "mute-on-refusal",
    "drop-input-on-refusal",
)


def _write_project_cache(build_dir: Path, source_dir: Path) -> None:
    build_dir.mkdir(parents=True)
    (build_dir / "CMakeCache.txt").write_text(
        f"CMAKE_HOME_DIRECTORY:INTERNAL={source_dir}\n"
        "CMAKE_INSTALL_INCLUDEDIR:PATH=include/custom\n"
        "CMAKE_INSTALL_LIBDIR:PATH=lib64\n",
        encoding="utf-8")


class BuildSafetyControls(unittest.TestCase):
    def test_repository_root_and_planning_prefix_are_rejected_without_writes(self) -> None:
        with tempfile.TemporaryDirectory(prefix="colecoloco-source-root-control-") as temp_name:
            root = Path(temp_name) / "checkout"
            planning = root / ".planning"
            planning.mkdir(parents=True)
            sentinel = planning / "sentinel.txt"
            sentinel.write_text("preserve", encoding="utf-8")
            with mock.patch.object(check, "ROOT", root), \
                    mock.patch.object(check, "run") as run_command:
                with self.assertRaisesRegex(check.CheckFailure, "source tree or one of its ancestors"):
                    check.installed_tracer(root, planning, Path("missing-fixture"),
                                           Path("missing-consumer"), None)
            run_command.assert_not_called()
            self.assertEqual(sentinel.read_text(encoding="utf-8"), "preserve")

    def test_existing_nonowned_build_tree_is_rejected_before_checker_writes(self) -> None:
        with tempfile.TemporaryDirectory(prefix="colecoloco-nonowned-build-control-") as temp_name:
            temp = Path(temp_name)
            root = temp / "checkout"
            root.mkdir()
            foreign_build = temp / "foreign-build"
            foreign_build.mkdir()
            sentinel = foreign_build / "sentinel.txt"
            sentinel.write_text("preserve", encoding="utf-8")
            with mock.patch.object(check, "ROOT", root), \
                    mock.patch.object(check, "run") as run_command, \
                    mock.patch.object(check, "generate_and_verify_fixtures") as generate:
                with self.assertRaisesRegex(check.CheckFailure, "not an existing CMake build tree"):
                    check.canonical_check(foreign_build)
            run_command.assert_not_called()
            generate.assert_not_called()
            self.assertEqual(sentinel.read_text(encoding="utf-8"), "preserve")

    def test_existing_nonowned_prefix_is_preserved_and_rejected(self) -> None:
        with tempfile.TemporaryDirectory(prefix="colecoloco-prefix-control-") as temp_name:
            temp = Path(temp_name)
            root = temp / "checkout"
            root.mkdir()
            build = temp / "build"
            _write_project_cache(build, root)
            prefix = build / "caller-prefix"
            prefix.mkdir()
            sentinel = prefix / "sentinel.txt"
            sentinel.write_text("preserve", encoding="utf-8")
            with mock.patch.object(check, "ROOT", root), mock.patch.object(check, "run") as run_command:
                with self.assertRaisesRegex(check.CheckFailure, "existing caller-owned prefix"):
                    check.installed_tracer(build, prefix, Path("missing-fixture"),
                                           Path("missing-consumer"), None)
            run_command.assert_not_called()
            self.assertEqual(sentinel.read_text(encoding="utf-8"), "preserve")

    def test_symlink_prefix_is_preserved_and_rejected(self) -> None:
        with tempfile.TemporaryDirectory(prefix="colecoloco-symlink-prefix-control-") as temp_name:
            temp = Path(temp_name)
            root = temp / "checkout"
            root.mkdir()
            build = temp / "build"
            _write_project_cache(build, root)
            destination = temp / "outside-prefix"
            destination.mkdir()
            sentinel = destination / "sentinel.txt"
            sentinel.write_text("preserve", encoding="utf-8")
            prefix = build / "prefix-link"
            prefix.symlink_to(destination, target_is_directory=True)
            with mock.patch.object(check, "ROOT", root), mock.patch.object(check, "run") as run_command:
                with self.assertRaisesRegex(check.CheckFailure, "is a symlink"):
                    check.installed_tracer(build, prefix, Path("missing-fixture"),
                                           Path("missing-consumer"), None)
            run_command.assert_not_called()
            self.assertEqual(sentinel.read_text(encoding="utf-8"), "preserve")


class StageTimingControls(unittest.TestCase):
    def _stage_lines(self, output: str) -> list[tuple[str, str]]:
        lines = [line for line in output.splitlines() if line.startswith("STAGE ")]
        matches = [re.fullmatch(r"STAGE (\S+) \d+\.\d{3}s (\S+)", line) for line in lines]
        self.assertNotIn(None, matches, output)
        return [(match[1], match[2]) for match in matches]

    def test_failing_stage_prints_once_and_stops_later_stages(self) -> None:
        for failure, message in (
                ("command", "^injected CTest failure$"),
                ("empty", "^CTest reported an empty test run$")):
            def run_command(command: list[str], **_kwargs: object) -> mock.Mock:
                if command[0] == "ctest" and "--output-junit" in command:
                    if failure == "command":
                        raise check.CheckFailure("injected CTest failure")
                    return mock.Mock(stdout="No tests were found!!!", stderr="")
                return mock.Mock(stdout="", stderr="")

            with self.subTest(failure=failure), \
                    tempfile.TemporaryDirectory(prefix="colecoloco-stage-control-") as temp_name:
                with mock.patch.object(check, "run", side_effect=run_command), \
                        mock.patch.object(check, "generate_and_verify_fixtures"), \
                        mock.patch.object(check, "verify_vdp_oracle_manifest"), \
                        mock.patch.object(check, "check_source_relay"), \
                        mock.patch.object(check, "check_ctest_inventory"), \
                        mock.patch("sys.stdout", new_callable=io.StringIO) as stdout:
                    with self.assertRaisesRegex(check.CheckFailure, message):
                        check.canonical_check(Path(temp_name) / "build")
                self.assertEqual(self._stage_lines(stdout.getvalue()), [
                    ("source_and_fixture", "passed"),
                    ("normal_configure_build", "passed"),
                    ("source_relay_and_inventory", "passed"),
                    ("normal_ctest", "failed"),
                ])

    def test_ctest_seconds_print_after_a_failed_run_and_never_from_a_stale_report(self) -> None:
        for writes_report in (True, False):
            def run_command(command: list[str], **_kwargs: object) -> mock.Mock:
                if command[0] == "ctest" and "--output-junit" in command:
                    if writes_report:
                        Path(command[command.index("--output-junit") + 1]).write_text(
                            '<testsuite><testcase name="quick" time="0.5" status="run"/>'
                            '<testcase name="slow" time="2" status="fail"/></testsuite>',
                            encoding="utf-8")
                    raise check.CheckFailure("injected CTest failure")
                return mock.Mock(stdout="", stderr="")

            with self.subTest(writes_report=writes_report), \
                    tempfile.TemporaryDirectory(prefix="colecoloco-seconds-control-") as temp_name:
                build = Path(temp_name) / "build"
                if not writes_report:
                    (build / "check").mkdir(parents=True)
                    (build / "CMakeCache.txt").write_text(
                        f"CMAKE_HOME_DIRECTORY:INTERNAL={ROOT}\n", encoding="utf-8")
                    (build / "check/ctest.xml").write_text(
                        '<testsuite><testcase name="stale" time="9"/></testsuite>', encoding="utf-8")
                with mock.patch.object(check, "run", side_effect=run_command), \
                        mock.patch.object(check, "generate_and_verify_fixtures"), \
                        mock.patch.object(check, "verify_vdp_oracle_manifest"), \
                        mock.patch.object(check, "check_source_relay"), \
                        mock.patch.object(check, "check_ctest_inventory"), \
                        mock.patch("sys.stdout", new_callable=io.StringIO) as stdout:
                    with self.assertRaisesRegex(check.CheckFailure, "^injected CTest failure$"):
                        check.canonical_check(build)
                lines = [line for line in stdout.getvalue().splitlines() if line.startswith("TEST ")]
                self.assertEqual(lines, ["TEST slow 2.000s fail", "TEST quick 0.500s run"]
                                 if writes_report else
                                 ["TEST seconds unavailable: no readable ctest.xml"])

    def test_stage_reports_its_own_outcome(self) -> None:
        durations: dict[str, float] = {}
        with mock.patch("sys.stdout", new_callable=io.StringIO) as stdout:
            with check.timed_stage("normal", durations):
                pass
            with check.timed_stage("absent", durations) as stage:
                stage["outcome"] = "unsupported"
            with self.assertRaisesRegex(check.CheckFailure, "^injected stage failure$"):
                with check.timed_stage("broken", durations):
                    raise check.CheckFailure("injected stage failure")
        self.assertEqual(self._stage_lines(stdout.getvalue()), [
            ("normal", "passed"), ("absent", "unsupported"), ("broken", "failed")])
        self.assertEqual(list(durations), ["normal", "absent", "broken"])


class BuildIdentityControls(unittest.TestCase):
    def _configure_identity(self, build_dir: Path, configuration: str) -> dict:
        command = ["cmake", "-S", str(ROOT), "-B", str(build_dir),
                   "-DBUILD_TESTING=OFF", "-DCOLECOLOCO_BUILD_DIAGNOSTICS=ON"]
        command.append(f"-DCMAKE_BUILD_TYPE={configuration}")
        result = subprocess.run(command, cwd=ROOT, capture_output=True, text=True,
                                timeout=60, check=False)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        identity_path = build_dir / "generated" / configuration / "build-identity.json"
        self.assertTrue(identity_path.is_file(), f"missing generated identity: {identity_path}")
        identity = json.loads(identity_path.read_text(encoding="utf-8"))
        self.assertEqual(identity["project"], "ColecoLoco")
        self.assertEqual(identity["version"], "0.8.0")
        self.assertEqual(identity["configuration"], configuration)
        return identity

    def test_generated_identity_matches_debug_and_release_configurations(self) -> None:
        with tempfile.TemporaryDirectory(prefix="colecoloco-build-identity-control-") as temp_name:
            root = Path(temp_name)
            for configuration in ("Debug", "Release"):
                with self.subTest(generator="default", configuration=configuration):
                    self._configure_identity(root / f"single-{configuration}", configuration)

            cmake_help = subprocess.run(["cmake", "--help"], capture_output=True,
                                        text=True, timeout=30, check=True).stdout
            if "Ninja Multi-Config" in cmake_help and shutil.which("ninja"):
                multi_build = root / "multi-config"
                result = subprocess.run(
                    ["cmake", "-S", str(ROOT), "-B", str(multi_build),
                     "-G", "Ninja Multi-Config", "-DBUILD_TESTING=OFF",
                     "-DCOLECOLOCO_BUILD_DIAGNOSTICS=ON"],
                    cwd=ROOT, capture_output=True, text=True, timeout=60, check=False)
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                for configuration in ("Debug", "Release"):
                    with self.subTest(generator="Ninja Multi-Config", configuration=configuration):
                        identity_path = (multi_build / "generated" / configuration /
                                         "build-identity.json")
                        self.assertTrue(identity_path.is_file(),
                                        f"missing generated identity: {identity_path}")
                        identity = json.loads(identity_path.read_text(encoding="utf-8"))
                        self.assertEqual(identity["project"], "ColecoLoco")
                        self.assertEqual(identity["version"], "0.8.0")
                        self.assertEqual(identity["configuration"], configuration)


class FixtureOutputSafetyControls(unittest.TestCase):
    def _assert_symlink_rejected(self, relative_output: str, *, directory: bool) -> None:
        with tempfile.TemporaryDirectory(prefix="colecoloco-emitter-symlink-control-") as temp_name:
            temp = Path(temp_name)
            build = temp / "build"
            outside = temp / "outside"
            outside.mkdir()
            output = build / relative_output
            if directory:
                output.parent.mkdir(parents=True, exist_ok=True)
                output.symlink_to(outside, target_is_directory=True)
                targets = [outside / name for name in (
                    "shim.inc", "shim.bin", "cartridge.bin", "manifest.generated.json")]
                if relative_output == "generated":
                    targets = [outside / "shim.inc"] + [
                        outside / "fixtures" / name for name in (
                            "shim.bin", "cartridge.bin", "video.bin", "input.bin",
                            "av.bin", "gem-grid.bin", "gem-grid-counter-wrap.bin",
                            "firmware.bin", "firmware-alt.bin", "boot-a.bin",
                            "boot-b.bin", "firmware-loop.bin", "boot-bad-signature.bin",
                            "boot-bad-pointer.bin", "boot-loop-entry.bin", "manifest.generated.json")]
            else:
                output.parent.mkdir(parents=True, exist_ok=True)
                targets = [outside / output.name]
                output.symlink_to(targets[0])
            for target in targets:
                target.parent.mkdir(parents=True, exist_ok=True)
                target.write_text("preserve", encoding="utf-8")

            with mock.patch.object(check, "run") as emitter:
                with self.assertRaisesRegex(check.CheckFailure, "symlink"):
                    check.generate_and_verify_fixtures(build)
            emitter.assert_not_called()
            for target in targets:
                self.assertEqual(target.read_text(encoding="utf-8"), "preserve")

    def test_generated_directory_symlinks_are_rejected_without_writing_sentinels(self) -> None:
        for relative_output in ("generated", "generated/fixtures"):
            with self.subTest(path=relative_output):
                self._assert_symlink_rejected(relative_output, directory=True)

    def test_drifted_checked_in_shim_is_rejected(self) -> None:
        with tempfile.TemporaryDirectory(prefix="colecoloco-shim-drift-control-") as temp_name:
            temp = Path(temp_name)
            include = temp / "emitted/shim.inc"
            check.run([sys.executable, str(ROOT / "fixtures/emit.py"),
                       "--out-dir", str(temp / "emitted/fixtures"),
                       "--include", str(include)], cwd=ROOT)
            emitted = include.read_bytes()
            check.require_checked_in_shim(emitted)
            # Control: the same emitter output against a stale checked-in copy.
            stale = bytearray((ROOT / "src/shim.inc").read_bytes())
            stale[len(stale) // 2] ^= 1
            (temp / "src").mkdir()
            (temp / "src/shim.inc").write_bytes(bytes(stale))
            with mock.patch.object(check, "ROOT", temp):
                with self.assertRaisesRegex(
                        check.CheckFailure,
                        "checked-in src/shim.inc differs from fixtures/emit.py output"):
                    check.require_checked_in_shim(emitted)

    def test_fixture_quarantine_restores_originals_after_failure(self) -> None:
        with tempfile.TemporaryDirectory(prefix="colecoloco-fixture-quarantine-control-") as temp_name:
            build = Path(temp_name)
            source = build / "generated/fixtures"
            source.mkdir(parents=True)
            image = source / "av.bin"
            image.write_bytes(b"original fixture bytes")
            with self.assertRaisesRegex(RuntimeError, "injected runtime failure"):
                with check.quarantine_generated_fixtures(build):
                    self.assertFalse(source.exists())
                    raise RuntimeError("injected runtime failure")
            self.assertEqual(image.read_bytes(), b"original fixture bytes")
            self.assertEqual(list(source.parent.iterdir()), [source])

    def test_emitter_file_symlinks_are_rejected_without_writing_sentinels(self) -> None:
        for relative_output in (
            "generated/shim.inc",
            "generated/fixtures/shim.bin",
            "generated/fixtures/cartridge.bin",
            "generated/fixtures/video.bin",
            "generated/fixtures/input.bin",
            "generated/fixtures/av.bin",
            "generated/fixtures/gem-grid.bin",
            "generated/fixtures/gem-grid-counter-wrap.bin",
            "generated/fixtures/signal-relay.bin",
            "generated/fixtures/firmware.bin",
            "generated/fixtures/firmware-alt.bin",
            "generated/fixtures/boot-a.bin",
            "generated/fixtures/boot-b.bin",
            "generated/fixtures/firmware-loop.bin",
            "generated/fixtures/boot-bad-signature.bin",
            "generated/fixtures/boot-bad-pointer.bin",
            "generated/fixtures/boot-loop-entry.bin",
            "generated/fixtures/manifest.generated.json",
        ):
            with self.subTest(path=relative_output):
                self._assert_symlink_rejected(relative_output, directory=False)


class InventoryFaultControls(unittest.TestCase):
    def test_repository_inventory_matches_independent_contract(self) -> None:
        inventory = check.load_json(ROOT / "tests/inventory.json")
        self.assertEqual(inventory.get("required_ids"), list(EXPECTED_IDS))
        self.assertEqual(inventory.get("required_ctest"), list(EXPECTED_CTEST))
        self.assertEqual(inventory.get("boot_result_groups"), list(check.BOOT_RESULT_NAMES))
        self.assertEqual(inventory.get("boot_tick_cases"), list(check.BOOT_TICK_CASES))
        self.assertEqual(inventory.get("game_result_groups"), list(check.GAME_RESULT_NAMES))
        self.assertEqual(inventory.get("game_scenarios"), list(EXPECTED_GAME_SCENARIOS))
        self.assertEqual(inventory.get("game_replay_scenarios"),
                         list(EXPECTED_GAME_REPLAY_SCENARIOS))
        self.assertEqual(inventory.get("game_replay_schedules"),
                         list(EXPECTED_GAME_REPLAY_SCHEDULES))
        self.assertEqual(inventory.get("game_control_cases"),
                         list(EXPECTED_GAME_CONTROL_CASES))
        self.assertEqual(inventory.get("package_integrity_cases"), list(EXPECTED_PACKAGE_INTEGRITY_CASES))
        self.assertEqual(inventory.get("package_archive_control_cases"),
                         list(EXPECTED_PACKAGE_ARCHIVE_CONTROL_CASES))
        self.assertEqual(inventory.get("benchmark_subcases"), list(EXPECTED_BENCHMARK_SUBCASES))
        self.assertEqual(inventory.get("host_control_cases"), list(EXPECTED_HOST_CONTROL_CASES))
        check.validate_inventory_contract(inventory)

    def test_benchmark_correctness_is_required_by_inventory(self) -> None:
        inventory = check.load_json(ROOT / "tests/inventory.json")
        self.assertIn("benchmark.correctness", inventory.get("required_ids", []))

    def test_benchmark_subcase_inventory_is_closed(self) -> None:
        inventory = check.load_json(ROOT / "tests/inventory.json")
        self.assertEqual(inventory.get("benchmark_subcases"), list(EXPECTED_BENCHMARK_SUBCASES))
        for mutated in (
            list(EXPECTED_BENCHMARK_SUBCASES[:-1]),
            list(EXPECTED_BENCHMARK_SUBCASES) + ["unexpected"],
            list(reversed(EXPECTED_BENCHMARK_SUBCASES)),
        ):
            with self.subTest(cases=mutated):
                candidate = dict(inventory)
                candidate["benchmark_subcases"] = mutated
                with self.assertRaisesRegex(check.CheckFailure, "benchmark subcases"):
                    check.validate_inventory_contract(candidate)

    def test_missing_duplicate_and_unknown_required_ids_are_rejected(self) -> None:
        good = {"required_ids": list(EXPECTED_IDS), "required_ctest": list(EXPECTED_CTEST),
                "boot_result_groups": list(check.BOOT_RESULT_NAMES),
                "boot_tick_cases": list(check.BOOT_TICK_CASES),
                "game_result_groups": list(check.GAME_RESULT_NAMES),
                "game_scenarios": list(EXPECTED_GAME_SCENARIOS),
                "game_replay_scenarios": list(EXPECTED_GAME_REPLAY_SCENARIOS),
                "game_replay_schedules": list(EXPECTED_GAME_REPLAY_SCHEDULES),
                "game_control_cases": list(EXPECTED_GAME_CONTROL_CASES),
                "package_integrity_cases": list(EXPECTED_PACKAGE_INTEGRITY_CASES),
                "package_archive_control_cases": list(EXPECTED_PACKAGE_ARCHIVE_CONTROL_CASES),
                "benchmark_subcases": list(EXPECTED_BENCHMARK_SUBCASES),
                "host_control_cases": list(EXPECTED_HOST_CONTROL_CASES)}
        for mutated in (
            {"required_ids": list(EXPECTED_IDS[:-1]), "required_ctest": list(EXPECTED_CTEST),
             "boot_result_groups": list(check.BOOT_RESULT_NAMES),
             "boot_tick_cases": list(check.BOOT_TICK_CASES),
             "game_result_groups": list(check.GAME_RESULT_NAMES),
             "game_scenarios": list(EXPECTED_GAME_SCENARIOS),
             "game_replay_scenarios": list(EXPECTED_GAME_REPLAY_SCENARIOS),
             "game_replay_schedules": list(EXPECTED_GAME_REPLAY_SCHEDULES),
             "game_control_cases": list(EXPECTED_GAME_CONTROL_CASES),
             "package_integrity_cases": list(EXPECTED_PACKAGE_INTEGRITY_CASES),
             "package_archive_control_cases": list(EXPECTED_PACKAGE_ARCHIVE_CONTROL_CASES),
             "benchmark_subcases": list(EXPECTED_BENCHMARK_SUBCASES),
             "host_control_cases": list(EXPECTED_HOST_CONTROL_CASES)},
            {"required_ids": list(EXPECTED_IDS) + [EXPECTED_IDS[0]],
             "required_ctest": list(EXPECTED_CTEST),
             "boot_result_groups": list(check.BOOT_RESULT_NAMES),
             "boot_tick_cases": list(check.BOOT_TICK_CASES),
             "game_result_groups": list(check.GAME_RESULT_NAMES),
             "game_scenarios": list(EXPECTED_GAME_SCENARIOS),
             "game_replay_scenarios": list(EXPECTED_GAME_REPLAY_SCENARIOS),
             "game_replay_schedules": list(EXPECTED_GAME_REPLAY_SCHEDULES),
             "game_control_cases": list(EXPECTED_GAME_CONTROL_CASES),
             "package_integrity_cases": list(EXPECTED_PACKAGE_INTEGRITY_CASES),
             "package_archive_control_cases": list(EXPECTED_PACKAGE_ARCHIVE_CONTROL_CASES),
             "benchmark_subcases": list(EXPECTED_BENCHMARK_SUBCASES),
             "host_control_cases": list(EXPECTED_HOST_CONTROL_CASES)},
            {"required_ids": list(EXPECTED_IDS) + ["control.unknown"],
             "required_ctest": list(EXPECTED_CTEST),
             "boot_result_groups": list(check.BOOT_RESULT_NAMES),
             "boot_tick_cases": list(check.BOOT_TICK_CASES),
             "game_result_groups": list(check.GAME_RESULT_NAMES),
             "game_scenarios": list(EXPECTED_GAME_SCENARIOS),
             "game_replay_scenarios": list(EXPECTED_GAME_REPLAY_SCENARIOS),
             "game_replay_schedules": list(EXPECTED_GAME_REPLAY_SCHEDULES),
             "game_control_cases": list(EXPECTED_GAME_CONTROL_CASES),
             "package_integrity_cases": list(EXPECTED_PACKAGE_INTEGRITY_CASES),
             "package_archive_control_cases": list(EXPECTED_PACKAGE_ARCHIVE_CONTROL_CASES),
             "benchmark_subcases": list(EXPECTED_BENCHMARK_SUBCASES),
             "host_control_cases": list(EXPECTED_HOST_CONTROL_CASES)},
        ):
            with self.subTest(ids=mutated["required_ids"][-2:]):
                with self.assertRaises(check.CheckFailure):
                    check.validate_inventory_contract(mutated)
        check.validate_inventory_contract(good)

    def test_package_integrity_subcase_inventory_is_closed(self) -> None:
        inventory = check.load_json(ROOT / "tests/inventory.json")
        self.assertEqual(inventory["package_integrity_cases"], list(EXPECTED_PACKAGE_INTEGRITY_CASES))
        for mutated in (
            list(EXPECTED_PACKAGE_INTEGRITY_CASES[:-1]),
            list(EXPECTED_PACKAGE_INTEGRITY_CASES) + ["unexpected"],
            list(reversed(EXPECTED_PACKAGE_INTEGRITY_CASES)),
        ):
            with self.subTest(cases=mutated):
                inventory["package_integrity_cases"] = mutated
                with self.assertRaisesRegex(check.CheckFailure, "closed twelve-case"):
                    check.validate_inventory_contract(inventory)

    def test_package_archive_control_inventory_is_closed(self) -> None:
        inventory = check.load_json(ROOT / "tests/inventory.json")
        self.assertEqual(inventory["package_archive_control_cases"],
                         list(EXPECTED_PACKAGE_ARCHIVE_CONTROL_CASES))
        for mutated in (
            list(EXPECTED_PACKAGE_ARCHIVE_CONTROL_CASES[:-1]),
            list(EXPECTED_PACKAGE_ARCHIVE_CONTROL_CASES) + ["unexpected"],
            list(reversed(EXPECTED_PACKAGE_ARCHIVE_CONTROL_CASES)),
        ):
            with self.subTest(cases=mutated):
                candidate = dict(inventory)
                candidate["package_archive_control_cases"] = mutated
                with self.assertRaisesRegex(check.CheckFailure, "package archive controls"):
                    check.validate_inventory_contract(candidate)

    def test_missing_duplicate_unexpected_and_skipped_evidence_fail_closed(self) -> None:
        valid = [{"id": evidence_id, "status": "passed"} for evidence_id in EXPECTED_IDS]
        check.validate_evidence_records(valid, EXPECTED_IDS)

        missing = valid[:-1]
        with self.assertRaisesRegex(check.CheckFailure, "evidence inventory mismatch"):
            check.validate_evidence_records(missing, EXPECTED_IDS)

        duplicate = valid + [valid[0]]
        with self.assertRaisesRegex(check.CheckFailure, "duplicate IDs"):
            check.validate_evidence_records(duplicate, EXPECTED_IDS)

        unexpected = valid + [{"id": "control.unexpected", "status": "passed"}]
        with self.assertRaisesRegex(check.CheckFailure, "evidence inventory mismatch"):
            check.validate_evidence_records(unexpected, EXPECTED_IDS)

        skipped = [dict(record) for record in valid]
        skipped[0]["status"] = "skipped"
        with self.assertRaisesRegex(check.CheckFailure, "skipped"):
            check.validate_evidence_records(skipped, EXPECTED_IDS)

    def test_empty_or_dropped_ctest_registration_is_rejected(self) -> None:
        check.validate_ctest_names(list(EXPECTED_CTEST), EXPECTED_CTEST)
        with self.assertRaisesRegex(check.CheckFailure, "empty"):
            check.validate_ctest_names([], EXPECTED_CTEST)
        with self.assertRaisesRegex(check.CheckFailure, "CTest inventory mismatch"):
            check.validate_ctest_names(list(EXPECTED_CTEST[:-1]), EXPECTED_CTEST)
        with self.assertRaisesRegex(check.CheckFailure, "CTest inventory mismatch"):
            check.validate_ctest_names(list(EXPECTED_CTEST) + ["harness.extra"], EXPECTED_CTEST)
        with self.assertRaisesRegex(check.CheckFailure, "CTest inventory mismatch"):
            check.validate_ctest_names(list(EXPECTED_CTEST) + ["api.contract"], EXPECTED_CTEST)

    def test_ctest_prefixed_evidence_lines_are_parsed_exactly(self) -> None:
        parsed = check.parse_evidence_records(
            "1: EVIDENCE api.lifecycle:passed\n"
            "EVIDENCE control.runner_failure:passed\n"
            "1: regular chatter mentioning EVIDENCE api.fake:passed\n"
        )
        self.assertEqual(parsed, [
            {"id": "api.lifecycle", "status": "passed"},
            {"id": "control.runner_failure", "status": "passed"},
        ])


class ChildRunnerFaultControl(unittest.TestCase):
    def test_nonzero_runner_child_is_not_successful_evidence(self) -> None:
        with self.assertRaises(check.CheckFailure) as raised:
            check.run([sys.executable, str(Path(__file__)), "--child-failure"], cwd=ROOT)
        message = str(raised.exception)
        self.assertIn("command exited 37", message)
        self.assertIn("injected child exited before emitting evidence", message)
        self.assertNotIn("exceeded", message)

    def test_runner_bounds_output_and_separates_timeout_and_launch_failures(self) -> None:
        flood = (
            "import sys, time; sys.stdout.buffer.write(b'x' * 8192); "
            "sys.stdout.flush(); time.sleep(30)"
        )
        with mock.patch.object(check, "MAX_SUBPROCESS_OUTPUT_BYTES", 1024):
            with self.assertRaisesRegex(check.CheckFailure, "output bound of 1024 bytes"):
                check.run([sys.executable, "-c", flood], cwd=ROOT, timeout=5)

        with self.assertRaisesRegex(check.CheckFailure, "timed out after 0.1s"):
            check.run([sys.executable, "-c", "import time; time.sleep(30)"],
                      cwd=ROOT, timeout=0.1)

        with tempfile.TemporaryDirectory(prefix="colecoloco-missing-command-") as temp_name:
            missing = Path(temp_name) / "not-installed-command"
            with self.assertRaisesRegex(check.CheckFailure, "command could not launch"):
                check.run([str(missing)], cwd=ROOT, timeout=1)

    def test_non_posix_process_supervision_refuses_before_launch(self) -> None:
        with mock.patch.object(check.os, "name", "nt"), \
                mock.patch.object(check.subprocess, "Popen") as launch:
            with self.assertRaisesRegex(check.CheckFailure, "requires POSIX process-group supervision"):
                check.capture_process([sys.executable, "-c", "pass"], cwd=ROOT)
        launch.assert_not_called()


class InstalledLayoutControls(unittest.TestCase):
    def test_custom_gnu_install_dirs_are_used_for_package_surface(self) -> None:
        with tempfile.TemporaryDirectory(prefix="colecoloco-custom-layout-control-") as temp_name:
            prefix = Path(temp_name)
            header = prefix / "include/custom/colecoloco.h"
            header.parent.mkdir(parents=True)
            header.write_text("/* public API */\n", encoding="utf-8")
            config = prefix / "lib64/cmake/ColecoLoco/ColecoLocoConfig.cmake"
            config.parent.mkdir(parents=True)
            config.write_text("include(ColecoLocoTargets.cmake)\n", encoding="utf-8")
            check.verify_installed_public_surface(prefix, Path("include/custom"), Path("lib64"))
            self.assertEqual(check.relative_install_dir("data/vendor", "CMAKE_INSTALL_DATADIR", prefix),
                             Path("data/vendor"))
            for unsafe in ("/outside/include", "../outside", "lib/../../outside", "C:\\outside"):
                with self.subTest(install_dir=unsafe):
                    with self.assertRaisesRegex(check.CheckFailure, "stay inside"):
                        check.relative_install_dir(unsafe, "CMAKE_INSTALL_LIBDIR", prefix)
            outside = Path(temp_name) / "outside"
            outside.mkdir()
            (prefix / "linked").symlink_to(outside, target_is_directory=True)
            with self.assertRaisesRegex(check.CheckFailure, "symlink"):
                check.relative_install_dir("linked/data", "CMAKE_INSTALL_DATADIR", prefix)


class FirmwareAdmissionControls(unittest.TestCase):
    def test_public_firmware_size_constant_is_8192(self) -> None:
        header = (ROOT / "include/colecoloco.h").read_text(encoding="utf-8")
        values = re.findall(r"\bCV_FIRMWARE_SIZE_BYTES\s*=\s*(\d+)\b", header)
        self.assertEqual(values, ["8192"], "public normal firmware extent must be exactly 8192 bytes")


class InstalledDataAdmissionControls(unittest.TestCase):
    def test_incremental_source_copy_allowlist_is_closed(self) -> None:
        self.assertEqual(check.INCREMENTAL_SOURCE_FILES, EXPECTED_INCREMENTAL_SOURCE_FILES)

    def test_altered_installed_game_rules_are_rejected(self) -> None:
        source = ROOT / "docs/gem-grid.md"
        original = source.read_bytes()
        with tempfile.TemporaryDirectory(prefix="colecoloco-altered-game-rules-control-") as temp_name:
            data_dir = Path(temp_name)
            docs = data_dir / "docs"
            docs.mkdir()
            (docs / "gem-grid.md").write_bytes(original + b"\nchanged")
            checked_manifest = {
                "game_oracle": {
                    "rules": {
                        "path": "docs/gem-grid.md",
                        "sha256": check.sha256(original),
                    },
                },
            }
            with self.assertRaisesRegex(
                    check.CheckFailure,
                    "installed source recipe differs from its admitted source: docs/gem-grid.md"):
                check.verify_installed_game_rules(data_dir, checked_manifest)

    def test_malformed_installed_metadata_json_is_rejected(self) -> None:
        with tempfile.TemporaryDirectory(prefix="colecoloco-malformed-metadata-control-") as temp_name:
            metadata = Path(temp_name) / "manifest.json"
            metadata.write_text("{\"schema\":", encoding="utf-8")
            with self.assertRaisesRegex(check.CheckFailure, "malformed JSON"):
                check._load_bounded_json(metadata, "manifest.json")

    def test_oversized_installed_metadata_and_notice_are_rejected(self) -> None:
        with tempfile.TemporaryDirectory(prefix="colecoloco-oversized-metadata-control-") as temp_name:
            metadata = Path(temp_name) / "manifest.json"
            metadata.write_bytes(b"x" * (check.MAX_METADATA_BYTES + 1))
            with self.assertRaisesRegex(check.CheckFailure, "1048576-byte bound"):
                check._bounded_bytes(metadata, "manifest.json")
            notice = Path(temp_name) / "NOTICE.z80"
            notice.write_bytes(b"n" * (check.MAX_METADATA_BYTES + 1))
            with self.assertRaisesRegex(check.CheckFailure, "NOTICE.z80 exceeds"):
                check._bounded_bytes(notice, "NOTICE.z80")


class PackageArchiveControls(unittest.TestCase):
    @staticmethod
    def _file_record(content: bytes) -> dict[str, object]:
        return {"type": "file", "size": len(content), "sha256": check.sha256(content)}

    @classmethod
    def _small_expected(cls, content: bytes = b"fixture") -> dict[str, dict[str, object]]:
        return {
            "pkg": {"type": "directory", "size": 0, "sha256": ""},
            "pkg/data": {"type": "directory", "size": 0, "sha256": ""},
            "pkg/data/image.bin": cls._file_record(content),
        }

    @staticmethod
    def _archive(members: list[tuple[str, str, bytes]]) -> bytes:
        result = io.BytesIO()
        with tarfile.open(fileobj=result, mode="w", format=tarfile.USTAR_FORMAT) as archive:
            for name, kind, content in members:
                info = tarfile.TarInfo(name)
                info.uid = 0
                info.gid = 0
                info.uname = ""
                info.gname = ""
                info.mtime = 0
                if kind == "directory":
                    info.type = tarfile.DIRTYPE
                    info.mode = 0o755
                elif kind == "symlink":
                    info.type = tarfile.SYMTYPE
                    info.mode = 0o777
                    info.linkname = "target"
                elif kind == "special":
                    info.type = tarfile.CHRTYPE
                    info.mode = 0o600
                else:
                    info.type = tarfile.REGTYPE
                    info.mode = 0o644
                    info.size = len(content)
                archive.addfile(info, io.BytesIO(content) if kind == "file" else None)
        return result.getvalue()

    @staticmethod
    def _valid_archive_results() -> tuple[dict, dict, dict]:
        boot_output = "BOOT_PROOF normal-firmware:passed\n" + "".join(
            f"BOOT_RESULT {name}:passed\n" for name in check.BOOT_RESULT_NAMES
        ) + "".join(f"BOOT_TICKS {name}:8192\n" for name in check.BOOT_TICK_CASES)
        boot = check.validate_boot_consumer_output(boot_output, "", "archive")
        game = check.validate_game_consumer_output(
            InstalledConsumerOutputControls.game_output(), "", "archive")
        av_output = (
            "AV_RESULT samples=1602 frame=2 guest_ticks=119472 scans=2 nmi=2 pixel_bytes=49152\n"
            + check.AV_CONSUMER_SUCCESS + "\n"
            + "AUDIO_RESULT rate=48000 format=1 replay_runs=5 samples_per_run=6408 "
            "final_tick=477888 frame=8 nmi=8 literal_cases=5 public_contracts=1 "
            "guest_ticks=2816580 corpus_bytes=171360\n"
            + check.AV_AUDIO_SUCCESS + "\n"
        )
        av = check.validate_av_consumer_output(av_output, "", "archive")
        return boot, game, av

    @classmethod
    def _valid_legacy_archive_roundtrip(cls) -> dict:
        boot, game, av = cls._valid_archive_results()
        return {
            "status": "passed",
            "boot_result": boot,
            "game_result": game,
            "av_result": av,
            "controls": {name: "passed" for name in check.PACKAGE_ARCHIVE_CONTROL_NAMES},
            "duration_seconds": 1.25,
        }

    @classmethod
    def _valid_archive_roundtrip(cls) -> dict:
        roundtrip = cls._valid_legacy_archive_roundtrip()
        roundtrip["cartridge_result"] = check._expected_archive_cartridge_result()
        roundtrip["video_modes_result"] = check._expected_archive_video_modes_result()
        return roundtrip

    def test_normalized_archive_roundtrip_preserves_exact_payload(self) -> None:
        with tempfile.TemporaryDirectory(prefix="colecoloco-archive-roundtrip-control-") as temp_name:
            root = Path(temp_name)
            prefix = root / "prefix"
            (prefix / "include").mkdir(parents=True)
            (prefix / "share/data").mkdir(parents=True)
            (prefix / "include/api.h").write_bytes(b"public header\n")
            (prefix / "share/data/image.bin").write_bytes(b"fixture bytes")
            expected = check.package_tree_map(prefix)
            archive = check.normalized_package_archive(prefix, expected)
            self.assertEqual(archive, check.normalized_package_archive(prefix, expected))
            with tarfile.open(fileobj=io.BytesIO(archive), mode="r:") as tar:
                for member in tar:
                    self.assertEqual((member.uid, member.gid, member.uname, member.gname, member.mtime),
                                     (0, 0, "", "", 0))
                    self.assertEqual(member.mode, 0o755 if member.isdir() else 0o644)
            payloads = check.preflight_package_archive(archive, expected)
            stage = root / "stage"
            stage.mkdir(mode=0o700)
            extracted = stage / "prefix"
            check.extract_preflighted_package(payloads, expected, extracted)
            self.assertEqual(check.package_tree_map(extracted), expected)

    def test_archive_roundtrip_retains_actual_boot_game_and_av_results(self) -> None:
        boot, game, av = self._valid_archive_results()
        cartridge = check._expected_archive_cartridge_result()
        video_modes = check._expected_archive_video_modes_result()
        outputs = {"boot_result": boot, "game_result": game, "av_result": av,
                   "cartridge_result": cartridge, "video_modes_result": video_modes}
        identity = {
            "target_os": "Darwin", "target_architecture": "arm64",
            "compiler_id": "AppleClang", "compiler_version": "21.0.0",
            "generator": "Unix Makefiles", "configuration": "Release",
            "cmake_version": "4.4.3",
        }
        expected = {"data": {"type": "directory", "size": 0, "sha256": ""}}
        data_relative = Path("share/colecoloco/diagnostic")
        with tempfile.TemporaryDirectory(prefix="colecoloco-archive-result-control-") as temp_name:
            build_dir = Path(temp_name) / "build"
            build_dir.mkdir()
            relocated = build_dir / "relocated"
            relocated.mkdir()
            consumer = mock.Mock(return_value=outputs)
            with mock.patch.multiple(
                    check,
                    expected_package_tree_map=mock.DEFAULT,
                    normalized_package_archive=mock.DEFAULT,
                    preflight_package_archive=mock.DEFAULT,
                    extract_preflighted_package=mock.DEFAULT,
                    assert_no_source_build_leak=mock.DEFAULT,
                    verify_installed_public_surface=mock.DEFAULT,
                    discover_diagnostic_dir=mock.DEFAULT,
                    verify_installed_diagnostic=mock.DEFAULT,
                    extracted_package_refusal_controls=mock.DEFAULT,
                    configure_and_run_consumer=consumer) as patched:
                patched["expected_package_tree_map"].return_value = expected
                patched["normalized_package_archive"].return_value = b"normalized archive"
                patched["preflight_package_archive"].return_value = {"data": b"fixture"}
                patched["discover_diagnostic_dir"].side_effect = (
                    lambda prefix, _work, _label: prefix.resolve() / data_relative)
                patched["verify_installed_diagnostic"].return_value = {"payload": {}}
                patched["extracted_package_refusal_controls"].return_value = {
                    name: "passed" for name in check.PACKAGE_ARCHIVE_CONTROL_NAMES}
                record = check.package_archive_roundtrip(
                    build_dir, relocated, Path("include"), Path("lib"), data_relative,
                    {}, identity, {}, {}, b"generated manifest")

            self.assertEqual(consumer.call_count, 1)
            self.assertIsNone(consumer.call_args.kwargs.get("selected_target"))
            self.assertEqual(record["boot_result"], boot)
            self.assertEqual(record["game_result"], game)
            self.assertEqual(record["av_result"], av)
            self.assertEqual(record["cartridge_result"], cartridge)
            self.assertEqual(record["video_modes_result"], video_modes)
            report = json.loads((build_dir / "qualification/package.json").read_text())
            self.assertEqual(report["schema"], 2)
            self.assertEqual(report["roundtrip"]["boot_result"], boot)
            self.assertEqual(report["roundtrip"]["game_result"], game)
            self.assertEqual(report["roundtrip"]["av_result"], av)
            self.assertEqual(report["roundtrip"]["cartridge_result"], cartridge)
            self.assertEqual(report["roundtrip"]["video_modes_result"], video_modes)
            self.assertGreater(report["roundtrip"]["duration_seconds"], 0)

    def test_archive_roundtrip_validator_rejects_nested_tampering_and_bad_duration(self) -> None:
        check._validate_archive_roundtrip(self._valid_archive_roundtrip(), "0.6.0")
        mutations = (
            lambda proof: proof.update(extra="not admitted"),
            lambda proof: proof["boot_result"]["results"].update(header_boot="failed"),
            lambda proof: proof["boot_result"]["guest_ticks"].update(bad_signature_fresh=True),
            lambda proof: proof["game_result"]["scenario_scripts"][0].update(script="F"),
            lambda proof: proof["game_result"]["replay_results"][0].update(blocks=True),
            lambda proof: proof["game_result"]["groups"].update(independent_audio="failed"),
            lambda proof: proof["game_result"]["counter_rollover"].update(field3="fffe"),
            lambda proof: proof["av_result"]["audio"].update(nmi_count=True),
            lambda proof: proof["av_result"]["audio"].update(guest_ticks=2816579),
            lambda proof: proof["av_result"]["audio"].update(corpus_bytes=171359),
            lambda proof: proof["controls"].update(unlisted="passed"),
        )
        for mutate in mutations:
            with self.subTest(mutate=mutate):
                proof = json.loads(json.dumps(self._valid_archive_roundtrip()))
                mutate(proof)
                with self.assertRaises(check.CheckFailure):
                    check._validate_archive_roundtrip(proof, "0.6.0")
        for invalid_duration in (True, "1.25", 0, -1, float("nan"), float("inf")):
            with self.subTest(duration=invalid_duration):
                proof = self._valid_archive_roundtrip()
                proof["duration_seconds"] = invalid_duration
                with self.assertRaisesRegex(check.CheckFailure, "duration"):
                    check._validate_archive_roundtrip(proof, "0.6.0")

    def test_extracted_archive_refusal_controls_restore_and_readmit_bytes(self) -> None:
        with tempfile.TemporaryDirectory(prefix="colecoloco-extracted-refusal-control-") as temp_name:
            root = Path(temp_name)
            data = root / "prefix/share/colecoloco/diagnostic"
            data.mkdir(parents=True)
            originals = {
                "gem-grid.bin": b"game image",
                "sources/tests/consumer/game.c": b"oracle source\n",
                "docs/gem-grid.md": b"rules\n",
            }
            for relative, content in originals.items():
                path = data / relative
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_bytes(content)
            admitted = {"admitted": True}

            def admit(data_dir, _prefix, _build, _cache, _generated, _manifest):
                for relative, original in originals.items():
                    path = data_dir / relative
                    if not path.is_file():
                        raise check.CheckFailure(f"payload inventory mismatch: missing=['{relative}']")
                    content = path.read_bytes()
                    if content != original:
                        if relative == "gem-grid.bin":
                            raise check.CheckFailure(
                                "installed diagnostic image differs from independent fixture admission: gem-grid.bin")
                        raise check.CheckFailure(
                            f"installed source recipe differs from its admitted source: {relative}")
                return {"status": "passed", "payload": admitted}

            consumer = mock.Mock(side_effect=AssertionError("refusal control launched a consumer"))
            with mock.patch.object(check, "verify_installed_diagnostic", side_effect=admit), \
                    mock.patch.object(check, "configure_and_run_consumer", consumer):
                outcomes = check.extracted_package_refusal_controls(
                    data, root / "prefix", root / "build", {}, {}, b"manifest", admitted)
            self.assertEqual(tuple(outcomes), check.PACKAGE_ARCHIVE_CONTROL_NAMES)
            self.assertEqual(set(outcomes.values()), {"passed"})
            consumer.assert_not_called()
            for relative, original in originals.items():
                self.assertEqual((data / relative).read_bytes(), original)

    def test_owned_schema1_archive_is_replaceable_only_with_valid_av_proof(self) -> None:
        with tempfile.TemporaryDirectory(prefix="colecoloco-legacy-report-control-") as temp_name:
            root = Path(temp_name)
            prefix = root / "prefix"
            (prefix / "pkg/data").mkdir(parents=True)
            (prefix / "pkg/data/image.bin").write_bytes(b"fixture")
            payload = check.package_tree_map(prefix)
            archive = check.normalized_package_archive(prefix, payload)
            digest = check.sha256(archive)
            target = {
                "target_os": "Darwin", "target_architecture": "arm64",
                "compiler_id": "AppleClang", "compiler_version": "21.0.0",
                "generator": "Unix Makefiles", "configuration": "Release",
                "cmake_version": "4.4.3",
            }
            qualification = root / "qualification"
            qualification.mkdir()
            archive_name = check._expected_archive_name(target, digest, "0.1.0")
            archive_path = qualification / archive_name
            archive_path.write_bytes(archive)
            _, _, av = self._valid_archive_results()
            report_path = qualification / "package.json"
            report = {
                "schema": 1, "software_version": "0.1.0", "archive": archive_name,
                "archive_sha256": digest, "archive_bytes": len(archive),
                "observed_target": target, "payload": payload,
                "roundtrip": {"status": "passed", "av_result": av},
            }
            report_bytes = (json.dumps(report, sort_keys=True) + "\n").encode()
            report_path.write_bytes(report_bytes)
            admission = check.validate_existing_qualification_report(
                report_path, qualification, target, payload)
            self.assertIsNotNone(admission)
            self.assertEqual(archive_path.read_bytes(), archive)
            self.assertEqual(report_path.read_bytes(), report_bytes)

            report["roundtrip"]["av_result"]["audio"]["nmi_count"] = True
            report_path.write_text(json.dumps(report), encoding="utf-8")
            malformed = report_path.read_bytes()
            with self.assertRaisesRegex(check.CheckFailure, "A/V replay proof"):
                check.validate_existing_qualification_report(report_path, qualification, target, payload)
            self.assertEqual(report_path.read_bytes(), malformed)
            self.assertEqual(archive_path.read_bytes(), archive)

    def test_prior_version_report_is_replaceable_by_current_version(self) -> None:
        with tempfile.TemporaryDirectory(prefix="colecoloco-prior-version-control-") as temp_name:
            root = Path(temp_name)
            prefix = root / "prefix"
            (prefix / "pkg/data").mkdir(parents=True)
            (prefix / "pkg/data/image.bin").write_bytes(b"fixture")
            payload = check.package_tree_map(prefix)
            archive = check.normalized_package_archive(prefix, payload)
            digest = check.sha256(archive)
            target = {
                "target_os": "Darwin", "target_architecture": "arm64",
                "compiler_id": "AppleClang", "compiler_version": "21.0.0",
                "generator": "Unix Makefiles", "configuration": "Release",
                "cmake_version": "4.4.3",
            }
            qualification = root / "qualification"
            qualification.mkdir()
            archive_name = check._expected_archive_name(target, digest, "0.1.0")
            archive_path = qualification / archive_name
            archive_path.write_bytes(archive)
            report_path = qualification / "package.json"
            report = {
                "schema": 2, "software_version": "0.1.0", "archive": archive_name,
                "archive_sha256": digest, "archive_bytes": len(archive),
                "observed_target": target, "payload": payload,
                "roundtrip": self._valid_legacy_archive_roundtrip(),
            }
            report_path.write_bytes((json.dumps(report, sort_keys=True) + "\n").encode())

            expected_payload = dict(payload)
            expected_payload["pkg/data/cartridge-8k.bin"] = self._file_record(b"8k fixture")
            admission = check.validate_existing_qualification_report(
                report_path, qualification, target, expected_payload)
            self.assertIsNotNone(admission)

            current_archive_name = check._expected_archive_name(target, digest, "0.8.0")
            (qualification / current_archive_name).write_bytes(archive)
            current_report = dict(report)
            current_report["software_version"] = "0.8.0"
            current_report["archive"] = current_archive_name
            current_report["roundtrip"] = self._valid_archive_roundtrip()
            current_bytes = (json.dumps(current_report, sort_keys=True) + "\n").encode()
            check.atomic_write_report(report_path, current_bytes, replace_admission=admission)
            self.assertEqual(report_path.read_bytes(), current_bytes)

            # A report written before flat sizes 1..32768 recorded a refused 12288.
            current_report["roundtrip"]["cartridge_result"]["refused"] = 12288
            old_bytes = (json.dumps(current_report, sort_keys=True) + "\n").encode()
            report_path.write_bytes(old_bytes)
            admission = check.validate_existing_qualification_report(
                report_path, qualification, target, payload)
            check.atomic_write_report(report_path, current_bytes, replace_admission=admission)
            self.assertEqual(report_path.read_bytes(), current_bytes)

    def test_prior_report_may_list_only_retired_fixture_extras(self) -> None:
        for extra, admitted in (("adapter-text.bin", True),
                                ("bios-like-text-firmware.bin", True),
                                ("unknown-image.bin", False)):
            with self.subTest(extra=extra), tempfile.TemporaryDirectory(
                    prefix="colecoloco-retired-name-control-") as temp_name:
                root = Path(temp_name)
                prefix = root / "prefix"
                (prefix / "pkg/data").mkdir(parents=True)
                (prefix / "pkg/data/image.bin").write_bytes(b"fixture")
                expected_payload = check.package_tree_map(prefix)
                (prefix / "pkg/data" / extra).write_bytes(b"old fixture")
                payload = check.package_tree_map(prefix)
                archive = check.normalized_package_archive(prefix, payload)
                digest = check.sha256(archive)
                target = {
                    "target_os": "Darwin", "target_architecture": "arm64",
                    "compiler_id": "AppleClang", "compiler_version": "21.0.0",
                    "generator": "Unix Makefiles", "configuration": "Release",
                    "cmake_version": "4.4.3",
                }
                qualification = root / "qualification"
                qualification.mkdir()
                archive_name = check._expected_archive_name(target, digest, "0.4.0")
                (qualification / archive_name).write_bytes(archive)
                report_path = qualification / "package.json"
                report = {
                    "schema": 2, "software_version": "0.4.0", "archive": archive_name,
                    "archive_sha256": digest, "archive_bytes": len(archive),
                    "observed_target": target, "payload": payload,
                    "roundtrip": self._valid_archive_roundtrip(),
                }
                report_path.write_bytes((json.dumps(report, sort_keys=True) + "\n").encode())
                if admitted:
                    self.assertIsNotNone(check.validate_existing_qualification_report(
                        report_path, qualification, target, expected_payload))
                else:
                    with self.assertRaisesRegex(check.CheckFailure, "unexpected path inventory"):
                        check.validate_existing_qualification_report(
                            report_path, qualification, target, expected_payload)

    def test_archive_roundtrip_validator_is_version_aware(self) -> None:
        check._validate_archive_roundtrip(self._valid_legacy_archive_roundtrip(), "0.1.0")
        with self.assertRaisesRegex(check.CheckFailure, "missing, extra, or malformed keys"):
            check._validate_archive_roundtrip(
                json.loads(json.dumps(self._valid_legacy_archive_roundtrip())), "0.2.0")
        with self.assertRaisesRegex(check.CheckFailure, "missing, extra, or malformed keys"):
            check._validate_archive_roundtrip(
                json.loads(json.dumps(self._valid_archive_roundtrip())), "0.1.0")
        with self.assertRaisesRegex(check.CheckFailure, "not admitted"):
            check._validate_archive_roundtrip(
                json.loads(json.dumps(self._valid_archive_roundtrip())), "0.9.0")
        # A new run is validated without `prior`, so it cannot record the old value.
        old = self._valid_archive_roundtrip()
        old["cartridge_result"]["refused"] = 12288
        with self.assertRaisesRegex(check.CheckFailure, "archive cartridge proof.refused"):
            check._validate_archive_roundtrip(old, "0.8.0")

    def test_unsafe_archive_names_are_rejected_before_extraction_writes(self) -> None:
        expected = self._small_expected()
        for name in ("../escape", "/absolute", "C:/drive", "pkg\\backslash"):
            with self.subTest(name=name), tempfile.TemporaryDirectory(
                    prefix="colecoloco-archive-name-control-") as temp_name:
                root = Path(temp_name)
                stage = root / "stage"
                stage.mkdir()
                destination = stage / "prefix"
                archive = self._archive([(name, "file", b"fixture")])
                with self.assertRaisesRegex(check.CheckFailure, "unsafe member name"):
                    payloads = check.preflight_package_archive(archive, expected)
                    check.extract_preflighted_package(payloads, expected, destination)
                self.assertFalse(destination.exists())
                self.assertFalse((root / "escape").exists())

    def test_duplicate_links_and_special_members_are_rejected(self) -> None:
        expected = {"payload": self._file_record(b"fixture")}
        cases = (
            ([ ("payload", "file", b"fixture"), ("payload", "file", b"fixture") ], "duplicate member"),
            ([("payload", "symlink", b"")], "unsafe member name|link or special member"),
            ([("payload", "special", b"")], "link or special member"),
        )
        for members, reason in cases:
            with self.subTest(members=members):
                with self.assertRaisesRegex(check.CheckFailure, reason):
                    check.preflight_package_archive(self._archive(members), expected)

    def test_unexpected_changed_and_non_normalized_members_are_rejected(self) -> None:
        expected = {"payload": self._file_record(b"fixture")}
        for members, reason in (
            ([("extra", "file", b"fixture")], "unexpected path or type"),
            ([("payload", "file", b"changed")], "payload digest changed"),
        ):
            with self.subTest(members=members):
                with self.assertRaisesRegex(check.CheckFailure, reason):
                    check.preflight_package_archive(self._archive(members), expected)
        nonnormalized = io.BytesIO()
        info = tarfile.TarInfo("payload")
        info.type = tarfile.REGTYPE
        info.mode = 0o644
        info.size = len(b"fixture")
        info.uid = info.gid = 0
        info.uname = info.gname = ""
        info.mtime = 1
        with tarfile.open(fileobj=nonnormalized, mode="w", format=tarfile.USTAR_FORMAT) as archive:
            archive.addfile(info, io.BytesIO(b"fixture"))
        with self.assertRaisesRegex(check.CheckFailure, "metadata is not normalized"):
            check.preflight_package_archive(nonnormalized.getvalue(), expected)

    def test_archive_entry_file_and_aggregate_bounds_are_enforced(self) -> None:
        expected = {"payload": self._file_record(b"fixture")}
        with mock.patch.object(check, "MAX_ARCHIVE_BYTES", 10):
            with self.assertRaisesRegex(check.CheckFailure, "bounded archive size"):
                check.preflight_package_archive(b"x" * 11, expected)
        with mock.patch.object(check, "MAX_ARCHIVE_ENTRIES", 2):
            too_many = {f"dir{index}": {"type": "directory", "size": 0, "sha256": ""}
                        for index in range(3)}
            with self.assertRaisesRegex(check.CheckFailure, "entry-count bound"):
                check.preflight_package_archive(b"", too_many)
        with mock.patch.object(check, "MAX_ARCHIVE_FILE_BYTES", 3):
            with self.assertRaisesRegex(check.CheckFailure, "per-file bound"):
                check.preflight_package_archive(b"", {"payload": self._file_record(b"four")})
        with mock.patch.object(check, "MAX_ARCHIVE_TOTAL_BYTES", 5):
            aggregate = {"one": self._file_record(b"abc"), "two": self._file_record(b"def")}
            with self.assertRaisesRegex(check.CheckFailure, "aggregate byte bound"):
                check.preflight_package_archive(b"", aggregate)

    def test_existing_qualification_file_is_never_replaced(self) -> None:
        with tempfile.TemporaryDirectory(prefix="colecoloco-qualification-owner-control-") as temp_name:
            existing = Path(temp_name) / "package.tar"
            existing.write_bytes(b"user-owned bytes")
            with self.assertRaisesRegex(check.CheckFailure, "refusing to replace user data"):
                check._atomic_create_or_verify(existing, b"new archive", "package qualification archive")
            self.assertEqual(existing.read_bytes(), b"user-owned bytes")

    def test_malformed_package_report_is_preserved_and_rejected(self) -> None:
        with tempfile.TemporaryDirectory(prefix="colecoloco-qualification-report-control-") as temp_name:
            qualification = Path(temp_name)
            report = qualification / "package.json"
            report.write_bytes(b"{not-json")
            with self.assertRaisesRegex(check.CheckFailure, "package.json is malformed"):
                check.validate_existing_qualification_report(report, qualification, {})
            self.assertEqual(report.read_bytes(), b"{not-json")

    def test_duplicate_json_keys_are_rejected_for_package_reports_and_metadata(self) -> None:
        with tempfile.TemporaryDirectory(prefix="colecoloco-duplicate-json-control-") as temp_name:
            root = Path(temp_name)
            duplicate = b'{"schema":1,"schema":2}'
            metadata = root / "metadata.json"
            metadata.write_bytes(duplicate)
            with self.assertRaisesRegex(check.CheckFailure, "metadata.json is malformed JSON"):
                check._load_bounded_json(metadata, "metadata.json")
            with self.assertRaisesRegex(check.CheckFailure, "package.json is malformed"):
                check.validate_existing_qualification_report(metadata, root, {})
            self.assertEqual(metadata.read_bytes(), duplicate)

    def test_admitted_report_replacement_refuses_inode_and_content_races(self) -> None:
        target = {
            "target_os": "Darwin", "target_architecture": "arm64",
            "compiler_id": "AppleClang", "compiler_version": "21.0.0",
            "generator": "Unix Makefiles", "configuration": "Release",
            "cmake_version": "4.4.3",
        }
        for race in ("inode", "content"):
            with self.subTest(race=race), tempfile.TemporaryDirectory(
                    prefix="colecoloco-report-race-control-") as temp_name:
                root = Path(temp_name)
                prefix = root / "prefix"
                (prefix / "pkg/data").mkdir(parents=True)
                (prefix / "pkg/data/image.bin").write_bytes(b"fixture")
                payload = check.package_tree_map(prefix)
                archive = check.normalized_package_archive(prefix, payload)
                digest = check.sha256(archive)
                qualification = root / "qualification"
                qualification.mkdir()
                archive_name = check._expected_archive_name(target, digest, "0.1.0")
                archive_path = qualification / archive_name
                archive_path.write_bytes(archive)
                _, _, av = self._valid_archive_results()
                report_path = qualification / "package.json"
                report = {
                    "schema": 1, "software_version": "0.1.0", "archive": archive_name,
                    "archive_sha256": digest, "archive_bytes": len(archive),
                    "observed_target": target, "payload": payload,
                    "roundtrip": {"status": "passed", "av_result": av},
                }
                admitted_bytes = (json.dumps(report, sort_keys=True) + "\n").encode()
                report_path.write_bytes(admitted_bytes)
                admission = check.validate_existing_qualification_report(
                    report_path, qualification, target, payload)
                self.assertIsNotNone(admission)
                admitted_identity = report_path.stat()

                if race == "inode":
                    replacement = qualification / "replacement.json"
                    replacement.write_bytes(b"raced replacement bytes")
                    replacement.replace(report_path)
                else:
                    with report_path.open("r+b") as output:
                        output.write(b"!" + admitted_bytes[1:])
                        output.flush()
                        os.fsync(output.fileno())
                    self.assertEqual(report_path.stat().st_ino, admitted_identity.st_ino)

                raced_bytes = report_path.read_bytes()
                with self.assertRaisesRegex(check.CheckFailure, "changed before atomic replacement"):
                    check.atomic_write_report(
                        report_path, b'{"schema":2}\n', replace_admission=admission)
                self.assertEqual(report_path.read_bytes(), raced_bytes)
                self.assertEqual(archive_path.read_bytes(), archive)


class BenchmarkResultControls(unittest.TestCase):
    def test_valid_benchmark_result_matches_literal_contract(self) -> None:
        result = check.validate_benchmark_output(benchmark_output(valid_benchmark_result()), "")
        self.assertEqual(result["schema"], "colecoloco.benchmark.v1")
        self.assertEqual(result["execution"]["aggregate_guest_ticks"], 1911552)
        self.assertEqual(result["execution"]["advance_calls_total"], 16)
        self.assertEqual(check.benchmark_pcm_sha256(), EXPECTED_BENCHMARK_PCM_SHA256)

    def test_benchmark_parser_accepts_only_closed_unavailable_rss_forms(self) -> None:
        for reason in check.BENCHMARK_RSS_UNAVAILABLE_REASONS:
            with self.subTest(reason=reason):
                result = valid_benchmark_result()
                result["process_peak_rss"] = {
                    "value": None, "unit": None, "unavailable_reason": reason}
                parsed = check.validate_benchmark_output(benchmark_output(result), "")
                self.assertEqual(parsed["process_peak_rss"]["unavailable_reason"], reason)

        invalid_rss = (
            {"value": None, "unit": None},
            {"value": None, "unit": None, "unavailable_reason": "unrecognized host units"},
            {"value": 1, "unit": None, "unavailable_reason": "getrusage(RUSAGE_SELF) failed"},
            {"value": None, "unit": "bytes", "unavailable_reason": "getrusage(RUSAGE_SELF) failed"},
            {"value": None, "unit": None, "unavailable_reason": "getrusage(RUSAGE_SELF) failed",
             "unexpected": True},
        )
        for rss in invalid_rss:
            with self.subTest(rss=rss):
                result = valid_benchmark_result()
                result["process_peak_rss"] = rss
                with self.assertRaises(check.CheckFailure):
                    check.validate_benchmark_output(benchmark_output(result), "")

    def test_benchmark_parser_rejects_missing_duplicate_and_malformed_results(self) -> None:
        valid = valid_benchmark_result()
        with self.assertRaisesRegex(check.CheckFailure, "exactly one versioned"):
            check.validate_benchmark_output("", "")
        with self.assertRaisesRegex(check.CheckFailure, "exactly one versioned"):
            check.validate_benchmark_output(benchmark_output(valid) + benchmark_output(valid), "")
        with self.assertRaisesRegex(check.CheckFailure, "exactly one versioned"):
            check.validate_benchmark_output(benchmark_output(valid) + "extra output\n", "")
        with self.assertRaisesRegex(check.CheckFailure, "malformed JSON"):
            check.validate_benchmark_output(check.BENCHMARK_RESULT_PREFIX + "{\n", "")
        missing_nested = json.loads(json.dumps(valid))
        del missing_nested["execution"]["sample_bytes"]
        with self.assertRaisesRegex(check.CheckFailure, "missing or unexpected fields"):
            check.validate_benchmark_output(benchmark_output(missing_nested), "")
        compact = json.dumps(valid, separators=(",", ":"))
        duplicate = compact.replace(
            '{"schema":"colecoloco.benchmark.v1",',
            '{"schema":"duplicate","schema":"colecoloco.benchmark.v1",', 1)
        with self.assertRaisesRegex(check.CheckFailure, "duplicate field"):
            check.validate_benchmark_output(check.BENCHMARK_RESULT_PREFIX + duplicate + "\n", "")
        with self.assertRaisesRegex(check.CheckFailure, "unexpected stderr"):
            check.validate_benchmark_output(benchmark_output(valid), "unexpected diagnostic\n")

    def test_benchmark_parser_rejects_nonfinite_and_inconsistent_timing(self) -> None:
        invalid = valid_benchmark_result()
        invalid["advance_timing"]["total_seconds"] = float("inf")
        with self.assertRaisesRegex(check.CheckFailure, "non-standard numeric|nonfinite"):
            check.validate_benchmark_output(benchmark_output(invalid), "")

        invalid = valid_benchmark_result()
        invalid["advance_timing"]["throughput_tstates_per_second"] += 100000.0
        with self.assertRaisesRegex(check.CheckFailure, "does not match"):
            check.validate_benchmark_output(benchmark_output(invalid), "")

        invalid = valid_benchmark_result()
        invalid["advance_timing"]["latency_p50_seconds"] = 0.003
        with self.assertRaisesRegex(check.CheckFailure, "not ordered"):
            check.validate_benchmark_output(benchmark_output(invalid), "")

    def test_benchmark_parser_rejects_false_semantics_and_bounds(self) -> None:
        mutations = (
            ("false check", lambda value: value["checks"].__setitem__("literal_ram", False)),
            ("wrong RAM", lambda value: value["semantic"]["executions"][0]["epochs"][1]["raw_input"].__setitem__(0, 0x7F)),
            ("wrong NMI", lambda value: value["semantic"]["executions"][0]["epochs"][1].__setitem__("nmi_count", 99)),
            ("wrong pixels", lambda value: value["semantic"]["executions"][0]["epochs"][1].__setitem__("pixel_bytes", 1)),
            ("wrong audio", lambda value: value["semantic"]["executions"][1].__setitem__("audio_sha256", "0" * 64)),
            ("false replay", lambda value: value["semantic"]["fresh_replay"].__setitem__("equal", False)),
            ("missing epoch", lambda value: value["semantic"]["executions"][0]["epochs"].pop()),
            ("work overflow", lambda value: value["execution"].__setitem__("aggregate_guest_ticks", 5000001)),
            ("sample overflow", lambda value: value["execution"].__setitem__("sample_bytes", 1048577)),
            ("RSS units", lambda value: value["process_peak_rss"].__setitem__("unit", "kibibytes")),
            ("zero RSS", lambda value: value["process_peak_rss"].__setitem__("value", 0)),
            ("missing RSS", lambda value: value["process_peak_rss"].__setitem__("value", None)),
        )
        for label, mutate in mutations:
            with self.subTest(case=label):
                invalid = json.loads(json.dumps(valid_benchmark_result()))
                mutate(invalid)
                with self.assertRaises(check.CheckFailure):
                    check.validate_benchmark_output(benchmark_output(invalid), "")

    def test_benchmark_source_copy_allowlist_is_separate_and_closed(self) -> None:
        self.assertEqual(
            check.CONSUMER_FILES,
            ("CMakeLists.txt", "main.c", "video.c", "input.c", "av.c", "boot.c", "game.c",
             "relay.c", "probe_fixtures.c"),
        )
        self.assertNotIn("benchmark.c", check.CONSUMER_FILES)
        self.assertEqual(check.BENCHMARK_CONSUMER_FILES, check.CONSUMER_FILES + ("benchmark.c",))


class BootLifecycleOutputControls(unittest.TestCase):
    EXPECTED_GROUPS = (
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
    EXPECTED_TICK_CASES = tuple(
        f"{name}_{epoch}"
        for name in ("bad_signature", "bad_pointer", "looping_entry", "looping_firmware")
        for epoch in ("fresh", "reset", "replacement", "isolated")
    )

    def test_boot_output_requires_the_closed_lifecycle_group_set(self) -> None:
        self.assertEqual(check.BOOT_RESULT_NAMES, self.EXPECTED_GROUPS)
        self.assertEqual(check.BOOT_TICK_CASES, self.EXPECTED_TICK_CASES)
        inventory = json.loads((ROOT / "tests/inventory.json").read_text(encoding="utf-8"))
        self.assertEqual(inventory["boot_result_groups"], list(self.EXPECTED_GROUPS))
        self.assertEqual(inventory["boot_tick_cases"], list(self.EXPECTED_TICK_CASES))
        expected_output = "BOOT_PROOF normal-firmware:passed\n" + "".join(
            f"BOOT_RESULT {name}:passed\n" for name in self.EXPECTED_GROUPS
        ) + "".join(f"BOOT_TICKS {name}:8192\n" for name in self.EXPECTED_TICK_CASES)
        result = check.validate_boot_consumer_output(expected_output, "", "test-package")
        self.assertEqual(result["results"], {name: "passed" for name in self.EXPECTED_GROUPS})
        self.assertEqual(result["guest_ticks"], {name: 8192 for name in self.EXPECTED_TICK_CASES})

        missing_group = expected_output.replace("BOOT_RESULT source_copy:passed\n", "")
        with self.assertRaisesRegex(check.CheckFailure, "closed literal proof"):
            check.validate_boot_consumer_output(missing_group, "", "missing-group")
        duplicate_group = expected_output + "BOOT_RESULT source_copy:passed\n"
        with self.assertRaisesRegex(check.CheckFailure, "closed literal proof"):
            check.validate_boot_consumer_output(duplicate_group, "", "duplicate-group")
        unexpected_group = expected_output + "BOOT_RESULT unrelated:passed\n"
        with self.assertRaisesRegex(check.CheckFailure, "closed literal proof"):
            check.validate_boot_consumer_output(unexpected_group, "", "unexpected-group")
        wrong_budget = expected_output.replace("BOOT_TICKS bad_pointer_fresh:8192", "BOOT_TICKS bad_pointer_fresh:8191")
        with self.assertRaisesRegex(check.CheckFailure, "closed literal proof"):
            check.validate_boot_consumer_output(wrong_budget, "", "wrong-budget")
        missing_tick = expected_output.replace("BOOT_TICKS bad_pointer_fresh:8192\n", "")
        with self.assertRaisesRegex(check.CheckFailure, "closed literal proof"):
            check.validate_boot_consumer_output(missing_tick, "", "missing-tick")
        duplicate_tick = expected_output + "BOOT_TICKS bad_pointer_fresh:8192\n"
        with self.assertRaisesRegex(check.CheckFailure, "closed literal proof"):
            check.validate_boot_consumer_output(duplicate_tick, "", "duplicate-tick")
        unknown_tick = expected_output + "BOOT_TICKS unrelated_fresh:8192\n"
        with self.assertRaisesRegex(check.CheckFailure, "closed literal proof"):
            check.validate_boot_consumer_output(unknown_tick, "", "unknown-tick")
        with self.assertRaisesRegex(check.CheckFailure, "wrote to stderr"):
            check.validate_boot_consumer_output(expected_output, "boot consumer warning", "stderr")


class InstalledConsumerOutputControls(unittest.TestCase):
    @staticmethod
    def game_output() -> str:
        scenarios = "".join(
            f"GAME_SCENARIO name={name} script={script} epochs={epochs} ticks={ticks} "
            f"frames={frames} samples={samples}:passed\n"
            for name, script, epochs, ticks, frames, samples
            in check.GAME_SCENARIO_RESULT_METADATA)
        replays = "".join(
            f"GAME_REPLAY scenario={scenario} schedule={schedule} ticks={ticks} "
            f"frames={frames} samples={samples} blocks={blocks} "
            f"empty_blocks={empty}:passed\n"
            for scenario, schedule, ticks, frames, samples, blocks, empty
            in check.GAME_REPLAY_RESULT_METADATA)
        counter = (
            "GAME_COUNTER_ROLLOVER seed=fffc field2=fffe field3=ffff field4=0000 "
            "title_fields=4 final=0000:passed\n"
        )
        metadata = check.GAME_RESULT_METADATA
        result = (
            f"GAME_RESULT scenarios={metadata[0]} initial_fields={metadata[1]} "
            f"epochs={metadata[2]} guest_ticks={metadata[3]} frames={metadata[4]} "
            f"samples={metadata[5]} pixel_bytes={metadata[6]} groups="
            + ",".join(check.GAME_RESULT_NAMES) + "\n")
        return scenarios + replays + counter + check.GAME_PROOF + "\n" + result + "EVIDENCE game.contract:passed\n"

    @staticmethod
    def probe_fixture_output() -> str:
        return (
            "PROBE_FIXTURE_RESULT responsive_fire=5/4 responsive_keypad1=5/4 "
            "responsive_keypad2=none/0 responsive_control=0 static=0 animated=0 "
            "animated_self_changed=6 nonzero_responsive=6400 nonzero_static=0 "
            "nonzero_animated=0 opcodes=4/2,0/0,0/0 guest_ticks=11469312\n"
            + check.PROBE_FIXTURE_PROOF + "\n"
        )

    def test_success_records_do_not_hide_assertion_stderr(self) -> None:
        unproven = InstalledConsumerSelectionControls._outputs()["colecoloco_consumer"].replace(
            check.MEGACART_PROOF + "\n", "", 1)
        with self.assertRaisesRegex(
                check.CheckFailure, "installed consumer omitted megacart bank-switching proof"):
            check.validate_cartridge_consumer_output(unproven, "", "missing-proof")
        with tempfile.TemporaryDirectory(prefix="colecoloco-consumer-stderr-control-") as temp_name:
            root = Path(temp_name)
            source = root / "source"
            source.mkdir()
            (source / "CMakeLists.txt").write_text("project(control)\n", encoding="utf-8")
            for name in check.CONSUMER_FILES:
                if name.endswith(".c"):
                    (source / name).write_text("int main(void) { return 0; }\n", encoding="utf-8")
            prefix = root / "prefix"
            config = prefix / "lib/cmake/ColecoLoco/ColecoLocoConfig.cmake"
            config.parent.mkdir(parents=True)
            config.write_text("", encoding="utf-8")
            fixture = root / "fixture.bin"
            fixture.write_bytes(b"fixture")
            work = root / "work"
            work.mkdir()

            def fake_run(command: list[str], **_kwargs: object) -> subprocess.CompletedProcess[str]:
                if command[:2] == ["cmake", "--build"]:
                    executable = work / "consumer-build/colecoloco_consumer"
                    executable.parent.mkdir(parents=True)
                    executable.touch()
                    return subprocess.CompletedProcess(command, 0, "", "")
                if command[0] == "cmake":
                    return subprocess.CompletedProcess(command, 0, "", "")
                return subprocess.CompletedProcess(
                    command, 0,
                    check.CONSUMER_SUCCESS + "\n" + check.CONSUMER_LIFECYCLE_SUCCESS + "\n",
                    "consumer assertion failed: masked diagnostic\n")

            with mock.patch.object(check, "run", side_effect=fake_run):
                data_dir = prefix / "share/colecoloco/diagnostic"
                package_sources = data_dir / "sources/tests/consumer"
                package_sources.mkdir(parents=True)
                for name in check.CONSUMER_FILES:
                    shutil.copyfile(source / name, package_sources / name)
                for name in check.DIAGNOSTIC_IMAGES:
                    (data_dir / name).write_bytes(b"image")
                with mock.patch.object(check, "discover_diagnostic_dir", return_value=data_dir):
                    with self.assertRaisesRegex(check.CheckFailure, "consumer wrote to stderr"):
                        check.configure_and_run_consumer(
                            source, fixture, prefix, work, "stderr-control", source_override=source)

    def test_video_success_marker_does_not_hide_missing_proof(self) -> None:
        output = "VIDEO_RESULT frame_number=2 completed_at_tick=119472 nmi_count=2 pixel_bytes=49152\n"
        with self.assertRaisesRegex(check.CheckFailure, "omitted semantic proof"):
            check.validate_video_consumer_output(output, "", "missing-proof")

    def test_video_proof_does_not_hide_assertion_stderr(self) -> None:
        output = (
            check.VIDEO_CONSUMER_SUCCESS + "\n"
            "VIDEO_RESULT frame_number=2 completed_at_tick=119472 nmi_count=2 pixel_bytes=49152\n"
        )
        with self.assertRaisesRegex(check.CheckFailure, "video consumer wrote to stderr"):
            check.validate_video_consumer_output(output, "video assertion failed\n", "stderr-control")

    def test_input_success_marker_does_not_hide_missing_proof(self) -> None:
        output = "INPUT_RESULT controls=48 press=48 hold=48 release=48 paired=2 setter_contracts=1 pixel_bytes=49152 guest_ticks=15432983\n"
        with self.assertRaisesRegex(check.CheckFailure, "omitted semantic proof"):
            check.validate_input_consumer_output(output, "", "missing-proof")

    def test_input_proof_does_not_hide_assertion_stderr(self) -> None:
        output = (
            "INPUT_RESULT controls=48 press=48 hold=48 release=48 paired=2 setter_contracts=1 pixel_bytes=49152 guest_ticks=15432983\n"
            + check.INPUT_CONSUMER_SUCCESS + "\n"
        )
        with self.assertRaisesRegex(check.CheckFailure, "input consumer wrote to stderr"):
            check.validate_input_consumer_output(output, "assertion failed\n", "stderr-control")

    def test_input_structured_result_requires_exact_single_record(self) -> None:
        result = "INPUT_RESULT controls=48 press=48 hold=48 release=48 paired=2 setter_contracts=1 pixel_bytes=49152 guest_ticks=15432983\n"
        proof = check.INPUT_CONSUMER_SUCCESS + "\n"
        valid = check.validate_input_consumer_output(result + proof, "", "valid")
        self.assertEqual(valid["guest_ticks"], 15432983)
        for output, expected in (
            (proof, "missing or duplicate structured results"),
            (result + result + proof, "missing or duplicate structured results"),
            (result.replace("controls=48", "controls=47") + proof,
             "incomplete control counts"),
        ):
            with self.subTest(output=output):
                with self.assertRaisesRegex(check.CheckFailure, expected):
                    check.validate_input_consumer_output(output, "", "mutated")

    def test_input_aggregate_work_is_bounded(self) -> None:
        result = "INPUT_RESULT controls=48 press=48 hold=48 release=48 paired=2 setter_contracts=1 pixel_bytes=49152 guest_ticks=25000001\n"
        output = result + check.INPUT_CONSUMER_SUCCESS + "\n"
        with self.assertRaisesRegex(check.CheckFailure, "invalid aggregate guest work"):
            check.validate_input_consumer_output(output, "", "over-budget")

    def test_probe_fixture_aggregate_work_is_exact(self) -> None:
        valid = check.validate_probe_fixture_consumer_output(
            self.probe_fixture_output(), "", "valid")
        self.assertEqual(valid["guest_ticks"], check.PROBE_FIXTURE_GUEST_TICKS)
        for guest_ticks in (0, check.PROBE_FIXTURE_GUEST_TICKS - 1,
                            check.PROBE_FIXTURE_GUEST_TICKS + 1):
            with self.subTest(guest_ticks=guest_ticks):
                output = self.probe_fixture_output().replace(
                    f"guest_ticks={check.PROBE_FIXTURE_GUEST_TICKS}",
                    f"guest_ticks={guest_ticks}")
                with self.assertRaisesRegex(
                        check.CheckFailure, "unexpected aggregate guest work"):
                    check.validate_probe_fixture_consumer_output(output, "", "mutated")

    def test_probe_fixture_success_marker_does_not_hide_missing_proof(self) -> None:
        result = self.probe_fixture_output().replace(
            check.PROBE_FIXTURE_PROOF + "\n", "", 1)
        with self.assertRaisesRegex(check.CheckFailure, "omitted semantic proof"):
            check.validate_probe_fixture_consumer_output(result, "", "missing-proof")

    def test_probe_fixture_proof_does_not_hide_assertion_stderr(self) -> None:
        with self.assertRaisesRegex(
                check.CheckFailure, "probe fixture consumer wrote to stderr"):
            check.validate_probe_fixture_consumer_output(
                self.probe_fixture_output(), "probe assertion failed\n", "stderr-control")

    def test_probe_fixture_structured_result_requires_exact_single_record(self) -> None:
        valid = check.validate_probe_fixture_consumer_output(
            self.probe_fixture_output(), "", "valid")
        self.assertEqual(valid["responsive_fire"], ("5", 4))
        result = self.probe_fixture_output().replace(
            check.PROBE_FIXTURE_PROOF + "\n", "", 1)
        proof = check.PROBE_FIXTURE_PROOF + "\n"
        for output, expected in (
            (proof, "missing or duplicate structured results"),
            (result + result + proof, "missing or duplicate structured results"),
            (result.replace("responsive_fire=5/4", "responsive_fire=4/4") + proof,
             "wrong responsive fire result"),
            (result.replace("responsive_keypad2=none/0", "responsive_keypad2=0/0") + proof,
             "wrong responsive keypad-2 result"),
        ):
            with self.subTest(output=output):
                with self.assertRaisesRegex(check.CheckFailure, expected):
                    check.validate_probe_fixture_consumer_output(output, "", "mutated")

    def test_probe_fixture_proof_must_appear_exactly_once(self) -> None:
        output = self.probe_fixture_output() + check.PROBE_FIXTURE_PROOF + "\n"
        with self.assertRaisesRegex(check.CheckFailure, "duplicate semantic proof"):
            check.validate_probe_fixture_consumer_output(output, "", "duplicate-proof")

    def test_av_success_marker_does_not_hide_missing_proof(self) -> None:
        output = "AV_RESULT samples=1602 frame=2 guest_ticks=119472 scans=2 nmi=2 pixel_bytes=49152\n"
        with self.assertRaisesRegex(check.CheckFailure, "omitted semantic proof"):
            check.validate_av_consumer_output(output, "", "missing-proof")

    def test_av_proof_does_not_hide_assertion_stderr(self) -> None:
        output = (
            "AV_RESULT samples=1602 frame=2 guest_ticks=119472 scans=2 nmi=2 pixel_bytes=49152\n"
            + check.AV_CONSUMER_SUCCESS + "\n"
        )
        with self.assertRaisesRegex(check.CheckFailure, "A/V consumer wrote to stderr"):
            check.validate_av_consumer_output(output, "assertion failed\n", "stderr-control")

    def test_av_structured_result_requires_exact_single_record(self) -> None:
        result = "AV_RESULT samples=1602 frame=2 guest_ticks=119472 scans=2 nmi=2 pixel_bytes=49152\n"
        proof = check.AV_CONSUMER_SUCCESS + "\n"
        audio_result = (
            "AUDIO_RESULT rate=48000 format=1 replay_runs=5 samples_per_run=6408 "
            "final_tick=477888 frame=8 nmi=8 literal_cases=5 public_contracts=1 "
            "guest_ticks=2816580 corpus_bytes=171360\n"
        )
        audio_proof = check.AV_AUDIO_SUCCESS + "\n"
        validated = check.validate_av_consumer_output(
            result + proof + audio_result + audio_proof, "", "valid")
        self.assertEqual(validated["samples"], 1602)
        for output, expected in (
            (proof + audio_result + audio_proof, "missing or duplicate structured results"),
            (result + result + proof + audio_result + audio_proof,
             "missing or duplicate structured results"),
            (result.replace("samples=1602", "samples=1601") + proof + audio_result + audio_proof,
             "incomplete coordinated result"),
        ):
            with self.subTest(output=output):
                with self.assertRaisesRegex(check.CheckFailure, expected):
                    check.validate_av_consumer_output(output, "", "mutated")

    def test_av_audio_success_requires_one_proof(self) -> None:
        legacy_result = (
            "AV_RESULT samples=1602 frame=2 guest_ticks=119472 scans=2 nmi=2 pixel_bytes=49152\n"
            + check.AV_CONSUMER_SUCCESS + "\n"
        )
        audio_result = (
            "AUDIO_RESULT rate=48000 format=1 replay_runs=5 samples_per_run=6408 "
            "final_tick=477888 frame=8 nmi=8 literal_cases=5 public_contracts=1 "
            "guest_ticks=2816580 corpus_bytes=171360\n"
        )
        with self.assertRaisesRegex(check.CheckFailure, "omitted audio/replay proof"):
            check.validate_av_consumer_output(legacy_result + audio_result, "", "missing-audio-proof")

    def test_av_audio_result_requires_exact_single_record(self) -> None:
        legacy_result = (
            "AV_RESULT samples=1602 frame=2 guest_ticks=119472 scans=2 nmi=2 pixel_bytes=49152\n"
            + check.AV_CONSUMER_SUCCESS + "\n"
        )
        audio_proof = check.AV_AUDIO_SUCCESS + "\n"
        audio_result = (
            "AUDIO_RESULT rate=48000 format=1 replay_runs=5 samples_per_run=6408 "
            "final_tick=477888 frame=8 nmi=8 literal_cases=5 public_contracts=1 "
            "guest_ticks=2816580 corpus_bytes=171360\n"
        )
        validated = check.validate_av_consumer_output(
            legacy_result + audio_result + audio_proof, "", "valid")
        self.assertEqual(validated["audio"]["samples_per_run"], 6408)
        for output, expected in (
            (legacy_result + audio_proof, "missing, malformed or duplicate audio results"),
            (legacy_result + audio_result + audio_result + audio_proof,
             "missing, malformed or duplicate audio results"),
            (legacy_result + audio_result.replace("format=1", "format=2") + audio_proof,
             "incomplete audio/replay result"),
            (legacy_result + audio_result.replace("literal_cases=5", "literal_cases=4") + audio_proof,
             "incomplete audio/replay result"),
            (legacy_result + audio_result.replace("corpus_bytes=171360", "") + audio_proof,
             "missing, malformed or duplicate audio results"),
            (legacy_result + audio_result + audio_proof + audio_proof,
             "duplicate audio/replay proof"),
        ):
            with self.subTest(output=output):
                with self.assertRaisesRegex(check.CheckFailure, expected):
                    check.validate_av_consumer_output(output, "", "mutated-audio")

    def test_av_audio_work_and_corpus_are_bounded(self) -> None:
        legacy_result = (
            "AV_RESULT samples=1602 frame=2 guest_ticks=119472 scans=2 nmi=2 pixel_bytes=49152\n"
            + check.AV_CONSUMER_SUCCESS + "\n"
        )
        audio_proof = check.AV_AUDIO_SUCCESS + "\n"
        audio_result = (
            "AUDIO_RESULT rate=48000 format=1 replay_runs=5 samples_per_run=6408 "
            "final_tick=477888 frame=8 nmi=8 literal_cases=5 public_contracts=1 "
            "guest_ticks=2816580 corpus_bytes=171360\n"
        )
        valid = check.validate_av_consumer_output(
            legacy_result + audio_result + audio_proof, "", "exact-totals")
        self.assertEqual(valid["audio"]["guest_ticks"], 2816580)
        self.assertEqual(valid["audio"]["corpus_bytes"], 171360)
        for mutated, expected in (
            (audio_result.replace("guest_ticks=2816580", "guest_ticks=2816579"),
             "invalid aggregate audio guest work"),
            (audio_result.replace("corpus_bytes=171360", "corpus_bytes=171359"),
             "invalid copied audio corpus size"),
        ):
            with self.subTest(output=mutated):
                with self.assertRaisesRegex(check.CheckFailure, expected):
                    check.validate_av_consumer_output(
                        legacy_result + mutated + audio_proof, "", "over-budget")

    def test_game_success_marker_does_not_hide_missing_proof(self) -> None:
        output = self.game_output().replace(check.GAME_PROOF + "\n", "", 1)
        with self.assertRaisesRegex(check.CheckFailure, "closed literal proof"):
            check.validate_game_consumer_output(output, "", "missing-proof")

    def test_game_result_requires_exact_single_record(self) -> None:
        output = self.game_output()
        self.assertEqual(
            check.validate_game_consumer_output(output, "", "valid")["groups"],
            {name: "passed" for name in check.GAME_RESULT_NAMES},
        )
        self.assertEqual(
            check.validate_game_consumer_output(output, "", "valid")["scenario_names"],
            list(check.GAME_SCENARIO_NAMES),
        )
        scenario_line = next(line for line in output.splitlines() if "name=win " in line)
        replay_line = next(line for line in output.splitlines()
                           if "scenario=hold_release schedule=split " in line)
        counter_line = next(line for line in output.splitlines()
                            if line.startswith("GAME_COUNTER_ROLLOVER"))
        for mutated in (
            output + "GAME_RESULT duplicate\n",
            output.replace(f"guest_ticks={check.GAME_RESULT_METADATA[3]}",
                           f"guest_ticks={check.GAME_RESULT_METADATA[3] + 1}"),
            output.replace(scenario_line + "\n", "", 1),
            output.replace(scenario_line + "\n", scenario_line + "\n" + scenario_line + "\n", 1),
            output.replace(scenario_line, scenario_line.replace("name=win", "name=unexpected", 1), 1),
            output.replace(replay_line + "\n", "", 1),
            output.replace(replay_line + "\n", replay_line + "\n" + replay_line + "\n", 1),
            output.replace("scenario=hold_release schedule=split ",
                           "scenario=unexpected schedule=split ", 1),
            output.replace(replay_line, replay_line.replace("samples=16020", "samples=16019", 1), 1),
            output.replace(replay_line, replay_line.replace("frames=9", "frames=8", 1), 1),
            output.replace(replay_line, replay_line.replace("schedule=split", "schedule=unknown", 1), 1),
            output.replace(counter_line + "\n", "", 1),
            output.replace(counter_line + "\n", counter_line + "\n" + counter_line + "\n", 1),
            output.replace("EVIDENCE game.contract:passed\n", ""),
        ):
            with self.subTest(output=mutated):
                with self.assertRaisesRegex(check.CheckFailure, "closed literal proof"):
                    check.validate_game_consumer_output(mutated, "", "mutated")
        with self.assertRaisesRegex(check.CheckFailure, "wrote to stderr"):
            check.validate_game_consumer_output(output, "game assertion failed", "stderr")
        with self.assertRaisesRegex(check.CheckFailure, "wrote to stderr"):
            check.validate_game_consumer_output(output, " \t\r\n", "whitespace-stderr")


def _copy_consumer(source: Path, destination: Path) -> None:
    destination.mkdir(parents=True)
    for name in check.CONSUMER_FILES:
        path = source / name
        if not path.is_file():
            raise check.CheckFailure(f"consumer source is missing {name}")
        shutil.copyfile(path, destination / name)


def consumer_fault_controls(prefix: Path, fixture: Path, video_fixture: Path,
                            input_fixture: Path, av_fixture: Path,
                            consumer_source: Path, work_dir: Path) -> list[dict]:
    """Prove installed consumers reject false or missing guest evidence."""
    if not prefix.is_dir() or not consumer_source.is_dir():
        raise check.CheckFailure("consumer fault controls lack an installed package or source tree")
    work_dir.mkdir(parents=True, exist_ok=True)
    records = []

    wrong_source = work_dir / "wrong-oracle-source"
    _copy_consumer(consumer_source, wrong_source)
    wrong_main = wrong_source / "main.c"
    wrong_text = wrong_main.read_text(encoding="utf-8")
    expected_literal = "!read_ram(machine, UINT16_C(0x6080), UINT8_C(0x37))"
    wrong_literal = "!read_ram(machine, UINT16_C(0x6080), UINT8_C(0x36))"
    if wrong_text.count(expected_literal) != 1:
        raise check.CheckFailure("wrong-oracle control could not locate its single literal expectation")
    wrong_main.write_text(wrong_text.replace(expected_literal, wrong_literal, 1), encoding="utf-8")
    try:
        check.configure_and_run_consumer(
            wrong_source, fixture, prefix, work_dir / "wrong-oracle-run", "wrong-oracle",
            video_fixture, input_fixture, av_fixture, source_override=wrong_source,
            selected_target="colecoloco_consumer")
    except check.CheckFailure as error:
        if "RAM $6080 expected $36, got $37" not in str(error):
            raise check.CheckFailure("wrong-oracle control failed for an unrelated cause") from error
    else:
        raise check.CheckFailure("wrong-oracle control unexpectedly passed the semantic RAM comparison")
    records.append({"id": "control.wrong_oracle", "status": "passed",
                    "failure": "semantic RAM comparison rejected $36; observed $37"})

    missing_source = work_dir / "missing-output-source"
    _copy_consumer(consumer_source, missing_source)
    missing_main = missing_source / "main.c"
    missing_text = missing_main.read_text(encoding="utf-8")
    success_line = ('    puts("installed consumer: passed synthetic reset, literal RAM oracle, '
                    'exact budget and HALT continuation");')
    if missing_text.count(success_line) != 1:
        raise check.CheckFailure("missing-output control could not locate its success record")
    missing_main.write_text(
        missing_text.replace(success_line, "    /* intentional omission for the fault control */", 1),
        encoding="utf-8")
    try:
        check.configure_and_run_consumer(
            missing_source, fixture, prefix, work_dir / "missing-output-run", "missing-output",
            video_fixture, input_fixture, av_fixture, source_override=missing_source,
            selected_target="colecoloco_consumer")
    except check.CheckFailure as error:
        if str(error) != "installed consumer omitted semantic success output for missing-output run":
            raise check.CheckFailure("missing-output control failed for an unrelated cause") from error
    else:
        raise check.CheckFailure("missing-output control unexpectedly accepted absent success output")
    records.append({"id": "control.missing_output", "status": "passed",
                    "failure": "required installed-consumer success output was absent"})

    wrong_pixel_source = work_dir / "wrong-pixel-source"
    _copy_consumer(consumer_source, wrong_pixel_source)
    wrong_video = wrong_pixel_source / "video.c"
    wrong_text = wrong_video.read_text(encoding="utf-8")
    expected_pixel = "const uint8_t expected = (x % 8u) < 4u ? UINT8_C(2) : UINT8_C(4);"
    wrong_pixel = "const uint8_t expected = (x % 8u) < 4u ? UINT8_C(3) : UINT8_C(4);"
    if wrong_text.count(expected_pixel) != 1:
        raise check.CheckFailure("wrong-pixel control could not locate its single literal expectation")
    wrong_video.write_text(wrong_text.replace(expected_pixel, wrong_pixel, 1), encoding="utf-8")
    try:
        check.configure_and_run_consumer(
            wrong_pixel_source, fixture, prefix, work_dir / "wrong-pixel-run",
            "wrong-pixel", video_fixture, input_fixture, av_fixture,
            source_override=wrong_pixel_source, selected_target="colecoloco_video_consumer")
    except check.CheckFailure as error:
        if "video pixel (0,0) expected 3 got 2" not in str(error):
            raise check.CheckFailure("wrong-pixel control failed for an unrelated cause") from error
    else:
        raise check.CheckFailure("wrong-pixel control unexpectedly passed the literal pixel oracle")
    records.append({"id": "control.wrong_pixel", "status": "passed",
                    "failure": "literal pixel comparison rejected expected 3; observed 2 at (0,0)"})

    missing_frame_source = work_dir / "missing-frame-source"
    _copy_consumer(consumer_source, missing_frame_source)
    missing_video = missing_frame_source / "video.c"
    missing_text = missing_video.read_text(encoding="utf-8")
    not_ready_check = "    if (status != CV_STATUS_VIDEO_NOT_READY) {"
    before_field_check = (
        '    if ((strcmp(when, "at tick 59735") == 0\n'
        '             ? status != CV_STATUS_OK\n'
        '             : status != CV_STATUS_VIDEO_NOT_READY)) {'
    )
    if missing_text.count(not_ready_check) != 1:
        raise check.CheckFailure("missing-frame control could not locate its single readiness assertion")
    missing_video.write_text(missing_text.replace(not_ready_check, before_field_check, 1),
                             encoding="utf-8")
    try:
        check.configure_and_run_consumer(
            missing_frame_source, fixture, prefix, work_dir / "missing-frame-run",
            "missing-frame", video_fixture, input_fixture, av_fixture,
            source_override=missing_frame_source, selected_target="colecoloco_video_consumer")
    except check.CheckFailure as error:
        failure = str(error)
        if "frame must be unavailable at tick 59735" not in failure or "VIDEO_NOT_READY" not in failure:
            raise check.CheckFailure("missing-frame control failed for an unrelated cause") from error
    else:
        raise check.CheckFailure("missing-frame control unexpectedly accepted an incomplete field")
    records.append({"id": "control.missing_frame", "status": "passed",
                    "failure": "tick 59735 readiness assertion rejected VIDEO_NOT_READY"})

    wrong_input_source = work_dir / "wrong-input-source"
    _copy_consumer(consumer_source, wrong_input_source)
    wrong_input = wrong_input_source / "input.c"
    wrong_input_text = wrong_input.read_text(encoding="utf-8")
    expected_input = "        0x7E, 0x7C, 0x7D, 0x79, 0x7B, 0x73, 0x77, 0x76"
    wrong_input_expected = "        0x7F, 0x7C, 0x7D, 0x79, 0x7B, 0x73, 0x77, 0x76"
    if wrong_input_text.count(expected_input) != 1:
        raise check.CheckFailure("wrong-input control could not locate its single P1 joystick expectation")
    wrong_input.write_text(wrong_input_text.replace(expected_input, wrong_input_expected, 1),
                           encoding="utf-8")
    try:
        check.configure_and_run_consumer(
            wrong_input_source, fixture, prefix, work_dir / "wrong-input-run",
            "wrong-input", video_fixture, input_fixture, av_fixture,
            source_override=wrong_input_source, selected_target="colecoloco_input_consumer")
    except check.CheckFailure as error:
        if "INPUT_SCAN port=P1 mode=joystick expected=7F actual=7E" not in str(error):
            raise check.CheckFailure("wrong-input control failed for an unrelated cause") from error
    else:
        raise check.CheckFailure("wrong-input control unexpectedly accepted a wrong raw scan byte")
    records.append({"id": "control.wrong_input", "status": "passed",
                    "failure": "P1 joystick expected 7F but the guest produced 7E"})

    missing_input_source = work_dir / "missing-input-source"
    _copy_consumer(consumer_source, missing_input_source)
    missing_input = missing_input_source / "input.c"
    missing_input_text = missing_input.read_text(encoding="utf-8")
    proof_line = '    puts("INPUT_PROOF two-port-scans-and-pixels:passed");'
    if missing_input_text.count(proof_line) != 1:
        raise check.CheckFailure("missing-input control could not locate the single input proof line")
    missing_input.write_text(
        missing_input_text.replace(proof_line, "    /* intentional proof omission control */", 1),
        encoding="utf-8")
    try:
        check.configure_and_run_consumer(
            missing_input_source, fixture, prefix, work_dir / "missing-input-run",
            "missing-input", video_fixture, input_fixture, av_fixture,
            source_override=missing_input_source, selected_target="colecoloco_input_consumer")
    except check.CheckFailure as error:
        if str(error) != "installed input consumer omitted semantic proof for missing-input run":
            raise check.CheckFailure("missing-input control failed for an unrelated cause") from error
    else:
        raise check.CheckFailure("missing-input control unexpectedly accepted missing proof")
    records.append({"id": "control.missing_input", "status": "passed",
                    "failure": "input proof was absent after valid structured results"})

    wrong_audio_source = work_dir / "wrong-audio-source"
    _copy_consumer(consumer_source, wrong_audio_source)
    wrong_audio = wrong_audio_source / "av.c"
    wrong_audio_text = wrong_audio.read_text(encoding="utf-8")
    expected_audio_literal = (
        "static const int16_t AV_LITERAL_TONE_SAMPLE_TICK_224 = -1771;")
    wrong_audio_literal = (
        "static const int16_t AV_LITERAL_TONE_SAMPLE_TICK_224 = -1770;")
    if wrong_audio_text.count(expected_audio_literal) != 1:
        raise check.CheckFailure(
            "wrong-audio control could not locate its single literal sample expectation")
    wrong_audio.write_text(
        wrong_audio_text.replace(expected_audio_literal, wrong_audio_literal, 1),
        encoding="utf-8")
    try:
        check.configure_and_run_consumer(
            wrong_audio_source, fixture, prefix, work_dir / "wrong-audio-run",
            "wrong-audio", video_fixture, input_fixture, av_fixture,
            source_override=wrong_audio_source, selected_target="colecoloco_av_consumer")
    except check.CheckFailure as error:
        expected_failure = (
            "AUDIO_SAMPLE tone sample=2 tick=224 expected=-1770 actual=-1771")
        if expected_failure not in str(error):
            raise check.CheckFailure(
                "wrong-audio control failed for an unrelated cause") from error
    else:
        raise check.CheckFailure(
            "wrong-audio control unexpectedly accepted an incorrect literal sample")
    records.append({"id": "control.wrong_audio", "status": "passed",
                    "failure": "literal PCM comparison rejected -1770; observed -1771 at tick 224"})

    missing_audio_source = work_dir / "missing-audio-source"
    _copy_consumer(consumer_source, missing_audio_source)
    missing_audio = missing_audio_source / "av.c"
    missing_audio_text = missing_audio.read_text(encoding="utf-8")
    audio_proof_line = '    puts("AUDIO_PROOF coordinated-av-and-replay:passed");'
    if missing_audio_text.count(audio_proof_line) != 1:
        raise check.CheckFailure(
            "missing-audio control could not locate its single audio/replay proof line")
    missing_audio.write_text(
        missing_audio_text.replace(
            audio_proof_line, "    /* intentional audio/replay proof omission control */", 1),
        encoding="utf-8")
    try:
        check.configure_and_run_consumer(
            missing_audio_source, fixture, prefix, work_dir / "missing-audio-run",
            "missing-audio", video_fixture, input_fixture, av_fixture,
            source_override=missing_audio_source, selected_target="colecoloco_av_consumer")
    except check.CheckFailure as error:
        expected_failure = (
            "installed A/V consumer omitted audio/replay proof for missing-audio run")
        if str(error) != expected_failure:
            raise check.CheckFailure(
                "missing-audio control failed for an unrelated cause") from error
    else:
        raise check.CheckFailure(
            "missing-audio control unexpectedly accepted an absent audio/replay proof")
    records.append({"id": "control.missing_audio", "status": "passed",
                    "failure": "required audio/replay proof was absent after valid results"})

    wrong_boot_source = work_dir / "wrong-boot-oracle-source"
    _copy_consumer(consumer_source, wrong_boot_source)
    wrong_boot = wrong_boot_source / "boot.c"
    wrong_boot_text = wrong_boot.read_text(encoding="utf-8")
    expected_entry = (
        "!check_guest_literals(machine_a, UINT8_C(0xA1), UINT8_C(1), UINT8_C(0x31)) ||")
    wrong_entry = (
        "!check_guest_literals(machine_a, UINT8_C(0xA1), UINT8_C(1), UINT8_C(0x62)) ||")
    if wrong_boot_text.count(expected_entry) < 1:
        raise check.CheckFailure("wrong-boot-oracle control could not locate the first literal header-entry assertion")
    wrong_boot.write_text(wrong_boot_text.replace(expected_entry, wrong_entry, 1), encoding="utf-8")
    try:
        check.configure_and_run_consumer(
            wrong_boot_source, fixture, prefix, work_dir / "wrong-boot-oracle-run",
            "wrong-boot-oracle", video_fixture, input_fixture, av_fixture,
            source_override=wrong_boot_source, selected_target="colecoloco_boot_consumer")
    except check.CheckFailure as error:
        if "RAM $6002 expected $62, got $31" not in str(error):
            raise check.CheckFailure("wrong-boot-oracle control failed for an unrelated cause") from error
    else:
        raise check.CheckFailure("wrong-boot-oracle control accepted the wrong firmware/entry pair")
    records.append({"id": "control.wrong_boot_oracle", "status": "passed",
                    "failure": "wrong $8120 entry oracle rejected firmware A's $31 marker"})

    missing_boot_source = work_dir / "missing-boot-output-source"
    _copy_consumer(consumer_source, missing_boot_source)
    missing_boot = missing_boot_source / "boot.c"
    missing_boot_text = missing_boot.read_text(encoding="utf-8")
    required_boot_line = '    puts("BOOT_RESULT bad_pointer:passed");'
    if missing_boot_text.count(required_boot_line) != 1:
        raise check.CheckFailure("missing-boot-output control could not locate its required pointer result")
    missing_boot.write_text(
        missing_boot_text.replace(
            required_boot_line, "    /* intentional boot output omission control */", 1),
        encoding="utf-8")
    try:
        check.configure_and_run_consumer(
            missing_boot_source, fixture, prefix, work_dir / "missing-boot-output-run",
            "missing-boot-output", video_fixture, input_fixture, av_fixture,
            source_override=missing_boot_source, selected_target="colecoloco_boot_consumer")
    except check.CheckFailure as error:
        if "installed boot consumer output did not match its closed literal proof" not in str(error):
            raise check.CheckFailure("missing-boot-output control failed for an unrelated cause") from error
    else:
        raise check.CheckFailure("missing-boot-output control accepted a missing required result")
    records.append({"id": "control.missing_boot_output", "status": "passed",
                    "failure": "strict installed boot inventory rejected the omitted bad-pointer result"})

    wrong_extent_source = work_dir / "cartridge-wrong-extent-source"
    _copy_consumer(consumer_source, wrong_extent_source)
    wrong_extent_main = wrong_extent_source / "main.c"
    wrong_extent_text = wrong_extent_main.read_text(encoding="utf-8")
    expected_extent = "const uint8_t expected = UINT8_C(0xFF);"
    mutated_extent = "const uint8_t expected = UINT8_C(0x00);"
    if wrong_extent_text.count(expected_extent) != 1:
        raise check.CheckFailure(
            "cartridge-wrong-extent control could not locate its single expected-extent literal")
    wrong_extent_main.write_text(
        wrong_extent_text.replace(expected_extent, mutated_extent, 1), encoding="utf-8")
    try:
        check.configure_and_run_consumer(
            wrong_extent_source, fixture, prefix, work_dir / "cartridge-wrong-extent-run",
            "cartridge-wrong-extent", video_fixture, input_fixture, av_fixture,
            source_override=wrong_extent_source, selected_target="colecoloco_consumer")
    except check.CheckFailure as error:
        if "cartridge extent $A000 expected $00, got $FF" not in str(error):
            raise check.CheckFailure(
                "cartridge-wrong-extent control failed for an unrelated cause") from error
    else:
        raise check.CheckFailure(
            "cartridge-wrong-extent control unexpectedly accepted a wrong above-extent byte")
    records.append({"id": "control.cartridge_wrong_extent", "status": "passed",
                    "failure": "mutated above-extent expectation rejected $00; observed $FF"})

    wrong_size_source = work_dir / "cartridge-wrong-size-source"
    _copy_consumer(consumer_source, wrong_size_source)
    wrong_size_main = wrong_size_source / "main.c"
    wrong_size_text = wrong_size_main.read_text(encoding="utf-8")
    expected_size = "const uint32_t expected_size = UINT32_C(16384);"
    mutated_size = "const uint32_t expected_size = UINT32_C(16385);"
    if wrong_size_text.count(expected_size) != 1:
        raise check.CheckFailure(
            "cartridge-wrong-size control could not locate its single expected-size literal")
    wrong_size_main.write_text(
        wrong_size_text.replace(expected_size, mutated_size, 1), encoding="utf-8")
    try:
        check.configure_and_run_consumer(
            wrong_size_source, fixture, prefix, work_dir / "cartridge-wrong-size-run",
            "cartridge-wrong-size", video_fixture, input_fixture, av_fixture,
            source_override=wrong_size_source, selected_target="colecoloco_consumer")
    except check.CheckFailure as error:
        if "cartridge size expected 16385, got 16384" not in str(error):
            raise check.CheckFailure(
                "cartridge-wrong-size control failed for an unrelated cause") from error
    else:
        raise check.CheckFailure(
            "cartridge-wrong-size control unexpectedly accepted a wrong profile size")
    records.append({"id": "control.cartridge_wrong_size", "status": "passed",
                    "failure": "mutated 16 KiB profile size expectation rejected 16385; observed 16384"})

    game_mutations = (
        ("wrong-state", "control.game_wrong_state", "game.c",
         "if (state->mode == 0u && new_fire != 0u) {\n        state->mode = 1;\n        state->x = 1;",
         "if (state->mode == 0u && new_fire != 0u) {\n        state->mode = 1;\n        state->x = 2;",
         "game RAM $6101 expected 2 got 1"),
        ("wrong-input", "control.game_wrong_input", "game.c",
         "inputs.ports[0].directions = symbol->directions;",
         "inputs.ports[0].directions = (symbol->directions & CV_DIRECTION_EAST) != 0u ?\n"
         "        (uint8_t)((symbol->directions & (uint8_t)~CV_DIRECTION_EAST) | CV_DIRECTION_WEST) :\n"
         "        symbol->directions;",
         "game input timeline mismatch scenario=hold_release"),
        ("wrong-pixel", "control.game_wrong_pixel", "game.c",
         "if (mode != 0u && column == 10u + player_x && row == 6u + player_y) return 16;\n    return 0;",
         "if (mode != 0u && column == 10u + player_x && row == 6u + player_y) return 16;\n    return 8;",
         "game pixel (0,0) expected 15 got 1"),
        ("wrong-audio", "control.game_wrong_audio", "game.c",
         "if (state->score == 0u) return 258;", "if (state->score == 0u) return 259;",
         "for gain 259"),
        ("missing-proof", "control.game_missing_proof", "game.c",
         'puts("GAME_PROOF independent-state-pixels-audio:passed");',
         'puts("GAME_PROOF omitted");',
         "installed game consumer output did not match its closed literal proof"),
    )
    for name, evidence_id, filename, original, mutated, expected_failure in game_mutations:
        mutant_source = work_dir / f"game-{name}-source"
        _copy_consumer(consumer_source, mutant_source)
        mutant_path = mutant_source / filename
        source_text = mutant_path.read_text(encoding="utf-8")
        if source_text.count(original) != 1:
            raise check.CheckFailure(
                f"game {name} control could not locate its single independent expectation or proof")
        mutant_path.write_text(source_text.replace(original, mutated, 1), encoding="utf-8")
        try:
            check.configure_and_run_consumer(
                mutant_source, fixture, prefix, work_dir / f"game-{name}-run", f"game-{name}",
                source_override=mutant_source, selected_target="colecoloco_game_consumer")
        except check.CheckFailure as error:
            if expected_failure not in str(error):
                raise check.CheckFailure(
                    f"game {name} control failed during setup or for an unrelated cause") from error
        else:
            raise check.CheckFailure(f"game {name} control unexpectedly passed")
        records.append({"id": evidence_id, "status": "passed",
                        "failure": f"installed game consumer rejected {name} mutation"})
    return records


def run_consumer_controls(args: argparse.Namespace) -> int:
    if (args.install_prefix is None or args.fixture is None or args.video_fixture is None or
            args.input_fixture is None or args.av_fixture is None or
            args.consumer_source is None or args.work_dir is None):
        raise check.CheckFailure("consumer controls need package, fixture, source and work paths")
    records = consumer_fault_controls(args.install_prefix, args.fixture, args.video_fixture,
                                      args.input_fixture, args.av_fixture,
                                      args.consumer_source, args.work_dir)
    check.validate_evidence_records(records, (
        "control.wrong_oracle", "control.missing_output",
        "control.wrong_pixel", "control.missing_frame",
        "control.wrong_input", "control.missing_input",
        "control.wrong_audio", "control.missing_audio",
        "control.wrong_boot_oracle", "control.missing_boot_output",
        "control.game_wrong_state", "control.game_wrong_input",
        "control.game_wrong_pixel", "control.game_wrong_audio",
        "control.game_missing_proof",
        "control.cartridge_wrong_extent", "control.cartridge_wrong_size"))
    for record in records:
        print(f"EVIDENCE {record['id']}:passed")
    return 0


def run_game_contract_probe() -> int:
    """Wrap the focused installed-style C guest assertion in a parseable unittest result."""
    class GameContractProbe(unittest.TestCase):
        def test_header_boot_title_start_move(self) -> None:
            executable = ROOT / "build/test_game"
            if sys.platform == "win32":
                executable = ROOT / "build/Debug/test_game.exe"
            fixture_dir = ROOT / "build/generated/fixtures"
            result = subprocess.run(
                [str(executable), str(fixture_dir)], cwd=ROOT, text=True,
                capture_output=True, timeout=20, check=False)
            self.assertEqual(result.returncode, 0,
                             msg=(result.stdout + result.stderr).strip())

        def test_installed_replay_proof_requires_whole_indexed_streams(self) -> None:
            result = subprocess.run(
                ["ctest", "--test-dir", str(ROOT / "build"), "-R",
                 "^installed.tracer$", "--output-on-failure"],
                cwd=ROOT, text=True, capture_output=True, timeout=180, check=False)
            self.assertEqual(result.returncode, 0,
                             msg=(result.stdout + result.stderr).strip())

    suite = unittest.TestSuite([
        GameContractProbe("test_installed_replay_proof_requires_whole_indexed_streams")
    ])
    result = unittest.TextTestRunner(verbosity=2).run(suite)
    return 0 if result.wasSuccessful() else 1


class ConsumerFaultTargetControls(unittest.TestCase):
    def test_fault_controls_select_only_the_mutated_diagnostic_target(self) -> None:
        expected = {
            "wrong-oracle": ("RAM $6080 expected $36, got $37", "colecoloco_consumer"),
            "missing-output": (
                "installed consumer omitted semantic success output for missing-output run",
                "colecoloco_consumer",
            ),
            "wrong-pixel": ("video pixel (0,0) expected 3 got 2", "colecoloco_video_consumer"),
            "missing-frame": (
                "frame must be unavailable at tick 59735 VIDEO_NOT_READY",
                "colecoloco_video_consumer",
            ),
            "wrong-input": (
                "INPUT_SCAN port=P1 mode=joystick expected=7F actual=7E",
                "colecoloco_input_consumer",
            ),
            "missing-input": (
                "installed input consumer omitted semantic proof for missing-input run",
                "colecoloco_input_consumer",
            ),
            "wrong-audio": (
                "AUDIO_SAMPLE tone sample=2 tick=224 expected=-1770 actual=-1771",
                "colecoloco_av_consumer",
            ),
            "missing-audio": (
                "installed A/V consumer omitted audio/replay proof for missing-audio run",
                "colecoloco_av_consumer",
            ),
            "wrong-boot-oracle": (
                "RAM $6002 expected $62, got $31",
                "colecoloco_boot_consumer",
            ),
            "missing-boot-output": (
                "installed boot consumer output did not match its closed literal proof",
                "colecoloco_boot_consumer",
            ),
            "cartridge-wrong-extent": (
                "cartridge extent $A000 expected $00, got $FF",
                "colecoloco_consumer",
            ),
            "cartridge-wrong-size": (
                "cartridge size expected 16385, got 16384",
                "colecoloco_consumer",
            ),
            "game-wrong-state": (
                "game RAM $6101 expected 2 got 1", "colecoloco_game_consumer"),
            "game-wrong-input": (
                "game input timeline mismatch scenario=hold_release", "colecoloco_game_consumer"),
            "game-wrong-pixel": (
                "game pixel (0,0) expected 15 got 1", "colecoloco_game_consumer"),
            "game-wrong-audio": ("for gain 259", "colecoloco_game_consumer"),
            "game-missing-proof": (
                "installed game consumer output did not match its closed literal proof",
                "colecoloco_game_consumer"),
        }
        calls: list[tuple[str, object]] = []

        def fail_with_intended_cause(*args: object, **kwargs: object) -> None:
            label = args[4]
            calls.append((label, kwargs.get("selected_target")))
            raise check.CheckFailure(expected[label][0])

        with tempfile.TemporaryDirectory(prefix="colecoloco-target-controls-") as temp_name:
            root = Path(temp_name)
            prefix = root / "prefix"
            prefix.mkdir()
            fixture = root / "fixture.bin"
            video_fixture = root / "video.bin"
            input_fixture = root / "input.bin"
            av_fixture = root / "av.bin"
            with mock.patch.object(
                check, "configure_and_run_consumer", side_effect=fail_with_intended_cause
            ):
                records = consumer_fault_controls(
                    prefix, fixture, video_fixture, input_fixture, av_fixture,
                    ROOT / "tests/consumer", root / "controls",
                )

        self.assertEqual(len(records), 17)
        self.assertEqual(
            calls,
            [(label, expected[label][1]) for label in expected],
            "each mutation must request only the executable whose source it changes",
        )


class InstalledConsumerSelectionControls(unittest.TestCase):
    def _package(self, root: Path) -> tuple[Path, Path]:
        prefix = root / "prefix"
        data_dir = prefix / "share/colecoloco/diagnostic"
        config = prefix / "lib/cmake/ColecoLoco/ColecoLocoConfig.cmake"
        data_dir.mkdir(parents=True)
        config.parent.mkdir(parents=True)
        config.write_text("", encoding="utf-8")
        for name in check.DIAGNOSTIC_IMAGES:
            (data_dir / name).write_bytes(b"fixture")
        return prefix, data_dir

    @staticmethod
    def _outputs() -> dict[str, str]:
        game_replays = "".join(
            f"GAME_REPLAY scenario={scenario} schedule={schedule} ticks={ticks} "
            f"frames={frames} samples={samples} blocks={blocks} "
            f"empty_blocks={empty}:passed\n"
            for scenario, schedule, ticks, frames, samples, blocks, empty
            in check.GAME_REPLAY_RESULT_METADATA)
        game_scenarios = "".join(
            f"GAME_SCENARIO name={name} script={script} epochs={epochs} ticks={ticks} "
            f"frames={frames} samples={samples}:passed\n"
            for name, script, epochs, ticks, frames, samples
            in check.GAME_SCENARIO_RESULT_METADATA)
        return {
            "colecoloco_consumer": (
                "CARTRIDGE_RESULT sizes=4 admitted=8192,16384,24576,32768 "
                "refused=0 capability_bits=5,6,7,8\n"
                + check.MEGACART_PROOF + "\n"
                + check.CONSUMER_SUCCESS + "\n" + check.CONSUMER_LIFECYCLE_SUCCESS + "\n"
            ),
            "colecoloco_video_consumer": (
                "VIDEO_RESULT frame_number=2 completed_at_tick=119472 nmi_count=2 pixel_bytes=49152\n"
                + check.VIDEO_CONSUMER_SUCCESS + "\n"
                + "VIDEO_MODES_RESULT sprite_status_first=100 sprite_status_second=4 "
                "sprite_row=32 graphics_ii_rows=6\n"
                + check.VIDEO_MODES_PROOF + "\n"
            ),
            "colecoloco_input_consumer": (
                "INPUT_RESULT controls=48 press=48 hold=48 release=48 paired=2 "
                "setter_contracts=1 pixel_bytes=49152 guest_ticks=15432983\n"
                + check.INPUT_CONSUMER_SUCCESS + "\n"
            ),
            "colecoloco_av_consumer": (
                "AV_RESULT samples=1602 frame=2 guest_ticks=119472 scans=2 nmi=2 pixel_bytes=49152\n"
                + check.AV_CONSUMER_SUCCESS + "\n"
                + "AUDIO_RESULT rate=48000 format=1 replay_runs=5 samples_per_run=6408 "
                "final_tick=477888 frame=8 nmi=8 literal_cases=5 public_contracts=1 "
                "guest_ticks=2816580 corpus_bytes=171360\n"
                + check.AV_AUDIO_SUCCESS + "\n"
            ),
            "colecoloco_boot_consumer": (
                "BOOT_PROOF normal-firmware:passed\n"
                + "".join(f"BOOT_RESULT {name}:passed\n" for name in check.BOOT_RESULT_NAMES)
                + "".join(f"BOOT_TICKS {name}:8192\n" for name in check.BOOT_TICK_CASES)
            ),
            "colecoloco_relay_consumer": check.RELAY_PROOF + "\n",
            "colecoloco_probe_fixture_consumer": (
                "PROBE_FIXTURE_RESULT responsive_fire=5/4 responsive_keypad1=5/4 "
                "responsive_keypad2=none/0 responsive_control=0 static=0 animated=0 "
                "animated_self_changed=6 nonzero_responsive=6400 nonzero_static=0 "
                "nonzero_animated=0 opcodes=4/2,0/0,0/0 guest_ticks=11469312\n"
                + check.PROBE_FIXTURE_PROOF + "\n"
            ),
            "colecoloco_game_consumer": (
                game_scenarios
                + game_replays
                + "GAME_COUNTER_ROLLOVER seed=fffc field2=fffe field3=ffff field4=0000 title_fields=4 final=0000:passed\n"
                + check.GAME_PROOF + "\n"
                + "GAME_RESULT scenarios=21 initial_fields=4 epochs=232 guest_ticks=32735328 "
                + "frames=253 samples=438954 pixel_bytes=49152 groups="
                + ",".join(check.GAME_RESULT_NAMES) + "\n"
                + "EVIDENCE game.contract:passed\n"
            ),
        }

    def _run_fake_consumer(self, root: Path, selected_target: str | None) -> tuple[list[list[str]], list[str]]:
        prefix, data_dir = self._package(root)
        commands: list[list[str]] = []
        launched: list[str] = []
        outputs = self._outputs()

        def fake_run(command: list[str], **_kwargs: object) -> subprocess.CompletedProcess[str]:
            commands.append(command)
            if command[:2] == ["cmake", "--build"]:
                build = Path(command[2])
                targets = [command[-1]] if "--target" in command else list(outputs)
                build.mkdir(parents=True, exist_ok=True)
                for target in targets:
                    (build / target).write_text("", encoding="utf-8")
                return subprocess.CompletedProcess(command, 0, "", "")
            if command[0] == "cmake":
                return subprocess.CompletedProcess(command, 0, "", "")
            target = Path(command[0]).name
            launched.append(target)
            return subprocess.CompletedProcess(command, 0, outputs[target], "")

        with mock.patch.object(check, "run", side_effect=fake_run), \
             mock.patch.object(check, "discover_diagnostic_dir", return_value=data_dir):
            check.configure_and_run_consumer(
                ROOT / "tests/consumer", root / "fixture.bin", prefix,
                root / "consumer-run", "selection-control", source_override=ROOT / "tests/consumer",
                selected_target=selected_target,
            )
        return commands, launched

    def test_selected_target_builds_and_launches_only_it(self) -> None:
        with tempfile.TemporaryDirectory(prefix="colecoloco-selected-consumer-") as temp_name:
            commands, launched = self._run_fake_consumer(
                Path(temp_name), "colecoloco_video_consumer")
        build = next(command for command in commands if command[:2] == ["cmake", "--build"])
        self.assertEqual(build[-2:], ["--target", "colecoloco_video_consumer"])
        self.assertEqual(launched, ["colecoloco_video_consumer"])

    def test_default_positive_builds_and_launches_all_six(self) -> None:
        with tempfile.TemporaryDirectory(prefix="colecoloco-all-consumers-") as temp_name:
            commands, launched = self._run_fake_consumer(Path(temp_name), None)
        build = next(command for command in commands if command[:2] == ["cmake", "--build"])
        self.assertEqual(build, ["cmake", "--build", str(Path(temp_name) / "consumer-run/consumer-build")])
        self.assertEqual(launched, [target for target, _, _ in check.CONSUMER_TARGETS])

    def test_unknown_target_refuses_before_discovery_or_commands(self) -> None:
        with tempfile.TemporaryDirectory(prefix="colecoloco-unknown-consumer-") as temp_name:
            root = Path(temp_name)
            with mock.patch.object(check, "run") as run_command, \
                 mock.patch.object(check, "discover_diagnostic_dir") as discover:
                with self.assertRaisesRegex(check.CheckFailure, "unknown installed diagnostic target"):
                    check.configure_and_run_consumer(
                        ROOT / "tests/consumer", root / "fixture.bin", root / "prefix",
                        root / "consumer-run", "unknown-target", selected_target="colecoloco_benchmark")
            run_command.assert_not_called()
            discover.assert_not_called()


class SanitizerControls(unittest.TestCase):
    def test_missing_audio_sanitizer_instrumentation_is_rejected(self) -> None:
        with tempfile.TemporaryDirectory(prefix="colecoloco-instrumentation-control-") as temp_name:
            build_dir = Path(temp_name)
            (build_dir / "CMakeCache.txt").write_text(
                "CMAKE_GENERATOR:INTERNAL=Unix Makefiles\n", encoding="utf-8")
            sources = (ROOT / "src/psg.c", ROOT / "src/core.c", ROOT / "tests/test_api.c",
                       ROOT / "tests/consumer/boot.c", ROOT / "tests/consumer/game.c",
                       ROOT / "tests/test_psg.c",
                       ROOT / "tests/test_replay.c",
                       ROOT / "tests/test_state.c", ROOT / "tests/state_support.c",
                       ROOT / "tests/test_vdp_work.c", ROOT / "tests/test_cartridge.c",
                       ROOT / "tests/test_bios.c", ROOT / "tests/fuzz_state.c")
            entries = [
                {"file": str(source), "command": f"cc -fsanitize=address -c {source}"}
                for source in sources
            ]
            (build_dir / "compile_commands.json").write_text(
                json.dumps(entries), encoding="utf-8")
            for target in ("test_api", "test_boot", "test_game", "test_psg", "test_replay",
                           "test_state", "test_vdp_work", "test_cartridge", "test_bios", "fuzz_state"):
                target_dir = build_dir / "CMakeFiles" / f"{target}.dir"
                target_dir.mkdir(parents=True)
                (target_dir / "link.txt").write_text(
                    f"cc -fsanitize=address -o {target}\n", encoding="utf-8")

            instrumentation = check.validate_sanitizer_instrumentation(
                build_dir, "address")
            self.assertEqual(instrumentation["linked_contracts"], {
                "test_api": "instrumented", "test_boot": "instrumented",
                "test_game": "instrumented",
                "test_psg": "instrumented", "test_replay": "instrumented",
                "test_state": "instrumented", "test_vdp_work": "instrumented",
                "test_cartridge": "instrumented", "test_bios": "instrumented",
                "fuzz_state": "instrumented"})

            entries[0]["command"] = f"cc -c {sources[0]}"
            (build_dir / "compile_commands.json").write_text(
                json.dumps(entries), encoding="utf-8")
            with self.assertRaisesRegex(check.CheckFailure, "src/psg.c"):
                check.validate_sanitizer_instrumentation(build_dir, "address")
            entries[0]["command"] = f"cc -fsanitize=address -c {sources[0]}"
            # A source built into two libraries: an instrumented later entry
            # must not hide an uninstrumented earlier one.
            (build_dir / "compile_commands.json").write_text(
                json.dumps([{"file": str(sources[1]), "command": f"cc -c {sources[1]}"}] + entries),
                encoding="utf-8")
            with self.assertRaisesRegex(check.CheckFailure, "src/core.c"):
                check.validate_sanitizer_instrumentation(build_dir, "address")
            (build_dir / "compile_commands.json").write_text(
                json.dumps(entries), encoding="utf-8")
            replay_link = build_dir / "CMakeFiles/test_replay.dir/link.txt"
            replay_link.write_text("cc -o test_replay\n", encoding="utf-8")
            with self.assertRaisesRegex(check.CheckFailure, "test_replay link"):
                check.validate_sanitizer_instrumentation(build_dir, "address")

    def test_missing_game_sanitizer_instrumentation_is_rejected(self) -> None:
        with tempfile.TemporaryDirectory(prefix="colecoloco-game-instrumentation-control-") as temp_name:
            build_dir = Path(temp_name)
            (build_dir / "CMakeCache.txt").write_text(
                "CMAKE_GENERATOR:INTERNAL=Unix Makefiles\n", encoding="utf-8")
            sources = (
                ROOT / "src/psg.c", ROOT / "src/core.c", ROOT / "tests/test_api.c",
                ROOT / "tests/consumer/boot.c", ROOT / "tests/consumer/game.c",
                ROOT / "tests/test_psg.c", ROOT / "tests/test_replay.c",
                ROOT / "tests/test_state.c", ROOT / "tests/state_support.c",
                ROOT / "tests/test_vdp_work.c", ROOT / "tests/test_cartridge.c",
                ROOT / "tests/test_bios.c", ROOT / "tests/fuzz_state.c",
            )
            entries = [
                {"file": str(source), "command": f"cc -fsanitize=undefined -c {source}"}
                for source in sources
            ]
            (build_dir / "compile_commands.json").write_text(
                json.dumps(entries), encoding="utf-8")
            for target in ("test_api", "test_boot", "test_game", "test_psg", "test_replay",
                           "test_state", "test_vdp_work", "test_cartridge", "test_bios", "fuzz_state"):
                target_dir = build_dir / "CMakeFiles" / f"{target}.dir"
                target_dir.mkdir(parents=True)
                (target_dir / "link.txt").write_text(
                    f"cc -fsanitize=undefined -o {target}\n", encoding="utf-8")

            game_source_index = sources.index(ROOT / "tests/consumer/game.c")
            entries[game_source_index]["command"] = f"cc -c {sources[game_source_index]}"
            (build_dir / "compile_commands.json").write_text(
                json.dumps(entries), encoding="utf-8")
            with self.assertRaisesRegex(check.CheckFailure, "tests/consumer/game.c"):
                check.validate_sanitizer_instrumentation(build_dir, "undefined")

            entries[game_source_index]["command"] = (
                f"cc -fsanitize=undefined -c {sources[game_source_index]}")
            (build_dir / "compile_commands.json").write_text(
                json.dumps(entries), encoding="utf-8")
            (build_dir / "CMakeFiles/test_game.dir/link.txt").write_text(
                "cc -o test_game\n", encoding="utf-8")
            with self.assertRaisesRegex(check.CheckFailure, "test_game link"):
                check.validate_sanitizer_instrumentation(build_dir, "undefined")

            junit = build_dir / "ctest.xml"
            required_without_game = [
                name for name in check.SANITIZER_CTEST_NAMES if name != "game.contract"
            ]
            junit.write_text(
                "<testsuites><testsuite>" + "".join(
                    f'<testcase name="{name}" />' for name in required_without_game
                ) + "</testsuite></testsuites>", encoding="utf-8")
            result = subprocess.CompletedProcess(args=["ctest"], returncode=0, stdout="", stderr="")
            with self.assertRaisesRegex(check.CheckFailure, "did not execute all required contracts"):
                check.validate_sanitizer_ctest_report(
                    result, junit, "COLECO_ENABLE_UBSAN")

    def test_recoverable_ubsan_diagnostic_in_successful_ctest_is_rejected(self) -> None:
        with tempfile.TemporaryDirectory(prefix="colecoloco-ubsan-junit-control-") as temp_name:
            junit = Path(temp_name) / "ctest.xml"
            successful_result = subprocess.CompletedProcess(
                args=["ctest"], returncode=0, stdout="", stderr="")
            for location in ("stdout", "junit"):
                with self.subTest(location=location):
                    output = "runtime error: signed integer overflow: injected diagnostic"
                    junit.write_text(
                        "<testsuites><testsuite>"
                        '<testcase name="api.contract"><system-err>'
                        f"{output if location == 'junit' else ''}"
                        "</system-err></testcase>"
                        '<testcase name="boot.contract" />'
                        '<testcase name="game.contract" />'
                        '<testcase name="bus.contract" />'
                        '<testcase name="vdp.contract" />'
                        '<testcase name="input.contract" />'
                        '<testcase name="psg.contract" />'
                        '<testcase name="replay.contract" />'
                        '<testcase name="state.contract" />'
                        '<testcase name="state.fuzz" />'
                        '<testcase name="vdp.work" />'
                        '<testcase name="cartridge.contract" />'
                        '<testcase name="bios.contract" />'
                        "</testsuite></testsuites>", encoding="utf-8")
                    result = successful_result
                    if location == "stdout":
                        result = subprocess.CompletedProcess(
                            args=["ctest"], returncode=0, stdout=output, stderr="")
                    with self.assertRaisesRegex(check.CheckFailure, "runtime diagnostic"):
                        check.validate_sanitizer_ctest_report(
                            result, junit, "COLECO_ENABLE_UBSAN")

    def test_instrumented_report_order_is_free_but_duplicates_are_rejected(self) -> None:
        names = list(check.SANITIZER_CTEST_NAMES)
        result = subprocess.CompletedProcess(args=["ctest"], returncode=0, stdout="", stderr="")
        with tempfile.TemporaryDirectory(prefix="colecoloco-order-junit-control-") as temp_name:
            junit = Path(temp_name) / "ctest.xml"
            for label, cases, accepted in (
                    ("reordered", names[::-1], True),
                    ("extra duplicate", [*names, names[0]], False),
                    ("duplicate replaces one", [*names[1:], names[1]], False),
                    ("unnamed extra", [*names, None], False)):
                junit.write_text(
                    "<testsuite>" + "".join(
                        f'<testcase name="{name}" />' if name else "<testcase />" for name in cases
                    ) + "</testsuite>", encoding="utf-8")
                with self.subTest(label=label):
                    if accepted:
                        check.validate_sanitizer_ctest_report(result, junit, "COLECO_ENABLE_ASAN")
                        continue
                    with self.assertRaisesRegex(check.CheckFailure, "did not execute all required"):
                        check.validate_sanitizer_ctest_report(result, junit, "COLECO_ENABLE_ASAN")

    def test_instrumented_report_missing_vdp_contract_is_rejected(self) -> None:
        with tempfile.TemporaryDirectory(prefix="colecoloco-vdp-junit-control-") as temp_name:
            junit = Path(temp_name) / "ctest.xml"
            junit.write_text(
                "<testsuites><testsuite>"
                '<testcase name="api.contract" />'
                '<testcase name="boot.contract" />'
                '<testcase name="bus.contract" />'
                '<testcase name="input.contract" />'
                '<testcase name="psg.contract" />'
                '<testcase name="replay.contract" />'
                "</testsuite></testsuites>", encoding="utf-8")
            result = subprocess.CompletedProcess(args=["ctest"], returncode=0, stdout="", stderr="")
            with self.assertRaisesRegex(check.CheckFailure, "did not execute all required contracts"):
                check.validate_sanitizer_ctest_report(result, junit, "COLECO_ENABLE_ASAN")

    def test_instrumented_report_missing_input_contract_is_rejected(self) -> None:
        with tempfile.TemporaryDirectory(prefix="colecoloco-input-junit-control-") as temp_name:
            junit = Path(temp_name) / "ctest.xml"
            junit.write_text(
                "<testsuites><testsuite>"
                '<testcase name="api.contract" />'
                '<testcase name="boot.contract" />'
                '<testcase name="bus.contract" />'
                '<testcase name="vdp.contract" />'
                '<testcase name="psg.contract" />'
                '<testcase name="replay.contract" />'
                "</testsuite></testsuites>", encoding="utf-8")
            result = subprocess.CompletedProcess(args=["ctest"], returncode=0, stdout="", stderr="")
            with self.assertRaisesRegex(check.CheckFailure, "did not execute all required contracts"):
                check.validate_sanitizer_ctest_report(result, junit, "COLECO_ENABLE_ASAN")

    def test_instrumented_report_missing_psg_contract_is_rejected(self) -> None:
        with tempfile.TemporaryDirectory(prefix="colecoloco-psg-junit-control-") as temp_name:
            junit = Path(temp_name) / "ctest.xml"
            junit.write_text(
                "<testsuites><testsuite>"
                '<testcase name="api.contract" />'
                '<testcase name="boot.contract" />'
                '<testcase name="bus.contract" />'
                '<testcase name="vdp.contract" />'
                '<testcase name="input.contract" />'
                '<testcase name="replay.contract" />'
                "</testsuite></testsuites>", encoding="utf-8")
            result = subprocess.CompletedProcess(args=["ctest"], returncode=0, stdout="", stderr="")
            with self.assertRaisesRegex(check.CheckFailure, "did not execute all required contracts"):
                check.validate_sanitizer_ctest_report(result, junit, "COLECO_ENABLE_ASAN")

    def test_instrumented_report_missing_replay_contract_is_rejected(self) -> None:
        with tempfile.TemporaryDirectory(prefix="colecoloco-replay-junit-control-") as temp_name:
            junit = Path(temp_name) / "ctest.xml"
            junit.write_text(
                "<testsuites><testsuite>"
                '<testcase name="api.contract" />'
                '<testcase name="boot.contract" />'
                '<testcase name="bus.contract" />'
                '<testcase name="vdp.contract" />'
                '<testcase name="input.contract" />'
                '<testcase name="psg.contract" />'
                "</testsuite></testsuites>", encoding="utf-8")
            result = subprocess.CompletedProcess(args=["ctest"], returncode=0, stdout="", stderr="")
            with self.assertRaisesRegex(check.CheckFailure, "did not execute all required contracts"):
                check.validate_sanitizer_ctest_report(result, junit, "COLECO_ENABLE_ASAN")

    def test_instrumented_report_missing_or_skipped_boot_contract_is_rejected(self) -> None:
        with tempfile.TemporaryDirectory(prefix="colecoloco-boot-junit-control-") as temp_name:
            junit = Path(temp_name) / "ctest.xml"
            missing_cases = [name for name in check.SANITIZER_CTEST_NAMES if name != "boot.contract"]
            junit.write_text(
                "<testsuites><testsuite>" + "".join(
                    f'<testcase name="{name}" />' for name in missing_cases
                ) + "</testsuite></testsuites>", encoding="utf-8")
            result = subprocess.CompletedProcess(args=["ctest"], returncode=0, stdout="", stderr="")
            with self.assertRaisesRegex(check.CheckFailure, "did not execute all required contracts"):
                check.validate_sanitizer_ctest_report(result, junit, "COLECO_ENABLE_ASAN")

            junit.write_text(
                "<testsuites><testsuite>" + "".join(
                    '<testcase name="boot.contract"><skipped /></testcase>'
                    if name == "boot.contract" else f'<testcase name="{name}" />'
                    for name in check.SANITIZER_CTEST_NAMES
                ) + "</testsuite></testsuites>", encoding="utf-8")
            with self.assertRaisesRegex(check.CheckFailure, "failed or skipped native contract"):
                check.validate_sanitizer_ctest_report(result, junit, "COLECO_ENABLE_ASAN")


class HostConsumerControls(unittest.TestCase):
    @staticmethod
    def _result(code: int, stdout: str = "", stderr: str = ""):
        return subprocess.CompletedProcess(["colecoloco_host"], code, stdout, stderr)

    def test_host_control_requires_its_exact_refusal(self) -> None:
        name, _, reason = check.HOST_CONTROLS[0]
        stage = 2
        reached = "".join(line + "\n" for line in check.HOST_PROOF_LINES[:stage])
        exact = f"host consumer: {reason}\n"
        check.require_host_control(name, stage, reason, self._result(1, reached, exact))
        for result, message in (
            (self._result(0, reached, exact), "control was not detected"),
            (self._result(-11, reached, exact), "unrelated reason"),
            (self._result(1, reached, "host consumer: load: could not open a fixture\n"),
             "unrelated reason"),
            (self._result(1, reached, exact + "extra\n"), "unrelated reason"),
            (self._result(1, "", exact), "wrong stage"),
            (self._result(1, reached + check.HOST_PROOF_LINES[stage] + "\n", exact),
             "wrong stage"),
        ):
            with self.subTest(code=result.returncode, stderr=result.stderr):
                with self.assertRaisesRegex(check.CheckFailure, message):
                    check.require_host_control(name, stage, reason, result)

    def test_host_pass_requires_every_proof_line(self) -> None:
        proof = "".join(line + "\n" for line in check.HOST_PROOF_LINES)
        check.require_host_pass(self._result(0, proof))
        for result in (
            self._result(0),
            self._result(0, "".join(line + "\n" for line in check.HOST_PROOF_LINES[:-1])),
            self._result(1, proof),
            self._result(0, proof, "warning\n"),
        ):
            with self.subTest(code=result.returncode, stdout=result.stdout):
                with self.assertRaisesRegex(check.CheckFailure, "host: proof failed"):
                    check.require_host_pass(result)


class DocsContractControls(unittest.TestCase):
    def test_installed_docs_claims_are_current(self) -> None:
        check.verify_docs_claims(ROOT / "docs")
        # Controls: a superseded version phrase and a missing accuracy label.
        stale = "still states the superseded 0.3.0 version"
        previous = "still states the superseded 0.4.0 version"
        controls = (
            ("supported-behavior.md", lambda text: text + "\nColecoLoco 0.4.0\n", previous),
            ("supported-behavior.md", lambda text: text + "\nColecoLoco 0.5.0\n",
             "still states the superseded 0.5.0 version"),
            ("supported-behavior.md", lambda text: text + "\nColecoLoco 0.6.0\n",
             "still states the superseded 0.6.0 version"),
            ("supported-behavior.md", lambda text: text + "\nColecoLoco 0.7.0\n",
             "still states the superseded 0.7.0 version"),
            ("supported-behavior.md",
             lambda text: " ".join(text.split()).replace(
                 "No MegaCart game has been run and no MegaCart hardware "
                 "measurement has been made.", ""),
             "omits the required claim"),
            ("supported-behavior.md",
             lambda text: text.replace("A register write sets the VRAM address",
                                       "A register write is accepted"),
             "omits the required claim: A register write sets the VRAM address"),
            ("supported-behavior.md",
             lambda text: text.replace("above a 4 KiB chip", "above a small chip"),
             "omits the required claim: above a 4 KiB chip"),
            ("verification.md",
             lambda text: text.replace("noise start-up phase", "noise phase"),
             "omits the required claim: noise start-up phase"),
            ("native-api.md", lambda text: text.replace("Revision 3", "Revision"),
             "omits the required claim: Revision 3"),
            ("verification.md",
             lambda text: " ".join(text.split()).replace(
                 "hosted run of the check workflow passed", "hosted run passed"),
             "omits the required claim: hosted run of the check workflow passed"),
            ("verification.md",
             lambda text: " ".join(text.split()).replace(
                 "owner-local counts-only scan", "owner-local scan"),
             "omits the required claim: owner-local counts-only scan"),
            ("verification.md",
             lambda text: " ".join(text.split()).replace(
                 "two 24 KiB cartridges", "two cartridges"),
             "omits the required claim: two 24 KiB cartridges"),
            ("verification.md",
             lambda text: " ".join(text.split()).replace(
                 "Nine of the twenty-one named probe mutations", "Nine named probe mutations"),
             "omits the required claim: Nine of the twenty-one named probe mutations"),
            ("verification.md",
             lambda text: " ".join(text.split()).replace(
                 "the `0.8.0-preview.1` probe's adaptive default", "the adaptive default"),
             "omits the required claim: the `0.8.0-preview.1` probe's adaptive default"),
            ("verification.md",
             lambda text: " ".join(text.split()).replace(
                 "with the probe and docs as they stood at that tag", "with the probe and docs"),
             "omits the required claim: with the probe and docs as they stood at that tag"),
            ("verification.md",
             lambda text: " ".join(text.split()).replace(
                 "the published probe does not print the baseline and window lines", "the published probe"),
             "omits the required claim: the published probe does not print the baseline and window lines"),
            ("verification.md",
             lambda text: " ".join(text.split()).replace(
                 "stage=press", "press stage"),
             "omits the required claim: stage=press"),
            ("verification.md",
             lambda text: " ".join(text.split()).replace(
                 "sixteen hex digits", "hex digits"),
             "omits the required claim: sixteen hex digits"),
            ("verification.md",
             lambda text: " ".join(text.split()).replace(
                 "probe.contract", "probe contract"),
             "omits the required claim: probe.contract"),
            ("verification.md",
             lambda text: " ".join(text.split()).replace(
                 "non-token entry name such as `.DS_Store`", "hidden file"),
             "omits the required claim: non-token entry name such as `.DS_Store`"),
            ("verification.md",
             lambda text: " ".join(text.split()).replace(
                 "compatibility, playability or audibility claim", "output claim"),
             "omits the required claim: compatibility, playability or audibility claim"),
        ) + tuple(
            (name, lambda text, added=added: text + "\n" + added + "\n", stale)
            for name, added in (
                ("supported-behavior.md", "ColecoLoco 0.3.0"),
                ("verification.md", "Unversioned and exact 0.3.0 discovery succeeds"),
                ("native-api.md", "Exact\n`0.3.0` is the only supported versioned request"),
                ("native-api.md", "Core `0.3.0` is current"),
            )) + (
            ("native-api.md", lambda text: text.replace("not measured", "measured"),
             "omits the required claim: not measured"),
        ) + tuple(
            (name, lambda text, added=added: text + "\n" + added + "\n",
             "retains a stale claim")
            for name, added in (
                ("verification.md", "Multicolor, which remain refused"),
                ("supported-behavior.md",
                 "Text (R1 bit 4), Multicolor (R1 bit 3), external video"),
                ("native-api.md", "Supported output is Graphics I or Graphics II."),
                ("native-api.md", "Supported output is Graphics I\nor Graphics II."),
                ("verification.md", "Qualified video is Graphics I or Graphics II with"),
                ("verification.md", "with the Text mode and Text reason"),
                ("native-api.md", "The libretro adapter does not support MegaCart."),
            ))
        for name, mutate, reason in controls:
            with self.subTest(document=name, reason=reason), tempfile.TemporaryDirectory(
                    prefix="colecoloco-docs-control-") as temp_name:
                docs = Path(temp_name) / "docs"
                shutil.copytree(ROOT / "docs", docs)
                path = docs / name
                original = path.read_text(encoding="utf-8")
                path.write_text(mutate(original), encoding="utf-8")
                self.assertNotEqual(path.read_text(encoding="utf-8"), original)
                # A removal must not take another required claim with it; this
                # catches a substring collision between required phrases.
                prefix = "omits the required claim: "
                if name == "verification.md" and reason.startswith(prefix):
                    removed = reason[len(prefix):]
                    normalized = " ".join(path.read_text(encoding="utf-8").split())
                    for other in check.VERIFICATION_DOC_PHRASES:
                        if other != removed:
                            self.assertIn(other, normalized)
                with self.assertRaisesRegex(check.CheckFailure,
                                            re.escape(name) + " " + re.escape(reason)):
                    check.verify_docs_claims(docs)

    def test_probe_howto_claims_are_current(self) -> None:
        path = ROOT / "docs/owner-probe.md"
        check.verify_probe_howto(path)
        original = path.read_text(encoding="utf-8")
        phrases = ("colecoloco_probe --dir", "never prints", "LC_ALL=C ls -A1",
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
        self.assertEqual(phrases, check.PROBE_HOWTO_PHRASES)
        with tempfile.TemporaryDirectory(prefix="colecoloco-howto-control-") as temp_name:
            scratch = Path(temp_name) / "owner-probe.md"
            for phrase in phrases:
                with self.subTest(missing=phrase):
                    text = " ".join(original.split()).replace(phrase, "removed-claim")
                    for other in phrases:
                        if other != phrase:
                            self.assertIn(other, text)
                    self.assertNotIn(phrase, text)
                    scratch.write_text(text, encoding="utf-8")
                    with self.assertRaisesRegex(
                            check.CheckFailure,
                            "probe how-to omits the required claim: " + re.escape(phrase)):
                        check.verify_probe_howto(scratch)
            home = "/" + "Us" + "ers" + "/example-person/files"
            temp = "/" + "pri" + "vate" + "/" + "tm" + "p/scratch"
            windows = "C:" + "\\" + "Us" + "ers" + "\\" + "example-person"
            planning = "." + "plan" + "ning/notes"
            phase = "Pha" + "se " + "34"
            for label, added in (("home-directory path", home),
                                 ("temp-directory path", temp),
                                 ("windows user path", windows),
                                 ("planning directory", planning),
                                 ("phase reference", phase)):
                with self.subTest(forbidden=label):
                    scratch.write_text(original + "\n" + added + "\n", encoding="utf-8")
                    with self.assertRaisesRegex(
                            check.CheckFailure,
                            "probe how-to contains forbidden text: " + re.escape(label)):
                        check.verify_probe_howto(scratch)

    def test_public_text_stale_claims_fail_per_file(self) -> None:
        names = check.PUBLIC_TEXT_FILES
        stale = "Text and Multicolor remain refused"
        older = "Text, Multicolor and external video are refused"

        def build(root: Path) -> None:
            for name in names:
                (root / name).parent.mkdir(parents=True, exist_ok=True)
            shutil.copy(ROOT / "README.md", root / "README.md")
            shutil.copy(ROOT / "docs/libfuturo-onboarding.md",
                        root / "docs/libfuturo-onboarding.md")
            (root / "CHANGELOG.md").write_text(
                "# Changelog\n\n## 9.9.9\n\nCurrent notes.\n\n## 9.9.8\n\n"
                "Older notes.\n", encoding="utf-8")
            (root / "libretro/colecoloco_libretro.info").write_text(
                'display_name = "ColecoLoco"\nnotes = "Current notes."\n', encoding="utf-8")

        def plant(root: Path, name: str, phrase: str, marker: str = "") -> None:
            path = root / name
            text = path.read_text(encoding="utf-8")
            if marker:
                text = text.replace(marker, marker + "\n" + phrase + "\n", 1)
            else:
                text += "\n" + phrase + "\n"
            path.write_text(text, encoding="utf-8")

        with tempfile.TemporaryDirectory(prefix="colecoloco-text-tree-") as temp_name:
            base = Path(temp_name) / "base"
            base.mkdir()
            build(base)
            check.verify_public_text_tree(base, require_all=True)
            for name in names:
                with self.subTest(stale=name):
                    case = Path(temp_name) / ("stale-" + name.replace("/", "-"))
                    shutil.copytree(base, case)
                    plant(case, name, stale,
                          "Current notes." if name == "CHANGELOG.md" else "")
                    with self.assertRaisesRegex(
                            check.CheckFailure,
                            "public text " + re.escape(name) + " retains a stale claim: "
                            + re.escape(stale)):
                        check.verify_public_text_tree(case, require_all=True)
            with self.subTest(scope="older-changelog-section"):
                case = Path(temp_name) / "older"
                shutil.copytree(base, case)
                plant(case, "CHANGELOG.md", older, "Older notes.")
                check.verify_public_text_tree(case, require_all=True)
            for name in names:
                with self.subTest(missing=name):
                    case = Path(temp_name) / ("missing-" + name.replace("/", "-"))
                    shutil.copytree(base, case)
                    (case / name).unlink()
                    with self.assertRaisesRegex(
                            check.CheckFailure, "public text is missing: " + re.escape(name)):
                        check.verify_public_text_tree(case, require_all=True)
                    check.verify_public_text_tree(case)



class VersionControls(unittest.TestCase):
    def test_version_sources_agree(self) -> None:
        check.verify_version_sources(ROOT)
        version = check.SOFTWARE_VERSION
        minor = version.split(".")[1]
        other = check.NEWER_VERSION
        # One control per source: each alone must be rejected.
        controls = (
            ("include/colecoloco.h", f'CV_VERSION_STRING "{version}"',
             f'CV_VERSION_STRING "{other}"'),
            ("include/colecoloco.h", f"#define CV_VERSION_MINOR {minor}\n",
             f"#define CV_VERSION_MINOR {int(minor) + 1}\n"),
            ("CMakeLists.txt", f"project(ColecoLoco VERSION {version} ",
             f"project(ColecoLoco VERSION {other} "),
        )
        for altered, old, new in controls:
            with self.subTest(source=altered, altered=new), tempfile.TemporaryDirectory(
                    prefix="colecoloco-version-control-") as temp_name:
                root = Path(temp_name)
                (root / "include").mkdir()
                for name in ("CMakeLists.txt", "include/colecoloco.h"):
                    shutil.copy(ROOT / name, root / name)
                text = (root / altered).read_text(encoding="utf-8")
                self.assertEqual(text.count(old), 1)
                (root / altered).write_text(text.replace(old, new), encoding="utf-8")
                with self.assertRaisesRegex(
                        check.CheckFailure,
                        "version: header, CMake project and checker disagree"):
                    check.verify_version_sources(root)


class CoreStackControls(unittest.TestCase):
    def test_shipped_sources_have_small_stack_frames(self) -> None:
        compiler = shlex.split(os.environ.get("CC", "")) or [shutil.which("cc")]
        self.assertIsNotNone(compiler[0], "no C compiler: set CC or provide cc")
        sources = sorted((ROOT / "src").glob("*.c"))
        self.assertIn("state.c", [source.name for source in sources])
        with tempfile.TemporaryDirectory(prefix="colecoloco-stack-frame-") as temp_name:
            temp = Path(temp_name)

            def compile_source(source: Path) -> subprocess.CompletedProcess[str]:
                return subprocess.run(
                    [*compiler, "-std=c11", "-O2", "-Wframe-larger-than=16384", "-Werror",
                     f"-I{ROOT / 'include'}", f"-I{ROOT / 'src'}",
                     f"-I{ROOT / 'third_party/chips'}",
                     "-c", str(source), "-o", str(temp / f"{source.stem}.o")],
                    capture_output=True, text=True, timeout=60, check=False)

            for source in sources:
                result = compile_source(source)
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            # Control: a variable index keeps the large frame from being optimized away.
            control = temp / "frame_control.c"
            control.write_text(
                "void cv_frame_control(unsigned int index);\n"
                "void cv_frame_control(unsigned int index) {\n"
                "    volatile unsigned char block[65536];\n"
                "    block[index % 65536u] = 1;\n"
                "    (void)block[(index + 1u) % 65536u];\n"
                "}\n", encoding="utf-8")
            result = compile_source(control)
            self.assertNotEqual(result.returncode, 0, "frame control was not rejected")
            self.assertIn("frame-larger-than", result.stdout + result.stderr)


class SourceMutationControls(unittest.TestCase):
    """Causal must-fail controls: mutate a scratch copy of shipped C, build the real contract."""

    CORE_SOURCES = ("core.c", "cpu_bus.c", "vdp.c", "input.c", "psg.c", "state.c")

    def build_contract(self, temp: Path, test_source: str,
                       mutations: "list[tuple[str, str, str]]") -> Path:
        compiler = shlex.split(os.environ.get("CC", "")) or [shutil.which("cc")]
        self.assertIsNotNone(compiler[0], "no C compiler: set CC or provide cc")
        for name in ("include", "src", "third_party/chips"):
            shutil.copytree(ROOT / name, temp / name)
        (temp / "tests").mkdir()
        (temp / "tests" / test_source).parent.mkdir(exist_ok=True)
        for name in ("state_support.c", "state_support.h", test_source):
            shutil.copy2(ROOT / "tests" / name, temp / "tests" / name)
        for relative, old, new in mutations:
            target = temp / relative
            text = target.read_text(encoding="utf-8")
            self.assertEqual(text.count(old), 1,
                             f"mutation must name exactly one site in {relative}: {old!r}")
            target.write_text(text.replace(old, new), encoding="utf-8")
        executable = temp / "contract"
        sources = [str(temp / "src" / name) for name in self.CORE_SOURCES]
        sources.append(str(temp / "tests" / test_source))
        if test_source in ("test_vdp.c", "test_state.c"):
            sources.append(str(temp / "tests" / "state_support.c"))
        result = subprocess.run(
            [*compiler, "-std=c11", "-O1", "-DCOLECO_ENABLE_TEST_SEAMS=1",
             f"-I{temp / 'include'}", f"-I{temp / 'src'}", f"-I{temp / 'tests'}",
             f"-I{temp / 'third_party/chips'}", *sources, "-o", str(executable)],
            capture_output=True, text=True, timeout=120, check=False)
        self.assertEqual(result.returncode, 0, "mutated build failed:\n" + result.stdout + result.stderr)
        return executable

    @staticmethod
    def run_contract(executable: Path, args: "list[str] | None" = None) -> subprocess.CompletedProcess:
        return subprocess.run([str(executable), *(args or [])], capture_output=True, text=True,
                              timeout=60, check=False)

    def test_noise_wrong_variants_fail_their_vectors(self) -> None:
        tracked = {name: (ROOT / name).read_bytes()
                   for name in ("src/psg.c", "tests/test_psg.c")}
        tap = "(old >> 1) & UINT16_C(1)"
        sega = [("src/psg.c", "CV_PSG_NOISE_LFSR_SEED = 0x4000", "CV_PSG_NOISE_LFSR_SEED = 0x8000"),
                ("src/psg.c", "CV_PSG_NOISE_LFSR_MASK = 0x7FFF", "CV_PSG_NOISE_LFSR_MASK = 0xFFFF"),
                ("src/psg.c", "(feedback << 14)", "(feedback << 15)"),
                ("src/psg.c", tap, "(old >> 3) & UINT16_C(1)")]
        cases = (
            ("taps_0_3_fails_bit_26", [("src/psg.c", tap, "(old >> 3) & UINT16_C(1)")],
             "noise vector mode 1 bit 26 expected 0 actual 1",
             "PSG contract failure: literal periodic or white-noise bit sequence differed"),
            ("taps_0_4_fails_bit_25", [("src/psg.c", tap, "(old >> 4) & UINT16_C(1)")],
             "noise vector mode 1 bit 25 expected 0 actual 1",
             "PSG contract failure: literal periodic or white-noise bit sequence differed"),
            ("sega_16_bit_fails_reset_seed", sega,
             "PSG contract failure: reset did not establish the declared silent PSG state",
             None),
        )
        with tempfile.TemporaryDirectory(prefix="colecoloco-mutation-control-") as temp_name:
            (Path(temp_name) / "positive").mkdir()
            positive = self.build_contract(Path(temp_name) / "positive", "test_psg.c", [])
            result = self.run_contract(positive)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertIn("EVIDENCE psg.contract:passed", result.stdout)
            for label, mutations, first, second in cases:
                with self.subTest(label):
                    work = Path(temp_name) / label
                    work.mkdir()
                    result = self.run_contract(self.build_contract(work, "test_psg.c", mutations))
                    self.assertNotEqual(result.returncode, 0, "mutated contract passed")
                    self.assertIn(first, result.stderr)
                    if second is not None:
                        self.assertIn(second, result.stderr)
                    self.assertNotIn("EVIDENCE psg.contract:passed", result.stdout)
        for name, data in tracked.items():
            self.assertEqual((ROOT / name).read_bytes(), data, f"{name} changed")

    NO_FIXTURE = "/nonexistent/colecoloco-no-such-fixture.bin"
    VDP_FIXTURE_STOP = "VDP contract failure: video guest must be exactly 32768 bytes"

    def run_vdp_mutations(self, cases: "list[tuple[str, list[tuple[str, str, str]], str]]") -> None:
        """Positive control stops only at the final fixture read; each mutation hits its own message."""
        tracked_names = ("src/vdp.c", "src/cpu_bus.c", "tests/test_vdp.c")
        tracked = {name: (ROOT / name).read_bytes() for name in tracked_names}
        with tempfile.TemporaryDirectory(prefix="colecoloco-mutation-control-") as temp_name:
            (Path(temp_name) / "positive").mkdir()
            positive = self.build_contract(Path(temp_name) / "positive", "test_vdp.c", [])
            result = self.run_contract(positive, [self.NO_FIXTURE])
            self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
            self.assertEqual(result.stderr.strip(), self.VDP_FIXTURE_STOP)
            self.assertIn("EVIDENCE vdp.fifth_sprite_status:passed", result.stdout)
            for label, mutations, message in cases:
                with self.subTest(label):
                    work = Path(temp_name) / label
                    work.mkdir()
                    result = self.run_contract(
                        self.build_contract(work, "test_vdp.c", mutations), [self.NO_FIXTURE])
                    self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
                    self.assertEqual(result.stderr.strip(), f"VDP contract failure: {message}")
                    self.assertNotIn("EVIDENCE vdp.contract:passed", result.stdout)
        for name, data in tracked.items():
            self.assertEqual((ROOT / name).read_bytes(), data, f"{name} changed")

    def test_f_position_one_line_off_fails_guest_oracle(self) -> None:
        site = "if (vdp->raster_line == CV_VDP_ACTIVE_END_LINE) {"
        self.run_vdp_mutations([
            ("f_one_line_late",
             [("src/vdp.c", site, "if (vdp->raster_line == CV_VDP_ACTIVE_END_LINE + 1) {")],
             "guest had not observed F by the frozen latest store tick 43835"),
            ("f_one_line_early",
             [("src/vdp.c", site, "if (vdp->raster_line == CV_VDP_ACTIVE_END_LINE - 1) {")],
             "guest observed F before the frozen earliest store tick 43787"),
            ("nmi_edge_cut_from_f",
             [("src/cpu_bus.c", "if (cv_vdp_nmi_pending(machine)) input_pins |= Z80_NMI;",
               "if (cv_vdp_nmi_pending(machine) && machine == NULL) input_pins |= Z80_NMI;")],
             "NMI handler had not run within the frozen 64 ticks after F"),
        ])

    def test_register_write_latch_control(self) -> None:
        call = "vdp->address = cv_vdp_register_write_address(value, vdp->control_latch);"
        self.run_vdp_mutations([
            ("m1_revert", [("src/vdp.c", call, "vdp->address = vdp->address;")],
             "register write did not leave the address at the frozen value"),
            ("m2_low_byte_from_address",
             [("src/vdp.c", "cv_vdp_register_write_address(value, vdp->control_latch)",
               "cv_vdp_register_write_address(value, (uint8_t)vdp->address)")],
             "register write did not complete from the stored control latch"),
            ("m3_wrong_mask",
             [("src/vdp.c", "second_byte & UINT16_C(0x3F)", "second_byte & UINT16_C(0x07)")],
             "register write address differs from a frozen table case"),
            ("m4_first_byte_does_not_write_low_byte",
             [("src/vdp.c",
               "vdp->address = (uint16_t)((vdp->address & UINT16_C(0x3F00)) | value);",
               "vdp->address = vdp->address;")],
             "a lone first control byte did not update the address"),
            ("m5_read_ahead_without_increment",
             [("src/vdp.c", call, call + " vdp->read_buffer = vdp->vram[vdp->address];")],
             "register write changed the read buffer or read ahead"),
            ("m6_mirror_port_only",
             [("src/vdp.c", call,
               "if (low == UINT8_C(0xA1)) vdp->address = "
               "cv_vdp_register_write_address(value, vdp->control_latch);")],
             "guest register write in a VRAM stream wrote the next byte to the wrong address"),
        ])

    def test_fs_tracking_control(self) -> None:
        reload_site = "(last_visited & CV_VDP_STATUS_FS)"
        self.run_vdp_mutations([
            ("f1_stale_fs",
             [("src/vdp.c", reload_site, "(vdp->status & CV_VDP_STATUS_FS)")],
             "FS did not hold the terminator entry index"),
            ("f2_latched_5s_not_frozen",
             [("src/vdp.c", "if ((vdp->status & CV_VDP_STATUS_5S) == 0) {", "if (true) {")],
             "FS was not frozen by a latched 5S"),
            ("f3_scan_never_stops_at_fifth",
             [("src/vdp.c", "if (!scan_stopped) last_visited = entry;", "last_visited = entry;")],
             "FS did not follow the fifth qualifying sprite while F was pending"),
            ("f4_display_off_rewrites_fs",
             [("src/vdp.c", "if ((vdp->registers[1] & UINT8_C(0x40)) == 0) return;",
               "if ((vdp->registers[1] & UINT8_C(0x40)) == 0) { "
               "vdp->status = (uint8_t)(vdp->status | CV_VDP_STATUS_FS); return; }")],
             "FS changed on a display-off line"),
            ("f5_status_read_clears_fs",
             [("src/vdp.c", "vdp->status &= (uint8_t)CV_VDP_STATUS_FS;", "vdp->status = 0;")],
             "FS did not follow the status-read then next-line sequence"),
        ])

    @staticmethod
    def emit_fixtures(scratch: Path) -> Path:
        """Emit the coordinated fixtures from copies of the tracked inputs; return av.bin."""
        for relative in ("fixtures/emit.py", "tests/consumer/av.c", "tests/consumer/boot.c",
                         "tests/consumer/game.c", "docs/gem-grid.md"):
            target = scratch / relative
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(ROOT / relative, target)
        out_dir = scratch / "fixtures-out"
        result = subprocess.run(
            [sys.executable, "-B", "fixtures/emit.py", "--out-dir", str(out_dir),
             "--include", str(out_dir / "shim.inc")],
            cwd=scratch, capture_output=True, text=True, timeout=120, check=False)
        if result.returncode != 0:
            raise AssertionError("fixture emit failed:\n" + result.stdout + result.stderr)
        return out_dir / "av.bin"

    def test_megacart_banking_control(self) -> None:
        tracked_names = ("src/cpu_bus.c", "src/state.c", "tests/test_cartridge.c",
                         "tests/test_state.c", "tests/consumer/main.c")
        tracked = {name: (ROOT / name).read_bytes() for name in tracked_names}
        select = "machine->cartridge_bank = (uint8_t)(address & (banks - 1u));"
        with tempfile.TemporaryDirectory(prefix="colecoloco-mutation-control-") as temp_name:
            emit_root = Path(temp_name) / "emit"
            emit_root.mkdir()
            av_bin = self.emit_fixtures(emit_root)
            cartridge = av_bin.with_name("cartridge.bin")
            (Path(temp_name) / "positive").mkdir()
            positive = self.build_contract(Path(temp_name) / "positive", "test_cartridge.c", [])
            result = self.run_contract(positive, [str(cartridge)])
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertIn("EVIDENCE cartridge.capability:passed", result.stdout)
            work = Path(temp_name) / "no_bank_select"
            work.mkdir()
            result = self.run_contract(self.build_contract(
                work, "test_cartridge.c",
                [("src/cpu_bus.c", select, "machine->cartridge_bank = 0;")]), [str(cartridge)])
            self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
            self.assertEqual(result.stderr.strip(),
                             "cartridge contract failure: "
                             "megacart selector read did not switch banks")
            self.assertNotIn("EVIDENCE cartridge.capability:passed", result.stdout)

            fixtures = str(av_bin.parent)
            (Path(temp_name) / "consumer_positive").mkdir()
            positive = self.build_contract(
                Path(temp_name) / "consumer_positive", "consumer/main.c", [])
            result = self.run_contract(positive, [fixtures])
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertIn(check.MEGACART_PROOF, result.stdout)
            work = Path(temp_name) / "consumer_no_bank_select"
            work.mkdir()
            result = self.run_contract(self.build_contract(
                work, "consumer/main.c",
                [("src/cpu_bus.c", select, "machine->cartridge_bank = 0;")]), [fixtures])
            self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
            self.assertNotIn(check.MEGACART_PROOF, result.stdout)
            self.assertEqual(result.stderr.strip(),
                             "RAM $6081 expected $A1, got $A0\n"
                             "consumer assertion failed: megacart bank-switching proof failed")

            work = Path(temp_name) / "consumer_low_window"
            work.mkdir()
            result = self.run_contract(self.build_contract(
                work, "consumer/main.c",
                [("src/cpu_bus.c",
                  "if (address >= UINT16_C(0xC000)) bank = machine->cartridge_bank;",
                  "if (address >= UINT16_C(0xA000)) bank = machine->cartridge_bank;")]),
                [fixtures])
            self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
            self.assertNotIn(check.MEGACART_PROOF, result.stdout)
            self.assertEqual(result.stderr.strip(),
                             "RAM $6089 expected $B3, got $B2\n"
                             "consumer assertion failed: megacart bank-switching proof failed")

            work = Path(temp_name) / "consumer_no_bank_offset"
            work.mkdir()
            result = self.run_contract(self.build_contract(
                work, "consumer/main.c",
                [("src/cpu_bus.c", "(uint32_t)(address & UINT16_C(0x3FFF))];",
                  "(uint32_t)(address & UINT16_C(0x1FFF))];")]), [fixtures])
            self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
            self.assertNotIn(check.MEGACART_PROOF, result.stdout)
            self.assertEqual(result.stderr.strip(),
                             "RAM $6089 expected $B3, got $FF\n"
                             "consumer assertion failed: megacart bank-switching proof failed")

            (Path(temp_name) / "state_positive").mkdir()
            positive = self.build_contract(
                Path(temp_name) / "state_positive", "test_state.c", [])
            result = self.run_contract(positive, [str(av_bin)])
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertIn("EVIDENCE state.contract:passed", result.stdout)
            work = Path(temp_name) / "no_bank_restore"
            work.mkdir()
            result = self.run_contract(self.build_contract(
                work, "test_state.c",
                [("src/state.c", "machine->cartridge_bank = cartridge_bank;",
                  "machine->cartridge_bank = 0;")]), [str(av_bin)])
            self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
            self.assertEqual(result.stderr.strip(),
                             "state contract failure: "
                             "megacart restore did not resume in the saved bank")
            self.assertNotIn("EVIDENCE state.contract:passed", result.stdout)
        for name, data in tracked.items():
            self.assertEqual((ROOT / name).read_bytes(), data, f"{name} changed")

    def test_super_action_button_control(self) -> None:
        tracked_names = ("src/input.c", "src/state.c", "tests/test_input.c",
                         "tests/test_state.c", "fixtures/emit.py")
        tracked = {name: (ROOT / name).read_bytes() for name in tracked_names}
        blue = "CV_FIRE_BLUE) != 0) nibble &= UINT8_C(0x04);"
        purple = "CV_FIRE_PURPLE) != 0) nibble &= UINT8_C(0x08);"
        input_mask = ("CV_INPUT_FIRE_MASK = CV_FIRE_LEFT | CV_FIRE_RIGHT | "
                      "CV_FIRE_PURPLE | CV_FIRE_BLUE,")
        state_mask = ("(uint8_t)(CV_FIRE_LEFT | CV_FIRE_RIGHT | "
                      "CV_FIRE_PURPLE | CV_FIRE_BLUE)")
        prefix = "input contract failure: "
        cases = (
            ("blue_and_dropped", "test_input.c",
             [("src/input.c", blue, blue.replace("0x04", "0x0F"))],
             prefix + "blue keypad composition expected 74 actual 7F"),
            ("purple_and_dropped", "test_input.c",
             [("src/input.c", purple, purple.replace("0x08", "0x0F"))],
             prefix + "purple keypad composition expected 78 actual 7F"),
            ("codes_swapped", "test_input.c",
             [("src/input.c", blue, blue.replace("0x04", "0x08")),
              ("src/input.c", purple, purple.replace("0x08", "0x04"))],
             prefix + "blue keypad composition expected 74 actual 78"),
            ("old_input_mask", "test_input.c",
             [("src/input.c", input_mask, "CV_INPUT_FIRE_MASK = CV_FIRE_LEFT | CV_FIRE_RIGHT,")],
             prefix + "extra fire button snapshot refused"),
            ("old_state_mask", "test_state.c",
             [("src/state.c", state_mask, "(uint8_t)(CV_FIRE_LEFT | CV_FIRE_RIGHT)")],
             "state contract failure: a state holding the extra fire buttons did not load"),
            ("over_wide_state_mask", "test_state.c",
             [("src/state.c", state_mask, "UINT8_C(0x1F)")],
             "state contract failure: a state holding an undefined fire bit was not refused"),
        )
        with tempfile.TemporaryDirectory(prefix="colecoloco-mutation-control-") as temp_name:
            emit_root = Path(temp_name) / "emit"
            emit_root.mkdir()
            av_bin = self.emit_fixtures(emit_root)
            arguments = {"test_input.c": [str(av_bin.with_name("input.bin"))],
                         "test_state.c": [str(av_bin)]}
            for source, args in arguments.items():
                work = Path(temp_name) / f"positive-{source}"
                work.mkdir()
                result = self.run_contract(self.build_contract(work, source, []), args)
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            for label, source, mutations, message in cases:
                with self.subTest(label):
                    work = Path(temp_name) / label
                    work.mkdir()
                    result = self.run_contract(
                        self.build_contract(work, source, mutations), arguments[source])
                    self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
                    self.assertEqual(result.stderr.strip(), message)
        for name, data in tracked.items():
            self.assertEqual((ROOT / name).read_bytes(), data, f"{name} changed")

    def test_old_state_load_control(self) -> None:
        tracked_names = ("src/vdp.c", "src/state.c", "tests/test_state.c",
                         "fixtures/emit.py", "fixtures/manifest.json")
        tracked = {name: (ROOT / name).read_bytes() for name in tracked_names}
        cases = (
            ("s1_latch_from_address",
             [("src/state.c",
               "vdp->address = (uint16_t)((vdp->address & UINT16_C(0x3F00)) |\n"
               "                                  vdp->control_latch);",
               "vdp->address = (uint16_t)((vdp->address & UINT16_C(0x3F00)) |\n"
               "                                  (uint8_t)vdp->address);")],
             "state contract failure: previous schema 1 address expected $D7 got $39 "
             "after guest completion"),
            ("s2_stale_fs",
             [("src/vdp.c", "(last_visited & CV_VDP_STATUS_FS)", "(vdp->status & CV_VDP_STATUS_FS)")],
             "state contract failure: old state FS was not rewritten by the next scanned line"),
        )
        with tempfile.TemporaryDirectory(prefix="colecoloco-mutation-control-") as temp_name:
            emit_root = Path(temp_name) / "emit"
            emit_root.mkdir()
            av_bin = self.emit_fixtures(emit_root)
            (Path(temp_name) / "positive").mkdir()
            positive = self.build_contract(Path(temp_name) / "positive", "test_state.c", [])
            result = self.run_contract(positive, [str(av_bin)])
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertIn("EVIDENCE state.contract:passed", result.stdout)
            for label, mutations, message in cases:
                with self.subTest(label):
                    work = Path(temp_name) / label
                    work.mkdir()
                    result = self.run_contract(
                        self.build_contract(work, "test_state.c", mutations), [str(av_bin)])
                    self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
                    self.assertEqual(result.stderr.strip(), message)
                    self.assertNotIn("EVIDENCE state.contract:passed", result.stdout)
        for name, data in tracked.items():
            self.assertEqual((ROOT / name).read_bytes(), data, f"{name} changed")


PROBE_CORE_SOURCES = ("core.c", "cpu_bus.c", "vdp.c", "input.c", "psg.c", "state.c")
PROBE_FIXTURE_DIR: "Path | None" = None


def compile_probe(source: Path, output: Path) -> "tuple[int, str]":
    """Build the probe from `source` with the public Makefile's flags; returns (status, log)."""
    compiler = shlex.split(os.environ.get("CC", "")) or [shutil.which("cc")]
    if compiler[0] is None:
        return 1, "no C compiler: set CC or provide cc"
    flags = ["-std=c11", "-O2", "-fPIC", "-Wall", "-Wextra"]
    if os.environ.get("COLECOLOCO_PROBE_SANITIZE") == "1":
        flags += ["-fsanitize=address,undefined", "-fno-sanitize-recover=undefined", "-g"]
    result = subprocess.run(
        [*compiler, *flags, f"-I{ROOT / 'include'}", f"-I{ROOT / 'src'}",
         f"-I{ROOT / 'third_party/chips'}", str(source),
         *[str(ROOT / "src" / name) for name in PROBE_CORE_SOURCES], "-o", str(output)],
        capture_output=True, text=True, timeout=240, check=False)
    return result.returncode, result.stdout + result.stderr


def run_probe_scan(probe: Path, folder: "Path | str", *extra: str) -> "tuple[int, str, str]":
    result = subprocess.run([str(probe), "--dir", str(folder), *extra],
                            capture_output=True, text=True, timeout=120, check=False)
    return result.returncode, result.stdout, result.stderr


def run_probe(probe: Path, *args: str) -> "tuple[int, str, str]":
    result = subprocess.run([str(probe), *args], capture_output=True, text=True,
                            timeout=120, check=False)
    return result.returncode, result.stdout, result.stderr


PROBE_HEADER_SOURCE = (ROOT / "include/colecoloco.h").read_text(encoding="utf-8")
PROBE_CORE_VERSION = re.search(r'^#define CV_VERSION_STRING "([0-9.]+)"$',
                               PROBE_HEADER_SOURCE, re.MULTILINE)[1]
PROBE_BEHAVIOR_REVISION = re.search(r"^#define CV_BEHAVIOR_REVISION ([0-9]+)$",
                                    PROBE_HEADER_SOURCE, re.MULTILINE)[1]
PROBE_TRIAL_INPUTS = ("fire", "keypad1", "keypad2")
PROBE_USAGE_PREFIX = "usage:"
PROBE_LEAK_TOKEN = "LEAKTOKEN7"


def _probe_press_refusal_cart() -> bytes:
    """Original 32768-byte cartridge: wait for fire, then write VDP R0 = 1.

    Bytes 0-1 are the 0xAA55 signature, 0x0A-0x0B the 0x8100 entry, and the
    41-byte routine below starts at 0x100. The control run draws and is silent;
    the fire trial's VDP R0 = 1 write is refused as external video.
    """
    image = bytearray(32768)
    image[0:2] = b"\x55\xaa"
    image[0x0A:0x0C] = b"\x00\x81"
    image[0x100:0x129] = bytes.fromhex(
        "31ff7fdba1e680ca03813e00d3c0"
        "00000000000000000000"
        "dbe0e64020e53e01d3a13e80d3a1c32681")
    return bytes(image)


PROBE_PRESS_REFUSAL_CART = _probe_press_refusal_cart()


def _probe_bios_only_firmware() -> bytes:
    """Original 8192-byte firmware: draw a Graphics I title, then answer fire.

    The image is the BIOS. It jumps to $0200, installs the measured Graphics I
    title, polls the F flag, strobes the joystick port and reads left fire. A
    held fire toggles the whole title once and then loops forever. It never
    validates or enters the cartridge and never writes a sound port, so a
    picture change here can only be the firmware answering the key.
    """
    image = bytearray(8192)
    image[0:3] = bytes.fromhex("c30002")  # JP $0200.
    # $0200-$0277: prologue and the measured title setup (120 bytes).
    image[0x200:0x278] = bytes.fromhex(
        "f3"                      # DI.
        "31f073"                  # LD SP,$73F0.
        "3e00d3a1" "3e81d3a1"     # R1=$00: interrupt enable off.
        "3ec0d3a1" "3e81d3a1"     # R1=$C0: 16 KiB VRAM plus display on.
        "3e00d3a1" "3e80d3a1"     # R0=$00.
        "3e06d3a1" "3e82d3a1"     # R2=$06: name base $1800.
        "3effd3a1" "3e83d3a1"     # R3=$FF: colour base $3FC0.
        "3e00d3a1" "3e84d3a1"     # R4=$00: pattern base $0000.
        "3e36d3a1" "3e85d3a1"     # R5=$36: sprite attribute base $1B00.
        "3e00d3a1" "3e87d3a1"     # R7=$00.
        "3e00d3a1" "3e40d3a1"     # VRAM write address $0000.
    ) + bytes.fromhex("3ef0d3a0") * 8 + bytes.fromhex(  # Eight pattern rows $F0.
        "3ec0d3a1" "3e7fd3a1"     # VRAM write address $3FC0.
        "3e24d3a0"                # One colour byte $24.
    )
    # $0278-$02BD: poll the F flag, then read left fire after the strobe.
    image[0x278:0x2BE] = bytes.fromhex(
        "dba1"                    # IN A,($A1): read the F flag.
        "e680"                    # AND $80.
        "ca7802"                  # JP Z,$0278.
        "3e00" "d3c0"             # Strobe joystick and left fire.
        "00000000000000000000"    # Ten NOPs.
        "dbe0" "e640"             # IN A,($E0); AND $40.
        "c27802"                  # JP NZ,$0278: fire released, keep polling.
        "3e00d3a1" "3e40d3a1"     # VRAM write address $0000.
    ) + bytes.fromhex("3effd3a0") * 8 + bytes.fromhex(  # Eight pattern rows $FF.
        "18fe"                    # JR $: hold this picture forever.
    )
    return bytes(image)


PROBE_BIOS_ONLY_FIRMWARE = _probe_bios_only_firmware()


def _probe_bad_header_refusal_firmware() -> bytes:
    """Original 8192-byte firmware: draw a title, then refuse an invalid cartridge.

    The image is the BIOS. It installs the measured Graphics I title, then reads
    the $55AA signature at $8000. A valid cartridge leaves the title in place; a
    one-byte HALT cartridge fails the check and the firmware selects external
    video, so the scan-wide baseline refuses while a valid cartridge's control
    run completes. That is the shape a stock BIOS has when it rejects an invalid
    cartridge header.
    """
    image = bytearray(8192)
    image[0:3] = bytes.fromhex("c30002")  # JP $0200.
    code = bytearray()

    def emit(*values: int) -> None:
        code.extend(values)

    def write_register(register: int, value: int) -> None:
        emit(0x3E, value, 0xD3, 0xA1)
        emit(0x3E, 0x80 | register, 0xD3, 0xA1)

    emit(0xF3)                      # DI.
    emit(0x31, 0xF0, 0x73)          # LD SP,$73F0.
    write_register(1, 0x00)         # R1=$00: interrupt enable off.
    write_register(1, 0xC0)         # R1=$C0: 16 KiB VRAM plus display on.
    write_register(0, 0x00)         # R0=$00.
    write_register(2, 0x06)         # R2=$06: name base $1800.
    write_register(3, 0xFF)         # R3=$FF: colour base $3FC0.
    write_register(4, 0x00)         # R4=$00: pattern base $0000.
    write_register(5, 0x36)         # R5=$36: sprite attribute base $1B00.
    write_register(7, 0x00)         # R7=$00.
    emit(0x3E, 0x00, 0xD3, 0xA1)    # VRAM write address $0000.
    emit(0x3E, 0x40, 0xD3, 0xA1)
    for _ in range(8):
        emit(0x3E, 0xF0, 0xD3, 0xA0)  # Eight pattern rows $F0.
    emit(0x3E, 0xC0, 0xD3, 0xA1)    # VRAM write address $3FC0.
    emit(0x3E, 0x7F, 0xD3, 0xA1)
    emit(0x3E, 0x24, 0xD3, 0xA0)    # One colour byte $24.
    emit(0x3A, 0x00, 0x80)          # LD A,($8000).
    emit(0xFE, 0x55)                # CP $55.
    high_signature = len(code)
    emit(0xC2, 0x00, 0x00)          # JP NZ, refuse.
    emit(0x3A, 0x01, 0x80)          # LD A,($8001).
    emit(0xFE, 0xAA)                # CP $AA.
    low_signature = len(code)
    emit(0xC2, 0x00, 0x00)          # JP NZ, refuse.
    emit(0x18, 0xFE)                # JR $: a valid cartridge keeps the title.
    refuse = len(code)
    write_register(0, 0x01)         # R0=$01: external video on.
    write_register(1, 0x40)         # R1=$40: Graphics I plus display on.
    emit(0x18, 0xFE)                # JR $.
    target = 0x200 + refuse
    for patch in (high_signature, low_signature):
        code[patch + 1] = target & 0xFF
        code[patch + 2] = target >> 8
    image[0x200:0x200 + len(code)] = code
    return bytes(image)


PROBE_BAD_HEADER_REFUSAL_FIRMWARE = _probe_bad_header_refusal_firmware()


def probe_scan_header(frames: int = 900, press_after: "int | str | None" = 300) -> str:
    resolved = "none" if press_after is None else str(press_after)
    return (f"probe dir-scan frames={frames} core_version={PROBE_CORE_VERSION} "
            f"behavior_revision={PROBE_BEHAVIOR_REVISION} press_after={resolved}\n")


def probe_baseline(frames: int, drawn: "int | None" = 1, nonzero: int = 0,
                   first_nonzero: "int | None" = None) -> str:
    drawn_text = "none" if drawn is None else str(drawn)
    first_text = "none" if first_nonzero is None else str(first_nonzero)
    return (f"baseline frames={frames} drawn={drawn_text} nonzero={nonzero} "
            f"first_nonzero={first_text}\n")


def probe_window(handoff: "int | None", press_after: "int | None", status: str) -> str:
    handoff_text = "none" if handoff is None else str(handoff)
    press_text = "none" if press_after is None else str(press_after)
    return f"window handoff={handoff_text} press_after={press_text} status={status}\n"


PROBE_LINE_GRAMMAR = tuple(re.compile(pattern) for pattern in (
    r"probe dir-scan frames=[0-9]+ core_version=[0-9]+\.[0-9]+\.[0-9]+ "
    r"behavior_revision=[0-9]+ press_after=(none|auto|[0-9]+)",
    r"bios status=(found source=(folder|explicit)|missing|unreadable|ambiguous candidates=[0-9]+)",
    r"baseline frames=[0-9]+ drawn=([0-9]+|none) nonzero=[0-9]+ first_nonzero=([0-9]+|none)",
    r"row ordinal=[0-9]+ size=(([1-9]|[12][0-9]|3[0-2])K|64K|128K|256K|512K|1024K) result=(ok|refused|black) frames=[0-9]+ "
    r"mode=[A-Za-z]+ first_drawn=([0-9]+|none) reason=[A-Za-z]+",
    r"row ordinal=[0-9]+ size=(([1-9]|[12][0-9]|3[0-2])K|64K|128K|256K|512K|1024K) result=error stage=(read|create|load|advance|press)",
    r"audio control_total=[0-9]+ control_nonzero=[0-9]+ control_first=([0-9]+|none) "
    r"fire_total=[0-9]+ fire_nonzero=[0-9]+ fire_first=([0-9]+|none) "
    r"keypad1_total=[0-9]+ keypad1_nonzero=[0-9]+ keypad1_first=([0-9]+|none) "
    r"keypad2_total=[0-9]+ keypad2_nonzero=[0-9]+ keypad2_first=([0-9]+|none)",
    r"audio control_total=[0-9]+ control_nonzero=[0-9]+ control_first=([0-9]+|none)",
    r"window handoff=([0-9]+|none) press_after=([0-9]+|none) "
    r"status=(after-handoff|ended-before-handoff)",
    r"press ordinal=[0-9]+ input=(fire|keypad1|keypad2) changed=[0-9]+ "
    r"first_changed=([0-9]+|none) cart_changed=[0-9]+ cart_first=([0-9]+|none)",
    r"summary entries=[0-9]+ carts=[0-9]+ run=[0-9]+ ok=[0-9]+ refused=[0-9]+ black=[0-9]+ "
    r"error=[0-9]+ skipped_size=[0-9]+ skipped_other=[0-9]+ not_run=[0-9]+ "
    r"nonsilent=[0-9]+ responded=[0-9]+ trials=[0-9]+",
))


def probe_summary(entries: int, carts: int, run: int, ok: int = 0, refused: int = 0,
                  black: int = 0, error: int = 0, skipped_size: int = 0,
                  skipped_other: int = 0, not_run: int = 0, nonsilent: int = 0,
                  responded: int = 0, trials: int = 0) -> str:
    return (f"summary entries={entries} carts={carts} run={run} ok={ok} refused={refused} "
            f"black={black} error={error} skipped_size={skipped_size} "
            f"skipped_other={skipped_other} not_run={not_run} nonsilent={nonsilent} "
            f"responded={responded} trials={trials}\n")


def _probe_audio_triple(prefix: str, total: int, nonzero: int, first: "int | None") -> str:
    first_text = "none" if first is None else str(first)
    return f"{prefix}_total={total} {prefix}_nonzero={nonzero} {prefix}_first={first_text}"


def probe_audio(control: "tuple[int, int, int | None]",
                trials: "list[tuple[int, int, int | None]] | None" = None) -> str:
    parts = [_probe_audio_triple("control", *control)]
    if trials is not None:
        parts.extend(_probe_audio_triple(name, *triple)
                     for name, triple in zip(PROBE_TRIAL_INPUTS, trials))
    return "audio " + " ".join(parts) + "\n"


def probe_press(ordinal: int, input_name: str, changed: int,
                first_changed: "int | None", cart_changed: int = 0,
                cart_first: "int | None" = None) -> str:
    first_text = "none" if first_changed is None else str(first_changed)
    cart_first_text = "none" if cart_first is None else str(cart_first)
    return (f"press ordinal={ordinal} input={input_name} changed={changed} "
            f"first_changed={first_text} cart_changed={cart_changed} "
            f"cart_first={cart_first_text}\n")


def probe_ok_row(ordinal: int, size: str, frames: int = 900) -> str:
    return (f"row ordinal={ordinal} size={size} result=ok frames={frames} mode=GraphicsI "
            "first_drawn=1 reason=none\n")


def _probe_expect(got: "tuple[int, str, str]", code: int, out: str, err: str) -> "str | None":
    if got != (code, out, err):
        return f"got {got!r}, wanted {(code, out, err)!r}"
    return None


def _probe_build_folder(root: Path, label: str, entries: dict) -> Path:
    """Fresh folder of synthetic entries; a value is a fixture name, bytes, or a kind marker."""
    base = root / label
    if base.exists():
        shutil.rmtree(base)
    folder = base / "folder"
    folder.mkdir(parents=True)
    for name, value in entries.items():
        target = folder / name
        if isinstance(value, bytes):
            target.write_bytes(value)
        elif isinstance(value, tuple) and value[0] == "symlink":
            os.symlink(value[1], target)
        elif value == ("dir",):
            target.mkdir()
        elif value == ("fifo",):
            os.mkfifo(target)
        else:
            shutil.copy2(PROBE_FIXTURE_DIR / value, target)
    return folder


def probe_scan_case_details(probe: Path, work: Path) -> "tuple[dict, list]":
    """Run every synthetic case independently; returns ({case: failure}, [(case, stdout, stderr)])."""
    transcript: "list[tuple[str, str, str]]" = []
    fixture_dir = PROBE_FIXTURE_DIR
    assert fixture_dir is not None

    def scan(case: str, folder: "Path | str", *extra: str) -> "tuple[int, str, str]":
        got = run_probe_scan(probe, folder, *extra)
        transcript.append((case, got[1], got[2]))
        return got

    def folder_for(label: str, entries: dict) -> Path:
        return _probe_build_folder(work, label, entries)

    def no_window_ok(ordinal: int, size: str, frames: int, total: int,
                     handoff: "int | None" = None) -> str:
        """One ok row, its control-only audio line, and a no-window line."""
        return (probe_ok_row(ordinal, size, frames=frames) +
                probe_audio((total, 0, None)) +
                probe_window(handoff, None, "ended-before-handoff"))

    def explicit_window_ok(ordinal: int, size: str, frames: int, total: int,
                           press_after: int) -> str:
        """One ok row, trial audio, a no-handoff window at an explicit press,
        and three unchanged press lines with no cartridge attribution."""
        return (probe_ok_row(ordinal, size, frames=frames) +
                probe_audio((total, 0, None), [(total, 0, None)] * 3) +
                probe_window(None, press_after, "ended-before-handoff") +
                probe_press(ordinal, "fire", 0, None) +
                probe_press(ordinal, "keypad1", 0, None) +
                probe_press(ordinal, "keypad2", 0, None))

    def ok_row() -> "str | None":
        folder = folder_for("ok-row", {"b-bios.rom": "bios-like-firmware.bin",
                                        "c-cart.bin": "bios-like-cart.bin"})
        return _probe_expect(scan("ok-row", folder, "--frames", "60"), 0,
                             probe_scan_header(60, "auto") + "bios status=found source=folder\n" +
                             probe_baseline(60) +
                             no_window_ok(2, "32K", 60, 48061) +
                             probe_summary(2, 1, 1, ok=1), "")

    def refused_row() -> "str | None":
        folder = folder_for("refused-row", {"b-bios.rom": "bios-like-refused-firmware.bin",
                                             "c-cart.bin": "bios-like-cart.bin"})
        return _probe_expect(scan("refused-row", folder, "--frames", "60"), 0,
                             probe_scan_header(60, "auto") + "bios status=found source=folder\n"
                             "baseline frames=1 drawn=none nonzero=0 first_nonzero=none\n"
                             "row ordinal=2 size=32K result=refused frames=1 mode=GraphicsI "
                             "first_drawn=none reason=ExternalVideo\n" +
                             probe_summary(2, 1, 1, refused=1), "")

    def black_row() -> "str | None":
        folder = folder_for("black-row", {"b-bios.rom": "firmware-loop.bin",
                                           "c-cart.bin": "cartridge.bin"})
        return _probe_expect(scan("black-row", folder, "--frames", "60"), 0,
                             probe_scan_header(60, "auto") + "bios status=found source=folder\n"
                             "baseline frames=60 drawn=none nonzero=0 first_nonzero=none\n"
                             "row ordinal=2 size=32K result=black frames=60 mode=GraphicsI "
                             "first_drawn=none reason=none\n" +
                             probe_audio((48061, 0, None)) +
                             probe_window(None, None, "ended-before-handoff") +
                             probe_summary(2, 1, 1, black=1), "")

    def missing_bios() -> "str | None":
        folder = folder_for("missing-bios", {"c-cart.bin": "bios-like-cart.bin",
                                              "d-junk.bin": bytes(40000)})
        return _probe_expect(scan("missing-bios", folder, "--frames", "60"), 3,
                             probe_scan_header(60, "auto") + "bios status=missing\n" +
                             probe_summary(2, 1, 0, skipped_size=1), "")

    def ambiguous_bios() -> "str | None":
        folder = folder_for("ambiguous-bios", {"a-one.rom": "bios-like-firmware.bin",
                                                "b-two.rom": "firmware-loop.bin",
                                                "c-cart.bin": "bios-like-cart.bin"})
        return _probe_expect(scan("ambiguous-bios", folder, "--frames", "60"), 3,
                             probe_scan_header(60, "auto") + "bios status=ambiguous candidates=2\n" +
                             probe_summary(3, 1, 0), "")

    def explicit_bios() -> "str | None":
        folder = folder_for("explicit-bios", {"a-8k.bin": "cartridge-8k.bin",
                                               "c-cart.bin": "bios-like-cart.bin"})
        outside = work / "explicit-bios" / "bios-copy.bin"
        shutil.copy2(fixture_dir / "bios-like-firmware.bin", outside)
        return _probe_expect(scan("explicit-bios", folder, "--bios", str(outside),
                                  "--frames", "60"), 0,
                             probe_scan_header(60, "auto") + "bios status=found source=explicit\n" +
                             probe_baseline(60) +
                             no_window_ok(1, "8K", 60, 48061) +
                             no_window_ok(2, "32K", 60, 48061) +
                             probe_summary(2, 2, 2, ok=2), "")

    def explicit_same_file() -> "str | None":
        folder = folder_for("explicit-same-file", {"a-bios.rom": "bios-like-firmware.bin",
                                                    "c-cart.bin": "bios-like-cart.bin"})
        return _probe_expect(scan("explicit-same-file", folder, "--bios", str(folder / "a-bios.rom"),
                                  "--frames", "60"), 0,
                             probe_scan_header(60, "auto") + "bios status=found source=explicit\n" +
                             probe_baseline(60) +
                             no_window_ok(2, "32K", 60, 48061) +
                             probe_summary(2, 1, 1, ok=1), "")

    def special_files() -> "str | None":
        folder = folder_for("special-files", {
            "b-bios.rom": "bios-like-firmware.bin", "c-cart.bin": "bios-like-cart.bin",
            "d-link.bin": ("symlink", "c-cart.bin"), "e-dir": ("dir",), "f-fifo": ("fifo",),
            "g-big.bin": bytes(40000), "h-small.bin": b""})
        return _probe_expect(scan("special-files", folder, "--frames", "60"), 0,
                             probe_scan_header(60, "auto") + "bios status=found source=folder\n" +
                             probe_baseline(60) +
                             no_window_ok(2, "32K", 60, 48061) +
                             probe_summary(7, 1, 1, ok=1, skipped_size=2, skipped_other=3), "")

    def nonexistent_folder() -> "str | None":
        got = scan("nonexistent-folder", work / (PROBE_LEAK_TOKEN + "-absent"))
        return _probe_expect(got, 1, "", "probe: cannot open the folder\n")

    def bad_explicit_bios() -> "str | None":
        folder = folder_for("bad-explicit-bios", {"c-cart.bin": "bios-like-cart.bin"})
        short = work / "bad-explicit-bios" / "short.bin"
        short.write_bytes(bytes(100))
        return _probe_expect(scan("bad-explicit-bios", folder, "--bios", str(short)), 1, "",
                             "probe: BIOS must be exactly 8192 bytes\n")

    def entry_limit() -> "str | None":
        folder = folder_for("entry-limit", {})
        for number in range(4097):
            (folder / f"e{number:05d}").touch()
        return _probe_expect(scan("entry-limit", folder), 1, "",
                             "probe: the folder has more than 4096 entries; name a smaller folder\n")

    def usage() -> "str | None":
        folder = folder_for("usage", {"c-cart.bin": "bios-like-cart.bin"})
        argument_sets = (
            ("--dir", str(folder), "--cart", "x"), ("--dir", str(folder), "--json"),
            ("--dir", str(folder), "--timing"), ("--dir", str(folder), "--contract", "x"),
            ("--dir",), ("--dir", str(folder), "--frames", "3001"),
            ("--dir", str(folder), "--frames", "0"),
            ("--dir", str(folder), "--press-after", "0"),
            ("--dir", str(folder), "--frames", "8", "--press-after", "8"),
            ("--dir", str(folder), "--no-input", "--press-after", "3"),
            ("--press-after", "3"), ("--no-input",))
        for arguments in argument_sets:
            code, out, err = run_probe(probe, *arguments)
            transcript.append(("usage", out, err))
            if code != 2 or out != "" or not err.startswith(PROBE_USAGE_PREFIX):
                return f"{arguments[2:] or arguments!r} gave {(code, out, err)!r}"
            if re.search(r"[0-9]", err):
                return f"{arguments[2:] or arguments!r} echoed a digit in usage: {err!r}"
        return None

    def leak_free() -> "str | None":
        parent = work / "leak-free" / (PROBE_LEAK_TOKEN + "-parent")
        if parent.parent.exists():
            shutil.rmtree(parent.parent)
        parent.mkdir(parents=True)
        # Hidden metadata sorts first and keeps the cart at ordinal 4.
        (parent / ".DS_Store").write_bytes(bytes(6148))
        (parent / ("._" + PROBE_LEAK_TOKEN + "-cart.bin")).write_bytes(bytes(4096))
        shutil.copy2(fixture_dir / "bios-like-firmware.bin", parent / (PROBE_LEAK_TOKEN + "-bios.rom"))
        shutil.copy2(fixture_dir / "bios-like-cart.bin", parent / (PROBE_LEAK_TOKEN + "-cart.bin"))
        short = parent.parent / "short.bin"
        short.write_bytes(bytes(100))
        runs = [scan("leak-free", parent, "--frames", "60", "--press-after", "30"),
                scan("leak-free", work / (PROBE_LEAK_TOKEN + "-absent")),
                scan("leak-free", parent, "--bios", str(short))]
        wanted = (probe_scan_header(60, 30) + "bios status=found source=folder\n" +
                  probe_baseline(60) +
                  explicit_window_ok(4, "32K", 60, 48061, 30) +
                  probe_summary(4, 1, 1, ok=1, skipped_other=2, trials=3))
        if (runs[0][0], runs[0][1]) != (0, wanted):
            return f"scan of the token folder gave {runs[0]!r}"
        # The row and all three press lines must carry the same folder ordinal.
        ordinals = re.findall(r"^(?:row|press) ordinal=([0-9]+) ", runs[0][1], re.MULTILINE)
        if len(ordinals) != 4 or set(ordinals) != {"4"}:
            return f"the hidden-file ordinal drifted: {ordinals!r}"
        forbidden = (PROBE_LEAK_TOKEN, str(work), ".DS_Store")
        for code, out, err in runs:
            for text in (out, err):
                for needle in forbidden:
                    if needle in text:
                        return f"a folder path or entry name reached the output: {needle!r}"
                if re.search(r"[0-9a-fA-F]{16}", text):
                    return "a run of sixteen hex digits reached the output"
        return None

    def pair_refused() -> "str | None":
        got = run_probe(probe, "--bios", str(fixture_dir / "bios-like-refused-firmware.bin"),
                        "--cart", str(fixture_dir / "bios-like-cart.bin"))
        return _probe_expect(got, 0, "event=refusal frame=1 tick=59736 mode=GraphicsI "
                             "reason=ExternalVideo cart_bytes=32768\n", "")

    def pair_black_timing() -> "str | None":
        got = run_probe(probe, "--bios", str(fixture_dir / "firmware-loop.bin"),
                        "--cart", str(fixture_dir / "cartridge.bin"), "--timing", "--frames", "30")
        return _probe_expect(got, 0, "event=no-refusal frames=30 cart_bytes=32768\n", "")

    def pair_ok() -> "str | None":
        got = run_probe(probe, "--bios", str(fixture_dir / "bios-like-firmware.bin"),
                        "--cart", str(fixture_dir / "bios-like-cart.bin"), "--frames", "60")
        failure = _probe_expect(got, 0, "event=no-refusal frames=60 cart_bytes=32768\n", "")
        if failure:
            return failure
        code, out, _err = run_probe(probe, "--contract", str(fixture_dir))
        if code != 0 or "contract=passed\n" not in out:
            return f"--contract gave {(code, out)!r}"
        return None

    def megacart_row() -> "str | None":
        image = (fixture_dir / "cartridge-megacart-64k.bin").read_bytes()
        folder = folder_for("megacart-row", {"b-bios.rom": "bios-like-firmware.bin",
                                              "c-cart.bin": "cartridge-megacart-64k.bin",
                                              "d-cart.bin": image * 16})
        failure = _probe_expect(scan("megacart-row", folder, "--frames", "60"), 0,
                                probe_scan_header(60, "auto") + "bios status=found source=folder\n" +
                                probe_baseline(60) +
                                no_window_ok(2, "64K", 60, 48061) +
                                no_window_ok(3, "1024K", 60, 48061) +
                                probe_summary(3, 2, 2, ok=2), "")
        if failure:
            return failure
        got = run_probe(probe, "--bios", str(fixture_dir / "bios-like-firmware.bin"),
                        "--cart", str(fixture_dir / "cartridge-megacart-64k.bin"),
                        "--frames", "60")
        return _probe_expect(got, 0, "event=no-refusal frames=60 cart_bytes=65536\n", "")

    def flat_sizes_row() -> "str | None":
        image = (fixture_dir / "bios-like-cart.bin").read_bytes()
        sizes = (8448, 12288, 17408, 20480)
        entries = {"b-bios.rom": "bios-like-firmware.bin", "c1.bin": bytes(1)}
        entries.update({f"c{number}.bin": image[:size] for number, size in enumerate(sizes, 2)})
        folder = folder_for("flat-sizes-row", entries)
        rows = "".join(no_window_ok(ordinal, label, 60, 48061) for ordinal, label in
                       enumerate(("1K", "9K", "12K", "17K", "20K"), 2))
        return _probe_expect(scan("flat-sizes-row", folder, "--frames", "60"), 0,
                             probe_scan_header(60, "auto") + "bios status=found source=folder\n" +
                             probe_baseline(60) + rows +
                             probe_summary(6, 5, 5, ok=5), "")

    def hidden_files() -> "str | None":
        # Ordinals 1-3 are the dot files, so they stay in the `ls -A1` numbering.
        folder = folder_for("hidden-files", {
            ".DS_Store": bytes(6148), "._b-bios.rom": bytes(8192), "._c-cart.bin": bytes(4096),
            "b-bios.rom": "bios-like-firmware.bin", "c-cart.bin": "bios-like-cart.bin"})
        return _probe_expect(scan("hidden-files", folder, "--frames", "60"), 0,
                             probe_scan_header(60, "auto") + "bios status=found source=folder\n" +
                             probe_baseline(60) +
                             no_window_ok(5, "32K", 60, 48061) +
                             probe_summary(5, 1, 1, ok=1, skipped_other=3), "")

    def probe_fixture_folder(label: str) -> Path:
        return folder_for(label, {"probe-animated.bin": "probe-animated.bin",
                                  "probe-responsive.bin": "probe-responsive.bin",
                                  "probe-static.bin": "probe-static.bin"})

    def trial_behavior() -> "str | None":
        folder = probe_fixture_folder("trial-behavior")
        expected = (
            probe_scan_header(8, 3) + "bios status=found source=explicit\n" +
            probe_baseline(8) +
            probe_ok_row(1, "32K", frames=8) +
            probe_audio((6408, 0, None), [(6408, 0, None)] * 3) +
            probe_window(1, 3, "after-handoff") +
            probe_press(1, "fire", 0, None, 5, 4) +
            probe_press(1, "keypad1", 0, None, 5, 4) +
            probe_press(1, "keypad2", 0, None, 5, 4) +
            probe_ok_row(2, "32K", frames=8) +
            probe_audio((6408, 6392, 1), [(6408, 6392, 1)] * 3) +
            probe_window(1, 3, "after-handoff") +
            probe_press(2, "fire", 4, 5, 5, 4) +
            probe_press(2, "keypad1", 4, 5, 5, 4) +
            probe_press(2, "keypad2", 0, None, 5, 4) +
            probe_ok_row(3, "32K", frames=8) +
            probe_audio((6408, 0, None), [(6408, 0, None)] * 3) +
            probe_window(1, 3, "after-handoff") +
            probe_press(3, "fire", 0, None, 5, 4) +
            probe_press(3, "keypad1", 0, None, 5, 4) +
            probe_press(3, "keypad2", 0, None, 5, 4) +
            probe_summary(3, 3, 3, ok=3, nonsilent=1, responded=2, trials=9))
        return _probe_expect(scan("trial-behavior", folder,
                                  "--bios", str(fixture_dir / "bios-like-firmware.bin"),
                                  "--frames", "8", "--press-after", "3"), 0, expected, "")

    def no_input() -> "str | None":
        folder = probe_fixture_folder("no-input")
        expected = (
            probe_scan_header(8, None) + "bios status=found source=explicit\n" +
            probe_baseline(8) +
            probe_ok_row(1, "32K", frames=8) + probe_audio((6408, 0, None)) +
            probe_ok_row(2, "32K", frames=8) + probe_audio((6408, 6392, 1)) +
            probe_ok_row(3, "32K", frames=8) + probe_audio((6408, 0, None)) +
            probe_summary(3, 3, 3, ok=3, nonsilent=1, responded=0, trials=0))
        return _probe_expect(scan("no-input", folder,
                                  "--bios", str(fixture_dir / "bios-like-firmware.bin"),
                                  "--frames", "8", "--no-input"), 0, expected, "")

    def short_run() -> "str | None":
        folder = probe_fixture_folder("short-run")
        expected = (
            probe_scan_header(2, "auto") + "bios status=found source=explicit\n" +
            probe_baseline(2) +
            probe_ok_row(1, "32K", frames=2) +
            probe_audio((1602, 0, None)) +
            probe_window(1, None, "ended-before-handoff") +
            probe_ok_row(2, "32K", frames=2) +
            probe_audio((1602, 1589, 1)) +
            probe_window(1, None, "ended-before-handoff") +
            probe_ok_row(3, "32K", frames=2) +
            probe_audio((1602, 0, None)) +
            probe_window(1, None, "ended-before-handoff") +
            probe_summary(3, 3, 3, ok=3, nonsilent=1, responded=0, trials=0))
        failure = _probe_expect(scan("short-run", folder,
                                     "--bios", str(fixture_dir / "bios-like-firmware.bin"),
                                     "--frames", "2"), 0, expected, "")
        if failure:
            return failure
        # A one-field run cannot fit the default handoff window, so it reports
        # the no-press shape (a window line, no press lines, trials=0).
        single = (
            probe_scan_header(1, "auto") + "bios status=found source=explicit\n" +
            probe_baseline(1) +
            probe_ok_row(1, "32K", frames=1) + probe_audio((801, 0, None)) +
            probe_window(1, None, "ended-before-handoff") +
            probe_ok_row(2, "32K", frames=1) + probe_audio((801, 788, 1)) +
            probe_window(1, None, "ended-before-handoff") +
            probe_ok_row(3, "32K", frames=1) + probe_audio((801, 0, None)) +
            probe_window(1, None, "ended-before-handoff") +
            probe_summary(3, 3, 3, ok=3, nonsilent=1, responded=0, trials=0))
        return _probe_expect(scan("short-run", folder,
                                  "--bios", str(fixture_dir / "bios-like-firmware.bin"),
                                  "--frames", "1"), 0, single, "")

    def header_180() -> "str | None":
        folder = folder_for("header-180", {"b-bios.rom": "bios-like-firmware.bin",
                                            "c-cart.bin": "bios-like-cart.bin"})
        return _probe_expect(scan("header-180", folder, "--frames", "180"), 0,
                             probe_scan_header(180, "auto") + "bios status=found source=folder\n" +
                             probe_baseline(180) +
                             no_window_ok(2, "32K", 180, 144185) +
                             probe_summary(2, 1, 1, ok=1), "")

    def press_refusal() -> "str | None":
        folder = folder_for("press-refusal", {"b-bios.rom": "bios-like-firmware.bin",
                                               "c-cart.bin": PROBE_PRESS_REFUSAL_CART})
        return _probe_expect(scan("press-refusal", folder,
                                  "--frames", "8", "--press-after", "3"), 0,
                             probe_scan_header(8, 3) + "bios status=found source=folder\n"
                             "baseline frames=8 drawn=1 nonzero=0 first_nonzero=none\n"
                             "row ordinal=2 size=32K result=error stage=press\n" +
                             probe_summary(2, 1, 1, error=1), "")

    def bios_only_response() -> "str | None":
        # The firmware draws its own title and answers a held fire by changing
        # its own picture; the one-byte cartridge is admitted but never entered.
        folder = folder_for("bios-only-response", {
            "b-bios.rom": PROBE_BIOS_ONLY_FIRMWARE, "c-cart.bin": b"\x76"})
        return _probe_expect(scan("bios-only-response", folder,
                                  "--frames", "8", "--press-after", "3"), 0,
                             probe_scan_header(8, 3) + "bios status=found source=folder\n" +
                             probe_baseline(8) +
                             probe_ok_row(2, "1K", frames=8) +
                             probe_audio((6408, 0, None), [(6408, 0, None)] * 3) +
                             probe_window(None, 3, "ended-before-handoff") +
                             probe_press(2, "fire", 4, 5) +
                             probe_press(2, "keypad1", 0, None) +
                             probe_press(2, "keypad2", 0, None) +
                             probe_summary(2, 1, 1, ok=1, responded=0, trials=3), "")

    def refused_baseline() -> "str | None":
        # The firmware refuses the one-byte baseline but completes a valid
        # cartridge. A refused baseline has no trustworthy fingerprints, so it
        # must yield no handoff and no window under the default, and zero
        # cartridge attribution under an explicit press.
        folder = folder_for("refused-baseline", {
            "b-bios.rom": PROBE_BAD_HEADER_REFUSAL_FIRMWARE,
            "c-cart.bin": "bios-like-cart.bin"})
        failure = _probe_expect(scan("refused-baseline", folder, "--frames", "8"), 0,
                                probe_scan_header(8, "auto") + "bios status=found source=folder\n" +
                                "baseline frames=1 drawn=none nonzero=0 first_nonzero=none\n" +
                                probe_ok_row(2, "32K", frames=8) +
                                probe_audio((6408, 0, None)) +
                                probe_window(None, None, "ended-before-handoff") +
                                probe_summary(2, 1, 1, ok=1), "")
        if failure:
            return failure
        return _probe_expect(scan("refused-baseline", folder, "--frames", "8",
                                  "--press-after", "3"), 0,
                             probe_scan_header(8, 3) + "bios status=found source=folder\n" +
                             "baseline frames=1 drawn=none nonzero=0 first_nonzero=none\n" +
                             probe_ok_row(2, "32K", frames=8) +
                             probe_audio((6408, 0, None), [(6408, 0, None)] * 3) +
                             probe_window(None, 3, "ended-before-handoff") +
                             probe_press(2, "fire", 0, None) +
                             probe_press(2, "keypad1", 0, None) +
                             probe_press(2, "keypad2", 0, None) +
                             probe_summary(2, 1, 1, ok=1, trials=3), "")

    def auto_press() -> "str | None":
        # The default resolves the measured handoff=1 to press_after=3 (the
        # fourth, 0-based index 3) and runs the same three trials as an
        # explicit --press-after 3.
        folder = probe_fixture_folder("auto-press")
        expected = (
            probe_scan_header(8, "auto") + "bios status=found source=explicit\n" +
            probe_baseline(8) +
            probe_ok_row(1, "32K", frames=8) +
            probe_audio((6408, 0, None), [(6408, 0, None)] * 3) +
            probe_window(1, 3, "after-handoff") +
            probe_press(1, "fire", 0, None, 5, 4) +
            probe_press(1, "keypad1", 0, None, 5, 4) +
            probe_press(1, "keypad2", 0, None, 5, 4) +
            probe_ok_row(2, "32K", frames=8) +
            probe_audio((6408, 6392, 1), [(6408, 6392, 1)] * 3) +
            probe_window(1, 3, "after-handoff") +
            probe_press(2, "fire", 4, 5, 5, 4) +
            probe_press(2, "keypad1", 4, 5, 5, 4) +
            probe_press(2, "keypad2", 0, None, 5, 4) +
            probe_ok_row(3, "32K", frames=8) +
            probe_audio((6408, 0, None), [(6408, 0, None)] * 3) +
            probe_window(1, 3, "after-handoff") +
            probe_press(3, "fire", 0, None, 5, 4) +
            probe_press(3, "keypad1", 0, None, 5, 4) +
            probe_press(3, "keypad2", 0, None, 5, 4) +
            probe_summary(3, 3, 3, ok=3, nonsilent=1, responded=2, trials=9))
        failure = _probe_expect(scan("auto-press", folder,
                                     "--bios", str(fixture_dir / "bios-like-firmware.bin"),
                                     "--frames", "8"), 0, expected, "")
        if failure:
            return failure
        # handoff + 2 == frames is the fit boundary: the default reports no
        # press point and runs no trials.
        boundary = (
            probe_scan_header(3, "auto") + "bios status=found source=explicit\n" +
            probe_baseline(3) +
            probe_ok_row(1, "32K", frames=3) + probe_audio((2403, 0, None)) +
            probe_window(1, None, "ended-before-handoff") +
            probe_ok_row(2, "32K", frames=3) + probe_audio((2403, 2389, 1)) +
            probe_window(1, None, "ended-before-handoff") +
            probe_ok_row(3, "32K", frames=3) + probe_audio((2403, 0, None)) +
            probe_window(1, None, "ended-before-handoff") +
            probe_summary(3, 3, 3, ok=3, nonsilent=1, responded=0, trials=0))
        return _probe_expect(scan("auto-press", folder,
                                  "--bios", str(fixture_dir / "bios-like-firmware.bin"),
                                  "--frames", "3"), 0, boundary, "")

    cases = {
        "flat-sizes-row": flat_sizes_row, "hidden-files": hidden_files,
        "ok-row": ok_row, "megacart-row": megacart_row, "refused-row": refused_row, "black-row": black_row,
        "missing-bios": missing_bios, "ambiguous-bios": ambiguous_bios,
        "explicit-bios": explicit_bios, "explicit-same-file": explicit_same_file,
        "special-files": special_files, "nonexistent-folder": nonexistent_folder,
        "bad-explicit-bios": bad_explicit_bios, "entry-limit": entry_limit, "usage": usage,
        "leak-free": leak_free, "pair-refused": pair_refused,
        "pair-black-timing": pair_black_timing, "pair-ok": pair_ok,
        "trial-behavior": trial_behavior, "no-input": no_input, "short-run": short_run,
        "header-180": header_180, "press-refusal": press_refusal,
        "bios-only-response": bios_only_response, "refused-baseline": refused_baseline,
        "auto-press": auto_press,
    }
    failures = {}
    for name, case in cases.items():
        try:
            failure = case()
        except Exception as error:  # a crashed case is a failing case, never a pass
            failure = f"case raised {type(error).__name__}"
        if failure is not None:
            failures[name] = failure
    return failures, transcript


def scan_cases(probe: Path, work: Path) -> "list[str]":
    """Names of failing synthetic cases; an empty list means every case passed."""
    return sorted(probe_scan_case_details(probe, work)[0])


class ProbeScanControls(unittest.TestCase):
    """The folder scan, driven through the real compiled probe on synthetic folders only."""

    TRACER_STDOUT = (
        probe_scan_header(900, "auto") +
        "bios status=found source=folder\n" +
        probe_baseline(900) +
        probe_ok_row(2, "32K", frames=900) +
        probe_audio((720928, 0, None)) +
        probe_window(None, None, "ended-before-handoff") +
        probe_summary(2, 1, 1, ok=1))

    @classmethod
    def setUpClass(cls) -> None:
        global PROBE_FIXTURE_DIR
        cls.work = Path(tempfile.mkdtemp(prefix="colecoloco-probe-scan-"))
        cls.addClassCleanup(shutil.rmtree, cls.work, True)
        generated = subprocess.run(
            [sys.executable, "-B", str(ROOT / "fixtures" / "emit.py"),
             "--out-dir", str(cls.work / "fixtures"), "--include", str(cls.work / "shim.inc")],
            capture_output=True, text=True, timeout=120, check=False)
        if generated.returncode != 0:
            raise AssertionError("fixture generation failed:\n" + generated.stdout + generated.stderr)
        PROBE_FIXTURE_DIR = cls.work / "fixtures"
        # Stage the three probe fixtures in probe-scan/ so the pair-ok case's
        # --contract run exercises the same captured scan checks as CTest.
        scan_dir = PROBE_FIXTURE_DIR / "probe-scan"
        scan_dir.mkdir()
        for name in ("probe-animated.bin", "probe-responsive.bin", "probe-static.bin"):
            shutil.copy2(PROBE_FIXTURE_DIR / name, scan_dir / name)
        cls.probe = cls.work / "probe"
        status, log = compile_probe(ROOT / "tools" / "colecoloco_probe.c", cls.probe)
        if status != 0 or "warning:" in log:
            raise AssertionError("probe build failed or warned:\n" + log)
        cls.failures, cls.transcript = probe_scan_case_details(cls.probe, cls.work / "cases")

    def test_scan_reports_each_synthetic_case(self) -> None:
        folder = self.work / "tracer"
        folder.mkdir()
        shutil.copy2(self.work / "fixtures" / "bios-like-firmware.bin", folder / "b-bios.rom")
        shutil.copy2(self.work / "fixtures" / "bios-like-cart.bin", folder / "c-cart.bin")
        code, out, err = run_probe_scan(self.probe, folder)
        self.assertEqual((code, out, err), (0, self.TRACER_STDOUT, ""))
        self.assertEqual(self.failures, {})

    def test_scan_output_is_paste_safe(self) -> None:
        self.assertNotIn("leak-free", self.failures, self.failures.get("leak-free"))
        scanned = [(case, out) for case, out, _err in self.transcript if case != "usage"]
        self.assertTrue(scanned)
        for case, out in scanned:
            for line in out.splitlines():
                self.assertTrue(any(rule.fullmatch(line) for rule in PROBE_LINE_GRAMMAR),
                                f"{case}: line outside the closed grammar: {line!r}")
        for case, out, err in self.transcript:
            self.assertNotIn(PROBE_LEAK_TOKEN, out + err, case)

    PROBE_MUTATIONS = (
        ("probe_revision_misattributed", "(unsigned int)CV_BEHAVIOR_REVISION);",
         "(unsigned int)CV_BEHAVIOR_REVISION + 1u);", ["ambiguous-bios", "auto-press", "bios-only-response", "black-row", "explicit-bios", "explicit-same-file", "flat-sizes-row", "header-180", "hidden-files", "leak-free",
          "megacart-row", "missing-bios", "no-input", "ok-row", "pair-ok", "press-refusal",
          "refused-baseline", "refused-row", "short-run", "special-files", "trial-behavior"]),
        ("flat_listed_sizes_only", "(size >= 1u && size <= (size_t)CV_CARTRIDGE_SIZE_BYTES)",
         "(size == 8192u || size == 32768u)", ["bios-only-response", "flat-sizes-row"]),
        ("hidden_files_run", "if (entry->name[0] == '.' ||", "if (entry->name[0] == '/' ||",
         ["hidden-files", "leak-free"]),
        ("drawn_pixel_old_nonzero_test", "return index > 1u;", "return index != 0u;",
         ["black-row", "pair-black-timing"]),
        ("refusal_gate_never_fires", "if (info.supported == 0) {", "if (info.supported == 2) {",
         # pair-ok also runs --contract, which exercises the same shared gate
         ["pair-ok", "pair-refused", "refused-baseline", "refused-row"]),
        ("missing_bios_exits_zero", "EXIT_BIOS_UNAVAILABLE = 3", "EXIT_BIOS_UNAVAILABLE = 0",
         ["ambiguous-bios", "missing-bios"]),
        ("megacart_sent_to_flat_loader", "status = megacart_cartridge_size(cart_size)",
         "status = (cart_size == 0u)", ["megacart-row"]),
        ("links_followed", "#define SCAN_STAT_FLAGS AT_SYMLINK_NOFOLLOW",
         "#define SCAN_STAT_FLAGS 0", ["special-files"]),
        ("folder_argument_printed", 'fprintf(stderr, "probe: cannot open the folder\\n");',
         'fprintf(stderr, "probe: cannot open the folder %s\\n", folder);',
         ["leak-free", "nonexistent-folder"]),
        ("press_never_applied", "field == options->press_after", "field == frames",
         ["auto-press", "bios-only-response", "pair-ok", "press-refusal", "trial-behavior"]),
        ("compare_wrong_field", "hash != options->control_hashes[field]",
         "hash != options->control_hashes[0]",
         ["auto-press", "bios-only-response", "leak-free", "pair-ok", "refused-baseline",
          "trial-behavior"]),
        ("count_capacity_not_samples", "audio->total += info.sample_count;",
         "audio->total += (uint64_t)CV_AUDIO_MAX_SAMPLES_PER_ADVANCE;",
         ["auto-press", "bios-only-response", "black-row", "explicit-bios", "explicit-same-file", "flat-sizes-row", "header-180",
          "hidden-files", "leak-free", "megacart-row", "no-input", "ok-row", "pair-ok",
          "refused-baseline", "short-run", "special-files", "trial-behavior"]),
        ("responded_from_audio",
         "if (trial->changed > 0 && trial->cart_changed > 0)\n"
         "                        ++counts.responded;",
         "if (trial->audio.nonzero > 0) ++counts.responded;",
         ["auto-press", "pair-ok", "trial-behavior"]),
        ("baseline_line_omitted",
         "print_scan_baseline(&baseline_result, &baseline_probe_audio);",
         "if (0) print_scan_baseline(&baseline_result, &baseline_probe_audio);",
         ["auto-press", "bios-only-response", "black-row", "explicit-bios", "explicit-same-file",
          "flat-sizes-row", "header-180", "hidden-files", "leak-free", "megacart-row",
          "no-input", "ok-row", "pair-ok", "press-refusal", "refused-baseline", "refused-row",
          "short-run", "special-files", "trial-behavior"]),
        ("baseline_counts_wrong",
         'printf(" nonzero=%llu first_nonzero=", (unsigned long long)audio->nonzero);',
         'printf(" nonzero=%llu first_nonzero=", (unsigned long long)audio->nonzero + 1u);',
         ["auto-press", "bios-only-response", "black-row", "explicit-bios", "explicit-same-file",
          "flat-sizes-row", "header-180", "hidden-files", "leak-free", "megacart-row",
          "no-input", "ok-row", "pair-ok", "press-refusal", "refused-baseline", "refused-row",
          "short-run", "special-files", "trial-behavior"]),
        ("responded_from_changed_only",
         "if (trial->changed > 0 && trial->cart_changed > 0)\n"
         "                        ++counts.responded;",
         "if (trial->changed > 0) ++counts.responded;",
         ["bios-only-response"]),
        ("cartridge_counter_ordinal", "row.ordinal = (unsigned)index + 1u;",
         "row.ordinal = counts.run;",
         ["bios-only-response", "black-row", "explicit-same-file", "flat-sizes-row", "header-180", "hidden-files",
          "leak-free", "megacart-row", "ok-row", "press-refusal", "refused-baseline", "refused-row",
          "special-files"]),
        ("press_after_equal_allowed", "if (have_press_after && press_after >= frames) {",
         "if (have_press_after && press_after > frames) {", ["usage"]),
        ("run_per_machine_run", "        ++counts.run;",
         "        counts.run += (unsigned)(PROBE_TRIAL_COUNT + 1);",
         ["auto-press", "bios-only-response", "black-row", "explicit-bios", "explicit-same-file", "flat-sizes-row", "header-180",
          "hidden-files", "leak-free", "megacart-row", "no-input", "ok-row", "pair-ok",
          "press-refusal", "refused-baseline", "refused-row", "short-run", "special-files",
          "trial-behavior"]),
        ("press_line_ungrammatical",
         'printf("press ordinal=%u input=%s changed=%u first_changed=", ordinal, input, changed);',
         'printf("press ordinal=%u input=%s changed=%u first-changed=", ordinal, input, changed);',
         ["auto-press", "bios-only-response", "leak-free", "pair-ok", "refused-baseline",
          "trial-behavior"]),
        ("refused_baseline_trusted", "!baseline_result.refused", "1",
         ["refused-baseline"]),
    )

    def test_scan_mutations_fail_their_own_case(self) -> None:
        tracked = {name: (ROOT / name).read_bytes()
                   for name in ("tools/colecoloco_probe.c", "tests/test_runner.py")}
        original = tracked["tools/colecoloco_probe.c"].decode("utf-8")
        with tempfile.TemporaryDirectory(prefix="colecoloco-probe-mutation-") as temp_name:
            temp = Path(temp_name)
            self.assertEqual(scan_cases(self.probe, temp / "positive"), [],
                             "the unmutated probe must pass every case first")
            for label, old, new, expected in self.PROBE_MUTATIONS:
                with self.subTest(label):
                    self.assertEqual(original.count(old), 1,
                                     f"mutation must name exactly one site: {old!r}")
                    source = temp / f"{label}.c"
                    source.write_text(original.replace(old, new), encoding="utf-8")
                    mutated = temp / label
                    status, log = compile_probe(source, mutated)
                    self.assertEqual(status, 0, "mutated build failed:\n" + log)
                    self.assertEqual(scan_cases(mutated, temp / f"work-{label}"), expected)
            # Name the ungrammatical reason directly: the mutated press line must
            # fall outside the closed grammar, not merely mismatch the exact text.
            grammar_folder = temp / "grammar"
            grammar_folder.mkdir()
            shutil.copy2(PROBE_FIXTURE_DIR / "bios-like-firmware.bin",
                         grammar_folder / "b-bios.rom")
            shutil.copy2(PROBE_FIXTURE_DIR / "bios-like-cart.bin",
                         grammar_folder / "c-cart.bin")
            code, out, err = run_probe_scan(temp / "press_line_ungrammatical",
                                            grammar_folder, "--frames", "60",
                                            "--press-after", "30")
            self.assertEqual((code, err), (0, ""),
                             f"ungrammatical probe scan gave {(code, err)!r}")
            offending = [line for line in out.splitlines()
                         if "first-changed=" in line
                         and not any(rule.fullmatch(line) for rule in PROBE_LINE_GRAMMAR)]
            self.assertTrue(offending,
                            "the ungrammatical press line stayed inside the closed grammar")
        for name, data in tracked.items():
            self.assertEqual((ROOT / name).read_bytes(), data, f"{name} changed")

    def test_scan_refuses_links_special_files_and_bounds(self) -> None:
        for case in ("special-files", "entry-limit", "nonexistent-folder",
                     "bad-explicit-bios", "usage"):
            self.assertNotIn(case, self.failures, f"{case}: {self.failures.get(case)}")

    def test_existing_pair_mode_still_works(self) -> None:
        for case in ("pair-refused", "pair-black-timing", "pair-ok"):
            self.assertNotIn(case, self.failures, f"{case}: {self.failures.get(case)}")


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--unit", action="store_true", help="run focused runner and inventory controls")
    parser.add_argument("--game-contract-probe", action="store_true",
                        help=argparse.SUPPRESS)
    parser.add_argument("--child-failure", action="store_true", help=argparse.SUPPRESS)
    parser.add_argument("--consumer-controls", action="store_true", help=argparse.SUPPRESS)
    parser.add_argument("--install-prefix", type=Path)
    parser.add_argument("--fixture", type=Path)
    parser.add_argument("--video-fixture", type=Path)
    parser.add_argument("--input-fixture", type=Path)
    parser.add_argument("--av-fixture", type=Path)
    parser.add_argument("--consumer-source", type=Path)
    parser.add_argument("--work-dir", type=Path)
    args = parser.parse_args()

    if args.game_contract_probe:
        return run_game_contract_probe()

    if args.child_failure:
        print("injected child exited before emitting evidence", file=sys.stderr)
        return 37
    if args.consumer_controls:
        try:
            return run_consumer_controls(args)
        except check.CheckFailure as error:
            print(f"runner fault control failed: {error}", file=sys.stderr)
            return 1

    suite = unittest.defaultTestLoader.loadTestsFromModule(sys.modules[__name__])
    tests = []

    def collect(test_suite: unittest.TestSuite | unittest.TestCase) -> None:
        if isinstance(test_suite, unittest.TestSuite):
            for child in test_suite:
                collect(child)
        else:
            test_name = test_suite.id().split(".")[-2:]
            tests.append(tuple(test_name))

    collect(suite)
    if sorted(tests) != sorted(EXPECTED_UNIT_TESTS):
        print("runner control test inventory does not match its fixed expected set", file=sys.stderr)
        return 1
    result = unittest.TextTestRunner(verbosity=2).run(suite)
    if not result.wasSuccessful() or result.skipped:
        return 1
    print("EVIDENCE control.runner_failure:passed")
    print("EVIDENCE control.inventory:passed")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
