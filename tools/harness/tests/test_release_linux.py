"""The release test on Linux, checked without installing anything."""
from __future__ import annotations

import pathlib
import subprocess
import sys
import time
from types import SimpleNamespace

import psutil
import pytest

from revere_harness import view_steps
from revere_harness.release import linux, recorder

SOURCE = pathlib.Path(__file__).resolve().parents[3]


@pytest.mark.skipif(not (SOURCE / "apps").is_dir(), reason="the harness is here without Revere's source")
def test_the_folders_are_the_ones_revere_uses():
    main = (SOURCE / "apps/revere/source/main.cpp").read_text()
    assert f'std::string("{linux.Deb.DATA}")' in main and 'REVERE_SERVICE_UNIT' in main
    assert f'"$PKG_DIR{linux.Deb.FOLDER}"' in (SOURCE / "scripts/linux/build_deb.sh").read_text()
    key = (SOURCE / "libs/r_utils/source/r_local_api_token.cpp").read_text()
    assert '"/Documents/revere/revere"' in key and '"local_api_token"' in key + (SOURCE / "libs/r_utils/include/r_utils/r_local_api_token.h").read_text()


def test_the_login_entry_is_the_one_revere_writes(monkeypatch, tmp_path):
    monkeypatch.setattr(pathlib.Path, "home", lambda: tmp_path)
    computer = linux.AppImage(tmp_path, "ffmpeg")
    assert computer.login_entry() == ""
    computer.file = tmp_path / "revere-v0.0.58-linux-app.AppImage"
    computer.set_login_entry()
    assert computer.login_entry() == f'{computer.file} --start_minimized'
    if (SOURCE / "libs").is_dir():
        source = (SOURCE / "libs/r_utils/source/r_startup.cpp").read_text()
        source = source[source.index('"[Desktop Entry]\\n"'):]
        for line in computer.entry.read_text().splitlines():
            if not line.startswith(("Exec=", "Name=", "Icon=")):
                assert f'"{line}\\n"' in source, line


def test_an_appimage_is_read_where_it_runs(monkeypatch, tmp_path):
    monkeypatch.setattr(pathlib.Path, "home", lambda: tmp_path)
    folder = tmp_path / ".mount_revere" / "usr" / "bin"
    folder.mkdir(parents=True)
    for name in ("revere", "vision"):
        (folder / name).write_text(name)

    class Process:
        def exe(self): return str(folder / "revere")
        def environ(self): return {"DISPLAY": ":200", "GST": "as Revere has it"}
    monkeypatch.setattr(recorder, "running", lambda: [Process()])
    computer = linux.AppImage(tmp_path, "ffmpeg")
    assert set(computer.program_files()) == {"bin/revere", linux.AppImage.vision_file}

    class Desk:
        width, height, top = 1920, 1080, 0
    view = computer.view(Desk(), "1", tmp_path / "log")
    assert view.program == folder / "vision" and view.env["GST"] == "as Revere has it" and view.data_dir == tmp_path / "Documents/revere/revere"
    monkeypatch.setattr(recorder, "running", lambda: [Process(), Process()])
    with pytest.raises(RuntimeError):
        computer.program_files()


def test_the_services_view_finds_its_key_and_its_log(monkeypatch, tmp_path):
    """View asks the system for the home folder, so the key has to be in the account's real one, whatever $HOME says."""
    home, out = tmp_path / "home", tmp_path / "out"
    monkeypatch.setattr(pathlib.Path, "home", lambda: home)
    monkeypatch.setattr(linux.Deb, "_key", lambda self: "the key")
    ran = []

    def run(args, **_):
        ran.append(args)
        return subprocess.CompletedProcess(args, 0, stdout='vision: main says "Connecting to camera..."\nvision: main is playing\n')
    monkeypatch.setattr(linux.subprocess, "run", run)

    class Desk:
        width, height, top, display_name = 1920, 1080, 0, ":200"
    computer = linux.Deb(out, "ffmpeg")
    computer.desk = Desk()
    view = computer.view(Desk(), "1", tmp_path / "log")
    key = home / "Documents/revere/revere/local_api_token"
    assert key.read_text() == "the key" and key.stat().st_mode & 0o077 == 0
    assert view.data_dir == key.parent and view.env["HOME"] == str(home)
    assert view_steps.pane_says(view.log()) == ["Connecting to camera...", "is playing"]
    assert ran[0][0] == "journalctl" and ran[0][-1] == linux.Deb.vision_file


