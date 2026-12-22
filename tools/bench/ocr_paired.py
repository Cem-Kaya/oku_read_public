"""Alternate two already-built, window-free OCR workers on the same inputs and TensorRT plans."""
import argparse
import concurrent.futures
from contextlib import contextmanager
from datetime import datetime, timezone
import hashlib
import json
import math
import os
from pathlib import Path
import statistics
import struct
import subprocess
import threading
import uuid

from accuracy_cases import REFRESH_SIZES, suite
from accuracy_hard import require_user_cases
from accuracy_common import NAMED_SUITES, WORK, digest, latency, provenance
from ocr_accuracy import EXE, decode, fixtures
from ocr_fixtures import local_file, supplied

ARMS = ('reference', 'candidate')
HEADER = 280  # ORS2, count, SHA-256 and precision per role, repetitions and setup time
MAX_UNITS = 524288


class PairedError(ValueError):
    """Only constant, non-sensitive diagnostic messages may cross this boundary."""


def utc():
    return datetime.now(timezone.utc).isoformat()


def gpu_sample(line):
    stamp, bus, load, mhz, free, total = (col.strip() for col in line.split(','))
    item = dict(sampled_utc=utc(), driver_time=stamp, pci_bus=bus, busy_percent=int(load), clock_mhz=int(mhz),
                free_mib=int(free), total_mib=int(total))
    if (not stamp or not bus or not 0 <= item['busy_percent'] <= 100 or item['clock_mhz'] < 0
            or not 0 <= item['free_mib'] <= item['total_mib'] or not item['total_mib']):
        raise PairedError('Invalid GPU counters')
    return item


@contextmanager
def monitor(report):
    # Device-wide samples include benchmark load. Do not inspect any other process.
    samples = report['gpu_samples'] = []
    args = ['nvidia-smi', '--query-gpu=timestamp,pci.bus_id,utilization.gpu,clocks.gr,memory.free,memory.total',
            '--format=csv,noheader,nounits']
    flags = subprocess.CREATE_NO_WINDOW
    initial = subprocess.check_output(args, creationflags=flags, timeout=15, text=True).strip().splitlines()
    if len(initial) != 1:
        raise PairedError('Paired measurements require one unambiguous NVIDIA adapter')
    samples.append(gpu_sample(initial[0]))
    # Both workers admit up to 1536 MiB each. Leave room for driver allocations.
    if samples[0]['free_mib'] < 3584:
        raise PairedError('Insufficient free memory for two resident workers')
    with subprocess.Popen(args + ['--loop-ms=250'], creationflags=flags, stdout=subprocess.PIPE,
                          stderr=subprocess.DEVNULL, text=True) as poller:
        def sample():
            for line in poller.stdout:
                try:
                    samples.append(gpu_sample(line))
                except ValueError:
                    report['dropped_gpu_samples'] = report.get('dropped_gpu_samples', 0) + 1

        thread = threading.Thread(target=sample, daemon=True)
        thread.start()
        try:
            yield
            if poller.poll() is not None or len(samples) < 2:
                raise PairedError('GPU monitoring stopped during the benchmark')
        finally:
            if poller.poll() is None:
                poller.terminate()
            poller.wait(timeout=10)
            thread.join(timeout=10)


def exchange(worker, payload, *, index=None):
    worker.stdin.write(payload)
    worker.stdin.flush()
    size = HEADER if index is None else 28
    record = worker.stdout.read(size)
    if len(record) != size:
        raise PairedError('Incomplete worker response')
    if index is None:
        if record[:8] != b'ORS2' + payload[4:8] or record[264:268] != bytes([2]) * 4:
            raise PairedError('Expected the four native FP16 plans')
        return record
    seq, *_, units = struct.unpack('<7I', record)
    if seq != index or units > MAX_UNITS:
        raise PairedError('Invalid paired document header')
    document = worker.stdout.read(2 * units)
    if len(document) != 2 * units:
        raise PairedError('Truncated document')
    return record + document


def order(round_index, frame_index, reverse=False):
    return ARMS[::-1] if (round_index + frame_index + int(reverse)) % 2 else ARMS


