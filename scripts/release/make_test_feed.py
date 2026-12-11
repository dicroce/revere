#!/usr/bin/env python3
"""Make a local release feed from a dev build's plugins, signed with a test key, to try the plugin store
(and anything else that reads a release) without publishing a release.

    openssl ecparam -name prime256v1 -genkey -noout -out test_key.pem
    python3 scripts/release/make_test_feed.py --plugins-dir build/system_plugins --key test_key.pem --out feed \\
        --platform linux --arch x86_64 --asset-platform linux --setup mqtt=../revere_mqtt/setup.json
    python3 -m http.server 8901 --bind 127.0.0.1 --directory feed
    REVERE_RELEASE_FEED_URL=http://127.0.0.1:8901 REVERE_RELEASE_FEED_TEST_KEY=feed/test_key.pub.pem <revere>

It writes feed/v<version>/ (each plugin found, its manifest, the catalog, and a .sig beside each manifest and the
catalog), feed/releases (the list of releases, in GitHub's shape) and feed/test_key.pub.pem. Every entry of
plugin_catalog_entries.json is listed, held or not. The version is this checkout's release (git describe, without
its dev suffix) unless --version says. Only a build that doesn't require signed plugins trusts the test key.
"""
import argparse
import json
import os
import re
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from write_plugin_manifest import PLATFORMS, ARCHES, ENTRIES  # noqa: E402


def release_version():
    """This checkout's release: v0.0.58-46-g9085d0f5 is 0.0.58."""
    d = subprocess.run(["git", "-C", HERE, "describe", "--tags", "--match", "v[0-9]*"], capture_output=True,
                       text=True, check=True).stdout.strip()
    m = re.match(r"^v(\d+\.\d+\.\d+)", d)
    if not m:
        sys.exit(f"git describe gave {d!r}: pass --version")
    return m.group(1)


def run(*args):
    r = subprocess.run([sys.executable, *args], capture_output=True, text=True)
    if r.returncode != 0:
        sys.exit(r.stderr or r.stdout)
    return r.stdout


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--plugins-dir", required=True, help="where the build put the plugins (<build>/system_plugins)")
    p.add_argument("--key", required=True, help="the test key's private key (PEM, EC P-256); never a release key")
    p.add_argument("--out", required=True, help="the feed folder to write")
    p.add_argument("--platform", required=True, choices=sorted(PLATFORMS))
    p.add_argument("--arch", required=True, choices=sorted(ARCHES))
    p.add_argument("--asset-platform", required=True, help="linux, linux-arm64, macos, macos-intel or windows")
    p.add_argument("--version", help="the release to write (default: this checkout's, from git describe)")
    p.add_argument("--setup", action="append", default=[], metavar="ASSET=PATH",
                   help="a plugin's setup.json, by asset (e.g. mqtt=../revere_mqtt/setup.json); repeatable")
    a = p.parse_args()

    version = a.version or release_version()
    setups = dict(s.split("=", 1) for s in a.setup)
    ext = PLATFORMS[a.platform]
    rel = os.path.join(a.out, "v" + version)
    os.makedirs(rel, exist_ok=True)

    with open(ENTRIES) as f:
        entries = json.load(f)
    for e in entries["plugins"]:
        e.pop("held", None)
    with tempfile.TemporaryDirectory() as tmp:
        unheld = os.path.join(tmp, "entries.json")
        with open(unheld, "w") as f:
            json.dump(entries, f)

        found = []
        for e in entries["plugins"]:
            if e.get("type") != "plugin":
                continue
            plugin = os.path.join(a.plugins_dir, e["file"] + ext)
            if not os.path.isfile(plugin):
                print(f"{e['id']}: not built ({plugin}), left out")
                continue
            args = ["--plugin", plugin, "--version", version, "--platform", a.platform, "--arch", a.arch,
                    "--asset-platform", a.asset_platform, "--asset", e["asset"], "--out", rel, "--entries", unheld]
            if e["asset"] in setups:
                args += ["--setup", setups[e["asset"]]]
            run(os.path.join(HERE, "write_plugin_manifest.py"), *args)
            found.append(e["id"])
        if not found:
            sys.exit(f"no plugins found in {a.plugins_dir}")
        run(os.path.join(HERE, "write_plugin_catalog.py"), "--dir", rel, "--version", version, "--platform",
            a.platform, "--arch", a.arch, "--asset-platform", a.asset_platform, "--entries", unheld)

    pub = os.path.join(a.out, "test_key.pub.pem")
    subprocess.run(["openssl", "pkey", "-in", a.key, "-pubout", "-out", pub], check=True)
    for name in sorted(os.listdir(rel)):
        if name.endswith(".json"):
            path = os.path.join(rel, name)
            subprocess.run(["openssl", "dgst", "-sha256", "-sign", a.key, "-out", path + ".sig", path], check=True)
            subprocess.run(["openssl", "dgst", "-sha256", "-verify", pub, "-signature", path + ".sig", path],
                           check=True, capture_output=True)

    assets = sorted(os.listdir(rel))
    with open(os.path.join(a.out, "releases"), "w") as f:
        json.dump([{"tag_name": "v" + version, "draft": False, "prerelease": False,
                    "assets": [{"name": n} for n in assets]}], f)
    print(f"feed for v{version}: {', '.join(found)}; {len(assets)} files in {rel}")
    print(f"REVERE_RELEASE_FEED_URL=http://127.0.0.1:<port> REVERE_RELEASE_FEED_TEST_KEY={os.path.abspath(pub)}")


if __name__ == "__main__":
    main()
