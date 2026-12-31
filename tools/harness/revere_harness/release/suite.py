"""The steps of the release test that every system has, in parts that each run on a fresh machine.

Every part has a fixed list of steps. One without a result at the end is a failure, not a gap in the report.
"""
from __future__ import annotations

import argparse
import dataclasses
import pathlib
import platform
import re
import socket
import threading
import time
from datetime import datetime, timedelta, timezone
from typing import Callable

from revere_harness import recorded, sound, view_checks, view_steps
from revere_harness.api import Api, iso
from revere_harness.release import export, guard, recorder
from revere_harness.release.camera import CodeCamera, CodeSpec, Relay
from revere_harness.release.computer import Computer
from revere_harness.report import write_reports
from revere_harness.redact import redact
from revere_harness.reporter import Reporter
from revere_harness.sampler import Sampler
from revere_harness.steps import Run, StepResult
from revere_harness.view_checks import Moment
from revere_harness.view_steps import CHANGED, UNTOUCHED, ViewTest
from revere_harness.view_window import ViewWindow

BACK_AFTER_UPDATE_S = 90.0      # from Revere's start until every camera has new video
QUIT_S = 15.0
AGAIN_S = 5.0                   # until View shows a picture when it is opened once more
CLOSED_S = 10.0                 # how long it stays closed before that
EXPORT_S = 30.0
HEARD_RATE = 48000              # what View plays at
LISTEN_S = 2.8                  # how much sound there has to be from 5 seconds: playing into a file is slower than a loudspeaker
RATE_S = 60.0                   # until Revere has measured how fast a new camera records
FIRST_LOOK_S = 10.0             # until View's window is there
QUESTION_S = 30.0               # how long the system may take to ask
FIND_S = 80.0                   # Revere looks for cameras at its start and then every 60 seconds
NOT_TESTED = (
    "a real camera and a real graphics card",
    "Revere's own windows: this test sets everything through the local interface, and only View is operated with the mouse",
    "Revere Cloud",
    "more than two cameras, and more than one that Revere finds by itself",
)

# What /cameras says about a camera and only a person changes. An older release may know fewer of them.
KEPT = ("camera_name", "friendly_name", "do_motion_detection", "do_motion_pruning", "min_continuous_recording_hours", "motion_tier_setting",
        "sub_mode", "onvif_profile", "record_file_path")
RTSP_PORT = 8554                # where View gets its video from Revere
LATE_S = 30.0                   # how long after Play a picture that stood still is watched further
ASKED_S = 4.0                   # how long after Play Revere is asked for it too: View tries again after 5, and that must not wait for the test
# Everybody can read a report. So of Revere's and View's logs it only has lines that begin like one of these, about cameras,
# recordings and playback. Any other line is only counted, with its time: Revere writes its pairing code to the log, for one.
ALLOWED = re.compile("|".join((
    # Revere
    r"Revere \d+\.\d+\.\d+ ", r"Starting (up|Revere: )", r"Revere running headless", r"Stopping(:| |\.\.\.)", r"Shutdown complete", r"Received signal \d",
    r"(Quitting m|M)ain loop", r"Joining ", r"Rtsp (server|sessions)", r"Ending rtsp", r"(Stream keeper|Discovery agent|Prune|Web server|Motion [a-z ]+) (thread joined|stopped)",
    r"Starting camera stream: ", r"Camera (\S+): (.{0,60}; reconnecting|its smaller stream is not|audio is )", r"Camera \S+ (answered but|changes streams|records from|sent no video|streamed for|is stopped|moved )",
    r"Camera (answered but|interrogation|teardowns)", r"Waiting for camera teardowns", r"Dead stream detected", r"The network changed: ", r"Network change detected",
    r"(Background r|R)e-interrogation ", r"teardown \S+", r"substream", r"onvif events ", r"onvif: ", r"HTTP interact: ", r"SOAP \d", r"Selected ONVIF profile",
    r"ingest lag\[", r"live restream", r"recording time\[", r"slow nanots write", r"storage[ :]", r"RTSP (protocols|connection|error)", r"Retrying RTSP", r"SDP parsing",
    r"GStreamer error", r"Error in keeper", r"r_agent::stop", r"Pressure: ", r"motion (tier|probe|of) ?", r"Motion detection queue",
    r"no (camera|segments found) for playback restream", r"Unrecognized audio codec",
    # an error with its trace, from the files that get recorded video ready
    r"\S*[/\\](r_stream_keeper|r_playback_restream|r_query|r_storage_file_reader|r_stream_info)\.cpp:\d+ ",
    # View
    r"Vision (Starting|overlay mode)", r"vision: \S+ (says|is playing)", r"vision_(pair|stats|net)\[", r"playback\[", r"\s*Playback URL: ", r"pipeline_host: ", r"Pipeline s",
    r"overlay: ", r"post_video_frame", r"Decod(ed|ing) ", r"Stream(ing texture| info)", r"r_av: ", r"Creating (render context|pipeline)", r"Failed to (create|resize) ",
    # what the video libraries print
    r"\d+:\d\d:\d\d\.\d+ +\d+ .{0,40}(ERROR|WARN)", r"\[[A-Za-z0-9]+ @ (0x)?[0-9a-f]+\] ",
)))
# What the update to 1.0.0 fails on. It is right to fail: the step stays as it is, and passes with 1.0.1.
NO_FIRST_KEY_FRAME = ("a stretch with no pictures and no codec: up to 1.0.0 this is a known fault, fixed in 1.0.1. A recording that begins between two "
                      "key frames can't be played from its first block. The update doesn't cause it. With 1.0.1 or newer, look for a new cause.")
