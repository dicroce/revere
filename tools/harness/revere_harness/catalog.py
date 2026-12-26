"""The suites the harness can run, with the parameters each accepts. Used by the command line and the web page."""

from __future__ import annotations

import math
from typing import Any

# The recorder calls a stream dead after 20 seconds without video or audio and then restarts it
# (r_recording_context::dead in libs/r_vss). The recording suite's drops are sized against this.
DEAD_STREAM_S = 20

SUITES: list[dict] = [
    {
        "name": "smoke",
        "title": "Smoke",
        "description": "Starts a headless recorder in the sandbox, checks it answers, and stops it. About 5 seconds.",
        "params": [],
    },
    {
        "name": "cameras",
        "title": "Fake cameras",
        "description": "Starts six fake ONVIF cameras and proves that streams, discovery and every fault control work. No recorder. About 90 seconds.",
        "params": [
        {"name": "real_clips", "label": "Use real clips (detections)", "type": "bool", "default": False,
         "help": "One fake camera plays recorded footage kept on this machine (not in the repository) instead of the synthetic picture, and its streams are checked as usual. "
                 "This check has no recorder, so nothing is detected here; the Recording check confirms the detections. Left alone, with a note, when no clips are installed."}],
    },
    {
        "name": "discovery",
        "title": "Discovery",
        "description": "A headless recorder finds every fake camera on the test network. About 15 seconds.",
        "params": [],
    },
    {
        "name": "liveview",
        "title": "Live view",
        "description": "Asks the recorder for the web live view's passthrough fMP4: 200 at the live edge, twelve at once with memory bounded, and a ten minute window clamped. About 4 minutes.",
        "params": [],
    },
    {
        "name": "recording",
        "title": "Recording",
        "description": "Records from four fake cameras; checks that recordings grow and stay continuous, that each deliberate drop shows as a gap, and that scripted motion is detected. About 6 minutes.",
        "params": [
            {"name": "real_clips", "label": "Use real clips (detections)", "type": "bool", "default": False,
         "help": "Some fake cameras play recorded footage kept on this machine (not in the repository), and the check also confirms the recorder reports what is in it. "
                 "Skipped, with a note, when no clips are installed."},
            {
                "name": "long_drop",
                "label": "Long drop",
                "unit": "s",
                "type": "float",
                "default": 40,
                "min": 25,
                "max": 300,
                "help": "How long the camera is cut off in the three gap tests (cable unplugged, RTSP server stopped, stream stalled). "
                        "Must be well past the recorder's 20 second dead-stream timeout, so the recorder restarts the stream and a gap shows.",
                "recommended": {"value": 40, "why": "twice the 20 s timeout, so a restart and a gap are expected, with room for the reconnect."},
                "warn": [
                    {"op": "<=", "value": 25, "message": "Not well past the 20 s dead-stream timeout: the recorder may not restart the stream, and the gap tests can fail on timing. Use 40 or more."},
                    {"op": ">", "value": 120, "per": 3, "message": "Very long: the three gap tests each wait this long, adding about {minutes} minutes to a run of about 6."},
                ],
            },
            {
                "name": "short_drop",
                "label": "Short drop",
                "unit": "s",
                "type": "float",
                "default": 8,
                "min": 1,
                "max": 40,
                "help": "An outage the recorder should ride out: shorter than its 20 second dead-stream timeout, so the stream is not restarted and no gap shows.",
                "recommended": {"value": 8, "why": "well under the 20 s timeout, so the stream should not restart."},
                "warn": [
                    {"op": ">=", "value": 15, "message": "Close to the 20 s dead-stream timeout: the reconnect time can push the outage past it, and the recorder will restart the stream."},
                    {"op": ">=", "value": 20, "message": "At or over the 20 s dead-stream timeout: this is a long drop, not a short one; the test expects no restart."},
                ],
            },
        ],
    },
]


