// The neck and head of the Medium detector (pyramid_head.hpp). TensorRT runs
// this part as 67 kernels. Here one launch covers all four levels of a layer
// where it can, so the small levels do not each wait for a mostly idle GPU.
//
// Four facts about the RTX 30 to 50 cards shape the kernels. Tensor cores add
// up in FP16 at twice the speed of FP32. The load unit of an SM serves 16 lanes
// and one cache line per cycle, so a warp reads weights as one solid piece. It
// serves shared memory at full speed only if eight rows of an operand lie side
// by side. And a load takes hundreds of cycles, so weights are requested
// several steps before their use.
#include "ocr_tensor_core.cuh"
#include <okuread/prototype/pyramid_head.hpp>
#include <cstdint>

namespace okuread::prototype::gpu {
namespace {
using namespace pyramid;

// The size of every level and the blocks of one launch over them.
struct Grid { int height[levels],width[levels],columns[levels],first[levels+1]; };
// Channels last, or strips (pyramid_head.hpp).
struct Maps { __half* data[levels]; };
struct Tile { int level,x,y,height,width; };

#if __CUDA_ARCH__ >= 800 || !defined(__CUDA_ARCH__)
template<class T> __device__ __forceinline__ T pick(const T (&values)[levels],int level) {
    return level==0?values[0]:level==1?values[1]:level==2?values[2]:values[3];
}
template<int rows,int columns> __device__ __forceinline__ Tile tile_of(const Grid& grid,int block) {
    const int level=(block>=grid.first[1])+(block>=grid.first[2])+(block>=grid.first[3]);
    block-=level==0?0:level==1?grid.first[1]:level==2?grid.first[2]:grid.first[3];
    const int across=pick(grid.columns,level);
    return {level,block%across*columns,block/across*rows,pick(grid.height,level),pick(grid.width,level)};
}
__device__ __forceinline__ int strip_count(int width) { return (width+lead+strip-1)/strip; }
__device__ __forceinline__ std::size_t strip_at(int count,int y,int x,int channels,int channel) {
    return ((static_cast<std::size_t>(y)*count+(x+lead)/strip)*channels+channel)*strip+(x+lead)%strip;
}
#endif

// The 1x1 layer between the backbone and a level, plus the sum of the next
// smaller level, enlarged. Writes strips. A warp owns `rows` rows of eight
// pixels and `tiles`*16 of the 256 channels. Here the weights are the left
// operand, because its rows become neighbouring channels.
template<int rows,int tiles>
__global__ void sumLevel(const __half* __restrict__ in,int inputs,const uint4* __restrict__ weights,const __half* __restrict__ smaller,__half* __restrict__ out,int height,int width) {
#if __CUDA_ARCH__ >= 800
    constexpr int all=wide/16,ahead=4;
    const int lane=threadIdx.x&31,part=threadIdx.x>>5,g=lane>>2,t=lane&3,x0=blockIdx.x*8,y0=blockIdx.y*rows,pairs=inputs/32;
    const auto* w=weights+part*tiles*32+lane;
    const uint4* pixel[rows];uint4 next[rows];
#pragma unroll
    for(int r=0;r<rows;++r) {
        pixel[r]=reinterpret_cast<const uint4*>(in+(static_cast<std::size_t>(min(y0+r,height-1))*width+min(x0+g,width-1))*inputs+t*8);
        next[r]=pixel[r][0];
    }
    const auto place=[](int use) { return (use/tiles*all+use%tiles)*32; };
    uint4 ring[ahead];
#pragma unroll
    for(int d=0;d<ahead;++d)ring[d]=w[place(d)];
    unsigned sums[rows][tiles][2];clear(sums);
#pragma unroll 1
    for(int pair=0;pair<pairs;++pair) {
        uint4 now[rows];
#pragma unroll
        for(int r=0;r<rows;++r) { now[r]=next[r];next[r]=pixel[r][min(pair+1,pairs-1)*4]; }
#pragma unroll
        for(int use=0;use<2*tiles;++use) {
            const auto four=ring[use%ahead];const unsigned a[4]{four.x,four.y,four.z,four.w};
#pragma unroll
            for(int r=0;r<rows;++r)multiply(sums[r][use%tiles],a,use<tiles?now[r].x:now[r].z,use<tiles?now[r].y:now[r].w);
            ring[use%ahead]=w[place(use+ahead)];
        }
        w+=2*all*32;
    }
    const int x=x0+2*t;
    if(x>=width)return;
#pragma unroll
    for(int r=0;r<rows;++r) {
        const int y=y0+r;
        if(y>=height)return;
#pragma unroll
        for(int m=0;m<tiles;++m)
#pragma unroll
            for(int h=0;h<2;++h) {
                const int channel=(part*tiles+m)*16+g+8*h;auto value=pair_of(sums[r][m][h]);
                if(smaller)value=__hadd2(value,__half2half2(smaller[strip_at(strip_count(width/2),y/2,x/2,wide,channel)]));
                *reinterpret_cast<__half2*>(out+strip_at(strip_count(width),y,x,wide,channel))=value;
            }
    }
#endif
}

// A depthwise 9x9 layer and the 1x1 layer behind it. The pixels of 16 channels
// at a time go to shared memory. One channel of 16 rows is an operand with
// eight outputs: the weights form a band, output n uses inputs n to n+8.
// `split` stores channels last: 64 kept channels and 32 slim ones.
template<int channels,int outputs,bool split>
__global__ void mixLevels(const Grid grid,const Maps in,const uint4* __restrict__ depthwise,const uint4* __restrict__ pointwise,const uint4* __restrict__ bias,const Maps out,const Maps second) {
#if __CUDA_ARCH__ >= 800
    constexpr int tile=16,input_rows=tile+8,input_strips=tile/strip+1,channel_step=input_strips*input_rows+1,groups=channels/16,tiles=outputs/8,loads=tiles/2;
    // The odd steps spread the rows of an operand over the memory banks.
    __shared__ uint4 pixels[16*channel_step],mixed[2*tile*17];
    const auto at=tile_of<tile,tile>(grid,blockIdx.x);const int count=strip_count(at.width);
    const auto* source=reinterpret_cast<const uint4*>(pick(in.data,at.level));
    const int lane=threadIdx.x&31,warp=threadIdx.x>>5,g=lane>>2,t=lane&3;
    const auto* taps=depthwise+static_cast<std::size_t>(at.level)*channels*row_pairs*distances+(2*t-g+distances/2);
    const unsigned pixel_rows=shared_address(pixels)+(lane&15)*16;
    // A warp makes four rows of eight pixels, two rows per operand.
    const unsigned mixed_rows=shared_address(mixed)+(((warp&1)*tile+(warp>>1)*4+(lane>>3&1))*17+(lane&7)+(lane>>4)*8)*16;
    Stream<loads,1> weights;weights.start(pointwise+static_cast<std::size_t>(at.level)*groups*loads*32+lane);
    unsigned sums[2][tiles][2];
    if constexpr(split) {
        const auto* own=bias+at.level*(outputs/8);unsigned kept[2][narrow/8][2],thin[2][slim/8][2];
        begin(kept,own,t);begin(thin,own+narrow/8,t);
#pragma unroll
        for(int q=0;q<2;++q)
#pragma unroll
            for(int n=0;n<tiles;++n)
#pragma unroll
                for(int h=0;h<2;++h)sums[q][n][h]=n<narrow/8?kept[q][n%(narrow/8)][h]:thin[q][n%(slim/8)][h];
    } else {
#pragma unroll
        for(int n=0;n<tiles;++n) {
            const unsigned value=reinterpret_cast<const unsigned*>(bias+at.level*(outputs/8))[n*4+t];
#pragma unroll
            for(int q=0;q<2;++q)sums[q][n][0]=sums[q][n][1]=value;
        }
    }
#pragma unroll 1
    for(int group=0;group<groups;++group) {
        for(int i=threadIdx.x;i<16*input_strips*input_rows;i+=blockDim.x) {
            const int c=i%16,s=i/16%input_strips,r=i/(16*input_strips),y=at.y+r-4,piece=at.x/strip+s,x=piece*strip-lead;
            auto value=none();
            if(y>=0 && y<at.height && piece<count) {
                value=source[(static_cast<std::size_t>(y)*count+piece)*channels+group*16+c];
                // Pixels beside the map count as zero.
                if(x<0)value.x=value.y=0;
                if(x+strip>at.width) {
                    auto* word=&value.x;
#pragma unroll
                    for(int j=0;j<4;++j)word[j]&=x+2*j>=at.width?0U:x+2*j+1>=at.width?0xffffU:~0U;
                }
            }
            pixels[c*channel_step+s*input_rows+r]=value;
        }
        __syncthreads();
#pragma unroll
        for(int own=0;own<2;++own) {
            const int c=warp*2+own;const unsigned first=pixel_rows+c*(channel_step*16);
            uint4 b[row_pairs];
#pragma unroll
            for(int p=0;p<row_pairs;++p)b[p]=taps[((group*16+c)*row_pairs+p)*distances];
            unsigned result[2][2]{};
#pragma unroll
            for(int v=0;v<9;++v) {
                unsigned a[input_strips][2];
#pragma unroll
                for(int s=0;s<input_strips;++s)load_half(a[s],first+(s*input_rows+v)*16);
#pragma unroll
                for(int h=0;h<2;++h) {
                    const unsigned operand[4]{a[h][0],a[h][1],a[h+1][0],a[h+1][1]};
                    multiply(result[h],operand,v&1?b[v/2].z:b[v/2].x,v&1?b[v/2].w:b[v/2].y);
                }
            }
#pragma unroll
            for(int h=0;h<2;++h)
#pragma unroll
                for(int j=0;j<2;++j)reinterpret_cast<unsigned*>(&mixed[(h*tile+g+8*j)*17+c])[t]=result[h][j];
        }
        __syncthreads();
#pragma unroll
        for(int q=0;q<2;++q) { unsigned a[4];load_turned(a,mixed_rows+q*2*17*16);weights.use(0,a,sums[q]); }
        weights.refill(0);weights.turn(1);
    }
#pragma unroll
    for(int q=0;q<2;++q)
#pragma unroll
        for(int h=0;h<2;++h) {
            const int x=at.x+(warp&1)*8+g,y=at.y+(warp>>1)*4+2*q+h;
            if(x>=at.width || y>=at.height)continue;
            if constexpr(split) {
                const auto pixel=static_cast<std::size_t>(y)*at.width+x;
#pragma unroll
                for(int m=0;m<tiles/4;++m) {
                    const auto value=make_uint4(sums[q][m*4][h],sums[q][m*4+1][h],sums[q][m*4+2][h],sums[q][m*4+3][h]);
                    if(m<narrow/32)*reinterpret_cast<uint4*>(pick(out.data,at.level)+pixel*narrow+t*(narrow/4)+m*8)=value;
                    else *reinterpret_cast<uint4*>(pick(second.data,at.level)+pixel*slim+t*(slim/4)+(m-narrow/32)*8)=value;
                }
            } else {
                auto* target=pick(out.data,at.level)+strip_at(count,y,x,outputs,2*t);
#pragma unroll
                for(int n=0;n<tiles;++n) { const auto value=pair_of(sums[q][n][h]);target[n*8*strip]=__low2half(value);target[(n*8+1)*strip]=__high2half(value); }
            }
        }
#endif
}

// The 3x3 layer with stride 2 that adds a level to the next smaller one. Both
// are strips. A warp makes two rows of eight pixels.
__global__ void downLevel(const __half* __restrict__ in,int input_height,int input_width,const uint4* __restrict__ weights,__half* __restrict__ out,int height,int width) {
#if __CUDA_ARCH__ >= 800
    constexpr int rows=4,input_rows=2*rows+1,input_strips=3,slices=narrow/8,side=input_strips*strip/2,pitch=slices*2*side,steps=3*(narrow/16),tiles=narrow/8;
    // Even and odd pixels apart: an operand takes every other one.
    __shared__ uint4 pixels[input_rows*pitch];
    const int x0=blockIdx.x*8,y0=blockIdx.y*rows,count=strip_count(input_width);
    for(int i=threadIdx.x;i<input_rows*input_strips*slices;i+=blockDim.x) {
        const int slice=i%slices,s=i/slices%input_strips,r=i/(slices*input_strips),y=2*y0-1+r,piece=2*x0/strip+s,first=piece*strip-lead;
        unsigned lines[8][4]{};
        if(y>=0 && y<input_height && piece<count) {
            const auto* source=reinterpret_cast<const uint4*>(in)+(static_cast<std::size_t>(y)*count+piece)*narrow+slice*8;
#pragma unroll
            for(int c=0;c<8;++c) { const auto value=source[c];lines[c][0]=value.x;lines[c][1]=value.y;lines[c][2]=value.z;lines[c][3]=value.w; }
        }
#pragma unroll
        for(int p=0;p<8;++p) {
            unsigned word[4];const bool inside=first+p>=0 && first+p<input_width;
#pragma unroll
            for(int j=0;j<4;++j) {
                const unsigned a=lines[2*j][p/2],b=lines[2*j+1][p/2];
                word[j]=!inside?0U:p&1?(a>>16)|(b&0xffff0000U):(a&0xffffU)|(b<<16);
            }
            pixels[r*pitch+(slice*2+(p&1))*side+s*(strip/2)+p/2]=make_uint4(word[0],word[1],word[2],word[3]);
        }
    }
    __syncthreads();
    const int lane=threadIdx.x&31,warp=threadIdx.x>>5,g=lane>>2,t=lane&3;
    unsigned at=shared_address(pixels)+(2*(2*warp+(lane>>3&1))*pitch+(lane>>4)*2*side+(lane&7))*16;
    Stream<tiles/2,3> stream;stream.start(weights+lane);
    unsigned sums[1][tiles][2];clear(sums);
#pragma unroll 1
    for(int v=0;v<3;++v) {
#pragma unroll
        for(int step=0;step<steps;++step) {
            // Pixel 2x+u-1 of the input is pixel 2x+u+3 of the three strips.
            const int u=step/(narrow/16),k=step%(narrow/16);unsigned a[4];
            load_operand(a,at+((2*k*2+((u+3)&1))*side+(u+3)/2)*16);
            stream.use(step,a,sums[0]);stream.refill(step);
        }
        stream.turn(steps);at+=pitch*16;
    }
#pragma unroll
    for(int h=0;h<2;++h) {
        const int x=x0+g,y=y0+2*warp+h;
        if(x>=width || y>=height)continue;
        auto* target=out+strip_at(strip_count(width),y,x,narrow,2*t);
#pragma unroll
        for(int n=0;n<tiles;++n) {
            const auto value=__hadd2(__halves2half2(target[n*8*strip],target[(n*8+1)*strip]),pair_of(sums[0][n][h]));
            target[n*8*strip]=__low2half(value);target[(n*8+1)*strip]=__high2half(value);
        }
    }
#endif
}

// A convolution with channels last. A warp makes two rows of 16 pixels.
template<int inputs_,int outputs_,int side_> struct Shape {
    static constexpr int inputs=inputs_,outputs=outputs_,side=side_,rows=8,threads=rows*16;
    static constexpr int staged_width=16+side-1,staged_height=rows+side-1,steps=side*(inputs/16);
};
// `residual`: out += max(result, 0).
template<class S,int ahead,bool residual>
__global__ void convolveLevels(const Grid grid,const Maps in,const uint4* __restrict__ weights,const uint4* __restrict__ bias,const Maps out) {
#if __CUDA_ARCH__ >= 800
    constexpr int slices=S::inputs/8,tiles=S::outputs/8,loads=tiles/2,pitch=slices*S::staged_width;
    // Eight channels of neighbouring pixels lie side by side.
    __shared__ uint4 pixels[S::staged_height*pitch];
    const auto tile=tile_of<S::rows,16>(grid,blockIdx.x);const auto* source=pick(in.data,tile.level);
    const int lane=threadIdx.x&31,first=(threadIdx.x>>5)*2,g=lane>>2,t=lane&3;
    Stream<loads,ahead> stream;stream.start(weights+static_cast<std::size_t>(tile.level)*S::side*S::steps*loads*32+lane);
    for(int i=threadIdx.x;i<S::staged_height*pitch;i+=blockDim.x) {
        const int slice=i%slices,r=i/pitch,column=i/slices%S::staged_width,x=tile.x+column-S::side/2,y=tile.y+r-S::side/2;
        auto value=none();
        if(x>=0 && y>=0 && x<tile.width && y<tile.height)value=*reinterpret_cast<const uint4*>(source+(static_cast<std::size_t>(y)*tile.width+x)*S::inputs+slice*8);
        pixels[r*pitch+slice*S::staged_width+column]=value;
    }
    __syncthreads();
    unsigned sums[2][tiles][2];begin(sums,bias+tile.level*(S::outputs/8),t);
    unsigned at=shared_address(pixels)+(first*pitch+(lane>>4)*S::staged_width+(lane&15))*16;
#pragma unroll 1
    for(int v=0;v<S::side;++v) {
#pragma unroll
        for(int step=0;step<S::steps;++step) {
#pragma unroll
            for(int r=0;r<2;++r) {
                unsigned a[4];load_operand(a,at+(r*pitch+step%(S::inputs/16)*2*S::staged_width+step/(S::inputs/16))*16);
                stream.use(step,a,sums[r]);
            }
            stream.refill(step);
        }
        stream.turn(S::steps);at+=pitch*16;
    }
#pragma unroll
    for(int r=0;r<2;++r)
#pragma unroll
        for(int h=0;h<2;++h) {
            const int x=tile.x+g+8*h,y=tile.y+first+r;
            if(x>=tile.width || y>=tile.height)continue;
            auto* target=reinterpret_cast<uint4*>(pick(out.data,tile.level)+(static_cast<std::size_t>(y)*tile.width+x)*S::outputs+t*(S::outputs/4));
#pragma unroll
            for(int m=0;m<tiles/4;++m) {
                unsigned value[4];
#pragma unroll
                for(int j=0;j<4;++j)value[j]=sums[r][m*4+j][h];
                if constexpr(residual) {
                    const auto old=target[m];const unsigned before[4]{old.x,old.y,old.z,old.w};
#pragma unroll
                    for(int j=0;j<4;++j)value[j]=bits_of(__hadd2(pair_of(before[j]),__hmax2(pair_of(value[j]),__float2half2_rn(0.F))));
                }
                target[m]=make_uint4(value[0],value[1],value[2],value[3]);
            }
        }
#endif
}

// What an enlarged map adds to the last convolution depends only on the cell
// and on the place inside it. One entry per cell and place, for the maps that
// are enlarged 4 and 8 times. blockIdx.y is the place.
template<int rows>
__global__ void tabulatePlaces(const Grid grid,const Maps in,const uint4* __restrict__ weights,const Maps out) {
#if __CUDA_ARCH__ >= 800
    constexpr int slices=narrow/8,blocks=narrow/16,tiles=narrow/8,side=18,pitch=slices*side;
    __shared__ uint4 pixels[(rows+2)*pitch];
    const auto tile=tile_of<rows,16>(grid,blockIdx.x);const auto* source=pick(in.data,tile.level);
    const int lane=threadIdx.x&31,first=(threadIdx.x>>5)*2,g=lane>>2,t=lane&3,vertical=blockIdx.y/3,horizontal=blockIdx.y%3;
    Stream<tiles/2,2> stream;stream.start(weights+(static_cast<std::size_t>(tile.level-(levels-table_levels))*places+blockIdx.y)*place_taps*blocks*(tiles/2)*32+lane);
    for(int i=threadIdx.x;i<(rows+2)*pitch;i+=blockDim.x) {
        const int slice=i%slices,r=i/pitch,column=i/slices%side,x=tile.x+column-1,y=tile.y+r-1;
        auto value=none();
        if(x>=0 && y>=0 && x<tile.width && y<tile.height)value=*reinterpret_cast<const uint4*>(source+(static_cast<std::size_t>(y)*tile.width+x)*narrow+slice*8);
        pixels[r*pitch+slice*side+column]=value;
    }
    __syncthreads();
    unsigned sums[2][tiles][2];clear(sums);
    // At the start of a cell the first tap falls into the cell before it, at
    // the end the last tap into the next one.
    const unsigned at=shared_address(pixels)+((first+(vertical!=0))*pitch+(lane>>4)*side+(lane&15)+(horizontal!=0))*16;
#pragma unroll 1
    for(int v=0;v<(vertical==1?1:2);++v) {
#pragma unroll
        for(int step=0;step<2*blocks;++step) {
#pragma unroll
            for(int r=0;r<2;++r) {
                unsigned a[4];load_operand(a,at+((r+v)*pitch+step%blocks*2*side+step/blocks)*16);
                stream.use(step,a,sums[r]);
            }
            stream.refill(step);
        }
        stream.turn(2*blocks);
    }
#pragma unroll
    for(int r=0;r<2;++r)
#pragma unroll
        for(int h=0;h<2;++h) {
            const int x=tile.x+g+8*h,y=tile.y+first+r;
            if(x>=tile.width || y>=tile.height)continue;
            auto* target=reinterpret_cast<uint4*>(pick(out.data,tile.level)+((static_cast<std::size_t>(y)*tile.width+x)*places+blockIdx.y)*narrow+t*(narrow/4));
#pragma unroll
            for(int m=0;m<tiles/4;++m)target[m]=make_uint4(sums[r][m*4][h],sums[r][m*4+1][h],sums[r][m*4+2][h],sums[r][m*4+3][h]);
        }
#endif
}

// The last convolution, both enlarging layers and the sigmoid. A warp owns the
// 32 pixels of a tile that lie at the same place in their cells of level 1, so
// they share the weights for that level.
__global__ void finishPixels(const Grid grid,const Maps in,const Maps tables,const __half* __restrict__ weights,float* __restrict__ out) {
#if __CUDA_ARCH__ >= 800
    constexpr int slices=narrow/8,blocks=narrow/16,tiles=narrow/8,rows=8,columns=16;
    constexpr int fine_side=(columns+2)/2,fine_pitch=slices*2*fine_side,half_side=columns/2+2,half_pitch=slices*half_side;
    __shared__ union Staged {
        // Even and odd pixels of level 0 apart, because an operand takes every other one.
        struct { uint4 fine[(rows+2)*fine_pitch],half[(rows/2+2)*half_pitch]; } maps;
        uint4 joined[4][2][slices*16];
    } staged;
    const int column=blockIdx.x*columns,row=blockIdx.y*rows,width=grid.width[0],height=grid.height[0];
    const int lane=threadIdx.x&31,warp=threadIdx.x>>5,g=lane>>2,t=lane&3,oy=warp>>1,ox=warp&1;
    const auto* packed_weights=reinterpret_cast<const uint4*>(weights);
    Stream<tiles/2,2> stream;stream.start(packed_weights+Layout::fine/8+lane);
    const auto load=[&](int level,int x,int y,int slice) {
        if(x<0 || y<0 || x>=grid.width[level] || y>=grid.height[level])return none();
        return *reinterpret_cast<const uint4*>(in.data[level]+(static_cast<std::size_t>(y)*grid.width[level]+x)*narrow+slice*8);
    };
    for(int i=threadIdx.x;i<(rows+2)*(columns+2)*slices;i+=blockDim.x) {
        const int slice=i%slices,pixel=i/slices,x=pixel%(columns+2),y=pixel/(columns+2);
        staged.maps.fine[y*fine_pitch+(slice*2+(x&1))*fine_side+x/2]=load(0,column+x-1,row+y-1,slice);
    }
    for(int i=threadIdx.x;i<(rows/2+2)*half_side*slices;i+=blockDim.x) {
        const int slice=i%slices,pixel=i/slices,x=pixel%half_side,y=pixel/half_side;
        staged.maps.half[y*half_pitch+slice*half_side+x]=load(1,column/2+x-1,row/2+y-1,slice);
    }
    __syncthreads();
    unsigned sums[2][tiles][2];begin(sums,packed_weights+Layout::join_bias/8,t);
    // Rows g and g+8 of an operand are the pixels 2g+ox of two rows of cells.
    unsigned at=shared_address(staged.maps.fine)+((oy+2*(lane>>3&1))*fine_pitch+(lane>>4)*2*fine_side+(lane&7))*16;
#pragma unroll 1
    for(int v=0;v<3;++v) {
#pragma unroll
        for(int step=0;step<3*blocks;++step) {
            const int u=ox+step/blocks;
#pragma unroll
            for(int r=0;r<2;++r) {
                unsigned a[4];load_operand(a,at+(4*r*fine_pitch+(step%blocks*4+(u&1))*fine_side+u/2)*16);
                stream.use(step,a,sums[r]);
            }
            stream.refill(step);
        }
        stream.turn(3*blocks);at+=fine_pitch*16;
    }
    stream.start(packed_weights+Layout::half/8+warp*(Layout::place_size/8)+lane);
    at=shared_address(staged.maps.half)+((oy+(lane>>3&1))*half_pitch+(lane>>4)*half_side+(lane&7)+ox)*16;
#pragma unroll 1
    for(int v=0;v<2;++v) {
#pragma unroll
        for(int step=0;step<2*blocks;++step) {
#pragma unroll
            for(int r=0;r<2;++r) {
                unsigned a[4];load_operand(a,at+(2*r*half_pitch+step%blocks*2*half_side+step/blocks)*16);
                stream.use(step,a,sums[r]);
            }
            stream.refill(step);
        }
        stream.turn(2*blocks);at+=half_pitch*16;
    }
    const auto place=[](int offset,int last) { return offset==0?0:offset==last?2:1; };
#pragma unroll
    for(int r=0;r<2;++r)
#pragma unroll
        for(int h=0;h<2;++h) {
            const int y=row+2*(2*r+h)+oy,x=column+2*g+ox;
#pragma unroll
            for(int level=levels-table_levels;level<levels;++level) {
                const int last=(1<<level)-1,cx=min(x>>level,grid.width[level]-1),cy=min(y>>level,grid.height[level]-1);
                const auto* entry=reinterpret_cast<const uint4*>(tables.data[level]+((static_cast<std::size_t>(cy)*grid.width[level]+cx)*places+place(y&last,last)*3+place(x&last,last))*narrow+t*(narrow/4));
#pragma unroll
                for(int m=0;m<tiles/4;++m) {
                    const auto four=entry[m];const unsigned value[4]{four.x,four.y,four.z,four.w};
#pragma unroll
                    for(int j=0;j<4;++j)sums[r][m*4+j][h]=bits_of(__hadd2(pair_of(sums[r][m*4+j][h]),pair_of(value[j])));
                }
            }
        }
    __syncthreads();
#pragma unroll
    for(int r=0;r<2;++r)
#pragma unroll
        for(int h=0;h<2;++h)
#pragma unroll
            for(int m=0;m<tiles/4;++m) {
                unsigned value[4];
#pragma unroll
                for(int j=0;j<4;++j)value[j]=bits_of(__hmax2(pair_of(sums[r][m*4+j][h]),__float2half2_rn(0.F)));
                staged.joined[warp][r][(2*t+m)*16+g+8*h]=make_uint4(value[0],value[1],value[2],value[3]);
            }
    __syncthreads();
    stream.start(packed_weights+Layout::enlarge/8+lane);
    at=shared_address(&staged.joined[warp][0][0])+((lane>>4)*16+(lane&15))*16;
    const auto* pairs=reinterpret_cast<const __half2*>(weights);
    const float last_bias=__half2float(weights[Layout::last_bias]);
#pragma unroll 1
    for(int part=0;part<4;++part) {
#pragma unroll
        for(int n=0;n<tiles;++n) { const unsigned value=bits_of(pairs[Layout::enlarge_bias/2+n*4+t]);sums[0][n][0]=sums[0][n][1]=sums[1][n][0]=sums[1][n][1]=value; }
#pragma unroll
        for(int step=0;step<blocks;++step) {
#pragma unroll
            for(int r=0;r<2;++r) {
                unsigned a[4];load_operand(a,at+(r*slices*16+step*2*16)*16);
                stream.use(step,a,sums[r]);
            }
            stream.refill(step);
        }
        stream.turn(blocks);
        float total[2][2][4]{};
#pragma unroll
        for(int n=0;n<tiles;++n) {
            // Four outputs for each of this lane's two channels.
            const auto four=packed_weights[Layout::last/8+n*4+t];const auto* w=reinterpret_cast<const __half2*>(&four);
#pragma unroll
            for(int r=0;r<2;++r)
#pragma unroll
                for(int h=0;h<2;++h) {
                    const auto value=pair_of(sums[r][n][h]);const float low=fmaxf(__low2float(value),0.F),high=fmaxf(__high2float(value),0.F);
#pragma unroll
                    for(int o=0;o<4;++o)total[r][h][o]+=low*__low2float(w[o])+high*__high2float(w[o]);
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
                const float result=(t&1?odd:even)+__shfl_xor_sync(~0U,t&1?even:odd,1)+last_bias;
                const int y=row+2*(2*r+h)+oy,x=column+2*g+ox;
                if(x>=width || y>=height)continue;
                const int py=4*y+2*(part>>1)+(t>>1),px=4*x+2*(part&1)+(t&1);
                out[static_cast<std::size_t>(py)*(4*width)+px]=1.F/(1.F+__expf(-result));
            }
    }
#endif
}

Grid grid_of(int height,int width,int rows,int columns,int begin=0) {
    Grid grid{};
    for(int level=0;level<levels;++level) {
        grid.height[level]=height>>level;grid.width[level]=width>>level;
        grid.columns[level]=(grid.width[level]+columns-1)/columns;
        grid.first[level+1]=grid.first[level]+(level<begin?0:grid.columns[level]*((grid.height[level]+rows-1)/rows));
    }
    return grid;
}
template<int rows,int tiles>
void launch_sum(const void* in,int level,const uint4* weights,const __half* smaller,__half* out,int height,int width,cudaStream_t stream) {
    sumLevel<rows,tiles><<<dim3((width+7)/8,(height+rows-1)/rows),32*(wide/16/tiles),0,stream>>>(static_cast<const __half*>(in),features[level],weights,smaller,out,height,width);
}
} // namespace

int PyramidHead(const void* const* maps,const void* weights,void* workspace,float* out,int height,int width,cudaStream_t stream) noexcept {
    if(!maps || !weights || !workspace || !out || height<8 || width<8 || height%8 || width%8 ||
       reinterpret_cast<std::uintptr_t>(weights)%16 || reinterpret_cast<std::uintptr_t>(workspace)%16)return cudaErrorInvalidValue;
    for(int level=0;level<levels;++level)if(!maps[level] || reinterpret_cast<std::uintptr_t>(maps[level])%16)return cudaErrorInvalidValue;
    const auto* w=static_cast<const __half*>(weights);
    const auto operands=[&](std::size_t offset) { return reinterpret_cast<const uint4*>(w+offset); };
    // Packed maps, one level after the other.
    const auto place=[&](__half*& cursor,auto values) {
        Maps result{};
        for(int level=0;level<levels;++level) { result.data[level]=cursor;cursor+=static_cast<std::size_t>(height>>level)*values(level); }
        return result;
    };
    const auto channels_last=[&](int channels) { return [=](int level) { return static_cast<std::size_t>(width>>level)*channels; }; };
    const auto in_strips=[&](int channels) { return [=](int level) { return static_cast<std::size_t>(strips(width>>level))*strip*channels; }; };
    auto* cursor=static_cast<__half*>(workspace);
    const auto sums=place(cursor,in_strips(wide)),reduced=place(cursor,in_strips(narrow));
    // These are written after the sums were read for the last time.
    cursor=static_cast<__half*>(workspace);
    const auto kept=place(cursor,channels_last(narrow)),slim_a=place(cursor,channels_last(slim)),slim_b=place(cursor,channels_last(slim));
    Maps tables{};
    for(int level=levels-table_levels;level<levels;++level) { tables.data[level]=cursor;cursor+=static_cast<std::size_t>(height>>level)*(width>>level)*places*narrow; }

    std::size_t offset=Layout::lateral+packed(1,features[0]+features[1]+features[2]+features[3],wide);
    for(int level=levels-1;level>=0;--level) {
        offset-=packed(1,features[level],wide);
        const auto launch=level==levels-1?launch_sum<1,4>:level==levels-2?launch_sum<2,4>:launch_sum<4,8>;
        launch(maps[level],level,operands(offset),level+1<levels?sums.data[level+1]:nullptr,sums.data[level],height>>level,width>>level,stream);
    }
    {
        const auto grid=grid_of(height,width,16,16);
        mixLevels<wide,narrow,false><<<grid.first[levels],256,0,stream>>>(grid,sums,operands(Layout::reduce9),operands(Layout::reduce),operands(Layout::reduce_bias),reduced,Maps{});
    }
    for(int level=1;level<levels;++level) {
        const int h=height>>level,v=width>>level;
        downLevel<<<dim3((v+7)/8,(h+3)/4),64,0,stream>>>(reduced.data[level-1],height>>(level-1),width>>(level-1),
            operands(Layout::down+static_cast<std::size_t>(level-1)*packed(9,narrow,narrow)),reduced.data[level],h,v);
    }
    {
        const auto grid=grid_of(height,width,16,16);
        mixLevels<narrow,narrow+slim,true><<<grid.first[levels],256,0,stream>>>(grid,reduced,operands(Layout::refine9),operands(Layout::split),operands(Layout::split_bias),kept,slim_a);
    }
    {
        const auto grid=grid_of(height,width,8,16);
        convolveLevels<Shape<slim,slim,7>,7,false><<<grid.first[levels],128,0,stream>>>(grid,slim_a,operands(Layout::seven),operands(Layout::seven_bias),slim_b);
        convolveLevels<Shape<slim,slim,5>,5,false><<<grid.first[levels],128,0,stream>>>(grid,slim_b,operands(Layout::five),operands(Layout::five_bias),slim_a);
        convolveLevels<Shape<slim,narrow,3>,3,true><<<grid.first[levels],128,0,stream>>>(grid,slim_a,operands(Layout::three),operands(Layout::three_bias),kept);
    }
    {
        constexpr int rows=4;const auto grid=grid_of(height,width,rows,16,levels-table_levels);
        tabulatePlaces<rows><<<dim3(grid.first[levels],places),rows*16,0,stream>>>(grid,kept,operands(Layout::table),tables);
    }
    {
        const auto grid=grid_of(height,width,8,16);
        finishPixels<<<dim3((width+15)/16,(height+7)/8),128,0,stream>>>(grid,kept,tables,w,out);
    }
    return cudaPeekAtLastError();
}
} // namespace okuread::prototype::gpu
