#include "verified_sampling_coverage.hpp"
#include <cuda_runtime.h>
#include <stdexcept>
__global__ void verify(const CoverageTrial* trials,unsigned* invalid){
 const auto t=trials[blockIdx.x];
 for(int i=threadIdx.x;i<t.out_width*t.out_height;i+=blockDim.x){
  const int x=i%t.out_width,y=i/t.out_width;float sx,sy;
  if(t.kind==0){
   const auto r=t.detector.scaled;if(x>=r.width || y>=r.height)continue;
   sx=(r.x+x+.5f)/t.detector.scale-.5f;sy=(r.y+y+.5f)/t.detector.scale-.5f;
  }else{
   const auto q=t.quad;const int valid=min(t.out_width,q.validWidth);if(x>=valid)continue;
   const float u=(x+.5f)/valid,v=(y+.5f)/48;
   sx=q.xy[0]*(1-u)*(1-v)+q.xy[2]*u*(1-v)+q.xy[4]*u*v+q.xy[6]*(1-u)*v-.5f;
   sy=q.xy[1]*(1-u)*(1-v)+q.xy[3]*u*(1-v)+q.xy[5]*u*v+q.xy[7]*(1-u)*v-.5f;
  }
  sx=fminf(fmaxf(sx,0.f),float(t.width-1));sy=fminf(fmaxf(sy,0.f),float(t.height-1));
  const int ix=int(sx),iy=int(sy),jx=min(ix+1,t.width-1),jy=min(iy+1,t.height-1);
  for(auto px:{ix,jx})for(auto py:{iy,jy})
   if(px<t.bounds.x || py<t.bounds.y || px>=t.bounds.x+t.bounds.width || py>=t.bounds.y+t.bounds.height)atomicAdd(invalid,1u);
 }
}
void verify_coverage(std::span<const CoverageTrial> trials){
 CoverageTrial* data{};unsigned* bad{};unsigned result{};
 const auto check=[](cudaError_t e){if(e!=cudaSuccess)throw std::runtime_error(cudaGetErrorString(e));};
 try{check(cudaMalloc(reinterpret_cast<void**>(&data),trials.size_bytes()));check(cudaMalloc(reinterpret_cast<void**>(&bad),sizeof(unsigned)));
  check(cudaMemcpy(data,trials.data(),trials.size_bytes(),cudaMemcpyHostToDevice));check(cudaMemset(bad,0,sizeof(unsigned)));
  verify<<<unsigned(trials.size()),256>>>(data,bad);check(cudaGetLastError());check(cudaMemcpy(&result,bad,sizeof(result),cudaMemcpyDeviceToHost));
 }catch(...){if(data)cudaFree(data);if(bad)cudaFree(bad);throw;}
 check(cudaFree(data));check(cudaFree(bad));if(result)throw std::runtime_error("Actual GPU sampling escaped the source proof");
}