def test_the_service_is_updated_while_it_runs_and_started_only_after_a_stop(monkeypatch, tmp_path):
    ran, reveres = [], [None]
    monkeypatch.setattr(linux, "command", lambda *args, **k: ran.append(" ".join(args)) or "")
    monkeypatch.setattr(recorder, "running", lambda: list(reveres))
    monkeypatch.setattr(recorder, "wait_until_it_answers", lambda *a: {"version": "1.0.0"})
    computer = linux.Deb(tmp_path, "ffmpeg")
    computer.update(tmp_path / "revere-v1.0.1-linux-amd64.deb")
    computer.start_updated()
    assert len(ran) == 1 and ran[0].endswith(f"{tmp_path}/revere-v1.0.1-linux-amd64.deb") and "apt-get install -y" in ran[0]
    reveres.clear()
    computer.start_updated()
    assert ran[1:] == ["sudo -n systemctl start revere"]


@pytest.mark.parametrize("kind, name, lower", [(linux.Deb, "revere-v1.0.1-linux-amd64.deb", False), (linux.Deb, "revere-vffc986f5-linux-amd64.deb", True),
                                               (linux.DebArm, "revere-v1.0.1-linux-arm64.deb", False), (linux.DebArm, "revere-vffc986f5-linux-arm64.deb", True)])
def test_only_a_build_without_a_release_may_have_a_lower_number(monkeypatch, tmp_path, kind, name, lower):
    ran = []
    monkeypatch.setattr(linux, "command", lambda *args, **k: ran.append(args) or "")
    computer = kind(tmp_path, "ffmpeg")
    said = computer.update(tmp_path / name)
    assert ("--allow-downgrades" in ran[0]) == lower == bool(said)
    computer.install(tmp_path / name)
    assert "--allow-downgrades" not in ran[-1]


def test_reveres_log_is_what_this_revere_wrote_to_the_systems(monkeypatch, tmp_path):
    asked, says = [], {"41": "Shutdown complete\n", "42": ""}

    def command(*args, **_):
        asked.append(args)
        return says[args[-1].removeprefix("_PID=")] if args[-1].startswith("_PID=") else ""
    monkeypatch.setattr(linux, "command", command)
    for computer in (linux.Deb(tmp_path, "ffmpeg"), linux.AppImage(tmp_path, "ffmpeg")):
        monkeypatch.setattr(recorder, "running", lambda: [SimpleNamespace(pid=41)])
        assert computer.newest_log() == "41" and computer.read_log("41") == "Shutdown complete\n"
        assert asked[-1][:3] == ("sudo", "-n", "journalctl") and asked[-1][-1] == "_PID=41" and asked[-2][-1] == "--sync"
        monkeypatch.setattr(recorder, "running", lambda: [SimpleNamespace(pid=42)])
        assert computer.newest_log() == "", "it wrote nothing"
        monkeypatch.setattr(recorder, "running", lambda: [])
        assert computer.newest_log() == ""


def test_a_program_that_has_ended_isnt_running_any_more():
    """Without a wait for its end, Linux goes on listing it, and the test took a Revere that had quit for one that hangs."""
    program = recorder.start_apart([sys.executable, "-c", "import time; time.sleep(0.3)"], start_new_session=True)
    assert psutil.pid_exists(program.pid)
    until = time.monotonic() + 10.0
    while psutil.pid_exists(program.pid) and time.monotonic() < until:     # and nothing else is started meanwhile: that clears the list, too
        time.sleep(0.05)
    assert not psutil.pid_exists(program.pid)


def test_the_appimage_is_started_so_that_its_end_is_seen(monkeypatch, tmp_path):
    monkeypatch.setattr(recorder, "running", lambda: [])
    monkeypatch.setattr(recorder, "wait_until_it_answers", lambda *a: {"version": "1.0.0"})
    started = []
    monkeypatch.setattr(recorder, "start_apart", lambda command, **how: started.append((command, how["start_new_session"])))
    computer = linux.AppImage(tmp_path, "ffmpeg")
    computer.desk, computer.file = SimpleNamespace(display_name=":200"), tmp_path / "revere.AppImage"
    computer.start()
    assert started == [([str(computer.file)], True)]