def paired_stats(pairs):
    """One observation per paired input. Preserve both the first-worker strata and the upper tail."""
    if not pairs:
        raise PairedError('No paired reads')
    times = {arm: [statistics.median(p[arm]) for p in pairs] for arm in ARMS}
    if any(v <= 0 for arm in ARMS for v in times[arm]):
        raise PairedError('Expected positive latencies in both arms')
    ratios = [a / b for a, b in zip(times['reference'], times['candidate'], strict=True)]

    def ratio_summary(values):
        ordered = sorted(values)
        return dict(count=len(values), wins=sum(v > 1 for v in values), median=statistics.median(values),
                    p10=ordered[math.ceil(.1 * len(values)) - 1], p90=ordered[math.ceil(.9 * len(values)) - 1])

    result = dict(speedup=ratio_summary(ratios), first={}, latency={})
    for arm in ARMS:
        result['latency'][arm] = latency(x for p in pairs for x in p[arm])
        subset = [v for row, v in zip(pairs, ratios, strict=True) if row['first'] == arm]
        if subset:
            result['first'][arm] = ratio_summary(subset)
    return result


def split_frames(payload, count):
    data = memoryview(payload)
    offset = 8
    for _ in range(count):
        w, h = struct.unpack_from('<II', data, offset)
        end = offset + 8 + 4 * w * h
        if end > len(data):
            raise PairedError('Missing pixels')
        yield data[offset:end]
        offset = end
    if offset != len(data):
        raise PairedError('Unexpected frame data')


def run_round(result, programs, cases, payload, round_index, repeats, refresh, reverse, profile, identities):
    """Keep both contexts resident but block after every read, including each per-case warm-up."""
    env = {k: v for k, v in os.environ.items() if not k.upper().startswith('OKUREAD_TEST_')}
    for key in ('NVIDIA_TF32_OVERRIDE', 'OKUREAD_UI_IMAGES', 'OKUREAD_OWNER_LATENCY_RUN', 'OKUREAD_COMPACT_RETRIES'):
        env.pop(key, None)
    env['OKUREAD_WORK_DIR'] = str(WORK)
    workers, packets = {}, {}
    data = dict(round=round_index, first=order(round_index, 0, reverse)[0], started=utc(), exits={}, pairs=[])
    result['rounds'].append(data)
    executor = concurrent.futures.ThreadPoolExecutor(max_workers=1)

    def request(worker, payload, index=None):
        return executor.submit(exchange, worker, payload, index=index).result(timeout=180)

    try:
        for arm in order(round_index, 0, reverse):
            exe = programs[arm]
            args = [exe, 'extra', 'fp16', str(repeats), 'default']
            if refresh:
                args.append('--refresh')
            if profile:
                args.append('--profile-recognition')
            worker = workers[arm] = subprocess.Popen(args, cwd=exe.parent, env=env, stdin=subprocess.PIPE,
                                                     stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
                                                     creationflags=subprocess.CREATE_NO_WINDOW)
            packets[arm] = bytearray(request(worker, payload[:8]))
        if packets['reference'][:272] != packets['candidate'][:272]:
            raise PairedError('Model plans or worker settings differ')
        for index, frame in enumerate(split_frames(payload, len(cases))):
            if result['gpu_samples'][-1]['free_mib'] < 512:
                raise PairedError('Free GPU memory dropped below the benchmark reserve')
            turn = order(round_index, index, reverse)
            pair = dict(index=index, first=turn[0], start=utc())
            reads = {}
            for arm in turn:
                reads[arm] = request(workers[arm], frame, index)
                # Check exact repeatability within an arm in memory only.
                key = (arm, index)
                signature = hashlib.sha256(reads[arm]).digest()
                if identities.setdefault(key, signature) != signature:
                    raise PairedError('The same worker returned different documents across rounds')
                packets[arm].extend(reads[arm])
            pair.update(end=utc(), document_equal=reads['reference'][28:] == reads['candidate'][28:])
            data['pairs'].append(pair)
        for arm, worker in workers.items():
            worker.stdin.close()
            # The final record is length checked by the normal accuracy decoder.
            trailer = executor.submit(worker.stdout.read, 2 * 1024**2 + 1).result(timeout=90)
            if len(trailer) > 2 * 1024**2 or worker.wait(timeout=30):
                raise PairedError('Invalid final record or worker exit')
            measure = decode(bytes(packets[arm]) + trailer, cases, 'extra', 'fp16', repeats,
                             refresh=refresh, profile_recognition=profile)
            if result.setdefault('plans', measure['plans']) != measure['plans']:
                raise PairedError('Model plans changed between rounds')
            metrics = measure['overall']
            if arm not in result['accuracy']:
                result['accuracy'][arm] = metrics
            if metrics != result['accuracy'][arm]:
                raise PairedError('Accuracy changed during paired timing')
            data[arm] = {k: measure[k] for k in ('engine_launches', 'setup_ms', 'verified_refreshes') if k in measure}
            for case, pair in zip(cases, data['pairs'], strict=True):
                values = measure['timing']['cases'][case.name]['samples_ns']
                pair[arm] = [v[1] for v in values]
                if profile:
                    pair[arm + '_inference'] = measure['recognition_profile']['cases'][case.name]['samples']
                if refresh:
                    pair[arm + '_calls'] = measure['refresh_calls'][case.name]
    finally:
        for arm, worker in workers.items():
            if worker.poll() is None:
                worker.kill()
            data['exits'][arm] = worker.wait(timeout=30)
            if not worker.stdin.closed:
                try:
                    worker.stdin.close()
                except BrokenPipeError:
                    pass
            worker.stdout.close()
        executor.shutdown()
        data['ended'] = utc()


