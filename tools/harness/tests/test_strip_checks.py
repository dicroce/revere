"""The checks the recording suite makes on the thumbnail strip."""
from __future__ import annotations

from datetime import datetime, timedelta, timezone

from revere_harness import strip_checks as sc

T0 = datetime(2026, 12, 9, 12, 0, 0, tzinfo=timezone.utc)


def _at(*seconds: int) -> list[datetime]:
    return [T0 + timedelta(seconds=s) for s in seconds]


def test_a_strip_that_grew_has_a_later_newest_picture_and_keeps_the_earlier_ones():
    assert sc.strip_problem_after_growth(_at(0, 20), _at(0, 20, 40)) is None
    assert "did not move on" in sc.strip_problem_after_growth(_at(0, 20), _at(0, 20))
    assert "did not move on" in sc.strip_problem_after_growth(_at(0, 20), [])
    assert "gone" in sc.strip_problem_after_growth(_at(0, 20), _at(0, 40, 60))
    assert "nothing was in" in sc.strip_problem_after_growth([], _at(0))


def test_requests_asked_together_get_one_answer():
    assert sc.bodies_problem("x", [(200, b"a"), (200, b"a")]) is None
    assert "answered 500" in sc.bodies_problem("x", [(200, b"a"), (500, b"a")])
    assert "empty" in sc.bodies_problem("x", [(200, b""), (200, b"")])
    assert "different answers" in sc.bodies_problem("x", [(200, b"a"), (200, b"b")])


def test_a_picture_inside_a_gap_is_found_but_not_one_at_its_edges():
    gap = (T0 + timedelta(seconds=100), T0 + timedelta(seconds=160))
    # Only 100 - 102 and 158 - 160 are within the slack of the edges, for how /contents rounds them.
    assert sc.pictures_in_gap(_at(90, 100, 101, 159, 160, 170), *gap) == []
    assert sc.pictures_in_gap(_at(90, 103, 170), *gap) == _at(103)
    assert sc.pictures_in_gap(_at(110, 130, 150), *gap) == _at(110, 130, 150)
    assert sc.pictures_in_gap(_at(157), *gap) == _at(157)
    assert sc.pictures_in_gap(_at(102), *gap) == []
    assert sc.pictures_in_gap(_at(158), *gap) == []


def test_a_long_span_is_capped_and_rising():
    assert sc.span_problem(_at(*range(0, 600 * 20, 20))) is None
    assert "over the cap" in sc.span_problem(_at(*range(0, 601 * 20, 20)))
    assert "rising" in sc.span_problem(_at(20, 0))
    assert "rising" in sc.span_problem(_at(0, 0, 20))
    assert sc.span_problem([]) is None
