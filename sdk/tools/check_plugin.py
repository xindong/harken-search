#!/usr/bin/env python3
"""Check a plugin against the plugin standards.

    python check_plugin.py <plugin folder> --package <built package> --runner <HarkenPluginCheck.exe>

Every standard gets one line: PASS, FAIL, or LOOK where a person has to decide, with what there
is to look at. The exit code is 0 when nothing failed.
"""

from __future__ import annotations

import argparse
import json
import re
import struct
import subprocess
import sys
import zipfile
from pathlib import Path

PLATFORM = "win-x64"
LANGUAGES = ("zh", "en", "ja")
USES = {"system-audio", "microphone", "export", "library", "player", "network", "programs"}

# Part of every supported Windows. The C and C++ runtimes are not, so a plugin carries its own.
SYSTEM_LIBRARIES = {
    "advapi32", "avrt", "bcrypt", "cfgmgr32", "combase", "comctl32", "comdlg32", "crypt32", "d2d1", "d3d11", "dwmapi", "dwrite",
    "dxgi", "gdi32", "gdiplus", "imm32", "iphlpapi", "kernel32", "kernelbase", "mf", "mfplat", "mfreadwrite", "mfuuid", "mmdevapi",
    "msacm32", "ntdll", "ole32", "oleaut32", "opengl32", "powrprof", "propsys", "rpcrt4", "secur32", "setupapi", "shcore", "shell32",
    "shlwapi", "user32", "userenv", "uxtheme", "version", "windowscodecs", "winhttp", "wininet", "winmm", "ws2_32", "wtsapi32",
}
NEEDS = {
    "network": re.compile(r"^(winhttp|wininet|ws2_32|urlmon)!", re.I),
    "programs": re.compile(r"!(CreateProcess|ShellExecute|WinExec)", re.I),
}
AUDIO_DEVICES = struct.pack("<IHH", 0xBCDE0395, 0xE52F, 0x467C) + bytes.fromhex("8e3dc4579291692e")  # CLSID_MMDeviceEnumerator
LIMITS = {"load_ms": 100, "draw_ms": 2, "hidden_ms": 0.1}
OWN_WINDOWS = re.compile(r"!(CreateWindowEx|MessageBox|DialogBox|CreateDialog|TaskDialog)", re.I)
WRITES = re.compile(r"!(CreateFile|MoveFile|ReplaceFile|DeleteFile|CopyFile|RemoveDirectory)", re.I)


class Image:
    """The few things we need to know about a Windows library."""

    def __init__(self, data: bytes):
        self.data = data
        header = struct.unpack_from("<I", data, 0x3C)[0]
        if data[:2] != b"MZ" or data[header:header + 4] != b"PE\0\0":
            raise ValueError("not a Windows library")
        self.machine, count = struct.unpack_from("<HH", data, header + 4)
        optional = header + 24
        if struct.unpack_from("<H", data, optional)[0] != 0x20B:
            raise ValueError("not a 64-bit library")
        self.directories = [struct.unpack_from("<II", data, optional + 112 + 8 * index) for index in range(16)]
        table = optional + struct.unpack_from("<H", data, header + 20)[0]
        self.sections = [struct.unpack_from("<IIII", data, table + 40 * index + 8) for index in range(count)]

    def at(self, address: int) -> int:
        for size, start, raw_size, raw in self.sections:
            if start <= address < start + max(size, raw_size):
                return address - start + raw
        raise ValueError("broken library")

    def text(self, address: int) -> str:
        begin = self.at(address)
        return self.data[begin:self.data.index(b"\0", begin)].decode("ascii", "replace")

    def exports(self) -> list[str]:
        address, size = self.directories[0]
        if not size:
            return []
        begin = self.at(address)
        count = struct.unpack_from("<I", self.data, begin + 24)[0]
        names = self.at(struct.unpack_from("<I", self.data, begin + 32)[0])
        return [self.text(struct.unpack_from("<I", self.data, names + 4 * index)[0]) for index in range(count)]

    def imports(self) -> list[str]:
        """"library!function" for everything the library asks Windows for, delayed ones included."""
        found = []
        for directory, step, name_at, table_at in ((1, 20, 12, 0), (13, 32, 4, 16)):
            address, size = self.directories[directory]
            if not size:
                continue
            entry = self.at(address)
            while True:
                name, table = (struct.unpack_from("<I", self.data, entry + offset)[0] for offset in (name_at, table_at))
                if not name:
                    break
                if directory == 1 and not table:
                    table = struct.unpack_from("<I", self.data, entry + 16)[0]
                library = re.sub(r"\.dll$", "", self.text(name), flags=re.I)
                slot = self.at(table)
                while (value := struct.unpack_from("<Q", self.data, slot)[0]) != 0:
                    found.append(f"{library}!" + (f"#{value & 0xFFFF}" if value >> 63 else self.text((value & 0x7FFFFFFF) + 2)))
                    slot += 8
                entry += step
        return found


