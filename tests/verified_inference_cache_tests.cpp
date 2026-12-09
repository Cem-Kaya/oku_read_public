#include "pipeline.hpp"
#include "verified_cache.hpp"
#include <okuread/ocr/install_paths.hpp>
#include <winrt/base.h>
#include <wincodec.h>
#include <fstream>
#include <map>
#include "verified_cache_pixels.hpp"
using namespace okuread::prototype;
using namespace okuread::prototype::verified;
void require(bool value,const char* name){if(!value)throw std::runtime_error(name);std::printf("{\"test\":\"%s\",\"passed\":true}\n",name);std::fflush(stdout);}
Digest oracle(std::span<const unsigned char> data,const Bytes& descriptor){
 Bytes root;append(root,"OKUROOT1",8);u64(root,descriptor.size());append(root,descriptor.data(),descriptor.size());u64(root,data.size());u64(root,(data.size()+4095)/4096);
 for(size_t i=0;i<(data.size()+4095)/4096;i++){Bytes leaf;append(leaf,"OKULEAF1",8);u64(leaf,data.size());u64(leaf,i);size_t n=std::min<size_t>(4096,data.size()-i*4096);u64(leaf,n);append(leaf,data.data()+i*4096,n);auto d=sha(leaf);append(root,d.data(),32);}return sha(root);
}
Digest result_hash(const OcrResult& r){Bytes b;u64(b,r.complete);u64(b,r.cancelled);u64(b,r.words.size());
 for(const auto& w:r.words){string(b,w.text);append(b,w.quad.data(),sizeof(w.quad));append(b,w.search_quad.data(),sizeof(w.search_quad));append(b,&w.confidence,sizeof(w.confidence));append(b,&w.curve_error,sizeof(w.curve_error));u64(b,w.line);u64(b,w.needs_verification);u64(b,w.from_curve);u64(b,w.geometry_valid);u64(b,w.ink_fitted);u64(b,w.reading_fallback);u64(b,w.independently_qualified_rectangle);append(b,&w.colors,sizeof(w.colors));}return sha(b);}
