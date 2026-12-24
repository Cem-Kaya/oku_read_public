"""Compile one Vulkan GLSL compute shader to DXIL and embed it in a C++ header.

GLSL -> SPIR-V (glslc) -> HLSL (spirv-cross) -> signed DXIL (dxc). The Vulkan
shaders stay the only source. Nothing here is needed at run time.
"""
from __future__ import annotations

import argparse
import os
import pathlib
import re
import subprocess
import sys

# spirv-cross prints GLSL's extended multiplies unchanged and HLSL has none.
# These use only 32-bit operations, so no device needs 64-bit shader integers.
EXTENDED_MULTIPLY = """\
void umulExtended(uint a, uint b, out uint msb, out uint lsb)
{
    uint al = a & 0xffffu, ah = a >> 16, bl = b & 0xffffu, bh = b >> 16;
    uint ll = al * bl, hl = ah * bl, lh = al * bh;
    uint mid = (ll >> 16) + (hl & 0xffffu) + (lh & 0xffffu);
    msb = ah * bh + (hl >> 16) + (lh >> 16) + (mid >> 16);
    lsb = a * b;
}

void imulExtended(int a, int b, out int msb, out int lsb)
{
    uint high, low;
    umulExtended(uint(a), uint(b), high, low);
    msb = int(high - (a < 0 ? uint(b) : 0u) - (b < 0 ? uint(a) : 0u));
    lsb = int(low);
}

"""


def run(*command: object) -> None:
    result = subprocess.run([str(part) for part in command], capture_output=True, text=True,
                            encoding="utf-8", errors="replace")
    if result.returncode:
        raise RuntimeError(f"{pathlib.Path(str(command[0])).name} failed:\n{result.stdout}{result.stderr}")


def fix_hlsl(hlsl: str) -> str:
    """Add the missing helpers and check the binding layout Context relies on."""
    if re.search(r"\b[ui]mulExtended\(", hlsl):
        hlsl = EXTENDED_MULTIPLY + hlsl
    # Root constants live at b0. Pin the register instead of trusting dxc's choice.
    hlsl, blocks = re.subn(r"^(cbuffer \w+)$", r"\1 : register(b0, space0)", hlsl, flags=re.MULTILINE)
    if blocks != 1 or len(re.findall(r"\bcbuffer\b", hlsl)) != 1:
        raise RuntimeError("expected exactly one push-constant block")
    registers = re.findall(r"register\(([a-z])(\d+), space(\d+)\)", hlsl)
    if len(registers) != hlsl.count("register(") or any(space != "0" for _, _, space in registers):
        raise RuntimeError("unexpected resource register")
    uavs = sorted(int(index) for kind, index, _ in registers if kind == "u")
    if len(uavs) + 1 != len(registers) or not uavs or uavs != list(range(len(uavs))):
        raise RuntimeError(f"storage buffers must be UAVs u0..uN, got {registers}")
    return hlsl


def embed(dxil: bytes, symbol: str) -> str:
    # Container header: "DXBC", 16-byte hash, version, size. Retail runtimes
    # reject an unsigned shader, which has an all-zero hash.
    if dxil[:4] != b"DXBC" or not any(dxil[4:20]):
        raise RuntimeError("dxc produced an unsigned or invalid DXIL container")
    lines = ["#pragma once", "#include <cstdint>", "namespace okuread::directml::dxil {",
             f"inline constexpr std::uint8_t {symbol}[] = {{"]
    for i in range(0, len(dxil), 20):
        lines.append("    " + ",".join(str(byte) for byte in dxil[i:i + 20]) + ",")
    lines += ["};", "} // namespace okuread::directml::dxil"]
    return "\n".join(lines) + "\n"


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    for tool in ("glslc", "spirv-cross", "dxc"):
        parser.add_argument(f"--{tool}", required=True)
    parser.add_argument("--source", type=pathlib.Path, required=True)
    parser.add_argument("--symbol", required=True)
    parser.add_argument("--work-dir", type=pathlib.Path, required=True, help="keeps the .spv, .hlsl and .dxil")
    parser.add_argument("--header", type=pathlib.Path, required=True)
    args = parser.parse_args()

    args.work_dir.mkdir(parents=True, exist_ok=True)
    args.header.parent.mkdir(parents=True, exist_ok=True)
    spirv, hlsl, dxil = (args.work_dir / f"{args.symbol}.{ext}" for ext in ("spv", "hlsl", "dxil"))
    try:
        # Same target and optimization level as cmake/VulkanKernels.cmake.
        run(args.glslc, "--target-env=vulkan1.1", "-O", args.source, "-o", spirv)
        run(args.spirv_cross, spirv, "--hlsl", "--shader-model", "60",
            "--hlsl-force-storage-buffer-as-uav", "--output", hlsl)
        hlsl.write_text(fix_hlsl(hlsl.read_text(encoding="utf-8")), encoding="utf-8")
        # -Gis: dxc's default fast math may assume NaN and infinity never occur,
        # but the kernels must detect them in model output.
        run(args.dxc, "-nologo", "-T", "cs_6_0", "-E", "main", "-O3", "-Gis", "-WX",
            "-Qstrip_debug", "-Qstrip_reflect", "-Fo", dxil, hlsl)
        header = embed(dxil.read_bytes(), args.symbol)
        partial = args.header.with_suffix(".tmp")
        partial.write_text(header, encoding="utf-8")
        os.replace(partial, args.header)
    except (OSError, RuntimeError) as error:
        print(f"{args.source}: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
