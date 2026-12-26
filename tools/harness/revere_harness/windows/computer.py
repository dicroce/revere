"""Revere in Windows, from its installer."""
from __future__ import annotations

import pathlib
import shutil

from revere_harness.desk import Desk
from revere_harness.release.computer import Computer
from revere_harness.view_window import ViewWindow
from revere_harness.windows import revere


class Windows(Computer):
    package = "-windows-app-setup.exe"
    vision_file = "vision.exe"
    not_tested = ("Windows' permission question and the Smart Screen warning",
                  "a restart, pulling the plug, and signing out and in on Windows 11 (on Windows Server the part \"signin\" does it)")

    def __init__(self, out_dir: pathlib.Path, ffmpeg: str) -> None:
        super().__init__(out_dir, ffmpeg)
        self.data = revere.data_dir()

    def make_desk(self) -> Desk:
        from revere_harness.desk.windows import WindowsDesk
        return WindowsDesk()

    def install(self, package: pathlib.Path) -> None:
        revere.install(package, self.out_dir / f"setup-{self.version_of(package)}.log")

    def update(self, package: pathlib.Path) -> None:
        # The installer asks the running Revere to quit. It starts the new one only when a person clicks through its pages.
        self.install(package)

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
