"""Measure native text placement and ink fidelity offscreen. No capture or release thresholds."""
import argparse
from datetime import datetime, timezone
import json
from pathlib import Path
import sys
import uuid

from accuracy_cases import suite
from accuracy_common import (WORK, ORIENTATION_SUITES, build, digest, options, percent, provenance, run_label, run_worker,
                             schedule, settings, timing_table, verify_shared_plans)
from ocr_fixtures import local_file
from rerender_fixtures import fixtures, reference, supplied
from rerender_metrics import COMPARISONS, compare, decode

BENCHMARK = 'rerender-accuracy'
SCHEMA = 3
MODES = ('known', 'medium', 'extra')


def number(value):
    return 'n/a' if value is None else f'{value:.2f}'


def fraction(count, total):
    return f'{count}/{total}' if total else 'n/a'


def describe_changes(change):
    lines = ['### Changes since the selected baseline', '']
    differences = []
    for k, unit, label in COMPARISONS:
        value = change['overall'][k]
        if value:
            value *= 100 if unit == 'points' else 1
            differences.append(f'- {label} {value:+.5g} {unit}'.rstrip())
    if differences:
        lines += ['Positive changes mean the measurement increased. Rate changes are in percentage points.', '',
                  *differences, '']
    else:
        lines += ['The comparable overall metrics were unchanged.', '']
    cases = change['cases']
    drops = sorted((d['ink_iou'], name) for name, d in cases.items() if (d['ink_iou'] or 0) < 0)
    if drops:
        lines += [f'Ink overlap fell on {len(drops)} images. Largest decreases in percentage points', '']
        lines += [f'- {name} {100 * delta:+.5g}' for delta, name in drops[:5]]
        lines.append('')
    return lines


