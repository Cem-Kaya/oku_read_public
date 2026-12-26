// ORP3 worker for Vulkan (ncnn). Follows tools/directml/worker_main.cpp: only
// the read command can start a capture session, and every frame, its analysis
// and all intermediate tensors stay on the selected GPU.
#include "accelerator.hpp"
#include "model_pins.hpp"
#include "monitor_inventory.hpp"
#include "ocr_pipeline.hpp"
#include "read_failure.hpp"
#include "win_capture.hpp"
#include "worker_channel.hpp"
#include "worker_snapshot_wire.hpp"
#include <okuread/ocr/install_paths.hpp>
#include <okuread/ocr/verified_file.hpp>
#include <dxgi1_6.h>
#include <winrt/base.h>
#include <bit>
#include <chrono>
#include <memory>

namespace {
using namespace okuread;
using namespace okuread::prototype;
using namespace okuread::vulkan;
using namespace okuread::gpu_ocr;
using Clock = std::chrono::steady_clock;

double elapsed(Clock::time_point start) {
    return std::chrono::duration<double,std::milli>(Clock::now()-start).count();
}

// vulkan-1.dll belongs to the graphics driver and is delay-loaded, so a PC
// without it declines instead of failing to start. Loading it from System32
// first also settles which copy ncnn and the delay loader get.
void load_vulkan() {
    // Overlay and recording apps register layers that load into every Vulkan
    // process. Keep them out of the one that handles screen pixels.
    constexpr auto layers=L"VK_LOADER_LAYERS_DISABLE";
    if (!GetEnvironmentVariableW(layers,nullptr,0)) SetEnvironmentVariableW(layers,L"~implicit~");
    if (!LoadLibraryExW(L"vulkan-1.dll",nullptr,LOAD_LIBRARY_SEARCH_SYSTEM32))
        throw NoDeviceError("No Vulkan driver is installed.");
}

winrt::com_ptr<IDXGIAdapter3> adapter_for(const DeviceInfo& info) {
    winrt::com_ptr<IDXGIFactory4> factory;
    winrt::check_hresult(CreateDXGIFactory1(__uuidof(IDXGIFactory4),factory.put_void()));
    winrt::com_ptr<IDXGIAdapter3> adapter;
    winrt::check_hresult(factory->EnumAdapterByLuid(std::bit_cast<LUID>(info.adapter_luid),
                                                   __uuidof(IDXGIAdapter3),adapter.put_void()));
    return adapter;
}

// Creates and drops the device a read would use. Loads no model and touches
// no monitor, window or capture API.
void require_device() {
    try {
        VkPhysicalDevice chosen{};
        VkInstance owner{};
        const NcnnRuntime device([&](void* instance,std::span<void* const> candidates)->void* {
            std::vector<VkPhysicalDevice> devices;
            for (void* candidate : candidates) devices.push_back(static_cast<VkPhysicalDevice>(candidate));
            ContextOptions options;
            options.preference=DevicePreference::capture_gpu;
            owner=static_cast<VkInstance>(instance);
            return chosen=Context::select_physical_device(owner,devices,options);
        });
        const auto& handles=device.handles();
        ContextOptions borrowed;
        borrowed.borrowed={owner,chosen,static_cast<VkDevice>(handles.device),
                           static_cast<VkQueue>(handles.queue),handles.queue_family};
        const Context context(borrowed);
        if (!vkGetDeviceProcAddr(context.device(),"vkGetMemoryWin32HandlePropertiesKHR"))
            throw NoDeviceError("The Vulkan device cannot import textures.");
        (void)adapter_for(context.device_info());
    } catch (const NoDeviceError&) {
        throw;
    } catch (const std::runtime_error& error) {
        throw NoDeviceError(error.what());
    } catch (const winrt::hresult_error&) {
        throw NoDeviceError("No matching display adapter.");
    }
}

OcrPipelineConfig verified_config() {
    const auto root=installation::module_directory()/L"models";
    OcrPipelineConfig config;
    config.vulkan_preference=DevicePreference::capture_gpu;
    config.dictionary=root/L"rec/medium/dictionary.bin";
    const auto manifest=root/L"ncnn/manifest.json";
    installation::ordinary_path(manifest);
    load_ncnn_manifest(manifest,"det/medium","rec/medium",config,kManifestSha256,"rec/small","det/tiny");
    for (const auto* path : {&config.det_param,&config.det_bin,&config.rec_param,&config.rec_bin,&config.dictionary,
                             &config.small_recognizer.param,&config.small_recognizer.bin,
                             &config.tiny_detector.param,&config.tiny_detector.bin})
        installation::ordinary_path(*path);
    return config;
}

// Declaration order keeps every capture resource inside the device lifetime.
// One command loop owns both users of the compute queue.
struct Runtime {
    OcrPipeline pipeline;
    WinCapturer capture;
    winrt::com_ptr<IDXGIAdapter3> adapter;
    explicit Runtime(const OcrPipelineConfig& config)
        : pipeline(config), capture(pipeline.context()), adapter(adapter_for(pipeline.compute_device())) {}

