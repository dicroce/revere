"""A picture with a code in it: what a simulated camera sends when a test has to know exactly what it is looking at.

Every picture is worked out from three things only: which camera, which of its streams, and the time to the tenth of a
second. A strip of large black and white squares says all three, with a check number, so a program can read them from a
picture of the screen. The rest of the picture moves with the time too. So once the strip is read, the whole picture that
the camera sent at that moment is known and can be compared: a strip that is right in a smeared picture is still a fault.

Plain Python with nothing to install, because the same file runs beside the camera on Linux and on a Windows machine.

From top to bottom, in eight equal bands:
  0 blocks    1 the strip    2 blocks    3 blocks    4 the same as text, for people    5 blocks    6 four colours    7 blocks
"""
from __future__ import annotations

import dataclasses
import functools
import time

from revere_harness.image import Picture, Rect

TICKS_PER_SECOND = 10
TIME_BITS = 24                  # tenths of a second; starts again after 19 days
CAMERA_BITS = 3
STREAMS = ("main", "sub")
CELLS = 40                      # the strip's squares: white, black, 36 of code, black, white
BANDS = 8
STRIP_BAND, TEXT_BAND, COLOUR_BAND = 1, 4, 6
BLOCK_BANDS = (0, 2, 3, 5, 7)

BLOCKS_ACROSS = 40
BLOCK_PERIOD = 97               # blocks until a band's row repeats: more than two screens
STEPS_PER_BLOCK = 8
LEVELS = (40, 80, 120, 160, 200)  # brightness of the blocks (Y of 16 to 235), far enough apart to tell after encoding
SPEEDS = {0: 1, 2: -2, 3: 3, 5: -1, 7: 2}  # steps a tenth of a second, per band; below 0 is to the left
BLACK, WHITE = 16, 235
COLOUR_GROUND = 60

# Name, first column of 40, and the colour as Y, Cb, Cr.
COLOURS = (("red", 6, (81, 90, 240)), ("green", 14, (145, 54, 34)), ("blue", 22, (41, 240, 110)), ("yellow", 30, (210, 16, 146)))
COLOUR_WIDTH = 4

# 5 x 7 letters, a number per row, for what the text band says.
FONT = {
    "0": (14, 17, 19, 21, 25, 17, 14), "1": (4, 12, 4, 4, 4, 4, 14), "2": (14, 17, 1, 2, 4, 8, 31),
    "3": (31, 2, 4, 2, 1, 17, 14), "4": (2, 6, 10, 18, 31, 2, 2), "5": (31, 16, 30, 1, 1, 17, 14),
    "6": (6, 8, 16, 30, 17, 17, 14), "7": (31, 1, 2, 4, 8, 8, 8), "8": (14, 17, 17, 14, 17, 17, 14),
    "9": (14, 17, 17, 15, 1, 2, 12), ":": (0, 12, 12, 0, 12, 12, 0), ".": (0, 0, 0, 0, 0, 12, 12),
    " ": (0, 0, 0, 0, 0, 0, 0), "A": (14, 17, 17, 31, 17, 17, 17), "B": (30, 17, 17, 30, 17, 17, 30),
    "C": (14, 17, 16, 16, 16, 17, 14), "I": (14, 4, 4, 4, 4, 4, 14), "M": (17, 27, 21, 21, 17, 17, 17),
    "N": (17, 25, 21, 19, 17, 17, 17), "S": (15, 16, 16, 14, 1, 1, 30), "T": (31, 4, 4, 4, 4, 4, 4),
    "U": (17, 17, 17, 17, 17, 17, 14),
}
FONT_COLUMNS, FONT_ROWS = 6, 7


def tick_at(seconds: float | None = None) -> int:
    """The time (seconds since 1970, or now) in whole tenths of a second."""
    return int((time.time() if seconds is None else seconds) * TICKS_PER_SECOND)


