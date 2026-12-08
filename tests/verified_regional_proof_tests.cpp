#include "verified_cache.hpp"
#include "verified_sampling_coverage.hpp"
#include <random>
#include <set>
#include <cstdio>
using namespace okuread::prototype;
using namespace okuread::prototype::verified;
void demand(bool b,const char* msg){if(!b)throw std::runtime_error(msg);}
int wmain(){
 if(!on_isolated_test_desktop())return 77;
 try{
  SetEnvironmentVariableW(L"OKUREAD_TEST_REGIONAL_PROOF",L"1");select_device(0);std::mt19937 rng(0x72411356);size_t comparisons{};std::vector<CoverageTrial> trials;
  for(auto [w,h]:std::array<std::pair<int,int>,9>{{{1,1},{1,1025},{1025,1},{31,33},{63,65},{1031,17},{2000,674},{3440,2560},{30720,7}}})for(int bpp:{4,8}){
   if(uint64_t(w)*h*bpp>64ULL*1024*1024)continue;
   for(int iteration=0;iteration<64;++iteration){
    std::vector<gpu::Region> regions;std::set<size_t> expected;
    for(int j=0;j<1+iteration%8;++j){
     int x=int(rng()%w),y=int(rng()%h),rw=1+int(rng()%std::min(100,w-x)),rh=1+int(rng()%std::min(100,h-y));regions.push_back({x,y,rw,rh});
     // Independent per-pixel byte-address oracle rather than interval logic.
     for(int yy=y;yy<y+rh;++yy)for(int xx=x;xx<x+rw;++xx)for(int c=0;c<bpp;++c)expected.insert(size_t(yy/32)*((w+31)/32)+xx/32);
    }
    std::vector<size_t> selected;demand(regionalproof::leaves(w,h,bpp,regions,selected),"Leaf selection unexpectedly refused");
    demand(std::vector<size_t>(expected.begin(),expected.end())==selected,"Leaf selection differs from independent byte oracle");++comparisons;
   }
   for(int iteration=0;iteration<16;++iteration){
    CoverageTrial trial{};trial.width=w;trial.height=h;trial.kind=1;trial.out_width=1024;trial.out_height=48;
    trial.quad.validWidth=1+int(rng()%1500);
    for(int i=0;i<4;++i){trial.quad.xy[i*2]=float(int(rng()%(w+4))-2)+.347f;trial.quad.xy[i*2+1]=float(int(rng()%(h+4))-2)+.517f;}
    if(regionalproof::recognizer(trial.quad,w,h,trial.bounds))trials.push_back(trial);
   }
   for(int s:{1,2})for(int iteration=0;iteration<4;++iteration){
    CoverageTrial trial{};trial.width=w;trial.height=h;trial.kind=0;
    int x=int(rng()%(w*s)),y=int(rng()%(h*s));auto& d=trial.detector;d.scale=s;d.scaled={x,y,std::min(1+int(rng()%960),w*s-x),std::min(1+int(rng()%960),h*s-y)};
    trial.out_width=((d.scaled.width+31)/32)*32;trial.out_height=((d.scaled.height+31)/32)*32;
    demand(regionalproof::detector(d,w,h,trial.bounds),"Detector bound unexpectedly refused");trials.push_back(trial);
   }
  }
  verify_coverage(trials);
  gpu::Quad invalid{};invalid.validWidth=10;invalid.ribbon.valid=true;gpu::Region bound{};
  demand(!regionalproof::recognizer(invalid,100,100,bound),"Curve did not fall back");invalid.ribbon.valid=false;invalid.xy[0]=NAN;
  demand(!regionalproof::recognizer(invalid,100,100,bound),"NaN did not fall back");
  std::vector<size_t> leaves;gpu::Region full{0,0,30720,30720};
  demand(!regionalproof::leaves(30720,30720,8,std::span(&full,1),leaves),"Proof exceeded its source allocation bound");
  full={-1,0,1,1};demand(!regionalproof::leaves(100,100,4,std::span(&full,1),leaves),"Invalid rectangle accepted");
  // Bind actual GPU leaf digests to a region; mask pixels before hashing.
  Stream stream;ImageHasher hasher;demand(hasher.prepare(),"Scratch refused");size_t privacy_edits{},outside_edits{},inside_edits{};
  for(int fp16:{0,1}){
   const int w=1031,h=17,bpp=fp16?8:4;Bytes raw(size_t(w)*h*bpp);for(auto& v:raw)v=static_cast<unsigned char>(rng());
   cudaArray_t array{};cudaSurfaceObject_t surface{};DeviceBuffer<gpu::Region> masks;
   struct Release{const Stream& s;cudaArray_t& a;cudaSurfaceObject_t& p;~Release(){s.wait();if(p)cudaDestroySurfaceObject(p);if(a)cudaFreeArray(a);}}release{stream,array,surface};
   const int bits=fp16?16:8;cudaChannelFormatDesc format{bits,bits,bits,bits,fp16?cudaChannelFormatKindFloat:cudaChannelFormatKindUnsigned};
   check(cudaMallocArray(&array,&format,w,h,cudaArraySurfaceLoadStore),"contract_array");cudaResourceDesc resource{};resource.resType=cudaResourceTypeArray;resource.res.array.array=array;
   check(cudaCreateSurfaceObject(&surface,&resource),"contract_surface");gpu::Region mask{19,4,1,1};check(cudaMemcpyAsync(masks.reserve(1),&mask,sizeof(mask),cudaMemcpyHostToDevice,stream.get()),"contract_mask");
   gpu::Image image{surface,w,h,fp16,80,masks.get(),1};gpu::Region selected{17,3,5,4};Bytes authority{1,2,3};Digest value{};size_t transferred{},references{};
   const auto run=[&]{check(cudaMemcpy2DToArrayAsync(array,0,0,raw.data(),size_t(w)*bpp,size_t(w)*bpp,h,cudaMemcpyHostToDevice,stream.get()),"contract_upload");(void)hasher.run(image,authority,stream,transferred,ImageHasher::Layout::spatial32);Digest out{};demand(hasher.region(std::span(&selected,1),authority,out,references),"Region root refused");return out;};
   value=run();
   auto offset=(size_t(mask.y)*w+mask.x)*bpp;raw[offset]^=1;demand(run()==value,"Masked edit entered region proof");raw[offset]^=1;++privacy_edits;
   offset=(size_t(selected.y)*w+selected.x)*bpp;raw[offset]^=1;demand(run()!=value,"Selected source bit did not change proof");raw[offset]^=1;++inside_edits;
   offset=raw.size()-1;raw[offset]^=1;demand(run()==value,"Unrelated leaf invalidated regional proof");raw[offset]^=1;++outside_edits;
   (void)run();auto changed=authority;changed.push_back(4);Digest other{};demand(hasher.region(std::span(&selected,1),changed,other,references) && other!=value,"Authority not bound");
   selected.x+=1;demand(hasher.region(std::span(&selected,1),authority,other,references) && other!=value,"Geometry not bound");
  }
  printf(R"({"event":"regional_contract","passed":true,"leaf_oracle_comparisons":%zu,"actual_gpu_sampling_trials":%zu,"privacy_edits":%zu,"inside_edits":%zu,"unrelated_leaf_edits":%zu})" "\n",comparisons,trials.size(),privacy_edits,inside_edits,outside_edits);return 0;
 }catch(const std::exception& e){fprintf(stderr,"%s\n",e.what());return 1;}
}
