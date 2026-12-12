"""Stress suite: one scenario per run, chosen by parameter.

Each scenario pushes the recorder in one way, checks that it keeps working, and
flags growth in its memory, threads and file descriptors.
"""
from __future__ import annotations

import json
import math
import pathlib
import random
import re
import shutil
import subprocess
import threading
from concurrent.futures import ThreadPoolExecutor
import time
from datetime import timedelta
from typing import Callable

import psutil

from revere_harness import clips as real_clips, growth, net, probe, sandbox
from revere_harness.api import Api, ApiError, gaps, utcnow
from revere_harness.camera import CameraSpec, FakeCamera
from revere_harness.lanes import LanePoller
from revere_harness.recorder import Recorder
from revere_harness.steps import Run

STORM_DOWN = 30.0        # longer than the recorder's dead-stream timeout, so every stream restarts
RECOVERY_TIMEOUT = 120.0
# Every camera streams this long between one drop and the next. The recorder waits longer to restart a camera whose
# sessions are shorter than its 60 s long-session mark (2, 4, 8 ... up to 60 s), so a storm that dropped sooner would measure
# that wait growing instead of how fast cameras reconnect.
STORM_STREAM = 65.0
# What a picture at a recorded time may take: an app that asks for one gives up at 6 s, a plugin asks the recorder for at
# least 10 s whatever it passes and answers nothing after that, and this run gives up on a request at 20 s.
APP_WAIT_S = 6.0
PLUGIN_FLOOR_S = 10.0
REQUEST_CAP_S = 20.0
# The disk_full test disk: room for at least one camera, never all of them. The recorder asks for the camera's whole
# recording file and its picture files up front: 113 to 163 MB a camera at the defaults (measured Dec 2026). 96 MB fit
# none, so nothing was left to check that the cameras that fit keep recording.
DISK_MB = 320
ADD_WORKERS = 4          # cameras added at once; the recorder measures this many in parallel
SLOW_ADD_SECONDS = 10.0  # a camera taking longer than this to add (counting one worker's share) is worth saying so
SETTLE_SECONDS = 10.0     # after the last camera is removed, before the recorder is judged to be at rest
MIN_CYCLES = 3           # growth is judged at the quiet moment after each cycle and needs three, however short the run
# The files the recorder holds open for one camera's event pictures once it has them: the picture file and its index,
# twice each, and the index's two journal files. 6 as measured, with a little room.
PICTURE_STORE_FDS = 8.0


def _open_files(pid: int) -> list[str]:
    """The paths of the regular files a process holds open; none for a process that is gone or can't be read."""
    try:
        return [f.path for f in psutil.Process(pid).open_files()]
    except (psutil.Error, OSError):
        return []


class _PictureStores:
    """Notes when the recorder first opens each camera's event-picture file.

    The file is made with the camera's recording, but the recorder opens it, for good, only when the camera's first
    event picture is due: minutes into a run, at a moment the footage decides. That is a one-time rise in its open
    files, not growth, so the growth check is told when it happened (growth.without_steps).
    """

    def __init__(self, open_files: Callable[[], list[str]], clock: Callable[[], float], interval: float = 1.0):
        self._open_files = open_files
        self._clock = clock
        self._interval = interval
        self._seen: dict[str, float] = {}
        self._lock = threading.Lock()
        self._stop = threading.Event()
        self._thread: threading.Thread | None = None

    def look(self) -> None:
        names = {pathlib.PurePath(path).name for path in self._open_files() if path.endswith(".pics")}
        now = self._clock()
        with self._lock:
            for name in names:
                self._seen.setdefault(name, now)

    def steps(self) -> list[tuple[float, float]]:
        """One (time on the given clock, open files allowed for it) for each file seen open so far."""
        with self._lock:
            return [(at, PICTURE_STORE_FDS) for at in sorted(self._seen.values())]

    def start(self) -> None:
        self._thread = threading.Thread(target=self._run, daemon=True)
        self._thread.start()

    def _run(self) -> None:
        while not self._stop.is_set():
            self.look()
            self._stop.wait(self._interval)

    def stop(self) -> None:
        self._stop.set()
        if self._thread is not None:
            self._thread.join(self._interval + 2.0)


