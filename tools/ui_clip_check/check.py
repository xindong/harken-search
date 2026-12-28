"""Evaluate geometry from a real frame. No screenshot OCR or scale-based verdicts."""
from __future__ import annotations

import itertools
import json
import math
from pathlib import Path

# ImGui rounds text starts to a pixel but can leave a fractional content width.
SNAP = 0.5


def matrix():
    return itertools.product((200, 175, 150, 125, 100), ("default", "min"), ("zh", "en", "ja"))


def registry():
    data = json.loads(Path(__file__).with_name("registry.json").read_text(encoding="utf-8"))
    validate(data)
    return data


def validate(data):
    if data.get("statusControls") != ["database", "count", "files", "display", "shown"]:
        raise ValueError("The idle status bar must register all five text runs")
    seen = set()
    for rule in data["exceptions"]:
        page, control, kind = (rule[key] for key in ("page", "control", "kind"))
        key = page, control, kind
        if (page not in data["pages"] or not control or any(c in control for c in "*?[]")
                or not rule["reason"].strip() or key in seen):
            raise ValueError(f"Missing reason, unknown page, wildcard or duplicate: {key}")
        if kind == "scroll-y":
            allowed = page.startswith("settings.") and control in ("SettingsBody", "SettingsNavigation")
        elif kind == "scroll-x":
            allowed = page == "results" and control in ("ResultsRows", "ResultsColumns")
        elif kind == "ellipsis-x":
            allowed = (control.startswith("value.") and page.startswith("settings.")) or (
                page == "results" and (control == "file-name" or control.startswith("heading.")))
        else:
            allowed = False
        if not allowed:
            raise ValueError(f"Invalid exception scope: {key}")
        seen.add(key)


def coverage_errors(observed, rules):
    """Compare in both directions: a page skipped at capture time is a failure too."""
    return sorted(set(observed) ^ set(rules["pages"]))


def rect(value):
    return (isinstance(value, list) and len(value) == 4 and
            all(isinstance(n, (int, float)) and math.isfinite(n) for n in value))


def intersection(*boxes):
    return [max(r[0] for r in boxes), max(r[1] for r in boxes),
            min(r[2] for r in boxes), min(r[3] for r in boxes)]


def outside(a, b, axis):
    return a[axis] < b[axis] - SNAP or a[axis + 2] > b[axis + 2] + SNAP


def row_measurement(frame):
    # Intersect every actual limiter. The old whole-panel estimate incorrectly
    # counted the filter row, table header and the horizontal scrollbar.
    boxes = [frame["viewport"], frame["body"], frame["table"]]
    boxes += [frame[k] for k in ("panel", "inner") if k in frame]
    visible = intersection(*boxes)
    first, pitch = frame.get("first"), frame["pitch"]
    height = max(0, visible[3] - visible[1])
    needed = max(first[3] - first[1], pitch) if first else pitch
    fits = (height >= needed and visible[2] > visible[0] and first is not None
            and first[1] >= visible[1] and first[1] + needed <= visible[3])
    return dict(visible=visible, available=height, needed=needed, fits=fits)


def status_measurement(frame, rules):
    """Compare unclipped atlas ink to every live limiter, in screen coordinates."""
    items = frame.get("controls", [])
    ids = [i["id"] for i in items]
    findings, runs = [], []

    def missing(key):
        findings.append(dict(page="status", control=key, kind="missing-geometry"))

    def positive(r):
        return rect(r) and r[2] > r[0] and r[3] > r[1]

    for key in rules["statusControls"]:
        if ids.count(key) != 1:
            missing(key)
    limits = [frame.get(k) for k in ("viewport", "window", "inner")]
    for item in items:
        ink, key = item.get("ink"), item["id"]
        boxes = limits + [item.get("clip")]
        if not positive(ink) or not all(map(positive, boxes)):
            missing(key)
            continue
        visible = intersection(*boxes)
        if not positive(visible):
            missing(key)
            continue
        # Unlike a layout box, half a point of lost ink is a full Retina pixel.
        overflow = [max(0., d) for d in (visible[0] - ink[0], visible[1] - ink[1],
                                          ink[2] - visible[2], ink[3] - visible[3])]
        run = dict(control=key, label=item.get("label", ""), ink=ink, limit=visible,
                   overflow=overflow, fontSize=item.get("fontSize"))
        runs.append(run)
        if any(overflow):
            findings.append(dict(page="status", kind="status-ink-clipped", **run))
    return dict(fits=not findings, runs=runs, image=frame.get("image"),
                frame=frame.get("frame"), issues=findings)


