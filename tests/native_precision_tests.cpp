#include "native_precision.hpp"
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <stdexcept>
#include <string_view>

using okuread::prototype::native_precision::Float16;

namespace {
std::uint16_t f16(float value) { return Float16(std::bit_cast<std::uint32_t>(value)); }
void require(bool condition, const char* reason) {
    if (!condition) throw std::runtime_error(reason);
}
void require_throws(float value, std::string_view prefix) {
    try {
        (void)f16(value);
    } catch (const std::runtime_error& error) {
        if (std::string_view(error.what()).starts_with(prefix)) return;
        throw std::runtime_error(std::string("Unexpected error: ") + error.what());
    }
    throw std::runtime_error("Expected Float16 conversion to reject value.");
}
} // namespace

int main() {
    // Signed zeros and exact normals.
    require(f16(0.0F) == 0x0000u, "+0");
    require(f16(-0.0F) == 0x8000u, "-0");
    require(f16(1.0F) == 0x3c00u, "1.0");
    require(f16(-2.5F) == 0xc100u, "-2.5");
    require(f16(65504.0F) == 0x7bffu, "max_normal");
    require(f16(-65504.0F) == 0xfbffu, "-max_normal");

    // Round-to-nearest-even ties in normal range (1.0 + half-ULP -> even 0x3c00; 1.0 + 1.5 ULP -> even 0x3c02).
    require(f16(1.0F + 0.00048828125F) == 0x3c00u, "normal_tie_even_down");
    require(f16(1.0F + 0.00146484375F) == 0x3c02u, "normal_tie_odd_up");

    // Subnormal preservation (critical for LayerNorm epsilons 1e-5 and 1e-6).
    require(f16(1e-5F) == 0x00a8u, "eps_1e-5");
    require(f16(1e-6F) == 0x0011u, "eps_1e-6");
    require(f16(5.960464477539063e-8F) == 0x0001u, "min_subnormal");
    require(f16(-5.960464477539063e-8F) == 0x8001u, "-min_subnormal");
    // Half of min subnormal ties to even (0); strictly above rounds up to 0x0001.
    require(f16(2.9802322387695312e-8F) == 0x0000u, "subnormal_tie_zero");
    require(f16(2.9802325e-8F) == 0x0001u, "subnormal_above_half");
    require(f16(-1e-10F) == 0x8000u, "underflow_preserves_sign");

    // Boundary overflow and non-finite rejection.
    require_throws(65520.0F, "Native FP16 weight overflow");
    require_throws(-65520.0F, "Native FP16 weight overflow");
    require_throws(1e6F, "Native FP16 weight overflow");
    require_throws(std::numeric_limits<float>::infinity(), "Non-finite native FP16 weight");
    require_throws(-std::numeric_limits<float>::infinity(), "Non-finite native FP16 weight");
    require_throws(std::numeric_limits<float>::quiet_NaN(), "Non-finite native FP16 weight");

    std::puts("{\"event\":\"native_precision_tests\",\"passed\":true}");
    return 0;
}
