"""The release test's steps, checked without installing anything: the fixed lists, and that an update gone wrong is noticed."""
from __future__ import annotations

import inspect
import pathlib
import re
from datetime import datetime, timezone

import pytest

from revere_harness import view_steps
from revere_harness.release import NotHere, camera, linux, mac, recorder, suite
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
    def get_json(self, path, **query): return {"retention_days": self.days}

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


# --- program files

def test_program_files_are_compared_both_ways(tmp_path):
    old, new = {"revere.exe": "1", "gone.dll": "2", "same.dll": "3"}, {"revere.exe": "9", "same.dll": "3", "added.dll": "4"}
    assert recorder.differences(new, new) == []
    assert recorder.differences(new, old) == ["missing: added.dll", "left over: gone.dll", "another version: revere.exe"]
    (tmp_path / "a").mkdir()
    (tmp_path / "a" / "b").write_bytes(b"x")
    assert list(recorder.files_in(tmp_path)) == ["a/b"]
    assert recorder.files_in(tmp_path / "nothing") == {}
