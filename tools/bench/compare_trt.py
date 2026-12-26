"""Opt-in Windows randomized A/B microbenchmark: TensorRT (cached OkuRead Engine) vs DirectML.

No app, UI, capture, downloads, engine rebuilds, or runtime dependency.
Uses randomized balanced AB/BA paired blocks with recorded seed and raw run order
to mitigate concurrent GPU usage, reporting relative paired speedups and spread.
"""
import argparse
from collections import Counter
import hashlib
import itertools
import json
from pathlib import Path
import random
import statistics
import subprocess
import sys
from time import perf_counter
import uuid

import numpy as np
import onnx
import onnxruntime as ort
from onnxruntime.transformers.float16 import convert_float_to_float16

# Reuse tensor generation, decisions, and separate-mode DirectML helper from compare_gpu.py.
sys.path.insert(0, str(Path(__file__).resolve().parent))
import compare_gpu


def pad_rec_to_width(x, target_width):
    """Right-pad a (N, 3, 48, W) rec tensor to target_width with zeros."""
    n, c, h, w = x.shape
    if w == target_width:
        return np.ascontiguousarray(x, dtype=np.float32)
    if w > target_width:
        raise ValueError(f"Cannot pad width {w} to smaller target {target_width}")
    padded = np.zeros((n, c, h, target_width), dtype=np.float32)
    padded[:, :, :, :w] = x
    return padded


def build_balanced_block_schedule(blocks, rng):
    """Return a randomly shuffled balanced list of 'AB' (trt,dml) and 'BA' (dml,trt) orientations."""
    if blocks < 6 or blocks % 2 != 0:
        raise ValueError(f"blocks must be an even integer >= 6, got {blocks}")
    half = blocks // 2
    schedule = ["AB"] * half + ["BA"] * half
    rng.shuffle(schedule)
    return schedule


def quantile(values, q):
    """Linear-interpolated quantile over a non-empty list of floats."""
    s = sorted(values)
    if len(s) == 1:
        return s[0]
    pos = (len(s) - 1) * q
    lo = int(pos)
    hi = min(lo + 1, len(s) - 1)
    frac = pos - lo
    return s[lo] * (1.0 - frac) + s[hi] * frac


# gpu::class_scores: an FP16 recognizer plan returns the best class, its probability and the
# probability of a space for each timestep, instead of one probability per class.
CLASS_SCORES = 3


def class_scores(raw):
    """Reduce a full recognizer output the way the plan's class head does. The last class is the space."""
    return np.stack([raw.argmax(axis=-1), raw.max(axis=-1), raw[..., -1]], axis=-1).astype(np.float32)


def class_decisions(scores):
    """compare_gpu.decisions for outputs that are already reduced to class scores."""
    return [[k for k, _ in itertools.groupby(row.astype(int).tolist()) if k] for row in scores[..., 0]]


def compare_outputs(task, trt_raw, dml_raw, prefix_steps=None):
    """Compare raw outputs and compare_gpu.decisions between TRT and DML."""
    if not np.isfinite(trt_raw).all():
        raise ValueError("Non-finite TensorRT output")
    if not np.isfinite(dml_raw).all():
        raise ValueError("Non-finite DirectML output")
    if prefix_steps is not None and task == "rec":
        trt_cmp = trt_raw[:, :prefix_steps, :]
        dml_cmp = dml_raw[:, :prefix_steps, :]
    else:
        trt_cmp = trt_raw
        dml_cmp = dml_raw
    compact = task == "rec" and trt_cmp.shape[-1] == CLASS_SCORES
    if compact:
        dml_cmp = class_scores(dml_cmp)
    if trt_cmp.shape != dml_cmp.shape:
        raise ValueError(f"Output shape mismatch: TRT {trt_cmp.shape} vs DML {dml_cmp.shape}")
    if compact:
        dec_trt, dec_dml = class_decisions(trt_cmp), class_decisions(dml_cmp)
    else:
        dec_trt = compare_gpu.decisions(task, trt_cmp)
        dec_dml = compare_gpu.decisions(task, dml_cmp)
    if task == "det":
        agreement = float(np.count_nonzero(dec_trt & dec_dml) / max(1, np.count_nonzero(dec_trt | dec_dml)))
    else:
        agreement = float(sum(a == b for a, b in zip(dec_trt, dec_dml)) / len(dec_trt))
    # A class number is a decision, not a quantity: only the probabilities have a distance.
    diff = np.abs(trt_cmp - dml_cmp)[..., 1 if compact else 0:]
    return {
        "decision_agreement": agreement,
        "max_abs_diff": float(diff.max()),
        "mean_abs_diff": float(diff.mean()),
        "compared_shape": list(trt_cmp.shape),
    }


