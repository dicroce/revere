import json
import pathlib
import signal
import subprocess
import sys
import time

from revere_harness import web

SLEEP = "import time; time.sleep(60)"
INTERRUPTIBLE = "import signal,sys,time\nsignal.signal(signal.SIGINT, lambda *a: sys.exit(0))\ntime.sleep(60)"


def _fake_run(runs_dir, name, code=SLEEP, out=None, finished=False, record=True, ticks=None):
    """A process that looks like a harness run of folder `name` (its command line names revere_harness and --out),
    with the folder and run.json a real run would have left."""
    folder = runs_dir / name
    folder.mkdir(parents=True)
    proc = subprocess.Popen([sys.executable, "-c", code, "revere_harness", "--out", str(out or folder)],
                            start_new_session=True)
    # For a moment after its start a process has no command line yet, and by that the page knows a run.
    deadline = time.monotonic() + 10
    while b"revere_harness" not in pathlib.Path(f"/proc/{proc.pid}/cmdline").read_bytes() and time.monotonic() < deadline:
        time.sleep(0.01)
    if record:
        start = ticks if ticks is not None else web._State._start_ticks(proc.pid)
        (folder / "run.json").write_text(json.dumps({"pid": proc.pid, "started": 1234.5, "start_ticks": start}))
    if finished:
        (folder / "results.json").write_text("{}")
    return proc


def _reap(*procs):
    for proc in procs:
        if proc.poll() is None:
            proc.kill()
        proc.wait()


def test_a_run_still_going_is_found_again_after_a_restart(tmp_path):
    proc = _fake_run(tmp_path, "20261201-120000-smoke")
    try:
        status = web._State(tmp_path, tmp_path, 0).status()
        assert status["running"] is True
        assert status["run"]["id"] == "20261201-120000-smoke" and status["run"]["adopted"] is True
    finally:
        _reap(proc)


def test_a_run_that_finished_or_died_is_not_adopted(tmp_path):
    done = _fake_run(tmp_path, "20261201-120000-smoke", finished=True)
    gone = _fake_run(tmp_path, "20261201-130000-smoke")
    _reap(gone)
    try:
        assert web._State(tmp_path, tmp_path, 0).status() == {"running": False, "run": None}
    finally:
        _reap(done)


def test_a_process_that_is_not_a_harness_run_is_not_adopted(tmp_path):
    folder = tmp_path / "20261201-120000-smoke"
    folder.mkdir()
    other = subprocess.Popen([sys.executable, "-c", SLEEP, "--out", str(folder)], start_new_session=True)
    try:
        (folder / "run.json").write_text(json.dumps({"pid": other.pid, "started": 1.0,
                                                      "start_ticks": web._State._start_ticks(other.pid)}))
        assert web._State(tmp_path, tmp_path, 0).status()["running"] is False
    finally:
        _reap(other)


def test_a_harness_process_writing_to_a_different_folder_is_not_adopted(tmp_path):
    elsewhere = tmp_path / "20261201-999999-smoke"
    proc = _fake_run(tmp_path, "20261201-120000-smoke", out=elsewhere)
    try:
        assert web._State(tmp_path, tmp_path, 0).status() == {"running": False, "run": None}
    finally:
        _reap(proc)


def test_a_process_that_reused_the_id_is_not_adopted(tmp_path):
    proc = _fake_run(tmp_path, "20261201-120000-smoke", ticks=1)  # run.json says it started at another time
    try:
        assert web._State(tmp_path, tmp_path, 0).status()["running"] is False
    finally:
        _reap(proc)


def test_a_run_record_from_before_start_times_were_saved_is_not_adopted(tmp_path):
    proc = _fake_run(tmp_path, "20261201-120000-smoke")
    folder = tmp_path / "20261201-120000-smoke"
    (folder / "run.json").write_text(json.dumps({"pid": proc.pid, "started": 1.0}))
    try:
        assert web._State(tmp_path, tmp_path, 0).status()["running"] is False
    finally:
        _reap(proc)


def test_stop_reaches_an_adopted_run(tmp_path):
    proc = _fake_run(tmp_path, "20261201-120000-smoke", code=INTERRUPTIBLE)
    try:
        time.sleep(0.3)
        state = web._State(tmp_path, tmp_path, 0)
        assert state.stop() is True
        proc.wait(timeout=5)
        assert state.running() is False
    finally:
        _reap(proc)


def test_a_second_stop_does_not_signal_the_run_again(tmp_path, monkeypatch):
    proc = _fake_run(tmp_path, "20261201-120000-smoke")
    try:
        state = web._State(tmp_path, tmp_path, 0)
        sent = []
        monkeypatch.setattr(web.os, "killpg", lambda pid, sig: sent.append((pid, sig)))
        assert state.stop() is True
        assert state.stop() is True
        assert sent == [(proc.pid, signal.SIGINT)]
    finally:
        _reap(proc)


def test_a_run_that_ended_between_the_check_and_the_signal_is_not_an_error(tmp_path, monkeypatch):
    proc = _fake_run(tmp_path, "20261201-120000-smoke")
    try:
        state = web._State(tmp_path, tmp_path, 0)

        def gone(pid, sig):
            raise ProcessLookupError
        monkeypatch.setattr(web.os, "killpg", gone)
        assert state.stop() is False
        assert state.stop_signalled is False
    finally:
        _reap(proc)


def test_starting_a_run_records_its_process_and_start_time_for_the_next_page():
    text = open(web.__file__).read()
    start = text[text.index("    def start("):text.index("    def stop(")]
    assert '"run.json"' in start and "self.proc.pid" in start and "start_ticks" in start
