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
    words = "".join(m.group(0) for m in re.finditer(r"const FAULT_(?:CAUSE|WORDS) = \{.*?\};\n", html, re.S))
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
    assert "scheduleLanes()" in handler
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


@needs_node
def test_overlapping_faults_keep_the_camera_grey_until_the_last_one_ends():
    model = _lanes(_run(_streams(1, cam001=True), _fault(10, "cam001", "unplug", True), _fault(20, "cam001", "stall on", True),
                        _fault(30, "cam001", "plug", False), _streams(35, cam001=False), _fault(50, "cam001", "stall off", False),
                        _streams(56, cam001=True), {"type": "tick", "t": 70}))
    assert _segments(model, "cam001") == [(1, 10, "up"), (10, 50, "down"), (50, 56, "lost"), (56, 70, "up")]
    assert [round(r["seconds"]) for r in model["cams"]["cam001"]["recoveries"]] == [6]  # counted from the last fault's end


@needs_node
def test_a_camera_re_added_after_removal_is_starting_not_lost_and_is_no_recovery():
    model = _lanes(_run(_streams(1, cam005=True), _fault(10, "cam005", "removed", None), _streams(20, cam005=False),
                        _streams(26, cam005=True), {"type": "tick", "t": 40}))
    assert _segments(model, "cam005") == [(1, 10, "up"), (10, 20, "removed"), (20, 26, "starting"), (26, 40, "up")]
    assert model["cams"]["cam005"]["recoveries"] == []


@needs_node
def test_a_camera_that_has_not_yet_received_anything_is_starting():
    model = _lanes(_run(_streams(1, cam006=False), _streams(9, cam006=True), {"type": "tick", "t": 20}))
    assert _segments(model, "cam006") == [(1, 9, "starting"), (9, 20, "up")]


@needs_node
def test_a_removal_clears_a_pending_recovery_and_any_fault_still_on():
    model = _lanes(_run(_streams(1, cam007=True), _fault(5, "cam007", "unplug", True), _fault(8, "cam007", "removed", None),
                        _streams(15, cam007=True), {"type": "tick", "t": 30}))
    assert _segments(model, "cam007") == [(1, 5, "up"), (5, 8, "down"), (8, 15, "removed"), (15, 30, "up")]


def _merge(segments, minimum):
    html = PAGE.read_text()
    func = re.search(r"const LANE_SEVERITY = \{.*?\};\n", html, re.S).group(0) + re.search(r"function mergeSegments\(.*?\n\}\n", html, re.S).group(0)
    script = f"{func}\nconsole.log(JSON.stringify(mergeSegments({json.dumps(segments)}, {minimum})));"
    return json.loads(subprocess.run(["node", "-"], input=script, capture_output=True, text=True, check=True).stdout)


def _plain(merged):
    return [{k: v for k, v in m.items() if k != "share"} for m in merged]


def _seg(a, b, state):
    return {"from": a, "to": b, "state": state}


@needs_node
def test_neighbours_in_the_same_state_are_one_bar():
    merged = _plain(_merge([_seg(0, 10, "up"), _seg(10, 20, "up"), _seg(20, 30, "down")], 0.5))
    assert merged == [_seg(0, 20, "up"), _seg(20, 30, "down")]


@needs_node
def test_a_flapping_camera_over_a_long_run_is_a_few_rectangles():
    segments = [_seg(i, i + 1, "up" if i % 2 == 0 else "lost") for i in range(0, 3600)]
    merged = _merge(segments, 5)
    assert len(merged) <= 3600 / 5 + 1 and len(merged) < 3600 / 2  # one bar per pixel at most, not one per flap
    assert all(m["state"] == "lost" for m in merged)  # each pixel holds a loss, so it shows the loss


