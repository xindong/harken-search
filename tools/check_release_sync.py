#!/usr/bin/env python3
'''Check Windows release notes and published artifacts without publishing anything.

Default mode reads the current release, the website, and the local English
overlay. Supply a pinned diagnostics build to capture native evidence. Candidate
mode compares a local ZIP and website feed with the repository history, without
contacting publication services. It does not attest to website or native layout.
Each run writes report.json and returns 1 for any failure or unverified check.
Example: check_release_sync.py --version 1.0.47 --compare-version 1.0.46
  --website-frontend <site-checkout>/HarkenSearch/frontend --evidence-dir <new-directory>
Use --hash-setup to verify the installer's bytes, not just its listed digest and
remote size. --write-blueprint posts the three observations to the local Cuevi
project; the dry run writes the same payload to blueprint-observations.json.
'''

from __future__ import annotations

import argparse
from collections.abc import Callable
from dataclasses import dataclass
from datetime import date, datetime, timezone
import hashlib
from html.parser import HTMLParser
import io
import json
import os
from pathlib import Path
import re
import sqlite3
import subprocess
import time
from urllib.error import HTTPError
from urllib.parse import urljoin, urlsplit
from urllib.request import Request, urlopen
from zipfile import BadZipFile, ZipFile


SITE = 'https://harkensearch.xd.com'
REPOSITORY = 'xindong/harken-search'
RELEASE_PATH = '/aris/releases/'
STABLE_MANIFEST = 'manifest-harken-search-win-x64-stable.json'
HISTORY = Path(__file__).resolve().parents[1] / 'installer' / 'harken_release_history.json'
ZIP_NOTES = 'aris_release_notes.json'
MAX_JSON = 4 * 1024 * 1024
TIMEOUT = 20
HAN = re.compile(r'[\u3400-\u9fff\uf900-\ufaff\U00020000-\U000323af]')
PR_NUMBER = re.compile(r'(?:\b(?:PR|pull request)\s*#?\s*|/pull/|(?<!\w)#)\d+\b', re.I)
SHA256 = re.compile(r'[0-9a-f]{64}', re.I)
VERSION = re.compile(r'(?:0|[1-9]\d*)\.(?:0|[1-9]\d*)\.(?:0|[1-9]\d*)')
CONTRIBUTORS = {'Cindy', 'HarkenDeveloper-zhongziyu'}
ITEM_AUTHORS = ('HarkenDeveloper-zhongziyu', 'AesoVita', 'zqm-web')
REQUIRED_ITEM_AUTHORS = ('HarkenDeveloper-zhongziyu',)
TOOL_THANKS = '感谢 Cindy 提供开发辅助'
TOOL_THANKS_EN = 'Thanks to Cindy for development assistance.'
PER_ITEM_AUTHOR_VERSION = (1, 0, 48)


def clean(value):
    return value.strip() if isinstance(value, str) else ''


def english(value):
    return bool(value) and not HAN.search(value)


@dataclass(frozen=True)
class NoteItem:
    text: str
    text_en: str = ''
    title: str = ''
    title_en: str = ''
    author: str = ''


@dataclass(frozen=True)
class NoteSection:
    title: str
    title_en: str
    items: tuple[NoteItem, ...]


@dataclass(frozen=True)
class Notes:
    version: str
    release_date: str
    headline: str
    headline_en: str
    contributors: tuple[str, ...]
    sections: tuple[NoteSection, ...]
    tool_thanks: tuple[str, ...] = ()
    tool_thanks_en: tuple[str, ...] = ()

    @property
    def item_count(self):
        return sum(len(section.items) for section in self.sections)

    @property
    def translated_count(self):
        return sum(english(item.text_en) for section in self.sections for item in section.items)


def capture_notes(entry):
    '''Preserve public announcement order and distinguish missing from untranslated text.'''
    record = entry['record'] if 'record' in entry else entry
    if 'record' in entry and entry.get('version') != record.get('version'):
        raise ValueError('online entry version does not match its record')
    sections = []
    for section in record.get('sections', []):
        title = clean(section.get('title'))
        if title == '内部验证':
            continue
        items = []
        for group in section.get('items', []):
            localized = group.get('list_en', {})
            for item in group.get('list', []):
                author = displayed_author(section, group, item)
                if isinstance(item, str):
                    translation = localized.get(item) if isinstance(localized, dict) else None
                    items.append(NoteItem(clean(item), clean(translation), author=author))
                elif isinstance(item, dict):
                    items.append(NoteItem(
                        clean(item.get('description', item.get('text'))),
                        clean(item.get('description_en', item.get('text_en'))),
                        clean(item.get('title')),
                        clean(item.get('title_en')),
                        author,
                    ))
                else:
                    raise ValueError('release-notes item must be a string or object')
        sections.append(NoteSection(title, clean(section.get('title_en')), tuple(items)))
    if not sections and record.get('items'):
        categories = {'add': '新增内容', 'fix': '问题修复', 'improve': '体验优化'}
        rows = [
            (categories[item['category']], '', NoteItem(
                clean(item.get('text')), clean(item.get('text_en')),
                clean(item.get('title', item.get('area'))), clean(item.get('title_en')),
                clean(item.get('by')),
            ))
            for item in record['items']
        ]
        sections = group_rows(rows)
    return Notes(
        clean(record.get('version')), clean(record.get('release_date')),
        clean(record.get('headline')), clean(record.get('headline_en')),
        tuple(clean(name) for name in record.get('contributors', [])), tuple(sections),
        text_lines(record.get('notes')), text_lines(record.get('notes_en')),
    )


def group_rows(rows):
    sections = []
    for title, title_en, item in rows:
        if not sections or sections[-1][0] != title:
            sections.append((title, title_en, []))
        sections[-1][2].append(item)
    return [NoteSection(title, title_en, tuple(items)) for title, title_en, items in sections]


def version_parts(version):
    if not VERSION.fullmatch(version or ''):
        return None
    return tuple(int(part) for part in version.split('.'))


def per_item_authors(version):
    parts = version_parts(version)
    return parts is not None and parts >= PER_ITEM_AUTHOR_VERSION


def section_has_contributors(section):
    names = section.get('contributors') if isinstance(section, dict) else None
    return isinstance(names, list) and any(clean(name) for name in names)


def displayed_author(section, group, item):
    '''The notice shows the group name beside an item title. A section submitter list replaces that name.'''
    if not isinstance(group, dict):
        return ''
    if isinstance(item, dict) and section_has_contributors(section):
        return ''
    return clean(group.get('name'))


