"""The parts of the Windows test that can be checked without Windows: the second account, the second session, the second drive."""
from __future__ import annotations

import pathlib
import socket
import subprocess
import sys
import traceback
from types import SimpleNamespace

import psutil
import pytest

from revere_harness.image import Rect
from revere_harness.windows import NotHere, account, command, computer, disk, guard, session, suite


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

        def title_at(self, x, y):
            return "A title"

    monkeypatch.setattr(computer, "run", lambda *command: ran.append(" ".join(command)))
    monkeypatch.setattr(computer.time, "sleep", lambda seconds: None)
    monkeypatch.setattr(computer.revere, "data_dir", lambda: tmp_path)
    said = computer.Windows(tmp_path, "ffmpeg").make_ready(Desk(), pathlib.Path("mediamtx.exe"))
    assert said[-1] == f"in the middle of the screen: {left} ({'without a title' if left == 'nothing' else 'A title'})" and len(said) == min(5, len(fronts))
    assert all(p.killed == (p.name() == "WWAHost.exe") for p in shown[:5] if p)
    # Revere isn't among them: that comes after installing it, or the installer would take it away.
    assert len(ran) == 2 and "program=mediamtx.exe" in ran[0] and f"program={sys.executable}" in ran[1]


LISTED = """
Rule Name:                            Revere local plugin ports (TCP)
----------------------------------------------------------------------
Enabled:                              Yes
Direction:                            In
Profiles:                             Domain,Private
RemoteIP:                             10.0.0.0/8,172.16.0.0/12,192.168.0.0/16
Protocol:                             TCP
LocalPort:                            51830-51929
Program:                              C:\\Program Files\\Revere Surveillance\\revere.exe
Action:                               Allow

Rule Name:                            Somebody else's: Allow
----------------------------------------------------------------------
Enabled:                              Yes
Program:                              C:\\Program Files\\Another\\revere.exe
Action:                               Allow

Rule Name:                            Core Networking
----------------------------------------------------------------------
Enabled:                              Yes
Action:                               Allow
Ok.
"""


@pytest.mark.parametrize("listed, said", [
    (LISTED, ["Revere local plugin ports (TCP): revere.exe, Action Allow, Direction In, Protocol TCP, LocalPort 51830-51929, "
              "RemoteIP 10.0.0.0/8,172.16.0.0/12,192.168.0.0/16, Profiles Domain,Private, Enabled Yes"]),
    ("Ok.\n", ["none"]), (None, ["they can't be read: netsh advfirewall hasn't ended after 120 s"])])
def test_the_installers_rules_are_read_before_the_test_adds_its_own(monkeypatch, tmp_path, listed, said):
    monkeypatch.setenv("ProgramFiles", r"C:\Program Files")
    monkeypatch.setattr(computer.revere, "app_dir", lambda: pathlib.PureWindowsPath(r"C:\Program Files\Revere Surveillance"))
    monkeypatch.setattr(computer.revere, "data_dir", lambda: tmp_path)
    monkeypatch.setattr(computer.revere, "install", lambda package, log: ran.append("the installer"))
    ran = []

    def run(*command, timeout=60.0):
        ran.append(" ".join(command[3:5]))
        if command[3] == "show" and listed is None:
            raise RuntimeError(f"netsh advfirewall hasn't ended after {timeout:.0f} s")
        if command[3] == "add":
            assert command[-1] == r"program=C:\Program Files\Revere Surveillance\revere.exe" and command[-2] == "action=allow"
        return listed if command[3] == "show" else ""
    monkeypatch.setattr(computer, "run", run)
    test = computer.Windows(tmp_path, "ffmpeg")
    assert test.install(pathlib.Path("revere-v1.0.0-windows-app-setup.exe")) == [f"firewall rules after the installer: {line}" for line in said]
    assert ran == ["the installer", "show rule", "add rule"]
    assert test.update(pathlib.Path("revere-v1.0.1-windows-app-setup.exe")) == [f"firewall rules after the installer: {line}" for line in said]
    assert ran == ["the installer", "show rule", "add rule"] * 2


def test_the_report_says_where_revere_waits(monkeypatch, tmp_path):
    monkeypatch.setattr(computer.revere, "data_dir", lambda: tmp_path)
    test = computer.Windows(tmp_path, "ffmpeg")
    desk = SimpleNamespace(width=1024, height=768, program_at=lambda x, y: SimpleNamespace(name=lambda: "vision.exe"))
    with socket.socket() as waits, socket.socket() as unused, socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as udp:
        waits.bind(("127.0.0.1", 0))
        waits.listen()
        unused.bind(("127.0.0.1", 0))
        udp.bind(("127.0.0.1", 0))
        monkeypatch.setattr(computer.recorder, "running", lambda: [psutil.Process()])
        listed, middle = test.about_running(desk)
        assert f"TCP 127.0.0.1 port {waits.getsockname()[1]}" in listed and f"UDP 127.0.0.1 port {udp.getsockname()[1]}" in listed
        assert f"port {unused.getsockname()[1]}" not in listed
    assert middle == "in the middle of the screen: vision.exe"
    monkeypatch.setattr(computer.recorder, "running", lambda: [])
    assert test.about_running(desk)[0] == "Revere waits at: none"

    def gone():
        raise psutil.NoSuchProcess(1)
    monkeypatch.setattr(computer.recorder, "running", gone)
    assert test.about_running(desk) == ["where Revere waits can't be read: NoSuchProcess"]


