#include "setup_core.hpp"
#include "setup_protocol.hpp"
#include "capture.hpp"
#include "engine.hpp"
#include "pipeline.hpp"
#include <okuread/prototype/gpu.hpp>
#include <okuread/prototype/packaged_gpu.hpp>
#include <atomic>
#include <set>
#include <cmath>
#include <optional>

using namespace okuread;
using namespace okuread::setup;
using namespace okuread::prototype;
namespace {
#ifdef OKUREAD_HAS_DIRECTML_WORKER
int compatible_device(const setup::Cancel& cancel) {
    cancelled(cancel);
    int count{};
    const auto result=cudaGetDeviceCount(&count);
    cancelled(cancel);
    // Compatibility is queried before any model or device work. A driver
    // that cannot initialize is a normal decline on a DirectML installation.
    if(result!=cudaSuccess)return -1;
    return first_compatible_device(count,[](int device) {
        cudaDeviceProp properties{};
        if(cudaGetDeviceProperties(&properties,device)!=cudaSuccess)return false;
        return packaged_gpu(properties.major*10+properties.minor);
    },cancel);
}
#endif
void send(HANDLE pipe,Stage stage,unsigned device,unsigned devices) {
    Message message;message.stage=stage;message.device=device;message.devices=devices;
    int driver{};check(cudaDriverGetVersion(&driver),"setup_driver_version");message.driver=static_cast<unsigned>(driver);
    cudaDeviceProp properties{};check(cudaGetDeviceProperties(&properties,static_cast<int>(device)),"setup_device_properties");
    message.major=static_cast<unsigned>(properties.major);message.minor=static_cast<unsigned>(properties.minor);
    constexpr char digits[]="0123456789abcdef";const auto* uuid=reinterpret_cast<const unsigned char*>(&properties.uuid);
    for(size_t i=0;i<16;++i){message.uuid[2*i]=digits[uuid[i]>>4];message.uuid[2*i+1]=digits[uuid[i]&15];}
    DWORD written{};require(WriteFile(pipe,&message,sizeof(message),&written,nullptr)!=FALSE && written==sizeof(message),"Setup status could not be delivered.");
}
void custom_kernel_smoke(Stream& stream) {
    constexpr int width=32,height=32;
    DeviceBuffer<float> map;DeviceBuffer<int> labels;DeviceBuffer<gpu::Component> components;DeviceBuffer<gpu::Quad> quads;DeviceBuffer<gpu::DetectionStatus> status;
    check(cudaMemsetAsync(map.reserve(width*height),0,width*height*sizeof(float),stream.get()),"setup_clear_map");
    gpu::Detect(map.get(),width,height,width,height,labels.reserve(width*height),components.reserve(width*height),quads.reserve(gpu::detection_capacity),status.reserve(1),stream.get());
    gpu::DetectionStatus result{};check(cudaMemcpyAsync(&result,status.get(),sizeof(result),cudaMemcpyDeviceToHost,stream.get()),"setup_numeric_kernel_status");stream.wait();
    require(result.eligible==0 && result.invalid_probability==0 && result.above_threshold==0,"OkuRead's CUDA kernels failed the compatibility check.");
}
void engine_smoke(Engine& engine,bool detector,Stream& stream) {
    const std::array<std::int64_t,4> shape{detector?1:8,3,detector?32:48,detector?32:1024};
    const auto binding=engine.bind(shape);const auto count=static_cast<size_t>(shape[0]*shape[1]*shape[2]*shape[3]);
    check(cudaMemsetAsync(binding.input,0,count*sizeof(float),stream.get()),"setup_clear_input");engine.enqueue(stream.get());stream.wait();
    // Only generated numeric outputs; no screenshot, capture or recognized text.
    std::array<float,8> sample{};check(cudaMemcpy(sample.data(),binding.output,sizeof(sample),cudaMemcpyDeviceToHost),"setup_numeric_model_status");
    for(const auto value:sample)require(std::isfinite(value),"A prepared Medium engine returned an invalid numeric output.");
}
}
int wmain(int argc,wchar_t** argv) {
    SetErrorMode(SEM_FAILCRITICALERRORS|SEM_NOGPFAULTERRORBOX);
    try {
        require(argc==6,"Invalid setup helper request.");
        const std::wstring mode=argv[1];
        const fs::path data=argv[2];const std::wstring channel=argv[3],event=argv[4],expected_id=argv[5];
        require(channel.starts_with(L"\\\\.\\pipe\\OkuReadSetup-") && event.starts_with(L"Global\\OkuReadSetup-"),"Invalid setup channel.");
        require(expected_id.size()==32 && expected_id.find_first_not_of(L"0123456789abcdef")==std::wstring::npos && data.filename()==expected_id,"Invalid staged generation.");
        ordinary_ancestors(data);
        Handle cancel_event(OpenEventW(SYNCHRONIZE,FALSE,event.c_str()));require(cancel_event.valid(),"The setup cancellation channel is unavailable.");
        Handle pipe(CreateFileW(channel.c_str(),GENERIC_WRITE,0,nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr));require(pipe.valid(),"The setup progress channel is unavailable.");
        const setup::Cancel cancel=[&]{return WaitForSingleObject(cancel_event.get(),0)==WAIT_OBJECT_0;};
#ifdef OKUREAD_HAS_DIRECTML_WORKER
        // Ordinary setup must work without a desktop or an enabled display.
        if(mode==L"compatibility") {
            const auto device=compatible_device(cancel);
            if(device<0)return static_cast<int>(accelerator::unavailable);
            send(pipe.get(),Stage::ready,static_cast<unsigned>(device),1);
            return 0;
        }
#endif
        require(mode==L"probe" || mode==L"prepare" || mode==L"inspect","Invalid setup helper mode.");
        winrt::init_apartment(winrt::apartment_type::multi_threaded);
#ifdef OKUREAD_HAS_DIRECTML_WORKER
        // A missing CUDA driver or display route is normal on DirectML systems.
        // Only the initial inventory can decline preparation. Preserve errors
        // during engine building, inspection and cancellation.
        std::optional<Capture> inventory;
        std::vector<Monitor> monitors;
        try { monitors=inventory.emplace().inventory(); }
        catch(const std::exception& failure) {
            if(mode!=L"probe" || !accelerator::unsupported_cuda(failure.what()))throw;
            cancelled(cancel);
            return static_cast<int>(accelerator::unavailable);
        }
#else
        Capture inventory;
        const auto monitors=inventory.inventory();
#endif
        require(!monitors.empty(),"No enabled monitor is available for GPU configuration.");
        std::set<int> devices;for(const auto& monitor:monitors)devices.insert(monitor.route.cuda_device);
        for(const auto device:devices){
            cancelled(cancel);select_device(device);cudaDeviceProp properties{};check(cudaGetDeviceProperties(&properties,device),"setup_device");
            const int sm=properties.major*10+properties.minor;
            require(packaged_gpu(sm),"This GPU architecture is not included in the current OkuRead build.");
            send(pipe.get(),Stage::inventory,static_cast<unsigned>(device),static_cast<unsigned>(devices.size()));
            Stream stream;custom_kernel_smoke(stream);
            if(mode==L"probe")continue;
            (void)load_dictionary(data);
            for(const bool detector:{true,false}){
                cancelled(cancel);
                send(pipe.get(),mode==L"inspect"?(detector?Stage::smoke_detector:Stage::smoke_recognizer):(detector?Stage::detector:Stage::recognizer),static_cast<unsigned>(device),static_cast<unsigned>(devices.size()));
                Engine engine(data,detector,device,stream.get(),mode==L"prepare",cancel,[](const std::string&){ });
                if(mode==L"inspect")engine_smoke(engine,detector,stream);
                stream.wait();cancelled(cancel);
            }
            if(mode==L"prepare"){
                send(pipe.get(),Stage::optional_models,static_cast<unsigned>(device),static_cast<unsigned>(devices.size()));
                // Prepare the optional Tiny detector and Small recognizer one at
                // a time, without reloading both Medium engines into a reading
                // pipeline. As in that pipeline, an optional model that is not
                // installed or does not fit never fails setup.
                for(const bool detector:{true,false}){
                    cancelled(cancel);
                    try {
                        struct OptionalAllocation {bool old=optional_model_allocation;OptionalAllocation(){optional_model_allocation=true;}~OptionalAllocation(){optional_model_allocation=old;}} allocation_scope;
                        Engine engine(data,detector,device,stream.get(),true,cancel,[](const std::string&){},EnginePrecision::preferred,nullptr,false,{},detector,!detector);
                        stream.wait();
                    } catch(const std::exception&) { stream.wait(); }
                }
                cancelled(cancel);
            }
            if(mode==L"inspect"){
                // A pair of individually loadable plans is insufficient: use
                // the same simultaneous Medium pipeline and headroom policy
                // as the reading worker, without taking any screenshot.
                size_t before{},after{},total{};
                check(cudaMemGetInfo(&before,&total),"setup_pipeline_before");
                require(before>=1024ULL*1024*1024,"Free GPU memory is too low to keep both Medium models ready.");
                Pipeline pipeline(data,device,[](const std::string&){},nullptr,StreamPriority::normal,cancel,true);
                check(cudaMemGetInfo(&after,&total),"setup_pipeline_after");
                require(after>=512ULL*1024*1024 && (before<=after || before-after<=1536ULL*1024*1024),"The Medium pipeline exceeds this GPU's memory budget.");
                if((before>after?before-after:0)+pipeline.replay_reservation_bytes()>1536ULL*1024*1024)pipeline.disable_replay_before_inference();
                pipeline.wait();cancelled(cancel);
            }
        }
        send(pipe.get(),Stage::ready,static_cast<unsigned>(*devices.begin()),static_cast<unsigned>(devices.size()));return 0;
    }catch(const setup::Cancelled&){return ERROR_INSTALL_USEREXIT;}
    catch(const winrt::hresult_error& error){
        std::fprintf(stderr,"OkuRead setup helper graphics error 0x%08X\n",static_cast<unsigned>(error.code().value));
        return ERROR_INSTALL_FAILURE;
    }
    catch(const std::exception& error){std::fprintf(stderr,"OkuRead setup helper: %s\n",error.what());return ERROR_INSTALL_FAILURE;}
    catch(...){std::fprintf(stderr,"OkuRead GPU setup failed.\n");return ERROR_INSTALL_FAILURE;}
}
