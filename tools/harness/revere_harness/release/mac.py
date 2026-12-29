"""Revere on a Mac, from its .dmg: dragged into Applications, opened there, and asked about by macOS.

    python -m revere_harness.release.mac --part update --first revere-v0.0.58-macos-app.dmg --new ...
"""
from __future__ import annotations

import contextlib
import pathlib
import shutil
import subprocess
import sys
import tempfile
import time
from typing import Callable, Iterator

from revere_harness.desk import Desk
from revere_harness.release import mac_questions, recorder, suite
from revere_harness.release.computer import Computer
from revere_harness.release.linux import command
from revere_harness.release.suite import Part, ReleaseTest
from revere_harness.view_steps import CHANGED, UNTOUCHED
from revere_harness.view_window import ViewWindow

APPLICATIONS = pathlib.Path("/Applications")
APPS = ("Revere.app", "Vision.app")
NOT_FOUND_S = 60.0              # Revere searches for cameras again and again; with permission it has them long before


class Mac(Computer):
    """The .dmg for Apple's chips."""
    package = "-macos-app.dmg"
    vision_file = "Vision.app/Contents/MacOS/vision"
    asks = refuses = True
    not_tested = ("a restart, signing out and in, and sleep", "macOS stopping a downloaded app at first (System Settings, Open Anyway)")

    def __init__(self, out_dir: pathlib.Path, ffmpeg: str) -> None:
        super().__init__(out_dir, ffmpeg)
        self.data = pathlib.Path.home() / "Library" / "Application Support" / "Revere" / "revere"

    def make_desk(self) -> Desk:
        from revere_harness.desk.mac import MacDesk
        return MacDesk(self.out_dir / "screen", self.ffmpeg)

    @contextlib.contextmanager
    def _opened(self, package: pathlib.Path) -> Iterator[pathlib.Path]:
        with tempfile.TemporaryDirectory(dir=self.out_dir) as folder:
            command("hdiutil", "attach", "-nobrowse", "-readonly", "-mountpoint", folder, str(package))
            try:
                yield pathlib.Path(folder)
            finally:
                command("hdiutil", "detach", "-force", folder)

    def install(self, package: pathlib.Path) -> None:
        """Both apps into Applications, in place of what is there, as Finder's "Replace" does."""
        with self._opened(package) as disk:
            for app in APPS:
                if (APPLICATIONS / app).exists():
                    shutil.rmtree(APPLICATIONS / app)
                command("ditto", str(disk / app), str(APPLICATIONS / app))

    def update(self, package: pathlib.Path) -> None:
        self.quit()
        self.install(package)

    def start(self) -> dict:
        # By `open`, as a double click does: started from here, macOS would take it for a part of this test.
        self.must_not_run()
        command("open", str(APPLICATIONS / "Revere.app"))
        return recorder.wait_until_it_answers()

    def quit(self, timeout: float = 40.0) -> float:
        started = time.monotonic()
        subprocess.run([str(APPLICATIONS / "Revere.app/Contents/MacOS/revere"), "--quit"], timeout=timeout, capture_output=True)
        return recorder.wait_until_gone(started, timeout)

    def _files(self, folder: pathlib.Path) -> dict[str, str]:
        return {f"{app}/{name}": digest for app in APPS for name, digest in recorder.files_in(folder / app).items()}

    def program_files(self) -> dict[str, str]:
        return self._files(APPLICATIONS)

    def package_files(self, package: pathlib.Path) -> dict[str, str]:
        with self._opened(package) as disk:
            return self._files(disk)

    def view(self, desk: Desk, camera_id: str, log_path: pathlib.Path) -> ViewWindow:
        return ViewWindow(desk, APPLICATIONS / self.vision_file, self.data, camera_id, log_path)

    def answer_questions(self, wait: float, seen: Callable[[], None]) -> list[str]:
        return mac_questions.answer_all(wait, seen)


class IntelMac(Mac):
    """The .dmg for Intel's chips."""
    package = "-macos-intel-app.dmg"


def denied(test: ReleaseTest) -> None:
    """The same with "Don't Allow" for Revere: it must find no camera, or the other parts say nothing about this question."""
    run, settings = test.run, test.settings
    with run.step("the desktop can be seen"):
        test.see_desktop()
    # The cameras first: macOS may ask about this test's own program, too, and that one gets a yes.
    test.start_cameras()
    with run.step("the cameras may use the network"):
        test.answer("after the cameras' start")
    with run.step(f"{settings.first_version} installs"):
        test.install(settings.first)
    with run.step(f"Revere starts and says it is {settings.first_version}"):
        test.is_version(test.computer.start(), settings.first_version)
        test.api = test.computer.api()
    refused = False
    with run.step("Revere's question is answered with no"):
        asked = mac_questions.answer_all(suite.QUESTION_S, test.see_question, yes=lambda question: "Revere" not in question.words)
        test.asked += [f"after Revere's start, answered with no: {words}" for words in asked]
        refused = any("Revere" in words for words in asked)
        run.check(refused, f"macOS asked nothing about Revere; it asked: {'; '.join(asked) or 'nothing'}")
    with run.step("Revere finds no camera"):
        if test.api is None or not refused:
            run.skip("Revere wasn't refused anything")
        time.sleep(NOT_FOUND_S)
        found = sorted(name for name in (CHANGED, UNTOUCHED) if test.api.camera(name) is not None)
        test.cameras_are_well()
        run.check(not found, f"it found {', '.join(found)} without permission, so finding a camera proves nothing here")


PARTS = {
    **suite.PARTS,
    "denied": Part(["the desktop can be seen", "camera cam1 starts", "camera cam2 starts", "the cameras may use the network", "{first} installs",
                    "Revere starts and says it is {first}", "Revere's question is answered with no", "Revere finds no camera"], denied),
}


if __name__ == "__main__":
    sys.exit(suite.main(None, {"mac": Mac, "mac_intel": IntelMac}, PARTS))