def markdown(report):
    env = report['environment']
    lines = ['# OkuRead re-render accuracy', '', f"Measured {report['started_utc']} on {env['os']}.",
             f"CPU — {env['cpu']}. Build — {env['build']}, {env['commit']}" +
             (' with local changes.' if env['dirty'] else '.')]
    if env['gpu_driver']:
        lines.append(f"GPU and driver — {', '.join(env['gpu_driver'])}. CUDA device {env['cuda_device']}.")
    lines += [f"Corpus — {report.get('suite', report['corpus'])}.", '',
              'Ink overlap is the intersection divided by the union of source and drawn stroke opacity. '
              'Higher is better. A pixel can match even when the word is wrong. This test ends before desktop composition.',
              'One-pixel recall is the share of original stroke pixels with a redrawn stroke within one pixel. '
              'Precision measures the reverse direction. Both use opacity of at least 50% and include diagonals.',
              'Excess and uncovered are fractions of original ink. Off and On refer to Cover original letters. '
              'Background paint never counts as lettering.',
              'Centre and size errors use regions with at least one overlapping stroke pixel. '
              'Gaps apply to labelled spaces between words. A missing denominator is shown as n/a.']
    if report.get('suite') in ORIENTATION_SUITES:
        lines.append('Each chart label has its own text-only region. Chart artwork and grid lines are excluded. '
                     'Known layouts are available only for upright interface cases with labelled word boxes.')
    elif report.get('suite') == 'small-desktop':
        lines.append('Each region covers one label or one chart row. Reference lettering is resized separately '
                     'with the same filter as the image. There are no known upright boxes or labelled word gaps.')
    elif report['corpus'] == 'generated':
        lines.append('Upright words use individual regions. Curved, softened, slanted and alternate-font '
                     'labels each use one region. The renderer-only subset uses known upright layouts and controls.')
    else:
        lines.append('Each local region uses the supplied boundaries. Each unsegmented image with ink is one region.')
    lines.append('')

    lines += settings(report)
    lines += ['## Stroke measurements', '',
              'Each pixel contributes its letter opacity. Ink F1 uses the shared opacity divided by the '
              'average of reference and drawn opacity. A false drawing is any added ink on a text-free image.', '',
              '| Configuration | Ink overlap | Ink precision | Ink recall | Ink F1 | False drawings |',
              '| --- | ---: | ---: | ---: | ---: | ---: |']
    for key, result in report['results'].items():
        c = result['overall']
        blank = f"{c['false_drawings']}/{c['blank']}" if c['blank'] else 'n/a'
        lines.append(f"| {run_label(key, result)} | {percent(c['ink_iou'])} | {percent(c['ink_precision'])} | "
                     f"{percent(c['ink_recall'])} | {percent(c['ink_f1'])} | {blank} |")
    lines.append('')
    lines += timing_table(report)
    timed = [(run_label(k, v), v['paint_timing']) for k, v in report['results'].items() if 'paint_timing' in v]
    if timed:
        lines += ['## Native drawing time', '',
                  'A warm drawing pass precedes the measurements. Times cover rasterization and offscreen '
                  'composition of prepared layouts with drawable words. They exclude OCR, display and scoring.', '',
                  '| Configuration | Samples | Cover off median (ms) | Off P95 | Cover on median (ms) | On P95 |',
                  '| --- | ---: | ---: | ---: | ---: | ---: |']
        for label, t in timed:
            a, b = t['cover_off'], t['cover_on']
            lines.append(f"| {label} | {a['samples']} | {a['p50_ms']:.3f} | {a['p95_ms']:.3f} | "
                         f"{b['p50_ms']:.3f} | {b['p95_ms']:.3f} |")
        lines.append('')

    def table(rows):
        lines.extend(['| Sample | Ink overlap | Excess | Uncovered off | Uncovered on | Regions with overlap | Centre error (px) | Open gaps |',
                      '| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |'])
        for label, c in rows:
            gaps = fraction(c['open_gaps'], c['gaps'])
            seen = fraction(c['seen'], c['regions'])
            lines.append(f"| {label} | {percent(c['ink_iou'])} | {percent(c['spill_rate'])} | "
                         f"{percent(c['uncovered_off'])} | {percent(c['uncovered_on_rate'])} | "
                         f"{seen} | {number(c['centre_mae_px'])} | {gaps} |")
        lines.append('')

    def detail(rows):
        lines.extend(['| Sample | Recall at 1 px | Precision at 1 px | Width error (px) | Height error (px) | '
                      'RGB error | Gap error (px) | Visible seams |',
                      '| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |'])
        for label, c in rows:
            lines.append(f"| {label} | {percent(c['stroke_recall_1px'])} | {percent(c['stroke_precision_1px'])} | "
                         f"{number(c['width_mae_px'])} | {number(c['height_mae_px'])} | {number(c['colour_mae'])} | "
                         f"{number(c['gap_mae_px'])} | {percent(c['visible_seam_rate'])} |")
        lines.append('')

    for mode, result in report['results'].items():
        c = result['overall']
        lines += [f'## {run_label(mode, result)}', '',
                  f"Across {c['cases']} images, ink overlap was {percent(c['ink_iou'])}. "
                  f"At one pixel, recall was {percent(c['stroke_recall_1px'])} and precision was "
                  f"{percent(c['stroke_precision_1px'])}."]
        if c['blank']:
            lines.append(f"Unexpected ink appeared on {c['false_drawings']} of {c['blank']} negative controls.")
        scored = [row for row in result['cases'] if row['source']]
        if scored:
            weakest = min(scored, key=lambda row: row['ink_iou'])
            lines.append(f"The lowest overlap on a text image was {percent(weakest['ink_iou'])} "
                         f"on {weakest['name']}.")
        if 'known_subset' in result and 'curved_captions' in result['by_group']:
            subset = result['known_subset']
            arcs = result['by_group']['curved_captions']
            lines.append(f"One-pixel recall was {percent(subset['stroke_recall_1px'])} on the {subset['cases']} "
                         f"renderer-only cases and {percent(arcs['stroke_recall_1px'])} on the "
                         f"{arcs['cases']} curved captions.")
        if mode == 'known':
            lines.append('This mode supplies words, boxes and colours directly. Cover uses the flat background '
                         'where available. Only OCR modes estimate cover masks from the image.')
        lines += [f"Mean absolute size errors were {number(c['width_mae_px'])} px in width and "
                  f"{number(c['height_mae_px'])} px in height. Mean RGB channel error was "
                  f"{number(c['colour_mae'])} on a 0–255 scale across {c['colour_samples']} regions.",
                  f"Of {c['gaps']} labelled gaps, {c['open_gaps']} stayed open, {c['closed_gaps']} closed "
                  f"and {c['missing_gaps']} lost a neighbouring stroke." if c['gaps'] else
                  "Word spacing was unscored because this set has no labelled gaps.",
                  f"The cover painted behind {c['covered_words']} of {c['planned']} planned words. "
                  f"{c['visible_seams']} of {c['seams']} tested fill edges differed by more than 12 channel levels.", '']
        groups = [('All images', c)]
        if 'known_subset' in result:
            groups.append(('Renderer-only subset', result['known_subset']))
        labels = {'colour_weight': 'Colour and weight', 'edges_paper': 'Edges and background'}
        groups.extend((labels.get(k, k.replace('_', ' ').capitalize()), row) for k, row in result['by_group'].items())
        table(groups)
        detail(groups)
        if 'change_from_baseline' in result:
            lines += describe_changes(result['change_from_baseline'])

    lines += ['## Individual images', '']
    for mode, result in report['results'].items():
        lines += [f'### {run_label(mode, result)}', '']
        table((row['name'], row) for row in result['cases'])
    return '\n'.join(lines)