@needs_node
def test_an_hour_of_events_for_eight_cameras_builds_quickly():
    events = [{"type": "run_started", "t": 0}]
    for i in range(1, 3600, 2):
        for cam in range(1, 9):
            events.append({"type": "streams", "t": i, "cameras": {f"cam{cam:03d}": {"receiving": i % 4 == 1, "failed": False}}})
    html = PAGE.read_text()
    consts = "".join(m.group(0) for m in re.finditer(r"const FAULT_(?:CAUSE|WORDS) = \{.*?\};\n", html, re.S))
    func = re.search(r"function buildLanes\(.*?\n\}\n", html, re.S).group(0)
    script = f"{consts}\n{func}\nconst ev = {json.dumps(events)};\nconst t = Date.now();\nbuildLanes(ev);\nconsole.log(Date.now() - t);"
    elapsed_ms = int(subprocess.run(["node", "-"], input=script, capture_output=True, text=True, check=True).stdout)
    assert elapsed_ms < 1000


def test_the_lanes_are_drawn_on_a_timer_and_once_more_when_the_run_ends():
    html = PAGE.read_text()
    handler = html[html.index("src.onmessage"):html.index("// The stream is over")]
    assert "renderLanes(lanesBox, laneEvents)" not in handler and "scheduleLanes()" in handler
    finish = html[html.index("function finish()"):html.index("loadPastRuns();", html.index("function finish()"))]
    assert "laneDraws.flush()" in finish


@needs_node
def test_a_five_second_loss_in_an_hour_still_shows_as_a_red_pixel_not_green():
    merged = _merge([_seg(0, 1000, "up"), _seg(1000, 1005, "lost"), _seg(1005, 3600, "up")], 3600 / 540)
    assert [m["state"] for m in merged] == ["up", "lost", "up"]
    lost = merged[1]
    assert lost["from"] == 1000 and lost["to"] - lost["from"] >= 3600 / 540 - 1e-9  # at least a pixel wide
    assert merged[2]["from"] >= lost["to"] - 1e-9


@needs_node
def test_the_most_serious_state_wins_when_stretches_are_gathered():
    # red over starting over grey over green, inside one pixel
    for states, winner in ((["up", "down"], "down"), (["down", "starting", "up"], "starting"),
                           (["up", "starting", "lost", "down"], "lost"), (["up", "up"], "up")):
        segments = [_seg(i * 0.1, (i + 1) * 0.1, st) for i, st in enumerate(states)]
        merged = _merge(segments, 1)
        assert len(merged) == 1 and merged[0]["state"] == winner


def _scheduler(events):
    """Drive makeLaneScheduler() with a fake clock: events is a list of 'schedule' / 'fire' / 'flush' steps."""
    html = PAGE.read_text()
    func = re.search(r"function makeLaneScheduler\(.*?\n\}\n", html, re.S).group(0)
    script = f"""{func}
let draws = 0, pending = null, nextId = 1, sets = 0, cleared = 0;
const timers = {{ set: (f, ms) => {{ sets++; pending = f; return nextId++; }}, clear: id => {{ cleared++; pending = null; }} }};
const sched = makeLaneScheduler(() => {{ draws++; }}, 500, timers);
for(const step of {json.dumps(events)}) {{
  if(step === 'schedule') sched.schedule();
  else if(step === 'fire') {{ if(pending) {{ const f = pending; pending = null; f(); }} }}
  else if(step === 'flush') sched.flush();
}}
console.log(JSON.stringify({{ draws, sets, cleared }}));
"""
    return json.loads(subprocess.run(["node", "-"], input=script, capture_output=True, text=True, check=True).stdout)


@needs_node
def test_many_events_within_the_delay_make_one_draw():
    assert _scheduler(["schedule"] * 50 + ["fire"]) == {"draws": 1, "sets": 1, "cleared": 0}


@needs_node
def test_events_after_a_draw_schedule_the_next_one():
    assert _scheduler(["schedule", "fire", "schedule", "schedule", "fire"]) == {"draws": 2, "sets": 2, "cleared": 0}


@needs_node
def test_the_end_of_the_run_draws_the_last_picture_and_drops_the_pending_timer():
    assert _scheduler(["schedule", "schedule", "flush", "fire"]) == {"draws": 1, "sets": 1, "cleared": 1}
    assert _scheduler(["flush"])["draws"] == 1  # nothing pending: it still draws once