int wmain(){
 if(!on_isolated_test_desktop())return 77;
 if(verified::flag(L"OKUREAD_TEST_CACHE_PROTOCOL")){
  wchar_t script[32768]{};const auto n=GetEnvironmentVariableW(L"OKUREAD_TEST_CACHE_PROTOCOL_SCRIPT",script,32768);
  if(!n || n>=32768)return 77;
  std::wstring command=L"python -B \""+std::wstring(script)+L"\"";
  STARTUPINFOW si{};si.cb=sizeof(si);si.dwFlags=STARTF_USESTDHANDLES;si.hStdInput=GetStdHandle(STD_INPUT_HANDLE);si.hStdOutput=GetStdHandle(STD_OUTPUT_HANDLE);si.hStdError=GetStdHandle(STD_ERROR_HANDLE);PROCESS_INFORMATION pi{};
  if(!CreateProcessW(nullptr,command.data(),nullptr,nullptr,TRUE,CREATE_NO_WINDOW,nullptr,nullptr,&si,&pi))return 2;
  CloseHandle(pi.hThread);if(WaitForSingleObject(pi.hProcess,180000)!=WAIT_OBJECT_0){TerminateProcess(pi.hProcess,2);WaitForSingleObject(pi.hProcess,5000);CloseHandle(pi.hProcess);return 2;}DWORD code{};GetExitCodeProcess(pi.hProcess,&code);CloseHandle(pi.hProcess);return int(code);
 }

 try{
  winrt::init_apartment(winrt::apartment_type::multi_threaded);select_device(0);Stream stream;Hasher hasher;require(hasher.prepare(),"hash_scratch_admitted");DeviceBuffer<unsigned char> input;
  Bytes desc;string(desc,"independent-generated-byte-test");size_t transfer{};
  for(size_t n:{1ULL,23ULL,24ULL,31ULL,32ULL,55ULL,56ULL,63ULL,64ULL,65ULL,4095ULL,4096ULL,4097ULL,3ULL*960*960*4,8ULL*3*48*1024*4}){
   Bytes bytes(n);for(size_t j=0;j<n;j++)bytes[j]=static_cast<unsigned char>((j*131+(j>>8)*17+n)%256);
   input.reserve(n);check(cudaMemcpyAsync(input.get(),bytes.data(),n,cudaMemcpyHostToDevice,stream.get()),"generated_hash_input");
   auto gpu=hasher.run(input.get(),n,desc,stream,transfer);require(gpu==oracle(bytes,desc),"gpu_sha_matches_independent_bcrypt");
   bytes[n-1]^=1;check(cudaMemcpyAsync(input.get(),bytes.data(),n,cudaMemcpyHostToDevice,stream.get()),"generated_hash_last_bit");
   auto changed=hasher.run(input.get(),n,desc,stream,transfer);require(changed==oracle(bytes,desc)&&changed!=gpu,"last_bit_and_partial_leaf");
  }
  // Explicit slot order and descriptor identity changes, independently hashed.
  Bytes slots(8192);for(size_t i=0;i<slots.size();i++)slots[i]=static_cast<unsigned char>(i/4096+1);
  input.reserve(slots.size());check(cudaMemcpyAsync(input.get(),slots.data(),slots.size(),cudaMemcpyHostToDevice,stream.get()),"ordered_batch");auto ordered=hasher.run(input.get(),slots.size(),desc,stream,transfer);
  std::rotate(slots.begin(),slots.begin()+4096,slots.end());check(cudaMemcpyAsync(input.get(),slots.data(),slots.size(),cudaMemcpyHostToDevice,stream.get()),"reordered_batch");auto reordered=hasher.run(input.get(),slots.size(),desc,stream,transfer);require(reordered!=ordered&&reordered==oracle(slots,desc),"reordered_slots_rejected");
  for(unsigned i=0;i<8;i++){auto altered=desc;u64(altered,i);require(hasher.run(input.get(),slots.size(),altered,stream,transfer)!=reordered,"descriptor_width_format_recipe_profile_order_identity");}
  Cache c(2,256,true);Digest a{},b{},d{};b[31]=1;d[30]=2;Bytes payload{1,2,3},out;c.put(a,payload);require(!c.get(b,out)&&c.rejections==1,"forced_fast_collision_rejected");c.put(b,payload);require(c.get(a,out),"lru_touch");c.put(d,payload);require(!c.get(b,out)&&c.get(a,out),"metadata_capacity_lru");c.clear();require(!c.get(a,out)&&c.bytes()==0,"clear_cold");Cache tiny(10,1);tiny.put(a,payload);require(!tiny.get(a,out),"byte_limit_refusal");State refuse;refuse.configure(1536ULL*1024*1024,true);require(!refuse.enabled,"budget_refusal");
  PrivateFilePixels pixels;
  wchar_t file[32768]{};const auto file_len=GetEnvironmentVariableW(L"OKUREAD_TEST_IMAGE",file,32768);
  if(file_len>0){
   if(file_len>=32768 || !std::filesystem::is_regular_file(file))throw std::runtime_error("OKUREAD_TEST_IMAGE does not name an existing file");
   pixels=private_file_pixels(file);
  }else{
   // Self-contained deterministic BGRA fixture covering tile seams (x=479/480)
   // and interior halo points (x=100,900) with clear high-contrast words.
   pixels.width=1024;pixels.height=512;pixels.bytes.resize(size_t(pixels.width)*pixels.height*4);
   BITMAPINFO info{};info.bmiHeader.biSize=sizeof(BITMAPINFOHEADER);info.bmiHeader.biWidth=int(pixels.width);info.bmiHeader.biHeight=-int(pixels.height);info.bmiHeader.biPlanes=1;info.bmiHeader.biBitCount=32;info.bmiHeader.biCompression=BI_RGB;
   void* data{};HDC dc=CreateCompatibleDC(nullptr);HBITMAP bitmap=CreateDIBSection(dc,&info,DIB_RGB_COLORS,&data,nullptr,0);
   if(!dc||!bitmap||!data){if(bitmap)DeleteObject(bitmap);if(dc)DeleteDC(dc);throw std::runtime_error("Synthetic cache fixture allocation");}
   auto old=SelectObject(dc,bitmap);RECT bg{0,0,int(pixels.width),int(pixels.height)};FillRect(dc,&bg,static_cast<HBRUSH>(GetStockObject(WHITE_BRUSH)));
   HFONT font=CreateFontW(-36,0,0,0,FW_SEMIBOLD,FALSE,FALSE,FALSE,DEFAULT_CHARSET,OUT_DEFAULT_PRECIS,CLIP_DEFAULT_PRECIS,ANTIALIASED_QUALITY,DEFAULT_PITCH,L"Arial");
   auto old_font=SelectObject(dc,font);SetBkMode(dc,TRANSPARENT);SetTextColor(dc,RGB(16,16,16));
   TextOutW(dc,32,20,L"ALPHA BRAVO CHARLIE DELTA ECHO FOXTROT GOLF HOTEL",49);
   TextOutW(dc,44,104,L"NORTH SOUTH EAST WEST VERIFIED CACHE SEAM CHECK",47);
   TextOutW(dc,52,196,L"MERCURY VENUS EARTH MARS JUPITER SATURN URANUS",46);
   TextOutW(dc,60,310,L"OKUREAD DETERMINISTIC SYNTHETIC PIXEL FIXTURE",45);
   GdiFlush();
   auto* bytes=static_cast<unsigned char*>(data);
   for(size_t i=3;i<pixels.bytes.size();i+=4)bytes[i]=255;
   std::memcpy(pixels.bytes.data(),data,pixels.bytes.size());
   SelectObject(dc,old_font);DeleteObject(font);SelectObject(dc,old);DeleteObject(bitmap);DeleteDC(dc);
  }
  const auto original=pixels;
  SetEnvironmentVariableW(L"OKUREAD_TEST_VERIFIED_CACHE",L"1");
  Pipeline pipeline(okuread::installation::data_root(),0,[](const std::string&){},nullptr,StreamPriority::normal,{},true);
  cudaArray_t array{};cudaSurfaceObject_t surface{};
  struct Release{Pipeline& p;cudaArray_t& a;cudaSurfaceObject_t& s;~Release(){p.wait();if(s)cudaDestroySurfaceObject(s);if(a)cudaFreeArray(a);}} release{pipeline,array,surface};
  const auto upload=[&]{pipeline.wait();if(surface){check(cudaDestroySurfaceObject(surface),"test_free_surface");surface=0;}if(array){check(cudaFreeArray(array),"test_free_array");array=nullptr;}cudaChannelFormatDesc f{8,8,8,8,cudaChannelFormatKindUnsigned};check(cudaMallocArray(&array,&f,pixels.width,pixels.height,cudaArraySurfaceLoadStore),"fixture_array");check(cudaMemcpy2DToArrayAsync(array,0,0,pixels.bytes.data(),pixels.width*4,pixels.width*4,pixels.height,cudaMemcpyHostToDevice,pipeline.stream()),"fresh_fixture_upload");cudaResourceDesc r{};r.resType=cudaResourceTypeArray;r.res.array.array=array;check(cudaCreateSurfaceObject(&surface,&r),"fixture_surface");};
  const auto run=[&](std::span<const gpu::Region> masks=std::span<const gpu::Region>{},unsigned scale=2,float nits=80,const Cancel& cancel=Cancel{[]{return false;}}){upload();return pipeline.analyze({surface,int(pixels.width),int(pixels.height),0,nits,nullptr,0},masks,scale,cancel,[](const std::string&){});};
  pipeline.test_cache_enabled(false);auto control=run();require(control.complete&&!control.words.empty(),"uncached_control_complete");auto expected=result_hash(control);const auto expected_tokens=pipeline.test_token_identity();
  pipeline.test_cache_enabled(true);auto miss=run();require(result_hash(miss)==expected&&miss.detector_calls==control.detector_calls&&miss.recognizer_calls==control.recognizer_calls,"first_miss_exact_words_geometry_colors_order");
  require(pipeline.test_token_identity()==expected_tokens,"first_miss_exact_token_batch_order");
  auto hit=run();require(result_hash(hit)==expected&&!hit.detector_calls&&!hit.recognizer_calls,"whole_tensor_hits_exact_all_word_fields");
  require(pipeline.test_token_identity()==expected_tokens,"cache_hit_exact_token_batch_order");

  const bool cascade=verified::flag(L"OKUREAD_TEST_CACHE_CASCADE");
  if(!cascade && verified::flag(L"OKUREAD_TEST_SOURCE_PROOF")){
   SetEnvironmentVariableW(L"OKUREAD_TEST_SOURCE_DROP_INFERENCE",L"1");auto reconstituted=run();SetEnvironmentVariableW(L"OKUREAD_TEST_SOURCE_DROP_INFERENCE",nullptr);
   require(result_hash(reconstituted)==expected && reconstituted.detector_calls==control.detector_calls && reconstituted.recognizer_calls==control.recognizer_calls,"source_mapping_without_model_entry_recomputes_current_tensor");
   SetEnvironmentVariableW(L"OKUREAD_TEST_SOURCE_MAPPING_TRUNCATE",L"1");bool bad_mapping=false;try{(void)run();}catch(...){bad_mapping=true;}SetEnvironmentVariableW(L"OKUREAD_TEST_SOURCE_MAPPING_TRUNCATE",nullptr);
   require(bad_mapping && pipeline.test_cache_entries()==0,"invalid_source_mapping_clears_request_transaction");
   auto restored=run();require(result_hash(restored)==expected && restored.detector_calls==control.detector_calls,"source_mapping_failure_recovers_cold");
  }
  if(cascade){
   SetEnvironmentVariableW(L"OKUREAD_TEST_RETRY_BATCH1",L"1");
   auto one_miss=run();require(one_miss.detector_calls>0 && one_miss.recognizer_calls>0,"retry_policy_change_rejects_prior_result");
   const auto one_hash=result_hash(one_miss);auto one_hit=run();
   require(result_hash(one_hit)==one_hash && !one_hit.detector_calls && !one_hit.recognizer_calls,"batch_one_reuse_matches_its_own_result");
   pipeline.test_cache_enabled(false);require(result_hash(run())==one_hash,"batch_one_reuse_matches_fresh_policy");pipeline.test_cache_enabled(true);
   SetEnvironmentVariableW(L"OKUREAD_TEST_RETRY_BATCH1",nullptr);pipeline.clear_verified_cache();
   auto restored_policy=run();require(result_hash(restored_policy)==expected && restored_policy.detector_calls==control.detector_calls,"default_batch_policy_restores_fresh_output");
   SetEnvironmentVariableW(L"OKUREAD_TEST_REC_UNPADDED",L"1");
   auto unpadded_miss=run();require(unpadded_miss.detector_calls>0 && unpadded_miss.recognizer_calls>0,"fixed_batch_policy_change_rejects_prior_result");
   const auto unpadded_hash=result_hash(unpadded_miss);auto unpadded_hit=run();
   require(result_hash(unpadded_hit)==unpadded_hash && !unpadded_hit.detector_calls && !unpadded_hit.recognizer_calls,"unpadded_reuse_matches_its_own_result");
   pipeline.test_cache_enabled(false);require(result_hash(run())==unpadded_hash,"unpadded_reuse_matches_fresh_policy");pipeline.test_cache_enabled(true);
   SetEnvironmentVariableW(L"OKUREAD_TEST_REC_UNPADDED",nullptr);pipeline.clear_verified_cache();
   auto restored_fixed=run();require(result_hash(restored_fixed)==expected && restored_fixed.detector_calls==control.detector_calls,"fixed_batch_policy_restores_fresh_output");
   auto alternate=original;alternate.height+=1;alternate.bytes.resize(size_t(alternate.width)*alternate.height*4,std::byte{255});alternate.bytes[0]^=std::byte{1};
   pixels=alternate;pipeline.test_cache_enabled(false);const auto other=result_hash(run());pipeline.test_cache_enabled(true);
   pixels=original;(void)run();pixels=alternate;(void)run();
   pixels=original;auto alternating_a=run();require(result_hash(alternating_a)==expected && !alternating_a.detector_calls && !alternating_a.recognizer_calls,"alternating_monitor_A_reuses_full_source");
   pixels=alternate;auto alternating_b=run();require(result_hash(alternating_b)==other && !alternating_b.detector_calls && !alternating_b.recognizer_calls,"alternating_monitor_B_reuses_different_dimensions");
   pixels=original;pipeline.clear_verified_cache();
  }
  // Independently changed input pixels at image/tile seams and within halos.
  for(auto xy:std::array<std::array<unsigned,2>,5>{{{0,0},{479,20},{480,20},{900,200},{100,100}}}){
   pixels=original;auto off=(size_t(std::min(xy[1],pixels.height-1))*pixels.width+std::min(xy[0],pixels.width-1))*4;pixels.bytes[off]^=std::byte{1};
   auto cached=run();pipeline.test_cache_enabled(false);auto fresh=run();require(result_hash(cached)==result_hash(fresh),"pixel_edit_matches_uncached_current_source");pipeline.test_cache_enabled(true);pixels=original;(void)run();
  }
  for(unsigned i=0;i<3;i++){
   pipeline.clear_verified_cache();pixels=original;auto cold=run();require(cold.detector_calls==control.detector_calls&&cold.recognizer_calls==control.recognizer_calls,"explicit_clear_same_image_cold");
   const gpu::Region mask{0,0,100,100};
   auto cached=i==0?run(std::span(&mask,1)):i==1?run({},1):run({},2,100);
   pipeline.test_cache_enabled(false);auto fresh=i==0?run(std::span(&mask,1)):i==1?run({},1):run({},2,100);
   require(result_hash(cached)==result_hash(fresh)&&cached.detector_calls==fresh.detector_calls,"privacy_scale_white_recipe_purge");pipeline.test_cache_enabled(true);
  }
  pixels=original;(void)run();pipeline.verified_cache_epoch(2);require(pipeline.test_cache_entries()==0,"monitor_session_generation_purge");auto generation_read=run();require(generation_read.detector_calls==control.detector_calls,"new_generation_cold");
  if(!cascade){
  pixels=original;(void)run();SetEnvironmentVariableW(L"OKUREAD_TEST_CACHE_TRUNCATE",L"1");bool failed=false;try{(void)run();}catch(...){failed=true;}SetEnvironmentVariableW(L"OKUREAD_TEST_CACHE_TRUNCATE",nullptr);require(failed&&pipeline.test_cache_entries()==0,"truncated_metadata_purges_transaction");auto recovered=run();require(result_hash(recovered)==expected&&recovered.detector_calls==control.detector_calls,"failure_does_not_poison_next_read");
  SetEnvironmentVariableW(L"OKUREAD_TEST_CACHE_BAD_COUNT",L"1");failed=false;try{(void)run();}catch(...){failed=true;}SetEnvironmentVariableW(L"OKUREAD_TEST_CACHE_BAD_COUNT",nullptr);require(failed&&pipeline.test_cache_entries()==0,"malformed_token_count_purges_transaction");
  }
  for(int stop:{2,4,12}){pipeline.clear_verified_cache();int calls=0;auto cancelled=run({},2,80,[&]{return ++calls>=stop;});require(cancelled.cancelled&&pipeline.test_cache_entries()==0,"cancel_during_work_purges_after_drain");auto next=run();require(result_hash(next)==expected&&next.detector_calls==control.detector_calls,"cancel_then_same_pipeline_cold");}
  // Odd dimensions and padding: preserve overlapping fixture bytes, fill new row.
  pixels=original;pixels.height+=1;pixels.bytes.resize(size_t(pixels.width)*pixels.height*4,std::byte{255});auto changed=run();pipeline.test_cache_enabled(false);auto fresh=run();require(result_hash(changed)==result_hash(fresh),"changed_dimensions_padding_exact");

  // Optional independently labelled fixture; skip cleanly when absent.
  const std::filesystem::path fixture=okuread::installation::evidence_root()/L"known/known.png";
  if(!std::filesystem::is_regular_file(fixture) || !std::filesystem::is_regular_file(fixture.parent_path()/L"known.labels"))return 0;
  pixels=private_file_pixels(fixture.c_str());const auto known=pixels;
  pipeline.test_cache_enabled(false);auto labelled=run();std::map<std::string,int> labels,observed;std::ifstream label_file(fixture.parent_path()/"known.labels");std::string label;while(label_file>>label)++labels[label];
  for(const auto& w:labelled.words)++observed[w.text];size_t expected_count{},found_count{};for(const auto& [word,n]:labels){expected_count+=n;found_count+=std::min(n,observed[word]);}
  require(expected_count==66&&found_count==66,"independent_existing_labels_66_of_66");
  const auto edit_label=[&](int x,int y,int font_height,int angle,COLORREF color){
   BITMAPINFO info{};info.bmiHeader.biSize=sizeof(BITMAPINFOHEADER);info.bmiHeader.biWidth=int(pixels.width);info.bmiHeader.biHeight=-int(pixels.height);info.bmiHeader.biPlanes=1;info.bmiHeader.biBitCount=32;info.bmiHeader.biCompression=BI_RGB;
   void* data{};HDC dc=CreateCompatibleDC(nullptr);HBITMAP bitmap=CreateDIBSection(dc,&info,DIB_RGB_COLORS,&data,nullptr,0);if(!dc||!bitmap||!data)throw std::runtime_error("Generated label fixture allocation");
   auto old=SelectObject(dc,bitmap);std::memcpy(data,pixels.bytes.data(),pixels.bytes.size());RECT rect{x-10,y-55,x+220,y+60};FillRect(dc,&rect,static_cast<HBRUSH>(GetStockObject(WHITE_BRUSH)));
   HFONT font=CreateFontW(-font_height,0,angle,angle,FW_NORMAL,FALSE,FALSE,FALSE,DEFAULT_CHARSET,OUT_DEFAULT_PRECIS,CLIP_DEFAULT_PRECIS,ANTIALIASED_QUALITY,DEFAULT_PITCH,L"Arial");auto previous=SelectObject(dc,font);SetBkMode(dc,TRANSPARENT);SetTextColor(dc,color);TextOutW(dc,x,y,L"Jupiter",7);GdiFlush();std::memcpy(pixels.bytes.data(),data,pixels.bytes.size());SelectObject(dc,previous);DeleteObject(font);SelectObject(dc,old);DeleteObject(bitmap);DeleteDC(dc);
  };
  for(int kind=0;kind<4;kind++){
   pixels=known;pipeline.test_cache_enabled(true);(void)run();edit_label(kind==3?420:40,150,kind==1?14:24,kind==2?150:0,kind==0?RGB(160,160,160):RGB(0,0,0));
   auto reused=run();pipeline.test_cache_enabled(false);auto current=run();require(result_hash(reused)==result_hash(current),"changed_label_lowcontrast_small_rotated_seam_exact_control");
   require(std::any_of(current.words.begin(),current.words.end(),[](const Word& w){return w.text=="Jupiter";}),"independent_changed_label_semantic_oracle");
  }
  // Entire current supplied tensor content changed; still use full coverage.
  pixels=known;pipeline.test_cache_enabled(true);(void)run();for(size_t i=0;i<pixels.bytes.size();i++)if(i%4!=3)pixels.bytes[i]^=std::byte{255};auto whole=run();pipeline.test_cache_enabled(false);auto whole_control=run();require(result_hash(whole)==result_hash(whole_control),"wholly_changed_source_exact_control");
  std::puts("{\"event\":\"cache_tests_complete\",\"passed\":true}");return 0;
 }catch(const std::exception& e){std::fprintf(stderr,"{\"event\":\"cache_test_failure\",\"reason\":\"%s\"}\n",e.what());return 1;}
}
