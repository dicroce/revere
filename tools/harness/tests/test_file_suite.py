"""Suites kept outside the harness (a .py file given in place of a suite name), and the sandbox's hold on name lookups."""
import pathlib

import pytest

from revere_harness import cli, sandbox


def test_a_py_path_is_a_suite_file_and_a_name_is_not(tmp_path, monkeypatch):
    monkeypatch.chdir(tmp_path)
    assert cli.file_suite("smoke") is None
    assert cli.file_suite("full") is None
    # A relative path is made whole here, so the sandboxed run finds it from any folder.
    assert cli.file_suite("suites/cloud.py") == tmp_path / "suites" / "cloud.py"


def test_a_suite_file_is_loaded_for_its_run(tmp_path):
    suite = tmp_path / "mine.py"
    suite.write_text("def run(run, ctx):\n    ctx.append(('ran', run))\n")
    seen = []
    cli.load_file_suite(suite)("the run", seen)
    assert seen == [("ran", "the run")]


def test_a_file_without_run_is_refused(tmp_path):
    suite = tmp_path / "nothing.py"
    suite.write_text("x = 1\n")
    with pytest.raises(ValueError, match="no run"):
        cli.load_file_suite(suite)


def test_a_missing_suite_file_or_an_unknown_name_is_refused_before_anything_starts(tmp_path, capsys):
    assert cli.main([str(tmp_path / "absent.py")]) == 2
    assert "no suite file" in capsys.readouterr().err
    with pytest.raises(SystemExit) as stop:
        cli.main(["no_such_suite"])
    assert stop.value.code == 2


def test_bind_over_is_refused_outside_the_sandbox(tmp_path, monkeypatch):
    monkeypatch.delenv(sandbox.ENV_FLAG, raising=False)
    with pytest.raises(sandbox.SandboxError):
        sandbox.bind_over(tmp_path / "hosts", tmp_path / "mine")
    with pytest.raises(sandbox.SandboxError):
        sandbox.own_home(tmp_path)


def test_the_host_name_lookup_daemons_are_hidden():
    for d in ("/run/systemd/resolve", "/run/nscd", "/run/avahi-daemon"):
        assert d in sandbox.HIDDEN_DIRS
