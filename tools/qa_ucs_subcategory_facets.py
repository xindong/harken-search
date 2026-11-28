"""UCS subcategory sidebar states through the isolated native RenderUI path.

The driver reads the derived facet list from the running app, applies the same
filter fields the sidebar writes, and captures the real window for each state.
It never injects OS input and never opens the user's real library.
"""

import argparse
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys
import time

from qa_folder_shortcuts import Driver


def facet_summary(payload):
    """Return the facet rows that carry a source and the unassigned row."""
    values = {}
    unassigned = None
    for facet in payload["facets"]:
        if facet["unassigned"]:
            unassigned = facet
            continue
        for source in facet["sources"]:
            values.setdefault(facet["normalized"], []).append(source)
    return values, unassigned


def run(args):
    import win32con
    import win32gui
    from PIL import ImageGrab

    exe = args.exe.resolve()
    isolation = args.isolation_root.resolve()
    output = args.output.resolve()
    library = args.library.resolve()
    output.mkdir(parents=True, exist_ok=True)
    runtime = isolation / "profile/runtime"
    runtime.mkdir(parents=True, exist_ok=True)
    # The isolated data layout appends one more "profile" level below the fixed root.
    settings = isolation / "profile/Local/HarkenSearch/settings.ini"
    if settings.exists():
        raise RuntimeError("Use a fresh isolation root; existing settings are not overwritten")
    if not library.is_file():
        raise RuntimeError(f"synthetic library missing: {library}")
    settings.parent.mkdir(parents=True, exist_ok=True)
    settings.write_text("\n".join([
        "viewMode=1", "activeSidebarSection=2", "showWelcomeOnStartup=0", "closeButtonAction=2",
        f"currentDbPath={library}", "recentDbCount=1", f"recentDb0={library}", "",
    ]), encoding="utf-8")

    driver = Driver(runtime, output)
    startup = subprocess.STARTUPINFO()
    startup.dwFlags |= subprocess.STARTF_USESHOWWINDOW
    startup.wShowWindow = win32con.SW_SHOWNOACTIVATE
    env = dict(os.environ, AURA_HARNESS_MULTI_INSTANCE="1",
               AURA_HARNESS_LANE_KIND="folder-search", AURA_DISABLE_SINGLE_INSTANCE="1",
               AURA_RUNTIME_ROOT=str(runtime))
    process = subprocess.Popen([str(exe)], cwd=exe.parent, env=env, startupinfo=startup,
                               stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    hwnd = None
    states = []
    try:
        identity = driver.command({"cmd": "magic_eq_identity"}, timeout=60)
        assert identity["pid"] == process.pid
        assert Path(identity["exe_path"]).resolve() == exe
        assert Path(identity["isolation_root"]).resolve() == isolation
        hwnd = identity["hwnd"]
        deadline = time.monotonic() + 60
        while not driver.command({"cmd": "get_state"}).get("main_ui_ready"):
            if time.monotonic() > deadline:
                raise TimeoutError("Main UI did not become ready")
            time.sleep(.2)
        win32gui.SetWindowPos(hwnd, 0, 40, 40, 1440, 940,
                              win32con.SWP_NOZORDER | win32con.SWP_NOACTIVATE)
        win32gui.ShowWindow(hwnd, win32con.SW_SHOWNOACTIVATE)

        switched = driver.command({"cmd": "switch_db", "path": str(library)})
        if not switched.get("skipped"):
            deadline = time.monotonic() + 120
            while True:
                state = driver.command({"cmd": "get_state"})
                if state.get("main_ui_ready") and state.get("total_count", 0) > 0:
                    break
                if time.monotonic() > deadline:
                    raise TimeoutError("synthetic library did not open")
                time.sleep(.3)
        time.sleep(1.5)

        def settle():
            """Wait for the native query to settle and the list page to load."""
            deadline = time.monotonic() + 60
            while not driver.command({"cmd": "wait_ready"})["ready"]:
                if time.monotonic() > deadline:
                    raise TimeoutError("native query did not settle")
                time.sleep(.1)
            time.sleep(0.9)
            return driver.command({"cmd": "ucs_subcategory", "action": "state"})

        def capture(name):
            shot = output / f"{name}.png"
            image = ImageGrab.grab(window=hwnd)
            assert len(image.getcolors(image.width * image.height) or []) > 16, "Blank screenshot"
            image.save(shot)
            return str(shot)

        baseline = settle()
        values, unassigned = facet_summary(baseline)
        assert values, "facet list is empty"
        assert any(source["source"] == "vendor" for rows in values.values() for source in rows), "no vendor-source facet"
        assert any(source["source"] == "user" for rows in values.values() for source in rows), "no user-source facet"
        assert unassigned is not None, "no unassigned facet row"
        states.append({"state": "facets", "payload": baseline, "screenshot": capture("state-1-facets")})

        # The arrow opens the facet popup through the shared pointer path, so the capture shows
        # the same list a user sees, including source labels. The window is sized above, which
        # keeps this point on the arrow.
        driver.command({"cmd": "folder_search_pointer", "phase": "down", "x": 221, "y": 292})
        time.sleep(0.25)
        driver.command({"cmd": "folder_search_pointer", "phase": "up", "x": 221, "y": 292})
        time.sleep(0.9)
        states.append({"state": "facets-popup", "screenshot": capture("state-1b-facets-popup")})
        time.sleep(0.2)

        user_value = None
        for normalized, rows in values.items():
            if any(source["source"] == "user" for source in rows):
                user_value = normalized
                break
        assert user_value, "no user-source value to filter"
        exact = driver.command({"cmd": "ucs_subcategory", "action": "filter", "value": user_value})
        exact = settle()
        assert exact["total_count"] == next(row["count"] for row in exact["facets"]
                                            if row["normalized"] == user_value), exact
        assert driver.command({"cmd": "get_results", "offset": 0, "limit": 50})["total"] > 0
        states.append({"state": "exact", "payload": exact, "screenshot": capture("state-2-exact")})

        empty_only = driver.command({"cmd": "ucs_subcategory", "action": "filter",
                                     "unassigned": True})
        empty_only = settle()
        unassigned_count = next(row["count"] for row in empty_only["facets"] if row["unassigned"])
        assert empty_only["total_count"] == unassigned_count, empty_only
        assert empty_only["total_count"] > 0
        states.append({"state": "unassigned", "payload": empty_only,
                       "screenshot": capture("state-3-unassigned")})

        prefix = user_value[:2]
        prefixed = driver.command({"cmd": "ucs_subcategory", "action": "filter", "prefix": prefix})
        prefixed = settle()
        assert 0 < prefixed["total_count"] < baseline["total_count"], prefixed
        states.append({"state": "prefix", "payload": prefixed,
                       "screenshot": capture("state-4-prefix")})

        nothing = driver.command({"cmd": "ucs_subcategory", "action": "filter",
                                  "prefix": "__QA_NOTHING__"})
        nothing = settle()
        assert nothing["total_count"] == 0, nothing
        states.append({"state": "empty", "payload": nothing,
                       "screenshot": capture("state-5-no-match")})

        restored = driver.command({"cmd": "ucs_subcategory", "action": "filter"})
        restored = settle()
        assert restored["total_count"] == baseline["total_count"], restored
        states.append({"state": "restored", "payload": restored,
                       "screenshot": capture("state-6-restored")})
    finally:
        if hwnd and win32gui.IsWindow(hwnd):
            win32gui.PostMessage(hwnd, win32con.WM_CLOSE, 0, 0)
        try:
            process.wait(timeout=15)
        except subprocess.TimeoutExpired:
            process.terminate()
            process.wait(timeout=10)

    report = {
        "exe": str(exe),
        "sha256": hashlib.sha256(exe.read_bytes()).hexdigest(),
        "isolation_root": str(isolation),
        "library": str(library),
        "states": states,
        "input": "shared filter fields; no OS input injection",
    }
    (output / "ucs-subcategory-states.json").write_text(
        json.dumps(report, ensure_ascii=False, indent=2), encoding="utf-8")
    print("PASS: facets, exact value, unassigned, prefix, no-match and restore states")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--exe", type=Path, required=True)
    parser.add_argument("--isolation-root", type=Path, required=True)
    parser.add_argument("--library", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    try:
        run(parser.parse_args())
    except Exception as error:  # noqa: BLE001 - the harness reports the raw failure
        print(f"FAIL: {error}", file=sys.stderr)
        raise SystemExit(1)
