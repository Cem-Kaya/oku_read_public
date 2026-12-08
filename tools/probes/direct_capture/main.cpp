// S1/S11 research only. Generated windows require a distinct desktop reservation.
// No input synthesis or Magnifier queries.
#include <windows.h>
#include <d3d11.h>
#include <d3d11_4.h>
#include <d3d12.h>
#include <dxgi1_6.h>
#include <windows.graphics.capture.interop.h>
#include <windows.graphics.directx.direct3d11.interop.h>
#include <winrt/Windows.Foundation.Metadata.h>
#include <winrt/Windows.Graphics.Capture.h>
#include <winrt/Windows.Graphics.DirectX.Direct3D11.h>
#include <winrt/Windows.Graphics.DirectX.h>
#include <winrt/base.h>
#include <cuda_d3d11_interop.h>
#include "sampler.hpp"
#include "markers.hpp"
#include "marker_window.hpp"
#include "d3d_marker_reference.hpp"
#include "reader_gate.hpp"
#include "gpu_copy.hpp"
#include "owned_copy_pool.hpp"
#include <dwmapi.h>
#include <okuread/analysis/color.hpp>
#include <bit>
#include <algorithm>
#include <array>
#include <chrono>
#include <iostream>
#include <memory>
#include <functional>
#include <exception>
#include <cstring>
#include <stdexcept>
#include <string_view>
#include <vector>

using winrt::com_ptr;
using namespace winrt::Windows::Graphics;
using namespace winrt::Windows::Graphics::Capture;
using namespace winrt::Windows::Graphics::DirectX;
using namespace winrt::Windows::Graphics::DirectX::Direct3D11;
using Clock = std::chrono::steady_clock;

// Uncertain completion quarantines this probe process. Do not unwind a held
// WGC frame or return an allocation to its producer after a CUDA fault.
[[noreturn]] void quarantine(cudaError_t error, const char* operation) {
    std::cerr << "{\"event\":\"quarantine\",\"operation\":\"" << operation
              << "\",\"cuda_error\":" << static_cast<int>(error) << "}\n" << std::flush;
    ExitProcess(3);
}
void cu(cudaError_t result, const char* operation) {
    if (result != cudaSuccess) quarantine(result, operation);
}
double ms(Clock::time_point start) {
    return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
}

struct ExternalMapping {
    HANDLE shared_handle{}, fence_handle{};
    com_ptr<ID3D12Resource> opened;
    com_ptr<ID3D11Fence> fence;
    cudaExternalMemory_t memory{};
    cudaMipmappedArray_t mip{};
    cudaArray_t array{};
    cudaExternalSemaphore_t semaphore{};
    ~ExternalMapping() {
        if (fence_handle) CloseHandle(fence_handle);
        if (shared_handle) CloseHandle(shared_handle);
    }
};
bool open_external(ID3D11Texture2D* texture, ID3D12Device* bridge, ExternalMapping& mapping) {
    const auto setupStart = Clock::now();
    com_ptr<IDXGIResource1> shared;
    auto hr = texture->QueryInterface(__uuidof(IDXGIResource1),shared.put_void());
    if (FAILED(hr)) {
        std::cout << "{\"event\":\"sharing_interface_refused\",\"hresult\":" << hr << "}\n"; return false;
    }
    const auto sharedMs = ms(setupStart);
    hr = shared->CreateSharedHandle(nullptr,DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE,nullptr,&mapping.shared_handle);
    if (FAILED(hr)) {
        std::cout << "{\"event\":\"shared_handle_refused\",\"hresult\":" << hr << "}\n"; return false;
    }
    com_ptr<ID3D11Device> d3d11;
    texture->GetDevice(d3d11.put());
    const auto bridgeStart = Clock::now();
    hr = bridge->OpenSharedHandle(mapping.shared_handle,__uuidof(ID3D12Resource),mapping.opened.put_void());
    if (FAILED(hr)) {
        std::cout << "{\"event\":\"allocation_size_bridge_refused\",\"hresult\":" << hr
            << ",\"no_copy_fallback\":true}\n"; return false;
    }
    const auto desc = mapping.opened->GetDesc();
    const auto allocation = bridge->GetResourceAllocationInfo(0,1,&desc);
    const auto bridgeMs = ms(bridgeStart);
    std::cout << "{\"event\":\"external_allocation_metadata\",\"allocation_bytes\":" << allocation.SizeInBytes
        << ",\"alignment\":" << allocation.Alignment << ",\"width\":" << desc.Width << ",\"height\":" << desc.Height
        << ",\"format\":" << desc.Format << ",\"producer_sync_qualified\":false}\n";
    if (!allocation.SizeInBytes || allocation.SizeInBytes == UINT64_MAX) return false;
    D3D11_TEXTURE2D_DESC original{};
    texture->GetDesc(&original);
    if (desc.Width != original.Width || desc.Height != original.Height || desc.Format != original.Format || desc.MipLevels != 1 || desc.DepthOrArraySize != 1)
        return false;
    // Qualify this fence scope independently for OS production in S11. The
    // probe does not claim that a successful import proves WGC producer order.
    auto device5 = d3d11.as<ID3D11Device5>();
    const auto fenceStart = Clock::now();
    winrt::check_hresult(device5->CreateFence(0,D3D11_FENCE_FLAG_SHARED,__uuidof(ID3D11Fence),mapping.fence.put_void()));
    winrt::check_hresult(mapping.fence->CreateSharedHandle(nullptr,GENERIC_ALL,nullptr,&mapping.fence_handle));
    com_ptr<ID3D11DeviceContext> context;
    d3d11->GetImmediateContext(context.put());
    auto context4 = context.as<ID3D11DeviceContext4>();
    winrt::check_hresult(context4->Signal(mapping.fence.get(),1));
    context4->Flush();
    const auto fenceMs = ms(fenceStart);
    cudaExternalMemoryHandleDesc memory{};
    memory.type = cudaExternalMemoryHandleTypeD3D11Resource;
    memory.handle.win32.handle = mapping.shared_handle;
    memory.size = allocation.SizeInBytes;
    memory.flags = cudaExternalMemoryDedicated;
    const auto importStart = Clock::now();
    const auto imported = cudaImportExternalMemory(&mapping.memory,&memory);
    const auto importMs = ms(importStart);
    if (imported != cudaSuccess) {
        std::cout << "{\"event\":\"external_memory_refused\",\"cuda_error\":" << static_cast<int>(imported) << "}\n";
        (void)cudaGetLastError(); return false;
    }
    cudaExternalMemoryMipmappedArrayDesc array{};
    array.extent = {original.Width,original.Height,0};
    array.formatDesc = original.Format == DXGI_FORMAT_B8G8R8A8_UNORM ? cudaChannelFormatDesc{8,8,8,8,cudaChannelFormatKindUnsigned} :
        cudaChannelFormatDesc{16,16,16,16,cudaChannelFormatKindFloat};
    array.flags = cudaArraySurfaceLoadStore | cudaArrayColorAttachment;
    array.numLevels = 1;
    cu(cudaExternalMemoryGetMappedMipmappedArray(&mapping.mip,mapping.memory,&array),"map_external_captured_allocation");
    cu(cudaGetMipmappedArrayLevel(&mapping.array,mapping.mip,0),"external_array_level");
    cudaExternalSemaphoreHandleDesc semaphore{};
    semaphore.type = cudaExternalSemaphoreHandleTypeD3D11Fence;
    semaphore.handle.win32.handle = mapping.fence_handle;
    cu(cudaImportExternalSemaphore(&mapping.semaphore,&semaphore),"import_producer_fence");
    std::cout << "{\"event\":\"external_setup_cost\",\"sharing_interface_ms\":" << sharedMs
        << ",\"open_size_bridge_ms\":" << bridgeMs << ",\"fence_setup_ms\":" << fenceMs
        << ",\"cuda_memory_import_ms\":" << importMs << ",\"total_setup_ms\":" << ms(setupStart) << "}\n";
    return true;
}

