"""Pictures of a screen, in memory: read a pixel, compare two, save one as a PNG. Plain Python with nothing to install."""
from __future__ import annotations

import dataclasses
import pathlib
import struct
import zlib


@dataclasses.dataclass(frozen=True)
class Rect:
    x: int
    y: int
    w: int
    h: int

    def inside(self, width: int, height: int) -> bool:
        return self.x >= 0 and self.y >= 0 and self.w > 0 and self.h > 0 and self.x + self.w <= width and self.y + self.h <= height


class Picture:
    """One picture. `order` says which bytes of a pixel are red, green and blue."""

    ORDERS = {"RGB": (0, 1, 2, 3), "RGBX": (0, 1, 2, 4), "BGRX": (2, 1, 0, 4)}

    def __init__(self, width: int, height: int, data: bytes, order: str = "RGB", stride: int | None = None, taken_at: float = 0.0) -> None:
        self.red, self.green, self.blue, self.step = self.ORDERS[order]
        self.width, self.height, self.data = width, height, data
        self.stride = stride if stride is not None else width * self.step
        self.taken_at = taken_at  # seconds since 1970
        if self.stride < width * self.step or len(data) < self.stride * height:
            raise ValueError(f"{len(data)} bytes are too few for {width}x{height} {order}")

    def rgb(self, x: int, y: int) -> tuple[int, int, int]:
        if not (0 <= x < self.width and 0 <= y < self.height):
            raise IndexError(f"{x},{y} is outside the picture of {self.width}x{self.height}")
        at = y * self.stride + x * self.step
        return self.data[at + self.red], self.data[at + self.green], self.data[at + self.blue]

    def rows_rgb(self, area: Rect | None = None) -> list[bytes]:
        """The lines of an area (or all of it) as plain RGB."""
        area = area or Rect(0, 0, self.width, self.height)
        if not area.inside(self.width, self.height):
            raise ValueError(f"{area} is outside the picture of {self.width}x{self.height}")
        out = []
        for y in range(area.y, area.y + area.h):
            at = y * self.stride + area.x * self.step
            line = self.data[at:at + area.w * self.step]
            row = bytearray(area.w * 3)
            row[0::3], row[1::3], row[2::3] = line[self.red::self.step], line[self.green::self.step], line[self.blue::self.step]
            out.append(bytes(row))
        return out

    def crop(self, area: Rect) -> "Picture":
        return Picture(area.w, area.h, b"".join(self.rows_rgb(area)), taken_at=self.taken_at)

    def png(self) -> bytes:
        raw = b"".join(b"\0" + row for row in self.rows_rgb())
        return (b"\x89PNG\r\n\x1a\n" + _chunk(b"IHDR", struct.pack(">IIBBBBB", self.width, self.height, 8, 2, 0, 0, 0))
                + _chunk(b"IDAT", zlib.compress(raw, 6)) + _chunk(b"IEND", b""))

    def save(self, path: pathlib.Path) -> None:
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(self.png())


def _chunk(kind: bytes, body: bytes) -> bytes:
    return struct.pack(">I", len(body)) + kind + body + struct.pack(">I", zlib.crc32(kind + body))


