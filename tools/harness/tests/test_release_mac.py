"""The release test on a Mac, checked without one: macOS's questions, its pictures, and which steps only it has."""
from __future__ import annotations

import pathlib

import pytest

from revere_harness.desk.mac import MacDesk
from revere_harness.image import Picture, Rect
from revere_harness.release import linux, mac, mac_questions, recorder, suite
from revere_harness.steps import Run
from revere_harness.view_window import ViewWindow, window_for
from revere_harness.windows.computer import Windows

SOURCE = pathlib.Path(__file__).resolve().parents[3]


WORDS = "Allow “Revere” to find devices on local networks?"


def test_macos_questions_are_read_with_their_buttons():
    text = f"UserNotificationCenter\x1ft{WORDS}\x1ftThis will allow the app to discover devices.\x1fbDon’t Allow\x1fbAllow\n\n"
    [question] = mac_questions.parse(text)
    assert question.asker == "UserNotificationCenter" and question.words == WORDS + " This will allow the app to discover devices."
    assert question.buttons == ("Don’t Allow", "Allow")
    assert mac_questions.parse("\n") == []


@pytest.mark.parametrize("buttons,yes,clicked", [(("Don’t Allow", "Allow"), True, "Allow"), (("Don’t Allow", "Allow"), False, "Don’t Allow"), (("Don't Allow", "OK"), True, "OK")])
def test_the_right_button_is_clicked(monkeypatch, buttons, yes, clicked):
    seen = []
    monkeypatch.setattr(mac_questions, "_script", lambda text, *args: seen.append(args) or "")
    mac_questions.answer(mac_questions.Question("UserNotificationCenter", WORDS, buttons), yes)
    assert seen == [("UserNotificationCenter", clicked)]
    with pytest.raises(RuntimeError):
        mac_questions.answer(mac_questions.Question("UserNotificationCenter", WORDS, ("Later",)), yes)


def _asked(monkeypatch, at: dict[float, str], wait: float) -> tuple[list[str], list[str], float]:
    """answer_all on a made-up clock. `at`: when which question appears."""
    clock, waiting, order = [0.0], dict(at), []
    monkeypatch.setattr(mac_questions.time, "monotonic", lambda: clock[0])
    monkeypatch.setattr(mac_questions.time, "sleep", lambda s: clock.__setitem__(0, clock[0] + s))
    monkeypatch.setattr(mac_questions, "open_now", lambda: [mac_questions.Question("x", waiting[t], ("Allow", "Don’t Allow")) for t in sorted(waiting) if t <= clock[0]])

    def reply(question, yes):
        order.append(f"{'yes' if yes else 'no'}: {question.words}")
        del waiting[next(t for t in sorted(waiting) if waiting[t] == question.words)]
    monkeypatch.setattr(mac_questions, "answer", reply)
    words = mac_questions.answer_all(wait, lambda: order.append("picture"), yes=lambda q: "Revere" not in q.words)
    return words, order, clock[0]


def test_every_question_is_photographed_and_then_answered(monkeypatch):
    words, order, _ = _asked(monkeypatch, {3.0: "Revere?", 4.0: "Python?"}, 30.0)
    assert words == ["Revere?", "Python?"]
    assert order == ["picture", "no: Revere?", "picture", "yes: Python?"]


def test_no_question_is_waited_for_and_then_reported(monkeypatch):
    assert _asked(monkeypatch, {}, 30.0) == ([], [], 30.0)
    # One that comes at the very end gets the time for another to follow it.
    words, _, ended = _asked(monkeypatch, {30.0: "Revere?", 33.0: "Python?"}, 30.0)
    assert words == ["Revere?", "Python?"] and ended >= 38.0


def test_a_macs_menu_bar_isnt_over_view():
    assert window_for(1920, 1080, MacDesk.top) == Rect(10, 60, 1280, 720)
    assert window_for(1024, 768, MacDesk.top) == Rect(10, 60, 960, 540)
    assert window_for(1920, 1080) == Rect(10, 10, 1280, 720)
    with pytest.raises(ValueError):
        window_for(1024, 640, MacDesk.top)


def test_view_opens_below_the_menu_bar(tmp_path):
    class Desk:
        width, height, top = 1920, 1080, MacDesk.top
    assert ViewWindow(Desk(), tmp_path / "vision", tmp_path, "1", tmp_path / "log").layout.window.y == MacDesk.top + 10


def test_a_mac_takes_all_pictures_before_it_reads_one(monkeypatch, tmp_path):
    desk, order = object.__new__(MacDesk), []
    desk.work_dir = tmp_path
    monkeypatch.setattr(desk, "_shoot", lambda file: order.append("taken") or 1.0, raising=False)
    monkeypatch.setattr(desk, "_read", lambda file, taken: order.append("read") or Picture(1, 1, b"\0\0\0", taken_at=taken), raising=False)
    assert len(desk.burst(4, 0.01)) == 4
    assert order == ["taken"] * 4 + ["read"] * 4