def expected_contributor_list(authors):
    present = set(authors) | set(REQUIRED_ITEM_AUTHORS)
    return tuple(name for name in ITEM_AUTHORS if name in present)


def author_names(value):
    return tuple(part for part in (clean(part) for part in value.split(' · ')) if part)


def item_author_issues(notes):
    issues = []
    seen = []
    for index, section in enumerate(notes.sections):
        for offset, item in enumerate(section.items):
            names = author_names(item.author)
            if not names or any(name not in ITEM_AUTHORS for name in names) or len(names) != len(set(names)):
                issues.append(issue(
                    f'sections[{index}].items[{offset}].author',
                    'one or more of ' + ', '.join(ITEM_AUTHORS),
                    item.author,
                ))
            else:
                seen.extend(names)
    expected = expected_contributor_list(seen)
    if notes.contributors != expected:
        issues.append(issue(
            'contributors',
            'developers once, fixed order, including HarkenDeveloper-zhongziyu; Cindy is not a developer',
            notes.contributors,
        ))
    if notes.tool_thanks != (TOOL_THANKS,):
        issues.append(issue('tool_thanks', TOOL_THANKS, notes.tool_thanks))
    return issues


def text_lines(value):
    if value is None:
        return ()
    if isinstance(value, str):
        return (clean(value),) if clean(value) else ()
    if not isinstance(value, list):
        return ('<invalid>',)
    return tuple(line for line in (clean(item) for item in value) if line)


def issue(field, expected, actual):
    return {'field': field, 'expected': expected, 'actual': actual}


def iter_notes_text(notes):
    yield 'headline', notes.headline, notes.headline_en, True
    for index, section in enumerate(notes.sections):
        prefix = f'sections[{index}]'
        yield f'{prefix}.title', section.title, section.title_en, True
        for offset, item in enumerate(section.items):
            prefix = f'sections[{index}].items[{offset}]'
            if item.title or item.title_en:
                yield f'{prefix}.title', item.title, item.title_en, True
            yield f'{prefix}.text', item.text, item.text_en, True


def content_issues(notes):
    issues = []
    try:
        valid_date = date.fromisoformat(notes.release_date).isoformat() == notes.release_date
    except ValueError:
        valid_date = False
    if not valid_date:
        issues.append(issue('release_date', 'YYYY-MM-DD', notes.release_date))
    if per_item_authors(notes.version):
        issues.extend(item_author_issues(notes))
        blocked_names = (*ITEM_AUTHORS, 'Cindy')
    else:
        names = notes.contributors
        if 'Cindy' not in names or set(names) - CONTRIBUTORS or len(names) != len(set(names)):
            issues.append(issue('contributors', 'Cindy once; optional HarkenDeveloper-zhongziyu once', names))
        blocked_names = CONTRIBUTORS
    if not notes.sections or any(not section.items for section in notes.sections):
        issues.append(issue('sections', 'one or more nonempty sections', notes.item_count))
    issues.extend(prose_name_issues(notes, blocked_names, english_text=False))
    return issues


def english_issues(notes):
    blocked_names = (*ITEM_AUTHORS, 'Cindy') if per_item_authors(notes.version) else CONTRIBUTORS
    issues = prose_name_issues(notes, blocked_names, english_text=True)
    if per_item_authors(notes.version) and (
        notes.tool_thanks_en != (TOOL_THANKS_EN,) or not english(TOOL_THANKS_EN)
    ):
        issues.append(issue('tool_thanks_en', TOOL_THANKS_EN, notes.tool_thanks_en))
    return issues


def prose_name_issues(notes, blocked_names, *, english_text):
    '''Item text may name only the developers already listed on that item. Titles may not.'''
    issues = []
    field_suffix = '_en' if english_text else ''

    def check(field, value, allowed):
        blocked = tuple(name for name in blocked_names if name not in allowed)
        if english_text:
            invalid = not english(value) or PR_NUMBER.search(value) or any(name in value for name in blocked)
            expected = 'nonempty English without Han text, PR number or unrelated name'
        else:
            invalid = not value or PR_NUMBER.search(value) or any(name in value for name in blocked)
            expected = 'nonempty, no PR number or unrelated name'
        if invalid:
            issues.append(issue(field, expected, value))

    check('headline' + field_suffix, notes.headline_en if english_text else notes.headline, ())
    for index, section in enumerate(notes.sections):
        check(f'sections[{index}].title{field_suffix}', section.title_en if english_text else section.title, ())
        for offset, item in enumerate(section.items):
            prefix = f'sections[{index}].items[{offset}]'
            if item.title or item.title_en:
                check(f'{prefix}.title{field_suffix}', item.title_en if english_text else item.title, ())
            check(
                f'{prefix}.text{field_suffix}',
                item.text_en if english_text else item.text,
                author_names(item.author) if per_item_authors(notes.version) else (),
            )
    return issues


def note_differences(expected, actual, *, language, compare_headline=True, compare_author=False):
    issues = []
    suffix = '_en' if language == 'en' else ''

    def compare(field, first, second):
        if first != second:
            issues.append(issue(field, first, second))

    for field in ['version', 'release_date', 'contributors'] + (['headline' + suffix] if compare_headline else []):
        compare(field, getattr(expected, field), getattr(actual, field))
    thanks_field = 'tool_thanks_en' if language == 'en' else 'tool_thanks'
    if per_item_authors(expected.version) or per_item_authors(actual.version):
        compare(thanks_field, getattr(expected, thanks_field), getattr(actual, thanks_field))
    compare('group_count', len(expected.sections), len(actual.sections))
    compare('item_count', expected.item_count, actual.item_count)
    for index, (left, right) in enumerate(zip(expected.sections, actual.sections)):
        prefix = f'sections[{index}]'
        compare(f'{prefix}.title{suffix}', getattr(left, 'title' + suffix), getattr(right, 'title' + suffix))
        compare(f'{prefix}.item_count', len(left.items), len(right.items))
        for offset, (first, second) in enumerate(zip(left.items, right.items)):
            fields = ['title' + suffix, 'text' + suffix]
            if compare_author and language != 'en':
                fields.append('author')
            for field in fields:
                compare(f'{prefix}.items[{offset}].{field}', getattr(first, field), getattr(second, field))
    return issues


