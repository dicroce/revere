"""The parts of the Windows test that can be checked without Windows: the second account, the second session, the second drive."""
from __future__ import annotations

import json
import pathlib
import subprocess
import sys
import traceback

import pytest

from revere_harness.windows import NotHere, account, command, computer, disk, guard, questions, session, suite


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


# --- what stands in the test's way

class Program:
    def __init__(self, name): self._name, self.killed = name, False
    def name(self): return self._name
    def kill(self): self.killed = True


@pytest.mark.parametrize("fronts, left", [
    (["explorer.exe"], "explorer.exe"), ([None], "nothing"), (["WWAHost.exe", "WWAHost.exe", "explorer.exe"], "explorer.exe"), (["SecHealthUI.exe"], "SecHealthUI.exe"),
    (["WWAHost.exe"] * 9, "WWAHost.exe")])
def test_only_windows_first_pages_are_closed(monkeypatch, tmp_path, fronts, left):
    ran, shown = [], [name and Program(name) for name in fronts]
    waiting = iter(shown)

    class Desk:
        width, height = 1024, 768
        def program_at(self, x, y):
            assert (x, y) == (512, 384)
            return next(waiting)

    monkeypatch.setattr(computer, "run", lambda *command: ran.append(" ".join(command)))
    monkeypatch.setattr(computer.time, "sleep", lambda seconds: None)
    monkeypatch.setattr(computer.revere, "data_dir", lambda: tmp_path)
    said = computer.Windows(tmp_path, "ffmpeg").make_ready(Desk(), pathlib.Path("mediamtx.exe"))
    assert said[-1] == f"in the middle of the screen: {left}" and len(said) == min(5, len(fronts))
    assert all(p.killed == (p.name() == "WWAHost.exe") for p in shown[:5] if p)
    # Revere isn't among them: a question about it has to be seen.
    assert len(ran) == 2 and "program=mediamtx.exe" in ran[0] and f"program={sys.executable}" in ran[1]


# --- the firewall's question about Revere

SHELL, REVERE = r"C:\Windows\System32\ShellHost.exe", r"C:\Program Files\Revere\revere.exe"
ASKED = {"window": 66, "title": "Windows Security", "buttons": ["", "Allow", "Cancel"], "processes": [7, 7], "x": 415, "y": 1319,
         "texts": ["Do you want to allow public and private networks to access this app?",
                   "Windows Firewall has blocked some features of revere on all public and private networks.", "revere", "Publisher", "Unknown"]}


def _question(**other) -> questions.Question:
    [question] = questions.parse(json.dumps([ASKED | other]))
    return question


def _programs(monkeypatch, programs: dict[int, str]) -> None:
    class Process:
        def __init__(self, number):
            if number not in programs:
                raise questions.psutil.NoSuchProcess(number)
            self.number = number
        def exe(self): return programs[self.number]
    monkeypatch.setattr(questions.psutil, "Process", Process)


def test_the_firewalls_question_is_read():
    question = _question()
    assert question.words.startswith("Windows Security Do you want to allow") and "features of revere on" in question.words
    assert (question.window, question.x, question.y, question.processes) == (66, 415, 1319, (7, 7))
    assert questions.parse("[]") == questions.parse("") == []
    assert all(questions.ABOUT_REVERE.search(f"Firewall has blocked some features of {name} on all networks.") for name in ("revere", "Revere.exe"))
    assert not any(questions.ABOUT_REVERE.search(f"Firewall has blocked some features of {name} on all networks.") for name in ("revere2", "my revere", "mediamtx"))


@pytest.mark.parametrize("program, own", [
    (SHELL, True), (r"c:\windows\SystemApps\ShellExperienceHost_cw5n1h2txyewy\ShellExperienceHost.exe", True),
    (r"C:\Program Files\WindowsApps\Microsoft.SecHealthUI_1000.1_arm64__8wekyb3d8bbwe\SecHealthUI.exe", True),
    (r"C:\Program Files\WindowsApps\Somebody.App_1.0_x64__abc\app.exe", False), (REVERE, False), (r"C:\Windows2\a.exe", False),
    (r"C:\Windows\..\Users\a.exe", False), ("", False)])
def test_which_programs_are_windows_own(monkeypatch, program, own):
    monkeypatch.delenv("SystemRoot", raising=False)
    monkeypatch.delenv("ProgramFiles", raising=False)
    assert questions.is_windows_own(program) is own


@pytest.mark.parametrize("other, programs", [
    ({"texts": ["Windows Firewall has blocked some features of mediamtx on all public and private networks."]}, {7: SHELL}),
    ({"texts": ["revere", "Do you want to allow this app to make changes to your device?"]}, {7: SHELL}),
    ({"buttons": ["Yes", "No"]}, {7: SHELL}), ({}, {7: REVERE}), ({"processes": [7, 8]}, {7: SHELL, 8: REVERE}), ({}, {}), ({"processes": []}, {7: SHELL})])
