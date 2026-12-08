"""Snapshot the pinned, local OkuFlow OCR sources and their quoted includes."""
from __future__ import annotations
import argparse
import hashlib
import json
import pathlib
import posixpath
import re
import subprocess

PIN = "c0e33a22bcdd9e711a114d3c155134b36242534d"
ROOT = pathlib.Path(__file__).resolve().parents[1]
ROOTS = (
    "src/cuda/uct_kernels.cu", "src/common/uct_native_precision.hpp",
    "src/common/uct_paddle_processing.cpp", "src/common/uct_tensorrt.cpp",
    "include/okuflow/common/uct_model_pins.hpp", "scripts/uct/pins.json",
    "scripts/uct/bf16-models.json", "LICENSE", "COMMERCIAL.md", "CLA.md",
)

def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--source", type=pathlib.Path, required=True)
    parser.add_argument("--rendering",action="store_true",help="Snapshot the owner-requested rendering/geometry closure separately")
    args = parser.parse_args()
    def git(*command: str) -> bytes:
        return subprocess.check_output(["git", "-C", str(args.source), *command])
    available = set(git("ls-tree", "-r", "--name-only", PIN).decode().splitlines())
    destination = ROOT / "third_party" / "okuflow"
    roots=("src/ui/ultra_clear_text_overlay.cpp","src/common/ultra_clear_text.cpp") if args.rendering else ROOTS
    pending = list(roots)
    inventory = {}
    while pending:
        path = pending.pop()
        if path in inventory:
            continue
        if path not in available:
            raise RuntimeError(f"Pinned source is missing: {path}")
        data = git("show", f"{PIN}:{path}")
        edges = []
        for quoted in re.findall(rb'^\s*#\s*include\s*"([^"\r\n]+)"', data, re.M):
            include = quoted.decode("utf-8")
            candidates = (posixpath.normpath(posixpath.join(posixpath.dirname(path), include)),
                          "include/" + include, include)
            resolved = next((candidate for candidate in candidates if candidate in available), None)
            if resolved is None:
                raise RuntimeError(f"Unresolved local include {include} in {path}")
            edges.append(resolved)
            pending.append(resolved)
        target = destination / pathlib.PurePosixPath(path)
        target.parent.mkdir(parents=True, exist_ok=True)
        if target.exists() and target.read_bytes() != data:
            raise RuntimeError(f"Pristine snapshot changed; refusing overwrite: {path}")
        if not target.exists():
            target.write_bytes(data)
        inventory[path] = {"sha256": hashlib.sha256(data).hexdigest(),
                           "lines": len(data.splitlines()), "local_includes": sorted(set(edges)),
                           "disposition": "pristine reference; not compiled wholesale"}
    manifest = {"schema": 1, "repository": "Cem-Kaya/oku_flow", "commit": PIN,
                "roots": roots, "files": dict(sorted(inventory.items()))}
    payload = (json.dumps(manifest, indent=2, ensure_ascii=False) + "\n").encode()
    manifest_path = destination / ("provenance-rendering.json" if args.rendering else "provenance.json")
    if manifest_path.exists() and manifest_path.read_bytes() != payload:
        raise RuntimeError("Existing provenance differs; review instead of replacing it.")
    if not manifest_path.exists():
        manifest_path.write_bytes(payload)
    print(json.dumps({"snapshot_files": len(inventory), "commit": PIN,
                      "manifest_sha256": hashlib.sha256(payload).hexdigest()}))

if __name__ == "__main__":
    main()