def artifact_differences(expected, actual):
    issues = []
    for key in ('sha256', 'size'):
        left, right = expected.get(key), actual.get(key)
        if key == 'sha256':
            left, right = clean(left).lower(), clean(right).lower()
            valid = bool(SHA256.fullmatch(left) and SHA256.fullmatch(right))
        else:
            valid = type(left) is int and type(right) is int and min(left, right) > 0
        if not valid or left != right:
            issues.append(issue(key, left if valid else f'valid matching {key}: {left}', right))
    return issues


class HttpZip(io.RawIOBase):
    '''Seekable strict HTTP ranges with bounded reads for the zipfile parser.'''

    def __init__(self, url):
        self.url = url
        self.size = None
        self.position = 0
        self.validator = None
        self.downloaded = 0
        self.fetch(0, 0)

    def seek(self, offset, whence=io.SEEK_SET):
        base = {io.SEEK_SET: 0, io.SEEK_CUR: self.position, io.SEEK_END: self.size}[whence]
        if base + offset < 0:
            raise OSError('negative ZIP offset')
        self.position = base + offset
        return self.position

    def tell(self):
        return self.position

    def seekable(self):
        return True

    def read(self, size=-1):
        remaining = self.size - self.position
        count = remaining if size < 0 else min(size, remaining)
        if count <= 0:
            return b''
        data = self.fetch(self.position, self.position + count - 1)
        self.position += len(data)
        return data

    def fetch(self, start, stop):
        count = stop - start + 1
        if count + self.downloaded > MAX_JSON:
            raise ValueError('ZIP metadata range budget exceeded')
        headers = {'Range': f'bytes={start}-{stop}', 'Accept-Encoding': 'identity'}
        if self.validator:
            headers['If-Range'] = self.validator
        with urlopen(Request(self.url, headers=headers), timeout=TIMEOUT) as response:
            if response.status != 206:
                raise ValueError(f'HTTP Range requires 206; received {response.status}')
            match = re.fullmatch(r'bytes (\d+)-(\d+)/(\d+)', response.headers.get('Content-Range', ''))
            if not match or tuple(map(int, match.groups()[:2])) != (start, stop):
                raise ValueError('unexpected HTTP Content-Range for ZIP')
            total = int(match[3])
            if stop >= total or (self.size is not None and self.size != total):
                raise ValueError('ZIP length changed during range reads')
            validator = response.headers.get('ETag') or response.headers.get('Last-Modified')
            if self.validator is not None and self.validator != validator:
                raise ValueError('ZIP validator changed during range reads')
            self.size, self.validator = total, validator
            data = response.read(count + 1)
        if len(data) != count:
            raise ValueError('HTTP range body length does not match its header')
        self.downloaded += count
        return data


def zip_notes_document(source):
    with ZipFile(source) as archive:
        names = [member for member in archive.infolist() if member.filename == ZIP_NOTES]
        if len(names) != 1 or names[0].file_size > MAX_JSON:
            raise ValueError('ZIP must contain exactly one bounded release notes file at its root')
        return json_object(archive.read(names[0]))


def read_zip_notes(url):
    with HttpZip(url) as stream:
        return zip_notes_document(stream)


def json_object(data):
    value = json.loads(data)
    if not isinstance(value, dict):
        raise ValueError('expected a JSON object')
    return value


def get_bytes(url, limit=MAX_JSON):
    with urlopen(url, timeout=TIMEOUT) as response:
        data = response.read(limit + 1)
    if len(data) > limit:
        raise ValueError(f'response exceeds byte limit: {url}')
    return data


def get_json(url):
    return json_object(get_bytes(url))


def read_json(path):
    with path.open('rb') as stream:
        data = stream.read(MAX_JSON + 1)
    if len(data) > MAX_JSON:
        raise ValueError(f'JSON exceeds byte limit: {path}')
    return json_object(data)


def version_entry(document, version, *, stable=False):
    matches = [
        entry for entry in document['releases']
        if entry.get('version') == version and (not stable or entry.get('channel') == 'stable')
    ]
    if len(matches) != 1:
        raise ValueError(f'expected exactly one {version} record, found {len(matches)}')
    return matches[0]


class HomepageLinks(HTMLParser):
    def __init__(self):
        super().__init__()
        self.updates = set()

    def handle_starttag(self, tag, attrs):
        if tag == 'a':
            target = urlsplit(urljoin(SITE, dict(attrs).get('href') or ''))
            matched = re.fullmatch(r'(/site/s-[A-Za-z0-9_-]+)/(?:zh/)?updates/(?:index\.html)?', target.path)
            if target.scheme == 'https' and target.netloc == urlsplit(SITE).netloc and matched:
                self.updates.add(matched[1])


def website_locations(html):
    links = HomepageLinks()
    links.feed(html)
    if len(links.updates) != 1:
        raise ValueError('homepage does not identify exactly one published updates site')
    site = SITE + next(iter(links.updates))
    return {
        'en': site + '/updates/index.html',
        'zh': site + '/zh/updates/index.html',
        'feed': site + '/data/updates.json',
    }


def run_readonly_command(command, input_data=None):
    result = subprocess.run(command, input=input_data, capture_output=True, timeout=TIMEOUT)
    if result.returncode:
        error = result.stderr.decode('utf-8', errors='replace').strip()
        raise ValueError(f'{command[0]} exited {result.returncode}: {error[:400]}')
    return result.stdout


def website_translations(frontend, document):
    module = (frontend / 'src' / 'lib' / 'update-content.mjs').resolve()
    overlay = frontend / 'src' / 'data' / 'updates.en.json'
    if not module.is_file() or not overlay.is_file():
        raise FileNotFoundError(f'website English overlay or translator missing under {frontend}')
    script = '''
import { applyUpdateTranslations } from %s
import { readFileSync } from 'node:fs'
const { source, overlay } = JSON.parse(readFileSync(0, 'utf8'))
process.stdout.write(JSON.stringify(applyUpdateTranslations(source, overlay)))
''' % json.dumps(module.as_uri())
    payload = json.dumps({'source': document, 'overlay': read_json(overlay)}).encode('utf-8')
    return json_object(run_readonly_command(['node', '--input-type=module', '-e', script], payload))


