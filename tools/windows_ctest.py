#!/usr/bin/env python3
"""Validate and run the Windows CTest selection contract.

The selection is a checked-in JSON file naming the native contracts the Windows
job must run and the POSIX-only contracts it must exclude by name. This tool
discovers the contracts CTest registered, refuses a selection that is empty,
malformed, overlapping, below its declared floor, or different from the
discovered set, runs the selected contracts, proves the visible skip from the
JUnit report, records the CTest wall time, and gates the Windows claims in the
verification document.

Usage:
    python3 tools/windows_ctest.py --self-test
    python3 tools/windows_ctest.py --check-doc
    python3 tools/windows_ctest.py --selection tests/windows-ctest-selection.json --build-dir build-tests
    python3 tools/windows_ctest.py --build-dir build-tests --budget-seconds 600 --junit build-tests/windows-ctest.xml
"""

from __future__ import annotations

import argparse
from collections.abc import Callable
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import time
import xml.etree.ElementTree as ET

ROOT = Path(__file__).resolve().parents[1]
DEFAULT_SELECTION = ROOT / "tests/windows-ctest-selection.json"
DOC_PATH = ROOT / "docs/verification.md"
MAX_BYTES = 1024 * 1024
SKIPPED_NAME = "bios.small_stack"

# The load-bearing sentences the Windows section must state.
DOC_PHRASES = (
    "sixteen native CTest contracts",
    "`harness.contract` and `installed.tracer` are excluded by name",
    "`bios.small_stack` is reported as skipped, not passed",
    "600-second budget",
    "remain Linux- and macOS-only",
)

# The claims the Windows section must no longer make.
SUPERSEDED_CLAIMS = (
    "It runs no native core tests",
    "on Windows, where CTest has not been run",
)

# A synthetic document that states every required phrase and no superseded claim.
DOC_BASELINE = (
    "The job runs the sixteen native CTest contracts.\n"
    "`harness.contract` and `installed.tracer` are excluded by name.\n"
    "`bios.small_stack` is reported as skipped, not passed.\n"
    "The job fails above a 600-second budget.\n"
    "The canonical runner and the sanitizer lanes remain Linux- and macOS-only.\n"
)


class SelectionFailure(RuntimeError):
    pass


def _read_bounded(path: Path, limit: int = MAX_BYTES) -> bytes:
    size = path.stat().st_size
    if size > limit:
        raise SelectionFailure(f"{path} exceeds its {limit}-byte bound")
    data = path.read_bytes()
    if len(data) != size:
        raise SelectionFailure(f"{path} changed while it was read")
    return data


def _names(value: object, key: str) -> list[str]:
    if not isinstance(value, list) or not value:
        raise SelectionFailure(f"invalid selection: {key} must be a non-empty list of names")
    for name in value:
        if not isinstance(name, str) or not name:
            raise SelectionFailure(f"invalid selection: {key} must be a non-empty list of names")
    return list(value)


def _no_duplicates(names: list[str]) -> None:
    seen: set[str] = set()
    for name in names:
        if name in seen:
            raise SelectionFailure(f"duplicate name: {name}")
        seen.add(name)


def load_selection(path: Path) -> dict:
    try:
        raw = _read_bounded(path)
    except OSError as error:
        raise SelectionFailure(f"selection file unreadable: {error}") from error
    try:
        value = json.loads(raw.decode("utf-8"))
    except (UnicodeDecodeError, json.JSONDecodeError) as error:
        raise SelectionFailure(f"selection file unreadable: {error}") from error
    if not isinstance(value, dict):
        raise SelectionFailure("invalid selection: top level must be an object")
    if value.get("schema") != 1:
        raise SelectionFailure(f"invalid selection: unsupported schema {value.get('schema')}")
    minimum = value.get("minimum_selected")
    if not isinstance(minimum, int) or isinstance(minimum, bool) or minimum < 1:
        raise SelectionFailure(
            f"invalid selection: minimum_selected must be a positive integer, not {minimum!r}")
    required = _names(value.get("required"), "required")
    excluded = _names(value.get("excluded"), "excluded")
    _no_duplicates(required)
    _no_duplicates(excluded)
    overlap = sorted(set(required) & set(excluded))
    if overlap:
        raise SelectionFailure(f"name both required and excluded: {overlap[0]}")
    reasons = value.get("excluded_reasons")
    if not isinstance(reasons, dict) or set(reasons) != set(excluded):
        raise SelectionFailure("excluded_reasons keys differ from excluded")
    for reason in reasons.values():
        if not isinstance(reason, str) or not reason:
            raise SelectionFailure(
                "invalid selection: excluded_reasons values must be non-empty strings")
    return {"schema": 1, "minimum_selected": minimum, "required": required,
            "excluded": excluded, "excluded_reasons": reasons}


