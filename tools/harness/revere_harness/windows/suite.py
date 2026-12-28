"""The release test in Windows, in parts that each run on a fresh machine: python -m revere_harness.windows.suite --part view ...

Every part has a fixed list of steps (STEPS). One without a result at the end is a failure, not a gap in the report.
"""
from __future__ import annotations

import argparse
import dataclasses
import os
import pathlib
import platform
import shutil
import sys
import time

from revere_harness import recorded, view_steps
from revere_harness.report import write_reports
from revere_harness.reporter import Reporter
from revere_harness.sampler import Sampler
from revere_harness.steps import Run, StepResult
from revere_harness.view_steps import CHANGED, UNTOUCHED, ViewTest
from revere_harness.view_window import ViewWindow
from revere_harness.windows import guard, revere
from revere_harness.windows.account import StandardAccount
from revere_harness.windows.camera import CodeCamera, CodeSpec, Relay
from revere_harness.windows.disk import VirtualDisk
from revere_harness.windows.session import SecondSession, is_server

BACK_AFTER_UPDATE_S = 90.0      # from Revere's start until every camera has new video
QUIT_S = 30.0
NOT_TESTED = (
    "a real camera and a real graphics card",
    "Windows' permission question and the Smart Screen warning",
    "a restart, pulling the plug, and signing out and in on Windows 11 (on Windows Server the part \"signin\" does it)",
    "Revere's own windows: this test sets everything through the local interface, and only View is operated with the mouse",
    "Revere Cloud",
    "more than two cameras",
)

_RECORDS = ["the desktop can be seen", "{first} installs", "Revere starts and says it is {first}", "camera cam1 starts", "camera cam2 starts",
            "Revere records cam1", "Revere records cam2"]
_BEGIN = [*_RECORDS, "the smaller stream is ready", "the recording goes on after that"]
_PROBE = ["View opens and shows a picture"]
STEPS: dict[str, list[str]] = {
    "probe": [*_BEGIN, *_PROBE, "the picture in View is right"],
    # The View steps name themselves (view_steps.py); view_step_names() adds them.
    "view": [*_BEGIN],
    "update": [*_RECORDS, "video is recorded before the update", *_PROBE, "the new version installs while Revere records and View is open",
               "Revere had quit by itself", "Revere starts and says it is {new}", "every camera records again", "video from before the update plays",
               "new video plays", "View closes", "Vision was updated too", "quitting and starting again keeps everything",
               "every program file is the installer's", "an update that changed nothing would be noticed"],
    "settings": [*_BEGIN, "video is recorded before the changes", *_PROBE, "motion detection is switched on", "video from before still plays, motion detection on",
                 "motion detection is switched off", "video from before still plays, motion detection off", "motion marks from before are still there",
                 "the recordings move to a second drive", "new video is written on the second drive", "the old files are gone",
                 "video from before still plays, moved", "a restart of Revere keeps the second drive", "View closes",
                 "a full recording drops its oldest video and keeps the newest"],
    "account": ["the desktop can be seen", "{first} installs", "a standard account is made", "Revere starts in the standard account",
                "the new version installs from the administrator's account", "Revere had quit by itself", "no old Revere is left running",
                "Revere starts again in the standard account and says it is {new}", "every program file is the installer's"],
    "signin": ["the desktop can be seen", "{first} installs", "a standard account may sign in", "camera cam1 starts", "camera cam2 starts",
               "Revere is set to start at login", "Revere starts by itself when the account signs in", "Revere records cam1", "Revere records cam2",
               "video is recorded before signing out", "the account signs out", "Revere had quit by itself", "Revere starts by itself again",
               "every camera records again", "the last seconds before signing out are in the recording"],
    "uninstall": [*_BEGIN, "a little video is recorded", "Revere is set to start at login", "Revere uninstalls while it runs", "Revere no longer runs",
                  "the program files are gone", "the firewall rules are gone", "the start entry is gone", "the recordings are still there"],
}


@dataclasses.dataclass
class Settings:
    first: pathlib.Path          # the installer the part begins with
    new: pathlib.Path | None     # and the one it updates to
    first_version: str
    new_version: str
    mediamtx: pathlib.Path
    ffmpeg: str