def test_whatever_else_asks_gets_no_answer(monkeypatch, other, programs):
    _programs(monkeypatch, {7: SHELL})
    questions.refuse_others(_question())
    _programs(monkeypatch, programs)
    done = []
    monkeypatch.setattr(questions, "open_now", lambda: [_question(**other)])
    monkeypatch.setattr(questions, "_script", lambda text: done.append("pressed"))

    class Desk:
        def click(self, x, y): done.append("clicked")

    with pytest.raises(RuntimeError, match="something else asks, and gets no answer"):
        questions.answer_all(Desk(), 30.0, lambda: done.append("picture"))
    assert done == ["picture"]


def _answered(monkeypatch, waiting: list[tuple[float, int, str]], wait: float = 30.0) -> tuple[list[str], list[str]]:
    """answer_all on a made-up clock. `waiting`: when a window appears, its number, and what closes it."""
    clock, done = [0.0], []
    _programs(monkeypatch, {7: SHELL})
    monkeypatch.setattr(questions.time, "monotonic", lambda: clock[0])
    monkeypatch.setattr(questions.time, "sleep", lambda s: clock.__setitem__(0, clock[0] + s))
    monkeypatch.setattr(questions, "open_now", lambda: [_question(window=number) for at, number, _ in waiting if at <= clock[0]])

    def press(how: str) -> None:
        done.append(how)
        if waiting[0][2] == how.split()[0]:
            waiting.pop(0)

    class Desk:
        def click(self, x, y): press(f"mouse {x},{y}")

    def script(text: str) -> str:
        assert "[IntPtr]" + str(waiting[0][1]) + ")" in text and "-eq 'Allow'" in text
        press("script")
        if waiting and waiting[0][2] == "mouse":
            raise RuntimeError("it can't be pressed")
        return ""
    monkeypatch.setattr(questions, "_script", script)
    return questions.answer_all(Desk(), wait, lambda: done.append("picture")), done


def test_revere_is_allowed_and_the_question_is_seen_once(monkeypatch):
    words, done = _answered(monkeypatch, [(3.0, 66, "script")])
    assert len(words) == 1 and "features of revere" in words[0] and done == ["picture", "script"]
    words, done = _answered(monkeypatch, [(3.0, 66, "mouse"), (4.0, 67, "script")])
    assert len(words) == 2 and done == ["picture", "script", "mouse 415,1319", "picture", "script"]
    assert _answered(monkeypatch, []) == ([], []) and _answered(monkeypatch, [], 0.0) == ([], [])


def test_windows_own_powershell_starts_clean_and_its_errors_can_be_read(monkeypatch):
    monkeypatch.setenv("PSModulePath", "from pwsh")
    ran = []

    def run(command, **kwargs):
        assert kwargs["stdin"] is subprocess.DEVNULL, "PowerShell may wait for an open input"
        ran.append((command, kwargs["env"]))
        return subprocess.CompletedProcess(command, 1, "", "no such type")
    monkeypatch.setattr(questions.subprocess, "run", run)
    with pytest.raises(RuntimeError, match="no such type"):
        questions._script("a script")
    assert ran[0][0][3:5] == ["-OutputFormat", "Text"] and "PSModulePath" not in ran[0][1] and "PATH" in ran[0][1]

    def hangs(command, **kwargs):
        raise subprocess.TimeoutExpired(command, kwargs["timeout"])
    monkeypatch.setattr(questions.subprocess, "run", hangs)
    with pytest.raises(RuntimeError) as error:
        questions._script("a script")
    assert str(error.value) == "the windows on the screen weren't read or clicked within 90 s"


def test_a_question_that_doesnt_go_away_is_an_error(monkeypatch):
    with pytest.raises(RuntimeError, match='still asks after 6 times "Allow"'):
        _answered(monkeypatch, [(0.0, 66, "nothing")])


def test_a_late_question_is_answered_before_view_opens(monkeypatch, tmp_path):
    monkeypatch.setattr(computer.revere, "data_dir", lambda: tmp_path)
    waits, order = [], []

    class Answers(computer.Windows):
        def answer_questions(self, wait, seen):
            waits.append(wait)
            return []

    class Notes:
        def note(self, message): order.append(message)

    monkeypatch.setattr(suite.suite.ViewTest, "open_view", lambda self: order.append("View"))
    test = suite.WindowsTest(None, suite.suite.Context(tmp_path, Notes(), None), None, Answers(tmp_path, "ffmpeg"))
    test.open_view()
    assert waits == [0.0] and order == ["View"], "a note only when something was asked"