class PersistentDml:
    """Persistent DirectML runner matching compare_gpu.run_dml session setup."""

    def __init__(self, model_bytes, precision, x, profile_prefix):
        if precision == "fp16":
            model_bytes = convert_float_to_float16(
                onnx.load_model_from_string(model_bytes), keep_io_types=True
            ).SerializeToString()
        elif precision != "fp32":
            raise ValueError(f"Unsupported DML precision: {precision}")

        options = ort.SessionOptions()
        options.enable_mem_pattern = False
        options.execution_mode = ort.ExecutionMode.ORT_SEQUENTIAL
        options.intra_op_num_threads = 1
        options.add_session_config_entry("session.disable_cpu_ep_fallback", "1")
        options.enable_profiling = True
        options.profile_file_prefix = str(profile_prefix)
        for dim, value in zip(
            onnx.load_model_from_string(model_bytes).graph.input[0].type.tensor_type.shape.dim, x.shape
        ):
            if dim.dim_param:
                options.add_free_dimension_override_by_name(dim.dim_param, value)

        self.session = ort.InferenceSession(
            model_bytes, options, providers=[("DmlExecutionProvider", {"device_id": 0})]
        )
        self.session.disable_fallback()
        if self.session.get_providers()[0] != "DmlExecutionProvider":
            raise RuntimeError("DirectML provider not selected")

        self.binding = self.session.io_binding()
        self.device_input = ort.OrtValue.ortvalue_from_numpy(np.ascontiguousarray(x, dtype=np.float32), "dml", 0)
        self.binding.bind_ortvalue_input(self.session.get_inputs()[0].name, self.device_input)
        self.binding.bind_output(self.session.get_outputs()[0].name, "dml", 0)
        self.binding.synchronize_inputs()
        self.session.run_with_iobinding(self.binding)
        self.binding.synchronize_outputs()

        profile_path = Path(self.session.end_profiling())
        profile = json.loads(profile_path.read_text(encoding="utf-8"))
        providers = Counter(e["args"].get("provider") for e in profile if e["cat"] == "Node")
        if set(providers) != {"DmlExecutionProvider"}:
            raise RuntimeError(f"Unexpected execution providers {providers}")
        self.providers = dict(providers)
        self.precision = precision
        self.input_shape = list(x.shape)

    def warmup(self, count):
        for _ in range(count):
            self.session.run_with_iobinding(self.binding)
            self.binding.synchronize_outputs()

    def burst(self, count):
        samples = []
        for _ in range(count):
            start = perf_counter()
            self.session.run_with_iobinding(self.binding)
            self.binding.synchronize_outputs()
            samples.append(1000.0 * (perf_counter() - start))
        return samples

    def output_numpy(self):
        output, = self.binding.get_outputs()
        if output.device_name().lower() != "dml":
            raise RuntimeError("DirectML output not device-bound")
        return output.numpy()

    def close(self):
        self.binding = None
        self.device_input = None
        self.session = None


