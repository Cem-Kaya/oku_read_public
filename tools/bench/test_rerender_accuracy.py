"""Standalone checks of offscreen references, scoring and native calibration."""
from dataclasses import replace
import json
from pathlib import Path
import struct
import tempfile
import unittest

from PIL import Image

from accuracy_cases import scenes, suite
from accuracy_common import WORK, run_worker
from ocr_fixtures import Case, Row
from rerender_accuracy import BENCHMARK, SCHEMA, check_baseline, describe_changes, markdown
from rerender_fixtures import Reference, fixtures, reference, supplied
from rerender_metrics import FIELDS, compare, decode

CPU_EXE = WORK / 'build' / 'msvc-rerender-cpu' / 'oku_read_rerender_accuracy.exe'


def text_sample(row):
    image = Image.new('RGB', (400, 84), row.paper)
    row.draw(image)
    return reference(Case('test', 'example', image, row.text, (row,)))


def small_sample():
    case = Case('control', 'example', Image.new('RGB', (4, 2), '#ffffff'), 'Private label')
    mask = Image.new('L', case.image.size)
    mask.paste(255, (0, 0, 1, 2))
    mask.paste(255, (3, 0, 4, 2))
    return Reference(case, mask, ((0, 0, 1, 2), (3, 0, 1, 2)), ((1, 0, 2),), b'')


def perfect(**changes):
    row = dict.fromkeys(FIELDS, 0)
    row.update(planned=2, regions=2, seen=2, gaps=1, source=4, drawn=4, intersection=4, union=4,
               source_strokes=4, drawn_strokes=4, source_near=4, drawn_near=4)
    row.update(changes)
    return row


def packet(*rows, plans=b''):
    footer = b'RUN1' + bytes(64) if plans else b''
    body = b''.join(json.dumps(r).encode() + b'\n' for r in rows)
    return struct.pack('<4sI', b'ORF3', len(rows)) + plans + body + footer


