"""Revere in Windows, from its installer."""
from __future__ import annotations

import os
import pathlib
import shutil
import sys
import time

import psutil

from revere_harness.desk import Desk
from revere_harness.release import recorder
from revere_harness.release.computer import Computer
from revere_harness.view_window import ViewWindow
from revere_harness.windows import revere
from revere_harness.windows.command import run

# The program behind Windows' pages at the first sign-in ("Choose privacy settings for your device"). They fill the screen, and
# GitHub's Windows 11 still has them open.
FIRST_PAGES = "wwahost.exe"
# Windows 11 opens its Start menu when those are gone, over everything else.
START_MENU = "startmenuexperiencehost.exe"
# Windows 11 with nothing of its Linux part but the program asks to install it, in a console window, minutes after the sign-in.
LINUX_ASKS = r"c:\windows\system32\wsl.exe"
CONSOLES = {"windowsterminal.exe", "openconsole.exe", "conhost.exe", "wsl.exe"}
OURS = {"revere.exe", "vision.exe"}
MOST_CLOSED = 3                 # in one test: a computer that goes on opening windows isn't one to test on
CLOSES_S = 5.0
ENDS_S = 2.0                    # how long View takes to end after an Escape


def allow(program: pathlib.Path) -> None:
    """What "Allow" does when the firewall asks about a program, in a window over everything. With this it doesn't ask."""
    run("netsh", "advfirewall", "firewall", "add", "rule", f"name=harness: {program.stem}", "dir=in", "action=allow", f"program={program}")


