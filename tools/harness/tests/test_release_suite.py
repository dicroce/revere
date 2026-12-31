"""The release test's steps, checked without installing anything: the fixed lists, and that an update gone wrong is noticed."""
from __future__ import annotations

import array
import contextlib
import dataclasses
import inspect
import io
import json
import math
import os
import pathlib
import re
import signal
import socket
import subprocess
import sys
import threading
import time
import types
from datetime import datetime, timedelta, timezone

import pytest

from revere_harness import recorded, sound, view_steps
from revere_harness.fakecam.onvif import OnvifConfig
from revere_harness.release import NotHere, camera, linux, mac, onvif_process, recorder, suite
from revere_harness.release.computer import Computer
from revere_harness.steps import Run, StepResult
from revere_harness.windows import suite as windows_suite
from revere_harness.windows.computer import Windows

SETTINGS = suite.Settings(pathlib.Path("a"), pathlib.Path("revere-v1.0.0-linux-app.AppImage"), "0.0.58", "1.0.0", pathlib.Path("m"), "ffmpeg")
# Which computers, their parts and their packages' names.
KINDS = {Windows: windows_suite.PARTS, linux.Deb: suite.PARTS, linux.DebArm: suite.PARTS, linux.AppImage: suite.PARTS, mac.Mac: mac.PARTS, mac.IntelMac: mac.PARTS}
NAMES = {Windows: "windows-app-setup.exe", linux.Deb: "linux-amd64.deb", linux.DebArm: "linux-arm64.deb", linux.AppImage: "linux-app.AppImage",
         mac.Mac: "macos-app.dmg", mac.IntelMac: "macos-intel-app.dmg"}
OTHERS = ["windows-app-setup.exe", "linux-amd64.deb", "linux-arm64.deb", "linux-app.AppImage", "macos-app.dmg", "macos-intel-app.dmg", "windows-cloud-setup.exe"]
CASES = [(kind, part) for kind, parts in KINDS.items() for part in parts]


# --- where it may run, and what it is given

@pytest.mark.parametrize("kind", KINDS)
def test_it_refuses_a_computer_somebody_uses(kind, monkeypatch, tmp_path):
    for actions, runner in (("", ""), ("true", "self-hosted"), ("", "github-hosted")):
        monkeypatch.setenv("GITHUB_ACTIONS", actions)
        monkeypatch.setenv("RUNNER_ENVIRONMENT", runner)
        with pytest.raises(NotHere):
            suite.main(["--part", "probe", "--first", f"revere-v1.0.0-{NAMES[kind]}", "--mediamtx", "m", "--ffmpeg", "f", "--out", str(tmp_path / "out")], {"x": kind}, KINDS[kind])
        assert not (tmp_path / "out").exists()


@pytest.mark.parametrize("kind", KINDS)
def test_the_version_comes_from_the_packages_name(kind):
    assert kind.version_of(pathlib.Path(f"x/revere-v1.0.0-{NAMES[kind]}")) == "1.0.0"
    for other in [name for name in OTHERS if name != NAMES[kind]]:
        with pytest.raises(ValueError):
            kind.version_of(pathlib.Path(f"revere-v1.0.0-{other}"))
    with pytest.raises(ValueError):
        kind.version_of(pathlib.Path(f"revere-v{NAMES[kind]}"))


# --- the lists

@pytest.mark.parametrize("kind,part", CASES)
def test_no_step_is_listed_twice(kind, part):
    names = suite.expected(KINDS[kind][part], kind, SETTINGS)
    assert names and len(names) == len(set(names))
    assert not any("{" in name for name in names)


def _written(function: object) -> str:
    """The source of a part, and of what it calls that has steps of its own."""
    shared = {"files_are_the_installers": suite.files_are_the_installers, "test.begin": suite.ReleaseTest.begin, "smaller_stream_ready": view_steps.smaller_stream_ready,
              "record_two_cameras": suite.ReleaseTest.record_two_cameras, "start_cameras": suite.ReleaseTest.start_cameras, "add_cameras": suite.ReleaseTest.add_cameras}
    source, used = inspect.getsource(function), set()
    while more := next((name for name in shared if name not in used and f"{name}(" in source), None):
        used.add(more)
        source += inspect.getsource(shared[more])
    return source


@pytest.mark.parametrize("kind,part", CASES)
def test_every_step_of_a_part_is_in_its_list_and_the_other_way_round(kind, part):
    chosen, written = KINDS[kind][part], set()
    for literal, constant in re.findall(r'run\.step\((?:f?"((?:[^"\\]|\\.)*)"|([A-Z_]+))\)', _written(chosen.run)):
        name = literal or getattr(suite, constant)
        name = name.replace("{settings.first_version}", "0.0.58").replace("{settings.new_version}", "1.0.0")
        for a, b in (("{spec.name}", ("cam1", "cam2")), ("{name}", ("cam1", "cam2")), ("{word}", ("on", "off"))):
            if a in name:
                written |= {name.replace(a, x) for x in b}
                break
        else:
            written.add(name)
    written -= {name for name, only in suite.ONLY.items() if not getattr(kind, only)}
    listed = set(suite.expected(chosen, kind, SETTINGS)) - (set(suite.view_step_names()) if part == "view" else set())
    assert written == listed, f"only written {sorted(written - listed)}, only listed {sorted(listed - written)}"


def test_a_step_without_a_result_is_a_failure():
    names = suite.expected(suite.PARTS["probe"], Windows, SETTINGS)
    results = [StepResult("probe", name, "passed", 1.0) for name in names]
    assert suite.missing("probe", names, results) == []
    gone = suite.missing("probe", names, results[:3] + results[4:])
    assert [(r.name, r.status) for r in gone] == [(names[3], "failed")]


def test_the_view_steps_are_listed_without_running_them():
    names = suite.view_step_names()
    assert "the open View plays video from before the change" in names
    assert "a new View plays video from the smaller stream" in names
    assert "a camera picture that is wrong on purpose is noticed: green" in names
    assert len(names) > 35


# --- an update, with everything around it made up

class Quiet:
    def __getattr__(self, name: str) -> object:
        return lambda *a, **k: None