class Inputs(unittest.TestCase):
    def test_generated_references(self):
        samples = [reference(case) for case in scenes()]
        self.assertEqual(len(samples), 48)
        self.assertEqual(sum(bool(sample.layout) for sample in samples), 38)
        self.assertEqual(sum(len(s.gaps) for s in samples), 383)
        self.assertEqual({s.name for s in samples if not s.mask.getbbox()}, {'empty_control', 'icons_without_text'})
        arcs = [s for s in samples if not s.layout]
        for a, b in zip(arcs[::2], arcs[1::2], strict=True):
            self.assertEqual(a.mask.tobytes(), b.mask.crop((144, 0, 592, 280)).tobytes())
            self.assertEqual((len(a.regions), len(a.gaps)), (1, 0))
        self.assertEqual(fixtures(samples, False)[0][:8], struct.pack('<4sI', b'ORI1', 48))
        with self.assertRaises(ValueError):
            fixtures(arcs, True)

    def test_no_artwork_in_mask(self):
        title = reference(next(scenes()))
        self.assertTrue(title.case.image.crop((0, 0, 832, 161)).getbbox())
        self.assertIsNone(title.mask.crop((0, 0, 832, 161)).getbbox())
        self.assertIsNotNone(title.mask.getbbox())

    def test_expanded_masks(self):
        samples = [reference(case) for case in suite('expanded', renderer=True)]
        self.assertEqual(sum(bool(s.layout) for s in samples), 164)
        self.assertEqual(sum(len(s.gaps) for s in samples), 1352)
        self.assertEqual(fixtures(samples, False)[0][:8], struct.pack('<4sI', b'ORI1', 224))
        for sample in samples:
            if sample.case.group == 'dialog':
                self.assertEqual(len(sample.regions), 6)  # Two heading words, one payload, three footer words.
                self.assertTrue(sample.layout)

    def test_stress_masks(self):
        for name, count in [('stress', 75), ('inverted', 27)]:
            samples = [reference(case) for case in suite(name, renderer=True)]
            self.assertEqual(fixtures(samples, False)[0][:8], struct.pack('<4sI', b'ORI1', count))
            for s in samples:
                if s.case.reference:
                    self.assertFalse(s.layout)
                self.assertEqual(bool(s.regions), bool(s.case.reference))

    def test_challenge_masks(self):
        samples = [reference(case) for case in suite('challenges', renderer=True)]
        self.assertEqual(fixtures(samples, False)[0][:8], struct.pack('<4sI', b'ORI1', 120))
        self.assertEqual(fixtures(samples[:83], False)[0][:8], struct.pack('<4sI', b'ORI1', 83))
        self.assertTrue(all(not s.layout and s.regions for s in samples[83:]))
        labelled = [s for s in samples if s.layout]
        self.assertEqual(len(labelled), 3)
        self.assertTrue(fixtures(labelled, True)[0])
        for sample in samples[:10]:
            self.assertGreaterEqual(len(sample.regions), len(sample.case.panels))
            self.assertFalse(sample.layout)

    def test_small_desktop_masks_match_source_and_exclude_artwork(self):
        samples = [reference(case) for case in suite('small-desktop', renderer=True)]
        self.assertEqual(len(samples), 8)
        for sample, original in zip(samples, suite('small-desktop'), strict=True):
            self.assertEqual(sample.case.image, original.image)
            self.assertEqual(sample.case.reference, original.reference)
            self.assertFalse(sample.layout or sample.gaps)
            self.assertEqual(len(sample.regions), 230)
            # The second icon has an unlabelled ring. The first contains letters.
            w, h = original.image.size
            a, b, y = w // 56, w * 3 // 56, h // 12
            self.assertIsNone(sample.mask.crop((b - 12, y - 12, b + 12, y + 12)).getbbox())
            self.assertIsNotNone(sample.mask.crop((a - 12, y - 12, a + 12, y + 12)).getbbox())
        fixtures(samples, False)
        with self.assertRaises(ValueError):
            fixtures(samples, True)

    def test_authoritative_inputs(self):
        sample = small_sample()
        data, sha = fixtures([sample], False)
        self.assertEqual(data[16:48], b'\xff' * 32)
        self.assertEqual(data[48:56], sample.mask.tobytes())
        self.assertEqual(sha, fixtures([sample], False)[1])
        self.assertNotEqual(sha, fixtures([replace(sample, gaps=())], False)[1])
        different = replace(sample, layout=b'abcd')
        # The OCR mode must never receive the known words or boxes.
        self.assertEqual(data, fixtures([different], False)[0])
        self.assertNotEqual(sha, fixtures([different], True)[1])
        mask = sample.mask.copy()
        mask.putpixel((0, 0), 128)
        self.assertNotEqual(sha, fixtures([replace(sample, mask=mask)], False)[1])

    def test_invalid_labels(self):
        sample = small_sample()
        for changes in (dict(regions=()), dict(regions=sample.regions * 2), dict(regions=((0, 0, 5, 2),)),
                        dict(regions=((1, 0, 1, 2),)), dict(gaps=((0, 0, 2),)), dict(gaps=((1, 0, 3),)),
                        dict(gaps=sample.gaps * 2), dict(mask=Image.new('RGB', (4, 2))),
                        dict(mask=Image.new('L', (4, 2), 255)), dict(mask=Image.new('L', (3, 2)))):
            with self.subTest(changes=changes), self.assertRaises(ValueError):
                fixtures([replace(sample, **changes)], False)

    def test_local_masks_and_paths(self):
        WORK.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(dir=WORK) as folder:
            directory = Path(folder) / 'cases'
            directory.mkdir()
            path = directory / 'set.json'
            sample = small_sample()
            sample.case.image.save(directory / 'private.png')
            sample.mask.save(directory / 'ink.png')
            sample.mask.save(directory.parent / 'outside.png')
            Image.new('L', (1, 2)).save(directory / 'wrong.png')
            for mask in ('ink.png', '../outside.png', 'private.png', 'wrong.png'):
                path.write_text(json.dumps([dict(image='private.png', mask=mask)]), encoding='utf-8')
                if mask == 'ink.png':
                    local, = supplied(path, Path(folder))
                    self.assertEqual(local.name, 'local_001')
                    self.assertEqual(local.regions, ([0, 0, 4, 2],))
                    self.assertFalse(local.layout)
                    self.assertNotIn(b'private', fixtures([local], False)[0])
                else:
                    with self.assertRaises(ValueError):
                        list(supplied(path, Path(folder)))


