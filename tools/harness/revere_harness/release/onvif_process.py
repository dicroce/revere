"""A simulated camera's ONVIF side in a process of its own, run by root.

A Mac asks somebody before a program may hear a search on the local network. That goes for this test's own program too, and
on some of GitHub's Macs the question never comes: the program is just refused. Root may always. Revere itself still has to
be allowed, as at home.

The first line of its input is the camera's OnvifConfig. Every further line is one search, sent from here. It ends with its input.
"""
from __future__ import annotations

import contextlib
import dataclasses
import json
import pathlib
import subprocess
import sys
import threading
from typing import Callable, TextIO

from revere_harness.fakecam.onvif import OnvifConfig, OnvifResponder, search
from revere_harness.release import guard

READY, SEEN = "ready", "seen: "
HARNESS = pathlib.Path(__file__).resolve().parents[2]   # where Python finds this module, wherever the test was started


class RootResponder:
    """OnvifResponder's start, stop and requests_seen, for that other process."""

    def __init__(self, config: OnvifConfig, log: Callable[[str], None], command: tuple[str, ...] = ("sudo", "-n", sys.executable)) -> None:
        self.config, self.log = config, log
        self.command = [*command, "-m", "revere_harness.release.onvif_process"]
        self.requests_seen: list[str] = []
        self._proc: subprocess.Popen | None = None
        self._ready = threading.Event()
        self._reader = threading.Thread(target=self._read, daemon=True)

    def start(self, timeout: float = 20.0) -> None:
        if self.command[0] == "sudo":
            guard()     # on a computer at home, the Revere there would find this camera
        self._proc = subprocess.Popen(self.command, cwd=HARNESS, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, bufsize=1)
        self._reader.start()
        self._say(json.dumps(dataclasses.asdict(self.config)))
        if not self._ready.wait(timeout):
            raise RuntimeError(f"{self.config.name}'s ONVIF side doesn't start; see its log")

    def _say(self, line: str) -> None:
        self._proc.stdin.write(line + "\n")
        self._proc.stdin.flush()

    def _read(self) -> None:
        for line in self._proc.stdout:
            line = line.rstrip("\n")
            if line == READY:
                self._ready.set()
            elif line.startswith(SEEN):
                self.requests_seen.append(line[len(SEEN):])
            else:
                self.log(line)

    def search(self) -> list[str]:
        """What goes wrong is in the log."""
        self._say("search")
        return []

    def stop(self) -> None:
        if self._proc is not None:
            with contextlib.suppress(OSError):      # it ended before, with something still to be read
                self._proc.stdin.close()            # a program of root's can't be stopped from here: it ends by itself
            self._proc.wait(timeout=10.0)
            self._reader.join(timeout=2.0)
            self._proc = None


class _Seen(list):
    """Says each request as it comes."""

    def __init__(self, out: TextIO) -> None:
        super().__init__()
        self.out = out

    def append(self, name: str) -> None:
        super().append(name)
        print(SEEN + name, file=self.out, flush=True)


def main(lines: TextIO, out: TextIO) -> None:
    responder = OnvifResponder(OnvifConfig(**json.loads(lines.readline())), log=lambda message: print(message, file=out, flush=True))
    responder.requests_seen = _Seen(out)
    responder.start()
    try:
        print(READY, file=out, flush=True)
        for _ in lines:
            for problem in search():
                print(f"the test's own search failed: {problem}", file=out, flush=True)
    finally:
        responder.stop()


if __name__ == "__main__":
    main(sys.stdin, sys.stdout)