    // Windows counts this process's allocations from every graphics API.
    // Zero when the usage is unknown or already above what Windows allows.
    std::uint64_t resident_bytes() const noexcept {
        std::uint64_t total{};
        for (const auto group : {DXGI_MEMORY_SEGMENT_GROUP_LOCAL,DXGI_MEMORY_SEGMENT_GROUP_NON_LOCAL}) {
            DXGI_QUERY_VIDEO_MEMORY_INFO memory{};
            if (FAILED(adapter->QueryVideoMemoryInfo(0,group,&memory)) || memory.CurrentUsage>memory.Budget) return 0;
            total+=memory.CurrentUsage;
        }
        return total;
    }
};

// The pipeline has already dropped its scratch, so what remains is the models.
// Unavailable accounting disallows residency, never a one-shot read.
bool can_retain(const Runtime& runtime,const Commands& commands) noexcept {
    if (!commands.keep) return false;
    const auto used=runtime.resident_bytes();
    return used && used<=std::uint64_t{commands.budget_mib.load()}<<20;
}

struct Screens {
#ifndef OKUREAD_INSTALLED_LAYOUT
    std::optional<std::filesystem::path> fixture;
#endif
    std::vector<Monitor> inventory() const {
#ifndef OKUREAD_INSTALLED_LAYOUT
        if (fixture) {
            Monitor left{},right{};
            left.desktop={-640,0,640,192};
            right.desktop={0,0,640,192};
            return {left,right};
        }
#endif
        return monitor_inventory();
    }

