"""Code moved out of src/main.cpp stays under the checks that were written for all of main.cpp.

main_cpp_split_guards.json holds every "must not appear" and "at most / exactly N times"
check that other tests run on the whole text of main.cpp. Those tests only see main.cpp,
so the same checks run here on the files listed in main_cpp_split_files.py.
"""
import json
import re
from functools import lru_cache
from pathlib import Path

import pytest

from main_cpp_split_files import MAIN_CPP_SPLIT_FILES

ROOT = Path(__file__).resolve().parents[1]
DATA = json.loads((ROOT / "tests" / "main_cpp_split_guards.json").read_text(encoding="utf-8"))
CHECKS = DATA["checks"]
ALLOWED = DATA["allowed_declarations"]
COMPARE = {
    "==": lambda count, limit: count == limit,
    "<=": lambda count, limit: count <= limit,
    "<": lambda count, limit: count < limit,
}
# test_core_workspace_style_boundary.py cuts these parts out of main.cpp before it collects the pushes.
NOT_DIRECT_PUSHES = (
    ("const auto pushDockToolBodyStyle", "constexpr float kDockShellVerticalInset"),
    ("const auto pushDockedToolAppearance", "const auto popDockedToolAppearance"),
)


@lru_cache(maxsize=None)
def read(name):
    return (ROOT / name).read_text(encoding="utf-8")


def needle(term):
    # Names the release compliance scan rejects are stored in pieces.
    return "".join(term.get("text", term.get("regex", "")))


def whole_declaration(item):
    return re.compile(f"^{re.escape(item['text'])}$", flags=re.MULTILINE)


def spans(name, term):
    """Matches of one check in one file, as (line number, line). Files are never joined."""
    text = read(name)
    for step in term.get("prepare", ()):
        if step[0] == "sub":
            text = re.sub(step[1], step[2], text, flags=step[3])
        elif step[0] == "replace":
            text = text.replace(step[1], step[2])
        elif step[0] == "lower":
            text = text.lower()
        else:
            raise AssertionError(f"unknown step {step}")
    for item in ALLOWED:
        if item["file"] == name and item["check"] == needle(term):
            # One entry lets one whole declaration through. A repeated or changed one counts.
            text = whole_declaration(item).sub(lambda match: "\n" * match[0].count("\n"), text, count=1)
    pattern = needle(term) if "regex" in term else re.escape(needle(term))
    lines = text.split("\n")
    found = []
    for match in re.finditer(pattern, text, flags=term.get("flags", 0)):
        number = text.count("\n", 0, match.start()) + 1
        found.append((number, lines[number - 1].strip()[:160]))
    return found


def origin(check):
    return ", ".join(f"{test}:{line}" for test, line in check["from"])


def test_every_split_file_is_listed_once_and_exists():
    assert len(set(MAIN_CPP_SPLIT_FILES)) == len(MAIN_CPP_SPLIT_FILES)
    missing = [name for name in MAIN_CPP_SPLIT_FILES if not (ROOT / name).is_file()]
    assert not missing, missing


def test_split_sources_are_built_on_windows_and_macos():
    cmake = read("CMakeLists.txt")
    platforms = cmake.split("# Platform abstraction layer", 1)[1]
    windows, macos = platforms.split("\nelseif(APPLE)", 1)
    macos = macos.split("\nendif()", 1)[0]
    for platform, block in (("Windows", windows), ("macOS", macos)):
        built = [line.strip() for line in block.splitlines()]
        assert built.count("src/main.cpp") == 1, f"{platform} source list was not found"
        wrong = [name for name in MAIN_CPP_SPLIT_FILES if name.endswith(".cpp") and built.count(name) != 1]
        assert not wrong, f"not in the {platform} source list exactly once: {wrong}"


@pytest.mark.parametrize("name", MAIN_CPP_SPLIT_FILES)
def test_code_forbidden_in_main_cpp_stays_out_of(name):
    found = [
        f"{name}:{number}: {line}\n    {needle(check)!r} must not appear, see {origin(check)}"
        for check in CHECKS
        if check["kind"] == "absent"
        for number, line in spans(name, check)
    ]
    assert not found, "\n" + "\n".join(found)


def test_counts_include_the_split_files():
    wrong = []
    for check in CHECKS:
        if check["kind"] != "count":
            continue
        total = 0
        places = []
        for term in check.get("terms", [check]):
            for name in ("src/main.cpp", *check.get("also", ()), *MAIN_CPP_SPLIT_FILES):
                found = spans(name, term)
                total += term.get("sign", 1) * len(found)
                places += [f"    {name}:{number}: {line}" for number, line in found]
        if not COMPARE[check["op"]](total, check["n"]):
            what = " minus ".join(repr(needle(term)) for term in check.get("terms", [check]))
            wrong.append(f"{what}: {total}, expected {check['op']} {check['n']}, see {origin(check)}")
            wrong += places[:20]
    assert not wrong, "\n" + "\n".join(wrong)


def test_named_style_pushes_have_matching_pops():
    wrong = []
    main = direct = read("src/main.cpp")
    for start, end in NOT_DIRECT_PUSHES:
        first = main.index(start)
        direct = direct.replace(main[first : main.index(end, first)], "")
    for check in CHECKS:
        if check["kind"] != "balance":
            continue
        every_push = re.findall(needle(check), direct, flags=check.get("flags", 0))
        for name in MAIN_CPP_SPLIT_FILES:
            opened = re.findall(needle(check), read(name), flags=check.get("flags", 0))
            every_push += opened
            for variable in sorted(set(opened)):
                closed = read(name).count(check["close"].format(variable))
                if closed != opened.count(variable):
                    wrong.append(f"{name}: {variable} opened {opened.count(variable)}, closed {closed}, see {origin(check)}")
        assert every_push, f"no push found any more, see {origin(check)}"
        # A split file can also pop what main.cpp pushed, so main.cpp and all split files have to add up.
        for variable in sorted(set(every_push)):
            pops = {name: read(name).count(check["close"].format(variable)) for name in ("src/main.cpp", *MAIN_CPP_SPLIT_FILES)}
            if sum(pops.values()) != every_push.count(variable):
                where = ", ".join(f"{name} {count}" for name, count in pops.items() if count)
                wrong.append(f"{variable} opened {every_push.count(variable)}, closed {sum(pops.values())} ({where}), see {origin(check)}")
    assert not wrong, "\n" + "\n".join(wrong)


def test_allowed_declarations_are_there_exactly_once():
    known = {needle(term) for check in CHECKS for term in check.get("terms", [check])}
    for item in ALLOWED:
        assert item["reason"].strip(), item
        assert item["check"] in known, f"no such check any more: {item}"
        assert item["text"].count(item["check"]) == 1, f"lets more than one use through: {item}"
        found = len(whole_declaration(item).findall(read(item["file"])))
        assert found == 1, f"expected the whole declaration exactly once, found {found}: {item}"
        # Any other spelling of the same name, such as a space before the bracket, would slip past the counts.
        symbol = re.search(r"\w+", item["check"])[0]
        used = len(re.findall(rf"\b{symbol}\b", read(item["file"])))
        assert used == 1, f"{symbol} belongs in this file only in that declaration, found {used} times: {item}"
