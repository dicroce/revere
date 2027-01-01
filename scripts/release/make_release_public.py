#!/usr/bin/env python3
"""Turns a finished pre-release into the normal, latest release (.github/workflows/make-release-public.yml).

    make_release_public.py v1.2.3         only checks, and changes nothing
    make_release_public.py v1.2.3 --go    the workflow, after the approval: checks again, and makes it public

The release workflows put each platform's files on a pre-release. People don't get it yet: the website and the README
offer the latest normal release, and Revere looks only at normal ones. This checks that the pre-release is complete:

- the environment the workflow waits for has the right reviewers, nobody can skip them, and it's only for main;
- its tag exists, and the newest run of every release workflow for that tag has passed;
- it's newer than the latest release;
- it has every platform's installers and plugin catalog, and every file the catalogs name, signatures included;
- each plugin is the file its .json describes;
- the notes don't say "This is a pre-release", apart from one quote. It prints them as they'll be published.

With --go it runs in that workflow only, and one of the reviewers must have approved the run. Then one request takes that
quote out of the notes and makes it the latest release. It uses the gh command, for the repository in GITHUB_REPOSITORY,
and no signing key: it doesn't check the signatures themselves.
"""

import argparse
import json
import os
import re
import subprocess
import sys

WORKFLOWS = ["build-linux.yml", "build-linux-arm64.yml", "build-macos.yml", "build-windows.yml"]

# What people download by hand, by platform. The plugins' files come from each platform's catalog.
INSTALLERS = {
    "linux": ["linux-app.AppImage", "linux-amd64.deb", "linux-cloud.run"],
    "linux-arm64": ["linux-arm64.deb", "linux-arm64-cloud.run"],
    "macos": ["macos-app.dmg", "macos-cloud.command"],
    "macos-intel": ["macos-intel-app.dmg", "macos-intel-cloud.command"],
    "windows": ["windows-app-setup.exe", "windows-cloud-setup.exe"],
}

# The only people who may make a release public. They're the reviewers of the environment, which only the repository's owner
# can set up. GitHub makes an environment that doesn't exist when a job names it, without any reviewer, so both are checked.
RELEASERS = {"dicroce", "hypexr"}
ENVIRONMENT = "make-release-public"

REPO = os.environ.get("GITHUB_REPOSITORY") or "dicroce/revere"


class Missing(Exception):
    pass


def gh(path, *args, body=None):
    r = subprocess.run(["gh", "api", f"repos/{REPO}/{path}", *args], capture_output=True,
                       input=None if body is None else json.dumps(body).encode())
    if r.returncode != 0:
        error = r.stderr.decode(errors="replace").strip()
        if "HTTP 404" in error:
            raise Missing(path)
        sys.exit(f"STOP: GitHub didn't answer {path}: {error}")
    return r.stdout


def get(path):
    return json.loads(gh(path))


def number(tag):
    m = re.fullmatch(r"v(\d+)\.(\d+)\.(\d+)", tag)
    return tuple(int(n) for n in m.groups()) if m else None


def without_prerelease_quote(notes):
    """The notes without a quote ("> ...") whose first line starts with "This is a pre-release", and how many there were."""
    out, lines, i, quotes = [], notes.splitlines(), 0, 0
    while i < len(lines):
        end = i
        while end < len(lines) and lines[end].startswith(">"):
            end += 1
        if end > i and re.match(r">[\s*_]*This is a pre-?release(?![a-z])", lines[i], re.IGNORECASE):
            quotes += 1
            while end < len(lines) and not lines[end].strip():
                end += 1
        else:
            end = max(end, i + 1)
            out += lines[i:end]
        i = end
    return "\n".join(out).strip() + "\n", quotes


class Check:
    def __init__(self):
        self.problems = 0

    def say(self, right, good, bad):
        print(f"ok   {good}" if right else f"NO   {bad}")
        self.problems += not right
        return right


