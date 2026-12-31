"""Drives View, the window Vision opens for one camera, the way a person does: with the mouse, by what is on the screen.

Where its buttons are is worked out from the numbers View itself draws with (apps/vision: timeline_constants.h,
control_bar_renderer.cpp, and run_overlay in main.cpp). tests/test_view_window.py compares them with that source, so a
change there shows as a failing test and not as a click beside the button.
"""
from __future__ import annotations

import dataclasses
import json
import os
import pathlib
import re
import subprocess
import time
from collections.abc import Callable

from revere_harness import pattern, view_checks
from revere_harness.desk import Desk
from revere_harness.image import Picture, Rect

FONT = 14                       # the control block's font, in pixels
FRAME = FONT + 2 * 3            # a button: ImGui's text line and its padding above and below
TOP, ROW_GAP, BOTTOM = 6, 6, 6
TIMELINE = 2 * FONT
BAR = TOP + FRAME + ROW_GAP + TIMELINE + BOTTOM
LEFT_SHARE, WIDTH_SHARE = 0.04, 0.92
BUTTON, BUTTON_GAP = 80, 10
PLAYHEAD_WIDTH = 3
RANGE_S = 20 * 60               # what the timeline spans when View opens
CONTROLS_AWAY_S = 4.0           # they fade 3 s after the mouse last moved over the window
CONTROLS_THERE_S = 0.6          # and are back this long after it moved again
ASPECT = (16, 9)


