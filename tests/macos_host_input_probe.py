#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""Run or independently verify one AppKit-queued space in the public fixture."""

import argparse
from collections import Counter
from dataclasses import dataclass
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
DRAWABLE_RECORDS = ("FIXTURE_DRAWABLE_CONFIG", "FIXTURE_DRAWABLE_FINAL", "FIXTURE_DRAWABLE_DISPLAY")
STARTUP_STAGES = ("main-entry", "opening-generated-session", "creating-appkit", "appkit-created",
                  "before-event-loop", "startup-active", "window-delegate-installed", "space-queued",
                  "event-loop-returned")
RESTORE_STAGES = ("hide-request", "did-hide", "restore-request", "did-unhide")
HIDDEN_NS = 150_000_000
STABLE_NS = 800_000_000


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
    require(0 < marker < launched <= stable <= created - STABLE_NS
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
    return int(window), int(display), marker, stable, begin, enqueued, dispatch, exit_at, geometry


@dataclass(frozen=True)
class RestoreState:
    stage: str
    time: int
    pid: int
    window: int
    display: int
    geometry: tuple
    hidden: bool
    ordered: bool
    active: bool
    key: bool
    first: bool
    suspended: bool
    modal: bool
    visible: bool
    frontmost: int

    @classmethod
    def read(cls, row):
        stage, stamp, pid, window, display, x, y, width, height, *flags, frontmost = row.split()
        require(len(flags) == 8 and all(value in ("0", "1") for value in flags),
                "Invalid hide or restore sample")
        return cls(stage, host_ns(stamp), int(pid), int(window), int(display),
                   tuple(map(float, (x, y, width, height))), *(value == "1" for value in flags),
                   int(frontmost))

    def owns_foreground(self):
        return (self.frontmost == self.pid and not self.hidden and self.ordered and self.active
                and self.key and self.first and not self.modal)

    def foreground(self):
        return self.owns_foreground() and not self.suspended and self.visible

    def fully_hidden(self):
        return (self.frontmost != self.pid and self.hidden and not self.ordered
                and not self.active and not self.key and not self.visible)


def restore_focus_starts(polls, unhidden_at, display):
    starts = []
    was_ready = False
    for state in polls:
        if state.time < unhidden_at:
            continue
        same_foreground = state.display == display and state.owns_foreground()
        require(not starts or same_foreground, "The fixture lost frontmost window or display ownership after unhide")
        ready = same_foreground and state.foreground()
        if ready and not was_ready:
            starts.append(state.time)
        was_ready = ready
    return starts


def verify_restore(rows, one, draws, pid, window, display, geometry, stable, begin, exit_at, first_changed):
    states = [RestoreState.read(row) for row in rows("FIXTURE_RESTORE_STATE")]
    stages = [state for state in states if state.stage != "poll"]
    milestones = len(RESTORE_STAGES)
    restorations = stages[milestones:]
    require(tuple(state.stage for state in stages[:milestones]) == RESTORE_STAGES and restorations
            and all(state.stage == "restored" for state in restorations),
            "Expected one AppKit hide, unhide and focused restoration in order")
    hide, did_hide, restore, did_unhide = stages[:milestones]
    restored = restorations[-1]
    require(0 < hide.time < did_hide.time < restore.time < did_unhide.time < restored.time == stable
            and hide.foreground() and hide.display == display and restore.fully_hidden(),
            "Hide and restore actions disagree with the AppKit notifications or focus samples")
    times = [state.time for state in states]
    require(times == sorted(times) and times[0] == hide.time and times[-1] == exit_at
            and all(state.pid == pid and state.window == window and state.display in (0, display)
                    and state.geometry == tuple(geometry) and state.frontmost >= 0 for state in states),
            "The fixture changed process, window, placement or display during hide and restore")

    polls = [state for state in states if state.stage == "poll"]
    require([state.time for state in restorations] == restore_focus_starts(polls, did_unhide.time, display)
            and all(state.foreground() and state.display == display for state in restorations),
            "Restored focus markers disagree with sampled windows")
    hidden_samples = [state for state in polls if did_hide.time <= state.time <= restore.time]
    hidden = next((state for state in hidden_samples if state.fully_hidden()), None)
    require(hidden is not None and restore.time - hidden.time >= HIDDEN_NS
            and hidden_samples[-1].time == restore.time
            and all(state.fully_hidden() for state in hidden_samples if state.time >= hidden.time),
            "The fixture did not remain hidden at the sampled points before requesting restore")
    focused = [state for state in polls if restored.time <= state.time <= exit_at]
    require(restored.foreground() and restored.display == display and focused
            and focused[0].time == restored.time and focused[-1].time == exit_at
            and all(state.foreground() and state.display == display for state in focused),
            "The restored window or display lost foreground focus at a sampled point")

    observed, submission, commit, drawable, presented, callback = one("FIXTURE_RESTORE_BASELINE").split()
    observed = host_ns(observed)
    submission, commit, drawable = map(int, (submission, commit, drawable))
    action, activating_pid, started, returned = one("FIXTURE_RESTORE_ACTIVATION").split()
    started, returned = map(host_ns, (started, returned))
    require(int(activating_pid) == pid and action in ("requested", "already-active")
            and did_unhide.time <= started <= returned <= observed
            and (action == "already-active" or started <= restored.time)
            and not rows("FIXTURE_RESTORE_ACTIVATION_FAILED"),
            "Foreground activation disagrees with AppKit unhide, the restored focus sample or the process")
    require(stable + STABLE_NS <= observed <= begin < exit_at and 0 <= submission < len(draws),
            "The restore baseline was not observed before queueing the input")
    require(any(stable + STABLE_NS <= state.time <= observed for state in focused),
            "The restored window had no stable foreground sample when the input was queued")
    base = draws[submission]
    shown, received = base["presentedAt"], base["presentedCallback"]
    require(base["commit"] == commit and 0 <= commit < first_changed and base["drawableID"] == drawable
            and base["gpuCompleted"] is True and 0 < base["gpuCallback"] <= observed / NS_PER_SECOND
            and stable / NS_PER_SECOND < base["presentRequestBegin"] <= shown <= received <= observed / NS_PER_SECOND
            and all(abs(host_ns(stamp) - round(value * NS_PER_SECOND)) <=
                    max(1, math.ceil(math.ulp(value) * NS_PER_SECOND))
                    for stamp, value in ((presented, shown), (callback, received))),
            "The pre-input baseline does not match an actual post-restore Metal presentation")
    return base, {"hideRequestedAtNs": hide.time, "didHideAtNs": did_hide.time,
                  "hiddenSampleAtNs": hidden.time, "restoreRequestedAtNs": restore.time,
                  "didUnhideAtNs": did_unhide.time, "foregroundActivationAction": action,
                  "foregroundActivationStartedAtNs": started, "foregroundActivationReturnedAtNs": returned,
                  "restoredForegroundSampleAtNs": restored.time,
                  "baselineObservedAtNs": observed, "baselineSubmission": submission,
                  "restoredForegroundSamples": len(focused)}


def read_drawable_comparison(one, requested, display, metrics, scheduler, changed):
    setting, adopted, cpu_slots, queue_capacity, device, sync, transaction = map(
        int, one("FIXTURE_DRAWABLE_CONFIG").split())
    final, width, height, final_sync, final_transaction = map(int, one("FIXTURE_DRAWABLE_FINAL").split())
    display_id, scale, mode_width, mode_height, pixel_width, pixel_height, refresh = (
        one("FIXTURE_DRAWABLE_DISPLAY").split())
    scale, refresh = float(scale), float(refresh)
    mode_size = [int(mode_width), int(mode_height)]
    pixel_size = [int(pixel_width), int(pixel_height)]
    viewport = [metrics["viewportWidth"], metrics["viewportHeight"]]
    refresh_interval = scheduler["requestedIntervalNs"]
    require(requested in (2, 3) and requested == setting == adopted == final,
            "Metal layer drawable limit disagrees with the requested comparison setting")
    require(cpu_slots == queue_capacity == 3 and device > 0 and sync == final_sync == 1
            and transaction == final_transaction == 0,
            "CPU slots, command queue capacity or Metal display settings differed from the fixture controls")
    require(int(display_id) == display and min(width, height, *mode_size, *pixel_size) > 0
            and math.isfinite(scale) and scale > 0 and math.isfinite(refresh) and refresh >= 0
            and viewport == [1024, 768] and scheduler["source"] == "cv-display-link"
            and type(refresh_interval) is int and refresh_interval > 0,
            "The fixture viewport, display mode or display clock disagrees with the comparison controls")
    gpu_start, gpu_end, gpu_callback = (changed[key] for key in ("gpuStart", "gpuEnd", "gpuCallback"))
    require(all(map(math.isfinite, (gpu_start, gpu_end, gpu_callback)))
            and 0 < changed["commitBegin"] <= gpu_start < gpu_end <= gpu_callback
            and gpu_end <= changed["presentedAt"], "Invalid GPU timestamps for the first changed presentation")
    return {"requestedMaximumDrawables": requested, "adoptedMaximumDrawables": adopted,
            "exitMaximumDrawables": final, "cpuBufferSlots": cpu_slots, "commandQueueCapacity": queue_capacity,
            "metalDeviceRegistryID": device, "displaySyncEnabled": bool(sync),
            "presentsWithTransaction": bool(transaction), "sourceViewportPixels": viewport,
            "drawablePixels": [width, height], "backingScaleFactor": scale, "displayModeSize": mode_size,
            "displayModePixels": pixel_size, "displayModeRefreshHz": refresh,
            "displayClockSource": scheduler["source"], "requestedIntervalNs": refresh_interval,
            "gpuEndToPresentedMs": (changed["presentedAt"] - gpu_end) * 1000}


def verify(output, hide_and_restore=False, maximum_drawables=None):
    process = json.loads((output / "process.json").read_text())
    require(process["returncode"] == 0 and process["timedOut"] is False, "Fixture did not exit normally")
    require(process.get("hideAndRestore", False) is hide_and_restore,
            "The recorded mode does not match the --hide-and-restore flag")
    require(process.get("maximumDrawables") == maximum_drawables,
            "The recorded drawable limit does not match the --maximum-drawables flag")
    if hide_and_restore:
        require(process.get("restoreActivationReturncode") == 0, "The restore activation helper did not succeed")
    recorded_pid = process["pid"]
    require(type(recorded_pid) is int and recorded_pid > 0, "Invalid process receipt PID")
    raw = {name: (output / name).read_bytes() for name in RAW_FILES}
    digests = {name: hashlib.sha256(data).hexdigest() for name, data in raw.items()}
    require(digests == process["rawSHA256"], "Host log or Metal trace differs from the exit receipt")
    log = raw["host.log"].decode().splitlines()
    ordered_route = ("FIXTURE_LOCAL_CONTROL_QUEUE_V3", "FIXTURE_SPACE_LOCAL", "FIXTURE_SPACE_VIEW",
                     "FIXTURE_COLOR_KEY", "FIXTURE_LOCAL_CONTROL_EXIT")
    if hide_and_restore:
        ordered_route = ("FIXTURE_RESTORE_ACTIVATION", "FIXTURE_RESTORE_BASELINE", *ordered_route)
    require(tuple(line.partition(" ")[0] for line in log if line.partition(" ")[0] in ordered_route)
            == ordered_route, "The required baseline, input route or self-exit is missing or out of order")

    def rows(prefix):
        return [line.removeprefix(prefix + " ") for line in log if line.startswith(prefix + " ")]

    def one(prefix):
        values = rows(prefix)
        require(len(values) == 1, f"Expected one {prefix}, found {len(values)}")
        return values[0]

    if maximum_drawables is None:
        require(not any(rows(prefix) for prefix in DRAWABLE_RECORDS),
                "Unexpected drawable-comparison evidence without --maximum-drawables")
    window, display, marker, stable, begin, enqueued, dispatch, exit_at, geometry = read_route(rows, one, process)
    if not hide_and_restore:
        require(not rows("FIXTURE_RESTORE_STATE") and not rows("FIXTURE_RESTORE_BASELINE"),
                "Unexpected hide-and-restore evidence in an ordinary input sample")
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
            and stage["firstRetainedSubmissionIndex"] == 0
            and metrics["submittedFrames"] == stage["submittedDrawables"] == len(draws)
            and metrics["presentedFrames"] == trace["retainedCallbacks"] == trace["positiveCallbacks"] == len(positive)
            and Counter(positive) == Counter(trace["callbackOrderSeconds"]),
            "Metal drawables, callbacks, exit metrics or process identity disagree")
    previous_commit_end = 0
    previous_source = -1
    for index, row in enumerate(draws):
        source = row["commit"]
        request_start, request_end, commit_start, commit_end, shown, callback = (
            row[field] for field in ("presentRequestBegin", "presentRequestReturn", "commitBegin",
                                     "commitReturn", "presentedAt", "presentedCallback"))
        require(type(source) is int and 0 <= source < len(frames)
                and (source in (previous_source, previous_source + 1) if hide_and_restore else source == index)
                and row["drawableID"] >= 0
                and all(map(math.isfinite, (request_start, request_end, commit_start, commit_end, shown, callback)))
                and 0 < request_start <= request_end <= commit_start <= commit_end
                and previous_commit_end <= request_start
                and shown >= 0 and callback >= 0 and (shown == 0 or commit_start <= shown <= callback)
                and (source < first_changed or request_start >= dispatch / NS_PER_SECOND),
                f"Invalid Metal submission or callback at frame {index}")
        previous_commit_end = commit_end
        previous_source = source
    baseline = [row for row in draws if row["commit"] < first_changed
                and 0 < row["presentedAt"] <= begin / NS_PER_SECOND]
    changed_drawables = [(index, row) for index, row in enumerate(draws) if row["commit"] >= first_changed]
    changed = sorted(((index, row) for index, row in changed_drawables if row["presentedAt"] > 0),
                     key=lambda submission: submission[1]["presentedAt"])
    require(baseline and changed, "Expected both baseline and changed Metal presentations")
    first_changed_submission, earliest = changed[0]
    restore_result = None
    if hide_and_restore:
        base, restore_result = verify_restore(rows, one, draws, recorded_pid, window, display, geometry,
                                              stable, begin, exit_at, first_changed)
        restore_result["firstChangedSubmission"] = first_changed_submission
    else:
        base = max(baseline, key=lambda row: row["presentedAt"])
    require(base["gpuCompleted"] is True and earliest["gpuCompleted"] is True,
            "GPU completion is missing for the baseline or first changed presentation")
    shown = earliest["presentedAt"]
    require(shown < exit_at / NS_PER_SECOND and (len(changed) == 1 or shown < changed[1][1]["presentedAt"])
            and all(row["presentedAt"] > 0 for _, row in changed_drawables if row["commitBegin"] <= shown),
            "First changed presentation is ambiguous, after quit or has an earlier submission without a valid time")

    focus = [row.split() for row in rows("FIXTURE_SPACE_FOCUS")]
    before = [row for row in focus if host_ns(row[0]) <= begin]
    expected = [str(window), "1", "1", "1", "0", "0", "1"]
    require(before and before[-1][1:] == expected
            and all(row[1:] == expected for row in focus if begin < host_ns(row[0]) <= shown * NS_PER_SECOND),
            "Fixture lost focus between the queue and the first changed presentation")
    result = {"pid": recorded_pid, "window": window, "display": display, "windowFramePoints": geometry,
              "syntheticEventMarkerNs": marker, "baseline": base, "firstChangedPresentation": earliest,
              "baselineXYRGBA": frames[base["commit"]][2:], "changedXYRGBA": frames[earliest["commit"]][2:],
              "enqueueToPresentationMs": [(shown - time / NS_PER_SECOND) * 1000 for time in (enqueued, begin)],
              "submittedDrawables": len(draws), "positivePresentations": len(positive), "rawSHA256": digests}
    if restore_result is not None:
        result["hideAndRestore"] = restore_result
    if maximum_drawables is not None:
        comparison = read_drawable_comparison(one, maximum_drawables, display, metrics, scheduler, earliest)
        executable_digest = process["fixtureExecutableSHA256"]
        data_digest = hashlib.sha256((output / "generated/fixture.mix").read_bytes()).hexdigest()
        require(re.fullmatch(r"[0-9a-f]{64}", executable_digest)
                and process["fixtureExecutableSHA256After"] == executable_digest
                and data_digest == process["fixtureDataSHA256"],
                "Fixture executable identity or generated data differs from the comparison receipt")
        comparison.update(fixtureExecutableSHA256=executable_digest, fixtureDataSHA256=data_digest)
        result["drawableComparison"] = comparison
    return result


