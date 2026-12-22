"""Run the opt-in OkuRead accuracy benchmark on generated or explicitly supplied local pixels."""
import argparse
from datetime import datetime, timezone
import hashlib
import json
from pathlib import Path
import struct
import sys
import uuid

from accuracy_cases import REFRESH_SIZES, suite
from accuracy_common import (ORIENTATION_SUITES, MODELS, NAMED_SUITES, WORK, build, digest, latency, options, percent, provenance, read_measurement,
                             run_label, run_worker, schedule, settings, timing_table, verify_shared_plans)
from accuracy_hard import require_user_cases
from ocr_fixtures import MAX_BATCH, MAX_BYTES, MAX_PIXELS, MAX_SIDE, local_file, supplied
from ocr_metrics import label_changes, normalize, rates, score, summarize

BUILD = WORK / 'build' / 'msvc-ocr-accuracy'
EXE = BUILD / 'oku_read_ocr_accuracy.exe'
SCHEMA = 2
BENCHMARK = 'ocr-accuracy'


def fixtures(cases):
    if not 1 <= len(cases) <= MAX_BATCH or len({case.name for case in cases}) != len(cases):
        raise ValueError('Invalid corpus')
    data = bytearray(struct.pack('<4sI', b'ORA1', len(cases)))
    identity = hashlib.sha256()
    remaining = MAX_BYTES
    for case in cases:
        w, h = case.image.size
        remaining -= w * h * 4
        if min(w, h) < 1 or max(w, h) > MAX_SIDE or w * h > MAX_PIXELS or remaining < 0:
            raise ValueError('Invalid dimensions')
        data.extend(struct.pack('<II', w, h))
        data.extend(case.image.convert('RGBA').tobytes('raw', 'BGRA'))
        # Include reference order and group names, not just the rendered pixels.
        identity.update(json.dumps([case.name, case.group, case.reference]).encode('utf-8'))
        if case.panels:
            identity.update(json.dumps(case.panels).encode('utf-8'))
        if case.long_word:
            identity.update(json.dumps(case.long_word).encode('utf-8'))
        if case.literal_labels:
            identity.update(b'literal-labels-v1')
    identity.update(data)
    return bytes(data), identity.hexdigest()


def recognition_profile(output, cases, repeats, info, refresh):
    """Validate the optional REC1 trailer and summarize only measured reads."""
    sample = struct.Struct('<7Q')
    start = len(output) - 4 - sample.size * len(cases) * repeats
    if not repeats or start < 0 or output[start:start + 4] != b'REC1':
        raise ValueError('Missing recognition profile')
    values = list(sample.iter_unpack(output[start + 4:]))
    budgets = {k: sum(v.values()) for k, v in info['engine_launches'].items()}
    extra = 'small_recognizer' in budgets

    def summarize_samples(rows):
        def metric(ns):
            return latency(ns, allow_zero=True)
        return dict(stage=metric(r[0] for r in rows), gpu=metric(sum(r[1:4]) for r in rows),
                    small=metric(r[1] for r in rows), medium=metric(r[2] for r in rows),
                    medium_retry=metric(r[3] for r in rows),
                    calls=dict(small=sum(r[4] for r in rows), medium=sum(r[5] for r in rows),
                               medium_retry=sum(r[6] for r in rows)))

    individual = {}
    for i, case in enumerate(cases):
        rows = values[i * repeats:(i + 1) * repeats]
        reads = info['timing']['cases'][case.name]['samples_ns']
        for row, (analysis, _) in zip(rows, reads, strict=True):
            if (row[0] > analysis or (not extra and (row[4] or row[6])) or
                    any(bool(ns) != bool(calls) for ns, calls in zip(row[1:4], row[4:], strict=True))):
                raise ValueError('Invalid recognition sample')
        summary = summarize_samples(rows)
        counts = summary['calls']
        for name, calls in (('small_recognizer', counts['small']),
                            ('medium_recognizer', counts['medium'] + counts['medium_retry'])):
            budgets[name] = budgets.get(name, 0) - calls
            if budgets[name] < 0:
                raise ValueError('Inconsistent recognition launches')
            if refresh:
                engines = info['refresh_calls'][case.name].get('engines', {})
                total = engines.get(name, {}).get('refresh', 0)
                if calls != round(total * repeats):
                    raise ValueError('Inconsistent refresh profile')
        individual[case.name] = dict(**summary, samples=rows)
    profile = dict(overall=summarize_samples(values), cases=individual,
                   columns=['stage_ns', 'small_ns', 'medium_ns', 'medium_retry_ns',
                            'small_calls', 'medium_calls', 'medium_retry_calls'])
    if refresh and len(cases) > 1:
        profile['changed'] = summarize_samples(values[repeats:])
    info['recognition_profile'] = profile
    return output[:start]


