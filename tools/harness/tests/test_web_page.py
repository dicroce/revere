import json
import pathlib
import re
import shutil
import subprocess

import pytest

PAGE = pathlib.Path(__file__).resolve().parent.parent / "revere_harness" / "web_page.html"


def _state(live, suite):
    """Run the page's own startStopState() under node."""
    html = PAGE.read_text()
    match = re.search(r"function startStopState\(.*?\n\}\n", html, re.S)
    assert match, "startStopState() is missing from the page"
    script = match.group(0) + f"\nconsole.log(JSON.stringify(startStopState({json.dumps(live)}, {json.dumps(suite)})));"
    out = subprocess.run(["node", "-e", script], capture_output=True, text=True, check=True).stdout
    return json.loads(out)


needs_node = pytest.mark.skipif(shutil.which("node") is None, reason="node is not installed")


@needs_node
def test_start_is_enabled_once_a_suite_is_chosen_and_no_run_is_live():
    assert _state(False, {"name": "smoke"}) == {"startDisabled": False, "stopVisible": False}


@needs_node
def test_start_stays_disabled_until_a_suite_is_chosen():
    assert _state(False, None)["startDisabled"] is True


@needs_node
def test_a_live_run_disables_start_and_shows_stop():
    assert _state(True, {"name": "smoke"}) == {"startDisabled": True, "stopVisible": True}


def test_choosing_a_suite_and_opening_a_finished_run_refresh_the_buttons():
    html = PAGE.read_text()
    select = re.search(r"function selectSuite\(.*?\n\}\n", html, re.S).group(0)
    assert "updateButtons()" in select
    opened = re.search(r"function openRun\(.*?\n\}\n", html, re.S).group(0)
    assert "runLive = !!s.running" in opened and "runLive = false" not in opened


def test_run_controls_come_before_the_suite_list():
    html = PAGE.read_text()
    assert html.index('id="btn-start"') < html.index('id="suites"')
    assert html.index('id="keep"') < html.index('id="suites"')


def _open_run(live_before, status):
    """Run the page's own openRun() under node with a stub page; returns the buttons afterwards."""
    html = PAGE.read_text()
    funcs = "\n".join(re.search(rf"function {n}\(.*?\n\}}\n", html, re.S).group(0)
                      for n in ("startStopState", "updateButtons", "openRun"))
    script = f"""
const els = {{}};
const get = id => els[id] || (els[id] = {{ disabled: false, style: {{}} }});
const document = {{ getElementById: get }};
const location = {{ hash: '' }};
let currentRunId = null, selectedSuite = {{ name: 'smoke' }}, runLive = {json.dumps(live_before)};
const status = {json.dumps(status)};
const api = () => status === null ? new Promise(() => {{}}) : Promise.resolve(status);
function connectEvents() {{}}
{funcs}
updateButtons();  // the buttons as the page already shows them for the run that is live
openRun('b');
setTimeout(() => console.log(JSON.stringify({{ startDisabled: get('btn-start').disabled, stop: get('btn-stop').style.display }})), 20);
"""
    return json.loads(subprocess.run(["node", "-e", script], capture_output=True, text=True, check=True).stdout)


@needs_node
def test_opening_a_finished_run_while_another_is_live_keeps_start_disabled():
    out = _open_run(True, {"running": True, "run": {"id": "a"}})
    assert out == {"startDisabled": True, "stop": "inline-block"}


@needs_node
def test_opening_a_finished_run_with_nothing_live_leaves_start_enabled():
    out = _open_run(False, {"running": False})
    assert out == {"startDisabled": False, "stop": "none"}


@needs_node
def test_start_stays_disabled_while_the_status_has_not_answered():
    """Right after openRun, with a run live and the status request still pending."""
    out = _open_run(True, None)
    assert out == {"startDisabled": True, "stop": "inline-block"}


