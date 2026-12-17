#!/usr/bin/env python3
"""Run the opt-in native compatibility checks on original fixtures."""

import argparse
from dataclasses import dataclass, replace
import hashlib
import io
import json
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
FIELD_TICKS = 59_736
FIELD_COUNT = 10
CHECKPOINT_FIELD = 8
CLOCK_HZ = 3_579_545
SAMPLE_RATE = 48_000
WIDTH, HEIGHT = 256, 192
PIXELS = WIDTH * HEIGHT
FIXTURES = {
    "firmware.bin": (8192, "efd161ed96b5fe1a789452a447d5ccb6b994da098dde414e82a397ddc538a9c3"),
    "gem-grid.bin": (32768, "c926aaac8c3b75651e9352c3817457115bc786a0b6cf15387289393a53f05a47"),
}
ALT_FIRMWARE = ("firmware-alt.bin", 8192,
                "983c07f0f570d2dc40c7268d0b4d5029b8490fa54058d92cad9d472c63eb37de")
METADATA = (
    "supported", "mode", "refusal", "status_field", "status_tick",
    "width", "height", "row_bytes", "pixel_bytes", "video_format", "field", "field_tick",
    "sample_rate", "sample_format", "sample_count", "reserved",
    "first_sample", "begin_tick", "end_tick",
)
WORKLOAD = {
    "name": "gem-grid-start",
    "profile": "base-ntsc",
    "boot": "normal-original-firmware",
    "field_ticks": FIELD_TICKS,
    "fields": FIELD_COUNT,
    "port1": [[0, "neutral"], [238944, "left-fire"], [477888, "neutral"]],
    "port2": "neutral",
    "fixtures": {name: {"size": size, "sha256": digest}
                 for name, (size, digest) in FIXTURES.items()},
}


class InvalidRun(Exception):
    pass


@dataclass(frozen=True)
class Preview:
    tag: str
    commit: str
    version: str
    revision: int


PREVIEWS = (
    Preview("v0.5.0-preview.1", "18416628408a332b1defaa4b44288ed8d643f166", "0.5.0", 2),
    Preview("v0.6.0-preview.1", "4b836b4029601d013a03caefb1a65b8e88407781", "0.6.0", 3),
)


@dataclass(frozen=True)
class Field:
    metadata: tuple[int, ...]
    pixels: bytes
    pcm: bytes


def run(*args, timeout=180, stdout=subprocess.PIPE):
    result = subprocess.run(args, stdout=stdout, stderr=subprocess.PIPE,
                            timeout=timeout, check=False)
    if result.returncode:
        detail = result.stderr or result.stdout or b""
        raise InvalidRun(f"{Path(args[0]).name} failed: {detail.decode(errors='replace').strip()}")
    return result.stdout


def pinned_source(repo, preview, work):
    git = ("git", "--no-replace-objects", "-C", repo)
    try:
        commit = run(*git, "rev-parse", "--verify",
                     f"refs/tags/{preview.tag}^{{commit}}").decode().strip()
    except InvalidRun as error:
        raise InvalidRun(f"cannot resolve required tag {preview.tag}: {error}") from error
    if commit != preview.commit:
        raise InvalidRun(f"{preview.tag} resolves to {commit}, expected {preview.commit}")
    source = work / "source"
    source.mkdir()
    archive = work / "source.tar"
    # Export the pinned tree so local edits and untracked files cannot affect the build.
    with archive.open("wb") as output:
        run(*git, "archive", "--format=tar", commit, stdout=output)
    run("tar", "-xf", archive, "-C", source)
    return source


def stage_consumer(work):
    consumer = work / "consumer-source"
    consumer.mkdir()
    for name in ("CMakeLists.txt", "replay.c"):
        shutil.copyfile(ROOT / "tools/compatibility" / name, consumer / name)
    return consumer


