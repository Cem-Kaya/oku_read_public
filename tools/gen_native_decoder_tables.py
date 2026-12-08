"""Regenerate src/prototype/unicode_tables.hpp from a decoder sweep.
Usage: gen_native_decoder_tables.py <sweep.json> <output unicode_tables.hpp> <oracle-label>
The oracle label records which qualified binary the tables were measured
from; keep it exact.
"""
import json
import sys


def emit(name, bits):
    words = []
    for i in range(0, 65536, 64):
        w = 0
        for j in range(64):
            if bits[i + j]:
                w |= 1 << j
        words.append(w)
    lines = ",\n    ".join("0x%016xULL" % w for w in words)
    return "inline constexpr std::array<std::uint64_t,1024> %s{\n    %s};\n" % (name, lines)


def main():
    if len(sys.argv) != 4:
        print(__doc__)
        return 2
    measured = json.load(open(sys.argv[1]))
    table = measured["bmp"]
    ranges = measured["supplementary_ranges"]
    previous = 0xffff
    for lo, hi in ranges:
        if not 0x10000 <= lo <= hi <= 0x10ffff or lo <= previous:
            raise ValueError("Invalid supplementary classification range")
        previous = hi
    if sum(hi - lo + 1 for lo, hi in ranges) != measured["supplementary_accepted"]:
        raise ValueError("Supplementary population mismatch")
    accept = [0] * 65536
    space = [0] * 65536
    for key, value in table.items():
        unit = int(key)
        accept[unit] = 1 if value["accept"] else 0
        space[unit] = 1 if value["space"] else 0
    # Units never present in decoded words (<0x20 and 0x7F rejected at decode;
    # D800-DFFF are never individually accepted; paired scalars have separate
    # measured ranges). QChar::isSpace for 0x09-0x0D is true in Qt; mark for
    # fidelity though unreachable.
    for unit in range(0x09, 0x0E):
        space[unit] = 1
    header = """#pragma once
// GENERATED from differential measurement of the qualified baseline decoder
// (%s). Do not edit by hand: regenerate
// with tools/gen_native_decoder_tables.py from a fresh sweep
// (tests/native_decoder_sweep.py) whenever the
// qualified oracle or its Qt version changes, and re-run the byte-exact
// differential suite. Bit u of accept_bits = high_risk_token loop accepts
// UTF-16 unit u with fileToken==false. Bit u of space_bits = QChar::isSpace(u).
// Supplementary scalars were separately swept in full. Their accepted ranges
// classify paired scalars only; surrogate unit bits remain zero.
#include <array>
#include <cstdint>
namespace okuread::native_decode {
%s
%s
inline bool unit_accepted(std::uint16_t u) noexcept { return (accept_bits[u >> 6] >> (u & 63)) & 1ULL; }
inline bool unit_is_space(std::uint16_t u) noexcept { return (space_bits[u >> 6] >> (u & 63)) & 1ULL; }
struct ScalarRange { std::uint32_t first, last; };
inline constexpr std::array<ScalarRange,%d> supplementary_accept{{
    %s
}};
inline bool scalar_accepted(std::uint32_t scalar) noexcept {
    std::size_t lo = 0, hi = supplementary_accept.size();
    while (lo < hi) {
        const auto mid = lo + (hi - lo) / 2;
        const auto range = supplementary_accept[mid];
        if (scalar < range.first) hi = mid;
        else if (scalar > range.last) lo = mid + 1;
        else return true;
    }
    return false;
}
}
""" % (sys.argv[3], emit("accept_bits", accept), emit("space_bits", space),
       len(ranges), ",\n    ".join("ScalarRange{0x%xU,0x%xU}" % tuple(r) for r in ranges))
    open(sys.argv[2], "w", newline="\n").write(header)
    print("accept count", sum(accept), "space count", sum(space))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