def validate_selection(required: list[str], excluded: list[str],
                       discovered: list[str], minimum: int) -> list[str]:
    if not required:
        raise SelectionFailure("empty selection")
    if not discovered:
        raise SelectionFailure("empty CTest inventory")
    both = sorted(set(required) & set(excluded))
    if both:
        raise SelectionFailure(f"name both required and excluded: {both[0]}")
    for name in excluded:
        if name not in discovered:
            raise SelectionFailure(f"excluded name missing: {name}")
    for name in required:
        if name not in discovered:
            raise SelectionFailure(f"required name missing: {name}")
    excluded_names = set(excluded)
    selected = [name for name in discovered if name not in excluded_names]
    if len(selected) < minimum:
        raise SelectionFailure(f"selection below floor: {len(selected)} < {minimum}")
    if set(selected) != set(required):
        missing = sorted(set(required) - set(selected))
        unexpected = sorted(set(selected) - set(required))
        raise SelectionFailure(
            f"selection differs from required: missing {missing}, unexpected {unexpected}")
    return selected


def inventory_names(payload: object) -> list[str]:
    try:
        return [entry["name"] for entry in payload["tests"]]
    except (KeyError, TypeError) as error:
        raise SelectionFailure(
            f"CTest did not return a usable test inventory: {error}") from error


def discover(build_dir: Path) -> list[str]:
    result = subprocess.run(
        ["ctest", "--test-dir", str(build_dir), "--show-only=json-v1"],
        capture_output=True, text=True, check=False)
    if result.returncode != 0:
        detail = (result.stderr or result.stdout).strip()
        raise SelectionFailure(f"CTest did not return a usable test inventory: {detail}")
    try:
        payload = json.loads(result.stdout)
    except json.JSONDecodeError as error:
        raise SelectionFailure(
            f"CTest did not return a usable test inventory: {error}") from error
    return inventory_names(payload)


def excluded_regex(excluded: list[str]) -> str:
    return "|".join(re.escape(name) for name in excluded)


def run_selected(build_dir: Path, excluded: list[str],
                 junit_path: Path) -> subprocess.CompletedProcess[str]:
    command = ["ctest", "--test-dir", str(build_dir), "--output-on-failure",
               "-j", "4", "-E", excluded_regex(excluded),
               "--output-junit", str(junit_path), "--no-tests=error"]
    return subprocess.run(command, capture_output=True, text=True, check=False)


def check_junit(path: Path, required: list[str]) -> None:
    try:
        raw = _read_bounded(path)
    except OSError as error:
        raise SelectionFailure(f"CTest did not return a usable test report: {error}") from error
    try:
        report = ET.fromstring(raw)
    except ET.ParseError as error:
        raise SelectionFailure(f"CTest did not return a usable test report: {error}") from error
    cases = {}
    for case in report.findall(".//testcase"):
        name = case.get("name")
        if name is None:
            raise SelectionFailure("CTest did not return a usable test report: a case has no name")
        cases[name] = case
    if set(cases) != set(required):
        missing = sorted(set(required) - set(cases))
        unexpected = sorted(set(cases) - set(required))
        raise SelectionFailure(
            f"CTest report differs from required: missing {missing}, unexpected {unexpected}")
    small = cases.get(SKIPPED_NAME)
    if small is None or small.find("skipped") is None:
        raise SelectionFailure(f"{SKIPPED_NAME} was not skipped")
    if small.get("status") != "notrun":
        raise SelectionFailure(
            f"{SKIPPED_NAME} was not reported as not run: status {small.get('status')!r}")
    for name, case in cases.items():
        if name == SKIPPED_NAME:
            continue
        if case.find("skipped") is not None:
            raise SelectionFailure(f"unexpected skipped case: {name}")
        if case.find("failure") is not None or case.find("error") is not None:
            raise SelectionFailure(f"selected case failed: {name}")
        if case.get("status") != "run":
            raise SelectionFailure(
                f"selected case did not run: {name} (status {case.get('status')!r})")