def compare(result, programs, cases, rounds, repeats, *, refresh=False, reverse=False, profile=False):
    payload, identity = fixtures(cases)
    result.update(corpus_sha256=identity, frames=len(cases), rounds=[], accuracy={}, profile=profile,
                  repeats=repeats, refresh=refresh, reversed=reverse,
                  executable_sha256={k: digest(p) for k, p in programs.items()})
    identities = {}
    with monitor(result):
        for i in range(rounds):
            if result['gpu_samples'][-1]['free_mib'] < 3584:
                raise PairedError('Insufficient free memory to start a new pair of workers')
            run_round(result, programs, cases, payload, i, repeats, refresh, reverse, profile, identities)
            print(f'{i + 1}/{rounds} paired rounds', flush=True)
    if result['executable_sha256'] != {k: digest(p) for k, p in programs.items()}:
        raise PairedError('Benchmark executable changed during the run')
    pairs = [p for r in result['rounds'] for p in r['pairs']]
    result['all'] = paired_stats(pairs)
    subset = [p for p in pairs if p['index'] or not refresh]
    result['headline'] = paired_stats(subset)
    result['per_frame'] = [paired_stats([r['pairs'][i] for r in result['rounds']]) for i in range(len(cases))]
    result['complete'] = True


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--reference', type=Path, required=True, help='Earlier trusted OCR benchmark executable under .work')
    parser.add_argument('--candidate', type=Path, default=EXE, help='Trusted candidate OCR benchmark build under .work')
    source = parser.add_mutually_exclusive_group()
    source.add_argument('--suite', default='desktop',
                        choices=('core', 'expanded', 'expanded-220', 'expanded-192', 'screens', 'desktop', 'small-desktop',
                                 *NAMED_SUITES, *REFRESH_SIZES))
    source.add_argument('--manifest', type=Path, help='Private local reference set under .work')
    parser.add_argument('--rounds', type=int, default=4, help='Even number of paired rounds (2 to 30)')
    parser.add_argument('--timing-runs', type=int, default=3, help='Timed reads per input per worker (1 to 50)')
    parser.add_argument('--profile-recognition', action='store_true')
    parser.add_argument('--reverse', action='store_true', help='Start with the candidate')
    args = parser.parse_args()
    if not 2 <= args.rounds <= 30 or args.rounds % 2 or not 1 <= args.timing_runs <= 50:
        parser.error('Use an even round count in 2..30 and 1..50 timed reads')
    require_user_cases(parser, args.suite)
    programs = dict(reference=local_file(args.reference, WORK, 256 * 1024**2),
                    candidate=local_file(args.candidate, WORK, 256 * 1024**2))
    if any(p.name != EXE.name for p in programs.values()):
        parser.error('Choose two trusted builds of the standalone OCR benchmark')
    destination = WORK / 'evidence' / ('ocr-paired-' + uuid.uuid4().hex)
    destination.mkdir(parents=True)
    print(f'Evidence in {destination}', flush=True)
    result = dict(benchmark='ocr-paired', schema=1, started=utc(), complete=False, capture_used=False,
                  images_saved=False, recognized_text_saved=False, suite='local' if args.manifest else args.suite)
    try:
        result['environment'] = provenance(programs['candidate'])
        cases = list(supplied(args.manifest, WORK) if args.manifest else suite(args.suite))
        compare(result, programs, cases, args.rounds, args.timing_runs, refresh=result['suite'] in REFRESH_SIZES,
                reverse=args.reverse, profile=args.profile_recognition)
        print(json.dumps(result['headline'], indent=2))
    except Exception as error:
        # Do not print worker payloads, private labels or paths.
        result.update(complete=False, failure=type(error).__name__)
        if isinstance(error, PairedError):
            result['reason'] = str(error)
        raise SystemExit(f"Paired benchmark failed ({result.get('reason', result['failure'])}). See the retained results.") from None
    finally:
        result['ended'] = utc()
        (destination / 'results.json').write_text(json.dumps(result, indent=2), encoding='utf8')


if __name__ == '__main__':
    main()
