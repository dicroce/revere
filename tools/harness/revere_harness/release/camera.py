"""Simulated cameras without GStreamer: pattern.py makes the pictures, ffmpeg encodes them, MediaMTX serves them over RTSP,
and the harness's own ONVIF answers let Revere find them. Nothing here is special to Windows; Linux has fakecam/rtsp.py."""
from __future__ import annotations

import dataclasses
import pathlib
import socket
import subprocess
import threading
import time
import uuid

from revere_harness import pattern
from revere_harness.fakecam.onvif import OnvifConfig, OnvifResponder, local_ips

RTSP_PORT = 18554               # Revere has 8554 for itself
ONVIF_PORTS = 18080             # and one more for each camera


@dataclasses.dataclass(frozen=True)
class CodeSpec:
    name: str
    index: int
    video: str = "h264"
    sub_video: str = ""         # "": no smaller stream
    onvif: bool = True          # False: Revere can't find it and gets its address
    fps: int = 15
    keyframe_s: float = 4.0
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


def ffmpeg_command(ffmpeg: str, stream: dict, keyframe_s: float, to: str) -> list[str]:
    size = f"{stream['width']}x{stream['height']}"
    out = ["-f", "rtsp", "-rtsp_transport", "tcp", to] if to.startswith("rtsp://") else ["-y", to]
    return [ffmpeg, "-hide_banner", "-loglevel", "warning", "-nostats",
            # Each picture gets the time it arrives: a pause in the pictures is then a pause in the video.
            "-use_wallclock_as_timestamps", "1", "-f", "rawvideo", "-pix_fmt", "yuv420p", "-video_size", size, "-framerate", str(stream["fps"]), "-i", "pipe:0",
            "-an", "-fps_mode", "passthrough", "-pix_fmt", "yuv420p", *encoder(stream["encoding"].lower(), stream["fps"], keyframe_s, stream["bitrate_kbps"]), *out]


class _Stream:
    def __init__(self, spec: CodeSpec, stream: dict, ffmpeg: str, relay: Relay, log_path: pathlib.Path) -> None:
        self.source = pattern.Source(spec.index, stream["token"], stream["width"], stream["height"])
        self.command = ffmpeg_command(ffmpeg, stream, spec.keyframe_s, f"rtsp://127.0.0.1:{relay.port}{stream['path']}")
        self.fps, self.log_path = stream["fps"], log_path
        self.proc: subprocess.Popen | None = None
        self.stopped, self.stalled = threading.Event(), threading.Event()

    def start(self) -> None:
        with open(self.log_path, "wb") as log:
            self.proc = subprocess.Popen(self.command, stdin=subprocess.PIPE, stdout=log, stderr=log, bufsize=0)
        threading.Thread(target=self._feed, daemon=True).start()

    def _feed(self) -> None:
        due = time.monotonic()
        while not self.stopped.is_set():
            if not self.stalled.is_set():
                rest = memoryview(self.source.next())
                try:
                    while rest:
                        rest = rest[self.proc.stdin.write(rest):]
                except OSError:
                    return      # ffmpeg ended: the camera says so in problem()
            due = max(due + 1 / self.fps, time.monotonic())
            time.sleep(max(0.0, due - time.monotonic()))

    def stop(self) -> None:
        self.stopped.set()
        if self.proc is not None and self.proc.poll() is None:
            self.proc.terminate()
            self.proc.wait(timeout=10.0)


def search() -> list[str]:
    """Ask for cameras on each of this computer's networks. Returns what went wrong."""
    failed = []
    ask = f"""<e:Envelope xmlns:e="http://www.w3.org/2003/05/soap-envelope" xmlns:a="http://schemas.xmlsoap.org/ws/2004/08/addressing"><e:Header>\
<a:MessageID>urn:uuid:{uuid.uuid4()}</a:MessageID></e:Header><e:Body><d:Probe xmlns:d="http://schemas.xmlsoap.org/ws/2005/04/discovery"/></e:Body></e:Envelope>"""
    for ip in local_ips():
        try:
            with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as s:
                s.setsockopt(socket.IPPROTO_IP, socket.IP_MULTICAST_IF, socket.inet_aton(ip))
                s.sendto(ask.encode(), ("239.255.255.250", 3702))
        except OSError as error:
            failed.append(f"{ip}: {error}")
    return failed


class CodeCamera:
    """One camera with the code in its picture: main stream, smaller stream, ONVIF. The same controls as camera.FakeCamera."""

    def __init__(self, spec: CodeSpec, relay: Relay, ffmpeg: str, work_dir: pathlib.Path) -> None:
        self.spec = spec
        work_dir.mkdir(parents=True, exist_ok=True)
        self._streams = [_Stream(spec, s, ffmpeg, relay, work_dir / f"{spec.name}-{s['token']}.log") for s in spec.streams]
        self.address = f"rtsp://127.0.0.1:{relay.port}{spec.streams[0]['path']}"
        self._onvif = None
        if not spec.onvif:
            return
        self._log = open(work_dir / f"{spec.name}-onvif.log", "a", encoding="utf-8", buffering=1)
        self._onvif = OnvifResponder(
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
        """Whether a search from this same computer reaches the camera, as Revere's has to. On a Mac it also brings up the
        question whether this test may use the local network: without a yes to that, the camera may hear nobody."""
        before = len(self._onvif.requests_seen)
        failed = search()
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
        if self._onvif:
            self._onvif.stop()
        for stream in self._streams:
            stream.stop()
        if self._onvif:
            self._log.close()
