#!/usr/bin/env python3
"""Writes a release's update manifest, for Revere's self-update (exploratory).

Revere's self-update (libs/r_vss/include/r_vss/r_self_update.h, off unless
REVERE_SELF_UPDATE=1) reads the newest release's manifest for its platform and
arch, checks the signature, and installs an asset only if its size and sha256
match what's here. Run after the installers are built and named as they ship;
the workflow's sign job then signs the manifest like a plugin manifest.

    write_update_manifest.py --version 0.0.60 --platform linux --arch x86_64 \
        --asset appimage=dist/revere-v0.0.60-linux-x86_64.AppImage \
        --min-from-version 0.0.50 --notes-url https://github.com/dicroce/revere/releases/tag/v0.0.60 \
        --out dist

writes dist/revere-v0.0.60-linux-x86_64-update.json:

    {"format":1,"version":"0.0.60","platform":"linux","arch":"x86_64",
     "min_from_version":"0.0.50","notes_url":"https://...","held":false,
     "assets":[{"kind":"appimage","file":"revere-v0.0.60-linux-x86_64.AppImage",
                "size":...,"sha256":"..."}]}

--held writes the manifest with "held": true, so revere offers nothing from this
release without it being unpublished.
"""

import argparse
import hashlib
import json
import os
import re
import sys

PLATFORMS = {"windows", "macos", "linux"}
ARCHES = {"x86_64", "arm64"}
KINDS = {"appimage", "windows-app-setup", "windows-cloud-setup", "dmg", "deb"}
VERSION = re.compile(r"(0|[1-9][0-9]{0,5})\.(0|[1-9][0-9]{0,5})\.(0|[1-9][0-9]{0,5})")
MAX_MANIFEST_BYTES = 64 * 1024   # r_self_update.cpp's: a bigger manifest isn't read


def fail(message):
    sys.exit(f"error: {message}")


def version_key(v):
    return tuple(int(x) for x in v.split("."))


def manifest_name(version, platform, arch):
    """The same name as r_vss::update_manifest_name()."""
    return f"revere-v{version}-{platform}-{arch}-update.json"


def sha256_of(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1024 * 1024), b""):
            h.update(chunk)
    return h.hexdigest()


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--version", required=True, help="the release version, x.y.z (no leading v)")
    p.add_argument("--platform", required=True, choices=sorted(PLATFORMS))
    p.add_argument("--arch", required=True, choices=sorted(ARCHES))
    p.add_argument("--asset", action="append", default=[], metavar="KIND=PATH",
                   help=f"an installer this release ships, by kind ({', '.join(sorted(KINDS))}); repeat for each")
    p.add_argument("--min-from-version", default="", help="the oldest version that may update to this one (default: any)")
    p.add_argument("--notes-url", default="", help="the release notes, an https URL")
    p.add_argument("--held", action="store_true", help="offer nothing from this release")
    p.add_argument("--out", required=True, help="the folder to write the manifest into")
    a = p.parse_args()

    if not VERSION.fullmatch(a.version):
        fail(f"--version {a.version!r} isn't x.y.z")
    if a.min_from_version:
        if not VERSION.fullmatch(a.min_from_version):
            fail(f"--min-from-version {a.min_from_version!r} isn't x.y.z")
        if version_key(a.min_from_version) > version_key(a.version):
            fail(f"--min-from-version {a.min_from_version} is newer than --version {a.version}")
    if a.notes_url and not a.notes_url.startswith("https://"):
        fail("--notes-url isn't an https URL")
    if not a.asset:
        fail("no --asset given")

    assets = []
    kinds = set()
    for spec in a.asset:
        kind, sep, path = spec.partition("=")
        if not sep or not path:
            fail(f"--asset {spec!r} isn't KIND=PATH")
        if kind not in KINDS:
            fail(f"--asset kind {kind!r} isn't one of {sorted(KINDS)}")
        if kind in kinds:
            fail(f"--asset kind {kind!r} is given twice")
        kinds.add(kind)
        if not os.path.isfile(path):
            fail(f"{path} isn't a file")
        name = os.path.basename(path)
        if f"v{a.version}" not in name:
            fail(f"{name} isn't named for version {a.version}: the manifest lists files as they're published")
        assets.append({"kind": kind, "file": name, "size": os.path.getsize(path), "sha256": sha256_of(path)})

    manifest = {
        "format": 1,
        "version": a.version,
        "platform": a.platform,
        "arch": a.arch,
        "min_from_version": a.min_from_version,
        "notes_url": a.notes_url,
        "held": a.held,
        "assets": assets,
    }
    # These exact bytes are what's signed.
    text = json.dumps(manifest, separators=(",", ":"))
    if len(text.encode("utf-8")) > MAX_MANIFEST_BYTES:
        fail("the manifest is bigger than revere reads")
    os.makedirs(a.out, exist_ok=True)
    out = os.path.join(a.out, manifest_name(a.version, a.platform, a.arch))
    with open(out, "w", encoding="utf-8") as f:
        f.write(text)
    print(out)


if __name__ == "__main__":
    main()
