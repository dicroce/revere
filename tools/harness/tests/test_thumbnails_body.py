"""The /thumbnails body as the harness reads it: time, what is known of the picture, length, image, one after another."""
from __future__ import annotations

from datetime import datetime, timezone

from revere_harness.api import unpack_thumbnails


def _record(ts_ms: int, image: bytes, about: bytes = b'{"why":"coverage"}') -> bytes:
    return ts_ms.to_bytes(8, "big") + len(about).to_bytes(2, "big") + about + len(image).to_bytes(4, "big") + image


def test_each_record_is_a_time_what_is_known_a_length_and_an_image():
    body = _record(1_790_000_000_000, b"RIFFone") + _record(1_790_000_020_000, b"RIFFsecond", about=b"")
    pictures = unpack_thumbnails(body)
    assert [image for _, image in pictures] == [b"RIFFone", b"RIFFsecond"]
    assert pictures[0][0] == datetime.fromtimestamp(1_790_000_000, tz=timezone.utc)
    assert (pictures[1][0] - pictures[0][0]).total_seconds() == 20


def test_an_empty_body_is_no_pictures_and_a_cut_one_keeps_the_whole_records():
    assert unpack_thumbnails(b"") == []
    body = _record(1, b"abc") + _record(2, b"defgh")
    assert len(unpack_thumbnails(body[:-1])) == 1
    assert len(unpack_thumbnails(body[:5])) == 0
    # Cut inside the what-is-known, or before the length: nothing from that record.
    first = len(_record(1, b"abc"))
    assert len(unpack_thumbnails(body[:first + 12])) == 1
    assert len(unpack_thumbnails(body[:first + 10 + 18 + 2])) == 1


def test_a_picture_is_read_from_a_real_body_prefix():
    # What the recorder sends for a strip's first picture: the time, "about" as JSON, a 4 byte length, a WebP.
    about = b'{"h":180,"w":320,"why":"coverage"}'
    body = (1_796_834_475_541).to_bytes(8, "big") + len(about).to_bytes(2, "big") + about + (12).to_bytes(4, "big") + b"RIFF\x04\x00\x00\x00WEBP"
    (at, image), = unpack_thumbnails(body)
    assert at == datetime.fromtimestamp(1_796_834_475.541, tz=timezone.utc)
    assert image[:4] == b"RIFF" and image[8:12] == b"WEBP"
