import json
import pathlib
import re
import shutil
import subprocess

import pytest

from revere_harness import releases

PAGE = pathlib.Path(__file__).resolve().parent.parent / "revere_harness" / "web_page.html"


HOST = {"class": "16 cores, 64 GB"}


def _record(run_id, started, parts, pre_release=True, host=None, label="0.1 build 1", interrupted=False):
    return {"id": run_id, "label": label, "started": started, "pre_release": pre_release, "release_name": "", "host": host or HOST,
            "interrupted": interrupted, "parts": parts}


def _write(path, *items):
    path.write_text("".join(json.dumps(i) + "\n" for i in items))


def _part(name, title, status="passed", metrics=None, recorder=None, steps=None):
    return {"name": name, "title": title, "status": status, "metrics": metrics or {}, "recorder": recorder or {},
            "steps": [{"name": n, "status": st, "seconds": sec} for n, st, sec in (steps or [])]}


def test_the_baseline_is_the_newest_earlier_pre_release_run_on_the_same_kind_of_machine(tmp_path):
    path = tmp_path / "runs.jsonl"
    _write(path,
           _record("20261201-100000-full", 1, []),
           _record("20261201-110000-full", 2, [], pre_release=False),
           _record("20261201-120000-full", 3, [], host={"class": "4 cores, 8 GB"}),
           _record("20261201-130000-full", 4, [], interrupted=True),
           _record("20261202-100000-full", 5, [], pre_release=False))
    records = releases.history(path)
    assert [r["id"] for r in records] == ["20261201-100000-full", "20261201-110000-full", "20261201-120000-full", "20261202-100000-full"]
    newest = records[-1]
    assert releases.baseline(records, newest)["id"] == "20261201-100000-full"
    assert releases.baseline(records, records[0]) is None


def test_a_run_can_be_tagged_afterwards_and_the_latest_tag_wins(tmp_path):
    path = tmp_path / "runs.jsonl"
    _write(path, _record("20261201-100000-full", 1, [], pre_release=False))
    releases.tag("20261201-100000-full", True, "0.0.32-rc1", path)
    releases.tag("20261201-100000-full", True, " 0.0.32-rc2 ", path)
    only = releases.history(path)[0]
    assert only["pre_release"] is True and only["release_name"] == "0.0.32-rc2"
    releases.tag("20261201-100000-full", False, "", path)
    assert releases.history(path)[0]["pre_release"] is False


def test_a_change_over_the_floor_but_under_a_fifth_is_the_same_and_a_big_drop_is_better():
    part = lambda rss: _part("soak", "Load: short soak", recorder={"rss_max_mb": rss})
    before = _record("a", 1, [part(1000.0)])
    verdict = lambda rss: releases.compare(_record("b", 2, [part(rss)]), before)["numbers"][0]["verdict"]
    assert verdict(1150.0) == "same"   # +150 MB is over the 50 MB floor but under 20%
    assert verdict(1250.0) == "worse"
    assert verdict(700.0) == "better"
    assert verdict(960.0) == "same"    # under the floor


def test_a_pre_release_run_after_this_one_is_not_its_baseline(tmp_path):
    path = tmp_path / "runs.jsonl"
    _write(path, _record("20261201-100000-full", 1, []), _record("20261203-100000-full", 3, []), _record("20261202-100000-full", 2, []))
    records = releases.history(path)
    assert [r["id"] for r in records] == ["20261201-100000-full", "20261202-100000-full", "20261203-100000-full"]
    assert releases.baseline(records, records[1])["id"] == "20261201-100000-full"   # the later run is ignored


def test_a_number_the_earlier_run_had_and_this_one_lacks_is_gone():
    before = _record("a", 1, [_part("soak", "Load: short soak", recorder={"rss_max_mb": 900.0, "fds_max": 300})])
    now = _record("b", 2, [_part("soak", "Load: short soak", recorder={"rss_max_mb": 910.0})])
    verdicts = {n["key"]: n["verdict"] for n in releases.compare(now, before)["numbers"]}
    assert verdicts == {"rss_max_mb": "same", "fds_max": "gone"}


def test_tagging_after_a_torn_line_keeps_both_records(tmp_path):
    path = tmp_path / "runs.jsonl"
    _write(path, _record("20261201-100000-full", 1, [], pre_release=False))
    with open(path, "a") as f:
        f.write('{"id": "torn')
    releases.tag("20261201-100000-full", True, "0.0.32-rc1", path)
    assert releases.history(path)[0]["pre_release"] is True


def test_parts_and_steps_that_changed_result_are_named(tmp_path):
    before = _record("a", 1, [_part("smoke", "Smoke", steps=[("a", "passed", 1)]),
                              _part("cameras", "Fake cameras", "failed", steps=[("b", "failed", 1), ("c", "passed", 1)])])
    now = _record("b", 2, [_part("smoke", "Smoke", "failed", steps=[("a", "failed", 1)]),
                           _part("cameras", "Fake cameras", steps=[("b", "passed", 1), ("c", "passed", 1)])], label="0.1 build 2")
    cmp = releases.compare(now, before)
    assert [(p["name"], p["change"]) for p in cmp["parts"]] == [("smoke", "newly failing"), ("cameras", "fixed")]
    assert cmp["parts"][0]["steps"] == [{"name": "a", "now": "failed", "before": "passed"}]
    assert cmp["parts"][1]["steps"] == [{"name": "b", "now": "passed", "before": "failed"}]
    assert cmp["label"] == "0.1 build 2" and cmp["before_label"] == "0.1 build 1"