def inspect_frame(frame, rules):
    page = frame["page"]
    errors = []

    def fail(kind, control, **detail):
        errors.append(dict(page=page, control=control, kind=kind, **detail))

    if page not in rules["pages"]:
        fail("unregistered-page", page)
        return errors
    if page == "status":
        return status_measurement(frame, rules)["issues"]
    viewport = frame.get("viewport")
    window = frame.get("window", viewport)
    if not rect(viewport) or not rect(window) or ("window" not in frame and page != "results"):
        fail("missing-geometry", "window")
        return errors
    if any(outside(window, viewport, axis) for axis in (0, 1)):
        fail("control-outside-window", "window", box=window, limit=viewport)

    incomplete_row = False
    if page == "results":
        if not frame.get("rows") or not (frame.get("pitch", 0) > 0):
            fail("missing-geometry", "fixture-or-row")
        elif not all(rect(frame.get(k)) for k in ("table", "body")):
            fail("missing-geometry", "results-table")
        else:
            m = row_measurement(frame)
            if not m["fits"]:
                incomplete_row = True
                fail("no-full-row", "first-row", **m)
            if frame.get("first") is None and m["available"] >= m["needed"]:
                fail("missing-geometry", "first-row")
            if any(outside(frame["table"], viewport, ax) for ax in (0, 1)):
                fail("control-outside-window", "table", box=frame["table"], limit=viewport)

    exceptions = {(r["control"], r["kind"]) for r in rules["exceptions"] if r["page"] == page}
    for item in frame["controls"]:
        key = item["id"]
        box = item.get("box")
        if not rect(box) or box[2] <= box[0] or box[3] <= box[1]:
            fail("missing-geometry", key, box=box)
            continue
        limit = intersection(viewport, window, item.get("clip", window))
        region = item.get("region")
        scroll_x = (region, "scroll-x") in exceptions and item.get("scrollX", 0) > 0
        scroll_y = (region, "scroll-y") in exceptions and item.get("scroll", 0) > 0
        if scroll_x:
            pos = item.get("scrollLeft", 0)
            limit[0] -= pos
            limit[2] += item["scrollX"] - pos
        if scroll_y:
            # Only exempt reachable content, never horizontal clipping in a vertical pane.
            pos = item.get("scrollY", 0)
            limit[1] -= pos
            limit[3] += item["scroll"] - pos
        # Avoid counting an incomplete first row twice. Do check the filename
        # if the row fits but the name extends beyond it.
        same_row = incomplete_row and key == "file-name" and region == "ResultsRows"
        if outside(box, limit, 0) or (outside(box, limit, 1) and not same_row):
            fail("control-outside-window", key, box=box, limit=limit, label=item.get("label", ""))

        if "text" in item:
            target = intersection(box, item.get("labelBox", box))
            text = item["text"]
            if not rect(text) or text[2] <= text[0] or text[3] <= text[1]:
                fail("missing-geometry", key + ".text")
                continue
            # A named ellipsis only allows horizontal overflow, never a missing
            # label, vertical truncation or a control protruding from its parent.
            elided = (item.get("ellipsis") is True and (key, "ellipsis-x") in exceptions
                      and target[2] > target[0])
            if (outside(text, target, 0) and not elided) or outside(text, target, 1):
                fail("text-outside-control", key, text=text, limit=target, label=item.get("label", ""))
    return errors