# The time before a line, and on Linux which program on which computer wrote it.
WRITTEN = re.compile(r"(?P<time>\d{4}-\d\d-\d\d[T ]\d\d:\d\d:\d\d\S*) (?:\S+ (?:revere|vision)(?:\[\d+\])?: )?")
# And not even then with one of these in it.
PRIVATE = re.compile(r"cloud|\bcodes?\b|\bpair(ing|ed)?\b|claim|token|password|passwd|log(ged )?in\b|login|secret|credential", re.IGNORECASE)
LIKE_A_CODE = re.compile(r"(?<![-\w])[A-Z0-9]{3,5}-[A-Z0-9]{3,5}(?![-\w])")
COMMIT = re.compile(r"(?:\d+\.\d+\.\d+-\d+-g)?([0-9a-f]{7,40})")    # in the name of a test build
LONGEST = 400
HOURS = 37                      # a value nobody has by default

# Steps that only some systems have, and what in Computer says so.
ASKED_FIRST, ASKED_UPDATED = "the questions after the first start are answered", "the questions after the update are answered"
LOGIN_ON, LOGIN_NEW = "start at login is switched on", "start at login starts the new version"
SOUND, AGAIN = "live sound is heard in View", "View opens again quickly"
EXPORT_OLD, EXPORT_NEW = "the oldest recording is exported, with its sound", "a new recording is exported, with its sound"
BACK = "going back to the old version keeps the recordings and settings"
ONLY = {**dict.fromkeys((SOUND, AGAIN, EXPORT_OLD, EXPORT_NEW, BACK), "as_a_person"), ASKED_FIRST: "asks", ASKED_UPDATED: "asks", LOGIN_ON: "new_file", LOGIN_NEW: "new_file"}

RECORDS = ["the desktop can be seen", "{first} installs", "Revere starts and says it is {first}", "camera cam1 starts", "camera cam2 starts",
           ASKED_FIRST, "Revere records cam1", "Revere records cam2"]
BEGIN = [*RECORDS, "the smaller stream is ready", "the recording goes on after that"]
SEE_VIEW = "View opens and shows a picture"


@dataclasses.dataclass
class Settings:
    first: pathlib.Path          # the package the part begins with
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


@dataclasses.dataclass(frozen=True)
class Part:
    steps: list[str]
    run: Callable
    updates: bool = False       # it needs both packages


def about_the_search(log: str, most: int = 12) -> list[str]:
    """The last lines of Revere's log that are about looking for cameras, and no others: this is printed where anybody can read it."""
    return [line.strip()[:220] for line in log.splitlines() if re.search(r"WS-Discovery|ONVIF discovery|\bonvif: ", line)][-most:]


def for_everybody(log: str) -> str:
    """The lines of a log that may be in a report. Of every other only its time is left, so that nobody takes this for the whole log."""
    out, left_out = [], 0
    for line in log.splitlines():
        written = WRITTEN.match(line)
        text = line[written.end():] if written else line
        when = f"{written['time']} " if written else ""
        if ALLOWED.match(text) and not PRIVATE.search(text) and not LIKE_A_CODE.search(text):
            out.append(when + redact(text)[:LONGEST])
        elif text.strip():
            left_out += 1
            if when:
                out.append(when + "(not shown)")
    return "\n".join([f"({left_out} lines not shown: a report only has the kinds of lines that are on the test's list)", *out]) + "\n"


def playback_wait(camera: str, start: float, end: float, timeout: float = 5.0) -> float:
    """Seconds Revere needs to get the video of a playback ready when it is asked as View asks. It answers that request before
    it does so, and the next one on the same connection after it: so a second one, for nothing, tells."""
    when = [time.strftime("%Y-%m-%dT%H:%M:%S.000", time.localtime(t)) for t in (start, end)]
    paths = (f"{camera}_{when[0]}_{when[1]}", "x")
    with socket.create_connection(("127.0.0.1", RTSP_PORT), timeout=timeout) as s:
        asked, got = time.monotonic(), b""
        for number, path in enumerate(paths, 1):
            s.sendall(f"OPTIONS rtsp://127.0.0.1:{RTSP_PORT}/{path} RTSP/1.0\r\nCSeq: {number}\r\n\r\n".encode())
        while not re.search(rb"CSeq: 2\r\n", got, re.IGNORECASE):
            more = s.recv(2000)
            if not more:
                raise RuntimeError("no second answer")
            got += more
        return time.monotonic() - asked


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