def capture_website(record, *, translated=False):
    rows = []
    for row in record['items']:
        title, area, body = map(clean, (row.get('section'), row.get('area'), row.get('text')))
        if translated:
            rows.append((
                clean(row.get('groupKey', title)),
                title if row.get('sectionLang') != 'zh-CN' else '',
                NoteItem('', '' if row.get('untranslated') else body, '',
                         '' if row.get('areaLang') == 'zh-CN' else area),
            ))
        else:
            rows.append((title, '', NoteItem(body, '', area)))
    thanks = text_lines(record.get('thanks', record.get('notes')))
    thanks_en = text_lines(record.get('thanks_en', record.get('thanksEn', record.get('notes_en'))))
    return Notes(
        clean(record.get('version')), clean(record.get('date')), '', '',
        tuple(clean(value) for value in record.get('contributors', [])), tuple(group_rows(rows)),
        () if translated else thanks, thanks_en if translated else (),
    )


def website_clipping_issues(geometry):
    issues = []
    reported = set()
    if geometry['page_width'] > geometry['viewport'] + 1:
        issues.append(issue('document.scrollWidth', geometry['viewport'], geometry['page_width']))
    for item in geometry['text']:
        left, top, right, bottom = item['clip']
        if item['selector'] not in reported and (
            item['left'] < left - 1 or item['top'] < top - 1
            or item['right'] > right + 1 or item['bottom'] > bottom + 1
        ):
            issues.append(issue(item['selector'], 'visible within its clipping bounds', item['text']))
            reported.add(item['selector'])
    return issues


WEB_ANNOUNCEMENT = r'''
expectedVersion => {
  const release = document.getElementById('v' + expectedVersion);
  if (!release || release.hidden || !release.getClientRects().length) throw Error('Requested release is not rendered');
  const text = [];
  for (const [index, element] of Array.from(release.querySelectorAll(
    'h2,h3,time,[data-update-headline],[data-update-thanks],[data-update-credits],.update-area,.update-description'
  )).entries()) {
    if (!element.getClientRects().length || !element.innerText.trim()) continue;
    const range = document.createRange();
    range.selectNodeContents(element);
    const clip = [0, -1e9, document.documentElement.clientWidth, 1e9];
    for (let region = element; region && region !== document.documentElement; region = region.parentElement) {
      const style = getComputedStyle(region);
      const bounds = region.getBoundingClientRect();
      if (['hidden', 'clip', 'auto', 'scroll'].includes(style.overflowX)) {
        clip[0] = Math.max(clip[0], bounds.left + region.clientLeft);
        clip[2] = Math.min(clip[2], bounds.left + region.clientLeft + region.clientWidth);
      }
      if (['hidden', 'clip'].includes(style.overflowY)) {
        clip[1] = Math.max(clip[1], bounds.top + region.clientTop);
        clip[3] = Math.min(clip[3], bounds.top + region.clientTop + region.clientHeight);
      }
    }
    for (const bounds of range.getClientRects()) {
      if (!bounds.width || !bounds.height) continue;
      const { left, top, right, bottom } = bounds;
      text.push({ selector: element.localName + '.' + element.className + ' (release text ' + (index + 1) + ')',
                  text: element.innerText.trim(), left, top, right, bottom, clip });
    }
  }
  const groups = Array.from(release.querySelectorAll('[data-update-group]'));
  const count = groups.reduce((total, group) => total + group.querySelectorAll('[data-update-item]').length, 0);
  if (!count || !text.length) throw Error('Rendered announcement has no measurable text');
  const footer = release.querySelector('[data-update-credits]');
  const credits = footer?.innerText.trim().split(' · ').filter(Boolean) ?? [];
  const thanks = release.querySelector('[data-update-thanks]')?.innerText.trim() ?? '';
  const englishPage = document.documentElement.dataset.locale !== 'zh';
  const items = groups.flatMap(group => {
    const heading = group.querySelector('h3');
    return Array.from(group.querySelectorAll('[data-update-item]')).map(item => ({
      section: heading?.innerText ?? '', sectionLang: heading?.getAttribute('lang'),
      area: item.querySelector('.update-area')?.innerText ?? '',
      areaLang: item.querySelector('.update-area')?.getAttribute('lang'),
      text: item.querySelector('.update-description')?.innerText ?? '',
      untranslated: item.getAttribute('lang') === 'zh-CN',
    }));
  });
  return { viewport: document.documentElement.clientWidth, page_width: document.documentElement.scrollWidth,
           text, notes_state: document.documentElement.dataset.notesState, record: {
             version: expectedVersion, date: release.querySelector('time')?.dateTime ?? '',
             headline: release.querySelector('[data-update-headline]')?.innerText ?? '',
             items, contributors: credits,
             thanks: englishPage ? '' : thanks, thanks_en: englishPage ? thanks : '',
           } };
}
'''


def write_json(path, data):
    path.write_text(json.dumps(data, ensure_ascii=False, indent=2) + '\n', encoding='utf-8')


def inspect_website(locations, version, output):
    from playwright.sync_api import Error as BrowserError, sync_playwright

    with sync_playwright() as playwright:
        try:
            browser = playwright.chromium.launch()
        except BrowserError as error:
            raise ValueError(f'could not start Chromium: {error}') from error
        for language in ('zh', 'en'):
            for width in (360, 768, 1280):
                address = locations[language] + '#v' + version
                page = browser.new_page(viewport={'width': width, 'height': 900}, device_scale_factor=1)
                try:
                    response = page.goto(address, wait_until='domcontentloaded', timeout=15000)
                    if not response or not response.ok:
                        status = response.status if response else 'unknown'
                        raise ValueError(f'website HTTP {status}: {address}')
                    page.wait_for_function(
                        '/^(?:current|saved)$/.test(document.documentElement.dataset.notesState)',
                        timeout=15000,
                    )
                    page.evaluate('document.fonts.ready')
                    geometry = page.evaluate(WEB_ANNOUNCEMENT, version)
                    screenshot = output / f'website-{version}-{language}-{width}.png'
                    page.screenshot(path=str(screenshot), full_page=True, animations='disabled')
                    geometry_path = screenshot.with_suffix('.json')
                    write_json(geometry_path, geometry)
                    yield language, width, address, geometry, str(screenshot), str(geometry_path), None
                except (BrowserError, OSError, ValueError) as error:
                    yield language, width, address, None, None, None, str(error)
                finally:
                    page.close()


