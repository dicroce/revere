"""A small virtual drive, through Windows' own diskpart: a second drive to move recordings to, or one that is soon full."""
from __future__ import annotations

import pathlib
import subprocess


def _diskpart(script: str) -> None:
    done = subprocess.run(["diskpart"], input=script, capture_output=True, text=True, timeout=120)
    if done.returncode != 0:
        raise RuntimeError(f"diskpart ended with {done.returncode}: {done.stdout.strip()[-400:]}")


class VirtualDisk:
    def __init__(self, file: pathlib.Path, letter: str, megabytes: int) -> None:
        if len(letter) != 1 or not letter.isascii() or not letter.isalpha():
            raise ValueError(f"no drive letter: {letter!r}")
        if '"' in str(file) or not 50 <= megabytes <= 6000:
            raise ValueError("a virtual drive has 50 to 6000 MB, and a file name without quotes")
        self.file, self.letter, self.megabytes = file, letter.upper(), megabytes

    @property
    def root(self) -> pathlib.Path:
        return pathlib.Path(f"{self.letter}:\\")

    def attach(self) -> None:
        if self.root.exists() or self.file.exists():
            raise RuntimeError(f"{self.root} or {self.file} is there already")
        self.file.parent.mkdir(parents=True, exist_ok=True)
        # Everything here is about the drive just made and selected: diskpart keeps it selected.
        _diskpart(f'create vdisk file="{self.file}" maximum={self.megabytes} type=expandable\nselect vdisk file="{self.file}"\nattach vdisk\n'
                  f'create partition primary\nformat fs=ntfs quick label="harness"\nassign letter={self.letter}\nexit\n')
        if not self.root.exists():
            raise RuntimeError(f"{self.root} isn't there after making it")

    def detach(self) -> None:
        if self.file.exists():
            _diskpart(f'select vdisk file="{self.file}"\ndetach vdisk\nexit\n')
