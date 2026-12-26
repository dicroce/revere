"""The desktop the test itself runs on, on a Mac: its pictures from macOS's own screencapture, the mouse and keyboard as events.

macOS has to allow both for the program that started this; GitHub's machines do so in advance. Loaded only on a Mac.
Everything is in points, as windows are placed there: a picture with more pixels is made smaller."""
from __future__ import annotations

import ctypes
import pathlib
import subprocess
import time

from revere_harness.desk import Desk, DeskError, uneven
from revere_harness.image import Picture

FRAMEWORK = "/System/Library/Frameworks/ApplicationServices.framework/ApplicationServices"
LEFT_DOWN, LEFT_UP, MOVED = 1, 2, 5
KEYS = {"Return": 36, "Tab": 48, "Escape": 53}


class _Point(ctypes.Structure):
    _fields_ = [("x", ctypes.c_double), ("y", ctypes.c_double)]


class _Rect(ctypes.Structure):
    _fields_ = [("x", ctypes.c_double), ("y", ctypes.c_double), ("width", ctypes.c_double), ("height", ctypes.c_double)]


class MacDesk(Desk):
    # The menu bar lies over every window.
    top = 50

    def __init__(self, work_dir: pathlib.Path, ffmpeg: str) -> None:
        self.work_dir, self.ffmpeg = work_dir, ffmpeg
        self.work_dir.mkdir(parents=True, exist_ok=True)
        self._lib = ctypes.CDLL(FRAMEWORK)
        for name, result, arguments in (
                ("CGMainDisplayID", ctypes.c_uint32, []),
                ("CGDisplayBounds", _Rect, [ctypes.c_uint32]),
                ("AXIsProcessTrusted", ctypes.c_bool, []),
                ("CGEventCreateMouseEvent", ctypes.c_void_p, [ctypes.c_void_p, ctypes.c_uint32, _Point, ctypes.c_uint32]),
                ("CGEventCreateKeyboardEvent", ctypes.c_void_p, [ctypes.c_void_p, ctypes.c_uint16, ctypes.c_bool]),
                ("CGEventPost", None, [ctypes.c_uint32, ctypes.c_void_p]),
                ("CFRelease", None, [ctypes.c_void_p])):
            function = getattr(self._lib, name)
            function.restype, function.argtypes = result, arguments
        bounds = self._lib.CGDisplayBounds(self._lib.CGMainDisplayID())
        self.width, self.height = int(bounds.width), int(bounds.height)
        if self.width <= 0 or self.height <= 0:
            raise DeskError("this program has no desktop to look at")
        if not self._lib.AXIsProcessTrusted():
            raise DeskError("macOS doesn't let this program use the mouse and the keyboard")
        self._at = _Point(0.0, 0.0)

    def _shoot(self, file: pathlib.Path) -> float:
        """Returns the time in the middle: screencapture doesn't say when exactly it looked."""
        before = time.time()
        done = subprocess.run(["screencapture", "-x", "-t", "png", str(file)], capture_output=True, text=True, timeout=30)
        if done.returncode != 0 or not file.is_file():
            raise DeskError(f"macOS refused a picture of the screen: {done.stderr.strip()[:300]}")
        return (before + time.time()) / 2

    def _read(self, file: pathlib.Path, taken: float) -> Picture:
        done = subprocess.run([self.ffmpeg, "-nostdin", "-v", "error", "-i", str(file), "-frames:v", "1", "-vf", f"scale={self.width}:{self.height}:flags=area",
                               "-f", "rawvideo", "-pix_fmt", "bgr0", "pipe:1"], capture_output=True, timeout=60)
        if done.returncode != 0:
            raise DeskError(f"the picture of the screen can't be read: {done.stderr.decode(errors='replace').strip()[:300]}")
        file.unlink()
        return Picture(self.width, self.height, done.stdout, "BGRX", taken_at=taken)

    def picture(self) -> Picture:
        file = self.work_dir / "screen.png"
        return self._read(file, self._shoot(file))

    def burst(self, count: int = 10, within: float = 2.0, seed: int = 1) -> list[Picture]:
        # First all pictures and then the reading of them, which would take the time between two.
        started = time.monotonic()
        taken = []
        for i, at in enumerate(uneven(count, within, seed)):
            time.sleep(max(0.0, started + at - time.monotonic()))
            file = self.work_dir / f"burst-{i}.png"
            taken.append((file, self._shoot(file)))
        return [self._read(*one) for one in taken]

    def _post(self, event: int | None) -> None:
        if not event:
            raise DeskError("macOS made no mouse or keyboard event")
        self._lib.CGEventPost(0, event)
        self._lib.CFRelease(event)

    def _mouse(self, kind: int) -> None:
        self._post(self._lib.CGEventCreateMouseEvent(None, kind, self._at, 0))

    def move(self, x: int, y: int) -> None:
        self._at = _Point(float(x), float(y))
        self._mouse(MOVED)

    def button(self, down: bool) -> None:
        self._mouse(LEFT_DOWN if down else LEFT_UP)

    def key(self, name: str) -> None:
        if name not in KEYS:
            raise DeskError(f"no key named {name!r}")
        for down in (True, False):
            self._post(self._lib.CGEventCreateKeyboardEvent(None, KEYS[name], down))
            time.sleep(0.1)
