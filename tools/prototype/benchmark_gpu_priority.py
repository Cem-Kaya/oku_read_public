"""Numeric-only OCR priority experiment on a never-switched private desktop.

Uses a supplied PNG, no screen capture, games, physical input or product logs.
Each host has its own deadline/job and checks for input-desktop window leaks.
"""
import argparse
import hashlib
import json
import statistics
import subprocess as sp
from pathlib import Path
import uuid

ROOT = Path('Z:/Projects/OkuRead/local-work-data')
MODES = ('offline-latency', 'offline-latency-high', 'offline-latency-loaded', 'offline-latency-loaded-high')


def run(args):
    build, image = args.build_directory.resolve(), args.image.resolve()
    if not build.is_relative_to((ROOT / 'build').resolve()) or image.suffix.lower() != '.png' or not image.is_file():
        raise ValueError('Use the private build root and a supplied local PNG')
    result = ROOT / 'evidence' / ('gpu-priority-' + uuid.uuid4().hex)
    result.mkdir()
    summary = dict(completed=False, capture_used=False, images_saved=False, recognized_text_saved=False,
                   physical_input_sent=False, settings_changed=False, input_sha256=hashlib.sha256(image.read_bytes()).hexdigest(),
                   input_rect=args.rect, build_directory=str(build),
                   binary_sha256={name: hashlib.sha256((build / name).read_bytes()).hexdigest() for name in
                                  ('oku_read_image_diagnostic.exe', 'oku_read_desktop_host.exe')}, runs=[])
    reference = args.expected_fingerprint
    try:
        for round_index in range(args.rounds):
            # Balance ordering; do not measure two GPU workloads in parallel.
            order = MODES if round_index % 2 == 0 else tuple(reversed(MODES))
            for mode in order:
                evidence = result / (str(round_index) + '-' + mode)
                evidence.mkdir()
                process = sp.run([str(build / 'oku_read_desktop_host.exe'), str(evidence), '60000', mode,
                                  str(image), *map(str, args.rect), str(args.repeats)],
                                 stdout=sp.PIPE, stderr=sp.PIPE, timeout=70,
                                 creationflags=sp.CREATE_NO_WINDOW)
                # The diagnostic emits only numeric fields and content hashes.
                (evidence / 'output.log').write_bytes(process.stdout)
                (evidence / 'stderr.log').write_bytes(process.stderr)
                rows = [json.loads(line) for line in process.stdout.splitlines() if line.startswith(b'{')]
                host = next(row for row in rows if row.get('event') == 'host_result')
                policy = next(row for row in rows if row.get('event') == 'latency_gpu_policy')
                iterations = [row for row in rows if row.get('event') == 'latency_iteration']
                assert process.returncode == 0 and host['passed'] and host['desktop_destroyed']
                assert host['host_desktop_leaks'] == host['residual_processes'] == host['private_windows_after_exit'] == 0
                assert len(iterations) == args.repeats
                reference = reference or iterations[0]['content_sha256']
                assert all(row['complete'] and row['content_sha256'] == reference for row in iterations)
                assert policy['stream_priority'] == policy['greatest_priority' if mode.endswith('high') else 'least_priority']
                competitor = next(row for row in rows if row.get('event') == 'latency_competing_work')
                assert competitor['enabled'] == ('loaded' in mode)
                assert not competitor['enabled'] or competitor['completed_batches'] > 0
                entry = dict(mode=mode, round=round_index, evidence=str(evidence), priority=policy['stream_priority'],
                             warm_ocr_ms=[row['ocr_ms'] for row in iterations[1:]],
                             warm_total_ms=[row['total_ms'] for row in iterations[1:]],
                             words=iterations[0]['words'], drawn_words=iterations[0]['drawn_words'],
                             content_sha256=reference, competitor=competitor,
                             setup=next(row for row in rows if row.get('event') == 'latency_setup'),
                             runtime=next(row for row in rows if row.get('event') == 'latency_runtime_setup'))
                summary['runs'].append(entry)
                print(json.dumps(dict(event='gpu_priority_round', mode=mode, round=round_index,
                                      priority=entry['priority'], median_warm_ocr_ms=statistics.median(entry['warm_ocr_ms']),
                                      content_identical=True)), flush=True)
        summary['medians_ms'] = {mode: statistics.median(value for run in summary['runs'] if run['mode'] == mode
                                                        for value in run['warm_ocr_ms']) for mode in MODES}
        summary['completed'] = True
        return 0
    finally:
        try:
            gpu = sp.run(['nvidia-smi', '--query-gpu=name,driver_version', '--format=csv,noheader'],
                         capture_output=True, text=True, timeout=5, creationflags=sp.CREATE_NO_WINDOW)
            summary['gpu'] = gpu.stdout.strip()
        except (OSError, sp.SubprocessError):
            summary['gpu'] = None
        (result / 'result.json').write_text(json.dumps(summary, indent=2), encoding='utf-8')
        print(json.dumps(dict(evidence=str(result), completed=summary['completed'])), flush=True)


if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('--build-directory', required=True, type=Path)
    parser.add_argument('--image', required=True, type=Path)
    parser.add_argument('--rect', required=True, nargs=4, type=int)
    parser.add_argument('--rounds', type=int, choices=range(1, 5), default=3)
    parser.add_argument('--repeats', type=int, choices=range(3, 17), default=8)
    parser.add_argument('--expected-fingerprint')
    raise SystemExit(run(parser.parse_args()))
