// Bounded spatial source proof; inference and Medium model plans are unchanged.
#include <cuda_runtime.h>
#include <cstddef>
#include <cstdint>
#include <okuread/prototype/gpu.hpp>
namespace okuread::prototype::verified::spatial {
namespace {
#include "verified_hash_constants.cuh"

// Canonical layout: row-major 32x32 tiles of little-endian raw BGRA8/RGBA16.
// Each tile is row-major internally; source-edge padding is canonical zero.
// Masked pixels become zero before hashing; their private source bits do not
// contribute to a digest. Authority separately binds the complete mask list.
// Leaf: SHA256("OKULEAF2" || LE64(total bytes) || LE64(index) ||
// LE64(leaf bytes) || leaf bytes).
constexpr int side=32;

class Tile {
public:
 __device__ __forceinline__ Tile(const gpu::Image& image,int index)
  :image_(image),left_(index%((image.width+side-1)/side)*side),top_(index/((image.width+side-1)/side)*side) {
  plain_=left_+side<=image.width && top_+side<=image.height;
  for(int i=0;i<image.privacy_count && plain_;++i) {
   const auto m=image.privacy[i];
   plain_=left_+side<=m.x || top_+side<=m.y || left_-m.x>=m.width || top_-m.y>=m.height;
  }
 }
 // Eight consecutive big-endian message words. `first` counts 32-bit words of
 // the tile and is a multiple of eight.
 __device__ __forceinline__ void read(int first,unsigned* words)const {
  const int per_pixel=image_.fp16?2:1,row=side*per_pixel;
  const int y=top_+first/row,x=left_*per_pixel+first%row;
  if(plain_) {
   #pragma unroll
   for(int i=0;i<8;i+=4) {
    const auto v=surf2Dread<uint4>(image_.surface,(x+i)*4,y);
    words[i]=v.x;words[i+1]=v.y;words[i+2]=v.z;words[i+3]=v.w;
   }
  } else {
   #pragma unroll
   for(int i=0;i<8;++i)words[i]=visible((x+i)/per_pixel,y)?surf2Dread<unsigned>(image_.surface,(x+i)*4,y):0;
  }
  #pragma unroll
  for(int i=0;i<8;++i)words[i]=__byte_perm(words[i],0,0x0123);
 }
private:
 __device__ __forceinline__ bool visible(int x,int y)const {
  if(x>=image_.width || y>=image_.height)return false;
  for(int i=0;i<image_.privacy_count;++i) {
   const auto m=image_.privacy[i];
   if(x>=m.x && y>=m.y && x-m.x<m.width && y-m.y<m.height)return false;
  }
  return true;
 }
 const gpu::Image& image_;
 int left_,top_;
 bool plain_; // Inside the image and free of masks.
};

__device__ __forceinline__ unsigned turned(unsigned a,unsigned n){return __funnelshift_r(a,a,n);}
__device__ __forceinline__ void compress(unsigned* h,unsigned* w) {
 unsigned a=h[0],b=h[1],c=h[2],d=h[3],e=h[4],f=h[5],g=h[6],z=h[7];
 // Fixed indices after unrolling keep the 16-word recurrence in registers.
 #pragma unroll
 for(int i=0;i<64;++i) {
  if(i>=16) {
   const unsigned p15=w[(i-15)&15],p2=w[(i-2)&15];
   w[i&15]+=(turned(p15,7)^turned(p15,18)^(p15>>3))+w[(i-7)&15]+(turned(p2,17)^turned(p2,19)^(p2>>10));
  }
  const unsigned t=z+(turned(e,6)^turned(e,11)^turned(e,25))+((e&f)^(~e&g))+K[i]+w[i&15];
  const unsigned u=(turned(a,2)^turned(a,13)^turned(a,22))+((a&b)^(a&c)^(b&c));
  z=g;g=f;f=e;e=d+t;d=c;c=b;b=a;a=t+u;
 }
 h[0]+=a;h[1]+=b;h[2]+=c;h[3]+=d;h[4]+=e;h[5]+=f;h[6]+=g;h[7]+=z;
}

__global__ void image_leaves(gpu::Image image,int leaves,unsigned* out) {
 const int leaf=blockIdx.x*blockDim.x+threadIdx.x;
 if(leaf>=leaves)return;
 const Tile tile(image,leaf);
 const unsigned bytes=side*side*(image.fp16?8:4);
 const auto total=static_cast<unsigned long long>(leaves)*bytes;
 const auto word=[](unsigned value){return __byte_perm(value,0,0x0123);};
 unsigned h[8]={0x6a09e667,0xbb67ae85,0x3c6ef372,0xa54ff53a,0x510e527f,0x9b05688c,0x1f83d9ab,0x5be0cd19};
 // The header fills half a block, and so do the end mark and the length.
 // Each block therefore spans two halves of eight words. The next one is
 // requested before this one is hashed.
 unsigned w[16]{0x4f4b554c,0x45414632,word(static_cast<unsigned>(total)),word(static_cast<unsigned>(total>>32)),word(leaf),0,word(bytes),0};
 unsigned next[16];
 const int words=static_cast<int>(bytes/4);
 tile.read(0,w+8);
 for(int first=8;;first+=16) {
  const bool last=first>words;
  if(!last) {
   tile.read(first,next);
   if(first+8<words)tile.read(first+8,next+8);
   else {
    #pragma unroll
    for(int i=8;i<16;++i)next[i]=i==8?0x80000000U:i==15?(32+bytes)*8:0U;
   }
  }
  compress(h,w);
  if(last)break;
  #pragma unroll
  for(int i=0;i<16;++i)w[i]=next[i];
 }
 #pragma unroll
 for(int i=0;i<8;++i)out[leaf*8+i]=word(h[i]);
}
}
void hash_image(gpu::Image image,size_t bytes,unsigned char* out,cudaStream_t stream) {
 const int leaves=static_cast<int>(bytes/size_t(side*side*(image.fp16?8:4)));
 image_leaves<<<(leaves+31)/32,32,0,stream>>>(image,leaves,reinterpret_cast<unsigned*>(out));
}
}
