// Generated/supplied-tensor experiment. Same leaf format as the frozen control.
#include <cuda_runtime.h>
#include <cstddef>
#include <cstdint>
namespace okuread::prototype::verified {
#include "verified_hash_constants.cuh"
__device__ __forceinline__ unsigned rr(unsigned a,unsigned n){return (a>>n)|(a<<(32-n));}
__device__ __forceinline__ unsigned swap(unsigned a){return __byte_perm(a,0,0x0123);}
__device__ __forceinline__ unsigned char byte_at(const unsigned char* p,size_t total,size_t leaf,size_t n,size_t pos){
 const char domain[8]={'O','K','U','L','E','A','F','1'};
 const size_t message=32+n,padded=((message+9+63)/64)*64;
 if(pos<8)return domain[pos];
 if(pos<16)return (total>>(8*(pos-8)))&255;
 if(pos<24)return (leaf>>(8*(pos-16)))&255;
 if(pos<32)return (n>>(8*(pos-24)))&255;
 if(pos<message)return p[leaf*4096+pos-32];
 if(pos==message)return 128;
 if(pos>=padded-8)return ((message*8)>>(8*(padded-1-pos)))&255;
 return 0;
}
template<bool DIRECT>
__global__ void leaves(const unsigned char* p,size_t total,unsigned char* out){
 const size_t leaf=blockIdx.x*blockDim.x+threadIdx.x;
 if(leaf>=(total+4095)/4096)return;
 size_t n=total-leaf*4096;if(n>4096)n=4096;
 unsigned h[8]={0x6a09e667,0xbb67ae85,0x3c6ef372,0xa54ff53a,0x510e527f,0x9b05688c,0x1f83d9ab,0x5be0cd19};
 for(size_t off=0;off<((32+n+9+63)/64)*64;off+=64){
  unsigned w[16];
  if(DIRECT && off>=32 && off+64<=32+n){
   const auto* words=reinterpret_cast<const unsigned*>(p+leaf*4096+off-32);
   #pragma unroll
   for(int i=0;i<16;i++)w[i]=swap(words[i]);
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
void direct32(const void* input,size_t bytes,unsigned char* output,cudaStream_t stream){
 leaves<true><<<static_cast<unsigned>(((bytes+4095)/4096+31)/32),32,0,stream>>>(static_cast<const unsigned char*>(input),bytes,output);
}
void hash_leaves(const void* input,size_t bytes,unsigned char* output,cudaStream_t stream){direct32(input,bytes,output,stream);}
}
