# SPDX-License-Identifier: GPL-3.0-only
"""Build and compare six public macOS host sessions with generated saves."""
import argparse
import hashlib
import os
from pathlib import Path
import platform
import shutil
import subprocess
import sys

REPO = Path(__file__).resolve().parents[1]
ARCHITECTURES = ("arm64", "x86_64")
PROBE = Path("build/macos_host/save_interop_test")
SAVE = "CoastalHost.snapshot"
CHECKPOINT = "step-36.snapshot"


def command_output(*arguments):
    return subprocess.run(arguments, capture_output=True, text=True, check=False)


def unavailable():
    if sys.version_info < (3, 9):
        return "This test requires Python 3.9 or later."
    if platform.system() != "Darwin":
        return "This test requires macOS on Apple Silicon."
    translated = command_output("/usr/sbin/sysctl", "-in", "sysctl.proc_translated")
    if platform.machine() != "arm64" and translated.stdout.strip() != "1":
        return "This test requires Apple Silicon. It compares native ARM with Rosetta on the same Mac."
    rosetta = command_output("/usr/bin/arch", "-x86_64", "/usr/bin/uname", "-m")
    if rosetta.returncode != 0 or rosetta.stdout.strip() != "x86_64":
        detail = rosetta.stderr.strip()
        return f"Rosetta cannot execute x86_64 commands on this Mac: {detail or 'unexpected architecture'}."
    developer_dir = command_output("/usr/bin/xcode-select", "-p")
    if developer_dir.returncode or not Path(developer_dir.stdout.strip()).is_dir():
        return "The macOS command-line developer tools are unavailable."
    compiler = command_output("/usr/bin/xcrun", "--find", "clang++")
    if compiler.returncode or not Path(compiler.stdout.strip()).is_file():
        return "The selected macOS developer tools have no usable clang++."
    return None


def prepare_sources(work):
    arm_source = work / "source-arm64"
    arm_source.mkdir()
    shutil.copy2(REPO / "Makefile", arm_source)
    shutil.copytree(REPO / "native", arm_source / "native")
    (arm_source / "tests").mkdir()
    shutil.copy2(REPO / "tests/macos_host_save_interop_test.cpp", arm_source / "tests")
    shutil.copytree(arm_source, work / "source-x86_64")


def build(work, arch):
    source = work / f"source-{arch}"
    env = {key: value for key, value in os.environ.items()
           if key not in {"MAKEFLAGS", "MFLAGS", "MAKEOVERRIDES"}}
    with (work / f"build-{arch}.log").open("wb") as log:
        subprocess.run(
            ["/usr/bin/make", "-j1", "CXX=/usr/bin/clang++", "AR=/usr/bin/ar", "CPPFLAGS=-Inative",
             f"CXXFLAGS=-std=c++20 -pthread -arch {arch}", str(PROBE)],
            check=True, cwd=source, env=env, stdout=log, stderr=subprocess.STDOUT,
        )
    program = source / PROBE
    macho = subprocess.check_output(["/usr/bin/lipo", "-archs", program], text=True).split()
    if macho != [arch]:
        raise ValueError(f"{program.name}: expected a thin {arch} binary, found {macho}")
    subprocess.run(["/usr/bin/codesign", "--force", "--sign", "-", program], check=True)
    subprocess.run(["/usr/bin/codesign", "--verify", "--strict", program], check=True)
    return program


def session(work, label, program, arch, fixture, incoming=None):
    target = work / label
    target.mkdir()
    if incoming is not None:
        shutil.copyfile(incoming, target / SAVE)
    mode = "fresh" if incoming is None else "resume"
    log = target / "session.log"
    with log.open("wb") as stream:
        with subprocess.Popen(
            [program, mode, fixture, target], stdout=stream, stderr=subprocess.STDOUT,
        ) as process:
            pid = process.pid
            try:
                status = process.wait(timeout=60)
            except subprocess.TimeoutExpired:
                process.kill()
                raise
    if status:
        raise ValueError(f"{label} exited with {status}. See {log}.")
    lines = log.read_text().splitlines()
    identities = [line for line in lines if line.startswith("SAVE_INTEROP_PROCESS ")]
    expected = f"SAVE_INTEROP_PROCESS {pid} {arch} {arch} {int(arch == 'x86_64')}"
    if identities != [expected]:
        raise ValueError(f"{label} reported the wrong process architecture: {identities}")
    results = [line.removeprefix("SAVE_INTEROP_RESULT ")
               for line in lines if line.startswith("SAVE_INTEROP_RESULT ")]
    expected_results = ["Saved", "Saved"] if incoming is None else ["Loaded", "Saved", "Saved"]
    if results != expected_results:
        raise ValueError(f"{label} reported unexpected F5/F9 results: {results}")
    checkpoints = [line for line in lines if line.startswith("SAVE_INTEROP_CHECKPOINT ")]
    if checkpoints != ["SAVE_INTEROP_CHECKPOINT 36", "SAVE_INTEROP_CHECKPOINT 72"]:
        raise ValueError(f"{label} reported unexpected save checkpoints: {checkpoints}")
    print(f"{label}: PID {pid}, {arch}, Rosetta={arch == 'x86_64'}")
    return pid


def compare(expected, actual):
    left, right = expected.read_bytes(), actual.read_bytes()
    if left != right:
        offset = next((i for i, (a, b) in enumerate(zip(left, right)) if a != b),
                      min(len(left), len(right)))
        raise ValueError(f"{actual} differs from {expected} at byte offset {offset} (zero-based).")


def run(work):
    fixture = work / "fixture"
    subprocess.run([sys.executable, "-B", REPO / "tests/rts_fixture_data.py", fixture], check=True)
    prepare_sources(work)
    programs = {arch: build(work, arch) for arch in ARCHITECTURES}
    pids = set()
    for arch in ARCHITECTURES:
        pids.add(session(work, f"fresh-{arch}", programs[arch], arch, fixture))
    for origin in ARCHITECTURES:
        for destination in ARCHITECTURES:
            label = f"{origin}-to-{destination}"
            pids.add(session(work, label, programs[destination], destination, fixture,
                             work / f"fresh-{origin}" / CHECKPOINT))
    if len(pids) != 6:
        raise ValueError("Expected six distinct macOS processes.")

    reference = work / "fresh-arm64"
    for case in [work / "fresh-x86_64",
                 *(work / f"{origin}-to-{destination}" for origin in ARCHITECTURES
                   for destination in ARCHITECTURES)]:
        compare(reference / CHECKPOINT, case / CHECKPOINT)
        compare(reference / SAVE, case / SAVE)
    for step, name in [(36, CHECKPOINT), (72, SAVE)]:
        digest = hashlib.sha256((reference / name).read_bytes()).hexdigest()
        print(f"Step {step}: all six saves match (SHA-256 {digest}).")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path, help="a new directory for build logs and save files")
    args = parser.parse_args()
    reason = unavailable()
    if reason:
        print(f"SKIP: {reason}", file=sys.stderr)
        return 77
    work = args.output.resolve()
    try:
        if REPO / "native" in work.parents:
            raise ValueError("Use an output directory outside the native/ source tree.")
        work.mkdir()
        run(work)
    except (ValueError, OSError, subprocess.SubprocessError) as error:
        print(f"Save interop test failed: {error}. Output: {work}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
