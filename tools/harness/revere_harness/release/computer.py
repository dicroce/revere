"""One kind of computer: how somebody there installs, updates, starts and quits Revere, and what the test sees it on."""
from __future__ import annotations

import abc
import pathlib
from typing import Callable

from revere_harness.api import Api
from revere_harness.desk import Desk
from revere_harness.release import recorder
from revere_harness.view_window import ViewWindow


class Computer(abc.ABC):
    # What the packages for it are called: revere-v1.0.0<package>.
    package: str
    # Vision's program among program_files().
    vision_file: str
    # The system asks somebody before Revere may look for cameras.
    asks = False
    # A new version is another file than the old one, so "Start at login" has to follow it.
    new_file = False
    # The update test also does here what a person looks at: sound, an export, View once more, and the way back.
    as_a_person = False
    not_tested: tuple[str, ...] = ()
    # Where Revere and Vision keep their things here.
    data: pathlib.Path

    def __init__(self, out_dir: pathlib.Path, ffmpeg: str) -> None:
        self.out_dir, self.ffmpeg = out_dir, ffmpeg

    @classmethod
    def version_of(cls, package: pathlib.Path) -> str:
        """The version in a package's name."""
        name = package.name
        if not (name.startswith("revere-v") and name.endswith(cls.package) and len(name) > len("revere-v" + cls.package)):
            raise ValueError(f"{name} isn't named like one of Revere's packages here (revere-v1.2.3{cls.package})")
        return name[len("revere-v"):-len(cls.package)]

    @abc.abstractmethod
    def make_desk(self) -> Desk: ...

    def make_ready(self, desk: Desk, cameras: pathlib.Path) -> list[str]:
        """Take away what a new computer puts in front of the test itself, never anything about Revere. `cameras`: the program
        that serves the simulated ones. Returns what to say about it in the report."""
        return []

    @abc.abstractmethod
    def install(self, package: pathlib.Path) -> list[str] | None:
        """On a computer without Revere. May return what to say about it in the report."""

    @abc.abstractmethod
    def update(self, package: pathlib.Path) -> list[str] | None:
        """Over a Revere that is running, as our help page says. The old one has quit when this is over. May return what to say
        about it in the report."""

    @abc.abstractmethod
    def start(self) -> dict:
        """Returns what Revere says it is."""

    def about_running(self, desk: Desk) -> list[str]:
        """What to say in the report about the Revere that records now. Never a failure."""
        return []

    def ready_for_view(self, desk: Desk) -> list[str]:
        """Take away what the system itself has opened where View will be. Returns what to say about it in the report."""
        return []

    # Set where such windows come: called before and after each picture of View.
    looks_over_view = False

    def uncover(self, desk: Desk, view: ViewWindow, wait: float = 0.0) -> tuple[list[str], str]:
        """Close what the computer itself has opened over View's picture, and only that. Returns what was closed, for the
        report, and which other programs are over it after `wait` seconds, "" when none is."""
        return [], ""

    def start_updated(self) -> dict:
        """After update(), where that doesn't start the new version by itself."""
        return self.start()

    @abc.abstractmethod
    def quit(self, timeout: float = 40.0) -> float:
        """Returns the seconds until its process is gone."""

    def api(self) -> Api:
        return recorder.api(self.data)

    def newest_log(self) -> str:
        """The name of the newest log file, "" when there is none."""
        found = recorder.logs(self.data)
        return found[-1].name if found else ""

    def read_log(self, name: str) -> str:
        return (self.data / "logs" / name).read_text(encoding="utf-8", errors="replace")

    def program_log(self, program: str) -> str:
        """Everything "revere" or "vision" has written so far, every start of it, the oldest first."""
        found = sorted((self.data / "logs").glob(f"{program}_log_*"), key=lambda f: f.stat().st_mtime)
        if not found:
            raise FileNotFoundError(f"{program} has no log")
        return "\n".join(f.read_text(encoding="utf-8", errors="replace") for f in found)

    @abc.abstractmethod
    def program_files(self) -> dict[str, str]:
        """Every file of the program as it is installed, and its checksum."""

    @abc.abstractmethod
    def package_files(self, package: pathlib.Path) -> dict[str, str]:
        """The same, from the package itself. The last thing a test does: it may install it again."""

    @abc.abstractmethod
    def view(self, desk: Desk, camera_id: str, log_path: pathlib.Path) -> ViewWindow: ...

    def heard(self) -> pathlib.Path:
        """What View has played so far, where as_a_person is set: raw, 48000 times a second, 16 bits, left and right."""
        raise NotImplementedError

    def answer_questions(self, wait: float, seen: Callable[[], None]) -> list[str]:
        """Say yes to what the system asks, and return its words. `wait`: how long a question may take to appear. `seen` is
        called while one is on the screen, before the answer."""
        return []

    def set_login_entry(self) -> None:
        """Turn "Start at login" on, as Revere writes it."""
        raise NotImplementedError

    def login_entry(self) -> str:
        """What starts at login."""
        raise NotImplementedError

    @staticmethod
    def must_not_run() -> None:
        if recorder.running():
            raise RuntimeError("a Revere is running already")
