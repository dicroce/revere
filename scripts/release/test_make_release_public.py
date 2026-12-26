#!/usr/bin/env python3
"""Tests for make_release_public.py, and for how the release builds put their files on the release page:
python3 -m unittest scripts/release/test_make_release_public.py

They run with a gh command of their own, which answers from a file: nothing here reaches GitHub."""

import contextlib
import hashlib
import io
import json
import os
import re
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import make_release_public  # noqa: E402

SCRIPT = os.path.join(HERE, "make_release_public.py")
WORKFLOWS = os.path.join(HERE, "..", "..", ".github", "workflows")
BUILDS = ["build-linux.yml", "build-linux-arm64.yml", "build-macos.yml", "build-windows.yml"]
TAG, COMMIT = "v1.0.0", "a" * 40
QUOTE = "> **This is a pre-release. We're still testing it.** Until 1.0.0 is released,\n> please use 0.0.58.\n"



def answer(state, args, body):
    """What the made-up gh does with these arguments: its exit code, output and error."""
    release = state["release"]
    if args[0] == "api":
        where = args[1].replace("repos/dicroce/revere/", "")
        if "PATCH" in args:
            state["changes"].append([where, json.loads(body)])
            if not state.get("stuck"):
                release.update(prerelease=False, body=json.loads(body)["body"])
                state["latest"] = release["tag_name"]
            return 0, "{}", ""
        if where == "releases/latest":
            return 0, json.dumps({"tag_name": state["latest"]}), ""
        if where == f"releases/tags/{TAG}" and release:
            return 0, json.dumps(release), ""
        if where.startswith("releases/assets/"):
            return 0, state["contents"][where.split("/")[-1]], ""
        if where in state["answers"]:
            return 0, json.dumps(state["answers"][where]), ""
        return 1, "", "gh: HTTP 502" if state.get("broken") else "gh: Not Found (HTTP 404)"
    if args[:2] == ["release", "view"]:
        if not release or state.pop("late", False):
            return 1, "", "release not found"
        if "isPrerelease" in args and state.get("broken"):
            return 1, "", "gh: HTTP 502"
        return 0, str(release["prerelease"]).lower() + "\n" if "isPrerelease" in args else "", ""
    if args[:2] == ["release", "create"]:
        if release:
            return 1, "", "a release with the same tag name already exists"
        state["release"] = {"tag_name": args[2], "prerelease": "--prerelease" in args}
        return 0, "", ""
    if args[:2] == ["release", "upload"]:
        state["uploads"].append(args[2:])
        return 0, "", ""
    return 9, "", "unexpected: " + " ".join(args)


# The same as a program, for the scripts in the workflows.
PROGRAM = f"""#!{sys.executable}
import json, os, sys
sys.path.insert(0, {HERE!r})
from test_make_release_public import answer
state = json.load(open(os.environ["STATE"]))
code, out, error = answer(state, sys.argv[1:], sys.stdin.read() if "--input" in sys.argv else None)
json.dump(state, open(os.environ["STATE"], "w"))
sys.stdout.write(out)
sys.stderr.write(error)
sys.exit(code)
"""


class Fake(unittest.TestCase):
    def setUp(self):
        self.state = {"release": None, "latest": "v0.0.58", "answers": {}, "contents": {}, "changes": [], "uploads": []}

    def start(self, command, **env):
        """Runs a program that finds the made-up gh first."""
        with tempfile.TemporaryDirectory() as tmp:
            gh, path = os.path.join(tmp, "gh"), os.path.join(tmp, "state.json")
            with open(gh, "w") as f:
                f.write(PROGRAM)
            os.chmod(gh, 0o755)
            with open(path, "w") as f:
                json.dump(self.state, f)
            r = subprocess.run(command, capture_output=True, text=True, cwd=tmp, env={
                "PATH": tmp + os.pathsep + os.environ["PATH"], "STATE": path, "GITHUB_REPOSITORY": "dicroce/revere", **env})
            with open(path) as f:
                self.state = json.load(f)
        return r.returncode, r.stdout + r.stderr