struct Device {
    com_ptr<ID3D11Device> d3d;
    com_ptr<ID3D12Device> bridge;
    com_ptr<ID3D11DeviceContext> context;
    LUID luid{};
    int cuda{};
};
Device make_device(HMONITOR monitor = nullptr,bool externalBridge=true) {
    const auto preparationStart = Clock::now();
    com_ptr<IDXGIFactory1> factory;
    winrt::check_hresult(CreateDXGIFactory1(__uuidof(IDXGIFactory1), factory.put_void()));
    for (UINT i = 0;; ++i) {
        com_ptr<IDXGIAdapter1> adapter;
        if (factory->EnumAdapters1(i, adapter.put()) == DXGI_ERROR_NOT_FOUND) break;
        DXGI_ADAPTER_DESC1 desc{};
        winrt::check_hresult(adapter->GetDesc1(&desc));
        int cudaDevice = -1;
        if (cudaD3D11GetDevice(&cudaDevice, adapter.get()) != cudaSuccess) {
            (void)cudaGetLastError();
            continue;
        }
        bool ownsMonitor = monitor == nullptr;
        for (UINT j = 0; monitor != nullptr; ++j) {
            com_ptr<IDXGIOutput> output;
            if (adapter->EnumOutputs(j, output.put()) == DXGI_ERROR_NOT_FOUND) break;
            DXGI_OUTPUT_DESC outputDesc{};
            winrt::check_hresult(output->GetDesc(&outputDesc));
            if (outputDesc.Monitor == monitor) ownsMonitor = true;
        }
        if (!ownsMonitor) continue;
        Device result;
        result.cuda = cudaDevice;
        result.luid = desc.AdapterLuid;
        winrt::check_hresult(D3D11CreateDevice(adapter.get(), D3D_DRIVER_TYPE_UNKNOWN,
            nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION,
            result.d3d.put(), nullptr, result.context.put()));
        // This adapter device can outlive frame leases. No captured allocation
        // or frame-pool pointer is cached across returns to the producer.
        if(externalBridge)winrt::check_hresult(D3D12CreateDevice(adapter.get(),D3D_FEATURE_LEVEL_11_0,__uuidof(ID3D12Device),result.bridge.put_void()));
        cu(cudaSetDevice(cudaDevice), "set_device");
        cudaDeviceProp properties{};
        cu(cudaGetDeviceProperties(&properties, cudaDevice), "device_properties");
        static_assert(sizeof(LUID)==8);
        if(std::memcmp(properties.luid,&desc.AdapterLuid,sizeof(LUID))!=0)throw std::runtime_error("CUDA/DXGI adapter identity mismatch.");
        int runtime = 0, driver = 0;
        cu(cudaRuntimeGetVersion(&runtime), "runtime_version");
        cu(cudaDriverGetVersion(&driver), "driver_version");
        std::cout << "{\"event\":\"device\",\"cuda\":" << cudaDevice
            << ",\"luid_low\":" << desc.AdapterLuid.LowPart << ",\"luid_high\":" << desc.AdapterLuid.HighPart
        << ",\"cuda_node_mask\":" << properties.luidDeviceNodeMask << ",\"external_bridge_prepared\":" << (result.bridge?"true":"false")
        << ",\"bridge_node_count\":";
        if(result.bridge)std::cout << result.bridge->GetNodeCount();else std::cout << "null";
        std::cout << ",\"compute_major\":" << properties.major
            << ",\"compute_minor\":" << properties.minor << ",\"runtime\":" << runtime
            << ",\"driver_api\":" << driver << ",\"device_preparation_ms\":" << ms(preparationStart) << "}\n";
        return result;
    }
    throw std::runtime_error("No supported NVIDIA adapter for an enabled output.");
}