def check_environment(c):
    try:
        env = get(f"environments/{ENVIRONMENT}")
    except Missing:
        c.say(False, "", f"there's no environment {ENVIRONMENT}: the repository's owner has to set it up")
        return
    reviewers = {(r["reviewer"].get("login") or r["type"]) for rule in env["protection_rules"] for r in rule.get("reviewers") or []}
    c.say(reviewers == RELEASERS, f"it waits for {' or '.join(sorted(RELEASERS))}",
          f"the environment {ENVIRONMENT} has other reviewers: {', '.join(sorted(reviewers)) or 'none'}")
    # Not in GitHub's documentation, but in its answer. New environments start with it on.
    bypass = env.get("can_admins_bypass")
    c.say(bypass is False, "administrators can't skip that",
          f"administrators can skip the approval in the environment {ENVIRONMENT}" if bypass else
          "GitHub doesn't say whether administrators can skip the approval")
    branches = []
    if (env.get("deployment_branch_policy") or {}).get("custom_branch_policies"):
        branches = [(b["type"], b["name"]) for b in get(f"environments/{ENVIRONMENT}/deployment-branch-policies")["branch_policies"]]
    c.say(branches == [("branch", "main")], "only main can be used for it", f"the environment {ENVIRONMENT} isn't only for the branch main")


def check_approval(c):
    run = os.environ.get("GITHUB_RUN_ID") or sys.exit("STOP: --go is only for the workflow \"Make a release public\"")
    # The approvals don't say which attempt they were for, so one for an earlier attempt would count.
    if os.environ.get("GITHUB_RUN_ATTEMPT") != "1":
        sys.exit("STOP: this run was started again. Please start a new one, which needs its own approval. Nothing was changed.")
    who = [a["user"]["login"] for a in get(f"actions/runs/{run}/approvals")
           if a["state"] == "approved" and ENVIRONMENT in [e["name"] for e in a["environments"]]]
    c.say(bool(RELEASERS & set(who)), f"approved by {', '.join(who)}", f"nobody of {', '.join(sorted(RELEASERS))} has approved this run")


def check_builds(c, tag, commit):
    runs = get(f"actions/runs?branch={tag}&event=push&per_page=100")["workflow_runs"]
    for workflow in WORKFLOWS:
        mine = [r for r in runs if r["path"].split("@")[0] == f".github/workflows/{workflow}" and r["head_sha"] == commit]
        if not mine:
            c.say(False, "", f"{workflow} has no run for {tag}")
            continue
        run = max(mine, key=lambda r: r["id"])
        state = run["conclusion"] if run["status"] == "completed" else run["status"]
        c.say(state == "success", f"{workflow} passed", f"{workflow} hasn't passed: {state}, {run['html_url']}")


def check_files(c, tag, assets):
    files = {a["name"]: a for a in assets}
    broken = sorted(n for n, a in files.items() if a["state"] != "uploaded" or a["size"] == 0)
    if broken:
        c.say(False, "", f"empty, or not fully uploaded: {', '.join(broken)}")

    def there(name):
        return name in files and name not in broken

    for platform, installers in INSTALLERS.items():
        catalog = f"revere-{tag}-{platform}-plugins.json"
        expected = [f"revere-{tag}-{name}" for name in installers] + [catalog, catalog + ".sig"]
        wrong = []
        if there(catalog):
            listed = json.loads(gh(f"releases/assets/{files[catalog]['id']}", "-H", "Accept: application/octet-stream"))
            if listed["revere_version"] != tag[1:]:
                wrong.append(f"{catalog} is for {listed['revere_version']}")
            plugins = [p for p in listed["plugins"] if p["type"] == "plugin"]
            if "revere_cloud" not in [p["id"] for p in plugins]:
                wrong.append(f"{catalog} doesn't list revere_cloud")
            for p in plugins:
                expected += [p["plugin"], p["manifest"], p["signature"]]
                if there(p["plugin"]) and there(p["manifest"]):
                    manifest = json.loads(gh(f"releases/assets/{files[p['manifest']]['id']}", "-H", "Accept: application/octet-stream"))
                    if (files[p["plugin"]].get("digest"), manifest["revere_version"]) != ("sha256:" + manifest["sha256"], tag[1:]):
                        wrong.append(f"{p['plugin']} isn't the file its .json describes")
        missing = [name for name in expected if name not in files]
        if missing:
            wrong.append("missing: " + ", ".join(missing))
        c.say(not wrong, f"{platform}: all {len(expected)} files", f"{platform}: " + "; ".join(wrong))


