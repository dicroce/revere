"""Which release is tested from which older one, on which of GitHub's machines, and where the packages come from.

    python -m revere_harness.release.versions jobs --system linux --what updates --new v1.0.0
    python -m revere_harness.release.versions get --kind deb --version v0.0.58 --dir downloads

The older releases are in from_versions.toml. Needs nothing but Python 3.11 and, for `get`, the gh command.
"""
from __future__ import annotations

import argparse
import dataclasses
import hashlib
import json
import pathlib
import re
import subprocess
import sys
import tempfile
import tomllib

TABLE = pathlib.Path(__file__).with_name("from_versions.toml")
WHAT = ("probe", "all", "updates")


@dataclasses.dataclass(frozen=True)
class Kind:
    """One of Revere's packages."""
    system: str
    ending: str                 # revere-v1.2.3<ending>
    machine: str                # GitHub's name for the machine it's tested on
    more: tuple[str, ...]       # and further ones, for the releases with test = "full"
    parts: tuple[str, ...]      # what "all" runs
    more_parts: tuple[str, ...] = ()
    artifact: str = ""          # what a build run that publishes nothing calls the package's folder


_HERE = ("view", "update")
KINDS = {
    # windows-2025 is Windows Server on x64. windows-11-arm is Windows 11, where our x64 programs are translated: it shows the
    # installer, the windows and the files, not the speed. It has one session at a time, and one account is enough to see there.
    "windows": Kind("windows", "-windows-app-setup.exe", "windows-2025", ("windows-11-arm",), (*_HERE, "settings", "account", "signin", "uninstall", "reconnect", "switch"), (*_HERE, "uninstall"), artifact="windows-installers"),
    "deb": Kind("linux", "-linux-amd64.deb", "ubuntu-24.04", (), _HERE, artifact="linux-assets"),
    # Built for the Raspberry Pi's Debian 12.
    "deb_arm": Kind("linux", "-linux-arm64.deb", "ubuntu-24.04-arm", (), _HERE, artifact="linux-arm64-assets"),
    "appimage": Kind("linux", "-linux-app.AppImage", "ubuntu-24.04", (), _HERE, artifact="linux-assets"),
    "mac": Kind("mac", "-macos-app.dmg", "macos-15", ("macos-26",), (*_HERE, "denied"), (*_HERE, "denied"), artifact="macos-assets-arm64"),
    "mac_intel": Kind("mac", "-macos-intel-app.dmg", "macos-15-intel", (), (*_HERE, "denied"), artifact="macos-assets-x86_64"),
}


def table(path: pathlib.Path = TABLE) -> list[dict]:
    """The older releases, the newest first."""
    return tomllib.loads(path.read_text(encoding="utf-8"))["from"]


def release(text: str) -> str:
    """'v1.2.3' or '1.2.3' as '1.2.3'."""
    if not re.fullmatch(r"v?\d+\.\d+\.\d+", text):
        raise ValueError(f"not a release (v1.2.3): {text}")
    return text.removeprefix("v")


def jobs(systems: list[str], what: str, new: str, first: str = "") -> list[dict]:
    """What to run: each a machine, a package, a part and the versions. `new` may also be the ID of a run that built it."""
    old = table()
    first = release(first) if first else old[0]["version"]
    out = []

    def add(machine: str, kind: str, part: str, begin: str) -> None:
        # Only an update begins with an older release. The other parts are about the version to test alone.
        updates = part in ("update", "account")
        out.append({"os": machine, "kind": kind, "part": part, "first": begin if updates else new, "new": new if updates else "",
                    "name": f"{part} from {begin}" if updates else part})

    for name, kind in KINDS.items():
        if kind.system not in systems:
            continue
        if what == "probe":
            for machine in (kind.machine, *kind.more):
                add(machine, name, "probe", first)
        elif what == "all":
            if not any(e["version"] == first and name in e for e in old):
                raise ValueError(f"{first} isn't in {TABLE.name} for {name}")
            for part in kind.parts:
                add(kind.machine, name, part, first)
            for machine in kind.more:
                for part in kind.more_parts:
                    add(machine, name, part, first)
        else:
            for entry in old:
                if name in entry:
                    for machine in (kind.machine, *(kind.more if entry["test"] == "full" else ())):
                        add(machine, name, "update", entry["version"])
    return out