bool inspect(ID3D11Texture2D* texture, ID3D12Device* bridge, bool compare, const ProbeSum& reference, bool delay, unsigned markerGeneration=0,
    ProbeSum* measured=nullptr,const std::function<void()>& whileBlocked={},std::uint64_t handoffCopyBytes=0) {
    D3D11_TEXTURE2D_DESC desc{};
    texture->GetDesc(&desc);
    const bool fp16 = desc.Format == DXGI_FORMAT_R16G16B16A16_FLOAT;
    if (desc.Format != DXGI_FORMAT_B8G8R8A8_UNORM && !fp16) {
        std::cerr << "{\"event\":\"unsupported_format\",\"format\":" << desc.Format << "}\n";
        return false;
    }
    std::cout << "{\"event\":\"resource\",\"width\":" << desc.Width << ",\"height\":" << desc.Height
        << ",\"format\":" << desc.Format << ",\"bind\":" << desc.BindFlags << ",\"misc\":" << desc.MiscFlags
        << ",\"usage\":" << desc.Usage << ",\"cpu_access\":" << desc.CPUAccessFlags
        << ",\"mips\":" << desc.MipLevels << ",\"array_size\":" << desc.ArraySize
        << ",\"keyed_mutex\":" << ((desc.MiscFlags&D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX)?"true":"false") << "}\n";
    cudaGraphicsResource_t resource{};
    const auto handoffStart = Clock::now();
    double externalImportMs = 0;
    const auto registrationStart = Clock::now();
    const auto registration = cudaGraphicsD3D11RegisterResource(&resource, texture, cudaGraphicsRegisterFlagsSurfaceLoadStore);
    const double registrationMs = ms(registrationStart);
    ExternalMapping external;
    if (registration != cudaSuccess) {
        std::cerr << "{\"event\":\"direct_registration_refused\",\"cuda_error\":"
            << static_cast<int>(registration) << ",\"registration_ms\":" << registrationMs << "}\n";
        (void)cudaGetLastError();
        if(!bridge) {
            std::cout << "{\"event\":\"owned_texture_cuda_registration_unavailable\",\"cpu_fallback\":false}\n" << std::flush;
            return false;
        }
        const auto externalStart = Clock::now();
        if (!open_external(texture,bridge,external)) return false;
        externalImportMs = ms(externalStart);
    }
    cudaStream_t join{}, first{}, second{};
    cudaEvent_t ready{}, firstDone{}, secondDone{}, unmapped{};
    for (auto* stream : {&join, &first, &second}) cu(cudaStreamCreateWithFlags(stream, cudaStreamNonBlocking), "create_stream");
    for (auto* event : {&ready, &firstDone, &secondDone, &unmapped}) cu(cudaEventCreateWithFlags(event, cudaEventDisableTiming), "create_event");
    std::unique_ptr<ProbeReaderGate> gate;
    if(whileBlocked)gate=std::make_unique<ProbeReaderGate>(texture);
    const auto mapStart = Clock::now();
    cudaArray_t array{};
    if (external.memory) {
        array = external.array;
        cudaExternalSemaphoreWaitParams wait{}; wait.params.fence.value = 1;
        cu(cudaWaitExternalSemaphoresAsync(&external.semaphore,&wait,1,join),"wait_producer_fence");
    } else {
        cu(cudaGraphicsResourceSetMapFlags(resource, cudaGraphicsMapFlagsReadOnly), "map_flags");
        cu(cudaGraphicsMapResources(1, &resource, join), "map_captured_allocation");
        cu(cudaGraphicsSubResourceGetMappedArray(&array, resource, 0, 0), "mapped_array");
    }
    cudaResourceDesc view{};
    view.resType = cudaResourceTypeArray;
    view.res.array.array = array;
    cudaSurfaceObject_t surface{};
    cu(cudaCreateSurfaceObject(&surface, &view), "surface_object");
    std::array<ProbeSum, 2> results{};
    ProbeSum* deviceResults{};
    cu(cudaMalloc(reinterpret_cast<void**>(&deviceResults), sizeof(results)), "result_allocation");
    cu(cudaMemcpyAsync(deviceResults, results.data(), sizeof(results), cudaMemcpyHostToDevice, join), "initialize_numeric_results");
    if(gate)gate->enqueue_wait(join);
    cu(cudaEventRecord(ready, join), "producer_ready");
    cu(cudaStreamWaitEvent(first, ready, 0), "reader_1_ready");
    cu(cudaStreamWaitEvent(second, ready, 0), "reader_2_ready");
    const double mapSubmitMs = ms(mapStart);
    const auto readersStart = Clock::now();
    // Reader registration closes here. One delayed reader forces an out-of-order join.
    cu(sample_capture_array(surface, static_cast<int>(desc.Width), static_cast<int>(desc.Height), fp16, 0, delay, deviceResults, first,markerGeneration), "reader_1");
    cu(sample_capture_array(surface, static_cast<int>(desc.Width), static_cast<int>(desc.Height), fp16, 1, false, deviceResults + 1, second,markerGeneration), "reader_2");
    cu(cudaEventRecord(firstDone, first), "reader_1_completion");
    cu(cudaEventRecord(secondDone, second), "reader_2_completion");
    std::exception_ptr callbackError;
    if(gate) {
        const auto firstState=cudaEventQuery(firstDone),secondState=cudaEventQuery(secondDone);
        if(firstState!=cudaErrorNotReady || secondState!=cudaErrorNotReady)quarantine(cudaErrorUnknown,"control_gate_did_not_block_both_readers");
        (void)cudaGetLastError();
        try { whileBlocked(); } catch(...) { callbackError=std::current_exception(); }
        // Even a cancelled/failed control callback must release the private
        // gate, join queued readers and unmap before unwinding a held frame.
        gate->release();
    }
    cu(cudaStreamWaitEvent(join, firstDone, 0), "join_reader_1");
    cu(cudaStreamWaitEvent(join, secondDone, 0), "join_reader_2");
    cu(cudaMemcpyAsync(results.data(), deviceResults, sizeof(results), cudaMemcpyDeviceToHost, join), "compact_result_readback");
    // The object must outlive all kernels, and be destroyed before unmapping.
    cu(cudaStreamSynchronize(join), "all_readers_completed");
    if(gate)gate->finish_after_join();
    const auto readersJoinMs = ms(readersStart);
    cu(cudaDestroySurfaceObject(surface), "destroy_surface");
    const auto unmapStart = Clock::now();
    if (external.memory) {
        cu(cudaFreeMipmappedArray(external.mip),"unmap_external_after_join"); external.mip = nullptr;
        cu(cudaDestroyExternalMemory(external.memory),"release_external_after_join"); external.memory = nullptr;
        cu(cudaDestroyExternalSemaphore(external.semaphore),"destroy_producer_semaphore"); external.semaphore = nullptr;
    } else cu(cudaGraphicsUnmapResources(1, &resource, join), "unmap_after_join");
    cu(cudaEventRecord(unmapped, join), "unmap_receipt");
    cu(cudaEventSynchronize(unmapped), "verify_unmap_completion");
    const double unmapMs = ms(unmapStart);
    if (resource) cu(cudaGraphicsUnregisterResource(resource), "unregister_held_resource");
    cu(cudaFree(deviceResults), "free_results");
    for (auto event : {ready, firstDone, secondDone, unmapped}) cu(cudaEventDestroy(event), "destroy_event");
    for (auto stream : {first, second, join}) cu(cudaStreamDestroy(stream), "destroy_stream");
    const ProbeSum total{results[0].sum + results[1].sum, results[0].weighted + results[1].weighted,
        results[0].canonical_sum + results[1].canonical_sum,results[0].canonical_weighted + results[1].canonical_weighted,
        results[0].marker_samples+results[1].marker_samples,results[0].marker_mismatches+results[1].marker_mismatches,
        std::min(results[0].marker_x_min,results[1].marker_x_min),std::min(results[0].marker_y_min,results[1].marker_y_min),
        std::max(results[0].marker_x_end,results[1].marker_x_end),std::max(results[0].marker_y_end,results[1].marker_y_end)};
    if(measured)*measured=total;
    const bool equal = !compare || (total.sum == reference.sum && total.weighted == reference.weighted &&
        total.canonical_sum == reference.canonical_sum && total.canonical_weighted == reference.canonical_weighted);
    std::cout << "{\"event\":\"direct_read\",\"cpu_reference_checked\":" << (compare ? "true" : "false")
        << ",\"reference_equal\":" << (!compare ? "null" : equal ? "true" : "false") << ",\"delayed_reader\":" << (delay ? "true" : "false")
        << ",\"reader_count\":2,\"registration_ms\":" << registrationMs << ",\"map_submit_ms\":" << mapSubmitMs
        << ",\"external_import_ms\":" << externalImportMs << ",\"readers_completion_ms\":" << readersJoinMs
        << ",\"unmap_completion_ms\":" << unmapMs << ",\"metadata_readback_bytes\":" << sizeof(results)
        << ",\"frame_handoff_copy_bytes\":" << handoffCopyBytes << ",\"cpu_image_bytes\":0,\"canonical_recipe\":" << okuread::color::recipe_version
        << ",\"external_path\":" << (registration != cudaSuccess ? "true" : "false")
        << ",\"reader_gate\":" << (gate?"true":"false") << ",\"control_callback_failed\":" << (callbackError?"true":"false")
        << ",\"total_handoff_read_release_ms\":" << ms(handoffStart) << ",\"loaded_gpu_ownership_claim\":false}\n";
    if(markerGeneration) {
        std::cout << "{\"event\":\"known_source_validation\",\"generation\":" << markerGeneration
            << ",\"sampled_pixels\":" << total.marker_samples << ",\"mismatched_pixels\":" << total.marker_mismatches
            << ",\"excluded_control_pixels\":" << static_cast<unsigned long long>(desc.Width)*desc.Height-total.marker_samples
            << ",\"channel_tolerance_codes\":2,\"mismatch_bounds\":";
        if(total.marker_mismatches)std::cout << '[' << total.marker_x_min << ',' << total.marker_y_min << ','
            << total.marker_x_end << ',' << total.marker_y_end << ']';
        else std::cout << "null";
        std::cout << "}\n";
    }
    if(callbackError)std::rethrow_exception(callbackError);
    return equal && (!markerGeneration || (total.marker_samples && total.marker_mismatches==0));
}

bool same_marker_metrics(const ProbeSum& cuda,const D3DMarkerStats& d3d) {
    return cuda.marker_samples==d3d.samples && cuda.marker_mismatches==d3d.mismatches &&
        cuda.marker_x_min==d3d.x_min && cuda.marker_y_min==d3d.y_min && cuda.marker_x_end==d3d.x_end && cuda.marker_y_end==d3d.y_end;
}
bool same_canonical_summary(const ProbeSum& cuda,const D3DMarkerStats& d3d) {
    // Compare privately; never emit desktop-content-derived checksums.
    return static_cast<std::uint32_t>(cuda.canonical_sum)==d3d.canonical_sum32 &&
        static_cast<std::uint32_t>(cuda.canonical_weighted)==d3d.canonical_weighted32;
}