class PersistentTrt:
    """Persistent TensorRT child process using oku_read_tensorrt_inference --burst."""

    def __init__(self, exe, data_root, task, x, work_dir, *, env=None):
        n, c, h, w = x.shape
        if c != 3:
            raise ValueError(f"Expected 3 channels, got {c}")
        self.input_file = work_dir / "trt_input.bin"
        self.output_file = work_dir / "trt_output.bin"
        self.input_file.write_bytes(np.ascontiguousarray(x, dtype=np.float32).tobytes())

        cmd = [
            str(exe),
            str(data_root),
            task,
            str(n),
            str(h),
            str(w),
            "--burst",
            "--input",
            str(self.input_file),
            "--output",
            str(self.output_file),
        ]
        self.proc = subprocess.Popen(
            cmd,
            env=env,
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            bufsize=1,
        )
        self.ready = self._read_json("ready")
        self.output_shape = tuple(self.ready["output_shape"])

    def _read_json(self, expected_event):
        line = self.proc.stdout.readline()
        if not line:
            err = self.proc.stderr.read()
            code = self.proc.wait()
            raise RuntimeError(f"TRT process exited unexpectedly (code={code}): {err}")
        msg = json.loads(line)
        if msg.get("event") != expected_event:
            raise RuntimeError(f"Expected TRT event '{expected_event}', got {msg}")
        return msg

    def warmup(self, count):
        self.proc.stdin.write(f"WARMUP {count}\n")
        self.proc.stdin.flush()
        return self._read_json("warmup")

    def burst(self, count):
        self.proc.stdin.write(f"BURST {count}\n")
        self.proc.stdin.flush()
        return self._read_json("burst")

    def output_numpy(self):
        self.proc.stdin.write("DUMP\n")
        self.proc.stdin.flush()
        self._read_json("dump")
        raw = np.frombuffer(self.output_file.read_bytes(), dtype=np.float32).reshape(self.output_shape).copy()
        return raw

    def close(self, keep_tensors=False):
        stderr_text = ""
        if self.proc is not None:
            try:
                if self.proc.poll() is None:
                    self.proc.stdin.write("QUIT\n")
                    self.proc.stdin.flush()
                    self._read_json("quit")
            except Exception:
                self.proc.kill()
            finally:
                try:
                    stderr_text = self.proc.stderr.read()
                except Exception:
                    pass
                self.proc.wait(timeout=30)
                self.proc = None
        if not keep_tensors:
            for p in (self.input_file, self.output_file):
                if p.exists():
                    p.unlink()
        return stderr_text


def run_trt_oneshot(exe, data_root, task, x, iters, folder):
    n, _, h, w = x.shape
    proc = subprocess.run(
        [str(exe), str(data_root), task, str(n), str(h), str(w), "--iters", str(iters)],
        input=np.ascontiguousarray(x, dtype=np.float32).tobytes(),
        capture_output=True,
        timeout=180,
    )
    (folder / "trt.log").write_bytes(proc.stderr)
    proc.check_returncode()
    lines = proc.stderr.decode(errors="replace").splitlines()
    meta = {}
    samples = []
    for line in lines:
        if line.startswith("ms="):
            samples.append(float(line[3:]))
        elif "=" in line:
            k, v = line.split("=", 1)
            meta[k] = v
    out_shape = tuple(json.loads(meta["output_shape"]))
    raw = np.frombuffer(proc.stdout, dtype=np.float32).reshape(out_shape).copy()
    meta["replay_stats"] = json.loads(meta["replay_stats"])
    return samples, raw, meta


def summarize_paired_speedups(block_records):
    """Compute relative paired speedup stats (DML_median / TRT_median)."""
    speedups = [b["paired_speedup_trt_over_dml"] for b in block_records]
    ab_speedups = [b["paired_speedup_trt_over_dml"] for b in block_records if b["orientation"] == "AB"]
    ba_speedups = [b["paired_speedup_trt_over_dml"] for b in block_records if b["orientation"] == "BA"]
    q25 = quantile(speedups, 0.25)
    q75 = quantile(speedups, 0.75)
    return {
        "blocks": len(block_records),
        "median_paired_speedup_trt_over_dml": statistics.median(speedups),
        "q25_paired_speedup_trt_over_dml": q25,
        "q75_paired_speedup_trt_over_dml": q75,
        "iqr_paired_speedup_trt_over_dml": q75 - q25,
        "min_paired_speedup_trt_over_dml": min(speedups),
        "max_paired_speedup_trt_over_dml": max(speedups),
        "ab_median_speedup": statistics.median(ab_speedups),
        "ba_median_speedup": statistics.median(ba_speedups),
        "all_paired_speedups": speedups,
    }


