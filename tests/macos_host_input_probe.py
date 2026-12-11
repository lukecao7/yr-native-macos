#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""Run or independently verify one AppKit-queued space in the public fixture."""

import argparse
from collections import Counter
import hashlib
import json
import math
import os
from pathlib import Path
import re
import subprocess
import sys
import time


ROOT = Path(__file__).resolve().parents[1]
NS_PER_SECOND = 1_000_000_000
COLORS = ((207, 233, 102, 255), (255, 136, 94, 255))
RAW_FILES = ("host.log", "presented.json")
STARTUP_STAGES = ("main-entry", "opening-generated-session", "creating-appkit", "appkit-created",
                  "before-event-loop", "startup-active", "window-delegate-installed", "space-queued",
                  "event-loop-returned")


def require(condition, message):
    if not condition:
        raise ValueError(message)


def host_ns(value):
    require(re.fullmatch(r"[0-9]+\.[0-9]{9}", value), f"Invalid host time {value!r}")
    return int(value.replace(".", ""))


def read_route(rows, one, process):
    (created, begin, enqueued, stable, window, display, x, y, width, height,
     marker, queued_stamp, queued_type, queued_window, queued_key, queued_repeat,
     queued_flags, queued_space, queued_unmodified) = one("FIXTURE_LOCAL_CONTROL_QUEUE_V3").split()
    (monitor, local_stamp, _, local_cg, local_key, local_window, belongs, key_window, first,
     suspended, local_space, local_unmodified, local_repeat, modal, local_type,
     local_native_window, local_flags) = one("FIXTURE_SPACE_LOCAL").split()
    (view, view_stamp, _, view_key, view_suspended, view_space, view_unmodified, view_repeat,
     view_type, view_window, receiver_window, view_flags, view_cg) = one("FIXTURE_SPACE_VIEW").split()
    generation, _, key, fixture_stamp, dispatch = one("FIXTURE_COLOR_KEY").split()
    exit_at = one("FIXTURE_LOCAL_CONTROL_EXIT")
    stages = [row.split() for row in rows("FIXTURE_CONTROL_STAGE")]
    (_, launched, launch_pid), = [row for row in stages if row[0] == "main-entry"]
    recorded_pid = process["pid"]
    require(int(launch_pid) == recorded_pid, "Host launch PID disagrees with the process receipt")
    require(not any(row[0] in ("window-changed", "self-deadline") for row in stages),
            "Fixture window changed or startup timed out")
    launched, stable, created, begin, enqueued, monitor, view, dispatch, exit_at = map(
        host_ns, (launched, stable, created, begin, enqueued, monitor, view, dispatch, exit_at))
    # Older receipts carry only main-entry and did not run a separate activator.
    if len(stages) != 1 or "activationReturncode" in process:
        action, activation_pid = one("FIXTURE_ACTIVATION").split()
        require(process.get("activationReturncode") == 0 and action in ("already-active", "requested")
                and int(activation_pid) == recorded_pid and not rows("FIXTURE_ACTIVATION_FAILED"),
                "Fixture activation disagrees with the process receipt")
        require(tuple(row[0] for row in stages) == STARTUP_STAGES
                and all(len(row) == 3 and int(row[2]) == recorded_pid for row in stages),
                "Startup stages did not complete for the measured process")
        stage_times = [host_ns(row[1]) for row in stages]
        require(stage_times == sorted(stage_times) and stage_times[6] <= stable
                and enqueued <= stage_times[7] <= monitor and stage_times[8] >= exit_at,
                "Startup stage times disagree with the window and input route")
    marker = int(marker) * 1000
    require(0 < marker < launched <= stable <= created - 800_000_000
            and 30 * NS_PER_SECOND < created - marker < 32 * NS_PER_SECOND
            and created <= begin <= enqueued <= monitor <= view <= dispatch < exit_at,
            "Event identity or measured host times contradict the queue and dispatch order")
    tolerance = max(2, math.ceil(math.ulp(marker / NS_PER_SECOND) * NS_PER_SECOND))
    require(all(abs(host_ns(stamp) - marker) <= tolerance
                for stamp in (queued_stamp, local_stamp, view_stamp, fixture_stamp))
            and all(int(stamp) == 0 or abs(int(stamp) - marker) <= tolerance for stamp in (local_cg, view_cg)),
            "Queue, monitor, input view and color callback do not carry the same event marker")
    require((queued_type, local_type, view_type) == ("10", "10", "10")
            and (queued_key, local_key, view_key, key, generation) == ("49", "49", "49", "49", "1")
            and all(value == window for value in (queued_window, local_window, local_native_window,
                                                  view_window, receiver_window)),
            "Expected one space key down in the same fixture window and input view")
    require((queued_repeat, queued_flags, queued_space, queued_unmodified) == ("0", "0", "1", "1")
            and (belongs, key_window, first, suspended, local_space, local_unmodified,
                 local_repeat, modal, local_flags) == ("1", "1", "1", "0", "1", "1", "0", "0", "0")
            and (view_suspended, view_space, view_unmodified, view_repeat, view_flags) == ("0", "1", "1", "0", "0"),
            "Key was repeated, modified or outside the active fixture view")
    geometry = list(map(float, (x, y, width, height)))
    require(min(int(window), int(display)) > 0 and min(geometry[2:]) > 0 and all(map(math.isfinite, geometry)),
            "Window geometry or display identity is invalid")
    return int(window), int(display), marker, begin, enqueued, dispatch, exit_at, geometry


