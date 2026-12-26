"""Reading and writing pictures of a screen."""
from __future__ import annotations

import struct

import pytest

from revere_harness import image
from revere_harness.image import Picture, Rect

W, H = 5, 3
RGB = bytes((x * 40 + c * 10 + y) % 256 for y in range(H) for x in range(W) for c in range(3))


def _bgrx(pad: int = 0) -> bytes:
    return b"".join(b"".join(bytes((RGB[i + 2], RGB[i + 1], RGB[i], 99)) for i in range(y * W * 3, (y + 1) * W * 3, 3)) + b"\7" * pad for y in range(H))


def test_the_order_of_the_colours_and_the_length_of_a_line_dont_matter():
    plain = Picture(W, H, RGB)
    screen = Picture(W, H, _bgrx(pad=8), "BGRX", stride=W * 4 + 8)
    for y in range(H):
        for x in range(W):
            assert plain.rgb(x, y) == screen.rgb(x, y) == tuple(RGB[(y * W + x) * 3:(y * W + x) * 3 + 3])
    assert b"".join(screen.rows_rgb()) == RGB


def test_a_place_outside_is_refused_not_taken_from_the_next_line():
    for x, y in ((-1, 0), (W, 0), (0, H), (0, -1)):
        with pytest.raises(IndexError):
            Picture(W, H, RGB).rgb(x, y)
    with pytest.raises(ValueError):
        Picture(W, H, RGB[:-1])
    with pytest.raises(ValueError):
        Picture(W, H, RGB).crop(Rect(1, 1, W, 1))


def test_a_png_comes_back_as_it_was_and_a_part_of_it_too():
    back = image.from_png(Picture(W, H, _bgrx(), "BGRX").png())
    assert (back.width, back.height, back.data) == (W, H, RGB)
    part = Picture(W, H, RGB).crop(Rect(1, 1, 3, 2))
    assert [part.rgb(x, 0) for x in range(3)] == [Picture(W, H, RGB).rgb(x + 1, 1) for x in range(3)]


def test_a_screen_dump_is_read_past_its_name_and_colours():
    name, colours = b"Xvfb :1\0", 2
    head = [100 + len(name), 7, 2, 24, W, H, 0, 0, 32, 0, 32, 32, W * 4, 4, 0xFF0000, 0xFF00, 0xFF, 8, 256, colours, W, H, 0, 0, 0]
    data = struct.pack(">25I", *head) + name + bytes(12 * colours) + _bgrx()
    assert b"".join(image.from_xwd(data).rows_rgb()) == RGB
    head[3] = 16
    with pytest.raises(ValueError):
        image.from_xwd(struct.pack(">25I", *head) + name + bytes(12 * colours) + _bgrx())


def test_a_ppm_is_read_with_and_without_a_remark():
    for start in (b"P6\n5 3\n255\n", b"P6\n# QEMU\n5 3\n255\n"):
        assert image.from_ppm(start + RGB).data == RGB
    with pytest.raises(ValueError):
        image.from_ppm(b"P5\n5 3\n255\n" + RGB)
    with pytest.raises(ValueError):
        image.from_ppm(b"P6\n5")