class MakePublic(Fake):
    def setUp(self):
        super().setUp()
        self.assets = {}
        for platform, installers, ext in (
                ("linux", ["linux-app.AppImage", "linux-amd64.deb", "linux-cloud.run"], "so"),
                ("linux-arm64", ["linux-arm64.deb", "linux-arm64-cloud.run"], "so"),
                ("macos", ["macos-app.dmg", "macos-cloud.command"], "dylib"),
                ("macos-intel", ["macos-intel-app.dmg", "macos-intel-cloud.command"], "dylib"),
                ("windows", ["windows-app-setup.exe", "windows-cloud-setup.exe"], "dll")):
            for name in installers:
                self.asset(f"revere-{TAG}-{name}", "installer")
            plugin = f"revere-{TAG}-{platform}-cloud-plugin.{ext}"
            self.asset(plugin, plugin)
            self.asset(plugin + ".json", json.dumps({"revere_version": "1.0.0", "sha256": hashlib.sha256(plugin.encode()).hexdigest()}))
            self.asset(plugin + ".json.sig", "signature")
            self.asset(f"revere-{TAG}-{platform}-plugins.json", json.dumps({"revere_version": "1.0.0", "plugins": [
                {"id": "revere_cloud", "type": "plugin", "plugin": plugin, "manifest": plugin + ".json", "signature": plugin + ".json.sig"},
                {"id": "a_link", "type": "link"}]}))
            self.asset(f"revere-{TAG}-{platform}-plugins.json.sig", "signature")
        self.state["release"] = {"id": 5, "tag_name": TAG, "prerelease": True, "body": "# Revere 1.0.0\n\n" + QUOTE + "\nNew things.\n",
                                 "html_url": "https://github.com/x"}
        self.reviewers, self.bypass = ["dicroce", "hypexr"], False
        self.state["answers"] = {
            f"git/ref/tags/{TAG}": {}, f"commits/tags/{TAG}": {"sha": COMMIT},
            f"actions/runs?branch={TAG}&event=push&per_page=100": {"workflow_runs": [self.run_of(w, i) for i, w in enumerate(BUILDS)]},
            "environments/make-release-public/deployment-branch-policies": {"branch_policies": [{"type": "branch", "name": "main"}]},
            "actions/runs/77/approvals": [{"state": "approved", "user": {"login": "hypexr"}, "environments": [{"name": "make-release-public"}]}],
        }

    def asset(self, name, text, **more):
        ident = str(len(self.assets) + 100)
        self.assets[name] = {"id": int(ident), "name": name, "size": len(text), "state": "uploaded",
                             "digest": "sha256:" + hashlib.sha256(text.encode()).hexdigest(), **more}
        self.state["contents"][ident] = text

    def run_of(self, workflow, ident, status="completed", conclusion="success", sha=COMMIT):
        return {"id": ident, "path": f".github/workflows/{workflow}", "status": status, "conclusion": conclusion, "head_sha": sha, "html_url": "url"}

    @property
    def runs(self):
        return self.state["answers"][f"actions/runs?branch={TAG}&event=push&per_page=100"]["workflow_runs"]

    def go(self, *args, tag=TAG, run="77", attempt="1"):
        self.prepare()
        def gh(command, input=None, **_):
            code, out, error = answer(self.state, command[1:], input)
            return subprocess.CompletedProcess(command, code, out.encode(), error.encode())
        out = io.StringIO()
        with mock.patch.object(make_release_public, "subprocess", mock.Mock(run=gh)), contextlib.redirect_stdout(out), \
                mock.patch.object(sys, "argv", ["make_release_public.py", tag, *args]), \
                mock.patch.dict(os.environ, GITHUB_RUN_ID=run, GITHUB_RUN_ATTEMPT=attempt):
            try:
                make_release_public.main()
                return 0, out.getvalue()
            except SystemExit as e:
                return 1, out.getvalue() + str(e.code)

    def prepare(self):
        if self.state["release"]:
            self.state["release"]["assets"] = list(self.assets.values())
        if self.reviewers is not None:
            self.state["answers"]["environments/make-release-public"] = {
                "can_admins_bypass": self.bypass, "deployment_branch_policy": {"custom_branch_policies": True},
                "protection_rules": [{"type": "required_reviewers", "reviewers": [{"type": "User", "reviewer": {"login": n}} for n in self.reviewers]},
                                     {"type": "branch_policy"}]}

    def refused(self, why, modes=((), ("--go",)), **kw):
        for args in modes:
            code, out = self.go(*args, **kw)
            self.assertNotEqual(code, 0, out)
            self.assertIn(why, out)
            self.assertEqual(self.state["changes"], [])

    def test_checks_only_changes_nothing(self):
        code, out = self.go()
        self.assertEqual(code, 0, out)
        self.assertNotIn("NO ", out)
        self.assertIn("v1.0.0 is ready. Nothing was changed.", out)
        self.assertEqual(self.state["changes"], [])
        self.assertEqual(len(self.assets), 36)

    def test_go_makes_it_the_latest_release_in_one_request(self):
        code, out = self.go("--go")
        self.assertEqual(code, 0, out)
        self.assertEqual(self.state["changes"], [["releases/5", {"prerelease": False, "make_latest": "true", "body": "# Revere 1.0.0\n\nNew things.\n"}]])
        self.assertIn("pre-release: false\nlatest release: v1.0.0", out)
        code, out = self.go("--go")   # once more
        self.assertEqual(code, 0, out)
        self.assertIn("already the latest release. Nothing to do", out)
        self.assertEqual(len(self.state["changes"]), 1)

    def test_it_says_when_the_change_did_not_work(self):
        self.state["stuck"] = True
        code, out = self.go("--go")
        self.assertNotEqual(code, 0)
        self.assertIn("should be the latest release now, and isn't", out)

    def test_only_with_the_right_environment(self):
        for reviewers in ([], ["dicroce"], ["dicroce", "hypexr", "somebody"], ["somebody", "hypexr"]):
            self.reviewers = reviewers
            self.refused("has other reviewers")
        self.reviewers = ["hypexr", "dicroce"]
        for self.bypass, why in ((True, "administrators can skip the approval in"), (None, "GitHub doesn't say")):
            self.refused(why)
        self.bypass = False
        policies = self.state["answers"]["environments/make-release-public/deployment-branch-policies"]["branch_policies"]
        policies.append({"type": "branch", "name": "*"})
        self.refused("isn't only for the branch main")
        policies[:] = [{"type": "tag", "name": "main"}]
        self.refused("isn't only for the branch main")
        # Not even for a release that's public already: the next job would make GitHub create the environment.
        policies[:] = [{"type": "branch", "name": "main"}]
        self.state["release"]["prerelease"], self.state["latest"] = False, TAG
        self.reviewers = None
        del self.state["answers"]["environments/make-release-public"]
        self.refused("there's no environment make-release-public")

    def test_only_after_an_approval_by_one_of_the_two(self):
        approvals = self.state["answers"]["actions/runs/77/approvals"]
        good = dict(approvals[0])
        for wrong in ([], [{**good, "state": "rejected"}], [{**good, "user": {"login": "somebody"}}],
                      [{**good, "environments": [{"name": "release"}]}]):
            approvals[:] = wrong
            code, out = self.go("--go")
            self.assertNotEqual(code, 0)
            self.assertIn("has approved this run", out)
            self.assertEqual(self.state["changes"], [])
            self.assertEqual(self.go()[0], 0)   # a check needs none
        approvals[:] = [{**good, "user": {"login": "dicroce"}}]
        self.assertEqual(self.go("--go")[0], 0)

    def test_a_run_started_again_needs_a_new_approval(self):
        for attempt in ("2", "11", ""):
            code, out = self.go("--go", attempt=attempt)   # GitHub still lists the approval of the first attempt
            self.assertNotEqual(code, 0, out)
            self.assertIn("Please start a new one", out)
            self.assertEqual(self.state["changes"], [])
            self.assertEqual(self.go(attempt=attempt)[0], 0)

    def test_the_tag_and_the_page(self):
        self.refused("isn't a version", tag="1.0.0")
        self.refused("isn't a version", tag="v1.0.0; gh release delete v0.0.58")
        self.refused("there's no tag v1.0.1", tag="v1.0.1")
        self.state["release"] = None
        self.refused("has no release page")

    def test_only_a_newer_version(self):
        for latest, ok in (("v0.0.58", True), ("v0.99.99", True), ("v1.0.1", False), ("v1.0.10", False), ("v2.0.0", False), ("nightly", False)):
            self.state["latest"] = latest
            code, out = self.go()
            self.assertEqual(code == 0, ok, latest + "\n" + out)
        self.state["release"]["prerelease"] = False
        self.refused("is a normal release already")

    def test_every_build_has_passed(self):
        for change in ({"conclusion": "failure"}, {"status": "in_progress", "conclusion": None}, {"status": "waiting", "conclusion": None},
                       {"conclusion": "cancelled"}):
            for run in self.runs:
                before = dict(run)
                run.update(change)
                self.refused("hasn't passed")
                run.update(before)
        self.runs.append(self.run_of(BUILDS[0], 50, conclusion="failure"))   # the newest run counts
        self.refused("build-linux.yml hasn't passed: failure")
        self.runs.append(self.run_of(BUILDS[0], 51))
        self.assertEqual(self.go()[0], 0)
        self.runs[:] = [r for r in self.runs if "windows" not in r["path"]] + [self.run_of("build-windows.yml", 60, sha="b" * 40)]
        self.refused("build-windows.yml has no run")

    def test_every_file_is_there(self):
        for name in list(self.assets):
            kept = self.assets.pop(name)
            self.refused("missing: " + name)
            self.assets[name] = kept
        for broken in ({"size": 0}, {"state": "starter"}):
            self.assets[name] = {**kept, **broken}
            self.refused("empty, or not fully uploaded: " + name)
        self.assets[name] = kept
        self.assertEqual(self.go()[0], 0)

    def test_files_of_another_build(self):
        plugin = f"revere-{TAG}-windows-cloud-plugin.dll"
        self.assets[plugin]["digest"] = "sha256:" + "0" * 64
        self.refused(plugin + " isn't the file its .json describes")
        self.setUp()
        catalog = f"revere-{TAG}-macos-plugins.json"
        self.asset(catalog, json.dumps({"revere_version": "0.0.58", "plugins": []}))
        self.refused(catalog + " is for 0.0.58; " + catalog + " doesn't list revere_cloud")

    def test_the_quote_in_the_notes(self):
        release = self.state["release"]
        for body, after in ((release["body"].replace("\n", "\r\n"), "# Revere 1.0.0\n\nNew things.\n"),   # written on GitHub's page
                            ("> This is a pre-release.\n\nNew things.", "New things.\n"),
                            ("New things.\n\n> Somebody said this", "New things.\n\n> Somebody said this\n"),
                            ("New things.\n\n> _This is a prerelease_", "New things.\n")):
            release.update(body=body, prerelease=True)
            self.state["latest"], self.state["changes"] = "v0.0.58", []
            code, out = self.go("--go")
            self.assertEqual(code, 0, out)
            self.assertEqual(self.state["changes"][0][1]["body"], after)
            release = self.state["release"]
        self.state["changes"], self.state["latest"] = [], "v0.0.58"
        release.update(body=QUOTE + "\nNew things.\n\n" + QUOTE, prerelease=True)
        self.refused("2 quotes in the notes")
        for still in ("This is a pre-release.\n\nNew things.", "> [!WARNING]\n> This is a pre-release.\n\nNew things.",
                      "New things.\n\nThis is a\n**pre-release**.", QUOTE + "\nNew things.\n\nthis is a [Prerelease](url)"):
            release["body"] = still
            self.refused("the notes still say that this is a pre-release")
        release["body"] = QUOTE
        self.refused("there are no notes")
        release["body"] = None
        self.refused("there are no notes")

    def test_the_check_shows_the_notes_that_will_be_published(self):
        self.state["release"]["body"] += "\n::error::no command\n"
        out = self.go()[1]
        self.assertIn("published:\n  | # Revere 1.0.0\n  | \n  | New things.\n  | \n  | ::error::no command\n\nv1.0.0 is ready", out)

    def test_github_does_not_answer(self):
        self.state["broken"] = True
        self.state["answers"].pop(f"git/ref/tags/{TAG}")
        self.refused("GitHub didn't answer")

    def test_go_is_only_for_the_workflow(self):
        code, out = self.go("--go", run="")
        self.assertNotEqual(code, 0)
        self.assertIn("only for the workflow", out)
        self.assertEqual(self.state["changes"], [])

    def test_as_the_workflow_runs_it(self):
        self.prepare()
        for args, changes in (((), 0), (("--go",), 1)):
            code, out = self.start([sys.executable, SCRIPT, TAG, *args], GITHUB_RUN_ID="77", GITHUB_RUN_ATTEMPT="1")
            self.assertEqual(code, 0, out)
            self.assertEqual(len(self.state["changes"]), changes, out)


