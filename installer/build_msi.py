"""Package an installed-layout build. No model download or engine reuse here.

All outputs must be new directories under the local work storage (OKUREAD_WORK_DIR
or <repo>/.work). The MSI downloads CUDA assets only when required.
Device plans are prepared offline on first read, or explicitly during setup.
This script does not install or launch the application.
"""
import argparse
import hashlib
from html.parser import HTMLParser
import json
import os
import shutil
from pathlib import Path
import re
import struct
import subprocess
import sys
import time
import uuid
import xml.etree.ElementTree as ET

NS = "http://wixtoolset.org/schemas/v4/wxs"
ET.register_namespace("", NS)
REPO_ROOT = Path(__file__).resolve().parents[1]
STORAGE = Path(os.environ.get("OKUREAD_WORK_DIR") or (REPO_ROOT / ".work"))
sys.path.insert(0, str(REPO_ROOT / "tools"))
from cuda_targets import InstallerMedia, builder_targets, installer_media, release_architectures  # noqa: E402
from directml.stage_models import verify, verify_staged  # noqa: E402
COMMON_PROGRAMS = ("oku_read.exe", "oku_read_document.exe", "oku_read_snapshot_decoder.exe")
MSI_PROGRAMS = ("oku_read_worker.exe", "oku_read_setup_gpu.exe")
CRT = ("msvcp140.dll", "msvcp140_atomic_wait.dll", "vcruntime140.dll", "vcruntime140_1.dll")
DIRECTML_WORKER = "oku_read_directml_worker.exe"
CPU_WORKER = "oku_read_cpu_worker.exe"
VULKAN_WORKER = "oku_read_vulkan_worker.exe"
DIRECTML_DLLS = ("onnxruntime.dll", "onnxruntime_providers_shared.dll", "directml.dll")
TASKS = ("det/medium", "det/tiny", "rec/medium", "rec/small")
CPU_GRAPHS = tuple(f"models/{task}/inference.onnx" for task in TASKS)
DIRECTML_GRAPHS = tuple(f"models/directml/{name}.onnx" for name in ("det", "det-tiny", "rec", "rec-small"))
ONNX_ASSETS = {*CPU_GRAPHS, *DIRECTML_GRAPHS, "onnxruntime.dll", "onnxruntime_providers_shared.dll", "DirectML.dll",
               "models/rec/medium/dictionary.bin",
               "licenses/DirectML-LICENSE.txt", "licenses/DirectML-ThirdPartyNotices.txt",
               "licenses/onnxruntime-LICENSE.txt", "licenses/onnxruntime-ThirdPartyNotices.txt"}
DICTIONARY_SHA = "81cd1b0b70ba51cf7e7706cb9835c2b781f22f6b647863d4cd31b2c389ee787a"
CUDA_IMPORTS = ("tensorrt_", "nvcuda", "cudart", "nvrtc", "nvinfer", "nvonnxparser", "cublas", "cudnn", "nvjitlink")
NCNN_MANIFEST = "models/ncnn/manifest.json"
PRODUCT_LINKS = ("Privacy: https://okuread.okuflow.com/privacy/\n"
                 "License: https://okuread.okuflow.com/license/\n")
OFFLINE_NOTICE = ("The included models support ONNX Runtime on CPU or DirectML and ncnn on Vulkan. "
                  "See licenses for the runtime, model and third-party notices.\n")


def check_layout(cache, version, *, portable=False, cuda_only=False, arch="x64"):
    if not re.fullmatch(r"[0-9]+\.[0-9]+\.[0-9]+", version):
        raise ValueError("Use a three-part release version.")
    settings = dict(re.findall(r"^(\w+):\w+=(.*)$", cache, re.MULTILINE))
    if settings.get("CMAKE_BUILD_TYPE") != "Release" or settings.get("CMAKE_PROJECT_VERSION") != version:
        raise ValueError("Package only a Release build matching --version.")
    flags = dict(INSTALLED_LAYOUT=True, BUILD_INSTALLER=not portable, ENABLE_CUDA=not portable,
                 ENABLE_DIRECTML=not cuda_only, ENABLE_VULKAN=not cuda_only and arch == "x64")
    if not portable:
        flags["TENSORRT_RTX"] = arch == "arm64"
    for key, enabled in flags.items():
        values = ("ON", "TRUE", "YES", "Y", "1") if enabled else ("OFF", "FALSE", "NO", "N", "0")
        if settings.get("OKUREAD_" + key, "").upper() not in values:
            raise ValueError(f"Package requires OKUREAD_{key}={values[0]}. Use --cuda-only only for a CUDA-only MSI.")