@dataclasses.dataclass
class Context:
    out_dir: pathlib.Path
    reporter: Reporter
    sampler: Sampler


def view_step_names() -> list[str]:
    """The names play_steps gives its steps, by going through it with nothing behind them."""
    names: list[str] = []

    class Nothing:
        def __enter__(self): ...
        def __exit__(self, *_): return True

    class Names:
        def step(self, name: str) -> Nothing:
            names.append(name)
            return Nothing()

    class Test:
        def __init__(self) -> None:
            self.periods: list = []     # the names depend on what has been recorded

        def record(self, name: str, stream: str, seconds: float) -> None:
            self.periods.append(view_steps.Period(name, stream, 0.0))

        cameras = {CHANGED: None, UNTOUCHED: None}

        def __getattr__(self, name: str) -> object:
            raise RuntimeError("only the names are wanted")

    view_steps.play_steps(Names(), Test())
    return names


def expected(part: str, settings: Settings) -> list[str]:
    names = [s.format(first=settings.first_version, new=settings.new_version) for s in STEPS[part]]
    return names + (view_step_names() if part == "view" else [])


def missing(part: str, settings: Settings, results: list[StepResult]) -> list[StepResult]:
    """A failure for every step of the part that has no result, or didn't run."""
    seen = {r.name for r in results}
    return [StepResult(suite=part, name=name, status="failed", seconds=0.0, detail="this step has no result") for name in expected(part, settings) if name not in seen]


class WindowsTest(ViewTest):
    def __init__(self, run: Run, ctx: Context, settings: Settings) -> None:
        super().__init__(run, ctx)
        self.settings = settings
        self.relay: Relay | None = None
        self.disks: list[VirtualDisk] = []

    def make_view(self, camera_id: str) -> ViewWindow:
        return ViewWindow(self.desk, revere.app_dir() / "vision.exe", revere.data_dir(), camera_id, self.ctx.out_dir / "view.log")

    # --- the steps every part begins with

    def see_desktop(self) -> None:
        from revere_harness.desk.windows import WindowsDesk
        self.desk = WindowsDesk()
        picture = self.desk.picture()
        picture.save(self.ctx.out_dir / "view" / "desktop.png")
        self.ctx.reporter.note(f"the desktop is {picture.width}x{picture.height}")

    def install(self, installer: pathlib.Path, name: str) -> None:
        self.ctx.reporter.note(f"installed in {revere.install(installer, self.ctx.out_dir / f'setup-{name}.log'):.0f} s")

    def is_version(self, found: dict, wanted: str) -> None:
        self.ctx.reporter.note(f"Revere {found.get('version')}, commit {found.get('git_revision')}")
        self.run.check(found.get("version") == wanted, f"it says {found.get('version')!r} instead of {wanted!r}")

    def begin(self) -> None:
        self.record_two_cameras()
        view_steps.smaller_stream_ready(self.run, self)

    def record_two_cameras(self, sub_video: str = "h264") -> None:
        run, settings = self.run, self.settings
        with run.step("the desktop can be seen"):
            self.see_desktop()
        with run.step(f"{settings.first_version} installs"):
            self.install(settings.first, settings.first_version)
        with run.step(f"Revere starts and says it is {settings.first_version}"):
            self.is_version(revere.start(), settings.first_version)
            self.api = revere.api()
        self.start_cameras(sub_video)
        self.add_cameras()

    def start_cameras(self, sub_video: str = "h264") -> None:
        for spec in (CodeSpec(CHANGED, 1, video="h265", sub_video=sub_video), CodeSpec(UNTOUCHED, 2)):
            with self.run.step(f"camera {spec.name} starts"):
                if self.relay is None:
                    self.relay = Relay(self.settings.mediamtx, self.ctx.out_dir / "cameras", spec.username, spec.password)
                    self.relay.start()
                camera = CodeCamera(spec, self.relay, self.settings.ffmpeg, self.ctx.out_dir / "cameras")
                self.cameras[spec.name] = camera
                camera.start()

    def add_cameras(self) -> None:
        for name, camera in self.cameras.items():
            with self.run.step(f"Revere records {name}"):
                if self.api is None:
                    self.run.skip("Revere didn't start")
                self.ids[name] = self.api.add_camera(name, camera.spec.username, camera.spec.password, retention_days=view_steps.RETENTION_DAYS, motion=False)["camera_id"]

    # --- what several parts check

    def cameras_are_well(self) -> None:
        problems = [p for p in (camera.problem() for camera in self.cameras.values()) if p]
        self.run.check(not problems, "; ".join(problems))

    def record_again(self, since: float) -> None:
        """Every camera has new video: read back, not taken from the word "recording"."""
        deadline = since + BACK_AFTER_UPDATE_S
        for name in self.cameras:
            while True:
                found = recorded.picture_times(self.api, self.ids[name], view_steps.utc(since), view_steps.utc(time.time()))
                if found:
                    break
                self.run.check(time.time() < deadline, f"{name} has no new video {BACK_AFTER_UPDATE_S:.0f} s after Revere's start")
                time.sleep(2.0)
            self.ctx.reporter.note(f"{name} records again {found[0].timestamp() - since:.0f} s after Revere's start")
        time.sleep(view_steps.LAST_SECONDS + 5.0)
        for name in self.cameras:
            self.last_seconds_are_there(name, "main")
        self.cameras_are_well()

    def old_video_plays(self) -> None:
        for period in self.periods[:3]:
            self.expect_recorded(period)

    def close(self) -> None:
        for stop in ([self.view.close] if self.view else []) + [c.stop for c in self.cameras.values()] + ([self.relay.stop] if self.relay else []) + [d.detach for d in self.disks]:
            try:
                stop()
            except Exception as error:
                self.ctx.reporter.note(f"while cleaning up: {error}")


