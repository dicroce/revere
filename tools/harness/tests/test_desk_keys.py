"""A key press for View on Windows, and a View that doesn't close with it. Made up around the window: nothing opens here."""
from __future__ import annotations

import ctypes
import pathlib
import subprocess
import types

import pytest

from revere_harness import view_window
from revere_harness.desk import DeskError
from revere_harness.desk import windows


def _keyboard(monkeypatch, scan: dict[int, int]) -> tuple[windows.WindowsDesk, list]:
    sent = []

    def send(count, item, size):
        key = item._obj.of.key
        sent.append((item._obj.kind, key.key, key.scan, key.flags))
        return 1
    monkeypatch.setattr(windows.time, "sleep", lambda s: None)
    monkeypatch.setattr(ctypes, "get_last_error", lambda: 0, raising=False)
    desk = windows.WindowsDesk.__new__(windows.WindowsDesk)
    desk._user32 = types.SimpleNamespace(SendInput=send, MapVirtualKeyW=lambda code, how: scan.get(code, 0) if how == 0 else 0)
    return desk, sent


def test_a_key_says_where_it_is_on_the_keyboard(monkeypatch):
    desk, sent = _keyboard(monkeypatch, {0x1B: 1, ord("M"): 50})
    desk.key("Escape")
    desk.key("m")
    assert sent == [(1, 0x1B, 1, 0), (1, 0x1B, 1, 2), (1, 77, 50, 0), (1, 77, 50, 2)]
    with pytest.raises(DeskError):
        desk.key("x")       # not on this keyboard: View would drop it, and the test would blame View


@pytest.mark.parametrize("escape,x,code,said", [(True, True, 0, None), (False, True, None, True), (False, False, None, False)],
                         ids=["Escape closes it", "only its X closes it", "nothing closes it"])
def test_what_closed_view_is_known(escape, x, code, said):
    state = types.SimpleNamespace(asked=[], ended=False)

    class Process:
        returncode = 0
        def poll(self): return 0 if state.ended else None
        def kill(self): state.ended = True

        def wait(self, timeout=None):
            state.ended = state.ended or (escape and "Escape" in state.asked) or (x and "X" in state.asked)
            if not state.ended:
                raise subprocess.TimeoutExpired("view", timeout)
            return 0
    desk = types.SimpleNamespace(width=1920, height=1080, top=0, click=lambda *a: 0.0, key=state.asked.append, close_at=lambda *a: state.asked.append("X"))
    view = view_window.ViewWindow(desk, pathlib.Path("v"), pathlib.Path("d"), "c", pathlib.Path("l"))
    view.proc = Process()
    assert view.close(0.1) == code and view.closed_by_x is said
    assert state.asked == (["Escape"] if escape else ["Escape", "X"])