def build_consumer(source, work, consumer_source):
    build, install, consumer = (work / name for name in ("build", "install", "consumer"))
    run("cmake", "-S", source, "-B", build, "-DCMAKE_BUILD_TYPE=Release",
        "-DBUILD_TESTING=OFF", "-DCOLECOLOCO_BUILD_DIAGNOSTICS=OFF",
        "-DCMAKE_INSTALL_LIBDIR=lib", f"-DCMAKE_INSTALL_PREFIX={install}")
    run("cmake", "--build", build, "--config", "Release")
    run("cmake", "--install", build, "--config", "Release")
    run("cmake", "-S", consumer_source, "-B", consumer,
        "-DCMAKE_BUILD_TYPE=Release", f"-DCOLECO_INSTALL={install}")
    run("cmake", "--build", consumer, "--config", "Release")
    binary = consumer / "bin/Release" / ("colecoloco_replay.exe" if os.name == "nt"
                                          else "colecoloco_replay")
    archives = [path for path in (install / "lib").iterdir()
                if path.name in ("libcolecoloco.a", "colecoloco.lib")]
    if len(archives) != 1:
        raise InvalidRun("expected exactly one installed core archive")
    return binary, hashlib.sha256(archives[0].read_bytes()).hexdigest()


def admitted_fixture(directory, name, size, digest):
    path = directory / name
    with path.open("rb") as stream:
        data = stream.read(size + 1)
    if len(data) != size or hashlib.sha256(data).hexdigest() != digest:
        raise InvalidRun(f"original fixture failed admission: {name}")
    return path


def prepare_fixtures(source, work):
    directory = work / "fixtures"
    run(sys.executable, source / "fixtures/emit.py", "--out-dir", directory,
        "--include", work / "shim.inc")
    return [admitted_fixture(directory, name, size, digest)
            for name, (size, digest) in FIXTURES.items()]


def read_capture(data, version, revision, first_field=1, require_activity=True):
    stream = io.BytesIO(data)
    if stream.readline(80) != f"{version} {revision}\n".encode():
        raise InvalidRun("capture build identity differs from the selected build")
    fields = []
    for number in range(first_field, FIELD_COUNT + 1):
        line = stream.readline(256)
        words = line.split()
        if not line.endswith(b"\n") or len(words) != len(METADATA) or not all(
                word.isdigit() and len(word) <= 20 for word in words):
            raise InvalidRun(f"missing or malformed metadata at field {number}")
        metadata = tuple(int(word) for word in words)
        begin, end = (number - 1) * FIELD_TICKS, number * FIELD_TICKS
        first = begin * SAMPLE_RATE // CLOCK_HZ
        count = end * SAMPLE_RATE // CLOCK_HZ - first
        mode = metadata[1]
        expected = (1, mode, 0, number, end, WIDTH, HEIGHT, WIDTH, PIXELS, 1,
                    number, end, SAMPLE_RATE, 1, count, 0, first, begin, end)
        if mode > 3 or metadata != expected:
            differing = next((key for key, a, b in zip(METADATA, metadata, expected)
                              if a != b), "mode")
            raise InvalidRun(f"invalid {differing} at field {number}")
        pixels, pcm = stream.read(PIXELS), stream.read(2 * count)
        if len(pixels) != PIXELS or len(pcm) != 2 * count:
            raise InvalidRun(f"incomplete payload at field {number}")
        if max(pixels) >= 16:
            raise InvalidRun(f"invalid palette index at field {number}")
        fields.append(Field(metadata, pixels, pcm))
    if stream.read(1):
        raise InvalidRun("unexpected data after the final field")
    if require_activity and (fields[3].pixels == fields[-1].pixels or
                             not any(field.pcm.strip(b"\0") for field in fields)):
        raise InvalidRun("Gem Grid replay did not exercise changed video and audible PCM")
    return fields


def first_difference(left, right, first_field=1):
    for number, (a, b) in enumerate(zip(left, right, strict=True), first_field):
        for key, x, y in zip(METADATA, a.metadata, b.metadata):
            if x != y:
                return {"field": number, "value": key, "left": x, "right": y}
        if a.pixels != b.pixels:
            index = next(i for i, (x, y) in enumerate(zip(a.pixels, b.pixels)) if x != y)
            return {"field": number, "value": "pixel", "x": index % WIDTH, "y": index // WIDTH,
                    "left": a.pixels[index], "right": b.pixels[index]}
        if a.pcm != b.pcm:
            for index, ((x,), (y,)) in enumerate(zip(struct.iter_unpack("<h", a.pcm),
                                                    struct.iter_unpack("<h", b.pcm))):
                if x != y:
                    return {"field": number, "value": "pcm",
                            "sample": a.metadata[METADATA.index("first_sample")] + index,
                            "left": x, "right": y}
    return None