# --- the parts -------------------------------------------------------------------------------------------------------

def probe(test: WindowsTest) -> None:
    """Can View draw on this machine at all? Whatever the answer, the report has a picture and what View's log says."""
    test.begin()
    with test.run.step("View opens and shows a picture"):
        test.open_view()
    with test.run.step("the picture in View is right"):
        test.expect_live("main")


def view(test: WindowsTest) -> None:
    test.begin()
    view_steps.play_steps(test.run, test)


def update(test: WindowsTest) -> None:
    run, settings = test.run, test.settings
    # Without a smaller stream: releases before 0.0.57 have no choice between the two.
    test.record_two_cameras(sub_video="")
    with run.step("video is recorded before the update"):
        test.record("before the update", "main", view_steps.RECORD_S)
    with run.step("View opens and shows a picture"):
        test.open_view()
    before = revere.program_files()
    with run.step("the new version installs while Revere records and View is open"):
        run.check(bool(revere.running()), "Revere isn't running, so this wouldn't be the case to test")
        test.install(settings.new, settings.new_version)
    with run.step("Revere had quit by itself"):
        run.check("Shutdown complete" in revere.newest_log(), "its log doesn't end with \"Shutdown complete\": it was ended by force")
    started = time.time()
    with run.step(f"Revere starts and says it is {settings.new_version}"):
        # The installer starts it only when a person clicks through its pages.
        test.is_version(revere.start(), settings.new_version)
        test.api = revere.api()
    with run.step("every camera records again"):
        test.need_recording()
        test.record_again(started)
        last = test.periods[-1].end if test.periods else started
        gap = recorded.longest_gap(*test.span(test.ids[UNTOUCHED], last, time.time() - 2.0))
        test.ctx.reporter.note(f"the update left {gap.seconds:.0f} s without video")
    with run.step("video from before the update plays"):
        if test.view is not None and test.view.running:
            test.view.close()
        test.open_view()
        run.check(bool(test.periods), "nothing was recorded before the update")
        test.old_video_plays()
    with run.step("new video plays"):
        test.expect_live("main")
    with run.step("View closes"):
        test.close_view()
    after = revere.program_files()
    with run.step("Vision was updated too"):
        run.check(before.get("vision.exe") != after.get("vision.exe"), "vision.exe is the same file as before")
    with run.step("quitting and starting again keeps everything"):
        seconds = revere.quit()
        run.check(seconds <= QUIT_S, f"it took {seconds:.0f} s to quit")
        started = time.time()
        test.is_version(revere.start(), settings.new_version)
        test.api = revere.api()
        names = {c.get("camera_name") for c in test.api.cameras()}
        run.check(names >= set(test.cameras), f"it knows only {sorted(n for n in names if n)}")
        test.record_again(started)
    files_are_the_installers(test, after)
    with run.step("an update that changed nothing would be noticed"):
        # The check above, on the files from before the update: it has to complain.
        run.check(bool(before) and bool(revere.differences(revere.program_files(), before)), "it says that the old program files are the new ones")


