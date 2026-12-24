#include "argmax.hpp"
#include "argmax_wide.hpp"
#include <immintrin.h>

namespace okuread::cpu {
int avx2_argmax(const float* p,int count) noexcept {
    // Nonnegative IEEE float bits sort as unsigned integers. A negative
    // value (including -0), infinity or NaN wins over any valid score.
    // Recheck exceptional rows in scalar code so signed zero stays valid.
    auto maximum=_mm256_setzero_si256();
    int i=0;
    for (;i+8<=count;i+=8) {
        const auto v=_mm256_loadu_si256(reinterpret_cast<const __m256i*>(p+i));
        maximum=_mm256_max_epu32(maximum,v);
    }
    alignas(32) std::uint32_t lanes[8];
    _mm256_store_si256(reinterpret_cast<__m256i*>(lanes),maximum);
    const auto best=highest(lanes,8,p,i,count);
    if (best>bits(1.0001f)) return scalar_argmax(p,count);
    const auto target=_mm256_set1_epi32(static_cast<int>(best));
    for (i=0;i+8<=count;i+=8) {
        const auto v=_mm256_loadu_si256(reinterpret_cast<const __m256i*>(p+i));
        const auto matches=static_cast<unsigned>(_mm256_movemask_ps(_mm256_castsi256_ps(_mm256_cmpeq_epi32(v,target))));
        if (matches) return i+first_lane(matches);
    }
    for (;i<count;++i) if (bits(p[i])==best) return i;
    return -1;
}
}
