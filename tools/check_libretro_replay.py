#!/usr/bin/env python3
"""Qualify a pinned libretro build or Linux release archive through Gem Grid."""

import argparse
import gzip
import hashlib
import io
import json
import os
from pathlib import Path
import platform
import re
import signal
import shutil
import struct
import subprocess
import sys
import tarfile
import tempfile
import time
import zlib

ROOT = Path(__file__).resolve().parents[1]
PIN_TAG = "v0.6.0-preview.1"
PIN_COMMIT = "4b836b4029601d013a03caefb1a65b8e88407781"
FIXTURES = {
    "firmware.bin": (8192, "efd161ed96b5fe1a789452a447d5ccb6b994da098dde414e82a397ddc538a9c3"),
    "gem-grid.bin": (32768, "c926aaac8c3b75651e9352c3817457115bc786a0b6cf15387289393a53f05a47"),
}
WIDTH, HEIGHT, PIXELS = 256, 192, 256 * 192
FIELD_TICKS, CLOCK_HZ, SAMPLE_RATE = 59_736, 3_579_545, 48_000
RECORD = struct.Struct("<II10s7I")
PALETTE_565 = {1: 0x0000, 6: 0xD289, 10: 0xD60A}
RELEASE_PAYLOADS = ("colecoloco_libretro.so", "colecoloco_libretro.info", "colecoloco_probe")
RELEASE_DIRS = {"", "docs", "fixtures", "third_party"}
RELEASE_FILES = {*RELEASE_PAYLOADS, "SHA256SUMS", "CHANGELOG.md", "LICENSE", "NOTICE",
                 "NOTICE.z80", "README.md", "THIRD-PARTY-NOTICES.md", "third_party/NOTICE.z80",
                 "docs/gem-grid.md", "docs/libfuturo-onboarding.md", "docs/native-api.md",
                 "docs/owner-probe.md", "docs/signal-relay.md", "docs/steamdeck-input.md",
                 "docs/supported-behavior.md", "docs/verification.md",
                 "fixtures/README.md", "fixtures/manifest.json"}
RELEASE_LIMIT = 16 * 1024 * 1024


class InvalidRun(Exception):
    pass


def command(*args, timeout=180, cwd=None, stdout=subprocess.PIPE, env=None):
    process = subprocess.Popen(args, cwd=cwd, env=env, stdout=stdout,
                               stderr=subprocess.PIPE, start_new_session=True)
    try:
        output, error = process.communicate(timeout=timeout)
    except KeyboardInterrupt:
        terminate_process_group(process)
        raise
    except subprocess.TimeoutExpired:
        terminate_process_group(process)
        raise InvalidRun(f"{Path(args[0]).name} exceeded its {timeout}s timeout")
    if process.returncode:
        detail = error or output or b""
        raise InvalidRun(f"{Path(args[0]).name} failed: {detail.decode(errors='replace').strip()}")
    return output


def terminate_process_group(process):
    try:
        os.killpg(process.pid, signal.SIGTERM)
    except ProcessLookupError:
        pass
    try:
        process.communicate(timeout=2)
    except subprocess.TimeoutExpired:
        pass
    finally:
        # Descendants can close their pipes and survive the group leader.
        try:
            os.killpg(process.pid, signal.SIGKILL)
        except ProcessLookupError:
            pass
    process.communicate()


def self_test_supervision():
    with tempfile.TemporaryDirectory(prefix="colecoloco-process-check-") as directory:
        marker = Path(directory) / "child.pid"
        code = ("import pathlib, subprocess, sys, time; "
                "child=subprocess.Popen([sys.executable, '-c', 'import time; time.sleep(60)']); "
                "pathlib.Path(sys.argv[1]).write_text(str(child.pid)); time.sleep(60)")
        try:
            command(sys.executable, "-c", code, str(marker), timeout=0.5)
        except InvalidRun as error:
            if "timeout" not in str(error) or not marker.is_file():
                raise InvalidRun("timeout cleanup probe did not reach its expected timeout") from error
        else:
            raise InvalidRun("timeout cleanup probe unexpectedly completed")
        child_pid = int(marker.read_text())
        deadline = time.monotonic() + 2
        while time.monotonic() < deadline:
            try:
                os.kill(child_pid, 0)
            except ProcessLookupError:
                break
            status = subprocess.run(["ps", "-o", "stat=", "-p", str(child_pid)],
                                    capture_output=True, text=True, check=False)
            if status.returncode == 0 and status.stdout.strip().startswith("Z"):
                break
            time.sleep(0.05)
        else:
            raise InvalidRun("timed-out process group left its descendant running")


