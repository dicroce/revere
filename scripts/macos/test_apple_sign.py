#!/usr/bin/env python3
"""Tests apple_sign.sh with stand-ins for Apple's tools, so it needs neither a
Mac nor a certificate: the order it signs in, what it asks codesign for, and
that nothing half signed or refused by Apple gets through.

    python3 scripts/macos/test_apple_sign.py
"""

import json
import os
import shutil
import struct
import subprocess
import sys
import tarfile
import tempfile
import unittest

SCRIPT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "apple_sign.sh")
IDENTITY = "Developer ID Application: Some Company (ABCDE12345)"
LIBRARY_EXCEPTION = "com.apple.security.cs.disable-library-validation"

# One file stands in for every tool, called by the tool's name. A signature is a
# line at the end of the file, or a file beside it; an image is a tar file.
FAKE = r'''#!/usr/bin/env python3
import json, os, plistlib, re, shutil, sys, tarfile
name, args = os.path.basename(sys.argv[0]), sys.argv[1:]
state = os.environ["FAKE_STATE"]
wrong = os.environ.get("FAKE_WRONG", "")
MARK = b"\nSIGNATURE "
def note(*what):
    with open(os.path.join(state, "calls"), "a") as f: f.write(json.dumps([name, *what]) + "\n")
def option(o): return args[args.index(o) + 1] if o in args else None
def place(p):
    if p.endswith(".dmg"): return os.path.join(state, os.path.basename(p) + ".signature")
    return os.path.join(p, "Contents", "signature") if os.path.isdir(p) else p
def signature(p):
    try: data = open(place(p), "rb").read()
    except FileNotFoundError: return None
    return json.loads(data.rsplit(MARK, 1)[1]) if MARK in data else None
def program(app):
    return os.path.join(app, "Contents/MacOS", plistlib.load(open(os.path.join(app, "Contents/Info.plist"), "rb"))["CFBundleExecutable"])

if name == "codesign":
    path = args[-1]
    if "--sign" in args:
        note("sign", os.path.basename(path), option("--keychain"))
        if wrong == "denied": print("errSecInternalComponent"); sys.exit(1)
        if wrong == "busy once" and "--timestamp" in args and not os.path.exists(state + "/busy"):
            open(state + "/busy", "w").close(); print("The timestamp service is not available."); sys.exit(1)
        ent = option("--entitlements")
        sig = {"by": option("--sign"), "timestamp": "--timestamp" in args and wrong != "no timestamp",
               "runtime": option("--options") == "runtime" and wrong != "no runtime",
               "entitlements": sorted(plistlib.load(open(ent, "rb"))) if ent else []}
        if os.path.isdir(path):
            inside = os.path.join(path, "Contents/MacOS")
            for d, _, fs in os.walk(inside):
                for f in fs:
                    p = os.path.join(d, f)
                    if p != program(path) and not signature(p):
                        print("code object is not signed at all\nIn subcomponent: " + p); sys.exit(1)
            targets = [place(path), program(path)]
        else: targets = [place(path)]
        if wrong == "skips a file" and path.endswith("ui.rbt"): sys.exit(0)
        if wrong == "skips the image" and path.endswith(".dmg"): sys.exit(0)
        for t in targets:
            data = open(t, "rb").read().rsplit(MARK, 1)[0] if os.path.exists(t) else b""
            open(t, "wb").write(data + MARK + json.dumps(sig).encode())
        sys.exit(0)
    sig = signature(path)
    if not sig: print("code object is not signed at all", file=sys.stderr); sys.exit(1)
    if "--check-notarization" in args: note("asks Apple", os.path.basename(path)); sys.exit(1 if wrong == "Apple doesn't know it" else 0)
    if "--verify" in args: sys.exit(1 if wrong == "damaged" and path.endswith("libone.1.dylib") else 0)
    if wrong == "another signer": sig["by"] = "Developer ID Application: Other (ABCDE12345)"
    if wrong == "a development certificate": sig["by"] = "Apple Development: Revere Video (LFVHN93B9J)"
    if wrong == "another team": sig["team"] = "ZZZZZ99999"
    if wrong == "another entitlement": sig["entitlements"] = ["com.apple.security.get-task-allow"]
    if "--entitlements" in args:
        if sig["entitlements"]: sys.stdout.buffer.write(plistlib.dumps({e: True for e in sig["entitlements"]}))
        sys.exit(0)
    print("CodeDirectory v=20500 size=1 flags=" + ("0x10000(runtime)" if sig["runtime"] else "0x0(none)") + " hashes=1", file=sys.stderr)
    if sig["by"] == "-": print("Signature=adhoc\nTeamIdentifier=not set", file=sys.stderr)
    else:
        print("Authority=" + sig["by"] + "\nTeamIdentifier=" + sig.get("team", sig["by"][-11:-1]), file=sys.stderr)
        print("Timestamp=today" if sig["timestamp"] and wrong != "no timestamp" else "Signed Time=today", file=sys.stderr)
elif name == "hdiutil":
    if args[0] == "attach":
        with tarfile.open(args[1]) as t: t.extractall(option("-mountpoint"), filter="fully_trusted")
    elif args[0] == "detach": shutil.rmtree(args[1])
    elif args[0] == "create":
        with tarfile.open(args[-1], "w") as t:
            for f in sorted(os.listdir(option("-srcfolder"))):
                if wrong == "loses an app" and f == "Vision.app": continue
                t.add(os.path.join(option("-srcfolder"), f), f)
elif name == "ditto": shutil.copytree(args[0], args[1], symlinks=True) if os.path.isdir(args[0]) else shutil.copy2(*args)
elif name == "diskutil": print("   Volume Name:               Revere")
elif name == "security":
    note(*args)
    print('  1) 0123 "' + os.environ.get("FAKE_IDENTITY", "") + '"\n     1 valid identities found')
elif name == "lipo": print("arm64")
elif name == "uname": print(os.environ.get("FAKE_HOST", "arm64"))
elif name == "xattr": note(*args[:-1])
elif name == "spctl":
    refused = wrong == "gatekeeper, " + option("--type")
    print(args[-1] + ": " + ("rejected\nsource=Unnotarized Developer ID" if refused else "accepted\nsource=Notarized Developer ID"), file=sys.stderr)
elif name == "plutil":
    if args[0] == "-lint": plistlib.load(open(args[-1], "rb"))
    elif args[0] == "-convert":
        data = sys.stdin.buffer.read()
        if not data: sys.exit(1)
        sys.stdout.buffer.write(plistlib.dumps(plistlib.loads(data)))
    elif args[0] == "-extract":
        data = open(args[-1], "rb").read()
        value = (json.loads(data) if data.lstrip().startswith(b"{") else plistlib.loads(data)).get(args[1])
        if value is None: sys.exit(1)
        print(value if args[2] == "raw" else json.dumps(value))
elif name == "xcrun":
    note(*args[:2], os.path.basename(args[2 if args[0] == "notarytool" else -1]))
    if args[:2] == ["notarytool", "history"]:
        if wrong == "no network once" and not os.path.exists(state + "/asked"):
            open(state + "/asked", "w").close(); sys.exit(1)
        if wrong == "key": print("Error: HTTP status code: 401. Unauthenticated.", file=sys.stderr); sys.exit(1)
    elif args[0] == "notarytool":
        # "refused at x.dmg" goes wrong for that file only. A submission's id is the file's name here.
        what, _, file = wrong.partition(" at ")
        if file and file != os.path.basename(args[2]): what = ""
        status = {"refused": "Invalid", "rejected": "Rejected", "slow": "In Progress"}.get(what, "Accepted")
        if args[1] == "submit":
            if what == "no answer": sys.exit(1)
            answer = {"id": os.path.basename(args[2]), "status": status}
            if what == "timeout": answer = {"id": answer["id"], "message": "Timeout"}
            # notarytool ends with 0 here, whatever Apple says.
            print(json.dumps(answer))
        else:
            issues = [{"path": "Revere.app/x", "message": "The signature of the binary is invalid."}] if status in ("Invalid", "Rejected") else None
            json.dump({"status": status, "issues": issues}, open(args[-1], "w"))
    elif args[0] == "stapler":
        ticket = args[-1] + ".ticket"
        if args[1] == "staple":
            open(ticket, "w").close()
            if wrong == "can't staple": sys.exit(65)      # its answer counts, whatever is on the image
        elif not os.path.exists(ticket) or wrong == "no ticket": sys.exit(65)
else: sys.exit("no stand-in for " + name)
'''
TOOLS = ["codesign", "hdiutil", "ditto", "diskutil", "security", "lipo", "uname", "xattr", "spctl", "plutil", "xcrun", "sleep"]