@dataclasses.dataclass(frozen=True)
class Layout:
    """Where things are, on the screen, for a View window at `window`."""
    window: Rect

    @property
    def video(self) -> Rect:
        """Where the camera's picture is: as large as fits, in the middle."""
        scale = min(self.window.w / ASPECT[0], self.window.h / ASPECT[1])
        w, h = round(ASPECT[0] * scale), round(ASPECT[1] * scale)
        return Rect(self.window.x + (self.window.w - w) // 2, self.window.y + (self.window.h - h) // 2, w, h)

    @property
    def bar_top(self) -> int:
        return self.window.y + self.window.h - BAR

    @property
    def row(self) -> int:
        return self.bar_top + TOP + FRAME // 2

    @property
    def timeline(self) -> int:
        return self.bar_top + TOP + FRAME + ROW_GAP + TIMELINE // 2

    @property
    def left(self) -> float:
        return self.window.x + self.window.w * LEFT_SHARE

    @property
    def width(self) -> float:
        return self.window.w * WIDTH_SHARE

    @property
    def go_live(self) -> tuple[int, int]:
        return int(self.left + self.width - BUTTON / 2), self.row

    @property
    def play(self) -> tuple[int, int]:
        """Play, and Pause while recorded video plays."""
        return int(self.left + self.width - BUTTON - BUTTON_GAP - BUTTON / 2), self.row

    @property
    def outside(self) -> tuple[int, int]:
        return self.window.x + self.window.w + 20, self.window.y + self.window.h + 20

    def x_at(self, moment: float, end: float) -> int:
        """Where on the timeline a moment is when it ends at `end` (both in seconds since 1970)."""
        if not end - RANGE_S < moment < end:
            raise ValueError(f"{end - moment:.0f} s ago isn't on a timeline of {RANGE_S // 60} minutes")
        return round(self.left + (1 - (end - moment) / RANGE_S) * self.width) + PLAYHEAD_WIDTH // 2

    def moment_at(self, x: int, end: float) -> float:
        """The moment View takes from a click at x: a whole thousandth of the timeline."""
        inside = int(x - self.window.x) - PLAYHEAD_WIDTH // 2 - self.window.w * LEFT_SHARE
        thousandths = max(0, min(1000, int(inside / self.width * 1000)))
        return end - RANGE_S + RANGE_S * thousandths / 1000


def window_for(width: int, height: int, top: int = 0) -> Rect:
    """The largest View window, of the sizes the code strip reads well in, that leaves room beside it for the mouse."""
    for w, h in ((1280, 720), (960, 540)):
        if w + 40 <= width and top + h + 60 <= height:
            return Rect(10, top + 10, w, h)
    raise ValueError(f"a screen of {width}x{height} is too small for View and the mouse beside it")


class ViewWindow:
    def __init__(self, desk: Desk, program: pathlib.Path, data_dir: pathlib.Path, camera_id: str, log_path: pathlib.Path,
                 env: dict[str, str] | None = None, recorder: str = "127.0.0.1", syslog: pathlib.Path | None = None) -> None:
        """`data_dir` is the folder Vision keeps its settings in, on Windows its logs too, and finds the recorder's key in.
        `syslog` is where its log goes on Linux, among other programs'."""
        self.desk, self.program, self.data_dir, self.camera_id = desk, program, data_dir, camera_id
        self.recorder, self.log_path, self.env, self.syslog = recorder, log_path, env, syslog
        self.layout = Layout(window_for(desk.width, desk.height, desk.top))
        self.proc: subprocess.Popen | None = None
        self._end: float | None = None  # where the timeline ends since live was left; None while live
        self._chosen: int | None = None  # where on it the last click was
        # Makes sure that nothing else is over the picture; True when something had to be closed.
        self.uncover: Callable[[], bool] | None = None
        self.closed_by_x: bool | None = None    # after an Escape it didn't close with: whether it does when it's asked as its X asks

    def open(self) -> None:
        # View comes back where it was last time, so that says where it will be.
        config = self.data_dir / "config"
        config.mkdir(parents=True, exist_ok=True)
        w = self.layout.window
        safe = re.sub(r"[^A-Za-z0-9_-]", "_", self.camera_id)
        (config / f"overlay_{safe}.json").write_text(json.dumps({"x": w.x, "y": w.y, "w": w.w, "h": w.h, "pinned": False}))
        self.desk.move(*self.layout.outside)
        with open(self.log_path, "ab") as log:
            self.proc = subprocess.Popen([str(self.program), "--camera", self.camera_id, "--overlay", "--revere-ip", self.recorder],
                                         cwd=str(self.program.parent), env=self.env, stdout=log, stderr=log)
        self._end = None

    @property
    def running(self) -> bool:
        return self.proc is not None and self.proc.poll() is None

    def _approach(self, x: int, y: int) -> None:
        """Move the mouse beside a place among the controls and wait for them, as a person does. While they are away, View
        doesn't hear where the mouse is, and a button clicked right after they came back stays silent."""
        if self.uncover is not None:
            self.uncover()
        while True:
            self.desk.move(x - 8, y)
            time.sleep(CONTROLS_THERE_S)
            if self.uncover is None or not self.uncover():
                return

    def _click(self, x: int, y: int) -> float:
        """A click that went to View. Whether another window took it can't be known when one came just then, so that's an error:
        going on would blame View for what it was never told."""
        pressed = self.desk.click(x, y)
        if self.uncover is not None and self.uncover():
            raise RuntimeError("another window came over View during a click, so View may not have got it")
        return pressed

    def choose(self, moment: float) -> float:
        """Click the timeline at a moment. Returns the moment that View takes from it."""
        self._approach(self.layout.x_at(moment, time.time() if self._end is None else self._end), self.layout.timeline)
        # Following live, the timeline ends now and moves on once a second; from the first click on it stays.
        x = self.layout.x_at(moment, time.time() if self._end is None else self._end)
        pressed = self._click(x, self.layout.timeline)
        self._chosen = x
        if self._end is None:
            self._end = pressed
        return self.layout.moment_at(x, self._end)

    def play(self) -> float:
        """Press Play. Returns when."""
        self._approach(*self.layout.play)
        return self._click(*self.layout.play)

    def go_live(self, while_playing: bool = False) -> None:
        """Press Go live. First a click on the timeline, which stops what plays; `while_playing` leaves that out."""
        if self._end is not None:
            if not while_playing and self._chosen is not None:
                self._approach(self._chosen, self.layout.timeline)
                self._click(self._chosen, self.layout.timeline)
                time.sleep(1.0)
            self._approach(*self.layout.go_live)
            self._click(*self.layout.go_live)
            self._end = None

    def picture(self) -> Picture:
        """The screen with nothing over View. Looked at before and after, as a window can open in between."""
        if self.uncover is None:
            return self.desk.picture()
        self.uncover()
        while True:
            picture = self.desk.picture()
            if not self.uncover():
                return picture

    def look(self, sizes: dict[str, tuple[int, int]], count: int = 10, within: float = 2.0) -> tuple[list[view_checks.Shot], list[Picture]]:
        """Take the mouse away, wait until the controls are gone, and take a row of pictures."""
        self.desk.move(*self.layout.outside)
        time.sleep(CONTROLS_AWAY_S)
        seed = int(time.time())
        pictures = self.desk.burst(count, within, seed) if self.uncover is None else self.desk.burst(count, within, seed, self.picture)
        video = self.layout.video
        return [view_checks.shot(p, video, sizes) for p in pictures], pictures

    def wait_for_code(self, timeout: float) -> float | None:
        """Seconds until the window first shows a readable picture, or None."""
        started = time.monotonic()
        while time.monotonic() - started < timeout and self.running:
            if pattern.read(self.picture(), self.layout.video) is not None:
                return time.monotonic() - started
            time.sleep(0.2)
        return None

    def log(self) -> str:
        """What View wrote, from its own log files and what it printed."""
        parts = [f.read_text(encoding="utf-8", errors="replace") for f in sorted((self.data_dir / "logs").glob("vision_log_*"))]
        if self.syslog is not None and self.syslog.exists():
            lines = self.syslog.read_text(encoding="utf-8", errors="replace").splitlines()
            parts.append("\n".join(line for line in lines if " vision: " in line))
        if self.log_path.exists():
            parts.append(self.log_path.read_text(encoding="utf-8", errors="replace"))
        return "\n".join(parts)

    def press(self, key: str) -> None:
        """A key for View: a click into its picture first, so that the key goes there."""
        self._click(self.layout.window.x + self.layout.window.w // 2, self.layout.window.y + self.layout.window.h // 2)
        self.desk.key(key)

    def _ask_to_close(self, timeout: float) -> bool | None:
        """For the report only. None where the desktop can't ask a window."""
        ask = getattr(self.desk, "close_at", None)
        if ask is None:
            return None
        ask(self.layout.video.x + self.layout.video.w // 2, self.layout.video.y + self.layout.video.h // 2)
        try:
            self.proc.wait(timeout=timeout)
            return True
        except subprocess.TimeoutExpired:
            return False

    def close(self, timeout: float = 10.0) -> int | None:
        """Close it with the close button's key, as a person can. Returns its exit code, or None if it had to be ended."""
        self.closed_by_x = None
        if self.proc is None:
            return None
        if self.running:
            try:
                if self.uncover is not None:
                    self.uncover()
                self.press("Escape")
            except Exception:
                self.proc.kill()        # it couldn't be asked to close, and it must not stay
                self.proc.wait()
                raise
            try:
                return self.proc.wait(timeout=timeout)
            except subprocess.TimeoutExpired:
                self.closed_by_x = self._ask_to_close(timeout)
                self.proc.kill()
                self.proc.wait()
                return None
        return self.proc.returncode


def linux_home(home: pathlib.Path) -> pathlib.Path:
    """The folder Vision uses under a home folder on Linux (r_local_api_token::default_top_dir)."""
    return home / "Documents" / "revere" / "revere"


def linux_env(home: pathlib.Path, program: pathlib.Path, display: str) -> dict[str, str]:
    """View's environment on Linux: its own home, the virtual screen, no sound card, no graphics card."""
    env = dict(os.environ)
    env.update({
        "HOME": str(home), "XDG_DATA_HOME": str(home / ".local/share"), "XDG_CONFIG_HOME": str(home / ".config"), "XDG_CACHE_HOME": str(home / ".cache"),
        "DISPLAY": display, "SDL_VIDEODRIVER": "x11", "SDL_AUDIODRIVER": "dummy",
        "__GLX_VENDOR_LIBRARY_NAME": "mesa", "LIBGL_ALWAYS_SOFTWARE": "1", "GALLIUM_DRIVER": "llvmpipe", "LP_NUM_THREADS": "2", "CUDA_VISIBLE_DEVICES": "", "LIBVA_DRIVERS_PATH": "/nonexistent",
        "LD_LIBRARY_PATH": ":".join(p for p in (str(program.parent), os.environ.get("LD_LIBRARY_PATH", "")) if p),
    })
    # A desktop with an NVIDIA card asks every program for that card's own libraries, which can't draw on a virtual screen.
    for name in ("WAYLAND_DISPLAY", "LIBVA_DRIVER_NAME", "NVD_BACKEND", "GBM_BACKEND", "__EGL_VENDOR_LIBRARY_FILENAMES", "SDL_IM_MODULE"):
        env.pop(name, None)
    return env