    Buffer read(Runtime& runtime,const Monitor& monitor,WinCaptureTiming& timing,
                const std::function<bool()>& cancelled) const {
        const auto [x,y,width,height]=monitor.desktop;
#ifndef OKUREAD_INSTALLED_LAYOUT
        if (fixture) {
            // Generated BGRA test. No monitor lookup, capture item or session.
            const auto size=static_cast<std::size_t>(width)*height*4;
            const auto pixels=read_verified(*fixture,size);
            if (pixels.bytes.size()!=size) throw std::runtime_error("Invalid fixture size.");
            winrt::com_ptr<ID3D11Device> device;
            winrt::check_hresult(D3D11CreateDevice(runtime.adapter.get(),D3D_DRIVER_TYPE_UNKNOWN,nullptr,
                D3D11_CREATE_DEVICE_BGRA_SUPPORT,nullptr,0,D3D11_SDK_VERSION,device.put(),nullptr,nullptr));
            D3D11_TEXTURE2D_DESC desc{};
            desc.Width=width;
            desc.Height=height;
            desc.MipLevels=desc.ArraySize=desc.SampleDesc.Count=1;
            desc.Format=DXGI_FORMAT_B8G8R8A8_UNORM;
            desc.BindFlags=D3D11_BIND_SHADER_RESOURCE;
            D3D11_SUBRESOURCE_DATA data{pixels.bytes.data(),static_cast<UINT>(width*4),0};
            winrt::com_ptr<ID3D11Texture2D> texture;
            winrt::check_hresult(device->CreateTexture2D(&desc,&data,texture.put()));
            return runtime.capture.import_texture(texture.get(),timing);
        }
#endif
        if (!monitor.handle) throw std::runtime_error(worker_message::display_configuration_changed);
        return runtime.capture.capture_monitor(monitor.handle,width,height,timing,cancelled);
    }
};

int serve(const Screens& screens) {
    winrt::init_apartment(winrt::apartment_type::multi_threaded);
    // A decline is terminal before ORP3 readiness.
    require_device();
    Channel channel;
    Commands commands;
    CommandReader input(commands);
    std::unique_ptr<Runtime> runtime;
    channel.message(ipc::Kind::ready,{},"Ready. Capture and OCR are stopped.");
    while (!commands.quit) {
        ipc::Command command;
        std::uint64_t generation{};
        {
            std::unique_lock lock(commands.mutex);
            commands.cv.wait(lock,[&]{
                return commands.quit || commands.pending || commands.reconfigure ||
                       commands.purge || commands.release_targets;
            });
            if (commands.quit) break;
            commands.release_targets=false; // No pixel storage survives a read.
            commands.purge=false;
            if (commands.reconfigure) {
                commands.reconfigure=false;
                if (runtime && !can_retain(*runtime,commands)) runtime.reset();
                const auto token=commands.residency_token;
                if (!token.session && token.request) {
                    const ipc::ResidencyState state{0,runtime?1U:0U,commands.keep_memory.load()};
                    channel.send(ipc::Kind::residency_state,state.encode_for(token));
                }
            }
            if (!commands.pending) continue;
            command=*commands.pending;
            commands.pending.reset();
            generation=commands.generation;
        }
        if (command.kind==ipc::Kind::cancel) {
            channel.message(ipc::Kind::cancelled,command.token,"Request cancelled.");
            continue;
        }
        const auto cancelled=[&]{return commands.quit || commands.generation!=generation;};
        const auto token=command.token;
        if (command.kind==ipc::Kind::preload && command.parameter==0xf100) {
            channel.message(ipc::Kind::status,token,"Private wake drained.");
            continue;
        }
        const char* failure=worker_message::gpu_unavailable;
        bool can_reuse=false;
        ipc::WorkerTiming timing;
        try {
            const auto begin=Clock::now();
            if (!runtime) {
                failure=worker_message::model_changed;
                const auto config=verified_config();
                failure=worker_message::gpu_unavailable;
                runtime=std::make_unique<Runtime>(config);
            }
            timing.milliseconds[ipc::WorkerTiming::models]=elapsed(begin);
            if (cancelled()) throw OcrCancelled();
            if (command.kind==ipc::Kind::preload || command.kind==ipc::Kind::prepare) {
                // ncnn's graphs accept every tile size, so unlike DirectML
                // there is nothing to compile per monitor.
                if (!can_retain(*runtime,commands)) {
                    runtime.reset();
                    channel.message(ipc::Kind::failure,token,worker_message::gpu_memory_low);
                } else {
                    channel.message(ipc::Kind::prepared,token,"GPU models are ready. Capture and OCR are stopped.");
                }
                continue;
            }
            if (command.kind!=ipc::Kind::read || !token.session || !token.request ||
                command.foreground || (command.parameter & ~3U)) return 2;
            failure=worker_message::display_configuration_changed;
            const auto before=Clock::now();
            const auto monitors=screens.inventory();
            timing.milliseconds[ipc::WorkerTiming::inventory]=elapsed(before);
            timing.monitors=static_cast<unsigned>(monitors.size());
            const auto luid=runtime->pipeline.compute_device().adapter_luid;
            timing.add_frame_adapter(luid);
            std::vector<WorkerSnapshotPage> pages;
            WorkerSnapshotMetrics metrics{};
            for (const auto& monitor : monitors) {
                if (cancelled()) break;
                if (!monitor.paths.empty() && std::none_of(monitor.paths.begin(),monitor.paths.end(),
                        [&](const auto& path){return path.source==luid;})) ++timing.hybrid_monitors;
                failure=worker_message::capture_unavailable;
                const auto start=Clock::now();
                WinCaptureTiming copy{};
                const auto pixels=screens.read(*runtime,monitor,copy,cancelled);
                const auto copy_ms=copy.d3d_copy_ms+copy.vulkan_copy_ms;
                timing.milliseconds[ipc::WorkerTiming::capture]+=elapsed(start);
                metrics.copy_bytes+=copy.copy_bytes;
                metrics.copy_receipt_ms+=copy_ms;
                timing.milliseconds[ipc::WorkerTiming::capture_copy]+=copy_ms;
                timing.milliseconds[ipc::WorkerTiming::capture_first_frame]+=copy.first_frame_ms;
                timing.milliseconds[ipc::WorkerTiming::capture_close]+=copy.close_ms;
                timing.milliseconds[ipc::WorkerTiming::capture_device]+=copy.setup_ms+copy.import_ms;
                if (cancelled()) break;
                failure="Vulkan OCR failed.";
                const auto analyze=Clock::now();
                auto page=runtime->pipeline.analyze_buffer(pixels,monitor.desktop.width,monitor.desktop.height,{},2,true,cancelled);
                timing.milliseconds[ipc::WorkerTiming::ocr]+=elapsed(analyze);
                timing.detector_calls+=page.detector_calls;
                timing.recognizer_calls+=page.recognizer_calls;
                pages.push_back({monitor.desktop,std::move(page.words)});
            }
            if (cancelled()) throw OcrCancelled();
            failure=worker_message::displays_changed;
            const auto topology=Clock::now();
            if (screens.inventory()!=monitors) { can_reuse=true; throw std::runtime_error(failure); }
            timing.milliseconds[ipc::WorkerTiming::topology]=elapsed(topology);
            failure="Invalid OCR result.";
            const auto encode=Clock::now();
            metrics.elapsed_ms=elapsed(begin);
            const auto result=encode_worker_snapshot_payload(token,pages,metrics);
            timing.milliseconds[ipc::WorkerTiming::encode]=elapsed(encode);
            runtime->capture.release_cached_storage();
            if (!can_retain(*runtime,commands)) {
                runtime.reset();
                channel.message(ipc::Kind::status,token,ipc::models_released);
            }
            if (cancelled()) throw OcrCancelled();
            if (command.parameter&1U) channel.send(ipc::Kind::metrics,timing.encode_for(token));
            channel.send(ipc::Kind::result,result);
            continue;
        } catch (const gpu_ocr::ModelVerificationError&) {
            failure=worker_message::model_changed;
        } catch (const OcrCancelled&) {
            can_reuse=true;
        } catch (const FrameCaptureError& error) {
            using Stage=FrameCaptureError::Stage;
            const bool waiting=error.stage==Stage::wait_frame || error.stage==Stage::capture_setup;
            if (error.hresult==E_OUTOFMEMORY)
                failure=worker_message::gpu_memory_low;
            else if (error.stage==Stage::topology)
                failure=worker_message::display_configuration_changed;
            else if (!waiting || error.hresult==DXGI_ERROR_DEVICE_REMOVED ||
                     error.hresult==DXGI_ERROR_DEVICE_RESET || error.hresult==DXGI_ERROR_DEVICE_HUNG)
                failure=worker_message::gpu_unavailable;
            else can_reuse=true;
            if (!cancelled() && (command.parameter&1U) && timing.monitors) {
                using T=ipc::WorkerTiming;
                const auto phase=error.stage==Stage::wait_frame ? T::capture_first_frame :
                    error.stage==Stage::close_capture ? T::capture_close :
                    error.stage==Stage::capture_setup || error.stage==Stage::topology ? T::capture_item : T::capture_copy;
                timing.capture_failure_stage=phase-T::capture_item+1;
                timing.capture_hresult=static_cast<unsigned>(FAILED(error.hresult)?error.hresult:E_FAIL);
                channel.send(ipc::Kind::metrics,timing.encode_for(token));
            }
        } catch (const NoDeviceError&) {
            failure=worker_message::gpu_unavailable;
        } catch (const std::bad_alloc&) {
            failure=worker_message::gpu_memory_low;
        } catch (...) {
            // No paths, vendor error strings or source text cross this boundary.
        }
        if (runtime) runtime->capture.release_cached_storage();
        if (!can_reuse || !runtime || !can_retain(*runtime,commands)) {
            runtime.reset();
            channel.message(ipc::Kind::status,token,ipc::models_released);
        }
        if (cancelled()) channel.message(ipc::Kind::cancelled,token,"Request cancelled.");
        else channel.message(ipc::Kind::failure,token,failure);
    }
    return 0;
}
}

int wmain(int argc,wchar_t** argv) {
    try {
        const std::wstring_view mode=argc>1?argv[1]:L"";
        // Exit code only: 0 when this worker can run here, otherwise unavailable.
        if (argc==2 && mode==L"--probe") {
            load_vulkan();
            require_device();
            (void)verified_config();
            return 0;
        }
        if (argc!=3) return 2;
        Screens screens;
        bool generated=false;
#ifndef OKUREAD_INSTALLED_LAYOUT
        if (mode==L"--generated-bgra") {
            screens.fixture=argv[2];
            generated=true;
        }
#endif
        if (!generated) {
            if (mode!=L"--parent-pid") return 2;
            std::size_t used{};
            if (!std::stoul(argv[2],&used) || used!=wcslen(argv[2])) return 2;
        }
        load_vulkan();
        return serve(screens);
    } catch (const NoDeviceError&) { return accelerator::unavailable; }
      catch (...) { return 1; }
}
