"""What macOS asks in a window of its own, read and answered by script: may Revere look for devices on the local network?

Its words and its buttons are the only sign of it. Apple names no command that says whether a program is allowed."""
from __future__ import annotations

import dataclasses
import subprocess
import time
from typing import Callable

# The programs whose windows these questions are.
ASKERS = ("UserNotificationCenter", "CoreServicesUIAgent")
YES, NO = ("Allow", "OK"), ("Don’t Allow", "Don't Allow")
SEPARATOR = "\x1f"

_READ = """
on run argv
  set found to ""
  tell application "System Events"
    repeat with asker in argv
      if exists process asker then
        repeat with w in windows of process asker
          set found to found & asker
          repeat with t in static texts of w
            set found to found & (character id 31) & "t" & (value of t as text)
          end repeat
          repeat with b in buttons of w
            set found to found & (character id 31) & "b" & (name of b as text)
          end repeat
          set found to found & linefeed
        end repeat
      end if
    end repeat
  end tell
  return found
end run
"""
_CLICK = """
on run argv
  tell application "System Events" to click button (item 2 of argv) of window 1 of process (item 1 of argv)
end run
"""


@dataclasses.dataclass(frozen=True)
class Question:
    asker: str
    words: str
    buttons: tuple[str, ...]


def _script(text: str, *args: str) -> str:
    done = subprocess.run(["osascript", "-", *args], input=text, capture_output=True, text=True, timeout=60)
    if done.returncode != 0:
        raise RuntimeError(f"macOS's own windows can't be read or clicked: {done.stderr.strip()[:300]}")
    return done.stdout


def parse(text: str) -> list[Question]:
    out = []
    for line in text.replace("\r", " ").split("\n"):
        asker, *parts = line.strip().split(SEPARATOR)
        if asker:
            out.append(Question(asker, " ".join(p[1:] for p in parts if p[:1] == "t" and p[1:].strip()), tuple(p[1:] for p in parts if p[:1] == "b")))
    return out


def open_now() -> list[Question]:
    return parse(_script(_READ, *ASKERS))


def answer(question: Question, yes: bool = True) -> None:
    button = next((b for b in question.buttons if b in (YES if yes else NO)), None)
    if button is None:
        raise RuntimeError(f"no button for {'yes' if yes else 'no'} among {', '.join(question.buttons) or 'none'}: {question.words}")
    _script(_CLICK, question.asker, button)


def answer_all(wait: float, seen: Callable[[], None], yes: Callable[[Question], bool] = lambda question: True) -> list[str]:
    """Answer every question that is there or appears within `wait` seconds, and the ones that follow it. Returns their words."""
    words: list[str] = []
    until = time.monotonic() + wait
    while True:
        found = open_now()
        for question in found[:1]:      # one at a time: a click can bring the next to the front
            words.append(question.words)
            seen()
            answer(question, yes(question))
            until = max(until, time.monotonic() + 5.0)
            if len(words) > 20:
                raise RuntimeError("macOS asks again and again")
        if not found and time.monotonic() >= until:
            return words
        time.sleep(1.0)
