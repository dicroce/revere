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

    def cameras(self, timeout=None):
        self.calls = getattr(self, "calls", 0) + 1
        self.timeouts = getattr(self, "timeouts", []) + [timeout]
        if getattr(self, "gate", None) is not None:
            self.entered.set()
            self.gate.wait(5)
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
    ctx = SimpleNamespace(reporter=SimpleNamespace(streams=events.append, fault=lambda *a: None, progress=lambda *a: None, note=lambda *a: None))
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


def test_the_poller_waits_between_polls_instead_of_spinning():
    api = _Api()
    api.listing = [_cam("cam001", True)]
    poller = LanePoller(api, ["cam001"], lambda c: None, interval=0.2)
    poller.start()
    time.sleep(0.5)
    poller.stop()
    assert 2 <= api.calls <= 4  # one at once, then one per 0.2 s


def test_a_poll_uses_a_short_timeout():
    api = _Api()
    api.listing = [_cam("cam001", True)]
    LanePoller(api, ["cam001"], lambda c: None).poll_once()
    assert api.timeouts[0] is not None and api.timeouts[0] <= 5


def test_an_answer_that_arrives_after_stop_is_not_written():
    import threading
    api, seen = _Api(), []
    api.listing = [_cam("cam001", True)]
    api.gate, api.entered = threading.Event(), threading.Event()
    poller = LanePoller(api, ["cam001"], seen.append, interval=0.05)
    poller.start()
    assert api.entered.wait(2)           # the poll is waiting on the recorder
    stopper = threading.Thread(target=poller.stop)
    stopper.start()
    time.sleep(0.2)                       # stop has been asked for
    api.gate.set()                        # the late answer arrives
    stopper.join(5)
    assert seen == []


def test_cameras_added_or_removed_while_it_runs_are_followed_or_dropped():
    api, seen = _Api(), []
    poller = LanePoller(api, ["cam001"], seen.append)
    api.listing = [_cam("cam001", True), _cam("cam002", True)]
    poller.add("cam002")
    poller.add("cam002")  # twice is the same camera
    assert sorted(poller.poll_once()) == ["cam001", "cam002"]
    poller.remove("cam002")
    api.listing = [_cam("cam001", True), _cam("cam002", False)]
    assert poller.poll_once() == {}
    poller.add("cam002")  # added again later: reported afresh
    assert list(poller.poll_once()) == ["cam002"]


def test_the_removed_action_is_neither_down_nor_up():
    assert fault_down("removed") is None


def test_stress_gives_each_camera_the_reporters_fault_hook(tmp_path, monkeypatch):
    from types import SimpleNamespace
    from revere_harness.suites import stress

    class FakeCam:
        def __init__(self, spec, log_dir):
            self.spec, self.pid, self.on_fault = spec, 4000 + spec.index, None

        def start(self):
            pass

    made = []
    monkeypatch.setattr(stress, "FakeCamera", lambda spec, d: made.append(FakeCam(spec, d)) or made[-1])
    told = []
    reporter = SimpleNamespace(fault=lambda camera, action: told.append((camera, action)))
    ctx = SimpleNamespace(params={"resolution": "640x360", "fps": 10, "bitrate_kbps": 800}, out_dir=tmp_path,
                          sampler=SimpleNamespace(watch=lambda *a, **k: None), reporter=reporter)
    run = SimpleNamespace(step=lambda n: __import__("contextlib").nullcontext(), check=lambda ok, msg: None)
    stress._Rig(run, ctx).start_cameras(2)
    for cam in made:
        cam.on_fault(cam.spec.name, "unplug")
    assert told == [("cam001", "unplug"), ("cam002", "unplug")]