class Windows(Computer):
    package = "-windows-app-setup.exe"
    vision_file = "vision.exe"
    looks_over_view = True
    as_a_person = True
    not_tested = ("Windows' permission question and the Smart Screen warning",
                  "a loudspeaker: these machines have none, so View plays into a file, and that is looked at",
                  "the Export button: it's only in Vision's own window, so the test sends the request that the button sends",
                  "what the firewall of Windows 11 asks about Revere: the test allows Revere beforehand, as a person's \"Allow\" does",
                  "a restart, pulling the plug, and signing out and in on Windows 11 (on Windows Server the part \"signin\" does it)")

    def __init__(self, out_dir: pathlib.Path, ffmpeg: str) -> None:
        super().__init__(out_dir, ffmpeg)
        self.data = revere.data_dir()
        self.closed = 0             # windows of Windows itself, by this test

    def make_desk(self) -> Desk:
        from revere_harness.desk.windows import WindowsDesk
        return WindowsDesk()

    def make_ready(self, desk: Desk, cameras: pathlib.Path) -> list[str]:
        for program in (cameras, pathlib.Path(sys.executable)):
            allow(program)
        said = []
        for _ in range(5):
            name, title = "nothing", ""
            try:
                if (front := desk.program_at(desk.width // 2, desk.height // 2)) is not None:
                    name = front.name()
                    title = desk.title_at(desk.width // 2, desk.height // 2)
                    if name.lower() == FIRST_PAGES:
                        front.kill()
            except psutil.Error as error:
                name = f"{name} ({error})"
            said.append(f"in the middle of the screen: {name} ({title or 'without a title'})")
            if name.lower() != FIRST_PAGES:
                break
            time.sleep(2.0)     # another of its pages may follow
        return said

    def ready_for_view(self, desk: Desk) -> list[str]:
        said, middle = [], (desk.width // 2, desk.height // 2)
        while self.closed < MOST_CLOSED and self._whose(desk, *middle)[0] == START_MENU:
            said.append(f"{self._close(desk, *middle, START_MENU)} Windows' Start menu")
        return said

    def _whose(self, desk: Desk, x: int, y: int) -> tuple[str, int | None]:
        """The program whose window is there, and its number."""
        try:
            front = desk.program_at(x, y)
            return (front.name().lower(), front.pid) if front else ("nothing", None)
        except psutil.Error as error:
            return f"a program that can't be read ({type(error).__name__})", None

    def _of_the_computer(self, desk: Desk, x: int, y: int, name: str) -> str:
        """What to call it in the report when Windows itself has opened that window, "" for every other one. Only what is known
        by name: a window about a crash, the firewall or a program that Windows doesn't trust can be about Revere."""
        if name == START_MENU:
            return "Windows' Start menu"
        # A console belongs to Windows' terminal, whatever runs in it, so what counts is the program inside.
        if name not in CONSOLES or desk.title_at(x, y).lower().removeprefix("administrator: ") != LINUX_ASKS:
            return ""
        try:
            inside = [p for p in psutil.process_iter() if p.name().lower() == "wsl.exe"]
            started_by = [[q.name().lower() for q in p.parents()] for p in inside]
            if not inside or any(p.exe().lower() != LINUX_ASKS for p in inside) or any(OURS & set(names) for names in started_by):
                return ""
        except (psutil.Error, OSError):
            return ""
        return f"Windows' question about its Linux part (wsl.exe, started by {', '.join(sorted({n[0] if n else 'a program that has ended' for n in started_by}))})"

    def _close(self, desk: Desk, x: int, y: int, name: str) -> str:
        self.closed += 1        # also one that stays: it was tried
        if name == START_MENU:
            desk.key("Escape")
        else:
            desk.close_at(x, y)
        until = time.monotonic() + CLOSES_S
        while time.monotonic() < until:
            if self._whose(desk, x, y)[0] != name:
                return "closed"
            time.sleep(0.1)
        return "couldn't close"

    def _ends(self, view: ViewWindow) -> bool:
        """A Start menu that goes by itself leaves the Escape to View, which closes with it."""
        until = time.monotonic() + ENDS_S
        while view.running and time.monotonic() < until:
            time.sleep(0.1)
        return not view.running

    def uncover(self, desk: Desk, view: ViewWindow, wait: float = 0.0) -> tuple[list[str], str]:
        v, said = view.layout.video, []
        points = [(v.x + v.w * i // 10, v.y + v.h * j // 10) for i in range(1, 10, 2) for j in range(1, 10, 2)]
        until = time.monotonic() + wait
        while view.running:
            over = [(x, y, name) for x, y in points for name, pid in [self._whose(desk, x, y)] if pid is None or pid != view.proc.pid]
            if not over:
                break
            x, y, name = over[0]
            if what := self._of_the_computer(desk, x, y, name):
                if self.closed >= MOST_CLOSED:
                    return said, f"{what}, after {self.closed} attempts to close such windows in this test"
                said.append(f"{self._close(desk, x, y, name)} a window of the computer itself over View: {what}")
                if name == START_MENU and self._ends(view):
                    return said, "nothing any more: View ended, probably by the Escape meant for the Start menu"
            elif time.monotonic() >= until:
                return said, ", ".join(sorted({f"{name} ({desk.title_at(x, y) or 'without a title'})" for x, y, name in over}))
            else:
                time.sleep(0.2)
        return said, ""

    def about_running(self, desk: Desk) -> list[str]:
        # The firewall asks because of one of these ports, and its window would be in the middle of the screen.
        try:
            front = desk.program_at(desk.width // 2, desk.height // 2)
            return [f"Revere waits at: {', '.join(recorder.listening()) or 'none'}", f"in the middle of the screen: {front.name() if front else 'nothing'}"]
        except Exception as error:     # it's only a note, so nothing here may end the test
            return [f"where Revere waits can't be read: {type(error).__name__}"]

    def install(self, package: pathlib.Path) -> list[str]:
        revere.install(package, self.out_dir / f"setup-{self.version_of(package)}.log")
        try:
            rules = revere.rules_for_our_programs(run("netsh", "advfirewall", "firewall", "show", "rule", "name=all", "verbose", timeout=120.0)) or ["none"]
        except RuntimeError as error:
            rules = [f"they can't be read: {error}"]
        # Every time: the installer first takes away whatever rule there is for Revere. After an update, the list shows whether
        # it did: the test's own rule from before would be in it.
        allow(revere.app_dir() / "revere.exe")
        return [f"firewall rules after the installer: {rule}" for rule in rules]

    def update(self, package: pathlib.Path) -> list[str]:
        # The installer asks the running Revere to quit. It starts the new one only when a person clicks through its pages.
        return self.install(package)

    def start(self) -> dict:
        return revere.start()

    def quit(self, timeout: float = 40.0) -> float:
        return revere.quit(timeout)

    def program_files(self) -> dict[str, str]:
        return revere.program_files()

    def package_files(self, package: pathlib.Path) -> dict[str, str]:
        """An installer can't be opened like an archive: it installs once more, into nothing."""
        if revere.running():
            revere.quit()
        revere.uninstall(self.out_dir / "uninstall-to-compare.log")
        # Whatever the uninstaller leaves (one of the "uninstall" part's checks) must not hide a difference here.
        shutil.rmtree(revere.app_dir(), ignore_errors=True)
        if revere.app_dir().exists():
            raise RuntimeError(f"{revere.app_dir()} can't be removed, so this compares nothing")
        self.install(package)
        return revere.program_files()

    def view(self, desk: Desk, camera_id: str, log_path: pathlib.Path) -> ViewWindow:
        # SDL's own way to play into a file.
        env = {**os.environ, "SDL_AUDIODRIVER": "disk", "SDL_DISKAUDIOFILE": str(self.heard())}
        return ViewWindow(desk, revere.app_dir() / "vision.exe", self.data, camera_id, log_path, env=env)

    def heard(self) -> pathlib.Path:
        return self.out_dir / "heard.raw"
