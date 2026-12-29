"""View suite: what a person sees in View, read from pictures of its window on a virtual screen (view_steps.py)."""
from __future__ import annotations

import pathlib

from revere_harness import net, sandbox, view_window
from revere_harness.api import Api
from revere_harness.camera import CameraSpec, FakeCamera
from revere_harness.desk.xvfb import XvfbDesk
from revere_harness.recorder import Recorder
from revere_harness.steps import Run
from revere_harness.view_steps import CHANGED, KEYFRAME_S, RECORD_S, RETENTION_DAYS, UNTOUCHED, ViewTest, play_steps, smaller_stream_ready
from revere_harness.view_window import ViewWindow


class _Test(ViewTest):
    recorder: Recorder | None = None

    def make_view(self, camera_id: str) -> ViewWindow:
        home = self.ctx.out_dir / "view-home"
        data = view_window.linux_home(home)
        data.mkdir(parents=True, exist_ok=True)
        # View finds the recorder's key where a recorder of the same user keeps it; this recorder has its own folder.
        key = data / "local_api_token"
        key.touch(mode=0o600)
        key.write_text(self.recorder.token())
        program = pathlib.Path(self.ctx.revere_dir) / "vision"
        return ViewWindow(self.desk, program, data, camera_id, self.ctx.out_dir / "view.log",
                          env=view_window.linux_env(home, program, self.desk.display_name), syslog=self.ctx.out_dir / "syslog.log")


def run(run: Run, ctx: object) -> None:
    params = getattr(ctx, "params", {}) or {}
    seconds = float(params.get("record_s", RECORD_S))
    same_codec = params.get("same_codec") in (True, "1", "true")
    faults = params.get("faults", True) not in (False, "0", "false")
    test = _Test(run, ctx)
    try:
        with run.step("sandbox hides host processes"):
            sandbox.guard()
        with run.step("no graphics card is visible"):
            sandbox.hide_graphics()
        with run.step("View has a home folder of its own"):
            home = ctx.out_dir / "view-home"
            home.mkdir(parents=True, exist_ok=True)
            sandbox.own_home(home)
        with run.step("bridge is up"):
            net.setup_bridge()
        with run.step("virtual screen starts"):
            desk = XvfbDesk(ctx.out_dir / "screen")
            test.desk = desk
            desk.start()
            ctx.sampler.watch("screen", desk.proc.pid)
        main_codec = "h264" if same_codec else "h265"
        for spec in (
            CameraSpec(name=CHANGED, index=1, video=main_codec, sub_video="h264", substream=True, scene="code", keyframe_s=KEYFRAME_S,
                       width=1280, height=720, fps=15, bitrate_kbps=4000),
            CameraSpec(name=UNTOUCHED, index=2, video="h264", scene="code", keyframe_s=KEYFRAME_S, width=1280, height=720, fps=15, bitrate_kbps=4000),
        ):
            with run.step(f"camera {spec.name} starts"):
                camera = FakeCamera(spec, ctx.out_dir / "fake_cams")
                test.cameras[spec.name] = camera
                camera.start()
                ctx.sampler.watch(spec.name, camera.pid)
        with run.step("recorder starts headless"):
            test.recorder = Recorder(ctx.revere_dir, ctx.out_dir / "recorder")
            test.recorder.start()
            ctx.sampler.watch("recorder", test.recorder.pid)
            run.recorder_started = True
            test.api = Api(Recorder.API, test.recorder.token())
        for name, camera in test.cameras.items():
            with run.step(f"recorder records {name}"):
                if test.api is None:
                    run.skip("recorder did not start")
                test.ids[name] = test.api.add_camera(name, camera.spec.username, camera.spec.password, retention_days=RETENTION_DAYS, motion=False)["camera_id"]
        smaller_stream_ready(run, test)
        play_steps(run, test, seconds, faults)
        with run.step("the recorder is still running"):
            run.check(test.recorder is not None and test.recorder.proc is not None and test.recorder.proc.poll() is None, "the recorder exited")
        with run.step("the recorder stops cleanly"):
            if test.recorder is None:
                run.skip("recorder did not start")
            code = test.recorder.stop()
            run.check(code == 0, f"it ended with {code}")
    finally:
        if test.view is not None:
            _quietly(test.view.close)
        if test.recorder is not None:
            _quietly(test.recorder.stop)
        for camera in test.cameras.values():
            _quietly(camera.stop)
        if test.desk is not None:
            _quietly(test.desk.close)


def _quietly(stop: object) -> None:
    try:
        stop()
    except Exception:
        pass
