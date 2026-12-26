// Detector/recognition/word-span conventions derive from OkuFlow
// src/common/uct_tensorrt.cpp and uct_paddle_processing.cpp at
// c0e33a22bcdd9e711a114d3c155134b36242534d. See pristine provenance/notices.
// Whole-screen tiling, capacity recovery, privacy and source authority are new.
#include <cinttypes>
#include "pipeline_internal.hpp"

namespace okuread::prototype {
namespace {
int recognizer_pack_gap() {
    if(verified::flag(L"OKUREAD_TEST_RECOGNIZER_UNPACKED"))return -1;
    constexpr int fallback=PackPolicy::regular_gap;
    if(!on_isolated_test_desktop())return fallback;
    wchar_t value[8]{};const auto n=experiment_value(L"OKUREAD_TEST_RECOGNIZER_PACK_GAP",value,8);
    if(!n)return fallback;
    const std::wstring text(value,n<8?n:0);
    if(text.empty() || text.find_first_not_of(L"0123456789")!=text.npos || text.size()>3)throw std::invalid_argument("Private recognizer pack gap is invalid.");
    const int gap=std::stoi(text);if(gap%8 || gap>256)throw std::invalid_argument("Private recognizer pack gap is invalid.");
    return gap;
}
int recognizer_pack_knob(const wchar_t* name,int fallback,int maximum) {
    if(!on_isolated_test_desktop())return fallback;
    wchar_t value[8]{};const auto n=experiment_value(name,value,8);
    if(!n)return fallback;
    const std::wstring text(value,n<8?n:0);
    if(text.empty() || text.find_first_not_of(L"0123456789")!=text.npos || text.size()>4)throw std::invalid_argument("Private recognizer packing knob is invalid.");
    const int knob=std::stoi(text);if(knob>maximum)throw std::invalid_argument("Private recognizer packing knob is invalid.");
    return knob;
}
} // namespace

FILE* diagnostic_output(){return stderr;}

namespace {
PackPolicy recognizer_pack_policy() {
    PackPolicy policy;policy.gap=recognizer_pack_gap();
    policy.row_crops=recognizer_pack_knob(L"OKUREAD_TEST_RECOGNIZER_PACK_ROW_CROPS",0,gpu::pack_capacity);
    policy.row_columns=std::max(1,recognizer_pack_knob(L"OKUREAD_TEST_RECOGNIZER_PACK_ROW_COLUMNS",policy.row_columns,gpu::pack_width));
    const int density=recognizer_pack_knob(L"OKUREAD_TEST_RECOGNIZER_PACK_DENSE_CROPS",-1,32768);
    if(density>=0)policy.dense_crops=density;
    policy.medium=recognizer_pack_knob(L"OKUREAD_TEST_RECOGNIZER_PACK_MEDIUM",0,1)!=0;
    policy.small_runs=recognizer_pack_knob(L"OKUREAD_TEST_RECOGNIZER_PACK_SMALL_RUNS",0,1)!=0;
    // Explicit private packing experiments retain their original layout.
    policy.compact_labels=density<0 && policy.gap==PackPolicy::regular_gap && !policy.small_runs && !policy.medium &&
        !policy.row_crops && policy.row_columns==PackPolicy::regular_columns;
    return policy;
}

RoutePolicy detector_route_policy() {
    RoutePolicy policy;
    policy.enabled=verified::flag(L"OKUREAD_TEST_DETECTOR_SCALE_ROUTING") && !verified::flag(L"OKUREAD_TEST_DETECTOR_SCALE2_ONLY");
    if(!on_isolated_test_desktop())return policy;
    wchar_t value[8]{};
    const auto knob=[&](const wchar_t* name,int fallback,int low,int high){
        const auto n=experiment_value(name,value,8);if(!n)return fallback;
        const std::wstring text(value,n<8?n:0);
        if(text.empty() || text.find_first_not_of(L"0123456789")!=text.npos)throw std::invalid_argument("Private detector route knob is invalid.");
        const int x=std::stoi(text);if(x<low || x>high)throw std::invalid_argument("Private detector route knob is invalid.");
        return x;};
    auto& rule=policy.rule;
    rule.height=knob(L"OKUREAD_TEST_ROUTE_HEIGHT",rule.height,4,48);
    rule.halo=knob(L"OKUREAD_TEST_ROUTE_HALO",rule.halo,16,256);
    rule.tiles=knob(L"OKUREAD_TEST_ROUTE_TILES",rule.tiles,0,1)!=0;
    rule.tall_tiles=knob(L"OKUREAD_TEST_ROUTE_TALL_TILES",rule.tall_tiles,0,1)!=0;
    rule.mixed=knob(L"OKUREAD_TEST_ROUTE_MIXED",rule.mixed,0,1)!=0;
    rule.floor=knob(L"OKUREAD_TEST_ROUTE_FLOOR",rule.floor,0,16);
    return policy;
}

unsigned retry_batch_policy() {
    if(verified::flag(L"OKUREAD_TEST_RETRY_BATCH1"))return 1;
    if(verified::flag(L"OKUREAD_TEST_RETRY_BATCH4"))return 4;
    return gpu::recognition_batch;
}
} // namespace

AnalyzeOptions AnalyzeOptions::from_env() {
    AnalyzeOptions opts;
    opts.diagnostic_trace = verified::flag(L"OKUREAD_TEST_PIPELINE_DIAGNOSTICS") || verified::flag(L"OKUREAD_TEST_CASCADE_EVIDENCE");
    opts.profile_oriented_ink = verified::flag(L"OKUREAD_TEST_ORIENTED_INK_TIMING");
    opts.seam_windows_enabled = !verified::flag(L"OKUREAD_TEST_NO_SEAM_WINDOWS");
    opts.pack_seam_windows = !verified::flag(L"OKUREAD_TEST_SEAM_WINDOWS_APART");
    opts.blank_veto = !verified::flag(L"OKUREAD_TEST_DISABLE_BLANK_VETO");
    opts.audit_blanks = verified::flag(L"OKUREAD_TEST_AUDIT_BLANK_VETO");
    opts.probability_evidence = verified::flag(L"OKUREAD_TEST_PROBABILITY_GATE_EVIDENCE");
    opts.fast_detector_post = !verified::flag(L"OKUREAD_TEST_LEGACY_DETECTOR_POST");
    opts.rec_unpadded = verified::flag(L"OKUREAD_TEST_REC_UNPADDED");
    opts.buckets = verified::flag(L"OKUREAD_TEST_RECOGNIZER_BUCKETS");
    opts.bucket_trace = verified::flag(L"OKUREAD_TEST_BUCKET_TRACE");
    opts.test_bad_count = verified::flag(L"OKUREAD_TEST_CACHE_BAD_COUNT");
    opts.retry_parity = verified::flag(L"OKUREAD_TEST_RETRY_PARITY");
    if(opts.retry_parity && verified::flag(L"OKUREAD_TEST_RETRY_DIAGNOSE")){
        opts.diagnosis_limit=20;
        wchar_t value[16]{};const auto n=experiment_value(L"OKUREAD_TEST_RETRY_DIAG_LIMIT",value,16);
        if(n){
            if(n>=16)throw std::invalid_argument("Private diagnosis limit is invalid.");
            const std::wstring text(value,n);size_t used{};const auto limit=std::stoul(text,&used);
            if(used!=text.size() || text.find_first_not_of(L"0123456789")!=text.npos || limit<1 || limit>opts.diagnosis_limit)throw std::invalid_argument("Private diagnosis limit is invalid.");
            opts.diagnosis_limit=static_cast<unsigned>(limit);
        }
    }
    opts.retry_batch = retry_batch_policy();
    opts.pack = recognizer_pack_policy();
    opts.route = detector_route_policy();
    return opts;
}

ClockRequest& DeviceClocks::of(int device) {
    std::lock_guard lock(mutex);
    if(const auto found=requests.find(device);found!=requests.end())return *found->second;
    auto request=std::make_unique<ClockRequest>(device,!verified::flag(L"OKUREAD_TEST_CLOCK_REQUEST_OFF"));
    return *requests.emplace(device,std::move(request)).first->second;
}
DeviceClocks& device_clocks() {static DeviceClocks clocks;return clocks;}

Pipeline::Pipeline(const std::filesystem::path& data,int device,const Progress& progress,PipelineSetupTiming* timing,StreamPriority priority,const Cancel& cancel,bool reuse,bool prepare_missing,const EnginePreparation& preparation,size_t residency_budget,bool extra_models,EnginePrecision precision,EngineProfile retries)
    :impl_(std::make_unique<Impl>(data,device,progress,timing,priority,cancel?cancel:Cancel{[]{return false;}},reuse,prepare_missing,preparation,residency_budget,extra_models && !verified::flag(L"OKUREAD_TEST_EXTRA_MODELS_OFF"),precision,retries)) { }
Pipeline::~Pipeline()=default;
void Pipeline::refuse_verified_cache() { clear_verified_cache();impl_->cache.enabled=false;impl_->cache.hasher.release();impl_->cache.image_hasher.release(); }
void Pipeline::verified_cache_epoch(std::uint64_t epoch) { if(impl_->cache.epoch!=epoch){clear_verified_cache();impl_->cache.epoch=epoch;} }
void Pipeline::test_cache_enabled(bool value) { impl_->stream.wait();impl_->cache.clear();impl_->recent_results.clear();impl_->result_domain={};impl_->cache.enabled=value && impl_->cache.hasher.ready() && on_isolated_test_desktop() && verified::flag(L"OKUREAD_TEST_VERIFIED_CACHE"); }
std::array<unsigned char,32> Pipeline::test_token_identity() const { return impl_->cache.token_identity; }
size_t Pipeline::test_cache_entries() const { return impl_->cache.detector.size()+impl_->cache.recognizer.size()+impl_->recent_results.size(); }
void Pipeline::clear_verified_cache() { impl_->stream.wait();impl_->cache.clear();impl_->recent_results.clear();impl_->result_domain={}; }
cudaStream_t Pipeline::stream() const noexcept { return impl_->stream.get(); }
void Pipeline::wait() const { impl_->stream.wait(); }
std::uint64_t Pipeline::test_wait_count() const noexcept {return impl_->stream.wait_count();}
bool Pipeline::detector_bf16() const noexcept { return impl_->detector.bf16(); }
bool Pipeline::recognizer_bf16() const noexcept { return impl_->recognizer.bf16(); }
size_t Pipeline::replay_reservation_bytes() const noexcept {return impl_->replay_bytes();}
void Pipeline::disable_replay_before_inference(){
    impl_->detector.disable_replay_before_inference();
    impl_->recognizer.disable_replay_before_inference();
    if(impl_->small_recognizer)impl_->small_recognizer->disable_replay_before_inference();
    if(impl_->proposal)impl_->proposal->disable_replay_before_inference();
    if(impl_->compact_medium) {
        impl_->compact_medium->disable_replay_before_inference();
        impl_->compact_stats.replay_reservation_bytes=impl_->compact_medium->replay_reservation_bytes();
    }
}

OcrResult Pipeline::analyze(gpu::Image image,std::span<const gpu::Region> masks,unsigned scale,const Cancel& cancel,const Progress& progress,bool curved,const Observation& observe,const DetectionObservation& detect,PipelineTiming* timing,const InkObservation& ink_observe) {
    auto& p=*impl_;const auto started=std::chrono::steady_clock::now();
    struct ClockEnd {ClockRequest& clock;~ClockEnd(){clock.end();}} clock_end{p.clock};
    verified::Transaction transaction{p.cache};
    struct ResultTransaction {Impl& p;verified::Transaction& t;~ResultTransaction(){if(!t.committed)p.recent_results.clear();}} result_transaction{p,transaction};
    if(timing)*timing={};
    const auto opts=AnalyzeOptions::from_env();
    // Spare detector contexts are created between requests, never during one
    // (create_spare_contexts). A creation still in flight finishes before any inference.
    p.adopt_spare_contexts();
    struct Drain { const Stream& stream;~Drain() { stream.wait(); } } drain{p.stream};
    if(!image.surface || image.width<1 || image.height<1 || image.width>snapshot_limits::display_extent || image.height>snapshot_limits::display_extent ||
        (scale!=1 && scale!=2) || masks.size()>128 || !std::isfinite(image.white_nits) || image.white_nits<=0 || image.white_nits>10000)
        throw std::invalid_argument("Unsupported image or privacy metadata.");
    for(const auto& mask:masks)if(mask.x<0 || mask.y<0 || mask.width<1 || mask.height<1 || mask.x>image.width-mask.width || mask.y>image.height-mask.height)
        throw std::invalid_argument("Privacy mask is outside the source.");

    verified::Bytes authority;verified::u64(authority,p.cache.epoch);verified::string(authority,"OkuRead pipeline v18:atlas-v1.1-small48-doubt050095-medium-tall-fixedW1024-batch8-seam-label-retries-normalized-native-detail-square-labels-spacing-split-lines-vertical-stack-inverted-columns");
    verified::u64(authority,blank_veto_min_width);
    verified::append(authority,&blank_veto_threshold,sizeof(blank_veto_threshold));
    verified::string(authority,"detector-scale-route-v1");
    for(const auto field:opts.cache_fields())verified::u64(authority,field);
    verified::u64(authority,p.extra_models_enabled);verified::u64(authority,image.width);verified::u64(authority,image.height);verified::u64(authority,image.fp16);
    verified::append(authority,&image.white_nits,sizeof(image.white_nits));verified::u64(authority,scale);verified::u64(authority,curved);
    verified::string(authority,p.proposal?p.proposal->plan_digest():"no-tiny");verified::string(authority,p.small_recognizer?p.small_recognizer->plan_digest():"no-small");
    verified::string(authority,p.detector.plan_digest());verified::string(authority,p.recognizer.plan_digest());verified::append(authority,p.cache.dictionary.data(),32);
    if(p.compact_medium) {
        verified::string(authority,p.compact_medium->plan_digest());
        verified::string(authority,"short-or-full-v2-verify-blanks");
        verified::u64(authority,compact_retries::valid_limit);
        verified::append(authority,&compact_retries::confidence_margin,sizeof(compact_retries::confidence_margin));
    }
    verified::u64(authority,masks.size());for(const auto& m:masks){verified::u64(authority,m.x);verified::u64(authority,m.y);verified::u64(authority,m.width);verified::u64(authority,m.height);}
    verified::Bytes domain;verified::u64(domain,p.cache.epoch);verified::u64(domain,scale);verified::u64(domain,curved);verified::u64(domain,masks.size());
    verified::u64(domain,opts.seam_windows_enabled);verified::u64(domain,opts.pack_seam_windows);
    for(const auto& m:masks){verified::u64(domain,m.x);verified::u64(domain,m.y);verified::u64(domain,m.width);verified::u64(domain,m.height);}
    const auto domain_key=verified::sha(domain);
    if(p.result_domain!=domain_key){p.recent_results.clear();p.result_domain=domain_key;}
    p.cache.begin(authority);
    image.privacy_count=static_cast<int>(masks.size());image.privacy=nullptr;
    if(!masks.empty()) {
        image.privacy=p.privacy.reserve(masks.size());
        p.uploads.copy(p.privacy.get(),masks,p.stream,"upload_privacy_metadata");
    }
    Impl::AnalyzeContext ctx{
        p, image, masks, scale, curved, cancel, progress, observe, detect, ink_observe, timing,
        started, started, authority, opts,
        GpuTiming(timing!=nullptr || opts.diagnostic_trace),
        GpuTiming(opts.profile_oriented_ink),
        {}, {}, {}, {}, {}, {}, {}, {}, false
    };
    if(ctx.cancelled())return ctx.result;
    if(verified::flag(L"OKUREAD_TEST_DETECTOR_SCALE_ONE"))ctx.scale=1;
    p.cache.image(ctx.image,p.stream,(p.proposal || p.small_recognizer)?24:tile_screen({ctx.image.width,ctx.image.height},ctx.scale).size());
    if(ctx.cancelled())return ctx.result;

    const auto trace_replay=[&] {
        if(!verified::flag(L"OKUREAD_TEST_GRAPH_TRACE"))return;
        // Report the same set of engines charged to the replay budget.
        ReplayStats total{};
        for(const auto* model:{&p.detector,&p.recognizer,p.proposal.get(),p.small_recognizer.get(),p.compact_medium.get()}) {
            if(!model)continue;
            const auto stats=model->replay_stats();
            total.captures+=stats.captures;total.replays+=stats.replays;total.plain+=stats.plain;
            total.releases+=stats.releases;total.refused+=stats.refused;
            total.peak_observed_bytes+=stats.peak_observed_bytes;
            total.binds+=stats.binds;total.shortcuts+=stats.shortcuts;
        }
        std::fprintf(stderr,"{\"event\":\"graph_replay_stats\",\"captures\":%" PRIu64 ",\"replays\":%" PRIu64 ",\"plain\":%" PRIu64 ",\"releases\":%" PRIu64 ",\"refused\":%" PRIu64 ",\"reservation_bytes\":%zu,\"peak_observed_bytes\":%" PRIu64 ",\"binds\":%" PRIu64 ",\"shortcuts\":%" PRIu64 "}\n",
            total.captures,total.replays,total.plain,total.releases,total.refused,replay_reservation_bytes(),
            total.peak_observed_bytes,total.binds,total.shortcuts);
    };
    const bool cascade_reuse=p.cache.enabled && (p.proposal || p.small_recognizer);
    const bool result_cache=cascade_reuse && p.cache.source_ready && !observe && !detect && !ink_observe;
    auto retained=p.recent_results.end();
    if(result_cache)retained=std::find_if(p.recent_results.begin(),p.recent_results.end(),[&](const Impl::CachedResult& entry){return entry.source==p.cache.source_identity;});
    if(retained!=p.recent_results.end()){
        ctx.result=retained->result;ctx.result.detector_calls=0;ctx.result.recognizer_calls=0;ctx.result.elapsed_ms=elapsed_ms(started);
        p.cache.token_identity=retained->tokens;
        std::rotate(p.recent_results.begin(),retained,retained+1);transaction.committed=true;
        trace_replay();
        return ctx.result;
    }

    struct RestoreCache {bool& enabled;bool old;~RestoreCache(){enabled=old;}} restore_cache{p.cache.enabled,p.cache.enabled};
    if(cascade_reuse)p.cache.enabled=false;
    if(p.cache.source_ready && verified::flag(L"OKUREAD_TEST_SOURCE_DROP_INFERENCE")){p.cache.detector.clear();p.cache.recognizer.clear();}
    if(opts.probability_evidence){
        if(p.cache.enabled)throw std::logic_error("Probability gate evidence requires fresh inference.");
        check(cudaMemsetAsync(p.probability_counts.reserve(8),0,8*sizeof(int),p.stream.get()),"probability_gate_reset");
        for(auto& buffer:p.probability_regions)buffer.reserve(8192);
    }

    const bool regional_reuse=result_cache && p.cache.image_hasher.spatial_layout();
    Impl::run_detection_stage(ctx,regional_reuse);
    if(ctx.result.cancelled)return ctx.result;
    Impl::run_recognition_stage(ctx,regional_reuse);
    if(ctx.result.cancelled)return ctx.result;
    Impl::run_appearance_stage(ctx);
    if(ctx.result.cancelled)return ctx.result;

    if(opts.probability_evidence){
        std::array<int,8> found{};check(cudaMemcpyAsync(found.data(),p.probability_counts.get(),sizeof(found),cudaMemcpyDeviceToHost,p.stream.get()),"probability_gate_counts");p.stream.wait();
        for(unsigned g=0;g<found.size();++g){
            std::vector<gpu::Region> regions(found[g]<=8192?found[g]:0);
            if(!regions.empty()){check(cudaMemcpyAsync(regions.data(),p.probability_regions[g].get(),regions.size()*sizeof(gpu::Region),cudaMemcpyDeviceToHost,p.stream.get()),"probability_gate_worklist");p.stream.wait();}
            std::sort(regions.begin(),regions.end(),[](const auto& a,const auto& b){return std::tie(a.y,a.x,a.width,a.height)<std::tie(b.y,b.x,b.width,b.height);});
            if(on_isolated_test_desktop())std::fprintf(diagnostic_output(),"{\"event\":\"probability_gate\",\"threshold\":%.7g,\"count\":%d,\"overflow\":%s,\"metadata_bytes\":%zu,\"regions\":[",probability_thresholds[g],found[g],found[g]>8192?"true":"false",sizeof(int)+regions.size()*sizeof(gpu::Region));
            for(size_t k=0;k<regions.size();++k){const auto r=regions[k];if(on_isolated_test_desktop())std::fprintf(diagnostic_output(),"%s[%d,%d,%d,%d]",k?",":"",r.x,r.y,r.x+r.width,r.y+r.height);}if(on_isolated_test_desktop())std::fprintf(diagnostic_output(),"]}\n");std::fflush(stdout);
        }
    }
    if(ctx.cancelled())return ctx.result;
    transaction.committed=true;p.cache.previous_work=p.cache.det_new+p.cache.det_hits+p.cache.rec_new+p.cache.rec_hits;p.cache.report();
    trace_replay();
    if(verified::flag(L"OKUREAD_TEST_REQUEST_WARMUP_AFTER_IDLE"))p.warmup_last_request=std::chrono::steady_clock::now();
    if(result_cache){
        if(p.recent_results.size()==8)p.recent_results.pop_back();
        p.recent_results.insert(p.recent_results.begin(),{p.cache.source_identity,p.cache.token_identity,ctx.result});
    }
    if(ctx.result.detector_calls)p.analyzed.store(true,std::memory_order_relaxed);
    ctx.result.elapsed_ms=elapsed_ms(started);
    ctx.result.context_tensor_bytes=p.detector.memory_bytes()+p.medium_bytes()+(p.proposal?p.proposal->memory_bytes():0)+(p.small_recognizer?p.small_recognizer->memory_bytes():0);
    return ctx.result;
}

} // namespace okuread::prototype

