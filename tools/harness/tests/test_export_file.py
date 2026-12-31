"""What the check of an exported file notices: made with ffmpeg here, no Revere needed."""
from __future__ import annotations

import subprocess

import pytest

from revere_harness import pattern, sound
from revere_harness.release import camera, export

START, SECONDS = 1_790_000_000.0, 9
W, H, FPS = 1280, 720, 5


def _file(tmp_path, times, *audio: str, number: int = 1):
    """A file with the camera's picture of each of these moments, and that sound."""
    file = tmp_path / "x.mov"
    encode = subprocess.Popen(["ffmpeg", "-nostdin", "-v", "error", "-y", "-f", "rawvideo", "-pix_fmt", "yuv420p", "-s", f"{W}x{H}", "-r", str(FPS), "-i", "pipe:0", *audio,
                               "-pix_fmt", "yuv420p", "-c:v", "libx264", "-preset", "ultrafast", str(file)], stdin=subprocess.PIPE)
    source = pattern.Source(number, "main", W, H)
    for t in times:
        encode.stdin.write(source.next(t))
    encode.stdin.close()
    assert encode.wait(60) == 0
    return file


def _tone(hz: int = sound.TONE_HZ, seconds: float = SECONDS) -> list[str]:
    return ["-f", "lavfi", "-i", f"sine=frequency={hz}:sample_rate=16000:duration={seconds}", "-c:a", "aac"]


EVEN = [START + i / FPS for i in range(SECONDS * FPS)]


@pytest.mark.parametrize("times,audio,number,said", [
    (EVEN, _tone(), 1, ""),
    (EVEN, ["-an"], 1, "no sound"),
    (EVEN, ["-f", "lavfi", "-i", f"anullsrc=r=16000:cl=mono:d={SECONDS}", "-c:a", "aac"], 1, "no sound"),
    (EVEN, _tone(1000), 1, "no sound"),
    (EVEN, _tone(seconds=2), 1, "in only"),
    ([START] * len(EVEN), _tone(), 1, "evenly"),
    (EVEN[:20] + [EVEN[20]] * 15 + EVEN[35:], _tone(), 1, "evenly"),
    ([t if t < START + 4 else t + 6 for t in EVEN], _tone(), 1, "evenly"),
    ([t - 60 for t in EVEN], _tone(), 1, "against what was asked for"),
    (EVEN, _tone(), 2, "camera [2] instead of 1"),
], ids=["good", "no sound track", "silence", "another tone", "the sound ends early", "one picture all the time", "stands still for 3 s", "a hole", "another minute", "another camera"])
def test_what_is_wrong_with_an_exported_file(tmp_path, times, audio, number, said):
    found = export.content(_file(tmp_path, times, *audio, number=number), START)
    wrong = "; ".join(export.problems(found, 1, START, START + SECONDS))
    assert (said in wrong) if said else wrong == "", f"{found}: {wrong}"


def test_a_file_that_ends_early_or_cant_be_read(tmp_path):
    found = export.content(_file(tmp_path, EVEN[:10], *_tone(seconds=2)), START)
    assert "against what was asked for" in "; ".join(export.problems(found, 1, START, START + 30))
    (tmp_path / "bad.mov").write_bytes(b"nothing")
    assert "no moving picture" in export.problems(export.content(tmp_path / "bad.mov", START), 1, START, START + 9)[0]


class _Api:
    def __init__(self, *states: dict, status: int = 200, body: bytes = b"file") -> None:
        self.states, self.status, self.body, self.asked = list(states), status, body, []

    def get_json(self, path, **query):
        self.asked.append((path, query))
        return {"id": "7"} if path == "/export" else self.states.pop(0)

    def request(self, method, path, query=None, timeout=None): return self.status, self.body


def test_an_export_that_fails_is_an_error(tmp_path, monkeypatch):
    monkeypatch.setattr(export.time, "sleep", lambda s: None)
    at, half, done = export.recorded.EPOCH, {"failed": False, "percent_complete": 50}, {"failed": False, "percent_complete": 100}
    api = _Api(half, done)
    export.ask(api, "c", at, at, tmp_path / "a.mov")
    assert (tmp_path / "a.mov").read_bytes() == b"file" and api.asked[0][1]["file_name"] == "a.mov"
    for bad in (_Api(half, {"failed": True, "percent_complete": 50}), _Api(done, status=404), _Api(done, body=b"")):
        with pytest.raises(RuntimeError):
            export.ask(bad, "c", at, at, tmp_path / "b.mov")


def test_the_cameras_tone_is_in_what_it_sends(tmp_path):
    stream = camera.CodeSpec("cam1", 1).streams[0]
    file = tmp_path / "x.mov"
    encode = subprocess.Popen(camera.ffmpeg_command("ffmpeg", stream, 4.0, str(file), sound.TONE_HZ) , stdin=subprocess.PIPE)
    source, began = pattern.Source(1, "main", W, H), export.time.time()
    while export.time.time() < began + 6:
        encode.stdin.write(source.next())
        export.time.sleep(1 / 15)
    encode.terminate()      # the tone goes on without pictures, so it doesn't end by itself
    encode.stdin.close()
    encode.wait(20)
    found = export.content(file, began)
    assert sum(found.tone) >= 4 and len(found.shows) >= 4, str(found)
    assert "-an" in camera.ffmpeg_command("ffmpeg", stream, 4.0, "x.mov") and "lavfi" not in camera.ffmpeg_command("ffmpeg", stream, 4.0, "x.mov")