SUITES.append({
    "name": "stress",
    "title": "Stress",
    "description": "Pushes the recorder hard, one scenario per run. Pick the scenario below.",
    "params": [
        {"name": "scenario", "label": "Scenario", "type": "choice", "default": "many_cameras",
         "choices": ["many_cameras", "reconnect_storm", "add_remove", "api_hammer", "soak", "disk_full", "still_sweep", "export_load"],
         "labels": {"many_cameras": "Many cameras", "reconnect_storm": "Reconnect storm", "add_remove": "Add and remove",
                    "api_hammer": "API hammer", "soak": "Soak", "disk_full": "Full disk", "still_sweep": "Still sweep",
                    "export_load": "Export under load"},
         "choice_help": {
             "many_cameras": "Runs many fake cameras at once and checks the recorder keeps every one recording.",
             "reconnect_storm": "Drops every camera together, over and over, and checks they all come back.",
             "add_remove": "Adds and removes cameras rapidly while the recorder runs, at least three times over, so it can outlast a short duration.",
             "api_hammer": "Sends the recorder's API a flood of requests from parallel clients.",
             "soak": "Runs for a long time and watches for slow growth in memory, threads and file descriptors.",
             "disk_full": "Adds cameras until a small test disk is full, and checks the recorder refuses cleanly.",
             "still_sweep": "Records, then asks the recorder for pictures at recorded times, none then 1 to 4 at once, and tabulates per-picture time, recorder CPU and whether recording kept up.",
             "export_load": "Records, then exports one camera's footage while every camera records, and tabulates recording, the API's answer times and the recorder's CPU and memory before, during and after the export."},
         "help": "One scenario per run.",
         "recommended": {"value": "many_cameras", "why": "the usual first check; the others each target one weakness."}},
        {"name": "cameras", "label": "Cameras", "type": "int", "default": 8, "min": 1, "max": 200, "unit": "cameras",
         "only_for": {"scenario": ["many_cameras", "reconnect_storm", "add_remove", "soak", "disk_full", "still_sweep", "export_load"]},
         "help": "Each fake camera encodes its own video, so many cost the host CPU as well as the recorder. The recorder measures each camera for about 15 s as it is added, four at a time, so 40 cameras take about 3 minutes before the test starts.",
         "recommended": {"value": 8, "why": "fits a 4-CPU container at 640x360 and 10 fps."},
         "warn": [{"op": ">", "value": 60, "message": "Beyond what a 16-core, 32 GB machine carries: each camera costs roughly 80 MB for its fake camera and 150 MB or more in the recorder, and the recorder alone can use six or more cores at this count. The run may be starved or killed for memory rather than show a recorder fault."},
                  {"op": ">", "value": 16, "message": "Many fake cameras: they encode their own video and can fall behind before the recorder does, which the recorder then answers by reconnecting. Check the report's lagging-camera notes."}]},
        {"name": "minutes", "label": "Duration", "type": "float", "default": 3, "min": 0.5, "max": 1440, "unit": "min", "step": 0.5,
         "only_for": {"scenario": ["many_cameras", "reconnect_storm", "add_remove", "api_hammer", "soak", "still_sweep", "export_load"]},
         "help": "How long the main step runs (in still_sweep and export_load, how long it records before asking for pictures or exporting). Growth is only judged from 2.5 minutes.",
         "recommended": {"value": 3, "why": "just past the 2.5 minutes growth needs, so the run stays short."},
         "warn": [{"op": "<", "value": 2.5, "message": "Under 2.5 minutes the run does not judge growth in memory, threads or file descriptors."},
                  {"op": ">", "value": 60, "message": "A long soak: the run takes this long, and the container keeps its recordings until it ends."}]},
        {"name": "resolution", "label": "Resolution", "type": "choice", "default": "640x360", "unit": "px",
         "choices": ["640x360", "1280x720", "1920x1080"], "help": "Picture size of every camera. Cost grows with the number of pixels.",
         "recommended": {"value": "640x360", "why": "about 4% of a core per camera; 1920x1080 costs about nine times as much."},
         "warn_choice": {"1920x1080": "Nine times the pixels of 640x360: fake cameras on a small host will fall behind, and the recorder reconnects to cameras that lag."}},
        {"name": "fps", "label": "Frame rate", "type": "int", "default": 10, "min": 1, "max": 30, "unit": "fps",
         "help": "Frame rate of every camera. Encoding cost grows with it.",
         "recommended": {"value": 10, "why": "enough for motion and recording checks at low cost."},
         "warn": [{"op": ">", "value": 15, "message": "A high frame rate makes each fake camera encode more: on a small host they can fall behind."}]},
        {"name": "bitrate_kbps", "label": "Bitrate", "type": "int", "default": 800, "min": 100, "max": 20000, "unit": "kbps", "step": 100,
         "help": "Target bitrate of every camera; raise it for a high-bitrate run.",
         "recommended": {"value": 800, "why": "plenty for a 640x360 test picture."},
         "warn": [{"op": ">", "value": 8000, "message": "Very high: the recorder writes this much per camera, so the disk and the recorder's CPU are loaded much harder."}]},
        {"name": "inflight", "label": "Pictures in flight", "type": "choice", "default": "sweep",
         "only_for": {"scenario": ["still_sweep"]},
         "choices": ["sweep", "1", "2", "3", "4"],
         "help": "In the still_sweep scenario: how many pictures at a recorded time are asked of the recorder at once (a plugin's read threads set this), or sweep to try none, 1, 2, 3 and 4 in turn. Minutes is how long it records before asking.",
         "recommended": {"value": "sweep", "why": "one run gives the whole table, with a baseline of no pictures asked for."}},
        {"name": "phase_seconds", "label": "Seconds per level", "type": "int", "default": 30, "min": 5, "max": 600, "unit": "s",
         "only_for": {"scenario": ["still_sweep", "export_load"]},
         "help": "In the still_sweep scenario: how long each level of pictures in flight runs. In export_load: how long it watches before the export, and again after it.",
         "recommended": {"value": 30, "why": "enough pictures for a steady median and a 95th percentile."},
         "warn": [{"op": "<", "value": 15, "message": "Few pictures per level: the 95th percentile will not mean much."}]},
        {"name": "export_minutes", "label": "Minutes to export", "type": "float", "default": 5, "min": 0.5, "max": 60, "unit": "min", "step": 0.5,
         "only_for": {"scenario": ["export_load"]},
         "help": "In the export_load scenario: how much of one camera's footage is exported, at most what was recorded (Duration).",
         "recommended": {"value": 5, "why": "a clip long enough for the export's memory and disk use to show."},
         "warn": [{"op": ">", "value": 30, "message": "A long export: record at least this long first, or only what was recorded is exported."}]},
        {"name": "clients", "label": "API clients", "type": "int", "default": 8, "min": 1, "max": 64, "unit": "clients",
         "only_for": {"scenario": ["api_hammer"]},
         "help": "Parallel clients sending requests.",
         "recommended": {"value": 8, "why": "enough to overlap requests without swamping a small host."},
         "warn": [{"op": ">", "value": 32, "message": "Many parallel clients: failures may come from the host running out of CPU or sockets rather than the recorder."}]},
    ],
})


