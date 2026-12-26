"""Randomized complete-block comparison of locally built TensorRT SDK probes."""
import argparse
from contextlib import ExitStack
import hashlib
from itertools import permutations
import json
import os
from pathlib import Path
import random
import statistics
import subprocess
from tempfile import TemporaryDirectory

import compare_gpu
from compare_trt import PersistentTrt, pad_rec_to_width


def schedule(labels, repeats, rng):
    # All orders equally often, including both orientations for every pair.
    orders = list(permutations(labels)) * repeats
    rng.shuffle(orders)
    return orders


def summarize(rows, labels):
    result = {}
    for label in labels:
        timings = [ms for row in rows for ms in row[label]]
        ratios = [statistics.median(row[labels[0]]) / statistics.median(row[label]) for row in rows]
        result[label] = {
            "median_ms": statistics.median(timings),
            "p95_ms": compare_gpu.quantile(timings, .95),
            "paired_speedup": statistics.median(ratios),
            "speedup_iqr": [compare_gpu.quantile(ratios, q) for q in (.25, .75)],
            "wins_vs_first": sum(r > 1 for r in ratios),
        }
    return result


def run_case(args, rng, task, n, height, scratch):
    labels = [entry[0] for entry in args.probe]
    x = compare_gpu.generate(task, n)
    if task == "rec":
        x = pad_rec_to_width(x, 1024)
        expected = (n, 128, 18710)
    else:
        x = x[:, :, :height, :].copy()
        expected = (1, 1, height, 960)
    result = {"shape": list(x.shape), "input_sha256": hashlib.sha256(x).hexdigest(),
              "engines": {}, "agreement": {}, "blocks": []}
    workers = {}
    with ExitStack() as stack:
        for index, (label, folder, sdk) in enumerate(args.probe):
            folder = Path(folder).resolve(strict=True)
            binary = folder / "trt_sdk_probe.exe"
            mode = f"rec{n}" if task == "rec" and label in args.fixed else task
            plan = folder / (mode + ".plan")
            env = os.environ.copy()
            env["PATH"] = str(Path(sdk).resolve(strict=True) / "bin") + os.pathsep + env["PATH"]
            tmp = scratch / str(index)
            tmp.mkdir(exist_ok=True)
            worker = PersistentTrt(binary, folder, mode, x, tmp, env=env)
            stack.callback(worker.close)
            workers[label] = worker
            if worker.output_shape != expected:
                raise ValueError(f"{label}: expected {expected}, got {worker.output_shape}")
            result["engines"][label] = dict(worker.ready, mode=mode,
                plan_sha256=hashlib.sha256(plan.read_bytes()).hexdigest(),
                exe_sha256=hashlib.sha256(binary.read_bytes()).hexdigest())

        # Prepare all contexts before timing any variant. No copies in timed bursts.
        for worker in workers.values():
            worker.warmup(args.warmup)
        for order in schedule(labels, args.repeats, rng):
            row = {"order": order}
            for label in order:
                samples = workers[label].burst(args.burst)["ms"]
                compare_gpu.validate_samples(samples, args.burst, label)
                row[label] = samples
            result["blocks"].append(row)
        ref = workers[labels[0]].output_numpy()
        for label in labels[1:]:
            result["agreement"][label] = compare_gpu.compare_outputs(
                task, ref, workers[label].output_numpy(), expected, labels[0], label, min_agreement=0)
    result["stats"] = summarize(result["blocks"], labels)
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--probe", nargs=3, action="append", required=True,
                        metavar=("LABEL", "PROBE_AND_PLAN_DIR", "SDK_ROOT"))
    parser.add_argument("--fixed", action="append", default=[], help="Use rec1.plan and rec8.plan for this label")
    parser.add_argument("--recognition-only", action="store_true")
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--seed", type=int, required=True)
    parser.add_argument("--repeats", type=int, default=6)
    parser.add_argument("--burst", type=int, default=12)
    parser.add_argument("--warmup", type=int, default=40)
    args = parser.parse_args()
    labels = [p[0] for p in args.probe]
    if not 2 <= len(labels) <= 4 or len(set(labels)) != len(labels) or "order" in labels:
        parser.error("use 2 to 4 unique probe labels other than 'order'")
    if set(args.fixed) - set(labels) or not 1 <= args.burst <= 10000 or not 1 <= args.warmup <= 10000 or args.repeats < 1:
        parser.error("invalid probe label or timing count")
    args.out.mkdir(parents=True, exist_ok=False)
    rng = random.Random(args.seed)
    cases = [("det", 1, 544), ("det", 1, 960), ("rec", 1, 48), ("rec", 8, 48)]
    if args.recognition_only:
        cases = [case for case in cases if case[0] == "rec"]
    rng.shuffle(cases)
    info = dict(seed=args.seed, repeats=args.repeats, warmup=args.warmup, burst=args.burst, cases=cases,
                fixed=args.fixed, labels=labels, gpu=subprocess.check_output([
                    "nvidia-smi", "--query-gpu=name,driver_version", "--format=csv,noheader"], text=True).strip())
    (args.out / "run.json").write_text(json.dumps(info, indent=2), encoding="utf-8")
    rejected = []
    with TemporaryDirectory(dir=args.out) as tmp:
        for task, n, height in cases:
            name = f"{task}-b{n}-h{height}"
            result = run_case(args, rng, task, n, height, Path(tmp))
            (args.out / (name + ".json")).write_text(json.dumps(result, indent=2), encoding="utf-8")
            for label, stat in result["stats"].items():
                agreement = result["agreement"].get(label, {}).get("decision_agreement", 1)
                if agreement < (1.0 if task == "rec" else .99):
                    rejected.append((name, label))
                print(name, label, stat, "agreement", agreement, flush=True)
    if rejected:
        raise SystemExit(f"OCR decision mismatches: {rejected}")


if __name__ == "__main__":
    main()
