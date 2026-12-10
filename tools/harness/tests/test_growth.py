import pytest
from revere_harness import growth


def make_rows(seconds, step=1.0, private=lambda t: 300.0, threads=lambda t: 100.0, fds=lambda t: 200.0):
    rows = []
    t = 0.0
    while t <= seconds:
        rows.append({"time": t, "private_mb": private(t), "threads": threads(t), "fds": fds(t)})
        t += step
    return rows


def by_metric(results):
    return {r["metric"]: r for r in results}


class TestSlopePerMinute:
    def test_linear_growth(self):
        points = [(t, 5 + 2 * (t / 60)) for t in range(0, 121)]
        assert growth.slope_per_minute(points) == pytest.approx(2.0)

    def test_fewer_than_two_points(self):
        assert growth.slope_per_minute([]) == 0.0
        assert growth.slope_per_minute([(0, 1)]) == 0.0

    def test_same_time(self):
        points = [(0, 1), (0, 2)]
        assert growth.slope_per_minute(points) == 0.0


class TestMinRise:
    def test_private_mb_at_1_min(self):
        assert growth.min_rise("private_mb", 1.0) == pytest.approx(4.0)

    def test_private_mb_at_4_min(self):
        assert growth.min_rise("private_mb", 4.0) == pytest.approx(4.0)

    def test_private_mb_at_15_min(self):
        assert growth.min_rise("private_mb", 15.0) == pytest.approx(15.0)

    def test_fds_at_2_min(self):
        assert growth.min_rise("fds", 2.0) == pytest.approx(4.0)

    def test_fds_at_20_min(self):
        assert growth.min_rise("fds", 20.0) == pytest.approx(5.0)


class TestAnalyseEmptyOrShort:
    def test_no_rows(self):
        assert growth.analyse([]) == []

    def test_second_half_too_short(self):
        rows = make_rows(100, step=1.0)
        assert growth.analyse(rows, min_seconds=60) == []


class TestFlatRun:
    def test_nothing_flagged_and_metrics_covered(self):
        rows = make_rows(600, step=1.0)
        results = growth.analyse(rows)
        metrics = by_metric(results)
        for m in growth.THRESHOLDS:
            assert m in metrics
            assert not metrics[m]["flagged"]


class TestSteadyLeak:
    def test_private_mb_flagged(self):
        rows = make_rows(600, step=1.0, private=lambda t: 300.0 + (t / 60) * 6.0)
        results = growth.analyse(rows)
        metrics = by_metric(results)
        assert metrics["private_mb"]["flagged"]
        assert metrics["private_mb"]["per_minute"] == pytest.approx(6.0, abs=0.5)
        assert not metrics["threads"]["flagged"]
        assert not metrics["fds"]["flagged"]


class TestSlowLeakVsNoiseFloor:
    def test_slow_leak_flagged(self):
        rows = make_rows(480, step=1.0, private=lambda t: 300.0 + (t / 60) * 3.0)
        results = growth.analyse(rows)
        assert by_metric(results)["private_mb"]["flagged"]

    def test_rise_below_noise_floor_not_flagged(self):
        rows = make_rows(180, step=1.0, private=lambda t: 300.0 + (t / 60) * 3.0)
        results = growth.analyse(rows, min_seconds=75)
        assert not by_metric(results)["private_mb"]["flagged"]


class TestStartupGrowthIgnored:
    def test_startup_growth_not_flagged(self):
        rows = make_rows(600, step=1.0, private=lambda t: 300.0 + (200.0 / 250.0) * t if t < 250 else 500.0)
        results = growth.analyse(rows)
        assert not by_metric(results)["private_mb"]["flagged"]


class TestOddSampleDoesNotDecide:
    def test_single_odd_sample_not_flagged(self):
        rows = make_rows(600, step=1.0, fds=lambda t: 260.0 if t == 600 else 200.0)
        results = growth.analyse(rows)
        assert not by_metric(results)["fds"]["flagged"]


