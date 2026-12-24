#pragma once
#include "gpu_runtime.hpp"
#include "verified_region.hpp"
#include <okuread/prototype/gpu.hpp>
#include "verified_source_key.hpp"
#include "isolated_desktop.hpp"
#include "settled_frames.hpp"
#include "ocr_platform.hpp"
#ifdef _WIN32
#include <bcrypt.h>
#endif
#include <array>
#include <vector>
#include <list>
#include <unordered_map>
#include <span>
#include <string>
#include <cstring>
#include <algorithm>
namespace okuread::prototype::verified {
using Digest=std::array<unsigned char,32>;
using Bytes=std::vector<unsigned char>;
inline void u64(Bytes& b,std::uint64_t v){for(int i=0;i<8;i++)b.push_back(static_cast<unsigned char>(v>>(i*8)));}
inline void append(Bytes& b,const void* p,size_t n){const auto* s=static_cast<const unsigned char*>(p);b.insert(b.end(),s,s+n);}
inline void string(Bytes& b,const std::string& s){u64(b,s.size());append(b,s.data(),s.size());}
inline Digest sha(std::span<const unsigned char> bytes){
#ifndef _WIN32
 return okuread::sha256(std::as_bytes(bytes));
#else
 Digest result{};
 if(bytes.size()>ULONG_MAX || BCryptHash(BCRYPT_SHA256_ALG_HANDLE,nullptr,0,const_cast<PUCHAR>(bytes.data()),static_cast<ULONG>(bytes.size()),result.data(),32)<0)throw std::runtime_error("Cache SHA256 failed.");
 return result;
#endif
}
inline bool flag(const wchar_t* name){static const bool private_test=on_isolated_test_desktop();if(!private_test && !owner_latency_option(name))return false;wchar_t v[8]{};return experiment_value(name,v,8)==1 && v[0]==L'1';}
inline size_t limit(const wchar_t* name,size_t fallback){static const bool private_test=on_isolated_test_desktop();if(!private_test && !owner_latency_option(name))return fallback;wchar_t v[32]{};auto n=experiment_value(name,v,32);if(!n||n>=32)return fallback;wchar_t* end{};auto x=wcstoull(v,&end,10);return *end?fallback:std::min<size_t>(x,fallback);}
void hash_leaves(const void*,size_t,unsigned char*,cudaStream_t);
// Leaf: SHA256("OKULEAF1" || LE64(total bytes) || LE64(index) ||
// LE64(valid bytes) || contiguous valid bytes). 4096-byte leaves, no phantom
// last leaf. Root: SHA256("OKUROOT1" || LE64(descriptor length) || descriptor ||
// LE64(total bytes) || LE64(leaf count) || ordered 32-byte leaf digests).
// Model input is native IEEE float32 NCHW, including all initialized padding.
// Only numeric digests travel to host. SHA256 is cryptographic proof with a
// nonzero collision residual; it is not mathematical byte equality.
class Hasher {
 unsigned char* device{};unsigned char* host{};
public:
 static constexpr size_t max_input=3*960*960*4,max_digest=((max_input+4095)/4096)*32;
 ~Hasher(){release();}
 void release(){if(device){check(cudaFree(device),"cache_free_digest");device=nullptr;}if(host){check(cudaFreeHost(host),"cache_free_pinned_digest");host=nullptr;}}
 bool ready() const noexcept{return device && host;}
 bool prepare(){
  auto status=cudaMalloc(reinterpret_cast<void**>(&device),max_digest);
  if(status==cudaErrorMemoryAllocation){cudaGetLastError();return false;}check(status,"cache_allocate_digest");
  status=cudaHostAlloc(reinterpret_cast<void**>(&host),max_digest,cudaHostAllocDefault);
  if(status==cudaErrorMemoryAllocation){cudaGetLastError();check(cudaFree(device),"cache_refused_digest");device=nullptr;return false;}check(status,"cache_allocate_pinned_digest");return true;
 }
 Digest run(const void* input,size_t bytes,const Bytes& descriptor,const Stream& stream,size_t& transferred){
  if(!bytes||bytes>max_input)throw std::length_error("Cache tensor bound.");
  const auto count=(bytes+4095)/4096;hash_leaves(input,bytes,device,stream.get());check(cudaGetLastError(),"cache_sha_leaves");
  check(cudaMemcpyAsync(host,device,count*32,cudaMemcpyDeviceToHost,stream.get()),"cache_digest_metadata");stream.wait();transferred+=count*32;
  Bytes root;root.reserve(32+descriptor.size()+count*32);append(root,"OKUROOT1",8);u64(root,descriptor.size());append(root,descriptor.data(),descriptor.size());u64(root,bytes);u64(root,count);append(root,host,count*32);return sha(root);
 }
};

// Optional exact-source proof. Large images retain the complete tensor path;
// the bound limits this optimization, never the analyzed display coverage.
namespace spatial { void hash_image(gpu::Image,size_t,unsigned char*,cudaStream_t); }
class ImageHasher {
 unsigned char* device{};unsigned char* host{};
 int width_{},height_{},bpp_{};size_t leaf_count_{};bool spatial_{};
public:
 enum class Layout { row_major, spatial32 };
 static constexpr size_t max_input=64ULL*1024*1024,max_digest=32768*32;
 static bool admits(gpu::Image image,Layout layout)noexcept{
  if(image.width<1 || image.height<1 || image.width>30720 || image.height>30720)return false;
  const auto bytes=size_t(image.width)*image.height*(image.fp16?8:4);
  const auto count=layout==Layout::spatial32?size_t((image.width+31)/32)*((image.height+31)/32):(bytes+4095)/4096;
  return bytes<=max_input && count<=max_digest/32;
 }
 bool spatial_layout()const noexcept{return spatial_;}
 ~ImageHasher(){release();}
 void release(){if(device){check(cudaFree(device),"source_proof_free");device=nullptr;}if(host){check(cudaFreeHost(host),"source_proof_free_pinned");host=nullptr;}}
 bool ready()const noexcept{return device && host;}
 bool prepare(){
  auto s=cudaMalloc(reinterpret_cast<void**>(&device),max_digest);
  if(s==cudaErrorMemoryAllocation){cudaGetLastError();return false;}check(s,"source_proof_allocate");
  s=cudaHostAlloc(reinterpret_cast<void**>(&host),max_digest,cudaHostAllocDefault);
  if(s==cudaErrorMemoryAllocation){cudaGetLastError();release();return false;}check(s,"source_proof_pinned");return true;
 }
 Digest run(gpu::Image image,const Bytes& authority,const Stream& stream,size_t& transferred,Layout layout=Layout::row_major){
  const auto bytes=size_t(image.width)*image.height*(image.fp16?8:4);
  spatial_=layout==Layout::spatial32;
  if(!admits(image,layout))throw std::length_error("Source proof layout bound.");
  const auto count=spatial_?size_t((image.width+31)/32)*((image.height+31)/32):(bytes+4095)/4096;
  if(count>max_digest/32)throw std::length_error("Spatial source proof leaf bound.");
  if(!bytes || bytes>max_input)throw std::length_error("Source proof bound.");
  width_=image.width;height_=image.height;bpp_=image.fp16?8:4;leaf_count_=count;
  if(spatial_)spatial::hash_image(image,count*1024*bpp_,device,stream.get());
  else sourceproof::hash_image(image,bytes,device,stream.get());check(cudaGetLastError(),"source_proof_sha_leaves");
  check(cudaMemcpyAsync(host,device,count*32,cudaMemcpyDeviceToHost,stream.get()),"source_proof_digest_metadata");stream.wait();transferred+=count*32;
  Bytes descriptor=authority;
  if(spatial_){string(descriptor,"source-proof-v2:masked-spatial32-BGRA8-RGBA16-bits");u64(descriptor,image.width);u64(descriptor,image.height);u64(descriptor,bpp_);}
  else string(descriptor,"source-proof-v1:masked-raw-row-major-BGRA8-RGBA16-bits");
  Bytes root;append(root,"OKUROOT1",8);u64(root,descriptor.size());append(root,descriptor.data(),descriptor.size());u64(root,bytes);u64(root,count);append(root,host,count*32);return sha(root);
 }
 bool region(std::span<const gpu::Region> rectangles,const Bytes& descriptor,Digest& output,size_t& selected)const{
  std::vector<size_t> leaves;
  if(!regionalproof::leaves(width_,height_,bpp_,rectangles,leaves))return false;
  if(!spatial_ || !leaf_count_ || leaf_count_!=size_t((width_+31)/32)*((height_+31)/32))return false;
  // No raw pixels travel to the host. Bind dimensions, byte layout, selected
  // leaf indices and original geometry/authority; never bind the whole-image
  // root here, since unrelated changed leaves may safely keep this region.
  Bytes root;root.reserve(58+32*rectangles.size()+40*leaves.size());
  append(root,"OKUREGION1",10);u64(root,width_);u64(root,height_);u64(root,bpp_);
  u64(root,size_t(width_)*height_*bpp_);u64(root,rectangles.size());
  for(const auto& r:rectangles){u64(root,r.x);u64(root,r.y);u64(root,r.width);u64(root,r.height);}
  u64(root,leaves.size());
  for(auto leaf:leaves){if(leaf>=leaf_count_)return false;u64(root,leaf);append(root,host+leaf*32,32);}
  output=sourceproof::key(sha(root),descriptor);selected+=leaves.size();return true;
 }
};

class Cache {
 struct Entry {Digest key;std::uint64_t hint;std::unique_ptr<unsigned char[]> payload;size_t bytes;};
 std::list<Entry> entries;size_t used{},cap{},count_cap{};bool collisions{};
 // Entries by hint. Different keys can share one, so compare the whole key.
 std::unordered_multimap<std::uint64_t,std::list<Entry>::iterator> index;
 std::uint64_t hint(const Digest& d)const{std::uint64_t h{};if(!collisions)std::memcpy(&h,d.data(),8);return h;}
public:
 size_t hits{},misses{},evictions{},rejections{};
 explicit Cache(size_t count=1024,size_t bytes=16*1024*1024,bool force=false):cap(bytes),count_cap(count),collisions(force){}
 void clear()noexcept{index.clear();entries.clear();used=0;}
 size_t bytes()const{return used;}size_t size()const{return entries.size();}
 bool contains(const Digest& key)const{
  const auto [first,last]=index.equal_range(hint(key));
  return std::any_of(first,last,[&](const auto& e){return e.second->key==key;});
 }
 bool get(const Digest& key,Bytes& out){const auto [first,last]=index.equal_range(hint(key));for(auto found=first;found!=last;++found){const auto it=found->second;
  if(it->key!=key){++rejections;continue;}out.assign(it->payload.get(),it->payload.get()+it->bytes);entries.splice(entries.begin(),entries,it);++hits;return true;
 }++misses;return false;}
 void put(const Digest& key,std::span<const unsigned char> value){
  constexpr size_t metadata=sizeof(Entry)+2*sizeof(void*);const size_t charge=value.size()+metadata;
  if(!count_cap||charge>cap)return;
  // Allocate before mutation. Failure leaves no partial entry; caller clears
  // the request transaction on exception. No GPU readers refer to entries.
  std::unique_ptr<unsigned char[]> p;try{p=std::make_unique<unsigned char[]>(value.size());}catch(const std::bad_alloc&){return;}std::copy(value.begin(),value.end(),p.get());
  while(!entries.empty()&&(entries.size()>=count_cap||used>cap-charge)){
   const auto oldest=std::prev(entries.end());const auto [first,last]=index.equal_range(oldest->hint);
   index.erase(std::find_if(first,last,[&](const auto& e){return e.second==oldest;}));
   used-=oldest->bytes+metadata;entries.pop_back();++evictions;}
  try{entries.push_front({key,hint(key),std::move(p),value.size()});}catch(const std::bad_alloc&){return;}
  try{index.emplace(entries.front().hint,entries.begin());used+=charge;}catch(const std::bad_alloc&){entries.pop_front();}
 }
};
struct State {
 bool enabled{},testing{on_isolated_test_desktop()};size_t previous_work{};std::uint64_t epoch{};Digest token_identity{};Hasher hasher;ImageHasher image_hasher;Digest source_identity{};bool source_ready{};
 Cache detector{limit(L"OKUREAD_TEST_CACHE_ENTRIES",1024),limit(L"OKUREAD_TEST_CACHE_BYTES",16*1024*1024),flag(L"OKUREAD_TEST_CACHE_COLLISION")};
 // One entry per label, for a few crowded screens. Readings are small.
 Cache recognizer{limit(L"OKUREAD_TEST_CACHE_ENTRIES",8192),limit(L"OKUREAD_TEST_CACHE_BYTES",16*1024*1024),flag(L"OKUREAD_TEST_CACHE_COLLISION")};
 Cache source_keys{limit(L"OKUREAD_TEST_SOURCE_ENTRIES",1024),limit(L"OKUREAD_TEST_SOURCE_BYTES",16*1024*1024),flag(L"OKUREAD_TEST_CACHE_COLLISION")};
 SettledFrames frames;
 Bytes authority;Digest dictionary{};size_t source_bytes{},source_transfers{},det_preprocess_skipped{},rec_preprocess_skipped{};double source_ms{};size_t transfers{},hashed{},det_new{},rec_new{},det_hits{},rec_hits{};double overhead_ms{};
 void clear()noexcept{detector.clear();recognizer.clear();source_keys.clear();frames.clear();authority.clear();token_identity={};source_ready=false;source_identity={};previous_work=0;}
 static constexpr bool fits_budget(size_t known_gpu_bytes) noexcept {
  return known_gpu_bytes<(1536ULL-128)*1024*1024;
 }
 void configure(size_t known_gpu_bytes,bool requested=false){
  enabled=requested&&!flag(L"OKUREAD_TEST_CACHE_BUDGET_REFUSE")&&fits_budget(known_gpu_bytes);
  if(testing || owner_latency_run()){wchar_t v[8]{};if(experiment_value(L"OKUREAD_TEST_VERIFIED_CACHE",v,8)==1 && v[0]==L'0')enabled=false;}
  if(enabled)enabled=hasher.prepare();
  if(enabled)image_hasher.prepare();
 }
 Digest fingerprint(const void* p,size_t n,const Bytes& key,const Stream& stream){auto t=std::chrono::steady_clock::now();auto d=hasher.run(p,n,key,stream,transfers);overhead_ms+=elapsed_ms(t);hashed+=n;return d;}
 
