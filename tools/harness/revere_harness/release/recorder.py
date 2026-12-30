"""The Revere that runs on this computer, asked over its own web page, and its program files."""
from __future__ import annotations

import hashlib
import json
import pathlib
import socket
import subprocess
import threading
import time
import urllib.request

import psutil

from revere_harness.api import Api

PAGE = "http://127.0.0.1:8088"
PORTS = (8088, 8443)            # the page, and the same over HTTPS


def running() -> list[psutil.Process]:
    return [p for p in psutil.process_iter(["name"]) if (p.info["name"] or "").lower() in ("revere", "revere.exe")]


def start_apart(command: list[str], **how: object) -> subprocess.Popen:
    """Start a program that goes on by itself. Someone has to wait for its end, or Linux and macOS go on listing it as running."""
    program = subprocess.Popen(command, **how)
    threading.Thread(target=program.wait, daemon=True).start()
    return program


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
    raise RuntimeError(f"Revere doesn't answer after {timeout:.0f} s; {len(running())} of it running")


def wait_until_gone(started: float, timeout: float) -> float:
    """Returns the seconds from `started` (time.monotonic) until no Revere runs any more."""
    while running():
        if time.monotonic() - started > timeout:
            raise RuntimeError(f"Revere still runs {timeout:.0f} s after it was asked to quit")
        time.sleep(0.2)
    return time.monotonic() - started


def api(data: pathlib.Path, timeout: float = 30.0) -> Api:
    """The local interface of a Revere that keeps its things in `data`, with the key it leaves there."""
    key = data / "local_api_token"
    deadline = time.monotonic() + timeout
    while not (key.exists() and key.stat().st_size):
        if time.monotonic() > deadline:
            raise RuntimeError(f"Revere wrote no {key.name}")
        time.sleep(0.2)
    return Api(PAGE, key.read_text().strip())


def logs(data: pathlib.Path) -> list[pathlib.Path]:
    """Its log files, the newest last."""
    return sorted((data / "logs").glob("revere_log_*"), key=lambda f: f.stat().st_mtime)


def open_to_others() -> list[str]:
    """Where Revere's page answers to other computers. Without remote access it does so nowhere: only this computer sees it."""
    out = []
    for address in sorted({a.address for found in psutil.net_if_addrs().values() for a in found if a.family == socket.AF_INET and not a.address.startswith("127.")}):
        for port in PORTS:
            with socket.socket() as s:
                s.settimeout(1.0)
                if s.connect_ex((address, port)) == 0:
                    out.append(f"port {port}")
    return sorted(set(out))


def listening() -> list[str]:
    """Every address and port where Revere waits for others, this computer's own included."""
    out = set()
    for process in running():
        for c in process.net_connections(kind="inet"):
            udp = c.type == socket.SOCK_DGRAM
            if c.laddr and (udp or c.status == psutil.CONN_LISTEN):
                out.add((c.laddr.port, f"{'UDP' if udp else 'TCP'} {c.laddr.ip} port {c.laddr.port}"))
    return [text for _, text in sorted(out)]


def files_in(root: pathlib.Path) -> dict[str, str]:
    """Every file below a folder and its checksum."""
    return {f.relative_to(root).as_posix(): hashlib.sha256(f.read_bytes()).hexdigest() for f in sorted(root.rglob("*")) if f.is_file()} if root.is_dir() else {}


def differences(wanted: dict[str, str], found: dict[str, str]) -> list[str]:
    return ([f"missing: {name}" for name in sorted(wanted.keys() - found.keys())]
            + [f"left over: {name}" for name in sorted(found.keys() - wanted.keys())]
            + [f"another version: {name}" for name in sorted(wanted.keys() & found.keys()) if wanted[name] != found[name]])