def _render(segments_by_camera):
    """Run renderLanes() under node with a tiny DOM stub; returns the paths it made, per camera."""
    html = PAGE.read_text()
    consts = "".join(m.group(0) for m in re.finditer(r"const (?:FAULT_CAUSE|FAULT_WORDS|LANE_SEVERITY|LANE_COLORS|LOSS_LEVELS) = [\[{{].*?[\]}}];\n", html, re.S))
    funcs = "\n".join(re.search(rf"function {n}\(.*?\n\}}\n", html, re.S).group(0) for n in ("buildLanes", "mergeSegments", "renderLanes"))
    script = f"""{consts}
{funcs}
const made = [];
const node = tag => ({{ tag, attrs: {{}}, kids: [], style: {{}}, setAttribute(k, v) {{ this.attrs[k] = v; }}, appendChild(k) {{ this.kids.push(k); return k; }} }});
const document = {{ createElementNS: (ns, tag) => node(tag) }};
const el = (tag, cls, text) => ({{ tag, cls, text, kids: [], attrs: {{}}, appendChild(k) {{ this.kids.push(k); return k; }} }});
const box = node('div'); box.innerHTML = '';
const events = {json.dumps(segments_by_camera)};
renderLanes(box, events);
const svg = box.kids[0];
console.log(JSON.stringify(svg.kids.filter(k => k.tag === 'path' && k.attrs.fill !== 'none').map(k => ({{ fill: k.attrs.fill, d: k.attrs.d, opacity: k.attrs['fill-opacity'] }}))));
"""
    return json.loads(subprocess.run(["node", "-"], input=script, capture_output=True, text=True, check=True).stdout)


@needs_node
def test_rendering_merges_a_flapping_camera_into_one_path_per_state():
    events = [{"type": "run_started", "t": 0}]
    for i in range(1, 3600, 2):
        events.append({"type": "streams", "t": i, "cameras": {"cam001": {"receiving": i % 4 == 1, "failed": False}}})
    events.append({"type": "tick", "t": 3600})
    paths = _render(events)
    assert len(paths) <= 2  # green and red, however many flaps there were
    assert sum(p["d"].count("M") for p in paths) <= 600  # a pixel column at most, not one rectangle per flap (1800)
    assert len({p["fill"] for p in paths}) == len(paths)   # one path per state


@needs_node
def test_rendering_keeps_a_short_outage_visible_in_a_long_run():
    events = [{"type": "run_started", "t": 0}, {"type": "streams", "t": 1, "cameras": {"cam001": {"receiving": True, "failed": False}}},
              {"type": "streams", "t": 1000, "cameras": {"cam001": {"receiving": False, "failed": False}}},
              {"type": "streams", "t": 1005, "cameras": {"cam001": {"receiving": True, "failed": False}}}, {"type": "tick", "t": 3600}]
    red = [p for p in _render(events) if p["fill"] == "var(--err)"]
    assert len(red) == 1 and red[0]["d"].count("M") == 1
    width = float(red[0]["d"].split("h")[1].split("v")[0])
    assert width >= 1


def test_the_page_draws_only_through_the_scheduler_and_flushes_it_when_the_run_ends():
    html = PAGE.read_text()
    connect = html[html.index("function connectEvents("):html.index("function openRun") if "function openRun" in html[html.index("function connectEvents("):] else len(html)]
    assert connect.count("renderLanes(") == 1                       # one call, inside the scheduler's draw function
    assert "makeLaneScheduler(() => renderLanes(lanesBox, laneEvents)" in connect
    assert "laneDraws.schedule()" in connect
    finish = connect[connect.index("function finish()"):]
    assert "laneDraws.flush()" in finish[:finish.index("loadPastRuns()")]


