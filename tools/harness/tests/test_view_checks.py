"""What counts as playing: each fault gives its own problem, and the right video gives none."""
from __future__ import annotations

from revere_harness import pattern, view_steps, view_checks as vc
from revere_harness.desk import uneven
from revere_harness.view_checks import Live, Moment, Shot

NOW = 1798305165.0
GOOD = pattern.Match(points=600, wrong=0, worst_band=0, worst_share=0.0, colours_wrong=())
BAD = pattern.Match(points=600, wrong=200, worst_band=2, worst_share=0.6, colours_wrong=())


def _shots(shows, camera=1, stream="main", match=GOOD, count=10):
    """Pictures over two seconds; `shows` gives the camera's time for the seconds since the first."""
    out = []
    for at in uneven(count, 2.0, seed=3):
        value = shows(at)
        reading = None if value is None else pattern.Reading(camera, stream, pattern.tick_at(value) % (1 << pattern.TIME_BITS))
        out.append(Shot(NOW + at, reading, match if reading else None))
    return out


def _kinds(shots, stream="main", when=Live()):
    return vc.kinds(vc.problems(shots, 1, stream, when))


def test_live_video_has_no_problem():
    assert _kinds(_shots(lambda at: NOW + at - 0.6)) == set()


def test_no_picture_and_an_unreadable_one_are_problems():
    assert _kinds([]) == {vc.UNREADABLE}
    assert _kinds(_shots(lambda at: None)) == {vc.UNREADABLE}
    assert vc.UNREADABLE in _kinds(_shots(lambda at: None if at > 1.9 else NOW + at))


def test_a_picture_that_stands_still_is_a_problem():
    assert vc.STILL in _kinds(_shots(lambda at: NOW))
    # Only full pictures, one every four seconds or one a second: never smooth.
    assert vc.STILL in _kinds(_shots(lambda at: NOW - 1.0 + (0 if at < 1.0 else 4.0)))
    assert vc.STILL in _kinds(_shots(lambda at: NOW - 0.5 + int(at)))
    # It plays, then stops.
    assert vc.STILL in _kinds(_shots(lambda at: NOW - 0.5 + min(at, 0.8)))


def test_going_back_and_the_wrong_pace_are_problems():
    assert vc.BACKWARDS in _kinds(_shots(lambda at: NOW - at))
    assert vc.PACE in _kinds(_shots(lambda at: NOW - 2.0 + 2 * at))
    assert vc.PACE in _kinds(_shots(lambda at: NOW - 0.5 + 0.4 * at))


def test_live_that_is_behind_or_ahead_is_not_live():
    assert _kinds(_shots(lambda at: NOW + at - 4.0)) == {vc.NOT_LIVE}
    assert _kinds(_shots(lambda at: NOW + at + 3600)) == {vc.NOT_LIVE}


def test_the_wrong_camera_stream_and_a_smeared_picture_are_problems():
    assert _kinds(_shots(lambda at: NOW + at - 0.5, camera=2)) == {vc.WRONG_CAMERA}
    assert _kinds(_shots(lambda at: NOW + at - 0.5, stream="sub")) == {vc.WRONG_STREAM}
    assert _kinds(_shots(lambda at: NOW + at - 0.5, match=BAD)) == {vc.SMEARED}
    one = _shots(lambda at: NOW + at - 0.5)
    one[4] = Shot(one[4].taken_at, one[4].reading, BAD)
    assert _kinds(one) == {vc.SMEARED}


def test_recorded_video_has_to_be_from_the_chosen_moment():
    wanted = NOW - 300.0
    when = Moment(wanted, pressed_at=NOW - 4.0, early=6.5, late=2.5)
    assert _kinds(_shots(lambda at: wanted + 4.0 + at), when=when) == set()
    assert _kinds(_shots(lambda at: wanted + at), when=when) == set()
    # Live instead of recorded, and a quarter of a minute beside it either way.
    assert _kinds(_shots(lambda at: NOW + at - 0.5), when=when) == {vc.WRONG_MOMENT}
    assert _kinds(_shots(lambda at: wanted + 15.0 + at), when=when) == {vc.WRONG_MOMENT}
    assert _kinds(_shots(lambda at: wanted - 15.0 + at), when=when) == {vc.WRONG_MOMENT}


def test_pictures_are_taken_at_uneven_times():
    for seed in range(20):
        at = uneven(10, 2.0, seed)
        steps = [b - a for a, b in zip(at, at[1:])]
        assert at[0] == 0.0 and at[-1] == 2.0
        assert min(steps) >= 0.1 and max(steps) <= 0.4
        assert len({round(s, 3) for s in steps}) > 3
        assert at == uneven(10, 2.0, seed)


def test_what_view_writes_over_its_picture_is_read_from_its_log():
    log = """<14>Dec 28 04:16:09 vision: playback[overlay_0]: the recording goes on in h264 instead of h265
<14>Dec 28 04:16:16 vision: vision: overlay_0 says "Connecting to camera..."
<14>Dec 28 04:16:17 vision: vision: overlay_0 is playing
<14>Dec 28 04:17:21 vision: vision: overlay_0 says "Waiting for video..."
"""
    assert view_steps.pane_says(log) == ["Connecting to camera...", "is playing", "Waiting for video..."]
    assert view_steps.pane_says("") == []
    assert view_steps.over_the_change(log) == ["the recording goes on in h264 instead of h265"]
