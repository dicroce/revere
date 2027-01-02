"""Which release is tested from which: the table of old releases, and the runs that come out of it."""
from __future__ import annotations

import hashlib
import itertools
import json
import pathlib
import re

import pytest

from revere_harness.release import linux, mac, suite, versions
from revere_harness.windows import suite as windows_suite
from revere_harness.windows.computer import Windows

CLASSES = {"windows": Windows, "deb": linux.Deb, "deb_arm": linux.DebArm, "appimage": linux.AppImage, "mac": mac.Mac, "mac_intel": mac.IntelMac}
PARTS = {"windows": windows_suite.PARTS, "linux": suite.PARTS, "mac": mac.PARTS}
SYSTEMS = ["windows", "linux", "mac"]


def _number(version: str) -> tuple[int, ...]:
    return tuple(map(int, version.split(".")))


def test_the_table_is_sound():
    old = versions.table()
    assert [e["version"] for e in old] == sorted((e["version"] for e in old), key=_number, reverse=True)
    assert len({e["version"] for e in old}) == len(old) and old[0]["test"] == "full"
    for entry in old:
        kinds = entry.keys() - {"version", "released", "test", "why"}
        assert kinds and kinds <= versions.KINDS.keys(), entry["version"]
        assert entry["test"] in ("full", "short") and entry["why"]
        assert all(re.fullmatch("[0-9a-f]{64}", entry[k]) for k in kinds)
    sums = [e[k] for e in old for k in versions.KINDS if k in e]
    assert len(sums) == len(set(sums)), "the same checksum twice: an entry was copied and not filled in"


def test_every_package_is_the_one_its_test_takes():
    assert CLASSES.keys() == versions.KINDS.keys()
    for name, kind in versions.KINDS.items():
        assert CLASSES[name].package == kind.ending
        assert set(kind.parts) | set(kind.more_parts) <= PARTS[kind.system].keys()
        assert bool(kind.more) == bool(kind.more_parts)
    for system in SYSTEMS:
        assert set(itertools.chain(*(k.parts for k in versions.KINDS.values() if k.system == system))) | {"probe"} == PARTS[system].keys(), "a part nothing runs"


def test_one_short_trial_on_every_machine():
    found = versions.jobs(SYSTEMS, "probe", "1.0.0")
    assert {j["os"] for j in found} == {"windows-2025", "windows-11-arm", "ubuntu-24.04", "ubuntu-24.04-arm", "macos-15", "macos-26", "macos-15-intel"}
    assert all((j["part"], j["first"], j["new"]) == ("probe", "1.0.0", "") for j in found) and len(found) == 8


def test_the_whole_list_is_about_one_new_version():
    found = versions.jobs(SYSTEMS, "all", "1.0.0", "v0.0.58")
    for job in found:
        assert (job["first"], job["new"]) == (("0.0.58", "1.0.0") if job["part"] in ("update", "account") else ("1.0.0", ""))
    assert {j["part"] for j in found if j["os"] == "windows-11-arm"} == {"view", "update", "uninstall"}
    with pytest.raises(ValueError):
        versions.jobs(["linux"], "all", "1.0.0", "0.0.52")      # it has no AppImage in the table
    assert versions.jobs(["mac"], "all", "1.0.0")[0]["os"] == "macos-15"


def test_every_old_release_is_updated_from_on_every_system_it_has_a_package_for():
    old, found = versions.table(), versions.jobs(SYSTEMS, "updates", "1.0.0")
    assert {(j["kind"], j["first"]) for j in found} == {(k, e["version"]) for e in old for k in versions.KINDS if k in e}
    assert all(j["part"] == "update" and j["new"] == "1.0.0" for j in found)
    # Once on the usual machine, and the full ones on the others too.
    more = [j for j in found if j["os"] in ("windows-11-arm", "macos-26")]
    assert {j["first"] for j in more} == {e["version"] for e in old if e["test"] == "full"}
    names = [(j["os"], j["kind"], j["name"]) for j in found]
    assert len(names) == len(set(names)) and len(found) <= 256


def test_only_releases_are_taken(tmp_path, capsys):
    for wrong in ("main", "v1.0", "v1.0.0-rc1", "$(id)", ""):
        with pytest.raises(ValueError):
            versions.release(wrong)
    assert versions.main(["jobs", "--system", "linux", "--what", "probe", "--new", "v1.0"]) == 1
    assert "not a release" in capsys.readouterr().err
    assert versions.main(["jobs", "--system", "linux", "--system", "mac", "--what", "probe", "--new", "v1.0.0"]) == 0
    assert len(json.loads(capsys.readouterr().out)) == 6


