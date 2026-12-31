"""The steps that show whether View plays what it should, the same on Linux (suites/view.py) and in Windows (windows/).

A camera sends pictures with a code in them (pattern.py): which camera, which stream, and the time to the tenth of a second.
View is operated with the mouse. Every look is ten pictures within two seconds, at uneven intervals, and each has to show
the right camera, stream and moment, move on, and be right all over.

The order is the one that found a fault by hand: record, watch live and older video, switch the camera to its smaller
stream and back, and after every change play the moments from before it again. A second camera is never touched.
"""
from __future__ import annotations

import dataclasses
import re
import time
from datetime import datetime, timezone

from revere_harness import recorded, view_checks
from revere_harness.api import Api
from revere_harness.desk import Desk
from revere_harness.steps import Run
from revere_harness.view_checks import Live, Moment
from revere_harness.view_window import ViewWindow

CHANGED, UNTOUCHED = "cam1", "cam2"
SIZES = {"main": (1280, 720), "sub": (640, 360)}
KEYFRAME_S = 4.0
RECORD_S = 60.0
FIRST_PICTURE_S = 15.0
# The click takes a thousandth of the 20 minutes, and the timeline moves on once a second while it follows live.
CHOICE_S = 2.5
MAX_CHANGE_GAP_S = 10.0         # how long a change of a setting may interrupt the recording
MAX_USUAL_GAP_S = 1.5
MAX_LIVE_AGAIN_S = 30.0         # an open, live View notices after about 17 s that its stream ended, and connects again
OLD_PICTURE_GONE_S = 5.0        # View may bridge the start of live with the picture before it, for 3 seconds
LAST_SECONDS = 10.0
SETTLE_S = 5.0                  # after a change, before what follows is called one stretch
SETTLE_AFTER_SETUP_S = 30.0     # the recorder takes 20 s to notice a stream that ended
RETENTION_DAYS = 0.05           # an hour: a recording gets its whole file at once, 2 GB here


@dataclasses.dataclass
class Period:
    """A stretch recorded from one stream."""
    name: str
    stream: str
    start: float
    end: float = 0.0

    @property
    def middle(self) -> float:
        return (self.start + self.end) / 2


def utc(seconds: float) -> datetime:
    return datetime.fromtimestamp(seconds, tz=timezone.utc)


def drawn_with(log: str) -> str:
    """What View's log says about how it draws and decodes, for the report."""
    found = [m.group(0) for m in re.finditer(r"overlay: render driver=\S+|(?:hardware|software) decod\w+", log, re.IGNORECASE)]
    return ", ".join(dict.fromkeys(found)) or "its log doesn't say how it draws"


def over_the_change(log: str) -> list[str]:
    """What View's log says about going on with a recording: "advancing to ..." at the end of a piece of it, for example."""
    return [m.group(1) for m in re.finditer(r"playback\[[^\]]*\]: (.+)", log)]


def pane_says(log: str) -> list[str]:
    """What View wrote over its picture, in this order ("Connecting to camera..."), and "is playing" each time it took the words away."""
    return [m.group(1) or "is playing" for m in re.finditer(r"vision: \S+ (?:says \"([^\"]+)\"|is playing)", log)]