@needs_node
def test_settings_hidden_for_the_chosen_scenario_are_not_sent():
    html = PAGE.read_text()
    func = re.search(r"function collectParams\(.*?\n\}\n", html, re.S).group(0)
    script = func + """
const row = hidden => ({ style: { display: hidden ? 'none' : '' } });
const field = (name, value, hidden, type = 'number') => ({ dataset: { name }, value, type, closest: () => row(hidden) });
const root = { querySelectorAll: () => [field('minutes', '3', false), field('cameras', '8', true), field('clients', '8', true)] };
console.log(JSON.stringify(collectParams(root)));
"""
    out = subprocess.run(["node", "-e", script], capture_output=True, text=True, check=True).stdout
    assert json.loads(out) == {"minutes": 3}


def test_start_collects_its_values_through_collectParams():
    html = PAGE.read_text()
    start = html[html.index("btn-start').onclick"):html.index("btn-stop').onclick")]
    assert "collectParams(" in start and "querySelectorAll('[data-name]')" not in start


@needs_node
def test_an_empty_visible_number_field_is_refused_by_name():
    html = PAGE.read_text()
    func = re.search(r"function collectParams\(.*?\n\}\n", html, re.S).group(0)
    script = func + """
const row = { style: { display: '' }, querySelector: () => ({ textContent: 'Cameras' }) };
const root = { querySelectorAll: () => [{ dataset: { name: 'cameras' }, value: '', type: 'number', closest: () => row }] };
try { collectParams(root); console.log('no error'); } catch(e) { console.log(e.message); }
"""
    assert subprocess.run(["node", "-e", script], capture_output=True, text=True, check=True).stdout.strip() == "Cameras is required"


def _describe(rec):
    html = PAGE.read_text()
    func = re.search(r"function describeSettings\(.*?\n\}\n", html, re.S).group(0)
    from revere_harness import catalog
    script = f"const suites = {json.dumps(catalog.SUITES)};\n{func}\nconsole.log(JSON.stringify(describeSettings({json.dumps(rec)}, suites)));"
    return json.loads(subprocess.run(["node", "-e", script], capture_output=True, text=True, check=True).stdout)


@needs_node
def test_run_settings_show_the_scenario_by_name_and_each_setting_with_its_unit():
    chips = _describe({"suite": "stress", "keep": True, "params": {
        "scenario": "reconnect_storm", "cameras": 6, "minutes": 4.5, "resolution": "640x360", "fps": 10,
        "bitrate_kbps": 800, "clients": 8}})
    assert chips[:2] == ["Stress", "Reconnect storm"]
    assert "Cameras: 6 cameras" in chips and "Duration: 4.5 min" in chips and "Frame rate: 10 fps" in chips
    assert "Bitrate: 800 kbps" in chips and chips[-1] == "Keep files"
    assert not any(c.startswith("API clients") for c in chips)  # does not apply to this scenario


@needs_node
def test_run_settings_for_a_suite_without_settings_is_just_the_suite_and_keep():
    assert _describe({"suite": "smoke", "keep": False, "params": {}}) == ["Smoke", "Files not kept"]


def test_a_run_saves_its_settings_first_and_the_page_reads_the_saved_record():
    web_py = (PAGE.parent / "web.py").read_text()
    assert 'out_dir / "settings.json"' in web_py
    html = PAGE.read_text()
    assert "file/settings.json" in html and "settings not recorded" in html


def _node_page_functions(*names):
    html = PAGE.read_text()
    return "\n".join(re.search(rf"(?:async )?function {n}\(.*?\n\}}\n", html, re.S).group(0) for n in names)


@needs_node
def test_a_stream_that_is_only_reconnecting_is_still_a_live_run():
    script = _node_page_functions("runIsOver") + """
console.log(JSON.stringify([runIsOver(false, 0), runIsOver(false, 1), runIsOver(false, 2), runIsOver(true, 1)]));
"""
    out = subprocess.run(["node", "-e", script], capture_output=True, text=True, check=True).stdout
    assert json.loads(out) == [False, False, True, True]


