"""The still_sweep stress scenario's parts, without a recorder: its parameters, its statistics and its phase."""
from __future__ import annotations

import datetime
import threading
import time
from types import SimpleNamespace

from revere_harness import catalog
from revere_harness.api import ApiError
from revere_harness.suites import stress


def test_the_scenario_and_its_parameters_are_declared():
    suite = catalog.get("stress")
    scenario = next(p for p in suite["params"] if p["name"] == "scenario")
    assert "still_sweep" in scenario["choices"]
    params = catalog.validate("stress", {"scenario": "still_sweep"})
    assert params["inflight"] == "sweep"
    assert params["phase_seconds"] == 30
    assert catalog.validate("stress", {"inflight": "3"})["inflight"] == "3"
    assert catalog.warnings("stress", catalog.validate("stress", {"scenario": "still_sweep"})) == []


def test_percentiles_by_nearest_rank():
    assert stress._percentile([], 0.5) == 0.0
    assert stress._percentile([5.0], 0.95) == 5.0
    values = [float(n) for n in range(1, 101)]
    assert stress._percentile(values, 0.5) == 50.0
    assert stress._percentile(values, 0.95) == 95.0
    assert stress._percentile(values, 1.0) == 100.0


def test_the_table_names_the_codecs_and_one_row_a_level():
    rows = [{"in_flight": n, "per_second": 1.5, "p50_ms": 40, "p95_ms": 90, "max_ms": 120, "h265_p50_ms": 70, "h265_p95_ms": 150,
             "over_app_wait": 3, "over_plugin_floor": 1, "none": 0, "errors": 0, "ingest_lag_max_ms": 12, "lagging_looks": 0, "looks": 30, "gaps": 0, "cpu_mean": 55.0, "cpu_max": 90.0}
            for n in (0, 1, 2)]
    table = stress._still_table(rows, "2 H.264, 2 H.265")
    assert table.startswith("Cameras: 2 H.264, 2 H.265")
    assert "none (baseline)" in table
    assert len([l for l in table.splitlines() if l.startswith("| ") and "---" not in l]) == 4   # head + 3 rows
    assert "over 6 s" in table and "over 10 s" in table
    assert table.splitlines()[2].count("|") == table.splitlines()[3].count("|") == table.splitlines()[4].count("|")


class _FakeApi:
    def __init__(self, delay: float, fail_every: int = 0):
        self.delay, self.fail_every, self.calls, self.now = delay, fail_every, 0, 0
        self.lock = threading.Lock()
        self.in_flight, self.most = 0, 0

    def request(self, method, path, query=None, body=None, timeout=20.0):
        with self.lock:
            self.calls += 1
            n = self.calls
            self.in_flight += 1
            self.most = max(self.most, self.in_flight)
        try:
            time.sleep(self.delay)
            if self.fail_every and n % self.fail_every == 0:
                raise ApiError(404, "no picture")
            return 200, b"\xff\xd8\xff"
        finally:
            with self.lock:
                self.in_flight -= 1

    def contents(self, camera_id, start, end):
        return [(start, end)]


def _rig(delay=0.01, fail_every=0):
    cams = [SimpleNamespace(spec=SimpleNamespace(name=f"cam{n}", video="h265" if n % 2 == 0 else "h264")) for n in (1, 2)]
    # The sampler's clock: 0 when the phase begins, then the real seconds; two rows inside the phase, one before it.
    begun = time.monotonic()
    sampler = SimpleNamespace(
        elapsed=lambda: round(time.monotonic() - begun, 3) if time.monotonic() - begun > 0.05 else 0.0,
        rows=lambda label: [{"time": 0.0, "cpu_percent": 50.0}, {"time": 0.5, "cpu_percent": 70.0}, {"time": 99.0, "cpu_percent": 5.0}])
    rig = SimpleNamespace(
        api=_FakeApi(delay, fail_every), ids={"cam1": "id1", "cam2": "id2"}, cams=cams, names=["cam1", "cam2"],
        ctx=SimpleNamespace(sampler=sampler),
        health=lambda: {"max_lag_ms": 7, "lagging": [], "not_receiving": [], "failed": []},
    )
    return rig


def _window():
    now = datetime.datetime.now(datetime.timezone.utc)
    return (now - datetime.timedelta(seconds=120), now)


def test_a_phase_keeps_exactly_n_pictures_in_flight_and_reports_them():
    rig = _rig()
    result = stress._still_phase(rig, 3, 1.0, _window(), {"cam2"})
    assert rig.api.most == 3
    assert result["in_flight"] == 3
    assert result["ok"] > 10 and result["errors"] == 0 and result["none"] == 0
    assert result["p50_ms"] >= 10 and result["h265_p50_ms"] >= 10
    assert result["ingest_lag_max_ms"] == 7 and result["looks"] >= 1
    assert result["cpu_mean"] == 60.0 and result["cpu_max"] == 70.0


def test_the_requests_are_asked_as_the_plugin_asks_and_slow_answers_are_counted(monkeypatch):
    monkeypatch.setattr(stress, "APP_WAIT_S", 0.05)
    monkeypatch.setattr(stress, "PLUGIN_FLOOR_S", 0.2)
    rig = _rig(delay=0.1)
    seen = []
    real = rig.api.request
    rig.api.request = lambda *a, **k: (seen.append(k.get("query")), real(*a, **k))[1]
    result = stress._still_phase(rig, 2, 1.0, _window(), set())
    assert seen and all(q["height"] == 0 and q["width"] == 640 for q in seen)
    # Every answer took about 0.1 s: past the app's wait, short of the plugin's floor.
    assert result["over_app_wait"] == result["ok"] > 0
    assert result["over_plugin_floor"] == 0
    rig = _rig(delay=0.3)
    result = stress._still_phase(rig, 1, 1.0, _window(), set())
    assert result["over_plugin_floor"] == result["ok"] > 0


def test_a_baseline_phase_asks_for_nothing():
    rig = _rig()
    result = stress._still_phase(rig, 0, 1.0, _window(), set())
    assert rig.api.calls == 0 and result["ok"] == 0 and result["looks"] >= 1


def test_pictures_the_recorder_cannot_give_are_counted_apart():
    rig = _rig(fail_every=2)
    result = stress._still_phase(rig, 1, 1.0, _window(), set())
    assert result["none"] > 0 and result["ok"] > 0 and result["errors"] == 0
