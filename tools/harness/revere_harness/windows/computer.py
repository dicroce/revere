"""Revere in Windows, from its installer."""
from __future__ import annotations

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
COVERED_S = 10.0


def allow(program: pathlib.Path) -> None:
    """What "Allow" does when the firewall asks about a program, in a window over everything. With this it doesn't ask."""
    run("netsh", "advfirewall", "firewall", "add", "rule", f"name=harness: {program.stem}", "dir=in", "action=allow", f"program={program}")


class Windows(Computer):
    package = "-windows-app-setup.exe"
    vision_file = "vision.exe"
    not_tested = ("Windows' permission question and the Smart Screen warning",
                  "what the firewall of Windows 11 asks about Revere: the test allows Revere beforehand, as a person's \"Allow\" does",
                  "a restart, pulling the plug, and signing out and in on Windows 11 (on Windows Server the part \"signin\" does it)")

    def __init__(self, out_dir: pathlib.Path, ffmpeg: str) -> None:
        super().__init__(out_dir, ffmpeg)
        self.data = revere.data_dir()

    def make_desk(self) -> Desk:
        from revere_harness.desk.windows import WindowsDesk
        return WindowsDesk()

    def make_ready(self, desk: Desk, cameras: pathlib.Path) -> list[str]:
        for program in (cameras, pathlib.Path(sys.executable)):
            allow(program)
        said = []
        for _ in range(5):
            name = "nothing"
            try:
                if (front := desk.program_at(desk.width // 2, desk.height // 2)) is not None:
                    name = front.name()
                    if name.lower() == FIRST_PAGES:
                        front.kill()
            except psutil.Error as error:
                name = f"{name} ({error})"
            said.append(f"in the middle of the screen: {name}")
            if name.lower() != FIRST_PAGES:
                break
            time.sleep(2.0)     # another of its pages may follow
        return said

    def ready_for_view(self, desk: Desk) -> list[str]:
        said = []
        for _ in range(3):
            if self._names(desk, [(desk.width // 2, desk.height // 2)]) != [START_MENU]:
                break
            desk.key("Escape")
            said.append("closed Windows' Start menu")
            time.sleep(2.0)
        return said

    def _names(self, desk: Desk, points: list[tuple[int, int]], but: int | None = None) -> list[str]:
        """Whose windows are at these points, without the program with the number `but`."""
        found = set()
        for x, y in points:
            try:
                front = desk.program_at(x, y)
                if front is None or front.pid != but:
                    found.add(front.name().lower() if front else "nothing")
            except psutil.Error as error:
                found.add(f"a program that can't be read ({type(error).__name__})")
        return sorted(found)

    def covers(self, desk: Desk, view: ViewWindow) -> str:
        v = view.layout.video
        points = [(v.x + v.w * i // 10, v.y + v.h * j // 10) for i in range(1, 10, 2) for j in range(1, 10, 2)]
        until = time.monotonic() + COVERED_S     # View's window needs a moment to be there at all
        while (names := self._names(desk, points, view.proc.pid)) and view.running and time.monotonic() < until:
            time.sleep(0.2)
        return ", ".join(names) if view.running else ""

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
        return ViewWindow(desk, revere.app_dir() / "vision.exe", self.data, camera_id, log_path)
