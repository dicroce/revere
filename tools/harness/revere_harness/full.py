"""A full check: every functional suite and a load pass, one after the other, saved as a release run.

Each part is an ordinary run of one suite in a folder of its own (inside its own sandbox, started the usual way).
This module starts them in turn, shows their events as its own so the page can follow the whole check, and writes
what the release page compares: results.json (every part's steps) and release.json (a label for the recorder build,
and for each part its result, its reconnect times and the recorder's CPU and memory).
"""
from __future__ import annotations

import hashlib
import json
import os
import pathlib
import platform
import subprocess
import sys
import threading
import time

from rich.console import Console

from revere_harness import catalog
from revere_harness.report import write_reports
from revere_harness.reporter import Reporter
from revere_harness.steps import StepResult

# Not forwarded: the full check has its own start and end.
_OWN_EVENTS = {"run_started", "run_finished"}


def _read_json(path: pathlib.Path) -> dict | None:
    try:
        data = json.loads(path.read_text())
        return data if isinstance(data, dict) else None
    except (OSError, ValueError):
        return None


class _Forwarder(threading.Thread):
    """Copies a part's events into the full check's feed while the part runs, steps named after their part."""

    def __init__(self, source: pathlib.Path, reporter: Reporter, part: dict) -> None:
        super().__init__(daemon=True)
        self.source, self.reporter, self.part = source, reporter, part
        self.metrics: dict[str, float] = {}
        self._halt = threading.Event()
        self._offset = 0

    def _pump(self) -> None:
        try:
            with open(self.source, "rb") as f:
                f.seek(self._offset)
                data = f.read()
        except OSError:
            return
        end = data.rfind(b"\n") + 1  # only whole lines
        self._offset += end
        for line in data[:end].splitlines():
            try:
                record = json.loads(line)
            except ValueError:
                continue
            kind = record.get("type")
            if kind in _OWN_EVENTS:
                continue
            if kind == "metric" and isinstance(record.get("value"), (int, float)):
                self.metrics[str(record.get("name"))] = record["value"]
            if kind in ("step_started", "step_finished") and "name" in record:
                record["name"] = f"{self.part['title']}: {record['name']}"
            record["part"] = self.part["name"]
            self.reporter.forward(record)

    def run(self) -> None:
        while not self._halt.is_set():
            self._pump()
            self._halt.wait(0.5)

    def finish(self) -> None:
        self._halt.set()
        self.join(timeout=5)
        self._pump()


def _label(out_dir: pathlib.Path, revere_dir: pathlib.Path) -> tuple[str, dict]:
    """A name for the recorder build: its version and build, or a fingerprint of its binary."""
    for found in sorted(out_dir.glob("*/version.json")):
        info = _read_json(found)
        if info and info.get("version"):
            bits = [str(info["version"])]
            if info.get("build_number") is not None:
                bits.append(f"build {info['build_number']}")
            if info.get("git_revision"):
                bits.append(str(info["git_revision"]))
            return " ".join(bits[:2]) + (f" ({bits[2]})" if len(bits) > 2 else ""), info
    try:
        digest = hashlib.sha256((revere_dir / "revere").read_bytes()).hexdigest()[:10]
        return f"binary {digest}", {"binary_sha256": digest}
    except OSError:
        return "unknown build", {}


def _recorder_numbers(results: dict | None) -> dict:
    stats = ((results or {}).get("resources") or {}).get("recorder") or {}
    keep = {"cpu_max": "cpu_percent_max", "rss_max_mb": "rss_mb_max", "rss_last_mb": "rss_mb_last", "threads_max": "threads_max",
            "fds_max": "fds_max"}
    return {k: stats[v] for k, v in keep.items() if v in stats}


def history_dir() -> pathlib.Path:
    """Where finished full checks are kept, outside any worktree so they survive harness restarts."""
    override = os.environ.get("REVERE_HARNESS_HISTORY")
    return pathlib.Path(override) if override else pathlib.Path.home() / ".local" / "share" / "revere-harness"


def append_line(path: pathlib.Path, line: str) -> None:
    """Append one line to a history file so that it can't be glued onto a torn one.

    A write that was cut short (a crash, a full disk) leaves a last line without its newline; the next record would
    join it and both would be lost. So a newline goes first when the file doesn't end with one, in the same single
    write (O_APPEND), which also keeps two processes' lines apart.
    """
    data = line.rstrip("\n").encode() + b"\n"
    fd = os.open(path, os.O_RDWR | os.O_APPEND | os.O_CREAT, 0o644)
    try:
        size = os.fstat(fd).st_size
        if size and os.pread(fd, 1, size - 1) != b"\n":
            data = b"\n" + data
        os.write(fd, data)
    finally:
        os.close(fd)


def host_info() -> dict:
    """The machine a check ran on. Two runs compare only when cores and memory match (the host class)."""
    try:
        mem_gb = round(os.sysconf("SC_PAGE_SIZE") * os.sysconf("SC_PHYS_PAGES") / 2**30)
    except (ValueError, OSError):
        mem_gb = 0
    return {"name": platform.node(), "cores": os.cpu_count() or 0, "memory_gb": mem_gb, "kernel": platform.release(),
            "class": f"{os.cpu_count() or 0} cores, {mem_gb} GB"}