class _Rig:
    """The cameras and recorder of one run, and what is known about them."""

    def __init__(self, run: Run, ctx: object):
        self.run = run
        self.ctx = ctx
        self.cams: list[FakeCamera] = []
        self.recorder: Recorder | None = None
        self.api: Api | None = None
        self.ids: dict[str, str] = {}
        # When the scenario's load began, on the sampler's clock; growth is judged from here, not from the set-up.
        self.load_started: float | None = None
        # When the part judged for growth ended, if before the run's end: a scenario that then adds a load of its own
        # on purpose (an export) reports that load's memory itself.
        self.load_ended: float | None = None
        self.settled_times: list[float] = []  # quiet moments of a scenario whose load rises and falls
        self.growth_min_seconds = 75.0
        self.lanes: LanePoller | None = None
        self.picture_stores: _PictureStores | None = None

    @property
    def names(self) -> list[str]:
        return list(self.ids)

    def need_recorder(self) -> None:
        if self.api is None:
            self.run.skip("recorder did not start")

    def need_recording(self) -> None:
        self.need_recorder()
        if not self.ids:
            self.run.skip("no camera is recording")

    def start_cameras(self, count: int, real_footage: bool = False, first_audio: str = "none") -> None:
        params = self.ctx.params
        width, height = (int(v) for v in params["resolution"].split("x"))
        with self.run.step(f"start {count} cameras"):
            failed = []
            specs = [CameraSpec(name=f"cam{index:03d}", index=index, video="h264" if index % 2 else "h265",
                                width=width, height=height, fps=params["fps"], bitrate_kbps=params["bitrate_kbps"])
                     for index in range(1, count + 1)]
            specs[0].audio = first_audio
            if real_footage and not real_clips.assign(specs, [s.name for s in specs], {"real_clips": True}, self.ctx.reporter.note):
                self.ctx.reporter.note("FINDING: no real clips, so the cameras show the test picture, which compresses far "
                                       "below the set bitrate: the run's recordings are much smaller than a real camera's")
            for spec in specs:
                cam = FakeCamera(spec, self.ctx.out_dir / "cameras")
                cam.on_fault = self.ctx.reporter.fault
                try:
                    cam.start()
                    self.cams.append(cam)
                except Exception as exc:
                    failed.append(f"{spec.name}: {exc}")
            for cam in self.cams:
                # Every camera is sampled and kept in resources.csv; the live view shows one combined card.
                self.ctx.sampler.watch(cam.spec.name, cam.pid, group="Fake cameras")
            self.run.check(not failed, f"{len(self.cams)} of {count} cameras started; failures: {failed[:5]}")

    def start_recorder(self, small_disk: bool = False) -> None:
        recorder = Recorder(self.ctx.revere_dir, self.ctx.out_dir / "recorder")
        if small_disk:
            with self.run.step(f"mount a {DISK_MB} MB data directory"):
                recorder.data_dir.mkdir(parents=True, exist_ok=True)
                subprocess.run(["mount", "-t", "tmpfs", "-o", f"size={DISK_MB}m", "tmpfs", str(recorder.data_dir)],
                               check=True, capture_output=True, text=True)
            # Without the small disk every camera would pre-allocate its file on the real one.
            if self.run.results[-1].status != "passed":
                return
        with self.run.step("recorder starts headless"):
            if small_disk:
                total_mb = shutil.disk_usage(recorder.data_dir).total / 2**20
                self.run.check(0.9 * DISK_MB <= total_mb <= 1.1 * DISK_MB,
                               f"the data directory holds {total_mb:.0f} MB, not the {DISK_MB} MB test disk; "
                               "the recorder was not started")
            recorder.start()
            self.recorder = recorder
            self.ctx.sampler.watch("recorder", recorder.pid)
            pid = recorder.pid
            self.picture_stores = _PictureStores(lambda: _open_files(pid), self.ctx.sampler.elapsed)
            self.picture_stores.start()
            self.api = Api(recorder.API, recorder.token())

    def add_all(self, retention_days: float = 0.1) -> None:
        with self.run.step(f"recorder starts recording {len(self.cams)} cameras"):
            self.need_recorder()
            failed = []
            started = time.monotonic()
            done = 0
            lock = threading.Lock()

            def add(cam) -> None:
                nonlocal done
                spec = cam.spec
                try:
                    camera_id = self.api.add_camera(spec.name, spec.username, spec.password,
                                                    retention_days=retention_days)["camera_id"]
                except ApiError as exc:
                    camera_id, error = None, f"{spec.name}: {exc}"
                else:
                    error = None
                # Each add waits while the recorder probes the camera, so many cameras take minutes: say where it is.
                with lock:
                    if camera_id is not None:
                        self.ids[spec.name] = camera_id
                    else:
                        failed.append(error)
                    done += 1
                    each = (time.monotonic() - started) / done
                    slow = " (slow: the recorder is busy)" if each * ADD_WORKERS > SLOW_ADD_SECONDS else ""
                    self.ctx.reporter.progress(f"added {done} of {len(self.cams)} cameras, one every {each:.0f} s{slow}")

            # The recorder measures several cameras at once, so adding them one by one is not needed.
            with ThreadPoolExecutor(max_workers=ADD_WORKERS) as pool:
                list(pool.map(add, self.cams))
            self.ids = {cam.spec.name: self.ids[cam.spec.name] for cam in self.cams if cam.spec.name in self.ids}
            self.ctx.reporter.note(f"added {len(self.ids)} of {len(self.cams)} cameras in {time.monotonic() - started:.0f} s")
            self.run.check(not failed, f"{len(self.ids)} of {len(self.cams)} cameras added; failures: {failed[:5]}")
            # From here on the recorder's view of each camera goes to the events, for the page's lanes.
            if self.ids:
                self.follow_cameras(list(self.ids))

    def wait_receiving(self, names: list[str], timeout: float) -> tuple[list[str], float]:
        """Returns (cameras still not receiving, seconds waited)."""
        started = time.monotonic()
        while True:
            by_name = {c["camera_name"]: c for c in self.api.cameras()}
            missing = [n for n in names if not by_name.get(n, {}).get("receiving_video")]
            waited = time.monotonic() - started
            if not missing or waited >= timeout:
                return missing, waited
            self.ctx.reporter.progress(f"{len(names) - len(missing)} of {len(names)} cameras receiving video, waited {waited:.0f} s of up to {timeout:.0f}")
            time.sleep(2)

    def wait_recording(self, names: list[str], timeout: float) -> tuple[list[str], float]:
        """Returns (cameras whose recording is not advancing, seconds waited).

        The camera list can say a camera is receiving video while its stream is still
        being restarted, so this looks at what was actually recorded: the newest
        segment must end within the last few seconds.
        """
        started = time.monotonic()
        while True:
            now = utcnow()
            stale = []
            for name in names:
                segments = self.api.contents(self.ids[name], now - timedelta(hours=2), now)
                if not segments or (now - segments[-1][1]).total_seconds() > 5:
                    stale.append(name)
            waited = time.monotonic() - started
            if not stale or waited >= timeout:
                return stale, waited
            self.ctx.reporter.progress(f"{len(names) - len(stale)} of {len(names)} cameras recording again, waited {waited:.0f} s of up to {timeout:.0f}")
            time.sleep(2)

    def all_receiving(self) -> None:
        with self.run.step("all cameras are receiving video"):
            self.need_recording()
            missing, waited = self.wait_receiving(self.names, RECOVERY_TIMEOUT)
            self.run.check(not missing, f"not receiving after {waited:.0f} s: {missing}")
            self.ctx.reporter.note(f"all {len(self.names)} cameras receiving after {waited:.0f} s")

    def health(self) -> dict:
        by_name = {c["camera_name"]: c for c in self.api.cameras()}
        entries = [by_name.get(n, {}) for n in self.names]
        return {
            "not_receiving": [n for n, c in zip(self.names, entries) if not c.get("receiving_video")],
            "failed": [n for n, c in zip(self.names, entries) if c.get("stream_failed")],
            "lagging": [n for n, c in zip(self.names, entries) if (c.get("ingest_lag") or {}).get("lagging")],
            "max_lag_ms": max([(c.get("ingest_lag") or {}).get("lag_ms", 0) for c in entries] or [0]),
        }

    def finish(self) -> None:
        """The checks every scenario ends with."""
        with self.run.step("recorder is still running"):
            self.need_recorder()
            self.run.check(self.recorder.proc.poll() is None,
                           f"the recorder exited with code {self.recorder.proc.returncode}")
        with self.run.step("no resource growth in the recorder"):
            self.need_recorder()
            # A short run is still warming up; its second half says nothing about growth.
            if self.settled_times:
                # The load rises and falls by design: judge the quiet moments, not the climb in between.
                results = growth.analyse_settled(self.ctx.sampler.rows("recorder"), self.settled_times)
            else:
                rows = self.ctx.sampler.rows("recorder")
                if self.load_ended is not None:
                    rows = [r for r in rows if r.get("time", 0) <= self.load_ended]
                steps = {"fds": self.picture_stores.steps()} if self.picture_stores is not None else None
                results = growth.analyse(rows, min_seconds=self.growth_min_seconds, since=self.load_started, steps=steps)
            if not results:
                if self.settled_times:
                    self.run.skip(f"run too short to judge growth (needs at least 3 add/remove cycles, had {len(self.settled_times)})")
                else:
                    self.run.skip(f"run too short to judge growth (needs at least {2 * self.growth_min_seconds:.0f} s of load)")
            flagged = []
            for result in results:
                text = growth.describe("recorder", result)
                if result["flagged"]:
                    flagged.append(text)
                    self.ctx.reporter.note("FINDING: " + text)
                else:
                    self.ctx.reporter.note(text)
            self.run.check(not flagged, "; ".join(flagged))
        with self.run.step("recorder stops cleanly"):
            self.need_recorder()
            code = self.recorder.stop()
            self.run.check(code == 0, f"the recorder exited with code {code}")

    def follow_cameras(self, names: list[str]) -> None:
        """Write the recorder's view of these cameras to the events (and of any added later with lanes.add)."""
        if self.lanes is None:
            self.lanes = LanePoller(self.api, names, self.ctx.reporter.streams)
            self.lanes.start()
        else:
            for name in names:
                self.lanes.add(name)

    def stop_everything(self) -> None:
        if self.lanes is not None:
            self.lanes.stop()
        if self.picture_stores is not None:
            self.picture_stores.stop()
        if self.recorder is not None:
            try:
                self.recorder.stop()
            except Exception:
                pass
        for cam in self.cams:
            try:
                cam.stop()
            except Exception:
                pass


