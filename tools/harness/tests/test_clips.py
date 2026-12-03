import json
import types

import pytest

from revere_harness import clips
from revere_harness.camera import CameraSpec


def _folder(tmp_path, entries, files=("01.mp4", "02.mp4")):
    for name in files:
        (tmp_path / name).write_bytes(b"x")
    (tmp_path / "manifest.json").write_text(json.dumps({"clips": entries}))
    return tmp_path


def test_a_missing_manifest_says_why_and_gives_no_clips(tmp_path):
    found, why = clips.load(tmp_path)
    assert found == [] and "manifest.json does not exist" in why


def test_clips_come_from_the_manifest_and_a_missing_file_is_left_out(tmp_path):
    folder = _folder(tmp_path, [
        {"file": "01.mp4", "expected_classes": ["person", "car"], "seconds": 30},
        {"file": "gone.mp4", "expected_classes": ["cat"]},
        {"file": "../escape.mp4", "expected_classes": ["cat"]},
        {"file": 'say "hi".mp4', "expected_classes": ["cat"]},
    ], files=("01.mp4", 'say "hi".mp4'))
    found, why = clips.load(folder)
    assert why == "" and [c.path.name for c in found] == ["01.mp4"]   # no gone file, no way out of the folder, no quote in the name
    assert found[0].expected_classes == ("person", "car") and found[0].seconds == 30


def test_a_manifest_with_nothing_usable_names_the_missing_files(tmp_path):
    folder = _folder(tmp_path, [{"file": "gone.mp4", "expected_classes": ["cat"]}], files=())
    found, why = clips.load(folder)
    assert found == [] and "gone.mp4" in why


def test_an_unreadable_manifest_is_a_message_not_a_crash(tmp_path):
    (tmp_path / "manifest.json").write_text("{not json")
    found, why = clips.load(tmp_path)
    assert found == [] and "could not be read" in why


def test_cameras_get_clips_only_when_asked_and_in_turn(tmp_path, monkeypatch):
    monkeypatch.setenv("REVERE_HARNESS_CLIPS", str(_folder(tmp_path, [
        {"file": "01.mp4", "expected_classes": ["person"]}, {"file": "02.mp4", "expected_classes": ["car"]}])))
    specs = [CameraSpec(name="cam4", index=4), CameraSpec(name="cam5", index=5), CameraSpec(name="cam1", index=1)]
    notes = []
    assert clips.assign(specs, ["cam4", "cam5"], {}, notes.append) == {} and specs[0].clip == ""
    chosen = clips.assign(specs, ["cam4", "cam5"], {"real_clips": True}, notes.append)
    assert [specs[i].clip.rsplit("/", 1)[-1] for i in (0, 1)] == ["01.mp4", "02.mp4"]
    assert specs[0].scene == specs[1].scene == "clip" and specs[2].clip == "" and specs[2].scene == "moving"
    assert set(chosen) == {"cam4", "cam5"} and "cam4 plays 01.mp4" in notes[-1]


def test_without_clips_the_run_says_so_and_changes_nothing(tmp_path, monkeypatch):
    monkeypatch.setenv("REVERE_HARNESS_CLIPS", str(tmp_path))
    specs = [CameraSpec(name="cam4", index=4)]
    notes = []
    assert clips.assign(specs, ["cam4"], {"real_clips": True}, notes.append) == {}
    assert specs[0].clip == "" and "no real clips" in notes[0]


def test_expected_classes_not_yet_reported_are_listed():
    assert clips.missing_classes(("person", "car"), {"person"}) == ["car"]
    assert clips.missing_classes(("person",), {"person", "dog"}) == []