def github_assets(version):
    response = run_readonly_command(['gh', 'api', f'repos/{REPOSITORY}/releases/tags/v{version}'])
    release = json_object(response)
    if release['tag_name'] != f'v{version}' or release.get('draft') or release.get('prerelease'):
        raise ValueError('GitHub release does not match the stable version')
    assets = {}
    for asset in release['assets']:
        algorithm, _, digest = clean(asset.get('digest')).partition(':')
        name = asset['name']
        if name in assets:
            raise ValueError(f'duplicate GitHub asset {name}')
        assets[name] = {'sha256': digest if algorithm == 'sha256' else '', 'size': asset['size']}
    return assets


def public_asset(name, version):
    if not re.fullmatch(r'[A-Za-z0-9._-]+', name) or name in {'.', '..'}:
        raise ValueError('invalid publication asset name')
    return f'{SITE}{RELEASE_PATH}download/v{version}/{name}'


def bytes_identity(data):
    return {'sha256': hashlib.sha256(data).hexdigest(), 'size': len(data)}


def hash_public_asset(url, expected_size):
    digest = hashlib.sha256()
    size = 0
    with urlopen(url, timeout=TIMEOUT) as response:
        while block := response.read(1024 * 1024):
            size += len(block)
            if size > expected_size:
                raise ValueError('installer exceeded the size in the official catalog')
            digest.update(block)
    return {'sha256': digest.hexdigest(), 'size': size}


class Report:
    errors = (OSError, ValueError, KeyError, TypeError, AttributeError, ImportError,
              RuntimeError, subprocess.SubprocessError, BadZipFile)

    def __init__(self):
        self.checks = []

    def add(self, name, evidence, issues=None, *, status=None, **details):
        self.checks.append({
            'name': name, 'status': status or ('fail' if issues else 'pass'),
            'evidence': evidence, 'issues': issues or [], **details,
        })

    def read(self, name, evidence, operation):
        try:
            return operation()
        except self.errors as error:
            detail = str(error)
            if isinstance(error, HTTPError):
                detail += ': ' + error.read(4096).decode('utf-8', errors='replace')
            self.add(name, evidence, status='not_verified', error=detail)
            return None

    def compare(self, name, evidence, first, second, operation):
        if first is None or second is None:
            self.add(name, evidence, status='not_verified', error='one side could not be read')
        else:
            self.add(name, evidence, operation(first, second))


def verify_artifacts(report, manifest, version, hash_setup):
    latest = f'{SITE}{RELEASE_PATH}latest/download/'
    gh_source = f'https://github.com/{REPOSITORY}/releases/tag/v{version}'
    assets = report.read('distribution.github', gh_source, lambda: github_assets(version))
    for filename in (STABLE_MANIFEST, 'manifest-win-x64-stable.json'):
        for url in (latest + filename, public_asset(filename, version)):
            digest = report.read('distribution.manifest_read', url, lambda: bytes_identity(get_bytes(url)))
            report.compare('distribution.manifest', [gh_source, url],
                           assets.get(filename) if assets else None, digest, artifact_differences)

    name = f'Aris-{version}-win-x64-update.zip'
    zip_url = public_asset(name, version)
    asset = manifest['asset']
    expected_url = f'https://github.com/{REPOSITORY}/releases/download/v{version}/{name}'
    report.add('distribution.update_url', latest + STABLE_MANIFEST, [
        issue('asset.url', expected_url, asset.get('url'))
    ] if asset.get('url') != expected_url else [])
    report.compare('distribution.update_digest', [latest + STABLE_MANIFEST, gh_source],
                   asset, assets.get(name) if assets else None, artifact_differences)
    update = report.read('distribution.update_range', zip_url, lambda: range_identity(zip_url))
    if update:
        report.add('distribution.update_size', zip_url, [
            issue('size', asset.get('size'), update)
        ] if update != asset.get('size') else [])

    setup_name = f'HarkenSearch-{version}-win-x64-setup.exe'
    setup_url = public_asset(setup_name, version)
    for path in ('/versions.json', '/aris/versions.json'):
        url = SITE + path
        catalog = report.read('distribution.catalog_read', url, lambda: version_entry(get_json(url), version, stable=True))
        if catalog is None:
            continue
        expected_identity = manifest.get('build_id')
        checks = [
            issue(key, expected_identity, catalog.get(key)) for key in ('build_id', 'source_commit')
            if catalog.get(key) != expected_identity
        ]
        if catalog.get('setup', {}).get('url') != urlsplit(setup_url).path:
            checks.append(issue('setup.url', urlsplit(setup_url).path, catalog.get('setup', {}).get('url')))
        report.add('distribution.catalog_identity', url, checks)
        report.compare('distribution.setup_digest', [url, gh_source],
                       catalog.get('setup'), assets.get(setup_name) if assets else None, artifact_differences)

    setup = assets.get(setup_name) if assets else None
    if setup:
        remote_size = report.read('distribution.setup_head', setup_url, lambda: public_content_length(setup_url))
        if remote_size is not None:
            report.add('distribution.setup_size', setup_url, [
                issue('size', setup['size'], remote_size)
            ] if setup['size'] != remote_size else [])
        if hash_setup:
            result = report.read('distribution.setup_read', setup_url, lambda: hash_public_asset(setup_url, setup['size']))
            report.compare('distribution.setup_bytes', [gh_source, setup_url], setup, result, artifact_differences)
    if not hash_setup:
        report.add('distribution.setup_bytes', setup_url, status='not_requested',
                   error='installer download only takes place with --hash-setup')
    return zip_url


def range_identity(url):
    with HttpZip(url) as stream:
        return stream.size


def public_content_length(url):
    with urlopen(Request(url, method='HEAD'), timeout=TIMEOUT) as response:
        return int(response.headers['Content-Length'])


def check_notes(report, name, notes, source):
    if notes is None:
        return
    report.add(name + '.zh', source, content_issues(notes),
               groups=len(notes.sections), items=notes.item_count)
    report.add(name + '.en', source, english_issues(notes),
               translated=notes.translated_count, items=notes.item_count)


def compare_notes(report, name, expected, actual, evidence, language='zh', *, headline=True, authors=False):
    report.compare(name, evidence, expected, actual,
                   lambda left, right: note_differences(
                       left, right, language=language, compare_headline=headline, compare_author=authors))


