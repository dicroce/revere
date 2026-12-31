"""Which tone is in a piece of sound: a simulated camera sends one, so silence, noise and somebody else's sound can be told from it."""
from __future__ import annotations

import array
import math
import sys

TONE_HZ = 880
QUIET = 50                      # of 32767: nobody hears it
LOUD = 1000                     # the camera's tone is about 4000
MOSTLY = 0.8                    # how much of the sound has to be the tone


def samples(data: bytes) -> array.array:
    """Raw sound of 16 bits, the low byte first."""
    values = array.array("h", data[:len(data) // 2 * 2])
    if sys.byteorder == "big":
        values.byteswap()
    return values


def loudest(values: array.array) -> int:
    return max(map(abs, values), default=0)


def share(values: array.array, rate: int, tone: int = TONE_HZ) -> float:
    """How much of the sound's energy is that tone, 0 to 1. Exact for whole tenths of a second."""
    energy = sum(v * v for v in values)
    if not energy:
        return 0.0
    turn = 2 * math.pi * tone / rate
    a = sum(v * math.cos(turn * i) for i, v in enumerate(values))
    b = sum(v * math.sin(turn * i) for i, v in enumerate(values))
    return min(1.0, 2 * (a * a + b * b) / (len(values) * energy))


def seconds_with_tone(values: array.array, rate: int, tone: int = TONE_HZ) -> list[bool]:
    """For every whole second, whether the tone is in it, and loud enough to hear."""
    # Looked at a tenth of a second at a time: a player that leaves out a moment to keep up shifts the tone, and it's still there.
    short = rate // 10
    there = [loudest(p) >= LOUD and share(p, rate, tone) >= MOSTLY for p in (values[i:i + short] for i in range(0, len(values) - short + 1, short))]
    return [sum(there[i:i + 10]) >= 8 for i in range(0, len(there) - 9, 10)]