bool offscreen_marker_diagnostics(const Device& device) {
    // Deliberate changes in both reader parities must produce an exact count
    // and bounding rectangle. The native-control footprint is never accepted
    // as source evidence, including when its generated contents differ.
    D3DMarkerReference sourceReference(device.d3d.get());
    auto compare_fixture=[&](ID3D11Texture2D* texture,unsigned generation) {
        // Key zero is explicitly owned by this app-created synthetic fixture.
        // This helper is never used with an OS capture allocation.
        struct FixtureLock {
            com_ptr<IDXGIKeyedMutex> mutex;
            explicit FixtureLock(ID3D11Texture2D* owned) {
                D3D11_TEXTURE2D_DESC desc{};owned->GetDesc(&desc);
                if(desc.MiscFlags&D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX) {
                    winrt::check_hresult(owned->QueryInterface(__uuidof(IDXGIKeyedMutex),mutex.put_void()));
                    const auto acquired=mutex->AcquireSync(0,5000);
                    if(acquired!=S_OK)throw std::runtime_error("Owned fixture mutex not acquired; timeout is not ownership.");
                }
            }
            ~FixtureLock() {
                if(mutex && FAILED(mutex->ReleaseSync(0)))ExitProcess(3);
            }
        } lock(texture);
        return sourceReference.compare(texture,generation,MarkerAccess::owned_fixture_mutex);
    };
    bool passed=true;
    for(const auto dimensions : {std::pair{1U,1U},std::pair{257U,131U},std::pair{960U,544U},std::pair{2049U,1025U}}) {
      const auto [width,height]=dimensions;
    for(const UINT sharing : {0U,static_cast<UINT>(D3D11_RESOURCE_MISC_SHARED_NTHANDLE | D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX)}) {
        std::vector<std::uint32_t> pixels(static_cast<size_t>(width)*height);
        auto packed=[](unsigned x,unsigned y) {
            const auto p=marker_pixel(x,y,1);
            return static_cast<std::uint32_t>(p.b) | (static_cast<std::uint32_t>(p.g)<<8) |
                (static_cast<std::uint32_t>(p.r)<<16) | 0xff000000U;
        };
        unsigned long long excluded=0;
        for(unsigned y=0;y<height;++y)for(unsigned x=0;x<width;++x) {
            if(marker_control_pixel(static_cast<int>(x),static_cast<int>(y),width,height)) {
                pixels[static_cast<size_t>(y)*width+x]=0xff06090cU;++excluded;
            } else pixels[static_cast<size_t>(y)*width+x]=packed(x,y);
        }
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width=width;desc.Height=height;desc.MipLevels=1;desc.ArraySize=1;
        desc.Format=DXGI_FORMAT_B8G8R8A8_UNORM;desc.SampleDesc.Count=1;desc.Usage=D3D11_USAGE_DEFAULT;
        desc.BindFlags=D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;desc.MiscFlags=sharing;
        auto make_texture=[&] {
            D3D11_SUBRESOURCE_DATA initial{};initial.pSysMem=pixels.data();initial.SysMemPitch=width*4;
            com_ptr<ID3D11Texture2D> texture;
            winrt::check_hresult(device.d3d->CreateTexture2D(&desc,&initial,texture.put()));return texture;
        };
        auto clean=make_texture();
        bool noGuessedKey=true;
        if(sharing) {
            noGuessedKey=false;
            try { (void)sourceReference.compare(clean.get(),1); }
            catch(const std::runtime_error&) { noGuessedKey=true; }
        }
        ProbeSum accepted{};
        const bool validSamples=excluded<static_cast<unsigned long long>(width)*height;
        const bool cleanRead=inspect(clean.get(),device.bridge.get(),false,{},true,1,&accepted);
        const bool cleanPassed=(cleanRead==validSamples) &&
            accepted.marker_samples==static_cast<unsigned long long>(width)*height-excluded && !accepted.marker_mismatches &&
            accepted.marker_x_min==0xffffffffU && accepted.marker_y_min==0xffffffffU && !accepted.marker_x_end && !accepted.marker_y_end;
        const auto cleanResult=compare_fixture(clean.get(),1);
        const bool cleanReference=same_marker_metrics(accepted,cleanResult) && same_canonical_summary(accepted,cleanResult);
        if(!validSamples) {
            passed=cleanPassed && cleanReference && noGuessedKey && passed;
            std::cout << "{\"event\":\"empty_marker_source_fixture\",\"shared\":" << (sharing?"true":"false")
                << ",\"correctly_rejected\":" << (cleanPassed?"true":"false")
                << ",\"d3d_reference_metrics_equal\":" << (cleanReference?"true":"false") << "}\n";
            continue;
        }
        if(width==257) {
            std::atomic<bool> ownerAbort{};
            MarkerWindow hidden(RECT{0,0,257,131},1,MarkerVisibility::offscreen,&ownerAbort);
            hidden.set_generation(2);
            unsigned callbackCount=0;
            bool sourceProgress=false;
            const bool gated=inspect(clean.get(),device.bridge.get(),false,{},false,1,nullptr,[&] {
                ++callbackCount;
                std::vector<std::uint32_t> incoming(static_cast<size_t>(width)*height);
                for(unsigned y=0;y<height;++y)for(unsigned x=0;x<width;++x) {
                    const auto p=marker_pixel(x,y,2);
                    incoming[static_cast<size_t>(y)*width+x]=static_cast<std::uint32_t>(p.b) |
                        (static_cast<std::uint32_t>(p.g)<<8) | (static_cast<std::uint32_t>(p.r)<<16) | 0xff000000U;
                }
                D3D11_SUBRESOURCE_DATA data{};data.pSysMem=incoming.data();data.SysMemPitch=width*4;
                com_ptr<ID3D11Texture2D> next;
                winrt::check_hresult(device.d3d->CreateTexture2D(&desc,&data,next.put()));
                const auto reference=compare_fixture(next.get(),2);
                sourceProgress=reference.samples && !reference.mismatches;
                hidden.close();
            });
            struct FixtureCancel final : std::exception {};
            bool cancellationDrained=false;
            try { (void)inspect(clean.get(),device.bridge.get(),false,{},false,1,nullptr,[] { throw FixtureCancel{}; }); }
            catch(const FixtureCancel&) { cancellationDrained=inspect(clean.get(),device.bridge.get(),false,{},false,1); }
            const bool internalClose=!ownerAbort.load();
            MarkerWindow cancelled(RECT{0,0,257,131},1,MarkerVisibility::offscreen,&ownerAbort);
            cancelled.request_owner_close();cancelled.close();
            const bool ownerClose=ownerAbort.load() && !cancelled.open();
            const bool gatedPassed=gated && callbackCount==1 && sourceProgress && cancellationDrained && !hidden.open() && internalClose && ownerClose;
            passed=gatedPassed && passed;
            std::cout << "{\"event\":\"gated_reader_fixture\",\"shared\":" << (sharing?"true":"false")
                << ",\"other_source_progress\":" << (sourceProgress?"true":"false")
                << ",\"cancellation_drained\":" << (cancellationDrained?"true":"false")
                << ",\"message_only_ui_closed_while_gpu_gated\":" << (!hidden.open()?"true":"false")
                << ",\"owner_close_revokes_next_pattern\":" << (ownerClose && internalClose?"true":"false")
                << ",\"passed\":" << (gatedPassed?"true":"false") << "}\n";
        }
        pixels[11U*width+7U]^=0x000000ffU;
        pixels[28U*width+32U]^=0x00ff0000U;
        auto altered=make_texture();
        ProbeSum rejected{};
        const bool changedPassed=!inspect(altered.get(),device.bridge.get(),false,{},true,1,&rejected) &&
            rejected.marker_samples==accepted.marker_samples && rejected.marker_mismatches==2 &&
            rejected.marker_x_min==7 && rejected.marker_y_min==11 && rejected.marker_x_end==33 && rejected.marker_y_end==29;
        const auto changedResult=compare_fixture(altered.get(),1);
        const bool changedReference=same_marker_metrics(rejected,changedResult) && same_canonical_summary(rejected,changedResult);
        ProbeSum wrongGeneration{};
        const bool wrongRejected=!inspect(clean.get(),device.bridge.get(),false,{},false,2,&wrongGeneration) &&
            wrongGeneration.marker_samples && wrongGeneration.marker_samples==wrongGeneration.marker_mismatches &&
            wrongGeneration.marker_x_min==0 && wrongGeneration.marker_y_min==0 && wrongGeneration.marker_x_end==width && wrongGeneration.marker_y_end==height;
        const auto wrongResult=compare_fixture(clean.get(),2);
        const bool wrongReference=same_marker_metrics(wrongGeneration,wrongResult) && same_canonical_summary(wrongGeneration,wrongResult);
        const bool referencePassed=cleanReference && changedReference && wrongReference;
        const bool wideSum=width<2049 || accepted.canonical_sum>0xffffffffULL;
        passed=cleanPassed && changedPassed && wrongRejected && referencePassed && noGuessedKey && wideSum && passed;
        std::cout << "{\"event\":\"marker_diagnostics_fixture\",\"shared\":" << (sharing?"true":"false")
            << ",\"width\":" << width << ",\"height\":" << height
            << ",\"control_exclusion_correct\":" << (cleanPassed?"true":"false")
            << ",\"two_reader_mismatch_bounds_correct\":" << (changedPassed?"true":"false")
            << ",\"d3d_reference_metrics_equal\":" << (referencePassed?"true":"false")
            << ",\"os_key_guess_refused\":" << (noGuessedKey?"true":"false")
            << ",\"canonical_summary_wrap_exercised\":" << (accepted.canonical_sum>0xffffffffULL?"true":"false") << "}\n";
    }
    }
    return passed;
}