def verify(output):
    process = json.loads((output / "process.json").read_text())
    require(process["returncode"] == 0 and process["timedOut"] is False, "Fixture did not exit normally")
    recorded_pid = process["pid"]
    require(type(recorded_pid) is int and recorded_pid > 0, "Invalid process receipt PID")
    raw = {name: (output / name).read_bytes() for name in RAW_FILES}
    digests = {name: hashlib.sha256(data).hexdigest() for name, data in raw.items()}
    require(digests == process["rawSHA256"], "Host log or Metal trace differs from the exit receipt")
    log = raw["host.log"].decode().splitlines()
    ordered_route = ("FIXTURE_LOCAL_CONTROL_QUEUE_V3", "FIXTURE_SPACE_LOCAL", "FIXTURE_SPACE_VIEW",
                     "FIXTURE_COLOR_KEY", "FIXTURE_LOCAL_CONTROL_EXIT")
    require(tuple(line.partition(" ")[0] for line in log if line.partition(" ")[0] in ordered_route)
            == ordered_route, "Queue, monitor, view, color change and self-exit must each appear once in order")

    def rows(prefix):
        return [line.removeprefix(prefix + " ") for line in log if line.startswith(prefix + " ")]

    def one(prefix):
        values = rows(prefix)
        require(len(values) == 1, f"Expected one {prefix}, found {len(values)}")
        return values[0]

    window, display, marker, begin, enqueued, dispatch, exit_at, geometry = read_route(rows, one, process)
    frames = [tuple(map(int, row.split())) for row in rows("FIXTURE_COLOR_FRAME")]
    color_key_line = next(index for index, line in enumerate(log) if line.startswith("FIXTURE_COLOR_KEY "))
    frame_lines = [index for index, line in enumerate(log) if line.startswith("FIXTURE_COLOR_FRAME ")]
    generations = [row[1] for row in frames]
    require(set(generations) == {0, 1} and generations == sorted(generations), "Expected exactly one color change")
    require(all(generation == int(line > color_key_line) for generation, line in zip(generations, frame_lines)),
            "Source frames contradict the color callback's position in the host log")
    for index, (commit, generation, x, y, *rgba) in enumerate(frames):
        require(commit == index and 0 <= x < 1024 and 0 <= y < 768 and tuple(rgba) == COLORS[generation],
                f"Invalid fixture pixel or commit sequence at frame {index}")
    first_changed = generations.index(1)

    metrics = json.loads(one("MAC_HOST_METRICS"))
    scheduler = json.loads(one("MAC_HOST_SCHEDULER"))
    trace = json.loads(raw["presented.json"])
    stage = trace["drawables"]
    columns = stage["columns"]
    require(len(columns) == len(set(columns)) and all(len(row) == len(columns) for row in stage["rows"]),
            "Metal trace column names or row lengths disagree")
    draws = [dict(zip(columns, row)) for row in stage["rows"]]
    positive = [row["presentedAt"] for row in draws if row["presentedAt"] > 0]
    require(trace["schema"] == "coastal-presented-times.v1" and trace["unit"] == "host seconds"
            and trace["clock"] == "CAMetalDrawable.presentedTime"
            and type(trace["pid"]) is int and trace["pid"] == recorded_pid
            and stage["clock"] == "Metal host seconds (Mach absolute time)" and stage["requestMode"] == "immediate"
            and trace["truncated"] is False and trace["firstRetainedCallbackIndex"] == 0
            and metrics["presenter"] == "metal-shared" and scheduler["displayId"] == display
            and stage["firstRetainedSubmissionIndex"] == 0 and len(draws) <= len(frames)
            and metrics["submittedFrames"] == stage["submittedDrawables"] == len(draws)
            and metrics["presentedFrames"] == trace["retainedCallbacks"] == trace["positiveCallbacks"] == len(positive)
            and Counter(positive) == Counter(trace["callbackOrderSeconds"]),
            "Metal drawables, callbacks, exit metrics or process identity disagree")
    previous_commit_end = 0
    for index, row in enumerate(draws):
        request_start, request_end, commit_start, commit_end, shown, callback = (
            row[field] for field in ("presentRequestBegin", "presentRequestReturn", "commitBegin",
                                     "commitReturn", "presentedAt", "presentedCallback"))
        require(row["commit"] == index and row["drawableID"] >= 0
                and all(map(math.isfinite, (request_start, request_end, commit_start, commit_end, shown, callback)))
                and 0 < request_start <= request_end <= commit_start <= commit_end
                and previous_commit_end <= request_start
                and shown >= 0 and callback >= 0 and (shown == 0 or commit_start <= shown <= callback)
                and (index < first_changed or request_start >= dispatch / NS_PER_SECOND),
                f"Invalid Metal submission or callback at frame {index}")
        previous_commit_end = commit_end
    baseline = [row for row in draws[:first_changed] if 0 < row["presentedAt"] <= begin / NS_PER_SECOND]
    changed = sorted((row for row in draws[first_changed:] if row["presentedAt"] > 0),
                     key=lambda row: row["presentedAt"])
    require(baseline and changed, "Expected both baseline and changed Metal presentations")
    earliest = changed[0]
    base = max(baseline, key=lambda row: row["presentedAt"])
    require(base["gpuCompleted"] is True and earliest["gpuCompleted"] is True,
            "GPU completion is missing for the baseline or first changed presentation")
    shown = earliest["presentedAt"]
    require(shown < exit_at / NS_PER_SECOND and (len(changed) == 1 or shown < changed[1]["presentedAt"])
            and all(row["presentedAt"] > 0 for row in draws[first_changed:] if row["commitBegin"] <= shown),
            "First changed presentation is ambiguous, after quit or has an earlier submission without a valid time")

    focus = [row.split() for row in rows("FIXTURE_SPACE_FOCUS")]
    before = [row for row in focus if host_ns(row[0]) <= begin]
    expected = [str(window), "1", "1", "1", "0", "0", "1"]
    require(before and before[-1][1:] == expected
            and all(row[1:] == expected for row in focus if begin < host_ns(row[0]) <= shown * NS_PER_SECOND),
            "Fixture lost focus between the queue and the first changed presentation")
    return {"pid": recorded_pid, "window": window, "display": display, "windowFramePoints": geometry,
            "syntheticEventMarkerNs": marker, "baseline": base, "firstChangedPresentation": earliest,
            "baselineXYRGBA": frames[base["commit"]][2:], "changedXYRGBA": frames[earliest["commit"]][2:],
            "enqueueToPresentationMs": [(shown - time / NS_PER_SECOND) * 1000 for time in (enqueued, begin)],
            "submittedDrawables": len(draws), "positivePresentations": len(positive), "rawSHA256": digests}