def run_case_persistent(
    case_name,
    task,
    trt_x,
    dml_x,
    dml_precision,
    model_bytes,
    model_sha256,
    exe,
    data_root,
    blocks,
    warmup,
    burst,
    rng,
    case_dir,
    fp32_ref_raw,
    prefix_steps=None,
    note="",
):
    case_dir.mkdir(parents=True, exist_ok=True)
    schedule = build_balanced_block_schedule(blocks, rng)
    raw_run_order = []
    for idx, orient in enumerate(schedule):
        first, second = ("trt", "dml") if orient == "AB" else ("dml", "trt")
        raw_run_order.append({"block": idx, "orientation": orient, "order": [first, second]})

    trt = PersistentTrt(exe, data_root, task, trt_x, case_dir)
    dml = None
    try:
        dml = PersistentDml(model_bytes, dml_precision, dml_x, case_dir / "dml_profile")

        trt_warm = trt.warmup(warmup)
        dml.warmup(warmup)

        warm_stats = trt_warm["replay_stats"]
        if warm_stats["captures"] < 1 or warm_stats["refused"] != 0:
            raise RuntimeError(f"TRT CUDA graph replay did not engage cleanly during warmup: {warm_stats}")

        block_records = []
        prev_stats = dict(warm_stats)

        for idx, orient in enumerate(schedule):
            order = ("trt", "dml") if orient == "AB" else ("dml", "trt")
            burst_data = {}
            burst_stats = None
            for backend in order:
                if backend == "trt":
                    resp = trt.burst(burst)
                    times = resp["ms"]
                    burst_stats = resp["replay_stats"]
                else:
                    times = dml.burst(burst)
                if len(times) != burst:
                    raise RuntimeError(f"Expected {burst} samples from {backend}, got {len(times)}")
                burst_data[backend] = {
                    "all_ms": times,
                    "median_ms": statistics.median(times),
                    "first_call_ms": times[0],
                    "rest_median_ms": statistics.median(times[1:]) if len(times) > 1 else times[0],
                }

            replays_delta = burst_stats["replays"] - prev_stats["replays"]
            plain_delta = burst_stats["plain"] - prev_stats["plain"]
            refused_delta = burst_stats["refused"] - prev_stats["refused"]
            if replays_delta != burst or plain_delta != 0 or refused_delta != 0:
                raise RuntimeError(
                    f"TRT timed burst did not execute purely via CUDA graph replay: "
                    f"replays_delta={replays_delta}, plain_delta={plain_delta}, refused_delta={refused_delta}"
                )
            prev_stats = dict(burst_stats)

            trt_med = burst_data["trt"]["median_ms"]
            dml_med = burst_data["dml"]["median_ms"]
            paired_speedup = dml_med / trt_med

            block_records.append(
                {
                    "block": idx,
                    "orientation": orient,
                    "order": list(order),
                    "paired_speedup_trt_over_dml": paired_speedup,
                    "trt": burst_data["trt"],
                    "dml": burst_data["dml"],
                    "trt_replay_delta": {
                        "replays": replays_delta,
                        "plain": plain_delta,
                        "refused": refused_delta,
                    },
                }
            )

        trt_raw = trt.output_numpy()
        dml_raw = dml.output_numpy()
    finally:
        if dml is not None:
            dml.close()
        trt_stderr = trt.close(keep_tensors=False)
        if trt_stderr:
            (case_dir / "trt_stderr.log").write_text(trt_stderr, encoding="utf-8")

    cmp_trt_vs_dml = compare_outputs(task, trt_raw, dml_raw, prefix_steps=prefix_steps)
    cmp_trt_vs_fp32 = compare_outputs(task, trt_raw, fp32_ref_raw, prefix_steps=prefix_steps) if fp32_ref_raw is not None else None
    cmp_dml_vs_fp32 = compare_outputs(task, dml_raw, fp32_ref_raw, prefix_steps=prefix_steps) if (fp32_ref_raw is not None and dml_raw.shape == fp32_ref_raw.shape) else None

    summary = summarize_paired_speedups(block_records)
    return {
        "case": case_name,
        "mode": "persistent_interleaved_bursts",
        "task": task,
        "note": note,
        "trt_input_shape": list(trt_x.shape),
        "dml_input_shape": list(dml_x.shape),
        "same_shape": list(trt_x.shape) == list(dml_x.shape),
        "model_sha256": model_sha256,
        "trt_meta": trt.ready,
        "trt_warmup_replay_stats": warm_stats,
        "trt_final_replay_stats": prev_stats,
        "dml_meta": {
            "precision": dml_precision,
            "providers": dml.providers,
            "ort_version": ort.__version__,
            "onnx_version": onnx.__version__,
        },
        "warmup": warmup,
        "burst_size": burst,
        "schedule": schedule,
        "raw_run_order": raw_run_order,
        "summary": summary,
        "output_comparison": {
            "trt_vs_dml": cmp_trt_vs_dml,
            "trt_vs_dml_fp32": cmp_trt_vs_fp32,
            "dml_vs_dml_fp32": cmp_dml_vs_fp32,
        },
        "blocks": block_records,
    }


