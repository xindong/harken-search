"""Check that the transport-effect group card never covers the settings scrollbar.

The card is the light block that groups the five transport switches on the audio
settings page. ImGui draws a child's scrollbar together with that child's window
decorations, i.e. before any of this frame's body content, so a card that bleeds
past the content column paints over the scrollbar. This script measures the
rendered frame instead of trusting the source: the card must stop before the
scrollbar column, and the drag thumb must stay drawn while it crosses the card.

Runs on a private desktop against a pinned preview isolation root; it never
attaches to the installed application.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import sys
import time
import uuid
from datetime import datetime, timezone
from pathlib import Path

from PIL import Image

from qa_required_library_setup import PrivateDesktop, capture, wait_state
from qa_transport_themes import Driver

TOOLS = Path(__file__).resolve().parent
if str(TOOLS) not in sys.path:
    sys.path.insert(0, str(TOOLS))

TRANSPORT_CONTROLS = ('transportMono', 'transportReverse', 'transportPan',
                      'transportSoundstage', 'transportEQ')
DEFAULT_THEMES = ((0, 'classic-dark'), (10, 'rose-cedar'))
SCROLL_Y = 150
CLIENT = (1120, 800)
MIN_THUMB_ON_CARD = 40
MIN_CARD_PADDING = 12


def same(a, b, tolerance=2):
    return all(abs(x - y) <= tolerance for x, y in zip(a, b))


def image_at(path):
    image = Image.open(path)
    image.load()
    return image.convert('RGB')


def most_common(image, box):
    """Dominant color of a patch and the share of pixels it covers."""
    x0, y0, x1, y1 = (round(v) for v in box)
    counts = {}
    for y in range(max(0, y0), min(image.height, y1)):
        for x in range(max(0, x0), min(image.width, x1)):
            pixel = image.getpixel((x, y))
            counts[pixel] = counts.get(pixel, 0) + 1
    assert counts, ('empty patch', box)
    color, count = max(counts.items(), key=lambda item: item[1])
    return color, count / sum(counts.values())


def card_fill(image, rows, clip):
    """Card fill color, taken from the flat gap between two switch rows."""
    gap = (clip[0] + 24, rows[1][3] + 3, clip[0] + 220, rows[2][1] - 3)
    fill, share = most_common(image, gap)
    assert share > .9, ('card fill is not flat', gap, fill, share)
    return fill


def card_extent(image, fill, clip, scan_y):
    """Right edge and vertical extent of the card fill."""
    hit = [x for x in range(round(clip[0]), round(clip[2]) + 24)
           if same(image.getpixel((x, scan_y)), fill)]
    assert hit, 'card fill does not appear on the scanline'
    right = max(hit)
    column = right - 8
    column_hit = [y for y in range(round(clip[1]), round(clip[3]))
                  if same(image.getpixel((column, y)), fill)]
    assert column_hit, 'card fill has no vertical extent'
    return right, (min(column_hit), max(column_hit))


def body_background(image, clip):
    """Dominant body color; the settings body is mostly empty surface."""
    color, _ = most_common(image, (clip[0] + 2, clip[1] + 2, clip[2] - 2, clip[3] - 2))
    return color


def scrollbar(image, clip, background):
    """Thumb columns, its color and the drawn extent inside the gutter."""
    y0, y1 = round(clip[1]) + 1, round(clip[3]) - 1
    best = None
    for x in range(round(clip[2]) + 1, round(clip[2]) + 25):
        rows = [y for y in range(y0, y1) if not same(image.getpixel((x, y)), background)]
        if best is None or len(rows) > len(best[1]):
            best = (x, rows)
    column, rows = best
    assert len(rows) >= 20, ('scrollbar thumb not found', column, len(rows))
    # The thumb is one contiguous run; anything far below it is a different
    # widget and must not stretch the measured span.
    start = rows[0]
    end = start
    while end + 1 < y1 and not same(image.getpixel((column, end + 1)), background):
        end += 1
    counts = {}
    for y in range(start, end + 1):
        pixel = image.getpixel((column, y))
        counts[pixel] = counts.get(pixel, 0) + 1
    color = max(counts.items(), key=lambda entry: entry[1])[0]
    return column, color, (start, end)


def card_padding(image, fill, clip, rows):
    """Gap between the card edge and a row's first and last inked pixel.

    The five rows put a label at the card's left padding and the switch at its
    right padding, so one scanline through a row measures both sides without
    depending on ImGui coordinates. Row labels and switches do not share a
    baseline, so the scanline is the one inside the first row's band that holds
    the most ink.
    """
    band = range(round(rows[0][1]) - 4, round(rows[0][3]) + 6)
    # The card's left bleed is drawn with its own clip rect, so it can start left
    # of the body clip; widen the scan window to see the real card edge.
    x0 = max(0, round(clip[0]) - 40)
    x1 = min(image.width, round(clip[2]) + 40)
    best = None
    for scan_y in band:
        line = [x for x in range(x0, x1)
                if same(image.getpixel((x, scan_y)), fill)]
        if not line:
            continue
        left, right = min(line), max(line)
        inked = [x for x in range(left + 1, right)
                 if not same(image.getpixel((x, scan_y)), fill)]
        if not inked:
            continue
        score = len(inked)
        if best is None or score > best[0]:
            best = (score, scan_y, left, right, inked)
    assert best, ('no row scanline inside the card', list(band))
    _, scan_y, left, right, inked = best
    return dict(card_left=left, card_right=right, scan_y=scan_y,
                left_padding=inked[0] - left, right_padding=right - inked[-1])


def describe(checks):
    return [f"{c['case']}: {c['status']}" for c in checks]


def run(args):
    import win32con
    import win32event
    import win32gui
    import win32process

    exe = args.exe.resolve()
    root = args.isolation_root.resolve()
    out = args.output.resolve()
    assert exe.is_file() and root.is_dir()
    out.mkdir(parents=True, exist_ok=False)
    runtime = root / 'profile/runtime'
    runtime.mkdir(parents=True, exist_ok=True)
    assert not (runtime / 'qa_cmd.json').exists()

    desktop = PrivateDesktop()
    driver = Driver(runtime, out)
    process = None
    identity = None
    report = dict(exe=str(exe), sha256=hashlib.sha256(exe.read_bytes()).hexdigest(),
                  isolation_root=str(root), started_at=datetime.now(timezone.utc).isoformat(),
                  client=list(CLIENT), scroll_y=SCROLL_Y, themes=[], checks=[], shots=[])

    def cmd(poll=.04, **payload):
        return driver.command(payload, poll=poll)

    def ui():
        return cmd(cmd='settings_ui')

    def settle():
        first = ui()['frame']
        deadline = time.monotonic() + 8
        while time.monotonic() < deadline:
            value = ui()
            if value['frame'] > first + 2:
                return value
            time.sleep(.04)
        raise AssertionError('no fresh settings frame')

    def item(item_id, observation=None):
        value = observation or settle()
        return next(i for i in value['items'] if i['id'] == item_id)

    def pointer(x, y, phase, poll=.04):
        ox, oy = win32gui.ClientToScreen(identity['hwnd'], (0, 0))
        cmd(cmd='theme_schedule', action='pointer', phase=phase, x=x - ox, y=y - oy, poll=poll)

    def click(item_id):
        a, b, c, d = item(item_id)['bounds']
        for phase in ('hover', 'down', 'up'):
            pointer((a + c) / 2, (b + d) / 2, phase)
            settle()

    def open_settings():
        if not ui()['open']:
            cmd(cmd='ordinary_button_window', module='settings', action='open')
            settle()
        cmd(cmd='settings_ui', action='resize', width=CLIENT[0], height=CLIENT[1])
        settle()
        click('nav-2')
        settle()
        cmd(cmd='settings_ui', action='scroll', y=SCROLL_Y)
        settle()

    def shot(name, observation, zoom=False):
        # Rendered frames use ImGui screen coordinates, the same space as the
        # settings observation; only pointer input needs the client origin.
        raw = out / (name + '.png')
        capture(driver, raw)
        report['shots'].append(raw.name)
        box = tuple(round(v) for v in observation['bounds'])
        with Image.open(raw) as image:
            box = (max(0, box[0]), max(0, box[1]),
                   min(image.width, box[2]), min(image.height, box[3]))
            settings = out / (name + '-settings.png')
            image.crop(box).save(settings)
            report['shots'].append(settings.name)
            if zoom:
                rows = [item(control, observation)['bounds'] for control in TRANSPORT_CONTROLS]
                front = out / (name + '-card-3x.png')
                left = max(box[0], box[2] - 380)
                top = max(box[1], rows[0][1] - 40)
                bottom = min(box[3], rows[-1][3] + 40)
                image.crop((left, top, box[2], bottom)).resize(
                    ((box[2] - left) * 3, int((bottom - top) * 3)), Image.NEAREST).save(front)
                report['shots'].append(front.name)
        return raw

    def record(case, status, **details):
        report['checks'].append(dict(case=case, status=status, **details))
        print(case, status, json.dumps(details, ensure_ascii=False)[:220], flush=True)

    def measure(theme_label, observation, frame_path):
        image = image_at(frame_path)
        clip = item('transportPan', observation)['clip']
        rows = [item(control, observation)['bounds'] for control in TRANSPORT_CONTROLS]
        fill = card_fill(image, rows, clip)
        scan_y = round((rows[0][1] + rows[-1][3]) / 2)
        card_right, card_span = card_extent(image, fill, clip, scan_y)
        background = body_background(image, clip)
        column, thumb_color, thumb_span = scrollbar(image, clip, background)
        # Sample the thumb color outside the card: inside it, an unfixed card
        # paints the very same pixels and would hide its own mistake.
        probe = card_span[0] - 6 if card_span[0] - 6 > clip[1] + 4 else card_span[1] + 6
        probed = image.getpixel((column, probe))
        if not same(probed, background):
            thumb_color = probed
        overlap = min(thumb_span[1], card_span[1]) - max(thumb_span[0], card_span[0])
        assert overlap >= MIN_THUMB_ON_CARD, ('thumb must cross the card', thumb_span, card_span)
        # The thumb's rounded ends are antialiased; only its body must survive
        # the card, so ignore the two outermost rows of the measured run.
        covered = [y for y in range(max(thumb_span[0] + 2, card_span[0]),
                                    min(thumb_span[1] - 2, card_span[1]) + 1)
                   if not same(image.getpixel((column, y)), thumb_color)]
        record(f'{theme_label}/card_stops_before_scrollbar',
               'passed' if card_right < column else 'failed',
               card_right=card_right, scrollbar_column=column,
               card_rows=list(card_span), scan_y=scan_y)
        record(f'{theme_label}/thumb_visible_across_card',
               'passed' if not covered else 'failed',
               thumb_rows=list(thumb_span), card_rows=list(card_span), overlap_rows=overlap,
               covered_rows=len(covered), thumb_color=list(thumb_color),
               card_fill=list(fill))
        padding = card_padding(image, fill, clip, rows)
        record(f'{theme_label}/card_padding_kept',
               'passed' if min(padding['left_padding'], padding['right_padding']) >= MIN_CARD_PADDING
               else 'failed', **padding)
        return dict(theme=theme_label, card_fill=list(fill), card_right=card_right,
                    card_rows=list(card_span), thumb_rows=list(thumb_span),
                    scrollbar_column=column, body_background=list(background),
                    thumb_color=list(thumb_color), covered_rows=len(covered),
                    padding=padding)

    def grab_frame(path):
        """Capture one rendered frame without decoding it, for real-rate GIFs."""
        cmd(cmd='capture_preview_frame', path=str(path), poll=.004)
        deadline = time.monotonic() + 10
        last = -1
        while time.monotonic() < deadline:
            try:
                size = path.stat().st_size
            except FileNotFoundError:
                size = -1
            if size > 0 and size == last:
                return size, time.monotonic()
            last = size
            time.sleep(.004)
        raise TimeoutError(path)

    def narrow_window(theme_label, observation):
        """A short, scrolled body must still clip the card to the body viewport."""
        cmd(cmd='settings_ui', action='resize', width=760, height=520)
        settle()
        cmd(cmd='settings_ui', action='scroll', y=200)
        value = settle()
        shot(f'{theme_label}-narrow', value)
        frame = out / (f'{theme_label}-narrow.png')
        image = image_at(frame)
        clip = item('transportPan', value)['clip']
        rows = [item(control, value)['bounds'] for control in TRANSPORT_CONTROLS]
        fill = card_fill(image, rows, clip)
        scan_y = round((rows[0][1] + rows[-1][3]) / 2)
        _, (top, bottom) = card_extent(image, fill, clip, scan_y)
        inside = top >= round(clip[1]) - 2 and bottom <= round(clip[3]) + 2
        record(f'{theme_label}/narrow_card_stays_inside_body',
               'passed' if inside else 'failed',
               card_rows=[top, bottom], body_rows=[round(clip[1]), round(clip[3])],
               body_width=round(clip[2] - clip[0]))
        cmd(cmd='settings_ui', action='resize', width=CLIENT[0], height=CLIENT[1])
        settle()

    def drag_animation(name, observation):
        """Drag the body scrollbar and keep every rendered frame for the GIF."""
        image_path = shot(name + '-start', observation)
        image = image_at(image_path)
        clip = item('transportPan', observation)['clip']
        column, _, (top, bottom) = scrollbar(image, clip, body_background(image, clip))
        start_y = (top + bottom) / 2
        token = uuid.uuid4().hex[:8]
        frames, times = [], []
        pointer(column, start_y, 'hover', poll=.004)
        pointer(column, start_y, 'down', poll=.004)
        for index in range(14):
            pointer(column, start_y - index * 5, 'move', poll=.004)
            path = runtime / f'{token}-{name}-drag-{index:02d}.ppm'
            _, grabbed_at = grab_frame(path)
            frames.append(path)
            times.append(grabbed_at)
        pointer(column, start_y - 16 * 5, 'up', poll=.004)
        path = runtime / f'{token}-{name}-drag-end.ppm'
        _, grabbed_at = grab_frame(path)
        frames.append(path)
        times.append(grabbed_at)
        durations = [max(40, round((times[i + 1] - times[i]) * 1000))
                     for i in range(len(times) - 1)]
        durations.append(durations[-1])
        box = (max(0, round(clip[0]) - 24), max(0, round(clip[1]) - 12),
               min(image.width, round(clip[2]) + 36), min(image.height, round(clip[3]) + 12))
        images = [image_at(path).crop(box) for path in frames]
        animation = out / (name + '.gif')
        images[0].save(animation, save_all=True, append_images=images[1:], duration=durations,
                       loop=0, optimize=True)
        for frame in images:
            frame.close()
        report['shots'].append(animation.name)
        span = max(times) - min(times)
        gaps = [(times[i + 1] - times[i]) for i in range(len(times) - 1)]
        fps = (len(frames) - 1) / span if span else 0
        record('drag/scrollbar_frames', 'passed' if fps >= 12 else 'failed',
               frames=len(frames), seconds=round(span, 2), fps=round(fps, 1),
               max_gap_seconds=round(max(gaps), 3), gif=animation.name,
               gif_bytes=animation.stat().st_size)
        return animation

    try:
        extra = dict(environment_overrides={
            'LOCALAPPDATA': str(root / 'profile/Local'),
            'APPDATA': str(root / 'profile/Roaming'),
            'AURA_RUNTIME_ROOT': str(runtime),
            'AURA_HARNESS_LANE_KIND': 'functional',
            'TEMP': str(root / 'temp'),
            'TMP': str(root / 'temp'),
        })
        process, pid = desktop.start(exe, **extra)
        identity = cmd(cmd='magic_eq_identity', timeout=60)
        assert identity['pid'] == pid and Path(identity['exe_path']).resolve() == exe, identity
        assert Path(identity['isolation_root']).resolve() == root, identity
        state = wait_state(driver, lambda value: value['main_ui_ready'], 'main UI', 120)
        if not state['db_path']:
            cmd(cmd='info_edit_input', action='new_db_dialog')
            wait_state(driver, lambda value: value['new_db_dialog_open'], 'first library dialog', 30)
            cmd(cmd='info_edit_input', action='new_db_name', text='Scrollbar-Layer-QA')
            time.sleep(.2)
            cmd(cmd='info_edit_input', action='new_db_create')
            state = wait_state(driver, lambda value: bool(value['db_path']) and
                               not value['new_db_dialog_open'], 'isolated library', 60)
        assert Path(state['db_path']).resolve().is_relative_to(root), state

        for theme, label in DEFAULT_THEMES:
            # The dialog previews its own draft theme, so reopen it after the
            # live theme changes instead of expecting a repaint in place.
            if ui()['open']:
                click('done')
                settle()
            cmd(cmd='set_theme', theme=theme)
            deadline = time.monotonic() + 10
            while time.monotonic() < deadline and ui()['live_theme'] != theme:
                time.sleep(.1)
            time.sleep(.9)
            open_settings()
            observation = settle()
            assert observation['open'], 'settings dialog must stay open'
            assert observation['page'] == 2, observation['page']
            assert observation['live_theme'] == theme, (observation['live_theme'], theme)
            settings = shot(label, observation, zoom=True)
            report['themes'].append(measure(label, observation, settings))
            if theme == 0:
                drag_animation('drag-dark', observation)
            narrow_window(label, observation)
            before = settle()
            click('transportMono-control')
            after = settle()
            record(f'{label}/switch_still_clickable',
                   'passed' if after['pending'] and not before['pending'] else 'failed',
                   pending_before=before['pending'], pending_after=after['pending'])
            click('revert')
            settle()
            record(f'{label}/reverted', 'passed' if not settle()['pending'] else 'failed')
            record(f'{label}/no_imgui_errors',
                   'passed' if settle()['imgui_errors'] == 0 else 'failed',
                   imgui_errors=settle()['imgui_errors'])

        cmd(cmd='info_edit_input', action='exit')
        assert win32event.WaitForSingleObject(process, 20000) == win32con.WAIT_OBJECT_0
        assert win32process.GetExitCodeProcess(process) == 0
        process.Close()
        process = None
    finally:
        if process is not None:
            try:
                win32process.TerminateProcess(process, 1)
            except Exception:
                pass
            process.Close()
        desktop.close()

    failed = [check for check in report['checks'] if check['status'] != 'passed']
    report['summary'] = dict(passed=not failed, failed=[c['case'] for c in failed])
    (out / 'report.json').write_text(json.dumps(report, ensure_ascii=False, indent=1),
                                     encoding='utf-8')
    print('\n'.join(describe(report['checks'])), flush=True)
    print('summary', report['summary'], flush=True)
    return 0 if not failed else 1


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--exe', required=True, type=Path)
    parser.add_argument('--isolation-root', required=True, type=Path)
    parser.add_argument('--output', required=True, type=Path)
    args = parser.parse_args()
    return run(args)


if __name__ == '__main__':
    sys.exit(main())