def check_online_notes(report, args, version, zip_notes, manifest):
    online_path = SITE + RELEASE_PATH + 'notes.json'
    online = report.read('online.read', online_path, lambda: get_json(online_path))
    locations = report.read('site.discover', SITE, lambda: website_locations(get_bytes(SITE).decode('utf-8')))
    site_url = locations['feed'] if locations else SITE
    feed = report.read('site.feed_read', site_url, lambda: get_json(site_url)) if locations else None
    overlay_source = str(args.website_frontend / 'src' / 'data' / 'updates.en.json')
    translated = report.read('site.overlay_read', overlay_source,
                             lambda: website_translations(args.website_frontend, feed)) if feed else None
    history = report.read('repository.read', str(args.history), lambda: read_json(args.history))
    sources = {
        'repository': (history, str(args.history)),
        'package': (zip_notes, public_asset(f'Aris-{version}-win-x64-update.zip', version) + '#' + ZIP_NOTES),
        'online': (online, online_path),
    }
    reference = {}
    for target in dict.fromkeys((version, *args.compare_version)):
        readings = {}
        for name, (document, evidence) in sources.items():
            label = f'{name}.{target}'
            reading = report.read(label + '.read', evidence,
                                  lambda: capture_notes(version_entry(document, target))) if document else None
            readings[name] = reading
            check_notes(report, label, reading, evidence)
        reference[target] = readings['repository']
        for left, right in [('repository', 'package'), ('repository', 'online'), ('online', 'package')]:
            for language in ('zh', 'en'):
                label = f'{target}.{left}_vs_{right}.{language}'
                compare_notes(report, label, readings[left], readings[right],
                              [sources[left][1], sources[right][1]], language, authors=True)
        if online and target == version:
            entry = report.read('online.identity_read', online_path, lambda: version_entry(online, target))
            if entry:
                expected = {'build_id': manifest.get('build_id'), 'source_commit': manifest.get('build_id'),
                            'package_sha256': manifest['asset'].get('sha256')}
                report.add('online.identity', online_path, [
                    issue(key, value, entry.get(key)) for key, value in expected.items() if entry.get(key) != value
                ])
        for language, document in [('zh', feed), ('en', translated)]:
            evidence = [site_url, overlay_source] if language == 'en' else [site_url]
            site_record = report.read(f'site.static.{target}.{language}.read', evidence,
                                      lambda: capture_website(version_entry(document, target),
                                                              translated=language == 'en')) if document else None
            compare_notes(report, f'site.static.{target}.{language}.sync', readings['repository'],
                          site_record, [str(args.history), *evidence], language, headline=False)
    return reference, locations


def verify_website(report, reference, locations, output):
    if not locations:
        return
    for version, notes in reference.items():
        captures = report.read(f'site.browser.{version}', locations, lambda: list(inspect_website(locations, version, output)))
        if not captures:
            continue
        for language, width, address, geometry, screenshot, geometry_path, error in captures:
            name = f'site.{version}.{language}.{width}'
            if geometry is None:
                report.add(name + '.clipping', address, status='not_verified', error=error)
                continue
            evidence = [address, screenshot, geometry_path]
            report.add(name + '.clipping', evidence, website_clipping_issues(geometry),
                       measured_text_rects=len(geometry['text']))
            actual = capture_website(geometry['record'], translated=language == 'en')
            compare_notes(report, name + '.sync', notes, actual, evidence, language, headline=False)
            shown_headline = clean(geometry['record'].get('headline'))
            if not shown_headline or notes is None:
                report.add(name + '.headline', evidence, status='not_verified',
                           error='version heading is visible, but the announcement headline could not be matched')
            else:
                expected = notes.headline if language == 'zh' else notes.headline_en
                report.add(name + '.headline', evidence, [
                    issue('headline', expected, shown_headline)
                ] if not expected or expected != shown_headline else [])
            if language == 'en':
                unavailable = actual.item_count - actual.translated_count
                report.add(name + '.translation', evidence, [
                    issue('untranslated_items', 0, unavailable)
                ] if unavailable else [], translated=actual.translated_count, items=actual.item_count)


def observations(checks, observed_at):
    def notice(name, language):
        return language in name.split('.') or name in {
            'notes.read', 'repository.read', 'package.notes_read', 'online.read', 'online.identity_read',
            'online.identity', 'site.discover', 'site.feed_read',
        } or name.endswith('.read') and name.startswith(('repository.', 'package.', 'online.', 'site.browser.'))

    groups = [
        ('check:harken-website', lambda name: name.startswith(('site.', 'distribution.'))),
        ('check:harken-notice-zh', lambda name: notice(name, 'zh')),
        ('check:harken-notice-en', lambda name: notice(name, 'en') or name == 'site.overlay_read'),
    ]
    items = []
    for automation_id, belongs in groups:
        rows = [row for row in checks if belongs(row['name'])]
        bad = [row['name'] + '=' + row['status'] for row in rows if row['status'] not in {'pass', 'not_requested'}]
        items.append({
            'automationId': automation_id,
            'source': 'verification',
            'observedAt': observed_at,
            'lastRunAt': observed_at,
            'lastStatus': 'success' if rows and not bad else 'failure',
            'lastResult': (
                '; '.join(bad)[:380] if bad else
                f'{len(rows)} checks passed' if rows else 'No verifiable evidence'
            ),
        })
    return {'items': items}


def send_observations(project_id, checks, observed_at):
    if not re.fullmatch(r'project-[a-zA-Z0-9-]+', project_id):
        raise ValueError('expected an exact Cuevi project ID')
    blueprint = f'http://127.0.0.1:4319/v1/projects/{project_id}/blueprint'
    data = get_json(blueprint)
    report = observations(checks, observed_at)
    configured = {
        step.get('automationId')
        for node in data.get('nodes', [])
        for step in (node.get('automationSteps') or [])
    }
    expected = {row['automationId'] for row in report['items']}
    if data.get('projectId') != project_id or not expected <= configured:
        raise ValueError('target blueprint does not contain all Windows release checks')
    address = blueprint + '/automation-observations'
    payload = json.dumps(report).encode('utf-8')
    request = Request(address, data=payload, method='POST', headers={'Content-Type': 'application/json'})
    receipt = get_json(request)
    if receipt.get('accepted') != len(expected) or receipt.get('ignored') != 0:
        raise ValueError(f'Cuevi did not acknowledge all observations: {receipt}')
    return receipt


