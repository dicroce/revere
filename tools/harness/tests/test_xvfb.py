"""The virtual screen never takes, or takes away, the number of a desktop that is running."""
from __future__ import annotations

import pytest

from revere_harness.desk import DeskError, xvfb


@pytest.fixture
def sockets(tmp_path, monkeypatch):
    folder = tmp_path / ".X11-unix"
    folder.mkdir()
    monkeypatch.setattr(xvfb, "SOCKETS", folder)
    return folder


def test_a_number_with_a_socket_or_a_lock_file_is_left_alone(sockets):
    assert xvfb.free_number() == 200
    (sockets / "X200").touch()
    assert xvfb.free_number() == 201
    (sockets.parent / ".X201-lock").touch()
    assert xvfb.free_number() == 202


def test_no_free_number_is_an_error_and_not_a_guess(sockets):
    for number in xvfb.NUMBERS:
        (sockets / f"X{number}").touch()
    with pytest.raises(DeskError):
        xvfb.free_number()


def test_it_starts_with_a_number_so_that_xvfb_keeps_its_own_lock(sockets, tmp_path, monkeypatch):
    # With -displayfd Xvfb takes no lock file, tries :0 first and removes the socket of the desktop there.
    program = tmp_path / "Xvfb"
    program.write_text('#!/bin/sh\necho "$@" > "$(dirname "$0")/asked"\nexit 1\n')
    program.chmod(0o755)
    monkeypatch.setenv(xvfb.XVFB_ENV, str(program))
    (sockets / "X0").touch()
    with pytest.raises(DeskError):
        xvfb.XvfbDesk(tmp_path / "screen").start(timeout=5.0)
    asked = (tmp_path / "asked").read_text().split()
    assert asked[0] == ":200"
    assert "-displayfd" not in asked
    assert (sockets / "X0").exists()


def test_the_screen_is_read_only_once_it_is_there(sockets, tmp_path, monkeypatch):
    # The socket comes first; the screen's file is complete when the server answers.
    program = tmp_path / "Xvfb"
    program.write_text(f'#!/bin/sh\ntouch "{sockets}/X200"\nexec sleep 20\n')
    program.chmod(0o755)
    monkeypatch.setenv(xvfb.XVFB_ENV, str(program))
    monkeypatch.setattr(xvfb.XvfbDesk, "_connect", lambda desk: (desk.work_dir / "Xvfb_screen0").write_bytes(b"x" * 5000))
    monkeypatch.setattr(xvfb.XvfbDesk, "move", lambda desk, x, y: None)
    desk = xvfb.XvfbDesk(tmp_path / "screen")
    try:
        desk.start(timeout=5.0)
        assert len(desk._screen) == 5000
    finally:
        desk.close()
