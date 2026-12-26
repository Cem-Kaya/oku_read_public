// What the recognizers have between their backbone and their class head: the
// mean of 3x2 pixels, two dense layers, a filter of seven tokens and two
// transformer layers. TensorRT made about 40 small kernels of it, and most of
// their time was the gaps between them. These are four.
//
// A block has 32 tokens, so that it uses each weight for two operands. Its
// eight warps share the outputs of every layer. A layer leaves its outputs in
// the order in which the next one loads its operands. The tokens meet only in
// the attention, which reads the keys and values of all blocks. They are stored
// as weight operands, so a warp multiplies them straight from memory.
#include <okuread/prototype/text_encoder.hpp>
#include "ocr_tensor_core.cuh"
#include <algorithm>
#include <cmath>
#include <cstdint>

namespace okuread::prototype::gpu {
namespace {
using namespace encoder;

// `half` pieces of weights are fetched at once.
struct SmallText { static constexpr Sizes sizes{small_shape};static constexpr int half=8; };
struct MediumText { static constexpr Sizes sizes{medium_shape};static constexpr int half=9; };
constexpr int block_threads=warps*32;
// Operands lie in shared memory as [eight channels][token]. A line is one
// element longer than the tokens, so that the lanes of a store use different
// banks.
constexpr int line=block_tokens+1;
// The longer layers of the large kernels are loops: a third less code, and as
// fast or a little faster. The small kernels are slower with loops.
constexpr int large_kernel=100,small_kernel=1000;

#if __CUDA_ARCH__ >= 800
extern __shared__ uint4 shared_memory[];

// What one lane keeps of a layer: outputs 2t and 2t+1 of each tile, for row g
// and row g+8 of each group of 16 tokens.
template<int tiles> using Values=unsigned[groups][tiles][2];

// The `length` pieces of weights of a warp in the order of their use, half a
// ring ahead. A warp has only six counters for its pending loads, and to wait
// for one load is to wait for every later one on the same counter. So the next
// half is fetched when the wait for the present one is over, not piece by piece.
template<int half,int length> struct Supply {
    static_assert(length%half==0);
    uint4 ring[2*half];
    const uint4* own;
    __device__ __forceinline__ explicit Supply(const uint4* weights):own(weights) {
#pragma unroll
        for(int p=0;p<half;++p)ring[p]=own[p*32];
    }
    // `piece`, `turn` pieces later, is the first one of a half and in use.
    __device__ __forceinline__ void follow(int piece,int turn) {
        if(turn+piece+half>=length)return;
#pragma unroll
        for(int p=piece+half;p<piece+2*half;++p)ring[p%(2*half)]=own[(turn+p)*32];
    }
};
// sums += operands * weights for `steps` times 16 inputs. `first` is the piece
// that the layer starts with. A layer with more than `most` products is a loop.
template<int tiles,int steps,int first,int most,int half,int length> __device__ __forceinline__ void dense(Values<tiles>& sums,Supply<half,length>& supply,unsigned place) {
    constexpr int whole=4*half/tiles,turns=steps*tiles*groups>most && steps%whole==0 && whole*tiles==4*half?steps/whole:1,own=steps/turns;
    const auto part=[&](int turn,unsigned at) {
#pragma unroll
        for(int step=0;step<own;++step) {
            unsigned a[groups][4];
#pragma unroll
            for(int r=0;r<groups;++r)load_operand(a[r],at+static_cast<unsigned>((step*2*line+r*16)*16));
#pragma unroll
            for(int n=0;n<tiles;++n) {
                const int product=step*tiles+n,piece=first+product/2;const auto& b=supply.ring[piece%(2*half)];
#pragma unroll
                for(int r=0;r<groups;++r)multiply(sums[r][n],a[r],product%2?b.z:b.x,product%2?b.w:b.y);
                if(product%2==0 && piece%half==0)supply.follow(piece,turn);
            }
        }
    };
    if constexpr(turns==1)part(0,place);
    else {
#pragma unroll 1
        for(int k=0;k<turns;++k)part(k*2*half,place+static_cast<unsigned>(k*own*2*line*16));
    }
}
template<int tiles> __device__ __forceinline__ void start_with(Values<tiles>& sums,const uint4* bias,int tile,int t) {
#pragma unroll
    for(int n=0;n<tiles;++n) {
        const auto value=reinterpret_cast<const unsigned*>(bias+tile+n)[t];
#pragma unroll
        for(int r=0;r<groups;++r)sums[r][n][0]=sums[r][n][1]=value;
    }
}
template<int tiles> __device__ __forceinline__ void add_to(Values<tiles>& x,const Values<tiles>& more) {
#pragma unroll
    for(int r=0;r<groups;++r)
#pragma unroll
        for(int n=0;n<tiles;++n) { x[r][n][0]=sum(x[r][n][0],more[r][n][0]);x[r][n][1]=sum(x[r][n][1],more[r][n][1]); }
}
// The library functions for these also handle numbers below 1e-38, with twice
// the instructions.
__device__ __forceinline__ float power_of_two(float x) {
    float y=0;
#if defined(__CUDA_ARCH__)
    asm("ex2.approx.ftz.f32 %0,%1;":"=f"(y):"f"(x));
#endif
    return y;
}
__device__ __forceinline__ float one_over(float x) {
    float y=0;
#if defined(__CUDA_ARCH__)
    asm("rcp.approx.ftz.f32 %0,%1;":"=f"(y):"f"(x));
#endif
    return y;
}
constexpr float log2_e=1.442695041F;
__device__ __forceinline__ float silu(float x) { return x*one_over(1.F+power_of_two(x*-log2_e)); }
__device__ __forceinline__ unsigned silu(unsigned pair) { const auto v=__half22float2(pair_of(pair));return bits_of(__floats2half2_rn(silu(v.x),silu(v.y))); }
// Leaves values as operands: `tile` is the first of this warp.
template<int tiles> __device__ __forceinline__ void leave(uint4* operands,const Values<tiles>& values,int tile,int lane) {
    const int g=lane>>2,t=lane&3;
#pragma unroll
    for(int n=0;n<tiles;++n)
#pragma unroll
        for(int r=0;r<groups;++r)
#pragma unroll
            for(int half=0;half<2;++half)reinterpret_cast<unsigned*>(operands+(tile+n)*line+r*16+half*8+g)[t]=values[r][n][half];
}
// Layer normalization. Lanes keep their tiles, the warps share their sums.
template<int tiles> __device__ __forceinline__ void normalize(const Values<tiles>& x,Values<tiles>& y,const uint4* factors,float2* sums,float share,float eps,int tile,int warp,int lane) {
    const int g=lane>>2,t=lane&3;
#pragma unroll
    for(int r=0;r<groups;++r)
#pragma unroll
        for(int half=0;half<2;++half) {
            float one=0,two=0;
#pragma unroll
            for(int n=0;n<tiles;++n) { const auto v=__half22float2(pair_of(x[r][n][half]));one+=v.x+v.y;two=fmaf(v.x,v.x,fmaf(v.y,v.y,two)); }
#pragma unroll
            for(int d=1;d<4;d<<=1) { one+=__shfl_xor_sync(~0U,one,d);two+=__shfl_xor_sync(~0U,two,d); }
            if(!t)sums[(r*16+half*8+g)*warps+warp]=make_float2(one,two);
        }
    __syncthreads();
    float4 f[tiles];
#pragma unroll
    for(int n=0;n<tiles;++n)f[n]=reinterpret_cast<const float4*>(factors)[(tile+n)*4+t];
#pragma unroll
    for(int r=0;r<groups;++r)
#pragma unroll
        for(int half=0;half<2;++half) {
            const auto* row=sums+(r*16+half*8+g)*warps+2*t;const auto p=row[0],q=row[1];float one=p.x+q.x,two=p.y+q.y;
#pragma unroll
            for(int d=1;d<4;d<<=1) { one+=__shfl_xor_sync(~0U,one,d);two+=__shfl_xor_sync(~0U,two,d); }
            const float mean=one*share,scale=rsqrtf(fmaxf(fmaf(-mean,mean,two*share),0.F)+eps);
#pragma unroll
            for(int n=0;n<tiles;++n) {
                const auto v=__half22float2(pair_of(x[r][n][half]));
                y[r][n][half]=bits_of(__floats2half2_rn(fmaf((v.x-mean)*scale,f[n].x,f[n].z),fmaf((v.y-mean)*scale,f[n].y,f[n].w)));
            }
        }
}
// The pieces of a warp in the state between two kernels.
enum Part { queries,keys,contents,tokens_part };
template<int tiles> __device__ __forceinline__ int piece_of(int image,int blocks,int block,int warp,Part part) { return (((image*blocks+block)*warps+warp)*4+part)*tiles*32; }
template<int tiles> __device__ __forceinline__ void write(uint4* to,const Values<tiles>& v) {
#pragma unroll
    for(int p=0;p<tiles;++p) {
        const auto word=[&](int i) { return v[i/(2*tiles)][i/2%tiles][i%2]; };
        to[p*32]=make_uint4(word(4*p),word(4*p+1),word(4*p+2),word(4*p+3));
    }
}
template<int tiles> __device__ __forceinline__ void read(Values<tiles>& v,const uint4* from) {
#pragma unroll
    for(int p=0;p<tiles;++p) {
        const auto four=from[p*32];const unsigned word[4]{four.x,four.y,four.z,four.w};
#pragma unroll
        for(int j=0;j<4;++j) { const int i=4*p+j;v[i/(2*tiles)][i/2%tiles][i%2]=word[j]; }
    }
}
// Shared memory of the last three kernels. The constants are there before a
// layer needs them; a lane that fetched its own would wait for each.
template<class Text> struct Parts {
    static constexpr int operand_units=Text::sizes.width/8*line,wide_units=Text::sizes.hidden/8*line,sum_units=block_tokens*warps/2;
    uint4 *operands=shared_memory,*wide=operands+operand_units;
    float2* sums=reinterpret_cast<float2*>(wide+wide_units);
    uint4* constants=wide+wide_units+sum_units;
    __device__ __forceinline__ void fetch(const uint4* from,int count,int thread) const {
#pragma unroll
        for(int k=0;k*block_threads<Text::sizes.constants;++k)if(k*block_threads+thread<count)constants[k*block_threads+thread]=from[k*block_threads+thread];
    }
};
__device__ __forceinline__ unsigned place_of(const uint4* operands,int lane) { return shared_address(operands+(lane&15)+(lane>>4)*line); }

// Normalizes the tokens and makes queries, keys and values. Eight keys are the
// right operand of a product as they are; 16 values are one after a turn.
template<class Text,int first,int most,int half,int length> __device__ __forceinline__ void offer(const Values<Text::sizes.tiles>& x,Supply<half,length>& supply,const uint4* norm,const uint4* bias,uint4* state,const Parts<Text>& parts,
                                                                                                  int image,int blocks,int warp,int lane) {
    constexpr int tiles=Text::sizes.tiles;const int tile=warp*tiles,t=lane&3;
    Values<tiles> y;normalize<tiles>(x,y,norm,parts.sums,1.F/Text::sizes.shape.width,epsilon,tile,warp,lane);
    leave<tiles>(parts.operands,y,tile,lane);
    __syncthreads();
    Values<3*tiles> made;
#pragma unroll
    for(int n=0;n<3*tiles;++n) {
        const auto value=reinterpret_cast<const unsigned*>(bias+n/tiles*warps*tiles+tile+n%tiles)[t];
#pragma unroll
        for(int r=0;r<groups;++r)made[r][n][0]=made[r][n][1]=value;
    }
    dense<3*tiles,Text::sizes.width/16,first,most>(made,supply,place_of(parts.operands,lane));
    Values<tiles> part[3];
#pragma unroll
    for(int r=0;r<groups;++r)
#pragma unroll
        for(int n=0;n<3*tiles;++n) { part[n/tiles][r][n%tiles][0]=made[r][n][0];part[n/tiles][r][n%tiles][1]=made[r][n][1]; }
    leave<tiles>(parts.wide,part[2],tile,lane);
    auto* const own=state+piece_of<tiles>(image,blocks,static_cast<int>(blockIdx.x),warp,queries)+lane;
    write<tiles>(own,part[0]);write<tiles>(own+tiles*32,part[1]);write<tiles>(own+3*tiles*32,x);
    __syncthreads();
#pragma unroll
    for(int r=0;r<groups;++r)
#pragma unroll
        for(int n=0;n<tiles;++n)load_half_turned(part[2][r][n],shared_address(parts.wide+(tile+n)*line+r*16+(lane&15)));
    write<tiles>(own+2*tiles*32,part[2]);
}
#endif

// The mean of 3x2 pixels, then two dense layers and SiLU: `side`, which the
// last kernel adds, and `row`, which the next one filters.
template<class Text>
__global__ void gatherTokens(const uint4* __restrict__ map,const uint4* __restrict__ weights,const uint4* __restrict__ bias,uint4* __restrict__ side,unsigned* __restrict__ row,int tokens) {
#if __CUDA_ARCH__ >= 800
    constexpr Sizes sizes=Text::sizes;constexpr int slices=sizes.shape.inputs/8,tiles=sizes.tiles,made=2/sizes.shares*tiles;
    const int thread=threadIdx.x,lane=thread&31,warp=thread>>5,g=lane>>2,t=lane&3,image=blockIdx.y,first=blockIdx.x*block_tokens,share=blockIdx.z,width=2*tokens;
    Supply<Text::half,sizes.gather> supply(weights+static_cast<std::size_t>(share*warps+warp)*sizes.gather*32+lane);
    const auto* const own=map+static_cast<std::size_t>(image)*map_rows*width*slices;
    for(int k=thread;k<slices*block_tokens;k+=block_threads) {
        const int x=k/slices,s=k%slices;uint4 pixels[2*map_rows];
#pragma unroll
        for(int p=0;p<2*map_rows;++p)pixels[p]=own[static_cast<std::size_t>(p/2*width+2*(first+x)+p%2)*slices+s];
        shared_memory[s*line+x]=add(add(add(pixels[0],pixels[1]),add(pixels[2],pixels[3])),add(pixels[4],pixels[5]));
    }
    Values<made> sums;
#pragma unroll
    for(int n=0;n<made;++n) {
        const auto value=reinterpret_cast<const unsigned*>(bias+(share+n/tiles)*warps*tiles+warp*tiles+n%tiles)[t];
#pragma unroll
        for(int r=0;r<groups;++r)sums[r][n][0]=sums[r][n][1]=value;
    }
    __syncthreads();
    dense<made,slices/2,0,small_kernel>(sums,supply,place_of(shared_memory,lane));
#pragma unroll
    for(int part=0;part<made/tiles;++part) {
        Values<tiles> kept;
#pragma unroll
        for(int r=0;r<groups;++r)
#pragma unroll
            for(int n=0;n<tiles;++n) { kept[r][n][0]=silu(sums[r][part*tiles+n][0]);kept[r][n][1]=silu(sums[r][part*tiles+n][1]); }
        if(share+part==0) { write<tiles>(side+static_cast<std::size_t>((image*static_cast<int>(gridDim.x)+static_cast<int>(blockIdx.x))*warps+warp)*tiles*32+lane,kept);continue; }
#pragma unroll
        for(int r=0;r<groups;++r)
#pragma unroll
            for(int n=0;n<tiles;++n)
#pragma unroll
                for(int half=0;half<2;++half)row[(static_cast<std::size_t>(image)*tokens+first+r*16+half*8+g)*(warps*tiles*4)+(warp*tiles+n)*4+t]=kept[r][n][half];
    }
#endif
}
// Each token sees three neighbours on both sides. Then the first attention gets
// its operands. `constants` are what a transformer layer has behind `next_norm`.
template<class Text>
__global__ void filterTokens(const unsigned* __restrict__ row,const uint4* __restrict__ filters,const uint4* __restrict__ constants,const uint4* __restrict__ weights,uint4* __restrict__ state,int tokens) {
#if __CUDA_ARCH__ >= 800
    constexpr Sizes sizes=Text::sizes;constexpr int tiles=sizes.tiles,pairs=warps*tiles*4;
    const int thread=threadIdx.x,lane=thread&31,warp=thread>>5,g=lane>>2,t=lane&3,image=blockIdx.y,first=blockIdx.x*block_tokens;
    const Parts<Text> parts{};parts.fetch(constants,sizes.constants-sizes.next_norm,thread);
    Supply<Text::half,sizes.offer> supply(weights+static_cast<std::size_t>(warp)*sizes.offer*32+lane);
    const auto* const own=row+static_cast<std::size_t>(image)*tokens*pairs;Values<tiles> x;
#pragma unroll
    for(int n=0;n<tiles;++n) {
        const int pair=(warp*tiles+n)*4+t;const auto a=filters[2*pair],b=filters[2*pair+1];const unsigned tap[taps]{a.x,a.y,a.z,a.w,b.x,b.y,b.z};
#pragma unroll
        for(int r=0;r<groups;++r)
#pragma unroll
            for(int half=0;half<2;++half) {
                const int token=first+r*16+half*8+g;auto value=pair_of(b.w);unsigned centre=0;
#pragma unroll
                for(int k=0;k<taps;++k) {
                    const int at=token+k-taps/2;const unsigned seen=at<0 || at>=tokens?0U:own[at*pairs+pair];
                    value=__hfma2(pair_of(tap[k]),pair_of(seen),value);if(k==taps/2)centre=seen;
                }
                x[r][n][half]=sum(centre,silu(bits_of(value)));
            }
    }
    offer<Text,0,small_kernel>(x,supply,parts.constants,parts.constants+(sizes.next_bias-sizes.next_norm),state,parts,image,static_cast<int>(gridDim.x),warp,lane);
#endif
}
// One transformer layer. All but the last end with the operands of the next
// attention, the last one with the features for the class head.
template<class Text,bool last>
__global__ void refineTokens(const uint4* __restrict__ before,const uint4* __restrict__ weights,const uint4* __restrict__ constants,const uint4* __restrict__ side,uint4* __restrict__ after,unsigned* __restrict__ out,int tokens) {
#if __CUDA_ARCH__ >= 800
    constexpr Sizes sizes=Text::sizes;constexpr int tiles=sizes.tiles,wide_tiles=sizes.hidden_tiles,key_tiles=most_blocks*4,length=sizes.refine+(last?0:sizes.offer);
    const int thread=threadIdx.x,lane=thread&31,warp=thread>>5,g=lane>>2,t=lane&3,image=blockIdx.y,blocks=gridDim.x,block=blockIdx.x,tile=warp*tiles;
    const Parts<Text> parts{};parts.fetch(constants,last?sizes.next_bias:sizes.constants,thread);
    Supply<Text::half,length> supply(weights+static_cast<std::size_t>(warp)*length*32+lane);
    Values<tiles> query,key[most_blocks],content[most_blocks],mixed,x;
    read<tiles>(query,before+piece_of<tiles>(image,blocks,block,warp,queries)+lane);
#pragma unroll
    for(int b=0;b<most_blocks;++b)if(b<blocks) {
        const auto* const from=before+piece_of<tiles>(image,blocks,b,warp,keys)+lane;
        read<tiles>(key[b],from);read<tiles>(content[b],from+tiles*32);
    }
    read<tiles>(x,before+piece_of<tiles>(image,blocks,block,warp,tokens_part)+lane);
    // This warp has one head. A product compares 16 queries with eight keys.
#pragma unroll
    for(int r=0;r<groups;++r) {
        unsigned match[key_tiles][2];const unsigned a[4]{query[r][0][0],query[r][0][1],query[r][1][0],query[r][1][1]};
#pragma unroll
        for(int k=0;k<key_tiles;++k) {
            match[k][0]=match[k][1]=0;const auto& from=key[k/4][k/2%2];
            multiply(match[k],a,from[0][k%2],from[1][k%2]);
            if constexpr(tiles==3) { const unsigned rest[4]{query[r][2][0],query[r][2][1],0,0};multiply(match[k],rest,from[2][k%2],0); }
        }
        // Softmax over the keys, for row g and for row g+8.
#pragma unroll
        for(int half=0;half<2;++half) {
            unsigned most=match[0][half];
#pragma unroll
            for(int k=1;k<key_tiles;++k)if(k/4<blocks)most=larger(most,match[k][half]);
            const auto two=__half22float2(pair_of(most));float top=fmaxf(two.x,two.y),total=0;
#pragma unroll
            for(int d=1;d<4;d<<=1)top=fmaxf(top,__shfl_xor_sync(~0U,top,d));
#pragma unroll
            for(int k=0;k<key_tiles;++k) {
                if(k/4>=blocks) { match[k][half]=0;continue; }
                const auto v=__half22float2(pair_of(match[k][half]));const float e=power_of_two((v.x-top)*log2_e),f=power_of_two((v.y-top)*log2_e);
                total+=e+f;match[k][half]=bits_of(__floats2half2_rn(e,f));
            }
#pragma unroll
            for(int d=1;d<4;d<<=1)total+=__shfl_xor_sync(~0U,total,d);
            const auto share=both(one_over(total));
#pragma unroll
            for(int k=0;k<key_tiles;++k)match[k][half]=bits_of(__hmul2(pair_of(match[k][half]),share));
        }
#pragma unroll
        for(int n=0;n<tiles;++n)mixed[r][n][0]=mixed[r][n][1]=0;
#pragma unroll
        for(int k=0;k<key_tiles/2;++k) {
            const unsigned shares[4]{match[2*k][0],match[2*k][1],match[2*k+1][0],match[2*k+1][1]};const auto& from=content[k/2][k%2];
            if(k/2>=blocks)continue;
#pragma unroll
            for(int n=0;n<tiles;++n)multiply(mixed[r][n],shares,from[n][0],from[n][1]);
        }
    }
    leave<tiles>(parts.operands,mixed,tile,lane);
    __syncthreads();
    const unsigned place=place_of(parts.operands,lane);
    Values<tiles> sums;start_with<tiles>(sums,parts.constants,tile,t);
    dense<tiles,sizes.width/16,0,large_kernel>(sums,supply,place);
    add_to<tiles>(x,sums);
    normalize<tiles>(x,sums,parts.constants+sizes.norm,parts.sums,1.F/sizes.shape.width,epsilon,tile,warp,lane);
    leave<tiles>(parts.operands,sums,tile,lane);
    Values<wide_tiles> wide;start_with<wide_tiles>(wide,parts.constants+sizes.widen_bias,warp*wide_tiles,t);
    __syncthreads();
    dense<wide_tiles,sizes.width/16,sizes.widen,large_kernel>(wide,supply,place);
#pragma unroll
    for(int r=0;r<groups;++r)
#pragma unroll
        for(int n=0;n<wide_tiles;++n) { wide[r][n][0]=silu(wide[r][n][0]);wide[r][n][1]=silu(wide[r][n][1]); }
    leave<wide_tiles>(parts.wide,wide,warp*wide_tiles,lane);
    start_with<tiles>(sums,parts.constants+sizes.narrow_bias,tile,t);
    __syncthreads();
    dense<tiles,sizes.hidden/16,sizes.narrow,large_kernel>(sums,supply,place_of(parts.wide,lane));
    add_to<tiles>(x,sums);
    const auto* const norm=parts.constants+sizes.next_norm;
    if constexpr(!last)offer<Text,sizes.refine,large_kernel>(x,supply,norm,parts.constants+sizes.next_bias,after,parts,image,blocks,warp,lane);
    else {
        Values<tiles> more;read<tiles>(more,side+static_cast<std::size_t>((image*blocks+block)*warps+warp)*tiles*32+lane);
        normalize<tiles>(x,sums,norm,parts.sums,1.F/sizes.shape.width,last_epsilon,tile,warp,lane);add_to<tiles>(sums,more);
        constexpr int pairs=sizes.shape.width/2;
#pragma unroll
        for(int n=0;n<tiles;++n) {
            const int pair=(tile+n)*4+t;if(pair>=pairs)continue;
#pragma unroll
            for(int r=0;r<groups;++r)
#pragma unroll
                for(int half=0;half<2;++half)out[(static_cast<std::size_t>(image)*tokens+block*block_tokens+r*16+half*8+g)*pairs+pair]=sums[r][n][half];
        }
    }
#endif
}

template<class Text> cudaError_t launch(const void* map,const void* weights,void* workspace,void* out,int images,int tokens,cudaStream_t stream) {
    constexpr Sizes sizes=Text::sizes;constexpr Layout layout(sizes);
    constexpr int gathered=sizes.shape.inputs/8*line*16,
        refined=((sizes.width/8+sizes.hidden/8)*line+block_tokens*warps/2+sizes.constants)*16;
    for(const auto error:{cudaFuncSetAttribute(gatherTokens<Text>,cudaFuncAttributeMaxDynamicSharedMemorySize,gathered),cudaFuncSetAttribute(filterTokens<Text>,cudaFuncAttributeMaxDynamicSharedMemorySize,refined),
                          cudaFuncSetAttribute(refineTokens<Text,false>,cudaFuncAttributeMaxDynamicSharedMemorySize,refined),cudaFuncSetAttribute(refineTokens<Text,true>,cudaFuncAttributeMaxDynamicSharedMemorySize,refined)})
        if(error!=cudaSuccess)return error;
    const auto pieces=[&](std::size_t at) { return reinterpret_cast<const uint4*>(static_cast<const std::uint16_t*>(weights)+at); };
    auto* const free=static_cast<std::byte*>(workspace);const auto lines=line_bytes(sizes,images,tokens),states=state_bytes(sizes,images,tokens);
    auto* const row=reinterpret_cast<unsigned*>(free);auto* const side=reinterpret_cast<uint4*>(free+lines);
    uint4* const state[layers]{reinterpret_cast<uint4*>(free+2*lines),reinterpret_cast<uint4*>(free+2*lines+states)};
    const dim3 grid(tokens/block_tokens,images),shared_grid(tokens/block_tokens,images,sizes.shares);
    gatherTokens<Text><<<shared_grid,block_threads,gathered,stream>>>(static_cast<const uint4*>(map),pieces(layout.gather),pieces(layout.gather_bias),side,row,tokens);
    filterTokens<Text><<<grid,block_threads,refined,stream>>>(row,pieces(layout.filter),pieces(layout.first),pieces(layout.offer),state[0],tokens);
    refineTokens<Text,false><<<grid,block_threads,refined,stream>>>(state[0],pieces(layout.layer[0].stream),pieces(layout.layer[0].constants),side,state[1],nullptr,tokens);
    refineTokens<Text,true><<<grid,block_threads,refined,stream>>>(state[1],pieces(layout.layer[1].stream),pieces(layout.layer[1].constants),side,nullptr,static_cast<unsigned*>(out),tokens);
    return cudaPeekAtLastError();
}
}

int TextEncoder(const void* map,const void* weights,void* workspace,void* out,int inputs,int images,int tokens,cudaStream_t stream) noexcept {
    if(!map || !weights || !workspace || !out || images<1 || tokens<block_tokens || tokens%block_tokens || tokens>most_blocks*block_tokens || !supported(shape_of(inputs)))return cudaErrorInvalidValue;
    return inputs==small_shape.inputs?launch<SmallText>(map,weights,workspace,out,images,tokens,stream):launch<MediumText>(map,weights,workspace,out,images,tokens,stream);
}
}
