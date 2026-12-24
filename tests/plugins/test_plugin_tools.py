"""The way a plugin is made: template, build, package, check. And that the check notices mistakes."""
from __future__ import annotations

import argparse
import hashlib
import json
import shutil
import subprocess
import sys
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
TOOLS = ROOT / "sdk/tools"
sys.path.insert(0, str(TOOLS))
import pack_plugin  # noqa: E402


def run(*command, **options) -> subprocess.CompletedProcess:
    return subprocess.run([str(part) for part in command], capture_output=True, text=True, encoding="utf-8", errors="replace", **options)


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--build-dir", type=Path, required=True)
    parser.add_argument("--probe", type=Path, required=True)
    parser.add_argument("--runner", type=Path, required=True)
    parser.add_argument("--cmake", default="cmake")
    options = parser.parse_args()
    folder = options.build_dir.resolve() / "build" # a name the checks must not trip over
    shutil.rmtree(folder, ignore_errors=True)
    folder.mkdir(parents=True)

    def build(source: Path, name: str) -> tuple[Path, Path]:
        out = folder / name
        for command in (("-S", source, "-B", out, f"-DHARKEN_SDK={(ROOT / 'sdk').as_posix()}"), ("--build", out, "--config", "Release")):
            done = run(options.cmake, *command)
            assert done.returncode == 0, done.stdout + done.stderr
        target = Path(json.loads((source / "plugin.json").read_text(encoding="utf-8"))["platforms"]["win-x64"]).name
        return next(out.rglob("*.harkenplugin")), next(out.rglob(target))

    # From the template to a package with three commands.
    assert run(sys.executable, TOOLS / "new_plugin.py", "Not.Valid", "--out", folder).returncode != 0
    made = run(sys.executable, TOOLS / "new_plugin.py", "test.from-template", "--name", "Made", "--out", folder)
    assert made.returncode == 0, made.stderr
    assert run(sys.executable, TOOLS / "new_plugin.py", "test.from-template", "--out", folder).returncode != 0, "must not overwrite"
    odd = 'A "B" \\ C'
    assert run(sys.executable, TOOLS / "new_plugin.py", "test.odd", "--name", odd, "--author", odd, "--out", folder).returncode == 0
    written = json.loads((folder / "odd/plugin.json").read_text(encoding="utf-8"))
    assert (written["name"], written["author"]) == (odd, odd), written
    assert (folder / "odd/NOTICE").read_text(encoding="utf-8").startswith(odd + "\n")
    plugin = folder / "from-template"
    package, library = build(plugin, "build")

    def check(source=plugin, packed=package, runner=options.runner) -> dict[str, str]:
        done = run(sys.executable, TOOLS / "check_plugin.py", source, "--package", packed, "--runner", runner)
        verdicts = {}
        for line in done.stdout.splitlines():
            parts = line.split(maxsplit=2)
            if len(parts) == 3 and parts[0] in {"PASS", "FAIL", "LOOK"} and verdicts.get(parts[1]) != "FAIL":
                verdicts[parts[1]] = parts[0]
        failed = [name for name, verdict in verdicts.items() if verdict == "FAIL"]
        assert (done.returncode != 0) == bool(failed), done.stdout + done.stderr
        return verdicts

    verdicts = check()
    assert set(verdicts) == {"U1", "U2", "U3", "B1", "B2", "B3", "B4", "B5", "B6", "P1", "P2", "P3", "S1", "S2", "S3", "S4"}, verdicts
    assert "FAIL" not in verdicts.values(), verdicts

    # A change in the texts alone ends up in the package, too.
    english = plugin / "locale/en.json"
    before = english.read_bytes()
    english.write_bytes(before + b"\n")
    build(plugin, "build")
    with zipfile.ZipFile(package) as source:
        assert source.read("locale/en.json") == before + b"\n"
    english.write_bytes(before)
    build(plugin, "build")

    # So does every plugin in this repository, built the way anybody would build it.
    for manifest in sorted((ROOT / "plugins").glob("*/plugin.json")):
        source = manifest.parent
        verdicts = check(source, build(source, f"build-{source.name}")[0])
        assert "FAIL" not in verdicts.values(), (source.name, verdicts)

    # Slow once is the computer, slow every time is the plugin.
    measured = {**json.loads(run(options.runner, package).stdout), "load_ms": 20, "draw_ms": 0.1, "hidden_ms": 0.01}
    moody = folder / "moody.cmd"
    moody.write_text('@echo off\nif exist "%~dp0again" (type "%~dp0then.json") else (type "%~dp0first.json" & echo.>"%~dp0again")\n', encoding="ascii")
    for first, then, verdict in (({}, {}, "PASS"), ({"load_ms": 400}, {}, "PASS"), ({"load_ms": 400}, {"load_ms": 300}, "FAIL"), ({"draw_ms": 9}, {"draw_ms": 8}, "FAIL")):
        (folder / "again").unlink(missing_ok=True)
        (folder / "first.json").write_text(json.dumps({**measured, **first}), encoding="ascii")
        (folder / "then.json").write_text(json.dumps({**measured, **then}), encoding="ascii")
        assert check(runner=moody)["P1"] == verdict, (first, then)

    # The same input gives the same package.
    again = folder / "again.harkenplugin"
    pack_plugin.write(again, pack_plugin.collect(plugin, library))
    assert hashlib.sha256(again.read_bytes()).digest() == hashlib.sha256(package.read_bytes()).digest()

    def changed(name: str, change, dll: Path = library) -> dict[str, str]:
        copy = folder / name
        shutil.copytree(plugin, copy)
        change(copy)
        packed = folder / f"{name}.harkenplugin"
        pack_plugin.write(packed, pack_plugin.collect(copy, dll))
        return check(copy, packed)

    def manifest(**values):
        def change(copy: Path):
            path = copy / "plugin.json"
            path.write_text(json.dumps({**json.loads(path.read_text(encoding="utf-8")), **values}), encoding="utf-8")
        return change

    def edit(file: str, old: str, new: str):
        def change(copy: Path):
            text = (copy / file).read_text(encoding="utf-8")
            assert old in text, (file, old)
            (copy / file).write_text(text.replace(old, new), encoding="utf-8")
        return change

    def only(verdicts: dict[str, str], *expected: str):
        failed = {name for name, verdict in verdicts.items() if verdict == "FAIL"}
        assert failed == set(expected), verdicts

    only(changed("missing-text", edit("locale/ja.json", '"count"', '"counted"')), "U2")
    only(changed("uses-imgui", edit("src/plugin.cpp", "#include <cstdio>", '#include <cstdio>\n#include "../../src/AppState.h"\n#include "imgui.h"')), "S1")
    only(changed("long-text", edit("locale/en.json", '"Clicked"', f'"{"Clicked so many times " * 4}"')), "U3")
    only(changed("unknown-ability", manifest(uses=["teleport"])), "B4")
    only(changed("no-notice", lambda copy: (copy / "NOTICE").unlink()), "S4")
    # The test library is built like an ordinary program: it needs the C++ runtime.
    assert changed("needs-runtime", lambda copy: None, options.probe)["S2"] == "FAIL"

    broken = folder / "renamed"
    shutil.copytree(plugin, broken)
    (broken / "assets").mkdir()
    (broken / "assets/图标.png").write_bytes(b"x")
    refused = run(sys.executable, TOOLS / "pack_plugin.py", broken, "--library", library, "--out", folder)
    assert refused.returncode != 0 and "file names" in refused.stderr, refused

    with zipfile.ZipFile(package) as source:
        assert sorted(source.namelist()) == sorted(["plugin.json", "files.json", "NOTICE", "win-x64/TestFromTemplate.dll",
                                                    "locale/zh.json", "locale/en.json", "locale/ja.json"])
    print("ok")
    return 0


if __name__ == "__main__":
    sys.exit(main())