class MadeUp(Computer):
    """Revere as a few values. Each test changes one of them."""
    package, vision_file = "-linux-app.AppImage", "vision"
    asks = new_file = True

    def __init__(self) -> None:
        self.says, self.files, self.log, self.entry, self.reveres, self.took = "0.0.58", {"revere": "1", "vision": "1"}, "Shutdown complete", "", 1, 2.0
        self.after = {"says": "1.0.0", "files": {"revere": "2", "vision": "2"}, "entry": "/x/revere-v1.0.0-linux-app.AppImage --start_minimized"}
        self.in_package = {"revere": "2", "vision": "2"}
        self.hours, self.days, self.password, self.web_password, self.open = 24, 0.05, "", "", []

    def make_desk(self): ...
    def install(self, package): ...
    def update(self, package): self.__dict__.update(self.after)
    def start(self): return {"version": self.says}
    def quit(self, timeout=40.0): return self.took
    def api(self): return self
    def cameras(self): return [self.camera("cam1"), self.camera("cam2")]
    def camera(self, name): return {"camera_name": name, "do_motion_detection": False, "min_continuous_recording_hours": self.hours, "state": self.says}
    def sign_in(self): self.password = self.web_password = "from before"
    def get_json(self, path, **query): return {"retention_days": self.days, "byte_rate": 500_000}

    def post_json(self, path, body):
        if path == "/login":
            return {"token": "t"} if body["password"] == self.password else {}
        self.hours = body["min_continuous_recording_hours"]
        return {"ok": True}

    def newest_log(self): return "revere_log_1"
    def read_log(self, name): return self.log
    def program_files(self): return dict(self.files)
    def package_files(self, package): return self.in_package
    def view(self, desk, camera_id, log_path): ...
    def set_login_entry(self): self.entry = "/x/revere-v0.0.58-linux-app.AppImage --start_minimized"
    def login_entry(self): return self.entry


class MadeUpTest(suite.ReleaseTest):
    def record_two_cameras(self, sub_video="h264"):
        assert sub_video == "", "older releases can't choose a stream"
        self.cameras, self.ids, self.api = {"cam1": None, "cam2": None}, {"cam1": "1", "cam2": "2"}, self.computer
        for name in suite.expected(suite.Part(suite.RECORDS, None), self.computer, self.settings):
            with self.run.step(name):
                pass

    def record(self, name, stream, seconds): self.periods.append(view_steps.Period(name, stream, 1.0, 2.0))
    def open_view(self): ...
    def close_view(self): ...
    def expect_live(self, stream): ...
    def expect_recorded(self, period): ...
    def record_again(self, since): ...
    def answer(self, when): ...
    def span(self, camera_id, start, end): return [], datetime.fromtimestamp(0, timezone.utc), datetime.fromtimestamp(1, timezone.utc)


def _update(monkeypatch, computer: MadeUp) -> list[str]:
    """Runs the update part and returns the steps that didn't pass."""
    monkeypatch.setattr(recorder, "running", lambda: [None] * computer.reveres)
    monkeypatch.setattr(recorder, "open_to_others", lambda: computer.open)
    run = Run("update", Quiet())
    suite.update(MadeUpTest(run, suite.Context(pathlib.Path("/nowhere"), Quiet(), Quiet()), SETTINGS, computer))
    assert {r.name for r in run.results} == set(suite.expected(suite.PARTS["update"], computer, SETTINGS))
    return [r.name for r in run.results if r.status != "passed"]


def test_a_good_update_passes(monkeypatch):
    assert _update(monkeypatch, MadeUp()) == []


class LikeAPerson(MadeUp):
    """A computer where the test also listens, exports and goes back."""
    as_a_person = True

    def __init__(self) -> None:
        super().__init__()
        self.old_again = {"says": "0.0.58", "files": dict(self.files)}
        self.pictures = 100

    def install(self, package): self.__dict__.update(self.old_again)


class LikeAPersonTest(MadeUpTest):
    def live_sound(self): ...
    def open_view_again(self): ...
    def export_is_right(self, start, name): ...
    def oldest(self): return 1.0
    def span(self, camera_id, start, end): return [None] * self.computer.pictures, None, None


def _with_the_way_back(monkeypatch, computer: MadeUp) -> list[str]:
    monkeypatch.setitem(globals(), "MadeUpTest", LikeAPersonTest)
    monkeypatch.setattr(recorded, "longest_gap", lambda *a: recorded.Gap(datetime.now(timezone.utc), 1.0))
    return _update(monkeypatch, computer)


def test_a_good_update_passes_with_the_way_back(monkeypatch):
    assert _with_the_way_back(monkeypatch, LikeAPerson()) == []
    # What only the new version has may stay: the old installer can't know it.
    computer = LikeAPerson()
    computer.old_again["files"]["only-new.dll"] = "2"
    assert _with_the_way_back(monkeypatch, computer) == []


@pytest.mark.parametrize("fault", [
    {"says": "1.0.0"}, {"says": "0.0.58", "pictures": 0}, {"says": "0.0.58", "pictures": 99}, {"says": "0.0.58", "hours": 24}, {"says": "0.0.58", "days": 30.0},
    {"says": "0.0.58", "password": ""}, {"files": {"revere": "1", "vision": "2"}}, {"files": {"revere": "1"}},
], ids=["still the new version", "no recording left", "a picture is gone", "a setting is the default again", "other days kept", "the web password is gone", "the new Vision stayed", "Vision is gone"])
def test_a_way_back_gone_wrong_is_noticed(monkeypatch, fault):
    computer = LikeAPerson()
    computer.old_again.update(fault)
    assert _with_the_way_back(monkeypatch, computer) == [suite.BACK]


@pytest.mark.parametrize("says,wanted,right", [
    ({"version": "1.0.0", "git_revision": "6e132997"}, "1.0.0", True), ({"version": "1.0.0-90-ga8e51eb3", "git_revision": "a8e51eb3"}, "1.0.0", False),
    ({"version": "1.0.0-90-ga8e51eb3", "git_revision": "a8e51eb3"}, "a8e51eb3", True), ({"version": "a8e51eb3", "git_revision": "a8e51eb"}, "a8e51eb3", True),
    ({"version": "1.0.0-90-ga8e51eb3", "git_revision": "a8e51eb3"}, "1.0.0-90-ga8e51eb3", True), ({"version": "1.0.0", "git_revision": "6e132997"}, "a8e51eb3", False),
    ({"version": "a8e51eb3", "git_revision": ""}, "a8e51eb3", False), ({"version": "a8e51eb3"}, "a8e51eb3", False), ({}, "1.0.0", False),
])
def test_a_test_build_is_known_by_its_commit(says, wanted, right):
    run = Run("update", Quiet())
    with run.step("version"):
        suite.ReleaseTest(run, suite.Context(pathlib.Path("/nowhere"), Quiet(), Quiet()), SETTINGS, MadeUp()).is_version(says, wanted)
    assert (run.results[0].status == "passed") is right