def macho(kind):  # an arm64 Mach-O header: 2 a program, 6 a library
    return struct.pack("<8I", 0xFEEDFACF, 0x0100000C, 0, kind, 0, 0, 0, 0) + b"\0" * 64


class AppleSign(unittest.TestCase):
    def setUp(self):
        self.dir = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, self.dir, ignore_errors=True)
        bin_dir = self.path("bin")
        os.mkdir(bin_dir)
        os.mkdir(self.path("state"))
        for t in TOOLS:
            with open(os.path.join(bin_dir, t), "w") as f:
                f.write("#!/bin/sh\nexit 0\n" if t == "sleep" else FAKE)
            os.chmod(os.path.join(bin_dir, t), 0o755)
        root = self.path("root")
        for app, exe in (("Revere", "revere"), ("Vision", "vision")):
            c = os.path.join(root, app + ".app", "Contents")
            os.makedirs(os.path.join(c, "libs"))
            os.makedirs(os.path.join(c, "MacOS", "gstreamer_plugins"))
            self.write(os.path.join(c, "Info.plist"),
                       f'<?xml version="1.0"?><plist version="1.0"><dict><key>CFBundleExecutable</key><string>{exe}</string></dict></plist>'.encode())
            self.write(os.path.join(c, "MacOS", exe), macho(2))
            self.write(os.path.join(c, "MacOS", "ui.rbt"), b"pictures")
            self.write(os.path.join(c, "MacOS", "gstreamer_plugins", "libgstrtp.dylib"), macho(6))
            self.write(os.path.join(c, "libs", "libone.1.dylib"), macho(6))
        os.symlink("/Applications", os.path.join(root, "Applications"))
        self.image = self.path("revere-v1.2.3-macos-app.dmg")
        with tarfile.open(self.image, "w") as t:
            for f in sorted(os.listdir(root)):
                t.add(os.path.join(root, f), f)
        self.plugin = self.path("revere-v1.2.3-macos-cloud-plugin.dylib")
        self.write(self.plugin, macho(6))
        self.key = self.path("key.p8")
        self.write(self.key, b"key")
        self.out = self.path("out")

    def path(self, *p):
        return os.path.join(self.dir, *p)

    def write(self, path, data):
        with open(path, "wb") as f:
            f.write(data)

    def run_script(self, *args, wrong="", **env):
        e = dict(os.environ, PATH=self.path("bin") + os.pathsep + os.environ["PATH"], TMPDIR=self.dir,
                 FAKE_STATE=self.path("state"), FAKE_WRONG=wrong, FAKE_IDENTITY=IDENTITY, **env)
        r = subprocess.run(["bash", SCRIPT, *args], env=e, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, timeout=120)
        return r.returncode, r.stdout

    def sign(self, *files, identity=IDENTITY, wrong="", notary=True, more=()):
        key = ["--notary-key", self.key, "--notary-key-id", "K", "--notary-issuer", "I"] if notary else []
        return self.run_script("sign", "--identity", identity, "--out", self.out, *key, *more, *files, wrong=wrong)

    def calls(self, tool=None):
        with open(self.path("state", "calls")) as f:
            return [c[1:] if tool else c for c in map(json.loads, f) if tool in (None, c[0])]

    def assert_nothing_left(self):
        self.assertFalse(os.path.exists(self.out) or os.path.exists(self.out + ".unfinished"), "it left files that look finished")

    def assert_refused(self, result, text):
        code, out = result
        self.assertNotEqual(code, 0, out)
        self.assertIn(text, out)

    def test_an_image_is_signed_from_the_inside_out_and_notarized(self):
        with open(self.image, "rb") as f:
            before = f.read()
        code, out = self.sign(self.image)
        self.assertEqual(code, 0, out)
        signed = [c[1] for c in self.calls("codesign") if c[0] == "sign"]
        self.assertEqual(signed.pop(0), "try")
        self.assertEqual(len(signed), 9, signed)
        for app in ("Revere.app", "Vision.app"):
            at = signed.index(app)
            self.assertEqual(set(signed[at - 3:at]), {"libone.1.dylib", "libgstrtp.dylib", "ui.rbt"})
        self.assertEqual(signed[-1], os.path.basename(self.image))
        self.assertEqual([c[:2] for c in self.calls("xcrun")],
                         [["notarytool", "history"], ["notarytool", "submit"], ["notarytool", "log"], ["stapler", "staple"], ["stapler", "validate"]])
        self.assertIn("entitlements: none", out)
        with open(self.image, "rb") as f:
            self.assertEqual(before, f.read(), "the file given was changed")
        with tarfile.open(os.path.join(self.out, os.path.basename(self.image))) as t:
            self.assertEqual({n.split("/")[0] for n in t.getnames()}, {"Applications", "Revere.app", "Vision.app"})
            self.assertTrue(t.getmember("Applications").issym())
        self.assertEqual(sorted(f for f in os.listdir(self.dir) if f.startswith("apple_sign.")), [])

    def test_a_plugin_is_signed_and_notarized_without_a_ticket(self):
        code, out = self.sign(self.plugin)
        self.assertEqual(code, 0, out)
        self.assertEqual([c[:2] for c in self.calls("xcrun")], [["notarytool", "history"], ["notarytool", "submit"], ["notarytool", "log"]])
        self.assertEqual(os.listdir(self.out), [os.path.basename(self.plugin)])

    def test_without_a_certificate_nothing_goes_to_apple(self):
        code, out = self.sign(self.image, self.plugin, identity="-", notary=False)
        self.assertEqual(code, 0, out)
        self.assertEqual(self.calls("xcrun"), [])
        self.assertIn(LIBRARY_EXCEPTION, out)
        done = os.path.join(self.out, os.path.basename(self.image))
        self.assert_refused(self.run_script("check", done, wrong="gatekeeper, open"), "as notarized")
        code, out = self.run_script("check", "--adhoc", "--no-start", done, os.path.join(self.out, os.path.basename(self.plugin)))
        self.assertEqual(code, 0, out)
        self.assertNotIn("all good", out)

    def test_check_a_plugin(self):
        self.assertEqual(self.sign(self.plugin)[0], 0)
        done = os.path.join(self.out, os.path.basename(self.plugin))
        code, out = self.run_script("check", done)
        self.assertEqual(code, 0, out)
        self.assertIn("all good", out)
        self.assertIn(["asks Apple", os.path.basename(done)], self.calls("codesign"))
        self.assert_refused(self.run_script("check", done, wrong="Apple doesn't know it"), "Apple doesn't know")
        for wrong in ("no timestamp", "a development certificate"):
            with self.subTest(wrong):
                self.assert_refused(self.run_script("check", done, wrong=wrong), "no Developer ID signature with a timestamp")

    def test_apple_must_accept_it(self):
        for wrong, text in (("refused", "The signature of the binary is invalid"), ("refused", "Apple refused"), ("rejected", "Apple refused"),
                            ("slow", "no answer from Apple about"), ("timeout", "no answer from Apple about"), ("no answer", "gave no result")):
            with self.subTest(wrong + ": " + text):
                result = self.sign(self.image, wrong=wrong)
                self.assert_refused(result, text)
                self.assertNotIn(["stapler", "staple"], [c[:2] for c in self.calls("xcrun")])
                self.assertEqual("Apple refused" in result[1], wrong in ("refused", "rejected"))
                self.assertEqual("no refusal" in result[1], wrong in ("slow", "timeout"))
                self.assert_nothing_left()

    def test_two_images_and_a_plugin(self):
        second = self.path("second.dmg")
        shutil.copy(self.image, second)
        first, plugin = os.path.basename(self.image), os.path.basename(self.plugin)
        code, out = self.sign(self.image, self.plugin, second)
        self.assertEqual(code, 0, out)
        self.assertEqual(out.splitlines()[-1], f"signed and notarized, in {self.out}")
        self.assertEqual(sorted(os.listdir(self.out)), sorted([first, first + ".ticket", "second.dmg", "second.dmg.ticket", plugin]))
        self.assertEqual([c[1:] for c in self.calls("xcrun")[1:]],
                         [["submit", first], ["log", first], ["staple", first], ["validate", first],
                          ["submit", "second.dmg"], ["log", "second.dmg"], ["staple", "second.dmg"], ["validate", "second.dmg"],
                          ["submit", "plugins.zip"], ["log", "plugins.zip"]])
        # Everything is signed before the first wait, which can take hours.
        order = [c[1] for c in self.calls() if c[:2] in (["codesign", "sign"], ["xcrun", "notarytool"])]
        self.assertNotIn("sign", order[order.index("notarytool", order.index("notarytool") + 1):])

    def test_a_slash_after_the_output_folder(self):
        for end in ("/", "//"):
            with self.subTest(end):
                shutil.rmtree(self.out, ignore_errors=True)
                code, out = self.sign(self.plugin, more=["--out", self.out + end])
                self.assertEqual(code, 0, out)
                self.assertEqual(os.listdir(self.out), [os.path.basename(self.plugin)])
                self.assert_refused(self.sign(self.plugin, more=["--out", self.out + end]), "is there already")

    def test_each_file_must_be_accepted(self):
        second = self.path("second.dmg")
        shutil.copy(self.image, second)
        for name in (os.path.basename(self.image), "second.dmg", "plugins.zip"):
            for wrong, text in (("refused", "Apple refused "), ("slow", "no answer from Apple about ")):
                with self.subTest(f"{name} {wrong}"):
                    self.assert_refused(self.sign(self.image, second, self.plugin, wrong=f"{wrong} at {name}"), text + name)
                    self.assert_nothing_left()

    def test_a_notary_key_apple_does_not_take(self):
        self.assert_refused(self.sign(self.image, wrong="key"), "doesn't take this notary key")
        self.assertEqual([c[1] for c in self.calls("codesign") if c[0] == "sign"], ["try"])
        self.assertEqual({c[1] for c in self.calls("xcrun")}, {"history"})
        self.assert_nothing_left()

    def test_no_network_for_a_moment(self):
        code, out = self.sign(self.plugin, wrong="no network once")
        self.assertEqual(code, 0, out)
        self.assertEqual([c[1] for c in self.calls("xcrun")], ["history", "history", "submit", "log"])

    def test_files_of_an_unfinished_run(self):
        os.mkdir(self.out + ".unfinished")
        self.assert_refused(self.sign(self.plugin), "name a new folder")
        self.assertFalse(os.path.exists(self.out))

    def test_a_missing_piece_stops_it(self):
        for wrong, text in (("no timestamp", "no secure timestamp"), ("no runtime", "no hardened runtime"),
                            ("skips a file", "ui.rbt"), ("skips the image", "isn't signed"), ("no ticket", "ticket isn't on"), ("can't staple", "couldn't put Apple's ticket on"),
                            ("damaged", "libone.1.dylib has a damaged signature"), ("another signer", "isn't signed by"),
                            ("another team", "doesn't name team"), ("another entitlement", "get-task-allow"),
                            ("loses an app", "same apps")):
            with self.subTest(wrong):
                shutil.rmtree(self.out, ignore_errors=True)
                self.assert_refused(self.sign(self.image, wrong=wrong), text)
                self.assert_nothing_left()

    def test_a_helper_program_is_signed_as_a_program(self):
        self.write(self.path("root", "Revere.app", "Contents", "MacOS", "helper"), macho(2))
        code, out = self.sign(self.path("root", "Revere.app"), notary=False)
        self.assertEqual(code, 0, out)
        self.assertIn("2 program(s)", out)
        signed = [c[1] for c in self.calls("codesign") if c[0] == "sign"]
        self.assertEqual(signed[-2:], ["helper", "Revere.app"])
        self.assertIn("signed, NOT notarized", out)

    def test_an_app_in_a_folder_is_refused(self):
        with tarfile.open(self.image, "w") as t:
            t.add(self.path("root", "Revere.app"), "Revere.app")
            t.add(self.path("root", "Vision.app"), "More/Vision.app")
        self.assert_refused(self.sign(self.image), "app in a folder")

    def test_the_last_line_says_whether_it_is_notarized(self):
        app = self.path("root", "Revere.app")
        for files, notary, last in (((self.image,), True, "signed and notarized, in "), ((self.image,), False, "signed, NOT notarized, in "),
                                    ((app, self.plugin), True, "apps by themselves are NOT")):
            with self.subTest(last):
                shutil.rmtree(self.out, ignore_errors=True)
                code, out = self.sign(*files, notary=notary)
                self.assertEqual(code, 0, out)
                self.assertIn(last, out.splitlines()[-1])

    def test_an_empty_notary_option_is_refused(self):
        empty = ["--notary-key", "", "--notary-key-id", "", "--notary-issuer", ""]
        self.assert_refused(self.sign(self.image, notary=False, more=empty), "notarizing needs")
        self.assert_refused(self.sign(self.image, notary=False, more=["--notary-key", self.key]), "notarizing needs")

    def test_a_keychain_of_its_own(self):
        self.assert_refused(self.sign(self.image, more=["--keychain", self.path("none")]), "isn't there")
        code, out = self.sign(self.plugin, more=["--keychain", self.key])
        self.assertEqual(code, 0, out)
        self.assertEqual(self.calls("security"), [["find-identity", "-v", "-p", "codesigning", self.key]])
        self.assertEqual({c[2] for c in self.calls("codesign") if c[0] == "sign"}, {self.key})

    def test_a_busy_timestamp_service_is_asked_again(self):
        code, out = self.sign(self.plugin, wrong="busy once")
        self.assertEqual(code, 0, out)

    def test_a_key_that_cant_be_used_is_asked_for_once(self):
        self.assert_refused(self.sign(self.image, wrong="denied"), "can't be used")
        self.assertEqual(self.calls("codesign"), [["sign", "try", None]])

    def test_bad_arguments(self):
        self.assert_refused(self.sign(self.image, identity="Apple Development: Somebody (ABCDE12345)"), "full name")
        self.assert_refused(self.sign(self.image, identity="Developer ID Application: Other (ABCDE12345)"), "keychain")
        self.assert_refused(self.sign(self.image, identity="-"), "without a certificate")
        self.assert_refused(self.sign(self.path("nothing.dmg")), "isn't there")
        self.assert_refused(self.sign(self.key), "neither an image")
        os.mkdir(self.out)
        self.assert_refused(self.sign(self.image), "there already")

    def test_a_bundle_inside_an_app_is_refused(self):
        os.makedirs(self.path("root", "Revere.app", "Contents", "Frameworks", "New.framework"))
        self.assert_refused(self.sign(self.path("root", "Revere.app"), notary=False), "bundle inside the app")

    def test_check(self):
        code, out = self.sign(self.image)
        self.assertEqual(code, 0, out)
        done = os.path.join(self.out, os.path.basename(self.image))
        code, out = self.run_script("check", "--no-start", done)
        self.assertEqual(code, 0, out)
        self.assertIn("all good", out)
        self.assertIn("not started: it's for arm64", self.run_script("check", done, FAKE_HOST="x86_64")[1])
        self.assert_refused(self.run_script("check", "--no-start", done, wrong="gatekeeper, open"), f"doesn't accept {done} as notarized")
        self.assert_refused(self.run_script("check", "--no-start", done, wrong="gatekeeper, execute"), "doesn't accept Revere.app as notarized")
        self.assertNotEqual(self.run_script("check", "--no-start", done, wrong="no ticket")[0], 0)

    def test_check_starts_the_recorder(self):
        app = self.path("root", "Revere.app")
        program = os.path.join(app, "Contents", "MacOS", "revere")
        for script, good in (("echo 1.2.3", True), ("true", False), ("echo 1.2.3; exit 3", False)):
            with self.subTest(script):
                self.write(program, f"#!/bin/sh\n{script}\nexit 0\n".encode())
                os.chmod(program, 0o755)
                shutil.rmtree(self.out, ignore_errors=True)
                code, out = self.sign(app, identity="-", notary=False)
                self.assertEqual(code, 0, out)
                code, out = self.run_script("check", "--adhoc", os.path.join(self.out, "Revere.app"))
                self.assertEqual(code == 0, good, out)
        os.chmod(os.path.join(self.out, "Revere.app", "Contents", "MacOS", "revere"), 0o644)
        self.assertNotEqual(self.run_script("check", "--adhoc", os.path.join(self.out, "Revere.app"))[0], 0)


if __name__ == "__main__":
    sys.exit(unittest.main())
