#include "owned_frame.hpp"
#include "isolated_desktop.hpp"
#include "reader_gate.hpp"
#include "gpu_copy.hpp"
#include <okuread/analysis/color.hpp>
#include <cuda_d3d11_interop.h>
#include <dxgi1_2.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <thread>
#include <vector>

namespace {
using namespace okuread::prototype;
using winrt::com_ptr;
unsigned assertions{};
void require(bool value,const char* message){++assertions;if(!value)throw std::runtime_error(message);}
template<class Action> bool refused(Action action){try{action();}catch(const std::logic_error&){return true;}return false;}
struct Source {com_ptr<ID3D11Texture2D> texture;okuread::color::Bgra color;};
Source source(ID3D11Device* device,unsigned width,unsigned height,bool fp16,unsigned generation=0,bool keyed=false) {
    D3D11_TEXTURE2D_DESC desc{};desc.Width=width;desc.Height=height;desc.MipLevels=1;desc.ArraySize=1;desc.SampleDesc.Count=1;
    desc.Format=fp16?DXGI_FORMAT_R16G16B16A16_FLOAT:DXGI_FORMAT_B8G8R8A8_UNORM;desc.Usage=D3D11_USAGE_DEFAULT;
    desc.BindFlags=D3D11_BIND_SHADER_RESOURCE|D3D11_BIND_RENDER_TARGET;
    if(keyed)desc.MiscFlags=D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX;
    const auto pixels=std::size_t(width)*height;Source result;
    std::vector<std::uint32_t> bytes;std::vector<std::uint64_t> linear;
    D3D11_SUBRESOURCE_DATA data{};
    if(fp16){
        const bool odd=generation%2!=0;
        linear.assign(pixels,odd?0x3c003c0034003800ULL:0x3c00340038003c00ULL);
        result.color=okuread::color::canonical_scrgb(odd?okuread::color::Linear{.5F,.25F,1,1}:okuread::color::Linear{1,.5F,.25F,1},{});
        data.pSysMem=linear.data();data.SysMemPitch=width*8;
    }else{
        const auto r=static_cast<unsigned char>(18+generation%4*39),g=static_cast<unsigned char>(52+generation%4*23),b=static_cast<unsigned char>(86+generation%4*17);
        bytes.assign(pixels,0xff000000U|(unsigned(r)<<16)|(unsigned(g)<<8)|b);result.color={b,g,r,255};
        data.pSysMem=bytes.data();data.SysMemPitch=width*4;
    }
    winrt::check_hresult(device->CreateTexture2D(&desc,&data,result.texture.put()));return result;
}
com_ptr<ID3D11Device> d3d_device() {
    com_ptr<IDXGIFactory1> factory;winrt::check_hresult(CreateDXGIFactory1(__uuidof(IDXGIFactory1),factory.put_void()));
    for(unsigned i=0;;++i){
        com_ptr<IDXGIAdapter1> adapter;if(factory->EnumAdapters1(i,adapter.put())==DXGI_ERROR_NOT_FOUND)break;
        int device{};if(cudaD3D11GetDevice(&device,adapter.get())!=cudaSuccess){(void)cudaGetLastError();continue;}if(device!=0)continue;
        com_ptr<ID3D11Device> result;winrt::check_hresult(D3D11CreateDevice(adapter.get(),D3D_DRIVER_TYPE_UNKNOWN,nullptr,D3D11_CREATE_DEVICE_BGRA_SUPPORT,
            nullptr,0,D3D11_SDK_VERSION,result.put(),nullptr,nullptr));return result;
    }
    throw std::runtime_error("No generated D3D11/CUDA device.");
}
struct PixelOracle {
    DeviceBuffer<float> tensor;HostBuffer<float> observed;
    bool matches(gpu::Image view,Stream& stream,okuread::color::Bgra color,bool corners=true) {
        constexpr int width=64,height=32;constexpr size_t count=3*width*height;
        const int rw=std::min(view.width,width),rh=std::min(view.height,height);
        for(unsigned corner=0;corner<(corners?4U:1U);++corner){
        const int left=(corner&1)?view.width-rw:0,top=(corner&2)?view.height-rh:0;
        gpu::Normalize(view,{{left,top,rw,rh},1},tensor.reserve(count),width,height,stream.get());
        check(cudaGetLastError(),"owned_slot_fixture_normalize");
        check(cudaMemcpyAsync(observed.reserve(count),tensor.get(),count*sizeof(float),cudaMemcpyDeviceToHost,stream.get()),"owned_slot_fixture_tensor");stream.wait();
        const float means[]{.485F,.456F,.406F},dev[]{.229F,.224F,.225F},values[]{float(color.b),float(color.g),float(color.r)};
        for(int c=0;c<3;++c)for(int y=0;y<height;++y)for(int x=0;x<width;++x){
            const auto pixel=x<rw && y<rh?values[c]:255.0F;
            if(std::abs(observed.get()[c*width*height+y*width+x]-(pixel/255-means[c])/dev[c])>1e-5F)return false;
        }
        }
        return true;
    }
};
void contracts(ID3D11Device* device,Stream& stream) {
    PixelOracle oracle;OwnedCopySlot slot(device,0,128ULL*1024*1024);
    require(refused([&]{(void)slot.open(stream.get(),false,80);}),"An empty slot opened.");
    require(refused([&]{slot.discard();}),"An empty slot discarded.");
    std::uint64_t expected_registrations{};
    for(const auto dimensions:{std::pair{37U,23U},std::pair{257U,131U},std::pair{131U,257U}})for(bool fp16:{false,true}){
        auto original=source(device,dimensions.first,dimensions.second,fp16);
        auto changed=source(device,dimensions.first,dimensions.second,fp16,1);
        slot.copy(original.texture.get());++expected_registrations;
        require(!slot.available() && slot.registrations()==expected_registrations,"Shape or format registration count differs.");
        require(refused([&]{slot.copy(changed.texture.get());}),"An unread copy was overwritten.");
        require(refused([&]{(void)slot.open(stream.get(),!fp16,80);}),"Mismatched image format was accepted.");
        require(refused([&]{(void)slot.open(stream.get(),fp16,0);}),"Invalid white metadata was accepted.");
        // The generated producer reuses its own source after the copy receipt.
        // Only an application-owned allocation may still be read now.
        com_ptr<ID3D11DeviceContext> context;device->GetImmediateContext(context.put());context->CopyResource(original.texture.get(),changed.texture.get());context->Flush();
        auto frame=slot.open(stream.get(),fp16,80);
        require(!slot.available() && frame->view().width==int(dimensions.first) && frame->view().height==int(dimensions.second),"Lease shape differs.");
        require(refused([&]{slot.copy(changed.texture.get());}),"An active reader's image was overwritten.");
        require(refused([&]{slot.discard();}),"An active reader lease was discarded.");
        require(refused([&]{(void)slot.open(stream.get(),fp16,80);}),"Two frames shared one mapped lease.");
        require(oracle.matches(frame->view(),stream,original.color),"Source reuse changed the owned snapshot.");
        require(!oracle.matches(frame->view(),stream,changed.color),"Wrong-pixel negative control did not fail.");
        frame.reset();require(slot.available(),"Completed unmap did not release the slot.");
        for(unsigned iteration=0;iteration<12;++iteration){
            slot.copy(original.texture.get());frame=slot.open(stream.get(),fp16,80);
            require(oracle.matches(frame->view(),stream,changed.color),"A reused registration retained stale pixels.");
            frame.reset();require(slot.registrations()==expected_registrations,"Warm copy registered again.");
        }
        slot.copy(changed.texture.get());slot.discard();require(slot.available(),"Cancelled copied image was retained.");
        require(refused([&]{(void)slot.open(stream.get(),fp16,80);}),"A discarded generation opened.");
        require(slot.logical_bytes()==std::uint64_t(dimensions.first)*dimensions.second*(fp16?8U:4U),"Logical image budget differs.");
        require(slot.observed_resident_bytes()>=slot.logical_bytes(),"Observed residency omitted image bytes.");
    }
    auto ordinary=source(device,37,23,false);auto foreign_device=d3d_device();auto foreign=source(foreign_device.get(),37,23,false);
    require(refused([&]{slot.copy(foreign.texture.get());}),"A foreign D3D11 device was accepted.");
    auto keyed=source(device,37,23,false,0,true);
    require(refused([&]{slot.copy(keyed.texture.get());}),"An unknown producer mutex was accepted.");
    OwnedCopySlot limited(device,0,1);
    require(refused([&]{limited.copy(ordinary.texture.get());}) && !limited.logical_bytes(),"An over-budget allocation was admitted.");
    auto holder=std::make_unique<OwnedCopySlot>(device,0,4096);holder->copy(ordinary.texture.get());auto leased=holder->open(stream.get(),false,80);
    holder.reset();require(oracle.matches(leased->view(),stream,ordinary.color),"Destroying the cache invalidated a live lease.");leased.reset();

    // A second real GPU reader is held behind a documented external fence.
    // Its event joins the owner's stream before the lease can be retired.
    slot.copy(ordinary.texture.get());leased=slot.open(stream.get(),false,80);Stream second;
    ProbeReaderGate gate(ordinary.texture.get());gate.enqueue_wait(second.get());
    DeviceBuffer<float> tensor;gpu::Normalize(leased->view(),{{0,0,37,23},1},tensor.reserve(3*64*32),64,32,second.get());
    cudaEvent_t done{};check(cudaEventCreateWithFlags(&done,cudaEventDisableTiming),"owned_slot_join_fixture_event");
    check(cudaEventRecord(done,second.get()),"owned_slot_second_reader_done");check(cudaStreamWaitEvent(stream.get(),done,0),"owned_slot_closed_reader_set");
    std::thread release([&]{Sleep(60);gate.release();});const auto start=std::chrono::steady_clock::now();leased.reset();
    const auto waited=elapsed_ms(start);release.join();second.wait();gate.finish_after_join();check(cudaEventDestroy(done),"owned_slot_join_fixture_destroy");
    require(waited>=20 && slot.available(),"Unmap did not wait for the joined delayed reader.");
    slot.copy(ordinary.texture.get());leased=slot.open(stream.get(),false,80);require(oracle.matches(leased->view(),stream,ordinary.color),"Post-cancellation slot reuse failed.");leased.reset();
    std::cout<<"{\"event\":\"owned_slot_contracts\",\"passed\":true,\"assertions\":"<<assertions<<",\"joined_reader_wait_ms\":"<<waited
        <<",\"capture_used\":false,\"cpu_capture_image_bytes\":0,\"numeric_tensor_readback_bytes_per_full_oracle\":"<<4*3*64*32*sizeof(float)<<"}\n";
}
void benchmark(ID3D11Device* device,Stream& stream) {
    for(const auto shape:{std::array<unsigned,3>{5120,1440,0},std::array<unsigned,3>{3840,2160,1},std::array<unsigned,3>{1440,2560,0}}){
        const auto width=shape[0],height=shape[1];const bool fp16=shape[2]!=0;
        auto generated=source(device,width,height,fp16);PixelOracle oracle;std::unique_ptr<OwnedCopySlot> resident;
        size_t total{};
        for(unsigned iteration=0;iteration<13;++iteration)for(unsigned order=0;order<2;++order){
            const bool reuse=(iteration%2==0?order:1-order)!=0;const auto started=std::chrono::steady_clock::now();
            std::unique_ptr<GpuCopyProbe> fresh;std::unique_ptr<OwnedFrame> frame;std::uint64_t registration_count{};
            if(reuse && !resident)resident=std::make_unique<OwnedCopySlot>(device,0,128ULL*1024*1024);
            if(reuse){resident->copy(generated.texture.get());frame=resident->open(stream.get(),fp16,80);registration_count=resident->registrations();}
            else{
                // Original capture sequence, without the candidate's new
                // memory-accounting calls or slot validation in the control.
                fresh=std::make_unique<GpuCopyProbe>(device,false);const auto receipt=fresh->copy(generated.texture.get());
                com_ptr<ID3D11Texture2D> image;image.copy_from(fresh->texture());frame=std::make_unique<OwnedFrame>(std::move(image),stream.get(),fp16,80.0F);
                frame->copy_receipt_ms=receipt.completion_ms;frame->copy_gpu_ms=receipt.gpu_ms;registration_count=1;
            }
            require(oracle.matches(frame->view(),stream,generated.color,false),"Benchmark output differs from generated pixels.");
            const auto receipt_ms=frame->copy_receipt_ms,copy_ms=frame->copy_gpu_ms;
            frame.reset();fresh.reset();const auto wall=elapsed_ms(started);
            std::cout<<"{\"event\":\"owned_slot_timing\",\"reuse\":"<<(reuse?"true":"false")<<",\"iteration\":"<<iteration
                <<",\"width\":"<<width<<",\"height\":"<<height<<",\"fp16\":"<<(fp16?"true":"false")<<",\"elapsed_ms\":"<<wall
                <<",\"copy_receipt_ms\":"<<receipt_ms<<",\"copy_gpu_ms\":"<<copy_ms<<",\"registration_count\":"<<registration_count
                <<",\"includes_frame_unmap\":true,\"fresh_includes_cache_teardown\":true,\"fresh_control\":\"legacy_capture_sequence\",\"includes_ocr\":false}\n";
        }
        const auto observed=resident->observed_resident_bytes();const auto teardown=std::chrono::steady_clock::now();resident.reset();const auto teardown_ms=elapsed_ms(teardown);
        // Separate retention/release observation: no fresh-control allocations
        // are interleaved inside these three memory queries.
        size_t memory_before{},memory_after{},memory_released{};check(cudaMemGetInfo(&memory_before,&total),"owned_slot_memory_before");
        resident=std::make_unique<OwnedCopySlot>(device,0,128ULL*1024*1024);resident->copy(generated.texture.get());resident->discard();
        check(cudaMemGetInfo(&memory_after,&total),"owned_slot_memory_retained");resident.reset();
        check(cudaDeviceSynchronize(),"owned_slot_memory_release_sync");check(cudaMemGetInfo(&memory_released,&total),"owned_slot_memory_released");
        std::cout<<"{\"event\":\"owned_slot_memory\",\"width\":"<<width<<",\"height\":"<<height<<",\"fp16\":"<<(fp16?"true":"false")
            <<",\"logical_image_bytes\":"<<std::uint64_t(width)*height*(fp16?8U:4U)<<",\"cuda_free_delta_bytes\":"<<(memory_before>memory_after?memory_before-memory_after:0)
            <<",\"observed_resident_bytes\":"<<observed<<",\"cuda_retained_delta_after_release_bytes\":"<<(memory_before>memory_released?memory_before-memory_released:0)
            <<",\"final_cache_teardown_ms\":"<<teardown_ms<<",\"actual_wgc_qualified\":false}\n";
    }
}
}
int main() {
    if(!okuread::prototype::on_isolated_test_desktop())return 77;
    try{
        winrt::init_apartment(winrt::apartment_type::multi_threaded);select_device(0);auto device=d3d_device();Stream stream;
        contracts(device.get(),stream);benchmark(device.get(),stream);
        std::cout<<"{\"event\":\"owned_slot_result\",\"passed\":true,\"assertions\":"<<assertions<<",\"actual_wgc_qualified\":false}\n";return 0;
    }catch(const winrt::hresult_error& e){std::cerr<<"{\"event\":\"owned_slot_failed\",\"hresult\":"<<e.code().value<<"}\n";return 1;}
    catch(const std::exception& e){std::cerr<<"Owned slot fixture: "<<e.what()<<'\n';return 1;}
}