def run_case_separate(
    case_name,
    task,
    trt_x,
    dml_x,
    dml_precision,
    model_bytes,
    model_sha256,
    exe,
    data_root,
    blocks,
    warmup,
    burst,
    rng,
    case_dir,
    fp32_ref_raw,
    prefix_steps=None,
    note="",
):
    case_dir.mkdir(parents=True, exist_ok=True)
    schedule = build_balanced_block_schedule(blocks, rng)
    raw_run_order = []
    for idx, orient in enumerate(schedule):
        first, second = ("trt", "dml") if orient == "AB" else ("dml", "trt")
        raw_run_order.append({"block": idx, "orientation": orient, "order": [first, second]})

    total_iters = warmup + burst
    if total_iters != 60:
        raise ValueError("separate mode uses compare_gpu.run_dml which runs 60 iterations (warmup+burst must equal 60)")

    block_records = []
    last_trt_raw = None
    last_dml_raw = None
    last_trt_meta = None
    last_dml_providers = None

    for idx, orient in enumerate(schedule):
        order = ("trt", "dml") if orient == "AB" else ("dml", "trt")
        bdir = case_dir / f"block-{idx}-{orient}"
        bdir.mkdir(parents=True, exist_ok=True)
        burst_data = {}
        for backend in order:
            if backend == "trt":
                times, raw, meta = run_trt_oneshot(exe, data_root, task, trt_x, total_iters, bdir)
                last_trt_raw = raw
                last_trt_meta = meta
            else:
                times, raw, providers = compare_gpu.run_dml(model_bytes, dml_precision, dml_x, bdir)
                last_dml_raw = raw
                last_dml_providers = providers
            timed = times[warmup:]
            burst_data[backend] = {
                "all_ms": timed,
                "median_ms": statistics.median(timed),
                "first_call_ms": timed[0],
                "rest_median_ms": statistics.median(timed[1:]) if len(timed) > 1 else timed[0],
            }
        paired_speedup = burst_data["dml"]["median_ms"] / burst_data["trt"]["median_ms"]
        block_records.append(
            {
                "block": idx,
                "orientation": orient,
                "order": list(order),
                "paired_speedup_trt_over_dml": paired_speedup,
                "trt": burst_data["trt"],
                "dml": burst_data["dml"],
            }
        )

    cmp_trt_vs_dml = compare_outputs(task, last_trt_raw, last_dml_raw, prefix_steps=prefix_steps)
    cmp_trt_vs_fp32 = compare_outputs(task, last_trt_raw, fp32_ref_raw, prefix_steps=prefix_steps) if fp32_ref_raw is not None else None
    cmp_dml_vs_fp32 = compare_outputs(task, last_dml_raw, fp32_ref_raw, prefix_steps=prefix_steps) if (fp32_ref_raw is not None and last_dml_raw.shape == fp32_ref_raw.shape) else None

    summary = summarize_paired_speedups(block_records)
    return {
        "case": case_name,
        "mode": "separate_invocations",
        "task": task,
        "note": note,
        "trt_input_shape": list(trt_x.shape),
        "dml_input_shape": list(dml_x.shape),
        "same_shape": list(trt_x.shape) == list(dml_x.shape),
        "model_sha256": model_sha256,
        "trt_meta": last_trt_meta,
        "dml_meta": {
            "precision": dml_precision,
            "providers": last_dml_providers,
            "ort_version": ort.__version__,
            "onnx_version": onnx.__version__,
        },
        "warmup": warmup,
        "burst_size": burst,
        "schedule": schedule,
        "raw_run_order": raw_run_order,
        "summary": summary,
        "output_comparison": {
            "trt_vs_dml": cmp_trt_vs_dml,
            "trt_vs_dml_fp32": cmp_trt_vs_fp32,
            "dml_vs_dml_fp32": cmp_dml_vs_fp32,
        },
        "blocks": block_records,
    }


