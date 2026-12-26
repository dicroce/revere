"""The parts of the Windows test that can be checked without Windows: the fixed list, the cameras' settings, the comparison of files."""
from __future__ import annotations

import inspect
import pathlib
import re
import subprocess
import traceback

import pytest

from revere_harness import view_steps
from revere_harness.steps import StepResult
from revere_harness.windows import NotHere, account, camera, command, disk, guard, revere, session, suite

SETTINGS = suite.Settings(pathlib.Path("a"), pathlib.Path("b"), "0.0.58", "1.0.0", pathlib.Path("m"), "ffmpeg")


def test_it_refuses_a_computer_somebody_uses(monkeypatch):
    for actions, kind in (("", ""), ("true", "self-hosted"), ("", "github-hosted")):
        monkeypatch.setenv("GITHUB_ACTIONS", actions)
        monkeypatch.setenv("RUNNER_ENVIRONMENT", kind)
        with pytest.raises(NotHere):
            guard()
        with pytest.raises(NotHere):
            suite.main(["--part", "probe", "--first", "revere-v1.0.0-windows-app-setup.exe", "--mediamtx", "m", "--ffmpeg", "f", "--out", "/nowhere"])


def test_every_part_has_a_list_and_every_list_a_part():
    assert suite.PARTS.keys() == suite.STEPS.keys()
    for part in suite.PARTS:
        names = suite.expected(part, SETTINGS)
        assert len(names) == len(set(names)), part
        assert not any("{" in name for name in names)


def test_every_step_of_a_part_is_in_its_list_and_the_other_way_round():
    shared = {"files_are_the_installers": suite.files_are_the_installers, "ready": view_steps.smaller_stream_ready,
              "test.record_two_cameras": suite.WindowsTest.record_two_cameras,
              "start_cameras": suite.WindowsTest.start_cameras, "add_cameras": suite.WindowsTest.add_cameras}
    for part, function in suite.PARTS.items():
        source = inspect.getsource(function)
        for name, more in shared.items():
            if f"{name}(" in source or (name in ("ready", "test.record_two_cameras") and "test.begin(" in source):
                source += inspect.getsource(more)
        written = set()
        for name in re.findall(r'run\.step\(f?"((?:[^"\\]|\\.)*)"\)', source):
            name = name.replace("{settings.first_version}", "0.0.58").replace("{settings.new_version}", "1.0.0")
            for a, b in ((r"{spec.name}", ("cam1", "cam2")), (r"{name}", ("cam1", "cam2")), (r"{word}", ("on", "off"))):
                if a in name:
                    written |= {name.replace(a, x) for x in b}
                    break
            else:
                written.add(name)
        listed = {n.format(first="0.0.58", new="1.0.0") for n in suite.STEPS[part]}
        assert written == listed, f"{part}: only written {sorted(written - listed)}, only listed {sorted(listed - written)}"


def test_a_step_without_a_result_is_a_failure():
    names = suite.expected("probe", SETTINGS)
    results = [StepResult("probe", name, "passed", 1.0) for name in names]
    assert suite.missing("probe", SETTINGS, results) == []
    gone = suite.missing("probe", SETTINGS, results[:3] + results[4:])
    assert [(r.name, r.status) for r in gone] == [(names[3], "failed")]


def test_the_view_steps_are_listed_without_running_them():
    names = suite.view_step_names()
    assert "the open View plays video from before the change" in names
    assert "a new View plays video from the smaller stream" in names
    assert "a camera picture that is wrong on purpose is noticed: green" in names
    assert len(names) > 35


def test_the_cameras_serve_rtsp_only_and_only_with_a_password():
    config = camera.relay_config("admin", "secret")
    assert "rtspAddress: :18554" in config
    for off in ("rtmp", "hls", "webrtc", "srt", "api"):
        assert f"\n{off}: no\n" in config
    users = config[config.index("authInternalUsers"):]
    assert re.search(r'user: any\n\s+ips: \["127.0.0.1"\]\n\s+permissions:\n\s+- action: publish\n\s+- user: admin', users)


@pytest.mark.parametrize("codec", ["h264", "h265"])
def test_a_full_picture_comes_every_four_seconds_and_not_in_between(codec):
    spec = camera.CodeSpec("cam1", 1, video=codec, sub_video="h264")
    main, sub = spec.streams
    command = " ".join(camera.ffmpeg_command("ffmpeg", main, spec.keyframe_s, "rtsp://127.0.0.1:18554/cam1/main"))
    assert "1280x720" in command and "-use_wallclock_as_timestamps 1" in command and "-fps_mode passthrough" in command
    assert ("-g 60 -keyint_min 60 -sc_threshold 0" if codec == "h264" else "keyint=60:min-keyint=60:scenecut=0") in command
    assert (sub["token"], sub["encoding"], sub["path"]) == ("sub", "H264", "/cam1/sub")