def run(run: Run, ctx: object) -> None:
    params = ctx.params
    scenario = params["scenario"]
    seconds = float(params["minutes"]) * 60
    rig = _Rig(run, ctx)
    try:
        # A step records its failure instead of raising, so each of these is checked before going on:
        # nothing below may run outside the sandbox or without its own network.
        with run.step("sandbox hides host processes"):
            sandbox.guard()
        if run.results[-1].status != "passed":
            return
        with run.step("bridge is up"):
            net.setup_bridge()
        if run.results[-1].status != "passed":
            return
        ctx.reporter.note(f"scenario {scenario}: " + ", ".join(f"{k} {v}" for k, v in params.items() if k != "scenario"))

        if scenario in ("many_cameras", "soak"):
            rig.start_cameras(params["cameras"])
            rig.start_recorder()
            rig.add_all()
            rig.all_receiving()
            _stay_healthy(rig, seconds)
        elif scenario == "reconnect_storm":
            rig.start_cameras(params["cameras"])
            rig.start_recorder()
            rig.add_all()
            rig.all_receiving()
            _reconnect_storm(rig, seconds)
        elif scenario == "add_remove":
            rig.start_cameras(params["cameras"])
            rig.start_recorder()
            _add_remove(rig, seconds)
        elif scenario == "api_hammer":
            rig.start_cameras(2)
            rig.start_recorder()
            rig.add_all()
            rig.all_receiving()
            _api_hammer(rig, seconds, params["clients"])
        elif scenario == "disk_full":
            rig.start_cameras(max(3, params["cameras"]))
            rig.start_recorder(small_disk=True)
            _disk_full(rig)
        elif scenario == "still_sweep":
            rig.start_cameras(params["cameras"])
            rig.start_recorder()
            rig.add_all()
            rig.all_receiving()
            _still_sweep(rig, seconds, params)
        elif scenario == "export_load":
            # An export's cost is in bytes: the test picture compresses to a small part of the set bitrate, so real
            # footage is played where there is some. The exported camera has sound, as most real ones do.
            rig.start_cameras(params["cameras"], real_footage=True, first_audio="aac")
            rig.start_recorder()
            rig.add_all()
            rig.all_receiving()
            _export_load(rig, seconds, params)
        rig.finish()
    finally:
        rig.stop_everything()


def _stay_healthy(rig: _Rig, seconds: float) -> None:
    run, ctx = rig.run, rig.ctx
    with run.step(f"recording stays healthy for {seconds / 60:g} minutes"):
        rig.need_recording()
        started = time.monotonic()
        rig.load_started = rig.ctx.sampler.elapsed()
        checks, bad, lagging_checks, worst_lag, snapped, last_note = 0, {}, 0, 0, False, 0.0
        while time.monotonic() - started < seconds:
            time.sleep(min(15.0, max(0.0, seconds - (time.monotonic() - started))))
            state = rig.health()
            checks += 1
            for name in state["not_receiving"] + state["failed"]:
                bad[name] = bad.get(name, 0) + 1
            lagging_checks += 1 if state["lagging"] else 0
            worst_lag = max(worst_lag, state["max_lag_ms"])
            elapsed = time.monotonic() - started
            if elapsed - last_note >= 60:
                last_note = elapsed
                ctx.reporter.note(f"{elapsed / 60:.1f} min: {len(rig.names) - len(state['not_receiving'])} of "
                                  f"{len(rig.names)} receiving, {len(state['failed'])} failed, "
                                  f"{len(state['lagging'])} lagging, largest lag {state['max_lag_ms']} ms")
            if not snapped and elapsed >= seconds / 2:
                snapped = True
                # From the recorder, not the fake camera: a second RTSP client on it resets its timeline.
                try:
                    entry = rig.api.camera(rig.cams[0].spec.name)
                    data = rig.api.picture(entry["id"]) if entry and entry.get("id") else None
                    if data:
                        ctx.snap_jpeg(f"{rig.cams[0].spec.name} halfway", data)
                except Exception:
                    pass
        ctx.reporter.note(f"{checks} health checks; {lagging_checks} showed a lagging camera; largest lag {worst_lag} ms")
        run.check(not bad, f"cameras not receiving or failed, with the number of checks: {bad}")