def check_imports(relative, dependencies, hybrid):
    directml = hybrid and (relative == DIRECTML_WORKER or relative.lower() in DIRECTML_DLLS)
    vulkan = hybrid and relative == VULKAN_WORKER
    cpu = hybrid and relative == CPU_WORKER
    if not dependencies:
        raise ValueError(f"No imports in {relative}.")
    if relative not in MSI_PROGRAMS and not relative.startswith("runtime/") and any(dep.startswith(CUDA_IMPORTS) for dep in dependencies):
        raise ValueError(f"{relative} must be independent of CUDA/TensorRT.")
    if relative == DIRECTML_WORKER and not {"onnxruntime.dll", "directml.dll"}.issubset(dependencies):
        raise ValueError("The DirectML worker must import ONNX Runtime and DirectML.")
    if cpu and "onnxruntime.dll" not in dependencies:
        raise ValueError("The CPU worker must import ONNX Runtime.")
    if vulkan and "vulkan-1.dll" not in dependencies:
        raise ValueError("The Vulkan worker must import the system Vulkan loader.")
    for dep in dependencies:
        if vulkan and dep in ("vulkan-1.dll", "vcomp140.dll"):
            continue
        if cpu and dep == "onnxruntime.dll":
            continue
        if ("qt6" in dep or "python" in dep or dep.startswith(("vulkan-", "ncnn", "vcomp", "libomp", "libiomp"))
                or (dep.startswith(("onnxruntime", "directml")) and not (directml and dep in DIRECTML_DLLS))):
            raise ValueError(f"Unexpected dependency {dep} in {relative}.")


def ncnn_assets():
    # Git may check out the reference text with CRLF. The staged manifest
    # itself must match the original LF bytes used by the worker.
    data = (REPO_ROOT / "installer/ncnn-manifest.json").read_bytes().replace(b"\r\n", b"\n")
    manifest = json.loads(data)
    assets = {NCNN_MANIFEST: (len(data), hashlib.sha256(data).hexdigest())}
    for task in TASKS:
        for kind in ("param", "bin"):
            entry = manifest[task]
            size, sha = entry[kind + "_bytes"], entry[kind + "_sha256"]
            if entry["fp16_weights"] is not False or size <= 0 or not re.fullmatch("[0-9a-f]{64}", sha):
                raise ValueError(f"Invalid ncnn pin for {task}/{kind}.")
            assets[f"models/ncnn/{task}/model.ncnn.{kind}"] = (size, sha)
    return assets


