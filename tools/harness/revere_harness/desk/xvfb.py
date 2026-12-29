"""A virtual screen on Linux: Xvfb, whose screen is a file that can simply be read, and the mouse through XTEST."""
from __future__ import annotations

import ctypes
import mmap
import os
import pathlib
import shutil
import subprocess
import time

from revere_harness.desk import Desk, DeskError
from revere_harness.image import Picture, from_xwd

# Xvfb from a folder instead of the system's, for a computer where it isn't installed.
XVFB_ENV = "REVERE_HARNESS_XVFB"


SOCKETS = pathlib.Path("/tmp/.X11-unix")
NUMBERS = range(200, 300)


def free_number() -> int:
    """A display number nobody uses: no socket, no lock file. Far from the low ones, which desktops take."""
    for number in NUMBERS:
        if not (SOCKETS / f"X{number}").exists() and not (SOCKETS.parent / f".X{number}-lock").exists():
            return number
    raise DeskError(f"no free display number from {NUMBERS.start} to {NUMBERS.stop - 1}")


def find_xvfb() -> str | None:
    return os.environ.get(XVFB_ENV) or shutil.which("Xvfb")


class XvfbDesk(Desk):
    def __init__(self, work_dir: pathlib.Path, width: int = 1400, height: int = 900) -> None:
        self.width, self.height = width, height
        self.work_dir = work_dir
        self.display_name = ""
        self.proc: subprocess.Popen | None = None
        self._screen: mmap.mmap | None = None
        self._x11 = self._xtst = self._display = None

    def start(self, timeout: float = 15.0) -> None:
        program = find_xvfb()
        if program is None:
            raise DeskError(f"Xvfb isn't installed (package xvfb, or xorg-server-xvfb on Arch); {XVFB_ENV} can name the program")
        self.work_dir.mkdir(parents=True, exist_ok=True)
        number = free_number()
        self.display_name = f":{number}"
        with open(self.work_dir / "xvfb.log", "w", encoding="utf-8") as log:
            # A number of its own, never -displayfd: with that, Xvfb takes no lock file, tries :0 first, and removes the
            # socket of a desktop that is running there.
            self.proc = subprocess.Popen(
                [program, self.display_name, "-screen", "0", f"{self.width}x{self.height}x24", "-fbdir", str(self.work_dir),
                 "-nolisten", "tcp", "-noreset", "+extension", "GLX"],
                stdout=log, stderr=log)
        deadline = time.monotonic() + timeout
        while not (SOCKETS / f"X{number}").exists():
            if self.proc.poll() is not None or time.monotonic() > deadline:
                self.close()
                raise DeskError(f"Xvfb didn't start; see {self.work_dir / 'xvfb.log'}")
            time.sleep(0.05)
        # The socket is there before the screen is. It answers once the screen's file is there too.
        self._connect()
        with open(self.work_dir / "Xvfb_screen0", "rb") as f:
            self._screen = mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ)
        self.move(self.width - 2, self.height - 2)

    def _connect(self) -> None:
        self._x11, self._xtst = ctypes.CDLL("libX11.so.6"), ctypes.CDLL("libXtst.so.6")
        self._x11.XOpenDisplay.restype = ctypes.c_void_p
        self._x11.XOpenDisplay.argtypes = [ctypes.c_char_p]
        self._x11.XSync.argtypes = [ctypes.c_void_p, ctypes.c_int]
        self._x11.XCloseDisplay.argtypes = [ctypes.c_void_p]
        self._x11.XStringToKeysym.argtypes = [ctypes.c_char_p]
        self._x11.XStringToKeysym.restype = ctypes.c_ulong
        self._x11.XKeysymToKeycode.argtypes = [ctypes.c_void_p, ctypes.c_ulong]
        self._x11.XKeysymToKeycode.restype = ctypes.c_ubyte
        self._x11.XDisplayWidth.argtypes = self._x11.XDisplayHeight.argtypes = [ctypes.c_void_p, ctypes.c_int]
        self._xtst.XTestFakeMotionEvent.argtypes = [ctypes.c_void_p, ctypes.c_int, ctypes.c_int, ctypes.c_int, ctypes.c_ulong]
        self._xtst.XTestFakeButtonEvent.argtypes = [ctypes.c_void_p, ctypes.c_uint, ctypes.c_int, ctypes.c_ulong]
        self._xtst.XTestFakeKeyEvent.argtypes = [ctypes.c_void_p, ctypes.c_uint, ctypes.c_int, ctypes.c_ulong]
        self._display = self._x11.XOpenDisplay(self.display_name.encode())
        if not self._display:
            raise DeskError(f"no connection to the virtual screen {self.display_name}")
        size = self._x11.XDisplayWidth(self._display, 0), self._x11.XDisplayHeight(self._display, 0)
        if size != (self.width, self.height):
            # Whoever's screen that is, no mouse is moved there.
            self._x11.XCloseDisplay(self._display)
            self._display = None
            raise DeskError(f"{self.display_name} is another screen, of {size[0]}x{size[1]}")

    def picture(self) -> Picture:
        # A program may be drawing while the screen is copied, which would give half of one picture and half of the next.
        # So it's copied until two copies in a row are the same.
        if self._screen is None:
            raise DeskError("the virtual screen isn't running")
        before, taken = self._screen[:], time.time()
        for _ in range(12):
            again, now = self._screen[:], time.time()
            if again == before:
                break
            before, taken = again, now
        return from_xwd(before, taken)

    def move(self, x: int, y: int) -> None:
        self._xtst.XTestFakeMotionEvent(self._display, -1, x, y, 0)
        self._x11.XSync(self._display, 0)

    def button(self, down: bool) -> None:
        self._xtst.XTestFakeButtonEvent(self._display, 1, int(down), 0)
        self._x11.XSync(self._display, 0)

    def key(self, name: str) -> None:
        code = self._x11.XKeysymToKeycode(self._display, self._x11.XStringToKeysym(name.encode()))
        if not code:
            raise DeskError(f"no key named {name!r}")
        for down in (1, 0):
            self._xtst.XTestFakeKeyEvent(self._display, code, down, 0)
            self._x11.XSync(self._display, 0)
            time.sleep(0.1)

    def close(self) -> None:
        if self._display:
            self._x11.XCloseDisplay(self._display)
            self._display = None
        if self._screen is not None:
            self._screen.close()
            self._screen = None
        if self.proc is not None and self.proc.poll() is None:
            self.proc.terminate()
            try:
                self.proc.wait(timeout=5.0)
            except subprocess.TimeoutExpired:
                self.proc.kill()
                self.proc.wait()
