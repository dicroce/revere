"""Where the test clicks in View, compared with the numbers View draws with."""
from __future__ import annotations

import pathlib
import re

import pytest

from revere_harness import view_window as vw
from revere_harness.image import Rect

VISION = pathlib.Path(__file__).resolve().parents[3] / "apps" / "vision"
WINDOW = Rect(10, 10, 1280, 720)
END = 1798305165.0


def _constant(name: str) -> float:
    source = (VISION / "include" / "timeline_constants.h").read_text()
    return float(re.search(rf"\b{name} = ([0-9.]+)f?;", source).group(1))


@pytest.mark.skipif(not VISION.is_dir(), reason="the harness is here without View's source")
def test_the_numbers_are_the_ones_view_draws_with():
    assert _constant("TOP_BUTTON_OFFSET") == vw.TOP
    assert _constant("ROW_GAP") == vw.ROW_GAP
    assert _constant("BOTTOM_MARGIN") == vw.BOTTOM
    assert _constant("ROW_BUTTON_GAP") == vw.BUTTON_GAP
    assert _constant("TIMELINE_HEIGHT_MULTIPLIER") * vw.FONT == vw.TIMELINE
    assert _constant("LEFT_PANEL_WIDTH_RATIO") == vw.LEFT_SHARE
    assert _constant("CENTER_PANEL_WIDTH_RATIO") == vw.WIDTH_SHARE

    bar = (VISION / "include" / "control_bar.h").read_text()
    assert f"uint16_t timerange_minutes {{{vw.RANGE_S // 60}}};" in bar
    assert f"uint16_t playhead_width {{{vw.PLAYHEAD_WIDTH}}};" in bar

    # Go live and Play, from the right.
    buttons = (VISION / "include" / "control_bar_renderer.h").read_text()
    row = buttons[buttons.index("::render_play_live_button("):buttons.index("::handle_playhead_interaction(")]
    assert f"right_x -= {vw.BUTTON}.0f;\n    float live_button_x = right_x;" in row
    assert f"right_x -= gap + {vw.BUTTON}.0f;\n    float play_button_x = right_x;" in row
    assert re.findall(r'ImGui::Button\("([^"]+)", ImVec2\((\d+)', row) == [("Pause", str(vw.BUTTON)), ("Play", str(vw.BUTTON)), ("Go live", str(vw.BUTTON))]

    main = (VISION / "source" / "main.cpp").read_text()
    overlay = main[main.index("int run_overlay("):]
    assert "ImFont* block_font = r_ui_utils::fonts[get_font_key_14()]" in overlay
    assert f"std::chrono::milliseconds({int((vw.CONTROLS_AWAY_S - 1) * 1000)})" in overlay.replace("chrono::milliseconds", "std::chrono::milliseconds").replace("std::std::", "std::")
    # What is written beforehand, so that the window opens where the test looks.
    state = (VISION / "source" / "overlay_state.cpp").read_text()
    for name in ("x", "y", "w", "h"):
        assert f'j.at("{name}").get<int>()' in state


def test_the_buttons_and_the_timeline_are_inside_the_window_and_apart():
    layout = vw.Layout(WINDOW)
    assert layout.video == WINDOW
    # As drawn at 1280 x 720: the bar is 66 pixels high, the timeline from 51.2 to 1228.8.
    assert layout.bar_top == 10 + 720 - 66
    assert layout.row == 10 + 720 - 66 + 16
    assert layout.timeline == 10 + 720 - 66 + 46
    assert layout.go_live == (int(10 + 1228.8 - 40), layout.row)
    assert layout.play == (int(10 + 1228.8 - 130), layout.row)
    x, y = layout.outside
    assert x > WINDOW.x + WINDOW.w and y > WINDOW.y + WINDOW.h


def test_a_moment_and_its_place_on_the_timeline_belong_together():
    for window in (WINDOW, Rect(10, 10, 960, 540)):
        layout = vw.Layout(window)
        for ago in range(5, 1195, 7):
            x = layout.x_at(END - ago, END)
            assert layout.left <= x <= layout.left + layout.width + 1
            assert abs(layout.moment_at(x, END) - (END - ago)) <= 2.0, f"{ago} s ago"


def test_the_place_is_taken_as_view_takes_it():
    # control_bar_renderer.h, handle_playhead_interaction: in a window that begins at 0.
    layout = vw.Layout(Rect(0, 0, 1280, 720))
    left, width = 1280 * 0.04, 1280 * 0.92
    for x in (60, 333, 640, 1001, 1227):
        phx = int(min(max(x, left), left + width)) - 3 // 2
        thousandths = max(min(int((phx - left) / width * 1000), 1000), 0)
        assert layout.moment_at(x, END) == pytest.approx(END - 1200 + 1.2 * thousandths, abs=1.3)


def test_a_moment_that_is_not_on_the_timeline_is_refused():
    for ago in (-1, 0, 1200, 5000):
        with pytest.raises(ValueError):
            vw.Layout(WINDOW).x_at(END - ago, END)


def test_the_window_fits_the_screen_with_the_mouse_beside_it():
    for width, height in ((1400, 900), (1920, 1080), (1024, 768)):
        window = vw.window_for(width, height)
        x, y = vw.Layout(window).outside
        assert x < width and y < height
        assert window.w % 40 == 0
    with pytest.raises(ValueError):
        vw.window_for(800, 600)


class _Desk:
    width, height, top = 1400, 900, 0

    def __init__(self) -> None:
        self.did: list[tuple] = []

    def move(self, x: int, y: int) -> None:
        self.did.append(("move", x, y))

    def click(self, x: int, y: int) -> float:
        self.did.append(("click", x, y))
        return 1000.0


def test_the_mouse_is_beside_a_button_before_it_clicks(tmp_path, monkeypatch):
    waited = []
    monkeypatch.setattr(vw.time, "sleep", waited.append)
    desk = _Desk()
    view = vw.ViewWindow(desk, tmp_path / "vision", tmp_path, "id", tmp_path / "view.log")
    view._end = 1000.0
    view.play()
    view.choose(900.0)
    view.go_live(while_playing=True)
    assert [kind for kind, _, _ in desk.did] == ["move", "click"] * 3
    for (_, near, row), (_, x, y) in zip(desk.did[::2], desk.did[1::2]):
        assert y == row and 0 < x - near < vw.BUTTON / 2
    assert waited == [vw.CONTROLS_THERE_S] * 3


def test_going_live_stops_what_plays_first(tmp_path, monkeypatch):
    monkeypatch.setattr(vw.time, "sleep", lambda s: None)
    desk = _Desk()
    view = vw.ViewWindow(desk, tmp_path / "vision", tmp_path, "id", tmp_path / "view.log")
    view.go_live()
    assert desk.did == []  # it is live already
    view._end = 1000.0
    view.choose(900.0)
    chosen = desk.did[-1]
    desk.did.clear()
    view.go_live()
    clicks = [d for d in desk.did if d[0] == "click"]
    assert clicks == [chosen, ("click", *view.layout.go_live)]


def test_views_own_lines_are_taken_from_the_log_of_all(tmp_path):
    shared = tmp_path / "syslog.log"
    shared.write_text("<14>Dec 28 03:00:00 revere: overlay: render driver=no\n<14>Dec 28 03:00:01 vision: overlay: render driver=software vsync=1\n")
    view = vw.ViewWindow(_Desk(), tmp_path / "vision", tmp_path, "id", tmp_path / "view.log", syslog=shared)
    assert view.log() == "<14>Dec 28 03:00:01 vision: overlay: render driver=software vsync=1"