def check_ctest_result(returncode: int, output: str) -> None:
    if returncode == 0:
        return
    details = output.strip()
    message = f"ctest exited {returncode}"
    if details:
        message = f"{message}\n{details}"
    raise SelectionFailure(message)


def check_budget(elapsed: float, budget: float) -> None:
    if elapsed > budget:
        raise SelectionFailure(f"windows CTest exceeded {budget:g} s budget: {elapsed:.1f}")


def check_doc_text(text: str) -> None:
    normalized = " ".join(text.split())
    for phrase in DOC_PHRASES:
        if phrase not in normalized:
            raise SelectionFailure(f"verification doc omits: {phrase}")
    for claim in SUPERSEDED_CLAIMS:
        if claim in normalized:
            raise SelectionFailure(f"verification doc still carries a superseded claim: {claim}")


def check_doc(path: Path) -> None:
    try:
        text = _read_bounded(path).decode("utf-8")
    except (OSError, UnicodeDecodeError) as error:
        raise SelectionFailure(f"verification doc unreadable: {error}") from error
    check_doc_text(text)


def _expect(name: str, action: Callable[[], None], expected: str,
            prefix: bool = False) -> bool:
    try:
        action()
    except SelectionFailure as error:
        message = str(error)
        matched = message.startswith(expected) if prefix else message == expected
        if matched:
            print(f"CONTROL {name}: failed as required ({message})")
            return True
        print(f"CONTROL {name}: WRONG, unexpected reason ({message})")
        return False
    print(f"CONTROL {name}: WRONG, no failure")
    return False


def _synthetic_report(required: list[str], skipped: tuple[str, ...] = (SKIPPED_NAME,),
                      failed: tuple[str, ...] = (),
                      disabled: tuple[str, ...] = (),
                      skipped_status: str = "notrun") -> str:
    cases = []
    for name in required:
        status = "run"
        if name in failed:
            children = '<failure message="failed"/>'
            status = "fail"
        elif name in disabled:
            children = ""
            status = "disabled"
        elif name in skipped:
            children = '<skipped message="SKIP_RETURN_CODE=77"/>'
            status = skipped_status
        else:
            children = ""
        cases.append(f'<testcase name="{name}" classname="{name}" time="0.001" '
                     f'status="{status}">{children}</testcase>')
    return ('<?xml version="1.0"?><testsuites><testsuite name="ctest" tests="'
            f'{len(required)}">' + "".join(cases) + "</testsuite></testsuites>")


def self_test(selection_path: Path) -> int:
    try:
        return _self_test(selection_path)
    except SelectionFailure as error:
        print(f"SELF_TEST failed: {error}")
        return 1