def replay_controls(data, preview, fields):
    original = fields[-1]
    for value, index in (("pixel", 257), ("pcm", 4)):
        # The last record ends with its entire pixel plane and then PCM, without a footer.
        start = len(data) - len(original.pcm) - (len(original.pixels) if value == "pixel" else 0)
        modified = bytearray(data)
        modified[start + index] ^= 1
        changed = read_capture(modified, preview.version, preview.revision)
        difference = first_difference(fields, changed)
        location = ({"x": 1, "y": 1} if value == "pixel" else
                    {"sample": original.metadata[METADATA.index("first_sample")] + 2})
        if (difference is None or difference.get("value") != value or
                difference.get("field") != FIELD_COUNT or
                any(difference.get(key) != expected for key, expected in location.items())):
            raise InvalidRun(f"changed {value} control failed")
    try:
        read_capture(data[:-1], preview.version, preview.revision)
    except InvalidRun as error:
        if str(error) != f"incomplete payload at field {FIELD_COUNT}":
            raise
    else:
        raise InvalidRun("truncated capture unexpectedly passed")
    return ["changed-pixel", "changed-pcm", "truncated-capture"]


def capture_bytes(path):
    limit = 80 + FIELD_COUNT * (256 + PIXELS + 2 * 802)
    with path.open("rb") as stream:
        data = stream.read(limit + 1)
    if len(data) > limit:
        raise InvalidRun("capture exceeded the replay bound")
    return data


def compare(old_repo, new_repo, controls, work):
    captures, builds = [], []
    consumer_source = stage_consumer(work)
    for repo, preview in zip((old_repo, new_repo), PREVIEWS):
        build_root = work / preview.version
        build_root.mkdir()
        source = pinned_source(repo, preview, build_root)
        if not captures:
            fixtures = prepare_fixtures(source, work)
        binary, digest = build_consumer(source, build_root, consumer_source)
        path = build_root / "replay.capture"
        run(binary, *fixtures, path, timeout=10)
        data = capture_bytes(path)
        fields = read_capture(data, preview.version, preview.revision)
        captures.append(fields)
        builds.append({"tag": preview.tag, "commit": preview.commit, "version": preview.version,
                       "behavior_revision": preview.revision, "installed_archive_sha256": digest,
                       "fields": len(fields),
                       "samples": sum(field.metadata[METADATA.index("sample_count")]
                                      for field in fields),
                       "video_status": "available", "pcm_status": "available"})
    difference = first_difference(*captures)
    report = {"result": "different" if difference else "match", "workload": WORKLOAD,
              "builds": builds, "first_difference": difference}
    if controls:
        report["controls"] = replay_controls(data, PREVIEWS[1], captures[1])
    return report, int(difference is not None)


def expect_resume_failure(binary, fixtures, capture, checkpoint, reason):
    result = subprocess.run([binary, *fixtures, capture, "resume", checkpoint],
                            capture_output=True, timeout=10, check=False)
    if (result.returncode, result.stdout, result.stderr) != (1, b"", reason.encode() + b"\n"):
        raise InvalidRun(f"resume control did not fail for the expected reason: {reason}")


