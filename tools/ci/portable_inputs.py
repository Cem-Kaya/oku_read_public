"""Fetch and verify build-only inputs for the Windows portable CI job."""
import argparse
import hashlib
import json
from pathlib import Path
import shutil
import struct
import sys
import tarfile
from urllib.request import urlopen
from zipfile import ZipFile

import zstandard

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools/directml"))
from prepare import PACKAGES  # noqa: E402
from stage_models import expected_assets, verify  # noqa: E402

NUGET = "https://api.nuget.org/v3-flatcontainer"
CONDA = "https://conda.anaconda.org/conda-forge"
PADDLE = "https://raw.githubusercontent.com/PaddlePaddle/PaddleOCR/5cf92330404ea5860077b488557bdce2268e980e"


def fetch(url, path, sha256):
    path.parent.mkdir(parents=True, exist_ok=True)
    if not path.exists():
        print("Downloading", path.name, flush=True)
        with urlopen(url, timeout=120) as response, path.open("xb") as output:
            shutil.copyfileobj(response, output, 1024 * 1024)
    with path.open("rb") as stream:
        if hashlib.file_digest(stream, "sha256").hexdigest() != sha256:
            raise ValueError(f"SHA-256 mismatch for {path}")
    return path


def unpack(package, output, names):
    # Only read the named binaries and notices. Never run package install scripts.
    wanted = set(names)
    output.mkdir(parents=True, exist_ok=True)
    with ZipFile(package) as archive:
        for name in archive.namelist():
            if not name.endswith(".tar.zst"):
                continue
            with archive.open(name) as entry, zstandard.ZstdDecompressor().stream_reader(entry) as reader:
                with tarfile.open(fileobj=reader, mode="r|") as bundle:
                    for member in bundle:
                        if member.isfile() and member.name in wanted:
                            (output / Path(member.name).name).write_bytes(bundle.extractfile(member).read())
                            wanted.remove(member.name)
    if wanted:
        raise ValueError(f"Missing files in {package}: {sorted(wanted)}")


def tools(work):
    downloads, host = work / "downloads", work / "host"
    for name, digest, files in (
        ("shaderc-2026.4-hef10606_1.conda", "d73088bb4b4fc388252d53c1aba4522891c131b7020815198776668e47616caa",
         ["glslc.exe", "shaderc.dll"]),
        ("spirv-tools-2026.4-h49e36cd_2.conda", "933e40fe9ca887a63ef742260f0ed801cda317354806504d864764a4ed9749e1",
         ["SPIRV-Tools.dll", "SPIRV-Tools-opt.dll"]),
        ("spirv-cross-1.4.363.0-h18f690b_1.conda", "919233b420236e56441579f7ed7a4d7ca0c2018236aeabf93dfe9ca8980de01b",
         ["spirv-cross.exe"]),
    ):
        package = fetch(f"{CONDA}/win-64/{name}", downloads / name, digest)
        unpack(package, host, ["Library/bin/" + file for file in files])

    name = "microsoft.direct3d.dxc.1.9.2609.5.nupkg"
    package = fetch(f"{NUGET}/microsoft.direct3d.dxc/1.9.2609.5/{name}", downloads / name,
                    "73cfa082245918c2cc1ec6740250eb7377e83a757b3b3a3e16e0d71535bfbfc3")
    with ZipFile(package) as archive:
        for binary in ("dxc.exe", "dxcompiler.dll", "dxil.dll"):
            (host / binary).write_bytes(archive.read("build/native/bin/x64/" + binary))

    # The ARM64 redist also contains x64 emulation files. Only stage native CRT imports.
    name = "vc14_runtime-14.44.35211-h8b6bdd8_46.conda"
    package = fetch(f"{CONDA}/win-arm64/{name}", downloads / name,
                    "7cff73a59582b24a7c71f8a3e4c1a1f4f98cd0e2407f705eb55297aeca241f84")
    unpack(package, work / "crt", ["info/licenses/LICENSE.RTF", "Library/bin/msvcp140.dll",
                                   "Library/bin/msvcp140_1.dll", "Library/bin/msvcp140_atomic_wait.dll",
                                   "Library/bin/vcruntime140.dll"])


def dictionary(config):
    # Same pinned Paddle YAML subset and CTC blank/space order as tools/setup_local.py.
    entries = [""]
    for line in config.split("\n  character_dict:\n", 1)[1].splitlines():
        if not line.startswith("  - "):
            break
        value = line[4:]
        if value.startswith("'") and value.endswith("'"):
            value = value[1:-1].replace("''", "'")
        elif value.startswith('"'):
            value = json.loads(value)
        entries.append(value)
    entries.append(" ")
    data = bytearray(b"ORDICT01" + struct.pack("<I", len(entries)))
    for entry in entries:
        raw = entry.encode("utf-8")
        data.extend(struct.pack("<I", len(raw)) + raw)
    return data


def models(folder):
    pins = json.loads((ROOT / "third_party/okuflow/scripts/uct/pins.json").read_text(encoding="utf-8"))
    for task in ("det", "rec"):
        pin, = (p for p in pins["models"] if p["directory"] == task + "/medium")
        url = f"https://huggingface.co/{pin['repository']}/resolve/{pin['revision']}"
        for name in (["inference.onnx", "inference.yml"] if task == "rec" else ["inference.onnx"]):
            fetch(f"{url}/{name}", folder / pin["directory"] / name, pin["files"][name])
    rec = folder / "rec/medium"
    output = rec / "dictionary.bin"
    output.write_bytes(dictionary((rec / "inference.yml").read_text(encoding="utf-8")))
    verify(output, expected_assets()["models/rec/medium/dictionary.bin"])
    fetch(f"{PADDLE}/LICENSE", folder / "MODEL_LICENSES.txt",
          "3840c5c0c61c294264d2dd77b8777be6ddd90121ef4e0e64abcd22edea581d6e")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--work", required=True, type=Path)
    work = parser.parse_args().work.resolve()
    tools(work)
    models(work / "models")
    for name, version in (("microsoft.ml.onnxruntime.directml", "1.24.4"), ("microsoft.ai.directml", "1.15.4")):
        archive = fetch(f"{NUGET}/{name}/{version}/{name}.{version}.nupkg",
                        work / "deps/directml" / (name + ".zip"), PACKAGES[name])
        arm = work / "deps/directml-arm64" / archive.name
        arm.parent.mkdir(parents=True, exist_ok=True)
        arm.hardlink_to(archive)


if __name__ == "__main__":
    main()
