"""The clip loop, run for real: a short clip beside a live picture in one pipeline, watched across two rewinds."""
import time

import pytest

gi = pytest.importorskip("gi")
try:
    gi.require_version("Gst", "1.0")
    gi.require_version("GstRtspServer", "1.0")
    from gi.repository import Gst
    from revere_harness.fakecam import rtsp
except (ImportError, ValueError) as e:  # a machine without GStreamer's Python bindings
    pytest.skip(f"no GStreamer: {e}", allow_module_level=True)

Gst.init(None)

CAPS = "video/x-raw,width=64,height=48,framerate=20/1"
NEEDED = ["videotestsrc", "openh264enc", "h264parse", "mp4mux", "decodebin", "input-selector", "appsink"]


class Media:
    def __init__(self, pipeline):
        self._pipeline = pipeline

    def get_element(self):
        return self._pipeline


def run_until_eos(pipeline):
    pipeline.set_state(Gst.State.PLAYING)
    message = pipeline.get_bus().timed_pop_filtered(20 * Gst.SECOND, Gst.MessageType.EOS | Gst.MessageType.ERROR)
    pipeline.set_state(Gst.State.NULL)
    assert message is not None and message.type == Gst.MessageType.EOS


def test_the_clip_repeats_without_stopping_the_pipeline(tmp_path):
    from gi.repository import GLib

    missing = [name for name in NEEDED if Gst.ElementFactory.find(name) is None]
    if missing:
        pytest.skip(f"missing GStreamer elements: {missing}")
    clip = tmp_path / "clip.mp4"  # one second long
    run_until_eos(Gst.parse_launch(
        f"videotestsrc num-buffers=20 pattern=white ! {CAPS} ! openh264enc ! h264parse ! mp4mux ! filesink location={clip}"))
    live = " ".join(f"videotestsrc is-live=true pattern=black ! {CAPS} ! sel.sink_{i}" for i in range(4))
    pipeline = Gst.parse_launch(
        f"{live} {rtsp.clip_branch(str(clip), CAPS)} "  # the camera's four live pictures, so the clip is its fifth input
        f"input-selector name={rtsp.SELECTOR} sync-streams=false ! videoconvert ! video/x-raw,format=I420 ! appsink name=out emit-signals=true sync=true")
    selector = pipeline.get_by_name(rtsp.SELECTOR)
    arrived, stamps, bright = [], [], []

    def on_sample(sink):
        sample = sink.emit("pull-sample")
        buffer = sample.get_buffer()
        bright.append(buffer.extract_dup(0, 1)[0] > 150)   # the first luma byte: white is the clip, black the live picture
        arrived.append(time.monotonic())
        stamps.append(sample.get_segment().to_running_time(Gst.Format.TIME, buffer.pts) / Gst.SECOND)
        return Gst.FlowReturn.OK

    pipeline.get_by_name("out").connect("new-sample", on_sample)
    rtsp.RtspServer._loop_clip(object.__new__(rtsp.RtspServer), Media(pipeline))
    pipeline.set_state(Gst.State.PLAYING)

    def show_the_clip():  # its input exists once the file has been opened
        pad = selector.get_static_pad(rtsp.SCENES["clip"])
        if pad is None:
            return True
        selector.set_property("active-pad", pad)
        return False

    GLib.timeout_add(20, show_the_clip)
    loop = GLib.MainLoop()
    GLib.timeout_add(3600, loop.quit)  # three and a half passes
    loop.run()
    ended = time.monotonic()
    pipeline.set_state(Gst.State.NULL)

    assert len(arrived) > 55, len(arrived)  # about 20 a second, all the way through
    assert max(b - a for a, b in zip(arrived, arrived[1:] + [ended])) < 0.5
    assert True in bright, len(bright)
    of_the_clip = stamps[bright.index(True):]  # the change from the live picture to the clip is not part of the loop
    back = [(round(a, 2), round(b, 2)) for a, b in zip(of_the_clip, of_the_clip[1:]) if b <= a]
    assert not back, back
    assert bright[-1] and sum(bright) > 55, (sum(bright), len(bright))
