import io
import json
from pathlib import Path
from tempfile import TemporaryDirectory
from types import SimpleNamespace
import unittest
from unittest.mock import patch
from zipfile import ZIP_DEFLATED, ZipFile

from tools import check_release_sync as sync


def release():
    return {
        'version': '1.0.47',
        'release_date': '2026-11-25',
        'headline': '本版改进',
        'headline_en': 'Release improvements',
        'contributors': ['Cindy'],
        'sections': [
            {
                'title': '搜索',
                'title_en': 'Search',
                'items': [
                    {
                        'name': '',
                        'list': ['修复第一项', '修复第二项'],
                        'list_en': {'修复第一项': 'First fix', '修复第二项': 'Second fix'},
                    }
                ],
            }
        ],
    }


def credited_release(authors=('AesoVita',), summary=None):
    if summary is None:
        summary = ['Cindy', *(name for name in dict.fromkeys(authors) if name != 'Cindy')]
    return {
        'version': '1.0.48',
        'release_date': '2026-12-11',
        'headline': '本版改进',
        'headline_en': 'Release improvements',
        'contributors': list(summary),
        'sections': [
            {
                'title': '搜索',
                'title_en': 'Search',
                'items': [
                    {
                        'name': author,
                        'list': [{
                            'title': f'第{index + 1}项',
                            'description': '修复这一项',
                            'title_en': f'Item {index + 1}',
                            'description_en': 'Fixed this item',
                        }],
                    }
                    for index, author in enumerate(authors)
                ],
            }
        ],
    }


