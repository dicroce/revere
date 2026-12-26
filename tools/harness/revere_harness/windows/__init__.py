"""The release test in Windows: the real installer, the real Revere and Vision, simulated cameras, the real mouse.

It installs, updates and uninstalls Revere, adds a user account and fills drives, so it runs only on a throwaway
GitHub Actions machine (guard). What it can't do there: a restart, Windows' permission question, a real camera, a
real graphics card. suite.py says so in every report.
"""
from __future__ import annotations

import os


class NotHere(RuntimeError):
    pass


def guard() -> None:
    if os.environ.get("GITHUB_ACTIONS") != "true" or os.environ.get("RUNNER_ENVIRONMENT") != "github-hosted":
        raise NotHere("this installs and removes Revere, adds an account and fills drives: it runs only on a GitHub-hosted machine")