def files_are_the_installers(test: WindowsTest, found: dict[str, str]) -> None:
    """Compare what the update left with a fresh install of the same version, made at the very end."""
    with test.run.step("every program file is the installer's"):
        if revere.running():
            revere.quit()
        revere.uninstall(test.ctx.out_dir / "uninstall-to-compare.log")
        # Whatever the uninstaller leaves (one of the "uninstall" part's checks) must not hide a difference here.
        shutil.rmtree(revere.app_dir(), ignore_errors=True)
        test.run.check(not revere.app_dir().exists(), f"{revere.app_dir()} can't be removed, so this compares nothing")
        test.install(test.settings.new, "to-compare")
        wrong = revere.differences(revere.program_files(), found)
        test.run.check(bool(found) and not wrong, "; ".join(wrong[:12]) or "there were no program files")


def settings(test: WindowsTest) -> None:
    run = test.run
    test.begin()
    with run.step("video is recorded before the changes"):
        test.record("before the changes", "main", view_steps.RECORD_S)
    with run.step("View opens and shows a picture"):
        test.open_view()
    marks: list[dict] = []
    marks_until = 0.0
    for on in (True, False):
        word = "on" if on else "off"
        with run.step(f"motion detection is switched {word}"):
            api, asked = test.need_recording(), time.time()
            answer = api.post_json("/update_camera_properties", {"camera_id": test.ids[CHANGED], "do_motion_detection": on})
            run.check(isinstance(answer, dict) and not answer.get("error"), f"Revere answered {answer}")
            time.sleep(60.0 if on else 25.0)
            gap = recorded.longest_gap(*test.span(test.ids[CHANGED], asked - 10.0, time.time() - 2.0))
            test.ctx.reporter.note(f"switching motion detection {word} left {gap.seconds:.1f} s without video")
            if on:
                marks = api.motion_events(test.ids[CHANGED], view_steps.utc(asked), view_steps.utc(time.time()))
                marks_until = time.time()
            run.check(gap.seconds <= view_steps.MAX_CHANGE_GAP_S, f"{gap.seconds:.1f} s without video; {view_steps.MAX_CHANGE_GAP_S:.0f} s are allowed")
        with run.step(f"video from before still plays, motion detection {word}"):
            run.check(bool(test.periods), "nothing was recorded before")
            test.old_video_plays()
    with run.step("motion marks from before are still there"):
        api = test.need_recording()
        if not marks:
            run.skip("the simulated picture made no motion marks, so there is nothing to compare")
        left = api.motion_events(test.ids[CHANGED], view_steps.utc(test.periods[0].end), view_steps.utc(marks_until))
        run.check(len(left) >= len(marks), f"{len(marks)} marks before, {len(left)} now")

    disk = VirtualDisk(pathlib.Path(os.environ["RUNNER_TEMP"]) / "second.vhdx", "V", 5000)
    old_file = pathlib.Path()
    with run.step("the recordings move to a second drive"):
        api = test.need_recording()
        test.disks.append(disk)
        disk.attach()
        folder = disk.root / "revere"
        folder.mkdir()
        old_file = pathlib.Path(api.get_json("/storage_info", camera_id=test.ids[CHANGED])["record_file_path"])
        run.check(old_file.is_file(), f"Revere names a recording file that isn't there: {old_file}")
        status, body = api.request("POST", "/storage_move", body={"camera_id": test.ids[CHANGED], "new_dir": str(folder)}, token=api.sign_in())
        run.check(status == 200, f"Revere answered {status}: {body[:300]!r}")
        deadline = time.monotonic() + 600.0
        while (state := api.get_json("/storage_op"))["running"] or not (state["done"] or state["error"]):
            run.check(time.monotonic() < deadline, f"not finished after 10 minutes: {state}")
            time.sleep(1.0)
        run.check(state["done"] and not state["error"], f"it ended with {state['status']!r}")
    with run.step("new video is written on the second drive"):
        now = pathlib.Path(test.need_recording().get_json("/storage_info", camera_id=test.ids[CHANGED])["record_file_path"])
        run.check(now.drive.upper() == "V:" and now.is_file(), f"the recording file is {now}")
        time.sleep(view_steps.LAST_SECONDS + 5.0)
        test.last_seconds_are_there(CHANGED, "main")
    with run.step("the old files are gone"):
        run.check(old_file.name != "", "it isn't known where they were")
        run.check(not old_file.exists(), f"{old_file} is still there")
    with run.step("video from before still plays, moved"):
        test.old_video_plays()
    with run.step("a restart of Revere keeps the second drive"):
        test.need_recording()
        revere.quit()
        started = time.time()
        revere.start()
        test.api = revere.api()
        test.record_again(started)
        now = test.api.get_json("/storage_info", camera_id=test.ids[CHANGED])["record_file_path"]
        run.check(now.upper().startswith("V:"), f"the recording file is {now}")
        test.old_video_plays()
    with run.step("View closes"):
        test.close_view()
    with run.step("a full recording drops its oldest video and keeps the newest"):
        api = test.need_recording()
        camera_id = test.ids[UNTOUCHED]
        status, body = api.request("POST", "/storage_change_retention", token=api.sign_in(),
                                   body={"camera_id": camera_id, "days": 0.003, "delete_confirmed": True, "password": api.web_password})
        run.check(status == 200, f"Revere answered {status}: {body[:300]!r}")
        # The smallest there is: 20 MB, less than a minute of this camera.
        began = time.time()
        deadline = began + 600.0
        while recorded.picture_times(api, camera_id, view_steps.utc(began + 20.0), view_steps.utc(began + 40.0)) or time.time() < began + 60.0:
            run.check(time.time() < deadline, "after 10 minutes the oldest video is still there")
            time.sleep(5.0)
        test.ctx.reporter.note(f"the oldest video was dropped after {time.time() - began:.0f} s")
        test.last_seconds_are_there(UNTOUCHED, "main")