// File-fixture feasibility probe only. Probability maps stay in memory and
// only numeric word-index statistics leave this function.
void okuread::prototype::Pipeline::test_coarse_evidence(gpu::Image image,const OcrResult& baseline,std::span<const unsigned> accepted) {
    if(!verified::flag(L"OKUREAD_TEST_COARSE_EVIDENCE"))return;
    auto& p=*impl_;p.stream.wait();
    auto map=p.coarse_probabilities(image);
    const auto calls=static_cast<unsigned>(tile_screen({image.width,image.height},1).size());
    const auto maximum=[&](int x0,int y0,int x1,int y1,float threshold,unsigned& count) {
        float value{};count=0;
        for(int y=std::max(0,y0);y<std::min(image.height,y1);++y)for(int x=std::max(0,x0);x<std::min(image.width,x1);++x) {
            const float v=map[static_cast<size_t>(y)*image.width+x];value=std::max(value,v);count+=v>=threshold;
        }return value;
    };
    for(const float threshold:{.0005F,.05F,.1F,.2F,.3F})for(const int radius:{0,8,16,32,64}) {
        std::vector<gpu::Region> refined;
        size_t area{},all_area{};
        for(const auto& tile:tile_screen({image.width,image.height},2)) {
            const int x0=tile.valid.x/2,y0=tile.valid.y/2,x1=(tile.valid.x+tile.valid.width+1)/2,y1=(tile.valid.y+tile.valid.height+1)/2;
            unsigned count{};(void)maximum(x0-radius,y0-radius,x1+radius,y1+radius,threshold,count);
            all_area+=static_cast<size_t>(tile.valid.width)*tile.valid.height;
            if(count){refined.push_back({x0,y0,x1-x0,y1-y0});area+=static_cast<size_t>(tile.valid.width)*tile.valid.height;}
        }
        unsigned lost{};
        for(const auto index:accepted) {
            const auto b=bounds(baseline.words[index].quad.data());unsigned count{};
            const auto value=maximum(static_cast<int>(std::floor(b.left)),static_cast<int>(std::floor(b.top)),static_cast<int>(std::ceil(b.right)),static_cast<int>(std::ceil(b.bottom)),threshold,count);
            bool covered=false;for(const auto& r:refined)if(b.left<r.x+r.width && b.right>r.x && b.top<r.y+r.height && b.bottom>r.y){covered=true;break;}
            lost+=!covered;
            if(!covered)if(on_isolated_test_desktop())std::fprintf(diagnostic_output(),"{\"event\":\"coarse_lost\",\"index\":%zu,\"threshold\":%.6f,\"radius\":%d}\n",static_cast<size_t>(index),threshold,radius);
            if(radius==0)if(on_isolated_test_desktop())std::fprintf(diagnostic_output(),"{\"event\":\"coarse_word\",\"index\":%zu,\"threshold\":%.6f,\"maximum\":%.6f,\"above\":%u}\n",static_cast<size_t>(index),threshold,value,count);
        }
        if(on_isolated_test_desktop())std::fprintf(diagnostic_output(),"{\"event\":\"coarse_summary\",\"threshold\":%.6f,\"radius\":%d,\"baseline_words\":%zu,\"lost\":%u,\"refined_tiles\":%zu,\"area_fraction\":%.6f,\"coarse_calls\":%u}\n",threshold,radius,accepted.size(),lost,refined.size(),double(area)/double(all_area),calls);
    }
}

