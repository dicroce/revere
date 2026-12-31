"""The part that pulls a camera's cable: the cable itself, and what the part makes of what it finds."""
from __future__ import annotations

import pathlib
import socket
import threading
import time
from types import SimpleNamespace

import pytest

from revere_harness.release.cable import Cable
from revere_harness.view_steps import CHANGED, UNTOUCHED
from revere_harness.windows import suite


@pytest.fixture
def echo():
    """A camera that sends back what it gets. Yields its port and the connections it has."""
    door, there = socket.create_server(("127.0.0.1", 0)), []

    def answer(s):
        try:
            while data := s.recv(65536):
                s.sendall(data)
        except OSError:
            pass
        there.remove(s)
        s.close()

    def serve():
        while True:
            try:
                s, _ = door.accept()
            except OSError:
                return
            there.append(s)
            threading.Thread(target=answer, args=(s,), daemon=True).start()
    threading.Thread(target=serve, daemon=True).start()
    yield door.getsockname()[1], there
    door.close()


def _until(done) -> bool:
    end = time.monotonic() + 5.0
    while not done() and time.monotonic() < end:
        time.sleep(0.01)
    return bool(done())


def _ends(s: socket.socket) -> bool:
    s.settimeout(5.0)
    try:
        return s.recv(10) == b""
    except ConnectionError:
        return True


def test_the_cable_passes_everything_on_and_can_be_pulled(echo):
    port, there = echo
    cable = Cable(port)
    with pytest.raises(RuntimeError, match="nothing is connected"):
        cable.pull()
    with socket.create_connection(("127.0.0.1", cable.port), timeout=5.0) as one:
        sent, got = bytes(range(256)) * 2000, b""
        threading.Thread(target=one.sendall, args=(sent,), daemon=True).start()
        while len(got) < len(sent):
            got += one.recv(65536)
        assert got == sent and len(cable.connections) == 1
        before = time.time()
        assert before <= cable.pull() <= time.time()
        assert _ends(one) and _until(lambda: not there), "both sides have to notice"
    with socket.create_connection(("127.0.0.1", cable.port), timeout=5.0) as again:
        again.sendall(b"still there")
        assert again.recv(20) == b"still there" and len(cable.connections) == 2 and cable.connections[1] >= before
        cable.stop()
        assert _ends(again)
    with pytest.raises(OSError):
        socket.create_connection(("127.0.0.1", cable.port), timeout=1.0)


def test_when_one_side_goes_the_other_does_too(echo):
    port, there = echo
    cable = Cable(port)
    one = socket.create_connection(("127.0.0.1", cable.port), timeout=5.0)
    assert _until(lambda: there)
    one.close()
    assert _until(lambda: not there and not cable._open)
    cable.stop()


class Clock:
    def __init__(self) -> None:
        self.now = 1000.0

    def time(self) -> float:
        return self.now

    def sleep(self, seconds: float) -> None:
        self.now += seconds


class Notes:
    def __init__(self) -> None:
        self.said: list[str] = []

    def note(self, text: str) -> None:
        self.said.append(text)

    def __getattr__(self, name: str):
        return lambda *a, **k: None


def _part(monkeypatch, cut_gaps, steady=0.07, back_after=0.4, stops_at=None, part=suite.reconnect, refused=None):
    """The part with a made-up Revere. Returns its results, the notes and when it cut."""
    clock, notes, gaps = Clock(), Notes(), list(cut_gaps)
    monkeypatch.setattr(suite, "time", clock)
    run = suite.suite.Run("reconnect", notes)

    class MadeUpCable:
        connections: list[float] = [900.0]
        cuts: list[float] = []

        def pull(self):
            if stops_at == len(self.cuts):
                raise RuntimeError("nothing is connected, so there is nothing to cut")
            self.cuts.append(clock.now)
            if back_after is not None:
                self.connections.append(clock.now + back_after)
            return clock.now
    cable = MadeUpCable()
    cable.connections, cable.cuts = [900.0], []

    def cameras(sub_video):
        assert sub_video == "" and test.behind_a_cable

    def switched(path, body):
        assert path == "/update_camera_properties" and body == {"camera_id": "2", "do_motion_detection": len(cable.cuts) % 2 == 0}
        cable.pull()
        return {"ok": True} if refused is None or len(cable.cuts) != refused else {"error": "no"}
    test = suite.WindowsTest(run, suite.suite.Context(pathlib.Path("/nowhere"), notes, notes), SimpleNamespace(), SimpleNamespace())
    test.cable, test.ids = cable, {"cam1": "1", "cam2": "2"}
    test.record_two_cameras, test.cameras_are_well = cameras, lambda: None
    test.need_recording = lambda: SimpleNamespace(post_json=switched)
    seen = {suite.reconnect: suite.SEEN_S, suite.switch: suite.SWITCHED_SEEN_S}[part]

    def missing_after(name, cut, looked_at):
        assert looked_at == seen and clock.now >= cut + seen and cut == cable.cuts[-1]
        return gaps[len(cable.cuts) - 1] if name == suite.CUT else steady
    test.missing_after = missing_after
    part(test)
    return {r.name: r.status for r in run.results}, notes.said, cable.cuts


