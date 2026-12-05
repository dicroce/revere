"""Local web page to start suites, watch them run, and look at past runs.

The page can start processes on this machine, so the server listens on
loopback only, needs a secret token on every request, and checks the Host
header. It starts at most one run at a time and only ever signals the run it
started, through its process handle.
"""
from __future__ import annotations

import datetime
import hmac
import json
import os
import pathlib
import re
import secrets
import signal
import subprocess
import sys
import threading
import time
from http.cookies import SimpleCookie
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import parse_qs, urlsplit

from revere_harness import catalog, releases
from revere_harness.redact import redact

RUN_ID = re.compile(r"^[0-9]{8}-[0-9]{6}-[a-z_]+$")
MAX_BODY = 64 * 1024
# Served as text, so masked on the way out: these can hold what a child process printed.
TEXT_SUFFIXES = {".log", ".txt", ".md", ".json", ".jsonl", ".xml", ".csv"}
CONTENT_TYPES = {
    ".jpg": "image/jpeg",
    ".png": "image/png",
    ".json": "application/json",
    ".jsonl": "text/plain; charset=utf-8",
    ".md": "text/plain; charset=utf-8",
    ".log": "text/plain; charset=utf-8",
    ".csv": "text/plain; charset=utf-8",
    ".xml": "text/plain; charset=utf-8",
}


