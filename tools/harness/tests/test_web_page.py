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
    assert "runLive = false" in opened and "btn-start').disabled = true" not in opened


def test_run_controls_come_before_the_suite_list():
    html = PAGE.read_text()
    assert html.index('id="btn-start"') < html.index('id="suites"')
    assert html.index('id="keep"') < html.index('id="suites"')
