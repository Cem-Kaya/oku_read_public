"""Window-free Windows packaging checks. No SDK, GPU, WiX or model files."""
import hashlib
import io
from pathlib import Path
import struct
import unittest
from unittest.mock import Mock, patch
import zipfile

import build_msi
import build_portable
from directml.stage_models import expected_assets


class DirectMLPackageTests(unittest.TestCase):
    def test_worker_pins_and_staging(self):
        assets = expected_assets()
        ncnn = build_msi.ncnn_assets()
        hashes = [assets[f"models/directml/{task}.onnx"][1].encode("ascii") for task in ("det", "rec")]
        cpu_hashes = [assets[path][1].encode("ascii") for path in build_msi.CPU_GRAPHS]
        workers = {build_msi.DIRECTML_WORKER: b"\0".join(hashes), build_msi.CPU_WORKER: b"\0".join(cpu_hashes),
                   build_msi.VULKAN_WORKER: ncnn[build_msi.NCNN_MANIFEST][1].encode("ascii")}
        build = Path("build folder")
        crt = Path("x64/Microsoft.VC145.CRT")
        copied = {}

        def copy(source, relative, expected=None):
            copied[relative] = (source, expected)
            result = Mock()
            result.read_bytes.return_value = workers.get(relative)
            return result

        with patch.object(build_msi, "verify_staged", return_value=assets), \
             patch.object(build_msi, "verify") as verify, patch.object(Path, "is_file", return_value=True):
            for worker in workers:
                for incomplete in hashes + cpu_hashes:
                    with patch.dict(workers, {worker: incomplete}), self.assertRaisesRegex(ValueError, "Rebuild " + worker):
                        build_msi.copy_offline_payload(build, copy, crt, None)
            verify.reset_mock()
            copied.clear()
            build_msi.copy_offline_payload(build, copy, crt, None)
            self.assertEqual(set(copied), {*assets, *ncnn, *workers, "msvcp140_1.dll", "vcomp140.dll",
                                           "licenses/ncnn-LICENSE.txt"})
            self.assertEqual(copied["vcomp140.dll"][0], Path("x64/Microsoft.VC145.OpenMP/vcomp140.dll"))
            for name, (_, sha) in (assets | ncnn).items():
                self.assertEqual(copied[name], (build / name, sha))
            for name, pin in ncnn.items():
                verify.assert_any_call(build / name, pin)
            verify.side_effect = ValueError("damaged conversion")
            with self.assertRaisesRegex(ValueError, "damaged conversion"):
                build_msi.copy_offline_payload(build, copy, crt, None)
            copied.clear()
            build_msi.copy_offline_payload(build, copy, crt, None, "arm64")
            self.assertEqual(set(copied), {*assets, build_msi.CPU_WORKER, build_msi.DIRECTML_WORKER, "msvcp140_1.dll"})
            with patch.object(build_msi, "verify_staged", side_effect=ValueError("damaged model")):
                with self.assertRaisesRegex(ValueError, "damaged model"):
                    build_msi.copy_offline_payload(build, copy, crt, None)

    def test_worker_isolation(self):
        native = ["onnxruntime.dll", "directml.dll"]
        build_msi.check_imports(build_msi.DIRECTML_WORKER, native, True)
        build_msi.check_imports("oku_read_worker.exe", ["nvcuda.dll"], False)
        build_msi.check_imports(build_msi.CPU_WORKER, ["onnxruntime.dll"], True)
        build_msi.check_imports(build_msi.VULKAN_WORKER, ["vulkan-1.dll", "vcomp140.dll"], True)
        for worker, deps in ((build_msi.CPU_WORKER, native), (build_msi.CPU_WORKER, ["kernel32.dll"]),
                             (build_msi.CPU_WORKER, ["onnxruntime.dll", "nvcuda.dll"]),
                             (build_msi.VULKAN_WORKER, ["vulkan-1.dll", "ncnn.dll"]),
                             (build_msi.VULKAN_WORKER, ["vulkan-1.dll", "onnxruntime.dll"]),
                             (build_msi.VULKAN_WORKER, ["vcomp140.dll"])):
            with self.subTest(worker=worker, deps=deps), self.assertRaises(ValueError):
                build_msi.check_imports(worker, deps, True)
        for dependency in ("nvcuda.dll", "nvinfer_11.dll", "ncnn.dll", "vulkan-1.dll", "python311.dll"):
            with self.subTest(dependency=dependency), self.assertRaises(ValueError):
                build_msi.check_imports(build_msi.DIRECTML_WORKER, native + [dependency], True)
        for path in ("oku_read.exe", "oku_read_worker.exe", "oku_read_setup_gpu.exe"):
            for hybrid in (True, False):
                with self.subTest(path=path, hybrid=hybrid), self.assertRaises(ValueError):
                    build_msi.check_imports(path, native, hybrid)

    def test_layout(self):
        base = ("CMAKE_PROJECT_VERSION:STATIC=1.2.3\nCMAKE_BUILD_TYPE:STRING=Release\n"
                "OKUREAD_INSTALLED_LAYOUT:BOOL=ON\n")
        for mode in ("hybrid", "cuda", "x64", "arm64", "spark"):
            msi = mode in ("hybrid", "cuda", "spark")
            flags = dict(BUILD_INSTALLER=msi, ENABLE_CUDA=msi, ENABLE_DIRECTML=mode != "cuda",
                         ENABLE_VULKAN=mode in ("hybrid", "x64"))
            if msi:
                flags["TENSORRT_RTX"] = mode == "spark"
            cache = base + "".join(f"OKUREAD_{key}:BOOL={'ON' if flag else 'OFF'}\n" for key, flag in flags.items())
            kwargs = dict(portable=not msi, cuda_only=mode == "cuda", arch="arm64" if mode in ("arm64", "spark") else "x64")
            build_msi.check_layout(cache, "1.2.3", **kwargs)
            for key in ("INSTALLED_LAYOUT", *flags):
                with self.subTest(mode=mode, key=key), self.assertRaises(ValueError):
                    build_msi.check_layout(cache.replace(key + ":", key + "_MISSING:"), "1.2.3", **kwargs)

    def test_pe_architecture_and_delayed_import(self):
        for arch, machine, other in (("x64", 0x8664, "arm64"), ("arm64", 0xaa64, "x64")):
            pe = bytearray(1024)
            struct.pack_into("<I", pe, 60, 64)
            struct.pack_into("<4sHH12xH", pe, 64, b"PE\0\0", machine, 1, 240)
            struct.pack_into("<H", pe, 88, 0x20b)
            struct.pack_into("<I", pe, 88 + 108, 16)
            struct.pack_into("<I", pe, 88 + 112 + 13 * 8, 4096)
            struct.pack_into("<IIII", pe, 88 + 240 + 8, 512, 4096, 512, 512)
            struct.pack_into("<II", pe, 512, 1, 4160)
            pe[576:586] = b"nvcuda.dll"
            path = Mock()
            path.open.side_effect = lambda _: io.BytesIO(pe)
            self.assertEqual(build_msi.imports(path, arch), ["nvcuda.dll"])
            with self.assertRaisesRegex(ValueError, "Expected " + other):
                build_msi.imports(path, other)

    def test_portable_files_and_readback(self):
        for arch in ("x64", "arm64"):
            names = build_portable.portable_files(arch)
            self.assertTrue({build_msi.CPU_WORKER, build_msi.DIRECTML_WORKER, *expected_assets(arch)} <= names)
            self.assertFalse(names.intersection((*build_msi.MSI_PROGRAMS, "vulkan-1.dll", "oku_read_setup_actions.dll")))
            self.assertFalse(any(name.startswith(("setup/", "runtime/")) or name.endswith(".lnk") for name in names))
            for name in (build_msi.VULKAN_WORKER, "vcomp140.dll", "licenses/ncnn-LICENSE.txt", *build_msi.ncnn_assets()):
                self.assertEqual(name in names, arch == "x64")
        # A tiny in-memory fixture exercises content and membership checks.
        row = dict(path="fixture", bytes=3, sha256=hashlib.sha256(b"abc").hexdigest())
        payload = Mock(files=[row], root=Path("generated"))
        data, repeat = io.BytesIO(), io.BytesIO()
        with patch.object(Path, "open", side_effect=lambda _: io.BytesIO(b"abc")):
            build_portable.write_archive(data, payload)
            build_portable.write_archive(repeat, payload)
        self.assertEqual(data.getvalue(), repeat.getvalue())
        with patch.object(build_portable, "portable_files", return_value={"fixture"}):
            build_portable.verify_archive(data, [row], "x64")
            with self.assertRaisesRegex(ValueError, "SHA-256"):
                build_portable.verify_archive(data, [dict(row, sha256="0" * 64)], "x64")
            with zipfile.ZipFile(data, "a") as archive:
                archive.writestr("OkuRead/unexpected.lnk", b"x")
            with self.assertRaisesRegex(ValueError, "entries"):
                build_portable.verify_archive(data, [row], "x64")


if __name__ == "__main__":
    unittest.main()
