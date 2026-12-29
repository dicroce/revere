"""What Windows' firewall asks in a window over everything, read and answered by script: may Revere be reached over the network?

Only that one question gets an answer. Its window and its button have to belong to a program of Windows itself, and its words
have to name Revere. Anything else that asks stays unanswered and is an error.
"""
from __future__ import annotations

import base64
import dataclasses
import json
import os
import pathlib
import re
import subprocess
import time
from typing import Callable

import psutil

from revere_harness.desk import Desk

YES = "Allow"
# A window with one of these asks something.
ASKING = (YES, "Allow access", "Yes", "Run anyway")
ABOUT_REVERE = re.compile(r"\bfirewall has blocked some features of revere(\.exe)? on\b", re.IGNORECASE)
# Where Windows' own programs are. Its security app is a package beside other apps, in a folder that only Windows writes to.
SECURITY_APP = "Microsoft.SecHealthUI_"
TRIES = 6

_BEGIN = """
$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'
[Console]::OutputEncoding = New-Object System.Text.UTF8Encoding $false
Add-Type -AssemblyName UIAutomationClient, UIAutomationTypes
$isButton = New-Object System.Windows.Automation.PropertyCondition([System.Windows.Automation.AutomationElement]::ControlTypeProperty, [System.Windows.Automation.ControlType]::Button)
$isText = New-Object System.Windows.Automation.PropertyCondition([System.Windows.Automation.AutomationElement]::ControlTypeProperty, [System.Windows.Automation.ControlType]::Text)
"""
_READ = _BEGIN + """
$found = foreach ($window in [System.Windows.Automation.AutomationElement]::RootElement.FindAll('Children', [System.Windows.Automation.Condition]::TrueCondition)) {
  try {
    $asking = $null
    $names = @()
    foreach ($button in $window.FindAll('Descendants', $isButton)) {
      $names += [string]$button.Current.Name
      if (-not $asking -and -not $button.Current.IsOffscreen -and @(ASKING) -contains $button.Current.Name) { $asking = $button }
    }
    if ($asking) {
      $texts = @()
      foreach ($text in $window.FindAll('Descendants', $isText)) { $texts += [string]$text.Current.Name }
      $place = $asking.Current.BoundingRectangle
      [pscustomobject]@{
        window = $window.Current.NativeWindowHandle; title = [string]$window.Current.Name; texts = $texts; buttons = $names
        processes = @($window.Current.ProcessId, $asking.Current.ProcessId); x = [int]($place.X + $place.Width / 2); y = [int]($place.Y + $place.Height / 2)
      }
    }
  } catch {
    # A window that has just closed.
    if ($_.Exception.GetBaseException().GetType().Name -ne 'ElementNotAvailableException') { throw }
  }
}
ConvertTo-Json -Compress -Depth 4 -InputObject @($found | Where-Object { $_ })
""".replace("ASKING", ", ".join(f"'{name}'" for name in ASKING))
_PRESS = _BEGIN + """
$window = [System.Windows.Automation.AutomationElement]::FromHandle([IntPtr]WINDOW)
foreach ($button in $window.FindAll('Descendants', $isButton)) {
  if ($button.Current.Name -eq 'YES') { $button.GetCurrentPattern([System.Windows.Automation.InvokePattern]::Pattern).Invoke(); exit 0 }
}
""".replace("YES", YES)


@dataclasses.dataclass(frozen=True)
class Question:
    window: int
    words: str
    buttons: tuple[str, ...]
    processes: tuple[int, ...]      # whose window and whose button it is
    x: int                          # the button's middle
    y: int


def _script(text: str) -> str:
    # Windows' own PowerShell: the one named pwsh doesn't have these libraries, and leaves the way to its own modules behind.
    environment = {name: value for name, value in os.environ.items() if name.upper() != "PSMODULEPATH"}
    try:
        done = subprocess.run(["powershell.exe", "-NoProfile", "-NonInteractive", "-OutputFormat", "Text", "-EncodedCommand", base64.b64encode(text.encode("utf-16-le")).decode()],
                              stdin=subprocess.DEVNULL, capture_output=True, encoding="utf-8", errors="replace", timeout=90, env=environment)
    except subprocess.TimeoutExpired:
        raise RuntimeError("the windows on the screen weren't read or clicked within 90 s") from None
    if done.returncode != 0:
        raise RuntimeError(f"the windows on the screen can't be read or clicked: {done.stderr.strip()[:300]}")
    return done.stdout


def parse(text: str) -> list[Question]:
    return [Question(q["window"], " ".join(t.strip() for t in (q["title"], *q["texts"]) if t.strip()), tuple(q["buttons"]), tuple(q["processes"]), q["x"], q["y"])
            for q in json.loads(text or "[]")]


def open_now() -> list[Question]:
    return parse(_script(_READ))


def is_windows_own(program: str) -> bool:
    path = pathlib.PureWindowsPath(program)
    if ".." in path.parts:
        return False
    if path.is_relative_to(os.environ.get("SystemRoot", r"C:\Windows")):
        return True
    apps = pathlib.PureWindowsPath(os.environ.get("ProgramFiles", r"C:\Program Files")) / "WindowsApps"
    return path.is_relative_to(apps) and path.relative_to(apps).parts[0].startswith(SECURITY_APP)


def refuse_others(question: Question) -> None:
    """Raises unless it's the firewall's question about Revere."""
    programs = []
    for number in question.processes:
        try:
            programs.append(psutil.Process(number).exe())
        except psutil.Error as error:
            programs.append(f"unknown ({error})")
    if YES in question.buttons and ABOUT_REVERE.search(question.words) and programs and all(map(is_windows_own, programs)):
        return
    raise RuntimeError(f"something else asks, and gets no answer: {question.words[:300]!r}, buttons {', '.join(filter(None, question.buttons))}, from {', '.join(dict.fromkeys(programs))}")


def answer_all(desk: Desk, wait: float, seen: Callable[[], None]) -> list[str]:
    """Allow Revere what the firewall asks within `wait` seconds. Returns the question's words, once for each window. `seen` is
    called while it's on the screen."""
    words: list[str] = []
    until, last, tries, problem = time.monotonic() + wait, None, 0, ""
    while True:
        found = open_now()
        for question in found[:1]:
            if question.window != last:
                last, tries = question.window, 0
                words.append(question.words)
                seen()
            refuse_others(question)
            if tries >= TRIES:
                raise RuntimeError(f"it still asks after {tries} times \"{YES}\": {question.words[:300]!r} {problem}".rstrip())
            if tries % 2 == 0:
                try:
                    _script(_PRESS.replace("WINDOW", str(int(question.window))))
                except RuntimeError as error:
                    problem = f"({error})"
            else:
                desk.click(question.x, question.y)     # a window that takes only the mouse
            tries += 1
            until = max(until, time.monotonic() + 5.0)
        if not found and time.monotonic() >= until:
            return words
        time.sleep(1.0)