def from_png(data: bytes) -> Picture:
    """A PNG as Picture.png writes them, or another with 8 bits a colour and no interlacing (RGB or RGBA)."""
    if data[:8] != b"\x89PNG\r\n\x1a\n":
        raise ValueError("not a PNG")
    at, body, head = 8, b"", None
    while at < len(data):
        length, kind = struct.unpack_from(">I4s", data, at)
        part = data[at + 8:at + 8 + length]
        if kind == b"IHDR":
            head = struct.unpack(">IIBBBBB", part)
        elif kind == b"IDAT":
            body += part
        at += 12 + length
    if head is None or head[2] != 8 or head[3] not in (2, 6) or head[6] != 0:
        raise ValueError("a kind of PNG this doesn't read")
    width, height, step = head[0], head[1], 3 if head[3] == 2 else 4
    raw, stride = zlib.decompress(body), width * step
    out, before = [], bytearray(stride)
    for y in range(height):
        kind, line = raw[y * (stride + 1)], bytearray(raw[y * (stride + 1) + 1:(y + 1) * (stride + 1)])
        if kind == 2:
            line = bytearray((a + b) & 0xFF for a, b in zip(line, before))
        elif kind != 0:
            for i in range(stride):
                left = line[i - step] if i >= step else 0
                up, corner = before[i], before[i - step] if i >= step else 0
                line[i] = (line[i] + (left if kind == 1 else (left + up) // 2 if kind == 3 else _paeth(left, up, corner))) & 0xFF
        out.append(bytes(line))
        before = line
    return Picture(width, height, b"".join(out), "RGB" if step == 3 else "RGBX")


def _paeth(left: int, up: int, corner: int) -> int:
    guess = left + up - corner
    near = (abs(guess - left), abs(guess - up), abs(guess - corner))
    return (left, up, corner)[near.index(min(near))]


def from_xwd(data: bytes, taken_at: float = 0.0) -> Picture:
    """An X window dump, which is also how Xvfb keeps its screen in a file (-fbdir): 24 or 32 bit colour, little-endian."""
    head = struct.unpack_from(">25I", data, 0)
    size, version, _, depth, width, height = head[0], head[1], head[2], head[3], head[4], head[5]
    byte_order, bits, stride, red, green, blue, colours = head[7], head[11], head[12], head[14], head[15], head[16], head[19]
    if version != 7 or depth not in (24, 32) or bits != 32 or byte_order != 0 or (red, green, blue) != (0xFF0000, 0xFF00, 0xFF):
        raise ValueError(f"a kind of screen this doesn't read: version {version}, depth {depth}, {bits} bits, order {byte_order}, masks {red:x} {green:x} {blue:x}")
    start = size + colours * 12
    return Picture(width, height, bytes(data[start:start + stride * height]), "BGRX", stride, taken_at)


def from_ppm(data: bytes, taken_at: float = 0.0) -> Picture:
    """A PPM (P6), as QEMU and ffmpeg write it."""
    parts, at = [], 0
    while len(parts) < 4:
        while data[at:at + 1].isspace():
            at += 1
        if data[at:at + 1] == b"#":
            at = data.index(b"\n", at)
            continue
        end = at
        while end < len(data) and not data[end:end + 1].isspace():
            end += 1
        if end == at:
            raise ValueError("a picture that ends too early")
        parts.append(data[at:end])
        at = end
    if parts[0] != b"P6" or parts[3] != b"255":
        raise ValueError(f"a kind of picture this doesn't read: {parts[0]!r}, {parts[3]!r}")
    return Picture(int(parts[1]), int(parts[2]), data[at + 1:], taken_at=taken_at)


def from_i420(width: int, height: int, data: bytes) -> Picture:
    """A camera's picture (I420, BT.601) as a screen would show it. Slow: for tests, not for video."""
    out = bytearray(width * height * 3)
    cb_at, cr_at, half = width * height, width * height * 5 // 4, width // 2
    known: dict[tuple[int, int, int], bytes] = {}
    for y in range(height):
        for x in range(width):
            key = (data[y * width + x], data[cb_at + (y // 2) * half + x // 2], data[cr_at + (y // 2) * half + x // 2])
            rgb = known.get(key)
            if rgb is None:
                luma, cb, cr = 1.164 * (key[0] - 16), key[1] - 128, key[2] - 128
                rgb = bytes(max(0, min(255, round(v))) for v in (luma + 1.596 * cr, luma - 0.392 * cb - 0.813 * cr, luma + 2.017 * cb))
                known[key] = rgb
            at = (y * width + x) * 3
            out[at:at + 3] = rgb
    return Picture(width, height, bytes(out))
