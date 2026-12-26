"""The release test on Windows, Mac and Linux: the real package, the real Revere and Vision, simulated cameras, the real mouse.

suite.py has the steps, computer.py what differs from one system to the next. Windows' own parts are in windows/.
It installs, updates and removes Revere, so it runs only on a throwaway GitHub Actions machine (guard).
"""
from __future__ import annotations

import os


class NotHere(RuntimeError):
    pass


def guard() -> None:
    if os.environ.get("GITHUB_ACTIONS") != "true" or os.environ.get("RUNNER_ENVIRONMENT") != "github-hosted":
        raise NotHere("this installs, updates and removes Revere on the computer it runs on: it runs only on a GitHub-hosted machine")
