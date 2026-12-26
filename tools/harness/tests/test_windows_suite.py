"""The parts of the Windows test that can be checked without Windows: the second account, the second session, the second drive."""
from __future__ import annotations

import pathlib
import subprocess
import traceback

import pytest

from revere_harness.windows import NotHere, account, command, disk, guard, session, suite


def test_it_refuses_a_computer_somebody_uses(monkeypatch):
    for actions, kind in (("", ""), ("true", "self-hosted"), ("", "github-hosted")):
        monkeypatch.setenv("GITHUB_ACTIONS", actions)
        monkeypatch.setenv("RUNNER_ENVIRONMENT", kind)
        with pytest.raises(NotHere):
            guard()
        with pytest.raises(NotHere):
            suite.suite.main(["--part", "probe", "--first", "revere-v1.0.0-windows-app-setup.exe", "--mediamtx", "m", "--ffmpeg", "f", "--out", "/nowhere"], {"windows": suite.Windows}, suite.PARTS)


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