def recognition_table(report):
    lines = ['', '## Recognition inference', '',
             'CUDA events bracket each model call. GPU time sums the calls within each read before '
             'computing percentiles. The wall-clock stage also includes crop preparation, decoding, '
             'waiting and fallback handling. Timing is instrumented and excludes warm-ups. '
             'A role with no work takes zero GPU time. Refresh summaries exclude the unchanged control.', '',
             '| Configuration | Reads | Small median ms | Direct Medium median ms | Medium retry median ms | '
             'GPU median ms | GPU p95 ms | Stage median ms |',
             '|---|---:|---:|---:|---:|---:|---:|---:|']
    for key, run in report['results'].items():
        p = run['recognition_profile']
        s = p.get('changed', p['overall'])
        lines.append(f"| {run_label(key, run)} | {s['gpu']['samples']} | {s['small']['p50_ms']:.3f} | "
                     f"{s['medium']['p50_ms']:.3f} | {s['medium_retry']['p50_ms']:.3f} | "
                     f"{s['gpu']['p50_ms']:.3f} | {s['gpu']['p95_ms']:.3f} | {s['stage']['p50_ms']:.3f} |")
    if report.get('suite') in NAMED_SUITES:
        lines += ['', '### Recognition by case', '',
                  'Call counts are means per measured read. Mixed Medium calls count once under retries.', '',
                  '| Configuration | Case | Small calls | Direct Medium calls | Retry calls | GPU median ms | GPU p95 ms |',
                  '| --- | --- | ---: | ---: | ---: | ---: | ---: |']
        for key, run in report['results'].items():
            for name, case in run['recognition_profile']['cases'].items():
                calls, gpu = case['calls'], case['gpu']
                n = gpu['samples']
                lines.append(f"| {run_label(key, run)} | {name} | {calls['small'] / n:g} | {calls['medium'] / n:g} | "
                             f"{calls['medium_retry'] / n:g} | {gpu['p50_ms']:.3f} | {gpu['p95_ms']:.3f} |")
    return lines + ['']