def native_geometry_issues(notice, viewport, frame_size):
    issues = []
    left, top, right, bottom = notice['controls']['body']
    origin_x, origin_y = viewport
    width, height = frame_size
    if right <= left or bottom <= top or left < origin_x - 1 or top < origin_y - 1 or (
        right > origin_x + width + 1 or bottom > origin_y + height + 1
    ):
        issues.append(issue('notice.body', [origin_x, origin_y, origin_x + width, origin_y + height],
                            [left, top, right, bottom]))
    if notice['scroll_y'] + 2 < notice['scroll_max']:
        issues.append(issue('notice.scroll_end', notice['scroll_max'], notice['scroll_y']))
    return issues


def native_case(exe, root, version, language, scale, width, output):
    import win32event
    import win32process
    from PIL import Image
    from qa_required_library_setup import PrivateDesktop, capture, wait_state
    from qa_transport_themes import Driver

    output.mkdir()
    local = root / 'profile' / 'Local'
    runtime = root / 'profile' / 'runtime'
    case_db = local / 'HarkenSearch' / 'Database' / output.name / 'main.db'
    case_db.parent.mkdir(parents=True)
    sqlite3.connect(case_db).close()
    (local / 'HarkenSearch' / 'settings.ini').write_text(
        '\n'.join([
            f'currentDbPath={case_db}', 'showWelcomeOnStartup=0', 'defaultPlayerPrompted=1',
            f'language={0 if language == "zh" else 1}', f'uiScalePercent={scale}', '',
        ]), encoding='utf-8',
    )
    driver = Driver(runtime, output)
    desktop = PrivateDesktop()
    process = None
    try:
        process, pid = desktop.start(exe, environment_overrides={
            'LOCALAPPDATA': str(local), 'APPDATA': str(root / 'profile' / 'Roaming'),
            'AURA_RUNTIME_ROOT': str(runtime), 'TEMP': str(root / 'temp'), 'TMP': str(root / 'temp'),
        })
        identity = driver.command({'cmd': 'magic_eq_identity'}, timeout=45)
        if identity['pid'] != pid or any(
            Path(identity[key]).resolve() != expected for key, expected in
            [('exe_path', exe), ('isolation_root', root), ('runtime_root', runtime)]
        ):
            raise ValueError('native render process, executable or pinned root does not match')
        wait_state(driver, lambda state: state['main_ui_ready'] and state.get('db_path')
                   and Path(state['db_path']).resolve() == case_db, 'isolated empty test library', 45)
        driver.command({'cmd': 'dock_viewport', 'width': width, 'height': 800})
        driver.command({'cmd': 'update_notice', 'action': 'open'})
        deadline = time.monotonic() + 10
        while True:
            first = driver.command({'cmd': 'update_notice', 'action': 'state'})
            if first['visible'] and first['rendered_version'] == version and first['items'] > 0:
                break
            if time.monotonic() >= deadline:
                raise ValueError(f'native notice did not render {version}: {first}')
            time.sleep(0.1)
        visual = driver.command({'cmd': 'qa_ui_pointer', 'phase': 'waveform_state'})
        if (visual.get('language'), visual.get('scale')) != (0 if language == 'zh' else 1, scale):
            raise ValueError(f'native UI did not use the requested language/scale: {visual}')
        top_path, bottom_path = output / 'top.png', output / 'bottom.png'
        capture(driver, top_path)
        last = first
        deadline = time.monotonic() + 10
        while time.monotonic() < deadline and last['scroll_y'] + 2 < last['scroll_max']:
            driver.command({'cmd': 'update_notice_pointer', 'control': 'body', 'phase': 'wheel', 'amount': -8})
            time.sleep(0.1)
            last = driver.command({'cmd': 'update_notice', 'action': 'state'})
        capture(driver, bottom_path)
        with Image.open(bottom_path) as image:
            size = image.size
        issues = native_geometry_issues(last, visual['viewport'], size)
        details = {
            'identity': identity, 'first': first, 'last': last, 'observed_scale': scale,
            'language': language, 'requested_window': [width, 800], 'rendered_frame': size,
            'screenshots': [str(top_path), str(bottom_path)],
        }
        write_json(output / 'geometry.json', details)
        return issues
    finally:
        try:
            if process is not None:
                if win32event.WaitForSingleObject(process, 0) == win32event.WAIT_TIMEOUT:
                    win32process.TerminateProcess(process, 0)
                    win32event.WaitForSingleObject(process, 5000)
                process.Close()
        finally:
            desktop.close()


def verify_native(report, args, version):
    if not args.qa_exe:
        for language in ('zh', 'en'):
            report.add(f'native.{language}.capture', 'local isolated QA EXE',
                       status='not_verified', error='no pinned QA EXE supplied')
        return
    try:
        from qa_scan_speed import contains_root_literal

        exe, root = args.qa_exe.resolve(strict=True), args.qa_isolation_root.resolve()
        with exe.open('rb') as stream:
            digest = hashlib.file_digest(stream, 'sha256').hexdigest()
        if digest != args.qa_exe_sha256.lower() or not contains_root_literal(exe, root):
            raise ValueError('QA EXE hash or its compiled isolation root does not match')
        notes = exe.parent / ZIP_NOTES
        version_entry(read_json(notes), version)
        if root.is_relative_to(HISTORY.parent.parent) or root.is_relative_to(exe.parent):
            raise ValueError('native test root must be outside the repository and the EXE directory')
        (root / 'profile' / 'runtime').mkdir(parents=True, exist_ok=False)
        (root / 'temp').mkdir()
        for language in ('zh', 'en'):
            for scale in (100, 150):
                for width in (1024, 1440):
                    name = f'native.{language}.{width}.{scale}'
                    evidence = args.evidence_dir / name
                    issues = report.read(name, str(evidence), lambda: native_case(
                        exe, root, version, language, scale, width, evidence
                    ))
                    if issues is not None:
                        report.add(name, str(evidence / 'geometry.json'), issues,
                                   status='fail' if issues else 'needs_review',
                                   error='viewport/scroll measured; verify individual glyphs in the saved frames',
                                   exe_sha256=digest)
    except Report.errors as error:
        for language in ('zh', 'en'):
            report.add(f'native.{language}.capture', str(args.qa_exe), status='not_verified', error=str(error))