def _show_run_settings(files):
    """Run showRunSettings() under node with a fetch that serves only the given run files."""
    script = _node_page_functions("describeSettings", "showRunSettings") + f"""
const files = {json.dumps(files)};
const fetch = async url => {{
  const name = url.split('/').pop();
  return {{ json: async () => (name in files ? files[name] : {{ error: 'not found' }}) }};
}};
const el = (tag, cls, text) => ({{ cls, text }});
let currentRunId = 'r1';
const suiteCatalog = [{{ name: 'stress', title: 'Stress', params: [{{ name: 'minutes', label: 'Duration', type: 'float', unit: 'min' }}] }}];
const box = {{ kids: [], innerHTML: 'x', appendChild(k) {{ this.kids.push(k.text); }} }};
showRunSettings('r1', box).then(() => console.log(JSON.stringify(box.kids)));
"""
    return json.loads(subprocess.run(["node", "-e", script], capture_output=True, text=True, check=True).stdout)


@needs_node
def test_settings_come_from_the_saved_record_when_there_is_one():
    saved = {"suite": "stress", "keep": False, "params": {"minutes": 3}}
    assert _show_run_settings({"settings.json": saved}) == ["Stress", "Duration: 3 min", "Files not kept"]


@needs_node
def test_an_older_run_falls_back_to_its_reports_copy_of_the_settings():
    results = {"meta": {"suite": "stress", "keep": True, "params": {"minutes": 5}}}
    assert _show_run_settings({"results.json": results}) == ["Stress", "Duration: 5 min", "Keep files"]


@needs_node
def test_a_run_with_no_record_at_all_says_settings_not_recorded():
    assert _show_run_settings({}) == ["settings not recorded"]


def test_the_stress_run_notes_its_settings_in_words_and_shows_a_card_per_camera():
    text = (PAGE.parent / "suites" / "stress.py").read_text()
    assert 'note(f"scenario {scenario}: {params}")' not in text
    assert 'watch("camera"' not in text and "watch(cam.spec.name" in text


def test_the_status_pill_decides_a_run_is_over_with_runIsOver():
    html = PAGE.read_text()
    timer = re.search(r"function updateStatusTimer\(.*?\n\}\n", html, re.S).group(0)
    assert "runIsOver(" in timer and "EventSource.OPEN" not in timer


@needs_node
def test_the_full_check_sends_the_ticked_checks_and_refuses_none():
    html = PAGE.read_text()
    func = re.search(r"function collectParams\(.*?\n\}\n", html, re.S).group(0)
    script = func + """
const boxes = values => ({ querySelectorAll: () => values.map(v => ({ value: v })) });
const field = values => ({ dataset: { name: 'parts', multi: '1' }, closest: () => ({ style: { display: '' } }), ...boxes(values) });
console.log(JSON.stringify(collectParams({ querySelectorAll: () => [field(['smoke', 'soak'])] })));
try { collectParams({ querySelectorAll: () => [field([])] }); console.log('no error'); } catch(e) { console.log(e.message); }
"""
    out = subprocess.run(["node", "-e", script], capture_output=True, text=True, check=True).stdout.splitlines()
    assert json.loads(out[0]) == {"parts": "smoke,soak"}
    assert out[1] == "Pick at least one check"


def test_a_full_check_run_is_described_by_its_checks():
    from revere_harness import catalog
    defaults = ",".join(p["name"] for p in catalog.FULL_PARTS if p["default"])
    assert _describe({"suite": "full", "keep": False, "params": {"parts": defaults}})[:2] == ["Full check", "Default checks"]
    every = ",".join(p["name"] for p in catalog.FULL_PARTS)
    assert _describe({"suite": "full", "keep": False, "params": {"parts": every}})[1] == "All checks"
    assert _describe({"suite": "full", "keep": False, "params": {"parts": "smoke,soak"}})[1] == "Smoke, Load: short soak"
    chips = _describe({"suite": "full", "keep": False, "params": {"parts": "smoke", "pre_release": True, "release_name": "0.0.32-rc1"}})
    assert "Pre-release run: yes" in chips and "Release name: 0.0.32-rc1" in chips


def test_the_page_shows_a_heading_for_each_part_and_leads_with_the_full_check():
    html = PAGE.read_text()
    assert "ev.type === 'part_started'" in html and "ev.type === 'part_finished'" in html
    assert "(b.name === 'full') - (a.name === 'full')" in html
    assert "p.type === 'multi'" in html


def test_the_styles_the_full_check_relies_on_exist():
    html = PAGE.read_text()
    for rule in (".multi {", ".multi label {", ".part-row {", ".card.full-check {"):
        assert rule in html