class Report:
    def __init__(self):
        self.lines: list[tuple[str, str, str]] = []

    def add(self, standard: str, verdict: str, detail: str):
        self.lines.append((standard, verdict, detail))

    def judge(self, standard: str, problems: list[str], fine: str):
        self.add(standard, "FAIL" if problems else "PASS", "; ".join(problems) if problems else fine)


def check_sources(folder: Path, report: Report) -> None:
    sources = [path for path in folder.rglob("*") if path.suffix.lower() in {".c", ".cc", ".cpp", ".h", ".hpp", ".inl"}
               and "build" not in path.relative_to(folder).parts]
    outside = [] if sources else ["there is no source to look at"]
    for path in sources:
        for number, line in enumerate(path.read_text(encoding="utf-8", errors="replace").splitlines(), 1):
            match = re.match(r'\s*#\s*include\s*(["<])([^">]+)[">]', line)
            if not match:
                continue
            name = match[2]
            local = (path.parent / name).resolve()
            inside = local.is_file() and folder.resolve() in local.parents
            if "imgui" in name.lower() or (match[1] == '"' and not inside and Path(name).name != "harken_plugin.h"):
                outside.append(f"{path.relative_to(folder).as_posix()}:{number} includes {name}")
    report.judge("S1", outside, f"{len(sources)} source files include nothing of Harken but harken_plugin.h")

    texts, problems = {}, []
    for language in LANGUAGES:
        path = folder / "locale" / f"{language}.json"
        try:
            texts[language] = json.loads(path.read_text(encoding="utf-8"))
        except (OSError, ValueError) as error:
            problems.append(f"locale/{language}.json: {error}")
    for language, entries in texts.items():
        missing = set().union(*texts.values()) - {key for key, value in entries.items() if isinstance(value, str) and value.strip()}
        if missing:
            problems.append(f"locale/{language}.json lacks {', '.join(sorted(missing))}")
    used = set()
    for path in sources:
        used |= set(re.findall(r'\b[Tt]ext\s*\(\s*(?:[^,()"]+,\s*)?"([^"]+)"\s*\)', path.read_text(encoding="utf-8", errors="replace")))
    unknown = used - set(texts.get("en", {}))
    if unknown:
        problems.append(f"used in the source but not in locale/: {', '.join(sorted(unknown))}")
    report.judge("U2", problems, f"{len(texts.get('en', {}))} texts in {', '.join(LANGUAGES)}; read them once for tone and length")

    notice = folder / "NOTICE"
    foreign = [path.name for path in (folder / "third_party").glob("*") if path.is_dir()]
    text = notice.read_text(encoding="utf-8", errors="replace") if notice.is_file() else ""
    problems = ["NOTICE is missing"] if not text.strip() else [f"NOTICE does not mention {name}" for name in foreign if name.lower() not in text.lower()]
    if problems:
        report.add("S4", "FAIL", "; ".join(problems))
    else:
        report.add("S4", "LOOK", f"third_party/: {', '.join(foreign) or 'nothing'}; is anything else copied, and may it be passed on?")


