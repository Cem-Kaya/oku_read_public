"""Check and pool the numeric results of the native re-render scorer."""
from collections import Counter
import json
import math
import struct

from accuracy_common import latency, read_measurement

INTEGERS = set('index planned covered_words seams visible_seams source_strokes drawn_strokes source_near '
               'drawn_near regions seen colour_samples gaps '
               'missing_gaps closed_gaps gap_error'.split())
FIELDS = INTEGERS | set('source drawn intersection union spill uncovered_on repainted_paper '
                        'centre_error width_error height_error colour_error'.split())
COMPARISONS = (
    ('ink_f1', 'points', 'Ink F1'), ('ink_iou', 'points', 'Ink overlap'), ('stroke_recall_1px', 'points', 'Recall at one pixel'),
    ('stroke_precision_1px', 'points', 'Precision at one pixel'),
    ('uncovered_off', 'points', 'Uncovered with cover off'),
    ('uncovered_on_rate', 'points', 'Uncovered with cover on'), ('spill_rate', 'points', 'Excess'),
    ('visible_seam_rate', 'points', 'Visible seams'), ('centre_mae_px', 'px', 'Centre error'),
    ('width_mae_px', 'px', 'Width error'), ('height_mae_px', 'px', 'Height error'),
    ('colour_mae', 'levels', 'Colour error'), ('gap_mae_px', 'px', 'Gap error'),
    ('no_overlap', '', 'Regions without overlap'), ('open_gaps', '', 'Open gaps'),
    ('closed_gaps', '', 'Closed gaps'), ('missing_gaps', '', 'Missing gaps'),
    ('false_drawings', '', 'Negative controls with unexpected ink'))


def validate(row, index, sample):
    if (not isinstance(row, dict) or row.keys() != FIELDS or
            any(type(v) not in (int, float) or not math.isfinite(v) or v < 0 for v in row.values()) or
            any(type(row[k]) is not int for k in INTEGERS)):
        raise ValueError('Invalid numeric results')
    w, h = sample.case.image.size
    if (row['index'] != index or row['regions'] != len(sample.regions) or row['gaps'] != len(sample.gaps)
            or row['colour_samples'] > row['seen'] or row['seen'] > row['regions']
            or row['covered_words'] > row['planned'] or row['planned'] > 2048
            or row['visible_seams'] > row['seams'] or row['seams'] > w * h * 4
            or row['missing_gaps'] + row['closed_gaps'] > row['gaps']):
        raise ValueError('Inconsistent counts')
    histogram = sample.mask.histogram()
    source = sum(i * n for i, n in enumerate(histogram)) / 255
    drawn, common, union = row['drawn'], row['intersection'], row['union']
    # The independent mask must account for exactly the same alpha mass
    # regardless of whether the renderer returned zero words or many.
    eps = max(1e-6, w * h * 1e-9)
    if (row['source_strokes'] != sum(histogram[128:]) or row['source_near'] > row['source_strokes']
            or row['drawn_near'] > row['drawn_strokes'] or row['drawn_strokes'] > w * h
            or row['drawn_strokes'] * 128 > drawn * 255 + eps * 255
            or row['source_near'] > 9 * row['drawn_strokes'] or row['drawn_near'] > 9 * row['source_strokes']
            or row['seen'] > min(row['source_near'], row['drawn_near'])
            or row['colour_error'] > row['colour_samples'] * 255 + eps
            or abs(source - row['source']) > eps or common > min(source, drawn) + eps or union > w * h + eps
            or abs(union - (source + drawn - common)) > eps or abs(row['spill'] - (drawn - common)) > eps
            or row['uncovered_on'] > source - common + eps or row['repainted_paper'] > w * h - source + eps):
        raise ValueError('Inconsistent ink measurements')