def _gh(monkeypatch, content: bytes, names: list[str], page: bytes | None = None) -> list[list[str]]:
    """`page`: what the release page's checksums were made from, if it's something else."""
    ran = []

    def run(args, check, stdout, text=False):
        if args[1] == "api":
            assert check and args[2] == "repos/{owner}/{repo}/releases/tags/v" + ran[0][3].removeprefix("v")
            digest = None if page == b"" else "sha256:" + hashlib.sha256(content if page is None else page).hexdigest()
            return versions.subprocess.CompletedProcess(args, 0, json.dumps({"assets": [{"name": "another", "digest": "sha256:0"}] + [{"name": n, "digest": digest} for n in names]}))
        # What this prints is the file's name and nothing else: a script reads it.
        assert check and stdout is versions.sys.stderr
        ran.append(args)
        for name in names:
            (pathlib.Path(args[args.index("--dir") + 1]) / name).write_bytes(content)
    monkeypatch.setattr(versions.subprocess, "run", run)
    return ran


def test_a_package_with_another_checksum_isnt_taken(monkeypatch, tmp_path, capsys):
    entry = {"version": "0.0.58", "deb": hashlib.sha256(b"right").hexdigest()}
    monkeypatch.setattr(versions, "table", lambda: [entry])
    _gh(monkeypatch, b"right", ["revere-v0.0.58-linux-amd64.deb"])
    assert versions.get("deb", "v0.0.58", tmp_path) == tmp_path / "revere-v0.0.58-linux-amd64.deb"
    _gh(monkeypatch, b"wrong", ["revere-v0.0.58-linux-amd64.deb"])
    assert versions.main(["get", "--kind", "deb", "--version", "v0.0.58", "--dir", str(tmp_path)]) == 1
    assert "instead of" in capsys.readouterr().err
    # The version to test isn't in the table, but its page has a checksum.
    new = ["revere-v1.0.0-linux-amd64.deb"]
    _gh(monkeypatch, b"new", new)
    assert versions.get("deb", "1.0.0", tmp_path).name == new[0]
    _gh(monkeypatch, b"new", new, page=b"another")
    with pytest.raises(ValueError, match="instead of .* .the release page."):
        versions.get("deb", "1.0.0", tmp_path)
    _gh(monkeypatch, b"new", new, page=b"")
    with pytest.raises(ValueError, match="the release page has no checksum for revere-v1.0.0-linux-amd64.deb"):
        versions.get("deb", "1.0.0", tmp_path)
    # A page that was changed together with its file still doesn't fit the table.
    _gh(monkeypatch, b"changed", ["revere-v0.0.58-linux-amd64.deb"])
    with pytest.raises(ValueError, match="from_versions.toml"):
        versions.get("deb", "0.0.58", tmp_path)


def test_a_windows_build_may_come_from_its_run(monkeypatch, tmp_path):
    ran = _gh(monkeypatch, b"x", ["revere-v1.0.1-windows-app-setup.exe", "revere-v1.0.1-windows-cloud-setup.exe"])
    assert versions.get("windows", "123456", tmp_path).name == "revere-v1.0.1-windows-app-setup.exe"
    assert ran[0][:4] == ["gh", "run", "download", "123456"]


@pytest.mark.parametrize("kind, artifact", [("deb", "linux-assets"), ("appimage", "linux-assets"), ("deb_arm", "linux-arm64-assets"),
                                            ("mac", "macos-assets-arm64"), ("mac_intel", "macos-assets-x86_64")])
def test_a_build_lies_beside_the_release_it_updates(monkeypatch, tmp_path, kind, artifact):
    ending = versions.KINDS[kind].ending
    _gh(monkeypatch, b"old", [f"revere-v1.0.0{ending}"])
    monkeypatch.setattr(versions, "table", lambda: [])
    old = versions.get(kind, "1.0.0", tmp_path)
    # Both Linux packages come together. Without a tag they're named after the commit alone.
    both = [f"revere-v8b00e3f3{k.ending}" for k in versions.KINDS.values() if k.artifact == artifact]
    ran = _gh(monkeypatch, b"new", both)
    new = versions.get(kind, "123456", tmp_path)
    assert new == tmp_path / f"revere-v8b00e3f3{ending}" and new.read_bytes() == b"new"
    assert ran[0][:6] == ["gh", "run", "download", "123456", "--name", artifact]
    assert sorted(tmp_path.iterdir()) == sorted([old, new]) and old.read_bytes() == b"old"
    _gh(monkeypatch, b"new", both[:0])
    with pytest.raises(ValueError, match="expected one package from the run, found 0"):
        versions.get(kind, "123456", tmp_path)


def test_every_package_can_come_from_a_build_run():
    here = pathlib.Path(versions.__file__).parents[4] / ".github" / "workflows"
    builds = "".join((here / f"build-{name}.yml").read_text() for name in ("windows", "linux", "linux-arm64", "macos")).replace("${{ matrix.arch }}", "ARCH")
    for kind in versions.KINDS.values():
        named = kind.artifact.replace("arm64", "ARCH").replace("x86_64", "ARCH") if kind.system == "mac" else kind.artifact
        assert f"name: {named}\n" in builds, kind
