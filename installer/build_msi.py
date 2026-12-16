"""Package an installed-layout build. No model download or engine reuse here.

All outputs must be new directories under the local work storage (OKUREAD_WORK_DIR
or <repo>/.work). The MSI's deferred action downloads pinned Medium models.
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
import time
import uuid
import xml.etree.ElementTree as ET

NS = "http://wixtoolset.org/schemas/v4/wxs"
ET.register_namespace("", NS)
REPO_ROOT = Path(__file__).resolve().parents[1]
STORAGE = Path(os.environ.get("OKUREAD_WORK_DIR") or (REPO_ROOT / ".work"))
PROGRAMS = ("oku_read.exe", "oku_read_worker.exe", "oku_read_document.exe",
            "oku_read_snapshot_decoder.exe", "oku_read_setup_gpu.exe")
# One cabinet per large builder resource, matching Package.wxs. PTX is
# supplemental. First-read preparation needs the native DLL for each SM.
BUILDER_DISKS = {"ptx": "3", "sm89": "4", "sm75": "6", "sm86": "7", "sm120": "8"}
BUILDER_FILES = {f"nvinfer_builder_resource_{target}_11.dll": disk for target, disk in BUILDER_DISKS.items()}
TRT = ("nvinfer_11.dll", "nvonnxparser_11.dll", *BUILDER_FILES)
CRT = ("msvcp140.dll", "msvcp140_atomic_wait.dll", "vcruntime140.dll", "vcruntime140_1.dll")
DICTIONARY_SHA = "81cd1b0b70ba51cf7e7706cb9835c2b781f22f6b647863d4cd31b2c389ee787a"


def digest(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def local_output(path):
    path = path.resolve()
    if not path.is_relative_to(STORAGE.resolve()) or path == STORAGE.resolve():
        raise ValueError(f"Installer output must be a new directory under OkuRead work storage ({STORAGE}).")
    return path


def imports(path):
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
        if header[:4] != b"PE\0\0" or struct.unpack_from("<H", header, 4)[0] != 0x8664:
            raise ValueError(f"Not an x64 PE: {path.name}")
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
        rva = struct.unpack_from("<I", opt, 112 + 8)[0]
        if not rva:
            return []
        start, result = offset(rva), []
        for index in range(512):
            descriptor = struct.unpack("<5I", read_at(start + 20 * index, 20))
            if not any(descriptor):
                return result
            name_off = offset(descriptor[3])
            stream.seek(name_off)
            raw_name = stream.read(256)
            end = raw_name.index(b"\0")
            result.append(raw_name[:end].decode("ascii").lower())
        raise ValueError("PE import count exceeds the package audit bound.")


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
    p.add_argument("--version", default="0.2.33")
    p.add_argument("--pins", type=Path, default=None, help="Optional local-assets-v3.json pin file")
    p.add_argument("--compression", choices=("high", "medium", "low", "none"), default="high")
    p.add_argument("--no-cab-cache", action="store_true", help="Disable reusable content-keyed CAB cache for immutable runtime DLLs")
    a = p.parse_args()
    t_start = time.perf_counter()
    if not re.fullmatch(r"\d+\.\d+\.\d+", a.version): raise ValueError("Use a three-part MSI version.")
    cache = (a.build / "CMakeCache.txt").read_text()
    if "OKUREAD_INSTALLED_LAYOUT:BOOL=ON" not in cache or "OKUREAD_BUILD_INSTALLER:BOOL=ON" not in cache:
        raise ValueError("Package only a build explicitly configured for installed layout and installer helpers.")
    architectures = re.search(r"^CMAKE_CUDA_ARCHITECTURES:[^=]+=(.+)$", cache, re.MULTILINE)
    targets = architectures[1].split(";") if architectures else []
    native = {"sm" + target.removesuffix("-real") for target in targets if not target.endswith("-virtual")}
    if native != BUILDER_DISKS.keys() - {"ptx"}:
        raise ValueError("Shipping CUDA architectures must match the native TensorRT builders. Use msvc-prototype.")
    out = local_output(a.output); out.mkdir(parents=True, exist_ok=False)
    payload = out / "payload"; payload.mkdir()
    identities = []
    def copy(source, relative, expected=None):
        before = digest(source)
        if expected and before != expected: raise ValueError(f"Pinned asset differs: {relative}")
        target = payload / relative; target.parent.mkdir(parents=True, exist_ok=True)
        # Immutable SDK/model inputs stay linked. Build products must remain
        # independent of later relinks, and CRT sources may be on another volume.
        if source.resolve().is_relative_to((STORAGE / "sdks").resolve()) or source.resolve().is_relative_to((STORAGE / "models").resolve()):
            os.link(source, target)
        else:
            shutil.copy2(source, target)
        if digest(target) != before: raise ValueError("Payload changed while copying.")
        identities.append(dict(path=relative, bytes=target.stat().st_size, sha256=before))
    for name in PROGRAMS: copy(a.build / name, name)
    for name in CRT: copy(a.crt / name, name)
    pins_path = a.pins
    if pins_path is None:
        for candidate in (STORAGE / "sdks/local-assets-v3.json", a.sdk.parent / "local-assets-v3.json",
                          STORAGE / "local-assets-v3.json", a.sdk.parent / "local-assets-v2.json", STORAGE / "local-assets-v2.json"):
            if candidate.is_file():
                pins_path = candidate
                break
    pins = json.loads(pins_path.read_text())["files"] if pins_path else {}
    for name in TRT:
        expected = pins.get("bin/" + name)
        if pins_path and not expected:
            raise ValueError(f"TensorRT pin missing for {name}. Regenerate the SDK manifest.")
        copy(a.sdk / "bin" / name, "runtime/" + name, expected)
    cuda_bin = a.cuda / "bin" / "x64"
    if not cuda_bin.is_dir():
        cuda_bin = a.cuda / "bin"
    nvrtc_dlls = sorted(cuda_bin.glob("nvrtc64_*.dll")) + sorted(cuda_bin.glob("nvrtc-builtins64_*.dll"))
    if len(nvrtc_dlls) < 2:
        raise ValueError(f"Expected nvrtc64_*.dll and nvrtc-builtins64_*.dll in {cuda_bin}")
    for dll in nvrtc_dlls:
        copy(dll, "runtime/" + dll.name)
    copy(a.dictionary, "setup/dictionary.bin", DICTIONARY_SHA)
    repo = Path(__file__).resolve().parents[1]
    copy(repo / "third_party/okuflow/LICENSE", "licenses/OkuFlow-LICENSE.txt")
    copy(repo / "third_party/nvapi/LICENSE", "licenses/NVAPI-LICENSE.txt")
    copy(a.trt_license, "licenses/TensorRT-11.4-LICENSE.html")
    copy(a.crt_license, "licenses/Visual-Cpp-LICENSE.rtf")
    copy(a.model_license, "licenses/Medium-model-LICENSE.txt", pins.get("models/MODEL_LICENSES.txt"))
    copy(a.cuda / "LICENSE", "licenses/CUDA-LICENSE.txt")
    notice = payload / "licenses/NOTICE.txt"
    product_links = ("Privacy: https://okuread.okuflow.com/privacy/\n"
                     "License: https://okuread.okuflow.com/license/\n")
    notice.write_text("OkuRead\n"
                      "GPL-3.0-only with an NVIDIA linking exception or a separate commercial license.\n"
                      f"{product_links}\n"
                      "Local whole-screen OCR using PaddleOCR PP-OCRv6 Medium with optional Tiny/Small accelerators.\n"
                      "NVIDIA TensorRT and CUDA are distributed under the included NVIDIA agreements, not the OkuFlow or model license.\n"
                      "Microsoft Visual C++ runtime terms are included separately.\n"
                      "Setup downloads pinned models; first read prepares device-specific engines offline.\n"
                      "No images or recognized text are saved by default.\n", encoding="utf-8")
    identities.append(dict(path="licenses/NOTICE.txt", bytes=notice.stat().st_size, sha256=digest(notice)))
    parser = ArticleText(); parser.feed(a.trt_license.read_text(encoding="utf-8"))
    vendor = "".join(parser.text)
    if "license grant" not in vendor.lower() or "TensorRT SUPPLEMENT" not in vendor:
        raise ValueError("TensorRT license article is incomplete.")
    terms = ("OkuRead setup\n\nThis per-user installer downloads the Medium models and optional Tiny detector / Small recognizer. The first requested read prepares engines offline for this computer's supported NVIDIA GPUs. "
             "Internet is needed during setup. OkuRead does not download models at runtime. Setup does not capture your screen or start OCR.\n\n"
             f"{product_links}\n"
             "Included NVIDIA components are subject to the following NVIDIA agreement and the CUDA terms installed in licenses. "
             "Other included component notices are installed in licenses.\n\n" + vendor)
    license_rtf = out / "SetupLicense.rtf"
    license_rtf.write_text("{\\rtf1\\ansi\\deff0{\\fonttbl{\\f0 Segoe UI;}}\\f0\\fs22\n" + rtf_text(terms) + "}", encoding="ascii")
    t_staged = time.perf_counter()
    audit = {}
    for row in identities:
        path = payload / row["path"]
        if path.suffix.lower() in (".exe", ".dll"):
            dependencies = imports(path); audit[row["path"]] = dependencies
            if any("qt6" in dep or "onnxruntime" in dep or "python" in dep for dep in dependencies):
                raise ValueError("Shipping payload acquired an unintended framework dependency.")
    t_audited = time.perf_counter()
    def disk_id_for(relative):
        if relative == "runtime/nvinfer_11.dll":
            return "2"
        if relative.startswith("runtime/"):
            return BUILDER_FILES.get(relative.removeprefix("runtime/"), "5")
        return "1"

    runtime_hasher = hashlib.sha256()
    for row in sorted(identities, key=lambda r: r["path"]):
        if disk_id_for(row["path"]) != "1":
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
        ET.SubElement(component, "{" + NS + "}File", Id=key + "File", Source=str(payload / row["path"]), DiskId=disk_id_for(row["path"]))
        ET.SubElement(component, "{" + NS + "}RegistryValue", Root="HKCU", Key=r"Software\OkuRead\Installer\Components", Name=key, Type="string", Value=a.version, KeyPath="yes")
        if parent not in removable:
            ET.SubElement(component, "{" + NS + "}RemoveFolder", Id=key + "Folder", Directory=directories[parent], On="uninstall")
            removable.add(parent)
    group = ET.SubElement(fragment, "{" + NS + "}ComponentGroup", Id="OkuReadPayload")
    for row in identities:
        ET.SubElement(group, "{" + NS + "}ComponentRef", Id="F" + hashlib.sha256(row["path"].encode()).hexdigest()[:24])
    files_wxs = out / "Payload.wxs"; ET.ElementTree(wix).write(files_wxs, encoding="utf-8", xml_declaration=True)
    msi = out / ("OkuRead-" + a.version + "-x64.msi")
    cab_cache = None
    if not a.no_cab_cache:
        cab_cache = STORAGE / "cab-cache" / f"{a.compression}-{runtime_key}"
        cab_cache.mkdir(parents=True, exist_ok=True)
    command = [str(a.wix), "build", "-arch", "x64", "-ext", str(a.ui_extension), "-d", "Version=" + a.version,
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
    manifest = dict(schema=1, version=a.version, compression=a.compression, installed_layout=True, runtime_offline=True,
                    bundled_model_weights=False, bundled_device_plans=False, payload=identities, imports=audit,
                    custom_actions_sha256=digest(a.build / "oku_read_setup_actions.dll"),
                    wix_exit=completed.returncode, msi_installed=False)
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
