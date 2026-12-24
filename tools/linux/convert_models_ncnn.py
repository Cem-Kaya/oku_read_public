#!/usr/bin/env python3
"""Convert OkuRead's pinned ONNX OCR models into dynamic-shape ncnn graphs via pnnx.

Verifies each source inference.onnx SHA-256 against the pinned model table
before converting, keeps temporary pnnx artifacts inside a scratch directory
so the source model tree is never modified, and writes a SHA-256 manifest of
the generated model.ncnn.param and model.ncnn.bin files.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import pathlib
import shutil
import subprocess
import sys
import tempfile

PINNED_MODELS = (
    (
        "det/tiny",
        "193bab7a04fca699a6c82e6abb5b81bdb28177f0abd4062552b04908dafb19f8",
        "[1,3,544,960]",
        "[1,3,320,640]",
    ),
    (
        "det/medium",
        "eb13b44b25bb36f89528b68720af8a61d9cf381176107f465db1757b65d086e1",
        "[1,3,544,960]",
        "[1,3,320,640]",
    ),
    (
        "rec/small",
        "5435fd747c9e0efe15a96d0b378d5bd157e9492ed8fd80edf08f30d02fa24634",
        "[1,3,48,1024]",
        "[1,3,48,256]",
    ),
    (
        "rec/medium",
        "9c09abf0957f7968c7586464b7397b84ad2387a0497a351af40e9acc71b673ba",
        "[1,3,48,1024]",
        "[1,3,48,256]",
    ),
)


def sha256_file(path: pathlib.Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1024 * 1024), b""):
            h.update(chunk)
    return h.hexdigest()


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--models-dir", type=pathlib.Path, required=True,
                        help="Directory containing pinned det/* and rec/* ONNX models (e.g. .work/models)")
    parser.add_argument("--out-dir", type=pathlib.Path, required=True,
                        help="Destination directory for converted ncnn models (e.g. .work/models-ncnn)")
    parser.add_argument("--pnnx", default=shutil.which("pnnx") or "pnnx",
                        help="Path to the pnnx executable")
    parser.add_argument("--fp16", action="store_true",
                        help="Store weights in FP16 (default keeps FP32 weights; Vulkan still runs FP16 storage at runtime)")
    args = parser.parse_args()

    if not shutil.which(args.pnnx) and not pathlib.Path(args.pnnx).is_file():
        print(f"pnnx executable not found: {args.pnnx}", file=sys.stderr)
        return 2

    args.out_dir = args.out_dir.resolve()
    args.pnnx = pathlib.Path(shutil.which(args.pnnx) or args.pnnx).resolve()
    args.out_dir.mkdir(parents=True, exist_ok=True)
    manifest: dict[str, dict[str, object]] = {}

    for rel, expected_sha, shape1, shape2 in PINNED_MODELS:
        onnx_path = args.models_dir / rel / "inference.onnx"
        if not onnx_path.is_file():
            print(f"Skipping absent model: {onnx_path}", file=sys.stderr)
            continue
        actual_sha = sha256_file(onnx_path)
        if actual_sha != expected_sha:
            print(f"SHA-256 mismatch for {onnx_path}: expected {expected_sha}, got {actual_sha}", file=sys.stderr)
            return 1

        dest = args.out_dir / rel
        dest.mkdir(parents=True, exist_ok=True)
        out_param = dest / "model.ncnn.param"
        out_bin = dest / "model.ncnn.bin"

        with tempfile.TemporaryDirectory(prefix="okuread_pnnx_", dir=args.out_dir) as tmp:
            tmp_dir = pathlib.Path(tmp)
            # Keep all converter sidecars outside the input tree, including on Windows.
            local_onnx = tmp_dir / "inference.onnx"
            shutil.copyfile(onnx_path, local_onnx)
            cmd = [
                str(args.pnnx),
                str(local_onnx),
                f"inputshape={shape1}",
                f"inputshape2={shape2}",
                f"fp16={1 if args.fp16 else 0}",
                f"ncnnparam={out_param}",
                f"ncnnbin={out_bin}",
            ]
            print(f"Converting {rel} ({shape1} / {shape2})...", flush=True)
            subprocess.run(cmd, cwd=tmp_dir, check=True)

        manifest[rel] = {
            "source_onnx_sha256": actual_sha,
            "param_sha256": sha256_file(out_param),
            "param_bytes": out_param.stat().st_size,
            "bin_sha256": sha256_file(out_bin),
            "bin_bytes": out_bin.stat().st_size,
            "fp16_weights": bool(args.fp16),
        }

    manifest_path = args.out_dir / "manifest.json"
    manifest_path.write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8", newline="\n")
    print(f"Wrote verified ncnn manifest: {manifest_path}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