def _self_test(selection_path: Path) -> int:
    failed = False
    before = selection_path.read_bytes() if selection_path.is_file() else b""
    selection = load_selection(selection_path)
    required = selection["required"]
    excluded = selection["excluded"]
    minimum = selection["minimum_selected"]
    discovered = required + excluded

    selected = validate_selection(required, excluded, discovered, minimum)
    if set(selected) == set(required) and len(selected) == len(required):
        print("CONTROL baseline: succeeded as required")
    else:
        print("CONTROL baseline: WRONG, the clean selection did not validate")
        failed = True

    dropped = [name for name in required if name != "api.contract"]

    failed |= not _expect(
        "drop-required",
        lambda: validate_selection(dropped, excluded, discovered, minimum),
        "selection differs from required: missing [], unexpected ['api.contract']")

    failed |= not _expect(
        "add-unknown",
        lambda: validate_selection(required + ["unknown.contract"], excluded, discovered, minimum),
        "required name missing: unknown.contract")

    failed |= not _expect(
        "empty-selection",
        lambda: validate_selection([], excluded, discovered, minimum),
        "empty selection")

    failed |= not _expect(
        "below-floor",
        lambda: validate_selection(dropped, excluded, dropped + excluded, minimum),
        f"selection below floor: {len(dropped)} < {minimum}")

    failed |= not _expect(
        "rename-excluded",
        lambda: validate_selection(
            required, excluded,
            required + [excluded[0] + ".renamed", excluded[1]], minimum),
        f"excluded name missing: {excluded[0]}")

    failed |= not _expect(
        "overlap",
        lambda: validate_selection(required + [excluded[0]], excluded, discovered, minimum),
        f"name both required and excluded: {excluded[0]}")

    failed |= not _expect(
        "empty-inventory",
        lambda: validate_selection(required, excluded, [], minimum),
        "empty CTest inventory")

    actual_regex = excluded_regex(excluded)
    if actual_regex == r"harness\.contract|installed\.tracer":
        print("CONTROL escape: succeeded as required")
    else:
        print(f"CONTROL escape: WRONG, got {actual_regex}")
        failed = True

    with tempfile.TemporaryDirectory() as temporary:
        work = Path(temporary)

        def written(name: str, text: str) -> Path:
            path = work / name
            path.write_text(text, encoding="utf-8")
            return path

        clean_report = written("clean.xml", _synthetic_report(required))
        try:
            check_junit(clean_report, required)
            print("CONTROL junit-baseline: succeeded as required")
        except SelectionFailure as error:
            print(f"CONTROL junit-baseline: WRONG ({error})")
            failed = True

        failed |= not _expect(
            "junit-case-set",
            lambda: check_junit(written("case-set.xml", _synthetic_report(dropped)), required),
            "CTest report differs from required: missing ['api.contract'], unexpected []")

        failed |= not _expect(
            "skip-absent",
            lambda: check_junit(
                written("skip-absent.xml", _synthetic_report(required, skipped=())), required),
            f"{SKIPPED_NAME} was not skipped")

        failed |= not _expect(
            "skip-other",
            lambda: check_junit(
                written("skip-other.xml",
                        _synthetic_report(required, skipped=(SKIPPED_NAME, "api.contract"))),
                required),
            "unexpected skipped case: api.contract")

        failed |= not _expect(
            "skip-status",
            lambda: check_junit(
                written("skip-status.xml", _synthetic_report(required, skipped_status="run")),
                required),
            f"{SKIPPED_NAME} was not reported as not run: status 'run'")

        failed |= not _expect(
            "failed-case",
            lambda: check_junit(
                written("failed-case.xml", _synthetic_report(required, failed=("api.contract",))),
                required),
            "selected case failed: api.contract")

        failed |= not _expect(
            "disabled-case",
            lambda: check_junit(
                written("disabled-case.xml",
                        _synthetic_report(required, disabled=("api.contract",))),
                required),
            "selected case did not run: api.contract (status 'disabled')")

        failed |= not _expect(
            "junit-unreadable",
            lambda: check_junit(written("not-xml.xml", "not a report\n"), required),
            "CTest did not return a usable test report", prefix=True)

        def selection_document(name: str, **changes: object) -> Path:
            value = {"schema": 1, "minimum_selected": minimum,
                     "required": list(required), "excluded": list(excluded),
                     "excluded_reasons": dict(selection["excluded_reasons"])}
            value.update(changes)
            return written(name, json.dumps(value, indent=2) + "\n")

        failed |= not _expect(
            "selection-unreadable",
            lambda: load_selection(written("not-json.json", "not a selection\n")),
            "selection file unreadable", prefix=True)

        failed |= not _expect(
            "schema-invalid",
            lambda: load_selection(selection_document("schema.json", schema=2)),
            "invalid selection: unsupported schema 2")

        failed |= not _expect(
            "duplicate-name",
            lambda: load_selection(selection_document(
                "duplicate.json", required=list(required) + ["api.contract"])),
            "duplicate name: api.contract")

        reasons = dict(selection["excluded_reasons"])
        reasons.pop(excluded[0])
        failed |= not _expect(
            "reasons-mismatch",
            lambda: load_selection(selection_document("reasons.json", excluded_reasons=reasons)),
            "excluded_reasons keys differ from excluded")

        def ctest_exit_control() -> None:
            check_junit(clean_report, required)
            check_ctest_result(7, "")

        failed |= not _expect("ctest-exit", ctest_exit_control, "ctest exited 7")

    failed |= not _expect(
        "inventory-unreadable",
        lambda: inventory_names({"version": 1}),
        "CTest did not return a usable test inventory", prefix=True)

    failed |= not _expect(
        "budget",
        lambda: check_budget(601.0, 600),
        "windows CTest exceeded 600 s budget: 601.0")

    try:
        check_doc_text(DOC_BASELINE)
        print("CONTROL doc-baseline: succeeded as required")
    except SelectionFailure as error:
        print(f"CONTROL doc-baseline: WRONG ({error})")
        failed = True

    failed |= not _expect(
        "doc-phrase",
        lambda: check_doc_text(DOC_BASELINE.replace("600-second budget", "budget")),
        "verification doc omits: 600-second budget")

    failed |= not _expect(
        "doc-superseded",
        lambda: check_doc_text(DOC_BASELINE + SUPERSEDED_CLAIMS[0]),
        f"verification doc still carries a superseded claim: {SUPERSEDED_CLAIMS[0]}")

    after = selection_path.read_bytes() if selection_path.is_file() else b""
    if after == before:
        print("CONTROL selection-unchanged: succeeded as required")
    else:
        print("CONTROL selection-unchanged: WRONG, the selection file changed")
        failed = True

    print("SELF_TEST failed" if failed else "SELF_TEST passed")
    return 1 if failed else 0


