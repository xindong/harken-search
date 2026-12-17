#!/usr/bin/env python3
"""Start a plugin: python new_plugin.py <author.name> --name "Shown Name" """

from __future__ import annotations

import argparse
import json
import re
import sys
from pathlib import Path

TEMPLATE = Path(__file__).resolve().parent.parent / "template"

# What each kind of plugin usually needs; plugin.json is the place to change it later.
USES = {
    "panel": [],
    "process": ["export"],
    "connect": ["library"],
    "source": ["library", "player"],
}


def main() -> int:
    parser = argparse.ArgumentParser(description="Start a Harken plugin from the template.")
    parser.add_argument("id", help="author.name, lower case, for example harken.loopback")
    parser.add_argument("--type", choices=USES, default="panel")
    parser.add_argument("--name", help="what users see, the same in every language")
    parser.add_argument("--author", help="shown in Settings, the part before the dot by default")
    parser.add_argument("--out", type=Path, default=Path("plugins"), help="folder the plugin's own folder goes into")
    options = parser.parse_args()

    if not re.fullmatch(r"[a-z0-9]+(-[a-z0-9]+)*\.[a-z0-9]+(-[a-z0-9]+)*", options.id) or len(options.id) > 48:
        parser.error("the id looks like author.name: lower case letters, digits and dashes")
    author, word = options.id.split(".")
    name = options.name or word.replace("-", " ").title()
    values = {
        "@ID@": options.id,
        "@NAME@": name,
        "@AUTHOR@": options.author or author,
        "@TARGET@": "".join(part.title() for part in re.split(r"[^A-Za-z0-9]+", f"{author} {word}")),
        "@USES@": ", ".join(f'"{use}"' for use in USES[options.type]),
    }

    folder = options.out / word
    if folder.exists():
        parser.error(f"{folder} already exists")
    for source in sorted(TEMPLATE.rglob("*")):
        if source.is_dir():
            continue
        text = source.read_text(encoding="utf-8")
        for key, value in values.items():
            quoted = source.suffix == ".json" and key != "@USES@"
            text = text.replace(key, json.dumps(value, ensure_ascii=False)[1:-1] if quoted else value)
        target = folder / source.relative_to(TEMPLATE)
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_text(text, encoding="utf-8", newline="\n")
    print(folder)
    return 0


if __name__ == "__main__":
    sys.exit(main())