def _heard(monkeypatch, tmp_path, *pieces: array.array, plays: bool = True) -> str:
    """live_sound() with a View that writes a piece at every look, and lets nobody read before it's closed. Returns "" or what is wrong."""
    file, left = tmp_path / "heard.raw", list(pieces)
    file.write_bytes(_both(_tone(20)))       # from the View before
    run, done = Run("update", Quiet()), []

    def later(seconds):
        if seconds > 2 and plays:
            with open(file, "ab") as f:
                f.write(_both(left.pop(0)))
    read = pathlib.Path.read_bytes

    def only_closed(path):
        if done[-1] != "closed":
            raise PermissionError(13, "Permission denied", str(path))
        return read(path)
    monkeypatch.setattr(suite.time, "sleep", later)
    monkeypatch.setattr(pathlib.Path, "read_bytes", only_closed)
    test = suite.ReleaseTest(run, suite.Context(tmp_path, Quiet(), Quiet()), SETTINGS, types.SimpleNamespace(heard=lambda: file, as_a_person=True))
    test.desk = Quiet()
    test.need_view = lambda: types.SimpleNamespace(press=done.append, layout=types.SimpleNamespace(outside=(1, 1)))

    def opened():
        done.append("opened")
        if plays:
            file.write_bytes(b"\1\0\3\0" * 7)
    test.open_view, test.close_view, test.expect_live = opened, lambda: done.append("closed"), lambda stream: done.append(stream)
    with run.step("sound"):
        test.live_sound()
    assert done == ["opened", "main", "M", "closed"]
    return run.results[0].detail if run.results[0].status != "passed" else ""


def _both(left_side: array.array) -> bytes:
    return array.array("h", [v for v in left_side for _ in range(2)]).tobytes()


def _tone(seconds: float, hz: float = sound.TONE_HZ, rate: int = suite.HEARD_RATE, loud: int = 4000) -> array.array:
    return array.array("h", (round(loud * math.sin(2 * math.pi * hz * i / rate)) for i in range(int(seconds * rate))))


def test_live_sound_is_the_cameras_and_comes_with_m(monkeypatch, tmp_path):
    none = array.array("h", bytes(2 * 5 * suite.HEARD_RATE))
    assert _heard(monkeypatch, tmp_path, none, _tone(5)) == ""
    assert "begin without sound" in _heard(monkeypatch, tmp_path, _tone(5), _tone(5))
    assert "can't be heard" in _heard(monkeypatch, tmp_path, none, none)
    assert "can't be heard" in _heard(monkeypatch, tmp_path, none, _tone(5, 1000))
    assert "only 1.0 s of sound" in _heard(monkeypatch, tmp_path, none, _tone(1))
    assert "only 1.0 s of sound" in _heard(monkeypatch, tmp_path, none[:suite.HEARD_RATE], _tone(5))
    assert "nothing at all" in _heard(monkeypatch, tmp_path, plays=False)


@pytest.mark.parametrize("person,sub_video,tone", [(True, "", sound.TONE_HZ), (True, "h264", None), (False, "", None)])
def test_a_camera_has_sound_only_where_the_test_listens(monkeypatch, person, sub_video, tone):
    monkeypatch.setattr(suite, "CodeCamera", lambda spec, *a, **k: types.SimpleNamespace(spec=spec, start=lambda: None))
    test = suite.ReleaseTest(Run("x", Quiet()), suite.Context(pathlib.Path("/nowhere"), Quiet(), Quiet()), SETTINGS, types.SimpleNamespace(as_a_person=person, asks=False))
    test.relay, silent = Quiet(), camera.CodeSpec("x", 1).tone
    test.start_cameras(sub_video)
    assert [camera.spec.tone for camera in test.cameras.values()] == [tone or silent, silent]


@pytest.mark.parametrize("wrong", [[], ["there is no sound of the camera in it"]])
def test_an_export_says_how_long_the_recording_itself_has_no_picture(monkeypatch, tmp_path, wrong):
    def ask(api, camera_id, start, end, to):
        to.write_bytes(b"x")
        return 1.0
    monkeypatch.setattr(suite.export, "ask", ask)
    monkeypatch.setattr(suite.export, "content", lambda file, near: "what is in it")
    monkeypatch.setattr(suite.export, "problems", lambda *a: wrong)
    run, notes = Run("x", Quiet()), []
    test = suite.ReleaseTest(run, suite.Context(tmp_path, types.SimpleNamespace(note=notes.append), Quiet()), SETTINGS, MadeUp())
    test.ids, test.cameras = {suite.CHANGED: "1"}, {suite.CHANGED: types.SimpleNamespace(spec=camera.CodeSpec("cam1", 1))}
    test.need_recording = lambda: None
    test.span = lambda camera_id, start, end: ([view_steps.utc(start), view_steps.utc(start + 2.5), view_steps.utc(end)], view_steps.utc(start), view_steps.utc(end))
    with run.step("export"):
        test.export_is_right(1.8e9, "export")
    assert f"at most {suite.EXPORT_S - 2.5:.1f} s without a picture" in notes[0] and notes[1] == "in the file: what is in it"
    assert run.results[0].status == ("failed" if wrong else "passed")


START = "Revere starts and says it is 1.0.0"
SETTINGS_KEPT = "the settings are as before"
FILES = "every program file is the installer's"


