"""Checks on a camera's thumbnail strip as /thumbnails and /jpg serve it: pure functions over what was read, so the
suite's steps stay short and the rules are tested without a recorder."""
from __future__ import annotations

from datetime import datetime, timedelta

# A picture is kept every this many seconds (r_storage THUMB_INTERVAL_S).
THUMB_INTERVAL_S = 20
# The most pictures one /thumbnails answer holds (r_storage THUMB_READ_MAX).
THUMB_READ_MAX = 600


def strip_problem_after_growth(before: list[datetime], after: list[datetime]) -> str | None:
    """New frames extend the strip: its newest picture is later, and the ones read before are still there."""
    if not before:
        return "nothing was in the strip to grow from"
    if not after or after[-1] <= before[-1]:
        return f"the newest picture did not move on from {before[-1]}"
    missing = [at for at in before if at not in set(after)]
    if missing:
        return f"{len(missing)} earlier pictures are gone, the first from {missing[0]}"
    return None


def bodies_problem(label: str, results: list[tuple[int, bytes]]) -> str | None:
    """Requests asked together for the same thing get the same answer: all 200, none empty, byte for byte alike."""
    bad = [status for status, _ in results if status != 200]
    if bad:
        return f"{label}: {len(bad)} of {len(results)} answered {bad[0]}"
    if any(not body for _, body in results):
        return f"{label}: an answer was empty"
    if len({body for _, body in results}) != 1:
        return f"{label}: {len({body for _, body in results})} different answers to the same request"
    return None


def pictures_in_gap(times: list[datetime], gap_start: datetime, gap_end: datetime,
                    slack_s: float = THUMB_INTERVAL_S) -> list[datetime]:
    """The pictures kept from inside a gap in the recording. A picture is of the newest key frame, so one may be dated
    up to slack_s inside either edge; none further in."""
    slack = timedelta(seconds=slack_s)
    return [at for at in times if gap_start + slack < at < gap_end - slack]


def span_problem(times: list[datetime], cap: int = THUMB_READ_MAX) -> str | None:
    """A span longer than one answer holds: at most `cap` pictures, in rising time, no picture twice."""
    if len(times) > cap:
        return f"{len(times)} pictures in one answer, over the cap of {cap}"
    if times != sorted(set(times)):
        return "the pictures are not in rising order, or one is repeated"
    return None