bool offscreen() {
    auto device = make_device();
    GpuCopyProbe copier(device.d3d.get());
    bool passed = true;
    for (const auto format : {DXGI_FORMAT_B8G8R8A8_UNORM, DXGI_FORMAT_R16G16B16A16_FLOAT}) {
      for (const UINT sharing : {0U,static_cast<UINT>(D3D11_RESOURCE_MISC_SHARED_NTHANDLE | D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX)}) {
        for (const auto dimensions : {std::pair{1U,1U}, std::pair{257U,131U}, std::pair{960U,544U}}) {
          for(const unsigned markerGeneration : {0U,1U,2U}) {
            if(markerGeneration && (format!=DXGI_FORMAT_B8G8R8A8_UNORM || dimensions.first<8 || dimensions.second<16))continue;
            D3D11_TEXTURE2D_DESC desc{};
            desc.Width = dimensions.first; desc.Height = dimensions.second;
            desc.MipLevels = 1; desc.ArraySize = 1; desc.Format = format;
            desc.SampleDesc.Count = 1; desc.Usage = D3D11_USAGE_DEFAULT;
            desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
            desc.MiscFlags = sharing;
            const UINT bytes = format == DXGI_FORMAT_B8G8R8A8_UNORM ? 4U : 8U;
            std::vector<std::uint16_t> data(static_cast<size_t>(desc.Width) * desc.Height * bytes / 2U);
            auto* raw = reinterpret_cast<std::uint8_t*>(data.data());
            ProbeSum reference{};
            for (size_t i = 0; i < static_cast<size_t>(desc.Width) * desc.Height; ++i) {
                unsigned long long value = 0;
                for (size_t c = 0; c < 4; ++c) {
                    const auto marker=marker_pixel(static_cast<unsigned>(i%desc.Width),static_cast<unsigned>(i/desc.Width),markerGeneration);
                    const std::array<std::uint16_t,4> markerChannels{marker.b,marker.g,marker.r,marker.a};
                    const auto component = markerGeneration ? markerChannels[c] : static_cast<std::uint16_t>((i * 17U + c * 31U) % 256U);
                    if (bytes == 4) raw[i * 4 + c] = static_cast<std::uint8_t>(component);
                    else data[i * 4 + c] = static_cast<std::uint16_t>(0x3000U + component);
                    value += (bytes == 4 ? component : 0x3000U + component) * (2ULL * c + 1ULL);
                }
                reference.sum += value; reference.weighted += value * (i + 1);
                okuread::color::Bgra canonical;
                if (bytes == 4) canonical = okuread::color::canonical_bgra8({raw[i*4],raw[i*4+1],raw[i*4+2],raw[i*4+3]},{});
                else {
                    // These offscreen half values are normal, with exponent 12.
                    auto linear = [&](size_t c) { return std::bit_cast<float>((static_cast<std::uint32_t>(data[i*4+c] & 0x7fffU) << 13) + 0x38000000U); };
                    canonical = okuread::color::canonical_scrgb({linear(0),linear(1),linear(2),linear(3)},{});
                }
                const auto cv=static_cast<unsigned long long>(canonical.b)+3ULL*canonical.g+5ULL*canonical.r+7ULL*canonical.a;
                reference.canonical_sum+=cv;reference.canonical_weighted+=cv*(i+1);
            }
            D3D11_SUBRESOURCE_DATA initial{};
            initial.pSysMem = data.data(); initial.SysMemPitch = desc.Width * bytes;
            com_ptr<ID3D11Texture2D> texture;
            winrt::check_hresult(device.d3d->CreateTexture2D(&desc, &initial, texture.put()));
            for (int iteration = 0; iteration < 4; ++iteration)
                passed = inspect(texture.get(), device.bridge.get(), true, reference, iteration % 2 == 0,markerGeneration) && passed;
            if(!sharing && !markerGeneration) {
                const auto copied=copier.copy(texture.get());
                passed=inspect(copier.texture(),device.bridge.get(),true,reference,false,0,nullptr,{},copied.bytes) &&
                    copied.timestamp_valid && passed;
            }
            if(markerGeneration==1) {
                ProbeSum wrong{};
                const bool rejected=!inspect(texture.get(),device.bridge.get(),false,{},false,2,&wrong);
                const bool diagnostics=wrong.marker_samples && wrong.marker_samples==wrong.marker_mismatches &&
                    wrong.marker_x_min==0 && wrong.marker_y_min==0 && wrong.marker_x_end==desc.Width && wrong.marker_y_end==desc.Height;
                passed=rejected && diagnostics && passed;
                std::cout<<"{\"event\":\"wrong_generation_fixture\",\"correctly_rejected\":"<<(rejected?"true":"false")
                    <<",\"mismatch_bounds_correct\":"<<(diagnostics?"true":"false")<<"}\n";
            }
          }
        }
      }
    }
    passed=offscreen_marker_diagnostics(device) && passed;
    std::cout << "{\"event\":\"offscreen_result\",\"passed\":" << (passed ? "true" : "false")
        << ",\"actual_capture_qualified\":false}\n";
    return passed;
}

