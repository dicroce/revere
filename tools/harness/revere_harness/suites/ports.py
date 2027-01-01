"""Ports suite: the recorder's own web page must play recordings whether or not its encrypted listener for other computers
(port 8443) could start. The same recording is asked for with the port free, with another program on it, and with no
certificate to be had."""

from __future__ import annotations

import shutil
import socket
import time
import urllib.error
import urllib.parse
import urllib.request
from datetime import datetime, timedelta

from revere_harness import net, sandbox
from revere_harness.api import Api, iso, utcnow
from revere_harness.camera import CameraSpec, FakeCamera
from revere_harness.recorder import Recorder
from revere_harness.steps import Run

TLS_PORT = 8443
RECORD_SECONDS = 30.0
PLAY_SECONDS = 4.0
FMP4_BOXES = (b"ftyp", b"styp", b"moof", b"moov")


def _listening() -> bool:
    try:
        with socket.create_connection(("127.0.0.1", TLS_PORT), timeout=2.0):
            return True
    except OSError:
        return False


def _play(api: Api, camera_id: str, start: datetime, passthrough: bool) -> tuple[int, bytes]:
    """One piece of the recording as the web player asks for it: the camera's own video, or converted."""
    query = {"camera_id": camera_id, "start_time": iso(start), "end_time": iso(start + timedelta(seconds=PLAY_SECONDS)), "audio": "0"}
    if passthrough:
        query["passthrough"] = "1"
    else:
        query |= {"width": "640", "height": "360", "bitrate": "500000", "framerate_num": "10", "framerate_den": "1"}
    request = urllib.request.Request(api.base_url + "/transcode_fmp4?" + urllib.parse.urlencode(query),
                                     headers={"Authorization": f"Bearer {api.token}"})
    try:
        with urllib.request.urlopen(request, timeout=60.0) as response:
            return response.status, response.read()
    except urllib.error.HTTPError as error:
        return error.code, error.read()
    except OSError as error:
        return 0, str(error).encode()


def run(run: Run, ctx: object) -> None:
    recorder: Recorder | None = None
    camera: FakeCamera | None = None
    taken: socket.socket | None = None
    camera_id: str | None = None
    start: datetime | None = None

    def plays(when: str) -> None:
        for passthrough, what in ((True, "as recorded"), (False, "converted")):
            with run.step(f"{when}: a recording plays, {what}"):
                if recorder is None or camera_id is None or start is None:
                    run.skip("nothing was recorded")
                status, body = _play(Api(recorder.API, recorder.token()), camera_id, start, passthrough)
                ctx.reporter.note(f"{status}, {len(body)} bytes")
                run.check(status == 200, f"expected 200, got {status}: {body[:120]!r}")
                run.check(len(body) > 1000 and body[4:8] in FMP4_BOXES, f"expected fMP4, got {len(body)} bytes: {body[:12]!r}")

    try:
        with run.step("sandbox hides host processes"):
            sandbox.guard()
        with run.step("bridge is up"):
            net.setup_bridge()
        with run.step("camera starts"):
            camera = FakeCamera(CameraSpec(name="cam1", index=1, video="h264", audio="none"), ctx.out_dir / "fake_cams")
            camera.start()
            ctx.sampler.watch("cam1", camera.pid)
        with run.step("recorder starts headless"):
            recorder = Recorder(ctx.revere_dir, ctx.out_dir / "recorder")
            recorder.start()
            ctx.sampler.watch("recorder", recorder.pid)
            run.recorder_started = True
        with run.step(f"{RECORD_SECONDS:.0f} seconds are recorded"):
            if recorder is None or camera is None:
                run.skip("no recorder or no camera")
            camera_id = Api(recorder.API, recorder.token()).add_camera(
                name="cam1", username=camera.spec.username, password=camera.spec.password, retention_days=0.2)["camera_id"]
            time.sleep(RECORD_SECONDS)
            start = utcnow() - timedelta(seconds=15)

        with run.step(f"port {TLS_PORT} free: the recorder listens on it"):
            run.check(_listening(), "nothing answers on the port")
        plays(f"port {TLS_PORT} free")

        with run.step(f"another program takes port {TLS_PORT}"):
            if recorder is None:
                run.skip("no recorder")
            recorder.stop()
            taken = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
            taken.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
            taken.bind(("127.0.0.1", TLS_PORT))
            taken.listen()
            recorder.restart()
            ctx.sampler.watch("recorder", recorder.pid)
            time.sleep(3.0)
        plays(f"port {TLS_PORT} taken")

        with run.step("no certificate can be made"):
            if recorder is None or taken is None:
                run.skip("no recorder")
            recorder.stop()
            taken.close()
            # A file where the certificate's folder belongs.
            shutil.rmtree(recorder.data_dir / "tls", ignore_errors=True)
            (recorder.data_dir / "tls").write_text("")
            recorder.restart()
            ctx.sampler.watch("recorder", recorder.pid)
            time.sleep(3.0)
            run.check(not _listening(), "the recorder listens all the same, so this shows nothing")
        plays("no certificate")

        with run.step("the recorder stops cleanly"):
            if recorder is None:
                run.skip("no recorder")
            code = recorder.stop()
            run.check(code == 0, f"exit code {code}")
    finally:
        if taken is not None:
            taken.close()
        if recorder is not None:
            try:
                recorder.stop()
            except Exception:
                pass
        if camera is not None:
            try:
                camera.stop()
            except Exception:
                pass