@pytest.mark.parametrize("fault,noticed", [
    (lambda c: c.after.update(says="0.0.58"), {START, "quitting and starting again keeps everything"}),
    (lambda c: c.after.update(files=c.files), {"Vision was updated too", FILES, "an update that changed nothing would be noticed"}),
    (lambda c: c.after.update(files={"revere": "2", "vision": "1"}), {"Vision was updated too", FILES}),
    (lambda c: c.after.update(files={"revere": "2", "vision": "2", "old.so": "1"}), {FILES}),
    (lambda c: c.after.update(files={"revere": "2"}), {"Vision was updated too", FILES}),
    (lambda c: c.after.update(entry="/x/revere-v0.0.58-linux-app.AppImage --start_minimized"), {suite.LOGIN_NEW}),
    (lambda c: setattr(c, "log", "stopped in the middle"), {"Revere had quit by itself"}),
    (lambda c: setattr(c, "reveres", 2), {START}),
    (lambda c: c.after.update(hours=24), {SETTINGS_KEPT}),
    (lambda c: c.after.update(days=30.0), {SETTINGS_KEPT}),
    (lambda c: c.after.update(password=""), {SETTINGS_KEPT}),
    (lambda c: c.after.update(open=["port 8443"]), {SETTINGS_KEPT}),
    (lambda c: setattr(c, "post_json", lambda path, body: {"error": "no"}), {"settings are changed", SETTINGS_KEPT}),
    (lambda c: setattr(c, "post_json", lambda path, body: {"token": "t"}), {"settings are changed", SETTINGS_KEPT}),
    (lambda c: (setattr(c, "days", None), c.after.update(days=0.05)), {"settings are changed", SETTINGS_KEPT}),
    (lambda c: setattr(c, "took", 31.0), {"quitting and starting again keeps everything"}),
    (lambda c: setattr(c, "cameras", lambda: [c.camera("cam1")]), {"quitting and starting again keeps everything"}),
], ids=["the old version still runs", "nothing changed", "the old Vision", "a file left over", "no Vision", "login starts the old file", "ended by force", "two Reveres",
        "a setting is the default again", "other days kept", "the web password is gone", "open to other computers", "settings can't be changed",
        "a change that isn't one", "settings that can't be read before the update",
        "slow to quit", "a camera is gone"])
def test_an_update_gone_wrong_is_noticed(monkeypatch, fault, noticed):
    computer = MadeUp()
    fault(computer)
    assert set(_update(monkeypatch, computer)) == noticed


def test_the_size_for_recordings_is_the_same_at_any_rate(monkeypatch):
    now, answers = [0.0], []
    monkeypatch.setattr(suite.time, "monotonic", lambda: now[0])
    monkeypatch.setattr(suite.time, "sleep", lambda s: now.__setitem__(0, now[0] + s))
    computer, run = MadeUp(), Run("update", Quiet())
    test = suite.ReleaseTest(run, suite.Context(pathlib.Path("/nowhere"), Quiet(), Quiet()), SETTINGS, computer)
    test.api, test.cameras, test.ids = computer, {"cam1": None}, {"cam1": "1"}
    computer.get_json = lambda path, **query: answers.pop(0) if len(answers) > 1 else answers[0]

    def at(size, rate): return {"retention_days": size / rate / 86400 if rate else 0.0, "byte_rate": rate}
    # As on GitHub: the days differ by a few percent with the rate, and right after the start there is no rate yet.
    answers[:] = [at(2_000_000_000, 540_000)]
    assert test.size_kept("cam1") == 2000
    answers[:] = [at(2_000_000_000, 0), at(2_000_000_000, 0), at(2_000_000_000, 512_345)]
    assert test.size_kept("cam1") == 2000 and now[0] == 2.0
    answers[:] = [at(1_000_000_000, 512_345)]
    assert test.size_kept("cam1") == 1000
    answers[:] = [at(2_000_000_000, 0)]
    with run.step("no rate"):
        test.size_kept("cam1")
    assert run.results[-1].status == "failed" and "doesn't say how fast cam1 records" in run.results[-1].detail


def test_an_update_of_a_revere_that_didnt_run_is_no_result(monkeypatch):
    computer = MadeUp()
    computer.reveres = 0
    assert {"the new version is installed as the help page says", "Revere had quit by itself", START, FILES} <= set(_update(monkeypatch, computer))


# --- the cameras

def test_the_cameras_serve_rtsp_only_and_only_with_a_password():
    config = camera.relay_config("admin", "secret")
    assert "rtspAddress: :18554" in config
    for off in ("rtmp", "hls", "webrtc", "srt", "api"):
        assert f"\n{off}: no\n" in config
    users = config[config.index("authInternalUsers"):]
    assert re.search(r'user: any\n\s+ips: \["127.0.0.1"\]\n\s+permissions:\n\s+- action: publish\n\s+- user: admin', users)


@pytest.mark.parametrize("codec", ["h264", "h265"])
def test_a_full_picture_comes_every_four_seconds_and_not_in_between(codec):
    spec = camera.CodeSpec("cam1", 1, video=codec, sub_video="h264")
    main, sub = spec.streams
    command = " ".join(camera.ffmpeg_command("ffmpeg", main, spec.keyframe_s, "rtsp://127.0.0.1:18554/cam1/main"))
    assert "1280x720" in command and "-use_wallclock_as_timestamps 1" in command and "-fps_mode passthrough" in command
    assert ("-g 60 -keyint_min 60 -sc_threshold 0" if codec == "h264" else "keyint=60:min-keyint=60:scenecut=0") in command
    assert (sub["token"], sub["encoding"], sub["path"]) == ("sub", "H264", "/cam1/sub")


def test_the_smaller_stream_is_well_within_what_revere_takes(tmp_path):
    spec, relay = camera.CodeSpec("cam1", 1, video="h265", sub_video="h264"), camera.Relay(pathlib.Path("m"), tmp_path, "admin", "x")
    main, sub = (" ".join(camera._Stream(spec, stream, "ffmpeg", relay, tmp_path / "log").command) for stream in spec.streams)
    assert "keyint=60:" in main and "-g 30 " in sub and "640x360" in sub


# Goes on when it's told to stop, as ffmpeg does, until its input has ended.
WAITS = """import signal, sys
signal.signal(signal.SIGTERM, lambda *a: None)
print("up", flush=True)
sys.stdin.buffer.read()
"""


def test_an_encoder_that_waits_for_pictures_still_ends(tmp_path):
    spec, relay = camera.CodeSpec("cam1", 1), camera.Relay(pathlib.Path("m"), tmp_path, "admin", "x")
    stream = camera._Stream(spec, spec.streams[0], "ffmpeg", relay, tmp_path / "log")
    stream.command = [sys.executable, "-c", WAITS]
    stream.start()
    until = time.monotonic() + 10.0
    while "up" not in (tmp_path / "log").read_text() and time.monotonic() < until:
        time.sleep(0.05)
    started = time.monotonic()
    stream.stop()
    assert stream.proc.returncode != -signal.SIGKILL and time.monotonic() - started < 5.0


# --- the camera's ONVIF side, run by root on a Mac. Never with the real one here: a Revere on this network would find it.

CONFIG = OnvifConfig(name="cam1", serial="CODE0001", manufacturer="Harness", model="CodeCam", username="admin", password="x", onvif_port=18081, rtsp_port=18554,
                     profiles=camera.CodeSpec("cam1", 1).streams)


