"""Window-free checks for the standalone benchmark. Run directly, outside CTest."""
import argparse
import contextlib
import io
import json
from pathlib import Path
import struct
import subprocess
import tempfile
import unittest
from unittest.mock import patch

from PIL import Image, ImageChops, ImageDraw

from accuracy_cases import suite
from accuracy_hard import USER_CASES, require_user_cases, user_cases
from accuracy_common import latency, read_measurement, run_worker, schedule, timing_table, verify_shared_plans
from ocr_accuracy import BENCHMARK, SCHEMA, WORK, compare, decode, fixtures, markdown, recognition_table
from ocr_fixtures import Case, font, generated, supplied
from ocr_metrics import distance, label_changes, rates, score, summarize, tokens


LAUNCHES = b'RUN1' + struct.pack('<8Q', 1, 0, 1, 0, 0, 0, 0, 0)


class Metrics(unittest.TestCase):
    def test_exact_labels_reserve_occurrences_and_keep_symbols(self):
        counts = score('Gain -6.2\nGain\nIdle\nID-28', 'Idle Gain +6.2 id-28', literal_labels=True)
        self.assertEqual((counts['labels'], counts['exact_labels']), (4, 2))
        counts = score('Gain -6.2\nGain', 'Gain -6.2', literal_labels=True)
        self.assertEqual(counts['exact_labels'], 1)
        counts = score('Build\nfoo?(a|b)', 'foo?(a|b) Build', literal_labels=True, long_word='foo?(a|b)')
        self.assertEqual((counts['exact_labels'], counts['exact_long_words']), (2, 1))

    def test_bit_vectors_match_edit_matrix(self):
        from itertools import product

        def matrix(a, b, substitutions):
            previous = list(range(len(b) + 1))
            for i, left in enumerate(a, 1):
                row = [i]
                for j, right in enumerate(b, 1):
                    cost = 0 if left == right else (1 if substitutions else 2)
                    row.append(min(row[-1] + 1, previous[j] + 1, previous[j - 1] + cost))
                previous = row
            return previous[-1]

        short = [''.join(chars) for n in range(6) for chars in product('ab', repeat=n)]
        pairs = list(product(short, repeat=2))
        # Both long strings and word lists cross machine-word boundaries.
        pairs += [('xİğ😀' * 40, 'İğé' * 49), (['a', 'b', 'b'] * 64, ['b', 'c', 'a'] * 37),
                  ('z' * 2048, 'aaa'), ('z', 'z' * 2048)]
        for a, b in pairs:
            for allow in (True, False):
                self.assertEqual(distance(a, b, substitutions=allow), matrix(a, b, allow))

    def test_one_label_change_separates_reordering_loss_and_extra_predictions(self):
        image = Image.new('RGB', (64, 16))
        prior = Case('p', 'ids', image, 'a b c')
        later = Case('q', 'ids', image, 'a b c d')
        result, = label_changes([prior, later], ['a b c', 'c a d d private'])
        self.assertEqual(result, dict(before='p', after='q', new_matched=1, lost=1, extra=2, misplaced=1,
                                      lost_matches=1, recovered=0))
        corrected, = label_changes([prior, later], ['a b error', 'a b c d'])
        self.assertEqual((corrected['lost'], corrected['lost_matches'], corrected['recovered']), (1, 0, 1))
        self.assertNotIn('private', json.dumps(result))
        # An earlier false positive cannot count as a newly recognized label.
        unchanged, = label_changes([prior, later], ['a b c d', 'a b c d'])
        self.assertEqual(unchanged['new_matched'], 0)
        with self.assertRaises(ValueError):
            label_changes([later, prior], ['ok', 'ok'])
        with self.assertRaises(ValueError):
            label_changes([prior, later], ['only one response'])

    def test_f1_counts_every_surplus_occurrence(self):
        row = rates(score('a a b c', 'a a a b x'))
        self.assertEqual((row['true_positives'], row['false_positives'], row['false_negatives']), (3, 2, 1))
        self.assertEqual((row['precision'], row['recall'], row['f1']), (.6, .75, round(6 / 9, 8)))
        self.assertEqual(row['false_discovery_rate'], .4)
        self.assertEqual(rates(score('a', ''))['f1'], 0)
        self.assertEqual(rates(score('', 'x'))['f1'], 0)
        self.assertIsNone(rates(score('', ''))['f1'])
        self.assertIsNone(row['page_false_positive_rate'])

    def test_negative_images_and_exact_accuracy(self):
        pairs = [('', ''), ('', '?'), ('', 'extra'), ('One', 'one'), ('Two', ''), ('OK', 'OK')]
        c = summarize([dict(group='demo', counts=score(*p)) for p in pairs])['overall']
        self.assertEqual((c['true_positive_pages'], c['true_negative_pages']), (2, 1))
        self.assertEqual((c['false_positive_pages'], c['false_negative_pages']), (2, 1))
        self.assertEqual(c['page_false_positive_rate'], round(2 / 3, 8))
        self.assertEqual(c['page_presence_accuracy'], .5)
        self.assertEqual(c['exact_text_accuracy'], round(2 / 6, 8))
        self.assertEqual(c['positive_text_accuracy'], round(1 / 3, 8))
        self.assertEqual(c['word_sequence_accuracy'], round(4 / 6, 8))

    def test_multiplicity(self):
        row = score('one one two three', 'one two two two other')
        self.assertEqual((row['matched'], row['missing'], row['duplicates'], row['unexpected'], row['misplaced']),
                         (2, 2, 2, 1, 0))
        self.assertEqual(score('one one two', 'one one two')['duplicates'], 0)
        self.assertEqual(score('go go stop', 'go stop')['missing'], 1)

    def test_order_independent_of_missing_words(self):
        row = score('A B C D', 'A C D')
        self.assertEqual((row['missing'], row['misplaced']), (1, 0))
        row = score('A B C D', 'A C B D')
        self.assertEqual((row['missing'], row['misplaced'], row['word_edits']), (0, 1, 2))
        self.assertEqual(score('A A B B', 'B A A B')['misplaced'], 1)
        self.assertEqual(score('A B C', 'C B A')['misplaced'], 2)

    def test_substitution(self):
        row = rates(score('Red fox', 'red box'))
        self.assertEqual((row['word_edits'], row['character_edits'], row['wer']), (1, 2, .5))
        self.assertEqual((row['missing'], row['unexpected'], row['duplicates']), (1, 1, 0))

    def test_unicode_and_punctuation(self):
        self.assertEqual(tokens('ÇAY  café!\nﬂower ０８'), ['çay', 'café', 'flower', '08'])
        self.assertNotEqual(tokens('İlk'), tokens('Ilk'))
        self.assertEqual(score('café\n  noir', 'cafe\u0301 noir')['exact_text'], 1)
        self.assertEqual(score('Café.', 'café')['exact_words'], 1)
        self.assertEqual(score('Café.', 'café')['exact_text'], 0)
        self.assertEqual(score('café', 'cafe')['missing'], 1)

    def test_long_word_scoring_separates_disappearance_from_punctuation_and_duplicates(self):
        target = '{"mode":"Read","page":12}'
        reference = f'Review\n{target}\nClose'

        def check(actual):
            row = score(reference, f'Review\n{actual}\nClose', long_word=target)
            self.assertEqual(row['missed_pages'], 0)
            return row['exact_long_words'], row['unmatched_long_words'], row['repeated_long_words']

        self.assertEqual(check(''), (0, 1, 0))
        self.assertEqual(check(target), (1, 0, 0))
        self.assertEqual(check(target + ' ' + target), (0, 0, 1))
        for text in (target.lower(), target[:-1], target + '.', target.replace(',', ', '), 'page'):
            self.assertEqual(check(text), (0, 0, 0))
        with self.assertRaises(ValueError):
            score(reference, '', long_word='not present')

    def test_empty_and_micro_average(self):
        missed = score('a b c', '')
        hallucination = score('', 'a')
        self.assertEqual((missed['missed_pages'], missed['missing']), (1, 3))
        self.assertIsNone(rates(hallucination)['wer'])
        self.assertEqual(rates(hallucination)['precision'], 0)
        both = rates(score('', ''))
        self.assertIsNone(both['order_retained'])
        self.assertEqual(both['exact_text'], 1)
        rows = [dict(group='example', counts=row) for row in (missed, hallucination, score('d', 'd'))]
        pooled = summarize(rows)
        self.assertEqual(pooled['overall']['recall'], .25)
        self.assertEqual(pooled['overall']['wer'], 1)
        self.assertEqual(pooled['by_group']['example'], pooled['overall'])

    def test_title_requires_contiguous_ordered_words(self):
        row = score('A short walk\nQuiet river', 'A short long walk\nquiet river', browser=True)
        self.assertEqual((row['titles'], row['intact_titles']), (2, 1))
        self.assertEqual(score('A B C', 'C B A', browser=True)['intact_titles'], 0)

    def test_title_occurrences_are_not_reused(self):
        titles = 'Read more\nRead more'
        row = score(titles, 'Read more', browser=True)
        self.assertEqual((row['titles'], row['intact_titles'], row['missing']), (2, 1, 2))
        row = score(titles, titles, browser=True)
        self.assertEqual((row['intact_titles'], row['duplicates'], row['word_edits']), (2, 0, 0))
        self.assertEqual(score('More\nRead more', 'Read more', browser=True)['intact_titles'], 1)
        self.assertEqual(score('A B\nC D', 'C D A B', browser=True)['intact_titles'], 2)

    def test_interleaved_cards(self):
        c = rates(score('A B C D E F', 'A D B E C F', panels=('A B C', 'D E F')))
        self.assertEqual((c['f1'], c['panel_recall'], c['word_sequence_accuracy']), (1, 0, 0))
        self.assertEqual(score('A B C D', 'C D A B', panels=('A B', 'C D'))['intact_panels'], 2)


