"""Verify both draft ZIPs against the tagged source without running the payload."""
import argparse
import json
from pathlib import Path
import shutil
import tempfile
import zipfile

from build_msi import Payload, digest, ncnn_assets, verify, verify_staged
from build_portable import verify_archive


def verify_draft(folder: Path, version: str, arch: str):
    name = f"OkuRead-{version}-{arch}-portable.zip"
    path = folder / name
    report = json.loads((folder / f"portable-{arch}-manifest.json").read_bytes())
    policy = dict(schema=1, version=version, arch=arch, installed_layout=True, runtime_offline=True,
                  bundled_model_weights=True, bundled_device_plans=False, cpu=True, directml=True,
                  vulkan=arch == "x64", cuda=False, zip=name, zip_bytes=path.stat().st_size,
                  zip_sha256=digest(path))
    if any(type(report.get(k)) is not type(v) or report[k] != v for k, v in policy.items()):
        raise ValueError(f"Invalid {arch} archive identity or policy")
    rows = report["payload"]
    if sum(row["bytes"] for row in rows) > 512 * 1024 * 1024:
        raise ValueError("Portable payload exceeds the release limit")
    verify_archive(path, rows, arch)
    # verify_archive already requires the exact allowlist for this architecture.
    with tempfile.TemporaryDirectory(dir=folder) as tmp, zipfile.ZipFile(path) as archive:
        payload = Payload(Path(tmp))
        for row in rows:
            target = payload.root / row["path"]
            target.parent.mkdir(parents=True, exist_ok=True)
            with archive.open("OkuRead/" + row["path"]) as source, target.open("xb") as dest:
                shutil.copyfileobj(source, dest)
            payload.record(row["path"], row["sha256"])
        verify_staged(payload.root, arch)
        if arch == "x64":
            for relative, pin in ncnn_assets().items():
                verify(payload.root / relative, pin)
        if payload.audit(hybrid=True, arch=arch) != report["imports"]:
            raise ValueError(f"Incorrect import inventory for {arch}")
    print(f"Verified {name} with {len(rows)} files")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--directory", type=Path, required=True)
    parser.add_argument("--version", required=True)
    args = parser.parse_args()
    for target in ("x64", "arm64"):
        verify_draft(args.directory, args.version, target)
