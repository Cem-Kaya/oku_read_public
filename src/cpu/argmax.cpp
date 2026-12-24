#include "argmax.hpp"
#include <algorithm>
#include <bit>
#include <cstdint>
#if defined(_M_ARM64) || defined(__aarch64__)
#ifdef _MSC_VER
#include <arm64_neon.h>
#else
#include <arm_neon.h>
#endif
#endif
#ifdef OKUREAD_X86_SIMD
#include <emmintrin.h>
#ifdef _MSC_VER
#include <intrin.h>
#endif
#endif

namespace okuread::cpu {
namespace {
int finish(const float* p, int count, int first, int best) noexcept {
    for (int i=first;i<count;++i) {
        if (!(p[i]>=0 && p[i]<=1.0001f)) return -1;
        if (p[i]>p[best]) best=i;
    }
    return best;
}
}
int scalar_argmax(const float* p,int count) noexcept { return finish(p,count,0,0); }

#ifdef OKUREAD_X86_SIMD
int avx2_argmax(const float*,int) noexcept;
int avx512_argmax(const float*,int) noexcept;
namespace {
int sse2_argmax(const float* p,int classes) noexcept {
    int best=0, k=0;
    // SSE2 is part of the x64 baseline. Validate every lane, including
    // NaN, and retain the first index on ties just like the scalar loop.
    const auto zero=_mm_setzero_ps(), upper=_mm_set1_ps(1.0001f);
    auto maxima=zero, valid=_mm_cmpeq_ps(zero,zero);
    for (;k+4<=classes;k+=4) {
        const auto v=_mm_loadu_ps(p+k);
        valid=_mm_and_ps(valid,_mm_and_ps(_mm_cmpge_ps(v,zero),_mm_cmple_ps(v,upper)));
        maxima=_mm_max_ps(maxima,v);
    }
    if (_mm_movemask_ps(valid)!=15) return -1;
    if (k) {
        alignas(16) float lanes[4];
        _mm_store_ps(lanes,maxima);
        const auto target=_mm_set1_ps(*std::max_element(lanes,lanes+4));
        for (int i=0;i<k;i+=4) {
            const auto matches=static_cast<unsigned>(_mm_movemask_ps(_mm_cmpeq_ps(_mm_loadu_ps(p+i),target)));
            if (matches) { best=i+std::countr_zero(matches); break; }
        }
    }
    return finish(p,classes,k,best);
}

struct Support { bool avx2{}, avx512{}; };
Support detect() noexcept {
#ifdef _MSC_VER
    int regs[4]{};
    __cpuid(regs,0);
    if (regs[0]<7) return {};
    __cpuidex(regs,1,0);
    // OSXSAVE, AVX, F16C and FMA. Never execute XGETBV without OSXSAVE.
    constexpr int mask=(1<<27)|(1<<28)|(1<<29)|(1<<12);
    if ((regs[2]&mask)!=mask) return {};
    const auto state=_xgetbv(0);
    __cpuidex(regs,7,0);
    const auto features=static_cast<unsigned>(regs[1]);
    // MSVC /arch:AVX2 permits BMI1, BMI2 and LZCNT, including for scalar tails.
    constexpr unsigned narrow=(1u<<3)|(1u<<5)|(1u<<8);
    if ((state&6)!=6 || (features&narrow)!=narrow) return {};
    __cpuid(regs,static_cast<int>(0x80000000u));
    if (static_cast<unsigned>(regs[0])<0x80000001u) return {};
    __cpuid(regs,static_cast<int>(0x80000001u));
    if (!(regs[2]&(1<<5))) return {};
    // MSVC /arch:AVX512 also permits DQ, CD, BW and VL instructions.
    constexpr unsigned wide=(1u<<16)|(1u<<17)|(1u<<28)|(1u<<30)|(1u<<31);
    return {true,(state&0xe6)==0xe6 && (features&wide)==wide};
#else
    // The compiler runtime also checks OS support for extended register state.
    return {bool(__builtin_cpu_supports("avx2")),bool(__builtin_cpu_supports("avx512f"))};
#endif
}
}
#endif

#if defined(_M_ARM64) || defined(__aarch64__)
namespace {
// Advanced SIMD is part of the supported ARM64 OS targets. Use integer
// comparisons to catch non-finite data even in the last vector.
int neon_argmax(const float* p,int count) noexcept {
    auto maximum=vdupq_n_u32(0);
    int i=0;
    for (;i+4<=count;i+=4)
        maximum=vmaxq_u32(maximum,vreinterpretq_u32_f32(vld1q_f32(p+i)));
    auto best=vmaxvq_u32(maximum);
    for (;i<count;++i) best=std::max(best,std::bit_cast<std::uint32_t>(p[i]));
    if (best>std::bit_cast<std::uint32_t>(1.0001f)) return scalar_argmax(p,count);
    const auto target=vdupq_n_u32(best);
    for (i=0;i+4<=count;i+=4)
        if (vmaxvq_u32(vceqq_u32(vreinterpretq_u32_f32(vld1q_f32(p+i)),target))) break;
    for (;i<count;++i) if (std::bit_cast<std::uint32_t>(p[i])==best) return i;
    return -1;
}
}
#endif

Argmax available_argmax(Isa isa) noexcept {
#if defined(_M_ARM64) || defined(__aarch64__)
    if (isa==Isa::neon) return neon_argmax;
#endif
    if (isa==Isa::scalar) return scalar_argmax;
#ifdef OKUREAD_X86_SIMD
    static const auto support=detect();
    if (isa==Isa::sse2) return sse2_argmax;
    if (isa==Isa::avx2 && support.avx2) return avx2_argmax;
    if (isa==Isa::avx512 && support.avx512) return avx512_argmax;
#endif
    return nullptr;
}

Argmax best_argmax() noexcept {
    static const auto selected=[] {
        for (Isa isa : {Isa::neon,Isa::avx512,Isa::avx2,Isa::sse2})
            if (auto fn=available_argmax(isa)) return fn;
        return &scalar_argmax;
    }();
    return selected;
}
}
