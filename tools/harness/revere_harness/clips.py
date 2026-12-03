"""Real clips for the fake cameras, kept on this machine and never in the repository.

The folder (REVERE_HARNESS_CLIPS, or ~/.local/share/revere-harness/clips) holds the video files and a
manifest.json beside them, either a bare list or an object holding one:

    {"clips": [{"file": "01.mp4", "expected_classes": ["person", "car"], "seconds": 30}, ...]}

`file` is a name inside the folder; `expected_classes` are the detection class names the recorder should
report for that clip. Nothing here names a camera or an organisation.
"""

from __future__ import annotations

import json
import os
import pathlib
from dataclasses import dataclass


@dataclass(frozen=True)
class Clip:
    path: pathlib.Path
    expected_classes: tuple[str, ...]
    seconds: float


def clips_dir() -> pathlib.Path:
    override = os.environ.get("REVERE_HARNESS_CLIPS")
    if override:
        return pathlib.Path(override)
    return pathlib.Path.home() / ".local" / "share" / "revere-harness" / "clips"


def load(folder: pathlib.Path | None = None) -> tuple[list[Clip], str]:
    """The usable clips, and a message saying why there are none (empty when there are some)."""
    folder = folder or clips_dir()
    manifest = folder / "manifest.json"
    if not manifest.is_file():
        return [], f"no real clips: {manifest} does not exist (the clips are private and kept out of the repository)"
    try:
        entries = json.loads(manifest.read_text())
        if isinstance(entries, dict):  # {"clips": [...]} or the bare list
            entries = entries["clips"]
    except (OSError, ValueError, KeyError, TypeError) as exc:
        return [], f"no real clips: {manifest} could not be read ({type(exc).__name__}: {exc})"
    clips: list[Clip] = []
    missing: list[str] = []
    for entry in entries if isinstance(entries, list) else []:
        try:
            path = folder / str(entry["file"])
            classes = tuple(str(c) for c in entry["expected_classes"])
            seconds = float(entry.get("seconds", 0))
        except (KeyError, TypeError, ValueError):
            continue
        if path.parent != folder or '"' in path.name:
            continue  # a name inside the folder, not a path out of it; a quote would end the pipeline's quoted file name
        if not path.is_file():
            missing.append(path.name)
        elif classes:
            clips.append(Clip(path, classes, seconds))
    if not clips:
        why = f" (missing: {', '.join(missing)})" if missing else ""
        return [], f"no real clips: {manifest} lists no usable clip{why}"
    return clips, ""


def pick(clips: list[Clip], index: int) -> Clip:
    """Camera number `index` gets clips in turn, so several cameras show different footage."""
    return clips[index % len(clips)]


DETECT_WITHIN = 120.0  # seconds a clip's classes have to show up in the recorder's analytics


def assign(specs: list, names: list[str], params: dict, note) -> dict[str, Clip]:
    """Give each named camera spec a clip when the "real_clips" parameter is on.

    Returns the clip each camera plays, by name. With the parameter off, or no usable clips, returns {} and
    leaves the specs alone; in the second case `note` is called with the reason, so the run says why.
    """
    if not params.get("real_clips"):
        return {}
    clips, why = load()
    if not clips:
        note(why)
        return {}
    chosen: dict[str, Clip] = {}
    wanted = [spec for spec in specs if spec.name in names]
    for number, spec in enumerate(wanted):
        clip = pick(clips, number)
        spec.clip = str(clip.path)
        spec.scene = "clip"
        chosen[spec.name] = clip
    note(f"real clips: {', '.join(f'{n} plays {c.path.name} (expects {', '.join(c.expected_classes)})' for n, c in chosen.items())}")
    return chosen


def missing_classes(expected: tuple[str, ...], found: set[str]) -> list[str]:
    """The expected classes not yet reported. The recorder's own groups are exact class names."""
    return [c for c in expected if c not in found]
