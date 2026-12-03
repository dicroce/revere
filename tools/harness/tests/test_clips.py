import json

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
    ])
    found, why = clips.load(folder)
    assert why == "" and [c.path.name for c in found] == ["01.mp4"]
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