def digest(data):
    return hashlib.sha256(data).hexdigest()


def pinned_source(repo, work, requested_commit=None):
    environment = os.environ.copy()
    environment["GIT_NO_REPLACE_OBJECTS"] = "1"
    if requested_commit is None:
        commit = command("git", "-C", str(repo), "rev-parse", "--verify",
                         f"refs/tags/{PIN_TAG}^{{commit}}", env=environment).decode().strip()
        if commit != PIN_COMMIT:
            raise InvalidRun(f"{PIN_TAG} resolves to {commit}, expected {PIN_COMMIT}")
    else:
        if len(requested_commit) != 40 or any(character not in "0123456789abcdef" for character in requested_commit):
            raise InvalidRun("reviewed source override must be a full lowercase 40-character commit ID")
        commit = command("git", "-C", str(repo), "rev-parse", "--verify",
                         f"{requested_commit}^{{commit}}", env=environment).decode().strip()
        if commit != requested_commit:
            raise InvalidRun("reviewed source override did not resolve to the requested commit")
    source = work / "source"
    source.mkdir()
    archive = work / "source.tar"
    with archive.open("wb") as output:
        command("git", "-C", str(repo), "archive", "--format=tar", commit,
                stdout=output, env=environment)
    command("tar", "-xf", archive, "-C", source)
    required = ("libretro/Makefile", "libretro/libretro.h", "libretro/libretro.c",
                "fixtures/emit.py", "fixtures/manifest.json")
    if any(not (source / item).is_file() for item in required):
        raise InvalidRun("pinned public source is missing a required libretro or fixture file")
    return source


def admitted_fixtures(source, generated):
    fixtures = {}
    for name, (expected_size, expected_digest) in FIXTURES.items():
        path = generated / name
        data = path.read_bytes()
        if len(data) != expected_size or digest(data) != expected_digest:
            raise InvalidRun(f"generated original fixture failed admission: {name}")
        fixtures[name] = {"size": len(data), "sha256": expected_digest}
    manifest = json.loads((source / "fixtures/manifest.json").read_text())
    for name, admitted in fixtures.items():
        entry = manifest.get("generated", {}).get(name)
        if not entry or entry.get("size") != admitted["size"] or entry.get("sha256") != admitted["sha256"]:
            raise InvalidRun(f"fixture manifest differs from the admitted fixture: {name}")
    return fixtures


def bounded_read(path, limit):
    if not path.is_file():
        raise InvalidRun(f"{path.name} is not a regular file")
    with path.open("rb") as stream:
        data = stream.read(limit + 1)
    if len(data) > limit:
        raise InvalidRun(f"{path.name} exceeds its size limit")
    return data


def check_release_elf(path, probe=False):
    env = {**os.environ, "LC_ALL": "C"}
    header = command("readelf", "-hW", path, env=env, timeout=10).decode()
    fields = dict(line.strip().split(":", 1) for line in header.splitlines() if ":" in line)
    elf_type = fields.get("Type", "").strip().partition(" ")[0]
    if (fields.get("Class", "").strip() != "ELF64" or
            fields.get("Machine", "").strip() != "Advanced Micro Devices X86-64" or
            elf_type not in ({"EXEC", "DYN"} if probe else {"DYN"})):
        raise InvalidRun(f"{path.name} is not the expected Linux x86_64 ELF")
    if probe:
        segments = command("readelf", "-lW", path, env=env, timeout=10)
        dynamic = command("readelf", "-dW", path, env=env, timeout=10)
        if re.search(rb"^\s*INTERP\s", segments, re.MULTILINE) or b"(NEEDED)" in dynamic:
            raise InvalidRun("release probe is not statically linked")
        entry = fields.get("Entry point address", "").strip()
        if not re.fullmatch(r"0x[0-9a-f]+", entry) or int(entry, 16) == 0:
            raise InvalidRun("release probe has no ELF entry point")