def run(output):
    output.mkdir(mode=0o700)
    data = output / "generated"
    subprocess.run([sys.executable, "-B", str(ROOT / "tests/macos_host_fixture_data.py"), str(data)], check=True)
    home = output / "home"
    temp = home / "tmp"
    temp.mkdir(mode=0o700, parents=True)
    env = {name: os.environ[name] for name in ("PATH", "LANG", "LC_CTYPE", "USER", "LOGNAME") if name in os.environ}
    env.update(HOME=str(home), CFFIXED_USER_HOME=str(home), TMPDIR=str(temp),
               COASTAL_FIXTURE_LOCAL_SPACE_CONTROL="1", COASTAL_PRESENTED_TRACE=str(output / "presented.json"))
    fixture = (ROOT / "build/CoastalHostFixture.app/Contents/MacOS/CoastalMacHost").resolve(strict=True)
    activator = ROOT / "build/macos_host/activate_input_fixture"
    command = [fixture, "--data-dir", data, "--skirmish-map", "Fixture.map", "--windowed", "--window-size", "640x480"]
    with (output / "host.log").open("xb", buffering=0) as log:
        with subprocess.Popen(command, cwd=output, env=env, stdout=log, stderr=subprocess.STDOUT,
                              start_new_session=True) as process:
            deadline = time.monotonic() + 15
            activation_returncode = None
            timed_out = False
            try:
                try:
                    activation = subprocess.run([activator, str(process.pid), fixture], stdout=log,
                                                stderr=subprocess.STDOUT, timeout=6)
                    activation_returncode = activation.returncode
                except (OSError, subprocess.TimeoutExpired) as error:
                    log.write(f"FIXTURE_ACTIVATION_FAILED {process.pid} {error}\n".encode())
                process.wait(timeout=max(0, deadline - time.monotonic()))
            except (subprocess.TimeoutExpired, KeyboardInterrupt):
                timed_out = True
                process.kill()
                process.wait()
            status = {"pid": process.pid, "returncode": process.returncode, "timedOut": timed_out,
                      "activationReturncode": activation_returncode}
    evidence = {name: (output / name).read_bytes() for name in RAW_FILES if (output / name).is_file()}
    status["rawSHA256"] = {name: hashlib.sha256(data).hexdigest() for name, data in evidence.items() if data}
    (output / "process.json").write_text(json.dumps(status) + "\n")
    require(activation_returncode == 0 and status["returncode"] == 0 and not timed_out
            and set(status["rawSHA256"]) == set(RAW_FILES),
            f"Fixture failed or left incomplete evidence. See {output / 'host.log'}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("mode", choices=("run", "verify"))
    parser.add_argument("directory", type=Path)
    args = parser.parse_args()
    output = args.directory.resolve()
    try:
        if args.mode == "run":
            run(output)
        else:
            print(json.dumps(verify(output), indent=2))
    except (OSError, ValueError, KeyError, TypeError, IndexError, subprocess.CalledProcessError) as error:
        parser.exit(1, f"{error}\n")


if __name__ == "__main__":
    main()