class ViewTest:
    def __init__(self, run: Run, ctx: object) -> None:
        self.run, self.ctx = run, ctx
        self.api: Api | None = None
        self.desk: Desk | None = None
        self.view: ViewWindow | None = None
        # A camera has spec.index, fault(name) and stall(on).
        self.cameras: dict = {}
        self.shown = CHANGED        # the camera View is opened for
        self.ids: dict[str, str] = {}
        self.periods: list[Period] = []
        self.change: tuple[float, float] | None = None  # when the last change was asked for, and the gap it left
        self.looks = 0

    def make_view(self, camera_id: str) -> ViewWindow:
        """View for a camera, not opened yet. Each computer has its own way."""
        raise NotImplementedError

    # --- what a step needs before it can mean anything

    def need_recording(self) -> Api:
        if self.api is None or len(self.ids) != len(self.cameras) or not self.ids:
            self.run.skip("not every camera is recording")
        return self.api

    def need_view(self) -> ViewWindow:
        self.need_recording()
        if self.view is None or not self.view.running:
            self.run.skip("View isn't open")
        return self.view

    # --- looking at View

    def look(self, what: str, stream: str, when: Live | Moment) -> list[view_checks.Problem]:
        view = self.need_view()
        shots, pictures = view.look(SIZES)
        found = view_checks.problems(shots, self.cameras[self.shown].spec.index, stream, when)
        self.looks += 1
        # The first picture always, for whoever reads the report; every one when something is wrong.
        for i, picture in enumerate(pictures if found else pictures[:1]):
            picture.crop(view.layout.window).save(self.ctx.out_dir / "view" / f"{self.looks:03d}-{what.replace(' ', '-')}-{i:02d}.png")
        read = [s for s in shots if s.reading is not None]
        if read:
            first = read[0]
            self.ctx.reporter.note(f"{what}: {first.reading.stream} stream, {first.taken_at - first.shows:.1f} s behind now, {len(read)} of {len(shots)} pictures readable")
        return found

    def expect(self, what: str, stream: str, when: Live | Moment) -> None:
        found = self.look(what, stream, when)
        self.run.check(not found, view_checks.text(found))

    def play_from(self, moment: float) -> Moment:
        view = self.need_view()
        wanted = view.choose(moment)
        time.sleep(1.0)
        pressed = view.play()
        return Moment(wanted, pressed, early=KEYFRAME_S + CHOICE_S, late=CHOICE_S)

    def expect_recorded(self, period: Period) -> None:
        # From a third of the period, so that what plays by the time the controls are gone is still inside it.
        when = self.play_from(period.start + (period.end - period.start) / 3)
        self.expect(f"recorded {period.name}", period.stream, when)

    def expect_over_the_change(self, before: Period, after: Period) -> None:
        """Play from 10 seconds before the last change and stay until it is past."""
        view = self.need_view()
        if self.change is None:
            self.run.skip("nothing was changed")
        asked, gap = self.change
        said_before = len(over_the_change(view.log()))
        try:
            when = self.play_from(asked - 10.0)
            found = self.look("up to the change", before.stream, when)
            self.run.check(not found, f"before the change: {view_checks.text(found)}")
            time.sleep(max(0.0, when.pressed_at + 10.0 + gap + KEYFRAME_S + 2.0 - time.time()))
            # View may wait through the gap or leave it out: both are right.
            found = self.look("past the change", after.stream, dataclasses.replace(when, late=when.late + gap + KEYFRAME_S))
            self.run.check(not found, f"after the change: {view_checks.text(found)}")
        finally:
            # View has more than one way to get over a change; which one it took is for whoever reads the report.
            for said in over_the_change(view.log())[said_before:]:
                self.ctx.reporter.note(f"View's log: {said}")

    def expect_live(self, stream: str) -> None:
        view = self.need_view()
        view.go_live()
        waited = view.wait_for_code(FIRST_PICTURE_S)
        self.run.check(waited is not None, f"no readable picture within {FIRST_PICTURE_S:.0f} s")
        self.expect("live", stream, Live())

    def expect_live_again(self, stream: str) -> None:
        """The open View, live, after a change of the camera's stream: it comes back by itself. How long that took is noted."""
        view = self.need_view()
        if self.change is None:
            self.run.skip("nothing was changed")
        asked, _ = self.change
        view.go_live()
        while True:
            shot = view_checks.shot(view.picture(), view.layout.video, SIZES)
            after = shot.taken_at - asked
            if shot.reading is not None and shot.reading.stream == stream and abs(shot.taken_at - shot.shows) < 2.0:
                break
            self.run.check(after < MAX_LIVE_AGAIN_S, f"no live picture from the {stream} stream {after:.0f} s after the change")
            time.sleep(0.2)
        self.ctx.reporter.note(f"View shows live video from the {stream} stream {after:.1f} s after the change, or sooner")
        self.expect("live", stream, Live())

    def expect_live_while_playing(self, stream: str, period: Period) -> None:
        """Go live pressed while recorded video plays: the picture has to be live, not only the time beside it."""
        self.play_from(period.start + (period.end - period.start) / 3)
        time.sleep(2.0)
        self.need_view().go_live(while_playing=True)
        self.expect("live, pressed while recorded video played", stream, Live())

    def expect_waiting_for_live(self, period: Period) -> None:
        """Go live while the camera sends nothing: View says that it waits, and the recorded picture doesn't stay there as if it were live."""
        view = self.need_view()
        self.cameras[CHANGED].stall(True)
        self.play_from(period.start + (period.end - period.start) / 3)
        time.sleep(2.0)
        said_before = len(pane_says(view.log()))
        view.go_live(while_playing=True)
        time.sleep(OLD_PICTURE_GONE_S)
        shots, pictures = view.look(SIZES)
        self.looks += 1
        pictures[0].crop(view.layout.window).save(self.ctx.out_dir / "view" / f"{self.looks:03d}-waiting-for-live-00.png")
        said = pane_says(view.log())[said_before:]
        self.ctx.reporter.note(f"View said: {', '.join(said) or 'nothing'}")
        self.run.check(bool(said) and said[-1] != "is playing", f"View doesn't say that it waits for live video; it said: {', '.join(said) or 'nothing'}")
        left = [s for s in shots if s.reading is not None]
        self.run.check(not left, f"{len(left)} of {len(shots)} pictures still show video, {left[0].taken_at - left[0].shows:.0f} s old" if left else "")

    def expect_live_after_waiting(self, stream: str) -> None:
        view = self.need_view()
        self.cameras[CHANGED].stall(False)
        waited = view.wait_for_code(MAX_LIVE_AGAIN_S)
        self.run.check(waited is not None, f"no readable picture within {MAX_LIVE_AGAIN_S:.0f} s")
        self.ctx.reporter.note(f"View shows video again {waited:.1f} s after the camera sends again")
        self.expect("live, after waiting for it", stream, Live())

    def before_first_picture(self) -> None:
        """View was started a moment ago, and its picture is read next."""

    def open_view(self) -> None:
        self.need_recording()
        self.view = self.make_view(self.ids[self.shown])
        self.view.open()
        started = time.monotonic()
        self.ctx.sampler.watch("view", self.view.proc.pid)
        self.before_first_picture()
        waited = self.view.wait_for_code(FIRST_PICTURE_S)
        shown = time.monotonic() - started
        if waited is None:
            # What was there instead: nothing, an empty window, or a picture nobody can read.
            self.desk.picture().save(self.ctx.out_dir / "view" / "no-readable-picture.png")
        self.run.check(waited is not None, f"no readable picture within {FIRST_PICTURE_S:.0f} s; View {'runs' if self.view.running else 'ended'}")
        self.ctx.reporter.note(f"View shows a picture {shown:.1f} s after its start; {drawn_with(self.view.log())}")

    def close_view(self) -> None:
        view = self.need_view()
        code = view.close()
        asked = {None: "", True: "; it did close when it was asked as its X asks", False: "; it didn't close either when it was asked as its X asks"}[view.closed_by_x]
        self.run.check(code == 0, f"View didn't close with Escape and had to be ended{asked}" if code is None else f"View ended with {code}")

    # --- recording

    def record(self, name: str, stream: str, seconds: float) -> None:
        self.need_recording()
        time.sleep(SETTLE_S)
        period = Period(name, stream, time.time())
        time.sleep(seconds)
        period.end = time.time()
        self.periods.append(period)

    def switch(self, to: str) -> None:
        """Change which stream is recorded, and measure how long the recording stands still."""
        api = self.need_recording()
        camera_id = self.ids[CHANGED]
        asked = time.time()
        answer = api.post_json("/camera_substream", {"camera_id": camera_id, "record_from": to})
        self.run.check(answer.get("ok") is True, f"the recorder refused: {answer}")
        deadline = time.monotonic() + 60.0
        while api.camera(CHANGED)["record_from_effective"] != to:
            self.run.check(time.monotonic() < deadline, f"the recorder isn't on {to} after 60 s")
            time.sleep(0.5)
        # Long enough for the gap to be over; one that isn't shows as a gap to the end.
        time.sleep(MAX_CHANGE_GAP_S + 5.0)
        gap = recorded.longest_gap(*self.span(camera_id, asked - 10.0, time.time() - 2.0))
        self.change = (asked, gap.seconds)
        self.ctx.reporter.note(f"the change to {to} left {gap.seconds:.1f} s without video")
        self.run.check(gap.seconds <= MAX_CHANGE_GAP_S, f"{gap.seconds:.1f} s without video, from {gap.start:%H:%M:%S} UTC; {MAX_CHANGE_GAP_S:.0f} s are allowed")

    def span(self, camera_id: str, start: float, end: float) -> tuple[list[datetime], datetime, datetime]:
        return recorded.picture_times(self.api, camera_id, utc(start), utc(end)), utc(start), utc(end)

    def last_seconds_are_there(self, name: str, stream: str) -> None:
        """The recording itself, without View: the newest seconds have pictures, and one of them decodes to the right moment."""
        api = self.need_recording()
        end = time.time() - 2.0
        gap = recorded.longest_gap(*self.span(self.ids[name], end - LAST_SECONDS, end))
        self.run.check(gap.seconds <= MAX_USUAL_GAP_S, f"{gap.seconds:.1f} s of the last {LAST_SECONDS:.0f} s of {name} have no video")
        shot = recorded.still(api, self.ids[name], utc(end - LAST_SECONDS / 2))
        self.run.check(shot.reading is not None, f"the recording's own picture of {name} shows no readable code")
        self.run.check(shot.reading.camera == self.cameras[name].spec.index, f"{name}'s recording shows camera {shot.reading.camera}")
        self.run.check(shot.reading.stream == stream, f"{name}'s recording is from the {shot.reading.stream} stream instead of {stream}")
        off = shot.taken_at - shot.shows
        self.run.check(-1.0 <= off <= KEYFRAME_S + 1.0, f"{name}'s recording is {off:.1f} s off")


