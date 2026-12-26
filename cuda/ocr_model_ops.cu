// The class head of the recognizers, which TensorRT runs poorly. It runs inside
// the engines as a plugin (src/prototype/model_plugins.cpp).
#include <okuread/prototype/model_ops.hpp>
#include <cuda_fp16.h>
#include <stdexcept>
#include <cfloat>

namespace okuread::prototype::gpu {
namespace {
// One (best class, its logit, softmax normalizer, space term) per timestep and
// range of classes. Each partial sum is relative to its running maximum. A NaN or
// infinite logit always reaches the normalizer, so the merged score is NaN and
// the decoder refuses the row, as it does for a bad probability.
struct ClassPart { float best;int id;float sum;float space; };
static_assert(sizeof(ClassPart)==class_part_bytes);
// Rescale the smaller partial sum before adding. Empty lanes have zero
// mass and a finite sentinel, including in the incomplete final range.
__device__ __forceinline__ float combine(float a,float b,float x,float y) {
    return x>y ? a+b*__expf(y-x) : b+a*__expf(x-y);
}

#if __CUDA_ARCH__ >= 800 || !defined(__CUDA_ARCH__)
__device__ __forceinline__ void multiply16x8x16(float* c,const unsigned* a,const unsigned* b) {
#if defined(__CUDA_ARCH__)
    asm volatile("mma.sync.aligned.m16n8k16.row.col.f32.f16.f16.f32 {%0,%1,%2,%3},{%4,%5,%6,%7},{%8,%9},{%0,%1,%2,%3};\n"
        :"+f"(c[0]),"+f"(c[1]),"+f"(c[2]),"+f"(c[3])
        :"r"(a[0]),"r"(a[1]),"r"(a[2]),"r"(a[3]),"r"(b[0]),"r"(b[1]));
#endif
}
#endif

// features: [steps][channels]. weights: [classes rounded up to 8][16*blocks],
// zero padded. A warp scores two groups of 16 timesteps, so they share every
// weight load. The four lanes of a group hold different classes of one row.
template<int blocks,int warps>
__global__ void scoreClasses(const unsigned short* __restrict__ features,const unsigned* __restrict__ weights,const float* __restrict__ bias,
                             ClassPart* __restrict__ parts,int steps,int channels,int classes) {
#if __CUDA_ARCH__ >= 800
    constexpr int groups=2,stride=blocks*8;
    const int lane=threadIdx.x&31,warp=threadIdx.x>>5,g=lane>>2,t=lane&3;
    const int row0=(blockIdx.y*warps+warp)*16*groups,first=blockIdx.x*class_range,last=min(classes,first+class_range);
    if(row0>=steps)return;
    unsigned a[groups][blocks][4];
    const auto feature=[&](int row,int pair) {
        if(row>=steps || 2*pair>=channels)return 0U;
        const auto* p=features+static_cast<std::size_t>(row)*channels+2*pair;
        return unsigned(p[0])|(2*pair+1<channels?unsigned(p[1])<<16:0U);
    };
#pragma unroll
    for(int r=0;r<groups;++r)
#pragma unroll
        for(int k=0;k<blocks;++k) {
            const int row=row0+r*16+g,pair=k*8+t;
            a[r][k][0]=feature(row,pair);a[r][k][1]=feature(row+8,pair);
            a[r][k][2]=feature(row,pair+4);a[r][k][3]=feature(row+8,pair+4);
        }
    float best[2*groups],sum[2*groups],space[2*groups];int id[2*groups];
#pragma unroll
    for(int i=0;i<2*groups;++i) { best[i]=-FLT_MAX;sum[i]=0;space[i]=-INFINITY;id[i]=-1; }
    for(int n=first;n<last;n+=8) {
        float c[groups][4];
#pragma unroll
        for(int r=0;r<groups;++r)
#pragma unroll
            for(int j=0;j<4;++j)c[r][j]=0;
        const auto* w=weights+static_cast<std::size_t>(n+g)*stride+t;
#pragma unroll
        for(int k=0;k<blocks;++k) {
            const unsigned b[2]{w[k*8],w[k*8+4]};
#pragma unroll
            for(int r=0;r<groups;++r)multiply16x8x16(c[r],a[r][k],b);
        }
#pragma unroll
        for(int j=0;j<2;++j) {
            const int type=n+2*t+j;
            if(type>=classes)continue;
            const float offset=bias[type];
#pragma unroll
            for(int i=0;i<2*groups;++i) {
                const float logit=c[i>>1][2*(i&1)+j]+offset;
                sum[i]=isfinite(logit)?combine(sum[i],1.F,best[i],logit):NAN;
                if(logit>best[i] || id[i]<0) { best[i]=logit;id[i]=type; }
                if(type==classes-1)space[i]=logit;
            }
        }
    }
#pragma unroll
    for(int i=0;i<2*groups;++i) {
#pragma unroll
        for(int d=1;d<4;d<<=1) {
            const float other=__shfl_xor_sync(~0U,best[i],d);const int index=__shfl_xor_sync(~0U,id[i],d);
            sum[i]=combine(sum[i],__shfl_xor_sync(~0U,sum[i],d),best[i],other);
            space[i]=fmaxf(space[i],__shfl_xor_sync(~0U,space[i],d));
            // The lowest class wins ties, as in the full-tensor decoder.
            if(other>best[i] || (other==best[i] && unsigned(index)<unsigned(id[i]))) { best[i]=other;id[i]=index; }
        }
        const int row=row0+(i>>1)*16+(i&1)*8+g;
        if(t==0 && row<steps)parts[static_cast<std::size_t>(row)*gridDim.x+blockIdx.x]={best[i],id[i],sum[i],space[i]};
    }
#endif
}
__global__ void mergeClasses(const ClassPart* __restrict__ parts,int ranges,int steps,float* __restrict__ out) {
    // One warp per timestep keeps adjacent class ranges coalesced.
    const int lane=threadIdx.x&31,row=(blockIdx.x*blockDim.x+threadIdx.x)/32;
    if(row>=steps)return;
    ClassPart best{-FLT_MAX,-1,0,-INFINITY};
    const auto merge=[&](ClassPart part) {
        best.sum=combine(best.sum,part.sum,best.best,part.best);
        best.space=fmaxf(best.space,part.space);
        if(part.best>best.best || (part.best==best.best && unsigned(part.id)<unsigned(best.id))) {
            best.best=part.best;best.id=part.id;
        }
    };
    for(int k=lane;k<ranges;k+=32)merge(parts[static_cast<std::size_t>(row)*ranges+k]);
#pragma unroll
    for(int d=16;d;d>>=1) {
        merge({__shfl_down_sync(~0U,best.best,d),__shfl_down_sync(~0U,best.id,d),
               __shfl_down_sync(~0U,best.sum,d),__shfl_down_sync(~0U,best.space,d)});
    }
    if(lane)return;
    auto* result=out+static_cast<std::size_t>(row)*class_scores;
    result[0]=static_cast<float>(best.id);
    result[1]=1.F/best.sum;
    result[2]=__expf(best.space-best.best)/best.sum;
}
} // namespace

int ScoreClasses(const void* features,const void* weights,const void* bias,void* parts,float* out,int steps,int channels,int classes,cudaStream_t stream) noexcept {
    constexpr int warps=4;
    if(!features || !weights || !bias || !parts || !out || steps<1 || classes<1 || class_columns(channels)!=(channels<=128?128:192))return cudaErrorInvalidValue;
    const int ranges=class_ranges(classes);const dim3 grid(ranges,(steps+warps*32-1)/(warps*32));
    const auto launch=[&](auto kernel) {
        kernel<<<grid,warps*32,0,stream>>>(static_cast<const unsigned short*>(features),static_cast<const unsigned*>(weights),
            static_cast<const float*>(bias),static_cast<ClassPart*>(parts),steps,channels,classes);
    };
    if(channels<=128)launch(scoreClasses<8,warps>);else launch(scoreClasses<12,warps>);
    mergeClasses<<<(steps+3)/4,128,0,stream>>>(static_cast<const ClassPart*>(parts),ranges,steps,out);
    return cudaPeekAtLastError();
}
} // namespace okuread::prototype::gpu