def run(args: argparse.Namespace) -> int:
    if args.build_dir is None:
        raise SelectionFailure("a build directory is required: --build-dir")
    selection = load_selection(args.selection)
    discovered = discover(args.build_dir)
    validate_selection(selection["required"], selection["excluded"],
                       discovered, selection["minimum_selected"])
    junit_path = (args.junit or args.build_dir / "windows-ctest.xml").resolve()
    started = time.perf_counter()
    result = run_selected(args.build_dir, selection["excluded"], junit_path)
    elapsed = time.perf_counter() - started
    line = f"windows_ctest_seconds={elapsed:.1f}"
    print(line, flush=True)
    summary = os.environ.get("GITHUB_STEP_SUMMARY")
    if summary:
        with Path(summary).open("a", encoding="utf-8") as out:
            out.write(f"{line}\n")
    check_junit(junit_path, selection["required"])
    check_ctest_result(result.returncode, result.stdout + result.stderr)
    check_budget(elapsed, args.budget_seconds)
    return 0


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--self-test", action="store_true",
                        help="run the must-fail selection controls without CTest")
    parser.add_argument("--check-doc", action="store_true",
                        help="require the Windows claims in the verification document")
    parser.add_argument("--selection", type=Path, default=DEFAULT_SELECTION,
                        help="the checked-in selection file")
    parser.add_argument("--build-dir", type=Path,
                        help="the configured CMake build directory with the native tests")
    parser.add_argument("--budget-seconds", type=float, default=600,
                        help="the CTest wall-time budget")
    parser.add_argument("--junit", type=Path,
                        help="the JUnit report path; defaults to the build directory")
    args = parser.parse_args(argv)
    try:
        if args.self_test:
            return self_test(args.selection)
        if args.check_doc:
            check_doc(DOC_PATH)
            return 0
        return run(args)
    except SelectionFailure as error:
        print(f"windows ctest failed: {error}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
