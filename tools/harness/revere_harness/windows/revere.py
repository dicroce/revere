"""Revere as a customer has it: from the installer, in its own folder, started without any option."""
from __future__ import annotations

import os
import pathlib
import re
import subprocess
import time

from revere_harness.api import Api
from revere_harness.release import recorder
from revere_harness.release.recorder import running, wait_until_it_answers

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


def start() -> dict:
    if running():
        raise RuntimeError("a Revere is running already")
    subprocess.Popen([str(app_dir() / "revere.exe")], cwd=str(app_dir()))
    return wait_until_it_answers()


def quit(timeout: float = 40.0) -> float:
    """Ask Revere to quit, as the installer does. Returns the seconds until its process is gone."""
    started = time.monotonic()
    subprocess.run([str(app_dir() / "revere.exe"), "--quit"], timeout=timeout)
    return recorder.wait_until_gone(started, timeout)


def api(data: pathlib.Path | None = None) -> Api:
    return recorder.api(data or data_dir())


def newest_log(data: pathlib.Path | None = None) -> str:
    """What the newest log file says."""
    found = recorder.logs(data or data_dir())
    return found[-1].read_text(encoding="utf-8", errors="replace") if found else ""


def program_files() -> dict[str, str]:
    """Every file of the program and its checksum, but the uninstaller's own, which differ from one install to the next, and
    imgui.ini: Revere and View write that themselves into the folder they are started in, where they may."""
    return {name: digest for name, digest in recorder.files_in(app_dir()).items() if not name.startswith("unins") and name != "imgui.ini"}


def firewall_rules() -> list[str]:
    """Which of Revere's firewall rules are there."""
    return [rule for rule in RULES
            if subprocess.run(["netsh", "advfirewall", "firewall", "show", "rule", f"name={rule}"], capture_output=True, timeout=60).returncode == 0]


def rules_for_our_programs(listed: str) -> list[str]:
    """What Windows' firewall has for the programs in Revere's folder, a line for each rule, from `netsh ... show rule name=all verbose`."""
    out, folder = [], str(app_dir()).lower()
    for block in re.split(r"(?m)^(?=Rule Name:)", listed):
        rule = dict(re.findall(r"(?m)^(\S[^:\n]*):[ \t]*(.*?)[ \t\r]*$", block))
        if rule.get("Program", "").lower().startswith(folder):
            what = ("Action", "Direction", "Protocol", "LocalPort", "RemoteIP", "Profiles", "Enabled")
            out.append(f"{rule['Rule Name']}: {pathlib.PureWindowsPath(rule['Program']).name}, " + ", ".join(f"{name} {rule.get(name, '?')}" for name in what))
    return out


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