void okuread::prototype::Pipeline::test_request_warmup(const Cancel& stop) {
    auto& p=*impl_;p.warmup_active=false;
    if(stop && stop())return;
    if(!verified::flag(L"OKUREAD_TEST_REQUEST_WARMUP"))return;
    const auto now=std::chrono::steady_clock::now();const auto prior=p.warmup_last_request;p.warmup_last_request=now;
    if(verified::flag(L"OKUREAD_TEST_REQUEST_WARMUP_AFTER_IDLE") && prior!=std::chrono::steady_clock::time_point{} && now-prior<std::chrono::seconds(2))return;
    const unsigned count=static_cast<unsigned>(verified::limit(L"OKUREAD_TEST_REQUEST_WARMUP_CALLS",8));
    if(!count)return;p.warmup_active=true;
    if(!p.warmup_begin){check(cudaEventCreate(&p.warmup_begin),"warmup_begin_event");check(cudaEventCreate(&p.warmup_end),"warmup_end_event");}
    check(cudaEventRecord(p.warmup_begin,p.stream.get()),"warmup_begin_record");
    const std::array<std::int64_t,4> shape{1,3,960,960};const auto binding=p.detector.bind(shape,true);
    check(cudaMemsetAsync(binding.input,0,3ULL*960*960*sizeof(float),p.stream.get()),"request_scratch_initialize");
#ifdef _WIN32
    const auto mode=verified::limit(L"OKUREAD_TEST_CLOCK_LOAD",4);
    if(verified::flag(L"OKUREAD_TEST_CLOCK_EXPERIMENT")) {
        const auto began=std::chrono::steady_clock::now();
        const bool hold=verified::flag(L"OKUREAD_TEST_CLOCK_HOLD");
        const auto bound=verified::limit(L"OKUREAD_TEST_CLOCK_DURATION_MS",hold?10000:500);
        const auto period=hold?verified::limit(L"OKUREAD_TEST_CLOCK_PERIOD_MS",1000):0;
        if(hold){for(unsigned i=0;i<8;++i)p.detector.enqueue(p.stream.get(),7-i);p.stream.wait();}
        unsigned calls=0;std::string rows;
        if(mode==1 && verified::flag(L"OKUREAD_TEST_CLOCK_BURST8")){
            struct Events {std::array<cudaEvent_t,9> values{};~Events(){for(const auto event:values)if(event)cudaEventDestroy(event);}} events;
            for(auto& event:events.values)check(cudaEventCreate(&event),"burst_probe_event_create");
            check(cudaEventRecord(events.values[0],p.stream.get()),"burst_probe_begin");
            for(unsigned i=0;i<8 && (!stop || !stop());++i){p.detector.enqueue(p.stream.get(),7-i);check(cudaEventRecord(events.values[++calls],p.stream.get()),"burst_probe_call");}
            p.stream.wait();const auto ended=GetTickCount64();float total{};
            check(cudaEventElapsedTime(&total,events.values[0],events.values[calls]),"burst_probe_total");
            for(unsigned i=1;i<=calls;++i){float call_ms{},offset{};check(cudaEventElapsedTime(&call_ms,events.values[i-1],events.values[i]),"burst_probe_interval");check(cudaEventElapsedTime(&offset,events.values[0],events.values[i]),"burst_probe_offset");
                rows+=std::format("{{\"event\":\"clock_load\",\"mode\":1,\"burst8\":true,\"timing\":\"cuda_event_enqueue_interval\",\"tick_ms\":{},\"elapsed_ms\":{},\"call_ms\":{}}}\n",ended-static_cast<ULONGLONG>(std::max(0.F,total-offset)),offset,call_ms);
            }
        }else {
        do {
            if(stop && stop())break;
            const auto start=std::chrono::steady_clock::now();
            if(mode==1)p.detector.enqueue(p.stream.get(),2);
            else gpu::ClockLoad(binding.input,3*960*960,mode==3?3:2,p.stream.get());
            p.stream.wait();++calls;
            rows+=std::format("{{\"event\":\"clock_load\",\"mode\":{},\"tick_ms\":{},\"elapsed_ms\":{},\"call_ms\":{}}}\n",mode,GetTickCount64(),elapsed_ms(began),elapsed_ms(start));
            if(mode==4)break;
            if(period && (!stop || !stop()))Sleep(static_cast<DWORD>(period));
        }while(elapsed_ms(began)<bound && calls<100000 && (!stop || !stop()));
        }
        wchar_t path[1024]{};const auto length=experiment_value(L"OKUREAD_TEST_CLOCK_LOAD_TRACE",path,1024);
        if(length && length<1024){
            const std::wstring name(path);
            if(!installation::is_under_evidence(std::filesystem::path(name)))throw std::invalid_argument("Private clock trace path invalid.");
            std::ofstream trace(std::filesystem::path(name),std::ios::app);trace<<rows;
            if(!trace)throw std::runtime_error("Private clock trace write failed.");
        }

    }else
#endif
    {
    for(unsigned i=0;i<count;++i)p.detector.enqueue(p.stream.get(),count-i-1);
    }
    check(cudaEventRecord(p.warmup_end,p.stream.get()),"warmup_end_record");
    // Same-stream ordering protects scratch output. The caller's normal
    // upload/analysis completion drains the burst; no idle GPU work is added.
}

