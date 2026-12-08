#include "gpu_copy.hpp"
#include <chrono>
#include <iostream>
#include <stdexcept>

namespace {
using Clock=std::chrono::steady_clock;
double elapsed(Clock::time_point start) { return std::chrono::duration<double,std::milli>(Clock::now()-start).count(); }
[[noreturn]] void retire(HRESULT error,const char* operation) {
    std::cerr << "{\"event\":\"gpu_copy_quarantine\",\"operation\":\"" << operation << "\",\"hresult\":" << error << "}\n" << std::flush;
    ExitProcess(3);
}
}
GpuCopyProbe::GpuCopyProbe(ID3D11Device* device,bool report):report_(report) {
    device_.copy_from(device);device_->GetImmediateContext(context_.put());context4_=context_.as<ID3D11DeviceContext4>();
    auto device5=device_.as<ID3D11Device5>();
    winrt::check_hresult(device5->CreateFence(0,D3D11_FENCE_FLAG_NONE,__uuidof(ID3D11Fence),fence_.put_void()));
    event_.attach(CreateEventW(nullptr,FALSE,FALSE,nullptr));winrt::check_bool(static_cast<bool>(event_));
    D3D11_QUERY_DESC query{};query.Query=D3D11_QUERY_TIMESTAMP_DISJOINT;
    winrt::check_hresult(device_->CreateQuery(&query,disjoint_.put()));query.Query=D3D11_QUERY_TIMESTAMP;
    winrt::check_hresult(device_->CreateQuery(&query,begin_.put()));winrt::check_hresult(device_->CreateQuery(&query,end_.put()));
}
GpuCopyProbe::~GpuCopyProbe() { if(pending_)(void)wait(); }
void GpuCopyProbe::prepare(const D3D11_TEXTURE2D_DESC& desc) {
    if(pending_)throw std::logic_error("A pending GPU copy cannot be overwritten or resized.");
    if(!desc.Width || !desc.Height || desc.SampleDesc.Count!=1 || desc.MipLevels!=1 || desc.ArraySize!=1 ||
        (desc.Format!=DXGI_FORMAT_B8G8R8A8_UNORM && desc.Format!=DXGI_FORMAT_R16G16B16A16_FLOAT))
        throw std::runtime_error("Unsupported GPU-copy source; no CPU fallback.");
    timing_={};
    timing_.bytes=static_cast<std::uint64_t>(desc.Width)*desc.Height*(desc.Format==DXGI_FORMAT_B8G8R8A8_UNORM?4U:8U);
    if(!texture_ || target_.Width!=desc.Width || target_.Height!=desc.Height || target_.Format!=desc.Format) {
        const auto allocationStart=Clock::now();
        target_=desc;target_.Usage=D3D11_USAGE_DEFAULT;target_.CPUAccessFlags=0;target_.MiscFlags=0;
        target_.BindFlags=D3D11_BIND_SHADER_RESOURCE|D3D11_BIND_RENDER_TARGET;
        texture_=nullptr;winrt::check_hresult(device_->CreateTexture2D(&target_,nullptr,texture_.put()));
        timing_.allocation_ms=elapsed(allocationStart);
    }
}
void GpuCopyProbe::submit(ID3D11Texture2D* source,bool fixtureMutexHeld) {
    if(!source)throw std::invalid_argument("Missing GPU-copy source.");
    D3D11_TEXTURE2D_DESC desc{};source->GetDesc(&desc);
    winrt::com_ptr<ID3D11Device> owner;source->GetDevice(owner.put());
    if(owner.get()!=device_.get())throw std::runtime_error("GPU-copy source belongs to another device.");
    if((desc.MiscFlags&D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX) && !fixtureMutexHeld)
        throw std::runtime_error("GPU copy refuses an unknown producer mutex key.");
    prepare(desc);
    if(value_>=UINT64_MAX-1)throw std::overflow_error("GPU-copy fence exhausted.");
    source_.copy_from(source);submitted_=Clock::now();
    winrt::check_bool(ResetEvent(event_.get()));
    context_->Begin(disjoint_.get());context_->End(begin_.get());
    context_->CopyResource(texture_.get(),source);
    context_->End(end_.get());context_->End(disjoint_.get());
    auto status=context4_->Signal(fence_.get(),++value_);if(FAILED(status))retire(status,"signal_copy_completion");
    status=fence_->SetEventOnCompletion(value_,event_.get());if(FAILED(status))retire(status,"arm_copy_completion");
    pending_=true;context_->Flush();
}
std::optional<GpuCopyTiming> GpuCopyProbe::poll() {
    if(!pending_)throw std::logic_error("No pending GPU-copy receipt.");
    const auto receipt=fence_->GetCompletedValue();
    if(receipt==UINT64_MAX)retire(DXGI_ERROR_DEVICE_REMOVED,"copy_completion_receipt");
    if(receipt<value_)return std::nullopt;
    timing_.completion_ms=elapsed(submitted_);
    D3D11_QUERY_DATA_TIMESTAMP_DISJOINT timing{};UINT64 begin=0,end=0;
    auto query=[&](ID3D11Query* item,void* data,UINT bytes) {
        const auto ready=context_->GetData(item,data,bytes,D3D11_ASYNC_GETDATA_DONOTFLUSH);
        if(FAILED(ready))retire(ready,"copy_timestamp_query");
        return ready==S_OK;
    };
    timing_.timestamp_valid=query(disjoint_.get(),&timing,sizeof(timing)) && query(begin_.get(),&begin,sizeof(begin)) &&
        query(end_.get(),&end,sizeof(end)) && !timing.Disjoint && timing.Frequency && end>=begin;
    if(timing_.timestamp_valid)timing_.gpu_ms=1000.0*static_cast<double>(end-begin)/static_cast<double>(timing.Frequency);
    source_=nullptr;pending_=false;
    if(report_) {
    std::cout << "{\"event\":\"gpu_resident_copy\",\"width\":" << target_.Width << ",\"height\":" << target_.Height
        << ",\"format\":" << target_.Format << ",\"frame_gpu_copy_bytes\":" << timing_.bytes << ",\"cpu_image_bytes\":0"
        << ",\"allocation_ms\":" << timing_.allocation_ms << ",\"gpu_timestamp_valid\":" << (timing_.timestamp_valid?"true":"false")
        << ",\"gpu_copy_ms\":";
    if(timing_.timestamp_valid)std::cout << timing_.gpu_ms;else std::cout << "null";
    std::cout << ",\"copy_completion_ms\":" << timing_.completion_ms << ",\"copy_completed\":true,\"gpu_zero_copy_claim\":false}\n" << std::flush;
    }
    return timing_;
}
GpuCopyTiming GpuCopyProbe::wait() {
    const auto deadline=Clock::now()+std::chrono::seconds(5);
    for(;;) {
        if(auto done=poll())return *done;
        const auto remaining=std::chrono::ceil<std::chrono::milliseconds>(deadline-Clock::now()).count();
        if(remaining<=0)retire(DXGI_ERROR_WAIT_TIMEOUT,"copy_completion_timeout");
        const auto wake=WaitForSingleObject(event_.get(),static_cast<DWORD>(remaining));
        if(wake==WAIT_FAILED)retire(HRESULT_FROM_WIN32(GetLastError()),"copy_completion_wait");
        // Event delivery may lag a previously polled receipt. Always compare
        // the slot's actual fence value, including after a wake or timeout.
    }
}
GpuCopyTiming GpuCopyProbe::copy(ID3D11Texture2D* source,bool fixtureMutexHeld) {
    submit(source,fixtureMutexHeld);return wait();
}