def smaller_stream_ready(run: Run, test: ViewTest) -> None:
    with run.step("the smaller stream is ready"):
        api = test.need_recording()
        asked = time.time()
        api.post_json("/camera_substream", {"camera_id": test.ids[CHANGED], "sub_mode": "on"})
        deadline = time.monotonic() + 90.0
        while (state := api.camera(CHANGED))["sub_status"] != "ok":
            run.check(time.monotonic() < deadline, f"it is {state['sub_status']!r} after 90 s")
            time.sleep(1.0)
        run.check(state["sub_codec"] == "h264", f"it is {state['sub_codec']!r} instead of h264")
    with run.step("the recording goes on after that"):
        # The recorder looks at the smaller stream for this, and the main one can stand still meanwhile. What follows needs
        # an unbroken recording, so this waits for one, and says what the setting up cost.
        api = test.need_recording()
        time.sleep(SETTLE_AFTER_SETUP_S)
        deadline = time.monotonic() + 60.0
        while recorded.longest_gap(*test.span(test.ids[CHANGED], time.time() - 12.0, time.time() - 2.0)).seconds > MAX_USUAL_GAP_S:
            run.check(time.monotonic() < deadline, "the recording is still broken a minute and a half later")
            time.sleep(1.0)
        gap = recorded.longest_gap(*test.span(test.ids[CHANGED], asked - 3.0, time.time() - 2.0))
        test.ctx.reporter.note(f"setting up the smaller stream left {gap.seconds:.1f} s without video, from {gap.start:%H:%M:%S} UTC")