def activate(activator, process, fixture, log, timeout, *, restoring=False):
    command = [activator, str(process.pid), fixture]
    label = "FIXTURE_ACTIVATION"
    if restoring:
        command.append("--after-unhide")
        label = "FIXTURE_RESTORE_ACTIVATION"
    try:
        return subprocess.run(command, stdout=log, stderr=subprocess.STDOUT, timeout=timeout).returncode
    except (OSError, subprocess.TimeoutExpired) as error:
        log.write(f"{label}_FAILED {process.pid} {error}\n".encode())
        return None


def wait_for_unhide(path, process, deadline):
    expected_pid = str(process.pid).encode()
    requested = False
    with path.open("rb") as stream:
        while process.poll() is None and time.monotonic() < deadline:
            position = stream.tell()
            line = stream.readline()
            if not line.endswith(b"\n"):
                stream.seek(position)
                time.sleep(0.025)
                continue
            fields = line.split(maxsplit=4)
            if len(fields) < 4 or fields[0] != b"FIXTURE_RESTORE_STATE" or fields[3] != expected_pid:
                continue
            if fields[1] == b"restore-request":
                requested = True
            elif requested and fields[1] == b"did-unhide":
                return True
    return False


def run(output, hide_and_restore=False, maximum_drawables=None):
    output.mkdir(mode=0o700)
    data = output / "generated"
    subprocess.run([sys.executable, "-B", str(ROOT / "tests/macos_host_fixture_data.py"), str(data)], check=True)
    home = output / "home"
    temp = home / "tmp"
    temp.mkdir(mode=0o700, parents=True)
    env = {name: os.environ[name] for name in ("PATH", "LANG", "LC_CTYPE", "USER", "LOGNAME") if name in os.environ}
    env.update(HOME=str(home), CFFIXED_USER_HOME=str(home), TMPDIR=str(temp),
               COASTAL_FIXTURE_LOCAL_SPACE_CONTROL="1", COASTAL_PRESENTED_TRACE=str(output / "presented.json"))
    if hide_and_restore:
        env["COASTAL_FIXTURE_HIDE_AND_RESTORE"] = "1"
    if maximum_drawables is not None:
        env["COASTAL_FIXTURE_MAX_DRAWABLES"] = str(maximum_drawables)
    fixture = (ROOT / "build/CoastalHostFixture.app/Contents/MacOS/CoastalMacHost").resolve(strict=True)
    activator = ROOT / "build/macos_host/activate_input_fixture"
    identities = {}
    if maximum_drawables is not None:
        identities = {"fixtureExecutableSHA256": hashlib.sha256(fixture.read_bytes()).hexdigest(),
                      "fixtureDataSHA256": hashlib.sha256((data / "fixture.mix").read_bytes()).hexdigest()}
    command = [fixture, "--data-dir", data, "--skirmish-map", "Fixture.map", "--windowed", "--window-size", "640x480"]
    with (output / "host.log").open("xb", buffering=0) as log:
        with subprocess.Popen(command, cwd=output, env=env, stdout=log, stderr=subprocess.STDOUT,
                              start_new_session=True) as process:
            deadline = time.monotonic() + 15
            activation_returncode = None
            restore_activation_returncode = None
            timed_out = False
            try:
                activation_returncode = activate(activator, process, fixture, log, timeout=6)
                if hide_and_restore and activation_returncode == 0:
                    if wait_for_unhide(output / "host.log", process, deadline):
                        restore_activation_returncode = activate(activator, process, fixture, log,
                                                                 timeout=min(6, max(0, deadline - time.monotonic())),
                                                                 restoring=True)
                    else:
                        log.write(f"FIXTURE_RESTORE_ACTIVATION_FAILED {process.pid} No matching AppKit unhide\n".encode())
                process.wait(timeout=max(0, deadline - time.monotonic()))
            except (subprocess.TimeoutExpired, KeyboardInterrupt):
                timed_out = True
                process.kill()
                process.wait()
            status = {"pid": process.pid, "returncode": process.returncode, "timedOut": timed_out,
                      "activationReturncode": activation_returncode}
            if hide_and_restore:
                status["hideAndRestore"] = True
                status["restoreActivationReturncode"] = restore_activation_returncode
    if identities:
        status.update(maximumDrawables=maximum_drawables, **identities)
        status["fixtureExecutableSHA256After"] = (
            hashlib.sha256(fixture.read_bytes()).hexdigest() if fixture.is_file() else None)
    evidence = {name: (output / name).read_bytes() for name in RAW_FILES if (output / name).is_file()}
    status["rawSHA256"] = {name: hashlib.sha256(data).hexdigest() for name, data in evidence.items() if data}
    (output / "process.json").write_text(json.dumps(status) + "\n")
    require(activation_returncode == 0 and status["returncode"] == 0 and not timed_out
            and (not hide_and_restore or restore_activation_returncode == 0)
            and set(status["rawSHA256"]) == set(RAW_FILES),
            f"Fixture failed or left incomplete evidence. See {output / 'host.log'}")
    if identities:
        require(status["fixtureExecutableSHA256After"] == identities["fixtureExecutableSHA256"],
                "The fixture executable changed during the measurement")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("mode", choices=("run", "verify"))
    parser.add_argument("directory", type=Path)
    parser.add_argument("--hide-and-restore", action="store_true",
                        help="measure or verify input after one AppKit hide and restore")
    parser.add_argument("--maximum-drawables", type=int, choices=(2, 3),
                        help="measure or verify an explicit fixture Metal drawable limit")
    args = parser.parse_args()
    output = args.directory.resolve()
    try:
        if args.mode == "run":
            run(output, args.hide_and_restore, args.maximum_drawables)
        else:
            print(json.dumps(verify(output, args.hide_and_restore, args.maximum_drawables), indent=2))
    except (OSError, ValueError, KeyError, TypeError, IndexError, subprocess.CalledProcessError) as error:
        parser.exit(1, f"{error}\n")


if __name__ == "__main__":
    main()
