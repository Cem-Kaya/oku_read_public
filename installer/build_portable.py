"""Build and read back an offline Windows ZIP from a separate installed-layout Release build."""
import argparse
import hashlib
import json
from pathlib import Path
import shutil
import zipfile

from build_msi import (COMMON_PROGRAMS, CPU_WORKER, CRT, DIRECTML_WORKER, OFFLINE_NOTICE, ONNX_ASSETS,
                       PRODUCT_LINKS, Payload, VULKAN_WORKER, check_layout, digest,
                       local_output, ncnn_assets)


def portable_files(arch):
    files = {*COMMON_PROGRAMS, CPU_WORKER, DIRECTML_WORKER, *CRT, "msvcp140_1.dll",
             "licenses/OkuFlow-LICENSE.txt", "licenses/Visual-Cpp-LICENSE.rtf",
             "licenses/Medium-model-LICENSE.txt", "licenses/NOTICE.txt", "README.txt",
             *ONNX_ASSETS}
    if arch == "x64":
        files.update((VULKAN_WORKER, "vcomp140.dll", "licenses/ncnn-LICENSE.txt", *ncnn_assets()))
    else:
        files.remove("vcruntime140_1.dll")
    return files


def write_guide(payload, arch):
    offline = OFFLINE_NOTICE if arch == "x64" else (
        "The included models support ONNX Runtime on CPU or DirectML.\n")
    (payload.root / "licenses/NOTICE.txt").write_text(
        "OkuRead\nGPL-3.0-only with an NVIDIA linking exception or a separate commercial license.\n"
        + PRODUCT_LINKS + "\nLocal whole-screen OCR using PaddleOCR PP-OCRv6 Medium, Small and Tiny.\n" + offline
        + "Microsoft Visual C++ runtime terms are included separately.\n",
        encoding="utf-8", newline="\r\n")
    payload.record("licenses/NOTICE.txt")
    vulkan = ("Vulkan requires a compatible graphics driver that provides vulkan-1.dll.\n"
              if arch == "x64" else "")
    (payload.root / "README.txt").write_text(
        f"OkuRead for Windows {arch}\n\n"
        "Extract the whole archive to a new folder. Keep all files together.\n"
        "Quit any running copy of OkuRead from the notification area, then open oku_read.exe.\n"
        "The default shortcut Ctrl+Alt+G opens or closes the reading overlay.\n"
        "Models are included. No model downloads or installer are needed.\n"
        + offline + vulkan +
        "\nSettings are stored in your Windows user profile and can be shared with an installed copy.\n"
        "Before moving or removing the folder, turn off Start with Windows if enabled and quit OkuRead.\n"
        "For updates, extract a fresh folder instead of overwriting existing files.\n"
        "See licenses/NOTICE.txt for license and privacy links.\n",
        encoding="utf-8", newline="\r\n")
    payload.record("README.txt")


def write_archive(path, payload):
    # ZipInfo defaults to a fixed timestamp. Do not inherit developer paths,
    # timestamps, permissions, stale files or shortcuts from the build tree.
    with zipfile.ZipFile(path, "x") as archive:
        for row in sorted(payload.files, key=lambda item: item["path"]):
            info = zipfile.ZipInfo("OkuRead/" + row["path"])
            info.create_system = 0
            info.external_attr = 0x20
            info.compress_type = zipfile.ZIP_DEFLATED
            with (payload.root / row["path"]).open("rb") as source, archive.open(info, "w") as target:
                shutil.copyfileobj(source, target, 1024 * 1024)


def verify_archive(path, rows, arch):
    expected = {row["path"]: row for row in rows}
    if len(expected) != len(rows) or expected.keys() != portable_files(arch):
        raise ValueError("Unexpected portable payload inventory.")
    with zipfile.ZipFile(path) as archive:
        if archive.namelist() != ["OkuRead/" + name for name in sorted(expected)]:
            raise ValueError("Unexpected portable ZIP entries.")
        for name, row in expected.items():
            info = archive.getinfo("OkuRead/" + name)
            if info.file_size != row["bytes"] or info.file_size <= 0:
                raise ValueError(f"Wrong size for {name}.")
            with archive.open(info) as stream:
                if hashlib.file_digest(stream, "sha256").hexdigest() != row["sha256"]:
                    raise ValueError(f"Wrong SHA-256 for {name}.")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("build", "crt", "crt-license", "model-license", "output"):
        parser.add_argument("--" + name, type=Path, required=True)
    parser.add_argument("--openmp", type=Path, help="x64 OpenMP redist directory alongside the CRT")
    parser.add_argument("--arch", choices=("x64", "arm64"), default="x64")
    parser.add_argument("--version", required=True)
    args = parser.parse_args()
    if args.arch == "arm64" and args.openmp:
        parser.error("--openmp only applies to x64.")
    cache = (args.build / "CMakeCache.txt").read_text(encoding="utf-8")
    check_layout(cache, args.version, portable=True, arch=args.arch)
    out = local_output(args.output)
    out.mkdir(parents=True, exist_ok=False)
    payload = Payload(out)
    payload.stage(args, hybrid=True, arch=args.arch)
    write_guide(payload, args.arch)
    audit = payload.audit(hybrid=True, arch=args.arch)
    path = out / f"OkuRead-{args.version}-{args.arch}-portable.zip"
    write_archive(path, payload)
    verify_archive(path, payload.files, args.arch)
    sha = digest(path)
    manifest = dict(schema=1, version=args.version, arch=args.arch, installed_layout=True,
                    runtime_offline=True, bundled_model_weights=True, bundled_device_plans=False,
                    cpu=True, directml=True, vulkan=args.arch == "x64", cuda=False,
                    payload=payload.files, imports=audit, zip=path.name, zip_sha256=sha, zip_bytes=path.stat().st_size)
    report = out / "portable-manifest.json"
    report.write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8", newline="\n")
    (out / "SHA256SUMS").write_text(f"{sha}  {path.name}\n{digest(report)}  {report.name}\n",
                                   encoding="ascii", newline="\n")
    print(json.dumps(dict(event="portable_packaged", path=str(path), sha256=sha, files=len(payload.files))))


if __name__ == "__main__":
    main()