def check_baseline(previous, inputs, jobs):
    if (not isinstance(previous, dict) or previous.get('benchmark') != BENCHMARK or previous.get('schema') != SCHEMA
            or previous.get('complete') is not True or not isinstance(previous.get('results'), dict)):
        raise ValueError('Expected a complete re-render baseline')
    for mode in jobs:
        result = previous['results'].get(mode)
        samples, _, identity = inputs[mode]
        if (not isinstance(result, dict) or result.get('corpus_sha256') != identity
                or not isinstance(result.get('cases'), list) or len(result['cases']) != len(samples)
                or not isinstance(result.get('overall'), dict) or not isinstance(result.get('by_group'), dict)):
            raise ValueError('Baseline does not match')
        for sample, row in zip(samples, result['cases'], strict=True):
            if (not isinstance(row, dict) or row.get('name') != sample.name or row.get('group') != sample.case.group
                    or tuple(row.get('size', ())) != sample.case.image.size):
                raise ValueError('Baseline labels do not match')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--mode', choices=('all', *MODES), default='all',
                        help='Known uses only the CPU. Medium and extra include OCR. All runs every applicable mode.')
    parser.add_argument('--prepare-missing', action='store_true', help='Allow local engine creation from pinned models')
    parser.add_argument('--no-build', action='store_true', help='Use the existing re-render executable')
    parser.add_argument('--manifest', type=Path, help='Explicit local PNG and ink mask pairs under the work folder')
    parser.add_argument('--baseline', type=Path, help='Earlier re-render results.json for identical pixels and labels')
    args = options(parser)
    has_layouts = not args.manifest and args.suite not in ('small-desktop', 'separators') and (
        args.suite not in ORIENTATION_SUITES or args.suite in ('challenges', 'challenges-83'))
    if args.mode == 'known' and not has_layouts:
        parser.error('Known layouts require upright generated typography. Choose --suite desktop for dense labels.')
    gpu = args.mode != 'known'
    modes = [args.mode] if args.mode != 'all' else (list(MODES) if has_layouts else ['medium', 'extra'])
    jobs = schedule(modes, args)
    exe = WORK / 'build' / ('msvc-rerender-accuracy' if gpu else 'msvc-rerender-cpu') / 'oku_read_rerender_accuracy.exe'
    folder = WORK / 'evidence' / (BENCHMARK + '-' + uuid.uuid4().hex)
    folder.mkdir(parents=True)
    print(f'Re-render evidence in {folder}', flush=True)
    report = dict(benchmark=BENCHMARK, schema=SCHEMA, complete=False, started_utc=datetime.now(timezone.utc).isoformat(),
                  corpus='local' if args.manifest else 'generated', capture_used=False, images_saved=False,
                  recognized_text_saved=False, build_requested=not args.no_build, prepare_missing=args.prepare_missing,
                  suite='local' if args.manifest else args.suite, precision=args.precision, timing_runs=args.timing_runs,
                  replay='off' if args.no_replay else 'default', compact_retries=args.compact_retries,
                  worker_exit={}, results={})
    stage = 'fixtures'
    try:
        samples = list(supplied(args.manifest, WORK)) if args.manifest else [reference(case) for case in suite(args.suite, renderer=True)]
        inputs = {}
        if 'known' in modes:
            known = [s for s in samples if s.layout]
            inputs['known'] = (known, *fixtures(known, True))
        if gpu:
            inputs['medium'] = inputs['extra'] = (samples, *fixtures(samples, False))
        inputs = {key: inputs[mode] for key, (mode, _) in jobs.items()}
        if args.baseline:
            stage = 'baseline'
            path = local_file(args.baseline, WORK / 'evidence', 16 * 1024 * 1024)
            previous = json.loads(path.read_text(encoding='utf-8'))
            check_baseline(previous, inputs, jobs)
            report['baseline_sha256'] = digest(path)
        if not args.no_build:
            stage = 'build'
            print('Building the standalone native re-render target.', flush=True)
            build(folder, exe, 'msvc-prototype-dev' if gpu else 'msvc-cpu')
        stage = 'build and hardware identity'
        report['environment'] = provenance(exe, gpu=gpu)
        for key, (mode, precision) in jobs.items():
            stage = key
            cases, data, identity = inputs[key]
            print(f'Measuring {key} on {len(cases)} images.', flush=True)
            raw = run_worker(exe, mode, data, cases, args.prepare_missing, report,
                             precision=precision, repeats=args.timing_runs, no_replay=args.no_replay,
                             compact_retries=args.compact_retries)
            result = decode(raw, cases, mode, precision, args.timing_runs, compact_retries=args.compact_retries)
            result['corpus_sha256'] = identity
            verify_shared_plans(report['results'], key, result)
            if args.baseline:
                stage = 'baseline comparison'
                result['change_from_baseline'] = compare(result, previous['results'][key])
            report['results'][key] = result
            c = result['overall']
            print(f"Ink overlap {percent(c['ink_iou'])}. Recall within 1 px {percent(c['stroke_recall_1px'])}, "
                  f"precision {percent(c['stroke_precision_1px'])}. Uncovered with cover off {percent(c['uncovered_off'])}, "
                  f"on {percent(c['uncovered_on_rate'])}. Excess {percent(c['spill_rate'])}. "
                  f"Open gaps {fraction(c['open_gaps'], c['gaps'])}.", flush=True)
        stage = 'report'
        if digest(exe) != report['environment']['executable_sha256']:
            raise RuntimeError('Executable changed during measurement')
        (folder / 'report.md').write_text(markdown(report), encoding='utf-8')
        report['complete'] = True
    except Exception as exc:
        # No exceptions, images, labels, recognized text or private filenames in evidence.
        report['failure'] = dict(stage=stage, error=type(exc).__name__)
        print(f'Re-render measurement incomplete during {stage}. See retained evidence.', file=sys.stderr)
        if stage == 'baseline':
            print('Choose a complete re-render baseline for the same inputs and modes.', file=sys.stderr)
        elif stage == 'build':
            print('See build.log in the evidence folder.', file=sys.stderr)
        elif (report['worker_exit'].get(stage) in (12, 13, 17) or
              report.get('preparation', {}).get(stage, {}).get('exit_code')):
            print('Check local models and GPU budget, or use --prepare-missing.', file=sys.stderr)
        elif report['worker_exit'].get(stage) == 14:
            print('An active model failed the requested precision check.', file=sys.stderr)
        elif 'failed_case' in report:
            print(f"Worker stopped on {report['failed_case']}.", file=sys.stderr)
    finally:
        report['ended_utc'] = datetime.now(timezone.utc).isoformat()
        (folder / 'results.json').write_text(json.dumps(report, indent=2, allow_nan=False) + '\n', encoding='utf-8')
    return 0 if report['complete'] else 1


if __name__ == '__main__':
    sys.exit(main())
