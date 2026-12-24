#!/usr/bin/env python3
"""Reproducible offscreen Linux Vulkan + ncnn OCR accuracy and worker-wire benchmark.

Uses generated scenes from tools/bench/accuracy_cases.py (no desktop capture,
no windows). Runs oku_read_vulkan_ocr_cli with manifest SHA-256 verification
and --emit-decoded so raw OCR CER, decoded OAN1 verified CER, decoded all-words
CER, tile counts, scale, model hashes, and device info are all recorded cleanly.
Optionally verifies oku_read_linux_worker framed ORP3 pipe output as well.
"""
from __future__ import annotations

import argparse
import json
import pathlib
import re
import struct
import subprocess
import sys
import tempfile

REPO = pathlib.Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO / "tools" / "bench"))


def normalize_ws(text: str) -> str:
    return re.sub(r"\s+", " ", text).strip()


def strip_monitor_header(text: str) -> str:
    lines = text.splitlines()
    if lines and lines[0].startswith("Monitor "):
        lines = lines[1:]
    return "\n".join(lines)


def edit_distance(a: str, b: str) -> int:
    if a == b:
        return 0
    if len(a) < len(b):
        a, b = b, a
    prev = list(range(len(b) + 1))
    for i, ca in enumerate(a, 1):
        curr = [i]
        for j, cb in enumerate(b, 1):
            cost = 0 if ca == cb else 1
            curr.append(min(curr[j - 1] + 1, prev[j] + 1, prev[j - 1] + cost))
        prev = curr
    return prev[-1]


def to_bgra_bytes(image) -> bytes:
    rgb = image.convert("RGBA")
    r, g, b, a = rgb.split()
    from PIL import Image
    return Image.merge("RGBA", (b, g, r, a)).tobytes()


def make_rotated_cases():
    from dataclasses import dataclass
    from PIL import Image, ImageDraw, ImageFont
    import accuracy_cases  # type: ignore

    @dataclass
    class RotCase:
        name: str
        group: str
        image: object
        reference: str

    def render_rotated(name: str, text: str, angle: int):
        f = accuracy_cases.font(28)
        tmp = Image.new("RGB", (600, 120), (245, 245, 245))
        draw = ImageDraw.Draw(tmp)
        draw.text((30, 38), text, fill=(20, 20, 20), font=f)
        rotated = tmp.rotate(angle, expand=True, fillcolor=(245, 245, 245))
        pad = 64
        canvas = Image.new("RGB", (rotated.width + 2 * pad, rotated.height + 2 * pad), (245, 245, 245))
        canvas.paste(rotated, (pad, pad))
        return RotCase(name=name, group="rotated", image=canvas, reference=text)

    cases = []
    sentence = "Open the calendar to review your plans"
    for angle in (0, 88, 90, 92, 180, 268, 270, 272):
        cases.append(render_rotated(f"rot_{angle}", sentence, angle))
    cases.append(render_rotated("rot_90_numeric", "2026-12-21 4090", 90))
    cases.append(render_rotated("rot_270_nonlatin", "Ayarlar Caf\u00e9 42", 270))
    return cases


def select_cases(suite: str, limit: int | None):
    import accuracy_cases  # type: ignore

    cases = []
    if suite == "standard":
        all_scenes = list(accuracy_cases.scenes())
        small = [c for c in accuracy_cases.small_text() if c.group == "ui_sizes"][:10]
        cases = all_scenes[:10] + small
    elif suite == "screens":
        wanted = {"page_1280x720", "page_1920x1080", "page_1080x1920"}
        cases = [c for c in accuracy_cases.screens() if c.name in wanted]
    elif suite == "rotated":
        cases = make_rotated_cases()
    elif suite == "all":
        all_scenes = list(accuracy_cases.scenes())
        small = [c for c in accuracy_cases.small_text() if c.group == "ui_sizes"][:10]
        wanted = {"page_1280x720", "page_1920x1080", "page_1080x1920"}
        screens = [c for c in accuracy_cases.screens() if c.name in wanted]
        cases = all_scenes[:10] + small + screens
    else:
        raise SystemExit(f"Unknown suite: {suite}")
    if limit is not None:
        cases = cases[:limit]
    return cases