def play_steps(run: Run, test: ViewTest, seconds: float = RECORD_S, faults: bool = True) -> None:
    """Everything from the first recording to the last look. Each camera in test.cameras is recording already."""
    with run.step(f"{seconds:.0f} s are recorded from the main stream"):
        test.record("before the change", "main", seconds)
    for name in test.cameras:
        with run.step(f"the last seconds of {name} are in the recording"):
            test.last_seconds_are_there(name, "main")

    with run.step("View opens and shows a picture"):
        test.open_view()
    with run.step("View plays live"):
        test.expect_live("main")
    with run.step("View plays recorded video"):
        test.expect_recorded(test.periods[0])
    with run.step("View goes back to live"):
        test.expect_live("main")

    if faults:
        for fault, kind in (("frozen", view_checks.STILL), ("wrong_stream", view_checks.WRONG_STREAM), ("hour_off", view_checks.NOT_LIVE),
                            ("smeared", view_checks.SMEARED), ("green", view_checks.SMEARED)):
            with run.step(f"a camera picture that is wrong on purpose is noticed: {fault}"):
                test.need_view()
                test.cameras[CHANGED].fault(fault)
                try:
                    time.sleep(KEYFRAME_S + 2.0)
                    found = test.look(f"fault {fault}", "main", Live())
                finally:
                    test.cameras[CHANGED].fault("none")
                    time.sleep(KEYFRAME_S + 2.0)
                run.check(kind in view_checks.kinds(found), f"the check for {kind!r} saw nothing; it saw {view_checks.text(found)}")
        with run.step("15 seconds without video are noticed"):
            test.need_recording()
            stalled = time.time()
            test.cameras[CHANGED].stall(True)
            try:
                time.sleep(15.0)
            finally:
                test.cameras[CHANGED].stall(False)
            time.sleep(10.0)
            gap = recorded.longest_gap(*test.span(test.ids[CHANGED], stalled - 5.0, time.time() - 2.0))
            run.check(gap.seconds >= 13.0, f"the longest gap it saw is {gap.seconds:.1f} s")
        with run.step("View plays live again"):
            test.expect_live("main")

    # The change, while View is open and live.
    with run.step("the camera is switched to its smaller stream"):
        test.switch("sub")
    with run.step("the open View plays live from the smaller stream"):
        test.expect_live_again("sub")
    with run.step(f"{seconds:.0f} s are recorded from the smaller stream"):
        test.record("the smaller stream", "sub", seconds)
    with run.step("the last seconds of the smaller stream are in the recording"):
        test.last_seconds_are_there(CHANGED, "sub")
    _play_all(run, test, "the open View")
    with run.step("View closes"):
        test.close_view()
    with run.step("a new View opens and shows a picture"):
        test.open_view()
    _play_all(run, test, "a new View")
    with run.step("View goes back to live from the smaller stream"):
        test.expect_live("sub")

    with run.step("the camera is switched back to its main stream"):
        test.switch("main")
    with run.step("the open View plays live from the main stream again"):
        test.expect_live_again("main")
    with run.step(f"{seconds:.0f} s are recorded from the main stream again"):
        test.record("after the change back", "main", seconds)
    _play_all(run, test, "after the change back, the open View")
    # These last with View open: where the first fails, View says it is live and shows older video, and nothing after it could be trusted.
    with run.step("View goes live while recorded video plays"):
        if not test.periods:
            run.skip("nothing was recorded")
        test.expect_live_while_playing("main", test.periods[-1])
    with run.step("View says so when live doesn't come"):
        if not test.periods:
            run.skip("nothing was recorded")
        test.expect_waiting_for_live(test.periods[-1])
    with run.step("View plays live once the camera sends again"):
        test.expect_live_after_waiting("main")
    with run.step("View closes at the end"):
        test.close_view()

    with run.step("the camera nobody touched has no gap"):
        test.need_recording()
        if not test.periods:
            run.skip("nothing was recorded")
        gap = recorded.longest_gap(*test.span(test.ids[UNTOUCHED], test.periods[0].start, time.time() - 2.0))
        run.check(gap.seconds <= MAX_USUAL_GAP_S, f"{gap.seconds:.1f} s without video, from {gap.start:%H:%M:%S} UTC")
    with run.step("nothing from before the changes is gone"):
        test.need_recording()
        if not test.periods:
            run.skip("nothing was recorded")
        for period in test.periods:
            gap = recorded.longest_gap(*test.span(test.ids[CHANGED], period.start, period.end))
            run.check(gap.seconds <= MAX_USUAL_GAP_S, f"{period.name}: {gap.seconds:.1f} s without video, from {gap.start:%H:%M:%S} UTC")


def _play_all(run: Run, test: ViewTest, who: str) -> None:
    """Every stretch recorded so far, newest first, and then the newest once more: View goes to and fro between streams."""
    if not test.periods:
        with run.step(f"{who} plays recorded video"):
            run.skip("nothing was recorded")
    for period in reversed(test.periods):
        with run.step(f"{who} plays video from {period.name}"):
            test.expect_recorded(period)
    if len(test.periods) > 1:
        with run.step(f"{who} plays video from {test.periods[-1].name} once more"):
            test.expect_recorded(test.periods[-1])
        with run.step(f"{who} plays on over the last change"):
            test.expect_over_the_change(test.periods[-2], test.periods[-1])