SUITES.append({
    "name": "view",
    "title": "View",
    "description": "Opens View on a virtual screen (needs Xvfb) and reads from pictures of its window which camera, stream and moment it plays, live and recorded, "
                   "before and after the camera is switched to its smaller stream and back. About 12 minutes.",
    "params": [
        {"name": "record_s", "label": "Recorded before and after each change", "unit": "s", "type": "float", "default": 60, "min": 45, "max": 180,
         "help": "How long each of the three stretches is that View has to play afterwards.",
         "recommended": {"value": 60, "why": "a look takes about 10 seconds and has to stay inside the stretch."}},
        {"name": "same_codec", "label": "The same codec on both streams", "type": "bool", "default": False,
         "help": "The camera sends H.264 on both streams, instead of H.265 on the main one and H.264 on the smaller one."},
        {"name": "faults", "label": "Wrong pictures on purpose", "type": "bool", "default": True,
         "help": "The camera also sends a frozen, a wrong, a smeared and a green picture, and nothing for 15 seconds, and each has to be noticed."},
    ],
})

# What a full check offers, in order: each part is a suite (with fixed parameters) and about how long it takes. The
# ones marked "default" are what the Full check ticks; smoke is covered by the others, and the soak and the full disk
# are opt-in (a soak is long by nature).
FULL_PARTS: list[dict] = [
    {"name": "smoke", "suite": "smoke", "params": {}, "title": "Smoke", "minutes": 0.2, "default": False,
     "help": "A headless recorder starts, answers and stops."},
    {"name": "cameras", "suite": "cameras", "params": {}, "title": "Fake cameras", "minutes": 1.5, "default": True,
     "help": "The fake cameras and every fault control work."},
    {"name": "discovery", "suite": "discovery", "params": {}, "title": "Discovery", "minutes": 0.5, "default": True,
     "help": "The recorder finds every fake camera."},
    {"name": "recording", "suite": "recording", "params": {}, "title": "Recording", "minutes": 6, "default": True,
     "help": "Recordings grow and stay continuous, each drop shows as a gap, motion is detected."},
    {"name": "liveview", "suite": "liveview", "params": {}, "title": "Live view", "minutes": 4, "default": True,
     "help": "The web live view's requests answer, stay bounded in memory and are clamped."},
    {"name": "view", "suite": "view", "params": {}, "title": "View", "minutes": 12, "default": False,
     "help": "View plays the right camera, stream and moment, live and recorded. Needs Xvfb."},
    {"name": "many_cameras", "suite": "stress", "params": {"scenario": "many_cameras"}, "title": "Load: many cameras", "minutes": 6, "default": True,
     "help": "Eight cameras at once for a few minutes."},
    {"name": "reconnect_storm", "suite": "stress", "params": {"scenario": "reconnect_storm"}, "title": "Load: reconnect storm", "minutes": 7, "default": True,
     "help": "Every camera dropped together, over and over, and timed coming back."},
    {"name": "add_remove", "suite": "stress", "params": {"scenario": "add_remove"}, "title": "Load: add and remove", "minutes": 8, "default": True,
     "help": "Cameras added and removed rapidly while the recorder runs."},
    {"name": "api_hammer", "suite": "stress", "params": {"scenario": "api_hammer"}, "title": "Load: API hammer", "minutes": 4, "default": True,
     "help": "A flood of requests from parallel clients."},
    {"name": "soak", "suite": "stress", "params": {"scenario": "soak"}, "title": "Load: short soak", "minutes": 7, "default": False,
     "help": "Eight cameras for a few minutes, watching memory, threads and file descriptors."},
    {"name": "disk_full", "suite": "stress", "params": {"scenario": "disk_full"}, "title": "Load: full disk", "minutes": 3, "default": False,
     "help": "Cameras added until a small test disk is full."},
]