class Metrics(unittest.TestCase):
    def setUp(self):
        self.sample = small_sample()

    def test_perfect_overlap_and_empty_denominators(self):
        c = decode(packet(perfect()), [self.sample], 'known')['overall']
        self.assertEqual((c['ink_iou'], c['stroke_recall_1px'], c['stroke_precision_1px']), (1, 1, 1))
        self.assertEqual((c['uncovered_off'], c['spill_rate'], c['open_gaps']), (0, 0, 1))
        self.assertIsNone(c['colour_mae'])
        self.assertIsNone(c['visible_seam_rate'])
        blank = replace(self.sample, regions=(), gaps=(), mask=Image.new('L', (4, 2)))
        c = decode(packet(dict.fromkeys(FIELDS, 0)), [blank], 'known')['overall']
        self.assertIsNone(c['ink_iou'])
        self.assertIsNone(c['stroke_precision_1px'])
        self.assertEqual(c['false_drawings'], 0)

    def test_cover_and_pooled_ink(self):
        miss = perfect(index=1, drawn=2, intersection=1, union=5, spill=1, seen=1, drawn_strokes=2,
                       drawn_near=1, source_near=2, closed_gaps=1, uncovered_on=1, gap_error=2)
        result = decode(packet(perfect(), miss), [self.sample, self.sample], 'known')
        c = result['overall']
        self.assertEqual(c['ink_iou'], round(5 / 9, 8))
        self.assertEqual(c['ink_f1'], round(10 / 14, 8))
        self.assertEqual((c['ink_precision'], c['ink_recall']), (round(5 / 6, 8), 5 / 8))
        self.assertEqual((c['uncovered_off'], c['uncovered_on_rate'], c['spill_rate']), (3/8, 1/8, 1/8))
        self.assertEqual((c['stroke_recall_1px'], c['stroke_precision_1px']), (.75, round(5 / 6, 8)))
        self.assertEqual((c['open_gaps'], c['closed_gaps'], c['gap_mae_px']), (1, 1, 1))
        self.assertEqual(result['by_group']['example'], c)

    def test_protocol_and_model_identity(self):
        good = packet(perfect())
        for data in (b'', good[:-4], good + b'bad', b'X' + good[1:], packet(perfect(index=2)),
                     packet(perfect(extra=1)), packet(perfect(source=3)), packet(perfect(drawn_near=5)),
                     packet(perfect(intersection=float('nan'))), packet(perfect(covered_words=3)),
                     packet(perfect(uncovered_on=1)), packet(perfect(missing_gaps=1, closed_gaps=1))):
            with self.assertRaises((ValueError, struct.error)):
                decode(data, [self.sample], 'known')
        medium = packet(perfect(), plans=b'a' * 128 + bytes(128) + struct.pack('<4BIQ', 2, 2, 0, 0, 0, 1))
        self.assertEqual(len(decode(medium, [self.sample], 'medium')['plans']), 2)
        extra = packet(perfect(), plans=b'a' * 256 + struct.pack('<4BIQ', 4, 4, 4, 4, 0, 1))
        self.assertEqual(len(decode(extra, [self.sample], 'extra', 'tf32')['plans']), 4)
        with self.assertRaises(ValueError):
            decode(extra, [self.sample], 'extra', 'fp32')
        with self.assertRaises(ValueError):
            decode(medium, [self.sample], 'extra')

    def test_reports_and_matching_baselines(self):
        run = decode(packet(perfect()), [self.sample], 'known')
        run['corpus_sha256'] = 'example'
        report = dict(benchmark=BENCHMARK, schema=SCHEMA, complete=True, corpus='generated', started_utc='now',
                      environment=dict(os='test', cpu='test', gpu_driver=[], build='test', commit='test', dirty=False),
                      results={'known': run})
        self.assertNotIn('Private label', markdown(report))
        self.assertNotIn('Private label', json.dumps(report))
        inputs = {'known': ([self.sample], b'', 'example')}
        check_baseline(report, inputs, ['known'])
        self.assertEqual(compare(run, run)['overall']['ink_iou'], 0)
        for invalid in (dict(report, benchmark='ocr'), dict(report, schema=0), dict(report, complete=False),
                        dict(report, results={}), dict(report, results={'known': dict(run, corpus_sha256='new')})):
            with self.assertRaises(ValueError):
                check_baseline(invalid, inputs, ['known'])

    def test_unlabelled_spacing_is_unscored(self):
        sample = replace(self.sample, gaps=())
        run = decode(packet(perfect(gaps=0)), [sample], 'known')
        report = dict(corpus='generated', started_utc='now',
                      environment=dict(os='test', cpu='test', gpu_driver=[], build='test', commit='test', dirty=False),
                      results={'known': run})
        output = markdown(report)
        self.assertIn('Word spacing was unscored', output)
        self.assertNotIn('0/0', output)
        self.assertNotIn('of 0 negative controls', output)

    def test_opposing_changes_do_not_hide_an_image_regression(self):
        second = replace(self.sample, case=replace(self.sample.case, name='second'))
        bad = perfect(drawn=4, intersection=2, union=6, spill=2, uncovered_on=2)
        before = decode(packet(perfect(), dict(bad, index=1)), [self.sample, second], 'known')
        after = decode(packet(bad, perfect(index=1)), [self.sample, second], 'known')
        before['corpus_sha256'] = after['corpus_sha256'] = 'same'
        change = compare(after, before)
        self.assertEqual(change['overall']['ink_iou'], 0)
        self.assertLess(change['cases']['control']['ink_iou'], 0)
        self.assertGreater(change['cases']['second']['ink_iou'], 0)
        self.assertIn('control', '\n'.join(describe_changes(change)))
        before['cases'].reverse()
        with self.assertRaises(ValueError):
            compare(after, before)


