"""The release test in Windows, in parts that each run on a fresh machine: python -m revere_harness.windows.suite --part view ...

The steps every system has are in release/suite.py. Here are the parts that only Windows has.
"""
from __future__ import annotations

import os
import pathlib
import statistics
import sys
import time
from typing import Callable

from revere_harness import recorded, view_steps
from revere_harness.release import suite
from revere_harness.release.cable import Cable
from revere_harness.release.camera import CodeCamera, CodeSpec, Relay
from revere_harness.release.suite import BEGIN, RECORDS, SEE_VIEW, Part, ReleaseTest, files_are_the_installers
from revere_harness.view_steps import CHANGED, UNTOUCHED
from revere_harness.windows import revere
from revere_harness.windows.account import StandardAccount
from revere_harness.windows.computer import Windows
from revere_harness.windows.disk import VirtualDisk
from revere_harness.windows.session import SecondSession, is_server

CUT, STEADY = UNTOUCHED, CHANGED        # which camera's connection is cut
CUTS = 12
# After a second stream of less than 60 s Revere waits on purpose (r_restart_backoff.h), and that isn't what is measured. It counts
# from the first picture to the last, so the gap itself doesn't belong to them.
APART_S = 70.0
SEEN_S = 30.0                   # how much of the recording after a cut is looked at
# Revere looks every 2 s whether a stream has ended. Then come the new start and the next full picture. Up to 1.0.0 it often waited 2 s more.
MAX_CUT_GAP_S = 3.0
MAX_STEADY_GAP_S = 1.0         # the camera that isn't cut
# A real camera adds the time until its next full picture. Here that is a third of a second at most, so Revere's own share can be seen.
CUT_KEYFRAME_S = 1 / 3
# A changed setting: Revere ends the recording itself, so it needn't notice anything first. Up to 1.0.0 it took more than 20 s to
# record on, and that counted as a stream that ended: so more time between them, and more of the recording to look at.
SWITCHED_APART_S, SWITCHED_SEEN_S = 100.0, 60.0
MAX_SWITCH_GAP_S = 1.0


class WindowsTest(ReleaseTest):
    def __init__(self, *args: object) -> None:
        super().__init__(*args)
        self.disks: list[VirtualDisk] = []
        self.behind_a_cable = False     # one of the two cameras is, and it can be pulled
        self.cable: Cable | None = None

    def closing(self) -> list[Callable[[], object]]:
        return super().closing() + [d.detach for d in self.disks] + ([self.cable.stop] if self.cable else [])

    def start_cameras(self, sub_video: str = "h264") -> None:
        if not self.behind_a_cable:
            super().start_cameras(sub_video)
            return
        for spec in (CodeSpec(STEADY, 1, video="h265"), CodeSpec(CUT, 2, onvif=False, keyframe_s=CUT_KEYFRAME_S)):
            with self.run.step(f"camera {spec.name} starts"):
                folder = self.ctx.out_dir / "cameras"
                if self.relay is None:
                    self.relay = Relay(self.settings.mediamtx, folder, spec.username, spec.password)
                    self.relay.start()
                camera = CodeCamera(spec, self.relay, self.settings.ffmpeg, folder)
                self.cameras[spec.name] = camera
                camera.start()
                if spec.name == CUT:
                    self.cable = Cable(self.relay.port)
                    camera.address = camera.address.replace(f":{self.relay.port}/", f":{self.cable.port}/")

    def missing_after(self, name: str, cut: float, seen: float) -> float:
        """The longest stretch without a picture around a cut."""
        return recorded.longest_gap(*self.span(self.ids[name], cut - 2.0, cut + seen)).seconds

    def again_and_again(self, end: Callable[[int], float], apart: float, seen: float, cuts: list[float], missing: dict[str, list[float]]) -> None:
        """End the recording of one camera CUTS times, and measure what is missing in both. `end` does it and returns when."""
        self.need_recording()
        time.sleep(apart)
        for number in range(CUTS):
            self.cameras_are_well()
            cuts.append(end(number))
            time.sleep(seen + 3.0)
            for name, found in missing.items():
                found.append(self.missing_after(name, cuts[-1], seen))
            # Revere looks every 2 s, so the cuts must not always come at the same moment of that.
            time.sleep(max(0.0, cuts[-1] + apart + number * 0.37 % 2.0 - time.time()))

    def say_what_is_missing(self, missing: dict[str, list[float]], limit: float) -> None:
        for name, found in missing.items():
            self.ctx.reporter.note(f"{name}: seconds without a picture around each cut: {', '.join(f'{s:.2f}' for s in found)}")
        if found := missing[CUT]:
            self.ctx.reporter.note(f"{CUT}: typically {statistics.median(found):.2f} s, at most {max(found):.2f} s, more than {limit:.0f} s after "
                                   f"{sum(s > limit for s in found)} of {len(found)} cuts")

    def without_connection(self, cuts: list[float], seen: float) -> list[int]:
        """The cuts after which Revere didn't connect again."""
        self.run.check(len(cuts) == CUTS, f"there were only {len(cuts)} cuts")
        return [number for number, cut in enumerate(cuts, 1) if not any(cut < c < cut + seen for c in self.cable.connections)]

    def switch_motion(self, number: int) -> float:
        when = time.time()
        answer = self.need_recording().post_json("/update_camera_properties", {"camera_id": self.ids[CUT], "do_motion_detection": number % 2 == 0})
        self.run.check(isinstance(answer, dict) and not answer.get("error"), f"Revere answered {answer}")
        return when