class _State:
    """What the server knows about the one run it may have started."""

    def __init__(self, harness_dir: pathlib.Path, runs_dir: pathlib.Path, port: int,
                 revere_dir: pathlib.Path | None = None):
        self.revere_dir = revere_dir
        self.harness_dir = harness_dir
        self.runs_dir = runs_dir
        self.hosts = {f"127.0.0.1:{port}", f"localhost:{port}"}
        self.origins = {f"http://{host}" for host in self.hosts}
        self.token = secrets.token_urlsafe(24)
        self.lock = threading.Lock()
        self.proc: subprocess.Popen | None = None
        self.run: dict | None = None
        # A run this page did not start itself but found still going (the page was restarted meanwhile).
        self.adopted_pid: int | None = None
        self.adopted_ticks: int | None = None
        # Whether the run has been told to stop: a second Stop must not interrupt its teardown again.
        self.stop_signalled = False
        self._adopt()

    @staticmethod
    def _stat_fields(pid: int) -> list[str] | None:
        """The fields of /proc/<pid>/stat from the state on (after the command name), or None if it is gone."""
        try:
            with open(f"/proc/{pid}/stat") as f:
                return f.read().rsplit(")", 1)[1].split()
        except (OSError, IndexError):
            return None

    @staticmethod
    def _start_ticks(pid: int) -> int | None:
        """When the process started, in clock ticks since boot: it tells a reused process id from the original."""
        fields = _State._stat_fields(pid)
        try:
            return int(fields[19]) if fields else None
        except (ValueError, IndexError):
            return None

    @staticmethod
    def _is_harness_run(pid: int, folder_name: str, start_ticks: int | None) -> bool:
        """Whether pid is still the harness run of this folder: alive, not a zombie, started when the run did,
        and writing to this folder (a reused id, or another harness process, is not it)."""
        fields = _State._stat_fields(pid)
        if not fields or fields[0] == "Z" or start_ticks is None or _State._start_ticks(pid) != start_ticks:
            return False
        try:
            with open(f"/proc/{pid}/cmdline", "rb") as f:
                args = f.read().split(b"\0")
        except OSError:
            return False
        if b"revere_harness" not in args:
            return False
        for i, arg in enumerate(args[:-1]):
            if arg == b"--out":
                return os.path.basename(args[i + 1].decode(errors="replace").rstrip("/")) == folder_name
        return False

    def _adopt(self) -> None:
        """Find a run that is still going from its folder (run.json holds its process id)."""
        if not self.runs_dir.is_dir():
            return
        for folder in sorted(self.runs_dir.iterdir(), reverse=True):
            if not folder.is_dir() or not RUN_ID.match(folder.name) or (folder / "results.json").exists():
                continue
            try:
                info = json.loads((folder / "run.json").read_text())
                pid = int(info["pid"])
                ticks = int(info["start_ticks"])
            except (OSError, ValueError, KeyError, TypeError):
                continue
            if self._is_harness_run(pid, folder.name, ticks):
                self.adopted_pid = pid
                self.adopted_ticks = ticks
                self.run = {"id": folder.name, "suite": folder.name.split("-", 2)[2],
                            "started": float(info.get("started") or time.time()), "adopted": True}
                return

    def running(self) -> bool:
        if self.proc is not None and self.proc.poll() is None:
            return True
        return (self.adopted_pid is not None and self.run is not None
                and self._is_harness_run(self.adopted_pid, self.run["id"], self.adopted_ticks))

    def status(self) -> dict:
        with self.lock:
            return {"running": self.running(), "run": self.run if self.running() else None}

    def start(self, suite: str, params: dict, keep: bool) -> str:
        with self.lock:
            if self.running():
                raise RuntimeError("a run is already in progress")
            run_id = f"{datetime.datetime.now():%Y%m%d-%H%M%S}-{suite}"
            out_dir = self.runs_dir / run_id
            out_dir.mkdir(parents=True, exist_ok=False)
            # What this run was asked to do, saved first so the page can show it while the run is still going.
            (out_dir / "settings.json").write_text(json.dumps({"suite": suite, "keep": keep, "params": params}, indent=2))
            command = [sys.executable, "-m", "revere_harness", suite, "--out", str(out_dir)]
            if self.revere_dir:
                command += ["--revere-dir", str(self.revere_dir)]
            if keep:
                command.append("--keep")
            for name, value in params.items():
                command += ["--param", f"{name}={value}"]
            env = dict(os.environ)
            env["PYTHONPATH"] = str(self.harness_dir) + os.pathsep + env.get("PYTHONPATH", "")
            with open(out_dir / "console.log", "wb") as console:
                # Its own session, so a Ctrl-C in the server's terminal doesn't also hit the run.
                self.proc = subprocess.Popen(command, cwd=self.harness_dir, env=env, stdin=subprocess.DEVNULL,
                                             stdout=console, stderr=subprocess.STDOUT, start_new_session=True)
            self.run = {"id": run_id, "suite": suite, "started": time.time()}
            self.adopted_pid = None
            self.stop_signalled = False
            # So a restarted page can find this run again, and tell it from another process that gets its id.
            (out_dir / "run.json").write_text(json.dumps({"pid": self.proc.pid, "started": self.run["started"],
                                                           "start_ticks": self._start_ticks(self.proc.pid)}))
            return run_id

    def stop(self) -> bool:
        with self.lock:
            if not self.running():
                return False
            # SIGINT lets the harness stop its recorder and cameras and write its report.
            # The run is the leader of its own process group (start_new_session), so the
            # group holds exactly the processes this server started.
            if self.stop_signalled:
                return True  # already stopping; a second interrupt could break the teardown
            pid = self.proc.pid if self.proc is not None and self.proc.poll() is None else self.adopted_pid
            try:
                os.killpg(pid, signal.SIGINT)
            except ProcessLookupError:
                return False  # it ended between the check and the signal
            self.stop_signalled = True
            return True

    def runs(self) -> list[dict]:
        found = []
        if self.runs_dir.is_dir():
            for folder in sorted(self.runs_dir.iterdir(), reverse=True):
                if not folder.is_dir() or not RUN_ID.match(folder.name):
                    continue
                entry = {"id": folder.name, "suite": folder.name.split("-", 2)[2], "finished": False,
                         "passed": 0, "failed": 0, "skipped": 0, "seconds": 0}
                try:
                    summary = json.loads((folder / "results.json").read_text())["summary"]
                    entry.update(finished=True, passed=summary["passed"], failed=summary["failed"],
                                 skipped=summary["skipped"], seconds=summary["seconds"])
                except (OSError, ValueError, KeyError):
                    pass
                try:
                    entry["label"] = json.loads((folder / "release.json").read_text()).get("label")
                except (OSError, ValueError, AttributeError):
                    pass
                found.append(entry)
        return found[:200]


