"""A screen, a mouse and a keyboard for a test, whichever computer they are on.

Two kinds: a virtual screen on Linux (xvfb.py), and the desktop the test itself runs on in Windows and on a Mac (windows.py, mac.py).
"""
from __future__ import annotations

import abc
import random
import time
from collections.abc import Callable

from revere_harness.image import Picture


class DeskError(RuntimeError):
    pass


class Desk(abc.ABC):
    width: int
    height: int
    # How much of the top belongs to the system, which draws over every window there.
    top: int = 0

    @abc.abstractmethod
    def picture(self) -> Picture:
        """The whole screen now, with the time it was taken."""

    @abc.abstractmethod
    def move(self, x: int, y: int) -> None: ...

    @abc.abstractmethod
    def button(self, down: bool) -> None:
        """The left mouse button."""

    @abc.abstractmethod
    def key(self, name: str) -> None:
        """Press and release one key: a letter, a digit, or "Escape", "Return", "Tab"."""

    def close(self) -> None:
        pass

    def click(self, x: int, y: int) -> float:
        """Move there and click, slowly enough for a program that looks at the mouse once per picture it draws. Returns
        the time of the press."""
        if not (0 <= x < self.width and 0 <= y < self.height):
            raise DeskError(f"a click at {x},{y} is outside the screen of {self.width}x{self.height}")
        self.move(x, y)
        time.sleep(0.25)
        pressed = time.time()
        self.button(True)
        time.sleep(0.15)
        self.button(False)
        time.sleep(0.1)
        return pressed

    def burst(self, count: int = 10, within: float = 2.0, seed: int = 1, take: Callable[[], Picture] | None = None) -> list[Picture]:
        """Pictures at uneven intervals: at even ones, video that only shows every tenth picture could look right. `take`
        takes each of them, in place of picture()."""
        started = time.monotonic()
        out = []
        for at in uneven(count, within, seed):
            time.sleep(max(0.0, started + at - time.monotonic()))
            out.append((take or self.picture)())
        return out


def uneven(count: int, within: float, seed: int) -> list[float]:
    """`count` moments from 0 to `within`, none closer than half the even distance, the same for the same seed."""
    if count < 2:
        return [0.0] * count
    chance = random.Random(seed)
    even = within / (count - 1)
    return [0.0] + [i * even + chance.uniform(-0.25, 0.25) * even for i in range(1, count - 1)] + [within]
