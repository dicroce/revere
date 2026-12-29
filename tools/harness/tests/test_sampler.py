"""What is measured of a process, where the system counts something else."""
from __future__ import annotations

import os
import time

import pytest

from revere_harness import sampler


class _OnWindows:
    """psutil there has no num_fds."""

    def __init__(self, pid: int) -> None:
        self.pid = pid

    def cpu_percent(self, interval: float | None = None) -> float:
        return 3.0

    def memory_info(self):
        return type("Memory", (), {"rss": 5 << 20, "vms": 9 << 20})()

    def num_threads(self) -> int:
        return 7

    def num_handles(self) -> int:
        return 41


@pytest.mark.parametrize("process, handles", [(_OnWindows, 41), (sampler.psutil.Process, None)])
def test_a_process_is_measured_on_every_system(tmp_path, monkeypatch, process, handles):
    monkeypatch.setattr(sampler.psutil, "Process", process)
    s = sampler.Sampler(tmp_path / "samples.csv", interval=0.05)
    s.watch("view", os.getpid())
    s.start()
    deadline = time.monotonic() + 5.0
    while len(s.rows("view")) < 2 and time.monotonic() < deadline:
        time.sleep(0.02)
    s.stop()
    rows = s.rows("view")
    assert len(rows) >= 2
    assert rows[0]["fds"] == handles if handles else rows[0]["fds"] > 0