@needs_node
def test_recovery_ticks_are_one_path_per_lane_with_at_most_one_per_pixel_column():
    events = [{"type": "run_started", "t": 0}, {"type": "streams", "t": 1, "cameras": {"cam001": {"receiving": True, "failed": False}}}]
    for i in range(0, 600):  # 600 recoveries an hour, many inside one pixel column (6.7 s each)
        t = 10 + i * 5.5
        events.append({"type": "fault", "t": t, "camera": "cam001", "action": "unplug", "down": True})
        events.append({"type": "streams", "t": t + 1, "cameras": {"cam001": {"receiving": False, "failed": False}}})
        events.append({"type": "fault", "t": t + 2, "camera": "cam001", "action": "plug", "down": False})
        events.append({"type": "streams", "t": t + 3, "cameras": {"cam001": {"receiving": True, "failed": False}}})
    events.append({"type": "tick", "t": 3600})
    html = PAGE.read_text()
    consts = "".join(m.group(0) for m in re.finditer(r"const (?:FAULT_CAUSE|FAULT_WORDS|LANE_SEVERITY|LANE_COLORS|LOSS_LEVELS) = [\[{].*?[\]}];\n", html, re.S))
    funcs = "\n".join(re.search(rf"function {n}\(.*?\n\}}\n", html, re.S).group(0) for n in ("buildLanes", "mergeSegments", "renderLanes"))
    script = f"""{consts}
{funcs}
const node = tag => ({{ tag, attrs: {{}}, kids: [], style: {{}}, setAttribute(k, v) {{ this.attrs[k] = v; }}, appendChild(k) {{ this.kids.push(k); return k; }} }});
const document = {{ createElementNS: (ns, tag) => node(tag) }};
const el = (tag, cls, text) => ({{ tag, cls, text, kids: [], attrs: {{}}, appendChild(k) {{ this.kids.push(k); return k; }} }});
const box = node('div');
renderLanes(box, {json.dumps(events)});
const kids = box.kids[0].kids;
console.log(JSON.stringify({{ lines: kids.filter(k => k.tag === 'line').length,
  ticks: kids.filter(k => k.tag === 'path' && k.attrs.stroke).map(k => (k.attrs.d.match(/M/g) || []).length) }}));
"""
    out = json.loads(subprocess.run(["node", "-"], input=script, capture_output=True, text=True, check=True).stdout)
    assert out["lines"] == 0
    assert len(out["ticks"]) == 2 and max(out["ticks"]) <= 560  # the lane's and the recorder's, each a pixel column at most


@needs_node
def test_a_pixel_that_is_mostly_up_is_a_faint_red_and_a_mostly_lost_one_is_strong():
    # in a 6.7 s pixel: 1 s lost then up, versus 6 s lost
    faint = _merge([_seg(0, 1, "lost"), _seg(1, 6, "up")], 6.7)
    strong = _merge([_seg(0, 6, "lost"), _seg(6, 6.5, "up")], 6.7)
    assert faint[0]["state"] == "lost" and round(faint[0]["share"], 2) == round(1 / 6.7, 2)
    assert strong[0]["state"] == "lost" and strong[0]["share"] > 0.85


@needs_node
def test_a_real_stretch_of_loss_is_full_strength():
    assert _merge([_seg(0, 100, "lost")], 6.7)[0]["share"] == 1


@needs_node
def test_rendering_floors_the_shade_of_a_short_loss_and_shades_by_share():
    # a pixel is 7.8 s here: 5 s lost is a share of 0.64 -> level 0.7; 1 s lost -> share 0.13 -> the floor, 0.5
    def red_levels(loss):
        events = [{"type": "run_started", "t": 0}, {"type": "streams", "t": 1, "cameras": {"cam001": {"receiving": True, "failed": False}}},
                  {"type": "streams", "t": 1000, "cameras": {"cam001": {"receiving": False, "failed": False}}},
                  {"type": "streams", "t": 1000 + loss, "cameras": {"cam001": {"receiving": True, "failed": False}}}, {"type": "tick", "t": 3600}]
        return sorted(float(p["opacity"]) for p in _render(events) if p["fill"] == "var(--err)")
    assert red_levels(5) == [0.7] and red_levels(1) == [0.5]
