"""Build and run isolated local measurement workers without exposing private input."""
import hashlib
import math
import os
from pathlib import Path
import platform
import re
import shutil
import statistics
import struct
import subprocess as sp
import time

import PIL

from accuracy_cases import REFRESH_SIZES, STRESS_SUITES

ROOT = Path(__file__).resolve().parents[2]
WORK = Path(os.environ.get('OKUREAD_WORK_DIR') or ROOT / '.work').resolve()
MODELS = ('medium_detector', 'medium_recognizer', 'tiny_detector', 'small_recognizer')


def digest(path):
    with path.open('rb') as stream:
        return hashlib.file_digest(stream, 'sha256').hexdigest()


ORIENTATION_SUITES = ('charts', 'challenges', 'challenges-83', 'typography', 'inverted', *STRESS_SUITES)
SHARED_SUITES = ('tables', 'density', 'long-words', 'separators', *ORIENTATION_SUITES)
NAMED_SUITES = ('recognition', 'numeric', 'single-glyphs', 'colour', 'mixed-scale', 'list-order', *SHARED_SUITES)
PRECISIONS = ('fp32', 'tf32', 'fp16')
PRECISION_NAMES = {1: 'fallback_float', 2: 'fp16', 3: 'fp32', 4: 'tf32'}
DISPLAY = {'fp32': 'FP32', 'tf32': 'TF32 enabled', 'fp16': 'FP16', 'fallback_float': 'FP32 fallback'}


def options(parser, *, refresh=False):
    parser.add_argument('--precision', choices=('preferred', *PRECISIONS, 'compare'), default='preferred',
                        help='Compare runs strict FP32, TF32-enabled FLOAT and the native FP16 graph.')
    suites = ('expanded', 'expanded-220', 'expanded-192', 'core', 'screens', 'desktop', 'small-desktop', *SHARED_SUITES)
    if refresh:
        suites += ('recognition', 'numeric', 'single-glyphs', 'colour', 'mixed-scale', 'list-order', *REFRESH_SIZES)
    parser.add_argument('--suite', choices=suites, default='expanded', help='Choose the generated image set')
    parser.add_argument('--reverse', action='store_true', help='Reverse the order of the precision comparison')
    parser.add_argument('--no-replay', action='store_true', help='Disable CUDA Graph replay in benchmark workers')
    parser.add_argument('--timing-runs', type=int, default=0, metavar='N',
                        help='After one warm-up per image, measure N reads (0 to 50)')
    parser.add_argument('--compact-retries', action='store_true',
                        help='Use an additional padding-preserving Medium plan for short retries in extra mode')
    args = parser.parse_args()
    if args.compact_retries and args.mode != 'extra':
        parser.error('--compact-retries requires --mode extra')
    if args.reverse and args.precision != 'compare':
        parser.error('--reverse requires --precision compare')
    if not 0 <= args.timing_runs <= 50:
        parser.error('Use 0 to 50 timing runs per image')
    if args.manifest and args.suite != 'expanded':
        parser.error('A manifest replaces the generated suite')
    if args.mode == 'known' and (args.precision != 'preferred' or args.no_replay or args.prepare_missing):
        parser.error('Known layouts bypass OCR. Omit OCR-specific options.')
    return args


def schedule(modes, args):
    """Give each precision a fresh process, keeping the CPU control singular."""
    result = {}
    for mode in modes:
        if mode == 'known':
            result[mode] = (mode, 'preferred')
            continue
        policies = PRECISIONS if args.precision == 'compare' else (args.precision,)
        for policy in policies[::-1] if args.reverse else policies:
            key = mode if policy == 'preferred' else f'{mode}_{policy}'
            result[key] = (mode, policy)
    return result


def run_label(key, result):
    if key == 'known':
        return 'Renderer with known words and boxes'
    models = 'Medium, Tiny and Small' if key.split('_')[0] == 'extra' else 'Medium'
    if 'compact_retries' in result:
        models += ' (compact retries)'
    policies = dict.fromkeys(result.get('engine_precision', {}).values())
    return models + (' · ' + ', '.join(DISPLAY[p] for p in policies) if policies else '')


