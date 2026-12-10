"""The export_load stress scenario's parts, without a recorder: its parameters, its table and its observer."""
from __future__ import annotations

import datetime
import threading
import time
from types import SimpleNamespace

from revere_harness import catalog, probe
from revere_harness.suites import stress


def test_the_scenario_and_its_parameters_are_declared():
    suite = catalog.get("stress")
    scenario = next(p for p in suite["params"] if p["name"] == "scenario")
    assert "export_load" in scenario["choices"]
    assert "export_load" in scenario["labels"] and "export_load" in scenario["choice_help"]
    params = catalog.validate("stress", {"scenario": "export_load"})
    assert params["export_minutes"] == 5
    assert params["phase_seconds"] == 30
    for name in ("cameras", "minutes", "phase_seconds", "export_minutes"):
        param = next(p for p in suite["params"] if p["name"] == name)
        assert "export_load" in param["only_for"]["scenario"], name
    assert catalog.warnings("stress", catalog.validate("stress", {"scenario": "export_load"})) == []


def test_a_whole_file_has_no_problems():
    times = [n / 10 for n in range(0, 3000)]   # 5 minutes at 10 frames a second
    assert stress._file_problems(times, 300.0, "video") == []
    assert stress._file_problems(times, 303.0, "video") == []   # whole frames: a little short is fine


def test_a_file_with_footage_missing_repeated_or_cut_short_is_named():
    assert stress._file_problems([], 300.0, "video") == ["no video could be read from the file"]
    assert stress._file_problems([0.0], 300.0, "sound") == ["no sound could be read from the file"]
    hole = [n / 10 for n in range(0, 1000)] + [n / 10 for n in range(1200, 3000)]   # 20 s left out
    assert stress._file_problems(hole, 300.0, "video") == ["a hole of 20.1 s in the video"]
    twice = [n / 10 for n in range(0, 1000)] + [n / 10 for n in range(990, 3000)]   # a second written again
    assert stress._file_problems(twice, 300.0, "video") == ["1 video packets are not later than the one before"]
    short = [n / 10 for n in range(0, 2000)]
    assert stress._file_problems(short, 300.0, "sound") == ["the sound covers 200 s of the 300 s asked for"]


def test_packet_times_of_a_file_that_is_not_there_are_empty(tmp_path):
    assert probe.packet_times(tmp_path / "nothing.mp4") == []


def _row(phase: str) -> dict:
    return {"phase": phase, "seconds": 30.0, "cameras_p50_ms": 4, "cameras_p95_ms": 9, "cameras_max_ms": 12,
            "contents_p50_ms": 6, "contents_p95_ms": 15, "contents_max_ms": 20, "no_answer": 0, "ingest_lag_max_ms": 40,
            "lagging_looks": 0, "looks": 30, "gaps": 0, "slow_writes": 3, "slow_write_max_ms": 120, "queue_full": 0,
            "restream_overflow": 1, "cpu_mean": 30.0, "cpu_max": 55.0, "rss_max_mb": 400}


def test_the_table_has_each_export_and_one_row_a_phase():
    exports = [{"kind": "Export", "camera": "cam001", "minutes": 5.0, "seconds": 41.0, "bytes": 52 * 2**20, "video_frames": 4500, "failed": False},
               {"kind": "Transcoded export", "camera": "cam001", "minutes": 5.0, "seconds": 20.0, "bytes": 2**20, "video_frames": 4499, "failed": True}]
    table = stress._export_table([_row("baseline, no export"), _row("export running")], exports)
    assert table.splitlines()[0] == "Export: 5 minutes of cam001, 41 s, 52.0 MB, 4500 video frames, finished"
    assert table.splitlines()[1] == "Transcoded export: 5 minutes of cam001, 20 s, 1.0 MB, 4499 video frames, failed"
    lines = [l for l in table.splitlines() if l.startswith("| ")]
    assert len(lines) == 4   # head, rule, 2 rows
    assert lines[0].count("|") == lines[1].count("|") == lines[2].count("|") == lines[3].count("|")
    assert "| baseline, no export | 30.0 | 4/9/12 | 6/15/20 | 0 | 40 | 0/30 | 0 | 3 (120) | 0 | 1 | 30.0/55.0 | 400 |" in table


def test_streams_that_end_apart_are_named():
    video = [n / 10 for n in range(0, 3000)]
    assert stress._sync_problems(video, [n / 16 for n in range(0, 4800)]) == []
    assert stress._sync_problems(video, [n / 16 for n in range(0, 4700)]) == ["the video ends at 299.9 s and the sound at 293.7 s"]
    assert stress._sync_problems(video, []) == []   # a file with no sound is said so elsewhere