def copy_offline_payload(build, copy, crt, openmp, arch="x64"):
    assets = verify_staged(build, arch=arch)
    if assets.keys() != ONNX_ASSETS:
        raise ValueError("Unexpected ONNX Runtime payload inventory.")
    if assets["models/rec/medium/dictionary.bin"][1] != DICTIONARY_SHA:
        raise ValueError("DirectML and CUDA dictionaries differ.")
    ncnn = ncnn_assets() if arch == "x64" else {}
    for relative, pin in ncnn.items():
        verify(build / relative, pin)
    # An older executable left after a partial rebuild could otherwise
    # reject every graph even though the staged files themselves are valid.
    graphs = {DIRECTML_WORKER: DIRECTML_GRAPHS,
              CPU_WORKER: CPU_GRAPHS, VULKAN_WORKER: (NCNN_MANIFEST,)}
    pins = assets | ncnn
    workers = [DIRECTML_WORKER, CPU_WORKER]
    if ncnn:
        workers.append(VULKAN_WORKER)
    for name in workers:
        binary = copy(build / name, name).read_bytes()
        for graph in graphs[name]:
            if pins[graph][1].encode("ascii") not in binary:
                raise ValueError(f"Rebuild {name} with the pinned SHA-256 for {graph}.")
    for relative, (_, sha) in pins.items():
        copy(build / relative, relative, sha)
    copy(crt / "msvcp140_1.dll", "msvcp140_1.dll")
    if not ncnn:
        return
    copy(REPO_ROOT / "installer/ncnn-LICENSE.txt", "licenses/ncnn-LICENSE.txt")
    if openmp is None:
        openmp = crt.with_suffix(".OpenMP")
    if not (openmp / "vcomp140.dll").is_file():
        raise ValueError("Pass --openmp pointing to the x64 Microsoft.VC*.OpenMP redist directory.")
    copy(openmp / "vcomp140.dll", "vcomp140.dll")