def test_program_files_are_compared_both_ways():
    old, new = {"revere.exe": "1", "gone.dll": "2", "same.dll": "3"}, {"revere.exe": "9", "same.dll": "3", "added.dll": "4"}
    assert revere.differences(new, new) == []
    assert revere.differences(new, old) == ["missing: added.dll", "left over: gone.dll", "another version: revere.exe"]


def test_the_version_comes_from_the_installers_name():
    assert suite.version_of(pathlib.Path("x/revere-v1.0.0-windows-app-setup.exe")) == "1.0.0"
    for other in ("revere-v1.0.0-windows-cloud-setup.exe", "setup.exe"):
        with pytest.raises(ValueError):
            suite.version_of(pathlib.Path(other))


def test_a_drive_is_only_made_with_sound_values():
    for file, letter, size in (("a.vhdx", "VV", 100), ("a.vhdx", "", 100), ("a.vhdx", "1", 100), ('a".vhdx', "V", 100), ("a.vhdx", "V", 10), ("a.vhdx", "V", 90000)):
        with pytest.raises(ValueError):
            disk.VirtualDisk(pathlib.Path(file), letter, size)


def test_the_accounts_password_is_new_each_time_and_short_enough_for_windows():
    first, second = account.StandardAccount(), account.StandardAccount()
    assert first._password != second._password
    assert 12 <= len(first._password) <= 14


def test_a_failed_command_doesnt_show_the_password(monkeypatch):
    class Done:
        returncode, stdout, stderr = 2, "", "The password doesn't fit."
    monkeypatch.setattr(command.subprocess, "run", lambda *a, **k: Done())
    user = account.StandardAccount()
    # Some programs repeat what they were given.
    Done.stderr += f" It was: {user._password}"
    with pytest.raises(RuntimeError) as error:
        user.create()
    assert user._password not in str(error.value) and "net user ended with 2: The password doesn't fit." in str(error.value)


def test_neither_does_one_that_never_ends(monkeypatch, tmp_path):
    def hangs(args, **kwargs):
        raise subprocess.TimeoutExpired(args, kwargs["timeout"])
    monkeypatch.setattr(command.subprocess, "run", hangs)
    user = account.StandardAccount()
    with pytest.raises(RuntimeError) as error:
        user.create()
    assert user._password not in "".join(traceback.format_exception(error.value)) and "net user hasn't ended" in str(error.value)


def test_the_saved_sign_in_doesnt_show_the_password_either(monkeypatch, tmp_path):
    class Done:
        returncode, stdout, stderr = 0, "", ""

    def only_the_last_fails(args, **kwargs):
        done = Done()
        if args[0] == "cmdkey":
            done.returncode, done.stderr = 1, " ".join(args)
        return done
    monkeypatch.setattr(command.subprocess, "run", only_the_last_fails)
    monkeypatch.setattr(session, "guard", lambda: None)
    user = account.StandardAccount()
    with pytest.raises(RuntimeError) as error:
        session.SecondSession(user, tmp_path).allow()
    assert user._password not in str(error.value) and "cmdkey" in str(error.value)


def test_the_accounts_session_is_found_in_what_windows_prints():
    listing = (" SESSIONNAME       USERNAME                 ID  STATE   TYPE        DEVICE \n"
               " services                                    0  Disc                        \n"
               ">console           runneradmin               1  Active                      \n"
               " rdp-tcp#0         harness-user              3  Active                      \n"
               " rdp-tcp                                 65536  Listen                      \n")
    assert session.session_id(listing, "harness-user") == 3
    assert session.session_id(listing, "user") is None
    assert session.session_id(listing.replace("rdp-tcp#0", "         "), "harness-user") == 3
    assert session.session_id("", "harness-user") is None
    # Windows doesn't tell capital from small letters in a name, and another account's can begin the same.
    assert session.session_id(listing, "Harness-User") == 3
    assert session.session_id(listing, "harness") is None
    assert session.session_id(listing.replace("harness-user ", "harness-user2"), "harness-user") is None


def test_remote_desktop_is_only_opened_on_a_throwaway_machine(monkeypatch, tmp_path):
    monkeypatch.delenv("GITHUB_ACTIONS", raising=False)
    monkeypatch.setattr(command.subprocess, "run", lambda *a, **k: pytest.fail("nothing may run here"))
    with pytest.raises(NotHere):
        session.SecondSession(account.StandardAccount(), tmp_path).allow()


def test_the_connection_goes_to_this_computer_and_shares_nothing():
    text = session.rdp_file("harness-user")
    assert "full address:s:127.0.0.2\n" in text and "redirectclipboard:i:0" in text