LAST = "at most 3 s are missing after every cut"
GOOD = [0.3] * suite.CUTS


def test_twelve_short_gaps_pass_and_one_long_one_doesnt(monkeypatch):
    results, said, cuts = _part(monkeypatch, GOOD)
    assert set(results.values()) == {"passed"} and list(results) == suite.PARTS["reconnect"].steps[len(suite.RECORDS):]
    assert len(cuts) == 12 and (suite.CUT, suite.STEADY, suite.MAX_CUT_GAP_S) == ("cam2", "cam1", 3.0), "the steps' names say so"
    assert any("typically 0.30 s, at most 0.30 s, more than 3 s after 0 of 12 cuts" in s for s in said)
    results, said, _ = _part(monkeypatch, GOOD[:-1] + [3.2])
    assert [name for name, status in results.items() if status != "passed"] == [LAST]
    assert any("at most 3.20 s, more than 3 s after 1 of 12 cuts" in s for s in said)


def test_the_cuts_are_far_enough_apart_and_not_in_step_with_reveres_two_seconds(monkeypatch):
    _, _, cuts = _part(monkeypatch, GOOD)
    apart = [b - a for a, b in zip(cuts, cuts[1:])]
    assert cuts[0] - 1000.0 >= 70.0 and min(apart) >= 70.0
    assert len({round(cut % 2.0, 1) for cut in cuts}) >= 8


def test_what_says_nothing_about_revere_doesnt_pass(monkeypatch):
    results, _, _ = _part(monkeypatch, GOOD, steady=1.4)
    assert [n for n, s in results.items() if s != "passed"] == ["cam1, which wasn't cut, has no gap"]
    results, _, _ = _part(monkeypatch, GOOD, back_after=None)
    assert [n for n, s in results.items() if s != "passed"] == ["Revere connects again after every cut"]
    results, _, _ = _part(monkeypatch, GOOD, stops_at=5)
    assert set(results.values()) == {"failed"}, "five good cuts aren't twelve"
    results, _, _ = _part(monkeypatch, GOOD, stops_at=0)
    assert set(results.values()) == {"failed"}


def test_switching_motion_detection_may_cost_a_second_at_most(monkeypatch):
    def failed(*a, **k):
        return [n for n, s in _part(monkeypatch, *a, part=suite.switch, **k)[0].items() if s != "passed"]
    results, said, cuts = _part(monkeypatch, GOOD, part=suite.switch)
    assert set(results.values()) == {"passed"} and list(results) == suite.PARTS["switch"].steps[len(suite.RECORDS):]
    # After 1.0.0's 24 s without video there still have to be 60 s of it.
    assert len(cuts) == 12 and min(b - a for a, b in zip(cuts, cuts[1:])) >= 100.0 and suite.MAX_SWITCH_GAP_S == 1.0
    assert failed(GOOD[:-1] + [2.2]) == ["at most 1 s is missing after every change"], "a version that waits its 2 s"
    assert failed(GOOD, steady=1.4) == ["cam1, which wasn't changed, has no gap"]
    assert failed(GOOD, back_after=None) == ["Revere connects again after every change"], "a change that changed nothing"
    assert len(failed(GOOD, refused=4)) == 4


def test_only_the_camera_that_is_cut_is_behind_the_cable(monkeypatch, tmp_path):
    made = []

    class Camera:
        def __init__(self, spec, relay, ffmpeg, folder):
            self.spec, self.address = spec, f"rtsp://127.0.0.1:{relay.port}/{spec.name}/main"
            made.append(self)

        def start(self): ...
        def stop(self): ...
    monkeypatch.setattr(suite, "CodeCamera", Camera)
    monkeypatch.setattr(suite, "Relay", lambda *a: SimpleNamespace(port=18554, start=lambda: None, stop=lambda: None))
    notes = Notes()
    test = suite.WindowsTest(suite.suite.Run("reconnect", notes), suite.suite.Context(tmp_path, notes, notes), SimpleNamespace(mediamtx=pathlib.Path("m"), ffmpeg="f"), SimpleNamespace())
    test.behind_a_cable = True
    test.start_cameras("")
    try:
        assert list(test.cameras) == [CHANGED, UNTOUCHED] and test.cable.to_port == 18554
        assert [c.address for c in made] == ["rtsp://127.0.0.1:18554/cam1/main", f"rtsp://127.0.0.1:{test.cable.port}/cam2/main"]
        assert [c.spec.onvif for c in made] == [True, False] and test.cable.stop in test.closing()
    finally:
        test.cable.stop()