def test_add_remove_follows_each_added_camera_and_marks_each_removal(tmp_path, monkeypatch):
    from contextlib import nullcontext
    from types import SimpleNamespace
    from revere_harness.suites import stress

    api = _Api()
    api.listing = []
    api.add_camera = lambda name, *a, **k: {"camera_id": f"id-{name}"}
    api.remove_camera = lambda camera_id, delete_files=True: {}
    faults, notes = [], []
    ctx = SimpleNamespace(reporter=SimpleNamespace(streams=lambda c: None, fault=lambda cam, action: faults.append((cam, action)),
                                                   note=notes.append),
                          sampler=SimpleNamespace(elapsed=lambda: 0.0))
    run = SimpleNamespace(step=lambda n: nullcontext(), check=lambda ok, msg: None)
    rig = stress._Rig(run, ctx)
    rig.api = api
    rig.need_recorder = lambda: None
    rig.cams = [SimpleNamespace(spec=SimpleNamespace(name=f"cam00{i}", username="u", password="p")) for i in (1, 2)]
    monkeypatch.setattr(stress, "SETTLE_SECONDS", 0.0)
    clock = __import__("itertools").count(1000, 7)
    ctx.sampler.elapsed = lambda: float(next(clock))
    try:
        stress._add_remove(rig, 0.0)
    finally:
        rig.stop_everything()
    assert rig.lanes is not None and sorted(rig.lanes._names) == []
    # One quiet moment per cycle, and at least three however short the run, or growth could not be judged.
    assert len(rig.settled_times) == 3 and rig.settled_times == sorted(rig.settled_times)
    assert ("cam001", "removed") in faults and ("cam002", "removed") in faults


def test_api_cameras_passes_the_short_timeout_to_the_request():
    from revere_harness.api import Api
    seen = []
    api = Api("http://127.0.0.1:1", "t")
    api.request = lambda method, path, query=None, body=None, timeout=60.0: seen.append(timeout) or (200, b'{"cameras": []}')
    assert api.cameras(timeout=3.0) == [] and api.cameras() == []
    assert seen[0] == 3.0


def test_a_removal_waits_for_a_poll_in_flight_and_the_camera_is_not_reported_after_it():
    import threading
    api = _Api()
    api.listing = [_cam("cam001", True), _cam("cam002", True)]
    order = []
    in_report = threading.Event()

    def report(changed):
        in_report.set()
        time.sleep(0.2)
        order.append(("report", sorted(changed)))
    poller = LanePoller(api, ["cam001", "cam002"], report)
    poll = threading.Thread(target=poller.poll_once)
    poll.start()
    assert in_report.wait(2)
    poller.remove("cam002")               # called while the report is being written: it must wait
    order.append(("removed", None))
    poll.join(5)
    api.listing = [_cam("cam001", True), _cam("cam002", False)]
    assert poller.poll_once() == {} and [o[0] for o in order] == ["report", "removed"]


def test_a_failing_report_is_noted_once_and_the_poller_keeps_going(capsys):
    api, calls = _Api(), []
    api.listing = [_cam("cam001", True)]

    def report(changed):
        calls.append(changed)
        raise OSError("disk full")
    poller = LanePoller(api, ["cam001"], report, interval=0.05)
    poller.start()
    time.sleep(0.4)
    api.listing = [_cam("cam001", False)]  # a change, so there is something to write again
    time.sleep(0.3)
    poller.stop()
    err = capsys.readouterr().err
    assert err.count("could not record") == 1 and "disk full" in err
    assert len(calls) >= 2 and api.calls > 4  # it went on polling after the failure


def test_a_change_that_could_not_be_written_is_reported_again_on_the_next_poll():
    api, seen, fail = _Api(), [], [True]
    api.listing = [_cam("cam001", True)]

    def report(changed):
        if fail[0]:
            raise OSError("disk full")
        seen.append(changed)
    poller = LanePoller(api, ["cam001"], report)
    try:
        poller.poll_once()
    except OSError:
        pass
    fail[0] = False
    assert poller.poll_once() == {"cam001": {"receiving": True, "failed": False}} and len(seen) == 1


