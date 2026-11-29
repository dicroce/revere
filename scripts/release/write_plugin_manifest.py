#!/usr/bin/env python3
"""Copies a built system plugin out as a release asset and writes its manifest.

The release workflows run this in their build jobs, after any step that changes
the plugin's bytes (on macOS: install_name_tool and the ad-hoc codesign), so the
manifest describes exactly the file users install. The workflow's sign job then
signs the manifest (project-planning docs/IN_APP_PLUGIN_INSTALL.md, section 2a),
and revere checks both before loading the plugin (libs/r_vss/r_plugin_manifest.h).

    write_plugin_manifest.py --plugin build/system_plugins/revere_cloud_system_plugin.so \
        --version 0.0.41 --platform linux --arch x86_64 --asset-platform linux \
        --out dist

writes dist/revere-v0.0.41-linux-cloud-plugin.so and its manifest,
dist/revere-v0.0.41-linux-cloud-plugin.so.json:

    {"format":1,"platform":"linux","arch":"x86_64","revere_version":"0.0.41",
     "file":"revere_cloud_system_plugin.so","size":...,"sha256":"...","plugin_api":"1.0"}

"file" is the name the plugin is installed under (the built file's name), not
the asset's: revere checks it against the file it's about to load. "plugin_api"
is the plugin interface, "<major>.<minor>": R_SYSTEM_PLUGIN_API_MAJOR and _MINOR,
read from libs/r_vss/include/r_vss/r_system_plugin.h in this checkout (the one the
plugin was built against). revere refuses a plugin for another major, or a later
minor, before opening it.

With --setup, the plugin's setup declaration (its repo's setup.json: {"setup_api",
"setup"}, libs/r_vss/include/r_vss/r_plugin_setup.h) goes into the manifest, beside
"plugin_api", so it's signed with the plugin. This checks its shape: the two keys
and no others, a setup_api of "<major>.<minor>", and for major 1 the settings and
actions as lists, each with a lower-case id (one id once, across both), a scope,
a name, and a setting's type. revere checks the rest when it loads the plugin,
and refuses a plugin whose setup doesn't parse, so a new declaration is tried
in a build before it's tagged. The manifest stays within the 64 KB revere reads.

A plugin whose catalog entry (plugin_catalog_entries.json, matched by --asset) is
held gets nothing written: no asset and no manifest, so nothing of it is signed or
uploaded. Its build still runs, so it's still checked that it builds.
"""

import argparse
import hashlib
import json
import os
import re
import shutil
import sys

PLATFORMS = {"windows": ".dll", "macos": ".dylib", "linux": ".so"}
ARCHES = {"x86_64", "arm64"}
MAX_MANIFEST_BYTES = 64 * 1024   # r_plugin_manifest.cpp's: a bigger manifest isn't read
SETUP_ID = re.compile(r"[a-z0-9_]{1,64}")
SETUP_API = re.compile(r"([1-9][0-9]{0,4})\.(0|[1-9][0-9]{0,4})")
ENTRIES = os.path.join(os.path.dirname(os.path.abspath(__file__)), "plugin_catalog_entries.json")
API_HEADER = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..",
                          "libs", "r_vss", "include", "r_vss", "r_system_plugin.h")


def plugin_api_version(header):
    """The plugin interface, "<major>.<minor>", as the header defines it."""
    text = open(header).read()
    parts = []
    for name in ("MAJOR", "MINOR"):
        found = re.findall(r"^#define R_SYSTEM_PLUGIN_API_%s ([0-9]+)\s*$" % name, text, re.M)
        if len(found) != 1 or int(found[0]) > 0xFFFF:
            sys.exit(f"error: no single R_SYSTEM_PLUGIN_API_{name} in {header}")
        parts.append(int(found[0]))
    if parts[0] < 1:
        sys.exit(f"error: R_SYSTEM_PLUGIN_API_MAJOR is 0 in {header}")
    return f"{parts[0]}.{parts[1]}"