class _Handler(BaseHTTPRequestHandler):
    state: _State  # set on the bound subclass in serve()
    protocol_version = "HTTP/1.1"

    def log_message(self, format, *args):  # noqa: A002 - the base class's signature
        pass

    # ---- gate: every request passes here before any routing ----

    def _gate(self) -> tuple[str, dict] | None:
        url = urlsplit(self.path)
        query = parse_qs(url.query)
        if self.headers.get("Host", "") not in self.state.hosts:
            # A page on another site can make the browser send requests here under its own name.
            self._json(403, {"error": "forbidden host"})
            return None
        given = (query.get("token") or [""])[0]
        self._token_from_query = bool(given)
        if not given:
            cookie = SimpleCookie(self.headers.get("Cookie", ""))
            given = cookie["harness_token"].value if "harness_token" in cookie else ""
        if not given or not hmac.compare_digest(given.encode(), self.state.token.encode()):
            self._json(403, {"error": "missing or wrong token"})
            return None
        return url.path, query

    def do_GET(self) -> None:
        gate = self._gate()
        if gate is None:
            return
        path, query = gate
        state = self.state
        if path == "/":
            page = (state.harness_dir / "revere_harness" / "web_page.html").read_bytes()
            headers = {}
            if self._token_from_query:
                headers["Set-Cookie"] = f"harness_token={state.token}; HttpOnly; SameSite=Strict; Path=/"
            self._send(200, "text/html; charset=utf-8", page, headers)
        elif path == "/api/suites":
            self._json(200, {"suites": catalog.SUITES})
        elif path == "/api/status":
            self._json(200, state.status())
        elif path == "/api/runs":
            self._json(200, {"runs": state.runs()})
        else:
            parts = path.split("/")
            # /api/runs/<id>/events  or  /api/runs/<id>/file/<relative path>
            if len(parts) >= 5 and parts[1:3] == ["api", "runs"] and RUN_ID.match(parts[3]):
                folder = state.runs_dir / parts[3]
                if parts[4] == "events" and len(parts) == 5:
                    self._events(folder, query)
                    return
                if parts[4] == "release" and len(parts) == 5:
                    self._release(parts[3])
                    return
                if parts[4] == "file" and len(parts) > 5:
                    self._file(folder, "/".join(parts[5:]))
                    return
            self._json(404, {"error": "not found"})

    def _release(self, run_id: str) -> None:
        """A finished full check's summary, and how it compares with the last pre-release run on this kind of machine."""
        try:
            record = json.loads((self.state.runs_dir / run_id / "release.json").read_text())
        except (OSError, ValueError):
            self._json(404, {"error": "not a full check"})
            return
        records = releases.history()
        kept = next((r for r in records if r["id"] == run_id), None)
        if kept is not None:
            record["pre_release"], record["release_name"] = kept["pre_release"], kept["release_name"]  # the latest tag
        before = releases.baseline(records, record) if not record.get("interrupted") else None
        self._json(200, {"release": record, "comparison": releases.compare(record, before) if before else None,
                         "kept": kept is not None})

    def do_POST(self) -> None:
        gate = self._gate()
        if gate is None:
            return
        path, _ = gate
        # The cookie goes to every port on this machine, so a page served from another
        # local port could post here. Only this page's own origin may.
        if self.headers.get("Origin", "") not in self.state.origins:
            self.close_connection = True
            self._json(403, {"error": "forbidden origin"})
            return
        try:
            length = int(self.headers.get("Content-Length", ""))
        except ValueError:
            length = -1
        if length < 0:
            self.close_connection = True
            self._json(411, {"error": "a Content-Length is required"})
            return
        if length > MAX_BODY:
            self.close_connection = True
            self._json(413, {"error": "request too large"})
            return
        try:
            body = json.loads(self.rfile.read(length) or b"{}")
            if not isinstance(body, dict):
                raise ValueError("the body must be a JSON object")
        except ValueError as exc:
            self._json(400, {"error": f"bad JSON: {exc}"})
            return

        if path.startswith("/api/runs/") and path.endswith("/tag"):
            run_id = path.split("/")[3]
            if not RUN_ID.match(run_id) or not (self.state.runs_dir / run_id / "release.json").is_file():
                self._json(404, {"error": "not a full check"})
                return
            releases.tag(run_id, bool(body.get("pre_release")), body.get("release_name") or "")
            self._json(200, {"ok": True})
        elif path == "/api/run":
            try:
                suite = str(body.get("suite", ""))
                params = catalog.validate(suite, body.get("params") or {})
            except (ValueError, TypeError) as exc:
                self._json(400, {"error": str(exc)})
                return
            try:
                run_id = self.state.start(suite, params, bool(body.get("keep")))
            except RuntimeError as exc:
                self._json(409, {"error": str(exc)})
                return
            self._json(200, {"id": run_id})
        elif path == "/api/stop":
            if self.state.stop():
                self._json(200, {"stopping": True})
            else:
                self._json(409, {"error": "nothing is running"})
        else:
            self._json(404, {"error": "not found"})

    # ---- replies ----

    def _send(self, status: int, content_type: str, data: bytes, headers: dict | None = None) -> None:
        self.send_response(status)
        self.send_header("Content-Type", content_type)
        self.send_header("Content-Length", str(len(data)))
        self.send_header("Cache-Control", "no-store")
        self.send_header("X-Content-Type-Options", "nosniff")
        for name, value in (headers or {}).items():
            self.send_header(name, value)
        self.end_headers()
        self.wfile.write(data)

    def _json(self, status: int, obj: object) -> None:
        self._send(status, "application/json", json.dumps(obj).encode())

    def _file(self, folder: pathlib.Path, relative: str) -> None:
        try:
            root = folder.resolve()
            target = (root / relative).resolve()
            # After resolving, the file must still be inside this run's folder.
            if root not in target.parents or not target.is_file():
                raise FileNotFoundError(relative)
            data = target.read_bytes()
            if target.suffix.lower() in TEXT_SUFFIXES:
                data = redact(data.decode(errors="replace")).encode()
        except OSError:
            self._json(404, {"error": "not found"})
            return
        self._send(200, CONTENT_TYPES.get(target.suffix.lower(), "application/octet-stream"), data)

    def _events(self, folder: pathlib.Path, query: dict) -> None:
        if not folder.is_dir():
            self._json(404, {"error": "not found"})
            return
        try:
            index = max(0, int((query.get("from") or ["0"])[0]))
        except ValueError:
            index = 0
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream")
        self.send_header("Cache-Control", "no-cache")
        self.send_header("Connection", "close")
        self.end_headers()
        self.close_connection = True
        path = folder / "events.jsonl"
        last_write = time.monotonic()
        # Read only what was appended since the last pass: the first pass skips the lines before `index`,
        # then the file is read on from the byte offset it ended at. A half-written last line waits.
        offset, skip, pending = 0, index, b""
        try:
            while True:
                chunk = b""
                if path.exists():
                    with open(path, "rb") as events:
                        events.seek(offset)
                        chunk = events.read()
                    offset += len(chunk)
                pending += chunk
                *complete, pending = pending.split(b"\n")
                finished = False
                for raw in complete:
                    line = raw.decode(errors="replace")
                    if skip > 0:
                        skip -= 1
                        continue
                    if not line.strip():
                        continue
                    self.wfile.write(f"data: {line}\n\n".encode())
                    finished = finished or '"type": "run_finished"' in line
                    last_write = time.monotonic()
                self.wfile.flush()
                if finished:
                    return
                state = self.state
                if not (state.running() and state.run and state.run["id"] == folder.name):
                    # Not the live run: everything there is has been sent.
                    self.wfile.write(b"event: end\ndata: {}\n\n")
                    self.wfile.flush()
                    return
                if time.monotonic() - last_write > 15:
                    self.wfile.write(b": keep-alive\n\n")
                    self.wfile.flush()
                    last_write = time.monotonic()
                time.sleep(0.3)
        except (BrokenPipeError, ConnectionResetError):
            return


