"""What a row of pictures of a video window proves: that it plays, live or the moment that was asked for, from the right
camera and stream, and with the whole picture right. No window and no recorder here, only pictures and times.

Every answer is a list of problems with a kind, empty when all is well. A picture that can't be read is a problem of its
own: an empty window has nothing wrong in it either.
"""
from __future__ import annotations

import dataclasses

from revere_harness import pattern
from revere_harness.image import Picture, Rect

UNREADABLE, STILL, BACKWARDS, PACE, NOT_LIVE, WRONG_MOMENT, WRONG_STREAM, WRONG_CAMERA, SMEARED = (
    "unreadable", "still", "backwards", "pace", "not live", "wrong moment", "wrong stream", "wrong camera", "smeared")

STILL_S = 0.9           # longer without a new picture is standing still; the camera sends 10 a second
LIVE_BEHIND_S = 3.0
LIVE_AHEAD_S = 0.3      # the camera and the screen have the same clock here


@dataclasses.dataclass(frozen=True)
class Problem:
    kind: str
    text: str

    def __str__(self) -> str:
        return f"{self.kind}: {self.text}"


@dataclasses.dataclass(frozen=True)
class Shot:
    taken_at: float                      # seconds since 1970
    reading: pattern.Reading | None
    match: pattern.Match | None

    @property
    def shows(self) -> float:
        """The camera's time in the picture, in seconds since 1970."""
        assert self.reading is not None
        return self.reading.seconds(self.taken_at)


@dataclasses.dataclass(frozen=True)
class Live:
    pass


@dataclasses.dataclass(frozen=True)
class Moment:
    """Recorded video: the moment that was chosen, when Play was pressed, and how far off the choice can be.

    `early`: playing may begin at the full picture before the moment, and the camera sends one every few seconds."""
    wanted: float
    pressed_at: float
    early: float
    late: float


def shot(picture: Picture, video: Rect, sizes: dict[str, tuple[int, int]]) -> Shot:
    """`sizes`: how large each stream's pictures are, by its name."""
    reading = pattern.read(picture, video)
    match = pattern.compare(picture, video, reading, sizes[reading.stream]) if reading is not None and reading.stream in sizes else None
    return Shot(picture.taken_at, reading, match)


def problems(shots: list[Shot], camera: int, stream: str, when: Live | Moment) -> list[Problem]:
    found: list[Problem] = []
    good = [s for s in shots if s.reading is not None]
    if len(good) < len(shots) or not shots:
        found.append(Problem(UNREADABLE, f"{len(shots) - len(good)} of {len(shots)} pictures show no readable code"))
    if len(good) < 2:
        return found

    cameras = sorted({s.reading.camera for s in good})
    if cameras != [camera]:
        found.append(Problem(WRONG_CAMERA, f"camera {', '.join(map(str, cameras))} instead of {camera}"))
    streams = sorted({s.reading.stream for s in good})
    if streams != [stream]:
        found.append(Problem(WRONG_STREAM, f"the {' and '.join(streams)} stream instead of {stream}"))

    found += _movement(good)
    found += _time(good, when)

    smeared = [s for s in good if s.match is None or not s.match.good]
    if smeared:
        found.append(Problem(SMEARED, f"{len(smeared)} of {len(good)} pictures aren't as the camera sent them, the first: {smeared[0].match}"))
    return found


def _movement(good: list[Shot]) -> list[Problem]:
    found = []
    longest, since = 0.0, good[0]
    back = 0
    for before, after in zip(good, good[1:]):
        if after.reading.tick != before.reading.tick:
            since = after
        longest = max(longest, after.taken_at - since.taken_at)
        if after.shows < before.shows:
            back += 1
    if longest > STILL_S:
        found.append(Problem(STILL, f"the picture stands still for {longest:.1f} s"))
    if back:
        found.append(Problem(BACKWARDS, f"the time goes back {back} times"))
    if not found:
        screen, shown = good[-1].taken_at - good[0].taken_at, good[-1].shows - good[0].shows
        if screen > 0 and not 0.6 <= shown / screen <= 1.5:
            found.append(Problem(PACE, f"{shown:.1f} s of video in {screen:.1f} s"))
    return found


def _time(good: list[Shot], when: Live | Moment) -> list[Problem]:
    if isinstance(when, Live):
        behind = [s.taken_at - s.shows for s in good]
        if max(behind) > LIVE_BEHIND_S or min(behind) < -LIVE_AHEAD_S:
            return [Problem(NOT_LIVE, f"the picture is {min(behind):.1f} to {max(behind):.1f} s behind")]
        return []
    first = good[0]
    low = when.wanted - when.early
    high = when.wanted + when.late + max(0.0, first.taken_at - when.pressed_at)
    if not low <= first.shows <= high:
        off = first.shows - when.wanted
        return [Problem(WRONG_MOMENT, f"it shows video from {abs(off):.1f} s {'after' if off > 0 else 'before'} the chosen moment")]
    return []


def kinds(found: list[Problem]) -> set[str]:
    return {p.kind for p in found}


def text(found: list[Problem]) -> str:
    return "; ".join(map(str, found)) or "no problem"