def account(test: WindowsTest) -> None:
    """Revere runs in a standard account, and an administrator's installer has to get it to quit."""
    run, settings = test.run, test.settings
    with run.step("the desktop can be seen"):
        test.see_desktop()
    with run.step(f"{settings.first_version} installs"):
        test.install(settings.first, settings.first_version)
    user = StandardAccount()
    ready = False
    with run.step("a standard account is made"):
        user.create()
        ready = True
    data = revere.data_dir(user.local_app_data)
    old: set[int] = set()
    with run.step("Revere starts in the standard account"):
        if not ready:
            run.skip("there is no standard account")
        user.start(revere.app_dir() / "revere.exe")
        test.is_version(revere.wait_until_it_answers(), settings.first_version)
        old = {p.pid for p in revere.running()}
        run.check((data / "logs").is_dir(), f"{data} has no logs folder, so Revere isn't running in the account")
    with run.step("the new version installs from the administrator's account"):
        if not old:
            run.skip("Revere isn't running in the standard account")
        test.install(settings.new, settings.new_version)
    with run.step("Revere had quit by itself"):
        if not old:
            run.skip("Revere wasn't running")
        run.check("Shutdown complete" in revere.newest_log(data), "its log doesn't end with \"Shutdown complete\"")
    with run.step("no old Revere is left running"):
        if not old:
            run.skip("Revere wasn't running")
        left = old & {p.pid for p in revere.running()}
        run.check(not left, "the old Revere still runs, with its files replaced under it")
    with run.step(f"Revere starts again in the standard account and says it is {settings.new_version}"):
        if not ready:
            run.skip("there is no standard account")
        for process in revere.running():
            process.kill()
            process.wait(10)
        user.start(revere.app_dir() / "revere.exe")
        test.is_version(revere.wait_until_it_answers(), settings.new_version)
    found = revere.program_files()
    for process in revere.running():
        process.kill()          # this account's --quit doesn't reach it: that is what the steps above are about
        process.wait(10)
    files_are_the_installers(test, found)


