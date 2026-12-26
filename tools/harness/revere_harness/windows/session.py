"""Signing in and out for real: a second Windows session for the standard account, through Remote Desktop to this very
computer. Windows Server allows two sessions at a time; Windows 11 allows one, so there this would end the test itself."""
from __future__ import annotations

import pathlib
import re
import subprocess
import time

from revere_harness.windows import guard
from revere_harness.windows.account import StandardAccount
from revere_harness.windows.command import run

# This computer under another of its own addresses: the Remote Desktop program refuses to connect to 127.0.0.1.
ADDRESS = "127.0.0.2"
TERMINAL_SERVER = r"HKLM\SYSTEM\CurrentControlSet\Control\Terminal Server"


def is_server() -> bool:
    return "Server" in run("powershell", "-NoProfile", "-Command", "(Get-CimInstance Win32_OperatingSystem).Caption")


def session_id(listing: str, user: str) -> int | None:
    """The account's session from what `query session` prints, or None. The columns are: name, user, id, state."""
    for line in listing.splitlines():
        found = re.search(rf"(?:^|\s){re.escape(user)}\s+(\d+)\s", line, re.IGNORECASE)
        if found:
            return int(found.group(1))
    return None


def rdp_file(user: str) -> str:
    return "\n".join((f"full address:s:{ADDRESS}", f"username:s:{user}", "authentication level:i:0", "prompt for credentials:i:0", "enablecredsspsupport:i:0",
                      "desktopwidth:i:1280", "desktopheight:i:800", "screen mode id:i:1", "redirectclipboard:i:0", "redirectprinters:i:0", "audiomode:i:2")) + "\n"


class SecondSession:
    def __init__(self, user: StandardAccount, work_dir: pathlib.Path) -> None:
        self.user, self.work_dir = user, work_dir
        self.client: subprocess.Popen | None = None

    def allow(self) -> None:
        """Let the account sign in through Remote Desktop, from this computer only."""
        guard()
        run("net", "localgroup", "Remote Desktop Users", self.user.name, "/add")
        run("reg", "add", TERMINAL_SERVER, "/v", "fDenyTSConnections", "/t", "REG_DWORD", "/d", "0", "/f")
        run("reg", "add", TERMINAL_SERVER + r"\WinStations\RDP-Tcp", "/v", "UserAuthentication", "/t", "REG_DWORD", "/d", "0", "/f")
        run("netsh", "advfirewall", "firewall", "add", "rule", "name=harness: no Remote Desktop from outside", "dir=in", "action=block", "protocol=TCP", "localport=3389",
             "interfacetype=lan")
        run("cmdkey", f"/generic:TERMSRV/{ADDRESS}", f"/user:{self.user.name}", f"/pass:{self.user._password}",
            secret=self.user._password)

    def id(self) -> int | None:
        return session_id(run("query", "session", may_fail=True), self.user.name)

    def sign_in(self, timeout: float = 90.0) -> int:
        file = self.work_dir / "second-session.rdp"
        file.write_text(rdp_file(self.user.name), encoding="utf-8")
        self.client = subprocess.Popen(["mstsc", str(file)])
        deadline = time.monotonic() + timeout
        while (found := self.id()) is None:
            if time.monotonic() > deadline:
                raise RuntimeError(f"{self.user.name} isn't signed in after {timeout:.0f} s")
            time.sleep(1.0)
        return found

    def sign_out(self, timeout: float = 90.0) -> float:
        """Sign the account out, as "Sign out" in the Start menu does. Returns the seconds until the session is gone."""
        number = self.id()
        if number is None:
            raise RuntimeError(f"{self.user.name} isn't signed in")
        started = time.monotonic()
        run("logoff", str(number))
        while self.id() is not None:
            if time.monotonic() - started > timeout:
                raise RuntimeError(f"{self.user.name} is still signed in {timeout:.0f} s after signing out")
            time.sleep(0.5)
        self.close()
        return time.monotonic() - started

    def close(self) -> None:
        if self.client is not None and self.client.poll() is None:
            self.client.terminate()
            self.client.wait(10)
        self.client = None