bool copy_benchmark() {
    auto device=make_device(nullptr,false);GpuCopyProbe copier(device.d3d.get());bool passed=true;
    auto percentile=[](std::vector<double> values,unsigned numerator) {
        std::sort(values.begin(),values.end());
        const auto rank=(values.size()*numerator+99)/100;
        return values[rank?rank-1:0];
    };
    for(const auto format : {DXGI_FORMAT_B8G8R8A8_UNORM,DXGI_FORMAT_R16G16B16A16_FLOAT}) {
      for(const auto dimensions : {std::pair{2560U,1440U},std::pair{3840U,2160U},std::pair{5120U,1440U},std::pair{7680U,2160U}}) {
        const auto preparation=Clock::now();
        D3D11_TEXTURE2D_DESC desc{};desc.Width=dimensions.first;desc.Height=dimensions.second;
        desc.Format=format;desc.MipLevels=1;desc.ArraySize=1;desc.SampleDesc.Count=1;desc.Usage=D3D11_USAGE_DEFAULT;
        desc.BindFlags=D3D11_BIND_SHADER_RESOURCE|D3D11_BIND_RENDER_TARGET;
        const auto count=static_cast<unsigned long long>(desc.Width)*desc.Height;
        const auto bytes=count*(format==DXGI_FORMAT_B8G8R8A8_UNORM?4ULL:8ULL);
        std::array<com_ptr<ID3D11Texture2D>,3> sources;
        ProbeSum reference{};
        // Generated fixtures only, never captured pixels. Three distinct random
        // sources avoid a uniform fast-clear workload and reduce same-source
        // cache bias. This is still a synthetic workload, not a WGC/game claim.
        for(unsigned sourceIndex=0;sourceIndex<sources.size();++sourceIndex) {
            std::vector<std::uint16_t> data(static_cast<size_t>(bytes/2));
            auto* raw=reinterpret_cast<std::uint8_t*>(data.data());
            for(size_t i=0;i<count;++i) {
                unsigned long long value=0;
                for(unsigned c=0;c<4;++c) {
                    auto random=static_cast<std::uint32_t>(i) ^ (0x9e3779b9U*(c+1)) ^ (0x85ebca6bU*(sourceIndex+1));
                    random^=random>>16;random*=0x7feb352dU;random^=random>>15;random*=0x846ca68bU;random^=random>>16;
                    if(format==DXGI_FORMAT_B8G8R8A8_UNORM) {
                        raw[i*4+c]=c==3?255:static_cast<std::uint8_t>(random);
                        value+=static_cast<unsigned long long>(raw[i*4+c])*(2ULL*c+1);
                    } else {
                        data[i*4+c]=c==3?0x3c00:static_cast<std::uint16_t>(0x2000U+(random&0x1fffU));
                        value+=static_cast<unsigned long long>(data[i*4+c])*(2ULL*c+1);
                    }
                }
                // The final measured copy uses source 31 % 3 == 1.
                if(sourceIndex==1) {
                    reference.sum+=value;reference.weighted+=value*(i+1);
                    okuread::color::Bgra canonical;
                    if(format==DXGI_FORMAT_B8G8R8A8_UNORM)canonical=okuread::color::canonical_bgra8({raw[i*4],raw[i*4+1],raw[i*4+2],raw[i*4+3]},{});
                    else {
                        auto linear=[&](size_t c) { return std::bit_cast<float>((static_cast<std::uint32_t>(data[i*4+c])<<13)+0x38000000U); };
                        canonical=okuread::color::canonical_scrgb({linear(0),linear(1),linear(2),linear(3)},{});
                    }
                    const auto cv=static_cast<unsigned long long>(canonical.b)+3ULL*canonical.g+5ULL*canonical.r+7ULL*canonical.a;
                    reference.canonical_sum+=cv;reference.canonical_weighted+=cv*(i+1);
                }
            }
            D3D11_SUBRESOURCE_DATA initial{};initial.pSysMem=data.data();
            initial.SysMemPitch=desc.Width*(format==DXGI_FORMAT_B8G8R8A8_UNORM?4U:8U);
            winrt::check_hresult(device.d3d->CreateTexture2D(&desc,&initial,sources[sourceIndex].put()));
        }
        std::cout << "{\"event\":\"copy_benchmark_preparation\",\"width\":" << desc.Width << ",\"height\":" << desc.Height
            << ",\"format\":" << format << ",\"source_preparation_ms\":" << ms(preparation)
            << ",\"synthetic_source_upload_bytes\":" << bytes*3 << ",\"source_count\":3}\n";
        for(unsigned warmup=0;warmup<3;++warmup)passed=copier.copy(sources[warmup].get()).timestamp_valid && passed;
        std::vector<double> gpu,completion;gpu.reserve(32);completion.reserve(32);
        for(unsigned sample=0;sample<32;++sample) {
            const auto measured=copier.copy(sources[sample%sources.size()].get());
            passed=measured.timestamp_valid && !measured.allocation_ms && passed;
            if(measured.timestamp_valid)gpu.push_back(measured.gpu_ms);
            completion.push_back(measured.completion_ms);
        }
        const bool pixels=inspect(copier.texture(),device.bridge.get(),true,reference,false,0,nullptr,{},bytes);
        passed=pixels && gpu.size()==32 && passed;
        std::cout << "{\"event\":\"gpu_copy_benchmark\",\"scenario\":\"synthetic_high_entropy_three_source_copy_wait_without_ocr\",\"width\":" << desc.Width
            << ",\"height\":" << desc.Height << ",\"format\":" << format << ",\"warmups\":3,\"samples\":" << gpu.size()
            << ",\"frame_gpu_copy_bytes\":" << bytes << ",\"owned_texture_logical_bytes\":" << bytes << ",\"cpu_image_bytes\":0"
            << ",\"reference_equal\":" << (pixels?"true":"false") << ",\"overlap_claim\":false";
        if(!gpu.empty())std::cout << ",\"gpu_min_ms\":" << *std::min_element(gpu.begin(),gpu.end())
            << ",\"gpu_p50_ms\":" << percentile(gpu,50) << ",\"gpu_p95_ms\":" << percentile(gpu,95)
            << ",\"gpu_max_ms\":" << *std::max_element(gpu.begin(),gpu.end());
        std::cout << ",\"completion_p50_ms\":" << percentile(completion,50) << ",\"completion_p95_ms\":" << percentile(completion,95) << "}\n";
      }
    }
    std::cout << "{\"event\":\"copy_benchmark_result\",\"passed\":" << (passed?"true":"false") << ",\"actual_wgc_qualified\":false}\n";
    return passed;
}

BOOL CALLBACK collect_monitor(HMONITOR monitor, HDC, LPRECT, LPARAM value) {
    reinterpret_cast<std::vector<HMONITOR>*>(value)->push_back(monitor);
    return TRUE;
}

// A research holder, not a production frame ABI. Every GPU operation below
// either proves completion before returning or quarantines the whole process.
struct HeldProbeFrame {
    Direct3D11CaptureFrame frame{nullptr};
    com_ptr<ID3D11Texture2D> texture;
    Clock::time_point acquired{Clock::now()};
    unsigned id{};
    HeldProbeFrame(Direct3D11CaptureFrame incoming,unsigned serial) : frame(std::move(incoming)),id(serial) {
        auto access=frame.Surface().as<::Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess>();
        winrt::check_hresult(access->GetInterface(__uuidof(ID3D11Texture2D),texture.put_void()));
        D3D11_TEXTURE2D_DESC desc{};texture->GetDesc(&desc);const auto size=frame.ContentSize();
        if(size.Width<=0 || size.Height<=0 || static_cast<UINT>(size.Width)!=desc.Width || static_cast<UINT>(size.Height)!=desc.Height)
            throw std::runtime_error("Incomplete lifetime-fixture content.");
        std::cout << "{\"event\":\"held_frame_acquired\",\"id\":" << id << ",\"source_100ns\":" << frame.SystemRelativeTime().count() << "}\n";
    }
    HeldProbeFrame(const HeldProbeFrame&)=delete;
    HeldProbeFrame& operator=(const HeldProbeFrame&)=delete;
    ~HeldProbeFrame() { close(); }
    void close() noexcept {
        if(!frame)return;
        texture=nullptr;
        try { frame.Close(); }
        catch(const winrt::hresult_error& error) {
            std::cerr << "{\"event\":\"frame_close_quarantine\",\"hresult\":" << error.code().value << "}\n" << std::flush;
            ExitProcess(3);
        }
        frame=nullptr;
        std::cout << "{\"event\":\"held_frame_released\",\"id\":" << id << ",\"held_ms\":" << ms(acquired) << "}\n";
    }
};

