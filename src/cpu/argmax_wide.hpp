#pragma once
#include <cstring>
#ifdef _MSC_VER
#include <intrin.h>
#endif
#include <cstdint>

namespace okuread::cpu {
namespace {
// Keep scalar helpers local to this translation unit. An out-of-line
// template compiled with optional instructions must never be picked by
// the linker to implement the same function in baseline code.
std::uint32_t bits(float value) noexcept {
    std::uint32_t result{};
    std::memcpy(&result,&value,sizeof(result));
    return result;
}
int first_lane(unsigned mask) noexcept {
#ifdef _MSC_VER
    unsigned long index{};
    _BitScanForward(&index,mask);
    return static_cast<int>(index);
#else
    return __builtin_ctz(mask);
#endif
}
std::uint32_t highest(const std::uint32_t* lanes, int width,
                      const float* values, int tail, int count) noexcept {
    std::uint32_t best{};
    for (int i=0;i<width;++i) if (lanes[i]>best) best=lanes[i];
    for (int i=tail;i<count;++i) {
        const auto value=bits(values[i]);
        if (value>best) best=value;
    }
    return best;
}
}
}
