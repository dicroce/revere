"""Simulated cameras without GStreamer: pattern.py makes the pictures, ffmpeg encodes them, MediaMTX serves them over RTSP,
and the harness's own ONVIF answers let Revere find them. Nothing here is special to Windows; Linux has fakecam/rtsp.py."""
from __future__ import annotations

import contextlib
import dataclasses
import pathlib
import socket
import subprocess
import threading
import time

from revere_harness import pattern
from revere_harness.fakecam.onvif import OnvifConfig, OnvifResponder, search
from revere_harness.release.onvif_process import RootResponder

RTSP_PORT = 18554               # Revere has 8554 for itself
ONVIF_PORTS = 18080             # and one more for each camera
SUB_KEYFRAME_S = 2.0            # Revere doesn't use a smaller stream with more than 4 s between full pictures


@dataclasses.dataclass(frozen=True)
class CodeSpec:
    name: str
    index: int
    video: str = "h264"
    sub_video: str = ""         # "": no smaller stream
    onvif: bool = True          # False: Revere can't find it and gets its address
    fps: int = 15
    keyframe_s: float = 4.0
    tone: int = 0               # what its main stream sounds like, in Hz; 0: it has no sound
    username: str = "admin"
    password: str = "harness-pw"

    @property
    def streams(self) -> list[dict]:
        """As an ONVIF profile has them."""
        found = [("main", self.video, 1280, 720, 4000)] + ([("sub", self.sub_video, 640, 360, 1000)] if self.sub_video else [])
        return [{"token": token, "path": f"/{self.name}/{token}", "encoding": codec.upper(), "width": w, "height": h, "fps": self.fps, "bitrate_kbps": kbps}
                for token, codec, w, h, kbps in found]


def relay_config(username: str, password: str, port: int = RTSP_PORT) -> str:
    """MediaMTX's settings: RTSP over TCP and nothing else. This computer may publish; reading takes the camera's password."""
    return f"""\
logLevel: info
logDestinations: [stdout]
api: no
metrics: no
pprof: no
playback: no
rtsp: yes
rtspTransports: [tcp]
rtspEncryption: "no"
rtspAddress: :{port}
rtmp: no
hls: no
webrtc: no
srt: no
authMethod: internal
authInternalUsers:
  - user: any
    ips: ["127.0.0.1"]
    permissions:
      - action: publish
  - user: {username}
    pass: {password}
    permissions:
      - action: read
paths:
  all_others:
"""


class Relay:
    """MediaMTX, for all cameras."""

    def __init__(self, program: pathlib.Path, work_dir: pathlib.Path, username: str, password: str, port: int = RTSP_PORT) -> None:
        self.program, self.work_dir, self.port = program, work_dir, port
        self.config = relay_config(username, password, port)
        self.proc: subprocess.Popen | None = None

    def start(self, timeout: float = 20.0) -> None:
        self.work_dir.mkdir(parents=True, exist_ok=True)
        config = self.work_dir / "mediamtx.yml"
        config.write_text(self.config, encoding="utf-8")
        with open(self.work_dir / "mediamtx.log", "wb") as log:
            self.proc = subprocess.Popen([str(self.program), str(config)], stdout=log, stderr=log)
        deadline = time.monotonic() + timeout
        while True:
            with socket.socket() as s:
                s.settimeout(1.0)
                if s.connect_ex(("127.0.0.1", self.port)) == 0:
                    return
            if self.proc.poll() is not None or time.monotonic() > deadline:
                raise RuntimeError(f"MediaMTX doesn't answer; see {self.work_dir / 'mediamtx.log'}")
            time.sleep(0.2)

    def stop(self) -> None:
        if self.proc is not None and self.proc.poll() is None:
            self.proc.terminate()
            self.proc.wait(timeout=10.0)


def encoder(codec: str, fps: int, keyframe_s: float, kbps: int) -> list[str]:
    """ffmpeg's encoder: a full picture exactly every keyframe_s seconds, and none of its own in between."""
    gop = str(max(1, round(fps * keyframe_s)))
    rate = ["-b:v", f"{kbps}k", "-maxrate", f"{kbps}k", "-bufsize", f"{2 * kbps}k"]
    if codec == "h264":
        return ["-c:v", "libx264", "-preset", "ultrafast", "-tune", "zerolatency", "-g", gop, "-keyint_min", gop, "-sc_threshold", "0", *rate]
    if codec == "h265":
        return ["-c:v", "libx265", "-preset", "ultrafast", "-tune", "zerolatency",
                "-x265-params", f"keyint={gop}:min-keyint={gop}:scenecut=0:open-gop=0:bframes=0:repeat-headers=1:log-level=error", *rate]
    raise ValueError(f"no encoder for {codec!r}")


def ffmpeg_command(ffmpeg: str, stream: dict, keyframe_s: float, to: str, tone: int = 0) -> list[str]:
    # The tone comes at the speed it's heard at, beside the pictures.
    tone_in = ["-re", "-f", "lavfi", "-i", f"sine=frequency={tone}:sample_rate=16000"] if tone else []
    tone_out = ["-map", "0:v", "-map", "1:a", "-c:a", "aac", "-b:a", "48k"] if tone else ["-an"]
    size = f"{stream['width']}x{stream['height']}"
    out = ["-f", "rtsp", "-rtsp_transport", "tcp", to] if to.startswith("rtsp://") else ["-y", to]
    return [ffmpeg, "-hide_banner", "-loglevel", "warning", "-nostats",
            # Each picture gets the time it arrives: a pause in the pictures is then a pause in the video.
            "-use_wallclock_as_timestamps", "1", "-f", "rawvideo", "-pix_fmt", "yuv420p", "-video_size", size, "-framerate", str(stream["fps"]), "-i", "pipe:0",
            *tone_in, *tone_out, "-fps_mode", "passthrough", "-pix_fmt", "yuv420p", *encoder(stream["encoding"].lower(), stream["fps"], keyframe_s, stream["bitrate_kbps"]), *out]


