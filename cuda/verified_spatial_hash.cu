// Bounded spatial source proof; inference and Medium model plans are unchanged.
#include <cuda_runtime.h>
#include <cstddef>
#include <cstdint>
#include <okuread/prototype/gpu.hpp>
namespace okuread::prototype::verified::spatial {
#include "verified_hash_constants.cuh"

// Canonical layout: row-major 32x32 tiles of little-endian raw BGRA8/RGBA16.
// Each tile is row-major internally; source-edge padding is canonical zero.
// Masked pixels become zero before hashing; their private source bits do not
// contribute to a digest. Authority separately binds the complete mask list.
struct ImageSource {
 gpu::Image image;
 __device__ __forceinline__ unsigned word(size_t offset) const {
  const size_t pixel_bytes=image.fp16?8:4,leaf_bytes=1024*pixel_bytes,leaf=offset/leaf_bytes,pixel=(offset%leaf_bytes)/pixel_bytes;
  const int columns=(image.width+31)/32,x=int(leaf%columns)*32+int(pixel%32),y=int(leaf/columns)*32+int(pixel/32);
  if(x>=image.width || y>=image.height)return 0;
  for(int i=0;i<image.privacy_count;++i){const auto m=image.privacy[i];
   if(x>=m.x && y>=m.y && x-m.x<m.width && y-m.y<m.height)return 0;
  }
  if(image.fp16){const auto v=surf2Dread<ushort4>(image.surface,x*int(sizeof(ushort4)),y);
   return offset%8<4?unsigned(v.x)|(unsigned(v.y)<<16):unsigned(v.z)|(unsigned(v.w)<<16);
  }
  const auto v=surf2Dread<uchar4>(image.surface,x*int(sizeof(uchar4)),y);
  return unsigned(v.x)|(unsigned(v.y)<<8)|(unsigned(v.z)<<16)|(unsigned(v.w)<<24);
 }
 __device__ __forceinline__ unsigned char byte(size_t offset)const{return (word(offset&~size_t(3))>>(8*(offset&3)))&255;}
};

__device__ __forceinline__ unsigned rr(unsigned a,unsigned n){return (a>>n)|(a<<(32-n));}
__device__ __forceinline__ unsigned swap(unsigned a){return __byte_perm(a,0,0x0123);}
__device__ __forceinline__ unsigned char byte_at(ImageSource p,size_t total,size_t leaf,size_t n,size_t pos){
 const char domain[8]={'O','K','U','L','E','A','F','2'};
 const size_t message=32+n,padded=((message+9+63)/64)*64;
 if(pos<8)return domain[pos];
 if(pos<16)return (total>>(8*(pos-8)))&255;
 if(pos<24)return (leaf>>(8*(pos-16)))&255;
 if(pos<32)return (n>>(8*(pos-24)))&255;
 if(pos<message)return p.byte(leaf*size_t(p.image.fp16?8192:4096)+pos-32);
 if(pos==message)return 128;
 if(pos>=padded-8)return ((message*8)>>(8*(padded-1-pos)))&255;
 return 0;
}
__global__ void image_leaves(ImageSource p,size_t total,unsigned char* out){
 const size_t leaf=blockIdx.x*blockDim.x+threadIdx.x;
 const size_t leaf_bytes=p.image.fp16?8192:4096;
 if(leaf>=total/leaf_bytes)return;
 const size_t n=leaf_bytes;
 unsigned h[8]={0x6a09e667,0xbb67ae85,0x3c6ef372,0xa54ff53a,0x510e527f,0x9b05688c,0x1f83d9ab,0x5be0cd19};
 for(size_t off=0;off<((32+n+9+63)/64)*64;off+=64){
  unsigned w[16];
  if(off>=32 && off+64<=32+n){
   const size_t base=leaf*leaf_bytes+off-32;
   #pragma unroll
   for(int i=0;i<16;i++)w[i]=swap(p.word(base+i*4));
  }else{
   #pragma unroll
   for(int i=0;i<16;i++){
    unsigned value=0;
    #pragma unroll
    for(int j=0;j<4;j++)value=(value<<8)|byte_at(p,total,leaf,n,off+i*4+j);
    w[i]=value;
   }
  }
  unsigned a=h[0],b=h[1],c=h[2],d=h[3],e=h[4],f=h[5],g=h[6],z=h[7];
  // Fixed indices after unrolling keep the 16-word recurrence in registers.
  // Every addition stays unsigned modulo 2^32, as in the 64-word control.
  #pragma unroll
  for(int i=0;i<64;i++){
   if(i>=16){
    const unsigned p15=w[(i-15)&15],p2=w[(i-2)&15];
    w[i&15]=w[(i-16)&15]+(rr(p15,7)^rr(p15,18)^(p15>>3))+w[(i-7)&15]+(rr(p2,17)^rr(p2,19)^(p2>>10));
   }
   const unsigned t=z+(rr(e,6)^rr(e,11)^rr(e,25))+((e&f)^(~e&g))+K[i]+w[i&15];
   const unsigned u=(rr(a,2)^rr(a,13)^rr(a,22))+((a&b)^(a&c)^(b&c));
   z=g;g=f;f=e;e=d+t;d=c;c=b;b=a;a=t+u;
  }
  h[0]+=a;h[1]+=b;h[2]+=c;h[3]+=d;h[4]+=e;h[5]+=f;h[6]+=g;h[7]+=z;
 }
 #pragma unroll
 for(int i=0;i<8;i++){
  #pragma unroll
  for(int j=0;j<4;j++)out[leaf*32+i*4+j]=(h[i]>>(24-j*8))&255;
 }
}
void hash_image(gpu::Image image,size_t bytes,unsigned char* out,cudaStream_t stream){
 image_leaves<<<static_cast<unsigned>((bytes/size_t(image.fp16?8192:4096)+31)/32),32,0,stream>>>({image},bytes,out);
}
}