class _Screen:
    """A screen of 1000x800 whose windows are (program, number, rectangle, title), the front one first."""
    width, height = 1000, 800

    def __init__(self, *windows):
        self.windows, self.keys, self.closes_after, self.closed, self.stubborn = list(windows), [], 1, [], False

    def _at(self, x, y):
        return next((w for w in self.windows if w[2][0] <= x < w[2][2] and w[2][1] <= y < w[2][3]), None)

    def program_at(self, x, y):
        if (window := self._at(x, y)) is None:
            return None
        if window[0] == "protected":
            raise psutil.AccessDenied(window[1])
        return SimpleNamespace(pid=window[1], name=lambda: window[0])

    def title_at(self, x, y):
        window = self._at(x, y)
        return window[3] if window and len(window) > 3 else ""

    def close_at(self, x, y):
        self.closed.append(self._at(x, y)[0])
        if not self.stubborn:
            self.windows.remove(self._at(x, y))

    def key(self, name):
        self.keys.append(name)
        if len(self.keys) >= self.closes_after:
            self.windows = [w for w in self.windows if w[0] != "StartMenuExperienceHost.exe"]


START, VISION, EXPLORER = ("StartMenuExperienceHost.exe", 5, (200, 50, 830, 700)), ("vision.exe", 7, (10, 10, 970, 550)), ("explorer.exe", 1, (0, 0, 1000, 800))


def _windows(monkeypatch, tmp_path):
    now = [0.0]
    monkeypatch.setattr(computer.revere, "data_dir", lambda: tmp_path)
    monkeypatch.setattr(computer.time, "monotonic", lambda: now[0])
    monkeypatch.setattr(computer.time, "sleep", lambda s: now.__setitem__(0, now[0] + s))
    return computer.Windows(tmp_path, "ffmpeg"), now


def test_only_the_start_menu_is_closed_before_view(monkeypatch, tmp_path):
    test, _ = _windows(monkeypatch, tmp_path)
    screen = _Screen(START, EXPLORER)
    assert test.ready_for_view(screen) == ["closed Windows' Start menu"] and screen.keys == ["Escape"]
    slow = _Screen(START, EXPLORER)
    slow.closes_after = 99
    test.closed = 0
    assert test.ready_for_view(slow) == ["couldn't close Windows' Start menu"] * 3 and len(slow.keys) == 3
    test.closed = 0
    for other in (EXPLORER, ("SecurityHealthHost.exe", 9, (0, 0, 1000, 800)), ("protected", 9, (0, 0, 1000, 800))):
        screen = _Screen(other)
        assert test.ready_for_view(screen) == [] and screen.keys == []
    assert test.ready_for_view(_Screen()) == []


TITLE = "C:\\Windows\\system32\\wsl.exe"
CONSOLE = ("WindowsTerminal.exe", 20, (100, 100, 1000, 800), TITLE)


def _view():
    return SimpleNamespace(layout=SimpleNamespace(video=Rect(10, 10, 960, 540)), proc=SimpleNamespace(pid=7), running=True)


def _programs(monkeypatch, *programs):
    """What runs: (name, its file, the programs that started it, the nearest first)."""
    def one(name, file, *parents):
        return SimpleNamespace(name=lambda: name, exe=lambda: file, parents=lambda: [SimpleNamespace(name=lambda n=n: n) for n in parents])
    monkeypatch.setattr(computer.psutil, "process_iter", lambda: [one("explorer.exe", "C:\\Windows\\explorer.exe")] + [one(*p) for p in programs])


