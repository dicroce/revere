"""Gaps in a recording, from the times of its pictures."""
from __future__ import annotations

import struct
from datetime import datetime, timedelta, timezone

import pytest

from revere_harness import recorded
from revere_harness.api import ApiError, parse_iso

T0 = datetime(2026, 12, 27, 12, 0, 0, tzinfo=timezone.utc)


def _at(*seconds: float) -> list[datetime]:
    return [T0 + timedelta(seconds=s) for s in seconds]


def _tree(value: object) -> bytes:
    if isinstance(value, dict):
        return b"\0" + struct.pack(">I", len(value)) + b"".join(struct.pack(">H", len(k)) + k.encode() + _tree(v) for k, v in value.items())
    if isinstance(value, list):
        return b"\1" + struct.pack(">I", len(value)) + b"".join(map(_tree, value))
    data = value if isinstance(value, bytes) else str(value).encode()
    return b"\2" + struct.pack(">I", len(data)) + data


class _Api:
    """Answers /video as the recorder does: from the full picture before the start, pictures and sound mixed."""

    def __init__(self, times: list[datetime], status: int = 200, sound: list[datetime] | None = None) -> None:
        self.status, self.asked = status, []
        self.frames = sorted([(t, "0") for t in times] + [(t, "1") for t in (times if sound is None else sound)])

    def request(self, method, path, query, timeout):
        assert (method, path) == ("GET", "/video")
        self.asked.append(query)
        start, end = parse_iso(query["start_time"]) - timedelta(seconds=2), parse_iso(query["end_time"])
        frames = [{"ts": round(t.timestamp() * 1000), "stream_id": stream, "data": b"x"} for t, stream in self.frames if start <= t <= end]
        return self.status, bytes(8) + _tree({"frames": frames}) if self.status == 200 else b"no"


def test_the_longest_gap_is_found_also_at_both_ends():
    start, end = _at(0, 60)
    assert recorded.longest_gap(_at(*range(0, 61)), start, end).seconds == 1.0
    middle = recorded.longest_gap(_at(*range(0, 20), *range(32, 61)), start, end)
    assert (middle.start, middle.seconds) == (_at(19)[0], 13.0)
    assert recorded.longest_gap(_at(*range(9, 61)), start, end).seconds == 9.0
    assert recorded.longest_gap(_at(*range(0, 50)), start, end) == recorded.Gap(_at(49)[0], 11.0)


def test_no_picture_at_all_is_one_long_gap():
    assert recorded.longest_gap([], *_at(0, 60)) == recorded.Gap(T0, 60.0)


def test_the_times_come_in_pieces_without_doubles_and_without_the_sound():
    times = _at(*(i / 2 for i in range(0, 200)))
    api = _Api(times)
    assert recorded.picture_times(api, "id", *_at(5, 70)) == [t for t in times if _at(5)[0] <= t <= _at(70)[0]]
    assert len(api.asked) == 4
    assert all(parse_iso(q["end_time"]) - parse_iso(q["start_time"]) <= recorded.PIECE for q in api.asked)


def test_a_time_keeps_its_milliseconds():
    api = _Api(_at(1.007, 2.993))
    assert recorded.picture_times(api, "id", *_at(0, 5)) == _at(1.007, 2.993)


def test_sound_without_a_picture_is_a_gap_all_the_same():
    api = _Api(_at(*range(0, 10), *range(25, 41)), sound=_at(*range(0, 41)))
    assert recorded.longest_gap(recorded.picture_times(api, "id", *_at(0, 40)), *_at(0, 40)).seconds == 16.0


def test_nothing_recorded_is_no_error_but_a_refusal_is():
    assert recorded.picture_times(_Api([], status=404), "id", *_at(0, 10)) == []
    with pytest.raises(ApiError):
        recorded.picture_times(_Api([], status=500), "id", *_at(0, 10))