def metrics(counts):
    """Pool ink by pixel mass, distances by measured target, and gaps by valid pair."""
    def ratio(x, n):
        return round(x / n, 8) if n else None
    s, seen = counts['source'], counts['seen']
    measured = counts['gaps'] - counts['missing_gaps']
    return dict(counts,
                ink_iou=ratio(counts['intersection'], counts['union']),
                ink_precision=ratio(counts['intersection'], counts['drawn']),
                ink_recall=ratio(counts['intersection'], s),
                ink_f1=ratio(2 * counts['intersection'], s + counts['drawn']),
                false_drawing_rate=ratio(counts['false_drawings'], counts['blank']),
                stroke_recall_1px=ratio(counts['source_near'], counts['source_strokes']),
                stroke_precision_1px=ratio(counts['drawn_near'], counts['drawn_strokes']),
                uncovered_off=ratio(max(0, s - counts['intersection']), s),
                uncovered_on_rate=ratio(counts['uncovered_on'], s),
                spill_rate=ratio(counts['spill'], s),
                mass_ratio=ratio(counts['drawn'], s),
                repainted_per_ink=ratio(counts['repainted_paper'], s),
                visible_seam_rate=ratio(counts['visible_seams'], counts['seams']),
                no_overlap=counts['regions'] - seen,
                centre_mae_px=ratio(counts['centre_error'], seen),
                width_mae_px=ratio(counts['width_error'], seen),
                height_mae_px=ratio(counts['height_error'], seen),
                colour_mae=ratio(counts['colour_error'], counts['colour_samples']),
                open_gaps=measured - counts['closed_gaps'],
                gap_mae_px=ratio(counts['gap_error'], measured))


def decode(output, samples, mode, precision='preferred', repeats=0, *, compact_retries=False):
    magic, count = struct.unpack_from('<4sI', output)
    if magic != b'ORF3' or count != len(samples) or not count:
        raise ValueError('Invalid re-render header')
    if mode == 'known':
        info, payload = dict(plans={}), output[8:]
    else:
        info, payload = read_measurement(output, samples, mode, precision, repeats, compact_retries=compact_retries)
    records = payload.splitlines()
    if len(records) != count:
        raise ValueError('Unexpected result count')
    total, groups, rows = Counter(), {}, []
    upright = Counter()
    paint = {}
    for i, (sample, raw) in enumerate(zip(samples, records, strict=True)):
        row = json.loads(raw)
        if not isinstance(row, dict):
            raise ValueError('Invalid measurement')
        times = row.pop('paint_ns', [])
        validate(row, i, sample)
        if (not isinstance(times, list) or len(times) != (repeats if row['planned'] else 0)
                or any(not isinstance(t, list) or len(t) != 2 or any(type(v) is not int or v <= 0 for v in t)
                       for t in times)):
            raise ValueError('Missing or malformed drawing times')
        if times:
            paint[sample.name] = times
        del row['index']
        row.update(cases=1, blank=int(not row['source']), false_drawings=int(not row['source'] and row['drawn'] > 0))
        total.update(row)
        case = sample.case
        if sample.layout:
            upright.update(row)
        groups.setdefault(case.group, Counter()).update(row)
        rows.append(dict(name=case.name, group=case.group, size=case.image.size, **metrics(row)))
    if paint:
        info['paint_timing'] = dict(cover_off=latency(a for group in paint.values() for a, _ in group),
                                    cover_on=latency(b for group in paint.values() for _, b in group),
                                    cases_ns=paint)
    result = dict(**info, overall=metrics(total), by_group={k: metrics(v) for k, v in groups.items()}, cases=rows)
    if upright and upright['cases'] < count:
        result['known_subset'] = metrics(upright)
    return result


def compare(result, previous):
    if result['corpus_sha256'] != previous['corpus_sha256']:
        raise ValueError('The input pixels or reference labels changed')

    def delta(now, before):
        return {k: round(now[k] - before[k], 8) if now[k] is not None and before[k] is not None else None
                for k, _, _ in COMPARISONS}

    change = dict(overall=delta(result['overall'], previous['overall']),
                  by_group={k: delta(row, previous['by_group'][k]) for k, row in result['by_group'].items()},
                  cases={})
    for now, before in zip(result['cases'], previous['cases'], strict=True):
        if (now['name'], now['group']) != (before['name'], before['group']):
            raise ValueError('The baseline image order changed')
        change['cases'][now['name']] = delta(now, before)
    if 'known_subset' in result:
        change['known_subset'] = delta(result['known_subset'], previous['known_subset'])
    return change