def digest(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def local_output(path):
    path = path.resolve()
    if not path.is_relative_to(STORAGE.resolve()) or path == STORAGE.resolve():
        raise ValueError(f"Installer output must be a new directory under OkuRead work storage ({STORAGE}).")
    return path


def imports(path, arch="x64"):
    """Inspect PE imports via bounded reads without loading any executable or vendor DLL."""
    with path.open("rb") as stream:
        stream.seek(0, os.SEEK_END)
        file_size = stream.tell()
        def read_at(pos, count):
            if pos < 0 or pos + count > file_size:
                raise ValueError(f"PE offset out of range: {path.name}")
            stream.seek(pos)
            chunk = stream.read(count)
            if len(chunk) != count:
                raise ValueError(f"Truncated PE read: {path.name}")
            return chunk
        pe = struct.unpack("<I", read_at(0x3c, 4))[0]
        header = read_at(pe, 24)
        machine = {"x64": 0x8664, "arm64": 0xaa64}[arch]
        if header[:4] != b"PE\0\0" or struct.unpack_from("<H", header, 4)[0] != machine:
            raise ValueError(f"Expected {arch} PE: {path.name}")
        sections, optsize = struct.unpack_from("<H", header, 6)[0], struct.unpack_from("<H", header, 20)[0]
        optional = pe + 24
        opt = read_at(optional, optsize)
        if struct.unpack_from("<H", opt, 0)[0] != 0x20b:
            raise ValueError("Only PE32+ payloads are supported.")
        sec_bytes = read_at(optional + optsize, 40 * sections)
        mappings = [struct.unpack_from("<IIII", sec_bytes, 40 * i + 8) for i in range(sections)]
        def offset(rva):
            for virtual, address, rawsize, raw in mappings:
                if address <= rva < address + max(virtual, rawsize):
                    return raw + rva - address
            raise ValueError("Invalid PE import mapping.")
        result = []
        # IMAGE_IMPORT_DESCRIPTOR and ImgDelayDescr both name dependencies.
        for directory, size, name_index in ((1, 20, 3), (13, 32, 1)):
            if struct.unpack_from("<I", opt, 108)[0] <= directory:
                continue
            rva = struct.unpack_from("<I", opt, 112 + 8 * directory)[0]
            if not rva:
                continue
            start = offset(rva)
            for index in range(512):
                descriptor = read_at(start + size * index, size)
                if not any(descriptor):
                    break
                name_rva = struct.unpack_from("<I", descriptor, name_index * 4)[0]
                stream.seek(offset(name_rva))
                raw_name = stream.read(256)
                result.append(raw_name[:raw_name.index(b"\0")].decode("ascii").lower())
            else:
                raise ValueError("PE import count exceeds the package audit bound.")
        return result


class Payload:
    """One allowlisted file inventory for staging, import auditing and packaging."""

    def __init__(self, out):
        self.root = out / "payload"
        self.root.mkdir()
        self.files = []

    def record(self, relative, expected=None):
        target = self.root / relative
        sha = digest(target)
        if not target.stat().st_size or (expected and sha != expected):
            raise ValueError(f"Empty or changed payload file: {relative}")
        self.files.append(dict(path=relative, bytes=target.stat().st_size, sha256=sha))

    def copy(self, source, relative, expected=None):
        before = digest(source)
        if expected and before != expected:
            raise ValueError(f"Pinned asset differs: {relative}")
        target = self.root / relative
        target.parent.mkdir(parents=True, exist_ok=True)
        # Immutable SDK/model inputs stay linked. Build products must remain
        # independent of later relinks, and CRT sources may be on another volume.
        if any(source.resolve().is_relative_to((STORAGE / folder).resolve()) for folder in ("sdks", "models")):
            os.link(source, target)
        else:
            shutil.copy2(source, target)
        self.record(relative, before)
        return target

    def stage(self, args, hybrid, arch="x64", model_license_sha=None):
        for name in COMMON_PROGRAMS:
            self.copy(args.build / name, name)
        for name in CRT:
            # The ARM64 redist's _1 is for x64 emulation. Native ARM64
            # uses vcruntime140.dll alone. The audit checks this below.
            if arch == "arm64" and name == "vcruntime140_1.dll":
                continue
            self.copy(args.crt / name, name)
        if hybrid:
            copy_offline_payload(args.build, self.copy, args.crt, args.openmp, arch)
        self.copy(REPO_ROOT / "third_party/okuflow/LICENSE", "licenses/OkuFlow-LICENSE.txt")
        self.copy(args.crt_license, "licenses/Visual-Cpp-LICENSE.rtf")
        self.copy(args.model_license, "licenses/Medium-model-LICENSE.txt", model_license_sha)

    def audit(self, hybrid, arch="x64"):
        audit = {}
        names = {row["path"].lower() for row in self.files}
        if len(names) != len(self.files):
            raise ValueError("Duplicate payload filename.")
        for row in self.files:
            name = row["path"]
            if name.lower().endswith((".exe", ".dll")):
                dependencies = imports(self.root / name, arch)
                check_imports(name, dependencies, hybrid)
                for dll in dependencies:
                    if dll.startswith(("vcomp", "msvcp", "vcruntime", "concrt")) and dll not in names:
                        raise ValueError(f"Missing app-local dependency {dll} in {name}.")
                audit[name] = dependencies
        return audit


class ArticleText(HTMLParser):
    def __init__(self):
        super().__init__(); self.active = False; self.text = []
    def handle_starttag(self, tag, attrs):
        if tag == "article": self.active = True
        if self.active and tag in ("p", "h1", "h2", "h3", "li", "br"): self.text.append("\n")
    def handle_endtag(self, tag):
        if self.active and tag in ("p", "h1", "h2", "h3", "li"): self.text.append("\n")
        if tag == "article": self.active = False
    def handle_data(self, value):
        if self.active: self.text.append(value)


def rtf_text(text):
    result = []
    for char in text:
        if char in "\\{}": result.append("\\" + char)
        elif char == "\n": result.append("\\par\n")
        elif ord(char) < 128: result.append(char)
        else:
            for unit in struct.unpack("<" + "H" * (len(char.encode("utf-16-le")) // 2), char.encode("utf-16-le")):
                result.append("\\u" + str(unit if unit < 32768 else unit - 65536) + "?")
    return "".join(result)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    for name in ("build", "sdk", "cuda", "crt", "dictionary", "trt_license", "crt_license", "model_license", "wix", "ui_extension", "output"):
        p.add_argument("--" + name.replace("_", "-"), type=Path, required=True)
    p.add_argument("--version", default="0.2.40")
    p.add_argument("--arch", choices=("x64","arm64"), default="x64")
    p.add_argument("--cuda-only", action="store_true", help="Explicitly package a CUDA-only build")
    p.add_argument("--openmp", type=Path, help="x64 OpenMP redist directory alongside the CRT")
    p.add_argument("--pins", type=Path, default=None, help="Optional local-assets-v3.json pin file")
    p.add_argument("--compression", choices=("high", "medium", "low", "none"), default="high")
    p.add_argument("--no-cab-cache", action="store_true", help="Disable reusable content-keyed CAB cache for immutable runtime DLLs")
    a = p.parse_args()
    t_start = time.perf_counter()
    cache = (a.build / "CMakeCache.txt").read_text(encoding="utf-8")
    spark = a.arch == "arm64"
    if spark and a.cuda_only:
        p.error("The ARM64 MSI requires DirectML and CPU fallback.")
    check_layout(cache, a.version, cuda_only=a.cuda_only, arch=a.arch)
    architectures = re.search(r"^CMAKE_CUDA_ARCHITECTURES:[^=]+=(.+)$", cache, re.MULTILINE)
    shipping = release_architectures(spark=spark)
    if not architectures or sorted(architectures[1].strip().split(";")) != sorted(shipping):
        raise ValueError(f"Package only the msvc-cuda-release CUDA targets {shipping}. Use msvc-prototype.")
    if spark:
        spark_pins = json.loads((REPO_ROOT / "installer/spark-arm64.json").read_text())
        media = InstallerMedia("1", "2", {"tensorrt_rtx_1_8.dll": "2", "tensorrt_onnxparser_rtx_1_8.dll": "2"})
    else:
        media = installer_media(builder_targets(shipping))
    hybrid = not a.cuda_only
    out = local_output(a.output); out.mkdir(parents=True, exist_ok=False)
    staged = Payload(out)
    payload, identities, copy = staged.root, staged.files, staged.copy
    pins_path = a.pins
    if pins_path is None:
        for candidate in (STORAGE / "sdks/local-assets-v3.json", a.sdk.parent / "local-assets-v3.json",
                          STORAGE / "local-assets-v3.json", a.sdk.parent / "local-assets-v2.json", STORAGE / "local-assets-v2.json"):
            if candidate.is_file():
                pins_path = candidate
                break
    pins = json.loads(pins_path.read_text())["files"] if pins_path else {}
    staged.stage(a, hybrid, arch=a.arch, model_license_sha=pins.get("models/MODEL_LICENSES.txt"))
    for name in MSI_PROGRAMS:
        copy(a.build / name, name)
    for name in media.tensorrt:
        expected = spark_pins["runtime/" + name][1] if spark else pins.get("bin/" + name)
        if pins_path and not expected:
            raise ValueError(f"TensorRT pin missing for {name}. Regenerate the SDK manifest.")
        copy(a.sdk / "bin" / name, "runtime/" + name, expected)
    cuda_bin = a.cuda / "bin" / a.arch
    if not cuda_bin.is_dir():
        cuda_bin = a.cuda / "bin"
    for prefix in ("nvrtc64", "nvrtc-builtins64"):
        matches = sorted(cuda_bin.glob(prefix + "_*.dll"))
        if not matches or any(not re.fullmatch(prefix + r"_[0-9_]+\.dll", dll.name) for dll in matches):
            raise ValueError(f"Expected versioned {prefix}_*.dll in {cuda_bin}")
        for dll in matches:
            copy(dll, "runtime/" + dll.name, spark_pins["runtime/" + dll.name][1] if spark else None)
    copy(a.dictionary, "setup/dictionary.bin", DICTIONARY_SHA)
    repo = Path(__file__).resolve().parents[1]
    copy(repo / "third_party/nvapi/LICENSE", "licenses/NVAPI-LICENSE.txt")
    if spark:
        copy(a.sdk / "doc/Acknowledgements.txt", "licenses/TensorRT-RTX-Acknowledgements.txt")
        copy(a.trt_license, "licenses/TensorRT-RTX-1.8-LICENSE.html")
    else:
        copy(a.trt_license, "licenses/TensorRT-11.4-LICENSE.html")
    copy(a.cuda / "LICENSE", "licenses/CUDA-LICENSE.txt")
    notice = payload / "licenses/NOTICE.txt"
    backend = "Supported NVIDIA RTX GPUs use CUDA first. " + OFFLINE_NOTICE if hybrid else ""
    if spark:
        backend = "RTX Spark uses CUDA and TensorRT for RTX. DirectML and CPU use the bundled models.\n"
    notice.write_text("OkuRead\n"
                      "GPL-3.0-only with an NVIDIA linking exception or a separate commercial license.\n"
                      f"{PRODUCT_LINKS}\n"
                      f"{backend}"
                      "Local whole-screen OCR using PaddleOCR PP-OCRv6 Medium with optional Tiny/Small accelerators.\n"
                      "NVIDIA TensorRT and CUDA are distributed under the included NVIDIA agreements, not the OkuFlow or model license.\n"
                      "Microsoft Visual C++ runtime terms are included separately.\n"
                      "Setup downloads pinned CUDA models when needed. CUDA prepares device-specific engines offline on first read.\n"
                      "No images or recognized text are saved by default.\n", encoding="utf-8")
    staged.record("licenses/NOTICE.txt")
    parser = ArticleText(); parser.feed(a.trt_license.read_text(encoding="utf-8"))
    vendor = "".join(parser.text)
    required_terms = "NVIDIA SOFTWARE LICENSE AGREEMENT" if spark else "TensorRT SUPPLEMENT"
    if "license grant" not in vendor.lower() or required_terms not in vendor:
        raise ValueError("TensorRT license article is incomplete.")
    terms = (f"OkuRead setup\n\n{backend}This per-user installer downloads Medium and optional Tiny / Small models when CUDA assets are needed. The first requested read prepares engines offline for this computer's supported NVIDIA GPUs. "
             "CUDA model downloads require an internet connection during setup. OkuRead does not download models at runtime. Setup does not capture your screen or start OCR. At launch, OkuRead asks WinGet about updates. WinGet may go online and installs only if you choose Yes.\n\n"
             f"{PRODUCT_LINKS}\n"
             "Included NVIDIA components are subject to the following NVIDIA agreement and the CUDA terms installed in licenses. "
             "Other included component notices are installed in licenses.\n\n" + vendor)
    license_rtf = out / "SetupLicense.rtf"
    license_rtf.write_text("{\\rtf1\\ansi\\deff0{\\fonttbl{\\f0 Segoe UI;}}\\f0\\fs22\n" + rtf_text(terms) + "}", encoding="ascii")
    t_staged = time.perf_counter()
    audit = staged.audit(hybrid, arch=a.arch)
    imports(a.build / "oku_read_setup_actions.dll", a.arch)
    t_audited = time.perf_counter()
    runtime_hasher = hashlib.sha256()
    for row in sorted(identities, key=lambda r: r["path"]):
        if hybrid or media.disk_id_for(row["path"]) != media.app:
            runtime_hasher.update(f"{row['path']}:{row['sha256']}\n".encode("ascii"))
    runtime_key = runtime_hasher.hexdigest()[:16]

    # One deterministic component per file. HKCU key paths correctly identify
    # per-user installation of files under LocalAppData and the Start menu.
    wix = ET.Element("{" + NS + "}Wix"); fragment = ET.SubElement(wix, "{" + NS + "}Fragment")
    directories = {"": "INSTALLFOLDER"}; removable = set()
    for row in sorted(identities, key=lambda r:r["path"]):
        parent = Path(row["path"]).parent.as_posix()
        if parent == ".": parent = ""
        parts = parent.split("/") if parent else []
        current = ""
        for part in parts:
            previous = current; current = (current + "/" + part).lstrip("/")
            if current not in directories:
                key = "D" + hashlib.sha256(current.encode()).hexdigest()[:20]; directories[current] = key
                ref = ET.SubElement(fragment, "{" + NS + "}DirectoryRef", Id=directories[previous])
                ET.SubElement(ref, "{" + NS + "}Directory", Id=key, Name=part)
        key = "F" + hashlib.sha256(row["path"].encode()).hexdigest()[:24]
        ref = ET.SubElement(fragment, "{" + NS + "}DirectoryRef", Id=directories[parent])
        component = ET.SubElement(ref, "{" + NS + "}Component", Id=key, Guid=str(uuid.uuid5(uuid.NAMESPACE_URL, "okuread-msi/" + row["path"])).upper())
        ET.SubElement(component, "{" + NS + "}File", Id=key + "File", Source=str(payload / row["path"]), DiskId=media.disk_id_for(row["path"]))
        ET.SubElement(component, "{" + NS + "}RegistryValue", Root="HKCU", Key=r"Software\OkuRead\Installer\Components", Name=key, Type="string", Value=a.version, KeyPath="yes")
        if parent not in removable:
            ET.SubElement(component, "{" + NS + "}RemoveFolder", Id=key + "Folder", Directory=directories[parent], On="uninstall")
            removable.add(parent)
    group = ET.SubElement(fragment, "{" + NS + "}ComponentGroup", Id="OkuReadPayload")
    for row in identities:
        ET.SubElement(group, "{" + NS + "}ComponentRef", Id="F" + hashlib.sha256(row["path"].encode()).hexdigest()[:24])
    files_wxs = out / "Payload.wxs"; ET.ElementTree(wix).write(files_wxs, encoding="utf-8", xml_declaration=True)
    msi = out / ("OkuRead-" + a.version + "-" + a.arch + ".msi")
    cab_cache = None
    if not a.no_cab_cache:
        cab_cache = STORAGE / "cab-cache" / f"{a.compression}-{runtime_key}"
        cab_cache.mkdir(parents=True, exist_ok=True)
    command = [str(a.wix), "build", "-arch", a.arch, "-ext", str(a.ui_extension), "-d", "Version=" + a.version,
               "-d", "CompressionLevel=" + a.compression,
               "-d", "ActionsDll=" + str(a.build / "oku_read_setup_actions.dll"), "-d", "LicenseRtf=" + str(license_rtf),
               "-d", "AppIcon=" + str(repo / "src/native/resources/okuread.ico"),
               "-pdbtype", "none", "-ct", "5", "-intermediatefolder", str(out / "wix-intermediate")]
    if cab_cache is not None:
        command.extend(["-cc", str(cab_cache)])
    command.extend([str(repo / "installer/Package.wxs"), str(files_wxs), "-o", str(msi)])
    t_wix_start = time.perf_counter()
    with (out / "wix-build.log").open("w", encoding="utf-8") as log:
        completed = subprocess.run(command, stdout=log, stderr=subprocess.STDOUT, check=False)
    t_wix_end = time.perf_counter()
    manifest = dict(schema=1, arch=a.arch, version=a.version, compression=a.compression, installed_layout=True, runtime_offline=True, update_provider="winget",
                    bundled_model_weights=hybrid, bundled_device_plans=False, payload=identities, imports=audit,
                    custom_actions_sha256=digest(a.build / "oku_read_setup_actions.dll"),
                    wix_exit=completed.returncode, msi_installed=False)
    if hybrid:
        manifest.update(directml=True, cpu=True, vulkan=not spark, tensorrt_rtx=spark)
    # This manifest is published alongside the installer. Keep the local
    # output directory in the build log only.
    if completed.returncode == 0: manifest.update(msi=msi.name, msi_sha256=digest(msi), msi_bytes=msi.stat().st_size)
    t_done = time.perf_counter()
    timings = dict(stage_s=round(t_staged - t_start, 2), audit_s=round(t_audited - t_staged, 2),
                   wix_s=round(t_wix_end - t_wix_start, 2), hash_msi_s=round(t_done - t_wix_end, 2),
                   total_s=round(t_done - t_start, 2))
    manifest["timings"] = timings
    (out / "package-manifest.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
    if completed.returncode: raise RuntimeError("WiX packaging failed; see retained wix-build.log.")
    print(json.dumps(dict(event="msi_packaged", path=str(msi), compression=a.compression, bytes=msi.stat().st_size, timings=timings, installed=False)))


if __name__ == "__main__":
    main()