def verify_shared_plans(results, key, run):
    if key.split('_')[0] == 'extra':
        medium = results.get(key.replace('extra', 'medium', 1))
        if medium and any(run['plans'].get(k) != v or run['engine_precision'].get(k) != medium['engine_precision'][k]
                          for k, v in medium['plans'].items()):
            raise ValueError('Medium engine identities changed between configurations')


def latency(samples, *, allow_zero=False):
    """Nanoseconds in, milliseconds out. P95 uses the nearest rank."""
    ordered = sorted(samples)
    if not ordered or ordered[0] < 0 or (not ordered[0] and not allow_zero):
        raise ValueError('Invalid latency samples')
    return dict(samples=len(ordered), p50_ms=round(statistics.median(ordered) / 1e6, 6),
                p95_ms=round(ordered[math.ceil(len(ordered) * .95) - 1] / 1e6, 6),
                mean_ms=round(statistics.fmean(ordered) / 1e6, 6))


def read_measurement(output, cases, mode, request, repeats, *, refresh=False, compact_retries=False):
    """Validate every loaded role before assigning a precision to its results."""
    if request not in ('preferred', *PRECISIONS) or not 0 <= repeats <= 50:
        raise ValueError('Invalid precision or repeat count')
    plans, cursor = read_plans(output, mode)
    *codes, runs, setup = struct.unpack_from('<4BIQ', output, cursor)
    cursor += 16
    if runs != repeats or not setup:
        raise ValueError('Unexpected timing metadata')
    active = {}
    for model, code in zip(MODELS, codes, strict=True):
        if model not in plans and not code:
            continue
        value = PRECISION_NAMES.get(code)
        allowed = ('fp16', 'fallback_float') if request == 'preferred' else (request,)
        if model not in plans or value not in allowed:
            raise ValueError('Unexpected engine precision')
        active[model] = value
    if compact_retries:
        receipt = struct.Struct('<4s64s5I8Q')
        if mode != 'extra' or len(output) < cursor + 68 + receipt.size:
            raise ValueError('Missing compact retry plan')
        (tag, sha, code, width, readout, limit, batch, plain, replay, rows, hits, rechecks, setup_ns,
         observed, reserved) = receipt.unpack_from(output, -receipt.size)
        if (tag != b'SCR2' or not re.fullmatch(b'[a-f0-9]{64}', sha) or sha.decode() in plans.values() or
                PRECISION_NAMES.get(code) != active['medium_recognizer'] or batch not in (8, 16, 32) or
                not (0 < limit <= readout <= width < 1024) or any(v % 8 for v in (limit, readout, width)) or
                batch * readout > 8192 or not 0 < setup_ns <= setup or rechecks > rows or
                not plain + replay <= rows - hits <= batch * (plain + replay)):
            raise ValueError('Invalid compact retry plan')
        compact = dict(plan_sha256=sha.decode(), precision=active['medium_recognizer'], input_width=width,
                       readout_width=readout, valid_limit=limit, batch=batch, plain=plain, replay=replay,
                       rows=rows, cache_hits=hits, rechecks=rechecks, setup_ms=setup_ns / 1e6,
                       observed_bytes=observed, replay_reservation_bytes=reserved)
        output = output[:-receipt.size]
    if output[-68:-64] != b'RUN1':
        raise ValueError('Missing engine activity counters')
    launches = {}
    for name, (plain, replay) in zip(MODELS, struct.iter_unpack('<QQ', output[-64:]), strict=True):
        if (name not in active and plain) or (active.get(name) != 'fp16' and replay):
            raise ValueError('Activity on an unavailable engine or replay path')
        if name in active:
            launches[name] = dict(plain=plain, replay=replay)
    info = dict(plans=plans, engine_precision=active, engine_launches=launches, setup_ms=setup / 1e6)
    if compact_retries:
        if any(compact[key] > launches['medium_recognizer'][key] for key in ('plain', 'replay')):
            raise ValueError('Inconsistent compact retry counters')
        info['compact_retries'] = compact
    end = len(output) - 68 - len(cases) * repeats * 16
    if end < cursor:
        raise ValueError('Missing timing payload')
    if repeats:
        pairs = list(struct.iter_unpack('<QQ', output[end:-68]))
        if any(not 0 < analysis <= document for analysis, document in pairs):
            raise ValueError('Invalid timing interval')
        def summarize(rows):
            return dict(analysis=latency(a for a, _ in rows), document=latency(d for _, d in rows))
        grouped, individual = {}, {}
        for i, case in enumerate(cases):
            sample = pairs[i * repeats:(i + 1) * repeats]
            group = getattr(case, 'case', case).group
            grouped.setdefault(group, []).extend(sample)
            individual[case.name] = dict(**summarize(sample), samples_ns=sample)
        info['timing'] = dict(runs_per_image=repeats, warmups_per_image=1, overall=summarize(pairs),
                              by_group={k: summarize(v) for k, v in grouped.items()}, cases=individual)
        if refresh and len(cases) > 1:
            # Target zero is also the worker's seed. Keep its measurements
            # in the complete series, separate from edits in the headline.
            info['timing']['changed'] = summarize(pairs[repeats:])
    return info, output[cursor:end]