def signin(test: WindowsTest) -> None:
    """Revere starts by itself at sign-in and ends well at sign-out, in a second session of this computer."""
    run, settings = test.run, test.settings
    with run.step("the desktop can be seen"):
        test.see_desktop()
    with run.step(f"{settings.first_version} installs"):
        test.install(settings.first, settings.first_version)
    user = StandardAccount()
    session = SecondSession(user, test.ctx.out_dir)
    data = revere.data_dir(user.local_app_data)
    ready = start_entry = False
    out = 0.0
    with run.step("a standard account may sign in"):
        run.check(is_server(), "this Windows allows only one session, so signing in would end the test")
        user.create()
        session.allow()
        ready = True
    test.start_cameras()
    with run.step("Revere is set to start at login"):
        if not ready:
            run.skip("no account can sign in")
        # In the account's own settings, as Revere writes it when somebody ticks "Start at login".
        user.start(pathlib.Path(os.environ["SystemRoot"]) / "System32" / "reg.exe",
                   "add", "HKCU\\" + revere.RUN_KEY, "/v", "Revere", "/t", "REG_SZ", "/d", revere.start_command(), "/f")
        time.sleep(5.0)
        start_entry = True
    try:
        with run.step("Revere starts by itself when the account signs in"):
            if not start_entry:
                run.skip("the start entry isn't set")
            run.check(not revere.running(), "a Revere is running already")
            number = session.sign_in()
            test.is_version(revere.wait_until_it_answers(120.0), settings.first_version)
            where = {p.pid: revere.session_of(p.pid) for p in revere.running()}
            run.check(set(where.values()) == {number}, f"Revere runs in the sessions {sorted(set(where.values()))}, the account is signed in in {number}")
            test.api = revere.api(data)
        test.add_cameras()
        with run.step("video is recorded before signing out"):
            test.record("before signing out", "main", 30.0)
        with run.step("the account signs out"):
            test.need_recording()
            out = time.time()
            test.ctx.reporter.note(f"signed out after {session.sign_out():.0f} s")
            run.check(not revere.running(), "Revere still runs without its account")
        with run.step("Revere had quit by itself"):
            test.need_recording()
            run.check("Shutdown complete" in revere.newest_log(data), "its log doesn't end with \"Shutdown complete\": Windows ended it")
        started = time.time()
        with run.step("Revere starts by itself again"):
            test.need_recording()
            session.sign_in()
            test.is_version(revere.wait_until_it_answers(120.0), settings.first_version)
            test.api = revere.api(data)
        with run.step("every camera records again"):
            test.need_recording()
            test.record_again(started)
        with run.step("the last seconds before signing out are in the recording"):
            test.need_recording()
            times = recorded.picture_times(test.api, test.ids[UNTOUCHED], view_steps.utc(out - 20.0), view_steps.utc(out + 30.0))
            last = max((t.timestamp() for t in times), default=0.0)
            run.check(out - last <= 3.0, f"the last picture is from {out - last:.0f} s before signing out" if times else "there is no video from before signing out")
    finally:
        session.close()