bool capture_lifetime() {
    if(!GraphicsCaptureSession::IsSupported())throw std::runtime_error("WGC unsupported.");
    std::vector<HMONITOR> monitors;
    winrt::check_bool(EnumDisplayMonitors(nullptr,nullptr,collect_monitor,reinterpret_cast<LPARAM>(&monitors)));
    if(monitors.empty())throw std::runtime_error("No enabled monitor.");
    bool passed=true;
    for(size_t index=0;index<monitors.size();++index) {
        auto device=make_device(monitors[index]);D3DMarkerReference reference(device.d3d.get());
        MONITORINFO info{};info.cbSize=sizeof(info);winrt::check_bool(GetMonitorInfoW(monitors[index],&info));
        MarkerWindow source(info.rcMonitor,1);winrt::check_hresult(DwmFlush());
        auto dxgi=device.d3d.as<IDXGIDevice>();com_ptr<IInspectable> inspectable;
        winrt::check_hresult(CreateDirect3D11DeviceFromDXGIDevice(dxgi.get(),inspectable.put()));
        auto winrtDevice=inspectable.as<IDirect3DDevice>();
        auto interop=winrt::get_activation_factory<GraphicsCaptureItem,IGraphicsCaptureItemInterop>();
        GraphicsCaptureItem item{nullptr};
        winrt::check_hresult(interop->CreateForMonitor(monitors[index],winrt::guid_of<GraphicsCaptureItem>(),winrt::put_abi(item)));
        auto pool=Direct3D11CaptureFramePool::CreateFreeThreaded(winrtDevice,DirectXPixelFormat::B8G8R8A8UIntNormalized,3,item.Size());
        auto session=pool.CreateCaptureSession(item);
        if(winrt::Windows::Foundation::Metadata::ApiInformation::IsPropertyPresent(
            L"Windows.Graphics.Capture.GraphicsCaptureSession",L"IsCursorCaptureEnabled"))session.IsCursorCaptureEnabled(false);
        session.StartCapture();
        unsigned serial=0,knownOlderFrames=0;
        auto pump=[&] { source.pump();if(!source.open())throw std::runtime_error("Source test closed by owner."); };
        auto waitFrame=[&](Clock::time_point start) {
            while(ms(start)<5000) {
                pump();
                if(auto frame=pool.TryGetNextFrame())return std::make_unique<HeldProbeFrame>(std::move(frame),++serial);
                Sleep(1);
            }
            throw std::runtime_error("No WGC lifetime frame within bounded wait.");
        };
        auto waitKnown=[&](unsigned generation,std::initializer_list<unsigned> previous) {
            const auto start=Clock::now();
            for(unsigned attempt=0;attempt<32 && ms(start)<5000;++attempt) {
                auto candidate=waitFrame(start);
                const auto current=reference.compare(candidate->texture.get(),generation);
                if(current.samples && !current.mismatches)return candidate;
                bool knownOlder=false;
                for(const auto prior:previous) {
                    const auto old=reference.compare(candidate->texture.get(),prior);
                    if(old.samples && !old.mismatches) {
                        knownOlder=true;++knownOlderFrames;
                        std::cout << "{\"event\":\"known_queued_source\",\"id\":" << candidate->id
                            << ",\"expected_generation\":" << generation << ",\"observed_declared_generation\":" << prior << "}\n";
                        break;
                    }
                }
                if(!knownOlder)throw std::runtime_error("Unexpected source mismatch during lifetime transition; not waived as an old frame.");
                candidate->close();
            }
            throw std::runtime_error("Current source not observed within bounded queue transition.");
        };
        auto verify=[&](HeldProbeFrame& held,unsigned generation,const std::function<void()>& whileBlocked=std::function<void()>{}) {
            ProbeSum measured{};
            const bool read=inspect(held.texture.get(),device.bridge.get(),false,{},false,generation,&measured,whileBlocked);
            const auto direct=reference.compare(held.texture.get(),generation);
            const bool agree=same_marker_metrics(measured,direct) && same_canonical_summary(measured,direct);
            std::cout << "{\"event\":\"held_frame_validation\",\"id\":" << held.id << ",\"generation\":" << generation
                << ",\"source_equal\":" << (read?"true":"false") << ",\"d3d_cuda_equal\":" << (agree?"true":"false") << "}\n";
            return read && agree && direct.samples && !direct.mismatches;
        };
        std::vector<std::unique_ptr<HeldProbeFrame>> held;held.reserve(3);
        held.push_back(waitFrame(Clock::now()));
        bool extraFrame=false;
        double pressureMs=0;
        const bool stableFirst=verify(*held[0],1,[&] {
            source.set_generation(2);winrt::check_hresult(DwmFlush());held.push_back(waitKnown(2,{1}));
            source.set_generation(3);winrt::check_hresult(DwmFlush());held.push_back(waitKnown(3,{1,2}));
            const auto pressureStart=Clock::now();
            source.set_generation(4);winrt::check_hresult(DwmFlush());
            // An explicit source-pressure interval, never counted as OCR service
            // cost. CUDA readers wait on a fence without occupying a spin kernel.
            while(ms(pressureStart)<100) { pump();Sleep(1); }
            if(auto extra=pool.TryGetNextFrame()) {
                extraFrame=true;auto observed=std::make_unique<HeldProbeFrame>(std::move(extra),++serial);observed->close();
            }
            pressureMs=ms(pressureStart);
        });
        const bool stableSecond=verify(*held[1],2),stableThird=verify(*held[2],3);
        held[1]->close();
        source.set_generation(5);winrt::check_hresult(DwmFlush());
        auto recovered=waitKnown(5,{1,2,3,4});
        const bool recovery=verify(*recovered,5);
        const bool stillFirst=verify(*held[0],1),stillThird=verify(*held[2],3);
        recovered->close();held[2]->close();held[0]->close();held.clear();
        session.Close();pool.Close();
        const bool stable=stableFirst && stableSecond && stableThird && stillFirst && stillThird;
        passed=stable && recovery && passed;
        std::cout << "{\"event\":\"actual_lifetime_monitor_result\",\"monitor_index\":" << index
            << ",\"pool_configured_buffers\":3,\"retained_frame_limit\":3,\"probe_peak_acquired_frames\":" << (extraFrame?4:3)
            << ",\"extra_frame_while_limit_held\":" << (extraFrame?"true":"false") << ",\"source_pressure_ms\":" << pressureMs
            << ",\"known_older_frames\":" << knownOlderFrames << ",\"held_sources_stable\":" << (stable?"true":"false")
            << ",\"recovery_passed\":" << (recovery?"true":"false") << ",\"capture_closed\":true,\"loaded_gpu_ownership_claim\":false}\n";
    }
    std::cout << "{\"event\":\"actual_lifetime_result\",\"passed\":" << (passed?"true":"false")
        << ",\"producer_sync_qualified\":false,\"full_s11_lifetime_qualified\":false}\n";
    return passed;
}

