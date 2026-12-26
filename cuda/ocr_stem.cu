// The first layers of the OCR models (stem.hpp).
//
// Between these layers lie maps of half the image size. TensorRT writes and
// reads them in GPU memory, many times the bytes of the image and the result.
// Here a block makes one tile of the result and keeps everything that the tile
// depends on in shared memory. Neighbouring blocks repeat the borders.
#include "ocr_tensor_core.cuh"
#include <okuread/prototype/stem.hpp>
#include <algorithm>

namespace okuread::prototype::gpu {
namespace {
using namespace stem;

constexpr int threads=warps*32,shared_limit=99*1024;
// Elements of the 2x2 maximum that a thread makes at most.
constexpr int most_maxima=10;
// The image, and the tile of the result that a block makes.
struct Field { int images,height,width,rows,columns; };
// The numbers of a Split as constants for its kernel.
template<int width> struct Fixed {
    static constexpr Split s{width};
    static constexpr int full=s.full(),half=s.half(),joined_parts=s.joined_parts(),joined_tiles=s.joined_tiles(),last_parts=s.last_parts(),last_tiles=s.last_tiles(),teams=s.teams(),
        first_inputs=s.first_inputs(),narrow_inputs=s.narrow_inputs(),wide_inputs=s.wide_inputs(),joined_inputs=s.joined_inputs(),last_inputs=s.last_inputs(),
        narrow_at=s.narrow_at(),wide_at=s.wide_at(),joined_at=s.joined_at(),last_at=s.last_at(),end=s.end(),joined_steps=s.joined_steps(),last_steps=s.last_steps(),
        maxima=most_maxima;
};

#if __CUDA_ARCH__ >= 800 || !defined(__CUDA_ARCH__)
extern __shared__ uint4 shared_memory[];

// n / d for small n, with the inverse of d > 1 in units of 2^-32.
__device__ __forceinline__ unsigned inverse(int d) { return 0xffffffffU/static_cast<unsigned>(d)+1; }
__device__ __forceinline__ int ratio(int n,unsigned inverse) { return static_cast<int>(__umulhi(static_cast<unsigned>(n),inverse)); }
// The part of a tile's map that lies in the image.
struct Window {
    int row,column,columns,count;unsigned scale;
    __device__ __forceinline__ Window(int rows,int all,int top,int left,int height,int width):row(top<0?1:0),column(left<0?1:0) {
        columns=min(all,width-left)-column;count=(min(rows,height-top)-row)*columns;scale=inverse(columns);
    }
};
struct Place { int row,column;bool used; };
__device__ __forceinline__ Place place_of(const Window& w,int n) {
    const bool used=n<w.count;n=used?n:0;const int line=ratio(n,w.scale);return {w.row+line,w.column+n-line*w.columns,used};
}

// The weights of a warp in the order of their use, requested `ahead` steps early.
template<int width> struct Feed {
    using F=Fixed<width>;
    static constexpr int ahead=8;
    const uint4 *common,*joined,*last;uint4 ring[ahead];
    // The tap that `joined` starts with. One cache line cannot serve all SMs
    // at once, so that neighbouring blocks should not read the same weights.
    int phase;
    // Steps of a tap. The order of the taps is fixed if they share a step.
    static constexpr int each=F::joined_inputs*F::joined_tiles/9,tap_steps=each%2?0:each/2;
    __device__ __forceinline__ int tap_of_turn(int turn) const {
        if constexpr(tap_steps==0)return turn;
        else { const int tap=turn+phase;return tap<9?tap:tap-9; }
    }
    __device__ __forceinline__ uint4 load(int step) const {
        if(step<F::joined_at)return common[step*32];
        if(step>=F::last_at)return last[(step-F::last_at)*32];
        const int own=step-F::joined_at;
        if constexpr(tap_steps>0)if(own>0)return joined[(1+tap_of_turn((own-1)/tap_steps)*tap_steps+(own-1)%tap_steps)*32];
        return joined[own*32];
    }
    __device__ __forceinline__ void start() {
#pragma unroll
        for(int d=0;d<ahead;++d)ring[d]=load(d);
    }
    __device__ __forceinline__ void refill(int step) { if(step+ahead<F::end)ring[step%ahead]=load(step+ahead); }
    // The bias of a layer is the start of its sums.
    template<int step,int groups,int tiles> __device__ __forceinline__ void begin(unsigned (&sums)[groups][tiles][2]) {
#pragma unroll
        for(int n=0;n<tiles;++n) {
            const auto& four=ring[(step+n/4)%ahead];const unsigned value=n%4==0?four.x:n%4==1?four.y:n%4==2?four.z:four.w;
#pragma unroll
            for(int r=0;r<groups;++r)sums[r][n][0]=sums[r][n][1]=value;
        }
#pragma unroll
        for(int m=0;m<(tiles+3)/4;++m)refill(step+m);
    }
    // Adds the products of a layer. operand(a,r,k) loads inputs 16k to 16k+15
    // of pixel group r. between(k) runs while the tensor cores work.
    template<int step,int inputs,int groups,int tiles,class Operand,class Between> __device__ __forceinline__ void multiply_all(unsigned (&sums)[groups][tiles][2],const Operand& operand,const Between& between) {
        unsigned a[groups][4];
#pragma unroll
        for(int r=0;r<groups;++r)operand(a[r],r,0);
#pragma unroll
        for(int k=0;k<inputs;++k) {
#pragma unroll
            for(int r=0;r<groups;++r) {
#pragma unroll
                for(int n=0;n<tiles;++n) { const int f=k*tiles+n;const auto& b=ring[(step+f/2)%ahead];multiply(sums[r][n],a[r],f%2?b.z:b.x,f%2?b.w:b.y); }
                if(k+1<inputs)operand(a[r],r,k+1);
            }
            between(k);
#pragma unroll
            for(int n=0;n<tiles;++n) { const int f=k*tiles+n;if(f%2 || f+1==inputs*tiles)refill(step+f/2); }
        }
    }
    template<int step,int inputs,int groups,int tiles,class Operand,class Between> __device__ __forceinline__ void layer(unsigned (&sums)[groups][tiles][2],const Operand& operand,const Between& between) {
        begin<step>(sums);multiply_all<step+(tiles+3)/4,inputs>(sums,operand,between);
    }
    template<int step,int inputs,int groups,int tiles,class Operand> __device__ __forceinline__ void layer(unsigned (&sums)[groups][tiles][2],const Operand& operand) {
        layer<step,inputs>(sums,operand,[](int) {});
    }
};
// Stores the outputs of one pixel: eight channels in an element of `area`,
// neighbouring channel groups `stride` elements apart. Tiles as in output_at().
template<int tiles> __device__ __forceinline__ void store(uint4* area,int stride,int t,const unsigned (&sums)[tiles][2],int half) {
#pragma unroll
    for(int n=0;n<tiles;) {
        const int size=tiles-n>=4?4:tiles-n>=2?2:1;
        if(size==4)area[static_cast<std::size_t>(n+t)*stride]=larger(make_uint4(sums[n][half],sums[n+1][half],sums[n+2][half],sums[n+3][half]),none());
        else if(size==2)reinterpret_cast<uint2*>(area+static_cast<std::size_t>(n+t/2)*stride)[t%2]=make_uint2(larger(sums[n][half],0),larger(sums[n+1][half],0));
        else reinterpret_cast<unsigned*>(area+static_cast<std::size_t>(n)*stride)[t]=larger(sums[n][half],0);
        n+=size;
    }
}
#endif

// `groups`: groups of 16 pixels per warp up to `wide`; `finals`: those behind.
template<int width,int groups,int finals>
__global__ void tile(const float4* __restrict__ image,const uint4* __restrict__ weights,uint4* __restrict__ out,Field f) {
#if __CUDA_ARCH__ >= 800
    using F=Fixed<width>;
    constexpr int full=F::full,half=F::half,joints=F::last_inputs,all=F::teams*finals;
    const int thread=threadIdx.x,lane=thread&31,warp=thread>>5,g=lane>>2,t=lane&3;
    // Row and column 0 of every map in shared memory. Those of the result's
    // tile depend on one more row and column in front of them.
    const int height=f.height/2,wide=f.width/2,top=2*static_cast<int>(blockIdx.y)*f.rows-1,left=2*static_cast<int>(blockIdx.x)*f.columns-1;
    const int rows0=2*f.rows+3,columns0=2*f.columns+3,rows1=rows0-1,columns1=columns0-1,rows2=rows0-2,columns2=columns0-2;
    const int size0=rows0*columns0,size1=rows1*columns1,size2=rows2*columns2;
    // Holds `first`, then its maximum, then the sums of `joined`.
    uint4* const upper=shared_memory;
    // Holds the image, then `narrow`, then `wide`.
    uint4* const lower=upper+size0*full;
    const int side=warp&1,part=(warp>>1)%F::joined_parts,team=(warp>>1)/F::joined_parts,last_part=warp%F::last_parts,last_team=warp/F::last_parts;
    Feed<width> feed;
    feed.common=weights+lane;feed.joined=weights+(F::joined_at+(side*F::joined_parts+part)*F::joined_steps)*32+lane;
    feed.last=weights+(F::joined_at+2*F::joined_parts*F::joined_steps+last_part*F::last_steps)*32+lane;
    // Keep the tap order fixed when the same image moves to another batch slot.
    feed.phase=(blockIdx.x+blockIdx.y*gridDim.x)%9;feed.start();

    // The image, four neighbours of a line in an element.
    const int lines=2*rows0+1,quads=f.columns+2,pitch=quads*4;
    {
        const unsigned by_quads=inverse(quads),by_lines=inverse(lines);const int total=channels*lines*quads;
        const auto* const from=image+static_cast<std::size_t>(blockIdx.z)*channels*f.height*(f.width/4);
        for(int start=thread;start<total;start+=8*threads) {
            float4 values[8];
#pragma unroll
            for(int e=0;e<8;++e) {
                const int n=start+e*threads,line=ratio(n,by_quads),channel=ratio(line,by_lines),y=2*top-1+line-channel*lines,x=static_cast<int>(blockIdx.x)*f.columns-1+n-line*quads;
                values[e]=n<total && y>=0 && y<f.height && x>=0 && x<f.width/4?from[(static_cast<std::size_t>(channel)*f.height+y)*(f.width/4)+x]:make_float4(0,0,0,0);
            }
#pragma unroll
            for(int e=0;e<8;++e)
                if(start+e*threads<total)reinterpret_cast<uint2*>(lower)[start+e*threads]=make_uint2(bits_of(__floats2half2_rn(values[e].x,values[e].y)),bits_of(__floats2half2_rn(values[e].z,values[e].w)));
        }
    }
    // The 2x2 layers see zeros behind the image.
    const auto clear_end=[&](uint4* area,int rows,int columns,int slices) {
        const int row=height-top,column=wide-left;
        if(row<rows)for(int n=thread;n<slices*columns;n+=threads)area[(n/columns*rows+row)*columns+n%columns]=none();
        if(column<columns)for(int n=thread;n<slices*rows;n+=threads)area[n*columns+column]=none();
    };
    clear_end(upper,rows0,columns0,full);
    __syncthreads();
    {
        const Window window(rows0,columns0,top,left,height,wide);
        Place at[groups][2];const __half* corner[groups][2];
#pragma unroll
        for(int r=0;r<groups;++r)
#pragma unroll
            for(int h=0;h<2;++h) { at[r][h]=place_of(window,(r*warps+warp)*16+g+8*h);corner[r][h]=reinterpret_cast<const __half*>(lower)+2*(at[r][h].row*pitch+at[r][h].column); }
        // Pairs of inputs as in tap_of(); column 0 of a neighbourhood lies at an odd place.
        const auto line_at=[&](int row) { return (row/3*lines+row%3)*pitch; };
        int whole[2],split[2][2];
#pragma unroll
        for(int m=0;m<2;++m) {
            const int pair=4*m+t;whole[m]=line_at(pair)+2;
            split[m][0]=pair==0?line_at(8)+2:line_at(min(2*pair-2,8))+1;split[m][1]=pair==0?line_at(8)+3:line_at(min(2*pair-1,8))+1;
        }
        unsigned sums[groups][full][2];
        feed.template layer<0,F::first_inputs>(sums,[&](unsigned (&a)[4],int r,int k) {
#pragma unroll
            for(int m=0;m<2;++m)
#pragma unroll
                for(int h=0;h<2;++h) {
                    if(k==0)a[2*m+h]=*reinterpret_cast<const unsigned*>(corner[r][h]+whole[m]);
                    else { const auto* two=reinterpret_cast<const unsigned short*>(corner[r][h]);a[2*m+h]=two[split[m][0]]|static_cast<unsigned>(two[split[m][1]])<<16; }
                }
        });
#pragma unroll
        for(int r=0;r<groups;++r)
#pragma unroll
            for(int h=0;h<2;++h)if(at[r][h].used)store<full>(upper+at[r][h].row*columns0+at[r][h].column,size0,t,sums[r],h);
    }
    __syncthreads();
    // Lane l of an operand reads pixel l%16 of the group, and the second eight
    // channels if l>=16.
    const auto addresses=[&](unsigned (&place)[groups],const uint4* area,const Window& window,int columns) {
#pragma unroll
        for(int r=0;r<groups;++r) { const auto p=place_of(window,(r*warps+warp)*16+(lane&15));place[r]=shared_address(area+p.row*columns+p.column); }
    };
    // The even columns of the maximum lie together, and the odd ones, because
    // the next layer that reads them has stride 2.
    const auto sorted=[&](int row,int column) { return row*columns2+(column&1?f.columns+1:0)+(column>>1); };
    uint4 greatest[F::maxima];int target[F::maxima];
    {
        const Window window(rows1,columns1,top,left,height,wide);unsigned place[groups],sums[groups][half][2];
        addresses(place,upper,window,columns0);
        const auto offset=[&](int unit) { const int tap=unit/full;return static_cast<unsigned>((tap/2*columns0+tap%2+unit%full*size0)*16); };
        const unsigned by_size=inverse(size2),by_columns=inverse(columns2);
        const auto maximum=[&](int i) {
            const int n=i*threads+thread,slice=ratio(n,by_size),rest=n-slice*size2,row=ratio(rest,by_columns),column=rest-row*columns2;target[i]=-1;
            if(n>=size2*full)return;
            const auto* const from=upper+slice*size0+row*columns0+column;target[i]=slice*size2+sorted(row,column);
            greatest[i]=top+row<0 || left+column<0?none():larger(larger(from[0],from[1]),larger(from[columns0],from[columns0+1]));
        };
        constexpr int at_once=(F::maxima+F::narrow_inputs-1)/F::narrow_inputs;
        feed.template layer<F::narrow_at,F::narrow_inputs>(sums,[&](unsigned (&a)[4],int r,int k) { load_operand(a,place[r]+(lane<16?offset(2*k):offset(2*k+1))); },[&](int k) {
#pragma unroll
            for(int i=k*at_once;i<(k+1)*at_once && i<F::maxima;++i)maximum(i);
        });
#pragma unroll
        for(int r=0;r<groups;++r)
#pragma unroll
            for(int h=0;h<2;++h) { const auto p=place_of(window,(r*warps+warp)*16+g+8*h);if(p.used)store<half>(lower+p.row*columns1+p.column,size1,t,sums[r],h); }
        clear_end(lower,rows1,columns1,half);
    }
    __syncthreads();
#pragma unroll
    for(int i=0;i<F::maxima;++i)if(target[i]>=0)upper[target[i]]=greatest[i];
    {
        const Window window(rows2,columns2,top,left,height,wide);unsigned place[groups],sums[groups][full][2];
        addresses(place,lower,window,columns1);
        const auto offset=[&](int unit) { const int tap=unit/half;return static_cast<unsigned>((tap/2*columns1+tap%2+unit%half*size1)*16); };
        feed.template layer<F::wide_at,F::wide_inputs>(sums,[&](unsigned (&a)[4],int r,int k) { load_operand(a,place[r]+(lane<16?offset(2*k):offset(2*k+1))); });
        __syncthreads();
#pragma unroll
        for(int r=0;r<groups;++r)
#pragma unroll
            for(int h=0;h<2;++h) { const auto p=place_of(window,(r*warps+warp)*16+g+8*h);if(p.used)store<full>(lower+sorted(p.row,p.column),size2,t,sums[r],h); }
        if(top<0)for(int n=thread;n<full*columns2;n+=threads)lower[n/columns2*size2+n%columns2]=none();
        if(left<0)for(int n=thread;n<full*rows2;n+=threads)lower[n*columns2]=none();
        __syncthreads();
    }
    {
        unsigned place[finals],sums[finals][F::joined_tiles][2];const auto* const area=side?lower:upper;
#pragma unroll
        for(int r=0;r<finals;++r) { const int n=(team*finals+r)*16+(lane&15);place[r]=shared_address(area+n/f.columns*2*columns2+n%f.columns); }
        unsigned taps[9];
#pragma unroll
        for(int turn=0;turn<9;++turn) { const int tap=feed.tap_of_turn(turn),column=tap-tap/3*3;taps[turn]=static_cast<unsigned>((tap/3*columns2+(column==1?f.columns+1:column/2)+(lane<16?0:size2))*16); }
        feed.template layer<F::joined_at,F::joined_inputs>(sums,[&](unsigned (&a)[4],int r,int k) { load_operand(a,place[r]+taps[2*k/full]+static_cast<unsigned>(2*k%full*size2*16)); });
        __syncthreads();
        // The sums of two neighbouring tiles are half of a left operand of the last layer.
#pragma unroll
        for(int r=0;r<finals;++r)
#pragma unroll
            for(int n=0;n<F::joined_tiles;++n) {
                const int tile=part*F::joined_tiles+n;auto* const to=upper+(((side*all+team*finals+r)*joints+tile/2)*32+lane);
                if constexpr(F::joined_tiles%2==0) { if(n%2==0)*to=make_uint4(sums[r][n][0],sums[r][n][1],sums[r][n+1][0],sums[r][n+1][1]); }
                else reinterpret_cast<uint2*>(to)[tile%2]=make_uint2(sums[r][n][0],sums[r][n][1]);
            }
        __syncthreads();
    }
    unsigned sums[finals][F::last_tiles][2];
    feed.template layer<F::last_at,joints>(sums,[&](unsigned (&a)[4],int r,int k) {
        const auto* const from=upper+(((last_team*finals+r)*joints+k)*32+lane);
        const auto v=larger(add(from[0],from[all*joints*32]),none());a[0]=v.x;a[1]=v.y;a[2]=v.z;a[3]=v.w;
    });
    const int high=f.height/4,across=f.width/4;
#pragma unroll
    for(int r=0;r<finals;++r)
#pragma unroll
        for(int h=0;h<2;++h) {
            const int n=(last_team*finals+r)*16+g+8*h,y=static_cast<int>(blockIdx.y)*f.rows+n/f.columns,x=static_cast<int>(blockIdx.x)*f.columns+n%f.columns;
            if(y<high && x<across)store<F::last_tiles>(out+((static_cast<std::size_t>(blockIdx.z)*high+y)*across+x)*(2*full)+last_part*F::last_tiles,1,t,sums[r],h);
        }
#endif
}

// A way to divide the result among blocks, and its estimated time.
struct Division { int groups{},finals{},rows{},columns{};double cycles{1e30}; };
constexpr int elements(int rows,int columns,int width) noexcept {
    const Split s{width};
    const int image=(channels*(4*rows+7)*(columns+2)+1)/2,narrow=(2*rows+2)*(2*columns+2)*s.half(),wide=(2*rows+1)*(2*columns+1)*s.full();
    return (2*rows+3)*(2*columns+3)*s.full()+std::max({image,narrow,wide});
}
void consider(Division& best,int width,int groups,int finals,int images,int high,int across,int processors) {
    const Split s{width};const int pixels=s.teams()*finals*16;
    for(int rows=4;rows<=pixels/4;++rows) {
        if(pixels%rows)continue;
        const int columns=pixels/rows;
        // Borders in the middle of the image, as far as the image has them.
        const int first=std::min(2*rows+3,2*high)*std::min(2*columns+3,2*across),maxima=(2*rows+1)*(2*columns+1)*s.full();
        if(first>groups*warps*16 || maxima>most_maxima*threads || elements(rows,columns,width)*16>shared_limit)continue;
        const int blocks=images*((high+rows-1)/rows)*((across+columns-1)/columns),rounds=(blocks+processors-1)/processors;
        // Measured on an RTX 4090. Two warps share a tensor core, which takes
        // 16.5 cycles for a product.
        const double cycles=rounds*(10000.+40*(groups*(s.first_inputs()*s.full()+s.narrow_inputs()*s.half()+s.wide_inputs()*s.full())+finals*(s.joined_inputs()*s.joined_tiles()+s.last_inputs()*s.last_tiles())))+blocks*1e-3;
        if(cycles<best.cycles)best={groups,finals,rows,columns,cycles};
    }
}
template<int width,int groups,int finals> cudaError_t launch(const Division& d,const float* image,const void* weights,void* out,int images,int height,int across,cudaStream_t stream) {
    if(d.groups!=groups || d.finals!=finals)return cudaSuccess;
    const auto bytes=static_cast<std::size_t>(elements(d.rows,d.columns,width))*16;
    if(const auto error=cudaFuncSetAttribute(gpu::tile<width,groups,finals>,cudaFuncAttributeMaxDynamicSharedMemorySize,static_cast<int>(bytes));error!=cudaSuccess)return error;
    const dim3 grid((across/4+d.columns-1)/d.columns,(height/4+d.rows-1)/d.rows,images);
    gpu::tile<width,groups,finals><<<grid,threads,bytes,stream>>>(reinterpret_cast<const float4*>(image),static_cast<const uint4*>(weights),static_cast<uint4*>(out),{images,height,across,d.rows,d.columns});
    return cudaPeekAtLastError();
}
}

int Stem(const float* image,const void* weights,void* out,int channels,int images,int height,int width,cudaStream_t stream) noexcept {
    if(!image || !weights || !out || !supported(channels) || images<1 || height<4 || width<4 || height%4 || width%4)return cudaErrorInvalidValue;
    int device=0,processors=0;
    if(const auto error=cudaGetDevice(&device);error!=cudaSuccess)return error;
    if(const auto error=cudaDeviceGetAttribute(&processors,cudaDevAttrMultiProcessorCount,device);error!=cudaSuccess)return error;
    Division best;const auto add=[&](int groups,int finals) { consider(best,channels,groups,finals,images,height/4,width/4,processors); };
    const auto run=[&]<int c,int groups,int finals>() { return launch<c,groups,finals>(best,image,weights,out,images,height,width,stream); };
    cudaError_t error=cudaErrorInvalidValue;
    // Small blocks leave no processor idle when the image is small.
    if(channels==64) { add(3,2);add(2,1);if(best.groups)error=run.template operator()<64,3,2>();if(error==cudaSuccess)error=run.template operator()<64,2,1>(); }
    else if(channels==48) { add(4,3);add(2,1);if(best.groups)error=run.template operator()<48,4,3>();if(error==cudaSuccess)error=run.template operator()<48,2,1>(); }
    else { add(10,4);if(best.groups)error=run.template operator()<16,10,4>(); }
    return error;
}
}
