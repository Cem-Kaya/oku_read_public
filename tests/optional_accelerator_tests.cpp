#include "pipeline.hpp"
#include "isolated_desktop.hpp"
#include <cstdio>
#include <atomic>
#include <winrt/base.h>
#include <wincodec.h>
#include "verified_cache_pixels.hpp"
using namespace okuread::prototype;
int wmain(int argc,wchar_t** argv){
 if(!on_isolated_test_desktop())return 77;
 if(argc!=4)return 2;
 try{
  winrt::init_apartment(winrt::apartment_type::multi_threaded);select_device(0);
  { const bool old=optional_model_allocation;optional_model_allocation=true;bool refused{};
    try{check(cudaErrorMemoryAllocation,"injected_optional_allocation_refusal");}catch(const std::bad_alloc&){refused=true;}
    optional_model_allocation=old;if(!refused)return 8;
  }
  const unsigned expected=std::stoul(argv[2]);const bool cancellation=std::wstring_view(argv[3])==L"cancel";
  size_t initial_free{},total{};check(cudaMemGetInfo(&initial_free,&total),"test_residency_before");
  std::atomic_uint ready{},optional_polls{};bool cancelled{};
  const Cancel cancel=[&]{return cancellation && ready>=2 && ++optional_polls>=3;};
  const EnginePreparation preparation=[&](bool,PreparationPhase p){if(p==PreparationPhase::ready){const auto component=++ready;size_t free{},total{};check(cudaMemGetInfo(&free,&total),"test_residency_checkpoint");std::printf("{\"event\":\"resident_checkpoint\",\"component\":%u,\"observed_bytes\":%zu}\n",component,initial_free>free?initial_free-free:0);}};
  try{
   // Exercise both optional admission boundaries below the worker's 512 MiB floor.
   const std::wstring_view mode=argv[3];
   // "wake-load" switches the clock request off, so the scratch load is tested on every machine.
   const bool wake=mode==L"wake" || mode==L"wake-load";bool clocked{};
   if(mode==L"wake-load" && !SetEnvironmentVariableW(L"OKUREAD_TEST_CLOCK_REQUEST_OFF",L"1"))return 2;
   const size_t budget_mib=mode==L"budget"?400:mode==L"budget-fit"?472:1536;
   Pipeline pipeline(argv[1],0,[](const std::string&){},nullptr,StreamPriority::normal,cancel,false,false,preparation,
                     budget_mib*1024*1024);
   if(cancellation || pipeline.accelerator_count()!=expected || ready!=4)return 3;
   {
    const auto pixels=private_file_pixels(L"Z:/Projects/OkuRead/local-work-data/evidence/fivefold-ce3f283d66204d13b5aabde6640d9e03/astra-tactics/known.png");
    cudaArray_t array{};cudaSurfaceObject_t surface{};
    struct Release {Pipeline& p;cudaArray_t& a;cudaSurfaceObject_t& s;~Release(){p.wait();if(s)cudaDestroySurfaceObject(s);if(a)cudaFreeArray(a);}} release{pipeline,array,surface};
    cudaChannelFormatDesc format{8,8,8,8,cudaChannelFormatKindUnsigned};
    check(cudaMallocArray(&array,&format,pixels.width,pixels.height,cudaArraySurfaceLoadStore),"optional_fixture_array");
    check(cudaMemcpy2DToArrayAsync(array,0,0,pixels.bytes.data(),pixels.width*4,pixels.width*4,pixels.height,cudaMemcpyHostToDevice,pipeline.stream()),"optional_fixture_upload");
    cudaResourceDesc resource{};resource.resType=cudaResourceTypeArray;resource.res.array.array=array;
    check(cudaCreateSurfaceObject(&surface,&resource),"optional_fixture_surface");
    // Before its first analysis a pipeline always runs the scratch load at a hint,
    // also with the clock request ready: that load absorbs the slower first inference.
    const auto settled=[&](auto&& reached){for(unsigned i=0;i<3000 && !reached(pipeline.test_clock_request());++i)Sleep(1);return pipeline.test_clock_request();};
    if(wake){
     if(pipeline.test_clock_request().requested || pipeline.test_clock_request().active)return 11;
     // The preparation waits for its quiet time, so a request that follows the
     // model load at once does not run beside the creation of the private device.
     const auto asked=std::chrono::steady_clock::now();Pipeline::prepare_wake(0);
     const auto prepared=settled([](const ClockRequestState& s){return s.setup_status<=0;});
     if(prepared.setup_status==0 && elapsed_ms(asked)<ClockRequest::quiet_ms)return 11;
     if(prepared.setup_status>0 || prepared.requested || prepared.applied || prepared.active || (mode==L"wake-load" && prepared.setup_status==0))return 11;
     clocked=prepared.setup_status==0;
     unsigned first_polls{};pipeline.request_wake([&]{return ++first_polls>=3;});pipeline.wait();
     const auto first=settled([&](const ClockRequestState& s){return s.setup_status<0 || s.active || !clocked;});
     if(first_polls<3 || first.requested!=(clocked?1U:0U) || first.applied!=first.requested || first.active!=clocked)return 14;
    }
    if(mode==L"wake-defer"){
     // A hint that arrives before the interface exists starts its preparation, but the
     // private device is not created while that read is in flight, also past the quiet time.
     unsigned polls{};pipeline.request_wake([&]{return ++polls>=3;});pipeline.wait();
     Sleep(ClockRequest::quiet_ms+150);const auto held=pipeline.test_clock_request();
     if(polls<3 || held.setup_status!=1 || held.requested!=1 || held.applied || held.active)return 16;
    }
    const auto result=pipeline.analyze({surface,int(pixels.width),int(pixels.height),0,80,nullptr,0},{},2,[]{return false;},[](const std::string&){});
    if(!result.complete || result.cancelled || result.words.size()<66)return 9;
    if(mode==L"wake-defer"){
     // The end of that analysis lets the preparation run. The request of that read ended
     // with it and is never applied.
     const auto after=settled([](const ClockRequestState& s){return s.setup_status<=0;});
     if(after.setup_status>0 || after.applied || after.active || after.expired)return 16;
     std::printf("{\"event\":\"clock_request_deferred\",\"setup_status\":%d,\"setup_ms\":%.3f,\"requested\":%u,\"applied\":%u}\n",after.setup_status,after.setup_ms,after.requested,after.applied);
    }
    if(wake){
     // The first analysis released the request of the hint above. From here on a hint
     // with the clock request ready runs no scratch inference; without the request
     // the scratch load runs exactly as before and no clock request is ever set.
     const auto base=settled([](const ClockRequestState& s){return !s.active;});
     if(base.active || base.released!=base.applied || base.expired)return 12;
     unsigned hint_polls{};pipeline.request_wake([&]{return ++hint_polls>=3;});pipeline.wait();
     const auto hinted=settled([&](const ClockRequestState& s){return s.setup_status<0 || s.active || !clocked;});
     if(clocked?(hint_polls!=0 || hinted.requested!=2 || hinted.applied!=2 || !hinted.active):(hint_polls<3 || hinted.requested || hinted.applied || hinted.active))return 11;
     const auto again=pipeline.analyze({surface,int(pixels.width),int(pixels.height),0,80,nullptr,0},{},2,[]{return false;},[](const std::string&){});
     if(!again.complete || again.cancelled || again.words.size()!=result.words.size())return 9;
     const auto released=settled([](const ClockRequestState& s){return !s.active;});
     if(released.active || released.released!=released.applied || released.expired)return 12;
     std::printf("{\"event\":\"clock_request\",\"setup_status\":%d,\"setup_ms\":%.3f,\"on_ms\":%.3f,\"off_ms\":%.3f,\"applied\":%u,\"released\":%u}\n",released.setup_status,released.setup_ms,released.last_on_ms,released.last_off_ms,released.applied,released.released);
    }
   }
   size_t warm_free{},warm_total{};check(cudaMemGetInfo(&warm_free,&warm_total),"test_residency_after_inference");
   std::printf("{\"event\":\"resident_after_inference\",\"observed_bytes\":%zu,\"graph_reserved_bytes\":%zu}\n",initial_free>warm_free?initial_free-warm_free:0,pipeline.replay_reservation_bytes());
   if(wake){
    const auto idle=pipeline.test_wait_count();Sleep(100);if(pipeline.test_wait_count()!=idle)return 5;
    unsigned polls{};const auto began=std::chrono::steady_clock::now();pipeline.request_wake([&]{return ++polls>=3;});
    if(clocked?(polls!=0 || elapsed_ms(began)>200):(polls<3 || elapsed_ms(began)>1500))return 6;
    // No analysis follows these hints. The scratch load stops at its 1000 ms bound,
    // and a second hint cannot extend the original clock request.
    if(clocked)Sleep(650);
    const auto bound=std::chrono::steady_clock::now();pipeline.request_wake([]{return false;});
    if(clocked?elapsed_ms(bound)>200:(elapsed_ms(bound)<1000 || elapsed_ms(bound)>1600))return 10;
    ClockRequestState clock;for(unsigned i=0;i<1600;++i){clock=pipeline.test_clock_request();if(!clocked || (!clock.active && clock.expired))break;Sleep(1);}
    if(clocked?(clock.active || clock.expired!=1 || clock.applied!=3 || clock.released!=3 || elapsed_ms(began)<950 || elapsed_ms(began)>1450):(clock.active || clock.applied || clock.requested))return 13;
    std::printf("{\"event\":\"clock_request_bound\",\"setup_status\":%d,\"requested\":%u,\"applied\":%u,\"released\":%u,\"expired\":%u,\"after_hint_ms\":%.1f}\n",clock.setup_status,clock.requested,clock.applied,clock.released,clock.expired,elapsed_ms(clocked?began:bound));
    pipeline.wait();const auto stopped=pipeline.test_wait_count();Sleep(100);if(pipeline.test_wait_count()!=stopped)return 7;
   }
  }catch(const std::exception&){if(!cancel())throw;cancelled=true;}
  // The clock request belongs to the device and outlives the pipeline. A hint that
  // finds no models on the GPU posts it without waiting; with no analysis the bound
  // withdraws it. With the request switched off that hint does nothing.
  if(const std::wstring_view mode=argv[3];mode==L"wake" || mode==L"wake-load"){
   const auto kept=Pipeline::test_device_clock_request(0);auto clock=kept;
   const auto hinted=std::chrono::steady_clock::now();Pipeline::request_wake_without_models();
   if(elapsed_ms(hinted)>200)return 15;
   if(kept.setup_status==0){
    for(unsigned i=0;i<3000 && !clock.active;++i){Sleep(1);clock=Pipeline::test_device_clock_request(0);}
    if(!clock.active || clock.requested!=kept.requested+1 || clock.applied!=kept.applied+1)return 15;
    for(unsigned i=0;i<1600 && (clock.active || clock.expired==kept.expired);++i){Sleep(1);clock=Pipeline::test_device_clock_request(0);}
    if(clock.active || clock.expired!=kept.expired+1 || clock.released!=clock.applied || elapsed_ms(hinted)<950 || elapsed_ms(hinted)>1450)return 15;
   }else{
    Sleep(50);clock=Pipeline::test_device_clock_request(0);
    if(mode==L"wake-load" && kept.setup_status>=0)return 15;
    if(clock.active || clock.requested!=kept.requested || clock.applied!=kept.applied)return 15;
   }
   std::printf("{\"event\":\"clock_request_without_models\",\"setup_status\":%d,\"requested\":%u,\"applied\":%u,\"released\":%u,\"expired\":%u,\"after_hint_ms\":%.1f}\n",clock.setup_status,clock.requested-kept.requested,clock.applied-kept.applied,clock.released-kept.released,clock.expired-kept.expired,elapsed_ms(hinted));
  }
  if(cancellation && (!cancelled || optional_polls<3))return 4;
  std::printf("{\"event\":\"optional_accelerators\",\"passed\":true,\"expected\":%u,\"cancelled\":%s,\"ready\":%u}\n",expected,cancelled?"true":"false",ready.load());return 0;
 }catch(const std::exception&){return 1;}
}