def band_edge(band: int, height: int) -> int:
    """Where a band begins, in lines. Always even, as the colour planes have half the lines."""
    return 2 * (band * height // (2 * BANDS))


# --- The strip ---------------------------------------------------------------------------------------------------------

def _check_number(payload: int) -> int:
    crc = 0xFF
    for byte in payload.to_bytes(4, "big"):
        crc ^= byte
        for _ in range(8):
            crc = ((crc << 1) ^ 0x07) & 0xFF if crc & 0x80 else (crc << 1) & 0xFF
    return crc


def strip_cells(camera: int, stream: str, tick: int) -> list[int]:
    """The strip's squares from left to right, 1 for white."""
    if not 0 <= camera < 1 << CAMERA_BITS:
        raise ValueError(f"the strip has room for cameras 0 to {(1 << CAMERA_BITS) - 1}, not {camera}")
    payload = ((tick % (1 << TIME_BITS)) << (CAMERA_BITS + 1)) | (camera << 1) | STREAMS.index(stream)
    code = (payload << 8) | _check_number(payload)
    bits = TIME_BITS + CAMERA_BITS + 1 + 8
    return [1, 0] + [(code >> (bits - 1 - i)) & 1 for i in range(bits)] + [0, 1]


@dataclasses.dataclass(frozen=True)
class Reading:
    """What a strip says."""
    camera: int
    stream: str
    tick: int  # as in the strip: it starts again after 19 days

    def seconds(self, near: float) -> float:
        """The strip's time in seconds since 1970: the one closest to `near`, as the strip leaves out the days."""
        span = 1 << TIME_BITS
        middle = tick_at(near)
        return (middle + (self.tick - middle + span // 2) % span - span // 2) / TICKS_PER_SECOND


def parse_cells(cells: list[int]) -> Reading | None:
    """The reading of 40 squares, or None when they aren't a strip or its check number is wrong."""
    if len(cells) != CELLS or cells[:2] != [1, 0] or cells[-2:] != [0, 1]:
        return None
    code = 0
    for bit in cells[2:-2]:
        code = code << 1 | bit
    payload, check = code >> 8, code & 0xFF
    if _check_number(payload) != check:
        return None
    return Reading(camera=(payload >> 1) & ((1 << CAMERA_BITS) - 1), stream=STREAMS[payload & 1], tick=payload >> (CAMERA_BITS + 1))


# --- The blocks --------------------------------------------------------------------------------------------------------

@functools.lru_cache(maxsize=256)
def _levels(camera: int, band: int) -> tuple[int, ...]:
    """The brightness of a band's blocks. Neighbours always differ, also where the row starts again."""
    state = (camera * BANDS + band) * 7919 + 1
    out = [0]
    for i in range(1, BLOCK_PERIOD):
        state = (state * 1103515245 + 12345) & 0x7FFFFFFF
        step = 1 + (state >> 16) % (len(LEVELS) - 1)
        level = (out[-1] + step) % len(LEVELS)
        if i == BLOCK_PERIOD - 1 and level == out[0]:
            level = next(n for n in range(len(LEVELS)) if n not in (out[-1], out[0]))
        out.append(level)
    return tuple(LEVELS[n] for n in out)


def _offset(band: int, tick: int, width: int) -> int:
    """How many pixels a band's row has moved at a time."""
    # From the time as the strip has it, so that whoever reads the strip gets the same place.
    steps = tick % (1 << TIME_BITS) * SPEEDS[band] % (BLOCK_PERIOD * STEPS_PER_BLOCK)
    return steps * (width // BLOCKS_ACROSS) // STEPS_PER_BLOCK


def block_level(camera: int, band: int, tick: int, x: float, width: int) -> tuple[int, float]:
    """The brightness (Y) at column x of a band, and how far x is from the nearest edge of its block, in blocks (up to 0.5)."""
    block_width = width // BLOCKS_ACROSS
    at = (x + _offset(band, tick, width)) / block_width
    inside = at - int(at)
    return _levels(camera, band)[int(at) % BLOCK_PERIOD], min(inside, 1 - inside)


@functools.lru_cache(maxsize=64)
def _long_row(camera: int, band: int, width: int) -> bytes:
    block_width = width // BLOCKS_ACROSS
    once = b"".join(bytes((level,)) * block_width for level in _levels(camera, band))
    return once * (2 + width // len(once))


# --- The whole picture -------------------------------------------------------------------------------------------------

def _text(camera: int, stream: str, tick: int) -> str:
    seconds, tenth = divmod(tick, TICKS_PER_SECOND)
    return f"CAM {camera} {stream.upper()} {time.strftime('%H:%M:%S', time.gmtime(seconds))}.{tenth} UTC"


@functools.lru_cache(maxsize=512)
def _letter_row(letter: str, row: int, scale: int) -> bytes:
    bits = FONT[letter][row] << 1
    return b"".join(bytes((WHITE if bits >> (FONT_COLUMNS - 1 - i) & 1 else BLACK,)) * scale for i in range(FONT_COLUMNS))


def _text_band(text: str, width: int, lines: int) -> bytes:
    scale = max(1, min(width // ((len(text) + 1) * FONT_COLUMNS), lines // (FONT_ROWS + 1)))
    empty = bytes((BLACK,)) * width
    above = (lines - FONT_ROWS * scale) // 2
    out = [empty * above]
    for row in range(FONT_ROWS):
        line = (bytes((BLACK,)) * (scale * 3) + b"".join(_letter_row(c, row, scale) for c in text))[:width]
        out.append((line + empty[len(line):]) * scale)
    out.append(empty * (lines - above - FONT_ROWS * scale))
    return b"".join(out)


@functools.lru_cache(maxsize=8)
def _colour_planes(width: int, height: int) -> tuple[bytes, bytes, bytes]:
    """The colours' part of the three planes, which never changes: one line of Y, and all of Cb and Cr."""
    line = bytearray((COLOUR_GROUND,)) * width
    top, bottom = band_edge(COLOUR_BAND, height) // 2, band_edge(COLOUR_BAND + 1, height) // 2
    planes = []
    for plane in (1, 2):
        half = bytearray((128,)) * (width // 2)
        for _, column, colour in COLOURS:
            left, right = column * width // CELLS, (column + COLOUR_WIDTH) * width // CELLS
            line[left:right] = bytes((colour[0],)) * (right - left)
            half[left // 2:right // 2] = bytes((colour[plane],)) * (right // 2 - left // 2)
        grey = bytes((128,)) * (width // 2)
        planes.append(grey * top + bytes(half) * (bottom - top) + grey * (height // 2 - bottom))
    return bytes(line), planes[0], planes[1]


def frame(width: int, height: int, camera: int, stream: str, tick: int, blocks_tick: int | None = None) -> bytes:
    """One picture as I420 (Y, then Cb and Cr at half the size). `blocks_tick` gives the blocks another time than the
    strip: a fault, for tests."""
    if width % (2 * BLOCKS_ACROSS) or height % 2:
        raise ValueError(f"no picture of {width}x{height}: the width has to be a multiple of 80, the height even")
    colour_line, cb, cr = _colour_planes(width, height)
    moved = tick if blocks_tick is None else blocks_tick
    out = []
    for band in range(BANDS):
        lines = band_edge(band + 1, height) - band_edge(band, height)
        if band == STRIP_BAND:
            cells = strip_cells(camera, stream, tick)
            for row, shown in ((0, cells), (1, [1 - c for c in cells])):
                line = b"".join(bytes((WHITE if c else BLACK,)) * ((i + 1) * width // CELLS - i * width // CELLS) for i, c in enumerate(shown))
                out.append(line * (lines // 2 if row == 0 else lines - lines // 2))
        elif band == TEXT_BAND:
            out.append(_text_band(_text(camera, stream, tick), width, lines))
        elif band == COLOUR_BAND:
            out.append(colour_line * lines)
        else:
            start = _offset(band, moved, width)
            out.append(_long_row(camera, band, width)[start:start + width] * lines)
    out += [cb, cr]
    return b"".join(out)


# --- Reading it back from a picture of the screen ------------------------------------------------------------------------

def _brightness(rgb: tuple[int, int, int]) -> int:
    return (rgb[0] * 299 + rgb[1] * 587 + rgb[2] * 114) // 1000


def read(picture: Picture, video: Rect) -> Reading | None:
    """What the strip in `video` (where the camera's picture is within the picture of the screen) says, or None.

    The strip is there twice, the lower half with black and white exchanged. A square counts only when both halves are
    clear and disagree, so grey, green or half-updated pictures don't pass for one.
    """
    cells = []
    for i in range(CELLS):
        seen = []
        for row in (0, 1):
            values = []
            for dx, dy in ((0.5, 0.5), (0.3, 0.35), (0.7, 0.35), (0.3, 0.65), (0.7, 0.65)):
                x = video.x + (i + dx) * video.w / CELLS
                y = video.y + (STRIP_BAND + (row + dy) / 2) * video.h / BANDS
                values.append(_brightness(picture.rgb(int(x), int(y))))
            bright, dark = min(values) > 165, max(values) < 90
            if not bright and not dark:
                return None
            seen.append(1 if bright else 0)
        if seen[0] == seen[1]:
            return None
        cells.append(seen[0])
    return parse_cells(cells)


@dataclasses.dataclass(frozen=True)
class Match:
    """How a picture of the screen compares with the picture the camera sent."""
    points: int
    wrong: int
    worst_band: int
    worst_share: float
    colours_wrong: tuple[str, ...]

    @property
    def good(self) -> bool:
        return self.points >= MIN_POINTS and self.wrong <= self.points * 0.03 and self.worst_share <= 0.1 and not self.colours_wrong

    def __str__(self) -> str:
        if self.good:
            return "the whole picture is right"
        parts = []
        if self.points < MIN_POINTS:
            parts.append(f"only {self.points} places could be compared")
        if self.wrong:
            parts.append(f"{self.wrong} of {self.points} places are wrong, most in band {self.worst_band} ({self.worst_share:.0%} of it)")
        if self.colours_wrong:
            parts.append("wrong colours: " + ", ".join(self.colours_wrong))
        return "; ".join(parts)


MIN_POINTS = 400
_NEAR = 23      # half the distance between two neighbouring levels on the screen: nearer to its own than to any other
_GREY = 40      # how far apart red, green and blue may be in a place without colour
_AHEAD = {"red": (0,), "green": (1,), "blue": (2,), "yellow": (0, 1)}


def compare(picture: Picture, video: Rect, reading: Reading, source: tuple[int, int]) -> Match:
    """Compares the whole picture with what the strip's camera sent at the strip's time. `source` is the size the camera
    sends, as its blocks move by whole pixels of that."""
    width, height = source
    points = wrong = 0
    worst = (0.0, 0)
    for band in BLOCK_BANDS:
        band_points = band_wrong = 0
        top, bottom = band_edge(band, height), band_edge(band + 1, height)
        for down in (0.25, 0.5, 0.75):
            line = top + (bottom - top) * down
            for i in range(80):
                x = (i + 0.5) * width / 80
                level, inside = block_level(reading.camera, band, reading.tick, x, width)
                if inside < 0.25:
                    continue  # too close to the next block to tell after encoding and scaling
                rgb = picture.rgb(int(video.x + x * video.w / width), int(video.y + line * video.h / height))
                wanted = (level - BLACK) * 255 // (WHITE - BLACK)
                band_points += 1
                if abs(_brightness(rgb) - wanted) > _NEAR or max(rgb) - min(rgb) > _GREY:
                    band_wrong += 1
        points += band_points
        wrong += band_wrong
        worst = max(worst, (band_wrong / band_points if band_points else 1.0, band))
    line = video.y + (COLOUR_BAND + 0.5) * video.h / BANDS
    bad = []
    for name, column, _ in COLOURS:
        rgb = picture.rgb(int(video.x + (column + COLOUR_WIDTH / 2) * video.w / CELLS), int(line))
        ahead = _AHEAD[name]
        if min(rgb[i] for i in ahead) < max(rgb[i] for i in range(3) if i not in ahead) + 60:
            bad.append(name)
    return Match(points=points, wrong=wrong, worst_band=worst[1], worst_share=worst[0], colours_wrong=tuple(bad))


# --- The camera's side ---------------------------------------------------------------------------------------------------

FAULTS = ("none", "frozen", "wrong_stream", "hour_off", "smeared", "green")


class Source:
    """The pictures of one stream of one camera, with a fault on purpose where a test wants to see its check fail."""

    def __init__(self, camera: int, stream: str, width: int, height: int) -> None:
        self.camera, self.stream, self.width, self.height = camera, stream, width, height
        self.fault = "none"
        self._held: int | None = None

    def set_fault(self, name: str) -> None:
        if name not in FAULTS:
            raise ValueError(f"unknown fault {name!r}; expected one of {FAULTS}")
        self.fault, self._held = name, None

    def next(self, seconds: float | None = None) -> bytes:
        tick = tick_at(seconds)
        if self._held is None:
            self._held = tick
        if self.fault == "frozen":
            tick = self._held
        elif self.fault == "hour_off":
            tick += 3600 * TICKS_PER_SECOND
        stream = STREAMS[1 - STREAMS.index(self.stream)] if self.fault == "wrong_stream" else self.stream
        data = frame(self.width, self.height, self.camera, stream, tick, self._held if self.fault == "smeared" else None)
        if self.fault == "green":
            # What a decoder shows when it has nothing for the lower half of a picture: all three planes zero.
            y, c = self.width * self.height, self.width * self.height // 4
            data = b"".join((data[:y // 2], bytes(y - y // 2), data[y:y + c // 2], bytes(c - c // 2), data[y + c:y + c + c // 2], bytes(c - c // 2)))
        return data