class ReleaseNotesChecks(unittest.TestCase):
    def test_valid_notes_pass(self):
        record = sync.capture_notes(release())
        self.assertEqual(sync.content_issues(record), [])
        self.assertEqual(sync.english_issues(record), [])
        self.assertEqual(record.item_count, 2)

    def test_missing_translation_is_not_counted_as_english(self):
        data = release()
        del data['headline_en']
        del data['sections'][0]['items'][0]['list_en']['修复第二项']
        record = sync.capture_notes(data)
        self.assertEqual(record.translated_count, 1)
        self.assertEqual(
            {issue['field'] for issue in sync.english_issues(record)},
            {'headline_en', 'sections[0].items[1].text_en'},
        )

    def test_han_text_in_english_is_not_counted(self):
        data = release()
        data['sections'][0]['items'][0]['list_en']['修复第一项'] = 'Fix 搜索'
        record = sync.capture_notes(data)
        self.assertEqual(record.translated_count, 1)
        self.assertEqual(len(sync.english_issues(record)), 1)

    def test_source_difference_has_field_and_each_side(self):
        first = sync.capture_notes(release())
        shortened = release()
        shortened['sections'][0]['items'][0]['list'].pop()
        other = sync.capture_notes(shortened)
        self.assertIn(
            {'field': 'sections[0].item_count', 'expected': 2, 'actual': 1},
            sync.note_differences(first, other, language='zh'),
        )

    def test_reordering_is_not_hidden_by_matching_counts(self):
        first = sync.capture_notes(release())
        reordered = release()
        reordered['sections'][0]['items'][0]['list'].reverse()
        other = sync.capture_notes(reordered)
        self.assertIn(
            {'field': 'sections[0].items[0].text', 'expected': '修复第一项', 'actual': '修复第二项'},
            sync.note_differences(first, other, language='zh'),
        )

    def test_bad_credit_and_pr_number_are_separate_errors(self):
        data = release()
        data['contributors'] = ['Someone']
        data['sections'][0]['items'][0]['list'][0] = '修复 PR #234'
        fields = {issue['field'] for issue in sync.content_issues(sync.capture_notes(data))}
        self.assertEqual(fields, {'contributors', 'sections[0].items[0].text'})

    def test_online_envelope_and_object_items_keep_their_heading(self):
        data = release()
        data['sections'][0]['items'][0]['list'].append(
            {'title': '重要', 'text': '新规则', 'title_en': 'Important', 'text_en': 'New rule'}
        )
        record = sync.capture_notes({'version': data['version'], 'record': data})
        self.assertEqual(record.sections[0].items[-1].title, '重要')
        self.assertEqual(record.sections[0].items[-1].title_en, 'Important')
        self.assertEqual(record.translated_count, 3)

    def test_current_history_keeps_whole_version_credit(self):
        history = json.loads(
            (Path(__file__).resolve().parents[1] / 'installer' / 'harken_release_history.json')
            .read_text(encoding='utf-8')
        )
        entry = next(row for row in history['releases'] if row['version'] == '1.0.47')
        record = sync.capture_notes(entry)
        self.assertEqual(sync.content_issues(record), [])
        self.assertEqual(sync.english_issues(record), [])

    def test_legacy_credit_list_stays_closed(self):
        data = release()
        data['contributors'] = ['Cindy', 'AesoVita']
        fields = {issue['field'] for issue in sync.content_issues(sync.capture_notes(data))}
        self.assertEqual(fields, {'contributors'})

    def test_item_author_matches_the_summary_from_1_0_48(self):
        record = sync.capture_notes(credited_release(('AesoVita', 'zqm-web', 'AesoVita')))
        self.assertEqual([item.author for item in record.sections[0].items], ['AesoVita', 'zqm-web', 'AesoVita'])
        self.assertEqual(sync.content_issues(record), [])
        self.assertEqual(sync.english_issues(record), [])
        strings = credited_release(('HarkenDeveloper-zhongziyu',))
        strings['sections'][0]['items'] = [{
            'name': 'HarkenDeveloper-zhongziyu',
            'list': ['修复这一项'],
            'list_en': {'修复这一项': 'Fixed this item'},
        }]
        self.assertEqual(sync.capture_notes(strings).sections[0].items[0].author, 'HarkenDeveloper-zhongziyu')
        self.assertEqual(sync.content_issues(sync.capture_notes(strings)), [])

    def test_swapped_authors_fail_the_cross_source_comparison(self):
        summary = ['Cindy', 'AesoVita', 'zqm-web']
        original = sync.capture_notes(credited_release(('AesoVita', 'zqm-web'), summary))
        swapped = sync.capture_notes(credited_release(('zqm-web', 'AesoVita'), summary))
        self.assertEqual(sync.content_issues(original), [])
        self.assertEqual(sync.content_issues(swapped), [])
        self.assertEqual(sync.note_differences(original, swapped, language='zh'), [
            {'field': 'sections[0].items[0].author', 'expected': 'AesoVita', 'actual': 'zqm-web'},
            {'field': 'sections[0].items[1].author', 'expected': 'zqm-web', 'actual': 'AesoVita'},
        ])
        legacy = release()
        legacy['sections'][0]['items'][0]['name'] = 'Cindy'
        moved = release()
        self.assertEqual(sync.note_differences(sync.capture_notes(legacy), sync.capture_notes(moved), language='zh'), [])

    def test_1_0_48_without_an_item_author_fails(self):
        data = credited_release(('AesoVita',))
        data['sections'][0]['items'][0]['name'] = ''
        data['sections'][0]['items'][0]['list'][0]['developer'] = 'AesoVita'
        data['contributors'] = ['Cindy']
        fields = {issue['field'] for issue in sync.content_issues(sync.capture_notes(data))}
        self.assertEqual(fields, {'sections[0].items[0].author'})

    def test_section_submitters_do_not_count_as_the_item_author(self):
        data = credited_release(('AesoVita',))
        data['sections'][0]['contributors'] = ['AesoVita']
        fields = {issue['field'] for issue in sync.content_issues(sync.capture_notes(data))}
        self.assertIn('sections[0].items[0].author', fields)

    def test_summary_must_name_cindy_and_only_the_people_on_items(self):
        missing_cindy = credited_release(('AesoVita',), summary=['AesoVita'])
        extra_person = credited_release(('Cindy',), summary=['Cindy', 'zqm-web'])
        outsider = credited_release(('AesoVita',), summary=['Cindy', 'AesoVita', 'Someone'])
        repeated = credited_release(('Cindy',), summary=['Cindy', 'Cindy'])
        self.assertIn('contributors', {issue['field'] for issue in sync.content_issues(sync.capture_notes(missing_cindy))})
        self.assertIn('contributors', {issue['field'] for issue in sync.content_issues(sync.capture_notes(extra_person))})
        self.assertIn('contributors', {issue['field'] for issue in sync.content_issues(sync.capture_notes(outsider))})
        self.assertIn('contributors', {issue['field'] for issue in sync.content_issues(sync.capture_notes(repeated))})
        appended = credited_release(('AesoVita',), summary=['Cindy'])
        self.assertEqual(sync.content_issues(sync.capture_notes(appended)), [])
        extra_section = credited_release(('AesoVita',))
        extra_section['sections'][0]['items'] = [{
            'name': 'AesoVita',
            'list': ['修复这一项'],
            'list_en': {'修复这一项': 'Fixed this item'},
        }]
        extra_section['sections'][0]['contributors'] = ['zqm-web']
        self.assertIn('contributors', {
            issue['field'] for issue in sync.content_issues(sync.capture_notes(extra_section))
        })

    def test_names_and_pr_numbers_stay_out_of_the_description(self):
        data = credited_release(('HarkenDeveloper-zhongziyu',))
        data['sections'][0]['items'][0]['list'][0]['description'] = '修复 PR #12'
        data['sections'][0]['items'][0]['list'][0]['description_en'] = 'Fixed by AesoVita'
        issues = sync.content_issues(sync.capture_notes(data))
        english = sync.english_issues(sync.capture_notes(data))
        self.assertEqual({issue['field'] for issue in issues}, {'sections[0].items[0].text'})
        self.assertEqual({issue['field'] for issue in english}, {'sections[0].items[0].text_en'})

    def test_flat_items_use_the_existing_by_field(self):
        data = {
            'version': '1.0.48',
            'release_date': '2026-12-11',
            'headline': '本版改进',
            'headline_en': 'Release improvements',
            'contributors': ['Cindy', 'zqm-web'],
            'items': [{
                'category': 'fix', 'title': '搜索', 'text': '修复这一项', 'text_en': 'Fixed this item', 'by': 'zqm-web',
            }],
        }
        record = sync.capture_notes(data)
        self.assertEqual(record.sections[0].items[0].author, 'zqm-web')
        self.assertEqual(sync.content_issues(record), [])
        data['items'][0].pop('by')
        data['contributors'] = ['Cindy']
        fields = {issue['field'] for issue in sync.content_issues(sync.capture_notes(data))}
        self.assertEqual(fields, {'sections[0].items[0].author'})


