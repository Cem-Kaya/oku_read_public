"""Opt-in Windows randomized paired A/B microbenchmark: DirectML vs ncnn Vulkan.

No app, UI, capture, downloads, or runtime dependency.
Uses persistent processes with balanced randomly shuffled AB/BA adjacent bursts,
recorded seed and execution order, equal warmup counts per backend, strict
DirectML GPU-only profiling verification, and shape/finiteness/content/agreement
validation. Reports relative paired speedups and spread.

Public helpers `generate`, `decisions`, and `run_dml` are shared with
`tools/bench/compare_trt.py` and keep backward-compatible signatures.
"""
import argparse
from collections import Counter
import hashlib
import itertools
import json
import math
from pathlib import Path
import random
import statistics
import subprocess
from time import perf_counter
import uuid

import numpy as np
import onnx
import onnxruntime as ort
from onnxruntime.transformers.float16 import convert_float_to_float16
from PIL import Image, ImageDraw, ImageFont


def generate(task, count):
    det = task == "det"
    if task not in ("det", "rec"):
        raise ValueError(f"Unsupported task: {task}")
    width, height = (960, 960) if det else (512, 48)
    x = np.empty((count, 3, height, width), dtype=np.float32)
    font = ImageFont.truetype("arial.ttf", 30)
    for i in range(count):
        page = Image.new("RGB", (width, height), "white")
        draw = ImageDraw.Draw(page)
        for line in range(height // 48):
            text = f"Test line {i + 1} number {line + 1}"
            draw.text((6, 3 + 48 * line), text, font=font, fill="black")
        rgb = np.asarray(page, dtype=np.float32) / 255
        if det:
            rgb = (rgb - [0.485, 0.456, 0.406]) / [0.229, 0.224, 0.225]
        else:
            rgb = (rgb - 0.5) * 2
        x[i] = rgb.transpose(2, 0, 1)
    return x


def expected_output_shape(task, count):
    if task == "det":
        return (count, 1, 960, 960)
    if task == "rec":
        return (count, 64, 18710)
    raise ValueError(f"Unsupported task: {task}")


def decisions(task, raw):
    if not np.isfinite(raw).all():
        raise ValueError("Non-finite OCR output")
    if task == "det":
        return raw[:, 0] >= 0.3
    if task == "rec":
        return [[k for k, _ in itertools.groupby(row.tolist()) if k] for row in raw.argmax(axis=-1)]
    raise ValueError(f"Unsupported task: {task}")


def validate_output(task, raw, expected_shape, label):
    """Validate finiteness, exact output shape, and non-empty generated-content decisions."""
    if tuple(raw.shape) != tuple(expected_shape):
        raise ValueError(f"{label}: output shape mismatch {tuple(raw.shape)} != {tuple(expected_shape)}")
    if not np.isfinite(raw).all():
        raise ValueError(f"{label}: non-finite values in OCR output")
    dec = decisions(task, raw)
    if task == "det":
        pos_counts = [int(np.count_nonzero(sample)) for sample in dec]
        if any(c <= 0 for c in pos_counts):
            raise ValueError(f"{label}: empty detector text mask in generated content ({pos_counts})")
        return dec, {"positive_pixels_per_sample": pos_counts}
    token_counts = [len(seq) for seq in dec]
    if any(c <= 0 for c in token_counts):
        raise ValueError(f"{label}: empty recognizer CTC tokens in generated content ({token_counts})")
    return dec, {"decoded_tokens_per_sample": token_counts}


def compare_outputs(task, a_raw, b_raw, expected_shape, label_a="dml", label_b="vk", min_agreement=0.99):
    """Validate both tensors and compare decisions and raw numeric differences."""
    dec_a, stats_a = validate_output(task, a_raw, expected_shape, label_a)
    dec_b, stats_b = validate_output(task, b_raw, expected_shape, label_b)
    if task == "det":
        union = int(np.count_nonzero(dec_a | dec_b))
        if union <= 0:
            raise ValueError(f"{label_a} vs {label_b}: empty union in detector mask")
        agreement = float(np.count_nonzero(dec_a & dec_b) / union)
    else:
        agreement = float(sum(a == b for a, b in zip(dec_a, dec_b)) / len(dec_a))
    if agreement < min_agreement:
        raise RuntimeError(
            f"Rejected invalid output: {label_a} vs {label_b} decision_agreement={agreement:.6f} "
            f"< min_agreement={min_agreement:.6f}"
        )
    diff = np.abs(a_raw - b_raw)
    return {
        "decision_agreement": agreement,
        "max_abs_diff": float(diff.max()),
        "mean_abs_diff": float(diff.mean()),
        "compared_shape": list(expected_shape),
        f"{label_a}_content": stats_a,
        f"{label_b}_content": stats_b,
    }


def build_balanced_block_schedule(blocks, rng):
    """Return a randomly shuffled balanced list of 'AB' (dml,vk) and 'BA' (vk,dml) orientations."""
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


def validate_samples(samples, expected_count, label):
    if len(samples) != expected_count:
        raise RuntimeError(f"{label}: expected {expected_count} timing samples, got {len(samples)}")
    for idx, val in enumerate(samples):
        if not math.isfinite(val) or val <= 0.0:
            raise RuntimeError(f"{label}: invalid timing sample[{idx}]={val}")


class PersistentDml:
    """Persistent DirectML runner with strict GPU-only profiling verification."""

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
        self.device_input = ort.OrtValue.ortvalue_from_numpy(
            np.ascontiguousarray(x, dtype=np.float32), "dml", 0
        )
        self.binding.bind_ortvalue_input(self.session.get_inputs()[0].name, self.device_input)
        self.binding.bind_output(self.session.get_outputs()[0].name, "dml", 0)
        self.binding.synchronize_inputs()
        self.session.run_with_iobinding(self.binding)
        self.binding.synchronize_outputs()

        profile_path = Path(self.session.end_profiling())
        profile = json.loads(profile_path.read_text(encoding="utf-8"))
        providers = Counter(e["args"].get("provider") for e in profile if e["cat"] == "Node")
        if not providers or set(providers) != {"DmlExecutionProvider"}:
            raise RuntimeError(f"Unexpected DirectML execution providers {providers}")
        self.providers = dict(providers)
        self.profile_runs = 1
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
        validate_samples(samples, count, f"dml-{self.precision}")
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


class PersistentVulkan:
    """Persistent ncnn Vulkan child process using oku_read_vulkan_inference --burst."""

    def __init__(self, exe, manifest_path, task, precision, x, work_dir):
        n = len(x)
        self.task = task
        self.precision = precision
        self.expected_shape = expected_output_shape(task, n)
        self.input_file = work_dir / "vk_input.bin"
        self.output_file = work_dir / "vk_output.bin"
        self.input_file.write_bytes(np.ascontiguousarray(x, dtype=np.float32).tobytes())

        cmd = [
            str(exe),
            str(manifest_path),
            task,
            str(n),
            precision,
            "--burst",
            "--input",
            str(self.input_file),
            "--output",
            str(self.output_file),
        ]
        self.proc = subprocess.Popen(
            cmd,
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            bufsize=1,
        )
        self.ready = self._read_json("ready")
        if self.ready.get("backend") != "vulkan_gpu":
            raise RuntimeError(f"Vulkan worker did not run on vulkan_gpu: {self.ready}")
        if self.ready.get("precision") != precision:
            raise RuntimeError(f"Vulkan precision mismatch: expected {precision}, got {self.ready}")
        if tuple(self.ready["output_shape"]) != self.expected_shape:
            raise RuntimeError(
                f"Vulkan reported output shape {self.ready['output_shape']} != {list(self.expected_shape)}"
            )
        self.output_shape = tuple(self.ready["output_shape"])

    def _read_json(self, expected_event):
        line = self.proc.stdout.readline()
        if not line:
            err = self.proc.stderr.read()
            code = self.proc.wait()
            raise RuntimeError(f"Vulkan process exited unexpectedly (code={code}): {err}")
        msg = json.loads(line)
        if msg.get("event") != expected_event:
            raise RuntimeError(f"Expected Vulkan event '{expected_event}', got {msg}")
        return msg

    def warmup(self, count):
        self.proc.stdin.write(f"WARMUP {count}\n")
        self.proc.stdin.flush()
        resp = self._read_json("warmup")
        if resp.get("count") != count:
            raise RuntimeError(f"Vulkan warmup count mismatch: {resp}")
        return resp

    def burst(self, count):
        self.proc.stdin.write(f"BURST {count}\n")
        self.proc.stdin.flush()
        resp = self._read_json("burst")
        samples = [float(v) for v in resp["ms"]]
        validate_samples(samples, count, f"vk-{self.precision}")
        return samples

    def output_numpy(self):
        self.proc.stdin.write("DUMP\n")
        self.proc.stdin.flush()
        self._read_json("dump")
        raw_bytes = self.output_file.read_bytes()
        expected_bytes = int(np.prod(self.output_shape)) * 4
        if len(raw_bytes) != expected_bytes:
            raise RuntimeError(f"Vulkan output byte size mismatch: {len(raw_bytes)} != {expected_bytes}")
        return np.frombuffer(raw_bytes, dtype=np.float32).reshape(self.output_shape).copy()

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


def run_vulkan(args, task, precision, x, folder, iters=60):
    """One-shot ncnn Vulkan invocation (kept for separate mode and compatibility)."""
    cmd = [
        str(args.exe),
        str(args.models / "ncnn/manifest.json"),
        task,
        str(len(x)),
        precision,
        "--iters",
        str(iters),
    ]
    proc = subprocess.run(
        cmd,
        input=np.ascontiguousarray(x, dtype=np.float32).tobytes(),
        capture_output=True,
        timeout=180,
    )
    (folder / "ncnn.log").write_bytes(proc.stderr)
    proc.check_returncode()
    lines = proc.stderr.decode(errors="replace").splitlines()
    samples = [float(s[3:]) for s in lines if s.startswith("ms=")]
    validate_samples(samples, iters, f"vk-oneshot-{precision}")
    device = next(s[7:] for s in lines if s.startswith("device="))
    shape = expected_output_shape(task, len(x))
    expected_bytes = int(np.prod(shape)) * 4
    if len(proc.stdout) != expected_bytes:
        raise RuntimeError(f"Vulkan one-shot output byte size mismatch: {len(proc.stdout)} != {expected_bytes}")
    return samples, np.frombuffer(proc.stdout, np.float32).reshape(shape).copy(), device


def run_dml(model, precision, x, folder, iters=60):
    """One-shot DirectML helper shared with tools/bench/compare_trt.py."""
    dml = PersistentDml(model, precision, x, folder / "profile")
    try:
        samples = dml.burst(iters)
        output = dml.output_numpy()
        return samples, output, dict(dml.providers)
    finally:
        dml.close()


def summarize_paired_speedups(block_records):
    """Compute relative paired speedup stats: DML over ncnn Vulkan (vk_ms / dml_ms)."""
    speedups = [b["paired_speedup_dml_over_vk"] for b in block_records]
    inv_speedups = [b["paired_speedup_vk_over_dml"] for b in block_records]
    ab_speedups = [b["paired_speedup_dml_over_vk"] for b in block_records if b["orientation"] == "AB"]
    ba_speedups = [b["paired_speedup_dml_over_vk"] for b in block_records if b["orientation"] == "BA"]
    q25 = quantile(speedups, 0.25)
    q75 = quantile(speedups, 0.75)
    return {
        "blocks": len(block_records),
        "median_paired_speedup_dml_over_vk": statistics.median(speedups),
        "q25_paired_speedup_dml_over_vk": q25,
        "q75_paired_speedup_dml_over_vk": q75,
        "iqr_paired_speedup_dml_over_vk": q75 - q25,
        "min_paired_speedup_dml_over_vk": min(speedups),
        "max_paired_speedup_dml_over_vk": max(speedups),
        "ab_median_speedup_dml_over_vk": statistics.median(ab_speedups),
        "ba_median_speedup_dml_over_vk": statistics.median(ba_speedups),
        "all_paired_speedups_dml_over_vk": speedups,
        "median_paired_speedup_vk_over_dml": statistics.median(inv_speedups),
    }


def capture_dml_fp32_reference(task, model_bytes, x, folder):
    folder.mkdir(parents=True, exist_ok=True)
    dml = PersistentDml(model_bytes, "fp32", x, folder / "ref_profile")
    try:
        raw = dml.output_numpy()
    finally:
        dml.close()
    validate_output(task, raw, expected_output_shape(task, len(x)), f"dml-fp32-ref-{task}-b{len(x)}")
    return raw


def run_case_persistent(
    case_name,
    task,
    precision,
    x,
    model_bytes,
    model_sha256,
    exe,
    manifest_path,
    blocks,
    warmup,
    burst,
    rng,
    case_dir,
    fp32_ref_raw,
    min_agreement,
):
    if warmup < 1:
        raise ValueError("warmup must be >= 1 so DML profiling verification counts toward equal warmups")
    case_dir.mkdir(parents=True, exist_ok=True)
    schedule = build_balanced_block_schedule(blocks, rng)
    raw_run_order = []
    for idx, orient in enumerate(schedule):
        first, second = ("dml", "vk") if orient == "AB" else ("vk", "dml")
        raw_run_order.append({"block": idx, "orientation": orient, "order": [first, second]})

    vk = PersistentVulkan(exe, manifest_path, task, precision, x, case_dir)
    dml = None
    try:
        dml = PersistentDml(model_bytes, precision, x, case_dir / "dml_profile")

        # Exact equal warmup count per backend before the first timed burst:
        # DML already ran `dml.profile_runs` (1) profiled inference during init.
        dml_extra_warmups = warmup - dml.profile_runs
        vk.warmup(warmup)
        dml.warmup(dml_extra_warmups)

        block_records = []
        for idx, orient in enumerate(schedule):
            order = ("dml", "vk") if orient == "AB" else ("vk", "dml")
            burst_data = {}
            for backend in order:
                times = dml.burst(burst) if backend == "dml" else vk.burst(burst)
                burst_data[backend] = {
                    "all_ms": times,
                    "median_ms": statistics.median(times),
                    "first_call_ms": times[0],
                    "rest_median_ms": statistics.median(times[1:]) if len(times) > 1 else times[0],
                }
            dml_med = burst_data["dml"]["median_ms"]
            vk_med = burst_data["vk"]["median_ms"]
            block_records.append(
                {
                    "block": idx,
                    "orientation": orient,
                    "order": list(order),
                    "paired_speedup_dml_over_vk": vk_med / dml_med,
                    "paired_speedup_vk_over_dml": dml_med / vk_med,
                    "dml": burst_data["dml"],
                    "vk": burst_data["vk"],
                }
            )

        dml_raw = dml.output_numpy()
        vk_raw = vk.output_numpy()
        dml_providers = dict(dml.providers)
        dml_profile_runs = dml.profile_runs
    finally:
        if dml is not None:
            dml.close()
        vk_stderr = vk.close(keep_tensors=False)
        if vk_stderr:
            (case_dir / "vk_stderr.log").write_text(vk_stderr, encoding="utf-8")

    exp_shape = expected_output_shape(task, len(x))
    cmp_dml_vs_vk = compare_outputs(
        task, dml_raw, vk_raw, exp_shape, label_a="dml", label_b="vk", min_agreement=min_agreement
    )
    cmp_vk_vs_fp32 = compare_outputs(
        task, vk_raw, fp32_ref_raw, exp_shape, label_a="vk", label_b="dml_fp32", min_agreement=min_agreement
    )
    cmp_dml_vs_fp32 = compare_outputs(
        task, dml_raw, fp32_ref_raw, exp_shape, label_a="dml", label_b="dml_fp32", min_agreement=min_agreement
    )

    return {
        "case": case_name,
        "mode": "persistent_interleaved_bursts",
        "task": task,
        "batch": len(x),
        "precision": precision,
        "input_shape": list(x.shape),
        "expected_output_shape": list(exp_shape),
        "model_sha256": model_sha256,
        "vk_meta": vk.ready,
        "dml_meta": {
            "precision": precision,
            "providers": dml_providers,
            "ort_version": ort.__version__,
            "onnx_version": onnx.__version__,
        },
        "warmup": warmup,
        "warmup_runs_per_backend": {
            "dml": dml_profile_runs + dml_extra_warmups,
            "dml_profiled": dml_profile_runs,
            "dml_unprofiled": dml_extra_warmups,
            "vk": warmup,
        },
        "burst_size": burst,
        "schedule": schedule,
        "raw_run_order": raw_run_order,
        "summary": summarize_paired_speedups(block_records),
        "output_comparison": {
            "dml_vs_vk": cmp_dml_vs_vk,
            "vk_vs_dml_fp32": cmp_vk_vs_fp32,
            "dml_vs_dml_fp32": cmp_dml_vs_fp32,
        },
        "blocks": block_records,
    }


def run_case_separate(
    case_name,
    task,
    precision,
    x,
    model_bytes,
    model_sha256,
    args,
    blocks,
    warmup,
    burst,
    rng,
    case_dir,
    fp32_ref_raw,
    min_agreement,
):
    if warmup < 1:
        raise ValueError("warmup must be >= 1 so DML profiling verification counts toward equal warmups")
    case_dir.mkdir(parents=True, exist_ok=True)
    schedule = build_balanced_block_schedule(blocks, rng)
    raw_run_order = []
    for idx, orient in enumerate(schedule):
        first, second = ("dml", "vk") if orient == "AB" else ("vk", "dml")
        raw_run_order.append({"block": idx, "orientation": orient, "order": [first, second]})

    total_vk_iters = warmup + burst
    block_records = []
    last_dml_raw = None
    last_vk_raw = None
    last_vk_device = None
    last_dml_providers = None
    exp_shape = expected_output_shape(task, len(x))

    for idx, orient in enumerate(schedule):
        order = ("dml", "vk") if orient == "AB" else ("vk", "dml")
        bdir = case_dir / f"block-{idx}-{orient}"
        bdir.mkdir(parents=True, exist_ok=True)
        burst_data = {}
        for backend in order:
            if backend == "dml":
                dml = PersistentDml(model_bytes, precision, x, bdir / "dml_profile")
                try:
                    dml.warmup(warmup - dml.profile_runs)
                    timed = dml.burst(burst)
                    last_dml_raw = dml.output_numpy()
                    last_dml_providers = dict(dml.providers)
                finally:
                    dml.close()
            else:
                all_times, raw, device = run_vulkan(args, task, precision, x, bdir, iters=total_vk_iters)
                timed = all_times[warmup:]
                validate_samples(timed, burst, f"vk-separate-{precision}")
                last_vk_raw = raw
                last_vk_device = device
            burst_data[backend] = {
                "all_ms": timed,
                "median_ms": statistics.median(timed),
                "first_call_ms": timed[0],
                "rest_median_ms": statistics.median(timed[1:]) if len(timed) > 1 else timed[0],
            }
        dml_med = burst_data["dml"]["median_ms"]
        vk_med = burst_data["vk"]["median_ms"]
        block_records.append(
            {
                "block": idx,
                "orientation": orient,
                "order": list(order),
                "paired_speedup_dml_over_vk": vk_med / dml_med,
                "paired_speedup_vk_over_dml": dml_med / vk_med,
                "dml": burst_data["dml"],
                "vk": burst_data["vk"],
            }
        )

    cmp_dml_vs_vk = compare_outputs(
        task, last_dml_raw, last_vk_raw, exp_shape, label_a="dml", label_b="vk", min_agreement=min_agreement
    )
    cmp_vk_vs_fp32 = compare_outputs(
        task, last_vk_raw, fp32_ref_raw, exp_shape, label_a="vk", label_b="dml_fp32", min_agreement=min_agreement
    )
    cmp_dml_vs_fp32 = compare_outputs(
        task, last_dml_raw, fp32_ref_raw, exp_shape, label_a="dml", label_b="dml_fp32", min_agreement=min_agreement
    )

    return {
        "case": case_name,
        "mode": "separate_invocations",
        "task": task,
        "batch": len(x),
        "precision": precision,
        "input_shape": list(x.shape),
        "expected_output_shape": list(exp_shape),
        "model_sha256": model_sha256,
        "vk_meta": {"device": last_vk_device, "precision": precision, "backend": "vulkan_gpu"},
        "dml_meta": {
            "precision": precision,
            "providers": last_dml_providers,
            "ort_version": ort.__version__,
            "onnx_version": onnx.__version__,
        },
        "warmup": warmup,
        "warmup_runs_per_backend": {
            "dml": warmup,
            "dml_profiled": 1,
            "dml_unprofiled": warmup - 1,
            "vk": warmup,
        },
        "burst_size": burst,
        "schedule": schedule,
        "raw_run_order": raw_run_order,
        "summary": summarize_paired_speedups(block_records),
        "output_comparison": {
            "dml_vs_vk": cmp_dml_vs_vk,
            "vk_vs_dml_fp32": cmp_vk_vs_fp32,
            "dml_vs_dml_fp32": cmp_dml_vs_fp32,
        },
        "blocks": block_records,
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--exe",
        type=Path,
        default=Path(".work/build/msvc-vulkan/oku_read_vulkan_inference.exe"),
    )
    parser.add_argument("--models", type=Path, default=Path(".work/models"))
    parser.add_argument("--mode", choices=["persistent", "separate"], default="persistent")
    parser.add_argument("--blocks", type=int, default=8, help="Even number of paired AB/BA blocks per case (min 6)")
    parser.add_argument("--warmup", type=int, default=40, help="Total warmup runs per backend (>= 1)")
    parser.add_argument("--burst", type=int, default=20, help="Timed inferences per burst (10..20 recommended)")
    parser.add_argument("--seed", type=int, default=None, help="PRNG seed for case order and AB/BA block schedules")
    parser.add_argument("--precisions", default="fp16,fp32", help="Comma-separated precisions (fp16,fp32)")
    parser.add_argument("--min-agreement", type=float, default=0.99, help="Minimum decision agreement to accept output")
    args = parser.parse_args()

    if args.blocks < 6 or args.blocks % 2 != 0:
        parser.error("--blocks must be an even integer >= 6")
    if args.warmup < 1:
        parser.error("--warmup must be >= 1")
    if args.burst < 1 or args.burst > 200:
        parser.error("--burst must be between 1 and 200")
    if not (0.0 < args.min_agreement <= 1.0):
        parser.error("--min-agreement must be in (0, 1]")

    precisions = [p.strip() for p in args.precisions.split(",") if p.strip()]
    if not precisions:
        parser.error("--precisions must not be empty")
    for p in precisions:
        if p not in ("fp16", "fp32"):
            parser.error(f"Unsupported precision: {p}")

    seed = args.seed if args.seed is not None else int.from_bytes(uuid.uuid4().bytes[:4], "little")
    rng = random.Random(seed)

    out = Path(".work/evidence") / ("gpu-compare-ab-" + uuid.uuid4().hex)
    out.mkdir(parents=True)
    print(f"evidence={out}", flush=True)
    print(
        f"seed={seed} mode={args.mode} blocks={args.blocks} warmup={args.warmup} burst={args.burst}",
        flush=True,
    )

    manifest_path = args.models / "ncnn/manifest.json"
    pinned_manifest = json.loads(Path("installer/ncnn-manifest.json").read_text(encoding="utf-8"))
    model_cache = {}
    for task in ("det", "rec"):
        raw_bytes = (args.models / task / "medium/inference.onnx").read_bytes()
        digest = hashlib.sha256(raw_bytes).hexdigest()
        if digest != pinned_manifest[task + "/medium"]["source_onnx_sha256"]:
            raise ValueError(f"Unexpected ONNX model digest for {task}/medium")
        model_cache[task] = (raw_bytes, digest)

    workloads = [("det", 1), ("det", 4), ("rec", 1), ("rec", 8)]
    inputs = {}
    fp32_refs = {}
    for task, batch in workloads:
        x = generate(task, batch)
        inputs[(task, batch)] = x
        model_bytes, _ = model_cache[task]
        fp32_refs[(task, batch)] = capture_dml_fp32_reference(
            task, model_bytes, x, out / f"ref-{task}-b{batch}"
        )

    case_specs = []
    for task, batch in workloads:
        shape_tag = "960x960" if task == "det" else "512x48"
        for precision in precisions:
            case_specs.append(
                {
                    "name": f"{task}-b{batch}-{shape_tag}-{precision}",
                    "task": task,
                    "batch": batch,
                    "precision": precision,
                }
            )
    rng.shuffle(case_specs)

    report = {
        "schema": 2,
        "seed": seed,
        "mode": args.mode,
        "blocks": args.blocks,
        "warmup": args.warmup,
        "burst_size": args.burst,
        "min_agreement": args.min_agreement,
        "exe": str(args.exe),
        "exe_sha256": hashlib.sha256(args.exe.read_bytes()).hexdigest(),
        "ort_version": ort.__version__,
        "onnx_version": onnx.__version__,
        "case_order": [c["name"] for c in case_specs],
        "cases": [],
    }

    for spec in case_specs:
        task = spec["task"]
        batch = spec["batch"]
        precision = spec["precision"]
        model_bytes, digest = model_cache[task]
        x = inputs[(task, batch)]
        ref_raw = fp32_refs[(task, batch)]
        if args.mode == "persistent":
            res = run_case_persistent(
                case_name=spec["name"],
                task=task,
                precision=precision,
                x=x,
                model_bytes=model_bytes,
                model_sha256=digest,
                exe=args.exe,
                manifest_path=manifest_path,
                blocks=args.blocks,
                warmup=args.warmup,
                burst=args.burst,
                rng=rng,
                case_dir=out / spec["name"],
                fp32_ref_raw=ref_raw,
                min_agreement=args.min_agreement,
            )
        else:
            res = run_case_separate(
                case_name=spec["name"],
                task=task,
                precision=precision,
                x=x,
                model_bytes=model_bytes,
                model_sha256=digest,
                args=args,
                blocks=args.blocks,
                warmup=args.warmup,
                burst=args.burst,
                rng=rng,
                case_dir=out / spec["name"],
                fp32_ref_raw=ref_raw,
                min_agreement=args.min_agreement,
            )
        report["cases"].append(res)
        (out / "results.json").write_text(json.dumps(report, indent=2), encoding="utf-8")
        s = res["summary"]
        agr_pair = res["output_comparison"]["dml_vs_vk"]["decision_agreement"]
        agr_vk_ref = res["output_comparison"]["vk_vs_dml_fp32"]["decision_agreement"]
        agr_dml_ref = res["output_comparison"]["dml_vs_dml_fp32"]["decision_agreement"]
        print(
            f"{spec['name']}: median_speedup(DML/ncnn)={s['median_paired_speedup_dml_over_vk']:.3f}x "
            f"[IQR={s['iqr_paired_speedup_dml_over_vk']:.3f}x, "
            f"range={s['min_paired_speedup_dml_over_vk']:.3f}x..{s['max_paired_speedup_dml_over_vk']:.3f}x, "
            f"AB={s['ab_median_speedup_dml_over_vk']:.3f}x, BA={s['ba_median_speedup_dml_over_vk']:.3f}x] "
            f"agr(dml/vk={agr_pair:.4f}, vk/ref={agr_vk_ref:.4f}, dml/ref={agr_dml_ref:.4f})",
            flush=True,
        )


if __name__ == "__main__":
    main()