SUITES.append({
    "name": "full",
    "title": "Full check",
    "description": "The functional suites and a load pass, one after the other, saved to the release history. About 30 minutes as ticked.",
    "params": [
        {"name": "parts", "label": "Checks", "type": "multi", "default": ",".join(p["name"] for p in FULL_PARTS if p["default"]),
         "choices": [p["name"] for p in FULL_PARTS],
         "labels": {p["name"]: p["title"] for p in FULL_PARTS},
         "choice_help": {p["name"]: p["help"] for p in FULL_PARTS},
         "minutes": {p["name"]: p["minutes"] for p in FULL_PARTS},
         "help": "Untick a check to leave it out."},
        {"name": "pre_release", "label": "Pre-release run", "type": "bool", "default": False,
         "help": "Later runs are compared with the last pre-release run on this kind of machine."},
        {"name": "release_name", "label": "Release name", "type": "text", "default": "",
         "help": "Optional, for example 0.0.32-rc1."},
    ],
})


_OPS = {
    "<": lambda a, b: a < b, "<=": lambda a, b: a <= b, ">": lambda a, b: a > b, ">=": lambda a, b: a >= b,
}


def warnings(name: str, params: dict) -> list[str]:
    """Plain-words cautions about a set of (validated) parameter values; empty when they look sound.

    The page shows the same rules as the values are typed (the "warn" and "warn_choice" entries are data for it).
    """
    suite = get(name)
    found: list[str] = []
    if suite is None:
        return found
    for p in suite["params"]:
        if p["name"] not in params:
            continue
        value = params[p["name"]]
        if isinstance(value, (int, float)) and not isinstance(value, bool):
            for rule in p.get("warn", []):
                if _OPS[rule["op"]](value, rule["value"]):
                    minutes = round(value * rule.get("per", 1) / 60, 1)
                    found.append(f"{p['label']}: {rule['message'].format(minutes=minutes)}")
        elif isinstance(value, str) and value in p.get("warn_choice", {}):
            found.append(f"{p['label']}: {p['warn_choice'][value]}")
    return found


def get(name: str) -> dict | None:
    """Return the suite entry with the given name, or None if not found."""
    for suite in SUITES:
        if suite["name"] == name:
            return suite
    return None


def names() -> list[str]:
    """Return a list of all suite names."""
    return [suite["name"] for suite in SUITES]


