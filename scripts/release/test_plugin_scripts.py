#!/usr/bin/env python3
"""Tests for write_plugin_manifest.py, write_plugin_catalog.py and make_test_feed.py:
python3 -m unittest scripts/release/test_plugin_scripts.py"""

import json
import shutil
import os
import subprocess
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
MANIFEST = os.path.join(HERE, "write_plugin_manifest.py")
CATALOG = os.path.join(HERE, "write_plugin_catalog.py")
TEST_FEED = os.path.join(HERE, "make_test_feed.py")


def run(script, *args):
    return subprocess.run([sys.executable, script, *args], capture_output=True, text=True)


class PluginScripts(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.build = os.path.join(self.tmp.name, "build")
        self.out = os.path.join(self.tmp.name, "out")
        os.makedirs(self.build)

    def plugin(self, name, asset, platform="linux", arch="x86_64", asset_platform="linux", version="0.0.41", entries=None):
        path = os.path.join(self.build, name)
        with open(path, "wb") as f:
            f.write(b"plugin " + name.encode())
        r = run(MANIFEST, "--plugin", path, "--version", version, "--platform", platform, "--arch", arch,
                "--asset-platform", asset_platform, "--asset", asset, "--out", self.out,
                "--entries", entries or self.entries_without_held())
        self.assertEqual(r.returncode, 0, r.stderr)
        return r

    def catalog(self, *extra, platform="linux", arch="x86_64", asset_platform="linux", version="0.0.41"):
        return run(CATALOG, "--dir", self.out, "--version", version, "--platform", platform, "--arch", arch,
                   "--asset-platform", asset_platform, *extra)

    def read(self, asset_platform="linux", version="0.0.41"):
        with open(os.path.join(self.out, f"revere-v{version}-{asset_platform}-plugins.json"), "rb") as f:
            raw = f.read()
        return raw, json.loads(raw)

    def test_manifest_asset_name(self):
        self.plugin("revere_cloud_system_plugin.so", "cloud")
        self.plugin("revere_homekit_system_plugin.so", "homekit")
        self.assertEqual(sorted(os.listdir(self.out)), [
            "revere-v0.0.41-linux-cloud-plugin.so", "revere-v0.0.41-linux-cloud-plugin.so.json",
            "revere-v0.0.41-linux-homekit-plugin.so", "revere-v0.0.41-linux-homekit-plugin.so.json"])
        r = run(MANIFEST, "--plugin", os.path.join(self.build, "revere_cloud_system_plugin.so"), "--version", "0.0.41",
                "--platform", "linux", "--arch", "x86_64", "--asset-platform", "linux", "--asset", "../x", "--out", self.out)
        self.assertNotEqual(r.returncode, 0)

    def test_catalog_lists_what_the_release_ships(self):
        self.plugin("revere_cloud_system_plugin.so", "cloud")
        r = self.catalog()
        self.assertEqual(r.returncode, 0, r.stderr)
        raw, c = self.read()
        # Compact, no trailing newline: these bytes are what's signed.
        self.assertEqual(raw, json.dumps(c, separators=(",", ":")).encode())
        self.assertEqual((c["format"], c["platform"], c["arch"], c["revere_version"]), (1, "linux", "x86_64", "0.0.41"))
        # Apple Home isn't in the release, so it isn't offered.
        self.assertEqual([e["id"] for e in c["plugins"]], ["revere_cloud"])
        e = c["plugins"][0]
        self.assertEqual(e["type"], "plugin")
        self.assertEqual(e["source"], "closed")
        self.assertEqual(e["terms_version"], 1)
        self.assertEqual(e["file"], "revere_cloud_system_plugin.so")
        self.assertEqual(e["plugin"], "revere-v0.0.41-linux-cloud-plugin.so")
        self.assertEqual(e["manifest"], "revere-v0.0.41-linux-cloud-plugin.so.json")
        self.assertEqual(e["signature"], "revere-v0.0.41-linux-cloud-plugin.so.json.sig")

    def test_catalog_lists_the_data_a_plugin_keeps(self):
        self.plugin("revere_cloud_system_plugin.so", "cloud")
        r = self.catalog()
        self.assertEqual(r.returncode, 0, r.stderr)
        _, c = self.read()
        self.assertEqual(c["plugins"][0]["data"], ["config/revere_cloud_cfg.json"])

    def test_catalog_refuses_data_outside_the_data_folder(self):
        self.plugin("revere_cloud_system_plugin.so", "cloud")
        for bad in (["../x"], ["/etc"], ["a/../b"], ["a\\b"], "homekit", ["x"] * 9, [3], ["homekit"], ["video"], ["config"], ["config/other.json"], ["revere_cloud/a."], ["revere_cloud/a "]):
            with open(os.path.join(HERE, "plugin_catalog_entries.json")) as f:
                entries = json.load(f)
            entries["plugins"][0]["data"] = bad
            path = os.path.join(self.tmp.name, "bad_entries.json")
            with open(path, "w") as f:
                json.dump(entries, f)
            r = self.catalog("--entries", path)
            self.assertNotEqual(r.returncode, 0, bad)

    def entries_without_held(self):
        with open(os.path.join(HERE, "plugin_catalog_entries.json")) as f:
            entries = json.load(f)
        for entry in entries["plugins"]:
            entry.pop("held", None)
        path = os.path.join(self.tmp.name, "entries.json")
        with open(path, "w") as f:
            json.dump(entries, f)
        return path

    def test_a_held_plugin_gets_no_asset_or_manifest(self):
        # Built, but nothing of it is written, so nothing is signed or uploaded.
        held = os.path.join(HERE, "plugin_catalog_entries.json")
        self.plugin("revere_cloud_system_plugin.so", "cloud", entries=held)
        r = self.plugin("revere_homekit_system_plugin.so", "homekit", entries=held)
        self.assertIn("revere_homekit is held", r.stdout)
        self.assertEqual(sorted(os.listdir(self.out)), [
            "revere-v0.0.41-linux-cloud-plugin.so", "revere-v0.0.41-linux-cloud-plugin.so.json"])
        # By default it reads the entries beside it, where Apple Home is held.
        path = os.path.join(self.build, "revere_homekit_system_plugin.so")
        r = run(MANIFEST, "--plugin", path, "--version", "0.0.41", "--platform", "linux", "--arch", "x86_64",
                "--asset-platform", "linux", "--asset", "homekit", "--out", self.out)
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertFalse(any("homekit" in n for n in os.listdir(self.out)))
        # A plugin that wasn't built still fails.
        r = run(MANIFEST, "--plugin", os.path.join(self.build, "missing.so"), "--version", "0.0.41", "--platform", "linux",
                "--arch", "x86_64", "--asset-platform", "linux", "--asset", "homekit", "--out", self.out, "--entries", held)
        self.assertNotEqual(r.returncode, 0)

    def test_catalog_holds_homekit_back(self):
        # Even if a held plugin's asset is there, the catalog leaves it out.
        self.plugin("revere_cloud_system_plugin.so", "cloud")
        self.plugin("revere_homekit_system_plugin.so", "homekit")
        r = self.catalog()
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn("revere_homekit: held", r.stdout)
        _, c = self.read()
        self.assertEqual([e["id"] for e in c["plugins"]], ["revere_cloud"])
        self.assertNotIn("homekit", json.dumps(c))

    def test_catalog_holds_mqtt_back(self):
        # MQTT is built and checked with every release, and held out of the catalog like Apple Home.
        self.plugin("revere_cloud_system_plugin.so", "cloud")
        self.plugin("revere_mqtt_system_plugin.so", "mqtt")
        r = self.catalog()
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn("revere_mqtt: held", r.stdout)
        _, c = self.read()
        self.assertEqual([e["id"] for e in c["plugins"]], ["revere_cloud"])
        self.assertNotIn("mqtt", json.dumps(c))

    def test_catalog_lists_mqtt_once_it_ships(self):
        self.plugin("revere_cloud_system_plugin.so", "cloud")
        self.plugin("revere_mqtt_system_plugin.so", "mqtt")
        self.assertEqual(self.catalog("--entries", self.entries_without_held()).returncode, 0)
        _, c = self.read()
        mqtt = next(e for e in c["plugins"] if e["id"] == "revere_mqtt")
        self.assertEqual(mqtt["file"], "revere_mqtt_system_plugin.so")
        self.assertEqual(mqtt["plugin"], "revere-v0.0.41-linux-mqtt-plugin.so")
        self.assertEqual(mqtt["data"], ["revere_mqtt"])

    def test_a_held_plugin_is_still_checked(self):
        self.plugin("revere_cloud_system_plugin.so", "cloud")
        self.plugin("renamed_system_plugin.so", "homekit")
        r = self.catalog()
        self.assertNotEqual(r.returncode, 0)
        self.assertIn("installs as", r.stderr)

    def test_held_must_be_true_or_false(self):
        os.makedirs(self.out)
        path = os.path.join(self.tmp.name, "entries.json")
        for held in ("yes", 1, None):
            json.dump({"format": 1, "plugins": [{"id": "site", "type": "link", "name": "Site", "description": "d",
                                                 "url": "https://example.test/x", "held": held}]}, open(path, "w"))
            self.assertNotEqual(self.catalog("--entries", path).returncode, 0, held)
        json.dump({"format": 1, "plugins": [{"id": "site", "type": "link", "name": "Site", "description": "d",
                                             "url": "https://example.test/x", "held": True}]}, open(path, "w"))
        self.assertEqual(self.catalog("--entries", path).returncode, 0)
        self.assertEqual(self.read()[1]["plugins"], [])

    def test_catalog_lists_homekit_once_it_ships(self):
        self.plugin("revere_cloud_system_plugin.dylib", "cloud", "macos", "arm64", "macos")
        self.plugin("revere_homekit_system_plugin.dylib", "homekit", "macos", "arm64", "macos")
        r = self.catalog("--entries", self.entries_without_held(), platform="macos", arch="arm64", asset_platform="macos")
        self.assertEqual(r.returncode, 0, r.stderr)
        _, c = self.read("macos")
        self.assertEqual([e["id"] for e in c["plugins"]], ["revere_cloud", "revere_homekit"])
        self.assertTrue(c["plugins"][1]["beta"])
        self.assertNotIn("beta", c["plugins"][0])

    def test_catalog_per_platform_names(self):
        self.plugin("revere_cloud_system_plugin.so", "cloud", "linux", "arm64", "linux-arm64")
        self.assertEqual(self.catalog(arch="arm64", asset_platform="linux-arm64").returncode, 0)
        _, c = self.read("linux-arm64")
        self.assertEqual(c["plugins"][0]["plugin"], "revere-v0.0.41-linux-arm64-cloud-plugin.so")

    def test_catalog_with_no_plugins_is_still_a_catalog(self):
        os.makedirs(self.out)
        self.assertEqual(self.catalog().returncode, 0)
        self.assertEqual(self.read()[1]["plugins"], [])

    def test_catalog_refuses_a_manifest_for_another_build(self):
        self.plugin("revere_cloud_system_plugin.so", "cloud", version="0.0.40")
        os.rename(os.path.join(self.out, "revere-v0.0.40-linux-cloud-plugin.so"), os.path.join(self.out, "revere-v0.0.41-linux-cloud-plugin.so"))
        os.rename(os.path.join(self.out, "revere-v0.0.40-linux-cloud-plugin.so.json"), os.path.join(self.out, "revere-v0.0.41-linux-cloud-plugin.so.json"))
        r = self.catalog()
        self.assertNotEqual(r.returncode, 0)
        self.assertIn("revere_version", r.stderr)

    def test_catalog_refuses_another_file_name(self):
        self.plugin("renamed_system_plugin.so", "cloud")
        r = self.catalog()
        self.assertNotEqual(r.returncode, 0)
        self.assertIn("installs as", r.stderr)

    def test_bad_entries(self):
        os.makedirs(self.out)
        cases = [
            {"id": "Bad Id", "type": "link", "name": "x", "description": "x", "url": "https://example.test"},
            {"id": "a", "type": "link", "name": "x", "description": "x", "url": "http://example.test"},
            {"id": "a", "type": "theme", "name": "x", "description": "x"},
            {"id": "a", "type": "link", "name": "x", "description": "x", "url": "https://example.test", "terms_url": "https://example.test", "terms_version": 0},
            {"id": "a", "type": "plugin", "name": "x", "description": "x", "asset": "../x"},
        ]
        for entry in cases:
            path = os.path.join(self.tmp.name, "entries.json")
            json.dump({"format": 1, "plugins": [entry]}, open(path, "w"))
            r = self.catalog("--entries", path)
            self.assertNotEqual(r.returncode, 0, entry)

    def test_link_entries_are_always_listed(self):
        os.makedirs(self.out)
        path = os.path.join(self.tmp.name, "entries.json")
        json.dump({"format": 1, "plugins": [{"id": "site", "type": "link", "name": "Site", "description": "d", "url": "https://example.test/x"}]}, open(path, "w"))
        self.assertEqual(self.catalog("--entries", path).returncode, 0)
        self.assertEqual(self.read()[1]["plugins"][0]["url"], "https://example.test/x")


    # ---- --setup: the plugin's setup declaration, signed in its manifest

    SETUP = {"setup_api": "1.0", "setup": {
        "settings": [{"id": "broker", "scope": "plugin", "type": "text", "format": "url", "name": "Broker address", "remote": False},
                     {"id": "publish", "scope": "camera", "type": "switch", "name": "Publish this camera"}],
        "actions": [{"id": "test", "scope": "plugin", "name": "Send a test message"}],
        "status": {"rows": False, "summary": True}}}

    def setup_file(self, content, name="setup.json"):
        path = os.path.join(self.tmp.name, name)
        with open(path, "w", encoding="utf-8") as f:
            f.write(content if isinstance(content, str) else json.dumps(content))
        return path

    def manifest_with(self, setup_path, name="revere_mqtt_system_plugin.so", asset="mqtt"):
        path = os.path.join(self.build, name)
        with open(path, "wb") as f:
            f.write(b"plugin " + name.encode())
        return run(MANIFEST, "--plugin", path, "--version", "0.0.41", "--platform", "linux", "--arch", "x86_64",
                   "--asset-platform", "linux", "--asset", asset, "--out", self.out,
                   "--entries", self.entries_without_held(), *(["--setup", setup_path] if setup_path else []))

    def test_setup_goes_in_the_manifest_beside_plugin_api(self):
        r = self.manifest_with(self.setup_file(self.SETUP))
        self.assertEqual(r.returncode, 0, r.stderr)
        with open(os.path.join(self.out, "revere-v0.0.41-linux-mqtt-plugin.so.json"), "rb") as f:
            raw = f.read()
        m = json.loads(raw)
        self.assertEqual(m["setup_api"], "1.0")
        self.assertEqual(m["setup"], self.SETUP["setup"])
        keys = list(m)
        self.assertEqual(keys[keys.index("plugin_api") + 1:], ["setup_api", "setup"])
        # Compact, as every manifest is: these bytes are signed.
        self.assertNotIn(b"\n", raw)
        self.assertNotIn(b", ", raw)

    def test_without_setup_the_manifest_is_as_before(self):
        r = self.manifest_with(None)
        self.assertEqual(r.returncode, 0, r.stderr)
        with open(os.path.join(self.out, "revere-v0.0.41-linux-mqtt-plugin.so.json")) as f:
            m = json.load(f)
        self.assertNotIn("setup", m)
        self.assertNotIn("setup_api", m)

    def test_a_setup_that_isnt_one_is_refused_and_nothing_is_written(self):
        s1 = lambda **setup: {"setup_api": "1.0", "setup": setup}
        setting = lambda **kw: {"id": "a", "scope": "plugin", "type": "switch", "name": "A", **kw}
        cases = [
            "not json",
            [1],
            {"setup_api": "1.0"},
            {"setup": {}},
            {"setup_api": "1.0", "setup": {}, "extra": 1},
            {"setup_api": "1", "setup": {}},
            {"setup_api": "01.0", "setup": {}},
            {"setup_api": "1.0.0", "setup": {}},
            {"setup_api": 1.0, "setup": {}},
            {"setup_api": "70000.0", "setup": {}},
            {"setup_api": "1.0", "setup": []},
            s1(settings={}),
            s1(actions=[1]),
            s1(layout="tabs"),
            s1(settings=[setting(id="Big")]),
            s1(settings=[setting(id="a-b")]),
            s1(settings=[setting(id="a" * 65)]),
            s1(settings=[setting(), setting(name="B")]),
            s1(settings=[setting()], actions=[{"id": "a", "scope": "plugin", "name": "B"}]),
            s1(settings=[setting(scope="gateway")]),
            s1(settings=[setting(name="")]),
            s1(settings=[{"id": "a", "scope": "plugin", "name": "A"}]),
            s1(actions=[{"id": "a", "scope": "plugin"}]),
            # Not JSON numbers: revere would refuse the manifest at load.
            '{"setup_api": "1.0", "setup": {"settings": [{"id": "n", "scope": "plugin", "type": "number", "name": "N", "max": NaN}]}}',
            '{"setup_api": "1.0", "setup": {"settings": [{"id": "n", "scope": "plugin", "type": "number", "name": "N", "min": -Infinity}]}}',
            '{"setup_api": "1.0", "setup": {"later": Infinity}}',
        ]
        for i, case in enumerate(cases):
            r = self.manifest_with(self.setup_file(case, f"bad{i}.json"))
            self.assertNotEqual(r.returncode, 0, f"case {i}: {case!r}")
            self.assertIn("error:", r.stderr, f"case {i}")
            self.assertFalse(os.path.exists(self.out) and os.listdir(self.out), f"case {i} wrote {os.listdir(self.out) if os.path.exists(self.out) else []}")
        r = run(MANIFEST, "--plugin", os.path.join(self.build, "revere_mqtt_system_plugin.so"), "--version", "0.0.41", "--platform", "linux",
                "--arch", "x86_64", "--asset-platform", "linux", "--asset", "mqtt", "--out", self.out,
                "--entries", self.entries_without_held(), "--setup", os.path.join(self.tmp.name, "missing.json"))
        self.assertNotEqual(r.returncode, 0)

    def test_later_minors_and_majors_are_revere_to_read(self):
        # A later minor may have keys this script doesn't know; another major isn't read at all.
        for i, setup in enumerate([{"setup_api": "1.2", "setup": {"layout": "tabs", "settings": []}},
                                   {"setup_api": "2.0", "setup": {"panels": [1, 2]}}]):
            r = self.manifest_with(self.setup_file(setup, f"ok{i}.json"))
            self.assertEqual(r.returncode, 0, r.stderr)
            with open(os.path.join(self.out, "revere-v0.0.41-linux-mqtt-plugin.so.json")) as f:
                self.assertEqual(json.load(f)["setup"], setup["setup"])

    def test_a_manifest_past_64_kb_is_refused(self):
        big = {"setup_api": "1.0", "setup": {"settings": [{"id": f"s{i}", "scope": "plugin", "type": "text", "name": "x" * 200, "help": "y" * 900}
                                                          for i in range(70)]}}
        r = self.manifest_with(self.setup_file(big))
        self.assertNotEqual(r.returncode, 0)
        self.assertIn("65536", r.stderr)
        self.assertFalse(os.path.exists(self.out) and os.listdir(self.out))

    def test_a_held_plugins_setup_is_still_checked(self):
        held = os.path.join(HERE, "plugin_catalog_entries.json")
        path = os.path.join(self.build, "revere_homekit_system_plugin.so")
        with open(path, "wb") as f:
            f.write(b"plugin")
        args = [MANIFEST, "--plugin", path, "--version", "0.0.41", "--platform", "linux", "--arch", "x86_64",
                "--asset-platform", "linux", "--asset", "homekit", "--out", self.out, "--entries", held]
        bad = run(*args, "--setup", self.setup_file({"setup_api": "1.0", "setup": []}))
        self.assertNotEqual(bad.returncode, 0)
        good = run(*args, "--setup", self.setup_file(self.SETUP, "good.json"))
        self.assertEqual(good.returncode, 0, good.stderr)
        self.assertFalse(os.path.exists(self.out) and os.listdir(self.out))


@unittest.skipUnless(shutil.which("openssl"), "needs openssl")
class TestFeed(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        t = self.tmp.name
        self.plugins = os.path.join(t, "system_plugins")
        os.makedirs(self.plugins)
        for name in ("revere_cloud_system_plugin.so", "revere_mqtt_system_plugin.so"):
            with open(os.path.join(self.plugins, name), "wb") as f:
                f.write(b"plugin " + name.encode())
        self.key = os.path.join(t, "key.pem")
        subprocess.run(["openssl", "ecparam", "-name", "prime256v1", "-genkey", "-noout", "-out", self.key], check=True)
        self.setup_json = os.path.join(t, "setup.json")
        with open(self.setup_json, "w") as f:
            json.dump({"setup_api": "1.0", "setup": {"settings": [{"id": "broker", "scope": "plugin", "type": "text", "name": "Broker"}]}}, f)
        self.feed = os.path.join(t, "feed")

    def make(self, *extra):
        return run(TEST_FEED, "--plugins-dir", self.plugins, "--key", self.key, "--out", self.feed, "--platform", "linux",
                   "--arch", "x86_64", "--asset-platform", "linux", "--version", "0.0.41", *extra)

    def verify(self, path):
        return subprocess.run(["openssl", "dgst", "-sha256", "-verify", os.path.join(self.feed, "test_key.pub.pem"),
                               "-signature", path + ".sig", path], capture_output=True).returncode == 0

    def test_a_feed_of_what_was_built_held_or_not_signed_with_the_test_key(self):
        r = self.make("--setup", "mqtt=" + self.setup_json)
        self.assertEqual(r.returncode, 0, r.stderr)
        rel = os.path.join(self.feed, "v0.0.41")
        with open(os.path.join(rel, "revere-v0.0.41-linux-plugins.json")) as f:
            catalog = json.load(f)
        self.assertEqual(sorted(e["id"] for e in catalog["plugins"] if e["type"] == "plugin"), ["revere_cloud", "revere_mqtt"])
        with open(os.path.join(rel, "revere-v0.0.41-linux-mqtt-plugin.so.json")) as f:
            self.assertEqual(json.load(f)["setup"]["settings"][0]["id"], "broker")
        signed = [n for n in os.listdir(rel) if n.endswith(".json")]
        self.assertEqual(len(signed), 3)
        for n in signed:
            self.assertTrue(self.verify(os.path.join(rel, n)), n)
        with open(os.path.join(self.feed, "releases")) as f:
            releases = json.load(f)
        self.assertEqual(releases[0]["tag_name"], "v0.0.41")
        self.assertEqual(sorted(a["name"] for a in releases[0]["assets"]), sorted(os.listdir(rel)))

    def test_only_what_was_built_and_nothing_is_an_error(self):
        os.remove(os.path.join(self.plugins, "revere_mqtt_system_plugin.so"))
        r = self.make()
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn("revere_mqtt: not built", r.stdout)
        os.remove(os.path.join(self.plugins, "revere_cloud_system_plugin.so"))
        self.assertNotEqual(self.make().returncode, 0)


if __name__ == "__main__":
    unittest.main()