class TestStepUpVsSteadyRise:
    def test_step_up_not_flagged(self):
        rows = make_rows(600, step=1.0, fds=lambda t: 203.0 if t >= 450 else 200.0)
        results = growth.analyse(rows)
        assert not by_metric(results)["fds"]["flagged"]

    def test_steady_rise_flagged(self):
        rows = make_rows(600, step=1.0, fds=lambda t: 200.0 + (t / 60) * 3.0)
        results = growth.analyse(rows)
        assert by_metric(results)["fds"]["flagged"]


class TestSinceParameter:
    def test_since_none_flat_second_half(self):
        rows = make_rows(600, step=1.0, private=lambda t: 300.0 + (t / 300.0) * 300.0 if t < 300 else 600.0)
        results = growth.analyse(rows, since=None)
        assert not by_metric(results)["private_mb"]["flagged"]

    def test_since_flat_after_cutoff(self):
        rows = make_rows(600, step=1.0, private=lambda t: 300.0 + (t / 200.0) * 300.0 if t < 200 else 600.0)
        results = growth.analyse(rows, since=200.0)
        assert not by_metric(results)["private_mb"]["flagged"]
        assert by_metric(results)["private_mb"]["first"] == pytest.approx(600.0)


class TestDescribe:
    def test_describe_contains_info(self):
        result = {"metric": "fds", "per_minute": 1.5, "threshold": 0.5, "first": 100.0, "last": 110.0}
        desc = growth.describe("test_label", result)
        assert "test_label" in desc
        assert "fds" in desc
        assert "0.5" in desc


def _cycles(trough_values, tops=300.0):
    """A recorder that climbs to a peak and falls back to a trough each 100 s; returns rows and settle times."""
    rows, settled = [], []
    for i, trough in enumerate(trough_values):
        base = i * 100.0
        for s in range(100):
            rise = (tops - trough) * (1 - abs(s - 50) / 50)
            rows.append({"time": base + s, "private_mb": trough + rise, "threads": 10, "fds": 10})
        settled.append(base + 99)
    return rows, settled


def test_the_climb_of_each_cycle_is_not_growth_when_the_troughs_stay_level():
    rows, settled = _cycles([100.0, 100.0, 100.0, 100.0])
    assert not any(r["flagged"] for r in growth.analyse_settled(rows, settled))


def test_troughs_that_keep_rising_are_growth():
    rows, settled = _cycles([100.0, 160.0, 220.0, 280.0])
    flagged = [r for r in growth.analyse_settled(rows, settled) if r["flagged"]]
    assert [r["metric"] for r in flagged] == ["private_mb"]
    assert "after the load was removed" in growth.describe("recorder", flagged[0])


def test_fewer_than_three_quiet_moments_say_nothing():
    rows, settled = _cycles([100.0, 160.0])
    assert growth.analyse_settled(rows, settled) == []


def _flat(values, window_before=60.0):
    """One reading a second; at each settle time the value is given, with `window_before` seconds of other values before it."""
    rows, settled = [], []
    for i, v in enumerate(values):
        t = 100.0 * i + 99
        for s in range(100):
            rows.append({"time": 100.0 * i + s, "private_mb": 500.0 if s < 94 else v, "threads": 10, "fds": 10})
        settled.append(t)
    return rows, settled


def test_only_the_seconds_just_before_each_quiet_moment_count():
    # 500 MB until 5 s before the quiet moment, then the real trough: widening the window would pick the 500 up.
    rows, settled = _flat([100.0, 100.0, 100.0])
    rows.append({"time": settled[0] + 1, "private_mb": 9999.0, "threads": 10, "fds": 10})  # after the moment: not counted
    private = next(r for r in growth.analyse_settled(rows, settled) if r["metric"] == "private_mb")
    assert private["first"] == 100.0 and private["last"] == 100.0 and not private["flagged"]


