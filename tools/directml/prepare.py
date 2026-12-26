"""Prepare the pinned x64 or ARM64 SDK and mixed-precision models. Offline, developer-only."""
import argparse
import hashlib
import json
from pathlib import Path
import zipfile
import onnx
from onnxruntime.transformers.float16 import convert_float_to_float16

from stage_models import expected_assets, verify

# Microsoft.ML.OnnxRuntime.DirectML 1.24.4 with its declared Microsoft.AI.DirectML 1.15.4 dependency.
PACKAGES = {
    "microsoft.ml.onnxruntime.directml": "57e9f11b73437bef7a309496135d4c1f96b1a8e9ddba60013fa27bfc1d788681",
    "microsoft.ai.directml": "4e7cb7ddce8cf837a7a75dc029209b520ca0101470fcdf275c1f49736a3615b9",
}
GRAPHS = {"det/medium": "det", "det/tiny": "det-tiny", "rec/medium": "rec", "rec/small": "rec-small"}


def extract(sdk, package, digest, arch="x64"):
    path = sdk / (package + ".zip")
    if hashlib.sha256(path.read_bytes()).hexdigest() != digest:
        raise ValueError(f"Wrong package digest for {path}")
    prefix = "onnxruntime" if "onnxruntime" in package else "DirectML"
    with zipfile.ZipFile(path) as archive:
        for entry in archive.namelist():
            if entry.endswith(".h"):
                name = "include/" + Path(entry).name
            elif entry.startswith((f"runtimes/win-{arch}/native/", f"bin/{arch}-win/")) and entry.endswith((".lib", ".dll")) and "Debug" not in entry:
                name = Path(entry).name
            elif entry in ("LICENSE", "LICENSE.txt", "ThirdPartyNotices.txt"):
                name = "licenses/" + prefix + ("-ThirdPartyNotices.txt" if entry.startswith("Third") else "-LICENSE.txt")
            else:
                continue
            target = sdk / name
            target.parent.mkdir(parents=True, exist_ok=True)
            target.write_bytes(archive.read(entry))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sdk", type=Path, default=Path(".work/deps/directml"))
    parser.add_argument("--models", type=Path, default=Path(".work/models"))
    parser.add_argument("--arch", choices=("x64", "arm64"), default="x64")
    args = parser.parse_args()
    if args.arch == "arm64" and args.sdk == Path(".work/deps/directml"):
        args.sdk = Path(".work/deps/directml-arm64")
    for package, digest in PACKAGES.items():
        extract(args.sdk, package, digest, args.arch)
    expected = expected_assets(args.arch)
    source = json.loads((Path(__file__).resolve().parents[2] / "installer/ncnn-manifest.json").read_text(encoding="utf-8"))
    for task, name in GRAPHS.items():
        raw = (args.models / task / "inference.onnx").read_bytes()
        if hashlib.sha256(raw).hexdigest() != source[task]["source_onnx_sha256"]:
            raise ValueError(f"Unexpected source model {task}")
        model = convert_float_to_float16(onnx.load_model_from_string(raw), keep_io_types=True)
        data = model.SerializeToString()
        if (len(data), hashlib.sha256(data).hexdigest()) != expected[f"models/directml/{name}.onnx"]:
            raise ValueError("Conversion mismatch. Check ONNX and ONNX Runtime versions.")
        (args.models / "directml").mkdir(exist_ok=True)
        (args.models / "directml" / (name + ".onnx")).write_bytes(data)
    for name, pin in expected.items():
        verify(args.models / name[7:] if name.startswith("models/") else args.sdk / name, pin)


if __name__ == "__main__":
    main()
