"""Shipping CUDA targets, read from the msvc-cuda-release preset (the authority).

CMake (cmake/CudaTargets.cmake), runtime packaged_gpu, tools/setup_local.py and
installer/build_msi.py derive their target lists from that preset. The MSI CAB
IDs and the independent verify_msi.ps1 audit declare their own lists on purpose;
`--check` fails when they drift from the preset.
"""
from __future__ import annotations
import argparse
from dataclasses import dataclass
import json
import pathlib
import re
import xml.etree.ElementTree as ET

ROOT = pathlib.Path(__file__).resolve().parents[1]
PRESET = "msvc-cuda-release"


def release_architectures(root: pathlib.Path = ROOT, *, spark: bool = False) -> list[str]:
    presets = json.loads((root / "CMakePresets.json").read_text(encoding="utf-8"))["configurePresets"]
    release = next(p for p in presets if p["name"] == ("msvc-spark" if spark else PRESET))
    targets = release["cacheVariables"]["CMAKE_CUDA_ARCHITECTURES"].split(";")
    if not all(re.fullmatch(r"[1-9][0-9]*-(real|virtual)", t) for t in targets):
        raise ValueError(f"{PRESET} CUDA targets must be <sm>-real or <sm>-virtual: {targets}")
    if len(set(targets)) != len(targets) or not any(t.endswith("-real") for t in targets):
        raise ValueError(f"{PRESET} requires unique targets including a native architecture")
    return targets


def builder_targets(architectures: list[str]) -> list[str]:
    """TensorRT builder resources: one per native SM, plus the PTX resource."""
    return ["sm" + t.removesuffix("-real") for t in architectures if t.endswith("-real")] + ["ptx"]


def builder_dll(target: str) -> str:
    return f"nvinfer_builder_resource_{target}_11.dll"


@dataclass(frozen=True)
class InstallerMedia:
    app: str
    cuda: str
    tensorrt: dict[str, str]

    def disk_id_for(self, relative: str) -> str:
        if relative.startswith("runtime/"):
            return self.tensorrt.get(relative.removeprefix("runtime/"), self.cuda)
        return self.app


def installer_media(builders: list[str], root: pathlib.Path = ROOT) -> InstallerMedia:
    """Map runtime files to embedded WiX cabinets, using the declared Media IDs."""
    package = ET.parse(root / "installer/Package.wxs")
    disks = {}
    ids = set()
    for medium in package.findall("./{*}Package/{*}Media"):
        disk = medium.attrib["Id"]
        cabinet = medium.attrib["Cabinet"]
        if medium.get("EmbedCab") != "yes":
            raise ValueError(f"WiX cabinet must be embedded: {cabinet}")
        if not re.fullmatch(r"[1-9][0-9]*", disk) or disk in ids or cabinet in disks:
            raise ValueError(f"Invalid or duplicate WiX Media ID or cabinet: {disk}, {cabinet}")
        ids.add(disk)
        disks[cabinet] = disk
    app, cuda, nvinfer = "app.cab", "cuda_nvrtc.cab", "trt_nvinfer.cab"
    resources = {builder_dll(target): f"trt_{target}.cab" for target in builders}
    expected = {app, cuda, nvinfer, *resources.values()}
    if disks.keys() != expected:
        raise ValueError(f"Package.wxs cabinets differ from the required set: {sorted(expected ^ disks.keys())}")
    # The parser shares the NVRTC cabinet. Each builder has its own cabinet.
    trt = {"nvinfer_11.dll": disks[nvinfer], "nvonnxparser_11.dll": disks[cuda]}
    trt.update({name: disks[cab] for name, cab in resources.items()})
    return InstallerMedia(disks[app], disks[cuda], trt)


def check(root: pathlib.Path = ROOT, cmake_sms: str | None = None) -> list[str]:
    problems = []
    if release_architectures(root, spark=True) != ["121-real", "121-virtual"]:
        problems.append("Windows ARM64 must target RTX Spark SM121 with PTX")
    builders = builder_targets(release_architectures(root))
    if cmake_sms is not None:
        native_sms = ",".join(target.removeprefix("sm") for target in builders if target != "ptx")
        if cmake_sms != native_sms:
            problems.append(f"CMake runtime architectures {cmake_sms} != preset architectures {native_sms}")
    expected = set(builders)
    try:
        installer_media(builders, root)
    except ValueError as error:
        problems.append(str(error))
    audit = re.search(r"(?m)^\s*foreach\s*\(\s*\$target\s+in\s+([^)]+)\)", (root / "installer/verify_msi.ps1").read_text(encoding="utf-8"))
    audited = set(re.findall(r"'([^']+)'", audit[1])) if audit else set()
    if audited != expected:
        problems.append(f"verify_msi.ps1 builders {sorted(audited)} != preset builders {sorted(expected)}")
    return problems


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--check", action="store_true", help="Compare independent installer declarations with the preset")
    parser.add_argument("--root", type=pathlib.Path, default=ROOT)
    parser.add_argument("--cmake-sms", help="Native architectures passed to the runtime header by CMake")
    args = parser.parse_args()
    if not args.check:
        print(";".join(release_architectures(args.root)))
        return 0
    problems = check(args.root, args.cmake_sms)
    for problem in problems:
        print(problem)
    return 1 if problems else 0


if __name__ == "__main__":
    raise SystemExit(main())