bool capture_all(bool fp16, bool markers=false,bool gpuCopy=false) {
    if (!GraphicsCaptureSession::IsSupported()) throw std::runtime_error("WGC unsupported.");
    std::vector<HMONITOR> monitors;
    winrt::check_bool(EnumDisplayMonitors(nullptr, nullptr, collect_monitor, reinterpret_cast<LPARAM>(&monitors)));
    if (monitors.empty()) throw std::runtime_error("No enabled monitor.");
    bool passed = true;
    std::atomic<bool> ownerAbort{};
    for (size_t index = 0; index < monitors.size(); ++index) {
        auto device = make_device(monitors[index],!gpuCopy);
        std::unique_ptr<D3DMarkerReference> sourceReference;
        if(markers)sourceReference=std::make_unique<D3DMarkerReference>(device.d3d.get());
        std::unique_ptr<GpuCopyProbe> copier;
        if(gpuCopy)copier=std::make_unique<GpuCopyProbe>(device.d3d.get());
      for(const unsigned generation : (markers ? std::vector<unsigned>{1,2} : std::vector<unsigned>{0})) {
        if(ownerAbort.load())throw std::runtime_error("Source test closed by owner; no next pattern.");
        std::unique_ptr<MarkerWindow> source;
        if(markers) {
            MONITORINFO info{};info.cbSize=sizeof(info);
            winrt::check_bool(GetMonitorInfoW(monitors[index],&info));
            source=std::make_unique<MarkerWindow>(info.rcMonitor,generation,MarkerVisibility::desktop,&ownerAbort);
            winrt::check_hresult(DwmFlush());
        }
        auto dxgi = device.d3d.as<IDXGIDevice>();
        winrt::com_ptr<IInspectable> inspectable;
        winrt::check_hresult(CreateDirect3D11DeviceFromDXGIDevice(dxgi.get(), inspectable.put()));
        auto winrtDevice = inspectable.as<IDirect3DDevice>();
        auto interop = winrt::get_activation_factory<GraphicsCaptureItem, IGraphicsCaptureItemInterop>();
        GraphicsCaptureItem item{nullptr};
        winrt::check_hresult(interop->CreateForMonitor(monitors[index], winrt::guid_of<GraphicsCaptureItem>(), winrt::put_abi(item)));
        auto pool = Direct3D11CaptureFramePool::CreateFreeThreaded(winrtDevice,
            fp16 ? DirectXPixelFormat::R16G16B16A16Float : DirectXPixelFormat::B8G8R8A8UIntNormalized, 3, item.Size());
        auto session = pool.CreateCaptureSession(item);
        if (winrt::Windows::Foundation::Metadata::ApiInformation::IsPropertyPresent(
            L"Windows.Graphics.Capture.GraphicsCaptureSession", L"IsCursorCaptureEnabled")) session.IsCursorCaptureEnabled(false);
        // Retain the OS border. No identity/consent or persistent-setting changes.
        session.StartCapture();
        const auto start = Clock::now();
        Direct3D11CaptureFrame frame{nullptr};
        while (!(frame = pool.TryGetNextFrame()) && ms(start) < 5000.0) {
            if(source){source->pump();if(!source->open())throw std::runtime_error("Source test closed by owner.");}
            Sleep(10);
        }
        if (!frame) throw std::runtime_error("No fresh WGC frame within timeout.");
        std::cout << "{\"event\":\"actual_wgc_frame\",\"monitor_index\":" << index
            << ",\"source_100ns\":" << frame.SystemRelativeTime().count() << ",\"first_frame_ms\":" << ms(start) << "}\n";
        auto access = frame.Surface().as<::Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess>();
        com_ptr<ID3D11Texture2D> texture;
        winrt::check_hresult(access->GetInterface(__uuidof(ID3D11Texture2D), texture.put_void()));
        D3D11_TEXTURE2D_DESC textureDesc{};texture->GetDesc(&textureDesc);
        const auto content=frame.ContentSize();
        if(content.Width<=0 || content.Height<=0 || static_cast<UINT>(content.Width)!=textureDesc.Width ||
            static_cast<UINT>(content.Height)!=textureDesc.Height)throw std::runtime_error("Incomplete capture content; refusing undefined pixels.");
        auto cancelBeforeReaders=[&] {
            if(!ownerAbort.load())return;
            // Here no CUDA readers exist. If a GPU copy ran, its receipt is
            // already proved; stop before submitting a new validation stage.
            texture=nullptr;access=nullptr;
            if(frame){frame.Close();frame=nullptr;}
            session.Close();pool.Close();
            throw std::runtime_error("Source test closed by owner before CUDA dispatch.");
        };
        cancelBeforeReaders();
        std::uint64_t copiedBytes=0;
        if(copier) {
            const auto copy=copier->copy(texture.get());copiedBytes=copy.bytes;
            if(!copy.timestamp_valid)passed=false;
            // The OS frame is returned on the proved D3D11 copy receipt, before
            // any CUDA reader starts on the separate application allocation.
            texture=nullptr;access=nullptr;frame.Close();frame=nullptr;
            texture.copy_from(copier->texture());
            std::cout << "{\"event\":\"capture_returned_before_cuda\",\"copy_completion_proved\":true,\"frame_gpu_copy_bytes\":"
                << copiedBytes << ",\"cpu_image_bytes\":0}\n" << std::flush;
        }
        cancelBeforeReaders();
        ProbeSum measured{};
        const bool cudaPassed=inspect(texture.get(), device.bridge.get(), false, {}, true,generation,&measured,{},copiedBytes);
        bool referencePassed=true;
        if(sourceReference) {
            // Run after CUDA has completed, so this extra D3D11 completion
            // cannot silently supply a new readiness barrier to its CUDA read.
            const auto direct=sourceReference->compare(texture.get(),generation);
            const bool agree=same_marker_metrics(measured,direct);
            const bool canonicalAgree=same_canonical_summary(measured,direct);
            referencePassed=agree && canonicalAgree && direct.samples && !direct.mismatches;
            std::cout << "{\"event\":\"d3d_cuda_marker_agreement\",\"generation\":" << generation
                << ",\"metrics_equal\":" << (agree?"true":"false") << ",\"canonical_summaries_equal\":" << (canonicalAgree?"true":"false")
                << ",\"allocation\":\"" << (gpuCopy?"owned_gpu_copy":"held_wgc_surface") << '"'
                << ",\"d3d_after_cuda\":true}\n";
        }
        passed = cudaPassed && referencePassed && passed;
        texture = nullptr; access = nullptr;
        if(frame){frame.Close();frame=nullptr;}
        session.Close(); pool.Close();
        if(ownerAbort.load())throw std::runtime_error("Source test closed by owner after safe GPU drain.");
      }
    }
    std::cout << "{\"event\":\"actual_capture_result\",\"reads_passed\":" << (passed ? "true" : "false")
        << ",\"original_capture_allocation_read\":" << (gpuCopy?"false":"true")
        << ",\"gpu_resident_copy_path\":" << (gpuCopy?"true":"false")
        << ",\"s1_source_qualified\":false,\"full_s11_lifetime_qualified\":false}\n";
    return passed;
}
int main(int argc, char** argv) {
    try {
        winrt::init_apartment(winrt::apartment_type::multi_threaded);
        if (argc == 2 && std::string_view(argv[1]) == "--offscreen") return offscreen() ? 0 : 1;
        if(argc==2 && std::string_view(argv[1])=="--offscreen-copy-bench")return copy_benchmark()?0:1;
        if(argc==2 && std::string_view(argv[1])=="--offscreen-copy-pool") {
            auto device=make_device(nullptr,false);return owned_copy_pool_probe(device.d3d.get())?0:1;
        }
        if(argc==3 && std::string_view(argv[1])=="--wgc-lifetime" && std::string_view(argv[2])=="--desktop-reserved")
        {
            std::cerr << "Live fence-gate experiment disabled after retained timeout; continue offscreen investigation.\n";
            return 77;
        }
        if ((argc == 3 || argc == 4) && (std::string_view(argv[1]) == "--wgc" || std::string_view(argv[1]) == "--wgc-markers" ||
            std::string_view(argv[1])=="--wgc-copy" || std::string_view(argv[1])=="--wgc-copy-markers") &&
            std::string_view(argv[2]) == "--desktop-reserved") {
            const bool fp16 = argc == 4 && std::string_view(argv[3]) == "--fp16";
            if (argc == 4 && !fp16) return 2;
            const bool markers=std::string_view(argv[1])=="--wgc-markers" || std::string_view(argv[1])=="--wgc-copy-markers";
            const bool copy=std::string_view(argv[1])=="--wgc-copy" || std::string_view(argv[1])=="--wgc-copy-markers";
            if(markers && fp16)return 2;
            return capture_all(fp16,markers,copy) ? 0 : 1;
        }
        std::cerr << "Use --offscreen, --offscreen-copy-bench or --offscreen-copy-pool without desktop capture. GUI modes --wgc[-copy] [--fp16] and --wgc[-copy]-markers require --desktop-reserved.\n";
        return 77;
    } catch (const winrt::hresult_error& error) {
        std::cerr << "{\"event\":\"platform_error\",\"hresult\":" << error.code().value << "}\n";
        return 1;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