def extract_release(archive, expected_digest, source, destination):
    data = bounded_read(archive, RELEASE_LIMIT)
    archive_digest = digest(data)
    if archive_digest != expected_digest:
        raise InvalidRun("release archive SHA-256 differs from expected identity")
    sidecar = bounded_read(archive.with_name("SHA256SUMS"), 1024)
    if sidecar != f"{archive_digest}  {archive.name}\n".encode():
        raise InvalidRun("release outer SHA256SUMS differs from archive identity")
    name = re.fullmatch(r"(colecoloco-libretro-linux-x86_64-"
                        r"([0-9]+\.[0-9]+\.[0-9]+(?:-preview\.[0-9]+)?))\.tar\.gz", archive.name)
    if not name:
        raise InvalidRun("release archive filename does not identify a Linux x86_64 adapter")
    top, adapter_version = name.groups()
    files = {}
    directories = set()
    with gzip.GzipFile(fileobj=io.BytesIO(data)) as compressed:
        unpacked = compressed.read(RELEASE_LIMIT + 1)
    if len(unpacked) > RELEASE_LIMIT:
        raise InvalidRun("release archive exceeds its expanded size limit")
    with tarfile.open(fileobj=io.BytesIO(unpacked), mode="r:") as bundle:
        for member in bundle:
            relative = "" if member.name == top else member.name.removeprefix(top + "/")
            if member.name != (f"{top}/{relative}" if relative else top):
                raise InvalidRun("release archive has an unexpected member path")
            if (relative in RELEASE_DIRS and member.isdir() and member.size == 0
                    and relative not in directories):
                directories.add(relative)
                continue
            if (relative not in RELEASE_FILES or relative in files
                    or member.type not in (tarfile.REGTYPE, tarfile.AREGTYPE)
                    or member.issparse()):
                raise InvalidRun("release archive has an unexpected member path or type")
            if not 0 <= member.size <= RELEASE_LIMIT:
                raise InvalidRun("release archive payload exceeds its size limit")
            if relative == "colecoloco_probe" and not (member.mode & 0o111):
                raise InvalidRun("release probe is missing executable mode")
            with bundle.extractfile(member) as stream:
                files[relative] = stream.read()
        padding = unpacked[bundle.offset:]
        if len(padding) < 2 * tarfile.BLOCKSIZE or len(padding) % tarfile.BLOCKSIZE or any(padding):
            raise InvalidRun("release archive has invalid tar end padding")
    if files.keys() != RELEASE_FILES or directories != RELEASE_DIRS:
        raise InvalidRun("release archive member inventory is incomplete")
    checksums = {member: digest(files[member]) for member in RELEASE_PAYLOADS}
    if files["SHA256SUMS"] != "".join(
            f"{value}  {member}\n" for member, value in checksums.items()).encode():
        raise InvalidRun("release inner SHA256SUMS differs from the payload checksums")
    info_version = re.findall(rb'^display_version = "([^"]*)"$',
                              files["colecoloco_libretro.info"], re.MULTILINE)
    if info_version != [adapter_version.encode()]:
        raise InvalidRun("release adapter version differs from package metadata")
    core_version = adapter_version.split("-", 1)[0]
    header = source / "include/colecoloco.h"
    if re.findall(rb'^#define CV_VERSION_STRING "([^"]*)"$', header.read_bytes(),
                  re.MULTILINE) != [core_version.encode()]:
        raise InvalidRun("release core version differs from the reviewed source")
    if files["fixtures/manifest.json"] != (source / "fixtures/manifest.json").read_bytes():
        raise InvalidRun("release fixture manifest differs from the reviewed source")

    # Use only admitted names and bytes, without applying archive ownership or mode.
    for member, contents in files.items():
        path = destination / member
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(contents)
    library = destination / "colecoloco_libretro.so"
    check_release_elf(library)
    check_release_elf(destination / "colecoloco_probe", probe=True)
    return library, {"filename": archive.name, "sha256": archive_digest,
                     "members": sorted(files), "directories": sorted(directories - {""}),
                     "payload_sha256": checksums,
                     "adapter_version": adapter_version, "core_version": core_version,
                     "elf": "x86_64 ELF64", "probe_linkage": "static"}