class Workflow(unittest.TestCase):
    """make-release-public.yml, which can't be tried before it's on main. Without its comments, and read as text."""

    def setUp(self):
        with open(os.path.join(WORKFLOWS, "make-release-public.yml")) as f:
            lines = [line.rstrip() for line in f if line.strip() and not line.lstrip().startswith("#")]
        self.text = "\n".join(lines)
        self.top, jobs = self.text.split("\njobs:\n")
        self.jobs = dict(re.findall(r"^  ([\w-]+):\n((?:    .*\n?)+)", jobs, re.M))

    def head(self, job):
        return [line.strip() for line in self.jobs[job].split("    steps:\n")[0].splitlines()]

    def test_started_by_hand_and_only_checks_by_default(self):
        self.assertRegex(self.top, r"\non:\n  workflow_dispatch:\n    inputs:\n")
        self.assertEqual(re.findall(r"^  (\S+):$", self.top.split("\non:\n")[1].split("\npermissions:")[0], re.M), ["workflow_dispatch"])
        self.assertRegex(self.top, r"\n      go:\n        description: .*\n        type: boolean\n        default: false\n")
        self.assertIn("\npermissions: {}\n", self.top)

    def test_the_first_job_can_only_read(self):
        self.assertEqual(list(self.jobs), ["check", "make-public"])
        self.assertEqual(self.head("check"), ["name: Check", "permissions:", "contents: read", "actions: read", "runs-on: ubuntu-latest", "timeout-minutes: 10"])

    def test_the_second_job_waits_for_the_check_and_the_approval(self):
        self.assertEqual(self.head("make-public"), [
            "name: Make it public", "needs: check", "if: ${{ inputs.go }}", f"environment: {make_release_public.ENVIRONMENT}",
            "concurrency: make-release-public", "permissions:", "contents: write", "actions: read", "runs-on: ubuntu-latest", "timeout-minutes: 10"])

    def test_what_they_run(self):
        script = 'python3 scripts/release/make_release_public.py "$VERSION"'
        for job, command in (("check", script), ("make-public", script + " --go")):
            self.assertEqual(re.findall(r"^ +run: (.*)$", self.jobs[job], re.M), [command])
            self.assertNotIn("continue-on-error", self.jobs[job])
        # The version is typed by a person, so it never becomes part of a command. And no key.
        self.assertEqual(re.findall(r"\$\{\{ *(.*?) *\}\}", self.text), ["github.token", "inputs.version", "inputs.go"])


