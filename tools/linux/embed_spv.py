"""Convert a compiled SPIR-V binary into a C++23 header with a constexpr uint32_t span."""
from __future__ import annotations

import pathlib
import struct
import sys


def main() -> int:
    if len(sys.argv) != 4:
        print("Usage: embed_spv.py <input.spv> <output.hpp> <symbol>", file=sys.stderr)
        return 2
    src = pathlib.Path(sys.argv[1])
    dst = pathlib.Path(sys.argv[2])
    symbol = sys.argv[3]
    data = src.read_bytes()
    if len(data) == 0 or len(data) % 4 != 0:
        print(f"Invalid SPIR-V byte length ({len(data)}) in {src}", file=sys.stderr)
        return 1
    words = struct.unpack(f"<{len(data) // 4}I", data)
    lines = [
        "#pragma once",
        "#include <array>",
        "#include <cstdint>",
        "namespace okuread::vulkan::spirv {",
        f"inline constexpr std::array<std::uint32_t, {len(words)}> {symbol} = {{",
    ]
    for i in range(0, len(words), 8):
        chunk = ", ".join(f"0x{w:08x}u" for w in words[i : i + 8])
        lines.append(f"    {chunk},")
    lines.append("};")
    lines.append("} // namespace okuread::vulkan::spirv")
    dst.parent.mkdir(parents=True, exist_ok=True)
    dst.write_text("\n".join(lines) + "\n", encoding="utf-8")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