def parse_capture(path, expected_fields):
    max_bytes = 12 + len(expected_fields) * (RECORD.size + PIXELS * 2 + 4096 * 4)
    if not path.is_file() or path.stat().st_size > max_bytes:
        raise InvalidRun("capture is missing or exceeds the bounded field payload")
    data = path.read_bytes()
    if not data.startswith(b"LRP1"):
        raise InvalidRun("capture header is missing or invalid")
    if len(data) < 12:
        raise InvalidRun("capture is missing observed frontend timing")
    fps_millihz, sample_rate = struct.unpack_from("<II", data, 4)
    if fps_millihz != 59923 or sample_rate != SAMPLE_RATE:
        raise InvalidRun("observed frontend timing differs from the approved target")
    offset = 12
    fields = []
    while offset < len(data):
        if len(data) - offset < RECORD.size:
            raise InvalidRun("capture ended in a partial field record")
        values = RECORD.unpack_from(data, offset)
        offset += RECORD.size
        field, buttons, ram = values[:3]
        video_calls, polls, audio_calls, audio_frames, width, height, pitch = values[3:]
        if (field < 1 or field > 18 or video_calls != 1 or polls != 1 or
                audio_calls != 1 or not 0 < audio_frames <= 4096 or
                width != WIDTH or height != HEIGHT or pitch != WIDTH * 2):
            raise InvalidRun(f"invalid callback metadata at field {field}")
        # PCM sample boundaries use absolute guest time, including after restore.
        end_samples = field * FIELD_TICKS * SAMPLE_RATE // CLOCK_HZ
        start_samples = (field - 1) * FIELD_TICKS * SAMPLE_RATE // CLOCK_HZ
        if audio_frames != end_samples - start_samples:
            raise InvalidRun(f"unexpected PCM frame count at field {field}")
        video_bytes = PIXELS * 2
        audio_bytes = audio_frames * 4
        end = offset + video_bytes + audio_bytes
        if end > len(data):
            raise InvalidRun(f"incomplete callback payload at field {field}")
        fields.append({"field": field, "buttons": buttons, "ram": ram,
                       "metadata": values[3:], "video": data[offset:offset + video_bytes],
                       "audio": data[offset + video_bytes:end]})
        offset = end
    if [field["field"] for field in fields] != expected_fields:
        raise InvalidRun("capture field inventory is incomplete or out of order")
    fields[0]["frontend"] = {"fps_millihz": fps_millihz, "sample_rate_hz": sample_rate}
    return fields


def expected_ram(field):
    if field <= 4:
        state = (0, 1, 1, 0, 0, 0, 0, 0, field)
    elif field <= 6:
        state = (1, 1, 1, 0, 0, 0, 1, 1, field)
    elif field <= 8:
        state = (1, 1, 1, 0, 0, 0, 0, 1, field)
    elif field <= 10:
        state = (1, 2, 1, 0, 0, 2, 0, 2, field)
    elif field <= 12:
        state = (1, 2, 1, 0, 0, 2, 0, 2, field)
    elif field <= 14:
        state = (1, 2, 1, 0, 0, 0, 0, 2, field)
    elif field <= 16:
        state = (1, 3, 1, 1, 1, 2, 0, 3, field)
    else:
        state = (1, 3, 1, 1, 1, 0, 0, 3, field)
    return bytes(state[:8]) + struct.pack("<H", state[8])


def expected_pixel(field):
    # The gem cell at (107,56) is pattern 24 before collection and the
    # player pattern 16 after collection. Rows/palette groups are in game.c.
    color = 10 if field >= 16 else 6
    return PALETTE_565[color]