 void image(gpu::Image image,const Stream& stream,size_t tiles=0){
  source_ready=false;const auto n=size_t(image.width)*image.height*(image.fp16?8:4);
  
  // Keep the smaller-scene path that won its complete-request comparison.
  // This gate is based on full tiling/work count, never aspect ratio or crop.
  bool selected=tiles>=24 || previous_work>=64;
  // Production uses spatial leaves only in the already measured large-work
  // proof path. The isolated-desktop override keeps a row-major A/B control.
  bool spatial=true;
  if(testing || owner_latency_run()){wchar_t v[8]{};if(experiment_value(L"OKUREAD_TEST_REGIONAL_PROOF",v,8)==1){
   if(v[0]==L'0')spatial=false;else if(v[0]==L'1')selected=true;
  }}
  const auto layout=spatial?ImageHasher::Layout::spatial32:ImageHasher::Layout::row_major;
  if(testing || owner_latency_run()){wchar_t v[8]{};if(experiment_value(L"OKUREAD_TEST_SOURCE_PROOF",v,8)==1){if(v[0]==L'0')selected=false;else if(v[0]==L'1')selected=true;}}
  if(!enabled || !image_hasher.ready() || !selected || !ImageHasher::admits(image,layout))return;
  const auto t=std::chrono::steady_clock::now();source_identity=image_hasher.run(image,authority,stream,source_transfers,layout);source_ms=elapsed_ms(t);source_bytes=n;source_ready=true;
 }
 size_t regional_keys{},regional_leaves{};double regional_ms{};
 bool regional(const Bytes& descriptor,std::span<const gpu::Region> rectangles,Digest& tensor){
  if(!source_ready || !image_hasher.spatial_layout())return false;
  const auto start=std::chrono::steady_clock::now();
  const bool success=image_hasher.region(rectangles,descriptor,tensor,regional_leaves);
  regional_ms+=elapsed_ms(start);regional_keys+=success;return success;
 }
 bool mapped(const Digest& d,Digest& tensor,Bytes& proof){
  if(!source_ready)return false;
  proof.assign(d.begin(),d.end());Bytes payload;
  if(!source_keys.get(d,payload))return false;
  if(flag(L"OKUREAD_TEST_SOURCE_MAPPING_TRUNCATE"))payload.resize(1);
  if(payload.size()!=tensor.size())throw std::runtime_error("Invalid source-proof mapping.");
  std::copy(payload.begin(),payload.end(),tensor.begin());proof.clear();return true;
 }
 bool key(const Bytes& descriptor,Digest& tensor,Bytes& proof){
  return source_ready && mapped(sourceproof::key(source_identity,descriptor),tensor,proof);
 }
 void remember(const Bytes& proof,const Digest& tensor){
  if(!source_ready || proof.size()!=32)return;Digest d{};std::copy(proof.begin(),proof.end(),d.begin());source_keys.put(d,tensor);
 }
 void begin(const Bytes& next){regional_keys=regional_leaves=0;regional_ms=0;token_identity={};if(authority!=next){clear();authority=next;}transfers=hashed=det_new=rec_new=det_hits=rec_hits=0;overhead_ms=0;source_ready=false;source_bytes=source_transfers=det_preprocess_skipped=rec_preprocess_skipped=0;source_ms=0;}
 void report()const{
  if(!testing || !flag(L"OKUREAD_TEST_CACHE_TRACE"))return;
  if(enabled)std::fprintf(stderr,R"({"event":"regional_proof","selected":%s,"keys":%zu,"leaf_references":%zu,"wall_ms":%.6f})" "\n",(source_ready && image_hasher.spatial_layout())?"true":"false",regional_keys,regional_leaves,regional_ms);
  if(enabled)std::fprintf(stderr,"{\"event\":\"source_proof\",\"source_bytes\":%zu,\"digest_d2h_bytes\":%zu,\"wall_ms\":%.6f,\"detector_preprocess_skipped\":%zu,\"recognizer_preprocess_skipped\":%zu,\"cpu_mapping_bytes\":%zu}\n",source_bytes,source_transfers,source_ms,det_preprocess_skipped,rec_preprocess_skipped,source_keys.bytes());
  if(enabled)std::fprintf(stderr,"{\"event\":\"verified_cache\",\"detector_new\":%zu,\"detector_hits\":%zu,\"recognizer_new\":%zu,\"recognizer_hits\":%zu,\"hashed_bytes\":%zu,\"digest_d2h_bytes\":%zu,\"fingerprint_wall_ms\":%.6f,\"cpu_cache_bytes\":%zu,\"gpu_digest_bytes\":%zu,\"pinned_digest_bytes\":%zu,\"collision_rejections\":%zu,\"evictions\":%zu}\n",det_new,det_hits,rec_new,rec_hits,hashed,transfers,overhead_ms,detector.bytes()+recognizer.bytes(),Hasher::max_digest,Hasher::max_digest,detector.rejections+recognizer.rejections,detector.evictions+recognizer.evictions);}
};
struct Transaction {State& state;bool committed{};~Transaction(){if(!committed)state.clear();}};
}

