"""Live view suite: the recorder's web live view asks /transcode_fmp4 for the last few seconds again and again. A passthrough
request at the live edge must answer 200 with fMP4, twelve at once must not grow the recorder's memory, and a window of
ten minutes must come back as a clamped window, not ten minutes of video."""

from __future__ import annotations

import threading
import time
import urllib.error
import urllib.parse
import urllib.request
from datetime import timedelta

import psutil

from revere_harness.api import Api, iso, utcnow
from revere_harness.camera import CameraSpec, FakeCamera
from revere_harness.recorder import Recorder
from revere_harness.steps import Run
from revere_harness import net, sandbox

RECORD_SECONDS = 120.0          # long enough that a ten minute window has more than the clamp to give
LIVE_SPAN_S = 5.0
CLAMP_S = 30.0                  # the server's window cap (r_fmp4_window.h)
CONCURRENT = 12
ROUNDS = 3
PEAK_GROWTH_MB = 300.0          # twelve passthrough replies of a few seconds each, measured with the fix: no growth at all
SETTLED_GROWTH_MB = 100.0
CLAMP_RATIO = 2.5               # a clamped window is 30 s plus up to a GOP; unclamped it would be 4 times that or more
MIN_AVAILABLE_MB = 4000         # the run stops itself when the host is this short of memory
FMP4_BOXES = (b"ftyp", b"styp", b"moof", b"moov")


def _memory_mb(pid: int) -> float:
    info = psutil.Process(pid).memory_full_info()
    return (getattr(info, "swap", 0) + info.rss - getattr(info, "shared", 0)) / 1048576.0


def _fetch(api: Api, camera_id: str, back_s: float, span_s: float, results: list) -> None:
    """One passthrough request for [now-back_s-span_s, now-back_s]; appends (status, body bytes)."""
    now = utcnow()
    query = {"camera_id": camera_id, "start_time": iso(now - timedelta(seconds=back_s + span_s)),
             "end_time": iso(now - timedelta(seconds=back_s)), "passthrough": "1", "audio": "0"}
    url = api.base_url + "/transcode_fmp4?" + urllib.parse.urlencode(query)
    request = urllib.request.Request(url, headers={"Authorization": f"Bearer {api.token}"})
    try:
        with urllib.request.urlopen(request, timeout=40.0) as response:
            results.append((response.status, response.read()))
    except urllib.error.HTTPError as error:
        results.append((error.code, error.read()))
    except Exception as error:  # a refused or dropped connection is a failure to report, not to raise here
        results.append((0, str(error).encode()[:80]))