def published(version: str, name: str) -> str:
    """The checksum that the release page gives for a file."""
    page = subprocess.run(["gh", "api", f"repos/{{owner}}/{{repo}}/releases/tags/v{version}"], check=True, stdout=subprocess.PIPE, text=True).stdout
    said = next((a.get("digest") or "" for a in json.loads(page)["assets"] if a["name"] == name), "")
    if not re.fullmatch(r"sha256:[0-9a-f]{64}", said):
        raise ValueError(f"the release page has no checksum for {name}")
    return said.removeprefix("sha256:")


def check(file: pathlib.Path, kind: str, version: str) -> str:
    """Compare a release's package with the release page, and with the table if it's there: that one can't change with the page."""
    digest = hashlib.sha256(file.read_bytes()).hexdigest()
    listed = next((e.get(kind) for e in table() if e["version"] == version), None)
    for where, wanted in (("the release page", published(version, file.name)), (TABLE.name, listed)):
        if wanted and digest != wanted:
            raise ValueError(f"{file.name} has the checksum {digest} instead of {wanted} ({where})")
    return digest


def get(kind: str, version: str, folder: pathlib.Path) -> pathlib.Path:
    """Download a release's package, or for a number the one that run of its "Build & Release" workflow made."""
    ending = KINDS[kind].ending
    if version.isdigit():
        # By itself: the package it updates from may already lie in the folder, under the same ending.
        with tempfile.TemporaryDirectory(dir=folder) as alone:
            subprocess.run(["gh", "run", "download", version, "--name", KINDS[kind].artifact, "--dir", alone], check=True, stdout=sys.stderr)
            found = sorted(pathlib.Path(alone).glob(f"revere-v*{ending}"))
            if len(found) != 1:
                raise ValueError(f"expected one package from the run, found {len(found)}")
            file = folder / found[0].name
            if file.exists():
                raise ValueError(f"{file.name} is there already")
            found[0].rename(file)
        # Nothing is published yet, so there's nothing to compare with.
        digest = hashlib.sha256(file.read_bytes()).hexdigest()
    else:
        version = release(version)
        file = folder / f"revere-v{version}{ending}"
        subprocess.run(["gh", "release", "download", f"v{version}", "--pattern", file.name, "--dir", str(folder)], check=True, stdout=sys.stderr)
        digest = check(file, kind, version)
    print(f"{file.name}  sha256 {digest}", file=sys.stderr)
    return file


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="What the release test runs, and on what")
    commands = parser.add_subparsers(dest="command", required=True)
    plan = commands.add_parser("jobs", help="print the list of runs as JSON")
    plan.add_argument("--system", action="append", required=True, choices=sorted({k.system for k in KINDS.values()}))
    plan.add_argument("--what", required=True, choices=WHAT)
    plan.add_argument("--new", required=True)
    plan.add_argument("--first", default="")
    fetch = commands.add_parser("get", help="download a package and print where it is")
    fetch.add_argument("--kind", required=True, choices=sorted(KINDS))
    fetch.add_argument("--version", required=True)
    fetch.add_argument("--dir", required=True, type=pathlib.Path)
    args = parser.parse_args(argv)
    try:
        if args.command == "jobs":
            print(json.dumps(jobs(args.system, args.what, args.new if args.new.isdigit() else release(args.new), args.first)))
        else:
            args.dir.mkdir(parents=True, exist_ok=True)
            print(get(args.kind, args.version, args.dir))
    except (ValueError, subprocess.CalledProcessError) as error:
        print(f"error: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
