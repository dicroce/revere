"""Revere on Linux: the .deb as a service that starts with the computer, and the AppImage on a desktop.

    python -m revere_harness.release.linux --kind deb --part update --first revere-v0.0.58-linux-amd64.deb --new ...
"""
from __future__ import annotations

import os
import pathlib
import shutil
import subprocess
import sys
import tempfile
import time

import psutil

from revere_harness import view_window
from revere_harness.api import Api
from revere_harness.desk import Desk
from revere_harness.desk.xvfb import XvfbDesk
from revere_harness.release import recorder, suite
from revere_harness.release.computer import Computer
from revere_harness.view_window import ViewWindow

# Without a graphics card and a sound card, whatever this computer has.
SOFTWARE = {"SDL_VIDEODRIVER": "x11", "SDL_AUDIODRIVER": "dummy", "LIBGL_ALWAYS_SOFTWARE": "1", "GALLIUM_DRIVER": "llvmpipe",
            "CUDA_VISIBLE_DEVICES": "", "LIBVA_DRIVERS_PATH": "/nonexistent"}


def command(*args: str, timeout: float = 600.0, cwd: pathlib.Path | None = None) -> str:
    done = subprocess.run(args, capture_output=True, text=True, errors="replace", timeout=timeout, cwd=cwd)
    if done.returncode != 0:
        raise RuntimeError(f"{' '.join(args[:4])} ended with {done.returncode}: {(done.stderr or done.stdout).strip()[-600:]}")
    return done.stdout


class JournalView(ViewWindow):
    """On Linux, Vision writes its log to the system's."""

    def log(self) -> str:
        done = subprocess.run(["journalctl", "--no-pager", "-o", "cat", "-t", "vision"], capture_output=True, text=True, errors="replace", timeout=60)
        return "\n".join((done.stdout, super().log()))


class _Linux(Computer):
    def make_desk(self) -> Desk:
        self.desk = XvfbDesk(self.out_dir / "screen", 1920, 1080)
        self.desk.start()
        return self.desk

    # Here Revere writes to the system's log and to no file. What one Revere wrote is found by its number.

    def newest_log(self) -> str:
        found = recorder.running()
        return str(found[0].pid) if len(found) == 1 and self.read_log(str(found[0].pid)).strip() else ""

    def read_log(self, name: str) -> str:
        command("sudo", "-n", "journalctl", "--sync")
        return command("sudo", "-n", "journalctl", "-b", "--no-pager", "-q", "-o", "cat", f"_PID={name}")


    def program_log(self, program: str) -> str:
        # With the time of each line, to lay one program's log beside the other's.
        command("sudo", "-n", "journalctl", "--sync")
        return command("sudo", "-n", "journalctl", "-b", "--no-pager", "-q", "-o", "short-iso-precise", f"SYSLOG_IDENTIFIER={program}")


class Deb(_Linux):
    """Installed with apt, run by systemd as its own user: our help page's way for a computer that records day and night."""
    package = "-linux-amd64.deb"
    vision_file = "vision"
    not_tested = ("a restart of the computer", "our apt repository: the package is a downloaded file here")
    FOLDER, DATA = pathlib.Path("/opt/revere"), "/var/lib/revere"

    def _apt(self, package: pathlib.Path, *more: str) -> None:
        command("sudo", "-n", "env", "DEBIAN_FRONTEND=noninteractive", "apt-get", "install", "-y", *more, "-o", "DPkg::Lock::Timeout=120", str(package))

    def install(self, package: pathlib.Path) -> None:
        # A mirror that doesn't answer would hold this for as long as it may take.
        command("sudo", "-n", "apt-get", "-o", "Acquire::http::Timeout=20", "-o", "Acquire::Retries=3", "update")
        self._apt(package)

    def start(self) -> dict:
        self.must_not_run()
        command("sudo", "-n", str(self.FOLDER / "revere"), "--install-service")
        return recorder.wait_until_it_answers()

    def update(self, package: pathlib.Path) -> list[str]:
        # build_deb.sh numbers a build without a tag below every release. A release must do without this, or a wrong number in
        # its package wouldn't be noticed.
        if not suite.COMMIT.fullmatch(self.version_of(package)):
            self._apt(package)
            return []
        self._apt(package, "--allow-downgrades")
        return ["a build that isn't released: apt was allowed to go to a lower version number, so whether the package's own number is right wasn't tested"]

    def start_updated(self) -> dict:
        # The package restarts a service that is running. After quit() it's started here.
        if not recorder.running():
            command("sudo", "-n", "systemctl", "start", "revere")
        return recorder.wait_until_it_answers()

    def quit(self, timeout: float = 40.0) -> float:
        started = time.monotonic()
        command("sudo", "-n", "systemctl", "stop", "revere", timeout=timeout + 60.0)
        return recorder.wait_until_gone(started, timeout)

    def _key(self) -> str:
        # Its folder is closed to every other account.
        deadline = time.monotonic() + 30.0
        while time.monotonic() < deadline:
            done = subprocess.run(["sudo", "-n", "cat", f"{self.DATA}/local_api_token"], capture_output=True, text=True, timeout=30)
            if done.returncode == 0 and done.stdout.strip():
                return done.stdout.strip()
            time.sleep(0.2)
        raise RuntimeError("Revere wrote no local_api_token")

    def api(self) -> Api:
        return Api(recorder.PAGE, self._key())

    def program_files(self) -> dict[str, str]:
        return recorder.files_in(self.FOLDER)

    def package_files(self, package: pathlib.Path) -> dict[str, str]:
        with tempfile.TemporaryDirectory(dir=self.out_dir) as folder:
            command("dpkg-deb", "-x", str(package), folder)
            return recorder.files_in(pathlib.Path(folder) / "opt" / "revere")

    def view(self, desk: Desk, camera_id: str, log_path: pathlib.Path) -> ViewWindow:
        # View looks for the key in this account's own folder; the service's folder is closed to it. It asks the system where
        # that is and not $HOME, so another folder wouldn't do.
        home = pathlib.Path.home()
        data = view_window.linux_home(home)
        data.mkdir(parents=True, exist_ok=True)
        key = data / "local_api_token"
        key.touch(mode=0o600)
        key.write_text(self._key())
        program = self.FOLDER / "vision"
        return JournalView(desk, program, data, camera_id, log_path, env=view_window.linux_env(home, program, self.desk.display_name))


