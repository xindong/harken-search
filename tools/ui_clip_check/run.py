"""Run the native capture matrix, or replay its saved geometry without starting an app."""
from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path
import sqlite3
import struct
import subprocess
import sys
import time

if __package__:
    from . import check, native, report as html_report
else:
    sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
    from ui_clip_check import check, native, report as html_report


def save(path, data):
    path.write_text(json.dumps(data, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def validate_image(folder, frame):
    filename = frame.get("image", "")
    if not filename.endswith(".png") or not filename[:-4].isdigit():
        raise ValueError(f"Missing capture on {frame['page']}")
    with (folder / filename).open("rb") as f:
        header = f.read(24)
        if (len(header) != 24 or header[:8] != b"\x89PNG\r\n\x1a\n" or header[12:16] != b"IHDR"
                or list(struct.unpack(">II", header[16:])) != frame["pixels"]):
            raise ValueError(f"Invalid PNG or backing size: {filename}")
        f.seek(-12, 2)
        if f.read()[4:8] != b"IEND":
            raise ValueError(f"Truncated PNG: {filename}")


def best_view(frame, control, frames):
    """Keep the verdict from the first view, select a detail shot only for visibility."""
    def visible(f):
        scores = []
        for item in f["controls"]:
            if item["id"] != control:
                continue
            box, clip = item["box"], item["clip"]
            scores.append(max(0, min(box[3], clip[3]) - max(box[1], clip[1])))
        return max(scores, default=0)
    return max([frame] + [f for f in frames if f["page"] == frame["page"] and f.get("detail")],
               key=visible)


def evaluate(folder, record, scale, window, lang, rules, platform):
    frames = record["frames"]
    main = [f for f in frames if not f.get("detail")]
    pages = [f["page"] for f in main]
    if len(pages) != len(set(pages)) or not pages or pages[0] != "results":
        raise ValueError("No unique overview for each surface")
    declared = ["results"] + (["status"] if "status" in pages else []) + [f"settings.{number}" for number in record["pages"]]
    if pages != declared:
        raise ValueError(f"Settings navigation and actual frames differ: {declared} vs {pages}")
    viewport = main[0]["viewport"]
    client = [viewport[2] - viewport[0], viewport[3] - viewport[1]]
    if window == "min":
        if client != [880, 560]:
            raise ValueError(f"Wrong minimum client size {client}")
    elif ((platform == "darwin" and client != [1180, 760]) or
          (platform == "win32" and (client[0] <= 880 or client[1] <= 560))):
        raise ValueError(f"Wrong default window size {client}")
    if len({f["image"] for f in frames}) != len(frames):
        raise ValueError("Repeated capture image")
    for f in frames:
        validate_image(folder / "frames", f)
        vp = f["viewport"]
        size = [vp[2] - vp[0], vp[3] - vp[1]]
        if (f["language"] != native.LANG[lang] or f["scale"] != scale or
                abs(f["uiScale"] * 100 - scale) > .01 or size != client):
            raise ValueError(f"Actual locale, scale or window differs from {folder.name}")
    failures = []
    for f in main:
        page = f["page"]
        issues = check.inspect_frame(f, rules)
        ids = {c["id"] for c in f["controls"]}
        if page.startswith("settings."):
            required = {"settings-title", "page-title", "search", "close", "footer-status", "done"}
            required.update(f"nav.{n}" for n in record["pages"])
        elif page == "status":
            required = set()  # status_measurement checks ink and exact run counts.
        else:
            required = {"heading.0"}
            if f.get("first") is not None and not any(i["kind"] == "no-full-row" for i in issues):
                required.add("file-name")
        for key in sorted(required - ids):
            issues.append(dict(page=page, kind="missing-geometry", control=key))
        for item in f["controls"]:
            key = item["id"]
            if (key in {"file-name", "done"} or key.startswith(("nav.", "heading.", "label.", "value."))):
                if "text" not in item:
                    issues.append(dict(page=page, kind="missing-geometry", control=key + ".text"))
        for issue in issues:
            chosen = best_view(f, issue["control"], frames)
            issue.update(image=chosen["image"], frame=chosen["frame"], measuredFrame=f["frame"])
            failures.append(issue)
    for page in check.coverage_errors(pages, rules):
        if page in pages:
            continue  # unregistered-page was attributed to its actual frame above.
        failures.append(dict(page=page, control="navigation", kind="missing-page",
                             image=main[-1]["image"], frame=main[-1]["frame"]))
    result = main[0]
    row = (check.row_measurement(result) if all(k in result for k in ("body", "table", "pitch"))
           else dict(fits=False))
    status = next((f for f in main if f["page"] == "status"), {})
    return dict(case=folder.name, scale=scale, window=window, language=lang, size=client,
                status=check.status_measurement(status, rules), dpi=result["dpi"],
                uiScale=result["uiScale"], effectiveScale=result["dpi"] * result["uiScale"],
                pages=pages, row=row, frames=len(frames), controls=sum(len(f["controls"]) for f in main),
                failures=failures)


def run(args):
    start = time.monotonic()
    rules = check.registry()
    out = args.output.resolve()
    if args.replay:
        session = json.loads((out / "session.json").read_text(encoding="utf-8"))
        combinations = session["combinations"]
        if args.negative == "unregistered":
            # Treat the actual first navigation entry as a new, not-yet-registered page.
            rules["pages"].pop("settings.1")
            rules["exceptions"] = [r for r in rules["exceptions"] if r["page"] != "settings.1"]
            check.validate(rules)
        allowed = set(check.matrix()) | {(100, "long-label", "en")}
        if not combinations or any(tuple(c) not in allowed for c in combinations):
            raise ValueError("Unknown or empty capture matrix")
    else:
        exe, root = native.configuration(args.build)
        if root and (root not in out.parents or (root / "profile") in out.parents):
            raise ValueError("Use a new output directory under the pinned root, outside profile")
        combinations = list(check.matrix())
        if args.negative == "long-label":
            combinations = [(100, "long-label", "en")]
        if args.case:
            combinations = [v for v in combinations if "-".join(map(str, v)) == args.case]
            if not combinations:
                raise ValueError("Unknown case")
        out.mkdir(parents=True, exist_ok=False)
        sha = subprocess.check_output(["git", "rev-parse", "HEAD"], cwd=Path(__file__).parent,
                                      text=True).strip()
        session = dict(platform=sys.platform, commit=sha, binary=digest(exe),
                       combinations=combinations, command=subprocess.list2cmdline(sys.argv))
        save(out / "session.json", session)
        _, seconds = native.capture(exe, root, out, 100, "bootstrap", "zh")
        session["bootstrapSeconds"] = seconds
        save(out / "session.json", session)
    cases = []
    for scale, window, lang in combinations:
        folder = out / f"{scale}-{window}-{lang}"
        if args.replay:
            record = json.loads((folder / "frames/frames.json").read_text(encoding="utf-8"))
            seconds = json.loads((folder / "process.json").read_text(encoding="utf-8"))["seconds"]
        else:
            record, seconds = native.capture(exe, root, out, scale, window, lang)
        case = evaluate(folder, record, scale, window, lang, rules, session["platform"])
        case["seconds"] = seconds
        cases.append(case)
        print(f"{folder.name}: {seconds:.3f}s {len(case['pages'])} pages, "
              f"{case['controls']} controls, {len(case['failures'])} failures", flush=True)
        for item in case["failures"]:
            print("FAIL", folder.name, item["page"], item["control"], item["kind"],
                  folder / "frames" / item["image"], flush=True)
        if not args.replay:
            save(folder / "checks.json", case)

    row_failures = [c["case"] for c in cases if not c["row"]["fits"]]
    settings_failures = [c["case"] for c in cases
                         if any(f["page"].startswith("settings.") for f in c["failures"])]
    status_failures = [c["case"] for c in cases if not c["status"]["fits"]]
    report = dict(statusWithIssues=status_failures, session=session, cases=cases, replay=args.replay, negative=args.negative,
                  incompleteFirstRow=row_failures, settingsWithIssues=settings_failures,
                  seconds=time.monotonic() - start, exit=1 if any(c["failures"] for c in cases) else 0)
    name = ("replay-" + (args.negative or "checks")) if args.replay else "report"
    save(out / (name + ".json"), report)
    html_report.render(out, report, rules, name)
    report["includingReportSeconds"] = time.monotonic() - start
    save(out / (name + ".json"), report)
    print("Status with issues:", ", ".join(status_failures) or "none", flush=True)
    print("First row not confirmed:", ", ".join(row_failures) or "none", flush=True)
    print("Settings with issues:", ", ".join(settings_failures) or "none", flush=True)
    print(f"{len(cases)} cases, {sum(not x['failures'] for x in cases)} clean, "
          f"{report['seconds']:.3f}s checks, {report['includingReportSeconds']:.3f}s including HTML, "
          f"exit {report['exit']}", flush=True)
    return report["exit"]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    source = parser.add_mutually_exclusive_group(required=True)
    source.add_argument("--build", type=Path, help="CMake build with HARKEN_UI_CLIP_CHECK=ON")
    source.add_argument("--replay", action="store_true", help="Read a previous capture directory")
    parser.add_argument("--output", type=Path, required=True)
    special = parser.add_mutually_exclusive_group()
    special.add_argument("--case", help="Single diagnostic run, e.g. 200-default-zh")
    special.add_argument("--negative", choices=("long-label", "unregistered"))
    args = parser.parse_args()
    if (args.negative == "unregistered" and not args.replay) or (
            args.replay and (args.case or args.negative == "long-label")):
        parser.error("Use --build for long-label or a single case, --replay for unregistered")
    try:
        return run(args)
    except (OSError, ValueError, KeyError, RuntimeError, IndexError, ImportError,
            TypeError, sqlite3.Error, subprocess.SubprocessError) as exc:
        print(f"Capture incomplete: {exc}", file=sys.stderr, flush=True)
        return 2


if __name__ == "__main__":
    raise SystemExit(main())
