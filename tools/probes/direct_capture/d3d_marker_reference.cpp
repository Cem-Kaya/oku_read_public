#include "d3d_marker_reference.hpp"
#include <d3dcompiler.h>
#include <array>
#include <chrono>
#include <cstring>
#include <iostream>
#include <stdexcept>

namespace {
using Clock=std::chrono::steady_clock;
double elapsed(Clock::time_point start) { return std::chrono::duration<double,std::milli>(Clock::now()-start).count(); }

// A separately implemented HLSL sampler is checked against analytic fixtures.
// Reduction limits global atomics to one set per group instead of per pixel.
constexpr char source[]=R"hlsl(
Texture2D<float4> Captured : register(t0);
RWByteAddressBuffer Counters : register(u0);
cbuffer Parameters : register(b0) { uint Width,Height,Generation,Reserved; }
groupshared uint Samples[256];
groupshared uint Mismatches[256];
groupshared uint4 Bounds[256];
groupshared uint Sums[256];
groupshared uint Weighted[256];

[numthreads(16,16,1)]
void CSMain(uint3 pixel : SV_DispatchThreadID,uint lane : SV_GroupIndex) {
    uint sampleCount=0,errorCount=0;
    uint value=0,weighted=0;
    uint4 bounds=uint4(0xffffffffU,0xffffffffU,0,0);
    if(pixel.x<Width && pixel.y<Height) {
        int3 actual=int3(floor(Captured.Load(int3(pixel.xy,0)).rgb*255.0f+0.5f));
        value=uint(actual.b+3*actual.g+5*actual.r+7*255);
        weighted=value*(pixel.y*Width+pixel.x+1);
        uint ch=max(Height/16,1U),cw=min(ch*6,Width);
        bool control=pixel.x>=(Width-cw)/2 && pixel.x<(Width+cw)/2 &&
            pixel.y>=(Height-ch)/2 && pixel.y<(Height+ch)/2;
        if(!control) {
            sampleCount=1;
            uint checker=((pixel.x/3)^(pixel.y/5))&1U;
            int3 expected=int3((pixel.x/23+pixel.y/29+Generation*59+checker*89)&255U,
                (pixel.y/19+Generation*47+checker*43)&255U,(pixel.x/17+Generation*31+checker*67)&255U);
            if(any(abs(actual-expected)>2)) {
                errorCount=1;bounds=uint4(pixel.xy,pixel.xy+1);
            }
        }
    }
    Samples[lane]=sampleCount;Mismatches[lane]=errorCount;Bounds[lane]=bounds;
    Sums[lane]=value;Weighted[lane]=weighted;
    GroupMemoryBarrierWithGroupSync();
    [unroll] for(uint stride=128;stride>0;stride/=2) {
        if(lane<stride) {
            Samples[lane]+=Samples[lane+stride];Mismatches[lane]+=Mismatches[lane+stride];
            Sums[lane]+=Sums[lane+stride];Weighted[lane]+=Weighted[lane+stride];
            Bounds[lane]=uint4(min(Bounds[lane].xy,Bounds[lane+stride].xy),max(Bounds[lane].zw,Bounds[lane+stride].zw));
        }
        GroupMemoryBarrierWithGroupSync();
    }
    if(lane==0) {
        uint ignored;
        Counters.InterlockedAdd(0,Samples[0],ignored);Counters.InterlockedAdd(4,Mismatches[0],ignored);
        Counters.InterlockedAdd(24,Sums[0],ignored);Counters.InterlockedAdd(28,Weighted[0],ignored);
        if(Mismatches[0]) {
            Counters.InterlockedMin(8,Bounds[0].x,ignored);Counters.InterlockedMin(12,Bounds[0].y,ignored);
            Counters.InterlockedMax(16,Bounds[0].z,ignored);Counters.InterlockedMax(20,Bounds[0].w,ignored);
        }
    }
}
)hlsl";
[[noreturn]] void quarantine(HRESULT error) {
    std::cerr << "{\"event\":\"d3d_reference_quarantine\",\"hresult\":" << error << "}\n" << std::flush;
    ExitProcess(3);
}
}

