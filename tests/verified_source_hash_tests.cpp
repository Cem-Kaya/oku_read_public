#include "verified_cache.hpp"
#include <random>
#include <cstdio>
using namespace okuread::prototype;
using namespace okuread::prototype::verified;
Digest independent_root(const Bytes& raw,int width,int height,int fp16,std::span<const gpu::Region> masks,const Bytes& authority){
 auto bytes=raw;const size_t bpp=fp16?8:4;
 for(const auto& m:masks)for(int y=m.y;y<m.y+m.height;++y){
  const auto a=(size_t(y)*width+m.x)*bpp;std::fill(bytes.begin()+a,bytes.begin()+a+size_t(m.width)*bpp,static_cast<unsigned char>(0));
 }
 Bytes descriptor=authority;string(descriptor,"source-proof-v1:masked-raw-row-major-BGRA8-RGBA16-bits");
 Bytes root;append(root,"OKUROOT1",8);u64(root,descriptor.size());append(root,descriptor.data(),descriptor.size());u64(root,bytes.size());u64(root,(bytes.size()+4095)/4096);
 for(size_t leaf=0;leaf<(bytes.size()+4095)/4096;++leaf){
  const auto n=std::min<size_t>(4096,bytes.size()-leaf*4096);Bytes message;append(message,"OKULEAF1",8);u64(message,bytes.size());u64(message,leaf);u64(message,n);append(message,bytes.data()+leaf*4096,n);
  const auto d=sha(message);append(root,d.data(),d.size());
 }
 (void)height;return sha(root);
}
int wmain(){
 if(!on_isolated_test_desktop())return 77;
 try{
  select_device(0);Stream stream;ImageHasher hasher;if(!hasher.prepare())throw std::runtime_error("Source proof scratch not admitted.");
  std::mt19937 rng(0x57401329);size_t comparisons{},masked_edits{},unmasked_edits{};
  for(const auto [width,height]:std::array<std::pair<int,int>,12>{{{1,1},{3,1},{1,1023},{1,1024},{1,1025},{1023,1},{1024,1},{1025,1},{31,33},{63,65},{2000,674},{3440,2560}}})for(int fp16:{0,1}){
   const size_t bpp=fp16?8:4,n=size_t(width)*height*bpp;
   if(n>ImageHasher::max_input)continue;Bytes raw(n);for(auto& v:raw)v=static_cast<unsigned char>(rng());
   cudaArray_t array{};cudaSurfaceObject_t surface{};
   struct Release {const Stream& stream;cudaArray_t& array;cudaSurfaceObject_t& surface;~Release(){stream.wait();if(surface)check(cudaDestroySurfaceObject(surface),"source_test_surface_free");if(array)check(cudaFreeArray(array),"source_test_array_free");}} release{stream,array,surface};
   const int bits=fp16?16:8;cudaChannelFormatDesc f{bits,bits,bits,bits,fp16?cudaChannelFormatKindFloat:cudaChannelFormatKindUnsigned};
   check(cudaMallocArray(&array,&f,width,height,cudaArraySurfaceLoadStore),"source_test_array");cudaResourceDesc resource{};resource.resType=cudaResourceTypeArray;resource.res.array.array=array;
   check(cudaCreateSurfaceObject(&surface,&resource),"source_test_surface");DeviceBuffer<gpu::Region> device_masks;
   const auto upload=[&]{check(cudaMemcpy2DToArrayAsync(array,0,0,raw.data(),size_t(width)*bpp,size_t(width)*bpp,height,cudaMemcpyHostToDevice,stream.get()),"source_test_generated_upload");};
   for(int mode:{0,1,3,128}){
    std::vector<gpu::Region> masks;for(int i=0;i<mode;++i){const int x=int(rng()%width),y=int(rng()%height);masks.push_back({x,y,1+int(rng()%(width-x)),1+int(rng()%(height-y))});}
    if(!masks.empty())check(cudaMemcpyAsync(device_masks.reserve(masks.size()),masks.data(),masks.size()*sizeof(gpu::Region),cudaMemcpyHostToDevice,stream.get()),"source_test_masks");
    gpu::Image image{surface,width,height,fp16,80,masks.empty()?nullptr:device_masks.get(),int(masks.size())};Bytes authority;string(authority,"Independent generated GPU surface proof");u64(authority,width);u64(authority,height);u64(authority,fp16);u64(authority,mode);
    upload();size_t transferred{};const auto actual=hasher.run(image,authority,stream,transferred),expected=independent_root(raw,width,height,fp16,masks,authority);
    if(actual!=expected || transferred!=((n+4095)/4096)*32)throw std::runtime_error("GPU surface proof differs from independent BCrypt oracle.");++comparisons;
    // Under a privacy mask, changed source bytes must never enter the proof.
    if(!masks.empty()){
     const auto offset=(size_t(masks[0].y)*width+masks[0].x)*bpp;raw[offset]^=1;upload();
     if(hasher.run(image,authority,stream,transferred)!=actual)throw std::runtime_error("Masked source bit affects proof.");raw[offset]^=1;++masked_edits;
    }
    if(masks.empty()){
     raw.back()^=1;upload();const auto changed=hasher.run(image,authority,stream,transferred);
     if(changed==actual || changed!=independent_root(raw,width,height,fp16,masks,authority))throw std::runtime_error("Last source bit not qualified.");raw.back()^=1;++unmasked_edits;
    }
   }
  }
  State disabled;disabled.enabled=true;disabled.begin({1,2,3});
  if(!disabled.image_hasher.prepare())throw std::runtime_error("Bound check scratch refused.");SetEnvironmentVariableW(L"OKUREAD_TEST_SOURCE_PROOF",L"1");
  disabled.image({0,30720,30720,1,80,nullptr,0},stream);
  if(disabled.source_ready)throw std::runtime_error("Unadmitted proof path used.");
  std::printf("{\"event\":\"source_proof_gpu_surface\",\"passed\":true,\"comparisons\":%zu,\"masked_edits\":%zu,\"unmasked_edits\":%zu,\"capture\":false}\n",comparisons,masked_edits,unmasked_edits);return 0;
 }catch(const std::exception& e){std::fprintf(stderr,"{\"event\":\"source_proof_failure\",\"reason\":\"%s\"}\n",e.what());return 1;}
}