def test_roots_side_says_what_it_hears_and_ends_with_its_input(monkeypatch):
    said = []

    class Responder:
        def __init__(self, config, log):
            self.log = log
            said.append(config)
        def start(self): said.append("start")
        def stop(self): said.append("stop")

    def search():
        said[-1:] = ["start", "search"]
        made[0].requests_seen.append("Probe")
        return ["10.0.0.4: no route"]

    made = []
    monkeypatch.setattr(onvif_process, "OnvifResponder", lambda config, log: made.append(Responder(config, log)) or made[0])
    monkeypatch.setattr(onvif_process, "search", search)
    out = io.StringIO()
    onvif_process.main(io.StringIO(json.dumps(dataclasses.asdict(CONFIG)) + "\nsearch\n"), out)
    assert said == [CONFIG, "start", "search", "stop"]
    assert out.getvalue().splitlines() == ["ready", "seen: Probe", "the test's own search failed: 10.0.0.4: no route"]


ANSWERS = """import json, sys
assert json.loads(sys.stdin.readline())["name"] == "cam1"
print("ready", flush=True)
for _ in sys.stdin:
    print("onvif Probe from 10.0.0.4", flush=True)
    print("seen: Probe", flush=True)
"""


def test_the_test_hears_what_roots_side_says(monkeypatch, tmp_path):
    log = []
    responder = onvif_process.RootResponder(CONFIG, log.append, command=(sys.executable, "-c", ANSWERS))
    assert onvif_process.RootResponder(CONFIG, log.append).command[:2] == ["sudo", "-n"]
    monkeypatch.setattr(camera, "RootResponder", type(responder))
    responder.start()
    seen = camera.CodeCamera.__new__(camera.CodeCamera)
    seen._onvif = responder
    assert seen.hears_a_search() and responder.requests_seen == ["Probe"] and log == ["onvif Probe from 10.0.0.4"]
    proc = responder._proc
    responder.stop()
    assert proc.returncode == 0


def test_root_starts_nothing_on_a_computer_at_home(monkeypatch):
    monkeypatch.delenv("GITHUB_ACTIONS", raising=False)
    monkeypatch.setattr(onvif_process.subprocess, "Popen", lambda *a, **k: pytest.fail("it was started"))
    responder = onvif_process.RootResponder(CONFIG, lambda message: None)
    with pytest.raises(NotHere):
        responder.start()
    responder.stop()


def test_roots_side_is_found_wherever_the_test_was_started(monkeypatch, tmp_path):
    monkeypatch.chdir(tmp_path)
    log = []
    responder = onvif_process.RootResponder(CONFIG, log.append, command=(sys.executable, "-c", "import os\nprint(os.getcwd())\n" + ANSWERS))
    responder.start()
    responder.stop()
    folder = pathlib.Path(log[0])
    assert folder != tmp_path and folder.joinpath(*responder.command[-1].split(".")).with_suffix(".py").samefile(onvif_process.__file__)


def test_roots_side_that_ended_by_itself_can_still_be_stopped():
    responder = onvif_process.RootResponder(CONFIG, lambda message: None, command=(sys.executable, "-c", "print('ready')"))
    with contextlib.suppress(BrokenPipeError):
        responder.start()
    responder._proc.wait(timeout=10)
    with contextlib.suppress(BrokenPipeError):
        responder.search()
    responder.stop()
    assert responder._proc is None


def test_the_streams_end_also_when_roots_side_doesnt(tmp_path):
    ended = []

    class Part:
        def __init__(self, name): self.name = name
        def stop(self):
            ended.append(self.name)
            if self.name == "root":
                raise subprocess.TimeoutExpired("sudo", 10)

    cam = camera.CodeCamera.__new__(camera.CodeCamera)
    cam._onvif, cam._streams, cam._log = Part("root"), [Part("main"), Part("sub")], open(tmp_path / "log", "w")
    with pytest.raises(subprocess.TimeoutExpired):
        cam.stop()
    assert ended == ["root", "main", "sub"] and cam._log.closed


def test_a_picture_for_a_closed_encoder_ends_the_feeding_quietly(tmp_path):
    stream = camera._Stream.__new__(camera._Stream)
    stream.stopped, stream.stalled, stream.fps = threading.Event(), threading.Event(), 15
    stream.source = types.SimpleNamespace(next=lambda: b"picture")
    stream.proc = types.SimpleNamespace(stdin=open(tmp_path / "in", "wb", buffering=0))
    stream.proc.stdin.close()
    stream._feed()


def test_roots_side_that_never_starts_is_an_error():
    responder = onvif_process.RootResponder(CONFIG, lambda message: None, command=(sys.executable, "-c", "import sys; sys.stdin.read()"))
    with pytest.raises(RuntimeError, match="cam1's ONVIF side doesn't start"):
        responder.start(timeout=0.5)
    responder.stop()


@pytest.mark.parametrize("asks", [False, True])
def test_only_where_the_system_asks_does_root_answer(monkeypatch, tmp_path, asks):
    monkeypatch.setattr(camera, "RootResponder", lambda config, log: "root")
    monkeypatch.setattr(camera, "OnvifResponder", lambda config, log: "this test")
    relay = camera.Relay(pathlib.Path("m"), tmp_path, "admin", "x")
    assert camera.CodeCamera(camera.CodeSpec("cam1", 1), relay, "ffmpeg", tmp_path, by_root=asks)._onvif == ("root" if asks else "this test")


# --- program files

def test_program_files_are_compared_both_ways(tmp_path):
    old, new = {"revere.exe": "1", "gone.dll": "2", "same.dll": "3"}, {"revere.exe": "9", "same.dll": "3", "added.dll": "4"}
    assert recorder.differences(new, new) == []
    assert recorder.differences(new, old) == ["missing: added.dll", "left over: gone.dll", "another version: revere.exe"]
    (tmp_path / "a").mkdir()
    (tmp_path / "a" / "b").write_bytes(b"x")
    assert list(recorder.files_in(tmp_path)) == ["a/b"]
    assert recorder.files_in(tmp_path / "nothing") == {}


class Recorder:
    """The local interface, as far as adding cameras goes. It finds only what is in `finds`."""
    def __init__(self, finds: set[str]) -> None:
        self.finds, self.asked = finds, []

    def add_camera(self, name, username, password, find_s, retention_days, motion):
        self.asked.append(("find", name, find_s))
        if name not in self.finds:
            raise RuntimeError(f"Timeout waiting for camera '{name}'")
        return {"camera_id": f"id of {name}"}

    def add_camera_by_address(self, name, rtsp_url, username, password, retention_days, motion):
        self.asked.append(("address", name, rtsp_url))
        return {"camera_id": f"id of {name}"}


