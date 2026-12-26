"""The picture with a code in it: what is written can be read back, and every fault on purpose can be seen."""
from __future__ import annotations

import pytest

from revere_harness import pattern as p
from revere_harness.image import Picture, Rect, from_i420

NOW = 1798305165.34
SMALL = (640, 360)
ALL = Rect(0, 0, *SMALL)


def _seen(camera=1, stream="main", tick=None, size=SMALL, **more) -> Picture:
    return from_i420(*size, p.frame(*size, camera, stream, p.tick_at(NOW) if tick is None else tick, **more))


def test_the_strip_says_the_camera_the_stream_and_the_time():
    for camera, stream, seconds in ((1, "main", NOW), (2, "sub", NOW + 0.1), (7, "main", NOW + 86400 * 3)):
        reading = p.read(_seen(camera, stream, p.tick_at(seconds)), ALL)
        assert (reading.camera, reading.stream) == (camera, stream)
        assert abs(reading.seconds(near=NOW) - seconds) <= 0.1


def test_the_time_is_right_where_the_strip_starts_again():
    span = (1 << p.TIME_BITS) / p.TICKS_PER_SECOND
    edge = int(NOW // span + 1) * span
    for seconds in (edge - 0.1, edge, edge + 0.1):
        assert abs(p.Reading(1, "main", p.tick_at(seconds) % (1 << p.TIME_BITS)).seconds(near=edge) - seconds) <= 0.1
        assert p.compare(_seen(tick=p.tick_at(seconds)), ALL, p.read(_seen(tick=p.tick_at(seconds)), ALL), SMALL).good


def test_one_wrong_square_is_no_reading():
    cells = p.strip_cells(3, "sub", 12345)
    assert p.parse_cells(cells) == p.Reading(3, "sub", 12345)
    for i in range(p.CELLS):
        assert p.parse_cells(cells[:i] + [1 - cells[i]] + cells[i + 1:]) is None, f"square {i}"


def test_a_grey_a_black_and_a_half_updated_strip_are_no_reading():
    for level in (0, 128, 255):
        assert p.read(Picture(640, 360, bytes((level,)) * (640 * 360 * 3)), ALL) is None
    # The upper half from one moment, the lower half from another.
    a, b = (_seen(tick=p.tick_at(NOW) + n) for n in (0, 7))
    middle = (p.band_edge(1, 360) + p.band_edge(2, 360)) // 2 * 640 * 3
    assert p.read(Picture(640, 360, a.data[:middle] + b.data[middle:]), ALL) is None


def test_the_whole_picture_is_right_at_every_size_and_place():
    for size in ((640, 360), (1280, 720)):
        picture = _seen(size=size)
        video = Rect(0, 0, *size)
        assert p.compare(picture, video, p.read(picture, video), size).good


def test_the_smaller_stream_reads_the_same_when_a_window_shows_it_twice_as_large():
    small = _seen(stream="sub")
    rows = small.rows_rgb()
    large = Picture(1280, 720, b"".join(b"".join(row[i:i + 3] * 2 for i in range(0, len(row), 3)) * 2 for row in rows))
    video = Rect(0, 0, 1280, 720)
    reading = p.read(large, video)
    assert reading.stream == "sub"
    assert p.compare(large, video, reading, SMALL).good


def test_another_moment_another_camera_and_grey_are_not_the_right_picture():
    right = p.read(_seen(), ALL)
    for wrong in (_seen(tick=p.tick_at(NOW) + 5), _seen(camera=2), Picture(640, 360, bytes((128,)) * (640 * 360 * 3))):
        assert not p.compare(wrong, ALL, right, SMALL).good


def test_blocks_that_stay_behind_are_noticed_after_half_a_second():
    tick = p.tick_at(NOW)
    match = p.compare(_seen(tick=tick, blocks_tick=tick - 5), ALL, p.read(_seen(tick=tick), ALL), SMALL)
    assert not match.good
    assert "places are wrong" in str(match)


def test_exchanged_colours_are_noticed():
    picture = _seen()
    exchanged = Picture(640, 360, b"".join(picture.data[i:i + 3][::-1] for i in range(0, len(picture.data), 3)))
    match = p.compare(exchanged, ALL, p.read(exchanged, ALL), SMALL)
    assert set(match.colours_wrong) >= {"red", "blue"}
    assert not match.good


@pytest.mark.parametrize("fault", [f for f in p.FAULTS if f != "none"])
def test_every_fault_changes_what_is_seen(fault):
    source = p.Source(1, "main", *SMALL)
    source.set_fault(fault)
    source.next(NOW)
    data = source.next(NOW + 2.0)
    picture = from_i420(*SMALL, data)
    reading = p.read(picture, ALL)
    if fault == "frozen":
        assert abs(reading.seconds(NOW) - NOW) <= 0.1
    elif fault == "wrong_stream":
        assert reading.stream == "sub"
    elif fault == "hour_off":
        assert abs(reading.seconds(NOW) - NOW - 3602) <= 0.1
    else:
        assert not p.compare(picture, ALL, reading, SMALL).good
    source.set_fault("none")
    assert source.next(NOW + 3.0) == p.frame(*SMALL, 1, "main", p.tick_at(NOW + 3.0))


def test_a_picture_has_the_size_an_encoder_expects():
    for w, h in ((640, 360), (1280, 720), (1920, 1080)):
        assert len(p.frame(w, h, 1, "main", 1)) == w * h * 3 // 2
    with pytest.raises(ValueError):
        p.frame(650, 360, 1, "main", 1)
    with pytest.raises(ValueError):
        p.strip_cells(8, "main", 1)
