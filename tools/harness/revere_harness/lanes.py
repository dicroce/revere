"""What the cameras and the recorder are doing over time, written to the run's events for the page's lanes.

Two kinds of event feed the picture. A "fault" is something the harness did to a camera on purpose (unplug,
stall, ...), so a camera that is down by design is told apart from one that fell over. A "streams" event is
the recorder's own view of its cameras, sampled every couple of seconds and written only when something
changed.
"""
from __future__ import annotations

import sys
import threading
from typing import Callable

# What each fault action does to the picture: True = the camera is down by design, False = back, None = degraded
# or restored (a slow link is not "down").
FAULTS: dict[str, bool | None] = {
    "unplug": True, "plug": False,
    "rtsp off": True, "rtsp on": False,
    "stall on": True, "stall off": False,
    "slow": None, "normal": None,
    "removed": None,  # the camera was taken out of the recorder; its lane ends rather than showing it as down
}


def fault_down(action: str) -> bool | None:
    return FAULTS.get(action)


class LanePoller:
    """Polls the recorder's camera list and reports each camera's stream state whenever it changes."""

    def __init__(self, api, names: list[str], report: Callable[[dict], None], interval: float = 2.0,
                 timeout: float = 3.0) -> None:
        self._api = api
        self._names = list(names)
        self._names_lock = threading.Lock()
        self._report = report
        self._interval = interval
        # Short: stop() waits only a few seconds, and a late answer must not be written after the run ended.
        self._timeout = timeout
        self._last: dict[str, tuple[bool, bool]] = {}
        self._stop = threading.Event()
        self._thread: threading.Thread | None = None
        self._warned = False

    def add(self, name: str) -> None:
        """Start following a camera that was added after the poller started."""
        with self._names_lock:
            if name not in self._names:
                self._names.append(name)

    def remove(self, name: str) -> None:
        """Stop following a camera that was taken out of the recorder."""
        with self._names_lock:
            if name in self._names:
                self._names.remove(name)
            self._last.pop(name, None)

    def poll_once(self) -> dict[str, dict]:
        """Read the camera list once; returns (and reports) only the cameras whose state changed."""
        try:
            listed = {c.get("camera_name"): c for c in self._api.cameras(timeout=self._timeout)}
        except Exception:
            return {}  # the recorder not answering is not a camera state; try again next time
        if self._stop.is_set():
            return {}  # the run is over: an answer that arrived late is not written
        changed: dict[str, dict] = {}
        # The names, the comparison and the report are one step under the lock: remove() waits for a poll in
        # flight, so once it returns the camera is never reported again (its removed event comes after).
        with self._names_lock:
            for name in self._names:
                cam = listed.get(name) or {}
                state = (bool(cam.get("receiving_video")), bool(cam.get("stream_failed")))
                if self._last.get(name) != state:
                    self._last[name] = state
                    changed[name] = {"receiving": state[0], "failed": state[1]}
            if changed:
                try:
                    self._report(changed)
                except Exception:
                    for name in changed:
                        self._last.pop(name, None)  # not written: report it again on the next poll
                    raise
        return changed

    def start(self) -> None:
        if self._thread is not None:
            return
        self._thread = threading.Thread(target=self._loop, daemon=True)
        self._thread.start()

    def stop(self) -> None:
        self._stop.set()
        if self._thread is not None:
            self._thread.join(timeout=5.0)

    def _loop(self) -> None:
        while not self._stop.is_set():
            try:
                self.poll_once()
            except Exception as exc:
                # A failed write must not end the poller quietly: say so once, then keep going.
                if not self._warned:
                    self._warned = True
                    print(f"lanes: could not record the cameras' state ({type(exc).__name__}: {exc}); will keep trying",
                          file=sys.stderr, flush=True)
            self._stop.wait(self._interval)