def test_the_fake_camera_pipeline_has_a_clip_input_only_when_given_one():
    from revere_harness.fakecam import rtsp
    plain = rtsp.launch_string("h264", "none", 640, 360, 10, 500, "moving")
    with_clip = rtsp.launch_string("h264", "none", 640, 360, 10, 500, "clip", clip="/x/01.mp4")
    assert "filesrc" not in plain and "sel.sink_4" not in plain
    assert 'filesrc location="/x/01.mp4"' in with_clip and "sel.sink_4" in with_clip


def test_a_bare_list_manifest_is_accepted_too(tmp_path):
    (tmp_path / "01.mp4").write_bytes(b"x")
    (tmp_path / "manifest.json").write_text(json.dumps([{"file": "01.mp4", "expected_classes": ["cat"], "seconds": 39.1}]))
    found, why = clips.load(tmp_path)
    assert why == "" and found[0].expected_classes == ("cat",)


def test_the_substream_plays_the_clip_too():
    # A recorder may move motion detection to the substream, so it must not keep the synthetic picture.
    import pathlib
    main = (pathlib.Path(clips.__file__).parent / "fakecam" / "__main__.py").read_text()
    assert "clip=clip," in main and 'clip if p["token"] == "main"' not in main


def test_a_clip_that_loops_keeps_the_running_time_rising(tmp_path):
    gi = pytest.importorskip("gi")
    gi.require_version("Gst", "1.0")
    from gi.repository import GLib, Gst
    Gst.init(None)
    from revere_harness.fakecam import rtsp
    needed = ("openh264enc", "mp4mux", "decodebin", "rtph264pay", "input-selector")
    if any(Gst.ElementFactory.find(n) is None for n in needed):
        pytest.skip("GStreamer lacks " + ", ".join(n for n in needed if Gst.ElementFactory.find(n) is None))
    clip = tmp_path / "tiny.mp4"
    maker = Gst.parse_launch(f"videotestsrc num-buffers=15 ! video/x-raw,width=320,height=180,framerate=10/1 ! openh264enc "
                             f"! h264parse ! mp4mux ! filesink location={clip}")
    maker.set_state(Gst.State.PLAYING)
    maker.get_bus().timed_pop_filtered(10 * Gst.SECOND, Gst.MessageType.EOS | Gst.MessageType.ERROR)
    maker.set_state(Gst.State.NULL)

    launch = rtsp.launch_string("h264", "none", 320, 180, 10, 300, "clip", clip=str(clip))
    pipe = Gst.parse_launch(launch.strip()[1:-1] + " pay0. ! fakesink sync=false")
    selector = pipe.get_by_name(rtsp.SELECTOR)
    selector.set_property("active-pad", selector.get_static_pad("sink_4"))
    seen, segment = [], {}

    def on_event(pad, info):
        if info.get_event().type == Gst.EventType.SEGMENT:
            segment["s"] = info.get_event().parse_segment().copy()
        return Gst.PadProbeReturn.OK

    def on_buffer(pad, info):
        buf = info.get_buffer()
        if "s" in segment and buf.pts != Gst.CLOCK_TIME_NONE:
            seen.append(segment["s"].to_running_time(Gst.Format.TIME, buf.pts) / Gst.SECOND)
        return Gst.PadProbeReturn.OK

    pay = pipe.get_by_name("pay0").get_static_pad("src")
    pay.add_probe(Gst.PadProbeType.EVENT_DOWNSTREAM, on_event)
    pay.add_probe(Gst.PadProbeType.BUFFER, on_buffer)
    server = rtsp.RtspServer.__new__(rtsp.RtspServer)
    server._loop_clip(types.SimpleNamespace(get_element=lambda: pipe))
    loop = GLib.MainLoop()
    pipe.set_state(Gst.State.PLAYING)
    GLib.timeout_add_seconds(6, loop.quit)   # a clip of 1.5 s plays about four times
    loop.run()
    pipe.set_state(Gst.State.NULL)
    assert len(seen) > 6 and max(seen) > 3.0           # it went round more than once
    assert all(b >= a for a, b in zip(seen, seen[1:]))  # and the time never stepped back