class BuildsUpload(Fake):
    """The last step of every release build, as it's written in its workflow."""

    def upload(self, workflow):
        with open(os.path.join(WORKFLOWS, workflow)) as f:
            text = f.read()
        step = re.search(r"- name: Create/update the pre-release and upload.*?\n +run: \|\n(.*?)(?:\n\s*- name|\Z)", text, re.S)
        self.assertIsNotNone(step, workflow)
        return self.start(["bash", "-c", re.sub(r"^ {10}", "", step.group(1), flags=re.M)], GITHUB_REF_NAME=TAG)

    def test_makes_a_pre_release_and_leaves_a_page_as_it_is(self):
        for workflow in BUILDS:
            self.state.update(release=None, uploads=[])
            for n in (1, 2):   # the second time the page is there
                code, out = self.upload(workflow)
                self.assertEqual(code, 0, workflow + out)
                self.assertEqual(self.state["release"], {"tag_name": TAG, "prerelease": True}, workflow)
                self.assertEqual(len(self.state["uploads"]), n)

    def test_another_build_makes_the_page_first(self):
        for workflow in BUILDS:
            for prerelease in (True, False):
                self.state.update(release={"tag_name": TAG, "prerelease": prerelease}, late=True, uploads=[])
                code, out = self.upload(workflow)
                self.assertEqual((code == 0, len(self.state["uploads"])), (prerelease, int(prerelease)), workflow + out)

    def test_never_replaces_the_files_of_a_normal_release(self):
        for workflow in BUILDS:
            self.state["release"] = {"tag_name": TAG, "prerelease": False}
            code, out = self.upload(workflow)
            self.assertNotEqual(code, 0, workflow)
            self.assertIn("::error::v1.0.0 is a normal release already", out)
            self.assertEqual((self.state["uploads"], self.state["release"]["prerelease"]), ([], False))

    def test_github_does_not_answer(self):
        for workflow in BUILDS:
            self.state.update(release={"tag_name": TAG, "prerelease": True}, broken=True)
            code, out = self.upload(workflow)
            self.assertNotEqual(code, 0, workflow)
            self.assertIn("HTTP 502", out)
            self.assertNotIn("normal release", out)
            self.assertEqual(self.state["uploads"], [])


if __name__ == "__main__":
    unittest.main()