def test_numbers_and_step_times_are_judged_against_a_fifth_and_a_floor():
    storm = lambda m, r, st: _part("reconnect_storm", "Load: reconnect storm", metrics=m, recorder=r, steps=st)
    before = _record("a", 1, [storm({"reconnect_slowest_s": 20.0, "reconnect_median_s": 6.0},
                                    {"cpu_max": 400.0, "rss_max_mb": 1000.0, "threads_max": 150, "fds_max": 300}, [("storm", "passed", 100.0), ("quick", "passed", 2.0)])])
    now = _record("b", 2, [storm({"reconnect_slowest_s": 52.0, "reconnect_median_s": 7.0},
                                 {"cpu_max": 380.0, "rss_max_mb": 1300.0, "threads_max": 150, "fds_max": 300}, [("storm", "passed", 160.0), ("quick", "passed", 3.5)])])
    cmp = releases.compare(now, before)
    verdicts = {n["key"]: n["verdict"] for n in cmp["numbers"]}
    assert verdicts == {"reconnect_slowest_s": "worse", "reconnect_median_s": "same", "cpu_max": "same",
                        "rss_max_mb": "worse", "threads_max": "same", "fds_max": "same"}
    assert {n["key"] for n in cmp["worse"]} == {"reconnect_slowest_s", "rss_max_mb"}
    slowest = next(n for n in cmp["numbers"] if n["key"] == "reconnect_slowest_s")
    assert slowest["delta"] == 32.0 and slowest["before"] == 20.0 and slowest["now"] == 52.0
    assert [(d["name"], d["verdict"]) for d in cmp["durations"]] == [("storm", "worse")]  # 2 -> 3.5 s is under the floor


def test_a_part_left_out_or_added_is_reported_not_compared():
    before = _record("a", 1, [_part("smoke", "Smoke"), _part("soak", "Load: short soak")])
    now = _record("b", 2, [_part("smoke", "Smoke"), _part("cameras", "Fake cameras")])
    cmp = releases.compare(now, before)
    assert cmp["left_out"] == ["Load: short soak"]
    assert [(p["name"], p["change"]) for p in cmp["parts"]] == [("smoke", "same"), ("cameras", "new")]


def _rows(data):
    html = PAGE.read_text()
    func = re.search(r"const CHANGE_WORDS.*?\nfunction releaseRows\(.*?\n\}\n", html, re.S).group(0)
    out = subprocess.run(["node", "-e", func + f"\nconsole.log(JSON.stringify(releaseRows({json.dumps(data)})));"],
                         capture_output=True, text=True, check=True).stdout
    return json.loads(out)


@pytest.mark.skipif(shutil.which("node") is None, reason="node is not installed")
def test_the_page_turns_a_comparison_into_rows():
    data = {"release": {"parts": []}, "comparison": {
        "parts": [{"title": "Smoke", "now": "failed", "before": "passed", "change": "newly failing", "steps": [{"name": "a", "now": "failed", "before": "passed"}]}],
        "durations": [{"title": "Recording", "name": "grows", "now": 30.0, "before": 10.0, "verdict": "worse"}], "numbers": [{"title": "Load: reconnect storm", "label": "Slowest reconnect", "unit": "s", "now": 52.0, "before": 20.0, "delta": 32.0, "verdict": "worse"},
                    {"title": "Load: reconnect storm", "label": "Recorder threads, peak", "unit": "", "now": 150, "before": None, "delta": None, "verdict": "new"}],
        "left_out": ["Discovery"]}}
    rows = _rows(data)
    assert rows["parts"][0] == {"title": "Smoke", "now": "failed", "before": "passed", "change": "newly failing", "cls": "newly-failing",
                                "steps": ["a: passed → failed"]}
    assert rows["numbers"][0]["change"] == "+32.0 s" and rows["numbers"][0]["cls"] == "worse" and rows["numbers"][0]["now"] == "52.0 s"
    assert rows["numbers"][1]["before"] == "—" and rows["numbers"][1]["change"] == "new"
    assert rows["left_out"] == ["Discovery"]
    assert rows["durations"] == [{"text": "Recording: grows took 30.0 s, was 10.0 s", "cls": "worse"}]


@pytest.mark.skipif(shutil.which("node") is None, reason="node is not installed")
def test_a_first_release_run_has_rows_for_its_parts_and_nothing_to_compare():
    rows = _rows({"release": {"parts": [{"title": "Smoke", "status": "passed"}]}, "comparison": None})
    assert rows["parts"] == [{"title": "Smoke", "now": "passed", "before": "", "change": "", "cls": "none", "steps": []}]
    assert rows["numbers"] == []


def test_the_styles_the_release_panel_relies_on_exist():
    html = PAGE.read_text()
    for rule in (".release-box {", ".release-box table {", ".release-box .worse", ".release-box .tag-row {"):
        assert rule in html