def read_plans(output, mode):
    if mode not in ('medium', 'extra'):
        raise ValueError('Invalid model configuration')
    cursor = 8
    plans = {}
    for i, model in enumerate(MODELS):
        value = output[cursor:cursor + 64]
        cursor += 64
        if i < 2 or mode == 'extra':
            if not re.fullmatch(b'[a-f0-9]{64}', value):
                raise ValueError('Missing engine identity')
            plans[model] = value.decode('ascii')
        elif value != bytes(64):
            raise ValueError('Unexpected extra model')
    return plans, cursor


def timing_table(report):
    measured = [(run_label(key, r), r) for key, r in report['results'].items() if 'timing' in r]
    if not measured:
        return []
    refresh = report.get('suite') in REFRESH_SIZES
    runs = report['timing_runs']
    unit = 'read' if runs == 1 else 'reads'
    method = ('Before every measured refresh, the worker reads the original desktop in a new cache epoch. '
              'This initial read is untimed. ' if refresh else 'A fresh cache epoch forces OCR on every read. ')
    setup = ('Plan preparation ran in a separate process before timed setup. '
             if report.get('preparation') else 'Setup includes any requested plan preparation. ')
    summary = 'changed' if refresh and all('changed' in r['timing'] for _, r in measured) else 'overall'
    if summary == 'changed':
        method += 'The summary excludes the unchanged control, which appears in the per-edit table. '
    lines = ['## Timing', '',
             f"Each image gets one untimed reference read and {runs} measured {unit}. {method}"
             'Document time includes analysis and native decoding. '
             'Times exclude fixture upload, capture, rendering and presentation.',
             f'Times are wall-clock milliseconds. {setup}'
             'P95 is the nearest-rank 95th percentile.', '',
             '| Configuration | Setup | Samples | Analysis median | Analysis P95 | Document median | Document P95 |',
             '| --- | ---: | ---: | ---: | ---: | ---: | ---: |']
    for label, r in measured:
        t = r['timing'][summary]
        a, d = t['analysis'], t['document']
        lines.append(f"| {label} | {r['setup_ms']:.1f} | {a['samples']} | {a['p50_ms']:.3f} | {a['p95_ms']:.3f} | "
                     f"{d['p50_ms']:.3f} | {d['p95_ms']:.3f} |")
    lines.append('')
    named = report.get('suite') in NAMED_SUITES
    if refresh or named or report.get('suite') in ('screens', 'desktop', 'small-desktop'):
        group, column = ('case', 'Case') if named else ('resolution', 'Width × height')
        if refresh:
            group, column = 'edit', 'Edit'
        lines += [f'### Document latency by {group}', '',
                  f'| Configuration | {column} | Median (ms) | P95 (ms) |',
                  '| --- | --- | ---: | ---: |']
        for label, r in measured:
            for row in r['cases']:
                t = r['timing']['cases'][row['name']]['document']
                w, h = row['size']
                scenario = row['name'] if refresh or named else f'{w} × {h}'
                lines.append(f"| {label} | {scenario} | {t['p50_ms']:.3f} | {t['p95_ms']:.3f} |")
        lines.append('')
    return lines


