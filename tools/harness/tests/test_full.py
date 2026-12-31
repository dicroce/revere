import json
import pathlib

import pytest

from revere_harness import catalog, full


def test_the_full_check_lists_every_part_and_defaults_to_all_of_them():
    suite = catalog.get("full")
    names = [p["name"] for p in catalog.FULL_PARTS]
    assert names == ["smoke", "cameras", "discovery", "recording", "liveview", "ports", "many_cameras", "reconnect_storm", "add_remove",
                     "api_hammer", "soak", "disk_full"]
    # Smoke is covered by the others; the soak and the full disk are opt-in.
    assert catalog.validate("full", {})["parts"] == "cameras,discovery,recording,liveview,ports,many_cameras,reconnect_storm,add_remove,api_hammer"
    assert suite["params"][0]["choices"] == names


def test_a_release_can_be_tagged_when_it_starts():
    got = catalog.validate("full", {"pre_release": "true", "release_name": "  0.0.32-rc1 "})
    assert got["pre_release"] is True and got["release_name"] == "0.0.32-rc1"
    assert catalog.validate("full", {})["release_name"] == ""


def test_parts_are_checked_and_put_in_the_declared_order():
    assert catalog.validate("full", {"parts": "soak, smoke"})["parts"] == "smoke,soak"
    assert catalog.validate("full", {"parts": "smoke,smoke"})["parts"] == "smoke"
    with pytest.raises(ValueError):
        catalog.validate("full", {"parts": "smoke,bogus"})
    with pytest.raises(ValueError):
        catalog.validate("full", {"parts": ","})
    with pytest.raises(ValueError):
        catalog.validate("full", {"parts": ""})


def test_every_stress_part_names_a_real_scenario():
    stress = catalog.get("stress")
    scenarios = next(p for p in stress["params"] if p["name"] == "scenario")["choices"]
    for part in catalog.FULL_PARTS:
        assert catalog.get(part["suite"]) is not None
        if part["suite"] == "stress":
            assert part["params"]["scenario"] in scenarios


class _FakePart:
    """Stands in for a part's process: writes what a real run leaves in its folder, then exits with a code."""

    def __init__(self, command, outcome):
        self.folder = pathlib.Path(command[command.index("--out") + 1])
        suite = command[3]
        scenario = next((c.split("=", 1)[1] for c in command if c.startswith("scenario=")), "")
        fail = outcome.get(scenario or suite)
        self.code = 1 if fail else 0
        self.folder.mkdir(parents=True, exist_ok=True)
        events = [
            {"t": 1.0, "type": "run_started", "suite": suite},
            {"t": 2.0, "type": "step_started", "name": "a step"},
            {"t": 3.0, "type": "step_finished", "name": "a step", "status": "failed" if fail else "passed", "seconds": 1.0, "detail": ""},
            {"t": 3.5, "type": "sample", "label": "recorder", "cpu_percent": 10.0, "rss_mb": 100.0},
        ]
        if scenario == "reconnect_storm":
            events.append({"t": 4.0, "type": "metric", "name": "reconnect_slowest_s", "value": 12.0, "unit": "s"})
        events.append({"t": 5.0, "type": "run_finished", "passed": 1, "failed": 0, "skipped": 0})
        (self.folder / "events.jsonl").write_text("".join(json.dumps(e) + "\n" for e in events))
        if outcome.get("__crash__") == (scenario or suite):
            return  # no results.json
        (self.folder / "results.json").write_text(json.dumps({
            "suite": suite, "meta": {},
            "summary": {"passed": 0 if fail else 1, "failed": 1 if fail else 0, "skipped": 0, "seconds": 1.0},
            "steps": [{"suite": suite, "name": "a step", "status": "failed" if fail else "passed", "seconds": 1.0, "detail": "boom" if fail else ""}],
            "resources": {"recorder": {"cpu_percent_max": 250.0, "rss_mb_max": 900.0, "rss_mb_last": 880.0, "threads_max": 120,
                                       "samples": 3, "rss_mb_first": 100.0, "threads_max_": 1, "fds_max": 5}},
        }))
        if not outcome.get("__noversion__"):
            (self.folder / "version.json").write_text(json.dumps({"version": "0.1.2", "build_number": 7, "git_revision": "abc1234"}))

    def wait(self):
        return self.code


def _run(tmp_path, monkeypatch, parts, outcome=None):
    outcome = outcome or {}
    monkeypatch.setenv("REVERE_HARNESS_HISTORY", str(tmp_path / "history"))
    monkeypatch.setattr(full.subprocess, "Popen", lambda command, **kw: _FakePart(command, outcome))
    out = tmp_path / "run"
    code = full.run_full(tmp_path, out, {"parts": parts}, False)
    return code, out