double okuread::prototype::Pipeline::test_request_warmup_ms() const {
    if(!impl_->warmup_end || !impl_->warmup_active)return 0;
    float ms{};check(cudaEventElapsedTime(&ms,impl_->warmup_begin,impl_->warmup_end),"warmup_elapsed_after_completion");return ms;
}

void okuread::prototype::Pipeline::create_spare_contexts(bool all) noexcept {
    auto& p=*impl_;
    // Almost every page has two tile shapes for the proposer, few have two for the detector.
    for(auto* model:{p.proposal.get(),&p.detector,&p.recognizer,p.small_recognizer.get()})
        if(model && model->create_requested_contexts(all) && !all)return;
}

void okuread::prototype::Pipeline::request_wake(const Cancel& stop){
    if(verified::flag(L"OKUREAD_TEST_WAKE_OFF"))return;
    auto& p=*impl_;const auto began=std::chrono::steady_clock::now();
    // A spare context still being created after the previous request finishes
    // here, on the wake thread while the screen is captured, not in the read.
    // The scratch load below can then never overlap that creation.
    p.adopt_spare_contexts();
    // Posted, never awaited. With the driver's clock request ready the GPU is at
    // full clock within about 20 ms and no scratch inference is needed. The load
    // below remains for a pipeline that has not analysed yet (it also absorbs the
    // slower first inference), while the interface is being prepared, and for
    // drivers without it. OKUREAD_TEST_WAKE_LOAD_KEEP=1 always runs both.
    if(p.clock.begin() && p.analyzed.load(std::memory_order_relaxed) && !verified::flag(L"OKUREAD_TEST_WAKE_LOAD_KEEP"))return;
    const std::array<std::int64_t,4> shape{1,3,960,960};const auto binding=p.detector.bind(shape,true);
    check(cudaMemsetAsync(binding.input,0,3ULL*960*960*sizeof(float),p.stream.get()),"wake_scratch");
    while((!stop || !stop()) && elapsed_ms(began)<1000){p.detector.enqueue(p.stream.get(),0);p.stream.wait();}
    p.stream.wait();
}