def expected(part: Part, computer: type[Computer] | Computer, settings: Settings) -> list[str]:
    names = [s.format(first=settings.first_version, new=settings.new_version) for s in part.steps if s not in ONLY or getattr(computer, ONLY[s])]
    # The View steps name themselves (view_steps.py).
    return names + (view_step_names() if part.run is view else [])


def missing(name: str, wanted: list[str], results: list[StepResult]) -> list[StepResult]:
    """A failure for every step of the part that has no result, or didn't run."""
    seen = {r.name for r in results}
    return [StepResult(suite=name, name=step, status="failed", seconds=0.0, detail="this step has no result") for step in wanted if step not in seen]


class ReleaseTest(ViewTest):
    def __init__(self, run: Run, ctx: Context, settings: Settings, computer: Computer) -> None:
        super().__init__(run, ctx)
        self.settings, self.computer = settings, computer
        self.relay: Relay | None = None
        self.asked: list[str] = []      # what the system asked, for the report
        self.questions = 0
        self.any_camera = False         # one that records is enough
        self.timing = False             # time Revere's answers after Play
        self.played: Moment | None = None
        self.answers: list[str] = []
        self.asking: threading.Thread | None = None

    def need_recording(self) -> Api:
        return self.api if self.any_camera and self.api is not None and self.ids else super().need_recording()

    def make_view(self, camera_id: str) -> ViewWindow:
        view = self.computer.view(self.desk, camera_id, self.ctx.out_dir / "view.log")
        if self.computer.looks_over_view:
            view.uncover = self.uncover_view
        return view

    def uncover_view(self, wait: float = 0.0) -> bool:
        """Nothing is over View's picture, or the step fails. True when something had to be closed for that."""
        closed, covered = self.computer.uncover(self.desk, self.view, wait)
        for said in closed:
            self.ctx.reporter.note(said)
        if covered:
            self.desk.picture().save(self.ctx.out_dir / "view" / "covered.png")
            self.run.check(False, f"View can't be seen, there is: {covered}")
        return bool(closed)

    def open_view(self) -> None:
        for said in self.computer.ready_for_view(self.desk):
            self.ctx.reporter.note(said)
        super().open_view()

    def before_first_picture(self) -> None:
        self.uncover_view(FIRST_LOOK_S)     # its window needs a moment to be there at all

    # --- the steps every part begins with

    def see_desktop(self) -> None:
        self.desk = self.computer.make_desk()
        for said in self.computer.make_ready(self.desk, self.settings.mediamtx):
            self.ctx.reporter.note(said)
        picture = self.desk.picture()
        picture.save(self.ctx.out_dir / "view" / "desktop.png")
        self.ctx.reporter.note(f"the desktop is {picture.width}x{picture.height}")

    def install(self, package: pathlib.Path) -> None:
        started = time.monotonic()
        said = self.computer.install(package)
        self.ctx.reporter.note(f"installed in {time.monotonic() - started:.0f} s")
        for line in said or []:
            self.ctx.reporter.note(line)

    def is_version(self, found: dict, wanted: str) -> None:
        self.ctx.reporter.note(f"Revere {found.get('version')}, commit {found.get('git_revision')}")
        # A test build is named after its commit, and says a version like 1.0.0-90-ga8e51eb3.
        if commit := COMMIT.fullmatch(wanted):
            said = str(found.get("git_revision") or "")
            self.run.check(len(said) >= 7 and (said.startswith(commit[1]) or commit[1].startswith(said)), f"it was built from {said!r} instead of {commit[1]!r}")
            return
        self.run.check(found.get("version") == wanted, f"it says {found.get('version')!r} instead of {wanted!r}")

    def begin(self) -> None:
        self.record_two_cameras()
        view_steps.smaller_stream_ready(self.run, self)

    def record_two_cameras(self, sub_video: str = "h264") -> None:
        run, settings = self.run, self.settings
        with run.step("the desktop can be seen"):
            self.see_desktop()
        with run.step(f"{settings.first_version} installs"):
            self.install(settings.first)
        with run.step(f"Revere starts and says it is {settings.first_version}"):
            self.is_version(self.computer.start(), settings.first_version)
            self.api = self.computer.api()
        self.start_cameras(sub_video)
        if self.computer.asks:
            with run.step(ASKED_FIRST):
                self.answer("after the first start")
        self.add_cameras()

    def start_cameras(self, sub_video: str = "h264") -> None:
        # In one search Revere takes one camera from each address, and here every camera has this computer's. So it finds
        # the first by itself and is given the address of the second.
        for spec in (CodeSpec(CHANGED, 1, video="h265", sub_video=sub_video), CodeSpec(UNTOUCHED, 2, onvif=False)):
            # Only in the update, which is where somebody listens.
            if self.computer.as_a_person and not sub_video and spec.name == CHANGED:
                spec = dataclasses.replace(spec, tone=sound.TONE_HZ)
            with self.run.step(f"camera {spec.name} starts"):
                if self.relay is None:
                    self.relay = Relay(self.settings.mediamtx, self.ctx.out_dir / "cameras", spec.username, spec.password)
                    self.relay.start()
                camera = CodeCamera(spec, self.relay, self.settings.ffmpeg, self.ctx.out_dir / "cameras", by_root=self.computer.asks)
                self.cameras[spec.name] = camera
                camera.start()

    def add_cameras(self) -> None:
        for name, camera in self.cameras.items():
            with self.run.step(f"Revere records {name}"):
                if self.api is None:
                    self.run.skip("Revere didn't start")
                spec, kept = camera.spec, {"retention_days": view_steps.RETENTION_DAYS, "motion": False}
                added = (self.api.add_camera(name, spec.username, spec.password, find_s=FIND_S, **kept) if spec.onvif
                         else self.api.add_camera_by_address(name, camera.address, spec.username, spec.password, **kept))
                self.ids[name] = added["camera_id"]

    def change_settings(self) -> str:
        """Give a camera and the web page values of their own, so that an update that brings back the defaults is seen.
        Returns the web password."""
        api = self.need_recording()
        answer = api.post_json("/update_camera_properties", {"camera_id": self.ids[UNTOUCHED], "do_motion_detection": False, "do_motion_pruning": False,
                                                             "min_continuous_recording_hours": HOURS})
        self.run.check(isinstance(answer, dict) and not answer.get("error"), f"Revere answered {answer}")
        found = api.camera(UNTOUCHED).get("min_continuous_recording_hours")
        self.run.check(found == HOURS, f"it says {found} instead of {HOURS}")
        api.sign_in()
        return api.web_password

    def settings_now(self) -> dict[str, object]:
        api = self.need_recording()
        out: dict[str, object] = {"open to other computers": ", ".join(recorder.open_to_others()) or "nowhere"}
        for name in self.cameras:
            entry = api.camera(name) or {}
            out |= {f"{name}, {key}": entry[key] for key in KEPT if key in entry}
            out[f"{name}, MB for recordings"] = self.size_kept(name)
        return out

    def size_kept(self, name: str) -> int:
        """How large the camera's recordings may get. Revere says how many days that is at the rate it measures now, so the days
        alone are another number every time."""
        deadline = time.monotonic() + RATE_S
        while True:
            said = self.need_recording().get_json("/storage_info", camera_id=self.ids[name])
            if said["byte_rate"] > 0 and said["retention_days"] > 0:
                return round(said["retention_days"] * 86400 * said["byte_rate"] / 1e6)
            self.run.check(time.monotonic() < deadline, f"Revere doesn't say how fast {name} records: {said['byte_rate']} bytes a second, {said['retention_days']} days")
            time.sleep(1.0)

    def answer(self, when: str) -> None:
        """Say yes to what the system asks. Whether it asked at all is a result, not a failure."""
        for words in self.computer.answer_questions(QUESTION_S, self.see_question) or ["nothing"]:
            self.asked.append(f"{when}: {words}")
            self.ctx.reporter.note(f"{when}, the system asked: {words}")

    def see_question(self) -> None:
        self.questions += 1
        self.desk.picture().save(self.ctx.out_dir / "view" / f"question-{self.questions}.png")

    def why_not_found(self) -> None:
        """For the report: does a search from this computer reach the camera, and what does Revere's log say about its own?"""
        note = self.ctx.reporter.note
        try:
            note(f"a search by the test itself reaches {CHANGED}: {'yes' if self.cameras[CHANGED].hears_a_search() else 'no'}")
            for line in about_the_search(self.computer.read_log(self.computer.newest_log())) or ["nothing about a search"]:
                note(f"Revere's log: {line}")
            self.desk.picture().save(self.ctx.out_dir / "view" / "not-found.png")
        except Exception as error:
            note(f"no more is known: {error}")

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
            self.played, self.timing = None, True
            try:
                self.expect_recorded(period)
            except Exception:
                self.does_it_start_late()
                self.what_revere_has()
                raise
            finally:
                self.timing = False
                self.say_the_answers()

    def play_from(self, moment: float) -> Moment:
        when = super().play_from(moment)
        if not self.timing:
            return when
        self.played = when
        # Only after View has asked: these requests must not change what it meets.
        self.answers = []
        self.asking = threading.Thread(target=self._time_answers, args=(when, self.answers), daemon=True)
        self.asking.start()
        return when

    def _time_answers(self, when: Moment, answers: list[str]) -> None:
        time.sleep(0.3)
        while (after := time.time() - when.pressed_at) < ASKED_S:
            try:
                answers.append(f"{after:.1f} s: {playback_wait(self.shown, when.wanted, when.pressed_at):.2f}")
            except (OSError, RuntimeError) as error:
                answers.append(f"{after:.1f} s: {type(error).__name__}")
            time.sleep(0.5)

    def say_the_answers(self) -> None:
        if self.played is not None:
            self.asking.join(ASKED_S + 6.0)
            pressed = datetime.fromtimestamp(self.played.pressed_at, timezone.utc).isoformat(timespec="milliseconds")
            self.ctx.reporter.note(f"Play was pressed at {pressed}; seconds Revere needed to get the same video ready, by the time after Play: {', '.join(self.answers)}")

    def listens(self, seconds: int = 5) -> tuple[int, int]:
        """Where in the file with View's sound the next seconds begin and end. Windows lets nobody read it while View runs, but its size can be seen."""
        file = self.computer.heard()
        before = file.stat().st_size if file.exists() else 0
        time.sleep(seconds)
        return before, file.stat().st_size if file.exists() else 0

    def live_sound(self) -> None:
        """View starts without sound. So first there has to be none, and after M the camera's tone."""
        if self.view is not None and self.view.running:
            self.view.close()
        file = self.computer.heard()
        file.unlink(missing_ok=True)        # what View played the last time must not be counted
        self.open_view()
        self.expect_live("main")
        view = self.need_view()
        parts = [self.listens()]
        view.press("M")
        self.desk.move(*view.layout.outside)
        time.sleep(1.0)
        parts.append(self.listens())
        self.close_view()
        self.run.check(file.exists(), "View played nothing at all")
        whole = file.read_bytes()
        self.ctx.reporter.note(f"View played {len(whole) / 4 / HEARD_RATE:.1f} s, looked at: {', '.join(f'{a / 4 / HEARD_RATE:.1f} to {b / 4 / HEARD_RATE:.1f} s' for a, b in parts)}")
        heard = []
        for begin, end in parts:
            values = sound.samples(whole[begin + -begin % 4:end])[::2]      # the left side
            self.run.check(len(values) >= LISTEN_S * HEARD_RATE, f"View played only {len(values) / HEARD_RATE:.1f} s of sound in 5 s")
            heard.append(values[-(len(values) // HEARD_RATE) * HEARD_RATE:])
        silent, loud = map(sound.loudest, heard)
        tone = sound.seconds_with_tone(heard[1], HEARD_RATE)
        self.ctx.reporter.note(f"before M the loudest value is {silent}, after it {loud} of 32767; the camera's tone in {sum(tone)} of {len(tone)} s")
        self.run.check(silent <= sound.QUIET, f"View should begin without sound, but the loudest value is {silent}")
        self.run.check(bool(tone) and all(tone), "the camera's tone can't be heard")

    def open_view_again(self) -> None:
        self.run.check(self.view is None or not self.view.running, "View is still open")
        time.sleep(CLOSED_S)
        started = time.time()
        self.open_view()
        took = time.time() - started
        self.expect_live("main")
        self.run.check(took <= AGAIN_S, f"it took {took:.1f} s; {AGAIN_S:.0f} s are allowed")
        self.close_view()

    def export_is_right(self, start: float, name: str) -> None:
        """Ask for a stretch of the camera with the tone, and play the file with another program."""
        file = self.ctx.out_dir / f"{name}.mov"
        took = export.ask(self.need_recording(), self.ids[CHANGED], view_steps.utc(start), view_steps.utc(start + EXPORT_S), file)
        note = self.ctx.reporter.note
        # So that a picture that doesn't go on evenly can be told from a camera that stalled.
        gap = recorded.longest_gap(*self.span(self.ids[CHANGED], start, start + EXPORT_S))
        note(f"{EXPORT_S:.0f} s exported in {took:.0f} s, {file.stat().st_size / 1e6:.1f} MB; the recording itself has at most {gap.seconds:.1f} s without a picture there")
        found = export.content(file, start)
        note(f"in the file: {found}")
        wrong = export.problems(found, self.cameras[CHANGED].spec.index, start, start + EXPORT_S)
        self.run.check(not wrong, "; ".join(wrong))

    def oldest(self) -> float:
        """When the oldest recording of the camera with the tone begins."""
        self.run.check(bool(self.periods), "nothing was recorded before the update")
        stretches = self.need_recording().contents(self.ids[CHANGED], view_steps.utc(self.periods[0].start - 3600.0), view_steps.utc(self.periods[0].end))
        self.run.check(bool(stretches), "Revere has no recording from before the update")
        return min(start for start, _ in stretches).timestamp()

    def go_back(self, files: dict[str, str], kept: dict[str, object], password: str) -> None:
        """Install the old version over the new one while that runs, as somebody does who doesn't like the new one. `files`:
        the old version's program files, from before the update."""
        run, settings = self.run, self.settings
        run.check(bool(files) and bool(kept) and bool(self.periods), "nothing is known from before the update")
        run.check(len(recorder.running()) == 1, f"{len(recorder.running())} Reveres are running")
        until = time.time()
        spans = [(self.periods[0].start, self.periods[0].end), (until - 20.0, until - 5.0)]
        before = [len(self.span(self.ids[name], *span)[0]) for name in self.cameras for span in spans]
        run.check(all(before), "there is no recording to keep")
        self.install(settings.first)
        started = time.time()
        self.is_version(self.computer.start(), settings.first_version)
        self.api = self.computer.api()
        found = recorder.differences(files, self.computer.program_files())
        # The old installer can't know files that only the new version has, so those may stay.
        left = [line for line in found if line.startswith("left over")]
        wrong = [line for line in found if line not in left]
        for line in left:
            self.ctx.reporter.note(line)
        run.check(not wrong, "; ".join(wrong))
        self.record_again(started)
        after = [len(self.span(self.ids[name], *span)[0]) for name in self.cameras for span in spans]
        run.check(after == before, f"recorded pictures from the old and the new version: {before} before, {after} now")
        self.settings_are(kept, password)

    def settings_are(self, kept: dict[str, object], password: str) -> None:
        now = self.settings_now()
        wrong = [f"{name}: {value!r} before, {now.get(name)!r} now" for name, value in kept.items() if now.get(name) != value]
        self.run.check(not wrong, "; ".join(wrong))
        answer = self.need_recording().post_json("/login", {"password": password})
        self.run.check(isinstance(answer, dict) and bool(answer.get("token")), "the web password from before isn't taken")

    def does_it_start_late(self) -> None:
        """The picture was wrong right after Play. For the report: does it move later, by itself? Never a pass."""
        note = self.ctx.reporter.note
        if self.played is None or self.view is None:
            return
        try:
            first = None
            while (after := time.time() - self.played.pressed_at) < LATE_S:
                shot = view_checks.shot(self.desk.picture(), self.view.layout.video, view_steps.SIZES)
                if shot.reading is not None:
                    first = shot.shows if first is None else first
                    if abs(shot.shows - first) > 0.5:
                        note(f"the picture moves {after:.0f} s after Play, {shot.shows - self.played.wanted:+.0f} s from the chosen moment")
                        return
                time.sleep(0.5)
            note(f"the picture still doesn't move {LATE_S:.0f} s after Play")
        except Exception as error:
            note(f"whether it starts later isn't known: {error}")
        finally:
            self.desk.picture().save(self.ctx.out_dir / "view" / "later.png")

    def what_revere_has(self) -> None:
        """For the report: what Revere's local interface says about the video that View was asked for. Revere looks at the
        first 5 seconds of its first stretch to get a playback ready."""
        note = self.ctx.reporter.note
        unread = False
        try:
            asked = view_steps.utc(self.played.wanted), view_steps.utc(self.played.pressed_at)
            camera_id = self.ids[self.shown]
            stretches = self.need_recording().contents(camera_id, *asked)
            note(f"asked for {asked[0]:%H:%M:%S.%f} to {asked[1]:%H:%M:%S.%f}; Revere has {len(stretches)} stretches")
            for start, end in stretches[:4]:
                status, body = self.api.request("GET", "/video", query={"camera_id": camera_id, "start_time": iso(start), "end_time": iso(start + timedelta(seconds=5))}, timeout=60.0)
                said = f"answer {status}"
                if status == 200:
                    tree = recorded.blob_tree(body)
                    frames, main = tree.get("frames", []), []
                    main = [f for f in frames if recorded._text(f["stream_id"]) != "1"]
                    named = {name: recorded._text(tree.get(name, b"none"))[:60] for name in ("video_codec_name", "has_audio", "audio_codec_name")}
                    unread = unread or (not main and not named["video_codec_name"])
                    said = f"{len(main)} pictures, {len(frames) - len(main)} pieces of sound, {named}, {len(tree.get('video_codec_parameters', b''))} bytes about its format"
                note(f"from {start:%H:%M:%S.%f} to {end:%H:%M:%S.%f}, its first 5 s: {said}")
            if unread:
                note(NO_FIRST_KEY_FRAME)
            shot = recorded.still(self.api, camera_id, asked[0])
            note("Revere's own picture of the chosen moment " + (f"shows {shot.shows - self.played.wanted:+.1f} s" if shot.reading is not None else "can't be read"))
        except Exception as error:
            note(f"what Revere has isn't known: {type(error).__name__}")

    def ask_again(self) -> None:
        """For the report, after Revere has started once more: its log then says whether it gets the same video ready now."""
        if self.played is not None:
            try:
                took = playback_wait(self.shown, self.played.wanted, self.played.pressed_at)
                self.ctx.reporter.note(f"the same old video, asked for again at {datetime.now(timezone.utc):%H:%M:%S}: {took:.2f} s")
            except (OSError, RuntimeError) as error:
                self.ctx.reporter.note(f"the same old video, asked for again: {type(error).__name__}")

    def keep_logs(self) -> None:
        """What View and Revere wrote, for whoever looks for the reason of a failure."""
        for name, read in (("vision-full.log", lambda: self.computer.program_log("vision")), ("revere-full.log", lambda: self.computer.program_log("revere")),
                           ("view.log", lambda: (self.ctx.out_dir / "view.log").read_text(encoding="utf-8", errors="replace"))):
            try:
                (self.ctx.out_dir / name).write_text(for_everybody(read()), encoding="utf-8")
            except Exception as error:
                self.ctx.reporter.note(f"{name} couldn't be kept: {type(error).__name__}")

    def closing(self) -> list[Callable[[], object]]:
        return ([self.view.close] if self.view else []) + [c.stop for c in self.cameras.values()] + ([self.relay.stop] if self.relay else [])

    def close(self) -> None:
        for stop in self.closing() + ([self.desk.close] if self.desk else []):
            try:
                stop()
            except Exception as error:
                self.ctx.reporter.note(f"while cleaning up: {error}")


# --- the parts -------------------------------------------------------------------------------------------------------

def probe(test: ReleaseTest) -> None:
    """Can View draw on this machine at all? Whatever the answer, the report has a picture and what View's log says."""
    test.begin()
    # A camera that isn't found is a failure above. View can still be tried with the other one.
    test.any_camera = True
    test.shown = next((name for name in test.cameras if name in test.ids), test.shown)
    for line in test.computer.about_running(test.desk):
        test.ctx.reporter.note(line)
    with test.run.step("View opens and shows a picture"):
        test.open_view()
    with test.run.step("the picture in View is right"):
        test.expect_live("main")
    if CHANGED not in test.ids:
        test.why_not_found()


def view(test: ReleaseTest) -> None:
    test.begin()
    view_steps.play_steps(test.run, test)


def update(test: ReleaseTest) -> None:
    run, settings, computer = test.run, test.settings, test.computer
    # Without a smaller stream: releases before 0.0.57 have no choice between the two.
    test.record_two_cameras(sub_video="")
    password = ""
    kept: dict[str, object] = {}
    with run.step("settings are changed"):
        password = test.change_settings()
        kept = test.settings_now()
    with run.step("video is recorded before the update"):
        test.record("before the update", "main", view_steps.RECORD_S)
    with run.step("View opens and shows a picture"):
        test.open_view()
    if computer.new_file:
        with run.step(LOGIN_ON):
            computer.set_login_entry()
            run.check(computer.login_entry() != "", "the entry can't be read back")
    before: dict[str, str] = {}
    old_log = ""
    with run.step("the new version is installed as the help page says"):
        run.check(bool(recorder.running()), "Revere isn't running, so this wouldn't be the case to test")
        before, old_log = computer.program_files(), computer.newest_log()
        updating = time.monotonic()
        said = computer.update(settings.new)
        test.ctx.reporter.note(f"installed in {time.monotonic() - updating:.0f} s")
        for line in said or []:
            test.ctx.reporter.note(line)
    with run.step("Revere had quit by itself"):
        run.check(old_log != "", "the old Revere had no log")
        run.check("Shutdown complete" in computer.read_log(old_log), "its log doesn't end with \"Shutdown complete\": it was ended by force")
    started = time.time()
    with run.step(f"Revere starts and says it is {settings.new_version}"):
        test.is_version(computer.start_updated(), settings.new_version)
        run.check(len(recorder.running()) == 1, f"{len(recorder.running())} Reveres are running")
        test.api = computer.api()
    if computer.asks:
        with run.step(ASKED_UPDATED):
            test.answer("after the update")
    with run.step("every camera records again"):
        test.need_recording()
        test.record_again(started)
        last = test.periods[-1].end if test.periods else started
        gap = recorded.longest_gap(*test.span(test.ids[UNTOUCHED], last, time.time() - 2.0))
        test.ctx.reporter.note(f"the update left {gap.seconds:.0f} s without video")
    with run.step("the settings are as before"):
        run.check(bool(kept), "they weren't read before the update")
        test.settings_are(kept, password)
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
    if computer.as_a_person:
        with run.step(AGAIN):
            test.open_view_again()
        with run.step(SOUND):
            test.live_sound()
        with run.step(EXPORT_OLD):
            test.export_is_right(test.oldest(), "export-old")
        with run.step(EXPORT_NEW):
            test.export_is_right(time.time() - EXPORT_S - 5.0, "export-new")
    after: dict[str, str] = {}
    with run.step("Vision was updated too"):
        after = computer.program_files()
        run.check(computer.vision_file in after, f"there is no {computer.vision_file}")
        run.check(before.get(computer.vision_file) != after[computer.vision_file], f"{computer.vision_file} is the same file as before")
    if computer.new_file:
        with run.step(LOGIN_NEW):
            run.check(settings.new.name in computer.login_entry(), f"it starts {computer.login_entry()}")
    with run.step("quitting and starting again keeps everything"):
        seconds = computer.quit()
        run.check(seconds <= QUIT_S, f"it took {seconds:.0f} s to quit")
        test.ctx.reporter.note(f"Revere quit in {seconds:.1f} s")
        started = time.time()
        test.is_version(computer.start_updated(), settings.new_version)
        test.api = computer.api()
        names = {c.get("camera_name") for c in test.api.cameras()}
        run.check(names >= set(test.cameras), f"it knows only {sorted(n for n in names if n)}")
        test.record_again(started)
        test.ask_again()
    if computer.as_a_person:
        with run.step(BACK):
            test.go_back(before, kept, password)
    files_are_the_installers(test, after)
    with run.step("an update that changed nothing would be noticed"):
        # The check above, on the files from before the update: it has to complain.
        run.check(bool(before) and bool(recorder.differences(after, before)), "it says that the old program files are the new ones")


def files_are_the_installers(test: ReleaseTest, found: dict[str, str]) -> None:
    """Compare what the update left with what the package itself brings."""
    with test.run.step("every program file is the installer's"):
        wrong = recorder.differences(test.computer.package_files(test.settings.new), found)
        test.run.check(bool(found) and not wrong, "; ".join(wrong[:12]) or "there were no program files")


PARTS = {
    "probe": Part([*BEGIN, SEE_VIEW, "the picture in View is right"], probe),
    "view": Part([*BEGIN], view),
    "update": Part([*RECORDS, "settings are changed", "video is recorded before the update", SEE_VIEW, LOGIN_ON, "the new version is installed as the help page says",
                    "Revere had quit by itself", "Revere starts and says it is {new}", ASKED_UPDATED, "every camera records again",
                    "the settings are as before", "video from before the update plays", "new video plays", "View closes", AGAIN, SOUND, EXPORT_OLD, EXPORT_NEW, "Vision was updated too", LOGIN_NEW,
                    "quitting and starting again keeps everything", BACK, "every program file is the installer's",
                    "an update that changed nothing would be noticed"], update, updates=True),
}


def main(argv: list[str] | None, kinds: dict[str, type[Computer]], parts: dict[str, Part], test_class: type[ReleaseTest] = ReleaseTest) -> int:
    parser = argparse.ArgumentParser(description="Revere's release test")
    parser.add_argument("--part", required=True, choices=sorted(parts))
    parser.add_argument("--kind", choices=sorted(kinds), default=next(iter(kinds)), help="which of Revere's packages")
    parser.add_argument("--first", required=True, type=pathlib.Path, help="the package the part begins with")
    parser.add_argument("--new", type=pathlib.Path, help="the package it updates to")
    parser.add_argument("--mediamtx", required=True, type=pathlib.Path)
    parser.add_argument("--ffmpeg", required=True)
    parser.add_argument("--out", required=True, type=pathlib.Path)
    args = parser.parse_args(argv)
    guard()
    part, kind = parts[args.part], kinds[args.kind]
    if part.updates and args.new is None:
        parser.error(f"{args.part} needs --new")
    chosen = Settings(args.first.resolve(), args.new.resolve() if args.new else None, kind.version_of(args.first), kind.version_of(args.new) if args.new else "",
                      args.mediamtx, args.ffmpeg)
    if chosen.new_version == chosen.first_version:
        parser.error("both packages have the same version: an update between them would show nothing")

    recorded.FFMPEG = args.ffmpeg
    out = args.out.resolve()
    (out / "view").mkdir(parents=True, exist_ok=True)
    computer = kind(out, args.ffmpeg)
    reporter = Reporter(events_path=out / "events.jsonl")
    sampler = Sampler(out / "samples.csv")
    run = Run(args.part, reporter)
    reporter.run_started(args.part, out)
    sampler.start()
    test = test_class(run, Context(out, reporter, sampler), chosen, computer)
    started = time.time()
    meta = {"system": platform.platform(), "machine": platform.machine(), "first": args.first.name, "new": args.new.name if args.new else ""}
    try:
        part.run(test)
    except Exception as error:
        # The steps that did run are worth a report; those that didn't are failures in it.
        meta["suite_error"] = f"{type(error).__name__}: {error}"
    finally:
        test.close()
        test.keep_logs()
        sampler.stop()
        run.results += missing(args.part, expected(part, computer, chosen), run.results)
        meta["minutes"] = round((time.time() - started) / 60, 1)
        report = write_reports(out, args.part, run.results, meta, sampler.summary())
        with open(report, "a", encoding="utf-8") as f:
            if test.asked:
                f.write("\n## What the system asked\n\n" + "".join(f"- {line}\n" for line in test.asked))
            f.write("\n## Never tested here\n\n" + "".join(f"- {line}\n" for line in (*computer.not_tested, *NOT_TESTED)))
        reporter.run_finished(run.results, report)
        reporter.close()
    # A step that couldn't run says nothing about Revere: that's no pass.
    return 1 if "suite_error" in meta or any(r.status != "passed" for r in run.results) else 0