class DebArm(Deb):
    """The Raspberry Pi's package."""
    package = "-linux-arm64.deb"
    not_tested = (*Deb.not_tested, "a Raspberry Pi and its Debian: this is a server with Ubuntu")


class AppImage(_Linux):
    """One file, started by hand on a desktop. A new version is another file beside it."""
    package = "-linux-app.AppImage"
    vision_file = "bin/vision"
    new_file = True
    not_tested = ("signing in on a real desktop: only what would start then is read", "a tray icon: the virtual screen has none")

    def __init__(self, out_dir: pathlib.Path, ffmpeg: str) -> None:
        super().__init__(out_dir, ffmpeg)
        self.data = view_window.linux_home(pathlib.Path.home())
        self.entry = pathlib.Path.home() / ".config" / "autostart" / "Revere.desktop"
        self.file = pathlib.Path()

    def install(self, package: pathlib.Path) -> None:
        """What the help page's command does: make it a program."""
        package.chmod(0o755)
        self.file = package

    def start(self) -> dict:
        self.must_not_run()
        env = {**os.environ, **SOFTWARE, "DISPLAY": self.desk.display_name}
        env.pop("WAYLAND_DISPLAY", None)
        with open(self.out_dir / "appimage.log", "ab") as log:
            recorder.start_apart([str(self.file)], cwd=self.file.parent, env=env, stdout=log, stderr=log, start_new_session=True)
        return recorder.wait_until_it_answers()

    def update(self, package: pathlib.Path) -> None:
        self.quit()
        self.install(package)

    def quit(self, timeout: float = 40.0) -> float:
        started = time.monotonic()
        subprocess.run([str(self.file), "--quit"], timeout=timeout, capture_output=True)
        return recorder.wait_until_gone(started, timeout)

    def _process(self) -> psutil.Process:
        found = recorder.running()
        if len(found) != 1:
            raise RuntimeError(f"{len(found)} Reveres are running")
        return found[0]

    def program_files(self) -> dict[str, str]:
        """What the running Revere is made of: an AppImage opens itself as a folder while it runs (…/usr/bin/revere)."""
        return recorder.files_in(pathlib.Path(self._process().exe()).parents[1])

    def package_files(self, package: pathlib.Path) -> dict[str, str]:
        with tempfile.TemporaryDirectory(dir=self.out_dir) as folder:
            command(str(package), "--appimage-extract", cwd=pathlib.Path(folder))
            return recorder.files_in(pathlib.Path(folder) / "squashfs-root" / "usr")

    def view(self, desk: Desk, camera_id: str, log_path: pathlib.Path) -> ViewWindow:
        # As Revere's own View button does it: the Vision beside it, with what Revere itself was started with.
        process = self._process()
        return JournalView(desk, pathlib.Path(process.exe()).parent / "vision", self.data, camera_id, log_path, env=process.environ())

    def set_login_entry(self) -> None:
        # As r_startup::set_autostart writes it.
        self.entry.parent.mkdir(parents=True, exist_ok=True)
        self.entry.write_text(f'[Desktop Entry]\nType=Application\nName=Revere\nExec={self.file} --start_minimized\nIcon=revere\n'
                              "Comment=Revere Video Surveillance System\nX-GNOME-Autostart-enabled=true\nStartupNotify=false\nTerminal=false\n")

    def login_entry(self) -> str:
        lines = self.entry.read_text(encoding="utf-8").splitlines() if self.entry.is_file() else []
        return next((line[len("Exec="):] for line in lines if line.startswith("Exec=")), "")


if __name__ == "__main__":
    if shutil.which("sudo") is None:
        sys.exit("this needs sudo")
    sys.exit(suite.main(None, {"deb": Deb, "deb_arm": DebArm, "appimage": AppImage}, suite.PARTS))
