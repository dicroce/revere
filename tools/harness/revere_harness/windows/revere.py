"""Revere as a customer has it: from the installer, in its own folder, started without any option."""
from __future__ import annotations

import hashlib
import json
import os
import pathlib
import subprocess
import time
import urllib.request

import psutil

from revere_harness.api import Api

PAGE = "http://127.0.0.1:8088"
RUN_KEY = r"Software\Microsoft\Windows\CurrentVersion\Run"
RULES = ("Revere local plugin ports (TCP)", "Revere local plugin ports (UDP)")


def app_dir() -> pathlib.Path:
    return pathlib.Path(os.environ["ProgramFiles"]) / "Revere Surveillance"


def data_dir(local_app_data: pathlib.Path | None = None) -> pathlib.Path:
    """Where Revere and Vision keep their things in an account (r_local_api_token::default_top_dir)."""
    return (local_app_data or pathlib.Path(os.environ["LOCALAPPDATA"])) / "revere" / "revere"


def install(installer: pathlib.Path, log: pathlib.Path, timeout: float = 600.0) -> float:
    """Run the installer without its pages. Returns the seconds it took."""
    started = time.monotonic()
    done = subprocess.run([str(installer), "/VERYSILENT", "/SUPPRESSMSGBOXES", "/NORESTART", f"/LOG={log}"], timeout=timeout)
    if done.returncode != 0:
        raise RuntimeError(f"{installer.name} ended with {done.returncode}; see {log.name}")
    if not (app_dir() / "revere.exe").is_file():
        raise RuntimeError(f"{installer.name} ended well, but {app_dir() / 'revere.exe'} isn't there")
    return time.monotonic() - started


def uninstall(log: pathlib.Path, timeout: float = 300.0) -> None:
    """Run the uninstaller without questions, and wait until the copy of itself that does the work has ended."""
    done = subprocess.run([str(app_dir() / "unins000.exe"), "/VERYSILENT", "/SUPPRESSMSGBOXES", "/NORESTART", f"/LOG={log}"], timeout=timeout)
    if done.returncode != 0:
        raise RuntimeError(f"the uninstaller ended with {done.returncode}; see {log.name}")
    deadline = time.monotonic() + 60.0
    while (app_dir() / "unins000.exe").exists() and time.monotonic() < deadline:
        time.sleep(0.5)


def running() -> list[psutil.Process]:
    return [p for p in psutil.process_iter(["name"]) if (p.info["name"] or "").lower() == "revere.exe"]


def version() -> dict | None:
    """What the running Revere says it is, or None when nothing answers. Asked of Revere, not read from a file."""
    try:
        with urllib.request.urlopen(PAGE + "/version", timeout=5.0) as answer:
            return json.loads(answer.read())
    except (OSError, ValueError):
        return None


def wait_until_it_answers(timeout: float = 90.0) -> dict:
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        found = version()
        if found is not None:
            return found
        time.sleep(0.5)
    raise RuntimeError(f"Revere doesn't answer after {timeout:.0f} s; {len(running())} revere.exe running")


def start() -> dict:
    if running():
        raise RuntimeError("a Revere is running already")
    subprocess.Popen([str(app_dir() / "revere.exe")], cwd=str(app_dir()))
    return wait_until_it_answers()


def quit(timeout: float = 40.0) -> float:
    """Ask Revere to quit, as the installer does. Returns the seconds until its process is gone."""
    started = time.monotonic()
    subprocess.run([str(app_dir() / "revere.exe"), "--quit"], timeout=timeout)
    while running():
        if time.monotonic() - started > timeout:
            raise RuntimeError(f"Revere still runs {timeout:.0f} s after it was asked to quit")
        time.sleep(0.2)
    return time.monotonic() - started


def api(data: pathlib.Path | None = None, timeout: float = 30.0) -> Api:
    key = (data or data_dir()) / "local_api_token"
    deadline = time.monotonic() + timeout
    while not (key.exists() and key.stat().st_size):
        if time.monotonic() > deadline:
            raise RuntimeError(f"Revere wrote no {key.name}")
        time.sleep(0.2)
    return Api(PAGE, key.read_text().strip())


def newest_log(data: pathlib.Path | None = None) -> str:
    logs = sorted(((data or data_dir()) / "logs").glob("revere_log_*"), key=lambda f: f.stat().st_mtime)
    return logs[-1].read_text(encoding="utf-8", errors="replace") if logs else ""


def program_files() -> dict[str, str]:
    """Every file of the program and its checksum, but the uninstaller's own, which differ from one install to the next."""
    root = app_dir()
    return {f.relative_to(root).as_posix(): hashlib.sha256(f.read_bytes()).hexdigest()
            for f in sorted(root.rglob("*")) if f.is_file() and not f.name.startswith("unins")} if root.is_dir() else {}


def differences(wanted: dict[str, str], found: dict[str, str]) -> list[str]:
    return ([f"missing: {name}" for name in sorted(wanted.keys() - found.keys())]
            + [f"left over: {name}" for name in sorted(found.keys() - wanted.keys())]
            + [f"another version: {name}" for name in sorted(wanted.keys() & found.keys()) if wanted[name] != found[name]])


def firewall_rules() -> list[str]:
    """Which of Revere's firewall rules are there."""
    return [rule for rule in RULES
            if subprocess.run(["netsh", "advfirewall", "firewall", "show", "rule", f"name={rule}"], capture_output=True, timeout=60).returncode == 0]


def start_entry() -> str | None:
    """Revere's "start at login" entry in this account."""
    import winreg
    try:
        with winreg.OpenKey(winreg.HKEY_CURRENT_USER, RUN_KEY) as key:
            return str(winreg.QueryValueEx(key, "Revere")[0])
    except FileNotFoundError:
        return None


def start_command() -> str:
    """What Revere writes there when "Start at login" is ticked (r_startup::set_autostart)."""
    return f'"{app_dir() / "revere.exe"}" --start_minimized'


def session_of(pid: int) -> int:
    """The Windows session a process belongs to."""
    import ctypes
    number = ctypes.c_ulong()
    if not ctypes.WinDLL("kernel32", use_last_error=True).ProcessIdToSessionId(pid, ctypes.byref(number)):
        raise ctypes.WinError(ctypes.get_last_error())
    return number.value


def set_start_entry() -> None:
    import winreg
    with winreg.CreateKey(winreg.HKEY_CURRENT_USER, RUN_KEY) as key:
        winreg.SetValueEx(key, "Revere", 0, winreg.REG_SZ, start_command())
