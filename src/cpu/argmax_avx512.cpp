#include "argmax.hpp"
#include "argmax_wide.hpp"
#include <immintrin.h>

namespace okuread::cpu {
int avx512_argmax(const float* p,int count) noexcept {
    // Nonnegative IEEE float bits sort as unsigned integers. A negative
    // value (including -0), infinity or NaN wins over any valid score.
    // Recheck exceptional rows in scalar code so signed zero stays valid.
    auto maximum=_mm512_setzero_si512();
    int i=0;
    for (;i+16<=count;i+=16) {
        const auto v=_mm512_loadu_si512(p+i);
        maximum=_mm512_mask_max_epu32(maximum,0xffff,maximum,v);
    }
    alignas(64) std::uint32_t lanes[16];
    _mm512_store_si512(lanes,maximum);
    const auto best=highest(lanes,16,p,i,count);
    if (best>bits(1.0001f)) return scalar_argmax(p,count);
    const auto target=_mm512_set1_epi32(static_cast<int>(best));
    for (i=0;i+16<=count;i+=16) {
        const auto v=_mm512_loadu_si512(p+i);
        const auto matches=static_cast<unsigned>(_mm512_cmpeq_epi32_mask(v,target));
        if (matches) return i+first_lane(matches);
    }
    for (;i<count;++i) if (bits(p[i])==best) return i;
    return -1;
}
}