def verify_worker_pipe(worker: pathlib.Path, manifest: pathlib.Path, det_key: str, rec_key: str,
                       dictionary: pathlib.Path, bgra_file: pathlib.Path, w: int, h: int,
                       scale: int, backend: str, fp32: bool, manifest_sha256: str = "") -> dict:
    cmd = [
        str(worker),
        "--bgra", str(bgra_file),
        "--width", str(w),
        "--height", str(h),
        "--scale", str(scale),
        "--session", "7",
        "--request", "19",
        "--manifest", str(manifest),
        "--det-key", det_key,
        "--rec-key", rec_key,
        "--dict", str(dictionary),
        "--backend", backend,
        "--self-decode-check",
    ]
    if manifest_sha256:
        cmd.extend(["--manifest-sha256", manifest_sha256])
    if fp32:
        cmd.append("--fp32")
    proc = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, check=False, timeout=180)
    if proc.returncode != 0:
        raise RuntimeError(f"Worker failed ({proc.returncode}): {proc.stderr.decode('utf-8', 'replace')}")
    raw = proc.stdout
    if len(raw) < 12:
        raise RuntimeError(f"Worker output shorter than 12-byte ORP3 header ({len(raw)} bytes)")
    magic, payload_len, kind = struct.unpack("<III", raw[:12])
    if magic != 0x3350524F or kind != 103 or payload_len > 4 * 1024 * 1024 or len(raw) != 12 + payload_len:
        raise RuntimeError(f"Invalid ORP3 framing: magic=0x{magic:08x} kind={kind} payload={payload_len} total={len(raw)}")
    return {"magic": f"0x{magic:08x}", "kind": kind, "payload_bytes": payload_len, "self_decode_ok": True}


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cli", type=pathlib.Path, help="Path to oku_read_vulkan_ocr_cli")
    parser.add_argument("--worker", type=pathlib.Path, help="Optional path to oku_read_linux_worker for pipe check")
    parser.add_argument("--manifest", type=pathlib.Path, help="Path to models-ncnn/manifest.json")
    parser.add_argument("--manifest-sha256", default="", help="Optional SHA-256 pin for manifest.json")
    parser.add_argument("--det-key", default="det/medium")
    parser.add_argument("--rec-key", default="rec/medium")
    parser.add_argument("--dict", type=pathlib.Path, help="Path to verified dictionary.bin")
    parser.add_argument("--suite", choices=("standard", "screens", "rotated", "all"), default="all")
    parser.add_argument("--export-fixtures", type=pathlib.Path,
                        help="Export generated BGRA8 fixtures + index.json to DIR and exit (requires Pillow)")
    parser.add_argument("--fixtures-dir", type=pathlib.Path,
                        help="Load pre-exported BGRA8 fixtures + index.json from DIR (no Pillow required)")
    parser.add_argument("--scale", type=int, choices=(1, 2), default=2)
    parser.add_argument("--backend", choices=("vulkan-gpu", "vulkan-cpu", "cpu", "directml"), default="vulkan-gpu")
    parser.add_argument("--fp32", action="store_true")
    parser.add_argument("--limit", type=int, default=None)
    parser.add_argument("--require-multitile", action="store_true",
                        help="Fail if no scene exercised more than 1 detector tile")
    parser.add_argument("--out", type=pathlib.Path, help="Optional JSON report path")
    args = parser.parse_args()

    if args.export_fixtures:
        cases = select_cases(args.suite, args.limit)
        if not cases:
            raise SystemExit("No cases selected.")
        args.export_fixtures.mkdir(parents=True, exist_ok=True)
        index = []
        for case in cases:
            w, h = case.image.size
            fname = f"{case.name}.bgra"
            (args.export_fixtures / fname).write_bytes(to_bgra_bytes(case.image))
            index.append({"name": case.name, "group": case.group, "width": w, "height": h,
                          "file": fname, "expected": case.reference})
        (args.export_fixtures / "index.json").write_text(json.dumps(index, indent=2) + "\n", encoding="utf-8")
        print(f"Exported {len(index)} fixtures to {args.export_fixtures}")
        return 0

    if args.backend == "directml" and (args.fp32 or args.worker or args.manifest or args.dict):
        raise SystemExit("DirectML uses its bundled models and CLI only.")
    if not args.cli or (args.backend != "directml" and (not args.manifest or not args.dict)):
        raise SystemExit("--cli, --manifest, and --dict are required unless --export-fixtures is set.")

    with tempfile.TemporaryDirectory(prefix="okuread_vk_bench_") as tmp:
        tmp_dir = pathlib.Path(tmp)
        batch_lines: list[str] = []
        case_meta: dict[str, dict] = {}
        first_case_bgra: tuple[pathlib.Path, int, int] | None = None
        if args.fixtures_dir:
            index = json.loads((args.fixtures_dir / "index.json").read_text(encoding="utf-8"))
            if args.suite == "screens":
                index = [e for e in index if e["name"].startswith("page_")]
            elif args.suite == "rotated":
                index = [e for e in index if e["name"].startswith("rot_")]
            elif args.suite == "standard":
                index = [e for e in index if not e["name"].startswith("page_") and not e["name"].startswith("rot_")]
            if args.limit is not None:
                index = index[:args.limit]
            if not index:
                raise SystemExit("No cases selected from fixtures-dir.")
            for entry in index:
                bgra_path = args.fixtures_dir / entry["file"]
                w, h = int(entry["width"]), int(entry["height"])
                batch_lines.append(f"{entry['name']} {w} {h} {bgra_path}")
                case_meta[entry["name"]] = {"width": w, "height": h, "expected": entry["expected"]}
                if first_case_bgra is None:
                    first_case_bgra = (bgra_path, w, h)
        else:
            cases = select_cases(args.suite, args.limit)
            if not cases:
                raise SystemExit("No cases selected.")
            for case in cases:
                w, h = case.image.size
                bgra_path = tmp_dir / f"{case.name}.bgra"
                bgra_path.write_bytes(to_bgra_bytes(case.image))
                batch_lines.append(f"{case.name} {w} {h} {bgra_path}")
                case_meta[case.name] = {"width": w, "height": h, "expected": case.reference}
                if first_case_bgra is None:
                    first_case_bgra = (bgra_path, w, h)

        batch_path = tmp_dir / "batch.txt"
        batch_path.write_text("\n".join(batch_lines) + "\n", encoding="utf-8")

        cmd = [
            str(args.cli),
            "--manifest", str(args.manifest),
            "--det-key", args.det_key,
            "--rec-key", args.rec_key,
            "--dict", str(args.dict),
            "--batch", str(batch_path),
            "--scale", str(args.scale),
            "--backend", args.backend,
            "--emit-decoded",
        ]
        if args.backend == "directml":
            cmd = [str(args.cli), "--batch", str(batch_path), "--scale", str(args.scale), "--emit-decoded"]
        if args.manifest_sha256:
            cmd.extend(["--manifest-sha256", args.manifest_sha256])
        if args.fp32:
            cmd.append("--fp32")
        proc = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, encoding="utf-8", check=False, timeout=600)
        if proc.returncode != 0:
            sys.stderr.write(proc.stderr)
            return proc.returncode

        rows = []
        seen_names: set[str] = set()
        raw_edits = 0
        ver_edits = 0
        oan1_edits = 0
        all_edits = 0
        total_chars = 0
        raw_exact = 0
        ver_exact = 0
        oan1_exact = 0
        verified_words_total = 0
        uncertain_words_total = 0
        max_tiles = 0

        for line in proc.stdout.splitlines():
            if not line.strip():
                continue
            item = json.loads(line)
            name = item["name"]
            if name not in case_meta:
                raise RuntimeError(f"Unexpected case in CLI output: {name}")
            if name in seen_names:
                raise RuntimeError(f"Duplicate case in CLI output: {name}")
            seen_names.add(name)
            for req_field in ("decoded_verified", "decoded_all", "oan1_document",
                              "verified_words", "uncertain_words", "tiles",
                              "det_param_sha256", "det_bin_sha256", "rec_param_sha256", "rec_bin_sha256"):
                if req_field not in item:
                    raise RuntimeError(f"Missing required field {req_field!r} in CLI output for {name}")
            expected = normalize_ws(case_meta[name]["expected"])
            raw_obs = normalize_ws(item["text"])
            ver_obs = normalize_ws(strip_monitor_header(item["decoded_verified"]))
            oan1_obs = normalize_ws(strip_monitor_header(item["oan1_document"]))
            all_obs = normalize_ws(strip_monitor_header(item["decoded_all"]))

            re_d = edit_distance(expected, raw_obs)
            ve_d = edit_distance(expected, ver_obs)
            oe_d = edit_distance(expected, oan1_obs)
            ae_d = edit_distance(expected, all_obs)
            raw_edits += re_d
            ver_edits += ve_d
            oan1_edits += oe_d
            all_edits += ae_d
            total_chars += len(expected)
            raw_exact += int(re_d == 0)
            ver_exact += int(ve_d == 0)
            oan1_exact += int(oe_d == 0)
            verified_words_total += int(item["verified_words"])
            uncertain_words_total += int(item["uncertain_words"])
            max_tiles = max(max_tiles, int(item["tiles"]))

            rows.append({
                "name": name,
                "width": case_meta[name]["width"],
                "height": case_meta[name]["height"],
                "scale": item["scale"],
                "tiles": item["tiles"],
                "det_calls": item["det_calls"],
                "rec_calls": item["rec_calls"],
                "det_batches": item.get("det_batches"),
                "rec_batches": item.get("rec_batches"),
                "words": item["words"],
                "verified_words": item["verified_words"],
                "uncertain_words": item["uncertain_words"],
                "oan1_text": oan1_obs,
                "raw_edits": re_d,
                "verified_edits": ve_d,
                "oan1_edits": oe_d,
                "all_edits": ae_d,
                "expected_chars": len(expected),
                "total_ms": item["timing"]["total_ms"],
                "compute_device": item["compute_device"],
                "inference_device": item["inference_device"],
                "det_param_sha256": item["det_param_sha256"],
                "det_bin_sha256": item["det_bin_sha256"],
                "rec_param_sha256": item["rec_param_sha256"],
                "rec_bin_sha256": item["rec_bin_sha256"],
            })

        if seen_names != set(case_meta.keys()):
            missing = sorted(set(case_meta.keys()) - seen_names)
            raise RuntimeError(f"Missing cases in CLI output: {missing}")

        worker_check = None
        if args.worker and first_case_bgra is not None:
            worker_check = verify_worker_pipe(
                args.worker, args.manifest, args.det_key, args.rec_key,
                args.dict, first_case_bgra[0], first_case_bgra[1], first_case_bgra[2],
                args.scale, args.backend, args.fp32, args.manifest_sha256)

    total_words = verified_words_total + uncertain_words_total
    summary = {
        "suite": args.suite,
        "scale": args.scale,
        "backend": args.backend,
        "fp16": not args.fp32,
        "cases": len(rows),
        "max_tiles": max_tiles,
        "expected_chars": total_chars,
        "raw_exact": raw_exact,
        "raw_edits": raw_edits,
        "raw_cer_pct": round(100.0 * raw_edits / max(1, total_chars), 4),
        "verified_exact": ver_exact,
        "verified_edits": ver_edits,
        "verified_cer_pct": round(100.0 * ver_edits / max(1, total_chars), 4),
        "oan1_exact": oan1_exact,
        "oan1_edits": oan1_edits,
        "oan1_cer_pct": round(100.0 * oan1_edits / max(1, total_chars), 4),
        "all_edits": all_edits,
        "all_cer_pct": round(100.0 * all_edits / max(1, total_chars), 4),
        "verified_words": verified_words_total,
        "uncertain_words": uncertain_words_total,
        "verified_rate_of_recognized_pct": round(100.0 * verified_words_total / max(1, total_words), 2),
        "worker_pipe_check": worker_check,
        "results": rows,
    }
    if args.out:
        args.out.parent.mkdir(parents=True, exist_ok=True)
        args.out.write_text(json.dumps(summary, indent=2) + "\n", encoding="utf-8")

    print(json.dumps({k: v for k, v in summary.items() if k != "results"}, indent=2))
    if args.require_multitile and max_tiles <= 1:
        print("FAIL: expected at least one multi-tile scene (max_tiles <= 1)", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
