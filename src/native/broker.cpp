#include "broker.hpp"
#include "../prototype/accelerator.hpp"
#include "../prototype/isolated_desktop.hpp"
#include "../prototype/read_failure.hpp"
#include <dwmapi.h>

namespace okuread::native_app {
namespace {
using namespace prototype;
using Clock=std::chrono::steady_clock;
// Avoid starting a driver-linked executable on a machine without that
// driver. Windows could otherwise raise a loader error dialog before main.
bool driver_present(const accelerator::Worker& candidate) {
    if(candidate.system_driver.empty())return true;
    wchar_t system[MAX_PATH]{};
    const auto n=GetSystemDirectoryW(system,MAX_PATH);
    if(!n || n>=MAX_PATH)return false;
    const auto path=std::filesystem::path(system)/candidate.system_driver;
    const auto attributes=GetFileAttributesW(path.c_str());
    return attributes!=INVALID_FILE_ATTRIBUTES && !(attributes&FILE_ATTRIBUTE_DIRECTORY);
}
struct Packet{ipc::Kind kind;std::vector<std::byte> bytes;};
std::optional<Packet> packet(Process& child,std::vector<std::byte>& buffer){
    const bool open=child.read_some(buffer,ipc::maximum_payload+sizeof(ipc::Header)+65536);
    if(buffer.size()>=sizeof(ipc::Header)){
        ipc::Header h{};std::memcpy(&h,buffer.data(),sizeof(h));
        require(h.magic==ipc::magic && h.bytes<=ipc::maximum_payload && h.kind>=101 && h.kind<=109,"Invalid worker header.");
        if(buffer.size()>=sizeof(h)+h.bytes){
            Packet result{static_cast<ipc::Kind>(h.kind),{buffer.begin()+sizeof(h),buffer.begin()+sizeof(h)+h.bytes}};
            buffer.erase(buffer.begin(),buffer.begin()+sizeof(h)+h.bytes);return result;
        }
    }
    require(open,"Worker channel closed.");return {};
}
void send(Process& child,ipc::Kind kind,RequestToken token={},HWND source=nullptr,unsigned parameter=0){
    const auto bytes=ipc::packet(kind,ipc::encode({kind,token,reinterpret_cast<std::uint64_t>(source),parameter}));child.write(bytes);
}
RequestToken message_token(const Packet& value){
    ipc::Reader reader{value.bytes};const auto token=reader.token();(void)reader.text();reader.end();return token;
}
}
Broker::Broker(HWND owner,std::filesystem::path directory,std::wstring fixture,unsigned budget,std::chrono::milliseconds request_budget,std::function<bool()> before_read,bool keep_models,bool preload,std::function<bool()> composition_barrier,prototype::ModelRetention retention,std::chrono::milliseconds preparation_budget,bool extra_models,unsigned preferred_backend)
    :owner_(owner),directory_(std::move(directory)),fixture_(std::move(fixture)),budget_(budget),request_budget_(request_budget),preparation_budget_(preparation_budget),keep_(keep_models),preload_(preload),before_read_(std::move(before_read)),composition_barrier_(std::move(composition_barrier)){
    require(owner_ && budget_>=512 && budget_<=8192 && preparation_budget_.count()>0 && preparation_budget_<=maximum_preparation,"Invalid broker configuration.");retention.validate();
    preferred_=fixture_.empty()?preferred_backend:0;
    extra_models_=extra_models;gpu_idle_ms_=retention.gpu.count();memory_idle_ms_=retention.memory.count();thread_=std::thread([this]{run();});
    if(fixture_.empty()) {
        try { probe_thread_=std::thread([this]{probe_workers();}); }
        catch(...) {available_=1;} // Automatic mode never depends on the settings probe.
    } else available_=1;
}
void Broker::probe_workers() noexcept {
    // Probe in disposable workers. No frames or inference, no driver code
    // on the UI thread. Probe failures only hide an optional manual choice.
    unsigned mask=1;
    for (const auto* candidate:accelerator::candidates(accelerator::compiled,false)) {
        if(stopping_)return;
        if(!candidate)continue;
        try {
            if(!driver_present(*candidate))continue;
            Process probe(directory_/candidate->executable,L"--probe");
            const auto end=Clock::now()+std::chrono::seconds(10);
            while(!probe.wait(40))if(stopping_ || Clock::now()>=end)break;
            if(!stopping_ && !probe.running() && probe.exit_code()==0) {
                mask|=accelerator::mask(candidate->backend);
            }
        }catch(...) {}
    }
    available_=mask;
    PostMessageW(owner_,backend_availability_message,0,0);
}
Broker::~Broker(){stopping_=true;cancel();if(thread_.joinable())thread_.join();if(probe_thread_.joinable())probe_thread_.join();}
void Broker::scheduled_hint(){
    if(!fixture_.empty() && !fixture_.starts_with(L"--private-image-file "))return;
    std::lock_guard lock(mutex_);if(hint_allowed_ && !pending_)test_hint_=RequestToken{};wake_.notify_one();
}
void Broker::read(RequestToken token,HWND){
    std::lock_guard lock(mutex_);
    const auto epoch=epoch_.load();
    // A UI timeout can retire a cancelled request before the broker has
    // picked it up. It has no GPU work to drain and its UI token is retired.
    require(!pending_ || pending_->epoch!=epoch,"A worker request is already queued.");
    pending_=Request{token,epoch,Clock::now()};wake_.notify_one();
}
std::optional<reading_fixture::RefreshUpdate> Broker::take(){
    std::lock_guard lock(mutex_);if(results_.empty())return {};auto value=std::move(results_.front());results_.pop_front();return value;
}
std::optional<PreparationUpdate> Broker::take_preparation(){
    std::lock_guard lock(mutex_);auto value=std::move(preparation_);preparation_.reset();return value;
}
void Broker::post_preparation(PreparationUpdate value){
    bool notify{};
    {std::lock_guard lock(mutex_);notify=!preparation_;preparation_=std::move(value);}
    if(notify)PostMessageW(owner_,model_preparation_message,0,0);
}
void Broker::post(reading_fixture::RefreshUpdate value){
    QueryPerformanceCounter(&value.posted);
    {std::lock_guard lock(mutex_);require(results_.size()<2,"Worker result queue is full.");results_.push_back(std::move(value));}
    PostMessageW(owner_,reading_fixture::refresh_message,0,0);
}
void Broker::run() noexcept {
    std::unique_ptr<Process> worker;std::vector<std::byte> input;bool previous_keep{},configured_keep{},preload_attempted{};
    ModelResidency residence;
    std::uint64_t control_request{};
    const auto keep_gpu=[&](){return keep_.load() || automatic_.load();};
    const auto options=[&](bool gpu){return ipc::ResidencyOptions{budget_,gpu,memory_idle_ms_.load()>0,extra_models_.load()}.encode();};
    const accelerator::Worker* active{};
    const auto location=[&](unsigned value,std::uint64_t bytes=0){
        if(value==2 && active==&accelerator::host)value=1;
        SetPropW(owner_,L"OkuRead.App.ModelsLocation",reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(value)));
        SetPropW(owner_,L"OkuRead.App.ModelMemoryBytes",reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(bytes)));
        PostMessageW(owner_,model_residency_message,value,0);
    };
    std::uint64_t residency_revision{};bool configured_extra=extra_models_;
    // OCR frame adapters of the last metrics packet, as packed DXGI LUIDs
    // for in-process matching by the issue report only. The report accepts
    // them only while OkuRead.Latency.WorkerMetricsGeneration names its read,
    // so the generation is cleared before and stamped after these change.
    std::uint32_t published_adapters{};
    const auto adapter_name=[](std::uint32_t index){return L"OkuRead.Latency.OcrAdapter"+std::to_wstring(index);};
    const auto publish_adapters=[&](std::uint32_t count,const auto& luids){
        // A LUID needs 64 bits; a narrower HANDLE publishes no adapters.
        if constexpr(sizeof(UINT_PTR)<sizeof(std::uint64_t))count=0;
        SetPropW(owner_,L"OkuRead.Latency.OcrAdapterCount",nullptr);
        for(std::uint32_t i=count;i<published_adapters;++i)SetPropW(owner_,adapter_name(i).c_str(),nullptr);
        for(std::uint32_t i=0;i<count;++i)SetPropW(owner_,adapter_name(i).c_str(),reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(luids[i])));
        published_adapters=count;
        SetPropW(owner_,L"OkuRead.Latency.OcrAdapterCount",reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(count)));
    };
    std::optional<RequestToken> retired;bool worker_ready{},scheduled_hint_active{};std::uint64_t scheduled_hint_epoch{},scheduled_hint_revision{};
    // Capture targets kept by the product worker belong to the epoch of the
    // request that created them; any cancel (Close, Pause, desktop change)
    // drops them. Generated and file workers have none and get no notice.
    bool capture_targets{};std::uint64_t capture_epoch{};
    const auto stop_worker=[&](){RemovePropW(owner_,L"OkuRead.App.Accelerator");worker.reset();worker_ready=false;scheduled_hint_active=false;capture_targets=false;input.clear();retired.reset();deadline_.cancel();residence.released_all();location(0);SetPropW(owner_,L"OkuRead.App.WorkerPid",nullptr);SetPropW(owner_,L"OkuRead.App.ModelsPreloaded",nullptr);};
    unsigned selection=preferred_.load();
    bool exhausted{};
    const auto start_worker=[&](Clock::time_point end,const auto& cancelled,std::chrono::milliseconds budget){
        if(worker){
            require(deadline_.arm(worker->pid(),budget),"Worker deadline unavailable.");
            return;
        }
        exhausted=false;
        const auto args=fixture_.empty()?L"--parent-pid "+std::to_wstring(GetCurrentProcessId()):fixture_;
        for(const auto* candidate:accelerator::candidates(accelerator::compiled,!fixture_.empty(),selection)){
            if(!candidate)continue;
            active=candidate;
            if(fixture_.empty() && !driver_present(*candidate))continue;
            require(!cancelled() && Clock::now()<end,"Worker startup cancelled.");
            const auto executable=directory_/candidate->executable;
            if(fixture_.empty() && GetFileAttributesW(executable.c_str())==INVALID_FILE_ATTRIBUTES){
                const auto error=GetLastError();
                if(error==ERROR_FILE_NOT_FOUND || error==ERROR_PATH_NOT_FOUND)continue;
            }
            worker=std::make_unique<Process>(executable,args);
            SetPropW(owner_,L"OkuRead.App.WorkerPid",reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(worker->pid())));
            try {
                const auto remaining=std::chrono::duration_cast<std::chrono::milliseconds>(end-Clock::now());
                require(remaining.count()>0 && deadline_.arm(worker->pid(),remaining),"Worker deadline unavailable.");
                for(;;){
                    require(!cancelled() && Clock::now()<end,"Worker startup cancelled.");
                    if(auto value=packet(*worker,input)){
                        require(value->kind==ipc::Kind::ready && message_token(*value)==RequestToken{},"Worker readiness invalid.");
                        worker_ready=true;
                        SetPropW(owner_,L"OkuRead.App.Accelerator",reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(candidate->backend)));
                        return;
                    }
                    worker->wait_output(10);
                }
            } catch(...) {
                if(!fixture_.empty() || worker_ready ||
                   cancelled() || Clock::now()>=end || !input.empty() || !worker->wait(500) ||
                   !accelerator::declined(*candidate,worker->exit_code()))throw;
                deadline_.cancel();
                worker.reset();
                SetPropW(owner_,L"OkuRead.App.WorkerPid",nullptr);
            }
        }
        exhausted=true;
        throw std::runtime_error("No compatible OCR engine.");
    };
    try{
        {
            std::lock_guard lock(mutex_);residency_revision=residency_revision_.load();
            previous_keep=configured_keep=keep_gpu();
            residence.configure({std::chrono::milliseconds(previous_keep?gpu_idle_ms_.load():0),std::chrono::milliseconds(memory_idle_ms_.load())});
            residence.automatic(automatic_);
        }
        while(!stopping_){
            std::optional<Request> request;std::optional<RequestToken> hint;std::uint64_t hint_revision{};
            {std::unique_lock lock(mutex_);wake_.wait_for(lock,std::chrono::milliseconds(20),[&]{return stopping_ || pending_ || test_hint_ || residency_revision_.load()!=residency_revision;});
             if(stopping_)break;if(pending_){request=std::move(pending_);pending_.reset();}hint=std::move(test_hint_);test_hint_.reset();hint_revision=hint_revision_;}
            if(worker && !worker->running())stop_worker();
            // Only switch between requests. Never cancel a ticket or repeat
            // its capture just because the user changed a setting.
            const auto next=preferred_.load();
            if(next!=selection){
                if(worker){
                    try{send(*worker,ipc::Kind::quit);worker->close_input();worker->wait(500);}catch(...){}
                    stop_worker();
                }
                active=nullptr;
                selection=next;
                preload_attempted=true;
            }
            {
                // Sending and revoking precursor authority share this mutex.
                // A queued hint cannot survive Settings/Pause, even across resume.
                std::lock_guard lock(mutex_);
                if(worker && capture_targets && epoch_.load()!=capture_epoch){
                    try{send(*worker,ipc::Kind::preload,{},nullptr,0xf101);}catch(...){}
                    capture_targets=false;
                }
                if(worker && scheduled_hint_active && (epoch_.load()!=scheduled_hint_epoch || !automatic_.load() ||
                   !hint_allowed_ || scheduled_hint_revision!=hint_revision_)){
                    send(*worker,ipc::Kind::cancel);scheduled_hint_active=false;
                }
                if(hint && active && active->wake_hints && hint_allowed_ && hint_revision==hint_revision_ && !request && worker && worker_ready && keep_gpu() && automatic_.load()){
                    send(*worker,ipc::Kind::preload,*hint,nullptr,0xf100);scheduled_hint_active=true;
                    scheduled_hint_epoch=epoch_.load();scheduled_hint_revision=hint_revision;
                }
            }
            if(request)scheduled_hint_active=false;
            if(!request){
                if(residency_revision_.load()!=residency_revision){
                    {
                        std::lock_guard lock(mutex_);residency_revision=residency_revision_.load();
                        previous_keep=keep_gpu();
                        if(configured_extra!=extra_models_){configured_extra=extra_models_;preload_attempted=true;location(0);SetPropW(owner_,L"OkuRead.App.ModelsPreloaded",nullptr);}
                        residence.configure({std::chrono::milliseconds(previous_keep?gpu_idle_ms_.load():0),std::chrono::milliseconds(memory_idle_ms_.load())});
                        residence.automatic(automatic_);
                    }
                    if(worker)try{send(*worker,ipc::Kind::residency,{},nullptr,options(previous_keep));}catch(...){stop_worker();}
                    if(previous_keep && !configured_keep && gpu_idle_ms_.load()>0)preload_attempted=false;
                    if(!previous_keep)SetPropW(owner_,L"OkuRead.App.ModelsPreloaded",nullptr);
                    configured_keep=previous_keep;
                }
                if(worker){
                    const auto due=residence.due(Clock::now());
                    if(due==ModelResidency::Eviction::all){
                        try{
                            require(deadline_.arm(worker->pid(),std::chrono::milliseconds(5000)),"Model release deadline unavailable.");
                            send(*worker,ipc::Kind::quit);worker->close_input();worker->wait(5000);
                        }catch(...){}
                        stop_worker();
                    }else if(due==ModelResidency::Eviction::gpu){
                        // Acknowledge after the worker drains all CUDA users,
                        // releases models and owned image buffers, and applies
                        // host-byte retention. No inference starts here.
                        const RequestToken control{0,++control_request};
                        try{
                            require(deadline_.arm(worker->pid(),std::chrono::milliseconds(5000)),"GPU release deadline unavailable.");
                            const bool memory_expected=memory_idle_ms_.load()>0;
                            send(*worker,ipc::Kind::residency,control,nullptr,ipc::ResidencyOptions{budget_,false,memory_expected,extra_models_.load()}.encode());
                            const auto end=Clock::now()+std::chrono::seconds(5);
                            for(;;){
                                require(!stopping_ && Clock::now()<end,"GPU release acknowledgement timed out.");
                                if(auto value=packet(*worker,input)){
                                    if(value->kind==ipc::Kind::residency_state){
                                        ipc::Reader reader{value->bytes};require(reader.token()==control,"GPU release authority invalid.");
                                        const auto state=ipc::ResidencyState::decode(reader);
                                        require(state.gpu_devices==0 && state.memory_enabled==memory_expected && (memory_expected || state.memory_bytes==0),"Model release acknowledgement is inconsistent.");
                                        residence.released_gpu();previous_keep=false;location(state.memory_bytes?1U:0U,state.memory_bytes);
                                        SetPropW(owner_,L"OkuRead.App.ModelsPreloaded",nullptr);break;
                                    }
                                    require(value->kind==ipc::Kind::status || value->kind==ipc::Kind::cancelled,"Unexpected idle model reply.");
                                    const auto token=message_token(*value);
                                    require(token==RequestToken{} || (retired && token==*retired),"Idle model reply authority invalid.");
                                }else worker->wait_output(10);
                            }
                            deadline_.cancel();
                        }catch(...){stop_worker();}
                    }
                }
                if(preload_ && keep_gpu() && gpu_idle_ms_.load()>0 && !preload_attempted){
                    preload_attempted=true;const auto epoch=epoch_.load();
                    residence.begin();
                    const auto cancelled=[&]{
                        if(stopping_ || preferred_.load()!=selection || !keep_gpu() || epoch_.load()!=epoch)return true;
                        // Give an almost-complete preload a chance to serve
                        // the foreground read, but never wait its full budget.
                        std::lock_guard lock(mutex_);
                        return pending_ && Clock::now()-pending_->queued>=std::chrono::milliseconds(250);
                    };
                    const auto budget=std::min(request_budget_,std::chrono::milliseconds(10000));
                    const auto end=Clock::now()+budget;bool ready{},interrupted{};
                    const auto count=reinterpret_cast<UINT_PTR>(GetPropW(owner_,L"OkuRead.App.PreloadStarts"));
                    SetPropW(owner_,L"OkuRead.App.PreloadStarts",reinterpret_cast<HANDLE>(count+1));
                    SetPropW(owner_,L"OkuRead.App.PreloadState",reinterpret_cast<HANDLE>(1));
                    try{
                        start_worker(end,cancelled,budget);
                        send(*worker,ipc::Kind::residency,{},nullptr,options(true));previous_keep=true;
                        send(*worker,ipc::Kind::preload);
                        for(;;){
                            require(!cancelled() && Clock::now()<end,"Model preload interrupted.");
                            if(auto value=packet(*worker,input)){
                                const auto token=message_token(*value);
                                if(retired && token==*retired && (value->kind==ipc::Kind::status || value->kind==ipc::Kind::cancelled))continue;
                                require(token==RequestToken{},"Model preload authority invalid.");
                                if(value->kind==ipc::Kind::prepared){ready=true;break;}
                                if(value->kind==ipc::Kind::failure || value->kind==ipc::Kind::cancelled)break;
                                require(value->kind==ipc::Kind::status,"Model preload reply invalid.");
                            }else worker->wait_output(10);
                        }
                        deadline_.cancel();
                    }catch(...){
                        interrupted=cancelled();
                        // No frame or inference is active in this phase. A
                        // blocked model loader must not delay Close or Quit;
                        // its process job owns all unfinished setup resources.
                        stop_worker();
                    }
                    SetPropW(owner_,L"OkuRead.App.ModelsPreloaded",reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(ready)));
                    if(worker){residence.completed(Clock::now());if(ready)location(2);}else residence.released_all();
                    SetPropW(owner_,L"OkuRead.App.PreloadState",reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(interrupted?4:ready?2:3)));
                    if(!stopping_ && !interrupted)PostMessageW(owner_,model_preload_message,ready?1:0,0);
                }
                continue;
            }
            const auto ticket=*request;
            exhausted=false; // A previous startup decline cannot describe this ticket's barrier failures.
            residence.begin();
            preload_attempted=true; // This read itself loads the same models.
            SetPropW(owner_,L"OkuRead.Latency.WorkerMetricsGeneration",nullptr);
            publish_adapters(0,std::array<std::uint64_t,1>{});
            const auto latency=[&](const wchar_t* name,Clock::time_point start){const auto us=std::chrono::duration_cast<std::chrono::microseconds>(Clock::now()-start).count();SetPropW(owner_,name,reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(us)));};
            latency(L"OkuRead.Latency.ReadQueueUs",ticket.queued);
            const auto cancelled=[&](){return stopping_ || epoch_.load()!=ticket.epoch;};
            reading_fixture::RefreshUpdate output;output.header={reading_fixture::refresh_magic,2,0,0,ticket.token.session,ticket.token.request};
            bool sent{},worker_completed{},models_released{},wake_hint_sent{},capture_unwound{};Clock::time_point wake_started{};
            // Why this read failed, when the worker says or its exit shows (Opus, UI round 5).
            std::optional<WorkflowFailure> cause;const auto terminations=deadline_.terminations();
            Clock::time_point decoded_at{};
            try{
                auto phase=Clock::now();
                require(!cancelled(),"Read cancelled.");
                bool scheduled_wake=true;wchar_t warm_schedule[512]{};
                const auto warm_length=GetEnvironmentVariableW(L"OKUREAD_TEST_WARMUP_SCHEDULE",warm_schedule,512);
                if(on_isolated_test_desktop() && warm_length && warm_length<512){
                    std::wstring_view remaining(warm_schedule);
                    for(std::uint64_t i=1;i<ticket.token.request;++i){const auto comma=remaining.find(L',');if(comma==remaining.npos){remaining={};break;}remaining.remove_prefix(comma+1);}
                    scheduled_wake=!remaining.empty() && remaining.front()!=L'0';
                }
                if(scheduled_wake && active && active->wake_hints && worker && worker_ready && (fixture_.empty() || fixture_.starts_with(L"--private-image-file "))){
                    send(*worker,ipc::Kind::preload,ticket.token,nullptr,0xf100);wake_hint_sent=true;wake_started=Clock::now();
                    capture_targets=fixture_.empty();capture_epoch=ticket.epoch;
                }
                const auto hiding=Clock::now();
                require(!before_read_ || before_read_(),"Reading document could not close before capture.");
                latency(L"OkuRead.Latency.DocumentHideUs",hiding);
                const auto barrier=Clock::now();
                SetPropW(owner_,L"OkuRead.Latency.CaptureBarrierCalls",reinterpret_cast<HANDLE>(1));
                // The UI verified capture exclusion on ALL retained drawing,
                // reading and control windows before queueing this request. This one
                // application-wide barrier follows the document-process exit
                // acknowledgement too, and precedes every worker read. The app's
                // barrier flushes composition whenever an own window may have been
                // composed without exclusion since its last flush (capture_exposure).
                const bool composed=composition_barrier_?composition_barrier_():SUCCEEDED(DwmFlush());
                latency(L"OkuRead.Latency.CaptureBarrierUs",barrier);
                SetPropW(owner_,L"OkuRead.Latency.CaptureBarrierPassed",reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(composed)));
                require(composed,"Reading windows did not leave the capture composition.");
                require(!cancelled(),"Read cancelled at the capture barrier.");
                // Whole-screen reads need no app selection.
                // The legacy foreground wire slot stays empty.
                const auto request_start=Clock::now();auto end=request_start+request_budget_;bool preparing{};PreparationSequence preparation_sequence;
                latency(L"OkuRead.Latency.BeforeReadUs",phase);phase=Clock::now();
                start_worker(end,cancelled,request_budget_);
                latency(L"OkuRead.Latency.WorkerStartUs",phase);phase=Clock::now();
                previous_keep=keep_gpu();if(fixture_!=L"--generated-ocr-once"){const auto policy=options(previous_keep);configured_extra=(policy&4U)==0;send(*worker,ipc::Kind::residency,{},nullptr,policy);}
                if(fixture_==L"--silent-cancel-protocol-fixture"){SetPropW(owner_,L"OkuRead.Test.BeforeSend",reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(ticket.token.request)));Sleep(100);}
                require(!cancelled(),"Read cancelled before send.");
                unsigned parameter=3;
                // Private generated worker-failure test: hold the request
                // until it is deliberately terminated, rather than racing an
                // 80ms successful result. Product workers never get this bit.
                if(fixture_==L"--protocol-fixture" && GetPropW(owner_,L"OkuRead.Test.StallWorker"))parameter|=0x10000000U;
                // Private generated empty-read test: the fixture returns a page with no words.
                if(fixture_==L"--protocol-fixture" && GetPropW(owner_,L"OkuRead.Test.EmptyRead"))parameter|=0x20000000U;
                // Private read-problem test: 1-4 fail with a worker message, 5 exits without the driver.
                if(fixture_==L"--protocol-fixture")
                    if(const auto reason=reinterpret_cast<UINT_PTR>(GetPropW(owner_,L"OkuRead.Test.FailReason"));reason && reason<=5)
                        parameter|=0x40000000U|(static_cast<unsigned>(reason)<<24);
                if(fixture_==L"--retained-protocol-fixture") {
                    const auto fixture_phase=reinterpret_cast<UINT_PTR>(GetPropW(owner_,L"OkuRead.Test.RetainedPhase"));
                    require(fixture_phase<=10,"Generated retained phase invalid.");parameter|=static_cast<unsigned>(fixture_phase)<<8;
                }
                if(wake_hint_sent){
                    wchar_t value[16]{};GetEnvironmentVariableW(L"OKUREAD_TEST_WAKE_LEAD_MS",value,16);
                    wchar_t lead_schedule[512]{};const auto lead_length=GetEnvironmentVariableW(L"OKUREAD_TEST_WAKE_LEAD_SCHEDULE",lead_schedule,512);
                    if(lead_length && lead_length<512){
                        std::wstring_view remaining(lead_schedule);
                        for(std::uint64_t i=1;i<ticket.token.request;++i){const auto comma=remaining.find(L',');require(comma!=remaining.npos,"Private wake lead schedule ended.");remaining.remove_prefix(comma+1);}
                        const auto part=remaining.substr(0,remaining.find(L','));require(part.size()<16,"Private wake lead invalid.");
                        std::fill(std::begin(value),std::end(value),wchar_t{});std::copy(part.begin(),part.end(),value);
                    }
                    const auto lead=std::min<unsigned long>(500,wcstoul(value,nullptr,10));
                    while(!cancelled() && Clock::now()-wake_started<std::chrono::milliseconds(lead))Sleep(1);
                    require(!cancelled(),"Read cancelled during private wake lead.");
                    latency(L"OkuRead.Latency.WakeLeadUs",wake_started);
                }
                send(*worker,ipc::Kind::read,ticket.token,nullptr,parameter);sent=true;capture_targets=fixture_.empty();capture_epoch=ticket.epoch;
                const auto started=reinterpret_cast<UINT_PTR>(GetPropW(owner_,L"OkuRead.App.ReadStarts"));
                SetPropW(owner_,L"OkuRead.App.ReadStarts",reinterpret_cast<HANDLE>(started+1));
                // Dispatch capture first. Decoder startup then overlaps GPU
                // work, creates no windows and waits on an empty input pipe.
                const auto decoder_begin=Clock::now();
                // Pure-Win32 sacrificial decoder, byte-identical to the
                // qualified oku_read_snapshot_check oracle in both modes.
                // native_snapshot() re-validation below is unchanged.
                Process decoder(directory_/L"oku_read_snapshot_decoder.exe",fixture_==L"--silent-cancel-protocol-fixture"?L"--native-app-delayed-stdout":L"--native-app-stdout");
                latency(L"OkuRead.Latency.DecoderStartUs",decoder_begin);
                std::vector<std::byte> result;
                for(;;){
                    if(!cancelled() && Clock::now()>=end)cause=WorkflowFailure::timed_out;
                    require(!cancelled() && Clock::now()<end,"Worker read cancelled.");
                    if(auto value=packet(*worker,input)){
                        if(value->kind==ipc::Kind::preparation_progress){
                            ipc::Reader r{value->bytes};const auto token=r.token();const auto progress=ipc::decode_preparation(r);
                            if(retired && token==*retired)continue;
                            require(token==ticket.token,"Preparation progress authority invalid.");
                            preparation_sequence.accept(progress);
                            if(!preparing){
                                preparing=true;end=std::max(end,request_start+preparation_budget_);
                                require(deadline_.arm(worker->pid(),std::chrono::duration_cast<std::chrono::milliseconds>(end-Clock::now())),"Preparation deadline unavailable.");
                            }
                            if(progress.finished()){
                                end=Clock::now()+request_budget_;
                                require(deadline_.arm(worker->pid(),request_budget_),"Read deadline unavailable after preparation.");
                            }
                            post_preparation({token,progress});continue;
                        }
                        if(value->kind==ipc::Kind::metrics){
                            ipc::Reader r{value->bytes};const auto token=r.token();const auto metric=ipc::WorkerTiming::decode(r);
                            if(retired && token==*retired)continue;
                            require(token==ticket.token,"Worker timing authority invalid.");
                            constexpr const wchar_t* phases[]{L"InventoryUs",L"ModelsUs",L"PrivacyBeforeUs",L"CaptureUs",L"PrivacyAfterUs",L"OcrUs",L"FrameReleaseUs",L"TopologyUs",L"EncodeUs",L"CaptureItemUs",L"CapturePoolUs",L"CaptureSessionUs",L"CaptureFirstFrameUs",L"CaptureCopyUs",L"CaptureCloseUs",L"InventoryFirstUs",L"InventorySecondUs",L"CaptureDeviceUs",L"CaptureTargetUs"};
                            static_assert(std::size(phases)==ipc::WorkerTiming::phase_count);
                            for(unsigned k=0;k<std::size(phases);++k){const auto name=std::wstring(L"OkuRead.Latency.")+phases[k];SetPropW(owner_,name.c_str(),reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(metric.milliseconds[k]*1000)));}
                            SetPropW(owner_,L"OkuRead.Latency.Monitors",reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(metric.monitors)));
                            SetPropW(owner_,L"OkuRead.Latency.HybridMonitors",reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(metric.hybrid_monitors)));
                            SetPropW(owner_,L"OkuRead.Latency.CaptureFailureStage",reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(metric.capture_failure_stage)));
                            SetPropW(owner_,L"OkuRead.Latency.CaptureHresult",reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(metric.capture_hresult)));
                            SetPropW(owner_,L"OkuRead.Latency.DetectorCalls",reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(metric.detector_calls)));
                            SetPropW(owner_,L"OkuRead.Latency.RecognizerCalls",reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(metric.recognizer_calls)));
                            publish_adapters(metric.frame_adapter_count,metric.frame_adapters);
                            SetPropW(owner_,L"OkuRead.Latency.WorkerMetricsGeneration",reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(token.request)));continue;
                        }
                        if(value->kind==ipc::Kind::result){ipc::Reader r{value->bytes};require(r.token()==ticket.token,"Worker result authority invalid.");result=std::move(value->bytes);retired.reset();worker_completed=true;SetPropW(owner_,L"OkuRead.Test.WorkerDone",reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(ticket.token.request)));break;}
                        const auto token=message_token(*value);
                        // A result can win the cancellation race. The queued
                        // cancel may then acknowledge that retired request
                        // before the next read. It must not fail the new read.
                        if(retired && token==*retired && (value->kind==ipc::Kind::cancelled || value->kind==ipc::Kind::status))continue;
                        if(value->kind==ipc::Kind::status && token==ticket.token){
                            ipc::Reader status{value->bytes};(void)status.token();
                            if(status.text()==ipc::models_released){models_released=true;location(0);}
                        }
                        if(value->kind==ipc::Kind::failure && token==ticket.token){
                            ipc::Reader r{value->bytes};(void)r.token();const auto message=r.text();r.end();
                            cause=failure_from_worker_message(message);
                            capture_unwound=worker_message::recoverable_capture(message);
                        }
                        require(value->kind==ipc::Kind::status && (token==RequestToken{} || token==ticket.token),"Worker read failed.");
                    }else worker->wait_output(10);
                }
                deadline_.cancel();
                latency(L"OkuRead.Latency.WorkerUs",phase);phase=Clock::now();
                require(deadline_.arm(decoder.pid(),std::chrono::milliseconds(5000)),"Decoder deadline unavailable.");
                decoder.write(result);decoder.close_input();std::vector<std::byte> decoded;
                const auto decoder_end=Clock::now()+std::chrono::seconds(5);
                while(decoder.read_some(decoded,maximum_native_snapshot)){
                    require(!cancelled() && Clock::now()<decoder_end,"Decoder cancelled.");decoder.wait_output(5);
                }
                require(decoder.wait(500) && decoder.exit_code()==0 && !cancelled(),"Native snapshot decode failed.");
                deadline_.cancel();output=native_snapshot(decoded);
                latency(L"OkuRead.Latency.DecodeUs",phase);
                decoded_at=Clock::now();
                require(output.header.session==ticket.token.session && output.header.request==ticket.token.request,"Native snapshot authority invalid.");
                if(fixture_==L"--generated-ocr-once"){require(worker->wait(5000),"Generated worker did not stop.");stop_worker();}
            }catch(...){
                deadline_.cancel();
                // Failure path only: a stopped worker's exit code can name the cause.
                if(!cancelled()){
                    if(deadline_.terminations()!=terminations)cause=WorkflowFailure::timed_out; // Killed at its time limit.
                    else if(worker && active && (!cause || *cause==WorkflowFailure::ocr_worker) && worker->wait(50))
                        if(const auto exit=accelerator::exit_failure(*active,worker->exit_code()))cause=*exit;
                    if(exhausted && !cause)cause=accelerator::unavailable_failure(accelerator::compiled);
                    if(active && cause==WorkflowFailure::nvidia_gpu)cause=active->missing_device;
                    if(cause)output.failure=static_cast<std::uint8_t>(*cause);
                }
                if(capture_unwound && worker && worker_ready && sent && !cancelled() &&
                   deadline_.terminations()==terminations && worker->running()){
                    // The worker has drained capture, cleared inference results
                    // and sent a terminal reply. Keep the verified models ready.
                    retired.reset();capture_targets=false;
                }else if(worker && cancelled() && worker_ready && ((!sent && !wake_hint_sent) || worker_completed)){
                    // An idle real worker has no cancellation to acknowledge.
                    // Preserve its models rather than waiting five seconds for
                    // a reply that cannot arrive, then killing it needlessly.
                }else if(worker && (sent || wake_hint_sent) && cancelled()){
                    try{
                        require(deadline_.arm(worker->pid(),std::chrono::milliseconds(5000)),"Cancellation deadline unavailable.");
                        send(*worker,ipc::Kind::cancel,ticket.token);const auto end=Clock::now()+std::chrono::seconds(5);bool drained{};
                        while(worker->running() && Clock::now()<end){
                            if(auto value=packet(*worker,input)){
                                if(value->kind==ipc::Kind::preparation_progress){ipc::Reader r{value->bytes};require(r.token()==ticket.token,"Retired preparation authority invalid.");(void)ipc::decode_preparation(r);continue;}
                                if(value->kind==ipc::Kind::metrics){ipc::Reader r{value->bytes};require(r.token()==ticket.token,"Retired timing authority invalid.");(void)ipc::WorkerTiming::decode(r);continue;}
                                if(sent && value->kind==ipc::Kind::status){
                                    ipc::Reader r{value->bytes};
                                    if(r.token()==ticket.token && r.text()==ipc::models_released)location(0);
                                }
                                else if(wake_hint_sent && !sent && value->kind==ipc::Kind::status){ipc::Reader r{value->bytes};const auto token=r.token();const auto text=r.text();r.end();drained=token==ticket.token && text=="Private wake drained.";}
                                else if(value->kind==ipc::Kind::result){ipc::Reader r{value->bytes};drained=r.token()==ticket.token;}
                                else if(value->kind==ipc::Kind::cancelled || value->kind==ipc::Kind::failure)drained=message_token(*value)==ticket.token;
                                if(drained)break;
                            }else worker->wait_output(10);
                        }
                        require(drained,"Worker did not drain.");retired=ticket.token;deadline_.cancel();
                    }catch(...){stop_worker();}
                }else stop_worker();
            }
            if(decoded_at!=Clock::time_point{})latency(L"OkuRead.Latency.BrokerFinishUs",decoded_at);
            if(worker){residence.completed(Clock::now());if(worker_completed && !models_released && (previous_keep || active==&accelerator::host))location(2);}else residence.released_all();
            if(!stopping_)post(std::move(output));
        }
    }catch(...){
        try{reading_fixture::RefreshUpdate failure;failure.transport_failed=true;post(std::move(failure));}catch(...){}
    }
    if(worker){
        try{if(deadline_.arm(worker->pid(),std::chrono::milliseconds(5000))){send(*worker,ipc::Kind::quit);worker->close_input();worker->wait(5000);}}catch(...){}
    }
    stop_worker();
}
} // namespace okuread::native_app
