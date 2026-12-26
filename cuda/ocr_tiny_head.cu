// The neck and head of the Tiny detector (tiny_head.hpp). TensorRT runs this
// part as about 60 kernels. The maps are thin, so the layers take less time
// than moving their results through GPU memory: the largest sum is never
// stored, and one kernel makes the parts of all four levels.
// ocr_pyramid_head.cu lists the hardware limits behind this code.
#include "ocr_tensor_core.cuh"
#include <okuread/prototype/tiny_head.hpp>
#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace okuread::prototype::gpu {
namespace {
using namespace tiny;

// The blocks of one launch over all levels, `each` for an image.
struct Blocks { int height[levels],width[levels],each[levels],first[levels+1]; };
struct Maps { uint4* data[levels]; };
struct Sums { float4* data[levels]; };
// How a level's channel sums become factors.
struct Scaling { const float4* sums;const uint4 *inner,*outer;const __half *inner_bias,*outer_bias;__half* factors;int channels,parts;float share; };
struct Scalings { Scaling level[levels]; };
struct Place { int level,image,index,height,width; };

#if __CUDA_ARCH__ >= 800 || !defined(__CUDA_ARCH__)
template<class T> __device__ __forceinline__ T pick(const T (&values)[levels],int level) {
    return level==0?values[0]:level==1?values[1]:level==2?values[2]:values[3];
}
__device__ __forceinline__ Place place_of(const Blocks& blocks,int block) {
    const int level=(block>=blocks.first[1])+(block>=blocks.first[2])+(block>=blocks.first[3]);
    block-=level==0?0:level==1?blocks.first[1]:level==2?blocks.first[2]:blocks.first[3];
    const int each=pick(blocks.each,level);
    return {level,block/each,block%each,pick(blocks.height,level),pick(blocks.width,level)};
}
#endif

// The sums of every channel over a piece of a backbone map.
__global__ void sumFeatures(const Maps maps,const Blocks blocks,const Sums sums) {
#if __CUDA_ARCH__ >= 800
    __shared__ float4 shared[sum_threads*2];
    const auto at=place_of(blocks,blockIdx.x);
    constexpr int eights[levels]{features[0]/8,features[1]/8,features[2]/8,features[3]/8};
    const int slices=pick(eights,at.level),slice=threadIdx.x%slices,line=threadIdx.x/slices,lines=sum_threads/slices;
    const int pixels=at.height*at.width,start=at.index*lines*sum_loads+line;
    const auto* map=pick(maps.data,at.level)+static_cast<std::size_t>(at.image)*pixels*slices+slice;
    uint4 value[sum_loads];
#pragma unroll
    for(int k=0;k<sum_loads;++k)value[k]=start+k*lines<pixels?map[static_cast<std::size_t>(start+k*lines)*slices]:none();
    float total[8]{};
#pragma unroll
    for(int k=0;k<sum_loads;++k) {
        const unsigned part[4]{value[k].x,value[k].y,value[k].z,value[k].w};
#pragma unroll
        for(int j=0;j<4;++j) { const auto two=__half22float2(pair_of(part[j]));total[2*j]+=two.x;total[2*j+1]+=two.y; }
    }
    shared[threadIdx.x*2]=make_float4(total[0],total[1],total[2],total[3]);shared[threadIdx.x*2+1]=make_float4(total[4],total[5],total[6],total[7]);
    __syncthreads();
    if(line)return;
    auto* out=pick(sums.data,at.level)+(static_cast<std::size_t>(at.image)*pick(blocks.each,at.level)+at.index)*slices*2+slice*2;
#pragma unroll
    for(int j=0;j<2;++j) {
        float4 all=make_float4(0,0,0,0);
#pragma unroll 4
        for(int l=0;l<lines;++l)all=sum(all,shared[(l*slices+slice)*2+j]);
        out[j]=all;
    }
#endif
}

// The factors of one level (blockIdx.x) of one image (blockIdx.y).
constexpr int scale_threads=256;
template<int inner_channels,int outputs>
__global__ void scaleChannels(const Scalings all) {
#if __CUDA_ARCH__ >= 800
    constexpr int most=(outputs==wide?features[levels-1]:outputs)/8;
    __shared__ float4 shared[scale_threads+most*2];
    const auto s=blockIdx.x==0?all.level[0]:blockIdx.x==1?all.level[1]:blockIdx.x==2?all.level[2]:all.level[3];
    const int thread=threadIdx.x,image=blockIdx.y,quads=s.channels/4,quad=thread%quads,line=thread/quads,lines=scale_threads/quads,eights=s.channels/8;
    uint4 a[most],b[inner_channels/8];float inner_offset=0,offset=0;
#pragma unroll
    for(int k=0;k<most;++k)a[k]=thread<inner_channels && k<eights?s.inner[thread*eights+k]:none();
#pragma unroll
    for(int k=0;k<inner_channels/8;++k)b[k]=thread<outputs?s.outer[thread*(inner_channels/8)+k]:none();
    if(thread<inner_channels)inner_offset=__half2float(s.inner_bias[thread]);
    if(thread<outputs)offset=__half2float(s.outer_bias[thread]);
    auto total=make_float4(0,0,0,0);
    if(line<lines)
#pragma unroll 4
        for(int p=line;p<s.parts;p+=lines)total=sum(total,s.sums[(static_cast<std::size_t>(image)*s.parts+p)*quads+quad]);
    shared[thread]=total;
    __syncthreads();
    if(!line) {
        total=make_float4(0,0,0,0);
#pragma unroll 4
        for(int l=0;l<lines;++l)total=sum(total,shared[l*quads+quad]);
        shared[scale_threads+quad]=make_float4(total.x*s.share,total.y*s.share,total.z*s.share,total.w*s.share);
    }
    __syncthreads();
    auto* const small=reinterpret_cast<float*>(shared);
    if(thread<inner_channels) {
        float value=inner_offset;
#pragma unroll
        for(int k=0;k<most;++k)if(k<eights)value+=inner(a[k],shared+scale_threads+2*k);
        small[thread]=fmaxf(value,0.F);
    }
    __syncthreads();
    if(thread>=outputs)return;
    float value=offset;
#pragma unroll
    for(int k=0;k<inner_channels/8;++k)value+=inner(b[k],shared+2*k);
    s.factors[image*outputs+thread]=__float2half_rn(1.F+fminf(fmaxf(value,0.F),1.F));
#endif
}

// The sum of a level: its scaled 1x1 layer plus the sum of the next smaller
// level, enlarged. A warp makes two rows of 16 pixels.
constexpr int sum_warps=4;
template<int channels>
__global__ void sumLevel(const uint2* __restrict__ in,const uint4* __restrict__ weights,const uint4* __restrict__ factors,const uint4* __restrict__ smaller,uint4* __restrict__ out,int height,int width) {
#if __CUDA_ARCH__ >= 800
    constexpr int steps=channels/16,tiles_=wide/8;
    const int lane=threadIdx.x&31,g=lane>>2,t=lane&3,image=blockIdx.z,x0=blockIdx.x*16+g,y0=(blockIdx.y*sum_warps+(threadIdx.x>>5))*2;
    uint2 pixel[2][2][steps];
#pragma unroll
    for(int r=0;r<2;++r)
#pragma unroll
        for(int h=0;h<2;++h) {
            const int x=x0+8*h,y=y0+r;const auto* from=in+((static_cast<std::size_t>(image)*height+y)*width+x)*(channels/4)+t;
#pragma unroll
            for(int k=0;k<steps;++k)pixel[r][h][k]=x<width && y<height?from[k*4]:make_uint2(0,0);
        }
    Stream<tiles_/2,3> stream;stream.start(weights+lane);
    uint4 scale[2],coarse[2][2][2];
#pragma unroll
    for(int m=0;m<2;++m) {
        scale[m]=factors[image*(wide/8)+m*4+t];
#pragma unroll
        for(int r=0;r<2;++r)
#pragma unroll
            for(int h=0;h<2;++h) {
                const int x=x0+8*h,y=y0+r;
                coarse[r][h][m]=smaller && x<width && y<height?smaller[((static_cast<std::size_t>(image)*(height/2)+y/2)*(width/2)+x/2)*(wide/8)+m*4+t]:none();
            }
    }
    unsigned sums[2][tiles_][2];clear(sums);
#pragma unroll
    for(int k=0;k<steps;++k) {
#pragma unroll
        for(int r=0;r<2;++r) { const unsigned a[4]{pixel[r][0][k].x,pixel[r][1][k].x,pixel[r][0][k].y,pixel[r][1][k].y};stream.use(k,a,sums[r]); }
        stream.refill(k);
    }
#pragma unroll
    for(int r=0;r<2;++r)
#pragma unroll
        for(int h=0;h<2;++h) {
            const int x=x0+8*h,y=y0+r;if(x>=width || y>=height)continue;
#pragma unroll
            for(int m=0;m<2;++m)
                out[((static_cast<std::size_t>(image)*height+y)*width+x)*(wide/8)+m*4+t]=
                    add_product(make_uint4(sums[r][m*4][h],sums[r][m*4+1][h],sums[r][m*4+2][h],sums[r][m*4+3][h]),scale[m],coarse[r][h][m]);
        }
#endif
}

// The depthwise 5x5 layer and the 1x1 layer behind it, for all levels. The
// sums of 16 channels at a time go to shared memory, eight neighbouring pixels
// of a channel side by side, as the rows of a product whose left operand are
// the weights. One channel of 16 rows is then the left operand of the
// depthwise layer: its weights form a band, output n uses inputs n+2 to n+6.
constexpr int mix_warps=8;
__global__ void mixLevels(const Blocks blocks,const Maps sums,const uint4* __restrict__ fine,const uint4* __restrict__ lateral,const uint4* __restrict__ factors,
                          const uint4* __restrict__ spread,const uint4* __restrict__ reduce,const unsigned* __restrict__ bias,const Maps parts,const Sums totals) {
#if __CUDA_ARCH__ >= 800
    constexpr int halves=tile/8,strips=halves+1,rows=tile+side-1,octets=strips*rows,channel_step=octets+1,groups=wide/16,own=(octets+mix_warps-1)/mix_warps,channels=16/mix_warps,detail_slices=features[0]/8;
    // The odd steps spread the rows of an operand over the memory banks.
    __shared__ uint4 pixels[16*channel_step],mixed[halves*tile*17];
    __shared__ float4 partial[mix_warps*4];
    const auto at=place_of(blocks,blockIdx.x);
    const int across=(at.width+tile-1)/tile,x0=at.index%across*tile,y0=at.index/across*tile;
    const int lane=threadIdx.x&31,warp=threadIdx.x>>5,g=lane>>2,t=lane&3;
    // The sums of level 0 are made here from the backbone's map and the
    // enlarged sums of level 1. Those of the other levels are complete.
    const bool finest=at.level==0;const int shift=finest?1:0;
    const auto* source=finest?sums.data[1]:pick(sums.data,at.level);
    uint4 detail[own],known[own];
    const auto column=[&](int e) { return x0+(warp+e*mix_warps)%strips*8-4+g; };
    const auto row=[&](int e) { return y0+(warp+e*mix_warps)/strips-side/2; };
    const auto inside=[&](int e) { const int x=column(e),y=row(e);return warp+e*mix_warps<octets && x>=0 && y>=0 && x<at.width && y<at.height; };
    const auto request=[&](int half) {
#pragma unroll
        for(int e=0;e<own;++e)
            known[e]=inside(e)?source[((static_cast<std::size_t>(at.image)*(at.height>>shift)+(row(e)>>shift))*(at.width>>shift)+(column(e)>>shift))*(wide/8)+half*4+t]:none();
    };
    request(0);
#pragma unroll
    for(int e=0;e<own;++e)detail[e]=finest && inside(e)?fine[((static_cast<std::size_t>(at.image)*at.height+row(e))*at.width+column(e))*detail_slices+t]:none();
    uint4 left[2],taps[channels][row_pairs],right;
    const auto* own_taps=spread+static_cast<std::size_t>(at.level)*(wide*row_pairs*distances)+(2*t-g+distances/2);
    const auto request_left=[&](int q) { if(finest)
#pragma unroll
        for(int k=0;k<2;++k)left[k]=lateral[(q*2+k)*32+lane]; };
    const auto request_taps=[&](int q) {
#pragma unroll
        for(int c=0;c<channels;++c)
#pragma unroll
            for(int p=0;p<row_pairs;++p)taps[c][p]=own_taps[((q*16+warp*channels+c)*row_pairs+p)*distances];
    };
    const auto request_right=[&](int q) { right=reduce[(at.level*groups+q)*32+lane]; };
    request_left(0);request_taps(0);request_right(0);
    // Factors of the channels in rows g and g+8, two for each group.
    uint4 scale=none();if(finest)scale=factors[at.image*(wide/8)+g];
    unsigned results[2][narrow/8][2];
#pragma unroll
    for(int n=0;n<narrow/8;++n) {
        const unsigned value=bias[at.level*(narrow/2)+t*2+n];
#pragma unroll
        for(int o=0;o<2;++o)results[o][n][0]=results[o][n][1]=value;
    }
    // The left operand that copies its right one.
    const unsigned one=g/2==t?g%2?0x3c000000U:0x3c00U:0U,same[4]{one,0U,0U,one};
    const unsigned pixel_rows=shared_address(pixels)+(lane&15)*16;
    // A warp makes four rows of eight pixels, two rows per operand.
    const unsigned mixed_rows=shared_address(mixed)+(((warp&1)*tile+(warp>>1)*4+(lane>>3&1))*17+(lane&7)+(lane>>4)*8)*16;
#pragma unroll
    for(int q=0;q<groups;++q) {
#pragma unroll
        for(int e=0;e<own;++e) {
            unsigned value[2]{0U,0U};
            if(finest) {
                multiply(value,&left[0].x,detail[e].x,detail[e].y);multiply(value,&left[1].x,detail[e].z,detail[e].w);
                const auto two=pair_of(q==0?scale.x:q==1?scale.y:q==2?scale.z:scale.w);
                value[0]=bits_of(__hmul2(pair_of(value[0]),__half2half2(__low2half(two))));value[1]=bits_of(__hmul2(pair_of(value[1]),__half2half2(__high2half(two))));
            }
            multiply(value,same,q&1?known[e].z:known[e].x,q&1?known[e].w:known[e].y);
            const int octet=warp+e*mix_warps,to=octet%strips*rows+octet/strips;
            if(octet<octets)
#pragma unroll
                for(int j=0;j<2;++j)reinterpret_cast<unsigned*>(&pixels[(g+8*j)*channel_step+to])[t]=value[j];
        }
        if(q==1)request(1);
        if(q+1<groups)request_left(q+1);
        __syncthreads();
#pragma unroll
        for(int c=0;c<channels;++c) {
            const unsigned first=pixel_rows+(warp*channels+c)*(channel_step*16);
            unsigned result[halves][2]{};
#pragma unroll
            for(int v=0;v<side;++v) {
                unsigned a[strips][2];
#pragma unroll
                for(int s=0;s<strips;++s)load_half(a[s],first+(s*rows+v)*16);
#pragma unroll
                for(int h=0;h<halves;++h) {
                    const unsigned operand[4]{a[h][0],a[h][1],a[h+1][0],a[h+1][1]};
                    multiply(result[h],operand,v&1?taps[c][v/2].z:taps[c][v/2].x,v&1?taps[c][v/2].w:taps[c][v/2].y);
                }
            }
#pragma unroll
            for(int h=0;h<halves;++h)
#pragma unroll
                for(int j=0;j<2;++j)reinterpret_cast<unsigned*>(&mixed[(h*tile+g+8*j)*17+warp*channels+c])[t]=result[h][j];
        }
        if(q+1<groups)request_taps(q+1);
        __syncthreads();
#pragma unroll
        for(int o=0;o<2;++o) {
            unsigned a[4];load_turned(a,mixed_rows+o*2*17*16);
            multiply(results[o][0],a,right.x,right.y);multiply(results[o][1],a,right.z,right.w);
        }
        if(q+1<groups)request_right(q+1);
        // The next group overwrites both arrays.
        __syncthreads();
    }
    float total[4]{};auto* out=reinterpret_cast<uint2*>(pick(parts.data,at.level));
#pragma unroll
    for(int o=0;o<2;++o)
#pragma unroll
        for(int h=0;h<2;++h) {
            const int x=x0+(warp&1)*8+g,y=y0+(warp>>1)*4+2*o+h;if(x>=at.width || y>=at.height)continue;
            const auto value=make_uint2(results[o][0][h],results[o][1][h]);const auto a=__half22float2(pair_of(value.x)),b=__half22float2(pair_of(value.y));
            out[((static_cast<std::size_t>(at.image)*at.height+y)*at.width+x)*(narrow/4)+t]=value;
            total[0]+=a.x;total[1]+=a.y;total[2]+=b.x;total[3]+=b.y;
        }
#pragma unroll
    for(int bit=4;bit<32;bit*=2)
#pragma unroll
        for(int j=0;j<4;++j)total[j]+=__shfl_xor_sync(~0U,total[j],bit);
    if(!g)partial[warp*4+t]=make_float4(total[0],total[1],total[2],total[3]);
    __syncthreads();
    if(g || warp)return;
    auto all=partial[t];
#pragma unroll
    for(int w=1;w<mix_warps;++w)all=sum(all,partial[w*4+t]);
    pick(totals.data,at.level)[(static_cast<std::size_t>(at.image)*pick(blocks.each,at.level)+at.index)*(narrow/4)+t]=all;
#endif
}

// Joins the scaled parts, enlarged to level 0, and runs the last convolution,
// both enlarging layers and the sigmoid. A warp makes two rows of 16 pixels.
__global__ void finishPixels(const Maps parts,const uint4* __restrict__ factors,const __half* __restrict__ weights,float* __restrict__ out,int images,int height,int width) {
#if __CUDA_ARCH__ >= 800
    constexpr int threads=128,rows=threads/16,staged_width=18,slices=wide/8,pitch=slices*staged_width,steps=3*(wide/16),staged_pixels=(rows+2)*staged_width,each=threads/slices,loads=(staged_pixels+each-1)/each;
    // Eight channels of neighbouring pixels lie side by side.
    __shared__ uint4 pixels[(rows+2)*pitch];
    const int image=blockIdx.z,x0=blockIdx.x*16,y0=blockIdx.y*rows,lane=threadIdx.x&31,first=(threadIdx.x>>5)*2,g=lane>>2,t=lane&3;
    const auto* const packed_weights=reinterpret_cast<const uint4*>(weights);
    // The join takes the smallest level first.
    const int slice=threadIdx.x%slices,level=levels-1-slice/2;
    const auto* const map=pick(parts.data,level)+(static_cast<std::size_t>(image)*(height>>level)*(width>>level))*(narrow/8)+slice%2;
    uint4 moved[loads];
#pragma unroll
    for(int e=0;e<loads;++e) {
        const int i=threadIdx.x/slices+e*each,x=x0+i%staged_width-1,y=y0+i/staged_width-1;
        moved[e]=i<staged_pixels && x>=0 && y>=0 && x<width && y<height?map[(static_cast<std::size_t>(y>>level)*(width>>level)+(x>>level))*(narrow/8)]:none();
    }
    const auto scale=factors[(level*images+image)*(narrow/8)+slice%2];
    Stream<1,3> stream;stream.start(packed_weights+Layout::join/8+lane);
    uint4 enlarge[4],last[narrow/8];
#pragma unroll
    for(int part=0;part<4;++part)enlarge[part]=packed_weights[Layout::enlarge/8+part*32+lane];
#pragma unroll
    for(int n=0;n<narrow/8;++n)last[n]=packed_weights[Layout::last/8+n*4+t];
    unsigned sums[2][narrow/8][2],offset[narrow/8];
#pragma unroll
    for(int n=0;n<narrow/8;++n) {
        const auto* pairs=reinterpret_cast<const unsigned*>(weights);
        const unsigned value=pairs[Layout::join_bias/2+n*4+t];offset[n]=pairs[Layout::enlarge_bias/2+n*4+t];
#pragma unroll
        for(int r=0;r<2;++r)sums[r][n][0]=sums[r][n][1]=value;
    }
    const float last_offset=__half2float(weights[Layout::last_bias]);
#pragma unroll
    for(int e=0;e<loads;++e) {
        const int i=threadIdx.x/slices+e*each;
        if(i<staged_pixels)pixels[i/staged_width*pitch+slice*staged_width+i%staged_width]=product(moved[e],scale);
    }
    __syncthreads();
    unsigned at=shared_address(pixels)+(first*pitch+(lane>>4)*staged_width+(lane&15))*16;
#pragma unroll
    for(int v=0;v<3;++v) {
#pragma unroll
        for(int step=0;step<steps;++step) {
#pragma unroll
            for(int r=0;r<2;++r) {
                unsigned a[4];load_operand(a,at+(r*pitch+step%(wide/16)*2*staged_width+step/(wide/16))*16);
                stream.use(step,a,sums[r]);
            }
            stream.refill(step);
        }
        stream.turn(steps);at+=pitch*16;
    }
    // Both tiles of 16 pixels are the next left operand as they are.
    unsigned joined[2][4];
#pragma unroll
    for(int r=0;r<2;++r)
#pragma unroll
        for(int j=0;j<4;++j)joined[r][j]=larger(sums[r][j/2][j%2],0U);
#pragma unroll
    for(int part=0;part<4;++part) {
        float total[2][2][4]{};
#pragma unroll
        for(int r=0;r<2;++r) {
            unsigned wider[narrow/8][2];
#pragma unroll
            for(int n=0;n<narrow/8;++n) { wider[n][0]=wider[n][1]=offset[n];multiply(wider[n],joined[r],n?enlarge[part].z:enlarge[part].x,n?enlarge[part].w:enlarge[part].y); }
#pragma unroll
            for(int n=0;n<narrow/8;++n) {
                // Four outputs for each of this lane's two channels.
                const auto* w=reinterpret_cast<const __half2*>(&last[n]);
#pragma unroll
                for(int h=0;h<2;++h) {
                    const auto value=pair_of(wider[n][h]);const float low=fmaxf(__low2float(value),0.F),high=fmaxf(__high2float(value),0.F);
#pragma unroll
                    for(int o=0;o<4;++o)total[r][h][o]+=low*__low2float(w[o])+high*__high2float(w[o]);
                }
            }
        }
#pragma unroll
        for(int r=0;r<2;++r)
#pragma unroll
            for(int h=0;h<2;++h) {
                // Lane t keeps output t of the four lanes with the same pixel.
                float* s=total[r][h];const int far=t^2;
                const float a=__shfl_xor_sync(~0U,s[(far&2)],2),b=__shfl_xor_sync(~0U,s[(far&2)+1],2);
                const float even=s[t&2]+a,odd=s[(t&2)+1]+b;
                const float result=(t&1?odd:even)+__shfl_xor_sync(~0U,t&1?even:odd,1)+last_offset;
                const int y=y0+first+r,x=x0+g+8*h;
                if(x>=width || y>=height)continue;
                const int py=4*y+2*(part>>1)+(t>>1),px=4*x+2*(part&1)+(t&1);
                out[(static_cast<std::size_t>(image)*(4*height)+py)*(4*width)+px]=1.F/(1.F+__expf(-result));
            }
    }
#endif
}

template<class Each> Blocks blocks_of(int images,int height,int width,Each each) {
    Blocks blocks{};
    for(int level=0;level<levels;++level) {
        blocks.height[level]=height>>level;blocks.width[level]=width>>level;blocks.each[level]=each(level,height>>level,width>>level);
        blocks.first[level+1]=blocks.first[level]+images*blocks.each[level];
    }
    return blocks;
}
template<int level> void launch_sum(const void* const* maps,const uint4* weights,const __half* factors,const Maps& sums,int images,int height,int width,cudaStream_t stream) {
    const int h=height>>level,w=width>>level;
    sumLevel<features[level]><<<dim3((w+15)/16,(h+2*sum_warps-1)/(2*sum_warps),images),32*sum_warps,0,stream>>>(static_cast<const uint2*>(maps[level]),weights,reinterpret_cast<const uint4*>(factors),
        level+1<levels?sums.data[(level+1)%levels]:nullptr,sums.data[level],h,w);
}
int launch_group(const void* const* maps,const void* weights,void* workspace,float* out,int images,int height,int width,cudaStream_t stream) {
    const auto* const w=static_cast<const __half*>(weights);
    const auto operands=[&](std::size_t offset) { return reinterpret_cast<const uint4*>(w+offset); };
    auto* free=static_cast<std::byte*>(workspace);
    const auto take=[&](std::size_t bytes) { auto* const start=free;free+=(bytes+127)/128*128;return start; };
    const auto piece_blocks=blocks_of(images,height,width,[](int level,int h,int v) { return pieces(h*v,features[level]); });
    const auto tile_blocks=blocks_of(images,height,width,[](int,int h,int v) { return tiles(h,v); });
    Maps features_in{},sums{},parts{};Sums feature_sums{},part_sums{};
    for(int level=0;level<levels;++level) {
        const auto pixels=static_cast<std::size_t>(images)*(height>>level)*(width>>level);
        features_in.data[level]=static_cast<uint4*>(const_cast<void*>(maps[level]));
        if(level)sums.data[level]=reinterpret_cast<uint4*>(take(pixels*wide*2));
        parts.data[level]=reinterpret_cast<uint4*>(take(pixels*narrow*2));
        feature_sums.data[level]=reinterpret_cast<float4*>(take(static_cast<std::size_t>(images)*piece_blocks.each[level]*features[level]*4));
        part_sums.data[level]=reinterpret_cast<float4*>(take(static_cast<std::size_t>(images)*tile_blocks.each[level]*narrow*4));
    }
    auto* const factors=reinterpret_cast<__half*>(take(static_cast<std::size_t>(levels)*images*wide*2));
    auto* const part_factors=reinterpret_cast<__half*>(take(static_cast<std::size_t>(levels)*images*narrow*2));
    const dim3 scalings(levels,images);

    sumFeatures<<<piece_blocks.first[levels],sum_threads,0,stream>>>(features_in,piece_blocks,feature_sums);
    Scalings wide_scaling{},narrow_scaling{};std::size_t inner=Layout::means;
    for(int level=0;level<levels;++level) {
        const auto l=static_cast<std::size_t>(level);const float share=1.F/static_cast<float>((height>>level)*(width>>level));
        wide_scaling.level[level]={feature_sums.data[level],operands(inner),operands(Layout::factors+l*wide*wide_inner),w+Layout::means_bias+l*wide_inner,w+Layout::factors_bias+l*wide,
                                   factors+l*images*wide,features[level],piece_blocks.each[level],share};
        narrow_scaling.level[level]={part_sums.data[level],operands(Layout::part_means+l*narrow_inner*narrow),operands(Layout::part_factors+l*narrow*narrow_inner),
                                     w+Layout::part_means_bias+l*narrow_inner,w+Layout::part_factors_bias+l*narrow,part_factors+l*images*narrow,narrow,tile_blocks.each[level],share};
        inner+=static_cast<std::size_t>(wide_inner)*features[level];
    }
    scaleChannels<wide_inner,wide><<<scalings,scale_threads,0,stream>>>(wide_scaling);
    constexpr std::size_t lateral1=Layout::lateral+packed(1,features[0],wide),lateral2=lateral1+packed(1,features[1],wide),lateral3=lateral2+packed(1,features[2],wide);
    launch_sum<3>(maps,operands(lateral3),factors+std::size_t{3}*images*wide,sums,images,height,width,stream);
    launch_sum<2>(maps,operands(lateral2),factors+std::size_t{2}*images*wide,sums,images,height,width,stream);
    launch_sum<1>(maps,operands(lateral1),factors+std::size_t{1}*images*wide,sums,images,height,width,stream);
    mixLevels<<<tile_blocks.first[levels],32*mix_warps,0,stream>>>(tile_blocks,sums,features_in.data[0],operands(Layout::lateral),reinterpret_cast<const uint4*>(factors),
        operands(Layout::spread),operands(Layout::reduce),reinterpret_cast<const unsigned*>(w+Layout::reduce_bias),parts,part_sums);
    scaleChannels<narrow_inner,narrow><<<scalings,scale_threads,0,stream>>>(narrow_scaling);
    finishPixels<<<dim3((width+15)/16,(height+7)/8,images),128,0,stream>>>(parts,reinterpret_cast<const uint4*>(part_factors),w,out,images,height,width);
    return cudaPeekAtLastError();
}
} // namespace

int TinyHead(const void* const* maps,const void* weights,void* workspace,float* out,int images,int height,int width,cudaStream_t stream) noexcept {
    const auto aligned=[](const void* pointer) { return pointer && reinterpret_cast<std::uintptr_t>(pointer)%16==0; };
    if(!maps || !aligned(weights) || !aligned(workspace) || !out || images<1 || height<8 || width<8 || height%8 || width%8)return cudaErrorInvalidValue;
    for(int level=0;level<levels;++level)if(!aligned(maps[level]))return cudaErrorInvalidValue;
    const int each=group(images,height,width);
    for(int first=0;first<images;first+=each) {
        const void* own[levels];
        for(int level=0;level<levels;++level)own[level]=static_cast<const __half*>(maps[level])+static_cast<std::size_t>(first)*(height>>level)*(width>>level)*features[level];
        if(const int error=launch_group(own,weights,workspace,out+static_cast<std::size_t>(first)*16*height*width,std::min(each,images-first),height,width,stream))return error;
    }
    return cudaSuccess;
}
}
