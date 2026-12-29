"""Windows' own programs, run so that a password among their arguments never reaches the log, which is public on GitHub."""
from __future__ import annotations

import subprocess


def run(*command: str, may_fail: bool = False, secret: str | None = None, timeout: float = 60.0) -> str:
    """What the program printed. An error names its first two words only, and never shows `secret`."""
    name = " ".join(command[:2])
    try:
        done = subprocess.run(command, capture_output=True, text=True, errors="replace", timeout=timeout)
    except subprocess.TimeoutExpired:
        # Its own message holds the whole command, so it isn't passed on either.
        raise RuntimeError(f"{name} hasn't ended after {timeout:.0f} s") from None
    if done.returncode != 0 and not may_fail:
        said = (done.stderr or done.stdout).strip()[-300:]
        raise RuntimeError(f"{name} ended with {done.returncode}: {said.replace(secret, '***') if secret else said}")
    return done.stdout
