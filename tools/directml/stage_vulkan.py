"""Stage the pinned graphs used by the Windows Vulkan worker."""
import argparse
import json
from pathlib import Path
import shutil

from stage_models import matches, ordinary, verify


def stage(models, output):
    source = models / "ncnn"
    manifest = source / "manifest.json"
    expected = {"manifest.json": (1479, "b1c5f6dbe0e97c9c2163d190a3337fa470c175681f9fb64d74b87e2c6350e060")}
    verify(manifest, expected["manifest.json"])
    pins = json.loads(manifest.read_bytes())
    for key in pins:
        for kind in ("param", "bin"):
            expected[f"{key}/model.ncnn.{kind}"] = (pins[key][kind + "_bytes"], pins[key][kind + "_sha256"])
    for name, pin in expected.items():
        verify(source / name, pin)
        ordinary(output / "models/ncnn" / name, destination=True)
    for name, pin in expected.items():
        path = output / "models/ncnn" / name
        if ordinary(path, destination=True) and matches(path, pin):
            continue
        path.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(source / name, path)
        verify(path, pin)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--models", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    stage(args.models, args.output)