def test_a_steep_slope_over_a_small_rise_is_noise():
    # +1 MB every 10 s is 6 MB a minute, over the threshold, but 3 MB in all is under the floor for noise.
    rows = [{"time": float(t), "private_mb": 100.0 + t // 10, "threads": 10, "fds": 10} for t in range(0, 31)]
    result = next(r for r in growth.analyse_settled(rows, [10.0, 20.0, 30.0]) if r["metric"] == "private_mb")
    assert result["per_minute"] > result["threshold"]
    assert result["last"] - result["first"] < result["min_rise"]
    assert not result["flagged"]
    assert [r["metric"] for r in growth.analyse_settled(rows, [10.0, 20.0, 30.0]) if r["flagged"]] == []


def _stepped(seconds, step_at, rise, leak_per_minute=0.0, base=80.0):
    """Open files that sit at `base`, rise by `rise` for good at `step_at`, and leak steadily besides."""
    return make_rows(seconds, fds=lambda t: base + (rise if t >= step_at else 0.0) + leak_per_minute * t / 60.0)


class TestKnownSteps:
    def test_a_one_time_step_is_flagged_when_nothing_says_what_it_is(self):
        results = by_metric(growth.analyse(_stepped(420, 315, 6.0), min_seconds=75))
        assert results["fds"]["flagged"]

    def test_a_known_step_is_not_growth(self):
        results = by_metric(growth.analyse(_stepped(420, 315, 6.0), min_seconds=75, steps={"fds": [(315.0, 8.0)]}))
        assert not results["fds"]["flagged"]
        assert results["fds"]["per_minute"] == pytest.approx(0.0)
        assert results["fds"]["set_aside"] == pytest.approx(6.0)
        assert "6 set aside as one-time steps" in growth.describe("recorder", results["fds"])

    def test_the_time_may_be_a_little_off_either_way(self):
        for told in (313.0, 317.5):
            rows, removed = growth.without_steps(_stepped(420, 315, 6.0), "fds", [(told, 8.0)])
            assert removed == pytest.approx(6.0)
            assert {row["fds"] for row in rows} == {80.0}

    def test_a_leak_beside_the_step_is_still_flagged(self):
        rows = _stepped(420, 315, 6.0, leak_per_minute=3.0)
        results = by_metric(growth.analyse(rows, min_seconds=75, steps={"fds": [(315.0, 8.0)]}))
        assert results["fds"]["flagged"]
        assert results["fds"]["per_minute"] == pytest.approx(3.0, abs=0.3)

    def test_only_the_allowance_is_set_aside(self):
        # 40 files opened at the moment one store should have opened: 8 are the store's, the rest count.
        results = by_metric(growth.analyse(_stepped(420, 315, 40.0), min_seconds=75, steps={"fds": [(315.0, 8.0)]}))
        assert results["fds"]["set_aside"] == pytest.approx(8.0)
        assert results["fds"]["flagged"]

    def test_stores_that_open_together_are_each_set_aside(self):
        rows = make_rows(420, fds=lambda t: 80.0 + (6.0 if t >= 315 else 0.0) + (6.0 if t >= 316 else 0.0))
        out, removed = growth.without_steps(rows, "fds", [(315.0, 8.0), (316.0, 8.0)])
        assert removed == pytest.approx(12.0)
        assert {row["fds"] for row in out if row["time"] < 314 or row["time"] > 318} == {80.0}

    def test_a_rise_at_another_time_is_not_set_aside(self):
        rows, removed = growth.without_steps(_stepped(420, 315, 6.0), "fds", [(200.0, 8.0)])
        assert removed == 0.0
        assert rows == _stepped(420, 315, 6.0)

    def test_a_step_too_near_the_end_to_measure_is_left_in(self):
        rows, removed = growth.without_steps(_stepped(420, 419, 6.0), "fds", [(419.0, 8.0)])
        assert removed == 0.0

    def test_the_rows_given_are_not_changed_and_other_metrics_are_left_alone(self):
        rows = _stepped(420, 315, 6.0)
        out, _ = growth.without_steps(rows, "fds", [(315.0, 8.0)])
        assert rows[-1]["fds"] == 86.0 and out[-1]["fds"] == 80.0
        assert out[-1]["private_mb"] == rows[-1]["private_mb"] and out[-1]["threads"] == rows[-1]["threads"]

    def test_no_steps_is_as_before(self):
        rows = _stepped(420, 315, 6.0)
        assert growth.analyse(rows, min_seconds=75, steps={"fds": []}) == growth.analyse(rows, min_seconds=75)
        assert "set aside" not in growth.describe("recorder", by_metric(growth.analyse(rows, min_seconds=75))["fds"])