def _probe(monkeypatch, tmp_path, finds: set[str]) -> tuple[Recorder, list[str], list[str], list[str]]:
    """Runs the short trial. Returns the recorder, the steps that didn't pass, the cameras View was opened for, and the notes."""
    opened, notes = [], []

    class Notes(Quiet):
        def note(self, text): notes.append(text)

    class Desk(Quiet):
        def picture(self): return Quiet()

    class Shows(Quiet):
        proc = Quiet()
        def wait_for_code(self, timeout): return 1.0
        def log(self): return ""

    class Camera:
        def __init__(self, spec, relay, ffmpeg, work_dir, by_root):
            self.spec, self.address = spec, f"rtsp://127.0.0.1:18554/{spec.name}/main"
        def start(self): ...
        def hears_a_search(self): return False

    class Test(suite.ReleaseTest):
        def see_desktop(self): self.desk = Desk()
        def install(self, package): ...
        def is_version(self, found, wanted): ...
        def answer(self, when): ...
        def make_view(self, camera_id):
            opened.append(camera_id)
            return Shows()
        def expect_live(self, stream): self.need_recording()

    api = Recorder(finds)
    computer = MadeUp()
    computer.api = lambda: api
    computer.log = "a pairing code: 123456\nonvif: cameras answer multicast discovery again\nWS-Discovery on 10.0.0.4 failed: no route\n"
    monkeypatch.setattr(suite, "CodeCamera", Camera)
    monkeypatch.setattr(suite, "Relay", lambda *a: Quiet())
    monkeypatch.setattr(view_steps, "smaller_stream_ready", lambda run, test: [run_step(run, test, name) for name in suite.BEGIN[-2:]])
    run = Run("probe", Quiet())
    suite.probe(Test(run, suite.Context(tmp_path, Notes(), Quiet()), SETTINGS, computer))
    assert {r.name for r in run.results} == set(suite.expected(suite.PARTS["probe"], computer, SETTINGS))
    return api, [r.name for r in run.results if r.status != "passed"], opened, notes


def run_step(run, test, name):
    with run.step(name):
        test.need_recording()


def test_one_camera_is_found_and_the_other_gets_its_address(monkeypatch, tmp_path):
    api, failed, opened, notes = _probe(monkeypatch, tmp_path, {"cam1"})
    assert failed == [] and opened == ["id of cam1"] and not [n for n in notes if "search" in n]
    assert api.asked == [("find", "cam1", suite.FIND_S), ("address", "cam2", "rtsp://127.0.0.1:18554/cam2/main")]
    assert suite.FIND_S > 60, "Revere looks only every 60 seconds"


def test_a_camera_that_isnt_found_is_a_failure_but_view_is_tried_with_the_other(monkeypatch, tmp_path):
    api, failed, opened, notes = _probe(monkeypatch, tmp_path, set())
    assert failed == ["Revere records cam1", *suite.BEGIN[-2:]] and opened == ["id of cam2"]
    assert notes[1:] == ["a search by the test itself reaches cam1: no", "Revere's log: onvif: cameras answer multicast discovery again",
                     "Revere's log: WS-Discovery on 10.0.0.4 failed: no route"]


def test_only_lines_about_the_search_are_printed():
    lines = [f"onvif: {i}" for i in range(20)]
    assert suite.about_the_search("\n".join(["code 1234", "added urn:onvif:device", *lines[-5:], "token abc"])) == lines[-5:]
    assert suite.about_the_search("\n".join(lines)) == lines[-12:]


def test_a_camera_without_onvif_opens_no_port_and_keeps_no_log(tmp_path):
    relay = camera.Relay(pathlib.Path("m"), tmp_path, "u", "p")
    silent = camera.CodeCamera(camera.CodeSpec("cam2", 2, onvif=False), relay, "ffmpeg", tmp_path)
    assert silent.address == "rtsp://127.0.0.1:18554/cam2/main" and silent._onvif is None
    silent.stop()
    assert list(tmp_path.glob("*onvif*")) == []


# --- windows over View

def test_every_picture_of_view_is_looked_at_for_windows_over_it(monkeypatch, tmp_path):
    from types import SimpleNamespace

    from revere_harness import view_window
    monkeypatch.setattr(view_window.time, "sleep", lambda s: None)
    monkeypatch.setattr(view_window.view_checks, "shot", lambda picture, video, sizes: picture)
    looked, saved, notes = [], [], []

    def desk():
        made = view_window.Desk.__new__(type("Made", (view_window.Desk,), {
            "picture": lambda self: SimpleNamespace(save=saved.append, number=len(looked)), "move": lambda self, x, y: None, "button": None, "key": None}))
        made.width, made.height = 1024, 768
        return made

    class Looks(MadeUp):
        looks_over_view = True

        def view(self, desk, camera_id, log_path): return view_window.ViewWindow(desk, tmp_path, tmp_path, camera_id, log_path)

        def uncover(self, desk, view, wait=0.0):
            looked.append(wait)
            return self.now.get(len(looked), ([], ""))

    def test(**now):
        looked.clear(), saved.clear(), notes.clear()
        computer = Looks()
        computer.now = {int(k[1:]): v for k, v in now.items()}
        run = Run("probe", Quiet())
        one = suite.ReleaseTest(run, suite.Context(tmp_path, SimpleNamespace(note=notes.append, step_started=lambda *a: None, step_finished=lambda *a: None), Quiet()), SETTINGS, computer)
        one.desk = desk()
        one.view = one.make_view("1")
        with run.step("looking"):
            shots, _ = one.view.look({}, count=3, within=0.0)
            assert len(shots) == 3
        return run.results[0]

    # Before and after each of the three.
    assert test().status == "passed" and len(looked) == 6 and notes == saved == []
    # One of the computer's own came during the second picture: said, and that picture is taken again.
    assert test(n4=(["closed it"], "")).status == "passed" and len(looked) == 7 and notes == ["closed it"]
    wrong = test(n5=(["closed one"], "WerFault.exe (vision.exe)"))
    assert wrong.status == "failed" and "there is: WerFault.exe (vision.exe)" in wrong.detail and len(looked) == 5
    assert notes == ["closed one"] and [p.name for p in saved] == ["covered.png"]
    # On the other systems, nothing changes.
    plain = suite.ReleaseTest(Run("probe", Quiet()), suite.Context(tmp_path, Quiet(), Quiet()), SETTINGS, type("Plain", (Looks,), {"looks_over_view": False})())
    plain.desk = desk()
    assert plain.make_view("1").uncover is None


