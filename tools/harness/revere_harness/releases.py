"""Pre-release runs: a finished full check, set against the last pre-release run on the same kind of machine.

The history is one append-only file (full.history_dir()/runs.jsonl): a line per finished check holding everything a
comparison needs, so it works after the run folders or the worktree are gone. A line may also re-tag an earlier run
({"type": "tag", "id": ..., "pre_release": ..., "release_name": ...}); the latest tag wins.

A number counts as worse when it grew by more than a fifth (and by more than a floor, so a one-second wobble in a
two-second reconnect is not a finding); better when it shrank by as much. A step that got slower is reported the same way.
"""
from __future__ import annotations

import json
import pathlib

from revere_harness import full

RELATIVE = 0.20
# (key in a part's "metrics"/"recorder", label, unit, floor below which a change is noise)
METRICS = [
    ("reconnect_slowest_s", "Slowest reconnect", "s", 2.0),
    ("reconnect_median_s", "Median reconnect", "s", 2.0),
]
RECORDER = [
    ("cpu_max", "Recorder CPU, peak", "%", 25.0),
    ("rss_max_mb", "Recorder memory, peak", "MB", 50.0),
    ("rss_last_mb", "Recorder memory, at the end", "MB", 50.0),
    ("threads_max", "Recorder threads, peak", "", 10),
    ("fds_max", "Recorder file descriptors, peak", "", 20),
]
STEP_SECONDS_FLOOR = 5.0


def history(path: pathlib.Path | None = None) -> list[dict]:
    """Every finished full check, oldest first, with the latest tag applied."""
    path = path or full.history_dir() / "runs.jsonl"
    records: dict[str, dict] = {}
    try:
        lines = path.read_text().splitlines()
    except OSError:
        return []
    for line in lines:
        try:
            item = json.loads(line)
        except ValueError:
            continue
        if not isinstance(item, dict):
            continue
        if item.get("type") == "tag":
            target = records.get(item.get("id"))
            if target is not None:
                target["pre_release"] = bool(item.get("pre_release"))
                target["release_name"] = str(item.get("release_name") or "")
        elif item.get("id") and not item.get("interrupted"):
            records[item["id"]] = item
    return sorted(records.values(), key=lambda r: r.get("started", 0))


def tag(run_id: str, pre_release: bool, release_name: str, path: pathlib.Path | None = None) -> None:
    path = path or full.history_dir() / "runs.jsonl"
    path.parent.mkdir(parents=True, exist_ok=True)
    with open(path, "a") as f:
        f.write(json.dumps({"type": "tag", "id": run_id, "pre_release": bool(pre_release), "release_name": str(release_name).strip()[:80]}) + "\n")


def baseline(records: list[dict], record: dict) -> dict | None:
    """The newest pre-release run before this one, on a machine of the same class."""
    for other in reversed(records):
        if (other["id"] != record["id"] and other.get("started", 0) < record.get("started", 0) and other.get("pre_release")
                and other.get("host", {}).get("class") == record.get("host", {}).get("class")):
            return other
    return None


def _judge(now: float, before: float, floor: float) -> str:
    change = now - before
    if abs(change) <= floor or abs(change) <= abs(before) * RELATIVE:
        return "same"
    return "worse" if change > 0 else "better"


def _number_rows(part: dict, now: dict, before: dict, table: list) -> list[dict]:
    rows = []
    for key, label, unit, floor in table:
        if key not in now and key not in before:
            continue
        a, b = now.get(key), before.get(key)
        row = {"part": part["name"], "title": part["title"], "key": key, "label": label, "unit": unit,
               "now": a, "before": b, "delta": None, "verdict": "same"}
        if a is not None and b is not None:
            row["delta"] = round(a - b, 1)
            row["verdict"] = _judge(a, b, floor)
        else:
            row["verdict"] = "new" if b is None else "gone"
        rows.append(row)
    return rows


def compare(now: dict, before: dict) -> dict:
    """What got better or worse between two runs, over the parts both ran."""
    before_parts = {p["name"]: p for p in before["parts"]}
    now_parts = {p["name"] for p in now["parts"]}
    parts, numbers, slower = [], [], []
    for part in now["parts"]:
        old = before_parts.get(part["name"])
        old_steps = {s["name"]: s for s in (old or {}).get("steps", [])}
        new_steps = {s["name"]: s for s in part.get("steps", [])}
        changed = []
        for name in new_steps.keys() | old_steps.keys():
            a, b = new_steps.get(name), old_steps.get(name)
            if (a and a["status"]) != (b and b["status"]) and not (a and b and a["status"] == b["status"]):
                changed.append({"name": name, "now": a["status"] if a else None, "before": b["status"] if b else None})
            elif a and b and _judge(a["seconds"], b["seconds"], STEP_SECONDS_FLOOR) != "same":
                slower.append({"title": part["title"], "name": name, "now": a["seconds"], "before": b["seconds"],
                               "verdict": _judge(a["seconds"], b["seconds"], STEP_SECONDS_FLOOR)})
        changed.sort(key=lambda c: c["name"])
        if old is None:
            change = "new"
        elif old["status"] == part["status"]:
            change = "same"
        else:
            change = "fixed" if part["status"] == "passed" else "newly failing"
        parts.append({"name": part["name"], "title": part["title"], "now": part["status"], "before": old["status"] if old else None,
                      "change": change, "steps": changed})
        if old is not None:
            numbers += _number_rows(part, part.get("metrics", {}), old.get("metrics", {}), METRICS)
            numbers += _number_rows(part, part.get("recorder", {}), old.get("recorder", {}), RECORDER)
    return {
        "run": now["id"], "label": now["label"], "before": before["id"], "before_label": before["label"],
        "before_name": before.get("release_name", ""), "parts": parts, "numbers": numbers, "durations": slower,
        "left_out": [p["title"] for p in before["parts"] if p["name"] not in now_parts],
        "worse": [n for n in numbers if n["verdict"] == "worse"],
    }