def first_difference(left, right):
    for a, b in zip(left, right, strict=True):
        field = a["field"]
        for name in ("buttons", "ram", "metadata", "video", "audio"):
            if a[name] != b[name]:
                if name == "ram":
                    index = next(i for i, (x, y) in enumerate(zip(a[name], b[name])) if x != y)
                    return {"field": field, "kind": name, "offset": index,
                            "expected": a[name][index], "actual": b[name][index]}
                if name == "video":
                    offset = next(i for i, (x, y) in enumerate(zip(a[name], b[name])) if x != y)
                    return {"field": field, "kind": name, "x": offset % (WIDTH * 2) // 2,
                            "y": offset // (WIDTH * 2)}
                if name == "audio":
                    offset = next(i for i, (x, y) in enumerate(zip(a[name], b[name])) if x != y)
                    return {"field": field, "kind": name, "frame": offset // 4,
                            "channel": "left" if (offset % 4) < 2 else "right"}
                return {"field": field, "kind": name}
    return None


def first_guest_difference(left, right):
    for a, b in zip(left, right, strict=True):
        if a["ram"] != b["ram"]:
            index = next(i for i, (x, y) in enumerate(zip(a["ram"], b["ram"])) if x != y)
            return {"field": a["field"], "system_ram_offset": 0x100 + index,
                    "expected": a["ram"][index], "actual": b["ram"][index]}
    return None


def validate_guest(fields):
    landmarks = []
    for item in fields:
        field = item["field"]
        if field not in (4, 6, 8, 10, 12, 14, 16, 18):
            continue
        if item["ram"] != expected_ram(field):
            difference = next(i for i, (x, y) in enumerate(zip(item["ram"], expected_ram(field))) if x != y)
            raise InvalidRun(f"guest progress differs at field {field}, system RAM offset 0x{0x100 + difference:x}")
        if field in (4, 10, 16):
            pixel = struct.unpack_from("<H", item["video"], (56 * WIDTH + 107) * 2)[0]
            wanted = expected_pixel(field)
            if pixel != wanted:
                raise InvalidRun(f"independent gem-cell pixel differs at field {field}: expected {wanted:#06x}, got {pixel:#06x}")
            landmarks.append({"field": field, "ram": item["ram"].hex(), "pixel_107_56_rgb565": pixel})
    return landmarks


def run_frontend(binary, library, system_dir, cartridge, mode, capture, state,
                 adapter_version=None, timeout=20):
    version_args = (adapter_version,) if adapter_version is not None else ()
    output = command(str(binary), str(library), str(system_dir), str(cartridge), mode,
                     str(capture), str(state), *version_args, timeout=timeout)
    if adapter_version is not None and output != f"{adapter_version}\n".encode():
        raise InvalidRun("libretro frontend did not report the expected runtime adapter version")


def control_pcm(fields):
    original = fields[-1]
    modified = [dict(item) for item in fields]
    modified[-1]["audio"] = bytearray(original["audio"])
    frames = len(modified[-1]["audio"]) // 4
    index = (frames * 3 // 4) * 4 + 2
    modified[-1]["audio"][index] ^= 1
    changed = first_difference(fields, modified)
    if not changed or changed["kind"] != "audio" or changed["field"] != 18 or changed["channel"] != "right":
        raise InvalidRun("late right-channel PCM control did not reach its named comparison")
    return changed


def execute(repo, evidence_path, requested_commit=None, archive=None, archive_digest=None):
    host = platform.system(), platform.machine()
    target = ("Linux", "x86_64") if archive else ("Darwin", "arm64")
    if host != target:
        raise InvalidRun(f"this qualification target requires {target[0]} {target[1]}")
    compiler = "cc" if archive else "clang"
    required_tools = ("git", "tar", "readelf", compiler) if archive else ("git", "tar", "make", compiler)
    tools = {name: shutil.which(name) for name in required_tools}
    for tool, executable in tools.items():
        if executable is None:
            raise InvalidRun(f"required local tool is missing: {tool}")
    tools = {name: str(Path(executable).resolve()) for name, executable in tools.items()}
    start = time.monotonic()
    with tempfile.TemporaryDirectory(prefix="colecoloco-libretro-replay-") as directory:
        work = Path(directory)
        source = pinned_source(repo, work, requested_commit)
        source_commit = requested_commit or PIN_COMMIT
        public_libretro = source / "libretro"
        build_start = time.monotonic()
        package = None
        if archive:
            library, package = extract_release(archive, archive_digest, source, work / "release")
            generated = work / "fixtures"
            command(sys.executable, source / "fixtures/emit.py", "--out-dir", generated,
                    "--include", work / "shim.inc")
        else:
            build_env = os.environ.copy()
            for name in ("CC", "CFLAGS", "CPPFLAGS", "LDFLAGS", "AR", "MAKEFLAGS", "MFLAGS"):
                build_env.pop(name, None)
            command(tools["make"], "-C", str(public_libretro), "all", "test",
                    f"CC={tools[compiler]}", timeout=120, env=build_env)
            generated = public_libretro / "build-fixtures"
            library = public_libretro / "colecoloco_libretro.so"
            if not library.is_file():
                raise InvalidRun("public Makefile did not produce a shared library")
        fixtures = admitted_fixtures(source, generated)
        system_dir = work / "system"
        system_dir.mkdir()
        shutil.copyfile(generated / "firmware.bin", system_dir / "firmware.bin")
        cartridge = generated / "gem-grid.bin"
        frontend = work / "frontend"
        command(tools[compiler], "-std=c11", "-Wall", "-Wextra", "-Werror", "-I",
                str(public_libretro), str(ROOT / "tools/compatibility/libretro_replay.c"),
                "-o", str(frontend), "-ldl", timeout=30)
        build_seconds = round(time.monotonic() - build_start, 3)
        adapter_version = package["adapter_version"] if package else None
        captures = {name: work / f"{name}.capture" for name in ("baseline", "repeat", "restore", "mutant")}
        state = work / "checkpoint.state"
        replay_start = time.monotonic()
        run_frontend(frontend, library, system_dir, cartridge, "baseline",
                     captures["baseline"], state, adapter_version)
        baseline = parse_capture(captures["baseline"], list(range(1, 19)))
        landmarks = validate_guest(baseline)
        run_frontend(frontend, library, system_dir, cartridge, "repeat",
                     captures["repeat"], state, adapter_version)
        repeat = parse_capture(captures["repeat"], list(range(1, 19)))
        repeat_difference = first_difference(baseline, repeat)
        if repeat_difference:
            raise InvalidRun(f"fresh process replay diverged: {repeat_difference}")
        run_frontend(frontend, library, system_dir, cartridge, "restore",
                     captures["restore"], state, adapter_version)
        restored = parse_capture(captures["restore"], list(range(15, 19)))
        baseline_suffix = baseline[14:]
        restore_difference = first_difference(baseline_suffix, restored)
        if restore_difference:
            raise InvalidRun(f"restored continuation diverged: {restore_difference}")
        run_frontend(frontend, library, system_dir, cartridge, "mutant",
                     captures["mutant"], state, adapter_version)
        mutant = parse_capture(captures["mutant"], list(range(1, 19)))
        mutant_diff = first_guest_difference(baseline, mutant)
        # Both runs make a different decision during field 15. The planned
        # logical input epoch closes at field 16, where the x/score/gem bytes
        # must expose the causal difference.
        if not mutant_diff or mutant_diff["field"] != 15:
            raise InvalidRun(f"changed input control missed its first guest mismatch: {mutant_diff}")
        if mutant[15]["ram"][1:5] != bytes((2, 1, 0, 0)):
            raise InvalidRun("changed input control produced an unexpected field-16 guest state")
        mutant_checkpoint = {"field": 16,
                             "expected": {"x": 3, "score": 1, "gem_mask": 1},
                             "actual": {"x": mutant[15]["ram"][1],
                                        "score": mutant[15]["ram"][3],
                                        "gem_mask": mutant[15]["ram"][4]}}
        pcm_diff = control_pcm(baseline)
        truncated = captures["baseline"].read_bytes()[:-1]
        incomplete = False
        try:
            temporary = work / "truncated.capture"
            temporary.write_bytes(truncated)
            parse_capture(temporary, list(range(1, 19)))
        except InvalidRun as error:
            incomplete = "incomplete" in str(error) or "partial" in str(error)
        if not incomplete:
            raise InvalidRun("truncated capture was not rejected before comparison")
        replay_seconds = round(time.monotonic() - replay_start, 3)
        report = {
            "result": "passed",
            "source": {"tag": PIN_TAG if requested_commit is None else None,
                       "commit": source_commit,
                       "selection": "pinned release tag" if requested_commit is None else "explicit reviewed full commit"},
            "target": {"os": platform.system(), "architecture": platform.machine(),
                       "abi": "libretro C ABI v1", "pixel_format": "RGB565",
                       "audio_rate_hz": baseline[0]["frontend"]["sample_rate_hz"],
                       "pixel_format_explicitly_accepted": True,
                       "fields": 18, "geometry": [baseline[0]["metadata"][4],
                                                    baseline[0]["metadata"][5]],
                       "pitch_bytes": baseline[0]["metadata"][6],
                       "field_rate_millihz": baseline[0]["frontend"]["fps_millihz"]},
            "build": {"toolchain": command(tools[compiler], "--version").decode().splitlines()[0],
                      "shared_library_sha256": digest(library.read_bytes()),
                      "seconds": build_seconds},
            "fixtures": fixtures,
            "observations": {"fields": len(baseline), "restored_fields": len(restored),
                             "audio_frames": sum(item["metadata"][3] for item in baseline),
                             "all_video_and_stereo_pcm_compared": True,
                             "independent_landmarks": landmarks,
                             "fresh_process": "matched", "restored_continuation": "matched"},
            "controls": {"changed_input": {"result": "rejected as expected",
                                             "first_difference": mutant_diff,
                                             "epoch_checkpoint": mutant_checkpoint},
                         "late_pcm": {"result": "rejected as expected", "first_difference": pcm_diff},
                         "incomplete_capture": "rejected before comparison"},
            "seconds": {"build": build_seconds, "replay": replay_seconds,
                        "total": round(time.monotonic() - start, 3)},
        }
        if package:
            report["archive"] = package
            report["source"]["purpose"] = "replay header and original fixture recipe"
            report["target"]["runtime_adapter_version"] = adapter_version
            report["build"]["scope"] = "frontend only, using the extracted library"
    encoded = json.dumps(report, indent=2) + "\n"
    if evidence_path:
        evidence_path.parent.mkdir(parents=True, exist_ok=True)
        evidence_path.write_text(encoded)
    print(encoded, end="")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--source-repo", type=Path,
                        help="trusted local public checkout containing the pinned release tag")
    parser.add_argument("--commit", help="explicit reviewed full 40-character source commit")
    parser.add_argument("--archive", type=Path,
                        help="trusted Linux release tar.gz to replay directly, with adjacent SHA256SUMS")
    parser.add_argument("--archive-sha256", help="expected archive SHA-256 from candidate assembly")
    parser.add_argument("--evidence", type=Path, help="write path-free JSON evidence here")
    parser.add_argument("--self-test-supervision", action="store_true",
                        help="verify timeouts terminate and reap a subprocess group")
    args = parser.parse_args()
    try:
        if args.self_test_supervision:
            self_test_supervision()
            print(json.dumps({"result": "passed", "check": "process-group timeout cleanup"}))
            return 0
        if args.source_repo is None:
            parser.error("--source-repo is required unless --self-test-supervision is selected")
        if args.archive:
            if not args.commit or not re.fullmatch(r"[0-9a-f]{64}", args.archive_sha256 or ""):
                parser.error("--archive requires --commit and a lowercase --archive-sha256")
        elif args.archive_sha256 is not None:
            parser.error("--archive-sha256 requires --archive")
        execute(args.source_repo.resolve(), args.evidence, args.commit,
                args.archive, args.archive_sha256)
    except (InvalidRun, OSError, EOFError, tarfile.TarError, zlib.error,
            subprocess.TimeoutExpired) as error:
        print(json.dumps({"result": "invalid", "reason": str(error)}, indent=2), file=sys.stderr)
        return 2
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