class _Stream:
    def __init__(self, spec: CodeSpec, stream: dict, ffmpeg: str, relay: Relay, log_path: pathlib.Path) -> None:
        self.source = pattern.Source(spec.index, stream["token"], stream["width"], stream["height"])
        self.command = ffmpeg_command(ffmpeg, stream, spec.keyframe_s if stream["token"] == "main" else SUB_KEYFRAME_S, f"rtsp://127.0.0.1:{relay.port}{stream['path']}",
                                      spec.tone if stream["token"] == "main" else 0)
        self.fps, self.log_path = stream["fps"], log_path
        self.proc: subprocess.Popen | None = None
        self.feeder = threading.Thread(target=self._feed, daemon=True)
        self.stopped, self.stalled = threading.Event(), threading.Event()

    def start(self) -> None:
        with open(self.log_path, "wb") as log:
            self.proc = subprocess.Popen(self.command, stdin=subprocess.PIPE, stdout=log, stderr=log, bufsize=0)
        self.feeder.start()

    def _feed(self) -> None:
        due = time.monotonic()
        while not self.stopped.is_set():
            if not self.stalled.is_set():
                rest = memoryview(self.source.next())
                try:
                    while rest:
                        rest = rest[self.proc.stdin.write(rest):]
                except (OSError, ValueError):
                    return      # ffmpeg ended: the camera says so in problem(). Or stop() has closed its input.
            due = max(due + 1 / self.fps, time.monotonic())
            time.sleep(max(0.0, due - time.monotonic()))

    def stop(self) -> None:
        self.stopped.set()
        if self.proc is None:
            return
        self.feeder.join(timeout=2.0)
        # ffmpeg waits for the next picture, also when it's told to stop. Without its input it knows that none comes.
        with contextlib.suppress(OSError):
            self.proc.stdin.close()
        self.proc.terminate()
        try:
            self.proc.wait(timeout=10.0)
        except subprocess.TimeoutExpired:
            self.proc.kill()
            self.proc.wait(timeout=5.0)


class CodeCamera:
    """One camera with the code in its picture: main stream, smaller stream, ONVIF. The same controls as camera.FakeCamera."""

    def __init__(self, spec: CodeSpec, relay: Relay, ffmpeg: str, work_dir: pathlib.Path, by_root: bool = False) -> None:
        """by_root: see onvif_process.py."""
        self.spec = spec
        work_dir.mkdir(parents=True, exist_ok=True)
        self._streams = [_Stream(spec, s, ffmpeg, relay, work_dir / f"{spec.name}-{s['token']}.log") for s in spec.streams]
        self.address = f"rtsp://127.0.0.1:{relay.port}{spec.streams[0]['path']}"
        self._onvif = None
        if not spec.onvif:
            return
        self._log = open(work_dir / f"{spec.name}-onvif.log", "a", encoding="utf-8", buffering=1)
        self._onvif = (RootResponder if by_root else OnvifResponder)(
            OnvifConfig(name=spec.name, serial=f"CODE{spec.index:04d}", manufacturer="Harness", model="CodeCam", username=spec.username, password=spec.password,
                        onvif_port=ONVIF_PORTS + spec.index, rtsp_port=relay.port, profiles=spec.streams),
            log=lambda message: self._log.write(message + "\n"))

    def start(self, settle: float = 3.0) -> None:
        for stream in self._streams:
            stream.start()
        if self._onvif:
            self._onvif.start()
        time.sleep(settle)
        problem = self.problem()
        if problem:
            raise RuntimeError(problem)

    def hears_a_search(self, wait: float = 2.0) -> bool:
        """Whether a search from this same computer reaches the camera, as Revere's has to."""
        before = len(self._onvif.requests_seen)
        failed = self._onvif.search() if isinstance(self._onvif, RootResponder) else search()
        until = time.monotonic() + wait
        while len(self._onvif.requests_seen) == before and time.monotonic() < until:
            time.sleep(0.1)
        if failed:
            self._log.write(f"the test's own search failed: {'; '.join(failed)}\n")
        return len(self._onvif.requests_seen) > before

    def problem(self) -> str:
        """What is wrong with the camera itself, or "": without this a broken camera would look like a broken Revere."""
        ended = [s.log_path.name for s in self._streams if s.proc is None or s.proc.poll() is not None]
        return f"{self.spec.name}'s encoder ended; see {', '.join(ended)}" if ended else ""

    def fault(self, name: str) -> None:
        for stream in self._streams:
            stream.source.set_fault(name)

    def stall(self, on: bool) -> None:
        for stream in self._streams:
            stream.stalled.set() if on else stream.stalled.clear()

    def stop(self) -> None:
        try:
            if self._onvif:
                self._onvif.stop()
        finally:
            for stream in self._streams:
                stream.stop()
            if self._onvif:
                self._log.close()
