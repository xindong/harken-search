#!/usr/bin/env python3
"""Pack a plugin: python pack_plugin.py <plugin folder> --library <built dll> --out <folder>"""

from __future__ import annotations

import argparse
import hashlib
import json
import re
import sys
import zipfile
from pathlib import Path

PLATFORM = "win-x64"
MAX_FILES = 64
MAX_BYTES = 64 * 1024 * 1024
NAME = re.compile(r"[A-Za-z0-9_-][A-Za-z0-9_.-]*")


def collect(folder: Path, library: Path) -> dict[str, bytes]:
    """Every file of the package except files.json and its signature."""
    manifest = json.loads((folder / "plugin.json").read_text(encoding="utf-8"))
    files = {"plugin.json": (folder / "plugin.json").read_bytes(), manifest["platforms"][PLATFORM]: library.read_bytes()}
    for pattern in ("locale/*.json", "assets/**/*", "LICENSE", "NOTICE"):
        for path in folder.glob(pattern):
            if path.is_file():
                files[path.relative_to(folder).as_posix()] = path.read_bytes()
    bad = [name for name in files if not all(NAME.fullmatch(part) and not part.endswith(".") for part in name.split("/"))]
    if bad:
        raise ValueError(f"file names may only use A-Z a-z 0-9 - _ . : {', '.join(bad)}")
    if len(files) > MAX_FILES or sum(map(len, files.values())) > MAX_BYTES:
        raise ValueError(f"a package holds at most {MAX_FILES} files and {MAX_BYTES // 1024 // 1024} MB")
    return files


def listing(files: dict[str, bytes]) -> bytes:
    entries = [{"path": name, "size": len(data), "sha256": hashlib.sha256(data).hexdigest()} for name, data in sorted(files.items())]
    return json.dumps({"schema": 1, "product": "harken-plugin", "files": entries}, separators=(",", ":")).encode()


def write(path: Path, files: dict[str, bytes], signature: str | None = None) -> None:
    """The same input always gives the same bytes."""
    everything = {**files, "files.json": listing(files)}
    if signature:
        everything["files.json.sig"] = signature.encode()
    path.parent.mkdir(parents=True, exist_ok=True)
    with zipfile.ZipFile(path, "w", zipfile.ZIP_DEFLATED, compresslevel=9) as package:
        for name, data in sorted(everything.items()):
            entry = zipfile.ZipInfo(name, (1980, 1, 1, 0, 0, 0))
            entry.compress_type = zipfile.ZIP_DEFLATED
            package.writestr(entry, data)


def main() -> int:
    parser = argparse.ArgumentParser(description="Pack a Harken plugin.")
    parser.add_argument("folder", type=Path)
    parser.add_argument("--library", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    options = parser.parse_args()
    try:
        files = collect(options.folder, options.library)
    except (OSError, KeyError, ValueError) as error:
        print(f"pack_plugin: {error}", file=sys.stderr)
        return 1
    version = json.loads(files["plugin.json"])["version"]
    path = options.out / f"{options.library.stem}-{version}-{PLATFORM}.harkenplugin"
    write(path, files)
    print(f"{path}  sha256 {hashlib.sha256(path.read_bytes()).hexdigest()}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
