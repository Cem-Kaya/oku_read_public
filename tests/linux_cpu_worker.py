"""Offscreen CPU and CUDA worker checks. No desktop or display server required."""
from pathlib import Path
import os
import struct
import subprocess
import sys
import tempfile


def generated_page():
    # A six-pixel stem makes the fixture independent of host fonts.
    glyphs = ((30,17,17,30,20,18,17), (31,16,16,30,16,16,31),
              (14,17,17,31,17,17,17), (30,17,17,17,17,17,30))
    pixels = bytearray(b"\xff" * (256 * 96 * 4))
    for letter, rows in enumerate(glyphs):
        for y, row in enumerate(rows):
            for x in range(5):
                if row & (16 >> x):
                    for dy in range(6):
                        index = (24 + y * 6 + dy) * 256 + 48 + (6 * letter + x) * 6
                        pixels[index * 4:(index + 6) * 4] = b"\0\0\0\xff" * 6
    return pixels


def main():
    worker, models = map(Path, sys.argv[1:3])
    backend = sys.argv[3] if len(sys.argv)>3 else "cpu"
    assert not any(os.getenv(name) for name in ("DISPLAY", "WAYLAND_DISPLAY", "WAYLAND_SOCKET"))
    env = dict(os.environ, VK_DRIVER_FILES="/no-vulkan")
    if backend == "cpu":
        env["CUDA_VISIBLE_DEVICES"] = ""
    elif not (models / "det/medium/inference.onnx").is_file():
        raise RuntimeError("Stage the pinned Medium models before running CUDA qualification.")
    with tempfile.TemporaryDirectory() as folder:
        page = Path(folder) / "test.bgra"
        page.write_bytes(generated_page())

        def invoke(root, kind):
            args = [worker, "--backend", backend, "--models", root, "--bgra", page,
                    "--width", "256", "--height", "96", "--session", "17", "--request", "4",
                    "--self-decode-check"]
            result = subprocess.run(args, env=env, stdout=subprocess.PIPE, timeout=420 if backend == "cuda" else 60)
            wire = result.stdout
            assert struct.unpack_from("<IIIQQ", wire) == (0x3350524F, len(wire) - 12, kind, 17, 4)
            assert result.returncode == int(kind == 104)
            return wire

        invoke(Path(folder), 104)
        if (models / "det/medium/inference.onnx").exists():
            wire = invoke(models, 103)
            assert struct.unpack_from("<Iiiii", wire, 28) == (1, 0, 0, 256, 96)
            assert b"READ" in wire.upper(), "Missing expected generated text"
            if backend == "cuda":
                assert b"READ" in invoke(models, 103).upper()
                print("Verified CUDA OCR and fresh-process plan reload")
            else:
                print("Verified CPU model execution and decoded READ without GPU drivers")
        else:
            print("Checked missing-model failure only. Stage the Medium models for recognition.")


if __name__ == "__main__":
    main()