def decode(output, cases, mode, precision='preferred', repeats=0, documents=None, *, refresh=False,
           profile_recognition=False, compact_retries=False):
    magic, count = struct.unpack_from('<4sI', output)
    if magic != b'ORS2' or count != len(cases) or mode not in ('medium', 'extra'):
        raise ValueError('Wrong benchmark protocol')
    info, output = read_measurement(output, cases, mode, precision, repeats, refresh=refresh,
                                    compact_retries=compact_retries)
    cursor = 0
    rows = []
    for index, case in enumerate(cases):
        seq, seen, uncertain, words, lines, curved, units = struct.unpack_from('<7I', output, cursor)
        cursor += 28
        if (seq != index or seen > 32768 or words + uncertain != seen or curved > seen or lines > words or
                bool(words) != bool(lines) or bool(words) != bool(units) or units > 524288 or
                cursor + 2 * units > len(output)):
            raise ValueError('Invalid document metadata')
        text = output[cursor:cursor + 2 * units].decode('utf-16-le')
        cursor += 2 * units
        if text and not text.startswith('Monitor 1\n'):
            raise ValueError('Unexpected document framing')
        document = text.removeprefix('Monitor 1\n')
        if documents is not None:
            documents.append(normalize(document))
        counts = score(case.reference, document, browser=case.group == 'browser_titles',
                       panels=case.panels, long_word=case.long_word, literal_labels=case.literal_labels)
        rows.append(dict(name=case.name, group=case.group, size=case.image.size, counts=counts,
                         recognized=seen, uncertain=uncertain, accepted=words, lines=lines, from_curve=curved))
    if refresh:
        stride = {b'RFR1': 16, b'RFR2': 48}.get(output[cursor:cursor + 4])
        if stride is None or len(output) - cursor < 4 + stride * len(cases):
            raise ValueError('Missing refresh counters')
        cursor += 4
        checks = max(1, repeats)
        info['verified_refreshes'] = len(cases) * checks
        info['refresh_calls'] = {}
        remaining = {name: sum(v.values()) for name, v in info['engine_launches'].items()}
        for case in cases:
            detect, recognize, detect_total, recognize_total = struct.unpack_from('<4I', output, cursor)
            cursor += 16
            info['refresh_calls'][case.name] = dict(fresh_detector=detect, fresh_recognizer=recognize,
                                                     refresh_detector=detect_total / checks,
                                                     refresh_recognizer=recognize_total / checks)
            if stride == 48:
                values = struct.unpack_from('<8I', output, cursor)
                cursor += 32
                per_model = {}
                for model, fresh, total in zip(MODELS, values[:4], values[4:], strict=True):
                    # Engine totals also include untimed seeds, so the target
                    # deltas may use less, never more, than the full run.
                    if fresh + total > remaining.get(model, 0):
                        raise ValueError('Inconsistent refresh launches')
                    if model in remaining:
                        remaining[model] -= fresh + total
                        per_model[model] = dict(fresh=fresh, refresh=total / checks)
                info['refresh_calls'][case.name]['engines'] = per_model
    if profile_recognition:
        output = recognition_profile(output, cases, repeats, info, refresh)
    if cursor != len(output):
        raise ValueError('Trailing data')
    return dict(**info, **summarize(rows))