def main():
    parser = argparse.ArgumentParser(description="Turns a finished pre-release into the latest release.")
    parser.add_argument("version", help="for example v1.2.3")
    parser.add_argument("--go", action="store_true", help="make it public; only for the workflow. Without this it only checks")
    args = parser.parse_args()
    tag = args.version.strip()
    if not number(tag):
        sys.exit(f"STOP: '{tag}' isn't a version like v1.2.3")

    # First, and whatever comes after: the workflow's second job, which names the environment, starts only if this passes.
    c = Check()
    check_environment(c)
    if c.problems:
        sys.exit("\nThe environment has to be set up first. Nothing was changed.")

    try:
        gh(f"git/ref/tags/{tag}")
        commit = get(f"commits/tags/{tag}")["sha"]
    except Missing:
        sys.exit(f"STOP: there's no tag {tag}")
    try:
        release = get(f"releases/tags/{tag}")
    except Missing:
        sys.exit(f"STOP: {tag} has no release page")
    latest = get("releases/latest")["tag_name"]

    if not release["prerelease"]:
        if latest == tag:
            print(f"{tag} is already the latest release. Nothing to do.")
            return
        sys.exit(f"STOP: {tag} is a normal release already, and the latest is {latest}. Nothing was changed.")

    print(f"ok   {tag} is on {commit[:8]}, and its page is a pre-release")
    c.say(number(latest) is not None and number(tag) > number(latest), f"it's newer than the latest release, {latest}",
          f"it isn't newer than the latest release, {latest}")
    if args.go:
        check_approval(c)
    check_builds(c, tag, commit)
    check_files(c, tag, release["assets"])

    notes, quotes = without_prerelease_quote(release["body"] or "")
    c.say(len(notes) > 1, f"the notes, {len(notes.splitlines())} lines", "there are no notes")
    if quotes == 1:
        print("     The quote that says this is a pre-release will be taken out.")
    elif quotes:
        c.say(False, "", f"{quotes} quotes in the notes say this is a pre-release: please look, and leave one at most")
    if re.search(r"this is an? pre[- ]?release", re.sub(r"[\s>*_`\[]+", " ", notes), re.IGNORECASE):
        c.say(False, "", "the notes still say that this is a pre-release: only a quote that starts with it is taken out")
    elif re.search(r"pre-?release", notes, re.IGNORECASE):
        print("     Please look: they still say \"pre-release\" somewhere.")

    print("\nThe notes as they'll be published:\n" + "\n".join("  | " + line for line in notes.splitlines()))

    if c.problems:
        sys.exit(f"\n{tag} isn't ready: {c.problems} of the points above. Nothing was changed.")
    if not args.go:
        print(f"\n{tag} is ready. Nothing was changed.")
        return

    gh(f"releases/{release['id']}", "-X", "PATCH", "--input", "-",
       body={"prerelease": False, "make_latest": "true", "body": notes})
    release, latest = get(f"releases/tags/{tag}"), get("releases/latest")["tag_name"]
    print(f"\npre-release: {str(release['prerelease']).lower()}\nlatest release: {latest}\n{release['html_url']}")
    if release["prerelease"] or latest != tag:
        sys.exit(f"STOP: {tag} should be the latest release now, and isn't. Look at its page.")


if __name__ == "__main__":
    main()