def verify_candidate(report, args):
    inputs = [
        ('repository', args.history, read_json, capture_notes),
        ('package', args.candidate_package, zip_notes_document, capture_notes),
        ('site.zh', args.candidate_website_feed, read_json, capture_website),
        ('site.en', args.candidate_website_feed,
         lambda path: website_translations(args.website_frontend, read_json(path)),
         lambda record: capture_website(record, translated=True)),
    ]
    sources = {
        name: (report.read(f'candidate.{name}.read', str(path), lambda: reader(path)), path, capture)
        for name, path, reader, capture in inputs
    }
    for version in dict.fromkeys((args.version, *args.compare_version)):
        records = {}
        for name, (document, path, capture) in sources.items():
            label = f'candidate.{version}.{name}'
            notes = report.read(label + '.read', str(path),
                                lambda: capture(version_entry(document, version))) if document else None
            records[name] = notes
            if name in ('repository', 'package'):
                check_notes(report, label, notes, str(path))
        expected = records['repository']
        for language in ('zh', 'en'):
            compare_notes(report, f'candidate.{version}.package.{language}.sync', expected,
                          records['package'], [str(args.history), str(args.candidate_package)], language,
                          authors=True)
            compare_notes(report, f'candidate.{version}.site.{language}.sync', expected,
                          records[f'site.{language}'], [str(args.history), str(args.candidate_website_feed)],
                          language, headline=False)


def verify(args):
    report = Report()
    if args.candidate_package:
        verify_candidate(report, args)
        return report_payload(report, args.version, mode='candidate')
    manifest_url = SITE + RELEASE_PATH + 'latest/download/' + STABLE_MANIFEST
    manifest = report.read('distribution.stable_read', manifest_url, lambda: get_json(manifest_url))
    version = args.version or (manifest.get('version') if manifest else None)
    if version is None or not VERSION.fullmatch(version):
        report.add('distribution.version', manifest_url, status='not_verified', error='cannot identify version')
    elif manifest:
        if manifest.get('version') != version or manifest.get('channel') != 'stable' or not manifest.get('asset'):
            report.add('distribution.version', manifest_url, [
                issue('stable_manifest', version, manifest.get('version'))
            ])
        else:
            zip_url = report.read('distribution.read', manifest_url,
                                  lambda: verify_artifacts(report, manifest, version, args.hash_setup))
            zip_notes = report.read('package.notes_read', zip_url, lambda: read_zip_notes(zip_url)) if zip_url else None
            result = report.read('notes.read', str(args.history),
                                 lambda: check_online_notes(report, args, version, zip_notes, manifest))
            if result:
                records, locations = result
                verify_website(report, records, locations, args.evidence_dir)
            verify_native(report, args, version)
    when = datetime.now(timezone.utc).isoformat(timespec='seconds').replace('+00:00', 'Z')
    write_json(args.evidence_dir / 'blueprint-observations.json', observations(report.checks, when))
    if args.write_blueprint:
        reply = report.read('blueprint.write', args.write_blueprint,
                            lambda: send_observations(args.write_blueprint, report.checks, when))
        if reply is not None:
            write_json(args.evidence_dir / 'blueprint-receipt.json', reply)
            report.add('blueprint.write', str(args.evidence_dir / 'blueprint-receipt.json'))
    return report_payload(report, version, mode='published', observed_at=when)


def report_payload(report, version, *, mode, observed_at=None):
    checks = report.checks
    ok = all(row['status'] in {'pass', 'not_requested'} for row in checks)
    return {
        'version': version, 'mode': mode,
        'observed_at': observed_at or datetime.now(timezone.utc).isoformat(),
        'ok': ok, 'checks': checks,
    }


def release_version(raw):
    if not VERSION.fullmatch(raw):
        raise argparse.ArgumentTypeError('expected X.Y.Z')
    return raw


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--version', type=release_version, help='Require this exact currently published Windows version.')
    parser.add_argument('--compare-version', type=release_version, action='append', default=[],
                        help='Also check this history version in the same bundle and website feed.')
    parser.add_argument('--history', type=Path, default=HISTORY)
    parser.add_argument('--website-frontend', type=Path, required=True,
                        help='Read-only HarkenSearch/frontend checkout for the existing English overlay.')
    parser.add_argument('--evidence-dir', type=Path, required=True,
                        help='New directory outside this repository for reports and screenshots.')
    parser.add_argument('--hash-setup', action='store_true', help='Stream and hash the official installer without running it.')
    parser.add_argument('--json', action='store_true', help='Also emit the full report on stdout.')
    parser.add_argument('--write-blueprint', metavar='PROJECT_ID',
                        help='Explicitly write verification observations on the loopback Cuevi host.')
    parser.add_argument('--qa-exe', type=Path, help='Pinned Windows isolation QA EXE; never a normal installation.')
    parser.add_argument('--qa-exe-sha256', help='Expected SHA-256 of the isolated QA EXE.')
    parser.add_argument('--qa-isolation-root', type=Path, help='Dedicated, unused root pinned in --qa-exe.')
    parser.add_argument('--candidate-package', type=Path, help='Local unpublished ZIP for data-only verification.')
    parser.add_argument('--candidate-website-feed', type=Path, help='Local website feed generated from the candidate.')
    args = parser.parse_args(argv)
    native = [args.qa_exe, args.qa_exe_sha256, args.qa_isolation_root]
    if any(native) and (not all(native) or not SHA256.fullmatch(args.qa_exe_sha256)):
        parser.error('native evidence needs the EXE, its SHA-256 and its pinned isolation root')
    if args.write_blueprint and not re.fullmatch(r'project-[a-zA-Z0-9-]+', args.write_blueprint):
        parser.error('--write-blueprint requires the exact Cuevi project ID')
    if args.candidate_package or args.candidate_website_feed:
        if not (args.version and args.candidate_package and args.candidate_website_feed):
            parser.error('candidate mode requires --version, --candidate-package and --candidate-website-feed')
        if args.hash_setup or args.write_blueprint or any(native):
            parser.error('candidate data checks do not inspect or write published-release observations')
    args.evidence_dir = args.evidence_dir.resolve()
    if args.evidence_dir.is_relative_to(HISTORY.parent.parent):
        parser.error('--evidence-dir must be outside the repository')
    try:
        args.evidence_dir.mkdir(parents=True, exist_ok=False)
    except OSError as error:
        parser.error(str(error))
    result = verify(args)
    path = args.evidence_dir / 'report.json'
    write_json(path, result)
    if args.json:
        print(json.dumps(result, ensure_ascii=True))
    else:
        for row in result['checks']:
            print(f"{row['status']:>12}  {row['name']} ({len(row['issues'])} differences)")
        print(path)
    return 0 if result['ok'] else 1


if __name__ == '__main__':
    raise SystemExit(main())