def test_a_window_over_views_picture_is_found(monkeypatch, tmp_path):
    test, now = _windows(monkeypatch, tmp_path)
    view = _view()
    assert test.uncover(_Screen(VISION, START, EXPLORER), view, 10.0) == ([], "") and now[0] == 0.0
    # Whatever is outside its picture doesn't matter.
    assert test.uncover(_Screen(("other.exe", 9, (0, 600, 1000, 800)), VISION, EXPLORER), view) == ([], "")
    for windows, found in (((EXPLORER,), "explorer.exe (without a title)"), ((), "nothing (without a title)"),
                           ((("other.exe", 9, (700, 400, 900, 500), "Other"), VISION), "other.exe (Other)"),
                           # Another window of the same name isn't this View, and a window of Revere stays.
                           ((("vision.exe", 8, (300, 100, 700, 400)), VISION), "vision.exe (without a title)"),
                           ((("revere.exe", 6, (300, 100, 700, 400), "Revere"), VISION), "revere.exe (Revere)"),
                           ((("protected", 9, (300, 100, 700, 400)), VISION), "a program that can't be read (AccessDenied) (without a title)")):
        for wait in (10.0, 0.0):
            now[0], screen = 0.0, _Screen(*windows)
            assert test.uncover(screen, view, wait) == ([], found) and screen.keys == screen.closed == []
            assert now[0] >= wait and (wait or now[0] == 0.0)
    # View's window comes late, or View ends: that's no window over it.
    late, now[0] = _Screen(EXPLORER), 0.0
    monkeypatch.setattr(computer.time, "sleep", lambda s: (now.__setitem__(0, now[0] + s), late.windows.insert(0, VISION)))
    assert test.uncover(late, view, 10.0) == ([], "") and now[0] < 1.0
    view.running = False
    assert test.uncover(_Screen(EXPLORER), view) == ([], "")


def test_windows_own_windows_over_view_are_closed_and_said(monkeypatch, tmp_path):
    test, _ = _windows(monkeypatch, tmp_path)
    _programs(monkeypatch, ("wsl.exe", TITLE, "svchost.exe", "services.exe"))
    for name, title in (("WindowsTerminal.exe", TITLE), ("conhost.exe", TITLE), ("wsl.exe", f"Administrator: {TITLE}")):
        test.closed, screen = 0, _Screen((name, 20, CONSOLE[2], title), VISION, EXPLORER)
        assert test.uncover(screen, _view()) == (["closed a window of the computer itself over View: Windows' question about its Linux part (wsl.exe, started by svchost.exe)"], "")
        assert screen.closed == [name] and test.closed == 1
    # What was under it counts then.
    test.closed, screen = 0, _Screen(CONSOLE, START, ("WerFault.exe", 9, (300, 100, 700, 400), "vision.exe"), VISION)
    said, covered = test.uncover(screen, _view())
    assert len(said) == 2 == test.closed and covered == "werfault.exe (vision.exe)" and screen.keys == ["Escape"]


def test_a_console_nobody_knows_stays_open(monkeypatch, tmp_path):
    test, _ = _windows(monkeypatch, tmp_path)
    good = ("wsl.exe", TITLE, "svchost.exe")
    for title, programs in (("C:\\Program Files\\Revere Surveillance\\revere.exe", [good]), ("", [good]), ("cmd.exe", [good]), (f"{TITLE} --update", [good]),
                            # The title alone isn't enough: such a program runs, it is Windows' own, and not Revere has started it.
                            (TITLE, []), (TITLE, [("wsl.exe", "C:\\Temp\\wsl.exe", "svchost.exe")]),
                            (TITLE, [("wsl.exe", TITLE, "cmd.exe", "revere.exe", "explorer.exe")]), (TITLE, [good, ("wsl.exe", TITLE, "Vision.exe")])):
        _programs(monkeypatch, *programs)
        screen = _Screen((*CONSOLE[:3], title), VISION)
        assert test.uncover(screen, _view()) == ([], f"windowsterminal.exe ({title or 'without a title'})"), (title, programs)
        assert screen.closed == [] and test.closed == 0

    def gone():
        raise psutil.AccessDenied(1)
    monkeypatch.setattr(computer.psutil, "process_iter", lambda: [SimpleNamespace(name=gone)])
    assert test.uncover(_Screen(CONSOLE, VISION), _view())[1] == f"windowsterminal.exe ({TITLE})"


def test_windows_that_may_be_about_revere_are_never_closed(monkeypatch, tmp_path):
    test, _ = _windows(monkeypatch, tmp_path)
    _programs(monkeypatch, ("wsl.exe", TITLE, "svchost.exe"))
    for name in ("WerFault.exe", "smartscreen.exe", "SecurityHealthHost.exe", "rundll32.exe", "consent.exe", "explorer.exe", "ShellExperienceHost.exe"):
        for title in ("", "vision.exe", TITLE):
            screen = _Screen((name, 9, (300, 100, 700, 400), title), VISION)
            assert test.uncover(screen, _view()) == ([], f"{name.lower()} ({title or 'without a title'})")
            assert screen.closed == screen.keys == [] and test.closed == 0