# --- what a failure of recorded video leaves for whoever looks for its reason

SHOWN = [
    "Playback URL: rtsp://127.0.0.1:8554/cam1_2026-12-30T06:34:14.747_2026-12-30T06:34:56.747", "playback[cam1]: advancing to 2026-12-30 - 2026-12-30 (streak 1)",
    "Starting camera stream: cam1 (59300d55-20da-32a2-464b-a71e5758890b) over RTSP/TCP", "The network changed: ending 2 camera sessions to connect again",
    "teardown 59300d55: storage", "vision_pair[overlay_0] pts_d=33", "vision: overlay_0 is playing", "slow nanots write: 900 ms (media_type=0, ts=1, 5 bytes queued behind it)",
    "0:00:00.565008300       8948       6680 ERROR                default gstrtspconnection.c:1299: failed to connect", "[CUDA @ 0x563a30cbbdc0] Cannot load libcuda.so.1",
    "/home/runner/work/revere/revere/libs/r_vss/source/r_stream_keeper.cpp:2620 Unknown encoding: ", r"D:\a\revere\libs\r_vss\source\r_stream_keeper.cpp:2620 [#1] ??? @ 0x7f"]
NOT_SHOWN = [
    "Revere Cloud Auth: User code: ABCD-1234 (valid 900s)", "the code is QRST", "WXYZ-9876", "wrong password for x", "a camera's login was kept", "Pairing again", "[CLOUD] hello",
    "Anything new that nobody has thought of", "r_ws: TLS certificate fingerprint (SHA-256) 11:22",
    # on the list, but with something private in it
    "onvif: the token is hunter2", "Dead stream detected ABCD-1234", "Starting camera stream: Revere Cloud", "/x/libs/r_vss/source/r_stream_keeper.cpp:2620 the password is hunter2",
    "/x/libs/r_vss/source/r_web_password.cpp:20 something"]


@pytest.mark.parametrize("before,after", [("", None), ("2026-12-30T07:00:01.250000-03:30 host revere[41]: ", "2026-12-30T07:00:01.250000-03:30 "), ("2026-12-30 07:00:01.250 ", "2026-12-30 07:00:01.250 ")])
def test_a_report_only_has_the_lines_on_the_list(before, after):
    kept = suite.for_everybody("\n".join(before + line for line in (*SHOWN, *NOT_SHOWN))).splitlines()
    assert kept[0].startswith(f"({len(NOT_SHOWN)} lines not shown")
    assert kept[1:] == [(after or "") + line for line in SHOWN] + ([after + "(not shown)"] * len(NOT_SHOWN) if after else [])


def test_a_shown_line_has_no_password_and_isnt_endless():
    kept = suite.for_everybody("GStreamer error: rtsp://admin:harness-pw@127.0.0.1/main " + "x" * 5000)
    assert "harness-pw" not in kept and "rtsp://***:***@127.0.0.1/main" in kept and len(kept) < 600


def test_the_logs_are_kept_and_one_that_isnt_there_doesnt_stop_the_other(tmp_path):
    notes = []
    (tmp_path / "view.log").write_text("[CUDA @ 0x5] none\nUser code: ABCD")
    test = types.SimpleNamespace(ctx=types.SimpleNamespace(out_dir=tmp_path, reporter=types.SimpleNamespace(note=notes.append)),
                                 computer=types.SimpleNamespace(program_log=lambda program: {"revere": "Shutdown complete\nUser code: ABCD"}[program]))
    suite.ReleaseTest.keep_logs(test)
    assert (tmp_path / "revere-full.log").read_text().splitlines()[1:] == ["Shutdown complete"]
    assert (tmp_path / "view.log").read_text().splitlines()[1:] == ["[CUDA @ 0x5] none"]
    assert not (tmp_path / "vision-full.log").exists() and notes == ["vision-full.log couldn't be kept: KeyError"]


def test_both_programs_logs_are_read_the_oldest_first(tmp_path):
    (tmp_path / "logs").mkdir()
    for i, (name, text) in enumerate((("vision_log_b", "first"), ("vision_log_a", "second"), ("revere_log_a", "other"))):
        (tmp_path / "logs" / name).write_text(text)
        os.utime(tmp_path / "logs" / name, (1000 + i, 1000 + i))
    computer = types.SimpleNamespace(data=tmp_path)
    assert Computer.program_log(computer, "vision") == "first\nsecond" and Computer.program_log(computer, "revere") == "other"
    with pytest.raises(FileNotFoundError):
        Computer.program_log(types.SimpleNamespace(data=tmp_path / "none"), "vision")


@pytest.mark.parametrize("second", [True, False])
def test_the_wait_is_seen_although_the_first_answer_comes_before_it(monkeypatch, second):
    asked = []
    with socket.create_server(("127.0.0.1", 0)) as server:
        monkeypatch.setattr(suite, "RTSP_PORT", server.getsockname()[1])

        def serve() -> None:
            connection, _ = server.accept()
            with connection:
                while "".join(asked).count("\r\n\r\n") < 2:
                    asked.append(connection.recv(500).decode())
                connection.sendall(b"RTSP/1.0 200 OK\r\nCSeq: 1\r\n\r\n")
                time.sleep(0.3)
                if second:
                    connection.sendall(b"RTSP/1.0 200 OK\r\nCSeq: 2\r\n\r\n")

        thread = threading.Thread(target=serve)
        thread.start()
        try:
            if second:
                assert 0.25 <= suite.playback_wait("cam1", 1.8e9, 1.8e9 + 60) < 2.0
            else:
                with pytest.raises(RuntimeError, match="no second answer"):
                    suite.playback_wait("cam1", 1.8e9, 1.8e9 + 60)
        finally:
            thread.join()
    t = r"\d{4}-\d\d-\d\dT\d\d:\d\d:\d\d\.000"
    host = r"OPTIONS rtsp://127\.0\.0\.1:\d+"
    assert re.fullmatch(rf"{host}/cam1_{t}_{t} RTSP/1\.0\r\nCSeq: 1\r\n\r\n{host}/x RTSP/1\.0\r\nCSeq: 2\r\n\r\n", "".join(asked))


