#!/usr/bin/env python3
"""Tests for write_update_manifest.py: python3 scripts/release/test_update_manifest.py"""

import hashlib
import json
import os
import subprocess
import sys
import tempfile
import unittest

SCRIPT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "write_update_manifest.py")


def run(*args):
    return subprocess.run([sys.executable, SCRIPT, *args], capture_output=True, text=True)


class UpdateManifest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.dir = self.tmp.name
        self.appimage = os.path.join(self.dir, "revere-v0.0.60-linux-x86_64.AppImage")
        with open(self.appimage, "wb") as f:
            f.write(b"new appimage bytes")
        self.out = os.path.join(self.dir, "out")

    def tearDown(self):
        self.tmp.cleanup()

    def base(self, *extra):
        return ["--version", "0.0.60", "--platform", "linux", "--arch", "x86_64",
                "--asset", f"appimage={self.appimage}", "--out", self.out, *extra]

    def test_writes_the_manifest_revere_reads(self):
        r = run(*self.base("--min-from-version", "0.0.50", "--notes-url", "https://example.com/notes/0.0.60"))
        self.assertEqual(r.returncode, 0, r.stderr)
        path = os.path.join(self.out, "revere-v0.0.60-linux-x86_64-update.json")
        self.assertEqual(r.stdout.strip(), path)
        text = open(path).read()
        m = json.loads(text)
        self.assertEqual(m, {
            "format": 1, "version": "0.0.60", "platform": "linux", "arch": "x86_64",
            "min_from_version": "0.0.50", "notes_url": "https://example.com/notes/0.0.60", "held": False,
            "assets": [{"kind": "appimage", "file": "revere-v0.0.60-linux-x86_64.AppImage", "size": 18,
                        "sha256": hashlib.sha256(b"new appimage bytes").hexdigest()}],
        })
        # Byte for byte the manifest the C++ tests check a signature on (MANIFEST in
        # libs/r_vss/ut/source/test_r_self_update.cpp): what this writes is what revere reads.
        fixture = open(os.path.join(os.path.dirname(SCRIPT), "..", "..", "libs", "r_vss", "ut", "source",
                                    "test_r_self_update.cpp")).read()
        self.assertIn('static const std::string MANIFEST = "' + text.replace('"', '\\"') + '";', fixture)

    def test_held(self):
        r = run(*self.base("--held"))
        self.assertEqual(r.returncode, 0, r.stderr)
        m = json.load(open(os.path.join(self.out, "revere-v0.0.60-linux-x86_64-update.json")))
        self.assertTrue(m["held"])

    def test_refuses_what_revere_would(self):
        cases = [
            (["--version", "v0.0.60"], "isn't x.y.z"),
            (["--min-from-version", "0.0.61"], "newer than"),
            (["--min-from-version", "0.0"], "isn't x.y.z"),
            (["--notes-url", "http://example.com"], "https"),
            (["--asset", f"exe={self.appimage}"], "isn't one of"),
            (["--asset", f"appimage={self.appimage}"], "given twice"),
            (["--asset", "deb=" + os.path.join(self.dir, "missing")], "isn't a file"),
        ]
        for extra, why in cases:
            args = self.base()
            if extra[0] == "--version":
                args[1] = extra[1]
            else:
                args += extra
            r = run(*args)
            self.assertNotEqual(r.returncode, 0, extra)
            self.assertIn(why, r.stderr, extra)

    def test_refuses_a_file_named_for_another_version(self):
        other = os.path.join(self.dir, "revere-v0.0.59-linux-x86_64.AppImage")
        open(other, "wb").close()
        r = run("--version", "0.0.60", "--platform", "linux", "--arch", "x86_64", "--asset", f"appimage={other}", "--out", self.out)
        self.assertNotEqual(r.returncode, 0)
        self.assertIn("isn't named for version", r.stderr)

    def test_no_asset(self):
        r = run("--version", "0.0.60", "--platform", "linux", "--arch", "x86_64", "--out", self.out)
        self.assertNotEqual(r.returncode, 0)
        self.assertIn("no --asset", r.stderr)


if __name__ == "__main__":
    unittest.main()