def run(run: Run, ctx: object) -> None:
    recorder: Recorder | None = None
    cameras: list[FakeCamera] = []
    ids: dict[str, str] = {}
    api: Api | None = None
    try:
        with run.step("sandbox hides host processes"):
            sandbox.guard()
        with run.step("bridge is up"):
            net.setup_bridge()
        specs = [
            CameraSpec(name="cam1", index=1, video="h264", audio="aac", substream=True),
            CameraSpec(name="cam3", index=3, video="h264", audio="mulaw", scene="static"),
            CameraSpec(name="cam4", index=4, video="h265"),
            CameraSpec(name="cam5", index=5, video="h265", audio="aac", substream=True),
        ]
        for spec in specs:
            with run.step(f"camera {spec.name} starts"):
                camera = FakeCamera(spec, ctx.out_dir / "fake_cams")
                camera.start()
                ctx.sampler.watch(spec.name, camera.pid)
                cameras.append(camera)
        with run.step("recorder starts headless"):
            recorder = Recorder(ctx.revere_dir, ctx.out_dir / "recorder")
            recorder.start()
            ctx.sampler.watch("recorder", recorder.pid)
            run.recorder_started = True
            api = Api(recorder.API, recorder.token())
        for camera in cameras:
            with run.step(f"recorder records {camera.spec.name}"):
                if api is None:
                    run.skip("recorder did not start")
                ids[camera.spec.name] = api.add_camera(name=camera.spec.name, username=camera.spec.username,
                                                       password=camera.spec.password, retention_days=0.2)["camera_id"]
        with run.step(f"recordings gather {RECORD_SECONDS:.0f} seconds"):
            if len(ids) != len(cameras):
                run.skip("not every camera is recording")
            time.sleep(RECORD_SECONDS)

        first_id = ids.get("cam1")
        pid = recorder.pid if recorder is not None else None

        with run.step("a passthrough request at the live edge answers 200 with fMP4"):
            if api is None or first_id is None:
                run.skip("no recording camera")
            results: list = []
            _fetch(api, first_id, 3.0, LIVE_SPAN_S, results)
            status, body = results[0]
            run.check(status == 200, f"expected 200, got {status}: {body[:80]!r}")
            run.check(len(body) > 1000, f"expected fMP4 data, got {len(body)} bytes")
            run.check(body[4:8] in FMP4_BOXES, f"the reply does not start with an fMP4 box: {body[:12]!r}")

        with run.step(f"{CONCURRENT} passthrough requests at once keep the recorder's memory bounded"):
            if api is None or pid is None or not ids:
                run.skip("no recording camera")
            baseline = _memory_mb(pid)
            peak = baseline
            bad: list = []
            for round_number in range(ROUNDS):
                results = []
                threads = [threading.Thread(target=_fetch, args=(api, list(ids.values())[i % len(ids)], 3.0, LIVE_SPAN_S, results))
                           for i in range(CONCURRENT)]
                for thread in threads:
                    thread.start()
                while any(thread.is_alive() for thread in threads):
                    time.sleep(0.2)
                    peak = max(peak, _memory_mb(pid))
                    if psutil.virtual_memory().available / 1048576.0 < MIN_AVAILABLE_MB:
                        run.check(False, "the host ran short of memory during the requests; stopped")
                for thread in threads:
                    thread.join(timeout=45.0)
                bad += [status for status, _ in results if status != 200]
                bad += [0] * (CONCURRENT - len(results))
            time.sleep(2.0)
            settled = _memory_mb(pid)
            ctx.reporter.note(f"{CONCURRENT} at once, {ROUNDS} rounds: before {baseline:.0f} MB, peak {peak:.0f}, after {settled:.0f}")
            run.check(not bad, f"{len(bad)} of {CONCURRENT * ROUNDS} requests were not answered 200: {sorted(set(bad))}")
            run.check(peak - baseline < PEAK_GROWTH_MB, f"memory peaked {peak - baseline:.0f} MB above where it started")
            run.check(settled - baseline < SETTLED_GROWTH_MB, f"memory stayed {settled - baseline:.0f} MB above where it started")

        with run.step("a ten minute window is clamped"):
            if api is None or first_id is None:
                run.skip("no recording camera")
            short: list = []
            long: list = []
            _fetch(api, first_id, 3.0, CLAMP_S, short)
            _fetch(api, first_id, 3.0, 600.0, long)
            short_status, short_body = short[0]
            long_status, long_body = long[0]
            run.check(short_status == 200 and long_status == 200, f"expected 200 and 200, got {short_status} and {long_status}")
            run.check(len(short_body) > 1000, f"the 30 second window returned {len(short_body)} bytes")
            ctx.reporter.note(f"30 s window {len(short_body)} bytes, 600 s window {len(long_body)} bytes")
            run.check(len(long_body) < CLAMP_RATIO * max(len(short_body), 1),
                      f"a ten minute window returned {len(long_body)} bytes, over {CLAMP_RATIO}x the {len(short_body)} of a 30 second one")

        with run.step("the recorder is still running"):
            run.check(recorder is not None and recorder.proc is not None and recorder.proc.poll() is None, "the recorder exited")
    finally:
        if recorder is not None:
            try:
                recorder.stop()
            except Exception:
                pass
        for camera in cameras:
            try:
                camera.stop()
            except Exception:
                pass
