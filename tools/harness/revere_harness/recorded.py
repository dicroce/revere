"""What the recorder really has on its disk, picture by picture, rather than what it says it is doing."""
from __future__ import annotations

import dataclasses
import struct
import subprocess
from datetime import datetime, timedelta, timezone

from revere_harness import pattern, view_checks
from revere_harness.api import Api, ApiError, iso
from revere_harness.image import Rect, from_ppm

FFMPEG = "ffmpeg"               # where it is on this computer
PIECE = timedelta(seconds=20)
EPOCH = datetime(1970, 1, 1, tzinfo=timezone.utc)


def blob_tree(data: bytes) -> object:
    """A blob tree, as /video answers with it (libs/r_utils, r_blob_tree.cpp): maps, lists and bytes, big-endian."""
    at = 8  # version and flags

    def read() -> object:
        nonlocal at
        kind, count = data[at], struct.unpack_from(">I", data, at + 1)[0]
        at += 5
        if kind == 0:
            out = {}
            for _ in range(count):
                length = struct.unpack_from(">H", data, at)[0]
                name = data[at + 2:at + 2 + length].decode()
                at += 2 + length
                out[name] = read()
            return out
        if kind == 1:
            return [read() for _ in range(count)]
        leaf = data[at:at + count]
        at += count
        return leaf

    return read()


def _text(leaf: object) -> str:
    return leaf.rstrip(b"\0").decode("utf-8", "replace") if isinstance(leaf, bytes) else str(leaf)


def _when(leaf: object) -> datetime:
    """A frame's time: milliseconds since 1970, as text."""
    return EPOCH + timedelta(milliseconds=int(_text(leaf)))


def picture_times(api: Api, camera_id: str, start: datetime, end: datetime) -> list[datetime]:
    """The time of every recorded picture from start to end."""
    out: list[datetime] = []
    at = start
    while at < end:
        until = min(at + PIECE, end)
        status, body = api.request("GET", "/video", query={"camera_id": camera_id, "start_time": iso(at), "end_time": iso(until)}, timeout=60.0)
        if status == 200:
            tree = blob_tree(body)
            frames = tree.get("frames", []) if isinstance(tree, dict) else []
            out += [_when(f["ts"]) for f in frames if _text(f["stream_id"]) != "1"]  # 1 is the sound
        elif status != 404:
            raise ApiError(status, body[:200].decode("utf-8", "replace"))
        at = until
    # A piece begins at the full picture before it, so pieces overlap.
    return sorted(t for t in set(out) if start <= t <= end)


@dataclasses.dataclass(frozen=True)
class Gap:
    start: datetime
    seconds: float


def longest_gap(times: list[datetime], start: datetime, end: datetime) -> Gap:
    """The longest stretch without a picture, also from the start to the first one and from the last one to the end."""
    marks = [start, *times, end]
    longest = max(range(len(marks) - 1), key=lambda i: marks[i + 1] - marks[i])
    return Gap(marks[longest], (marks[longest + 1] - marks[longest]).total_seconds())


def still(api: Api, camera_id: str, at: datetime, width: int = 1280) -> view_checks.Shot:
    """The recording's own picture of a moment, decoded by the recorder, without View."""
    height = width * 9 // 16
    status, jpeg = api.request("GET", "/jpg", query={"camera_id": camera_id, "start_time": iso(at), "width": width, "height": height}, timeout=30.0)
    if status != 200:
        raise ApiError(status, jpeg[:200].decode("utf-8", "replace"))
    done = subprocess.run([FFMPEG, "-nostdin", "-v", "error", "-f", "mjpeg", "-i", "pipe:0", "-frames:v", "1", "-f", "image2pipe", "-c:v", "ppm", "pipe:1"],
                          input=jpeg, capture_output=True, timeout=30)
    picture = from_ppm(done.stdout, at.replace(tzinfo=at.tzinfo or timezone.utc).timestamp())
    reading = pattern.read(picture, Rect(0, 0, picture.width, picture.height))
    return view_checks.Shot(picture.taken_at, reading, None)