def test_three_windows_are_closed_in_one_test_and_no_more(monkeypatch, tmp_path):
    test, _ = _windows(monkeypatch, tmp_path)
    _programs(monkeypatch, ("wsl.exe", TITLE, "svchost.exe"))
    assert test.ready_for_view(_Screen(START, EXPLORER)) == ["closed Windows' Start menu"]
    for _ in range(2):
        assert test.uncover(_Screen(CONSOLE, VISION), _view())[1] == ""
    screen = _Screen(CONSOLE, VISION)
    said, covered = test.uncover(screen, _view())
    assert said == screen.closed == [] and covered.startswith("Windows' question about its Linux part") and "after 3 attempts" in covered
    # The Start menu, too; and one that doesn't close is asked three times, and found then.
    screen = _Screen(START, VISION)
    assert test.uncover(screen, _view())[1].startswith("Windows' Start menu, after 3") and screen.keys == []
    test.closed, screen = 0, _Screen(CONSOLE, VISION)
    screen.stubborn = True
    said, covered = test.uncover(screen, _view())
    assert len(said) == 3 == len(screen.closed) and all(s.startswith("couldn't close") for s in said) and "after 3 attempts" in covered


def test_a_picture_is_taken_again_when_something_came_over_view(tmp_path):
    from revere_harness.view_window import ViewWindow
    taken = []
    desk = SimpleNamespace(width=1024, height=768, top=0, picture=lambda: taken.append(len(taken)) or len(taken))
    view = ViewWindow(desk, tmp_path, tmp_path, "cam", tmp_path / "log")
    assert view.picture() == 1 and taken == [0]
    looks = iter([False, False, True, True, False])     # before; after the first; before; after the next; after the last
    view.uncover = lambda: next(looks)
    assert view.picture() == 2
    assert view.picture() == 4 and next(looks, "no more") == "no more"


def _clicked(tmp_path, comes_at=None):
    """A View on a made-up desk where a window comes over it at the given moment: the number of the look for one."""
    from revere_harness.view_window import ViewWindow
    did, looks = [], [0]
    desk = SimpleNamespace(width=1024, height=768, top=0, move=lambda x, y: did.append("move"), key=lambda k: did.append(k),
                           click=lambda x, y: did.append("click") or 5.0, picture=lambda: did.append("picture"))
    view = ViewWindow(desk, tmp_path, tmp_path, "cam", tmp_path / "log")

    def uncover():
        looks[0] += 1
        if closed := looks[0] == comes_at:
            did.append("closed")
        return closed
    view.uncover = uncover
    return view, did


def test_a_window_that_comes_before_play_doesnt_get_the_click(monkeypatch, tmp_path):
    from revere_harness import view_window
    monkeypatch.setattr(view_window.time, "sleep", lambda s: None)
    view, did = _clicked(tmp_path)
    assert view.play() == 5.0 and did == ["move", "click"]
    # It came after the last picture, and while the mouse was on its way: closed, and the mouse goes there once more.
    view, did = _clicked(tmp_path, comes_at=1)
    assert view.play() == 5.0 and did == ["closed", "move", "click"]
    view, did = _clicked(tmp_path, comes_at=2)
    assert view.play() == 5.0 and did == ["move", "closed", "move", "click"]


def test_a_click_that_another_window_may_have_got_is_an_error(monkeypatch, tmp_path):
    from revere_harness import view_window
    monkeypatch.setattr(view_window.time, "sleep", lambda s: None)
    now = view_window.time.time()

    def live(view):
        view._end, view._chosen = now, None
        view.go_live()

    def live_after_a_choice(view):
        view._end, view._chosen = now, 500
        view.go_live()
    for act in (lambda v: v.play(), lambda v: v.choose(now - 60.0), live, live_after_a_choice):
        act(_clicked(tmp_path)[0])
        view, did = _clicked(tmp_path, comes_at=3)
        with pytest.raises(RuntimeError, match="another window came over View during a click"):
            act(view)
        assert did[-2:] == ["click", "closed"]


def test_closing_view_leaves_none_behind(tmp_path):
    class Proc:
        killed = False
        def poll(self): return 0 if self.killed else None
        def kill(self): self.killed = True
        def wait(self, timeout=None): return 0
    view, did = _clicked(tmp_path)
    view.proc = Proc()
    assert view.close() == 0 and did == ["click", "Escape"] and not view.proc.killed
    view, did = _clicked(tmp_path, comes_at=2)
    view.proc = Proc()
    with pytest.raises(RuntimeError, match="during a click"):
        view.close()
    assert view.proc.killed and "Escape" not in did, "the Escape could have gone to the other window"


def test_an_escape_that_view_got_instead_of_the_start_menu_is_said(monkeypatch, tmp_path):
    test, _ = _windows(monkeypatch, tmp_path)
    view, screen = _view(), _Screen(START, VISION)
    pressed = screen.key
    screen.key = lambda name: (pressed(name), setattr(view, "running", False))
    said, covered = test.uncover(screen, view)
    assert len(said) == 1 and "View ended" in covered
    view = _view()
    assert test.uncover(_Screen(START, VISION), view)[1] == "" and view.running
