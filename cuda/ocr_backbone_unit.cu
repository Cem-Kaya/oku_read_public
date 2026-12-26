// One unit of the OCR backbones (backbone_unit.hpp).
//
// The 1x1 layers move far more weights than pixels, and all SMs together can
// read only about 5 TB/s from the L2 cache of an RTX 4090. So a block fills an
// SM, fetches every weight once and uses it for all of its pixels. Keep the
// projection order independent of block width and image position.
#include "ocr_tensor_core.cuh"
#include <okuread/prototype/backbone_unit.hpp>
#include <algorithm>
#include <utility>

namespace okuread::prototype::gpu {
namespace {
using namespace unit;

// Dynamic shared memory of a block, in bytes.
constexpr int shared_limit=99*1024;

// The maps around the depthwise layer and its tiles: `rows` x `run` outputs.
struct Field { int height,width,channels,down,out_height,out_width,rows,run; };
// The numbers of a Mix as constants for its kernel.
template<int inputs,int outputs> struct Fixed {
    static constexpr Mix mix=*mix_of(inputs,outputs);
    static constexpr int split=mix.split,tiles=mix.tiles,turns=mix.turns(),joints=mix.joints(),steps=mix.steps(),own=mix.output_tiles(),before=mix.first();
    static_assert(tiles<=4 && own<=2*ahead && before%2==0 && mix.second()%2==0 && turns*mix.turn()==mix.hidden() && split*own*8==outputs);
};

#if __CUDA_ARCH__ >= 800 || !defined(__CUDA_ARCH__)
extern __shared__ uint4 shared_memory[];
extern __shared__ float shared_values[];

// max(x, 0) minus an even bump that vanishes for large |x|: a polynomial in
// t = |x|/2 - 1. Its error of 1.1e-4 is below the rounding of FP16 near 0.5.
__device__ __forceinline__ unsigned gelu(unsigned bits) {
    const __half2 x=pair_of(bits),t=__hfma2(__hmin2(__habs2(x),both(4.F)),both(.5F),both(-1.F));
    __half2 p=both(.01466F);
    p=__hfma2(p,t,both(-.0854F));p=__hfma2(p,t,both(.03058F));p=__hfma2(p,t,both(.245F));p=__hfma2(p,t,both(-.3096F));
    p=__hfma2(p,t,both(.0116F));p=__hfma2(p,t,both(.2189F));p=__hfma2(p,t,both(-.1713F));p=__hfma2(p,t,both(.04544F));
    return bits_of(__hsub2(__hmax2(x,both(0.F)),p));
}
#endif

// What the depthwise kernel does with its outputs.
enum class Result { stored,summed,both,scaled };
// A thread owns eight channels of one row and walks along it. The sums are
// those of every channel within the block.
template<int across,Result result>
__global__ void depthwise(const uint4* __restrict__ in,const uint4* __restrict__ weights,uint4* __restrict__ out,float* __restrict__ sums,const uint4* __restrict__ scales,Field f) {
#if __CUDA_ARCH__ >= 800
    constexpr bool summed=result==Result::summed || result==Result::both,stored=result!=Result::summed;
    constexpr int early=across==1?3:2,kept=3-across;
    const int slices=f.channels/8,slice=threadIdx.x%slices,row=threadIdx.x/slices,y=blockIdx.y*f.rows+row,first=blockIdx.x*f.run,end=min(first+f.run,f.out_width);
    const auto* image=in+static_cast<std::size_t>(blockIdx.z)*f.height*f.width*slices+slice;
    auto* line=out+(static_cast<std::size_t>(blockIdx.z)*f.out_height+y)*f.out_width*slices+slice;
    uint4 tap[10],window[3][3],coming[early][across][3],scale;
#pragma unroll
    for(int k=0;k<10;++k)tap[k]=weights[k*slices+slice];
    if constexpr(result==Result::scaled)scale=scales[blockIdx.z*slices+slice];
    const auto column=[&](int x,bool wanted,uint4 (&to)[3]) {
#pragma unroll
        for(int r=0;r<3;++r) {
            const int from=y*f.down+r-1;
            to[r]=wanted && x>=0 && x<f.width && from>=0 && from<f.height?image[(static_cast<std::size_t>(from)*f.width+x)*slices]:none();
        }
    };
    const bool used=y<f.out_height;
#pragma unroll
    for(int c=0;c<kept;++c)column(first*across-1+c,used,window[c]);
#pragma unroll
    for(int d=0;d<early;++d)
#pragma unroll
        for(int c=0;c<across;++c)column((first+d)*across+kept-1+c,used && first+d<end,coming[d][c]);
    float total[8]{};
    if(used)for(int start=first;start<end;start+=early)
#pragma unroll
        for(int d=0;d<early;++d) {
            const int x=start+d;
#pragma unroll
            for(int c=0;c<across;++c) {
#pragma unroll
                for(int r=0;r<3;++r)window[kept+c][r]=coming[d][c][r];
                column((x+early)*across+kept-1+c,x+early<end,coming[d][c]);
            }
            uint4 value=tap[9];
#pragma unroll
            for(int r=0;r<3;++r)
#pragma unroll
                for(int c=0;c<3;++c)value=add_product(window[c][r],tap[r*3+c],value);
            if(x<end) {
                if constexpr(summed) {
                    const unsigned part[4]{value.x,value.y,value.z,value.w};
#pragma unroll
                    for(int j=0;j<4;++j) { total[2*j]+=__low2float(pair_of(part[j]));total[2*j+1]+=__high2float(pair_of(part[j])); }
                }
                if constexpr(result==Result::scaled)value=product(value,scale);
                if constexpr(stored)line[static_cast<std::size_t>(x)*slices]=value;
            }
#pragma unroll
            for(int c=0;c<kept;++c)
#pragma unroll
                for(int r=0;r<3;++r)window[c][r]=window[c+across][r];
        }
    if constexpr(summed) {
        auto* const parts=reinterpret_cast<float4*>(shared_values)+slice*2;
        parts[row*slices*2]=make_float4(total[0],total[1],total[2],total[3]);parts[row*slices*2+1]=make_float4(total[4],total[5],total[6],total[7]);
        __syncthreads();
        if(row>0)return;
#pragma unroll
        for(int j=0;j<2;++j) {
            float4 all=make_float4(0,0,0,0);
            for(int r=0;r<f.rows;++r)all=sum(all,parts[r*slices*2+j]);
            reinterpret_cast<float4*>(sums)[((static_cast<std::size_t>(blockIdx.z)*gridDim.y+blockIdx.y)*gridDim.x+blockIdx.x)*slices*2+slice*2+j]=all;
        }
    }
#endif
}

// The scales of an image's channels: the channel means go through a dense
// layer, ReLU and another dense layer. A block takes 32 inputs of the first
// layer or 32 outputs of the second.
constexpr int scale_threads=256;
__global__ void squeeze(const float4* __restrict__ sums,const uint4* __restrict__ weights,float* __restrict__ out,int channels,int squeezed,int parts,float share) {
#if __CUDA_ARCH__ >= 800
    constexpr int fours=chunk/4,lines=scale_threads/fours;
    const int thread=threadIdx.x,four=thread%fours,line=thread/fours,part=blockIdx.x,image=blockIdx.y;
    uint4 w[chunk/8];
#pragma unroll
    for(int k=0;k<chunk/8;++k)w[k]=thread<squeezed?weights[(part*squeezed+thread)*(chunk/8)+k]:none();
    float4 total=make_float4(0,0,0,0);
    if(part*chunk+four*4<channels) {
        const auto* from=sums+static_cast<std::size_t>(image)*parts*(channels/4)+part*fours+four;
#pragma unroll 8
        for(int p=line;p<parts;p+=lines)total=sum(total,from[static_cast<std::size_t>(p)*(channels/4)]);
    }
    auto* const shared=reinterpret_cast<float4*>(shared_values);
    shared[thread]=total;
    __syncthreads();
    if(line==0) {
        total=make_float4(0,0,0,0);
#pragma unroll 8
        for(int l=0;l<lines;++l)total=sum(total,shared[l*fours+four]);
        shared[scale_threads+four]=make_float4(total.x*share,total.y*share,total.z*share,total.w*share);
    }
    __syncthreads();
    float value=0;
#pragma unroll
    for(int k=0;k<chunk/8;++k)value+=inner(w[k],shared+scale_threads+2*k);
    if(thread<squeezed)out[(static_cast<std::size_t>(image)*gridDim.x+part)*squeezed+thread]=value;
#endif
}
__global__ void excite(const float* __restrict__ partial,const __half* __restrict__ inner_bias,const uint4* __restrict__ weights,const __half* __restrict__ bias,__half* __restrict__ scales,int channels,int squeezed) {
#if __CUDA_ARCH__ >= 800
    constexpr int helpers=scale_threads/chunk,most=1024/4/8/helpers;
    const int thread=threadIdx.x,output=blockIdx.x*chunk+thread%chunk,helper=thread/chunk,image=blockIdx.y,eights=squeezed/8;
    uint4 w[most];
#pragma unroll
    for(int k=0;k<most;++k)w[k]=output<channels && k*helpers+helper<eights?weights[static_cast<std::size_t>(output)*eights+k*helpers+helper]:none();
    auto* const shared=reinterpret_cast<float4*>(shared_values);
    if(thread<squeezed) {
        float total=__half2float(inner_bias[thread]);
#pragma unroll 8
        for(int c=0;c<static_cast<int>(gridDim.x);++c)total+=partial[(static_cast<std::size_t>(image)*gridDim.x+c)*squeezed+thread];
        shared_values[thread]=fmaxf(total,0.F);
    }
    __syncthreads();
    float value=0;
#pragma unroll
    for(int k=0;k<most;++k)if(k*helpers+helper<eights)value+=inner(w[k],shared+2*(k*helpers+helper));
    __syncthreads();
    shared_values[thread]=value;
    __syncthreads();
    if(helper>0 || output>=channels)return;
    value=__half2float(bias[output]);
#pragma unroll
    for(int h=0;h<helpers;++h)value+=shared_values[h*chunk+thread];
    scales[static_cast<std::size_t>(image)*channels+output]=__float2half_rn(fminf(fmaxf(value,0.F),1.F));
#endif
}

// Two 1x1 layers with GELU between them. `groups`: groups of 16 pixels per
// warp. The caller chooses the number of teams in a block.
template<int inputs,int outputs,int groups>
__global__ void mix(const uint4* __restrict__ in,const uint4* __restrict__ scales,const uint4* __restrict__ weights,const unsigned* __restrict__ bias,__half* __restrict__ out,int count,int area) {
#if __CUDA_ARCH__ >= 800
    using M=Fixed<inputs,outputs>;
    constexpr int split=M::split,tiles=M::tiles,turns=M::turns,joints=M::joints,steps=M::steps,own=M::own,before=M::before,slices=inputs/8,slices_out=outputs/8,early=groups;
    const int lane=threadIdx.x&31,warp=threadIdx.x>>5,member=warp%split,team=warp/split,g=lane>>2,t=lane&3;
    const int width=blockDim.x/(32*split)*groups*16,corner=blockIdx.x*width,mine=team*groups*16;
    uint4* const staged=shared_memory;
    const auto* const start=weights+member*((turns*steps+ahead)*32)+lane;constexpr int phase=0;
    const auto* next=start+phase*(steps*32);uint4 ring[ahead];
#pragma unroll
    for(int d=0;d<ahead;++d)ring[d]=next[d*32];
    next+=ahead*32;
    unsigned total[groups][own][2];
#pragma unroll
    for(int n=0;n<own;++n) {
        const unsigned value=bias[(member*4+t)*own+n];
#pragma unroll
        for(int r=0;r<groups;++r)total[r][n][0]=total[r][n][1]=value;
    }
    // The inputs, eight pixels of a channel group side by side. All loads are
    // on their way before the first one is stored.
    constexpr int side=slices%4==0?4:2,run=32/side,wide=groups*16/run,loads=(slices/side*wide+split-1)/split;
    uint4 moved[loads];
#pragma unroll
    for(int e=0;e<loads;++e) {
        const int unit=e*split+member,slice=unit/wide*side+lane/run,x=corner+mine+unit%wide*run+lane%run;
        moved[e]=unit<slices/side*wide && x<count?in[static_cast<std::size_t>(x)*slices+slice]:none();
    }
    if(scales) {
        uint4 scale[loads];
#pragma unroll
        for(int e=0;e<loads;++e) {
            const int unit=e*split+member,slice=unit/wide*side+lane/run,x=corner+mine+unit%wide*run+lane%run;
            scale[e]=unit<slices/side*wide && x<count?scales[x/area*slices+slice]:none();
        }
#pragma unroll
        for(int e=0;e<loads;++e)moved[e]=product(moved[e],scale[e]);
    }
#pragma unroll
    for(int e=0;e<loads;++e) {
        const int unit=e*split+member;
        if(unit<slices/side*wide)staged[(unit/wide*side+lane/run)*width+mine+unit%wide*run+lane%run]=moved[e];
    }
    __syncthreads();
    uint4* const passed=staged+slices*width+team*(groups*joints*32)+lane;
    const auto place=static_cast<unsigned>(__cvta_generic_to_shared(staged+mine+(lane&15)+(lane>>4)*width));
    const auto operand=[&](int index) { return place+static_cast<unsigned>((index/groups*2*width+index%groups*16)*16); };
    const auto refill=[&](int step) { ring[step%ahead]=next[step*32]; };
#pragma unroll 1
    for(int turn=0;turn<turns;++turn) {
        unsigned hidden[groups][tiles][2],a[early][4];
#pragma unroll
        for(int n=0;n<tiles;++n) {
            const unsigned value=n==0?ring[0].x:n==1?ring[0].y:n==2?ring[0].z:ring[0].w;
#pragma unroll
            for(int r=0;r<groups;++r)hidden[r][n][0]=hidden[r][n][1]=value;
        }
        refill(0);
#pragma unroll
        for(int index=0;index<early;++index)load_operand(a[index],operand(index));
#pragma unroll
        for(int k=0;k<inputs/16;++k) {
#pragma unroll
            for(int r=0;r<groups;++r) {
                const int index=k*groups+r;
#pragma unroll
                for(int n=0;n<tiles;++n) { const int f=k*tiles+n;const auto& b=ring[(1+f/2)%ahead];multiply(hidden[r][n],a[index%early],f%2?b.z:b.x,f%2?b.w:b.y); }
                if(index+early<inputs/16*groups)load_operand(a[index%early],operand(index+early));
            }
#pragma unroll
            for(int n=0;n<tiles;++n) { const int f=k*tiles+n;if(f%2)refill(1+f/2); }
        }
#pragma unroll
        for(int r=0;r<groups;++r)
#pragma unroll
            for(int n=0;n<tiles;++n) {
                const int tile=member*tiles+n;
                reinterpret_cast<uint2*>(passed+(r*joints+tile/2)*32)[tile%2]=make_uint2(gelu(hidden[r][n][0]),gelu(hidden[r][n][1]));
            }
        __syncthreads();
        // The sums of two neighbouring tiles are the next left operand.
        uint4 v[early];
#pragma unroll
        for(int index=0;index<early;++index)v[index]=passed[(index%groups*joints+index/groups)*32];
#pragma unroll
        for(int j=0;j<joints;++j) {
#pragma unroll
            for(int r=0;r<groups;++r) {
                const int index=j*groups+r,later=index+early;const unsigned o[4]{v[index%early].x,v[index%early].y,v[index%early].z,v[index%early].w};
#pragma unroll
                for(int n=0;n<own;++n) { const int f=before+j*own+n;const auto& b=ring[(1+f/2)%ahead];multiply(total[r][n],o,f%2?b.z:b.x,f%2?b.w:b.y); }
                if(later<joints*groups)v[index%early]=passed[(later%groups*joints+later/groups)*32];
            }
#pragma unroll
            for(int n=0;n<own;++n) { const int f=before+j*own+n;if(f%2)refill(1+f/2); }
        }
        __syncthreads();
        next=turn+phase==turns-1?start+ahead*32:next+steps*32;
        if constexpr(steps%ahead) {
            uint4 again[ahead];
#pragma unroll
            for(int d=0;d<ahead;++d)again[d]=ring[(d+steps)%ahead];
#pragma unroll
            for(int d=0;d<ahead;++d)ring[d]=again[d];
        }
    }
#pragma unroll
    for(int r=0;r<groups;++r)
#pragma unroll
        for(int half=0;half<2;++half) {
            const int p=mine+r*16+g+8*half,x=corner+p;if(x>=count)continue;
            // Tiles in groups of 4, 2 and 1, as in output_at().
#pragma unroll
            for(int n=0;n<own;) {
                const int size=own-n>=4?4:own-n>=2?2:1,tile=member*own+n;const auto* const sums=total[r]+n;
                if(size==4) {
                    uint4 value=make_uint4(sums[0][half],sums[1][half],sums[2][half],sums[3][half]);
                    if constexpr(inputs==outputs)value=add(value,staged[(tile+t)*width+p]);
                    reinterpret_cast<uint4*>(out)[static_cast<std::size_t>(x)*slices_out+tile+t]=value;
                }
                else if(size==2) {
                    uint2 value=make_uint2(sums[0][half],sums[1][half]);
                    if constexpr(inputs==outputs) { const auto old=reinterpret_cast<const uint2*>(staged+(tile+t/2)*width+p)[t%2];value=make_uint2(sum(value.x,old.x),sum(value.y,old.y)); }
                    reinterpret_cast<uint2*>(out)[(static_cast<std::size_t>(x)*slices_out+tile)*2+t]=value;
                }
                else {
                    unsigned value=sums[0][half];
                    if constexpr(inputs==outputs)value=sum(value,reinterpret_cast<const unsigned*>(staged+tile*width+p)[t]);
                    reinterpret_cast<unsigned*>(out)[(static_cast<std::size_t>(x)*slices_out+tile)*4+t]=value;
                }
                n+=size;
            }
        }
#endif
}

// Two 1x1 layers with many channels. A single SM would have to fetch all
// their weights for its few pixels, so that the hidden channels go through GPU
// memory here. A block makes some outputs of some pixels: `groups` groups of 16
// pixels in each of two teams, and `tiles` tiles in each of the four members of
// a team. It adds them up in registers.
constexpr int teams=2,members=4,wide_threads=teams*members*32;
struct Extent { int count,area,inputs,outputs; };
// The weights of a warp: a piece of 512 bytes for 16 inputs and two tiles.
// Steps are requested `depth` ahead, about 1,000 cycles.
template<int groups,int tiles> struct Ahead { static constexpr int depth=groups*tiles>=32?2:4; };
#if __CUDA_ARCH__ >= 800
template<int groups,int tiles> __device__ __forceinline__ void start_sums(unsigned (&sums)[groups][tiles][2],const uint2* bias,int tile,int t) {
#pragma unroll
    for(int n=0;n<tiles;n+=2) {
        const auto two=bias[(tile+n)*2+t];
#pragma unroll
        for(int r=0;r<groups;++r) { sums[r][n][0]=sums[r][n][1]=two.x;sums[r][n+1][0]=sums[r][n+1][1]=two.y; }
    }
}
#endif
// The first layer and GELU. The hidden map lies in the order of left operands:
// [16 pixels][16 channels][lane].
template<int groups,int tiles>
__global__ void raise(const uint4* __restrict__ in,const uint4* __restrict__ scales,const uint4* __restrict__ weights,const uint2* __restrict__ bias,uint4* __restrict__ hidden,Extent w) {
#if __CUDA_ARCH__ >= 800
    // Shared memory holds two windows of 64 inputs for all pixels of the block.
    // Its lines are one element longer than the pixels, so that the lanes of a
    // store use different banks.
    constexpr int slices=8,window_steps=slices/2,depth=Ahead<groups,tiles>::depth,width=teams*groups*16,line=width+1,loads=width*slices/wide_threads;
    const int thread=threadIdx.x,lane=thread&31,warp=thread>>5,member=warp%members,team=warp/members,t=lane&3;
    const int windows=w.inputs/(slices*8),steps=windows*window_steps,all=w.inputs/8,corner=blockIdx.y*width,tile=(blockIdx.x*members+member)*tiles;
    uint4* const staged=shared_memory;
    // A thread loads one channel group of neighbouring pixels.
    const int slice=thread%slices,first=thread/slices*loads;
    int image[loads];
#pragma unroll
    for(int e=0;e<loads;++e)image[e]=scales?(corner+first+e)/w.area:0;
    const auto fetch=[&](uint4 (&values)[loads],int window) {
#pragma unroll
        for(int e=0;e<loads;++e) {
            const int x=corner+first+e,s=window*slices+slice;const bool used=window<windows && x<w.count;
            values[e]=used?in[static_cast<std::size_t>(x)*all+s]:none();
            if(scales && used)values[e]=product(values[e],scales[image[e]*all+s]);
        }
    };
    const auto keep=[&](const uint4 (&values)[loads],int window) {
#pragma unroll
        for(int e=0;e<loads;++e)staged[(window%2*slices+slice)*line+first+e]=values[e];
    };
    const auto* const own=weights+static_cast<std::size_t>(tile/2)*steps*32+lane;
    uint4 ring[depth][tiles/2];
    const auto request=[&](int step,int slot) {
#pragma unroll
        for(int m=0;m<tiles/2;++m)if(step<steps)ring[slot][m]=own[(static_cast<std::size_t>(m)*steps+step)*32];
    };
#pragma unroll
    for(int d=0;d<depth-1;++d)request(d,d);
    unsigned sums[groups][tiles][2];start_sums(sums,bias,tile,t);
    uint4 coming[loads];
    fetch(coming,0);keep(coming,0);fetch(coming,1);
    const auto place=shared_address(staged+team*groups*16+(lane&15)+(lane>>4)*line);
    unsigned a[groups][4];
#pragma unroll 1
    for(int window=0;window<windows;++window) {
        __syncthreads();
        const unsigned base=place+static_cast<unsigned>(window%2*slices*line*16);
        const auto operand=[&](int r,int k) { load_operand(a[r],base+static_cast<unsigned>((k*2*line+r*16)*16)); };
#pragma unroll
        for(int r=0;r<groups;++r)operand(r,0);
        if(window+1<windows) { keep(coming,window+1);fetch(coming,window+2); }
#pragma unroll
        for(int k=0;k<window_steps;++k)
#pragma unroll
            for(int r=0;r<groups;++r) {
#pragma unroll
                for(int n=0;n<tiles;++n) { const auto& b=ring[k%depth][n/2];multiply(sums[r][n],a[r],n%2?b.z:b.x,n%2?b.w:b.y); }
                // A load waits for the products that still read its registers.
                // Those of the previous group and step are free by now.
                if(!r)request(window*window_steps+k+depth-1,(k+depth-1)%depth);
                if(r && k+1<window_steps)operand(r-1,k+1);
                if(!r && k)operand(groups-1,k);
            }
    }
    const int joints=w.outputs/16;
#pragma unroll
    for(int r=0;r<groups;++r) {
        const int group=corner/16+team*groups+r;if(group*16>=w.count)continue;
#pragma unroll
        for(int n=0;n<tiles;n+=2)
            hidden[(static_cast<std::size_t>(group)*joints+(tile+n)/2)*32+lane]=make_uint4(gelu(sums[r][n][0]),gelu(sums[r][n][1]),gelu(sums[r][n+1][0]),gelu(sums[r][n+1][1]));
    }
#endif
}
// The second layer and the shortcut.
template<int groups,int tiles>
__global__ void lower(const uint4* __restrict__ hidden,const uint4* __restrict__ weights,const uint2* __restrict__ bias,const uint2* __restrict__ shortcut,const uint2* __restrict__ scales,uint2* __restrict__ out,Extent w) {
#if __CUDA_ARCH__ >= 800
    constexpr int depth=Ahead<groups,tiles>::depth,width=teams*groups*16;
    const int thread=threadIdx.x,lane=thread&31,warp=thread>>5,member=warp%members,team=warp/members,g=lane>>2,t=lane&3;
    const int steps=w.inputs/16,corner=blockIdx.y*width,tile=(blockIdx.x*members+member)*tiles,group=corner/16+team*groups,last=(w.count-1)/16;
    const auto* const own=weights+static_cast<std::size_t>(tile/2)*steps*32+lane;
    uint4 ring[depth][tiles/2],pixels[depth][groups];
    const auto request=[&](int step,int slot) {
        if(step>=steps)return;
#pragma unroll
        for(int m=0;m<tiles/2;++m)ring[slot][m]=own[(static_cast<std::size_t>(m)*steps+step)*32];
#pragma unroll
        for(int r=0;r<groups;++r)pixels[slot][r]=hidden[(static_cast<std::size_t>(min(group+r,last))*steps+step)*32+lane];
    };
#pragma unroll
    for(int d=0;d<depth-1;++d)request(d,d);
    unsigned sums[groups][tiles][2];start_sums(sums,bias,tile,t);
#pragma unroll 1
    for(int step=0;step<steps;step+=depth)
#pragma unroll
        for(int d=0;d<depth;++d)
#pragma unroll
            for(int r=0;r<groups;++r) {
                const unsigned a[4]{pixels[d][r].x,pixels[d][r].y,pixels[d][r].z,pixels[d][r].w};
#pragma unroll
                for(int n=0;n<tiles;++n) { const auto& b=ring[d][n/2];multiply(sums[r][n],a,n%2?b.z:b.x,n%2?b.w:b.y); }
                // A load waits for the products that still read its registers.
                // Those of the previous step are free by now.
                if(!r)request(step+d+depth-1,(d+depth-1)%depth);
            }
#pragma unroll
    for(int r=0;r<groups;++r)
#pragma unroll
        for(int half=0;half<2;++half) {
            const int x=(group+r)*16+g+8*half;if(x>=w.count)continue;
#pragma unroll
            for(int n=0;n<tiles;n+=2) {
                const int at=(tile+n)*2+t;auto value=make_uint2(sums[r][n][half],sums[r][n+1][half]);
                if(shortcut) {
                    auto old=shortcut[static_cast<std::size_t>(x)*(w.outputs/4)+at];
                    if(scales) { const auto scale=scales[x/w.area*(w.outputs/4)+at];old=make_uint2(bits_of(__hmul2(pair_of(old.x),pair_of(scale.x))),bits_of(__hmul2(pair_of(old.y),pair_of(scale.y)))); }
                    value=make_uint2(sum(value.x,old.x),sum(value.y,old.y));
                }
                out[static_cast<std::size_t>(x)*(w.outputs/4)+at]=value;
            }
        }
#endif
}

struct MixCall { const uint4 *in,*scales,*weights;const unsigned* bias;__half* out;int count,area,processors; };
// A way to divide the pixels among blocks, and its estimated time.
struct Division { int groups{},teams{};double cycles{1e30}; };
template<int inputs,int outputs> constexpr int mix_bytes(int groups,int teams) { return (inputs/8*16+Fixed<inputs,outputs>::joints*32)*16*groups*teams; }
template<int inputs,int outputs,int groups> cudaError_t divide(const MixCall& c,Division& best) {
    using M=Fixed<inputs,outputs>;cudaFuncAttributes kernel{};
    if(const auto error=cudaFuncGetAttributes(&kernel,mix<inputs,outputs,groups>);error!=cudaSuccess)return error;
    for(int teams=1;teams*M::split*32<=kernel.maxThreadsPerBlock && mix_bytes<inputs,outputs>(groups,teams)<=shared_limit;++teams) {
        const int width=teams*groups*16,blocks=(c.count+width-1)/width,rounds=(blocks+c.processors-1)/c.processors;
        // Measured on an RTX 4090: a quarter SM starts a tensor core operation
        // (2048 products) every 16.5 cycles. An SM gets 24 bytes of weights
        // per cycle, or 13 if all SMs read. The choice that this makes was at
        // most 7 % (1 us) slower than the best for every size measured.
        const double weights=static_cast<double>(inputs+outputs)*M::mix.hidden(),busy=std::min(blocks,c.processors);
        const double compute=(teams*M::split+3)/4*16.5*groups*16*weights/2048/M::split,fetch=weights*2/std::min(24.,13.*c.processors/busy);
        const double cycles=rounds*std::max(compute,fetch);
        // At equal cost larger groups need fewer loads.
        if(cycles<best.cycles || (cycles==best.cycles && groups>best.groups))best={groups,teams,cycles};
    }
    return cudaSuccess;
}
template<int inputs,int outputs,int groups> cudaError_t launch_mix(const MixCall& c,int teams,cudaStream_t stream) {
    const int width=teams*groups*16,bytes=mix_bytes<inputs,outputs>(groups,teams);
    if(const auto error=cudaFuncSetAttribute(mix<inputs,outputs,groups>,cudaFuncAttributeMaxDynamicSharedMemorySize,bytes);error!=cudaSuccess)return error;
    mix<inputs,outputs,groups><<<(c.count+width-1)/width,teams*Fixed<inputs,outputs>::split*32,static_cast<std::size_t>(bytes),stream>>>(c.in,c.scales,c.weights,c.bias,c.out,c.count,c.area);
    return cudaPeekAtLastError();
}
// Many pixels per block save weight traffic, but the last round of blocks
// should not leave most processors idle.
template<int inputs,int outputs,int... groups> cudaError_t launch_mix(const MixCall& c,cudaStream_t stream,std::integer_sequence<int,groups...>) {
    Division best;cudaError_t error=cudaSuccess;
    ((error=error==cudaSuccess?divide<inputs,outputs,groups>(c,best):error),...);
    if(error==cudaSuccess && !best.groups)error=cudaErrorLaunchOutOfResources;
    ((error=error==cudaSuccess && groups==best.groups?launch_mix<inputs,outputs,groups>(c,best.teams,stream):error),...);
    return error;
}
// Up to 64 channels the weights are so few that every block may fetch its own.
// Small blocks with three groups were within 0.6 us of the best division at
// every size measured.
template<int inputs,int outputs> cudaError_t launch_narrow(const MixCall& c,cudaStream_t stream) {
    return launch_mix<inputs,outputs,3>(c,Fixed<inputs,outputs>::split>1?1:2,stream);
}
// The shapes of a block of the wide layers: groups*16+tiles.
using Shapes=std::integer_sequence<int,6*16+8,6*16+6,3*16+6,3*16+4,2*16+4>;
struct WideCall { const uint4 *in,*scales;const __half *expand,*expand_bias,*project,*project_bias;uint4* hidden;uint2* out;int count,area,inputs,outputs,processors;bool shortcut; };
// The fastest shape for a layer.
template<int... shapes> int shape_of(int count,int inputs,int outputs,int processors,std::integer_sequence<int,shapes...>) {
    int best=0;double least=1e30;
    for(const int shape:{shapes...}) {
        const int groups=shape/16,tiles=shape%16,pixels=teams*groups*16,own=members*tiles*8;if(outputs%own)continue;
        const int blocks=(count+pixels-1)/pixels*(outputs/own),rounds=(blocks+processors-1)/processors,busy=std::min(blocks,processors);
        // Fitted to an RTX 4090. The choice was at most 5 % slower than the best
        // of ten shapes for the sizes measured.
        const double compute=2*16.5*groups*tiles*(inputs/16),fetch=(pixels+own)*2.*inputs/std::min(20.,14.*processors/busy),cycles=rounds*(500+std::max(compute,fetch));
        if(cycles<least) { least=cycles;best=shape; }
    }
    return best;
}
template<int shape> cudaError_t launch_raise(const WideCall& c,int chosen,cudaStream_t stream) {
    constexpr int groups=shape/16,tiles=shape%16,pixels=teams*groups*16,bytes=16*(pixels+1)*16;
    if(shape!=chosen)return cudaSuccess;
    if(const auto error=cudaFuncSetAttribute(raise<groups,tiles>,cudaFuncAttributeMaxDynamicSharedMemorySize,bytes);error!=cudaSuccess)return error;
    const dim3 grid(2*c.inputs/(members*tiles*8),(c.count+pixels-1)/pixels);
    raise<groups,tiles><<<grid,wide_threads,static_cast<std::size_t>(bytes),stream>>>(c.in,c.scales,reinterpret_cast<const uint4*>(c.expand),reinterpret_cast<const uint2*>(c.expand_bias),c.hidden,
        {c.count,c.area,c.inputs,2*c.inputs});
    return cudaPeekAtLastError();
}
template<int shape> cudaError_t launch_lower(const WideCall& c,int chosen,cudaStream_t stream) {
    constexpr int groups=shape/16,tiles=shape%16,pixels=teams*groups*16;
    if(shape!=chosen)return cudaSuccess;
    const dim3 grid(c.outputs/(members*tiles*8),(c.count+pixels-1)/pixels);
    lower<groups,tiles><<<grid,wide_threads,0,stream>>>(c.hidden,reinterpret_cast<const uint4*>(c.project),reinterpret_cast<const uint2*>(c.project_bias),
        c.shortcut?reinterpret_cast<const uint2*>(c.in):nullptr,reinterpret_cast<const uint2*>(c.scales),c.out,{c.count,c.area,2*c.inputs,c.outputs});
    return cudaPeekAtLastError();
}
template<int... shapes> cudaError_t launch_wide(const WideCall& c,cudaStream_t stream,std::integer_sequence<int,shapes...> all) {
    const int first=shape_of(c.count,c.inputs,2*c.inputs,c.processors,all),second=shape_of(c.count,2*c.inputs,c.outputs,c.processors,all);
    if(!first || !second)return cudaErrorInvalidValue;
    cudaError_t error=cudaSuccess;
    ((error=error==cudaSuccess?launch_raise<shapes>(c,first,stream):error),...);
    ((error=error==cudaSuccess?launch_lower<shapes>(c,second,stream):error),...);
    return error;
}
using Usual=std::integer_sequence<int,1,3>;using Wide=std::integer_sequence<int,1,2,4,6>;
cudaError_t launch_mix(int inputs,int outputs,const MixCall& c,cudaStream_t stream) {
    switch(inputs*1024+outputs) {
    case 32*1024+32:return launch_narrow<32,32>(c,stream);
    case 32*1024+48:return launch_narrow<32,48>(c,stream);
    case 48*1024+48:return launch_narrow<48,48>(c,stream);
    case 48*1024+64:return launch_narrow<48,64>(c,stream);
    case 64*1024+64:return launch_narrow<64,64>(c,stream);
    case 64*1024+160:return launch_mix<64,160>(c,stream,Usual{});
    case 160*1024+160:return launch_mix<160,160>(c,stream,Usual{});
    case 96*1024+96:return launch_mix<96,96>(c,stream,Usual{});
    case 96*1024+192:return launch_mix<96,192>(c,stream,Usual{});
    case 192*1024+192:return launch_mix<192,192>(c,stream,Usual{});
    case 192*1024+384:return launch_mix<192,384>(c,stream,Usual{});
    case 384*1024+384:return launch_mix<384,384>(c,stream,Usual{});
    case 128*1024+128:return launch_mix<128,128>(c,stream,Usual{});
    case 128*1024+256:return launch_mix<128,256>(c,stream,Usual{});
    case 256*1024+256:return launch_mix<256,256>(c,stream,Wide{});
    case 256*1024+512:return launch_mix<256,512>(c,stream,Wide{});
    default:return cudaErrorInvalidValue;
    }
}
}

int BackboneUnit(const void* in,const void* weights,void* workspace,void* out,const unit::Unit& unit,int images,int height,int width,cudaStream_t stream) noexcept {
    if(!in || !weights || !workspace || !out || !supported(unit) || images<1 || height<1 || width<1)return cudaErrorInvalidValue;
    int device=0,processors=0;
    if(const auto error=cudaGetDevice(&device);error!=cudaSuccess)return error;
    if(const auto error=cudaDeviceGetAttribute(&processors,cudaDevAttrMultiProcessorCount,device);error!=cudaSuccess)return error;
    const Layout layout(unit);const auto* const values=static_cast<const __half*>(weights);
    Field f{height,width,unit.inputs,unit.down,reduced(height,unit.down),reduced(width,unit.across),0,0};
    const int area=f.out_height*f.out_width,slices=unit.inputs/8,count=chunks(unit.inputs);
    // About two blocks per processor, each with fewer than 256 threads.
    f.rows=std::clamp(240/slices,1,f.out_height);
    const int lines=images*reduced(f.out_height,f.rows),pieces=std::max(1,(2*processors+lines-1)/lines);
    f.run=std::clamp(reduced(f.out_width,pieces),std::min((16+f.rows-1)/f.rows,f.out_width),48);
    const dim3 grid(reduced(f.out_width,f.run),reduced(f.out_height,f.rows),images);const int parts=static_cast<int>(grid.x*grid.y);
    // The parts of the workspace, each aligned like a cache line.
    auto* free=static_cast<std::byte*>(workspace);
    const auto take=[&](std::size_t bytes) { auto* const start=free;free+=(bytes+127)/128*128;return start; };
    auto* const map=unit.outputs?reinterpret_cast<uint4*>(take(static_cast<std::size_t>(images)*area*unit.inputs*2)):static_cast<uint4*>(out);
    auto* const sums=unit.scaled?reinterpret_cast<float*>(take(static_cast<std::size_t>(images)*parts*unit.inputs*4)):nullptr;
    auto* const partial=unit.scaled?reinterpret_cast<float*>(take(static_cast<std::size_t>(images)*count*unit.squeezed()*4)):nullptr;
    auto* const scales=unit.scaled?reinterpret_cast<__half*>(take(static_cast<std::size_t>(images)*unit.inputs*2)):nullptr;
    auto* const hidden=is_wide(unit.inputs,unit.outputs)?reinterpret_cast<uint4*>(take(hidden_bytes(unit,images*area))):nullptr;
    const auto taps=[&]<Result result>(std::integral_constant<Result,result>) {
        const auto* from=static_cast<const uint4*>(in);const auto* tap=reinterpret_cast<const uint4*>(values);const auto* scale=reinterpret_cast<const uint4*>(scales);
        const auto bytes=result==Result::summed || result==Result::both?static_cast<std::size_t>(f.rows)*unit.inputs*4:std::size_t{};
        if(unit.across==1)depthwise<1,result><<<grid,slices*f.rows,bytes,stream>>>(from,tap,map,sums,scale,f);
        else depthwise<2,result><<<grid,slices*f.rows,bytes,stream>>>(from,tap,map,sums,scale,f);
    };
    if(unit.scaled) {
        // Without 1x1 layers the scaled outputs are the result. Making them
        // twice needs less memory traffic than storing them unscaled first.
        if(unit.outputs)taps(std::integral_constant<Result,Result::both>{});else taps(std::integral_constant<Result,Result::summed>{});
        const dim3 blocks(count,images);
        squeeze<<<blocks,scale_threads,(scale_threads+chunk/4)*16,stream>>>(reinterpret_cast<const float4*>(sums),reinterpret_cast<const uint4*>(values+layout.squeeze),partial,
            unit.inputs,unit.squeezed(),parts,1.F/static_cast<float>(area));
        excite<<<blocks,scale_threads,scale_threads*4,stream>>>(partial,values+layout.squeeze_bias,reinterpret_cast<const uint4*>(values+layout.expand),values+layout.expand_bias,
            scales,unit.inputs,unit.squeezed());
        if(!unit.outputs)taps(std::integral_constant<Result,Result::scaled>{});
    }
    else taps(std::integral_constant<Result,Result::stored>{});
    if(const auto error=cudaPeekAtLastError();error!=cudaSuccess || !unit.outputs)return error;
    if(hidden)return launch_wide({map,reinterpret_cast<const uint4*>(scales),values+layout.stream,values+layout.expand_offsets,values+layout.project,values+layout.bias,hidden,static_cast<uint2*>(out),
        images*area,area,unit.inputs,unit.outputs,processors,unit.inputs==unit.outputs},stream,Shapes{});
    return launch_mix(unit.inputs,unit.outputs,{map,reinterpret_cast<const uint4*>(scales),reinterpret_cast<const uint4*>(values+layout.stream),
        reinterpret_cast<const unsigned*>(values+layout.bias),static_cast<__half*>(out),images*area,area,processors},stream);
}
}