def uninstall(test: WindowsTest) -> None:
    run = test.run
    test.begin()
    with run.step("a little video is recorded"):
        test.record("before uninstalling", "main", 20.0)
    file = pathlib.Path()
    with run.step("Revere is set to start at login"):
        revere.set_start_entry()
        run.check(revere.start_entry() is not None, "the entry can't be read back")
        run.check(bool(revere.firewall_rules()), "Revere's firewall rules aren't there, so their removal can't be tested")
        file = pathlib.Path(test.need_recording().get_json("/storage_info", camera_id=test.ids[CHANGED])["record_file_path"])
        run.check(file.is_file(), f"{file} isn't there")
    with run.step("Revere uninstalls while it runs"):
        run.check(bool(revere.running()), "Revere isn't running, so this wouldn't be the case to test")
        revere.uninstall(test.ctx.out_dir / "uninstall.log")
    with run.step("Revere no longer runs"):
        run.check(not revere.running(), "revere.exe is still running")
    with run.step("the program files are gone"):
        left = sorted(revere.program_files())
        run.check(not left, f"{len(left)} left: {', '.join(left[:10])}")
    with run.step("the firewall rules are gone"):
        run.check(not revere.firewall_rules(), f"left: {revere.firewall_rules()}")
    with run.step("the start entry is gone"):
        run.check(revere.start_entry() is None, f"left: {revere.start_entry()}")
    with run.step("the recordings are still there"):
        run.check(file.name != "" and file.is_file() and file.stat().st_size > 0, f"{file} is gone")


PARTS = {"probe": probe, "view": view, "update": update, "settings": settings, "account": account, "signin": signin, "uninstall": uninstall}


def version_of(installer: pathlib.Path) -> str:
    """The version in an installer's name: revere-v1.0.0-windows-app-setup.exe."""
    name = installer.name
    if not (name.startswith("revere-v") and name.endswith("-windows-app-setup.exe")):
        raise ValueError(f"{name} isn't named like one of Revere's installers")
    return name[len("revere-v"):-len("-windows-app-setup.exe")]


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="Revere's release test in Windows")
    parser.add_argument("--part", required=True, choices=sorted(PARTS))
    parser.add_argument("--first", required=True, type=pathlib.Path, help="the installer the part begins with")
    parser.add_argument("--new", type=pathlib.Path, help="the installer it updates to")
    parser.add_argument("--mediamtx", required=True, type=pathlib.Path)
    parser.add_argument("--ffmpeg", required=True)
    parser.add_argument("--out", required=True, type=pathlib.Path)
    args = parser.parse_args(argv)
    guard()
    if args.part in ("update", "account") and args.new is None:
        parser.error(f"{args.part} needs --new")
    chosen = Settings(args.first, args.new, version_of(args.first), version_of(args.new) if args.new else "", args.mediamtx, args.ffmpeg)
    if chosen.new_version == chosen.first_version:
        parser.error("both installers have the same version: an update between them would show nothing")

    recorded.FFMPEG = args.ffmpeg
    out = args.out.resolve()
    (out / "view").mkdir(parents=True, exist_ok=True)
    reporter = Reporter(events_path=out / "events.jsonl")
    sampler = Sampler(out / "samples.csv")
    run = Run(args.part, reporter)
    reporter.run_started(args.part, out)
    sampler.start()
    test = WindowsTest(run, Context(out, reporter, sampler), chosen)
    started = time.time()
    meta = {"windows": platform.platform(), "machine": platform.machine(), "first": args.first.name, "new": args.new.name if args.new else ""}
    try:
        PARTS[args.part](test)
    except Exception as error:
        # The steps that did run are worth a report; those that didn't are failures in it.
        meta["suite_error"] = f"{type(error).__name__}: {error}"
    finally:
        test.close()
        sampler.stop()
        for result in missing(args.part, chosen, run.results):
            run.results.append(result)
        meta["minutes"] = round((time.time() - started) / 60, 1)
        report = write_reports(out, args.part, run.results, meta, sampler.summary())
        with open(report, "a", encoding="utf-8") as f:
            f.write("\n## Never tested here\n\n" + "".join(f"- {line}\n" for line in NOT_TESTED))
        reporter.run_finished(run.results, report)
        reporter.close()
    # A step that couldn't run says nothing about Revere: that's no pass.
    return 1 if "suite_error" in meta or any(r.status != "passed" for r in run.results) else 0


if __name__ == "__main__":
    sys.exit(main())