def check_state(old_repo, work):
    preview = PREVIEWS[0]
    historical = work / "historical"
    historical.mkdir()
    source = pinned_source(old_repo, preview, historical)
    fixtures = prepare_fixtures(source, work)
    alt_firmware = admitted_fixture(work / "fixtures", *ALT_FIRMWARE)
    consumer_source = stage_consumer(work)
    old, historical_digest = build_consumer(source, historical, consumer_source)
    reference, checkpoint = work / "producer.capture", work / "checkpoint.state"
    run(old, *fixtures, reference, "save", checkpoint, timeout=10)
    expected = read_capture(capture_bytes(reference), preview.version, preview.revision)
    checkpoint_digest = hashlib.sha256(checkpoint.read_bytes()).hexdigest()

    current = work / "current"
    binary, current_digest = build_consumer(ROOT, current, consumer_source)
    identity = run(binary, "--identity", timeout=10).decode().strip().split()
    if len(identity) != 2 or not identity[1].isdecimal():
        raise InvalidRun("malformed current build identity")
    version, revision = identity[0], int(identity[1])
    capture = work / "resumed.capture"
    run(binary, *fixtures, capture, "resume", checkpoint, timeout=10)
    actual = read_capture(capture_bytes(capture), version, revision,
                          first_field=CHECKPOINT_FIELD + 1, require_activity=False)
    # The producer is the oracle for video and field metadata. Its PCM is not one:
    # it point-samples, and behavior revision 5 averages each sample interval. PCM
    # must instead match an uninterrupted run of the current core.
    uninterrupted = work / "uninterrupted.capture"
    run(binary, *fixtures, uninterrupted, "save", work / "current.state", timeout=10)
    reference_fields = read_capture(capture_bytes(uninterrupted), version, revision)
    producer_tail = expected[CHECKPOINT_FIELD:]
    difference = first_difference(
        producer_tail,
        [replace(field, pcm=old_field.pcm) for field, old_field in zip(actual, producer_tail)],
        CHECKPOINT_FIELD + 1)
    if difference is None:
        difference = first_difference(reference_fields[CHECKPOINT_FIELD:], actual,
                                      CHECKPOINT_FIELD + 1)
    producer_pcm = ("match" if all(field.pcm == old_field.pcm
                                   for field, old_field in zip(actual, producer_tail))
                    else "different")

    discarded = work / "control.capture"
    expect_resume_failure(binary, fixtures, discarded, work / "absent.state",
                          "checkpoint missing or invalid extent")
    wrong = work / "title.state"
    run(old, *fixtures, discarded, "save-neutral", wrong, timeout=10)
    expect_resume_failure(binary, fixtures, discarded, wrong,
                          "continuation does not match Gem Grid start guest RAM")
    wrong_future = read_capture(capture_bytes(discarded), version, revision,
                                first_field=CHECKPOINT_FIELD + 1, require_activity=False)
    if first_difference(expected[CHECKPOINT_FIELD:], wrong_future, CHECKPOINT_FIELD + 1) is None:
        raise InvalidRun("wrong checkpoint unexpectedly produced the expected continuation")
    output = run(binary, alt_firmware, fixtures[1], discarded, "refuse", checkpoint, timeout=10)
    if output != b"identity mismatch refused; live state preserved\n":
        raise InvalidRun("identity refusal and preservation were not observed")

    report = {
        "result": "different" if difference else "match",
        "workload": WORKLOAD,
        "producer": {"tag": preview.tag, "commit": preview.commit, "version": preview.version,
                     "behavior_revision": preview.revision,
                     "installed_archive_sha256": historical_digest},
        "consumer": {"version": version, "behavior_revision": int(revision),
                     "installed_archive_sha256": current_digest},
        "checkpoint": {"name": "gem-grid-playing-field-8", "field": CHECKPOINT_FIELD,
                       "tick": CHECKPOINT_FIELD * FIELD_TICKS, "sha256": checkpoint_digest},
        "expected": ("video and metadata of uninterrupted producer fields 9–10, PCM of "
                     "uninterrupted current-core fields 9–10, literal Gem Grid start guest RAM"),
        "producer_pcm": producer_pcm,
        "observed": {"fields": len(actual),
                     "samples": sum(field.metadata[METADATA.index("sample_count")] for field in actual),
                     "import": "accepted"},
        "first_difference": difference,
        "controls": ["missing-checkpoint", "wrong-same-tick-checkpoint",
                     "identity-mismatch-preserved-state"],
    }
    return report, int(difference is not None)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--old", required=True, type=Path, help="Git repository with v0.5.0-preview.1")
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--new", type=Path, help="Git repository with v0.6.0-preview.1")
    mode.add_argument("--state", action="store_true", help="check 0.5.0 state against the current core")
    parser.add_argument("--controls", action="store_true", help="also verify comparison failure paths")
    args = parser.parse_args()
    if args.state and args.controls:
        parser.error("--state always runs its controls")
    try:
        with tempfile.TemporaryDirectory(prefix="colecoloco-compat-") as directory:
            work = Path(directory)
            if args.state:
                report, code = check_state(args.old, work)
            else:
                report, code = compare(args.old, args.new, args.controls, work)
    except (InvalidRun, OSError, subprocess.TimeoutExpired) as error:
        report, code = {"result": "invalid", "reason": str(error)}, 2
    print(json.dumps(report, indent=2))
    return code


if __name__ == "__main__":
    sys.exit(main())