def check_package(package: Path, report: Report) -> dict:
    with zipfile.ZipFile(package) as source:
        files = {name: source.read(name) for name in source.namelist()}
    manifest = json.loads(files["plugin.json"])
    library = manifest["platforms"][PLATFORM]
    content = [name for name in files if not name.startswith("files.json")]
    problems = [f"{name}: only A-Z a-z 0-9 - _ ." for name in content if not re.fullmatch(r"[A-Za-z0-9_-][A-Za-z0-9_.-]*(/[A-Za-z0-9_-][A-Za-z0-9_.-]*)*", name)]
    if len(content) > 64:
        problems.append(f"{len(content)} files, 64 are allowed")
    report.judge("S3", problems, f"{len(content)} files, {package.stat().st_size / 1024:.0f} KB")

    image = Image(files[library])
    imports = image.imports()
    libraries = {entry.split("!")[0].lower() for entry in imports}
    others = sorted(name for name in libraries if name not in SYSTEM_LIBRARIES and not name.startswith(("api-ms-win-core-", "ext-ms-win-")))
    problems = [f"needs {name}.dll, which Windows does not bring" for name in others]
    problems += [f"a second library: {name}" for name in content if name.lower().endswith((".dll", ".exe")) and name != library]
    if image.machine != 0x8664:
        problems.append("not built for x64")
    if image.exports() != ["harken_plugin_entry"]:
        problems.append(f"exports {', '.join(image.exports()) or 'nothing'}, expected harken_plugin_entry alone")
    report.judge("S2", problems, f"one library, needs {', '.join(sorted(libraries))}")

    windows = sorted({entry for entry in imports if OWN_WINDOWS.search(entry)})
    report.judge("U1", [f"opens its own window: {', '.join(windows)}"] if windows else [], "opens no window of its own")

    uses = manifest.get("uses", [])
    problems = [f"plugin.json uses {name}, which does not exist" for name in uses if name not in USES]
    for name, pattern in NEEDS.items():
        reasons = sorted({entry for entry in imports if pattern.search(entry)})
        if reasons and name not in uses:
            problems.append(f"{', '.join(reasons[:4])} means it uses {name}, plugin.json does not say so")
    if AUDIO_DEVICES in files[library] and not {"system-audio", "microphone"} & set(uses):
        problems.append("it opens sound devices, plugin.json says neither system-audio nor microphone")
    report.judge("B4", problems, f"says it uses: {', '.join(uses) or 'nothing'}")

    writes = sorted({entry for entry in imports if WRITES.search(entry)})
    if writes:
        report.add("B3", "LOOK", f"can write files ({', '.join(writes)}); only its data folder and the export folder are allowed")
    else:
        report.add("B3", "PASS", "cannot write files by itself")
    return manifest