def test_cameras_are_added_several_at_once_and_failures_are_reported(tmp_path):
    import threading
    from contextlib import nullcontext
    from types import SimpleNamespace
    from revere_harness.api import ApiError
    from revere_harness.suites import stress

    inside, peak, lock = 0, 0, threading.Lock()

    def add(name, *a, **k):
        nonlocal inside, peak
        with lock:
            inside += 1
            peak = max(peak, inside)
        time.sleep(0.05)
        with lock:
            inside -= 1
        if name == "cam003":
            raise ApiError(0, "no")
        return {"camera_id": f"id-{name}"}

    checks, progress = [], []
    ctx = SimpleNamespace(reporter=SimpleNamespace(streams=lambda c: None, fault=lambda *a: None, progress=progress.append, note=lambda *a: None))
    run = SimpleNamespace(step=lambda n: nullcontext(), check=lambda ok, msg: checks.append((ok, msg)))
    rig = stress._Rig(run, ctx)
    api = _Api()
    api.listing = [_cam(f"cam{i:03d}", True) for i in range(1, 9)]
    api.add_camera = add
    rig.api = api
    rig.cams = [SimpleNamespace(spec=SimpleNamespace(name=f"cam{i:03d}", username="u", password="p")) for i in range(1, 9)]
    rig.add_all()
    rig.stop_everything()
    assert 1 < peak <= stress.ADD_WORKERS
    assert list(rig.ids) == [f"cam{i:03d}" for i in range(1, 9) if i != 3]  # in camera order, the failed one left out
    assert checks and checks[0][0] is False and "cam003" in checks[0][1]
    assert len(progress) == 8 and progress[-1].startswith("added 8 of 8")


def _finishing_rig(settled, monkeypatch):
    from contextlib import nullcontext
    from types import SimpleNamespace
    from revere_harness import growth
    from revere_harness.suites import stress

    calls = []
    monkeypatch.setattr(growth, "analyse_settled", lambda rows, times, **k: calls.append(("settled", list(times))) or [])
    monkeypatch.setattr(growth, "analyse", lambda rows, **k: calls.append(("second half", None)) or [])
    skipped = []
    run = SimpleNamespace(step=lambda n: nullcontext(), check=lambda ok, msg: None, skip=skipped.append)
    ctx = SimpleNamespace(sampler=SimpleNamespace(rows=lambda name: []), reporter=SimpleNamespace(note=lambda t: None))
    rig = stress._Rig(run, ctx)
    rig.recorder = SimpleNamespace(proc=SimpleNamespace(poll=lambda: None, returncode=None), stop=lambda: 0)
    rig.api = object()
    rig.settled_times = settled
    return rig, calls, skipped


def test_a_run_with_quiet_moments_is_judged_at_them_and_says_how_many_it_needs(monkeypatch):
    rig, calls, skipped = _finishing_rig([10.0, 20.0], monkeypatch)
    rig.finish()
    assert calls == [("settled", [10.0, 20.0])]
    assert "3 add/remove cycles" in skipped[0] and "150" not in skipped[0]


def test_a_run_without_quiet_moments_is_judged_on_its_second_half(monkeypatch):
    rig, calls, skipped = _finishing_rig([], monkeypatch)
    rig.finish()
    assert calls == [("second half", None)] and "150 s" in skipped[0]


def test_every_storm_cycle_streams_past_the_recorders_short_session_mark(monkeypatch):
    from contextlib import nullcontext
    from types import SimpleNamespace
    from revere_harness.suites import stress

    sleeps, events = [], []
    monkeypatch.setattr(stress.time, "sleep", lambda s: sleeps.append(s))
    cam = SimpleNamespace(unplug=lambda: events.append("unplug"), plug=lambda: events.append("plug"))
    ctx = SimpleNamespace(reporter=SimpleNamespace(note=lambda t: None, metric=lambda *a, **k: None),
                          sampler=SimpleNamespace(elapsed=lambda: 0.0))
    run = SimpleNamespace(step=lambda n: nullcontext(), check=lambda ok, msg: None)
    rig = stress._Rig(run, ctx)
    rig.need_recording = lambda: None
    rig.cams, rig.ids = [cam], {}
    rig.wait_recording = lambda names, timeout: ([], 3.0)
    rig.api = SimpleNamespace(contents=lambda *a, **k: [])
    stress._reconnect_storm(rig, 0.05)
    assert sleeps[:2] == [stress.STORM_DOWN, stress.STORM_STREAM] and stress.STORM_STREAM >= 65.0