def test_macs_and_windows_ask_and_only_an_appimage_is_a_new_file():
    settings = suite.Settings(pathlib.Path("a"), pathlib.Path("b"), "0.0.58", "1.0.0", pathlib.Path("m"), "ffmpeg")
    kinds = (Windows, linux.Deb, linux.AppImage, mac.Mac, mac.IntelMac)
    update = {kind: suite.expected(suite.PARTS["update"], kind, settings) for kind in kinds}
    assert [k for k in kinds if suite.ASKED_UPDATED in update[k]] == [Windows, mac.Mac, mac.IntelMac]
    # Only a Mac refuses the test's own program, so only there does root answer for the camera.
    assert [k for k in kinds if k.refuses] == [mac.Mac, mac.IntelMac]
    assert [k for k in kinds if suite.LOGIN_NEW in update[k]] == [linux.AppImage]


@pytest.mark.skipif(not (SOURCE / "libs").is_dir(), reason="the harness is here without Revere's source")
def test_the_folder_is_the_one_revere_uses(tmp_path):
    source = (SOURCE / "libs/r_utils/source/r_local_api_token.cpp").read_text()
    assert 'local_app_data_dir() + "/Revere/revere"' in source
    assert mac.Mac(tmp_path, "ffmpeg").data.parts[-4:] == ("Library", "Application Support", "Revere", "revere")


@pytest.mark.parametrize("kind", [mac.Mac, linux.AppImage])
def test_a_person_quits_the_old_revere_before_the_new_one_takes_its_place(monkeypatch, tmp_path, kind):
    order, computer = [], kind(tmp_path, "ffmpeg")
    monkeypatch.setattr(computer, "quit", lambda *a: order.append("quit"))
    monkeypatch.setattr(computer, "install", lambda package: order.append(package.name))
    computer.update(tmp_path / "new")
    assert order == ["quit", "new"]


def test_revere_is_opened_as_by_a_double_click(monkeypatch, tmp_path):
    # Started any other way, macOS would ask about this test's program instead of Revere.
    ran, reveres = [], []
    monkeypatch.setattr(mac, "command", lambda *args, **k: ran.append(args) or "")
    monkeypatch.setattr(recorder, "running", lambda: reveres)
    monkeypatch.setattr(recorder, "wait_until_it_answers", lambda: {"version": "1.0.0"})
    mac.Mac(tmp_path, "ffmpeg").start()
    assert ran == [("open", "/Applications/Revere.app")]
    reveres.append(None)
    with pytest.raises(RuntimeError):
        mac.Mac(tmp_path, "ffmpeg").start()


class _Quiet:
    def __getattr__(self, name: str) -> object:
        return lambda *a, **k: None


def _denied(monkeypatch, tmp_path, asked: list[str], found: set[str]) -> tuple[list[str], list[tuple[str, bool]]]:
    """Runs the part with a made-up Revere. Returns the steps that didn't pass, and how each question was answered."""
    answers = []

    class Test(suite.ReleaseTest):
        def see_desktop(self): ...
        def start_cameras(self, sub_video="h264"):
            for name in ("cam1", "cam2"):
                with self.run.step(f"camera {name} starts"):
                    pass
        def answer(self, when): ...
        def install(self, package): ...
        def cameras_are_well(self): ...

    class Revere:
        def start(self): return {"version": "0.0.58"}
        def api(self): return self
        def camera(self, name): return {} if name in found else None

    def answer_all(wait, seen, yes):
        answers.extend((words, yes(mac_questions.Question("x", words, ()))) for words in asked)
        return asked
    monkeypatch.setattr(mac_questions, "answer_all", answer_all)
    monkeypatch.setattr(mac.time, "sleep", lambda s: None)
    run = Run("denied", _Quiet())
    settings = suite.Settings(pathlib.Path("a"), None, "0.0.58", "", pathlib.Path("m"), "ffmpeg")
    mac.denied(Test(run, suite.Context(tmp_path, _Quiet(), _Quiet()), settings, Revere()))
    assert {r.name for r in run.results} == set(suite.expected(mac.PARTS["denied"], mac.Mac, settings))
    return [r.name for r in run.results if r.status != "passed"], answers


def test_without_permission_revere_finds_nothing(monkeypatch, tmp_path):
    failed, answers = _denied(monkeypatch, tmp_path, ["Python?", WORDS], set())
    assert failed == [] and answers == [("Python?", True), (WORDS, False)]


def test_a_camera_found_without_permission_is_noticed(monkeypatch, tmp_path):
    assert _denied(monkeypatch, tmp_path, [WORDS], {"cam2"})[0] == ["Revere finds no camera"]


def test_a_question_that_never_came_is_no_proof(monkeypatch, tmp_path):
    for asked in ([], ["Python?"]):
        assert _denied(monkeypatch, tmp_path, asked, set())[0] == ["Revere's question is answered with no", "Revere finds no camera"]
