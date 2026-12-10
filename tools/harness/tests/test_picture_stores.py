"""The stress rig's note of when the recorder first opens each camera's event-picture file."""
from __future__ import annotations

import os
import time

from revere_harness.suites import stress


def test_each_file_is_noted_once_at_the_time_it_was_first_seen_open():
    clock = {"now": 10.0}
    held: list[str] = ["/data/video/cam001.nts", "/data/video/cam001.thumbs", "/data/db/cameras.db"]
    stores = stress._PictureStores(lambda: list(held), lambda: clock["now"])
    stores.look()
    assert stores.steps() == []

    # The picture file, twice, and its index: one store.
    held += ["/data/video/cam001.pics", "/data/video/cam001.pics", "/data/video/cam001.pics.db", "/data/video/cam001.pics.db-wal"]
    clock["now"] = 315.0
    stores.look()
    clock["now"] = 400.0
    held.append("/data/video/cam002.pics")
    stores.look()
    stores.look()
    assert stores.steps() == [(315.0, stress.PICTURE_STORE_FDS), (400.0, stress.PICTURE_STORE_FDS)]


def test_a_process_that_is_gone_has_no_open_files():
    assert stress._open_files(2**22 + 12345) == []


def test_the_files_this_process_holds_open_are_found(tmp_path):
    path = tmp_path / "cam001.pics"
    with path.open("wb"):
        assert str(path) in stress._open_files(os.getpid())
    assert str(path) not in stress._open_files(os.getpid())


def test_it_looks_by_itself_until_stopped(tmp_path):
    path = tmp_path / "cam001.pics"
    stores = stress._PictureStores(lambda: stress._open_files(os.getpid()), time.monotonic, interval=0.05)
    stores.start()
    try:
        with path.open("wb"):
            deadline = time.monotonic() + 5.0
            while not stores.steps() and time.monotonic() < deadline:
                time.sleep(0.02)
        assert len(stores.steps()) == 1
    finally:
        stores.stop()