class ArtifactChecks(unittest.TestCase):
    def test_sha256_disagreement_is_not_a_pass_when_lengths_match(self):
        issues = sync.artifact_differences(
            {'sha256': 'a' * 64, 'size': 12}, {'sha256': 'b' * 64, 'size': 12}
        )
        self.assertEqual(issues, [{'field': 'sha256', 'expected': 'a' * 64, 'actual': 'b' * 64}])

    def test_absent_digests_do_not_match(self):
        self.assertTrue(sync.artifact_differences({'size': 12}, {'size': 12}))

    def test_zip_note_read_uses_ranges_instead_of_grabbing_large_assets(self):
        target = io.BytesIO()
        with ZipFile(target, 'w') as archive:
            archive.writestr('HarkenSearch.exe', bytes(range(256)) * 1024)
            archive.writestr('aris_release_notes.json', json.dumps({'releases': [release()]}), ZIP_DEFLATED)
        data = target.getvalue()
        served = []

        def serve(request, *, timeout):
            value = request.get_header('Range')
            start, stop = map(int, value.removeprefix('bytes=').split('-'))
            body = io.BytesIO(data[start : stop + 1])
            body.status = 206
            body.headers = {'Content-Range': f'bytes {start}-{stop}/{len(data)}', 'ETag': 'same'}
            served.append(stop - start + 1)
            return body

        with patch.object(sync, 'urlopen', side_effect=serve):
            notes = sync.read_zip_notes('https://example.invalid/update.zip')
        self.assertEqual(notes['releases'][0], release())
        self.assertLess(sum(served), len(data) // 2)

    def test_refuses_full_download_when_server_ignores_range(self):
        body = io.BytesIO(b'')
        body.status = 200
        body.headers = {}
        with patch.object(sync, 'urlopen', return_value=body):
            with self.assertRaisesRegex(ValueError, '206'):
                sync.read_zip_notes('https://example.invalid/update.zip')


class PublicationChecks(unittest.TestCase):
    def test_finds_the_versioned_website_from_homepage_links(self):
        html = '<a href=/site/s-qa-123/updates/index.html>Updates</a>'
        self.assertEqual(
            sync.website_locations(html),
            {
                'en': sync.SITE + '/site/s-qa-123/updates/index.html',
                'zh': sync.SITE + '/site/s-qa-123/zh/updates/index.html',
                'feed': sync.SITE + '/site/s-qa-123/data/updates.json',
            },
        )

    def test_website_clipping_reports_the_text_and_selector(self):
        geometry = {
            'viewport': 360, 'page_width': 360,
            'text': [
                {'selector': 'li:first-child p', 'text': 'clipped', 'left': 10,
                 'right': 349, 'top': 50, 'bottom': 74, 'clip': [10, 40, 342, 80]},
                {'selector': 'li:last-child p', 'text': 'wraps normally', 'left': 10,
                 'right': 339, 'top': 700, 'bottom': 740, 'clip': [0, -10000, 360, 10000]},
            ],
        }
        self.assertEqual(
            sync.website_clipping_issues(geometry),
            [{'field': 'li:first-child p', 'expected': 'visible within its clipping bounds',
              'actual': 'clipped'}],
        )

    def test_website_fallback_never_becomes_translation(self):
        data = {'version': '1.0.47', 'date': '2026-11-25', 'contributors': ['Cindy'], 'items': [
            {'section': 'Search', 'groupKey': '搜索', 'sectionLang': 'en',
             'text': '修复第一项', 'untranslated': True},
            {'section': 'Search', 'groupKey': '搜索', 'sectionLang': 'en', 'text': 'Second fix'},
        ]}
        result = sync.capture_website(data, translated=True)
        self.assertEqual(result.sections[0].title_en, 'Search')
        self.assertEqual(result.translated_count, 1)
        self.assertEqual(result.sections[0].items[0].text_en, '')

    def test_observations_are_failure_when_evidence_is_missing(self):
        when = '2026-12-08T09:01:00Z'
        report = sync.observations(
            [{'name': 'repository.en', 'status': 'not_verified', 'evidence': 'missing'}], when
        )
        by_id = {row['automationId']: row for row in report['items']}
        self.assertEqual(by_id['check:harken-notice-en']['lastStatus'], 'failure')
        self.assertEqual(by_id['check:harken-notice-zh']['lastStatus'], 'failure')
        self.assertTrue(all(row['source'] == 'verification' for row in by_id.values()))

    def test_native_geometry_separates_cropped_body_and_unreachable_end(self):
        notice = {'controls': {'body': [20, 10, 121, 100]}, 'scroll_y': 20, 'scroll_max': 60}
        issues = sync.native_geometry_issues(notice, [0, 0], (118, 101))
        self.assertEqual([row['field'] for row in issues], ['notice.body', 'notice.scroll_end'])
        notice['scroll_y'] = 60
        self.assertEqual(sync.native_geometry_issues(notice, [0, 0], (122, 101)), [])

    def test_failed_package_read_cannot_leave_a_successful_notice_readout(self):
        checks = [
            {'name': 'repository.1.0.47.en', 'status': 'pass'},
            {'name': 'package.notes_read', 'status': 'not_verified'},
        ]
        rows = sync.observations(checks, '2026-12-08T09:01:00Z')['items']
        self.assertEqual(rows[2]['lastStatus'], 'failure')

    def test_blueprint_write_refuses_another_project_or_misplaced_checks(self):
        checks = [
            {'automationId': 'check:harken-website'},
            {'automationId': 'check:harken-notice-zh'},
            {'automationId': 'check:harken-notice-en'},
        ]
        address = 'http://127.0.0.1:4319/v1/projects/project-fixture/blueprint'
        replies = {'projectId': 'project-other', 'nodes': [{'automationSteps': checks}]}
        with patch.object(sync, 'get_json', return_value=replies) as get_json:
            with self.assertRaisesRegex(ValueError, 'Windows release checks'):
                sync.send_observations('project-fixture', [], '2026-12-08T09:01:00Z')
            get_json.assert_called_once_with(address)
        replies = {'projectId': 'project-fixture', 'nodes': [{'automationSteps': checks[:2]}]}
        with patch.object(sync, 'get_json', return_value=replies) as get_json:
            with self.assertRaisesRegex(ValueError, 'Windows release checks'):
                sync.send_observations('project-fixture', [], '2026-12-08T09:01:00Z')
            get_json.assert_called_once_with(address)

    def test_candidate_mode_checks_its_own_bundle_and_website_not_publication(self):
        with TemporaryDirectory() as temp:
            root = Path(temp)
            source, feed, archive = [root / name for name in ('history.json', 'feed.json', 'update.zip')]
            note = release()
            history = {'releases': [note]}
            source.write_text(json.dumps(history), encoding='utf-8')
            with ZipFile(archive, 'w') as bundle:
                bundle.writestr('aris_release_notes.json', json.dumps(history))
            rows = {'releases': [{
                'version': note['version'], 'date': note['release_date'], 'contributors': note['contributors'],
                'items': [{'section': '搜索', 'area': '', 'text': original}
                          for original in ('修复第一项', '修复第二项')],
            }]}
            feed.write_text(json.dumps(rows), encoding='utf-8')
            english = {'releases': [{**rows['releases'][0], 'items': [
                {'section': 'Search', 'groupKey': '搜索', 'text': translation}
                for translation in ('First fix', 'Second fix')
            ]}]}
            args = SimpleNamespace(history=source, candidate_package=archive, candidate_website_feed=feed,
                                   website_frontend=root, version='1.0.47', compare_version=[])
            with patch.object(sync, 'website_translations', return_value=english), patch.object(
                sync, 'urlopen', side_effect=AssertionError('candidate mode contacted a network service')
            ):
                report = sync.Report()
                sync.verify_candidate(report, args)
                self.assertTrue(report.checks)
                self.assertTrue(all(row['status'] == 'pass' for row in report.checks), report.checks)
                english['releases'][0]['items'][1]['text'] = 'Wrong translation'
                report = sync.Report()
                sync.verify_candidate(report, args)
                self.assertTrue(any(row['status'] == 'fail' and row['name'].endswith('.en.sync')
                                    for row in report.checks))


if __name__ == '__main__':
    unittest.main()
