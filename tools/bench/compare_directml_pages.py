"""Randomized adjacent A/B blocks for the Windows offscreen DirectML OCR pipeline."""
from __future__ import annotations

import argparse
import contextlib
import hashlib
import json
from pathlib import Path
import random
import statistics
import subprocess
import sys
import uuid


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--exe", type=Path, required=True)
    parser.add_argument("--baseline", type=Path, help="Compare two builds instead of serial vs batched.")
    parser.add_argument("--baseline-budget", type=int, help="Compare a different memory budget against the default.")
    parser.add_argument("--blocks", type=int, default=8)
    parser.add_argument("--seed", type=int, default=random.SystemRandom().randrange(2**32))
    parser.add_argument("--burst", type=int, default=3)
    args = parser.parse_args()
    if args.baseline_budget is not None and (args.baseline or not 512 <= args.baseline_budget <= 8192):
        parser.error("Use either --baseline or --baseline-budget (512 to 8192 MiB).")
    if args.blocks < 4 or args.blocks % 2 or args.burst < 1:
        parser.error("Use an even number of blocks (at least four) and a positive burst.")
    out = Path(".work/evidence") / ("dml-page-ab-" + uuid.uuid4().hex)
    out.mkdir(parents=True)
    print(out, flush=True)
    root = Path(__file__).resolve().parents[2]
    subprocess.run([sys.executable, "-B", root / "tools/linux/bench_vulkan_ocr.py",
                    "--export-fixtures", out, "--suite", "screens"], check=True)
    fixture = next(row for row in json.loads((out / "index.json").read_text(encoding="utf-8"))
                   if (row["width"], row["height"]) == (1920, 1080))
    request = f"page 1920 1080 {out / fixture['file']}\n".encode()
    randomizer = random.Random(args.seed)
    orders = ["AB", "BA"] * (args.blocks // 2)
    randomizer.shuffle(orders)
    exes = {"A": args.baseline or args.exe, "B": args.exe}
    result = dict(seed=args.seed, orders=orders, fixture=fixture["name"],
                  hashes={k: hashlib.sha256(v.read_bytes()).hexdigest() for k, v in exes.items()},
                  serial_baseline=not (args.baseline or args.baseline_budget), baseline_budget=args.baseline_budget, warmup={}, blocks=[])
    devices = set()
    documents = set()
    save = out / "results.json"
    with contextlib.ExitStack() as opened:
        workers = {}
        for key in orders[0]:
            command = [exes[key], "--batch", "-", "--scale", "2", "--emit-decoded"]
            if key == "A" and not args.baseline:
                command.extend(["--budget-mib", str(args.baseline_budget)] if args.baseline_budget else ["--serial"])
            log = opened.enter_context((out / f"{key}.log").open("wb"))
            worker = opened.enter_context(subprocess.Popen(command, stdin=subprocess.PIPE,
                                          stdout=subprocess.PIPE, stderr=log,
                                          creationflags=subprocess.CREATE_NO_WINDOW))
            workers[key] = worker

        def sample(key):
            worker = workers[key]
            worker.stdin.write(request)
            worker.stdin.flush()
            line = worker.stdout.readline()
            if not line:
                raise RuntimeError(f"Worker {key} exited, see {out}")
            row = json.loads(line)
            text = " ".join(row.pop("oan1_document").split())
            if not text:
                raise ValueError("Empty Read document")
            devices.add(row["compute_device"])
            if len(devices) != 1:
                raise RuntimeError("Both workers must use the same adapter")
            documents.add(text)
            sample = {k: row[k] for k in ("timing", "words", "det_batches", "rec_batches", "compute_device")}
            sample["resident_bytes"] = row.get("resident_bytes")
            return sample

        for key in orders[0]:
            result["warmup"][key] = [sample(key) for _ in range(4)]
            print(key, "ready", {k: v for k, v in result["warmup"][key][-1].items() if k != "timing"}, flush=True)
        for order in orders:
            pairs = {key: [sample(key) for _ in range(args.burst)] for key in order}
            medians = {key: statistics.median(r["timing"]["total_ms"] for r in rows)
                       for key, rows in pairs.items()}
            ratio = medians["A"] / medians["B"]
            result["blocks"].append(dict(order=order, samples=pairs, speedup=ratio))
            save.write_text(json.dumps(result, indent=2), encoding="utf-8")
            print(order, round(ratio, 3), flush=True)
        for worker in workers.values():
            worker.stdin.close()
            if worker.wait(30) != 0:
                raise RuntimeError("Offscreen worker failed to shut down")
    rates = [r["speedup"] for r in result["blocks"]]
    summary = dict(median=statistics.median(rates), quartiles=statistics.quantiles(rates, method="inclusive"),
                   matching_words=len(documents) == 1)
    summary["median_by_order"] = {
        order: statistics.median(b["speedup"] for b in result["blocks"] if b["order"] == order)
        for order in ("AB", "BA")
    }
    result["summary"] = summary
    save.write_text(json.dumps(result, indent=2), encoding="utf-8")
    print(summary)
    if not summary["matching_words"]:
        raise RuntimeError("Normalized Read documents differed")


if __name__ == "__main__":
    main()