def _convert_value(raw: Any, param_def: dict) -> Any:
    """Convert a raw value (usually str) to the type specified in param_def."""
    ptype = param_def["type"]

    if ptype == "text":
        # Free text; empty is fine.
        return "" if raw is None else str(raw).strip()[:80]

    if raw is None or raw == "":
        raise ValueError(f"Parameter '{param_def['name']}' is required")

    if ptype == "bool":
        if isinstance(raw, bool):
            return raw
        if isinstance(raw, str):
            lower = raw.lower()
            if lower in ("true", "1", "yes"):
                return True
            if lower in ("false", "0", "no"):
                return False
        raise ValueError(
            f"Parameter '{param_def['name']}' expects a boolean, got {raw!r}"
        )

    if ptype == "int":
        if isinstance(raw, float) and (not math.isfinite(raw) or not raw.is_integer()):
            raise ValueError(
                f"Parameter '{param_def['name']}' expects a whole number, got {raw!r}"
            )
        try:
            val = int(raw)
        except (ValueError, TypeError):
            raise ValueError(
                f"Parameter '{param_def['name']}' expects an integer, got {raw!r}"
            )
        return val

    if ptype == "float":
        try:
            val = float(raw)
        except (ValueError, TypeError):
            raise ValueError(
                f"Parameter '{param_def['name']}' expects a number, got {raw!r}"
            )
        # Check for NaN/Inf which are technically valid floats but often unwanted in config
        if math.isnan(val) or math.isinf(val):
            raise ValueError(
                f"Parameter '{param_def['name']}' cannot be NaN or Infinity"
            )
        return val

    if ptype == "choice":
        choices = param_def.get("choices", [])
        # If raw is already in the list, return it (preserves type)
        if raw in choices:
            return raw
        # Try string match for convenience
        str_raw = str(raw)
        for c in choices:
            if str(c) == str_raw:
                return c
        raise ValueError(
            f"Parameter '{param_def['name']}' must be one of {choices}, got {raw!r}"
        )

    if ptype == "multi":
        choices = param_def.get("choices", [])
        picked = [c.strip() for c in raw.split(",")] if isinstance(raw, str) else [str(c) for c in raw]
        picked = [c for c in picked if c]
        unknown = [c for c in picked if c not in choices]
        if unknown:
            raise ValueError(f"Parameter '{param_def['name']}' must be some of {choices}, got {unknown}")
        if not picked:
            raise ValueError(f"Parameter '{param_def['name']}' needs at least one choice")
        # Always in the declared order, once each, as one comma-separated text.
        return ",".join(c for c in choices if c in picked)

    # Fallback for unknown types or strings
    return raw


def validate(name: str, params: dict) -> dict:
    """Validate and convert parameters for a given suite.

    Args:
        name: The name of the suite.
        params: A dictionary of parameter names to values (strings or native types).

    Returns:
        A dictionary with all declared parameters, converted to their correct types.

    Raises:
        ValueError: If the suite is unknown, a param is unknown, or a value is invalid.
    """
    suite = get(name)
    if suite is None:
        raise ValueError(f"Unknown suite: {name}")

    declared_params = {p["name"]: p for p in suite["params"]}
    result: dict[str, Any] = {}

    # First, apply defaults for missing params
    for pname, pdef in declared_params.items():
        if pname not in params:
            result[pname] = pdef["default"]
        else:
            raw_val = params[pname]
            converted = _convert_value(raw_val, pdef)

            # Range checks for numbers
            if pdef["type"] in ("int", "float"):
                min_val = pdef.get("min")
                max_val = pdef.get("max")
                if min_val is not None and converted < min_val:
                    raise ValueError(
                        f"Parameter '{pname}' value {converted} is less than minimum {min_val}"
                    )
                if max_val is not None and converted > max_val:
                    raise ValueError(
                        f"Parameter '{pname}' value {converted} is greater than maximum {max_val}"
                    )

            result[pname] = converted

    # Check for unknown params in input
    for pname in params:
        if pname not in declared_params:
            raise ValueError(f"Unknown parameter for suite '{name}': {pname}")

    return result


def parse_param_args(pairs: list[str]) -> dict:
    """Turn a list of 'key=value' strings into a dictionary.

    Args:
        pairs: List of strings like ["long_drop=60", "x=true"].

    Returns:
        Dictionary mapping keys to string values.

    Raises:
        ValueError: If any item does not contain an '=' character.
    """
    result: dict[str, str] = {}
    for pair in pairs:
        if "=" not in pair:
            raise ValueError(f"Invalid parameter format (missing '='): {pair!r}")
        key, value = pair.split("=", 1)
        result[key] = value
    return result