@unittest.skipUnless(CPU_EXE.is_file(), 'Run rerender_accuracy.py --mode known to build the CPU worker first')
class NativeCalibration(unittest.TestCase):
    """Vary only the renderer input. The original image and scoring mask stay fixed."""
    row = Row(30, 15, 34, 'Choice', '#151515', '#ffffff')

    def measure(self, original, layout):
        sample = replace(original, layout=layout)
        payload, _ = fixtures([sample], True)
        raw = run_worker(CPU_EXE, 'known', payload, [sample], False, {'worker_exit': {}})
        return decode(raw, [sample], 'known')['overall']

    def test_displacement_and_colours(self):
        original = text_sample(self.row)
        original = replace(original, regions=((0, 0, *original.mask.size),))
        normal = self.measure(original, original.layout)
        shift = self.measure(original, text_sample(replace(self.row, x=self.row.x + 6)).layout)
        self.assertGreater(shift['centre_mae_px'], normal['centre_mae_px'] + 3)
        self.assertLess(shift['ink_iou'], normal['ink_iou'])
        self.assertLess(shift['stroke_recall_1px'], normal['stroke_recall_1px'])
        self.assertLess(shift['stroke_precision_1px'], normal['stroke_precision_1px'])
        self.assertLess(normal['uncovered_on_rate'], normal['uncovered_off'])
        red = self.measure(original, text_sample(replace(self.row, ink='#cc0000')).layout)
        self.assertGreater(red['colour_mae'], normal['colour_mae'] + 30)
        self.assertEqual(red['ink_iou'], normal['ink_iou'])

    def test_native_paint_timing(self):
        original = text_sample(self.row)
        payload, _ = fixtures([original], True)
        raw = run_worker(CPU_EXE, 'known', payload, [original], False, {'worker_exit': {}}, repeats=2)
        measured = decode(raw, [original], 'known', repeats=2)
        self.assertEqual(measured['overall'], self.measure(original, original.layout))
        self.assertEqual(measured['paint_timing']['cover_on']['samples'], 2)
        self.assertGreater(measured['paint_timing']['cover_off']['p50_ms'], 0)
        with self.assertRaises(ValueError):
            decode(raw, [original], 'known', repeats=1)

    def test_closed_and_missing_gaps(self):
        original = text_sample(replace(self.row, text='Clear space'))
        self.assertEqual(self.measure(original, original.layout)['open_gaps'], 1)
        bridge = self.measure(original, text_sample(replace(self.row, text='HHHHHHHHHH')).layout)
        self.assertEqual((bridge['closed_gaps'], bridge['missing_gaps']), (1, 0))
        missing = self.measure(original, bytes(4))
        self.assertEqual((missing['closed_gaps'], missing['missing_gaps'], missing['no_overlap']), (0, 1, 2))
        self.assertEqual((missing['ink_iou'], missing['uncovered_off'], missing['uncovered_on_rate']), (0, 1, 1))
        self.assertIsNone(missing['centre_mae_px'])
        self.assertIsNone(missing['gap_mae_px'])

    def test_all_spill_counts_even_outside_regions(self):
        original = text_sample(self.row)
        outside = self.measure(original, text_sample(replace(self.row, x=200)).layout)
        self.assertEqual((outside['intersection'], outside['ink_iou'], outside['no_overlap']), (0, 0, 1))
        self.assertEqual(outside['spill'], outside['drawn'])
        blank = replace(original, mask=Image.new('L', original.mask.size), regions=())
        false_draw = self.measure(blank, original.layout)
        self.assertEqual((false_draw['false_drawings'], false_draw['stroke_precision_1px']), (1, 0))
        self.assertIsNone(false_draw['stroke_recall_1px'])


if __name__ == '__main__':
    unittest.main()
