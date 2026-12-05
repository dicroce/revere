import json
import threading
import time
from http.client import HTTPConnection

import pytest

from revere_harness import web
from revere_harness.sampler import Sampler


def _tick_rows(sampler, rows):
    return sampler._live_rows(rows)


def _row(label, cpu, rss):
    return {"time": 1.0, "label": label, "pid": 1, "cpu_percent": cpu, "rss_mb": rss, "threads": 5, "fds": 9}


def test_grouped_cameras_reach_the_live_view_as_one_combined_card(tmp_path):
    sampler = Sampler(tmp_path / "r.csv")
    for name in ("cam001", "cam002", "cam003"):
        sampler.watch(name, 1, group="Fake cameras")
    sampler.watch("recorder", 2)
    live = _tick_rows(sampler, [_row("recorder", 50.0, 900.0), _row("cam001", 2.0, 40.0),
                                _row("cam002", 9.0, 41.0), _row("cam003", 4.0, 42.0)])
    assert [r["label"] for r in live] == ["recorder", "Fake cameras"]
    combined = live[1]
    assert combined["count"] == 3
    assert combined["cpu_percent"] == 15.0 and combined["rss_mb"] == 123.0
    assert combined["busiest"] == "cam002" and combined["busiest_cpu"] == 9.0


def test_every_camera_still_goes_to_the_csv(tmp_path):
    sampler = Sampler(tmp_path / "r.csv")
    rows = [_row("cam001", 1.0, 40.0), _row("cam002", 2.0, 41.0)]
    sampler.watch("cam001", 1, group="Fake cameras")
    sampler.watch("cam002", 1, group="Fake cameras")
    sampler._flush_rows(rows)
    text = (tmp_path / "r.csv").read_text()
    assert "cam001" in text and "cam002" in text


@pytest.fixture
def feed(tmp_path):
    runs = tmp_path / "runs"
    (runs / "20261201-120000-smoke").mkdir(parents=True)
    state = web._State(tmp_path, runs, 0)
    handler = type("H", (web._Handler,), {"state": state})
    server = web.ThreadingHTTPServer(("127.0.0.1", 0), handler)
    server.daemon_threads = True
    state.hosts = {f"127.0.0.1:{server.server_address[1]}"}
    threading.Thread(target=server.serve_forever, daemon=True).start()
    yield server.server_address[1], state, runs / "20261201-120000-smoke" / "events.jsonl"
    server.shutdown()


def _read_events(port, token, run, start=0):
    conn = HTTPConnection("127.0.0.1", port, timeout=10)
    conn.request("GET", f"/api/runs/{run}/events?from={start}&token={token}")
    body = conn.getresponse().read().decode()
    return [json.loads(chunk[6:]) for chunk in body.split("\n\n") if chunk.startswith("data: ")]


def test_events_are_streamed_from_the_requested_line(feed):
    port, state, path = feed
    lines = [{"type": "run_started"}, {"type": "note", "text": "a"}, {"type": "note", "text": "b"}, {"type": "run_finished"}]
    path.write_text("".join(json.dumps(x) + "\n" for x in lines))
    assert [e["type"] for e in _read_events(port, state.token, "20261201-120000-smoke")] == \
        ["run_started", "note", "note", "run_finished"]
    assert [e.get("text") for e in _read_events(port, state.token, "20261201-120000-smoke", start=2)] == ["b", None]


def test_a_half_written_last_line_waits_for_its_end(feed):
    port, state, path = feed
    path.write_text(json.dumps({"type": "run_started"}) + "\n" + '{"type": "run_fin')
    result = []

    def read():
        result.extend(_read_events(port, state.token, "20261201-120000-smoke"))
    # The run is not live, so the stream ends after the first pass: only the whole line comes out.
    read()
    assert [e["type"] for e in result] == ["run_started"]


def test_the_feed_reads_on_from_its_last_offset_not_the_whole_file_each_time():
    text = (pathlib_web := __import__("pathlib").Path(web.__file__)).read_text()
    feed = text[text.index("def _events"):text.index("def serve")]
    assert "events.seek(offset)" in feed and "read_text" not in feed


def test_the_card_name_does_not_change_when_the_camera_count_does(tmp_path):
    sampler = Sampler(tmp_path / "r.csv")
    sampler.watch("cam001", 1, group="Fake cameras")
    sampler.watch("cam002", 1, group="Fake cameras")
    two = sampler._live_rows([_row("cam001", 1.0, 40.0), _row("cam002", 1.0, 40.0)])
    one = sampler._live_rows([_row("cam001", 1.0, 40.0)])
    assert two[0]["label"] == one[0]["label"] == "Fake cameras"
    assert (two[0]["count"], one[0]["count"]) == (2, 1)


def test_the_sampler_loop_sends_the_live_view_combined_rows(tmp_path):
    import os
    seen = []
    sampler = Sampler(tmp_path / "r.csv", interval=0.05, on_sample=seen.append)
    sampler.watch("cam001", os.getpid(), group="Fake cameras")
    sampler.watch("cam002", os.getpid(), group="Fake cameras")
    sampler.watch("recorder", os.getpid())
    sampler.start()
    time.sleep(0.4)
    sampler.stop()
    labels = {row["label"] for row in seen}
    assert labels == {"recorder", "Fake cameras"}  # no per-camera rows reach the live view
    csv_text = (tmp_path / "r.csv").read_text()
    assert "cam001" in csv_text and "cam002" in csv_text


def test_stress_watches_every_camera_in_the_fake_cameras_group(tmp_path, monkeypatch):
    from types import SimpleNamespace
    from revere_harness.suites import stress

    class FakeCam:
        def __init__(self, spec, log_dir):
            self.spec, self.pid = spec, 4000 + spec.index

        def start(self):
            pass

    watched = []
    monkeypatch.setattr(stress, "FakeCamera", FakeCam)
    sampler = SimpleNamespace(watch=lambda label, pid, group=None: watched.append((label, pid, group)))
    params = {"resolution": "640x360", "fps": 10, "bitrate_kbps": 800}
    ctx = SimpleNamespace(params=params, out_dir=tmp_path, sampler=sampler, reporter=SimpleNamespace(fault=lambda *a: None))
    run = SimpleNamespace(step=lambda name: __import__("contextlib").nullcontext(), check=lambda ok, msg: None)
    stress._Rig(run, ctx).start_cameras(3)
    assert watched == [("cam001", 4001, "Fake cameras"), ("cam002", 4002, "Fake cameras"), ("cam003", 4003, "Fake cameras")]