def check_running(runner: Path, package: Path, report: Report) -> None:
    def run() -> dict:
        done = subprocess.run([str(runner), str(package)], capture_output=True, text=True, encoding="utf-8", timeout=300)
        try:
            return json.loads(done.stdout)
        except ValueError:
            return {"problem": f"Harken did not survive it: exit {done.returncode} {done.stderr.strip()[:200]}"}

    result = run()
    if result["problem"] != 0:
        report.add("P1", "FAIL", f"does not start: {result}")
        return
    # Whatever else the computer is doing makes a plugin slower, never faster: the best of three counts.
    times = {name: result.get(name, 0) for name in LIMITS}
    for _ in range(2):
        if all(times[name] <= limit for name, limit in LIMITS.items()):
            break
        again = run()
        times = {name: min(time, again.get(name, time)) for name, time in times.items()}
    problems = []
    if times["load_ms"] > LIMITS["load_ms"]:
        problems.append(f"loading takes {times['load_ms']:.0f} ms, 100 are allowed")
    if times["draw_ms"] > LIMITS["draw_ms"]:
        problems.append(f"drawing takes {times['draw_ms']:.2f} ms a frame, 2 are allowed")
    if times["hidden_ms"] > LIMITS["hidden_ms"]:
        problems.append(f"costs {times['hidden_ms']:.2f} ms a frame while hidden")
    report.judge("P1", problems, f"loads in {times['load_ms']:.0f} ms, draws in {times['draw_ms']:.3f} ms, {times['hidden_ms']:.4f} ms while hidden")

    problems = []
    if result["threads_left"] > 0:
        problems.append(f"{result['threads_left']} threads left")
    if result["handles_left"] > 10:
        problems.append(f"{result['handles_left']} handles left")
    if result["memory_left_mb"] > 5:
        problems.append(f"{result['memory_left_mb']:.1f} MB left")
    report.judge("P2", [f"after {result['cycles']} times off and on: {', '.join(problems)}"] if problems else [],
                 f"nothing left after {result['cycles']} times off and on ({result['memory_left_mb']:.1f} MB)")

    cut = result.get("cut_text", [])
    report.judge("U3", [f"cut off: {', '.join(cut[:6])}"] if cut else [], "every text fits in three languages at 100, 150 and 200%")

    problems = [f"wrote {', '.join(result['written_unasked'][:5])} without being asked"] if result["written_unasked"] else []
    if result["asked_unasked"]:
        problems.append("asks the user something right away")
    if problems:
        report.add("B1", "FAIL", "; ".join(problems))
    else:
        report.add("B1", "LOOK", "wrote and asked nothing on its own; does it record or connect before the user says so?")

    missing = [line for line in result["log"] if ": locale/" in line]
    if missing:
        report.add("U2", "FAIL", "; ".join(missing[:5]))
    problems = [] if result["closes"] else ["does not stop while nothing is going on"]
    problems += [line for line in result["log"] if line not in missing]
    if problems:
        report.add("B2", "FAIL", "; ".join(problems[:5]))
    else:
        report.add("B2", "LOOK", f"stops in {result['stop_ms']:.1f} ms when idle; with something unsaved it has to ask first")


def main() -> int:
    parser = argparse.ArgumentParser(description="Check a plugin against the plugin standards.")
    parser.add_argument("folder", type=Path, help="the plugin's own folder")
    parser.add_argument("--package", type=Path, required=True, help="the package built from it")
    parser.add_argument("--runner", type=Path, help="HarkenPluginCheck.exe; without it nothing is run")
    options = parser.parse_args()

    report = Report()
    check_sources(options.folder, report)
    try:
        manifest = check_package(options.package, report)
        if manifest != json.loads((options.folder / "plugin.json").read_text(encoding="utf-8")):
            report.add("S3", "FAIL", "the package was built from another plugin.json")
    except (OSError, KeyError, ValueError, zipfile.BadZipFile, struct.error) as error:
        report.add("S2", "FAIL", f"cannot read the package: {error}")
    if options.runner:
        check_running(options.runner, options.package, report)
    else:
        for standard in ("P1", "P2", "U3", "B1", "B2"):
            report.add(standard, "LOOK", "not measured, HarkenPluginCheck was not given")
    report.add("B5", "LOOK", "when something goes wrong: one reason and one next step")
    report.add("B6", "LOOK", "uninstall it: the user's files are still there")
    report.add("P3", "LOOK", "slow work runs in the background and can be cancelled")

    sys.stdout.reconfigure(encoding="utf-8")
    for standard, verdict, detail in sorted(report.lines):
        print(f"{verdict}  {standard}  {detail}")
    failed = sum(verdict == "FAIL" for _, verdict, _ in report.lines)
    look = sum(verdict == "LOOK" for _, verdict, _ in report.lines)
    print(f"\n{failed} failed, {look} to look at")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
