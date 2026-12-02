import json
import pathlib
import re
import shutil
import subprocess

import pytest

PAGE = pathlib.Path(__file__).resolve().parent.parent / "revere_harness" / "web_page.html"
needs_node = pytest.mark.skipif(shutil.which("node") is None, reason="node is not installed")


def _lanes(events):
    """Run the page's own buildLanes() under node on a list of events."""
    html = PAGE.read_text()
    words = re.search(r"const FAULT_WORDS = \{.*?\};\n", html, re.S).group(0)
    func = re.search(r"function buildLanes\(.*?\n\}\n", html, re.S).group(0)
    script = f"{words}\n{func}\nconsole.log(JSON.stringify(buildLanes({json.dumps(events)})));"
    return json.loads(subprocess.run(["node", "-e", script], capture_output=True, text=True, check=True).stdout)


def _run(*events, t0=100.0):
    return [{"type": "run_started", "t": t0}] + [dict(e, t=t0 + e["t"]) for e in events]


def _fault(t, camera, action, down):
    return {"type": "fault", "t": t, "camera": camera, "action": action, "down": down}


def _streams(t, **cams):
    return {"type": "streams", "t": t, "cameras": {n: {"receiving": r, "failed": False} for n, r in cams.items()}}


def _segments(model, camera):
    return [(round(s["from"]), round(s["to"]), s["state"]) for s in model["cams"][camera]["segments"]]


@needs_node
def test_a_storm_cycle_is_green_grey_red_green_with_the_recovery_time():
    model = _lanes(_run(_streams(1, cam001=True), _fault(10, "cam001", "unplug", True), _streams(34, cam001=False),
                        _fault(40, "cam001", "plug", False), _streams(46, cam001=True), {"type": "tick", "t": 60}))
    assert _segments(model, "cam001") == [(1, 10, "up"), (10, 40, "down"), (40, 46, "lost"), (46, 60, "up")]
    recoveries = model["cams"]["cam001"]["recoveries"]
    assert [round(r["seconds"], 1) for r in recoveries] == [6.0]


@needs_node
def test_a_camera_that_stops_receiving_without_being_cut_off_is_red_until_it_returns():
    model = _lanes(_run(_streams(1, cam002=True), _streams(20, cam002=False), _streams(30, cam002=True), {"type": "tick", "t": 40}))
    assert _segments(model, "cam002") == [(1, 20, "up"), (20, 30, "lost"), (30, 40, "up")]
    assert round(model["cams"]["cam002"]["recoveries"][0]["seconds"]) == 10


@needs_node
def test_plugging_in_a_camera_the_recorder_never_lost_is_not_a_reconnect():
    model = _lanes(_run(_streams(1, cam003=True), _fault(5, "cam003", "unplug", True), _fault(10, "cam003", "plug", False),
                        {"type": "tick", "t": 20}))
    assert _segments(model, "cam003") == [(1, 5, "up"), (5, 10, "down"), (10, 20, "up")]
    assert model["cams"]["cam003"]["recoveries"] == []


@needs_node
def test_a_slow_link_is_not_a_cut():
    model = _lanes(_run(_streams(1, cam004=True), _fault(5, "cam004", "slow", None), {"type": "tick", "t": 20}))
    assert _segments(model, "cam004") == [(1, 20, "up")]


@needs_node
def test_the_ticker_says_what_the_harness_did_and_when_the_recorder_got_the_camera_back():
    model = _lanes(_run(_streams(1, cam001=True), _fault(10, "cam001", "unplug", True), _streams(34, cam001=False),
                        _fault(40, "cam001", "plug", False), _streams(46, cam001=True)))
    assert [item["text"] for item in model["ticker"]] == [
        "cam001 cut off by the harness", "cam001 plugged back in by the harness",
        "cam001 receiving again, 6.0 s after it could be reached"]


@needs_node
def test_the_recorder_lane_starts_at_its_first_sample_and_the_run_ends_at_the_latest_event():
    model = _lanes(_run({"type": "sample", "t": 3, "label": "recorder"}, {"type": "tick", "t": 30}))
    assert model["recorderFrom"] == 3 and model["tEnd"] == 30


@needs_node
def test_a_run_with_no_cameras_has_no_lanes():
    assert _lanes(_run({"type": "tick", "t": 5}))["cams"] == {}


def test_the_page_draws_the_lanes_from_the_events_it_receives():
    html = PAGE.read_text()
    handler = html[html.index("src.onmessage"):html.index("// The stream is over")]
    assert "renderLanes(lanesBox, laneEvents)" in handler
    assert "'fault'" in handler and "'streams'" in handler


@needs_node
def test_a_removed_camera_ends_its_lane_instead_of_showing_down():
    model = _lanes(_run(_streams(1, cam005=True), _fault(10, "cam005", "removed", None), {"type": "tick", "t": 30}))
    assert _segments(model, "cam005") == [(1, 10, "up"), (10, 30, "removed")]
    assert model["ticker"][-1]["text"] == "cam005 removed from the recorder by the harness"


@needs_node
def test_a_camera_added_back_after_removal_gets_its_lane_again():
    model = _lanes(_run(_streams(1, cam005=True), _fault(10, "cam005", "removed", None), _streams(20, cam005=True),
                        {"type": "tick", "t": 30}))
    assert _segments(model, "cam005") == [(1, 10, "up"), (10, 20, "removed"), (20, 30, "up")]