def test_a_full_check_runs_each_part_and_writes_the_release_summary(tmp_path, monkeypatch):
    code, out = _run(tmp_path, monkeypatch, ",".join(p["name"] for p in catalog.FULL_PARTS if p["default"]))
    assert code == 0
    release = json.loads((out / "release.json").read_text())
    assert release["label"] == "0.1.2 build 7 (abc1234)"
    assert release["complete"] is True and release["failed"] == 0
    assert [p["name"] for p in release["parts"]] == [p["name"] for p in catalog.FULL_PARTS if p["default"]]
    storm = next(p for p in release["parts"] if p["name"] == "reconnect_storm")
    assert storm["metrics"] == {"reconnect_slowest_s": 12.0}
    assert storm["recorder"] == {"cpu_max": 250.0, "rss_max_mb": 900.0, "rss_last_mb": 880.0, "threads_max": 120, "fds_max": 5}
    assert storm["status"] == "passed" and storm["folder"].endswith("reconnect_storm")
    results = json.loads((out / "results.json").read_text())
    assert results["suite"] == "full" and results["summary"]["passed"] == 9
    assert "Load: reconnect storm: a step" in [s["name"] for s in results["steps"]]


def test_the_feed_shows_every_part_with_its_own_start_and_one_end(tmp_path, monkeypatch):
    _, out = _run(tmp_path, monkeypatch, "smoke,cameras")
    events = [json.loads(line) for line in (out / "events.jsonl").read_text().splitlines()]
    kinds = [e["type"] for e in events]
    assert kinds.count("run_started") == 1 and kinds.count("run_finished") == 1
    assert [e["part"] for e in events if e["type"] == "part_started"] == ["smoke", "cameras"]
    steps = [e["name"] for e in events if e["type"] == "step_finished"]
    assert steps == ["Smoke: a step", "Fake cameras: a step"]
    assert {e["part"] for e in events if e["type"] == "sample"} == {"smoke", "cameras"}
    assert any(e["t"] == 3.5 for e in events)  # a part's own time is kept
    # The closing event carries the whole check's counts, not the orchestrator's own (none).
    end = next(e for e in events if e["type"] == "run_finished")
    assert (end["passed"], end["failed"]) == (2, 0)


def test_a_failing_or_crashed_part_fails_the_check_but_the_rest_still_run(tmp_path, monkeypatch):
    code, out = _run(tmp_path, monkeypatch, "smoke,cameras,discovery", {"cameras": True, "__crash__": "discovery"})
    assert code == 1
    release = json.loads((out / "release.json").read_text())
    assert [p["status"] for p in release["parts"]] == ["passed", "failed", "failed"]
    assert release["complete"] is False  # not every check was chosen
    steps = json.loads((out / "results.json").read_text())["steps"]
    assert any(s["name"] == "Discovery: finished" and s["status"] == "failed" for s in steps)


def test_without_a_smoke_part_the_build_is_named_from_its_binary(tmp_path, monkeypatch):
    (tmp_path / "revere").write_bytes(b"binary")
    _, out = _run(tmp_path, monkeypatch, "cameras", {"__noversion__": True})
    assert json.loads((out / "release.json").read_text())["label"].startswith("binary ")


def test_a_finished_check_is_appended_to_the_history_with_what_a_comparison_needs(tmp_path, monkeypatch):
    _run(tmp_path, monkeypatch, "cameras")
    lines = (tmp_path / "history" / "runs.jsonl").read_text().splitlines()
    record = json.loads(lines[0])
    assert record["id"] == "run" and record["pre_release"] is False and record["host"]["cores"] >= 1
    assert record["parts"][0]["steps"] == [{"name": "a step", "status": "passed", "seconds": 1.0}]


def test_a_stopped_check_is_not_kept_in_the_history(tmp_path, monkeypatch):
    monkeypatch.setenv("REVERE_HARNESS_HISTORY", str(tmp_path / "history"))

    class _Stopped(_FakePart):
        interrupted = False

        def wait(self):
            if not self.interrupted:
                self.interrupted = True
                raise KeyboardInterrupt
            return 130

    monkeypatch.setattr(full.subprocess, "Popen", lambda command, **kw: _Stopped(command, {}))
    code = full.run_full(tmp_path, tmp_path / "run", {"parts": "cameras,discovery"}, False)
    assert code == 130
    assert not (tmp_path / "history" / "runs.jsonl").exists()


def test_a_record_is_never_glued_onto_a_torn_line(tmp_path):
    path = tmp_path / "runs.jsonl"
    full.append_line(path, json.dumps({"id": "one"}))
    with open(path, "a") as f:
        f.write('{"id": "tor')  # a write cut short
    full.append_line(path, json.dumps({"id": "two"}))
    full.append_line(path, json.dumps({"id": "three"}))
    lines = path.read_text().splitlines()
    assert lines[0] == '{"id": "one"}' and lines[1] == '{"id": "tor'
    assert [json.loads(line)["id"] for line in (lines[0], lines[2], lines[3])] == ["one", "two", "three"]
    assert path.read_text().endswith("\n")


def test_appending_to_a_missing_or_empty_file_adds_no_blank_line(tmp_path):
    path = tmp_path / "new.jsonl"
    full.append_line(path, "a")
    assert path.read_text() == "a\n"
    empty = tmp_path / "empty.jsonl"
    empty.write_text("")
    full.append_line(empty, "b\n")
    assert empty.read_text() == "b\n"