def settings(report):
    lines = []
    if preparation := report.get('preparation'):
        lines += ['The following preparation processes checked or built the plans without receiving images.',
                  '', '| Configuration | Preparation (ms) |', '| --- | ---: |']
        for key, stats in preparation.items():
            lines.append(f"| {run_label(key, report['results'][key])} | {stats['wall_ms']:.1f} |")
        lines.append('')
    if report.get('compact_retries'):
        lines.append('Short retries used an extra compiled plan with the same Medium weights. '
                     'Its calls are included in the Medium totals. Rows include warmups and refresh seeds. '
                     'A recheck can use a cached full-width result.')
        lines += ['', '| Configuration | Short rows | Cache hits | Full-width rechecks | Extra setup (ms) | '
                  'Observed change in GPU use (MiB) | Replay budget (MiB) |', '| --- | ---: | ---: | ---: | ---: | ---: | ---: |']
        for key, run in report['results'].items():
            if stats := run.get('compact_retries'):
                lines.append(f"| {run_label(key, run)} | {stats['rows']} | {stats['cache_hits']} | {stats['rechecks']} | "
                             f"{stats['setup_ms']:.1f} | {stats['observed_bytes'] / 2**20:.1f} | "
                             f"{stats['replay_reservation_bytes'] / 2**20:.1f} |")
        lines += ['', 'Setup covers loading and binding the prepared plan. GPU usage comes from the '
                      'device-wide change in free memory during that step. The replay budget is reserved separately.', '']
    if report.get('precision') in ('fp32', 'tf32', 'compare'):
        lines += ['FP32 disables TF32. TF32 enabled allows TensorRT to choose TF32 tactics for eligible FLOAT '
                  'operations. FP16 uses the native half-precision graph with FLOAT inputs and outputs.']
    if report.get('replay') == 'off':
        lines.append('CUDA Graph replay was disabled in every worker.')
    elif report.get('timing_runs'):
        lines.append('FP16 uses normal CUDA Graph replay eligibility. FLOAT diagnostics run without replay.')
    return lines + [''] if lines else []


def build(run, exe, preset='msvc-prototype-dev'):
    shell = shutil.which('pwsh.exe') or 'powershell.exe'
    command = [shell, '-NoProfile', '-NonInteractive', '-ExecutionPolicy', 'Bypass', '-File',
               ROOT / 'tools' / 'build.ps1', '-Preset', preset, '-BuildDirectory', exe.parent,
               '-SkipTests', '-BenchmarkTarget', exe.stem]
    # Keep build output separate from OCR. No fixture path or reference goes
    # to the compiler, the OCR executable's command line, or a test runner.
    with (run / 'build.log').open('xb') as log:
        sp.run(command, cwd=ROOT, stdin=sp.DEVNULL, stdout=log, stderr=sp.STDOUT,
               check=True, creationflags=sp.CREATE_NO_WINDOW)


def probe(*command):
    return sp.check_output(command, cwd=ROOT, stderr=sp.DEVNULL, creationflags=sp.CREATE_NO_WINDOW,
                           text=True, timeout=20).strip()


def cpu_name():
    try:
        import winreg
        with winreg.OpenKey(winreg.HKEY_LOCAL_MACHINE, r'HARDWARE\DESCRIPTION\System\CentralProcessor\0') as key:
            return winreg.QueryValueEx(key, 'ProcessorNameString')[0].strip()
    except (ImportError, OSError):
        return platform.processor()


