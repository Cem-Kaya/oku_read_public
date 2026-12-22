#include "capture.hpp"
#include "pipeline.hpp"
#include "verified_cache.hpp"
#include "protocol.hpp"
#include "worker_word_wire.hpp"
#include "isolated_desktop.hpp"
#include "read_failure.hpp"
#include <okuread/analysis/color.hpp>
#include <okuread/ocr/install_paths.hpp>
#include <okuread/ocr/artifacts.hpp>
#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <iostream>
#include <fstream>
#include <format>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <thread>
#include <wincodec.h>

namespace {
using namespace okuread;
using namespace okuread::prototype;
const std::filesystem::path& model_data(){static const auto value=installation::data_root();return value;}
// Private numeric error receipts never persist exception text or OCR strings.
void trace_worker_exception(std::string_view message) noexcept {
    try {
        if(!on_isolated_test_desktop())return;
        wchar_t path[32768]{};const auto n=GetEnvironmentVariableW(L"OKUREAD_TEST_PIPELINE_TRACE",path,32768);
        if(!n || n>=32768)return;
        const std::wstring name(path);if(!installation::is_under_evidence(std::filesystem::path(name)))return;
        const auto digest=hex_digest(sha256(std::as_bytes(std::span(message.data(),message.size()))));
        std::ofstream out{std::filesystem::path(path),std::ios::app};
        out<<"{\"event\":\"worker_exception_identity\",\"cuda_error\":"<<static_cast<int>(cudaPeekAtLastError())<<",\"sha256\":\""<<digest<<"\"}\n";
    } catch(...) { }
}
bool exact_read(void* output,DWORD bytes) {
    auto* cursor=static_cast<std::byte*>(output);
    while(bytes) { DWORD n{};if(!ReadFile(GetStdHandle(STD_INPUT_HANDLE),cursor,bytes,&n,nullptr) || !n)return false;cursor+=n;bytes-=n; }return true;
}
class Channel {
public:
    void send(ipc::Kind kind,const ipc::Writer& writer) {
        const auto bytes=ipc::packet(kind,writer);std::lock_guard lock(mutex_);size_t offset{};
        while(offset<bytes.size()) {
            DWORD n{};if(!WriteFile(GetStdHandle(STD_OUTPUT_HANDLE),bytes.data()+offset,static_cast<DWORD>(bytes.size()-offset),&n,nullptr) || !n)ExitProcess(0);
            offset+=n;
        }
    }
    void message(ipc::Kind kind,RequestToken token,const std::string& text) { ipc::Writer w;w.token(token);w.text(text);send(kind,w); }
private:std::mutex mutex_;
};
struct Commands {
    std::mutex mutex;std::condition_variable cv;std::optional<ipc::Command> pending;
    std::atomic<std::uint64_t> generation{};std::atomic<bool> quit{},keep{true},keep_memory{},purge{},release_targets{};std::atomic<bool> extra_models{true};std::atomic<unsigned> budget_mib{1536};bool reconfigure{};RequestToken residency_token{};
    void read() {
        for(;;) {
            ipc::Header header{};if(!exact_read(&header,sizeof(header)))break;
            if(header.magic!=ipc::magic || header.bytes!=28)ExitProcess(2);
            std::array<std::byte,28> bytes{};if(!exact_read(bytes.data(),static_cast<DWORD>(bytes.size())))break;
            const auto cmd=ipc::command(static_cast<ipc::Kind>(header.kind),bytes);
            std::lock_guard lock(mutex);
            if(cmd.kind==ipc::Kind::quit) { ++generation;quit=true;pending.reset();cv.notify_one();return; }
            if(cmd.kind==ipc::Kind::cancel) { ++generation;purge=true;pending.reset(); }
            // The overlay session ended (Close, Pause, desktop change or a
            // cancelled read): drop capture targets. Not a request; no reply.
            else if(cmd.kind==ipc::Kind::preload && cmd.parameter==0xf101) { release_targets=true; }
            else if(cmd.kind==ipc::Kind::residency) {
                const auto options=ipc::ResidencyOptions::decode(cmd.parameter);
                keep=options.gpu;keep_memory=options.memory;extra_models=options.extra_models;budget_mib=options.budget_mib;
                residency_token=cmd.token;reconfigure=true;
            } else { ++generation;pending=cmd; }
            cv.notify_one();
        }
        std::lock_guard lock(mutex);quit=true;++generation;pending.reset();cv.notify_one();
    }
};
struct Models { std::unique_ptr<Pipeline> pipeline;std::uint64_t observed_bytes{}; };
void model_memory_trace(const char* event,const std::array<size_t,4>& bytes,std::uint64_t admitted=0,size_t budget=0){
    if(!verified::flag(L"OKUREAD_TEST_MODEL_MEMORY"))return;
    const auto row=std::format("{{\"event\":\"model_memory\",\"action\":\"{}\",\"pid\":{},\"tick_ms\":{},\"medium_detector\":{},\"medium_recognizer\":{},\"tiny_detector\":{},\"small_recognizer\":{},\"system_retained_bytes\":{},\"admission_bytes\":{},\"budget_bytes\":{}}}\n",event,GetCurrentProcessId(),GetTickCount64(),bytes[0],bytes[1],bytes[2],bytes[3],retained_model_bytes(),admitted,budget);
    std::fputs(row.c_str(),stderr);
    wchar_t name[1024]{};const auto n=GetEnvironmentVariableW(L"OKUREAD_TEST_MODEL_MEMORY_LOG",name,1024);
    if(n){
        auto path=std::filesystem::path(name).lexically_normal();path.make_preferred();
        if(n>=1024 || !installation::is_under_evidence(path))throw std::invalid_argument("Private model-memory path invalid.");
        std::ofstream log(path,std::ios::app);log<<row;if(!log)throw std::runtime_error("Private model-memory trace failed.");
    }
}

// Both an explicit read and idle model preload construct the same pipeline.
// This routine never acquires a frame or enqueues inference.
void load_models(Models& model,int device,const Cancel& cancel,const Progress& progress,
                 size_t residency_budget=1536ULL*1024*1024,bool prepare_missing=false,const EnginePreparation& preparation={},bool extra_models=true) {
    select_device(device);
    if(model.pipeline){if(preparation){preparation(true,PreparationPhase::ready);preparation(false,PreparationPhase::ready);preparation(true,PreparationPhase::ready);preparation(false,PreparationPhase::ready);}return;}
    if(cancel())throw std::runtime_error("Model loading cancelled.");
    progress("Loading GPU models");size_t before{},total{};check(cudaMemGetInfo(&before,&total),"model_budget_before");
    if(before<1024ULL*1024*1024)throw std::runtime_error(okuread::prototype::worker_message::gpu_memory_low);
    auto retries=EngineProfile::standard;
#ifndef OKUREAD_INSTALLED_LAYOUT
    // Development sessions can opt in after the standalone benchmark
    // prepares and verifies the specialization. No saved setting changes.
    wchar_t compact[2]{};
    if(extra_models && GetEnvironmentVariableW(L"OKUREAD_COMPACT_RETRIES",compact,2)==1 && compact[0]==L'1')
        retries=EngineProfile::compact_retry;
#endif
    auto pipeline=std::make_unique<Pipeline>(model_data(),device,progress,nullptr,StreamPriority::normal,
        cancel,true,prepare_missing,preparation,residency_budget,extra_models,EnginePrecision::preferred,retries);
    if(retries==EngineProfile::compact_retry && !cancel())
        progress(pipeline->compact_retry_plan().precision==PlanPrecision::absent
            ?"Compact recognition unavailable. Using standard recognition."
            :"Compact recognition is ready.");
    size_t after{};check(cudaMemGetInfo(&after,&total),"model_budget_after");
    if(after<512ULL*1024*1024)throw std::runtime_error(okuread::prototype::worker_message::gpu_headroom_low);
    if(cancel())throw std::runtime_error("Model loading cancelled.");
    // Charge the optional graphs at model admission, before they exist. Their
    // later device-global delta is telemetry and cannot shrink this policy cost.
    const auto observed=before>after?before-after:0;
    const auto requested_reservation=pipeline->replay_reservation_bytes();
    // Prefer resident ordinary Medium inference over evicting otherwise
    // fitting models merely for the optional graph reservation.
    if(observed+pipeline->replay_reservation_bytes()>residency_budget)
        pipeline->disable_replay_before_inference();
    model.observed_bytes=observed+pipeline->replay_reservation_bytes();
    if(on_isolated_test_desktop()){
        wchar_t trace[4]{};if(GetEnvironmentVariableW(L"OKUREAD_TEST_GRAPH_TRACE",trace,4)==1 && trace[0]==L'1')
            std::fprintf(stderr,"{\"event\":\"model_replay_admission\",\"observed_bytes\":%zu,\"requested_reservation_bytes\":%zu,\"reservation_bytes\":%zu,\"budget_bytes\":%zu}\n",
                observed,requested_reservation,pipeline->replay_reservation_bytes(),residency_budget);
    }
    if(model.observed_bytes+128ULL*1024*1024>1536ULL*1024*1024 || after<640ULL*1024*1024)pipeline->refuse_verified_cache();
    model_memory_trace("loaded",pipeline->model_memory_bytes(),model.observed_bytes,residency_budget);
    model.pipeline=std::move(pipeline);
}
void clear_models(std::map<int,Models>& models) {
    for(auto& [device,model]:models) { select_device(device);model.pipeline.reset(); }models.clear();
}
void clear_inference_results(std::map<int,Models>& models) {
    for(auto& [device,model]:models)if(model.pipeline){select_device(device);model.pipeline->clear_verified_cache();}
}
void rectangle(ipc::Writer& w,Rect r) { w.value(r.x);w.value(r.y);w.value(r.width);w.value(r.height); }
#include "private_file_worker.hpp"
int serve(DWORD,bool generated_capture=false) {
    if(generated_capture && !on_isolated_test_desktop())return 77;
    winrt::init_apartment(winrt::apartment_type::multi_threaded);Channel channel;Commands commands;
    std::thread input([&] { try { commands.read(); } catch(...) { ExitProcess(2); } });
    struct Join { Commands& commands;std::thread& input;~Join() {
        commands.quit=true;++commands.generation;
        // Cancellation in the gap before ReadFile is not queued for that call.
        // Keep cancelling until the reader is terminal, then join it.
        if(input.joinable()){while(WaitForSingleObject(input.native_handle(),1)==WAIT_TIMEOUT)CancelSynchronousIo(input.native_handle());input.join();}
    } } join{commands,input};
    channel.message(ipc::Kind::ready,{},"Ready. Capture and OCR are stopped.");
    std::unique_ptr<Capture> capture;std::map<int,Models> models;bool model_policy=true;
    // Default: a new capture target per read. Keeping targets for one overlay
    // session (decision 0022) stays off until its release paths have tests on
    // real targets, captured frames are checked against the barrier time, and
    // the owner has accepted the lifetime wording. OKUREAD_TEST_FRESH_CAPTURE_TARGETS=0
    // enables it for measurement; any other value, or none, keeps the default.
    wchar_t fresh_flag[2]{};const bool fresh_targets=!(GetEnvironmentVariableW(L"OKUREAD_TEST_FRESH_CAPTURE_TARGETS",fresh_flag,2)==1 && fresh_flag[0]==L'0');
    std::uint64_t target_session{};
    const auto scope_targets=[&](std::uint64_t session){if(capture && (fresh_targets || session!=target_session))capture->release_targets();target_session=session;};
    struct ModelsClose { std::map<int,Models>& models;~ModelsClose() { clear_models(models); } } models_close{models};
    std::thread wake_thread;std::atomic_bool wake_stop{};
    const auto finish_wake=[&]{wake_stop=true;if(wake_thread.joinable())wake_thread.join();};
    struct WakeClose {decltype(finish_wake)& finish;~WakeClose(){finish();}} wake_close{finish_wake};
    while(!commands.quit) {
        ipc::Command command;std::uint64_t generation{};
        {
            std::unique_lock lock(commands.mutex);commands.cv.wait(lock,[&] { return commands.quit || commands.pending || commands.reconfigure || commands.purge || commands.release_targets; });
            if(commands.quit)break;
            if(commands.release_targets.exchange(false) && capture)capture->release_targets();
            if(commands.purge.exchange(false)){finish_wake();clear_inference_results(models);}
            if(commands.reconfigure) {
                const auto budget=static_cast<std::uint64_t>(commands.budget_mib)*1024*1024;
                const bool releases_models=model_policy!=commands.extra_models || !commands.keep || std::any_of(models.begin(),models.end(),[&](const auto& entry){return entry.second.observed_bytes>budget;});
                const bool releases_images=capture && (!commands.keep || std::any_of(models.begin(),models.end(),[&](const auto& entry){return entry.second.observed_bytes+capture->retained_image_bytes(entry.first)>budget;}));
                // A repeated unchanged preference precedes each read. Keep its
                // pending wake alive through capture; only actual release drains it.
                if(releases_models || releases_images)finish_wake();
                commands.reconfigure=false;
                if(model_policy!=commands.extra_models){clear_models(models);if(capture)capture->release_owned_buffers();retain_model_bytes(false);model_policy=commands.extra_models;}
                retain_model_bytes(commands.keep_memory);
                const auto cap=static_cast<std::uint64_t>(commands.budget_mib)*1024*1024;
                if(capture && (!commands.keep || std::any_of(models.begin(),models.end(),[&](const auto& entry) {
                    return entry.second.observed_bytes+capture->retained_image_bytes(entry.first)>cap;
                })))capture->release_owned_buffers();
                if(!commands.keep || std::any_of(models.begin(),models.end(),[&](const auto& entry) { return entry.second.observed_bytes>cap; })) {
                    clear_models(models);capture.reset();channel.message(ipc::Kind::status,{},"GPU models released. No background OCR is running.");
                }
                if(commands.residency_token.session==0 && commands.residency_token.request!=0){
                    const auto devices=std::count_if(models.begin(),models.end(),[](const auto& entry){return static_cast<bool>(entry.second.pipeline);});
                    const ipc::ResidencyState state{static_cast<std::uint64_t>(retained_model_bytes()),static_cast<std::uint32_t>(devices),commands.keep_memory.load()};
                    channel.send(ipc::Kind::residency_state,state.encode_for(commands.residency_token));
                }
            }
            if(!commands.pending)continue;command=*commands.pending;commands.pending.reset();generation=commands.generation;
        }
        const Cancel cancel=[&] { return commands.quit || commands.generation!=generation; };
        const Progress progress=[&](const std::string& status) { if(!cancel())channel.message(ipc::Kind::status,command.token,status); };
        ipc::WorkerTiming timing;
        try {
            const auto began=std::chrono::steady_clock::now();auto phase=began;
            const auto mark=[&](ipc::WorkerTiming::Phase part){timing.milliseconds[part]+=elapsed_ms(phase);phase=std::chrono::steady_clock::now();};
            if(command.kind==ipc::Kind::preload && command.parameter==0xf100){
                finish_wake();wake_stop=false;
                std::vector<std::pair<int,Pipeline*>> resident;
                for(auto& [device,model]:models)if(model.pipeline)resident.emplace_back(device,model.pipeline.get());
                // Models released from the GPU: the read reloads them at full clock.
                if(resident.empty())Pipeline::request_wake_without_models();
                if(!resident.empty() && !verified::flag(L"OKUREAD_TEST_WAKE_OFF"))wake_thread=std::thread([&,resident=std::move(resident)]{
                    const auto began=std::chrono::steady_clock::now();
                    const Cancel stopped=[&]{return wake_stop.load() || commands.quit.load() || commands.purge.load() || elapsed_ms(began)>=1000;};
                    try{for(const auto& [device,pipeline]:resident){if(stopped())break;select_device(device);pipeline->request_wake(stopped);}}
                    catch(...){wake_stop=true;}
                });
                // A request hint precedes the document hide and capture barrier.
                // Describe the monitors now so the read only starts sessions.
                // No pool, session or frame exists until the read command.
                if(command.token.session && !fresh_targets && !generated_capture){
                    try{if(!capture)capture=std::make_unique<Capture>();scope_targets(command.token.session);capture->prepare_targets(capture->inventory());}
                    catch(...){if(capture)capture->release_targets();}
                }
                channel.message(ipc::Kind::status,command.token,"Private wake drained.");continue;
            }
            if(!capture)capture=std::make_unique<Capture>();const auto first_inventory=std::chrono::steady_clock::now();const auto monitors=capture->inventory();
            timing.milliseconds[ipc::WorkerTiming::inventory_first]+=elapsed_ms(first_inventory);
            if(command.kind==ipc::Kind::read)scope_targets(command.token.session);
            mark(ipc::WorkerTiming::inventory);timing.monitors=static_cast<unsigned>(monitors.size());
            if(!generated_capture)for(const auto& m:monitors)if(m.route.hybrid())++timing.hybrid_monitors;
            // The GPUs that own capture and OCR for this read, never the display GPUs.
            if(!generated_capture && command.kind==ipc::Kind::read)for(const auto& m:monitors)timing.add_frame_adapter(m.route.frame_adapter);
            if(cancel())throw std::runtime_error("Request cancelled.");
            if(command.kind==ipc::Kind::preload) {
                finish_wake();
                const Cancel cancelled=[&]{return cancel() || !commands.keep.load();};
                if(cancelled())throw std::runtime_error("Model preload cancelled.");
                std::set<int> loaded;
                for(const auto& monitor:monitors)if(loaded.insert(monitor.route.cuda_device).second)
                    load_models(models[monitor.route.cuda_device],monitor.route.cuda_device,cancelled,progress,
                                static_cast<size_t>(commands.budget_mib)*1024*1024,false,{},commands.extra_models);
                const auto cap=static_cast<std::uint64_t>(commands.budget_mib)*1024*1024;
                if(cancelled() || std::any_of(models.begin(),models.end(),[&](const auto& entry){return entry.second.observed_bytes>cap;})) {
                    clear_models(models);
                    throw std::runtime_error("Models do not fit the residency preference. They will load on demand.");
                }
                for(auto& [device,model]:models)if(model.pipeline)Pipeline::prepare_wake(device);
                channel.message(ipc::Kind::prepared,command.token,"GPU models are ready. Capture and OCR are stopped.");
                continue;
            }
            if(command.kind==ipc::Kind::prepare) {
                finish_wake();
                std::set<int> prepared;
                for(const auto& monitor:monitors)if(prepared.insert(monitor.route.cuda_device).second) {
                    select_device(monitor.route.cuda_device);Stream stream;
                    { Engine detector(model_data(),true,monitor.route.cuda_device,stream.get(),true,cancel,progress);stream.wait(); }
                    if(cancel())break;
                    { Engine recognizer(model_data(),false,monitor.route.cuda_device,stream.get(),true,cancel,progress);stream.wait(); }
                }
                channel.message(cancel()?ipc::Kind::cancelled:ipc::Kind::prepared,command.token,cancel()?"Preparation cancelled.":"Models prepared. Press Refresh to read the screen.");
                continue;
            }
            std::vector<int> devices;for(const auto& monitor:monitors)
                if(std::find(devices.begin(),devices.end(),monitor.route.cuda_device)==devices.end())devices.push_back(monitor.route.cuda_device);
            std::set<int> notified;bool preparation_visible{};unsigned preparation_component=1;
            struct Page { Rect desktop;OcrResult result; };
            std::vector<Page> pages;std::uint64_t copies{};double copy_ms{},receipt_ms{};bool timestamps=true;
            for(size_t i=0;i<monitors.size();++i) {
                if(cancel())break;const auto& monitor=monitors[i];select_device(monitor.route.cuda_device);
                phase=std::chrono::steady_clock::now();
                auto& model=models[monitor.route.cuda_device];
                const bool first_device=notified.insert(monitor.route.cuda_device).second;
                preparation_component=1;
                const EnginePreparation preparation=[&,device=monitor.route.cuda_device](bool,PreparationPhase stage){
                    const auto component=preparation_component;if(stage==PreparationPhase::ready)++preparation_component;
                    if(cancel() || !first_device || !(command.parameter&2U))return;
                    if(stage==PreparationPhase::optimizing)preparation_visible=true;
                    if(!preparation_visible)return; // A warm/cached read opens no setup UI.
                    const auto index=static_cast<unsigned>(std::find(devices.begin(),devices.end(),device)-devices.begin());
                    channel.send(ipc::Kind::preparation_progress,ipc::encode_preparation(command.token,
                        {stage,index*4+component,static_cast<unsigned>(devices.size()*4)}));
                };
                load_models(model,monitor.route.cuda_device,cancel,progress,
                            static_cast<size_t>(commands.budget_mib)*1024*1024,
#ifdef OKUREAD_INSTALLED_LAYOUT
                            true
#else
                            false
#endif
                            ,preparation,commands.extra_models
                );
                mark(ipc::WorkerTiming::models);
                size_t free{},total{};check(cudaMemGetInfo(&free,&total),"frame_budget");
                const auto image_bytes=static_cast<std::uint64_t>(monitor.desktop.width)*monitor.desktop.height*(monitor.hdr?8:4);
                if(image_bytes*3+512ULL*1024*1024>free && capture->retained_image_bytes(monitor.route.cuda_device)) {
                    capture->release_owned_buffers();check(cudaMemGetInfo(&free,&total),"frame_budget_after_cache_trim");
                }
                if(image_bytes*3+512ULL*1024*1024>free)throw std::runtime_error(okuread::prototype::worker_message::monitor_memory);
                if(cancel())break;
                progress("Capturing monitor "+std::to_string(i+1)+" of "+std::to_string(monitors.size()));
                // Generated textures exercise this request path on a private
                // test desktop without capturing the owner's screen.
                Stream capture_stream;CaptureTiming detail;
                auto frame=generated_capture?capture->generated_test(monitor,capture_stream.get(),false,&detail,true):
                    capture->once(monitor,capture_stream.get(),cancel,progress,&detail);finish_wake();if(!frame)break;
                static_assert(ipc::WorkerTiming::capture_close-ipc::WorkerTiming::capture_item+1==CaptureTiming::count);
                for(unsigned k=0;k<CaptureTiming::count;++k)timing.milliseconds[ipc::WorkerTiming::capture_item+k]+=detail.milliseconds[k];
                timing.milliseconds[ipc::WorkerTiming::capture_device]+=detail.device_ms;timing.milliseconds[ipc::WorkerTiming::capture_target]+=detail.target_ms;
                mark(ipc::WorkerTiming::capture);
                copies+=frame->copy_bytes;copy_ms+=frame->copy_gpu_ms;receipt_ms+=frame->copy_receipt_ms;timestamps=timestamps && frame->copy_timestamp_valid;
                if(cancel())break;
                model.pipeline->verified_cache_epoch(command.token.session);
                // Analyze the captured frame independently of foreground focus (decision 0019).
                auto result=model.pipeline->analyze(frame->view(),{},2,cancel,progress);mark(ipc::WorkerTiming::ocr);
                timing.detector_calls+=result.detector_calls;timing.recognizer_calls+=result.recognizer_calls;
                frame.reset();mark(ipc::WorkerTiming::frame_release);
                if(!result.complete || result.cancelled)break;
                pages.push_back({monitor.desktop,std::move(result)});
            }
            if(cancel()) { clear_inference_results(models);if(capture)capture->release_targets();channel.message(ipc::Kind::cancelled,command.token,"Request cancelled. GPU work drained."); }
            else {
                if(pages.size()!=monitors.size())throw std::runtime_error("The screen pass did not cover every enabled monitor.");
                // Every monitor is analysed: a second monitor never waits for a spare context.
                for(auto& [device,model]:models)if(model.pipeline){select_device(device);model.pipeline->create_spare_contexts();}
                // Re-enumeration also rejects topology, rotation, size, color and
                // adapter changes before a complete snapshot can be admitted.
                const auto second_inventory=std::chrono::steady_clock::now();const auto current=capture->inventory();
                timing.milliseconds[ipc::WorkerTiming::inventory_second]+=elapsed_ms(second_inventory);
                if(current.size()!=monitors.size())throw std::runtime_error(okuread::prototype::worker_message::displays_changed);
                if(current!=monitors)throw std::runtime_error(okuread::prototype::worker_message::display_configuration_changed);
                mark(ipc::WorkerTiming::topology);
                ipc::Writer result;result.token(command.token);result.value(static_cast<std::uint32_t>(pages.size()));
                for(const auto& page:pages) {
                    rectangle(result,page.desktop);result.value(static_cast<std::uint32_t>(page.result.words.size()));
                    for(const auto& word:page.result.words) {
                        append_worker_word(result,word,page.desktop.width,page.desktop.height);
                    }
                }
                result.value(elapsed_ms(began));result.value(copies);result.value(copy_ms);result.value(receipt_ms);
                result.value(static_cast<std::uint32_t>(timestamps));result.value(std::uint32_t{}); // Legacy masked-monitor count stays zero.
                append_worker_style_trailer(result,pages);
                append_worker_cover_trailer(result,pages);
                mark(ipc::WorkerTiming::encode);
                if(!cancel()){if(command.parameter&1)channel.send(ipc::Kind::metrics,timing.encode_for(command.token));channel.send(ipc::Kind::result,result);}
            }
        } catch(const CaptureFailure& error) {
            finish_wake();
            clear_inference_results(models);
            if(capture){capture->release_targets();capture->release_owned_buffers();}
            if(!cancel() && (command.parameter&1) && command.kind==ipc::Kind::read && timing.monitors){
                timing.capture_failure_stage=1U+error.stage;
                timing.capture_hresult=static_cast<std::uint32_t>(error.code);
                channel.send(ipc::Kind::metrics,timing.encode_for(command.token));
            }
            channel.message(cancel()?ipc::Kind::cancelled:ipc::Kind::failure,command.token,cancel()?"Request cancelled.":error.what());
        } catch(const winrt::hresult_error&) {
            finish_wake();
            clear_inference_results(models);
            channel.message(cancel()?ipc::Kind::cancelled:ipc::Kind::failure,command.token,
                cancel()?"Request cancelled.":worker_message::monitor_interop);
            capture.reset();clear_models(models);
        } catch(const std::exception& error) {
            finish_wake();
            trace_worker_exception(error.what());
            clear_inference_results(models);
            // A failed read keeps no capture target, on any monitor.
            if(capture)capture->release_targets();
            channel.message(cancel()?ipc::Kind::cancelled:ipc::Kind::failure,command.token,cancel()?"Request cancelled.":error.what());
        }
        if(fresh_targets && capture)capture->release_targets();
        const auto budget=static_cast<std::uint64_t>(commands.budget_mib)*1024*1024;
        // Cached image storage shares the configurable residency budget with
        // models. It never requires keeping a Windows capture session alive.
        if(capture && (!commands.keep || std::any_of(models.begin(),models.end(),[&](const auto& entry) {
            return entry.second.observed_bytes+capture->retained_image_bytes(entry.first)>budget;
        })))capture->release_owned_buffers();
        if(!commands.keep || std::any_of(models.begin(),models.end(),[&](const auto& entry) { return entry.second.observed_bytes>budget; })) {
            clear_models(models);capture.reset();channel.message(ipc::Kind::status,{},"GPU models released under the residency preference. No background OCR is running.");
        }
    }
    return 0;
}
int offscreen_self_test() {
    winrt::init_apartment(winrt::apartment_type::multi_threaded);Capture capture;const auto monitors=capture.inventory();
    for(const auto& monitor:monitors) {
        select_device(monitor.route.cuda_device);Stream stream;DeviceBuffer<float> tensor;
        for(int pass=0;pass<6;++pass) {
            CaptureTiming detail;
            const bool fp16=pass%2!=0;auto frame=capture.generated_test(monitor,stream.get(),fp16,&detail);const auto view=frame->view();
            if(pass<2 && detail.storage_reused)throw std::runtime_error("Different formats shared an owned texture.");
            if(pass==1 && capture.retained_image_bytes(monitor.route.cuda_device)) {
                bool guarded=false;
                try{capture.release_owned_buffers();}catch(const std::logic_error&){guarded=true;}
                if(!guarded)throw std::runtime_error("A live generated reader was released.");
            }
            gpu::Normalize(view,{{0,0,37,23},1},tensor.reserve(3*64*32),64,32,stream.get());
            std::vector<float> numbers(3*64*32);check(cudaMemcpyAsync(numbers.data(),tensor.get(),numbers.size()*sizeof(float),cudaMemcpyDeviceToHost,stream.get()),"generated_capture_reference");stream.wait();
            const auto pixel=fp16?color::canonical_scrgb({1,.5F,.25F,1},{}):color::Bgra{86,52,18,255};
            const float means[]{.485F,.456F,.406F},dev[]{.229F,.224F,.225F},code[]{static_cast<float>(pixel.b),static_cast<float>(pixel.g),static_cast<float>(pixel.r)};
            for(int c=0;c<3;++c)if(std::abs(numbers[c*64*32]-(code[c]/255-means[c])/dev[c])>1e-5F)throw std::runtime_error("Owned D3D11/CUDA generated pixels differ.");
            frame.reset();
        }
        if(!capture.retained_image_bytes(monitor.route.cuda_device))throw std::runtime_error("Generated owned-image residency was not accounted.");
        capture.release_owned_buffers();
        if(capture.retained_image_bytes(monitor.route.cuda_device))throw std::runtime_error("Owned image buffers survived explicit residency release.");
    }
    std::cout << "{\"event\":\"prototype_runtime_offscreen\",\"passed\":true,\"os_capture_used\":false,\"windows_shown\":false,\"input\":\"generated_only\"}\n";return 0;
}
int generated_ocr_once() {
    // Private qualification only: native GDI paints generated text into RAM;
    // only this synthetic image is uploaded. Never initialize OS capture.
    if(!on_isolated_test_desktop())return 77;
    winrt::init_apartment(winrt::apartment_type::multi_threaded);Channel channel;
    channel.message(ipc::Kind::ready,{},"Generated OCR fixture ready.");
    ipc::Header header{};if(!exact_read(&header,sizeof(header)) || header.magic!=ipc::magic || header.kind!=static_cast<unsigned>(ipc::Kind::read) || header.bytes!=28)return 2;
    std::array<std::byte,28> command_bytes{};if(!exact_read(command_bytes.data(),28))return 2;const auto command=ipc::command(ipc::Kind::read,command_bytes);
    constexpr int width=1200,height=420;const auto dc=CreateCompatibleDC(nullptr);BITMAPINFO info{};
    info.bmiHeader.biSize=sizeof(BITMAPINFOHEADER);info.bmiHeader.biWidth=width;info.bmiHeader.biHeight=-height;info.bmiHeader.biPlanes=1;info.bmiHeader.biBitCount=32;info.bmiHeader.biCompression=BI_RGB;
    void* pixels{};const auto bitmap=CreateDIBSection(dc,&info,DIB_RGB_COLORS,&pixels,nullptr,0);const auto font=CreateFontW(-36,0,0,0,FW_NORMAL,FALSE,FALSE,FALSE,DEFAULT_CHARSET,0,0,ANTIALIASED_QUALITY,DEFAULT_PITCH,L"Segoe UI");
    if(!dc || !bitmap || !font) { if(font)DeleteObject(font);if(bitmap)DeleteObject(bitmap);if(dc)DeleteDC(dc);return 2; }
    const auto old_bitmap=SelectObject(dc,bitmap),old_font=SelectObject(dc,font);
    struct GdiRelease { HDC dc;HBITMAP bitmap;HFONT font;HGDIOBJ old_bitmap,old_font;~GdiRelease() { SelectObject(dc,old_font);SelectObject(dc,old_bitmap);DeleteObject(font);DeleteObject(bitmap);DeleteDC(dc); } } gdi{dc,bitmap,font,old_bitmap,old_font};
    RECT area{0,0,width,height};FillRect(dc,&area,static_cast<HBRUSH>(GetStockObject(WHITE_BRUSH)));SetTextColor(dc,RGB(0,0,0));SetBkColor(dc,RGB(255,255,255));
    const wchar_t* lines[]{L"Please try to read this",L"The river runs beside the quiet forest",L"Every word belongs to one transparent window",L"Keep reading on the next line",L"The final word is finish"};
    for(unsigned i=0;i<std::size(lines);++i)TextOutW(dc,24,20+static_cast<int>(i)*70,lines[i],static_cast<int>(wcslen(lines[i])));GdiFlush();
    select_device(0);Pipeline pipeline(model_data(),0,[](const std::string&){});cudaArray_t array{};cudaSurfaceObject_t surface{};
    const cudaChannelFormatDesc format{8,8,8,8,cudaChannelFormatKindUnsigned};check(cudaMallocArray(&array,&format,width,height,cudaArraySurfaceLoadStore),"native_generated_array");
    struct GpuRelease { cudaArray_t& array;cudaSurfaceObject_t& surface;cudaStream_t stream;~GpuRelease() { cudaStreamSynchronize(stream);if(surface)cudaDestroySurfaceObject(surface);if(array)cudaFreeArray(array); } } gpu_release{array,surface,pipeline.stream()};
    check(cudaMemcpy2DToArrayAsync(array,0,0,pixels,width*4,width*4,height,cudaMemcpyHostToDevice,pipeline.stream()),"upload_generated_native_text_only");
    cudaResourceDesc resource{};resource.resType=cudaResourceTypeArray;resource.res.array.array=array;check(cudaCreateSurfaceObject(&surface,&resource),"native_generated_surface");
    const auto result=pipeline.analyze({surface,width,height,0,80,nullptr,0},{},2,[]{return false;},[](const std::string&){});if(!result.complete || result.cancelled)return 2;
    ipc::Writer output;output.token(command.token);output.value(1U);rectangle(output,{0,0,width,height});output.value(static_cast<unsigned>(result.words.size()));
    for(const auto& word:result.words) {
        append_worker_word(output,word,width,height);
    }
    output.value(result.elapsed_ms);output.value(std::uint64_t{});output.value(0.);output.value(0.);output.value(0U);output.value(0U);
    append_worker_words_style_trailer(output,result.words);
    append_worker_words_cover_trailer(output,result.words);
    channel.send(ipc::Kind::result,output);return 0;
}
struct FragmentedFixture {unsigned paragraphs{};bool changing{},monitors{},horizontal{},retained{},caption{};};
void caption_page(ipc::Writer& result) {
    // Measured full-canvas caption geometry: the last row's bounding ink is
    // taller than its neighbours, despite all words sharing one text style.
    struct Item{const char* text;unsigned line;int x,y,width,height;bool approximate;};
    constexpr Item words[]{
        {"Realizing",0,80,52,164,40,false},{"the",0,253,51,61,33,false},{"computer",0,323,53,176,40,false},
        {"asks",4,81,92,92,33,true},{"are",5,173,92,89,33,true},{"you",1,262,99,69,37,false},
        {"a",1,342,99,22,37,false},{"robot",6,368,93,124,43,true},
        {"cuz",2,147,139,64,28,false},{"maybe",2,260,146,76,13,false},{"he's",7,364,136,65,27,true},
        {"searching",8,82,167,179,53,true},{"for",3,266,163,66,45,false},
        {"his",3,332,163,57,43,false},{"family",3,394,163,113,57,true}};
    rectangle(result,{0,0,1400,1100});result.value(static_cast<unsigned>(std::size(words)));
    for(const auto& word:words){
        result.text(word.text);
        for(const auto xy:{word.x,word.y,word.x+word.width,word.y,word.x+word.width,word.y+word.height,word.x,word.y+word.height})result.value(static_cast<float>(xy));
        result.value(.99F);result.value(word.approximate?0U:8U);result.value(word.line);
        result.value(0U);result.value(0xffffffU);result.value(1U);result.value(0.F);
    }
}
void retained_page(ipc::Writer& result,std::uint64_t request,unsigned phase) {
    rectangle(result,{17,19,1400,1100});
    const unsigned count=phase==4?0:phase==2?7:phase==7 || phase==9?9:8;result.value(count*2);
    for(unsigned n=0;n<((phase==7 || phase==9)?9U:8U) && count;++n) {
        if(phase==2 && n==2)continue;
        for(unsigned part=0;part<2;++part) {
            const auto occurrence=phase==9 && n==8?0:n;
            result.text((phase==5 && n==1 && part==1?std::string("Changed")+std::to_string(request):phase==6 && n==1 && part==0?std::string("Counter")+std::to_string(request):phase>=1 && phase<=3 && n==1?std::string("Updated"):std::string("Stable"))+std::to_string(occurrence)+(part?"b":"a"));
            const auto jitter=(phase==0 || phase==5) && request>1 && request%2==0?1:0;
            const int local_jitter=phase==5 && n==0 && part==1?(request%2?32:48):0;
            const int growth=phase==6 && n==1 && request%2==0?20:0;
            const int x=40+static_cast<int>(occurrence%3)*350+static_cast<int>(part)*90+(phase==3?20:jitter)+local_jitter+(part?growth:0);
            const int y=phase==9 && n==8?260:300+static_cast<int>(n/3)*90;
            const auto low=phase==5?(request%2?.25F:.75F):0.F;
            const auto high=phase==5?(request%2?.75F:.25F):0.F;
            const auto width=80+(!part?growth:phase==8 && n==7?10:0);
            for(const auto coordinate:{x+low,y+low,x+width+high,y+low,x+width+high,y+20+high,x+low,y+20+high})result.value(coordinate);
            result.value(.99F);result.value(8U);result.value(phase==10?n*2+part:n);result.value(0U);result.value(0xffffffU);result.value(1U);result.value(0.0F);
        }
    }
}
void horizontal_page(ipc::Writer& result) {
    // Deliberately separate OCR line ids on one visual row, plus a distinct
    // column and paragraph. No model, capture or GPU work runs in this fixture.
    struct Fragment {const char* text;int x,y,width;};
    // The first two rounded boxes overlap by one pixel. The live point
    // oracle still requires all eight words and the complete row-first Name.
    constexpr Fragment words[]{{"First",10,10,95},{"continues",104,11,140},{"right",275,9,75},
        {"NextLine",10,40,340},{"Separate",10,120,140},{"paragraph",180,120,150},
        {"Other",600,10,160},{"Column",600,40,160}};
    rectangle(result,{17,19,1400,1100});result.value(8U);
    for(unsigned i=0;i<8;++i) {
        const auto word=words[i];result.text(word.text);
        for(const auto coordinate:{word.x,word.y,word.x+word.width,word.y,word.x+word.width,word.y+20,word.x,word.y+20})result.value(static_cast<float>(coordinate));
        result.value(.99F);result.value(8U);result.value(i);result.value(0U);result.value(0xffffffU);result.value(1U);result.value(0.0F);
    }
}
// Rows sit farther apart than the paragraph continuation test allows, so every
// line stays one independent reading target. Text and pages are generated.
void fragmented_page(ipc::Writer& result,Rect monitor,unsigned paragraphs,std::uint64_t request,bool changing) {
    rectangle(result,monitor);result.value(paragraphs*2);
    const auto columns=static_cast<unsigned>(std::max(1,(monitor.width-20)/110));
    for(unsigned n=0;n<paragraphs;++n) {
        const auto prefix=(changing?"R"+std::to_string(request):std::string("F"))+"p"+std::to_string(n);
        for(unsigned part=0;part<2;++part) {
            result.text(prefix+(part?"b":"a"));const auto x=10+static_cast<int>(n%columns)*110+static_cast<int>(part)*54,y=10+static_cast<int>(n/columns)*24;
            for(const auto coordinate:{x,y,x+50,y,x+50,y+12,x,y+12})result.value(static_cast<float>(coordinate));
            result.value(.99F);result.value(8U);result.value(n);result.value(0U);result.value(0xffffffU);result.value(1U);result.value(0.0F);
        }
    }
}
int protocol_fixture(bool stall,bool chatty=false,bool invalid_result=false,bool dense=false,bool silent_idle_cancel=false,FragmentedFixture fragmented={},unsigned preload_behavior=0,unsigned residency_behavior=0,unsigned preparation_behavior=0) {
    // Generated metadata only. This branch never initializes capture, CUDA,
    // UIA or models, and deliberately returns late/stalled replies for the
    // real shell's process/authority acceptance tests.
    Channel channel;channel.message(ipc::Kind::ready,{},"Generated protocol fixture ready.");RequestToken last{};
    ipc::ResidencyOptions fixture_residency;bool fixture_models{},fixture_assets{},fixture_prepared{};
    for(;;) {
        ipc::Header header{};if(!exact_read(&header,sizeof(header)))return 0;
        if(header.magic!=ipc::magic || header.bytes!=28)return 2;
        std::array<std::byte,28> bytes{};if(!exact_read(bytes.data(),28))return 0;
        const auto command=ipc::command(static_cast<ipc::Kind>(header.kind),bytes);
        if(command.kind==ipc::Kind::quit)return 0;
        if(command.kind==ipc::Kind::cancel) { if(!silent_idle_cancel)channel.message(ipc::Kind::cancelled,last,"Generated fixture cancelled.");continue; }
        if(command.kind==ipc::Kind::residency){
            fixture_residency=ipc::ResidencyOptions::decode(command.parameter);
            if(!fixture_residency.gpu)fixture_models=false;
            if(!fixture_residency.memory)fixture_assets=false;
            if(command.token.session==0 && command.token.request!=0){
                if(residency_behavior==1)continue;
                // Generated protocol accounting only: no model, GPU or image
                // allocation exists in this fixture.
                const ipc::ResidencyState state{fixture_assets?4096ULL:0ULL,fixture_models?1U:0U,fixture_residency.memory};
                const auto token=residency_behavior==2?RequestToken{0,command.token.request+1}:command.token;
                channel.send(ipc::Kind::residency_state,state.encode_for(token));
            }
            continue;
        }
        if(command.kind==ipc::Kind::preload){
            if(preload_behavior==2 || preload_behavior==3)Sleep(preload_behavior==2?1500:30000);
            fixture_models=preload_behavior!=1 && fixture_residency.gpu;
            fixture_assets=fixture_assets || (fixture_models && fixture_residency.memory);
            channel.message(preload_behavior==1?ipc::Kind::failure:ipc::Kind::prepared,command.token,"Generated model preload reply.");continue;
        }
        if(command.kind==ipc::Kind::prepare) { channel.message(ipc::Kind::prepared,command.token,"Models prepared. Generated fixture only.");continue; }
        fixture_models=fixture_residency.gpu;
        fixture_assets=fixture_assets || fixture_residency.memory;
        last=command.token;for(unsigned progress=0;progress<20;++progress)channel.message(ipc::Kind::status,last,"Generated progress message.");
        if(command.parameter&0x10000000U){
            channel.message(ipc::Kind::status,last,"Generated failure fixture is waiting for termination.");Sleep(30000);
        }
        // Private read-problem test (Opus, UI round 5): fail with one of the
        // worker's own messages, or exit as a worker without the NVIDIA driver.
        if(command.parameter&0x40000000U){
            const auto reason=(command.parameter>>24)&0xFU;
            constexpr const char* messages[]{worker_message::no_nvidia_gpu,worker_message::monitor_interop,
                worker_message::gpu_memory_low,worker_message::displays_changed};
            if(reason>=1 && reason<=4){channel.message(ipc::Kind::failure,last,messages[reason-1]);continue;}
            if(reason==5)ExitProcess(worker_exit_dll_not_found);
        }
        if(preparation_behavior && !fixture_prepared && (command.parameter&2U)){
            const auto components=preparation_behavior==6?4U:2U;
            const auto report=[&](PreparationPhase phase,unsigned component){
                const auto token=preparation_behavior==5?RequestToken{last.session,last.request+1}:last;
                if(preparation_behavior==4){ipc::Writer w;w.token(token);w.value(1U);w.value(0U);w.value(2U);channel.send(ipc::Kind::preparation_progress,w);}
                else channel.send(ipc::Kind::preparation_progress,ipc::encode_preparation(token,{phase,component,components}));
            };
            report(PreparationPhase::optimizing,1);
            Sleep(preparation_behavior==3?30000:2000);
            if(preparation_behavior==2){channel.message(ipc::Kind::failure,last,"Generated preparation failure.");continue;}
            for(unsigned component=1;component<=components;++component){
                if(component!=1){report(PreparationPhase::optimizing,component);Sleep(800);}
                report(PreparationPhase::validating,component);report(PreparationPhase::saving,component);report(PreparationPhase::ready,component);
            }
            fixture_prepared=true;
            if(preparation_behavior==7){
                channel.message(ipc::Kind::failure,last,"Generated read failure after setup.");
                continue;
            }
        }
        if(fragmented.retained){
            Sleep(120);ipc::Writer result;result.token(last);result.value(1U);retained_page(result,last.request,command.parameter>>8);
            result.value(1.0);result.value(std::uint64_t{});result.value(0.0);result.value(0.0);result.value(1U);result.value(0U);channel.send(ipc::Kind::result,result);continue;
        }
        if(fragmented.horizontal){
            ipc::Writer result;result.token(last);result.value(1U);horizontal_page(result);
            result.value(1.0);result.value(std::uint64_t{});result.value(0.0);result.value(0.0);result.value(1U);result.value(0U);channel.send(ipc::Kind::result,result);continue;
        }
        if(fragmented.caption){
            ipc::Writer result;result.token(last);result.value(1U);caption_page(result);
            result.value(1.0);result.value(std::uint64_t{});result.value(0.0);result.value(0.0);result.value(1U);result.value(0U);channel.send(ipc::Kind::result,result);continue;
        }
        if(fragmented.paragraphs){
            if(fragmented.changing)Sleep(200); // Leaves a generated read in flight for the failure case.
            ipc::Writer result;result.token(last);
            if(fragmented.monitors){
                result.value(2U);fragmented_page(result,{-1200,-800,1024,768},fragmented.paragraphs,last.request,false);fragmented_page(result,{1000,600,640,1024},fragmented.paragraphs,last.request,false);
            }else{result.value(1U);fragmented_page(result,{17,19,1400,1100},fragmented.paragraphs,last.request,fragmented.changing);}
            result.value(1.0);result.value(std::uint64_t{});result.value(0.0);result.value(0.0);result.value(1U);result.value(0U);channel.send(ipc::Kind::result,result);continue;
        }
        if(dense){
            ipc::Writer result;result.token(last);result.value(1U);rectangle(result,{17,19,1400,1100});result.value(512U);
            for(unsigned n=0;n<512;++n){
                result.text("Token"+std::to_string(n));const auto x=10+static_cast<int>(n%16)*80,y=10+static_cast<int>(n/16)*30;
                for(const auto coordinate:{x,y,x+65,y,x+65,y+20,x,y+20})result.value(static_cast<float>(coordinate));
                result.value(.99F);result.value(8U);result.value(n);result.value(0U);result.value(0xffffffU);result.value(1U);result.value(0.0F);
            }
            result.value(1.0);result.value(std::uint64_t{});result.value(0.0);result.value(0.0);result.value(1U);result.value(0U);channel.send(ipc::Kind::result,result);continue;
        }
        if(command.parameter&0x20000000U){
            // Generated empty read: one monitor and no words.
            Sleep(80);ipc::Writer result;result.token(last);result.value(1U);rectangle(result,{17,19,640,480});result.value(0U);
            result.value(1.0);result.value(std::uint64_t{});result.value(0.0);result.value(0.0);result.value(1U);result.value(0U);channel.send(ipc::Kind::result,result);continue;
        }
        if(stall) { channel.message(ipc::Kind::status,last,"Generated worker has entered the stall fixture.");if(chatty)for(int n=0;n<300;++n) { Sleep(100);channel.message(ipc::Kind::status,last,"Generated stalled progress."); }else Sleep(30000); }else Sleep(80);
        ipc::Writer result;result.token(last);result.value(1U);rectangle(result,{17,19,640,480});result.value(4U);
        result.text("Generated");bool first=true;for(int coordinate:{10,10,180,10,180,40,10,40}) { result.value(invalid_result && first?-.25F:static_cast<float>(coordinate));first=false; }result.value(.99F);result.value(8U);result.value(0U);
        result.value(0U);result.value(0xe8d9b7U);result.value(encode_color_flags(1,0));result.value(0.0F); // Flat paper (decision 0026); the next word is not measured.
        result.text("12345");for(int coordinate:{10,60,100,60,100,90,10,90})result.value(static_cast<float>(coordinate));result.value(.99F);result.value(8U);result.value(1U);
        result.value(0U);result.value(0xffffffU);result.value(1U);result.value(0.0F);
        // Confident text remains readable when its visual ink fit is refused.
        result.text("Dialogue");for(int coordinate:{10,110,160,110,160,145,10,145})result.value(static_cast<float>(coordinate));result.value(.99F);result.value(2U);result.value(2U);
        result.value(0U);result.value(0xffffffU);result.value(0U);result.value(0.0F);
        result.text("Uncertain");for(int coordinate:{10,170,170,170,170,205,10,205})result.value(static_cast<float>(coordinate));result.value(.4F);result.value(1U);result.value(3U);
        result.value(0U);result.value(0xffffffU);result.value(0U);result.value(0.0F);
        result.value(1.0);result.value(std::uint64_t{});result.value(0.0);result.value(0.0);result.value(1U);result.value(0U);channel.send(ipc::Kind::result,result);
    }
}
}
int wmain(int argc,wchar_t** argv) {
    // Worker stdout is binary IPC. Numeric bucket stdout belongs exclusively
    // to the separate offline diagnostic executable, even with inherited flags.
    SetEnvironmentVariableW(L"OKUREAD_TEST_BUCKET_TRACE",nullptr);
    try {
        if(argc==2 && std::wstring_view(argv[1])==L"--private-generated-capture")return serve(0,true);
        if(argc==3 && std::wstring_view(argv[1])==L"--private-image-file")return private_file_worker(argv[2]);
        if(argc==2 && std::wstring_view(argv[1])==L"--offscreen-self-test")return offscreen_self_test();
        if(argc==2 && std::wstring_view(argv[1])==L"--generated-ocr-once")return generated_ocr_once();
        if(argc==2 && std::wstring_view(argv[1])==L"--protocol-fixture")return protocol_fixture(false);
        if(argc==2){
            constexpr std::array<std::wstring_view,7> modes{L"--preparation-protocol-fixture",L"--preparation-failure-protocol-fixture",L"--preparation-stall-protocol-fixture",
                L"--preparation-invalid-protocol-fixture",L"--preparation-authority-protocol-fixture",L"--preparation-multi-protocol-fixture",
                L"--preparation-read-failure-protocol-fixture"};
            const auto found=std::find(modes.begin(),modes.end(),std::wstring_view(argv[1]));
            if(found!=modes.end()){if(!on_isolated_test_desktop())return 77;return protocol_fixture(false,false,false,false,false,{},0,0,static_cast<unsigned>(found-modes.begin()+1));}
        }
        if(argc==2 && std::wstring_view(argv[1])==L"--residency-silent-protocol-fixture"){if(!on_isolated_test_desktop())return 77;return protocol_fixture(false,false,false,false,false,{},0,1);}
        if(argc==2 && std::wstring_view(argv[1])==L"--residency-invalid-protocol-fixture"){if(!on_isolated_test_desktop())return 77;return protocol_fixture(false,false,false,false,false,{},0,2);}
        if(argc==2 && std::wstring_view(argv[1])==L"--preload-failure-protocol-fixture"){if(!on_isolated_test_desktop())return 77;return protocol_fixture(false,false,false,false,false,{},1);}
        if(argc==2 && std::wstring_view(argv[1])==L"--preload-delay-protocol-fixture"){if(!on_isolated_test_desktop())return 77;return protocol_fixture(false,false,false,false,false,{},2);}
        if(argc==2 && std::wstring_view(argv[1])==L"--preload-stall-protocol-fixture"){if(!on_isolated_test_desktop())return 77;return protocol_fixture(false,false,false,false,false,{},3);}
        if(argc==2 && std::wstring_view(argv[1])==L"--silent-cancel-protocol-fixture"){if(!on_isolated_test_desktop())return 77;return protocol_fixture(false,false,false,false,true);}
        if(argc==2 && std::wstring_view(argv[1])==L"--dense-protocol-fixture")return protocol_fixture(false,false,false,true);
        if(argc==2 && std::wstring_view(argv[1])==L"--fragmented128-protocol-fixture"){if(!on_isolated_test_desktop())return 77;return protocol_fixture(false,false,false,false,false,{128});}
        if(argc==2 && std::wstring_view(argv[1])==L"--horizontal-protocol-fixture"){if(!on_isolated_test_desktop())return 77;return protocol_fixture(false,false,false,false,false,{0,false,false,true});}
        if(argc==2 && std::wstring_view(argv[1])==L"--caption-protocol-fixture"){if(!on_isolated_test_desktop())return 77;return protocol_fixture(false,false,false,false,false,{0,false,false,false,false,true});}
        if(argc==2 && std::wstring_view(argv[1])==L"--fragmented512-protocol-fixture"){if(!on_isolated_test_desktop())return 77;return protocol_fixture(false,false,false,false,false,{512});}
        if(argc==2 && std::wstring_view(argv[1])==L"--changing-protocol-fixture"){if(!on_isolated_test_desktop())return 77;return protocol_fixture(false,false,false,false,false,{32,true});}
        if(argc==2 && std::wstring_view(argv[1])==L"--retained-protocol-fixture"){if(!on_isolated_test_desktop())return 77;return protocol_fixture(false,false,false,false,false,{0,false,false,false,true});}
        if(argc==2 && std::wstring_view(argv[1])==L"--monitors-protocol-fixture"){if(!on_isolated_test_desktop())return 77;return protocol_fixture(false,false,false,false,false,{40,false,true});}
        if(argc==2 && std::wstring_view(argv[1])==L"--invalid-protocol-fixture")return protocol_fixture(false,false,true);
        if(argc==2 && std::wstring_view(argv[1])==L"--stalled-protocol-fixture")return protocol_fixture(true);
        if(argc==2 && std::wstring_view(argv[1])==L"--chatty-protocol-fixture")return protocol_fixture(true,true);
        if(argc!=3 || std::wstring_view(argv[1])!=L"--parent-pid")return 2;
        size_t used{};const auto pid=std::stoul(argv[2],&used);if(!pid || used!=wcslen(argv[2]))return 2;
        return serve(pid);
    } catch(const std::exception& error) { std::cerr << error.what() << '\n';return 1; }
    catch(...) { std::cerr << "The isolated worker could not initialize.\n";return 1; }
}
