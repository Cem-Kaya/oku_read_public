"""Prepare pinned local SDK/model assets. No network access or desktop use."""
from __future__ import annotations
import argparse
import hashlib
import json
import os
import pathlib
import struct
import uuid
import zipfile

ROOT = pathlib.Path(__file__).resolve().parents[1]
DATA = pathlib.Path(os.environ.get("OKUREAD_WORK_DIR") or (ROOT / ".work"))

def digest(path: pathlib.Path) -> str:
    checksum = hashlib.sha256()
    with path.open("rb") as stream:
        for block in iter(lambda: stream.read(1024 * 1024), b""):
            checksum.update(block)
    return checksum.hexdigest()

def store(path: pathlib.Path, payload: bytes) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    if path.exists():
        if path.read_bytes() != payload:
            raise RuntimeError(f"Existing local asset differs; refusing replacement: {path}")
        return
    temporary = path.with_name(path.name + "." + uuid.uuid4().hex + ".tmp")
    with temporary.open("xb") as stream:
        stream.write(payload)
        stream.flush()
        os.fsync(stream.fileno())
    os.rename(temporary, path)  # Nonreplacing on Windows; keep failed temporaries.

def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--upstream-data", type=pathlib.Path, required=True)
    parser.add_argument("--tensorrt-root", type=pathlib.Path, default=pathlib.Path(os.environ.get("TENSORRT_ROOT") or (DATA / "sdks/tensorrt")))
    args = parser.parse_args()
    pins = json.loads((ROOT / "third_party/okuflow/scripts/uct/pins.json").read_text())
    archive = args.upstream_data / "ocr-deps" / pins["tensorrt"]["archive"]
    if digest(archive) != pins["tensorrt"]["sha256"]:
        raise RuntimeError("Pinned TensorRT archive digest mismatch.")
    sdk = args.tensorrt_root
    presets = json.loads((ROOT / "CMakePresets.json").read_text())["configurePresets"]
    release = next(p for p in presets if p["name"] == "msvc-cuda-release")
    targets = release["cacheVariables"]["CMAKE_CUDA_ARCHITECTURES"].split(";")
    builders = {f"nvinfer_builder_resource_sm{target.removesuffix('-real')}_11.dll"
                for target in targets if not target.endswith("-virtual")}
    builders.add("nvinfer_builder_resource_ptx_11.dll")
    manifest = {"schema": 1, "tensorrt_archive_sha256": pins["tensorrt"]["sha256"], "files": {}}
    with zipfile.ZipFile(archive) as bundle:
        for entry in bundle.infolist():
            if entry.is_dir():
                continue
            parts = pathlib.PurePosixPath(entry.filename).parts
            if len(parts) < 2:
                continue
            relative = pathlib.PurePosixPath(*parts[1:])
            if ".." in relative.parts or relative.is_absolute():
                raise RuntimeError("Unsafe SDK archive path.")
            # Stage every shipping GPU's builder even on a single-GPU host.
            if relative.parts[0] not in ("include", "lib", "bin") and not any(word in relative.name.lower() for word in ("license", "notice", "sla")):
                continue
            if relative.name.startswith("nvinfer_builder_resource_") and relative.name not in builders:
                continue
            payload = bundle.read(entry)
            target = sdk / pathlib.Path(*relative.parts)
            store(target, payload)
            manifest["files"][str(relative)] = hashlib.sha256(payload).hexdigest()
    missing = sorted(name for name in builders if "bin/" + name not in manifest["files"])
    if missing:
        raise RuntimeError(f"TensorRT archive lacks required builders: {missing}")
    for pin in pins["models"]:
        if pin["tier"] != "medium":
            continue
        for name, expected in pin["files"].items():
            source = args.upstream_data / "ocr-runtime" / pin["directory"] / name
            payload = source.read_bytes()
            if hashlib.sha256(payload).hexdigest() != expected:
                raise RuntimeError(f"Pinned model digest mismatch: {pin['directory']}/{name}")
            target = DATA / "models" / pin["directory"] / name
            store(target, payload)
            manifest["files"]["models/" + pin["directory"] + "/" + name] = expected
    for name in ("MODEL_LICENSES.txt",):
        source = args.upstream_data / "ocr-runtime" / name
        if source.is_file():
            payload = source.read_bytes()
            store(DATA / "models" / name, payload)
            manifest["files"]["models/" + name] = hashlib.sha256(payload).hexdigest()
    # Same pinned YAML subset as OkuFlow LoadPaddleAssets: blank at zero,
    # single-quoted YAML escaping, JSON double quotes, one appended space.
    config=(DATA / "models/rec/medium/inference.yml").read_text(encoding="utf-8")
    dictionary=[""]
    reading=False
    for line in config.splitlines():
        if line=="  character_dict:":
            reading=True
            continue
        if not reading:
            continue
        if not line.startswith("  - "):
            break
        value=line[4:]
        if value.startswith("'") and value.endswith("'"):
            value=value[1:-1].replace("''", "'")
        elif value.startswith('"'):
            value=json.loads(value)
        if not isinstance(value,str) or not value:
            raise RuntimeError("Invalid pinned dictionary entry.")
        dictionary.append(value)
    if len(dictionary)<100:
        raise RuntimeError("Pinned dictionary is incomplete.")
    dictionary.append(" ")
    payload=b"ORDICT01"+struct.pack("<I",len(dictionary))
    for token in dictionary:
        raw=token.encode("utf-8")
        payload+=struct.pack("<I",len(raw))+raw
    store(DATA / "models/rec/medium/dictionary.bin",payload)
    dictionary_digest=hashlib.sha256(payload).hexdigest()
    manifest["files"]["models/rec/medium/dictionary.bin"]=dictionary_digest
    # The v2 inventory only pinned a single native builder. Preserve it.
    store(DATA / "sdks" / "local-assets-v3.json", (json.dumps(manifest, indent=2) + "\n").encode())
    print(json.dumps({"event": "local_assets_prepared", "files": len(manifest["files"]),
                      "models": "medium detector + medium recognizer", "network_used": False,
                      "dictionary_entries": len(dictionary), "dictionary_sha256": dictionary_digest}))

if __name__ == "__main__":
    main()
