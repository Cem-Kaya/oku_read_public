"""Run: python -B analyze_captures.py [--delete-raw]. Uses installed numpy/Pillow.
Reads ONLY this probe's named Z: BMPs; prints numbers, saves a synthetic-only
marker crop if verified, and optionally deletes the named private raw captures.
For a marker run: --marker-prefix PREFIX --rect X Y W H; prints exact color
bounds to compare with GetWindowRect (no transform assumptions).
"""
import argparse
import json
from pathlib import Path

import numpy as np
from PIL import Image

ROOT = Path(r"Z:\Projects\OkuRead\local-work-data\probes\gamebar")
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--delete-raw", action="store_true")
parser.add_argument("--marker-prefix", default="open2")
parser.add_argument("--rect", nargs=4, type=int, default=[4936, 1336, 160, 80])
args = parser.parse_args()
prefixes = ["before", "open", "after", "open2", "after2", args.marker_prefix]
paths = sorted({ROOT / f"{prefix}-{backend}.bmp" for prefix in prefixes
                for backend in ("dd", "wgc", "gdi")})
if any(path.parent.resolve() != ROOT.resolve() for path in paths):
    raise ValueError("Prefixes must remain inside the owned Z: probe folder")
images = {path.stem: np.array(Image.open(path).convert("RGB"), dtype=np.int16)
          for path in paths if path.exists()}
out = {"threshold": "max absolute RGB difference >16", "pairs": [], "marker": {}}
for left, right in [
    ("before-dd", "open-dd"), ("open-dd", "after-dd"),
    ("before-wgc", "open-wgc"), ("open-wgc", "after-wgc"),
    ("before-gdi", "open-gdi"), ("open-gdi", "after-gdi"),
    ("before-dd", "before-wgc"), ("after-dd", "after-wgc"),
    ("open-dd", "open-wgc"), ("open-wgc", "open-gdi"),
    ("open2-dd", "open2-wgc"), ("open2-wgc", "open2-gdi"),
    ("open2-dd", "after2-dd"), ("open2-wgc", "after2-wgc"),
]:
    if left not in images or right not in images:
        continue
    diff = np.abs(images[left] - images[right])
    out["pairs"].append({"left": left, "right": right,
                         "mean_abs_rgb": float(diff.mean()),
                         "changed_fraction": float((diff.max(axis=2) > 16).mean())})
x, y, w, h = args.rect
for backend in ("dd", "wgc", "gdi"):
    key = f"{args.marker_prefix}-{backend}"
    if key not in images:
        continue
    data = images[key]
    entries = {}
    for name, rgb in [("magenta", [255, 0, 255]), ("green", [0, 255, 0])]:
        ys, xs = np.where((data == rgb).all(axis=2))
        entries[name] = {"count": len(xs), "bounds": None if len(xs) == 0 else
                         [int(xs.min()), int(ys.min()), int(xs.max())+1, int(ys.max())+1]}
    crop = data[y:y+h, x:x+w]
    entries["getwindowrect_crop_mean_rgb"] = crop.mean(axis=(0, 1)).tolist()
    entries["getwindowrect_crop_center_samples"] = [crop[h//2, w//4].tolist(),
                                                     crop[h//2, 3*w//4].tolist()]
    # Retain only a crop containing exactly our two painted colors, with the
    # exact expected halves. Never save arbitrary desktop or Game Bar crops.
    pure = (crop.shape == (h, w, 3)
            and (crop[:, :w//2] == [255, 0, 255]).all()
            and (crop[:, w//2:] == [0, 255, 0]).all())
    if pure:
        dest = ROOT / f"{key}-synthetic-only.png"
        Image.fromarray(crop.astype(np.uint8)).save(dest)
        entries["synthetic_only_crop"] = str(dest)
    out["marker"][backend] = entries
print(json.dumps(out, indent=2))
if args.delete_raw:
    removed = []
    for path in paths:
        if path.exists():
            path.unlink()
            removed.append(path.name)
    print("DELETED_PRIVATE_RAW " + json.dumps(removed))