D3DMarkerReference::D3DMarkerReference(ID3D11Device* device) {
    const auto start=Clock::now();
    device_.copy_from(device);device_->GetImmediateContext(context_.put());
    context4_=context_.as<ID3D11DeviceContext4>();
    auto device5=device_.as<ID3D11Device5>();
    winrt::check_hresult(device5->CreateFence(0,D3D11_FENCE_FLAG_NONE,__uuidof(ID3D11Fence),completion_fence_.put_void()));
    completion_event_.attach(CreateEventW(nullptr,FALSE,FALSE,nullptr));winrt::check_bool(static_cast<bool>(completion_event_));
    winrt::com_ptr<ID3DBlob> bytecode,errors;
    const auto compiled=D3DCompile(source,sizeof(source)-1,"OkuRead generated reference",nullptr,nullptr,"CSMain","cs_5_0",
        D3DCOMPILE_ENABLE_STRICTNESS|D3DCOMPILE_WARNINGS_ARE_ERRORS|D3DCOMPILE_OPTIMIZATION_LEVEL3,0,bytecode.put(),errors.put());
    if(FAILED(compiled) && errors)std::cerr.write(static_cast<const char*>(errors->GetBufferPointer()),static_cast<std::streamsize>(errors->GetBufferSize()));
    winrt::check_hresult(compiled);
    winrt::check_hresult(device_->CreateComputeShader(bytecode->GetBufferPointer(),bytecode->GetBufferSize(),nullptr,shader_.put()));
    D3D11_BUFFER_DESC desc{};desc.ByteWidth=16;desc.Usage=D3D11_USAGE_DEFAULT;desc.BindFlags=D3D11_BIND_CONSTANT_BUFFER;
    winrt::check_hresult(device_->CreateBuffer(&desc,nullptr,parameters_.put()));
    desc.ByteWidth=sizeof(D3DMarkerStats);desc.BindFlags=D3D11_BIND_UNORDERED_ACCESS;desc.MiscFlags=D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS;
    winrt::check_hresult(device_->CreateBuffer(&desc,nullptr,counters_.put()));
    D3D11_UNORDERED_ACCESS_VIEW_DESC view{};view.Format=DXGI_FORMAT_R32_TYPELESS;view.ViewDimension=D3D11_UAV_DIMENSION_BUFFER;
    view.Buffer.NumElements=sizeof(D3DMarkerStats)/sizeof(std::uint32_t);view.Buffer.Flags=D3D11_BUFFER_UAV_FLAG_RAW;
    winrt::check_hresult(device_->CreateUnorderedAccessView(counters_.get(),&view,output_.put()));
    desc.Usage=D3D11_USAGE_STAGING;desc.BindFlags=0;desc.MiscFlags=0;desc.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
    winrt::check_hresult(device_->CreateBuffer(&desc,nullptr,readback_.put()));
    std::cout << "{\"event\":\"d3d_reference_preparation\",\"preparation_ms\":" << elapsed(start)
        << ",\"numeric_buffer_bytes\":" << 2*sizeof(D3DMarkerStats)+16 << "}\n";
}