def serve(harness_dir: pathlib.Path, runs_dir: pathlib.Path, port: int = 8090,
          revere_dir: pathlib.Path | None = None, bind: str = "127.0.0.1") -> int:
    """Serve the control page until interrupted; on loopback unless inside a container."""
    if bind != "127.0.0.1" and os.environ.get("REVERE_HARNESS_CONTAINER") != "1":
        # Any other address would put a page that starts test runs on the network. Inside a
        # container it is the only way to be reached, and the container's port is published
        # to its host's loopback; the token, Host and Origin checks apply as before.
        print("error: --bind is only for the harness container", file=sys.stderr)
        return 2
    state = _State(harness_dir, runs_dir, port, revere_dir)
    handler = type("BoundHandler", (_Handler,), {"state": state})
    ThreadingHTTPServer.daemon_threads = True
    try:
        server = ThreadingHTTPServer((bind, port), handler)
    except OSError as exc:
        print(f"error: cannot listen on {bind}:{port}: {exc}", file=sys.stderr)
        return 1
    print(f"http://127.0.0.1:{port}/?token={state.token}", flush=True)
    print("local only: this page can start test runs on this machine", flush=True)
    # A terminate signal should clean up the same way Ctrl-C does.
    signal.signal(signal.SIGTERM, lambda *_: (_ for _ in ()).throw(KeyboardInterrupt()))
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        pass
    finally:
        if state.running():
            # The run is its own process and keeps going; the next page finds it again from its folder.
            print("a run is still in progress and keeps going; the next page will pick it up", flush=True)
        server.server_close()
    return 0