def provenance(exe, *, gpu=True):
    cache = (exe.parent / 'CMakeCache.txt').read_text(encoding='utf-8')
    def setting(key):
        value = re.search(r'^' + key + r':[^=]+=(.*)$', cache, re.M)
        return value[1].strip() if value else ''
    directory = Path(__file__).parent
    sources = [*directory.glob('accuracy_*.*'), directory / 'ocr_fixtures.py']
    if exe.stem == 'oku_read_ocr_accuracy':
        sources += list(directory.glob('ocr_*.*'))
    else:
        sources += [*directory.glob('rerender_*.*'), directory.parent / 'prototype' / 'rerender_fit.hpp']
    scripts = {p.name: digest(p) for p in sources if p.suffix in ('.py', '.cpp', '.hpp')}
    return dict(executable_sha256=digest(exe), tools_sha256=scripts, build=setting('CMAKE_BUILD_TYPE'),
                cuda_architectures=setting('CMAKE_CUDA_ARCHITECTURES'), tensorrt=Path(setting('OKUREAD_TENSORRT_DIR')).name,
                os=platform.platform(), cpu=cpu_name(), python=platform.python_version(), pillow=PIL.__version__,
                commit=probe('git', 'rev-parse', 'HEAD'), dirty=bool(probe('git', 'status', '--porcelain')),
                gpu_driver=probe('nvidia-smi', '--query-gpu=name,driver_version,pci.bus_id',
                                 '--format=csv,noheader').splitlines() if gpu else [], cuda_device=0 if gpu else None)


def run_worker(exe, mode, data, cases, prepare, evidence, *, precision='preferred', repeats=0, no_replay=False,
               refresh=False, profile_recognition=False, compact_retries=False):
    command = [exe, mode]
    if mode == 'known':
        command.append(str(repeats))
    else:
        command.extend([precision, str(repeats), 'off' if no_replay else 'default'])
        if refresh:
            command.append('--refresh')
        if profile_recognition:
            command.append('--profile-recognition')
        if compact_retries:
            command.append('--compact-retries')
    key = mode if precision == 'preferred' else f'{mode}_{precision}'
    if prepare and mode != 'known' and not compact_retries:
        command.append('--prepare-missing')
    # Run a fresh process per configuration. Exclude test overrides that could
    # enable experimental routing, emit private diagnostics or affect the device.
    env = {k: v for k, v in os.environ.items() if not k.upper().startswith('OKUREAD_TEST_')}
    env['OKUREAD_WORK_DIR'] = str(WORK)
    env.pop('NVIDIA_TF32_OVERRIDE', None)
    env.pop('OKUREAD_UI_IMAGES', None)
    env.pop('OKUREAD_OWNER_LATENCY_RUN', None)
    env.pop('OKUREAD_COMPACT_RETRIES', None)
    if prepare and compact_retries:
        if mode != 'extra':
            raise ValueError('Compact preparation requires all four models')
        # Exclude transient builder allocations from steady-state admission
        # and setup measurements. A failed preparation cannot fall back.
        start = time.perf_counter_ns()
        prepared = sp.run([exe, mode, precision, '0', 'off', '--compact-retries', '--prepare-only'],
                          cwd=exe.parent, env=env, input=b'', capture_output=True,
                          creationflags=sp.CREATE_NO_WINDOW, timeout=1800)
        evidence.setdefault('preparation', {})[key] = dict(exit_code=prepared.returncode,
                                                             wall_ms=(time.perf_counter_ns() - start) / 1e6)
        if prepared.returncode or prepared.stdout:
            raise RuntimeError('Compact plan preparation failed')
    done = sp.run(command, cwd=exe.parent, env=env, input=data, capture_output=True,
                  creationflags=sp.CREATE_NO_WINDOW, timeout=(1800 if prepare else 300) + 60 * repeats)
    evidence['worker_exit'][key] = done.returncode
    if done.returncode:
        failure = re.fullmatch(rb'snapshot_error=(\d+)', done.stderr.strip())
        if failure:
            evidence['snapshot_error_code'] = int(failure[1])
        if 20 <= done.returncode < 20 + len(cases):
            evidence['failed_case'] = cases[done.returncode - 20].name
        if compact_retries and done.returncode == 17:
            raise RuntimeError('Compact Medium plan unavailable. Check the GPU memory budget and '
                               'run with --prepare-missing for the requested precision.')
        raise RuntimeError('Worker failed')
    return done.stdout


def percent(rate):
    return 'n/a' if rate is None else f'{100 * rate:.2f}%'