class Protocol(unittest.TestCase):
    def setUp(self):
        self.case = Case('demo', 'local', Image.new('RGB', (4, 2), '#112233'), 'Private words')
        self.header = struct.pack('<4sI', b'ORS2', 1) + b'a' * 128 + bytes(128) + struct.pack('<4BIQ', 2, 2, 0, 0, 0, 123)
        self.text = 'Monitor 1\nPrivate words\n\n'.encode('utf-16-le')
        self.record = struct.pack('<7I', 0, 3, 1, 2, 1, 0, len(self.text) // 2)
        self.output = self.header + self.record + self.text + LAUNCHES

    def test_input(self):
        raw, identity = fixtures([self.case])
        self.assertEqual(raw, struct.pack('<4sIII', b'ORA1', 1, 4, 2) + bytes([51, 34, 17, 255]) * 8)
        alternative = Case('demo', 'local', self.case.image, 'different reference')
        self.assertNotEqual(identity, fixtures([alternative])[1])
        with self.assertRaises(ValueError):
            fixtures([self.case, self.case])

    def test_final_document_and_privacy(self):
        data = decode(self.output, [self.case], 'medium')
        self.assertEqual(data['overall']['matched'], 2)
        self.assertEqual(data['cases'][0]['uncertain'], 1)
        self.assertNotIn('Private words', json.dumps(data))
        self.assertEqual(len(data['plans']), 2)
        extra = self.header[:136] + b'b' * 128 + struct.pack('<4BIQ', 2, 2, 2, 2, 0, 123) + self.record + self.text + LAUNCHES
        self.assertEqual(len(decode(extra, [self.case], 'extra')['plans']), 4)
        with self.assertRaises(ValueError):
            decode(extra, [self.case], 'medium')
        report = dict(benchmark=BENCHMARK, schema=SCHEMA, corpus='local', corpus_sha256='c', case_count=1, complete=True,
                      started_utc='now', results={'medium': data},
                      environment=dict(os='Windows', gpu_driver=['test'], cuda_device=0,
                                       build='test', commit='test', dirty=False))
        self.assertNotIn('Private words', markdown(report))
        self.assertTrue(all(value == 0 for value in compare(report, report)['medium'].values()))
        for invalid in (dict(report, complete=False), dict(report, corpus_sha256='changed'), dict(report, schema=0)):
            with self.assertRaises(ValueError):
                compare(report, invalid)

    def test_dialog_target_is_reported_even_when_labels_survive(self):
        target = '{"item":"sample"}'
        case = Case('dialog_test', 'dialog', self.case.image, f'Private\n{target}\nwords', long_word=target)
        self.assertNotEqual(fixtures([case])[1],
                            fixtures([Case(case.name, case.group, case.image, case.reference)])[1])
        data = decode(self.output, [case], 'medium')
        self.assertEqual(data['overall']['unmatched_long_words'], 1)
        report = dict(corpus='generated', corpus_sha256='c', case_count=1, started_utc='now', results={'medium': data},
                      environment=dict(os='Windows', gpu_driver=['test'], cuda_device=0,
                                       build='test', commit='test', dirty=False))
        page = markdown(report)
        self.assertIn('no matching target words in dialog_test', page)
        self.assertNotIn(target, page)
        self.assertNotIn('Private words', page)

    def test_refresh_requires_its_own_counters_even_without_timings(self):
        counters = struct.pack('<4s4I', b'RFR1', 9, 22, 9, 4)
        raw = self.output[:-len(LAUNCHES)] + counters + LAUNCHES
        data = decode(raw, [self.case], 'medium', refresh=True)
        self.assertEqual(data['verified_refreshes'], 1)
        self.assertEqual(data['refresh_calls'][self.case.name], dict(fresh_detector=9, fresh_recognizer=22,
                                                                     refresh_detector=9, refresh_recognizer=4))
        with self.assertRaises(ValueError):
            decode(self.output, [self.case], 'medium', refresh=True)
        with self.assertRaises(ValueError):
            decode(raw, [self.case], 'medium')

    def test_refresh_engine_deltas_exclude_seed_and_reject_inconsistent_totals(self):
        header = self.header[:136] + b'b' * 128 + struct.pack('<4BIQ', 2, 2, 2, 2, 2, 123)
        timings = struct.pack('<4Q', 1000000, 2000000, 2000000, 3000000)
        activity = b'RUN1' + struct.pack('<8Q', 1, 38, 1, 30, 1, 8, 1, 22)
        counters = struct.pack('<4s12I', b'RFR2', 11, 13, 3, 7, 11, 8, 3, 5, 3, 2, 2, 5)
        data = decode(header + self.record + self.text + counters + timings + activity,
                      [self.case], 'extra', 'fp16', 2, refresh=True)
        engines = data['refresh_calls'][self.case.name]['engines']
        self.assertEqual(engines['tiny_detector'], dict(fresh=3, refresh=1))
        self.assertEqual(engines['small_recognizer'], dict(fresh=5, refresh=2.5))
        self.assertEqual(engines['medium_recognizer'], dict(fresh=8, refresh=1))
        for bad in (counters[:-1], counters[:-4] + struct.pack('<I', 19)):
            with self.assertRaises(ValueError):
                decode(header + self.record + self.text + bad + timings + activity,
                       [self.case], 'extra', 'fp16', 2, refresh=True)

    @patch('accuracy_common.sp.CREATE_NO_WINDOW', 0, create=True)
    def test_compact_preparation_is_pixel_free_and_separate_from_measurement(self):
        executable = Path('fixture.exe')
        evidence = {'worker_exit': {}}
        with patch('accuracy_common.sp.run') as worker:
            worker.side_effect = (subprocess.CompletedProcess([], 0, b''), subprocess.CompletedProcess([], 0, b'ok'))
            self.assertEqual(run_worker(executable, 'extra', b'pixels', [self.case], True, evidence,
                                        precision='fp16', compact_retries=True, repeats=3), b'ok')
            prepare, measure = worker.call_args_list
        self.assertEqual(prepare.kwargs['input'], b'')
        self.assertEqual(prepare.args[0][-2:], ['--compact-retries', '--prepare-only'])
        self.assertEqual(measure.kwargs['input'], b'pixels')
        self.assertEqual(measure.args[0], [executable, 'extra', 'fp16', '3', 'default', '--compact-retries'])
        self.assertEqual(evidence['preparation']['extra_fp16']['exit_code'], 0)
        for code, output in ((12, b''), (0, b'unexpected')):
            with patch('accuracy_common.sp.run', return_value=subprocess.CompletedProcess([], code, output)) as worker:
                with self.assertRaises(RuntimeError):
                    run_worker(executable, 'extra', b'pixels', [self.case], True, evidence, compact_retries=True)
                worker.assert_called_once()

    @patch('accuracy_common.sp.CREATE_NO_WINDOW', 0, create=True)
    @patch.dict('os.environ', {'OKUREAD_COMPACT_RETRIES': '1'})
    def test_compact_bench_fails_instead_of_silently_switching_to_standard(self):
        evidence = {'worker_exit': {}}
        with patch('accuracy_common.sp.run') as worker:
            worker.side_effect = (subprocess.CompletedProcess([], 0, b'control', b''),
                                  subprocess.CompletedProcess([], 17, b'', b''))
            self.assertEqual(run_worker(Path('fixture.exe'), 'extra', b'pixels', [self.case], False,
                                        evidence, precision='fp16'), b'control')
            self.assertNotIn('OKUREAD_COMPACT_RETRIES', worker.call_args.kwargs['env'])
            self.assertNotIn('--compact-retries', worker.call_args.args[0])
            with self.assertRaisesRegex(RuntimeError, 'Compact Medium plan unavailable'):
                run_worker(Path('fixture.exe'), 'extra', b'pixels', [self.case], False, evidence,
                           precision='fp16', compact_retries=True)
            self.assertEqual(worker.call_count, 2)
            self.assertEqual(evidence['worker_exit']['extra_fp16'], 17)

    def test_compact_retry_plan_has_its_own_identity_and_subset_counters(self):
        header = self.header[:136] + b'b' * 128 + struct.pack('<4BIQ', 2, 2, 2, 2, 0, 123)
        raw = header + self.record + self.text + b'RUN1' + struct.pack('<8Q', 1, 0, 2, 8, 0, 0, 1, 1)

        def receipt(sha=b'c', code=2, limit=176, batch=8, replay=5, rows=38, hits=7, rechecks=2, setup=40):
            return struct.pack('<4s64s5I8Q', b'SCR2', sha * 64, code, 320, 192, limit, batch, 1, replay,
                               rows, hits, rechecks, setup, 36 << 20, 64 << 20)

        def measure(trailer):
            return decode(raw + trailer, [self.case], 'extra', 'fp16', compact_retries=True)

        run = measure(receipt())
        self.assertEqual(len(run['plans']), 4)
        self.assertEqual(run['compact_retries']['plan_sha256'], 'c' * 64)
        self.assertEqual(run['compact_retries']['replay'], 5)
        self.assertEqual(run['compact_retries']['cache_hits'], 7)
        self.assertEqual(run['compact_retries']['rechecks'], 2)
        self.assertEqual(run['compact_retries']['observed_bytes'], 36 << 20)
        self.assertEqual(run['engine_launches']['medium_recognizer'], {'plain': 2, 'replay': 8})
        # Six launches of the N16 plan can cover 96 misses in addition to
        # the seven cache hits. A cached row can still need a wide recheck.
        full = measure(receipt(batch=16, rows=103, hits=7, rechecks=7))
        self.assertEqual(full['compact_retries']['batch'], 16)
        self.assertEqual(full['compact_retries']['rows'], 103)
        self.assertEqual(full['compact_retries']['rechecks'], 7)
        for bad in (b'', receipt()[:-1], receipt(sha=b'a'), receipt(sha=b'X'), receipt(code=1),
                    receipt(limit=200), receipt(batch=13), receipt(replay=9), receipt(rows=56), receipt(rows=10),
                    receipt(batch=16, rows=104, hits=7), receipt(batch=16, rows=12, hits=7),
                    receipt(rechecks=39), receipt(hits=39), receipt(setup=0), receipt(setup=124)):
            with self.assertRaises(ValueError):
                measure(bad)
        with self.assertRaises(ValueError):
            decode(raw + receipt(), [self.case], 'extra', 'fp16')
        with self.assertRaises(ValueError):
            decode(self.output, [self.case], 'medium', compact_retries=True)

    def test_recognition_profile_sums_each_read_and_validates_engine_counts(self):
        header = self.header[:136] + b'b' * 128 + struct.pack('<4BIQ', 2, 2, 2, 2, 3, 123)
        data = header + self.record + self.text
        timings = struct.pack('<2Q', 10000000, 12000000) * 3
        activity = b'RUN1' + struct.pack('<8Q', 1, 0, 1, 7, 1, 0, 1, 5)
        samples = [(7000000, 5000000, 0, 1000000, 2, 0, 1),
                   (7000000, 1000000, 0, 5000000, 1, 0, 2),
                   (3000000, 1000000, 1000000, 0, 1, 1, 0)]
        raw = b'REC1' + b''.join(struct.pack('<7Q', *s) for s in samples)
        def profile(trailer, prefix=data, **kwargs):
            return decode(prefix + trailer + timings + activity, [self.case], 'extra', 'fp16', 3,
                          profile_recognition=True, **kwargs)
        result = profile(raw)
        overall = result['recognition_profile']['overall']
        self.assertEqual(overall['calls'], dict(small=4, medium=1, medium_retry=3))
        self.assertEqual(overall['medium']['p50_ms'], 0)
        self.assertEqual(overall['gpu']['p50_ms'], 6)
        self.assertEqual(overall['gpu']['mean_ms'], 4.666667)
        self.assertNotIn('Private words', json.dumps(result))
        table = '\n'.join(recognition_table(dict(suite='density', results={'extra_fp16': result})))
        self.assertIn('6.000', table)
        self.assertIn(f'| {self.case.name} | 1.33333 | 0.333333 | 1 | 6.000 | 6.000 |', table)
        counters = struct.pack('<4s12I', b'RFR2', 1, 2, 0, 8, 1, 1, 0, 1, 0, 4, 0, 4)
        self.assertEqual(profile(raw, data + counters, refresh=True)['recognition_profile']['overall'], overall)
        compact = struct.pack('<4s64s5I8Q', b'SCR2', b'c' * 64, 2, 320, 192, 176, 16, 1, 2, 14, 6, 3, 40, 0, 0)
        combined = decode(data + counters + raw + timings + activity + compact, [self.case], 'extra', 'fp16', 3,
                          refresh=True, profile_recognition=True, compact_retries=True)
        self.assertEqual(combined['recognition_profile']['overall'], overall)
        self.assertEqual(combined['compact_retries']['batch'], 16)
        self.assertEqual(combined['compact_retries']['rows'], 14)
        self.assertEqual(combined['verified_refreshes'], 3)
        with self.assertRaises(ValueError):
            profile(raw, data + counters[:-4] + struct.pack('<I', 3), refresh=True)
        for bad in (b'', raw[:-1], raw[1:], b'REC0' + raw[4:],
                    raw[:-8] + struct.pack('<Q', 1), raw[:-16] + struct.pack('<2Q', 19, 0),
                    raw[:4] + struct.pack('<Q', 12000000) + raw[12:]):
            with self.assertRaises(ValueError):
                profile(bad)
        with self.assertRaises(ValueError):
            decode(data + raw + timings + activity, [self.case], 'extra', 'fp16', 3)

    def test_recognition_profile_allows_a_fully_reused_frame(self):
        header = self.header[:264] + struct.pack('<4BIQ', 2, 2, 0, 0, 1, 123)
        counters = struct.pack('<4s12I', b'RFR2', 1, 1, 0, 0, 1, 1, 0, 0, 0, 0, 0, 0)
        sample = b'REC1' + bytes(7 * 8) + struct.pack('<QQ', 250000, 400000)
        raw = header + self.record + self.text + counters + sample + LAUNCHES
        result = decode(raw, [self.case], 'medium', 'fp16', 1, refresh=True, profile_recognition=True)
        self.assertEqual(result['recognition_profile']['overall']['gpu']['p95_ms'], 0)
        self.assertRaises(ValueError, latency, [0])

    def test_refresh_summary_excludes_every_unchanged_sample(self):
        cases = [Case(n, 'refresh', self.case.image, '') for n in ('unchanged', 'scroll', 'shift')]
        header = b'ORS2' + struct.pack('<I', 3) + self.header[8:264] + struct.pack('<4BIQ', 2, 2, 0, 0, 2, 123)
        records = b''.join(struct.pack('<I', i) + self.record[4:] + self.text for i in range(3))
        counters = b'RFR1' + struct.pack('<4I', 10, 12, 1, 2) * len(cases)
        timings = b''.join(struct.pack('<QQ', v * 500000, v * 1000000) for v in (1, 2, 6, 8, 10, 40))
        result = decode(header + records + counters + timings + LAUNCHES, cases, 'medium', 'fp16', 2, refresh=True)
        measured = result['timing']
        self.assertEqual(measured['overall']['document']['p50_ms'], 7)
        self.assertEqual(measured['changed']['document']['samples'], 4)
        self.assertEqual(measured['changed']['document']['p50_ms'], 9)
        self.assertEqual(measured['changed']['analysis']['p95_ms'], 20)
        table = '\n'.join(timing_table(dict(results={'medium': result}, suite='refresh-motion', timing_runs=2)))
        self.assertIn('excludes the unchanged control', table)
        self.assertIn('| 9.000 | 40.000 |', table)
        self.assertIn('| unchanged | 1.500 | 2.000 |', table)
        prepared = '\n'.join(timing_table(dict(results={'medium': result}, suite='refresh-motion',
                                                timing_runs=2, preparation={'medium': {'wall_ms': 23}})))
        self.assertIn('separate process before timed setup', prepared)
        self.assertNotIn('Setup includes any requested plan preparation', prepared)

    def test_precision_validation_and_timing(self):
        for key, code in (('fp32', 3), ('tf32', 4), ('fp16', 2)):
            header = self.header[:264] + struct.pack('<4BIQ', code, code, 0, 0, 2, 2000000)
            trailer = struct.pack('<4Q', 1000000, 2000000, 5000000, 6000000)
            payload = header + self.record + self.text + trailer + LAUNCHES
            data = decode(payload, [self.case], 'medium', key, 2)
            self.assertEqual(data['setup_ms'], 2)
            self.assertEqual(set(data['engine_precision'].values()), {key})
            self.assertEqual(data['timing']['overall']['analysis']['p50_ms'], 3)
            self.assertEqual(data['timing']['overall']['document']['p95_ms'], 6)
            with self.assertRaises(ValueError):
                decode(payload, [self.case], 'medium', key, 1)
            with self.assertRaises(ValueError):
                decode(payload, [self.case], 'medium', 'fp16' if key != 'fp16' else 'tf32', 2)
            with self.assertRaises(ValueError):
                decode(payload[:-100] + bytes(32) + LAUNCHES, [self.case], 'medium', key, 2)
        self.assertEqual(latency(range(1_000_000, 21_000_000, 1_000_000))['p95_ms'], 19)
        for tags in ((2, 2, 2, 1), (2, 2, 0, 2), (2, 2, 3, 2)):
            bad = self.header[:8] + b'a' * 256 + struct.pack('<4BIQ', *tags, 0, 1)
            with self.assertRaises(ValueError):
                read_measurement(bad, [self.case], 'extra', 'fp16', 0)

    def test_replay_counters_cannot_mask_a_precision_mismatch(self):
        active = self.output[:-68] + b'RUN1' + struct.pack('<8Q', 1, 3, 1, 0, 0, 0, 0, 0)
        data = decode(active, [self.case], 'medium', 'fp16')
        self.assertEqual(data['engine_launches']['medium_detector'], dict(plain=1, replay=3))
        with self.assertRaises(ValueError):
            decode(active[:264] + bytes([3, 3]) + active[266:], [self.case], 'medium', 'fp32')
        with self.assertRaises(ValueError):
            decode(active[:-68], [self.case], 'medium')

    def test_schedule_and_reuse_checks(self):
        from types import SimpleNamespace
        args = SimpleNamespace(precision='compare', reverse=True)
        jobs = schedule(['known', 'medium', 'extra'], args)
        self.assertEqual(list(jobs), ['known', 'medium_fp16', 'medium_tf32', 'medium_fp32',
                                      'extra_fp16', 'extra_tf32', 'extra_fp32'])
        run = decode(self.output, [self.case], 'medium')
        verify_shared_plans({'medium_fp16': run}, 'extra_fp16', run)
        with self.assertRaises(ValueError):
            verify_shared_plans({'medium_fp16': run}, 'extra_fp16', dict(run, plans={}))

    def test_invalid_output(self):
        for data in (b'', self.output[:-1], self.output + b'x', b'X' + self.output[1:],
                     self.header + bytes(28) + self.text, self.header + self.record + b'X' + self.text[1:],
                     self.header + struct.pack('<7I', 1, 3, 1, 2, 1, 0, len(self.text) // 2) + self.text):
            with self.assertRaises((ValueError, struct.error)):
                decode(data, [self.case], 'medium')
        with self.assertRaises(ValueError):
            decode(self.output, [self.case], 'extra')

    def test_private_manifest(self):
        WORK.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(dir=WORK) as folder:
            path = Path(folder)
            (path / 'input').mkdir()
            manifest = path / 'input' / 'set.json'
            self.case.image.save(manifest.parent / 'private.png')
            self.case.image.save(path / 'outside.png')
            Image.new('RGBA', (4, 2), (1, 2, 3, 4)).save(manifest.parent / 'alpha.png')
            for name in ('private.png', '../outside.png', 'alpha.png'):
                manifest.write_text(json.dumps([dict(image=name, expected='private')]), encoding='utf-8')
                if name == 'private.png':
                    case, = supplied(manifest, path)
                    self.assertEqual(case.name, 'local_001')
                    self.assertEqual(case.image.size, self.case.image.size)
                else:
                    with self.assertRaises(ValueError):
                        list(supplied(manifest, path))

    def test_five_rounds_and_opposite_angles(self):
        cases = list(suite('stress'))
        self.assertEqual(len(cases), 75)
        self.assertEqual(len({c.name for c in cases}), 75)
        for i in range(5):
            part = cases[i*15:(i+1)*15]
            self.assertEqual(fixtures(part)[1], fixtures(list(suite(f'stress-{i+1}')))[1])
            for prefix in ('work_', 'plot_', 'play_'):
                self.assertEqual(sum(c.name.startswith(prefix) for c in part), 5)
        self.assertEqual(sum(bool(c.long_word) for c in cases), 5)
        self.assertTrue(any(not c.reference for c in cases))
        for c in cases:
            self.assertTrue(c.literal_labels)
            row = score(c.reference, c.reference, panels=c.panels, literal_labels=True, long_word=c.long_word)
            self.assertEqual(row['exact_labels'], row['labels'])
            self.assertEqual(row['panels'], row['intact_panels'])
        inverted = list(suite('inverted'))
        self.assertEqual(len(inverted), 27)
        controls = [c for c in suite('challenges') if c.name.endswith('_0') and c.group == 'angle_labels']
        self.assertEqual(len(controls), 3)
        for ctrl, turned in zip(controls, inverted[8::9], strict=True):
            self.assertEqual(ctrl.reference, turned.reference)
            self.assertEqual(ctrl.ink_mask.rotate(180), turned.ink_mask)

    def test_tilted_blocks_and_upright_controls(self):
        cases = list(suite('slanted-lines'))
        self.assertEqual(len(cases), 50)
        self.assertEqual(len({c.name for c in cases}), 50)
        self.assertEqual(fixtures(cases)[1], fixtures(list(suite('slanted-lines', renderer=True)))[1])
        self.assertEqual(sum(len(c.panels) for c in cases), 161)
        keyed = {c.name: c for c in cases}
        for case in cases:
            upright = case.name.endswith('_0')
            self.assertEqual(case.panels, () if upright else tuple(case.reference.splitlines()))
            self.assertEqual(score(case.reference, case.reference, panels=case.panels)['intact_panels'],
                             len(case.panels))
            self.assertGreaterEqual(case.ink_mask.getextrema()[1], 128)
            if case.group.startswith('slanted_note'):
                # The colours change, never the glyphs or their positions.
                plain = keyed[case.name.replace('rainbow', 'plain')]
                self.assertEqual(plain.ink_mask, case.ink_mask)
                self.assertEqual(plain.reference, case.reference)
        self.assertNotEqual(keyed['note_serif_plain_8'].image, keyed['note_serif_rainbow_8'].image)
        interleaved = 'garden Sow your bed, seeds in every'
        self.assertEqual(score('Sow your seeds in', interleaved, panels=('Sow your seeds in',))['intact_panels'], 0)

    def test_reported_screens(self):
        WORK.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(dir=WORK) as folder:
            path = Path(folder)
            with self.assertRaisesRegex(ValueError, 'private repository'):
                list(user_cases(path))
            picture = Image.new('RGBA', (40, 30), (9, 8, 7, 255))
            picture.putpixel((12, 10), (200, 100, 50, 255))
            picture.save(path / 'screen.png')
            entry = dict(name='card', image='screen.png', expected=['One line', 'Two'], phrases=['One line'])

            def load(**changes):
                (path / 'cases.json').write_text(json.dumps([dict(entry, **changes)]), encoding='utf-8')
                return list(user_cases(path))

            case, = load()
            self.assertEqual((case.name, case.group, case.reference, case.panels),
                             ('card', 'user_hard_cases', 'One line\nTwo', ('One line',)))
            self.assertEqual(case.image.tobytes(), picture.convert('RGB').tobytes())
            case, = load(crop=[12, 10, 22, 15])
            self.assertEqual((case.image.size, case.image.getpixel((0, 0))), ((10, 5), (200, 100, 50)))
            case, = load(crop=[12, 10, 22, 15], size=[30, 15])
            self.assertEqual(case.image.size, (30, 15))
            for changes in (dict(crop=[0, 0, 41, 30]), dict(crop=[5, 5, 5, 9]), dict(crop=[0, 0, 9]),
                            dict(size=[0, 9]), dict(size=[9.5, 9]), dict(size=[5000, 5000]), dict(image='../screen.png'),
                            dict(expected='One line'), dict(phrases=[1]), dict(note='unknown key')):
                with self.subTest(changes=changes), self.assertRaises(ValueError):
                    load(**changes)
        with self.assertRaises(ValueError):
            list(suite('user-hard', renderer=True))
        with tempfile.TemporaryDirectory(dir=WORK) as empty, contextlib.redirect_stderr(io.StringIO()) as shown:
            with self.assertRaises(SystemExit):
                require_user_cases(argparse.ArgumentParser(), 'user-hard', Path(empty))
            require_user_cases(argparse.ArgumentParser(), 'expanded', Path(empty))
        self.assertIn('private/user-hard-cases', shown.getvalue())

    @unittest.skipUnless((USER_CASES / 'cases.json').is_file(), 'Reported screens stay in the private repository')
    def test_reported_screen_corpus(self):
        cases = list(suite('user-hard'))
        fixtures(cases)
        entries = json.loads((USER_CASES / 'cases.json').read_text(encoding='utf-8'))
        # Every stored picture is measured, and every phrase is part of its page.
        self.assertEqual({e['image'] for e in entries}, {p.name for p in USER_CASES.glob('*.png')})
        for case in cases:
            self.assertEqual(case.group, 'user_hard_cases')
            self.assertEqual(score(case.reference, case.reference, panels=case.panels)['intact_panels'],
                             len(case.panels))

    def test_challenge_controls_and_label_order(self):
        cases = list(suite('challenges'))
        self.assertEqual(len(cases), 120)
        self.assertEqual(len({case.name for case in cases}), len(cases))
        self.assertEqual(fixtures(cases)[1], fixtures(list(suite('challenges', renderer=True)))[1])
        self.assertEqual(fixtures(cases[:83])[1], fixtures(list(suite('challenges-83')))[1])
        self.assertEqual(fixtures(cases[83:])[1], fixtures(list(suite('typography')))[1])
        self.assertEqual(sum(len(c.panels) for c in cases), 66)
        keyed = {c.name: c for c in cases}
        for a, b in (('stacked_chart_stack', 'stacked_chart_rotated'),
                     ('stacked_sign_stack', 'stacked_sign_flat'),
                     ('spacing_menu_control', 'spacing_menu_tracked'),
                     ('contrast_hud_control', 'contrast_hud_tight'),
                     ('holdout_stock_level', 'holdout_stock_upright'),
                     ('holdout_rain_level', 'holdout_rain_slanted')):
            self.assertEqual(keyed[a].reference, keyed[b].reference)
            self.assertNotEqual(keyed[a].image.tobytes(), keyed[b].image.tobytes())
        for case in cases[83:]:
            self.assertEqual(score(case.reference, case.reference, panels=case.panels)['intact_panels'],
                             len(case.panels))
        charts = list(suite('charts'))
        self.assertEqual(fixtures(cases[:10])[1], fixtures(charts)[1])
        self.assertEqual(sum(len(c.panels) for c in charts), 44)
        for control, rotated in ((0, 1), (3, 4), (6, 7)):
            self.assertEqual(charts[control].reference, charts[rotated].reference)
            self.assertFalse(charts[control].panels)
            self.assertTrue(charts[rotated].panels)
        for case in charts:
            self.assertEqual(score(case.reference, case.reference, panels=case.panels)['intact_panels'],
                             len(case.panels))
        label = charts[1].panels[0]
        reordered = ' '.join(reversed(label.split()))
        self.assertEqual(score(label, reordered, panels=(label,))['intact_panels'], 0)
        angles = [c for c in cases if c.group == 'angle_labels']
        self.assertEqual(len(angles), 51)
        self.assertEqual(len({c.reference for c in angles}), 3)

    def test_intentional_spaces(self):
        cases = list(suite('separators'))
        self.assertEqual(len(cases), 18)
        self.assertEqual(fixtures(cases)[1], fixtures(list(suite('separators', renderer=True)))[1])
        for c in cases:
            self.assertGreater(score(c.reference, c.reference.replace(' ', ''))['missing'], 0)

    def test_expanded_and_monitor_sets(self):
        expanded = list(suite('expanded'))
        self.assertEqual(len(expanded), 224)
        self.assertEqual(fixtures(expanded[:192])[1], fixtures(list(suite('expanded-192')))[1])
        self.assertEqual(fixtures(expanded[:220])[1], fixtures(list(suite('expanded-220')))[1])
        self.assertEqual(fixtures(expanded[192:220])[1], fixtures(list(suite('long-words')))[1])
        self.assertEqual(sum(not c.reference for c in expanded), 34)
        self.assertEqual(sum(len(tokens(c.reference)) for c in expanded), 2196)
        self.assertEqual(sum(c.group == 'curved_captions' for c in expanded), 22)
        self.assertEqual(sum(c.group == 'browser_titles' for c in expanded), 26)
        self.assertEqual(fixtures(expanded)[0][:8], struct.pack('<4sI', b'ORA1', len(expanded)))
        screens = list(suite('screens'))
        self.assertEqual(len(screens), 7)
        self.assertEqual(len({c.reference for c in screens}), 1)
        self.assertIn((3840, 2160), {c.image.size for c in screens})
        self.assertTrue(any(c.image.height > c.image.width for c in screens))
        self.assertTrue(any(c.image.width / c.image.height > 3 for c in screens))
        fixtures(screens)

    def test_dense_desktops_have_the_same_unclipped_labels(self):
        cases = list(suite('desktop'))
        self.assertEqual(len(cases), 6)
        self.assertEqual(len({case.reference for case in cases}), 1)
        self.assertEqual(len(tokens(cases[0].reference)), 552)
        self.assertEqual(cases[0].image.size, (2000, 563))
        self.assertIn((5120, 1440), {case.image.size for case in cases})
        for case in cases:
            draw = ImageDraw.Draw(case.image)
            boxes = []
            for row in case.rows:
                box = draw.textbbox((row.x, row.y), row.text, font=font(row.px, row.bold), anchor=row.anchor)
                x, y, r, b = box
                self.assertTrue(0 <= x < r <= case.image.width and 0 <= y < b <= case.image.height)
                self.assertFalse(any(x < right and left < r and y < bottom and top < b
                                     for left, top, right, bottom in boxes))
                boxes.append(box)
        fixtures(cases)

    def test_recognition_corpus_is_bounded_and_labels_are_independent(self):
        cases = list(suite('recognition'))
        self.assertEqual(len(cases), 16)
        self.assertEqual({c.group for c in cases}, {'calendar', 'phrases', 'file_list', 'resampled'})
        self.assertEqual(sum(len(tokens(c.reference)) for c in cases), 8510)
        fixtures(cases)  # Check unique names and the combined BGRA budget.
        for case in cases:
            if case.group == 'resampled':
                self.assertFalse(case.rows)
                self.assertEqual(len(case.reference.splitlines()), 246)
                continue
            self.assertEqual(case.reference, '\n'.join(row.text for row in case.rows))
            draw = ImageDraw.Draw(case.image)
            boxes = []
            for row in case.rows:
                box = draw.textbbox((row.x, row.y), row.text, font=font(row.px, row.bold), anchor=row.anchor)
                x, y, right, bottom = box
                self.assertFalse(any(x < r and left < right and y < b and top < bottom
                                     for left, top, r, b in boxes), case.name)
                boxes.append(box)
        with self.assertRaises(ValueError):
            list(suite('recognition', renderer=True))

    def test_density_adds_one_isolated_label_and_keeps_renderer_pixels_identical(self):
        cases = list(suite('density'))
        self.assertEqual(len(cases), 13)
        self.assertEqual(sum(len(c.rows) for c in cases), 2011)
        self.assertEqual(fixtures(cases)[1], fixtures(list(suite('density', renderer=True)))[1])
        changes = label_changes(cases, [c.reference for c in cases])
        self.assertEqual(len(changes), 9)
        self.assertTrue(all(c['new_matched'] == 1 and not (c['lost'] or c['extra'] or c['misplaced'])
                            for c in changes))
        for before, after in zip(cases, cases[1:]):
            if before.group != after.group:
                continue
            self.assertEqual(before.rows, after.rows[:-1])
            self.assertEqual(len(set(tokens(after.reference))), len(after.rows))
            expected = before.image.copy()
            after.rows[-1].draw(expected)
            self.assertIsNone(ImageChops.difference(expected, after.image).getbbox())
            self.assertIsNotNone(ImageChops.difference(before.image, after.image).getbbox())

    def test_long_words_keep_literal_punctuation_and_shared_pixels(self):
        cases = list(suite('long-words'))
        self.assertEqual(len(cases), 28)
        self.assertEqual(sum(bool(c.long_word) for c in cases), 24)
        self.assertEqual({c.group for c in cases}, {'json', 'url', 'mixed', 'prose', 'path', 'identifier',
                                                   'repeated_json', 'dialog'})
        self.assertEqual(fixtures(cases)[1], fixtures(list(suite('long-words', renderer=True)))[1])
        for case in cases:
            self.assertEqual([r.text for r in case.rows], case.reference.splitlines())
            if case.group == 'prose':
                self.assertFalse(case.long_word)
                continue
            target = case.long_word
            row, = [r for r in case.rows if target in r.text.split()]
            self.assertGreater(font(row.px).getlength(target), 20 * row.px)
            if case.group in ('json', 'mixed', 'dialog', 'repeated_json'):
                self.assertTrue(json.loads(target))
            if case.group == 'dialog':
                self.assertEqual(case.rows[1].text, target)
                self.assertEqual(len(case.rows), 3)
            # Neighbours must not contribute a match if OCR drops the entire target.
            without = case.reference.replace(target, '')
            self.assertEqual(score(case.reference, without, long_word=target)['unmatched_long_words'], 1)

    def test_tables_keep_cell_order_and_ground_truth_for_both_benchmarks(self):
        cases = list(suite('tables'))
        self.assertEqual(len(cases), 12)
        self.assertEqual(sum(len(c.rows) for c in cases), 2776)
        self.assertEqual(len({c.image.size for c in cases}), 6)
        self.assertEqual(fixtures(cases)[1], fixtures(list(suite('tables', renderer=True)))[1])
        for case in cases:
            self.assertEqual([r.text for r in case.rows], case.reference.splitlines())
            self.assertTrue(all(len(r.text) == 2 and r.text.isdecimal() for r in case.rows))
            self.assertEqual(sorted(case.rows, key=lambda r: (r.y, r.x)), list(case.rows))

    def test_numeric_corpus_covers_small_labels_and_punctuation(self):
        cases = list(suite('numeric'))
        self.assertEqual(len(cases), 12)
        self.assertEqual(sum(len(c.reference.splitlines()) for c in cases), 3408)
        self.assertEqual(sum(len(tokens(c.reference)) for c in cases), 4375)
        self.assertEqual(len({c.image.size for c in cases}), 6)
        fixtures(cases)
        for case in cases:
            self.assertFalse(case.rows)
            self.assertRegex(case.reference, r'\d\d:\d\d')
            self.assertRegex(case.reference, r'\d+\.\d\d')
            self.assertIn('%', case.reference)
        with self.assertRaises(ValueError):
            list(suite('numeric', renderer=True))

    def test_colour_pairs_share_text_and_include_blank_stripes(self):
        cases = list(suite('colour'))
        self.assertEqual(len(cases), 20)
        self.assertEqual(len({case.name for case in cases}), len(cases))
        self.assertEqual(sum(len(tokens(case.reference)) for case in cases), 3240)
        for group in range(0, len(cases), 4):
            for variant in range(3):
                case = cases[group + variant]
                self.assertEqual(len(case.reference.splitlines()), 216)
                self.assertEqual(case.reference, cases[variant].reference)
            control = cases[group + 3]
            self.assertFalse(control.reference)
            self.assertEqual(control.group, 'empty_panels')
            self.assertEqual(control.image.getpixel((20, 20)), cases[group].image.getpixel((20, 20)))
        fixtures(cases)
        with self.assertRaises(ValueError):
            list(suite('colour', renderer=True))

    def test_single_glyphs_pair_legible_characters_with_unlabelled_controls(self):
        cases = list(suite('single-glyphs'))
        self.assertEqual(len(cases), 14)
        self.assertEqual(len({c.name for c in cases}), len(cases))
        self.assertEqual(sum(len(tokens(c.reference)) for c in cases), 2240)
        for variant in (0, 1):
            labelled = cases[variant:10:2]
            self.assertEqual(len({c.reference for c in labelled}), 1)
            self.assertEqual(len(labelled[0].reference.splitlines()), 224)
            self.assertTrue(all(len(t) == 1 for t in tokens(labelled[0].reference)))
            self.assertTrue(all(not c.reference for c in cases[10 + variant::2]))
        fixtures(cases)
        with self.assertRaises(ValueError):
            list(suite('single-glyphs', renderer=True))

    def test_list_order_changes_without_moving_the_words(self):
        cases = list(suite('list-order'))
        self.assertEqual(len(cases), 12)
        self.assertEqual(len({case.name for case in cases}), len(cases))
        for i in range(0, len(cases), 3):
            lists, striped, plain = cases[i:i + 3]
            self.assertEqual(striped.reference, plain.reference)
            self.assertNotEqual(lists.reference, striped.reference)
            positions = lambda case: sorted((r.x, r.y, r.text) for r in case.rows)
            self.assertEqual(positions(lists), positions(striped))
            self.assertEqual(positions(lists), positions(plain))
            wrong = score(lists.reference, plain.reference)
            self.assertEqual(wrong['missing'] + wrong['unexpected'], 0)
            self.assertGreater(wrong['misplaced'], 0)
        fixtures(cases)
        with self.assertRaises(ValueError):
            list(suite('list-order', renderer=True))

    def test_mixed_scale_cards_are_distinct_and_scored_independently(self):
        cases = list(suite('mixed-scale'))
        self.assertEqual(len(cases), 8)
        self.assertEqual(sum(len(c.panels) for c in cases), 60)
        self.assertTrue(any(c.image.width < c.image.height for c in cases))
        for case in cases:
            self.assertEqual(tuple(r.text for r in case.rows if r.px <= 12), case.panels)
            self.assertEqual(len(set(case.panels)), len(case.panels))
            self.assertEqual(score(case.reference, case.reference, panels=case.panels)['intact_panels'],
                             len(case.panels))
            missing = case.reference.replace(case.panels[0], '', 1)
            self.assertEqual(score(case.reference, missing, panels=case.panels)['intact_panels'],
                             len(case.panels) - 1)
        fixtures(cases)
        with self.assertRaises(ValueError):
            list(suite('mixed-scale', renderer=True))

    def test_small_scaled_desktops(self):
        cases = list(suite('small-desktop'))
        self.assertEqual(len(cases), 8)
        self.assertEqual(len({case.image.size for case in cases}), len(cases))
        self.assertEqual(cases[0].image.size, (2000, 563))
        self.assertEqual(sum(len(tokens(case.reference)) for case in cases), 5618)
        self.assertTrue(all(len(case.reference.splitlines()) == 246 and not case.rows for case in cases))
        fixtures(cases)
        self.assertTrue(all(c.ink_mask is None and not c.ink_regions for c in cases))

    def test_scale_refresh_resizes_just_one_date(self):
        from dataclasses import replace
        original, *edits = cases = list(suite('refresh-scale'))
        self.assertEqual([c.name for c in cases], ['unchanged', 'date_8px', 'date_10px', 'date_12px'])
        for target, px in zip(edits, (8, 10, 12), strict=True):
            self.assertEqual(target.image.size, (3840, 2160))
            self.assertNotEqual(original.image, target.image)
            self.assertEqual(original.reference, target.reference)
            changes = [(a, b) for a, b in zip(original.rows, target.rows, strict=True) if a != b]
            self.assertEqual(len(changes), 1)
            before, after = changes[0]
            self.assertEqual(before.text, '24 May 2026')
            self.assertEqual(after, replace(before, px=px))
        fixtures(cases)
        with self.assertRaises(ValueError):
            list(suite('refresh-scale', renderer=True))

    def test_high_resolution_edits_fit_one_bounded_batch(self):
        for name, size in (('refresh-4k', (3840, 2160)), ('refresh-ultrawide', (5120, 1440))):
            with self.subTest(suite=name):
                cases = list(suite(name))
                self.assertEqual([c.name for c in cases], ['unchanged', 'sidebar', 'sentence', 'file_size'])
                self.assertEqual({c.image.size for c in cases}, {size})
                for edit in cases[1:]:
                    self.assertNotEqual(edit.image, cases[0].image)
                    self.assertEqual(edit.reference, '\n'.join(r.text for r in edit.rows))
                    self.assertEqual(sum(a.text != b.text for a, b in zip(cases[0].rows, edit.rows, strict=True)), 1)
                fixtures(cases)
                with self.assertRaises(ValueError):
                    list(suite(name, renderer=True))

    def test_motion_refreshes_keep_only_fully_visible_labels(self):
        original, files, line, page, shift, other = cases = list(suite('refresh-motion'))
        self.assertEqual([c.name for c in cases], ['unchanged', 'scroll_file_list', 'scroll_centre_line',
                                                  'scroll_centre_page', 'shift_all', 'different_screen'])
        self.assertEqual({c.image.size for c in cases}, {original.image.size})
        self.assertEqual([len(original.rows) - len(c.rows) for c in (files, line, page, shift)], [4, 2, 18, 0])
        self.assertEqual(original.reference, shift.reference)
        self.assertEqual(other.reference, next(suite('small-desktop')).reference)
        w, h = original.image.size
        for changed, left, right in ((files, 7 * w // 10, w), (line, 3 * w // 8, 7 * w // 10),
                                     (page, 3 * w // 8, 7 * w // 10), (shift, 0, w)):
            self.assertEqual(changed.reference, '\n'.join(r.text for r in changed.rows))
            def last_y(case):
                return max(r.y for r in case.rows if left <= r.x < right)
            dy = last_y(original) - last_y(changed)
            self.assertGreater(dy, 0)
            self.assertEqual(changed.image.crop((left, 0, right, h - dy)), original.image.crop((left, dy, right, h)))
            draw = ImageDraw.Draw(original.image)
            for row in original.rows:
                if left <= row.x < right:
                    _, y, _, bottom = draw.textbbox((row.x, row.y), row.text, font=font(row.px, row.bold),
                                                    anchor=row.anchor)
                    self.assertTrue(bottom <= dy or y >= dy)
        fixtures(cases)
        with self.assertRaises(ValueError):
            list(suite('refresh-motion', renderer=True))

    def test_refresh_targets_and_reference_agree(self):
        original, indicator, *edits = cases = list(suite('refresh'))
        self.assertEqual(original.name, 'unchanged')
        self.assertEqual(original.reference, indicator.reference)
        self.assertEqual(len(cases), 8)
        for case in cases[1:]:
            self.assertEqual(case.image.size, original.image.size)
            self.assertNotEqual(case.image, original.image)
        for case in edits:
            self.assertNotEqual(case.reference, original.reference)
            self.assertEqual(case.reference, '\n'.join(row.text for row in case.rows))
        self.assertEqual(fixtures(cases)[1], fixtures(list(suite('refresh')))[1])
        with self.assertRaises(ValueError):
            list(suite('refresh', renderer=True))

    def test_reproducible_generated_set(self):
        cases = list(generated())
        self.assertEqual({case.group for case in cases},
                         {'browser_titles', 'curved_captions', 'missing_words', 'duplicates', 'reading_order', 'controls'})
        self.assertGreaterEqual(len(cases), 41)
        arcs = [case for case in cases if case.group == 'curved_captions']
        for a, b in zip(arcs[::2], arcs[1::2], strict=True):
            self.assertEqual(a.reference, b.reference)
            self.assertEqual((a.image.width, b.image.width), (448, 736))
            self.assertEqual(a.image.tobytes(), b.image.crop((144, 0, 592, 280)).tobytes())
        self.assertEqual(fixtures(cases)[1], fixtures(list(generated()))[1])


if __name__ == '__main__':
    unittest.main()