class _FakeApi:
    def __init__(self, delay: float, fail_path: str = ""):
        self.delay, self.fail_path = delay, fail_path
        self.lock = threading.Lock()
        self.paths: list[str] = []

    def request(self, method, path, query=None, body=None, timeout=20.0):
        with self.lock:
            self.paths.append(path)
        time.sleep(self.delay)
        if path == self.fail_path:
            raise TimeoutError("no answer")
        return 200, b"[]"

    def contents(self, camera_id, start, end):
        return [(start, start + datetime.timedelta(seconds=1)), (start + datetime.timedelta(seconds=5), end)]


def test_the_log_counts_slow_writes_full_queues_and_overflows():
    text = ("<12>Dec  9 19:16:54 revere: slow nanots write: 75 ms (media_type=1, ts=1, 0 bytes queued behind it)\n"
            "<12>Dec  9 19:16:55 revere: slow nanots write: 210 ms (media_type=1, ts=2, 4096 bytes queued behind it)\n"
            "<12>Dec  9 19:16:56 revere: storage writes to /x/cam are 8388608 bytes behind (queue full); recording waits for the disk\n"
            "<12>Dec  9 19:16:57 revere: Live restream overflow (frames dropped in the last 30 s): cam session 1 video 4\n"
            "<14>Dec  9 19:16:58 revere: something else\n")
    assert stress._log_counts(text) == {"slow_writes": 2, "slow_write_max_ms": 210, "queue_full": 1, "restream_overflow": 1}
    assert stress._log_counts("") == {"slow_writes": 0, "slow_write_max_ms": 0, "queue_full": 0, "restream_overflow": 0}


def _rig(api, out_dir) -> SimpleNamespace:
    begun = time.monotonic()
    sampler = SimpleNamespace(
        elapsed=lambda: round(time.monotonic() - begun, 3),
        rows=lambda label: [{"time": -1.0, "cpu_percent": 99.0, "rss_mb": 999.0},
                            {"time": 0.5, "cpu_percent": 40.0, "rss_mb": 300.0},
                            {"time": 0.6, "cpu_percent": 60.0, "rss_mb": 350.0}])
    rig = SimpleNamespace(api=api, ids={"cam1": "id1", "cam2": "id2"}, names=["cam1", "cam2"],
                          ctx=SimpleNamespace(sampler=sampler, out_dir=out_dir))
    rig.health = lambda: {"not_receiving": [], "failed": [], "lagging": ["cam2"], "max_lag_ms": 250}
    return rig


def test_the_observer_times_the_api_and_watches_recording_while_the_phase_runs(tmp_path):
    log = tmp_path / "syslog.log"
    log.write_text("<12>Dec  9 19:16:50 revere: slow nanots write: 900 ms (before the phase)\n")
    api = _FakeApi(delay=0.01)
    observer = stress._Observer(_rig(api, tmp_path))
    observer.start()
    with log.open("a") as f:
        f.write("<12>Dec  9 19:16:54 revere: slow nanots write: 75 ms (media_type=1, ts=1, 0 bytes queued behind it)\n")
    time.sleep(1.3)
    result = observer.stop("export running")
    assert result["phase"] == "export running"
    assert {"/cameras", "/contents"} <= set(api.paths)
    assert result["no_answer"] == 0
    assert 5 <= result["cameras_p50_ms"] < 500 and result["cameras_p95_ms"] >= result["cameras_p50_ms"]
    assert result["looks"] >= 1 and result["lagging_looks"] == result["looks"] and result["ingest_lag_max_ms"] == 250
    # One 4 s gap per camera in what was recorded during the phase.
    assert result["gaps"] == 2
    # Only the recorder's samples inside the phase.
    assert result["cpu_mean"] == 50.0 and result["cpu_max"] == 60.0 and result["rss_max_mb"] == 350
    # Only what was logged during the phase.
    assert result["slow_writes"] == 1 and result["slow_write_max_ms"] == 75


def test_a_request_that_gets_no_answer_is_counted_not_timed(tmp_path):
    api = _FakeApi(delay=0.0, fail_path="/contents")
    observer = stress._Observer(_rig(api, tmp_path))
    observer.start()
    time.sleep(0.5)
    result = observer.stop("export running")
    assert result["no_answer"] >= 1
    assert result["contents_p50_ms"] == 0 and result["contents_max_ms"] == 0
    # No log file yet: nothing counted, nothing raised.
    assert result["slow_writes"] == 0