def run_full(revere_dir: pathlib.Path, out_dir: pathlib.Path, params: dict, keep: bool, console: Console | None = None) -> int:
    console = console or Console()
    out_dir.mkdir(parents=True, exist_ok=True)
    wanted = params["parts"].split(",")
    parts = [p for p in catalog.FULL_PARTS if p["name"] in wanted]
    reporter = Reporter(console=console, events_path=out_dir / "events.jsonl")
    started_at = time.time()
    reporter.run_started("full", out_dir)
    results: list[StepResult] = []
    summaries: list[dict] = []
    resources: dict[str, dict] = {}
    interrupted = False

    try:
        for index, part in enumerate(parts, 1):
            summary = {"name": part["name"], "steps": [], "title": part["title"], "suite": part["suite"], "status": "skipped",
                       "passed": 0, "failed": 0, "skipped": 0, "seconds": 0.0, "metrics": {}, "recorder": {}}
            summaries.append(summary)
            if interrupted:
                results.append(StepResult("full", f"{part['title']}: not run", "skipped", 0.0, "the check was stopped"))
                continue
            folder = out_dir / f"{index:02d}-{part['name']}"
            reporter.part_started(part["name"], part["title"], index, len(parts))
            command = [sys.executable, "-m", "revere_harness", part["suite"], "--revere-dir", str(revere_dir), "--out", str(folder)]
            if keep:
                command.append("--keep")
            for name, value in part["params"].items():
                command += ["--param", f"{name}={value}"]
            folder.mkdir(parents=True, exist_ok=True)
            began = time.monotonic()
            forwarder = _Forwarder(folder / "events.jsonl", reporter, part)
            forwarder.start()
            proc = subprocess.Popen(command)
            code = None
            while code is None:
                try:
                    code = proc.wait()
                except KeyboardInterrupt:
                    # The signal went to the whole process group, so the part is already stopping; wait for its teardown.
                    interrupted = True
            forwarder.finish()
            seconds = time.monotonic() - began
            data = _read_json(folder / "results.json")
            summary.update(folder=folder.name, seconds=round(seconds, 1), metrics=forwarder.metrics,
                           recorder=_recorder_numbers(data), exit_code=code)
            if data:
                for step in data.get("steps", []):
                    summary["steps"].append({"name": step["name"], "status": step["status"], "seconds": float(step.get("seconds", 0))})
                    results.append(StepResult("full", f"{part['title']}: {step['name']}", step["status"],
                                              float(step.get("seconds", 0)), step.get("detail", "")))
                counts = data.get("summary", {})
                summary.update(passed=counts.get("passed", 0), failed=counts.get("failed", 0), skipped=counts.get("skipped", 0))
                for label, stats in (data.get("resources") or {}).items():
                    resources[f"{part['title']}: {label}"] = stats
                suite_error = (data.get("meta") or {}).get("suite_error")
            else:
                suite_error = f"no results (exit code {code})"
            if suite_error or (not data):
                summary["failed"] += 1
                results.append(StepResult("full", f"{part['title']}: finished", "failed", 0.0, str(suite_error or "no results")))
            summary["status"] = "interrupted" if code == 130 else ("passed" if summary["failed"] == 0 else "failed")
            reporter.part_finished(part["name"], summary["passed"], summary["failed"], summary["skipped"], seconds)
    finally:
        label, version = _label(out_dir, revere_dir)
        meta = {"suite": "full", "started": time.strftime("%Y-%m-%dT%H:%M:%S", time.localtime(started_at)),
                "revere_dir": str(revere_dir), "parts": ",".join(wanted), "build": label, "keep": keep, "params": params}
        if interrupted:
            meta["suite_error"] = "interrupted"
        report_path = write_reports(out_dir, "full", results, meta, resources)
        failed = sum(1 for r in results if r.status == "failed")
        complete = not interrupted and {p["name"] for p in catalog.FULL_PARTS if p["default"]} <= set(wanted)
        record = {
            "id": out_dir.name, "folder": str(out_dir), "label": label, "version": version, "started": started_at,
            "finished": time.time(), "complete": complete, "interrupted": interrupted, "host": host_info(),
            "pre_release": bool(params.get("pre_release")), "release_name": params.get("release_name", ""),
            "params": params, "parts": summaries,
            "passed": sum(1 for r in results if r.status == "passed"), "failed": failed,
            "skipped": sum(1 for r in results if r.status == "skipped"),
        }
        (out_dir / "release.json").write_text(json.dumps(record, indent=2))
        if not interrupted:
            try:
                # Append-only, one line per finished check, with everything a comparison needs: the run folder may go.
                history_dir().mkdir(parents=True, exist_ok=True)
                append_line(history_dir() / "runs.jsonl", json.dumps(record))
            except OSError as exc:
                reporter.note(f"could not save to the release history: {exc}")
        reporter.run_finished(results, report_path, counts=(record["passed"], failed, record["skipped"]))
        reporter.close()
    if interrupted:
        return 130
    return 0 if failed == 0 else 1