def test_the_page_shows_a_long_steps_progress_beside_its_name_and_in_the_pill():
    html = PAGE.read_text()
    assert "ev.type === 'progress'" in html
    assert "(stepNote ? ` (${stepNote})` : '')" in html          # the summary line
    assert "`running ${suiteName} ${clock}` + (stepNote ? `: ${stepNote}` : '')" in html  # the pill
    assert "stepNote = ''" in html                                  # cleared when a step starts or ends


def test_progress_is_an_event_not_a_note(tmp_path):
    from revere_harness.reporter import Reporter
    path = tmp_path / "events.jsonl"
    reporter = Reporter(events_path=path)
    reporter.progress("added 22 of 40 cameras, about 15 s each")
    events = [json.loads(line) for line in path.read_text().splitlines()]
    assert [(e["type"], e["text"]) for e in events] == [("progress", "added 22 of 40 cameras, about 15 s each")]


def _extremes(samples):
    """Feed samples through the page's own noteExtremes/extremesText under node, in UTC."""
    html = PAGE.read_text()
    parts = [re.search(pattern, html, re.S).group(0) for pattern in (
        r"const fmt1 = .*?\n", r"function clockOf\(.*?\n\}\n", r"function noteExtremes\(.*?\n\}\n", r"function extremesText\(.*?\n\}\n")]
    script = "\n".join(parts) + f"""
const tile = {{dataset: {{}}}};
for (const s of {json.dumps(samples)}) noteExtremes(tile, s);
console.log(JSON.stringify(extremesText(tile)));"""
    out = subprocess.run(["node", "-e", script], capture_output=True, text=True, check=True, env={"TZ": "UTC", "PATH": "/usr/bin:/bin"}).stdout
    return json.loads(out)


@needs_node
def test_a_card_keeps_the_runs_peak_cpu_and_memory_with_the_time_they_were_reached():
    base = 1796252400  # 2026-12-02 23:00:00 UTC
    got = _extremes([
        {"t": base, "cpu_percent": 10.0, "rss_mb": 500.0},
        {"t": base + 60, "cpu_percent": 680.4, "rss_mb": 900.0},
        {"t": base + 120, "cpu_percent": 2.0, "rss_mb": 700.0},  # the run has wound down
    ])
    assert got["cpu"] == "CPU peak 680.4 % at 23:01:00, low 2 %"
    assert got["mem"] == "Memory peak 900 MB at 23:01:00"


def test_resource_numbers_have_one_decimal_so_digits_stay_put():
    html = PAGE.read_text()
    match = re.search(r"function oneDecimal\(.*?\n\}\n", html, re.S)
    assert match, "oneDecimal() is missing from the page"
    script = match.group(0) + "\nconsole.log(JSON.stringify([5, 5.04, 1600, 99999.94, '7.25', null, undefined, '', 'x'].map(oneDecimal)));"
    out = subprocess.run(["node", "-e", script], capture_output=True, text=True, check=True).stdout
    assert json.loads(out) == ["5.0", "5.0", "1600.0", "99999.9", "7.3", "\u2014", "\u2014", "\u2014", "\u2014"]


def test_resource_tiles_have_one_fixed_width_with_tabular_digits():
    html = PAGE.read_text()
    rule = re.search(r"^\.tile \{([^}]*)\}", html, re.M).group(1)
    assert re.search(r"(?<!-)width:\s*24ch", rule) and re.search(r"min-width:\s*24ch", rule)
    assert "tabular-nums" in rule
    # Every number a tile shows goes through oneDecimal().
    for field in ("cpu_percent", "rss_mb", "busiest_cpu"):
        assert f"oneDecimal(sample.{field})" in html


def test_a_long_busiest_camera_name_stays_on_one_line_with_an_ellipsis():
    html = PAGE.read_text()
    rule = re.search(r"^\.tile \.busiest \{([^}]*)\}", html, re.M).group(1)
    assert "white-space: nowrap" in rule and "text-overflow: ellipsis" in rule and "overflow: hidden" in rule
    assert "el('span', 'busiest', '')" in html
