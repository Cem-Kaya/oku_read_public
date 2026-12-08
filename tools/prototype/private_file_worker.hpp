#pragma once
// Opt-in private-desktop fixture. Supplied PNG bytes are the only CPU image
// input. This path cannot initialize OS capture or run on the input desktop.

unsigned private_warmup_schedule(std::uint64_t request) {
    unsigned requested_warmup_calls{};
    wchar_t schedule[512]{};const auto schedule_size=GetEnvironmentVariableW(L"OKUREAD_TEST_WARMUP_SCHEDULE",schedule,512);
    if(schedule_size){
        if(schedule_size>=512 || !request || request>64)throw std::invalid_argument("Private warmup schedule exceeds its bound.");
        std::wstring_view remaining(schedule);for(std::uint64_t i=1;i<request;++i){const auto comma=remaining.find(L',');if(comma==remaining.npos)throw std::invalid_argument("Private warmup schedule ended.");remaining.remove_prefix(comma+1);}
        const auto part=remaining.substr(0,remaining.find(L','));
        if(part.size()!=1 || part[0]<L'0' || part[0]>L'8')throw std::invalid_argument("Private warmup schedule mode is invalid.");
        requested_warmup_calls=static_cast<unsigned>(part[0]-L'0');const wchar_t count_value[]{part[0],0};
        if(!SetEnvironmentVariableW(L"OKUREAD_TEST_REQUEST_WARMUP",requested_warmup_calls?L"1":L"0") || !SetEnvironmentVariableW(L"OKUREAD_TEST_REQUEST_WARMUP_CALLS",count_value))throw std::runtime_error("Private request mode failed.");
    }
    return requested_warmup_calls;
}

