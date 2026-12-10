"""Flags resource growth: fits a line to the second half of a run and compares its slope with a threshold."""

from __future__ import annotations

from typing import TYPE_CHECKING, Any

if TYPE_CHECKING:
    pass

# Private memory, not resident: mapped recording files make resident memory grow by design.
THRESHOLDS: dict[str, float] = {"private_mb": 2.0, "threads": 0.5, "fds": 0.5}
# A rise smaller than this, from the start to the end of the judged part, is taken as noise
# however steep the fitted line is: a client that connects, a buffer that fills once.
NOISE: dict[str, float] = {"private_mb": 4.0, "threads": 2.0, "fds": 4.0}


def min_rise(metric: str, minutes: float) -> float:
    """The rise a metric must show over a judged part of this length before it counts as growth.

    Half of what steady growth at the threshold rate would add in that time, and never less than NOISE.
    So a longer run catches slower growth: at 2 MB a minute, 4 MB for a judged part of up to four
    minutes, 15 MB for one of fifteen.
    """
    return max(NOISE[metric], 0.5 * THRESHOLDS[metric] * minutes)


def slope_per_minute(points: list[tuple[float, float]]) -> float:
    """Least-squares slope of value over time (seconds), times 60.

    Returns 0.0 for fewer than 2 points or no time spread.
    """
    if len(points) < 2:
        return 0.0

    t_values = [p[0] for p in points]
    v_values = [p[1] for p in points]

    min_t = min(t_values)
    max_t = max(t_values)

    if min_t == max_t:
        return 0.0

    n = len(points)
    sum_t = sum(t_values)
    sum_v = sum(v_values)
    sum_tv = sum(t * v for t, v in points)
    sum_t2 = sum(t * t for t in t_values)

    numerator = n * sum_tv - sum_t * sum_v
    denominator = n * sum_t2 - sum_t * sum_t

    if denominator == 0:
        return 0.0

    slope_per_second = numerator / denominator
    return slope_per_second * 60.0


