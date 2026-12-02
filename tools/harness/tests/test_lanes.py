import json
import time

from revere_harness import camera as camera_module
from revere_harness.camera import CameraSpec, FakeCamera
from revere_harness.lanes import LanePoller, fault_down
from revere_harness.reporter import Reporter


class _Api:
    def __init__(self):
        self.listing = []
        self.fail = False

    def cameras(self):
        if self.fail:
            raise RuntimeError("down")
        return self.listing


def _cam(name, receiving, failed=False):
    return {"camera_name": name, "receiving_video": receiving, "stream_failed": failed}


def test_the_first_poll_reports_every_camera_then_only_changes():
    api, seen = _Api(), []
    poller = LanePoller(api, ["cam001", "cam002"], seen.append)
    api.listing = [_cam("cam001", True), _cam("cam002", True)]
    assert poller.poll_once() == {"cam001": {"receiving": True, "failed": False}, "cam002": {"receiving": True, "failed": False}}
    assert poller.poll_once() == {}
    api.listing = [_cam("cam001", True), _cam("cam002", False, failed=True)]
    assert poller.poll_once() == {"cam002": {"receiving": False, "failed": True}}
    assert len(seen) == 2


def test_a_camera_missing_from_the_list_counts_as_not_receiving():
    api = _Api()
    api.listing = []
    assert LanePoller(api, ["cam001"], lambda c: None).poll_once() == {"cam001": {"receiving": False, "failed": False}}


def test_a_recorder_that_does_not_answer_reports_nothing_and_keeps_polling():
    api, seen = _Api(), []
    poller = LanePoller(api, ["cam001"], seen.append)
    api.fail = True
    assert poller.poll_once() == {} and seen == []
    api.fail = False
    api.listing = [_cam("cam001", True)]
    assert poller.poll_once() != {}


def test_the_poll_thread_reports_and_stops():
    api, seen = _Api(), []
    api.listing = [_cam("cam001", True)]
    poller = LanePoller(api, ["cam001"], seen.append, interval=0.05)
    poller.start()
    time.sleep(0.3)
    poller.stop()
    assert len(seen) == 1
    assert poller._thread.is_alive() is False


def test_each_fault_action_is_down_back_or_degraded():
    assert [fault_down(a) for a in ("unplug", "plug", "stall on", "stall off", "rtsp off", "rtsp on", "slow", "normal")] == \
        [True, False, True, False, True, False, None, None]


def test_the_reporter_writes_fault_and_stream_events(tmp_path):
    path = tmp_path / "events.jsonl"
    reporter = Reporter(events_path=path)
    reporter.fault("cam003", "unplug")
    reporter.streams({"cam003": {"receiving": False, "failed": False}})
    first, second = (json.loads(line) for line in path.read_text().splitlines())
    assert (first["type"], first["camera"], first["action"], first["down"]) == ("fault", "cam003", "unplug", True)
    assert second["type"] == "streams" and second["cameras"]["cam003"]["receiving"] is False


def test_a_fake_camera_tells_its_hook_when_the_harness_cuts_it_off(tmp_path, monkeypatch):
    calls = []
    monkeypatch.setattr(camera_module.net, "set_link", lambda index, up: calls.append(("link", up)))
    monkeypatch.setattr(camera_module.net, "set_slow", lambda *a, **k: None)
    cam = FakeCamera(CameraSpec(name="cam003", index=3), tmp_path)
    cam.command = lambda *a, **k: {}
    told = []
    cam.on_fault = lambda name, action: told.append((name, action))
    cam.unplug()
    cam.plug()
    cam.stall(True)
    cam.stall(False)
    cam.rtsp(False)
    cam.slow(100)
    assert told == [("cam003", "unplug"), ("cam003", "plug"), ("cam003", "stall on"), ("cam003", "stall off"),
                    ("cam003", "rtsp off"), ("cam003", "slow")]
    assert calls == [("link", False), ("link", True)]


def test_a_camera_with_no_hook_still_works(tmp_path, monkeypatch):
    monkeypatch.setattr(camera_module.net, "set_link", lambda index, up: None)
    FakeCamera(CameraSpec(name="cam001", index=1), tmp_path).unplug()


def test_the_stress_rig_starts_the_lane_poller_once_cameras_are_added_and_stops_it(tmp_path):
    from contextlib import nullcontext
    from types import SimpleNamespace
    from revere_harness.suites import stress

    api = _Api()
    api.listing = [_cam("cam001", True)]
    api.add_camera = lambda name, *a, **k: {"camera_id": f"id-{name}"}
    events = []
    ctx = SimpleNamespace(reporter=SimpleNamespace(streams=events.append, fault=lambda *a: None))
    run = SimpleNamespace(step=lambda n: nullcontext(), check=lambda ok, msg: None)
    rig = stress._Rig(run, ctx)
    rig.api = api
    rig.cams = [SimpleNamespace(spec=SimpleNamespace(name="cam001", username="u", password="p"))]
    rig.add_all()
    assert rig.lanes is not None
    time.sleep(0.2)
    rig.stop_everything()
    assert rig.lanes._thread.is_alive() is False
    assert events and events[0] == {"cam001": {"receiving": True, "failed": False}}