def capture_dml_fp32_reference(model_bytes, x, folder):
    folder.mkdir(parents=True, exist_ok=True)
    dml = PersistentDml(model_bytes, "fp32", x, folder / "ref_profile")
    try:
        return dml.output_numpy()
    finally:
        dml.close()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--exe",
        type=Path,
        default=Path(".work/build/msvc-trt-ab/oku_read_tensorrt_inference.exe"),
    )
    parser.add_argument("--data-root", type=Path, default=Path(".work"))
    parser.add_argument("--models", type=Path, default=Path(".work/models"))
    parser.add_argument("--mode", choices=["persistent", "separate"], default="persistent")
    parser.add_argument("--blocks", type=int, default=8, help="Even number of paired AB/BA blocks per case (min 6)")
    parser.add_argument("--warmup", type=int, default=40)
    parser.add_argument("--burst", type=int, default=20)
    parser.add_argument("--seed", type=int, default=None)
    parser.add_argument(
        "--dml-precisions",
        default="fp16,fp32",
        help="Comma-separated DirectML precisions to benchmark against cached TRT native_fp16",
    )
    parser.add_argument(
        "--include-dml-unpadded-512",
        action="store_true",
        default=True,
        help="Also compare TRT fixed W=1024 rec plan against DirectML unpadded W=512 rec",
    )
    parser.add_argument(
        "--no-dml-unpadded-512",
        dest="include_dml_unpadded_512",
        action="store_false",
    )
    args = parser.parse_args()

    if args.blocks < 6 or args.blocks % 2 != 0:
        parser.error("--blocks must be an even integer >= 6")
    if args.burst < 10 or args.burst > 20:
        parser.error("--burst must be between 10 and 20")

    seed = args.seed if args.seed is not None else int.from_bytes(uuid.uuid4().bytes[:4], "little")
    rng = random.Random(seed)
    dml_precisions = [p.strip() for p in args.dml_precisions.split(",") if p.strip()]
    for p in dml_precisions:
        if p not in ("fp16", "fp32"):
            parser.error(f"Unsupported DML precision: {p}")

    out = Path(".work/evidence") / ("trt-dml-ab-" + uuid.uuid4().hex)
    out.mkdir(parents=True)
    print(f"evidence={out}", flush=True)
    print(f"seed={seed} mode={args.mode} blocks={args.blocks} warmup={args.warmup} burst={args.burst}", flush=True)

    manifest = json.loads(Path("installer/ncnn-manifest.json").read_text(encoding="utf-8"))
    model_cache = {}
    for task in ("det", "rec"):
        raw_bytes = (args.models / task / "medium/inference.onnx").read_bytes()
        digest = hashlib.sha256(raw_bytes).hexdigest()
        if digest != manifest[task + "/medium"]["source_onnx_sha256"]:
            raise ValueError(f"Unexpected ONNX model digest for {task}/medium")
        model_cache[task] = (raw_bytes, digest)

    # Profile constraints of OkuRead's cached standard TensorRT plans (no rebuild):
    # - det/medium: min [1,3,32,32], opt [1,3,544,960], max [1,3,960,960] -> max batch 1 (compare_gpu det batch=4 capped to 1)
    # - rec/medium: min [1,3,48,1024], opt [8,3,48,1024], max [8,3,48,1024] -> batch 1..8, fixed width 1024
    cases = []
    det1 = compare_gpu.generate("det", 1)
    cases.append(
        {
            "name": "det-b1-960x960",
            "task": "det",
            "trt_x": det1,
            "dml_x": det1,
            "prefix_steps": None,
            "note": "Exact compare_gpu det shape (1,3,960,960). TRT det profile max batch is 1, so compare_gpu det batch=4 is capped to 1.",
        }
    )

    for rec_batch in (1, 8):
        rec_512 = compare_gpu.generate("rec", rec_batch)
        rec_1024 = pad_rec_to_width(rec_512, 1024)
        cases.append(
            {
                "name": f"rec-b{rec_batch}-1024x48-same-shape",
                "task": "rec",
                "trt_x": rec_1024,
                "dml_x": rec_1024,
                "prefix_steps": None,
                "note": f"Apples-to-apples identical tensor ({rec_batch},3,48,1024): compare_gpu 512x48 right-padded to TRT fixed standard profile width 1024.",
            }
        )
        if args.include_dml_unpadded_512:
            cases.append(
                {
                    "name": f"rec-b{rec_batch}-trt1024-vs-dml512",
                    "task": "rec",
                    "trt_x": rec_1024,
                    "dml_x": rec_512,
                    "prefix_steps": 64,
                    "note": f"Practical comparison: TRT cached standard plan (fixed W=1024) vs DirectML dynamic unpadded W=512 from compare_gpu.generate('rec', {rec_batch}).",
                }
            )

    report = {
        "schema": 1,
        "seed": seed,
        "mode": args.mode,
        "blocks": args.blocks,
        "warmup": args.warmup,
        "burst_size": args.burst,
        "exe": str(args.exe),
        "exe_sha256": hashlib.sha256(args.exe.read_bytes()).hexdigest(),
        "ort_version": ort.__version__,
        "onnx_version": onnx.__version__,
        "profile_notes": {
            "det_medium_trt_profile": "MIN [1,3,32,32], OPT [1,3,544,960], MAX [1,3,960,960]; batch=4 capped to max allowed batch=1",
            "rec_medium_trt_profile": "MIN [1,3,48,1024], OPT [8,3,48,1024], MAX [8,3,48,1024]; fixed width=1024 in cached standard plan",
            "engine_rebuilds": "forbidden (allow_preparation=false, prepare_missing=false)",
        },
        "cases": [],
    }

    runner = run_case_persistent if args.mode == "persistent" else run_case_separate

    # Pre-capture DML FP32 reference output once per unique (task, shape) for accuracy checking.
    fp32_refs = {}
    for spec in cases:
        ref_key = (spec["task"], tuple(spec["trt_x"].shape))
        if ref_key not in fp32_refs:
            model_bytes, _ = model_cache[spec["task"]]
            fp32_refs[ref_key] = capture_dml_fp32_reference(
                model_bytes, spec["trt_x"], out / f"ref-{spec['task']}-{'x'.join(map(str, spec['trt_x'].shape))}"
            )

    for spec in cases:
        model_bytes, digest = model_cache[spec["task"]]
        ref_raw = fp32_refs[(spec["task"], tuple(spec["trt_x"].shape))]
        for dml_prec in dml_precisions:
            # For practical trt1024-vs-dml512, fp16 is the relevant precision; also run fp32 if requested.
            full_name = f"{spec['name']}-dml-{dml_prec}"
            res = runner(
                case_name=full_name,
                task=spec["task"],
                trt_x=spec["trt_x"],
                dml_x=spec["dml_x"],
                dml_precision=dml_prec,
                model_bytes=model_bytes,
                model_sha256=digest,
                exe=args.exe,
                data_root=args.data_root,
                blocks=args.blocks,
                warmup=args.warmup,
                burst=args.burst,
                rng=rng,
                case_dir=out / full_name,
                fp32_ref_raw=ref_raw,
                prefix_steps=spec["prefix_steps"],
                note=spec["note"],
            )
            report["cases"].append(res)
            (out / "results.json").write_text(json.dumps(report, indent=2), encoding="utf-8")
            s = res["summary"]
            agr = res["output_comparison"]["trt_vs_dml"]["decision_agreement"]
            print(
                f"{full_name}: median_speedup(TRT/DML)={s['median_paired_speedup_trt_over_dml']:.3f}x "
                f"[IQR={s['iqr_paired_speedup_trt_over_dml']:.3f}x, "
                f"range={s['min_paired_speedup_trt_over_dml']:.3f}x..{s['max_paired_speedup_trt_over_dml']:.3f}x, "
                f"AB={s['ab_median_speedup']:.3f}x, BA={s['ba_median_speedup']:.3f}x] "
                f"trt_prec={res['trt_meta']['plan_precision']} agr={agr:.4f}",
                flush=True,
            )


if __name__ == "__main__":
    main()