void okuread::prototype::Pipeline::prepare_wake(int device) noexcept {try{device_clocks().of(device).prepare();}catch(...){}}
void okuread::prototype::Pipeline::request_wake_without_models() noexcept {
    try{
        if(verified::flag(L"OKUREAD_TEST_WAKE_OFF") || verified::flag(L"OKUREAD_TEST_CLOCK_REQUEST_RESIDENT_ONLY"))return;
        auto& clocks=device_clocks();std::lock_guard lock(clocks.mutex);
        // Only where the interface is ready: this hint never starts a preparation, so a
        // private device cannot be created while the read that follows loads its models.
        for(auto& [device,request]:clocks.requests){(void)device;if(request->state().setup_status==0)(void)request->begin();}
    }catch(...){}
}
okuread::prototype::ClockRequestState okuread::prototype::Pipeline::test_clock_request() const noexcept {return impl_->clock.state();}

std::array<size_t,4> okuread::prototype::Pipeline::model_memory_bytes() const noexcept {const auto& p=*impl_;return {p.detector.memory_bytes(),p.medium_bytes(),p.proposal?p.proposal->memory_bytes():0,p.small_recognizer?p.small_recognizer->memory_bytes():0};}
std::array<okuread::prototype::ModelPlan, 4> okuread::prototype::Pipeline::model_plans() const {
    const auto& p = *impl_;
    auto medium=p.recognizer.model_plan();
    if(p.compact_medium) {
        const auto compact=p.compact_medium->replay_stats();
        medium.plain+=compact.plain;
        medium.replays+=compact.replays;
    }
    return {p.detector.model_plan(), std::move(medium),
            p.proposal ? p.proposal->model_plan() : ModelPlan{},
            p.small_recognizer ? p.small_recognizer->model_plan() : ModelPlan{}};
}

okuread::prototype::ModelPlan okuread::prototype::Pipeline::compact_retry_plan() const {
    return impl_->compact_medium?impl_->compact_medium->model_plan():ModelPlan{};
}

okuread::prototype::CompactRetryStats okuread::prototype::Pipeline::compact_retry_stats() const noexcept {
    return impl_->compact_stats;
}