def read_setup(path):
    """The declaration's "setup_api" and "setup", checked for shape; exits with why when it isn't one."""
    def bad(why):
        sys.exit(f"error: {path}: {why}")
    def no_constant(name):
        # NaN and Infinity aren't JSON: revere's parser refuses them, and so the manifest, at load.
        raise ValueError(f"{name} isn't a JSON number")
    try:
        with open(path, "rb") as f:
            d = json.loads(f.read().decode("utf-8"), parse_constant=no_constant)
    except (OSError, ValueError) as e:
        bad(f"isn't a JSON file ({e})")
    if not isinstance(d, dict) or set(d) != {"setup_api", "setup"}:
        bad('is an object with "setup_api" and "setup", and nothing else')
    api, setup = d["setup_api"], d["setup"]
    m = SETUP_API.fullmatch(api) if isinstance(api, str) else None
    if not m or int(m.group(1)) > 0xFFFF or int(m.group(2)) > 0xFFFF:
        bad(f'setup_api {api!r} isn\'t "<major>.<minor>"')
    if not isinstance(setup, dict):
        bad("setup isn't an object")
    if int(m.group(1)) != 1:
        return api, setup   # another major: revere keeps it and reads none of it
    unknown = set(setup) - {"settings", "actions", "status"}
    if unknown and int(m.group(2)) == 0:
        bad(f"setup has keys setup_api 1.0 doesn't have: {sorted(unknown)}")
    ids = set()
    for kind in ("settings", "actions"):
        items = setup.get(kind, [])
        if not isinstance(items, list):
            bad(f"setup's {kind} isn't a list")
        for i, item in enumerate(items):
            where = f"{kind}[{i}]"
            if not isinstance(item, dict):
                bad(f"{where} isn't an object")
            ident = item.get("id")
            if not isinstance(ident, str) or not SETUP_ID.fullmatch(ident):
                bad(f"{where}'s id isn't lower-case letters, digits and _")
            if ident in ids:
                bad(f"the id {ident!r} is used twice")
            ids.add(ident)
            if item.get("scope") not in ("plugin", "camera"):
                bad(f"{ident}'s scope isn't plugin or camera")
            if not isinstance(item.get("name"), str) or not item["name"]:
                bad(f"{ident} has no name")
            if kind == "settings" and not isinstance(item.get("type"), str):
                bad(f"{ident} has no type")
    return api, setup


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--plugin", required=True, help="the built plugin file")
    p.add_argument("--version", required=True, help="the revere version it's for, as revere_version() reports it (no leading v)")
    p.add_argument("--platform", required=True, choices=sorted(PLATFORMS))
    p.add_argument("--arch", required=True, choices=sorted(ARCHES))
    p.add_argument("--asset-platform", required=True,
                   help="the platform part of the asset names: windows, macos, macos-intel, linux, linux-arm64")
    p.add_argument("--asset", default="cloud",
                   help="the plugin's part of the asset names: revere-v0.0.41-linux-<asset>-plugin.so (default: cloud)")
    p.add_argument("--out", required=True, help="folder to write the asset and manifest into")
    p.add_argument("--setup", help="the plugin's setup declaration (its setup.json), put into the manifest")
    p.add_argument("--entries", default=ENTRIES,
                   help="the catalog entries file, for whether this plugin is held (default: plugin_catalog_entries.json beside this script)")
    a = p.parse_args()

    version = a.version[1:] if a.version.startswith("v") else a.version
    if not version or re.search(r"[^0-9A-Za-z.\-]", version):
        sys.exit(f"error: unexpected version {a.version!r}")
    if not re.fullmatch(r"[a-z0-9\-]+", a.asset_platform):
        sys.exit(f"error: unexpected asset platform {a.asset_platform!r}")

    if not re.fullmatch(r"[a-z0-9]+", a.asset):
        sys.exit(f"error: unexpected asset name {a.asset!r}")

    ext = PLATFORMS[a.platform]
    file_name = os.path.basename(a.plugin)
    if not file_name.endswith(ext):
        sys.exit(f"error: {file_name} isn't a {ext} file, as a {a.platform} plugin must be")

    data = open(a.plugin, "rb").read()
    setup = read_setup(a.setup) if a.setup else None

    entries = json.load(open(a.entries)).get("plugins", [])
    held = [e for e in entries if e.get("type") == "plugin" and e.get("asset") == a.asset and e.get("held")]
    if held:
        print(f"{held[0].get('id')} is held: {file_name} was built, and nothing is written for it")
        return
    manifest = {
        "format": 1,
        "platform": a.platform,
        "arch": a.arch,
        "revere_version": version,
        "file": file_name,
        "size": len(data),
        "sha256": hashlib.sha256(data).hexdigest(),
        "plugin_api": plugin_api_version(API_HEADER),
    }
    if setup:
        manifest["setup_api"], manifest["setup"] = setup
    # Compact and with no trailing newline: these exact bytes are what's signed.
    body = json.dumps(manifest, separators=(",", ":"), allow_nan=False).encode("utf-8")
    if len(body) > MAX_MANIFEST_BYTES:
        sys.exit(f"error: the manifest is {len(body)} bytes, more than the {MAX_MANIFEST_BYTES} revere reads")

    os.makedirs(a.out, exist_ok=True)
    asset = os.path.join(a.out, f"revere-v{version}-{a.asset_platform}-{a.asset}-plugin{ext}")
    shutil.copyfile(a.plugin, asset)
    with open(asset + ".json", "wb") as f:
        f.write(body)

    print(f"{asset}: {manifest['size']} bytes, sha256 {manifest['sha256']}")
    print(f"{asset}.json: {json.dumps(manifest)}")


if __name__ == "__main__":
    main()
