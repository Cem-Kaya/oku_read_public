#pragma once
// Tensor core products and FP16 helpers for the OCR model operations. Needs
// SM 8.0.
#include <cstdint>
#include <cuda_fp16.h>

namespace okuread::prototype::gpu {
namespace {
#if __CUDA_ARCH__ >= 800 || !defined(__CUDA_ARCH__)
__device__ __forceinline__ uint4 none() { return make_uint4(0,0,0,0); }
__device__ __forceinline__ __half2 pair_of(unsigned bits) { return *reinterpret_cast<__half2*>(&bits); }
__device__ __forceinline__ unsigned bits_of(__half2 pair) { return *reinterpret_cast<unsigned*>(&pair); }
__device__ __forceinline__ __half2 both(float value) { return __float2half2_rn(value); }
__device__ __forceinline__ unsigned sum(unsigned a,unsigned b) { return bits_of(__hadd2(pair_of(a),pair_of(b))); }
__device__ __forceinline__ uint4 add(uint4 a,uint4 b) { return make_uint4(sum(a.x,b.x),sum(a.y,b.y),sum(a.z,b.z),sum(a.w,b.w)); }
__device__ __forceinline__ unsigned larger(unsigned a,unsigned b) { return bits_of(__hmax2(pair_of(a),pair_of(b))); }
__device__ __forceinline__ uint4 larger(uint4 a,uint4 b) { return make_uint4(larger(a.x,b.x),larger(a.y,b.y),larger(a.z,b.z),larger(a.w,b.w)); }
template<class T> __device__ __forceinline__ unsigned shared_address(const T* pointer) { return static_cast<unsigned>(__cvta_generic_to_shared(pointer)); }

// a * b + c for eight values.
__device__ __forceinline__ uint4 add_product(uint4 a,uint4 b,uint4 c) {
    return make_uint4(bits_of(__hfma2(pair_of(a.x),pair_of(b.x),pair_of(c.x))),bits_of(__hfma2(pair_of(a.y),pair_of(b.y),pair_of(c.y))),
                      bits_of(__hfma2(pair_of(a.z),pair_of(b.z),pair_of(c.z))),bits_of(__hfma2(pair_of(a.w),pair_of(b.w),pair_of(c.w))));
}
__device__ __forceinline__ uint4 product(uint4 a,uint4 b) {
    return make_uint4(bits_of(__hmul2(pair_of(a.x),pair_of(b.x))),bits_of(__hmul2(pair_of(a.y),pair_of(b.y))),
                      bits_of(__hmul2(pair_of(a.z),pair_of(b.z))),bits_of(__hmul2(pair_of(a.w),pair_of(b.w))));
}
__device__ __forceinline__ float4 sum(float4 a,float4 b) { return make_float4(a.x+b.x,a.y+b.y,a.z+b.z,a.w+b.w); }
// Eight FP16 weights times the eight values of two shared vectors.
__device__ __forceinline__ float inner(uint4 w,const float4* values) {
    const auto a=__half22float2(pair_of(w.x)),b=__half22float2(pair_of(w.y)),c=__half22float2(pair_of(w.z)),d=__half22float2(pair_of(w.w));
    const auto u=values[0],v=values[1];
    return fmaf(a.x,u.x,fmaf(a.y,u.y,fmaf(b.x,u.z,fmaf(b.y,u.w,fmaf(c.x,v.x,fmaf(c.y,v.y,fmaf(d.x,v.z,d.y*v.w)))))));
}

// sum += a * b. a holds 16 rows with 16 inputs, b the weights of 8 outputs.
// Lane 4g+t has inputs 2t, 2t+1, 2t+8 and 2t+9 of row g and of row g+8, and
// the sums of outputs 2t and 2t+1 for both rows.
__device__ __forceinline__ void multiply(unsigned* sums,const unsigned* a,unsigned b0,unsigned b1) {
#if defined(__CUDA_ARCH__)
    asm volatile("mma.sync.aligned.m16n8k16.row.col.f16.f16.f16.f16 {%0,%1},{%2,%3,%4,%5},{%6,%7},{%0,%1};\n"
        :"+r"(sums[0]),"+r"(sums[1]):"r"(a[0]),"r"(a[1]),"r"(a[2]),"r"(a[3]),"r"(b0),"r"(b1));
#endif
}
// The operand `a` from shared memory. Lane 8m+i names row i of a quarter m:
// eight inputs of row i (m=0), of row i+8 (m=1), eight further inputs (m=2, 3).
__device__ __forceinline__ void load_operand(unsigned* a,unsigned address) {
#if defined(__CUDA_ARCH__)
    asm volatile("ldmatrix.sync.aligned.m8n8.x4.shared.b16 {%0,%1,%2,%3},[%4];\n":"=r"(a[0]),"=r"(a[1]),"=r"(a[2]),"=r"(a[3]):"r"(address));
#endif
}
// The same from memory that holds one input of eight rows side by side.
__device__ __forceinline__ void load_turned(unsigned* a,unsigned address) {
#if defined(__CUDA_ARCH__)
    asm volatile("ldmatrix.sync.aligned.m8n8.x4.trans.shared.b16 {%0,%1,%2,%3},[%4];\n":"=r"(a[0]),"=r"(a[1]),"=r"(a[2]),"=r"(a[3]):"r"(address));
#endif
}
// Half an operand: quarters 0 and 1.
__device__ __forceinline__ void load_half(unsigned* a,unsigned address) {
#if defined(__CUDA_ARCH__)
    asm volatile("ldmatrix.sync.aligned.m8n8.x2.shared.b16 {%0,%1},[%2];\n":"=r"(a[0]),"=r"(a[1]):"r"(address));
#endif
}
// A right operand for eight outputs from memory that holds eight outputs of one
// input side by side: lane 4g+t gets inputs 2t and 2t+1, then 2t+8 and 2t+9 of
// output g.
__device__ __forceinline__ void load_half_turned(unsigned* b,unsigned address) {
#if defined(__CUDA_ARCH__)
    asm volatile("ldmatrix.sync.aligned.m8n8.x2.trans.shared.b16 {%0,%1},[%2];\n":"=r"(b[0]),"=r"(b[1]):"r"(address));
#endif
}

// The weights of a layer in the order of their use, `ahead` steps before it.
// A step has `loads` pieces of 32 lanes, two products each.
template<int loads,int ahead> struct Stream {
    uint4 ring[ahead][loads];
    const uint4* next;
    __device__ __forceinline__ void start(const uint4* own) {
#pragma unroll
        for(int d=0;d<ahead;++d)
#pragma unroll
            for(int m=0;m<loads;++m)ring[d][m]=own[(d*loads+m)*32];
        next=own+ahead*loads*32;
    }
    // Adds step `step` of the current turn to the sums of one group of pixels.
    template<int tiles> __device__ __forceinline__ void use(int step,const unsigned* a,unsigned (&sums)[tiles][2]) const {
#pragma unroll
        for(int n=0;n<tiles;++n) { const auto& b=ring[step%ahead][n/2];multiply(sums[n],a,n&1?b.z:b.x,n&1?b.w:b.y); }
    }
    __device__ __forceinline__ void refill(int step) {
#pragma unroll
        for(int m=0;m<loads;++m)ring[step%ahead][m]=next[(step*loads+m)*32];
    }
    // A turn of `steps` steps is over: the next one starts at slot 0 again.
    __device__ __forceinline__ void turn(int steps) {
        next+=steps*loads*32;
        if(steps%ahead==0)return;
        uint4 moved[ahead][loads];
#pragma unroll
        for(int d=0;d<ahead;++d)
#pragma unroll
            for(int m=0;m<loads;++m)moved[d][m]=ring[(d+steps)%ahead][m];
#pragma unroll
        for(int d=0;d<ahead;++d)
#pragma unroll
            for(int m=0;m<loads;++m)ring[d][m]=moved[d][m];
    }
};
// Sums start with the bias. Lane t owns neighbouring outputs.
template<int groups,int tiles> __device__ __forceinline__ void begin(unsigned (&sums)[groups][tiles][2],const uint4* bias,int t) {
#pragma unroll
    for(int m=0;m<tiles/4;++m) {
        const auto four=bias[t*(tiles/4)+m];const unsigned value[4]{four.x,four.y,four.z,four.w};
#pragma unroll
        for(int r=0;r<groups;++r)
#pragma unroll
            for(int j=0;j<4;++j)sums[r][m*4+j][0]=sums[r][m*4+j][1]=value[j];
    }
}
template<int groups,int tiles> __device__ __forceinline__ void clear(unsigned (&sums)[groups][tiles][2]) {
#pragma unroll
    for(int r=0;r<groups;++r)
#pragma unroll
        for(int n=0;n<tiles;++n)sums[r][n][0]=sums[r][n][1]=0;
}
#endif
}
}