struct PrivateFilePixels {
    unsigned width{},height{};
    std::vector<std::byte> bytes;
};
PrivateFilePixels private_file_pixels(const wchar_t* path) {
    const auto factory=winrt::create_instance<IWICImagingFactory>(CLSID_WICImagingFactory);
    winrt::com_ptr<IWICBitmapDecoder> decoder;
    winrt::check_hresult(factory->CreateDecoderFromFilename(path,nullptr,GENERIC_READ,WICDecodeMetadataCacheOnDemand,decoder.put()));
    GUID type{};winrt::check_hresult(decoder->GetContainerFormat(&type));
    if(type!=GUID_ContainerFormatPng)throw std::invalid_argument("PNG fixture required.");
    winrt::com_ptr<IWICBitmapFrameDecode> frame;winrt::check_hresult(decoder->GetFrame(0,frame.put()));
    PrivateFilePixels result;winrt::check_hresult(frame->GetSize(&result.width,&result.height));
    if(!result.width || !result.height || result.width>8192 || result.height>8192 ||
       std::uint64_t(result.width)*result.height>64*1024*1024)throw std::invalid_argument("Private file exceeds its image bound.");
    winrt::com_ptr<IWICFormatConverter> converted;winrt::check_hresult(factory->CreateFormatConverter(converted.put()));
    winrt::check_hresult(converted->Initialize(frame.get(),GUID_WICPixelFormat32bppBGRA,WICBitmapDitherTypeNone,nullptr,0,WICBitmapPaletteTypeCustom));
    result.bytes.resize(std::size_t(result.width)*result.height*4);
    winrt::check_hresult(converted->CopyPixels(nullptr,result.width*4,static_cast<UINT>(result.bytes.size()),reinterpret_cast<BYTE*>(result.bytes.data())));
    return result;
}
int private_file_worker(const wchar_t* path) {
    if(!on_isolated_test_desktop())return 77;
    winrt::init_apartment(winrt::apartment_type::multi_threaded);
    Channel channel;Commands commands;std::atomic_bool input_done{};
    std::thread input([&]{try{commands.read();}catch(...){commands.quit=true;++commands.generation;commands.cv.notify_one();}input_done=true;});
    struct Join {
        Commands& commands;std::thread& input;std::atomic_bool& done;
        ~Join(){commands.quit=true;++commands.generation;while(!done){CancelSynchronousIo(input.native_handle());if(WaitForSingleObject(input.native_handle(),10)==WAIT_OBJECT_0)break;}input.join();}
    } join{commands,input,input_done};
    Models resident;auto& pipeline=resident.pipeline;bool request_hinted{},model_policy=true;
    // Private file study only: the hint may overlap fresh file decode/upload.
    // The trigger owns pipeline inference until joined; analyze never overlaps it.
    struct PrivateImage {
        cudaArray_t array{};cudaSurfaceObject_t surface{};unsigned width{},height{};cudaStream_t upload{};cudaEvent_t ready{};
        ~PrivateImage(){if(upload){cudaStreamSynchronize(upload);cudaStreamDestroy(upload);}if(ready)cudaEventDestroy(ready);if(surface)cudaDestroySurfaceObject(surface);if(array)cudaFreeArray(array);}
    } wake_image;
    std::thread wake_thread;std::atomic_bool wake_stop{};std::exception_ptr wake_error;
    const auto finish_wake=[&]{wake_stop=true;if(wake_thread.joinable())wake_thread.join();};
    struct WakeGuard {std::thread& thread;std::atomic_bool& stop;~WakeGuard(){stop=true;if(thread.joinable())thread.join();}} wake_guard{wake_thread,wake_stop};
    const bool through_image=true;
    channel.message(ipc::Kind::ready,{},"Private supplied-file fixture ready. No capture.");
    while(!commands.quit){
        ipc::Command command;std::uint64_t generation{};
        {
            std::unique_lock lock(commands.mutex);commands.cv.wait(lock,[&]{return commands.quit || commands.pending || commands.reconfigure || commands.purge;});
            if(commands.quit)break;
            if(commands.purge.exchange(false)){finish_wake();if(pipeline)pipeline->clear_verified_cache();request_hinted=false;}
            if(commands.reconfigure){
                commands.reconfigure=false;
                if(model_policy!=commands.extra_models){finish_wake();const auto released=pipeline?pipeline->model_memory_bytes():std::array<size_t,4>{};pipeline.reset();resident.observed_bytes=0;retain_model_bytes(false);model_policy=commands.extra_models;request_hinted=false;model_memory_trace("released",released);}
                retain_model_bytes(commands.keep_memory);
                if(!commands.keep){finish_wake();const auto released=pipeline?pipeline->model_memory_bytes():std::array<size_t,4>{};pipeline.reset();model_memory_trace("released",released);request_hinted=false;}
                if(commands.residency_token.session==0 && commands.residency_token.request!=0){
                    const ipc::ResidencyState state{static_cast<std::uint64_t>(retained_model_bytes()),pipeline?1U:0U,commands.keep_memory.load()};
                    channel.send(ipc::Kind::residency_state,state.encode_for(commands.residency_token));
                }
            }
            if(!commands.pending)continue;
            command=*commands.pending;commands.pending.reset();generation=commands.generation;
        }
        const Cancel cancel=[&]{return commands.quit || commands.generation!=generation;};
        const Progress progress=[&](const std::string& text){if(!cancel())channel.message(ipc::Kind::status,command.token,text);};
        unsigned stage=1;
        try{
            if(command.kind==ipc::Kind::preload){
                if(command.parameter==0xf100 && on_isolated_test_desktop()){
                    (void)private_warmup_schedule(command.token.request);
                    if(pipeline){
                        finish_wake();wake_error={};wake_stop=false;
                        if(through_image){
                            wake_thread=std::thread([&]{try{select_device(0);pipeline->request_wake([&]{return wake_stop.load() || commands.quit.load() || commands.purge.load();});pipeline->wait();}catch(...){wake_error=std::current_exception();}});
                        }else{pipeline->test_request_warmup(cancel);pipeline->wait();}
                        request_hinted=true;
                    }else Pipeline::request_wake_without_models();
                    if(command.token==RequestToken{})channel.message(ipc::Kind::status,{},through_image?"Private scheduled wake started.":"Private scheduled wake drained.");
                    else if(commands.purge && cancel())channel.message(ipc::Kind::cancelled,command.token,"Private wake cancelled and drained.");
                    else channel.message(ipc::Kind::status,command.token,through_image?"Private wake started.":"Private wake drained.");
                    continue; // Hints produce only a drain status, never a snapshot/prepared reply.
                }
                const Cancel cancelled=[&]{return cancel() || !commands.keep.load();};
                if(cancelled())throw std::runtime_error("Private model preload cancelled.");
                load_models(resident,0,cancelled,progress,static_cast<size_t>(commands.budget_mib)*1024*1024,false,{},commands.extra_models);
                const auto cap=std::uint64_t(commands.budget_mib)*1024*1024;
                const auto observed=verified::flag(L"OKUREAD_TEST_PRELOAD_OVER_BUDGET")?cap+1:resident.observed_bytes;
                if(cancelled() || observed>cap){
                    pipeline.reset();resident.observed_bytes=0;
                    throw std::runtime_error("Private models exceed residency preference.");
                }
                Pipeline::prepare_wake(0);
                channel.message(ipc::Kind::prepared,command.token,"Private models ready. No capture or inference.");continue;
            }
            if(command.kind!=ipc::Kind::read)throw std::invalid_argument("Private fixture accepts reads and model preload only.");
            const auto began=std::chrono::steady_clock::now();auto phase=began;ipc::WorkerTiming timing;timing.monitors=1;
            const auto mark=[&](ipc::WorkerTiming::Phase part){timing.milliseconds[part]+=elapsed_ms(phase);phase=std::chrono::steady_clock::now();};
            unsigned component=1;bool visible_preparation{};
            const EnginePreparation preparation=[&](bool,PreparationPhase phase){
                const auto current=component;if(phase==PreparationPhase::ready)++component;
                if(cancel() || !(command.parameter&2U))return;
                if(phase==PreparationPhase::optimizing)visible_preparation=true;
                if(visible_preparation)channel.send(ipc::Kind::preparation_progress,ipc::encode_preparation(command.token,{phase,current,4}));
            };
            load_models(resident,0,cancel,progress,static_cast<size_t>(commands.budget_mib)*1024*1024,(command.parameter&2U)!=0,preparation,commands.extra_models);
            pipeline->verified_cache_epoch(command.token.session);
            mark(ipc::WorkerTiming::models);
            stage=2;
            if(cancel())throw std::runtime_error("Private request cancelled.");
            // Decode and upload the supplied file for every read. No prior
            // published snapshot is reused; bounded verified inference metadata may be reused.
            const auto requested_warmup_calls=private_warmup_schedule(command.token.request);
            if(!request_hinted)pipeline->test_request_warmup();request_hinted=false;
            wchar_t isolated_clock[2]{};
            if(GetEnvironmentVariableW(L"OKUREAD_TEST_CLOCK_LOAD_ONLY",isolated_clock,2)==1 && isolated_clock[0]==L'1'){
                pipeline->wait();wchar_t load_path[1024]{};const auto length=GetEnvironmentVariableW(L"OKUREAD_TEST_CLOCK_LOAD_TRACE",load_path,1024);
                const std::wstring name(load_path);
                if(!length || length>=1024 || !name.starts_with(L"Z:\\Projects\\OkuRead\\local-work-data\\evidence\\") || name.find(L"..")!=name.npos)throw std::invalid_argument("Clock stop trace path invalid.");
                LARGE_INTEGER tick{},frequency{};QueryPerformanceCounter(&tick);QueryPerformanceFrequency(&frequency);
                {std::ofstream log(std::filesystem::path(name),std::ios::app);log<<std::format("{{\"event\":\"clock_load_stopped\",\"pid\":{},\"request\":{},\"tick_ms\":{},\"qpc\":{},\"qpc_frequency\":{}}}\n",GetCurrentProcessId(),command.token.request,GetTickCount64(),tick.QuadPart,frequency.QuadPart);if(!log)throw std::runtime_error("Clock stop trace write failed.");}
                Sleep(5000); // Isolate decay before any file decode, upload or OCR.
            }
            const auto pixels=private_file_pixels(path);
            stage=3;
            if(through_image && wake_image.array && (wake_image.width!=pixels.width || wake_image.height!=pixels.height)){
                finish_wake();pipeline->wait();cudaDestroySurfaceObject(wake_image.surface);cudaFreeArray(wake_image.array);wake_image.surface=0;wake_image.array=nullptr;
            }
            // TensorRT may capture its inference stream. File copies and image-ready
            // events must never enter that capture or a later scratch replay.
            if(through_image && !wake_image.upload){
                finish_wake();pipeline->wait();
                check(cudaStreamCreateWithFlags(&wake_image.upload,cudaStreamNonBlocking),"private_upload_stream");
                check(cudaEventCreateWithFlags(&wake_image.ready,cudaEventDisableTiming),"private_upload_ready");
            }
            const auto upload_stream=through_image?wake_image.upload:pipeline->stream();
            cudaArray_t array=through_image?wake_image.array:nullptr;cudaSurfaceObject_t surface=through_image?wake_image.surface:0;
            struct Release {
                cudaArray_t& array;cudaSurfaceObject_t& surface;Pipeline& pipeline;bool keep;cudaStream_t upload;
                ~Release(){if(keep)cudaStreamSynchronize(upload);pipeline.wait();if(!keep){if(surface)cudaDestroySurfaceObject(surface);if(array)cudaFreeArray(array);}}
            } release{array,surface,*pipeline,through_image,upload_stream};
            const cudaChannelFormatDesc format{8,8,8,8,cudaChannelFormatKindUnsigned};
            if(!array){check(cudaMallocArray(&array,&format,pixels.width,pixels.height,cudaArraySurfaceLoadStore),"private_file_array");if(through_image){wake_image.array=array;wake_image.width=pixels.width;wake_image.height=pixels.height;}}
            check(cudaMemcpy2DToArrayAsync(array,0,0,pixels.bytes.data(),pixels.width*4,pixels.width*4,pixels.height,cudaMemcpyHostToDevice,upload_stream),"supplied_file_upload_only");
            cudaResourceDesc resource{};resource.resType=cudaResourceTypeArray;resource.res.array.array=array;
            if(!surface){check(cudaCreateSurfaceObject(&surface,&resource),"private_file_surface");if(through_image)wake_image.surface=surface;}if(through_image && wake_thread.joinable()){
                check(cudaEventRecord(wake_image.ready,upload_stream),"private_image_ready_record");
                check(cudaEventSynchronize(wake_image.ready),"private_image_ready_wait");
                const auto image_tick=GetTickCount64();finish_wake();
                wchar_t trace[1024]{};const auto n=GetEnvironmentVariableW(L"OKUREAD_TEST_CLOCK_LOAD_TRACE",trace,1024);
                const std::wstring name(trace);if(n && n<1024 && name.starts_with(L"Z:\\Projects\\OkuRead\\local-work-data\\evidence\\") && name.find(L"..")==name.npos){
                    std::ofstream log(std::filesystem::path(name),std::ios::app);log<<std::format("{{\"event\":\"wake_image_available\",\"request\":{},\"image_tick_ms\":{},\"joined_tick_ms\":{}}}\n",command.token.request,image_tick,GetTickCount64());if(!log)throw std::runtime_error("Private image-ready trace failed.");
                }
            }else {if(through_image)check(cudaStreamSynchronize(upload_stream),"private_upload_drain");pipeline->wait();}
            if(wake_error)std::rethrow_exception(wake_error);mark(ipc::WorkerTiming::capture);
            stage=4;
            wchar_t trace_path[1024]{};const auto trace_size=GetEnvironmentVariableW(L"OKUREAD_TEST_PIPELINE_TRACE",trace_path,1024);
            const std::wstring trace_name(trace_path);const bool profile=trace_size>0 && trace_size<1024;
            if(trace_size && (!profile || !trace_name.starts_with(L"Z:\\Projects\\OkuRead\\local-work-data\\evidence\\") || trace_name.find(L"..")!=std::wstring::npos))throw std::invalid_argument("Private timing trace must stay in local evidence.");
            PipelineTiming detail;
            const auto result=pipeline->analyze({surface,static_cast<int>(pixels.width),static_cast<int>(pixels.height),0,80,nullptr,0},{},2,cancel,[](const std::string&){},true,{},{},profile?&detail:nullptr);
            mark(ipc::WorkerTiming::ocr);timing.detector_calls=result.detector_calls;timing.recognizer_calls=result.recognizer_calls;
            if(profile){
                std::ofstream trace(std::filesystem::path(trace_name),std::ios::app);const auto clock=pipeline->test_clock_request();
                trace<<std::format("{{\"pid\":{},\"request\":{},\"requested_warmup_calls\":{},\"warmup_gpu_ms\":{},\"detector_gpu_ms\":{},\"detector_enqueue_ms\":{},\"components_gpu_ms\":{},\"detection_ms\":{},\"primary_ms\":{},\"fallback_ms\":{},\"ink_ms\":{},\"detector_calls\":{},\"recognizer_calls\":{},\"clock_status\":{},\"clock_setup_ms\":{},\"clock_requested\":{},\"clock_applied\":{},\"clock_expired\":{},\"clock_on_ms\":{}}}\n",
                    GetCurrentProcessId(),command.token.request,requested_warmup_calls,pipeline->test_request_warmup_ms(),detail.detector_gpu_ms,detail.detector_enqueue_ms,detail.components_gpu_ms,detail.detection_ms,detail.primary_ms,detail.fallback_ms,detail.ink_ms,result.detector_calls,result.recognizer_calls,
                    clock.setup_status,clock.setup_ms,clock.requested,clock.applied,clock.expired,clock.last_on_ms);
                if(!trace)throw std::runtime_error("Private numeric timing trace failed.");
            }
            if(cancel() || !result.complete || result.cancelled){pipeline->clear_verified_cache();channel.message(ipc::Kind::cancelled,command.token,"Private read cancelled.");continue;}
            // The whole (single-image) request is analysed: create the spare detector contexts it asked for.
            pipeline->create_spare_contexts();
            stage=5;
            ipc::Writer output;output.token(command.token);output.value(1U);
            rectangle(output,{0,0,static_cast<int>(pixels.width),static_cast<int>(pixels.height)});output.value(static_cast<unsigned>(result.words.size()));
            for(const auto& word:result.words){
                append_worker_word(output,word,static_cast<int>(pixels.width),static_cast<int>(pixels.height));
            }
            output.value(elapsed_ms(began));output.value(std::uint64_t{});output.value(0.);output.value(0.);output.value(0U);output.value(0U);
            append_worker_words_style_trailer(output,result.words);
            append_worker_words_cover_trailer(output,result.words);
            mark(ipc::WorkerTiming::encode);
            if(!cancel()){if(command.parameter&1)channel.send(ipc::Kind::metrics,timing.encode_for(command.token));channel.send(ipc::Kind::result,output);}
        }catch(const winrt::hresult_error& error){finish_wake();if(pipeline)pipeline->clear_verified_cache();channel.message(cancel()?ipc::Kind::cancelled:ipc::Kind::failure,command.token,std::to_string(stage)+":"+std::to_string(static_cast<unsigned>(static_cast<HRESULT>(error.code()))));}
        catch(const std::exception& error){trace_worker_exception(error.what());finish_wake();if(pipeline)pipeline->clear_verified_cache();channel.message(cancel()?ipc::Kind::cancelled:ipc::Kind::failure,command.token,std::to_string(stage)+":0");}
        catch(...){finish_wake();if(pipeline)pipeline->clear_verified_cache();channel.message(cancel()?ipc::Kind::cancelled:ipc::Kind::failure,command.token,std::to_string(stage)+":0");}
        if(!commands.keep){finish_wake();const auto released=pipeline?pipeline->model_memory_bytes():std::array<size_t,4>{};pipeline.reset();model_memory_trace("released",released);request_hinted=false;}
    }
    return 0;
}