D3DMarkerStats D3DMarkerReference::compare(ID3D11Texture2D* captured,unsigned generation,MarkerAccess access) {
    const auto start=Clock::now();
    D3D11_TEXTURE2D_DESC desc{};captured->GetDesc(&desc);
    winrt::com_ptr<ID3D11Device> owner;captured->GetDevice(owner.put());
    if(owner.get()!=device_.get() || desc.Format!=DXGI_FORMAT_B8G8R8A8_UNORM || !desc.Width || !desc.Height ||
        static_cast<std::uint64_t>(desc.Width)*desc.Height>0xffffffffULL || desc.SampleDesc.Count!=1 ||
        desc.MipLevels!=1 || desc.ArraySize!=1 || !generation)throw std::runtime_error("Unsupported D3D11 marker reference texture.");
    if((desc.MiscFlags&D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX) && access!=MarkerAccess::owned_fixture_mutex)
        throw std::runtime_error("No qualified OS-frame keyed-mutex protocol; refusing a guessed key.");
    winrt::com_ptr<ID3D11ShaderResourceView> input;
    winrt::check_hresult(device_->CreateShaderResourceView(captured,nullptr,input.put()));
    const std::array<UINT,4> parameters{desc.Width,desc.Height,generation,0};
    const D3DMarkerStats initial{};
    context_->UpdateSubresource(parameters_.get(),0,nullptr,parameters.data(),0,0);
    context_->UpdateSubresource(counters_.get(),0,nullptr,&initial,0,0);
    auto* constants=parameters_.get();auto* srv=input.get();auto* uav=output_.get();
    context_->CSSetConstantBuffers(0,1,&constants);context_->CSSetShaderResources(0,1,&srv);
    context_->CSSetUnorderedAccessViews(0,1,&uav,nullptr);context_->CSSetShader(shader_.get(),nullptr,0);
    context_->Dispatch((desc.Width+15)/16,(desc.Height+15)/16,1);
    srv=nullptr;uav=nullptr;constants=nullptr;
    context_->CSSetShaderResources(0,1,&srv);context_->CSSetUnorderedAccessViews(0,1,&uav,nullptr);
    context_->CSSetConstantBuffers(0,1,&constants);context_->CSSetShader(nullptr,nullptr,0);
    // These resources contain only 32-byte statistics, never captured pixels.
    context_->CopyResource(readback_.get(),counters_.get());
    auto ready=context4_->Signal(completion_fence_.get(),++completion_value_);
    if(FAILED(ready))quarantine(ready);
    ready=completion_fence_->SetEventOnCompletion(completion_value_,completion_event_.get());
    if(FAILED(ready))quarantine(ready);
    context_->Flush();
    const auto completed=WaitForSingleObject(completion_event_.get(),5000);
    if(completed!=WAIT_OBJECT_0)quarantine(completed==WAIT_FAILED ? HRESULT_FROM_WIN32(GetLastError()) : DXGI_ERROR_WAIT_TIMEOUT);
    const auto fenceCompleted=completion_fence_->GetCompletedValue();
    if(fenceCompleted==UINT64_MAX)quarantine(DXGI_ERROR_DEVICE_REMOVED);
    if(fenceCompleted<completion_value_)quarantine(E_UNEXPECTED);
    D3D11_MAPPED_SUBRESOURCE mapped{};
    // The GPU completion receipt is already known. A nonblocking Map may still
    // report transient driver bookkeeping; Map completes that CPU mapping here.
    // The outer isolated-process runner retains its watchdog for driver hangs.
    ready=context_->Map(readback_.get(),0,D3D11_MAP_READ,0,&mapped);
    if(FAILED(ready))quarantine(ready);
    D3DMarkerStats result{};std::memcpy(&result,mapped.pData,sizeof(result));context_->Unmap(readback_.get(),0);
    std::cout << "{\"event\":\"d3d_known_source_reference\",\"generation\":" << generation
        << ",\"sampled_pixels\":" << result.samples << ",\"mismatched_pixels\":" << result.mismatches << ",\"mismatch_bounds\":";
    if(result.mismatches)std::cout << '[' << result.x_min << ',' << result.y_min << ',' << result.x_end << ',' << result.y_end << ']';
    else std::cout << "null";
    std::cout << ",\"channel_tolerance_codes\":2,\"numeric_result_copy_bytes\":" << sizeof(result)
        << ",\"frame_copy_bytes\":0,\"completion_ms\":" << elapsed(start) << "}\n";
    return result;
}
