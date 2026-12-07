"""The /thumbnails body as the harness reads it: time, length, JPEG, one after another."""
from __future__ import annotations

from datetime import datetime, timezone

from revere_harness.api import unpack_thumbnails


def _record(ts_ms: int, jpeg: bytes) -> bytes:
    return ts_ms.to_bytes(8, "big") + len(jpeg).to_bytes(4, "big") + jpeg


def test_each_record_is_a_time_a_length_and_a_picture():
    body = _record(1_790_000_000_000, b"\xff\xd8one") + _record(1_790_000_020_000, b"\xff\xd8second")
    pictures = unpack_thumbnails(body)
    assert [jpeg for _, jpeg in pictures] == [b"\xff\xd8one", b"\xff\xd8second"]
    assert pictures[0][0] == datetime.fromtimestamp(1_790_000_000, tz=timezone.utc)
    assert (pictures[1][0] - pictures[0][0]).total_seconds() == 20


def test_an_empty_body_is_no_pictures_and_a_cut_one_keeps_the_whole_records():
    assert unpack_thumbnails(b"") == []
    body = _record(1, b"abc") + _record(2, b"defgh")
    assert len(unpack_thumbnails(body[:-1])) == 1
    assert len(unpack_thumbnails(body[:5])) == 0