# --- the parts -------------------------------------------------------------------------------------------------------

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
        test.install(settings.first)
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
        test.install(settings.new)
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
        test.install(settings.first)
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


def reconnect(test: WindowsTest) -> None:
    """How much recording is missing when a camera's connection ends and the camera is there again at once."""
    run = test.run
    test.behind_a_cable = True
    test.record_two_cameras("")
    cuts: list[float] = []
    missing: dict[str, list[float]] = {CUT: [], STEADY: []}
    with run.step("the connection of cam2 is cut again and again"):
        test.again_and_again(lambda number: test.cable.pull(), APART_S, SEEN_S, cuts, missing)
    test.say_what_is_missing(missing, MAX_CUT_GAP_S)
    with run.step("Revere connects again after every cut"):
        without = test.without_connection(cuts, SEEN_S)
        run.check(not without, f"no new connection after cut {without}")
    with run.step("cam1, which wasn't cut, has no gap"):
        # Otherwise the machine itself stood still, and the gaps say nothing about Revere.
        run.check(len(missing[STEADY]) == CUTS and max(missing[STEADY]) <= MAX_STEADY_GAP_S, f"seconds without a picture: {missing[STEADY]}")
    with run.step("at most 3 s are missing after every cut"):
        run.check(len(missing[CUT]) == CUTS, f"only {len(missing[CUT])} cuts were measured")
        run.check(max(missing[CUT]) <= MAX_CUT_GAP_S, f"up to {max(missing[CUT]):.2f} s are missing")


def switch(test: WindowsTest) -> None:
    """How much recording is missing when a camera's motion detection is switched on or off."""
    run = test.run
    test.behind_a_cable = True      # its connections show that Revere did start the recording again
    test.record_two_cameras("")
    cuts: list[float] = []
    missing: dict[str, list[float]] = {CUT: [], STEADY: []}
    with run.step("motion detection of cam2 is switched again and again"):
        test.again_and_again(test.switch_motion, SWITCHED_APART_S, SWITCHED_SEEN_S, cuts, missing)
    test.say_what_is_missing(missing, MAX_SWITCH_GAP_S)
    with run.step("Revere connects again after every change"):
        without = test.without_connection(cuts, SWITCHED_SEEN_S)
        run.check(not without, f"no new connection after change {without}")
    with run.step("cam1, which wasn't changed, has no gap"):
        run.check(len(missing[STEADY]) == CUTS and max(missing[STEADY]) <= MAX_STEADY_GAP_S, f"seconds without a picture: {missing[STEADY]}")
    with run.step("at most 1 s is missing after every change"):
        run.check(len(missing[CUT]) == CUTS, f"only {len(missing[CUT])} changes were measured")
        run.check(max(missing[CUT]) <= MAX_SWITCH_GAP_S, f"up to {max(missing[CUT]):.2f} s are missing")


PARTS = {
    **suite.PARTS,
    "reconnect": Part([*RECORDS, "the connection of cam2 is cut again and again", "Revere connects again after every cut", "cam1, which wasn't cut, has no gap",
                       "at most 3 s are missing after every cut"], reconnect),
    "switch": Part([*RECORDS, "motion detection of cam2 is switched again and again", "Revere connects again after every change", "cam1, which wasn't changed, has no gap",
                    "at most 1 s is missing after every change"], switch),
    "settings": Part([*BEGIN, "video is recorded before the changes", SEE_VIEW, "motion detection is switched on",
                      "video from before still plays, motion detection on", "motion detection is switched off",
                      "video from before still plays, motion detection off", "motion marks from before are still there",
                      "the recordings move to a second drive", "new video is written on the second drive", "the old files are gone",
                      "video from before still plays, moved", "a restart of Revere keeps the second drive", "View closes",
                      "a full recording drops its oldest video and keeps the newest"], settings),
    "account": Part(["the desktop can be seen", "{first} installs", "a standard account is made", "Revere starts in the standard account",
                     "the new version installs from the administrator's account", "Revere had quit by itself", "no old Revere is left running",
                     "Revere starts again in the standard account and says it is {new}", "every program file is the installer's"], account, updates=True),
    "signin": Part(["the desktop can be seen", "{first} installs", "a standard account may sign in", "camera cam1 starts", "camera cam2 starts",
                    "Revere is set to start at login", "Revere starts by itself when the account signs in", "Revere records cam1",
                    "Revere records cam2", "video is recorded before signing out", "the account signs out", "Revere had quit by itself",
                    "Revere starts by itself again", "every camera records again", "the last seconds before signing out are in the recording"], signin),
    "uninstall": Part([*BEGIN, "a little video is recorded", "Revere is set to start at login", "Revere uninstalls while it runs",
                       "Revere no longer runs", "the program files are gone", "the firewall rules are gone", "the start entry is gone",
                       "the recordings are still there"], uninstall),
}


if __name__ == "__main__":
    sys.exit(suite.main(None, {"windows": Windows}, PARTS, WindowsTest))
