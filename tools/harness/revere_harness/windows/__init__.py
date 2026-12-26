"""What the release test needs in Windows: the real installer, a second account, a second session, a second drive.

What it can't do on GitHub's machines: a restart, Windows' permission question, a real camera, a real graphics card.
computer.py says so in every report.
"""
from revere_harness.release import NotHere, guard

__all__ = ["NotHere", "guard"]
