import json
import os
import subprocess
import sys
import time

from revere_harness import web


def _make_run(runs_dir, name, pid, finished=False):
    folder = runs_dir / name
    folder.mkdir(parents=True)
    (folder / "run.json").write_text(json.dumps({"pid": pid, "started": 1234.5}))
    if finished:
        (folder / "results.json").write_text("{}")
    return folder


def _fake_run():
    """A process that looks like a harness run to the page: its command line names revere_harness."""
    return subprocess.Popen([sys.executable, "-c", "import time; time.sleep(60)", "revere_harness"],
                            start_new_session=True)


def test_a_run_still_going_is_found_again_after_a_restart(tmp_path):
    proc = _fake_run()
    try:
        _make_run(tmp_path, "20261201-120000-smoke", proc.pid)
        state = web._State(tmp_path, tmp_path, 0)
        status = state.status()
        assert status["running"] is True
        assert status["run"]["id"] == "20261201-120000-smoke" and status["run"]["adopted"] is True
    finally:
        proc.kill()
        proc.wait()


def test_a_run_that_finished_or_died_is_not_adopted(tmp_path):
    proc = _fake_run()
    _make_run(tmp_path, "20261201-120000-smoke", proc.pid, finished=True)
    proc.kill()
    proc.wait()
    _make_run(tmp_path, "20261201-130000-smoke", proc.pid)  # its process is gone
    state = web._State(tmp_path, tmp_path, 0)
    assert state.status() == {"running": False, "run": None}


def test_a_process_that_is_not_a_harness_run_is_not_adopted(tmp_path):
    other = subprocess.Popen([sys.executable, "-c", "import time; time.sleep(60)"], start_new_session=True)
    try:
        _make_run(tmp_path, "20261201-120000-smoke", other.pid)
        assert web._State(tmp_path, tmp_path, 0).status()["running"] is False
    finally:
        other.kill()
        other.wait()


def test_stop_reaches_an_adopted_run(tmp_path):
    proc = subprocess.Popen([sys.executable, "-c",
                             "import signal,sys,time\nsignal.signal(signal.SIGINT, lambda *a: sys.exit(0))\ntime.sleep(60)",
                             "revere_harness"], start_new_session=True)
    try:
        time.sleep(0.3)
        _make_run(tmp_path, "20261201-120000-smoke", proc.pid)
        state = web._State(tmp_path, tmp_path, 0)
        assert state.stop() is True
        proc.wait(timeout=5)
        assert state.running() is False
    finally:
        if proc.poll() is None:
            proc.kill()
            proc.wait()


def test_starting_a_run_records_its_process_for_the_next_page():
    text = open(web.__file__).read()
    start = text[text.index("    def start("):text.index("    def stop(")]
    assert '"run.json"' in start and "self.proc.pid" in start