@pytest.mark.parametrize("moves_after", [None, 7.0])
def test_a_picture_that_stood_still_is_watched_further_and_still_fails(monkeypatch, tmp_path, moves_after):
    (tmp_path / "view").mkdir()
    clock, notes, saved = [1000.0], [], []
    fake = types.SimpleNamespace(time=lambda: clock[0], sleep=lambda s: clock.__setitem__(0, clock[0] + s), strftime=time.strftime, gmtime=time.gmtime)
    monkeypatch.setattr(suite, "time", fake)
    monkeypatch.setattr(suite.view_checks, "shot", lambda *_: types.SimpleNamespace(
        reading=1, shows=500.0 + max(0.0, clock[0] - 1000.0 - moves_after if moves_after else 0.0)))
    test = object.__new__(suite.ReleaseTest)
    test.ctx = types.SimpleNamespace(out_dir=tmp_path, reporter=types.SimpleNamespace(note=notes.append))
    test.desk = types.SimpleNamespace(picture=lambda: types.SimpleNamespace(save=saved.append))
    test.view = types.SimpleNamespace(layout=types.SimpleNamespace(video=None))
    test.periods, test.shown, test.timing = ["before"], "cam1", False

    def stands_still(period: str) -> None:
        assert test.timing
        test.played, test.answers, test.asking = suite.Moment(500.0, 1000.0, 1.0, 1.0), ["0.3 s: 1.00"], threading.Thread(target=lambda: None)
        test.asking.start()
        clock[0] += 6.0
        raise RuntimeError("still")

    test.expect_recorded = stands_still
    test.what_revere_has = lambda: None
    with pytest.raises(RuntimeError, match="still"):
        test.old_video_plays()
    assert not test.timing and len(saved) == 1
    assert notes[0].startswith("the picture still doesn't move 30 s after Play" if moves_after is None else "the picture moves 8 s after Play")
    assert "pressed at 1970-01-01T00:16:40.000+00:00;" in notes[1] and notes[1].endswith("by the time after Play: 0.3 s: 1.00")


def test_the_answers_are_timed_only_after_play_and_only_where_old_video_is_played(monkeypatch):
    monkeypatch.setattr(suite, "ASKED_S", 1.0)
    asked = []
    monkeypatch.setattr(suite, "playback_wait", lambda camera, start, end: asked.append((camera, start, end)) or 0.5)
    monkeypatch.setattr(view_steps.ViewTest, "play_from", lambda self, moment: suite.Moment(moment, time.time(), 1.0, 1.0))
    test = object.__new__(suite.ReleaseTest)
    test.shown, test.timing, test.played, test.answers, test.asking = "cam1", False, None, [], None
    test.play_from(500.0)
    assert test.asking is None and test.played is None
    test.timing = True
    pressed = test.play_from(500.0).pressed_at
    assert not asked        # View's own request comes first
    test.asking.join(5.0)
    assert asked and set(asked) == {("cam1", 500.0, pressed)} and all(re.fullmatch(r"[01]\.\d s: 0\.50", a) for a in test.answers)


def test_a_failure_says_what_revere_has_of_the_old_video(monkeypatch, tmp_path):
    from test_recorded import _tree
    notes, asked = [], []
    t = datetime(2026, 12, 30, 12, 0, tzinfo=timezone.utc)
    frames = [{"ts": 1, "stream_id": "0"}, {"ts": 2, "stream_id": "0"}, {"ts": 2, "stream_id": "1"}]
    answers = [(200, bytes(8) + _tree({"frames": frames, "video_codec_name": "", "has_audio": "true", "audio_codec_name": "PCMU", "video_codec_parameters": "abcd"})), (404, b"no")]

    class Api:
        def contents(self, camera_id, start, end): return [(t, t + timedelta(seconds=40)), (t + timedelta(seconds=42), t + timedelta(seconds=60))]

        def request(self, method, path, query, timeout):
            asked.append((path, query["start_time"], query["end_time"]))
            return answers.pop(0)

    test = object.__new__(suite.ReleaseTest)
    test.ctx = types.SimpleNamespace(out_dir=tmp_path, reporter=types.SimpleNamespace(note=notes.append))
    test.api, test.ids, test.shown = Api(), {"cam1": "1"}, "cam1"
    test.need_recording = lambda: test.api
    test.played = suite.Moment(t.timestamp() + 10, t.timestamp() + 60, 1.0, 1.0)
    monkeypatch.setattr(suite.recorded, "still", lambda *_: types.SimpleNamespace(reading=1, shows=t.timestamp() + 9.5))
    test.what_revere_has()
    assert "Revere has 2 stretches" in notes[0] and "2 pictures, 1 pieces of sound" in notes[1] and "'video_codec_name': ''" in notes[1] and "4 bytes" in notes[1]
    assert notes[2].endswith("answer 404") and notes[3].endswith("shows -0.5 s")
    assert asked[0] == ("/video", "2026-12-30T12:00:00.000Z", "2026-12-30T12:00:05.000Z")
    test.api = None
    test.what_revere_has()
    assert notes[4].startswith("what Revere has isn't known")
    assert suite.NO_FIRST_KEY_FRAME not in notes


def test_the_report_names_the_known_fault_only_where_a_stretch_has_no_pictures_and_no_codec(monkeypatch, tmp_path):
    from test_recorded import _tree
    t = datetime(2026, 12, 30, 12, 0, tzinfo=timezone.utc)
    sound = [{"ts": 2, "stream_id": "1"}]
    for frames, codec, known in (([], "", True), (sound, "", True), ([], "H265", False), ([{"ts": 1, "stream_id": "0"}], "", False)):
        notes = []
        answer = 200, bytes(8) + _tree({"frames": frames, "video_codec_name": codec, "has_audio": "false", "audio_codec_name": "", "video_codec_parameters": ""})
        test = object.__new__(suite.ReleaseTest)
        test.ctx = types.SimpleNamespace(out_dir=tmp_path, reporter=types.SimpleNamespace(note=notes.append))
        test.api = types.SimpleNamespace(contents=lambda *_: [(t, t + timedelta(seconds=40))], request=lambda *_, **__: answer)
        test.ids, test.shown, test.need_recording = {"cam1": "1"}, "cam1", lambda: test.api
        test.played = suite.Moment(t.timestamp() + 10, t.timestamp() + 60, 1.0, 1.0)
        monkeypatch.setattr(suite.recorded, "still", lambda *_: types.SimpleNamespace(reading=None))
        test.what_revere_has()
        assert notes.count(suite.NO_FIRST_KEY_FRAME) == known, (frames, codec, notes)