def markdown(report):
    env = report['environment']
    lines = ['# OkuRead OCR accuracy', '', f"Measured {report['started_utc']} on {env['os']}.",
             f"GPU and driver — {', '.join(env['gpu_driver'])}. CUDA device {env['cuda_device']}.",
             f"Build — {env['build']}, {env['commit']}" + (' with local changes.' if env['dirty'] else '.'),
             f"Corpus — {report.get('suite', report['corpus'])} ({report['case_count']} cases).",
             f"Corpus SHA-256 — `{report['corpus_sha256']}`.", '',
             'Scores use the accepted Read document. Counts cover word occurrences, including intended repeats.',
             'A spelling error may count as both missing and unexpected. Misplaced counts consider matched words only.',
             'WER and CER are word and character edit rates. A zero denominator is shown as n/a.', '']
    lines += settings(report)
    lines += ['## Word accuracy', '',
              'True positives are matched occurrences. False positives include extra copies and unexpected words. '
              'False negatives are missing words. F1 combines word precision and recall.', '',
              '| Model configuration | TP | FP | FN | Precision | Recall | F1 | WER | CER |',
              '| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |']
    for key, run in report['results'].items():
        c = run['overall']
        lines.append(f"| {run_label(key, run)} | {c['true_positives']} | {c['false_positives']} | {c['false_negatives']} | "
                     f"{percent(c['precision'])} | {percent(c['recall'])} | {percent(c['f1'])} | "
                     f"{percent(c['wer'])} | {percent(c['cer'])} |")
    lines += ['', '## Page accuracy', '',
              'Exact text uses normalized whitespace and preserves punctuation and case. The positive-page column '
              'excludes negative controls. False-positive rate counts controls that received any text.', '',
              '| Model configuration | Exact word sequence | Exact text | Exact text on positive pages | '
              'False alarms | False-positive rate | Missed text pages |',
              '| --- | ---: | ---: | ---: | ---: | ---: | ---: |']
    for key, run in report['results'].items():
        c = run['overall']
        fp = f"{c['false_positive_pages']}/{c['negative_pages']}" if c['negative_pages'] else 'n/a'
        fn = f"{c['false_negative_pages']}/{c['positive_pages']}" if c['positive_pages'] else 'n/a'
        lines.append(f"| {run_label(key, run)} | {percent(c['word_sequence_accuracy'])} | "
                     f"{percent(c['exact_text_accuracy'])} | {percent(c['positive_text_accuracy'])} | "
                     f"{fp} | {percent(c['page_false_positive_rate'])} | {fn} |")
    lines.append('')
    if any(run['overall'].get('long_words') for run in report['results'].values()):
        lines += ['## Long unbroken strings', '',
                  'Exact requires a single whitespace-delimited copy with the original case and punctuation. '
                  'No matching words means none of the target’s alphanumeric words survived. '
                  'A partial or misspelled string can still match some words.', '',
                  '| Configuration | Targets | Exact once | No matching words | Multiple exact copies |',
                  '| --- | ---: | ---: | ---: | ---: |']
        for key, run in report['results'].items():
            c = run['overall']
            lines.append(f"| {run_label(key, run)} | {c['long_words']} | {c['exact_long_words']} | "
                         f"{c['unmatched_long_words']} | {c['repeated_long_words']} |")
        lines.append('')
        for key, run in report['results'].items():
            missing = [row['name'] for row in run['cases'] if row['counts'].get('unmatched_long_words')]
            if missing:
                lines.extend([f"{run_label(key, run)} had no matching target words in {', '.join(missing)}.", ''])
    if report.get('suite') == 'density':
        lines += ['## One-label changes', '',
                  'Each row compares fresh reads of two images differing by one new label. New counts a net '
                  'increase of the expected word. Lost and extra count all other changes in word occurrences. '
                  'Lost matches and recovered count earlier reference words only, so a removed false positive '
                  'does not count as a lost match. Misplaced counts common words outside a longest in-order '
                  'match. A repeated prediction can hide which cell changed.', '',
                  '| Configuration | Before | After | New | Lost | Extra | Lost matches | Recovered | Misplaced |',
                  '| --- | --- | --- | ---: | ---: | ---: | ---: | ---: | ---: |']
        for key, run in report['results'].items():
            for change in run['label_changes']:
                lines.append(f"| {run_label(key, run)} | {change['before']} | {change['after']} | "
                             f"{change['new_matched']} | {change['lost']} | {change['extra']} | "
                             f"{change['lost_matches']} | {change['recovered']} | {change['misplaced']} |")
        lines.append('')
    if report.get('different_documents'):
        lines += ['## Differences between precisions', '']
        for pair, changed in report['different_documents'].items():
            left, right = pair.split('_vs_')
            a, b = [run_label(k, report['results'][k]) for k in (left, right)]
            lines.append(f'- {a} and {b} differed on {len(changed)} of {report["case_count"]} documents.')
        lines.append('')
    if report.get('suite') in REFRESH_SIZES:
        lines += ['## Refresh checks', '',
                  'Every refresh matched both worker and native packets from fresh OCR of the same target. '
                  'The first case is an unchanged control. All other cases start from that original desktop. '
                  'Counts are model calls per target read and exclude the initial desktop.', '',
                  '| Configuration | Edit | Fresh Medium detection | Refresh Medium detection | Fresh recognition | Refresh recognition |',
                  '| --- | --- | ---: | ---: | ---: | ---: |']
        for key, run in report['results'].items():
            for name, calls in run['refresh_calls'].items():
                lines.append(f"| {run_label(key, run)} | {name} | {calls['fresh_detector']} | "
                             f"{calls['refresh_detector']:g} | {calls['fresh_recognizer']} | {calls['refresh_recognizer']:g} |")
        lines.append('')
        if any('engines' in calls for run in report['results'].values() for calls in run['refresh_calls'].values()):
            lines += ['### Engine launches per target', '',
                      'Each cell shows fresh → refreshed. The refresh value is the mean across repetitions. '
                      'A dash marks an engine that was not loaded.', '',
                      '| Configuration | Edit | Tiny detector | Medium detector | Small recognizer | Medium recognizer |',
                      '| --- | --- | ---: | ---: | ---: | ---: |']
            for key, run in report['results'].items():
                for name, calls in run['refresh_calls'].items():
                    models = calls.get('engines', {})
                    values = [f"{models[m]['fresh']} → {models[m]['refresh']:g}" if m in models else '—'
                              for m in ('tiny_detector', 'medium_detector', 'small_recognizer', 'medium_recognizer')]
                    lines.append(f"| {run_label(key, run)} | {name} | " + ' | '.join(values) + ' |')
            lines.append('')
    lines += timing_table(report)
    if report.get('profile_recognition'):
        lines += recognition_table(report)

    def table(rows):
        lines.extend(['| Sample | Matched | FP | FN | Misplaced | Precision | Recall | F1 | WER | CER |',
                      '| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |'])
        for label, row in rows:
            lines.append(f"| {label} | {row['matched']}/{row['reference_words']} | {row['false_positives']} | "
                         f"{row['missing']} | {row['misplaced']} | {percent(row['precision'])} | "
                         f"{percent(row['recall'])} | {percent(row['f1'])} | {percent(row['wer'])} | {percent(row['cer'])} |")
        lines.append('')
    for mode, run in report['results'].items():
        overall = run['overall']
        lines.extend(['## ' + run_label(mode, run), '',
                      f"Exact word sequences on {overall['exact_words']} of {overall['cases']} cases. "
                      f"Exact text on {overall['exact_text']} cases. "
                      f"{overall['duplicates']} duplicates, {overall['unexpected']} unexpected words and "
                      f"{overall['misplaced']} misplaced words."])
        if overall['titles']:
            lines.append(f"Recovered {overall['intact_titles']} of {overall['titles']} complete browser titles. "
                         "Order between titles is scored separately.")
        if overall['panels']:
            intact = f"Kept {overall['intact_panels']} of {overall['panels']}"
            if report.get('suite') in ORIENTATION_SUITES:
                lines.append(f"{intact} rotated labels intact. The words in each label must occur "
                             "together and in order. Their location in the document can vary.")
                for row in run['cases']:
                    c = row['counts']
                    if c['panels']:
                        lines.append(f"- {row['name']} retained {c['intact_panels']} of {c['panels']} rotated labels.")
            elif report.get('suite') == 'user-hard':
                lines.append(f"{intact} reported phrases intact. The words of each phrase must occur "
                             "together and in order.")
                for row in run['cases']:
                    c = row['counts']
                    if c['panels']:
                        lines.append(f"- {row['name']} retained {c['intact_panels']} of {c['panels']} reported phrases.")
            elif report.get('suite') == 'mixed-scale':
                lines.append(f"{intact} small status cards intact. "
                             "The ID and its number must appear together in the document.")
                for row in run['cases']:
                    counts = row['counts']
                    lines.append(f"- {row['name']} retained {counts['intact_panels']} of {counts['panels']}.")
            else:
                lines.append(f"{intact} cards intact. "
                             "Each card must retain all three lines in sequence without interleaving another card.")
        if overall.get('labels'):
            lines.append(f"Exact label text on {overall['exact_labels']} of {overall['labels']} reference lines. "
                         "Case and punctuation must match. Label order and location are ignored.")
        angles = run['by_group'].get('angle_labels') or run['by_group'].get('inverted')
        if angles:
            lines.append(f"Exact text on {angles['exact_text']} of {angles['cases']} isolated angle tests.")
        arcs = [row for row in run['cases'] if row['group'] == 'curved_captions']
        if arcs:
            lines.append(f"The recognizer marked words as curved on {sum(bool(row['from_curve']) for row in arcs)} "
                         f"of {len(arcs)} caption images. Single-tile and seam cases use the same captions.")
        lines.append('')
        table([('All', overall), *run['by_group'].items()])
        if mode in report.get('change_from_baseline', {}):
            change = report['change_from_baseline'][mode]
            lines.extend(['Changes from the selected baseline in absolute word counts.', '',
                          ', '.join(f'{k} {v:+d}' for k, v in change.items()) + '.', ''])
    lines.extend(['## Individual cases', ''])
    for mode, run in report['results'].items():
        lines.extend(['### ' + run_label(mode, run), ''])
        table((row['name'], rates(row['counts'])) for row in run['cases'])
    return '\n'.join(lines)


