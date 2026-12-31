"""An export, from the request that Vision's "Finish export" sends to what is really in the file."""
from __future__ import annotations

import dataclasses
import pathlib
import subprocess
import time
from datetime import datetime

from revere_harness import pattern, recorded, sound
from revere_harness.api import Api, iso
from revere_harness.image import Rect, from_ppm

READY_S = 120.0
RATE = 8000                     # what the file's sound is read at
ENDS_S = 5.0                    # how much may be missing at either end: a file begins and ends with whole pictures
WIDTH, HEIGHT = 1280, 720


def ask(api: Api, camera_id: str, start: datetime, end: datetime, to: pathlib.Path) -> float:
    """Export a stretch into a file here. Returns the seconds it took."""
    started = time.monotonic()
    job = api.get_json("/export", camera_id=camera_id, start_time=iso(start), end_time=iso(end), file_name=to.name)["id"]
    while True:
        state = api.get_json("/export_progress", id=job)
        if state["failed"]:
            raise RuntimeError(f"Revere says the export failed, at {state['percent_complete']} %")
        if state["percent_complete"] >= 100:
            break
        if time.monotonic() - started > READY_S:
            raise RuntimeError(f"the export is at {state['percent_complete']} % after {READY_S:.0f} s")
        time.sleep(0.5)
    took = time.monotonic() - started
    status, body = api.request("GET", "/export_download", query={"id": job}, timeout=120.0)
    if status != 200 or not body:
        raise RuntimeError(f"the file can't be fetched: answer {status}, {len(body)} bytes")
    to.write_bytes(body)
    return took


def _read(file: pathlib.Path, *how: str) -> tuple[bytes, str]:
    done = subprocess.run([recorded.FFMPEG, "-nostdin", "-v", "error", "-i", str(file), *how, "pipe:1"], capture_output=True, timeout=120)
    return done.stdout, done.stderr.decode("utf-8", "replace").strip()


@dataclasses.dataclass(frozen=True)
class Content:
    looked: int                 # pictures, one for each second of the file
    shows: list[float]          # the camera's time in those that can be read, in seconds since 1970
    cameras: set[int]
    tone: list[bool]            # for each second of its sound

    def __str__(self) -> str:
        span = f", {self.shows[-1] - self.shows[0]:.0f} s from the first to the last" if self.shows else ""
        return f"{len(self.shows)} of {self.looked} pictures readable{span}; the tone in {sum(self.tone)} of {len(self.tone)} s of sound"


def content(file: pathlib.Path, near: float) -> Content:
    """Play the file with another program than Revere."""
    # One picture for each second it plays: a picture that stands still, or a hole, is then the same picture again.
    pictures, _ = _read(file, "-map", "0:v:0", "-vf", f"fps=1,scale={WIDTH}:{HEIGHT}", "-f", "image2pipe", "-c:v", "ppm")
    size = len(b"P6\n%d %d\n255\n" % (WIDTH, HEIGHT)) + WIDTH * HEIGHT * 3
    looks = [from_ppm(pictures[i:i + size], near) for i in range(0, len(pictures) - size + 1, size)]
    readings = [r for r in (pattern.read(p, Rect(0, 0, p.width, p.height)) for p in looks) if r is not None]
    raw, _ = _read(file, "-map", "0:a:0", "-ac", "1", "-ar", str(RATE), "-f", "s16le")
    return Content(len(looks), [r.seconds(near) for r in readings], {r.camera for r in readings}, sound.seconds_with_tone(sound.samples(raw), RATE))


def problems(found: Content, camera: int, start: float, end: float) -> list[str]:
    """What is wrong with an export of that stretch, [] when nothing is."""
    if len(found.shows) < 2:
        return [f"no moving picture: {found}"]
    out = []
    if len(found.shows) < found.looked:
        out.append(f"{found.looked - len(found.shows)} of {found.looked} pictures can't be read")
    if found.cameras != {camera}:
        out.append(f"it shows camera {sorted(found.cameras)} instead of {camera}")
    steps = [b - a for a, b in zip(found.shows, found.shows[1:])]
    if wrong := [s for s in steps if not 0.5 <= s <= 1.5]:
        out.append(f"the picture doesn't go on evenly: {', '.join(f'{s:+.1f}' for s in wrong[:5])} s from one second of the file to the next")
    if abs(found.shows[0] - start) > ENDS_S or abs(found.shows[-1] - end) > ENDS_S:
        out.append(f"it goes from {found.shows[0] - start:+.1f} s to {found.shows[-1] - end:+.1f} s, against what was asked for")
    if not any(found.tone):
        out.append("there is no sound of the camera in it")
    elif sum(found.tone) < end - start - ENDS_S:
        out.append(f"the camera's sound is in only {sum(found.tone)} of {end - start:.0f} s")
    return out