def _median(values: list[float]) -> float:
    ordered = sorted(values)
    return ordered[len(ordered) // 2]


# Around a known step: how far its time may be from the sample that shows it, and how much of the metric on each side
# says what it was before and after.
STEP_SETTLE_S = 3.0
STEP_WINDOW_S = 6.0


def without_steps(rows: list[dict[str, Any]], metric: str, steps: list[tuple[float, float]]) -> tuple[list[dict[str, Any]], float]:
    """The rows with a metric's known one-time steps taken out, and how much was taken out in all.

    A step is (time, allowance): something the process did once, by design, that raised the metric for good, such as
    opening a file it then keeps open. It is not growth, but a line fitted across it has a slope. The rise is measured
    where it happened (the metric's median just after the time, less its median just before) and every later row is
    lowered by it, by the allowance at most. So only what rose at that moment is set aside: a rise anywhere else, or
    more than the allowance there, still counts. A step too near either end to measure is left in.
    """
    out = [dict(row) for row in rows]
    removed = 0.0
    for at, allowance in sorted(steps):
        before = [r[metric] for r in out if metric in r and at - STEP_SETTLE_S - STEP_WINDOW_S <= r["time"] < at - STEP_SETTLE_S]
        after = [r[metric] for r in out if metric in r and at + STEP_SETTLE_S < r["time"] <= at + STEP_SETTLE_S + STEP_WINDOW_S]
        if not before or not after:
            continue
        level = _median(before)
        rise = min(allowance, _median(after) - level)
        if rise <= 0:
            continue
        # From the first sample that shows it; one between the time's two sides, if none of them does yet.
        showing = [r["time"] for r in out if metric in r and at - STEP_SETTLE_S <= r["time"] <= at + STEP_SETTLE_S
                   and r[metric] >= level + rise / 2.0]
        start = showing[0] if showing else at + STEP_SETTLE_S
        for row in out:
            if metric in row and row["time"] >= start:
                row[metric] -= rise
        removed += rise
    return out, removed


def analyse(rows: list[dict[str, Any]], min_seconds: float = 60.0, since: float | None = None,
            steps: dict[str, list[tuple[float, float]]] | None = None) -> list[dict[str, Any]]:
    """Analyse resource growth in the second half of a run, or of the part of it after `since`.

    `steps` are a metric's known one-time steps (without_steps): they are taken out before the line is fitted, and a
    result says how much was, as "set_aside".

    The first half is left out, so growth while the load settles is ignored. If the second half
    covers less than min_seconds, returns [] (too short to judge).
    For each metric in THRESHOLDS returns {"metric", "per_minute": slope, "threshold", "first", "last",
    "min_rise", "flagged"}. "first" and "last" are medians of the first and the last quarter of that
    half, so one odd sample does not decide. A metric is flagged only when its slope is above the
    threshold and it also rose by more than min_rise(metric, minutes of that half).
    """
    set_aside: dict[str, float] = {}
    for metric, known in (steps or {}).items():
        rows, set_aside[metric] = without_steps(rows, metric, known)
    if since is not None:
        rows = [row for row in rows if row["time"] >= since]
    if not rows:
        return []
    times = [row["time"] for row in rows]
    mid_time = (min(times) + max(times)) / 2.0
    half = [row for row in rows if row["time"] >= mid_time]
    if not half or half[-1]["time"] - half[0]["time"] < min_seconds:
        return []

    minutes = (half[-1]["time"] - half[0]["time"]) / 60.0
    results = []
    for metric, threshold in THRESHOLDS.items():
        values = [(r["time"], r[metric]) for r in half if metric in r]
        if len(values) < 8:
            continue
        quarter = max(1, len(values) // 4)
        first_val = _median([v for _, v in values[:quarter]])
        last_val = _median([v for _, v in values[-quarter:]])
        slope = slope_per_minute(values)
        results.append({
            "metric": metric,
            "per_minute": slope,
            "threshold": threshold,
            "first": first_val,
            "last": last_val,
            "min_rise": min_rise(metric, minutes),
            "flagged": slope > threshold and (last_val - first_val) > min_rise(metric, minutes),
        })
        if set_aside.get(metric):
            results[-1]["set_aside"] = set_aside[metric]
    return results


def analyse_settled(rows: list[dict[str, Any]], settled: list[float], window: float = 5.0) -> list[dict[str, Any]]:
    """Judge growth by the values at the quiet moments of a run that rises and falls by design.

    `settled` are times (as in rows) when the load had just been taken away, e.g. after every camera was
    removed. At each, a metric's value is the median of the samples in the `window` seconds before it.
    Needs three such moments. Same result shape as analyse; the slope is over those values only.
    """
    if len(settled) < 3:
        return []
    results = []
    for metric, threshold in THRESHOLDS.items():
        points = []
        for t in settled:
            near = [r[metric] for r in rows if t - window <= r["time"] <= t and metric in r]
            if near:
                points.append((t, _median(near)))
        if len(points) < 3:
            continue
        minutes = (points[-1][0] - points[0][0]) / 60.0
        slope = slope_per_minute(points)
        rise = points[-1][1] - points[0][1]
        results.append({
            "metric": metric, "per_minute": slope, "threshold": threshold, "first": points[0][1], "last": points[-1][1],
            "min_rise": min_rise(metric, minutes), "flagged": slope > threshold and rise > min_rise(metric, minutes),
            "basis": f"over {len(points)} points after the load was removed",
        })
    return results


def describe(label: str, result: dict[str, Any]) -> str:
    """Describe a growth check result.

    e.g. "recorder private_mb grew 3.2 per minute over the second half of the run (61.0 -> 77.0), threshold 2.0"
    """
    metric = result["metric"]
    slope = result["per_minute"]
    threshold = result["threshold"]
    first_val = result["first"]
    last_val = result["last"]

    basis = result.get("basis", "over the second half of the run")
    aside = f"; {result['set_aside']:g} set aside as one-time steps" if result.get("set_aside") else ""
    return (
        f"{label} {metric} grew {slope:.1f} per minute {basis} "
        f"({first_val:.1f} -> {last_val:.1f}), threshold {threshold}{aside}"
    )