def validate_baseline(report, previous, modes):
    if (previous.get('benchmark') != BENCHMARK or not previous.get('complete') or previous.get('schema') != SCHEMA or
            previous.get('corpus_sha256') != report['corpus_sha256'] or
            any(mode not in previous['results'] for mode in modes)):
        raise ValueError('Baseline does not match')


def compare(report, previous):
    validate_baseline(report, previous, report['results'])
    changes = {}
    for mode, run in report['results'].items():
        earlier = previous['results'][mode]['overall']
        changes[mode] = {key: run['overall'][key] - earlier[key]
                         for key in ('matched', 'missing', 'duplicates', 'unexpected', 'misplaced', 'word_edits')}
    return changes


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--mode', choices=('both', 'medium', 'extra'), default='both')
    parser.add_argument('--prepare-missing', action='store_true', help='Build missing local TensorRT engines from pinned assets')
    parser.add_argument('--no-build', action='store_true', help='Use the existing standalone benchmark binary')
    parser.add_argument('--manifest', type=Path, help='Private UTF-8 JSON corpus under the work folder, instead of generated cases')
    parser.add_argument('--baseline', type=Path, help='Earlier results.json from the same corpus')
    parser.add_argument('--profile-recognition', action='store_true',
                        help='Measure Small, direct Medium and Medium retry inference with CUDA events')
    args = options(parser, refresh=True)
    if args.profile_recognition and not args.timing_runs:
        parser.error('--profile-recognition requires positive --timing-runs')
    require_user_cases(parser, args.suite)
    run = WORK / 'evidence' / ('ocr-accuracy-' + uuid.uuid4().hex)
    run.mkdir(parents=True)
    print(f'Benchmark evidence in {run}', flush=True)
    report = dict(benchmark=BENCHMARK, schema=SCHEMA, complete=False, started_utc=datetime.now(timezone.utc).isoformat(),
                  corpus='local' if args.manifest or args.suite == 'user-hard' else 'generated', capture_used=False, images_saved=False,
                  recognized_text_saved=False, build_requested=not args.no_build, prepare_missing=args.prepare_missing,
                  suite='local' if args.manifest else args.suite, precision=args.precision, timing_runs=args.timing_runs,
                  replay='off' if args.no_replay else 'default', profile_recognition=args.profile_recognition,
                  compact_retries=args.compact_retries, worker_exit={}, results={})
    stage = 'fixtures'
    try:
        cases = list(supplied(args.manifest, WORK) if args.manifest else suite(args.suite))
        data, report['corpus_sha256'] = fixtures(cases)
        report['case_count'] = len(cases)
        previous = None
        modes = ('medium', 'extra') if args.mode == 'both' else (args.mode,)
        jobs = schedule(modes, args)
        if args.baseline:
            stage = 'baseline'
            path = local_file(args.baseline, WORK / 'evidence', 16 * 1024 * 1024)
            previous = json.loads(path.read_text(encoding='utf-8'))
            validate_baseline(report, previous, jobs)
            report['baseline_sha256'] = digest(path)
        if not args.no_build:
            stage = 'build'
            print('Building the standalone OCR target.', flush=True)
            build(run, EXE)
        stage = 'build and hardware identity'
        report['environment'] = provenance(EXE)
        # Keep paired documents only in memory. Evidence includes only case IDs
        # where normalized text differs, even if edit counts happen to match.
        documents = {}
        for key, (mode, precision) in jobs.items():
            stage = key
            print(f'Measuring {key} on {len(cases)} cases.', flush=True)
            refresh = args.suite in REFRESH_SIZES
            output = run_worker(EXE, mode, data, cases, args.prepare_missing, report, precision=precision,
                                repeats=args.timing_runs, no_replay=args.no_replay, refresh=refresh,
                                profile_recognition=args.profile_recognition, compact_retries=args.compact_retries)
            texts = []
            result = decode(output, cases, mode, precision, args.timing_runs, texts, refresh=refresh,
                            profile_recognition=args.profile_recognition, compact_retries=args.compact_retries)
            if report['suite'] == 'density':
                result['label_changes'] = label_changes(cases, texts)
            verify_shared_plans(report['results'], key, result)
            for other, earlier in documents.items():
                if jobs[other][0] == mode:
                    differing = [case.name for case, a, b in zip(cases, earlier, texts, strict=True) if a != b]
                    report.setdefault('different_documents', {})[f'{other}_vs_{key}'] = differing
            documents[key] = texts
            report['results'][key] = result
            c = result['overall']
            print(f"Matched {c['matched']}/{c['reference_words']} words. False positives {c['false_positives']}, "
                  f"false negatives {c['false_negatives']}. Precision {percent(c['precision'])}, "
                  f"recall {percent(c['recall'])}, F1 {percent(c['f1'])}. WER {percent(c['wer'])}, "
                  f"CER {percent(c['cer'])}.", flush=True)
            if c.get('long_words'):
                print(f"Long strings exact once {c['exact_long_words']}/{c['long_words']}. "
                      f"No matching words {c['unmatched_long_words']}. Multiple exact copies "
                      f"{c['repeated_long_words']}.", flush=True)
            if c.get('labels'):
                print(f"Exact labels including punctuation {c['exact_labels']}/{c['labels']}.", flush=True)
            if report['suite'] in ORIENTATION_SUITES and c['panels']:
                print(f"Rotated labels in order {c['intact_panels']}/{c['panels']}.", flush=True)
            angles = result['by_group'].get('angle_labels') or result['by_group'].get('inverted')
            if angles:
                print(f"Isolated labels exact {angles['exact_text']}/{angles['cases']}.", flush=True)
            if args.timing_runs:
                timing = result['timing']
                t = timing.get('changed', timing['overall'])['document']
                label = 'Changed screen median' if 'changed' in timing else 'Document median'
                print(f"{label} {t['p50_ms']:.3f} ms, P95 {t['p95_ms']:.3f} ms.", flush=True)
        if previous is not None:
            stage = 'baseline comparison'
            report['change_from_baseline'] = compare(report, previous)
        stage = 'report'
        if digest(EXE) != report['environment']['executable_sha256']:
            raise RuntimeError('Benchmark changed while running')
        (run / 'report.md').write_text(markdown(report), encoding='utf-8')
        report['complete'] = True
    except Exception as exc:
        # A decoder exception may contain part of a private path or token.
        # Never print it or include a subprocess buffer in retained evidence.
        report['failure'] = dict(stage=stage, error=type(exc).__name__)
        code = report['worker_exit'].get(stage)
        print(f'Benchmark incomplete during {stage}. See retained evidence.', file=sys.stderr)
        if code in (12, 13, 17) or report.get('preparation', {}).get(stage, {}).get('exit_code'):
            print('Check the required local model assets, engine cache and GPU budget. '
                  'Use --prepare-missing to build missing engines.', file=sys.stderr)
        elif code == 14:
            print('An active model failed the requested precision check.', file=sys.stderr)
        elif stage == 'build':
            print('See build.log in the benchmark evidence folder.', file=sys.stderr)
        elif stage == 'baseline':
            print('Choose a complete baseline with the same corpus and model configurations.', file=sys.stderr)
        elif code is not None and 20 <= code < 20 + MAX_BATCH:
            print(f'Worker stopped on case {code - 19}.', file=sys.stderr)
    finally:
        report['ended_utc'] = datetime.now(timezone.utc).isoformat()
        (run / 'results.json').write_text(json.dumps(report, indent=2, allow_nan=False) + '\n', encoding='utf-8')
    return 0 if report['complete'] else 1


if __name__ == '__main__':
    sys.exit(main())