def _reconnect_storm(rig: _Rig, seconds: float) -> None:
    run, ctx = rig.run, rig.ctx
    with run.step("reconnect storm: every camera dropped and returned together"):
        rig.need_recording()
        started = time.monotonic()
        rig.load_started = rig.ctx.sampler.elapsed()
        # Memory settles over the first ten minutes of a storm; a shorter one cannot tell that from growth.
        rig.growth_min_seconds = 300.0
        cycles = []
        drops = []
        while time.monotonic() - started < seconds:
            drops.append(utcnow())
            for cam in rig.cams:
                cam.unplug()
            time.sleep(STORM_DOWN)
            for cam in rig.cams:
                cam.plug()
            missing, waited = rig.wait_recording(rig.names, RECOVERY_TIMEOUT)
            cycles.append((waited, missing))
            # A stretch of clean recording between cycles, so each one stands alone, and long enough that no
            # camera's session counts as short.
            time.sleep(STORM_STREAM)
            ctx.reporter.note(f"cycle {len(cycles)}: all back after {waited:.0f} s" if not missing
                              else f"cycle {len(cycles)}: still missing after {waited:.0f} s: {missing}")
        slowest = max(w for w, _ in cycles)
        ctx.reporter.note(f"{len(cycles)} cycles; slowest recovery {slowest:.0f} s")
        times = sorted(w for w, _ in cycles)
        ctx.reporter.metric("reconnect_slowest_s", round(slowest, 1), "s")
        ctx.reporter.metric("reconnect_median_s", round(times[len(times) // 2], 1), "s")
        ctx.reporter.metric("reconnect_cycles", len(cycles))
        failed = {i + 1: m for i, (_, m) in enumerate(cycles) if m}
        run.check(not failed, f"cameras did not come back, by cycle: {failed}")
    with run.step("every camera shows one gap per storm cycle"):
        rig.need_recording()
        wrong = {}
        overwritten = 0
        for name, camera_id in rig.ids.items():
            segments = rig.api.contents(camera_id, utcnow() - timedelta(hours=2), utcnow())
            if not segments:
                wrong[name] = "nothing recorded"
                continue
            # A recording is a ring: in a long storm the oldest video, and its gaps, are overwritten.
            # Only the drops that happened after the oldest video still on disk can show.
            expected = sum(1 for drop in drops if drop > segments[0][0])
            overwritten = max(overwritten, len(drops) - expected)
            if len(segments) - 1 != expected:
                wrong[name] = f"{len(segments) - 1} of {expected}"
        if overwritten:
            ctx.reporter.note(f"up to {overwritten} of {len(drops)} drops were before the oldest video still recorded")
        run.check(not wrong, f"gaps found of gaps expected, by camera: {wrong}")


def _add_remove(rig: _Rig, seconds: float) -> None:
    run, ctx = rig.run, rig.ctx
    with run.step("add and remove cameras repeatedly"):
        rig.need_recorder()
        started = time.monotonic()
        rig.load_started = rig.ctx.sampler.elapsed()
        cycles, adds, removes, errors = 0, 0, 0, []
        while time.monotonic() - started < seconds or cycles < MIN_CYCLES:
            cycles += 1
            ids = {}
            for cam in rig.cams:
                spec = cam.spec
                try:
                    ids[spec.name] = rig.api.add_camera(spec.name, spec.username, spec.password,
                                                        retention_days=0.02)["camera_id"]
                    adds += 1
                    rig.follow_cameras([spec.name])
                except ApiError as exc:
                    errors.append(f"cycle {cycles} add {spec.name}: {exc}")
            for name, camera_id in ids.items():
                try:
                    rig.api.remove_camera(camera_id, delete_files=True)
                    removes += 1
                    if rig.lanes is not None:
                        rig.lanes.remove(name)
                    ctx.reporter.fault(name, "removed")
                except ApiError as exc:
                    errors.append(f"cycle {cycles} remove {name}: {exc}")
            time.sleep(SETTLE_SECONDS)  # let the recorder let go before the quiet moment is noted
            rig.settled_times.append(ctx.sampler.elapsed())
        ctx.reporter.note(f"{cycles} cycles, {adds} adds, {removes} removes, {len(errors)} errors")
        run.check(not errors, f"{len(errors)} errors; first: {errors[:5]}")
    with run.step("no camera is left assigned"):
        rig.need_recorder()
        left = [c["camera_name"] for c in rig.api.cameras() if c.get("state") == "assigned"]
        run.check(not left, f"still assigned: {left}")


def _api_hammer(rig: _Rig, seconds: float, clients: int) -> None:
    run, ctx = rig.run, rig.ctx
    with run.step(f"hammer the API with {clients} clients"):
        rig.need_recording()
        api = rig.api
        wrong = Api(rig.recorder.API, "wrong-token")
        camera_id = next(iter(rig.ids.values()))

        def window() -> dict:
            now = utcnow()
            return {"camera_id": camera_id, "start_time": _iso(now - timedelta(minutes=10)), "end_time": _iso(now)}

        # label, expected status (None: any error status is fine), request
        requests = [
            ("GET /cameras", 200, lambda: api.request("GET", "/cameras")),
            ("GET /version", 200, lambda: api.request("GET", "/version")),
            ("GET /contents", 200, lambda: api.request("GET", "/contents", query=window())),
            ("GET /contents, no parameters", None, lambda: api.request("GET", "/contents")),
            ("GET /cameras, wrong token", 401, lambda: wrong.request("GET", "/cameras")),
            ("GET /motion_events, unknown camera", None,
             lambda: api.request("GET", "/motion_events", query={**window(), "camera_id": "no-such-camera"})),
            ("POST /configure_camera, empty body", None, lambda: api.request("POST", "/configure_camera", body={})),
        ]
        counts: dict[tuple[str, int], int] = {}
        lock = threading.Lock()
        deadline = time.monotonic() + seconds
        rig.load_started = rig.ctx.sampler.elapsed()

        def client(offset: int) -> None:
            i = offset
            while time.monotonic() < deadline:
                label, _, call = requests[i % len(requests)]
                i += 1
                try:
                    status = call()[0]
                except Exception:
                    status = 0
                with lock:
                    counts[(label, status)] = counts.get((label, status), 0) + 1

        threads = [threading.Thread(target=client, args=(n,), daemon=True) for n in range(clients)]
        for thread in threads:
            thread.start()
        for thread in threads:
            thread.join(seconds + 120)

        total = sum(counts.values())
        ctx.reporter.note(f"{total} requests, {total / seconds:.0f} a second")
        problems = []
        for label, expected, _ in requests:
            seen = {status: n for (name, status), n in sorted(counts.items()) if name == label}
            ctx.reporter.note(f"{label}: {seen}")
            for status, n in seen.items():
                if status == 0:
                    problems.append(f"{label}: {n} requests got no answer")
                elif expected is not None and status != expected:
                    problems.append(f"{label}: {n} answers were {status}, expected {expected}")
                elif expected is None and status < 400:
                    # Not this scenario's subject: report it and carry on.
                    ctx.reporter.note(f"FINDING: {label} was answered with {status}, not an error status")
                elif expected is None and status >= 500:
                    ctx.reporter.note(f"FINDING: {label} (a client mistake) was answered with {status}, not a 4xx status")
        run.check(not problems, "; ".join(problems))
    with run.step("cameras kept recording during the hammering"):
        rig.need_recording()
        state = rig.health()
        run.check(not state["not_receiving"] and not state["failed"], f"{state}")


def _disk_full(rig: _Rig) -> None:
    run, ctx = rig.run, rig.ctx
    outcomes = []
    with run.step("add cameras until the disk is full"):
        rig.need_recorder()
        rig.load_started = rig.ctx.sampler.elapsed()
        for cam in rig.cams:
            spec = cam.spec
            try:
                rig.ids[spec.name] = rig.api.add_camera(spec.name, spec.username, spec.password,
                                                        retention_days=0.05)["camera_id"]
                outcomes.append((spec.name, None))
                ctx.reporter.note(f"{spec.name}: added")
            except ApiError as exc:
                outcomes.append((spec.name, exc))
                ctx.reporter.note(f"{spec.name}: refused with status {exc.status}: {str(exc.body)[:200]}")
        usage = shutil.disk_usage(rig.recorder.data_dir)
        ctx.reporter.note(f"data directory: {usage.used // 2**20} MB used of {usage.total // 2**20} MB")
        if all(exc is None for _, exc in outcomes):
            ctx.reporter.note("every camera fit on the disk")
        # With none fitting, the last step would have nothing to check: the test disk is too small for this recorder.
        run.check(any(exc is None for _, exc in outcomes),
                  f"no camera fit on the {DISK_MB} MB test disk, so recording on a nearly full disk can't be checked; "
                  "raise DISK_MB")
    with run.step("the recorder refuses cleanly when the disk is full"):
        rig.need_recorder()
        refused = [(name, exc) for name, exc in outcomes if exc is not None]
        if not refused:
            run.skip("no camera was refused")
        unclear = [f"{name}: status {exc.status}" for name, exc in refused if not 400 <= exc.status <= 599]
        run.check(not unclear, f"refusals without an error status: {unclear}")
        run.check(rig.recorder.proc.poll() is None, "the recorder exited")
    with run.step("cameras that fit keep recording"):
        rig.need_recording()
        missing, waited = rig.wait_receiving(rig.names, 60)
        run.check(not missing, f"not receiving after {waited:.0f} s: {missing}")


def _percentile(values: list[float], share: float) -> float:
    """The value `share` (0 to 1) of the way up the sorted values, by nearest rank; 0 for none."""
    if not values:
        return 0.0
    ordered = sorted(values)
    return ordered[min(len(ordered) - 1, max(0, math.ceil(share * len(ordered)) - 1))]


def _still_phase(rig: _Rig, in_flight: int, seconds: float, window: tuple, h265: set[str]) -> dict:
    """`in_flight` clients asking the recorder for a picture at a recorded time (what an app's timeline thumbnails do),
    one after another, for `seconds`; with 0, only watching. Returns what it cost and how long each took."""
    api = rig.api
    lock = threading.Lock()
    samples: list[tuple[str, float, str]] = []   # camera name, seconds, outcome: ok, none or error
    lag = {"max": 0, "lagging": 0, "not_receiving": 0, "looks": 0}
    started = time.monotonic()
    deadline = started + seconds
    began = rig.ctx.sampler.elapsed()
    names = rig.names
    start_dt, end_dt = window

    def client(offset: int) -> None:
        rng = random.Random(offset)
        i = offset
        while time.monotonic() < deadline:
            name = names[i % len(names)]
            i += 1
            # A time on the timeline's step inside what was recorded (the newest few seconds are still being written).
            span = max(1, int((end_dt - start_dt).total_seconds()) - 10)
            at = start_dt + timedelta(seconds=5 + rng.randrange(0, span))
            # As the plugin asks: a width and no height.
            query = {"camera_id": rig.ids[name], "start_time": _iso(at), "width": 640, "height": 0}
            began_at = time.monotonic()
            try:
                status, body = api.request("GET", "/jpg", query=query, timeout=REQUEST_CAP_S)
                outcome = "ok" if status == 200 and body[:2] == b"\xff\xd8" else "none"
            except ApiError:
                outcome = "none"
            except Exception:
                outcome = "error"
            took = time.monotonic() - began_at
            with lock:
                samples.append((name, took, outcome))

    def watch() -> None:
        # The live side: is every camera still received and how far behind the recorder's intake is.
        while time.monotonic() < deadline:
            try:
                state = rig.health()
                lag["looks"] += 1
                lag["max"] = max(lag["max"], state["max_lag_ms"])
                lag["lagging"] += 1 if state["lagging"] else 0
                lag["not_receiving"] += 1 if state["not_receiving"] else 0
            except Exception:
                pass
            time.sleep(1.0)

    threads = [threading.Thread(target=client, args=(n,), daemon=True) for n in range(in_flight)]
    threads.append(threading.Thread(target=watch, daemon=True))
    for thread in threads:
        thread.start()
    for thread in threads:
        thread.join(seconds + 60)
    ended = rig.ctx.sampler.elapsed()

    # What was recorded during the phase: a gap there is a live frame the recorder did not keep.
    now = utcnow()
    gap_count = 0
    for name in names:
        try:
            segments = api.contents(rig.ids[name], now - timedelta(seconds=seconds + 5), now)
        except ApiError:
            continue
        gap_count += sum(1 for _, length in gaps(segments) if length > 2.0)
    rows = [r for r in rig.ctx.sampler.rows("recorder") if began <= r.get("time", 0) <= ended]
    cpu = [r.get("cpu_percent") or 0.0 for r in rows]
    ok = [t for _, t, o in samples if o == "ok"]
    on_h265 = [t for n, t, o in samples if o == "ok" and n in h265]
    return {
        "in_flight": in_flight, "seconds": round(time.monotonic() - started, 1),
        "ok": len(ok), "none": sum(1 for *_, o in samples if o == "none"), "errors": sum(1 for *_, o in samples if o == "error"),
        "per_second": round(len(ok) / max(seconds, 1), 1),
        "over_app_wait": sum(1 for t in ok if t > APP_WAIT_S), "over_plugin_floor": sum(1 for t in ok if t > PLUGIN_FLOOR_S),
        "p50_ms": round(_percentile(ok, 0.5) * 1000), "p95_ms": round(_percentile(ok, 0.95) * 1000),
        "max_ms": round(max(ok, default=0) * 1000),
        "h265_p50_ms": round(_percentile(on_h265, 0.5) * 1000), "h265_p95_ms": round(_percentile(on_h265, 0.95) * 1000),
        "ingest_lag_max_ms": lag["max"], "lagging_looks": lag["lagging"], "not_receiving_looks": lag["not_receiving"], "looks": lag["looks"],
        "gaps": gap_count, "cpu_mean": round(sum(cpu) / len(cpu), 1) if cpu else 0.0, "cpu_max": round(max(cpu, default=0.0), 1),
    }


def _still_table(results: list[dict], codecs: str) -> str:
    head = ("| in flight | pictures/s | p50 ms | p95 ms | max ms | H.265 p50/p95 ms | over 6 s (app gives up) | over 10 s (plugin fails) | none | no answer in 20 s | "
            "ingest lag max ms | lagging looks | gaps | recorder CPU mean/max % |\n"
            "| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |")
    rows = [f"| {r['in_flight'] or 'none (baseline)'} | {r['per_second']} | {r['p50_ms']} | {r['p95_ms']} | {r['max_ms']} | "
            f"{r['h265_p50_ms']}/{r['h265_p95_ms']} | {r['over_app_wait']} | {r['over_plugin_floor']} | {r['none']} | {r['errors']} | {r['ingest_lag_max_ms']} | "
            f"{r['lagging_looks']}/{r['looks']} | {r['gaps']} | {r['cpu_mean']}/{r['cpu_max']} |" for r in results]
    return f"Cameras: {codecs}\n\n" + head + "\n" + "\n".join(rows)


def _still_sweep(rig: _Rig, record_seconds: float, params: dict) -> None:
    """Asks the recorder for pictures at recorded times, 1 to 4 at once, while it records, and reports what that costs.

    An app's picture at a recorded time is answered by the recorder's own picture-at-a-time read (GET /jpg with
    start_time), run by a few threads of a plugin. The number of pictures in flight is what those threads set, so this
    sweeps it and shows per-picture time, the recorder's CPU and whether recording kept up. No plugin is in this run;
    the table is what one would ask of the recorder.
    """
    run, ctx = rig.run, rig.ctx
    levels = [1, 2, 3, 4] if params["inflight"] == "sweep" else [int(params["inflight"])]
    phase = float(params["phase_seconds"])
    h265 = {c.spec.name for c in rig.cams if c.spec.video == "h265"}
    codecs = f"{len(rig.cams) - len(h265)} H.264, {len(h265)} H.265" + ("" if h265 else " (no H.265 camera: add cameras, even numbers are H.265)")
    if not h265:
        ctx.reporter.note("FINDING: no H.265 camera in this run; the table has no H.265 column")
    with run.step(f"record {record_seconds / 60:g} minutes of footage to ask for"):
        rig.need_recording()
        started = time.monotonic()
        rig.load_started = rig.ctx.sampler.elapsed()
        while time.monotonic() - started < record_seconds:
            time.sleep(min(10.0, max(0.0, record_seconds - (time.monotonic() - started))))
        stale, waited = rig.wait_recording(rig.names, 30)
        run.check(not stale, f"not advancing after {waited:.0f} s: {stale}")
    window = (utcnow() - timedelta(seconds=record_seconds), utcnow())
    results: list[dict] = []
    for level in [0] + levels:
        label = "baseline, no pictures asked for" if level == 0 else f"{level} pictures in flight"
        with run.step(f"{label}, for {phase:g} s"):
            rig.need_recording()
            window = (window[0], utcnow())
            result = _still_phase(rig, level, phase, window, h265)
            results.append(result)
            ctx.reporter.note(f"{label}: {result}")
            run.check(result["errors"] == 0, f"{result['errors']} requests got no answer at all")
            run.check(result["not_receiving_looks"] == 0, f"a camera was not receiving in {result['not_receiving_looks']} of {result['looks']} looks")
    with run.step("the table"):
        table = _still_table(results, codecs)
        ctx.reporter.note(table)
        (ctx.out_dir / "still_sweep.md").write_text(table + "\n")
        (ctx.out_dir / "still_sweep.json").write_text(json.dumps(results, indent=2))


def _iso(moment) -> str:
    return moment.strftime("%Y-%m-%dT%H:%M:%S.000Z")


EXPORT_TIMEOUT_S = 900.0   # one export of up to an hour's footage; a 5 minute one has been seen to take 4.5 minutes
PROBE_TIMEOUT_S = 10.0     # a local client that waits longer than this has given up
EXPORT_HOLE_S = 2.0        # between two packets of an exported file; a camera's are a fraction of a second apart
EXPORT_SHORT_S = 5.0       # how much less than the range asked for a file may cover (it starts and ends on whole frames)


def _file_problems(times: list[float], asked_seconds: float, what: str) -> list[str]:
    """What is wrong with one stream of an exported file, from its packet times: nothing readable, time that does not
    go forwards (footage written twice), a hole (footage left out) or less than was asked for."""
    if len(times) < 2:
        return [f"no {what} could be read from the file"]
    steps = [later - earlier for earlier, later in zip(times, times[1:])]
    problems = []
    stuck = sum(1 for step in steps if step <= 0)
    if stuck:
        problems.append(f"{stuck} {what} packets are not later than the one before")
    if max(steps) > EXPORT_HOLE_S:
        problems.append(f"a hole of {max(steps):.1f} s in the {what}")
    covered = times[-1] - times[0]
    if covered < asked_seconds - EXPORT_SHORT_S:
        problems.append(f"the {what} covers {covered:.0f} s of the {asked_seconds:.0f} s asked for")
    return problems


SLOW_WRITE = re.compile(r"slow nanots write: (\d+) ms")


def _log_counts(text: str) -> dict:
    """What the recorder's log says about its writes in a stretch of it: the storage writes that took long, the
    writer queues that filled (recording then waits for the disk) and the live restreams that overflowed."""
    slow = [int(m.group(1)) for m in SLOW_WRITE.finditer(text)]
    return {"slow_writes": len(slow), "slow_write_max_ms": max(slow, default=0),
            "queue_full": sum(1 for line in text.splitlines() if "queue full" in line),
            "restream_overflow": text.count("Live restream overflow")}


class _Observer:
    """While a phase runs: how recording keeps up (every camera's intake, once a second), how long the recorder's
    API takes to answer what a local client asks every second (the camera list, and one camera's recordings), and
    what the recorder logs about its writes."""

    def __init__(self, rig: _Rig):
        self.rig = rig
        self.log_path = pathlib.Path(rig.ctx.out_dir) / "syslog.log"
        self.log_offset = 0
        self.stop_event = threading.Event()
        self.lock = threading.Lock()
        self.lag = {"max": 0, "lagging": 0, "not_receiving": 0, "looks": 0}
        self.probes: dict[str, list[float]] = {"cameras": [], "contents": []}
        self.no_answer = 0
        self.threads: list[threading.Thread] = []

    def _watch(self) -> None:
        while not self.stop_event.is_set():
            try:
                state = self.rig.health()
                with self.lock:
                    self.lag["looks"] += 1
                    self.lag["max"] = max(self.lag["max"], state["max_lag_ms"])
                    self.lag["lagging"] += 1 if state["lagging"] else 0
                    self.lag["not_receiving"] += 1 if state["not_receiving"] else 0
            except Exception:
                pass
            self.stop_event.wait(1.0)

    def _probe(self) -> None:
        api = self.rig.api
        camera_id = self.rig.ids[self.rig.names[-1]]
        while not self.stop_event.is_set():
            now = utcnow()
            for kind, path, query in (("cameras", "/cameras", None),
                                      ("contents", "/contents", {"camera_id": camera_id, "start_time": _iso(now - timedelta(hours=1)),
                                                                 "end_time": _iso(now)})):
                began = time.monotonic()
                try:
                    status, _ = api.request("GET", path, query=query, timeout=PROBE_TIMEOUT_S)
                    answered = status == 200
                except Exception:
                    answered = False
                with self.lock:
                    if answered:
                        self.probes[kind].append(time.monotonic() - began)
                    else:
                        self.no_answer += 1
            self.stop_event.wait(1.0)

    def start(self) -> None:
        try:
            self.log_offset = self.log_path.stat().st_size
        except OSError:
            self.log_offset = 0
        self.started = time.monotonic()
        self.began = self.rig.ctx.sampler.elapsed()
        self.threads = [threading.Thread(target=self._watch, daemon=True), threading.Thread(target=self._probe, daemon=True)]
        for thread in self.threads:
            thread.start()

    def stop(self, label: str) -> dict:
        self.stop_event.set()
        for thread in self.threads:
            thread.join(PROBE_TIMEOUT_S * 2 + 5)
        seconds = time.monotonic() - self.started
        ended = self.rig.ctx.sampler.elapsed()
        # What was recorded during the phase: a gap there is live video the recorder did not keep.
        now = utcnow()
        gap_count = 0
        for name in self.rig.names:
            try:
                segments = self.rig.api.contents(self.rig.ids[name], now - timedelta(seconds=seconds + 5), now)
            except ApiError:
                continue
            gap_count += sum(1 for _, length in gaps(segments) if length > 2.0)
        rows = [r for r in self.rig.ctx.sampler.rows("recorder") if self.began <= r.get("time", 0) <= ended]
        cpu = [r.get("cpu_percent") or 0.0 for r in rows]
        rss = [r.get("rss_mb") or 0.0 for r in rows]
        try:
            with self.log_path.open("rb") as f:
                f.seek(self.log_offset)
                logged = f.read().decode("utf-8", "replace")
        except OSError:
            logged = ""
        result = {"phase": label, "seconds": round(seconds, 1), "no_answer": self.no_answer,
                  "ingest_lag_max_ms": self.lag["max"], "lagging_looks": self.lag["lagging"],
                  "not_receiving_looks": self.lag["not_receiving"], "looks": self.lag["looks"], "gaps": gap_count,
                  "cpu_mean": round(sum(cpu) / len(cpu), 1) if cpu else 0.0, "cpu_max": round(max(cpu, default=0.0), 1),
                  "rss_max_mb": round(max(rss, default=0.0)), **_log_counts(logged)}
        for kind, values in self.probes.items():
            result[f"{kind}_p50_ms"] = round(_percentile(values, 0.5) * 1000)
            result[f"{kind}_p95_ms"] = round(_percentile(values, 0.95) * 1000)
            result[f"{kind}_max_ms"] = round(max(values, default=0) * 1000)
        return result


SYNC_S = 1.0               # how far apart the video and the sound of an exported file may end
TRANSCODE_FRAMES_APART = 3 # a transcoded export may differ from a plain one of the same footage by a frame or two at its ends
TRANSCODE_SIZE = (640, 360)
TRANSCODE_KBPS = 800


def _sync_problems(video: list[float], sound: list[float]) -> list[str]:
    """Whether an exported file's sound and video end together (a stream that loses a little at every piece of the
    export ends early)."""
    if len(video) < 2 or len(sound) < 2:
        return []
    apart = abs(video[-1] - sound[-1])
    return [f"the video ends at {video[-1]:.1f} s and the sound at {sound[-1]:.1f} s"] if apart > SYNC_S else []


def _export_table(results: list[dict], exports: list[dict]) -> str:
    head = ("| phase | seconds | /cameras p50/p95/max ms | /contents p50/p95/max ms | no answer in 10 s | ingest lag max ms | "
            "lagging looks | gaps | slow writes (max ms) | write queue full | restream overflows | recorder CPU mean/max % | "
            "recorder RSS max MB |\n"
            "| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |")
    rows = [f"| {r['phase']} | {r['seconds']} | {r['cameras_p50_ms']}/{r['cameras_p95_ms']}/{r['cameras_max_ms']} | "
            f"{r['contents_p50_ms']}/{r['contents_p95_ms']}/{r['contents_max_ms']} | {r['no_answer']} | {r['ingest_lag_max_ms']} | "
            f"{r['lagging_looks']}/{r['looks']} | {r['gaps']} | {r['slow_writes']} ({r['slow_write_max_ms']}) | {r['queue_full']} | "
            f"{r['restream_overflow']} | {r['cpu_mean']}/{r['cpu_max']} | {r['rss_max_mb']} |" for r in results]
    lines = [f"{e['kind']}: {e['minutes']:g} minutes of {e['camera']}, {e['seconds']:.0f} s, {e['bytes'] / 2**20:.1f} MB, "
             f"{e['video_frames']} video frames, {'failed' if e['failed'] else 'finished'}" for e in exports]
    return "\n".join(lines) + "\n\n" + head + "\n" + "\n".join(rows)


def _export_once(rig: _Rig, kind: str, path: str, query: dict, phase: str) -> tuple[dict, dict]:
    """Asks for one export, watches the recorder while it runs, downloads the file and reads its packet times.
    Returns what happened to the export (with "problems", empty for a whole file) and the phase's observations."""
    run, ctx = rig.run, rig.ctx
    name = rig.names[0]
    asked = (query["end"] - query["start"]).total_seconds()
    export = {"kind": kind, "camera": name, "minutes": round(asked / 60, 2), "seconds": 0.0, "bytes": 0, "failed": True,
              "video_frames": 0, "problems": []}
    sent = {key: value for key, value in query.items() if key not in ("start", "end")}
    sent.update(camera_id=rig.ids[name], start_time=_iso(query["start"]), end_time=_iso(query["end"]))
    status, body = rig.api.request("GET", path, query=sent)
    run.check(status == 200, f"{path} answered {status}: {body[:200]!r}")
    job = json.loads(body)["id"]
    observer = _Observer(rig)
    observer.start()
    began, progress = time.monotonic(), {}
    while time.monotonic() - began < EXPORT_TIMEOUT_S:
        try:
            progress = rig.api.get_json("/export_progress", id=job)
        except ApiError:
            progress = {}
        if progress.get("failed") or progress.get("percent_complete", 0) >= 100:
            break
        ctx.reporter.progress(f"{kind.lower()} {progress.get('percent_complete', 0)}% after {time.monotonic() - began:.0f} s")
        time.sleep(1.0)
    export["seconds"] = round(time.monotonic() - began, 1)
    result = observer.stop(phase)
    export["failed"] = bool(progress.get("failed")) or progress.get("percent_complete", 0) < 100
    if export["failed"]:
        export["problems"] = [f"it {'failed' if progress.get('failed') else 'did not finish'} after {export['seconds']:.0f} s "
                              f"({progress.get('percent_complete', 0)}%)"]
        return export, result
    status, body = rig.api.request("GET", "/export_download", query={"id": job}, timeout=120.0)
    export["bytes"] = len(body) if status == 200 else 0
    if not export["bytes"]:
        export["problems"] = [f"the download answered {status} with {len(body)} bytes"]
        return export, result
    # The file is whole: every stream covers the range asked for, in order, with nothing left out or written twice,
    # and the streams end together.
    saved = pathlib.Path(ctx.out_dir) / sent["file_name"]
    saved.write_bytes(body)
    video = probe.packet_times(saved, "v:0")
    export["video_frames"] = len(video)
    export["problems"] = _file_problems(video, asked, "video")
    if rig.cams[0].spec.audio != "none":
        sound = probe.packet_times(saved, "a:0")
        export["problems"] += _file_problems(sound, asked, "sound") + _sync_problems(video, sound)
    saved.unlink()
    return export, result


def _export_load(rig: _Rig, record_seconds: float, params: dict) -> None:
    """Records, then exports one camera's footage while every camera keeps recording, as it is and then transcoded,
    and reports what each export costs recording and the API next to a baseline with no export."""
    run, ctx = rig.run, rig.ctx
    with run.step(f"record {record_seconds / 60:g} minutes of footage to export"):
        rig.need_recording()
        started = time.monotonic()
        rig.load_started = ctx.sampler.elapsed()
        # With real footage the recorder is still settling for the first five minutes (its memory, and each camera's
        # picture store opened at the first event); a shorter run cannot tell that from growth.
        rig.growth_min_seconds = 300.0
        while time.monotonic() - started < record_seconds:
            time.sleep(min(10.0, max(0.0, record_seconds - (time.monotonic() - started))))
        stale, waited = rig.wait_recording(rig.names, 30)
        run.check(not stale, f"not advancing after {waited:.0f} s: {stale}")
    recorded_from = utcnow() - timedelta(seconds=record_seconds)
    results: list[dict] = []
    exports: list[dict] = []
    phase = float(params["phase_seconds"])

    def watch(label: str) -> None:
        rig.need_recording()
        observer = _Observer(rig)
        observer.start()
        time.sleep(phase)
        results.append(observer.stop(label))
        ctx.reporter.note(f"{label}: {results[-1]}")

    def export(kind: str, path: str, query: dict, label: str) -> None:
        rig.need_recording()
        done, result = _export_once(rig, kind, path, query, label)
        exports.append(done)
        results.append(result)
        ctx.reporter.note(f"{label}: {done} {result}")
        run.check(not done["problems"], f"the {kind.lower()}: " + "; ".join(done["problems"]))
        run.check(result["not_receiving_looks"] == 0,
                  f"a camera was not receiving in {result['not_receiving_looks']} of {result['looks']} looks during the {kind.lower()}")
        run.check(result["gaps"] == 0, f"{result['gaps']} gaps in the recordings made during the {kind.lower()}")

    with run.step(f"baseline, no export, for {phase:g} s"):
        watch("baseline, no export")
    # The exports' memory is in the table; growth is judged on the recording before them.
    rig.load_ended = ctx.sampler.elapsed()
    name = rig.names[0]
    # Both exports are of the same footage, so the transcoded one must have every frame the plain one has.
    end = utcnow() - timedelta(seconds=5)
    start = max(recorded_from + timedelta(seconds=5), end - timedelta(minutes=float(params["export_minutes"])))
    with run.step(f"export {name} while every camera records"):
        export("Export", "/export", {"start": start, "end": end, "file_name": "export_load.mp4"}, "export running")
    with run.step(f"after the export, for {phase:g} s"):
        # The exported file is still reaching the disk for a while after the export ends.
        watch("after the export")
    with run.step(f"transcoded export of {name} while every camera records"):
        width, height = TRANSCODE_SIZE
        export("Transcoded export", "/transcode_export",
               {"start": start, "end": end, "file_name": "export_load_transcoded.mp4", "width": width, "height": height,
                "bitrate": TRANSCODE_KBPS * 1000, "framerate_num": int(params["fps"]), "framerate_den": 1},
               "transcoded export running")
        plain, transcoded = exports[0]["video_frames"], exports[-1]["video_frames"]
        run.check(len(exports) == 2 and abs(plain - transcoded) <= TRANSCODE_FRAMES_APART,
                  f"the transcoded file has {transcoded} video frames and the plain export of the same footage {plain}")
    with run.step("the table"):
        table = _export_table(results, exports)
        ctx.reporter.note(table)
        (ctx.out_dir / "export_load.md").write_text(table + "\n")
        (ctx.out_dir / "export_load.json").write_text(json.dumps({"exports": exports, "phases": results}, indent=2))
