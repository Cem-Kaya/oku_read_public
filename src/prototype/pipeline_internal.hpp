#pragma once
// Internal stage interface for the OkuRead GPU OCR pipeline.
// Keeps Pipeline::Impl, per-request options, and stage handoff structs shared
// across pipeline.cpp, pipeline_detect.cpp, pipeline_recognize.cpp, and
// pipeline_appearance.cpp while preserving single-stream ordering and fixed
// CUDA graph buffer addresses.
#include "pipeline.hpp"
#include "compact_retries.hpp"
#include "reading_geometry.hpp"
#include "clock_request.hpp"
#include "proposal_bound.hpp"
#include "recognition_words.hpp"
#include "line_appearance.hpp"
#include "peripheral_ink.hpp"
#include <okuread/prototype/text_style.hpp>
#include "verified_cache.hpp"
#include "verified_proposals.hpp"
#include "detection_merge.hpp"
#include "isolated_desktop.hpp"
#include <okuread/ocr/install_paths.hpp>
#include "paper_cover.hpp"
#include <okuread/display/geometry.hpp>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <deque>
#include <format>
#include <fstream>
#include <filesystem>
#include <numeric>
#include <map>
#include <mutex>
#include <tuple>
#include <unordered_map>


namespace okuread::prototype {

FILE* diagnostic_output();
constexpr size_t maximum_candidates = 16384;
constexpr size_t maximum_words = 32768;
constexpr size_t maximum_text_bytes = 2 * 1024 * 1024;
constexpr size_t maximum_ink_masks = 4096;
constexpr size_t ink_mask_state_bytes = 4ULL * 1024 * 1024;
constexpr size_t ink_mask_output_bytes = 2ULL * 1024 * 1024;
constexpr size_t ink_fill_packed_bytes = 2ULL * 1024 * 1024;
constexpr size_t speculative_ink_limit = 512;
constexpr int blank_veto_min_width = 512;
constexpr float blank_veto_threshold = 0.35F;
inline constexpr std::array<float, 8> probability_thresholds{
    .00001F, .0001F, .0005F, .005F, .05F, .1F, .2F, .3F
};

struct PackPolicy {
    int gap{-1}, row_crops{}, row_columns{640}, dense_crops{dense_run_minimum};
    bool medium{}, small_runs{}, compact_labels{};
};
struct RoutePolicy {
    bool enabled{};
    ScaleRouteRule rule;
};
PackPolicy recognizer_pack_policy();
RoutePolicy detector_route_policy();
unsigned retry_batch_policy();

struct AnalyzeOptions {
    bool diagnostic_trace{};
    bool profile_oriented_ink{};
    bool seam_windows_enabled{true};
    bool pack_seam_windows{true};
    bool blank_veto{true};
    bool audit_blanks{};
    bool probability_evidence{};
    bool fast_detector_post{true};
    bool rec_unpadded{};
    unsigned retry_batch{8};
    PackPolicy pack;
    RoutePolicy route;
    static AnalyzeOptions from_env();
};

struct Box { float left{}, top{}, right{}, bottom{}; };
Box bounds(const float* points);
float area(Box a);
float intersection(Box a, Box b);
float width(const gpu::Quad& q);
float height(const gpu::Quad& q);

struct Candidate {
    gpu::Quad quad;
    bool edge{}, recognition_retry{}, fragment_retry{}, reframed{}, clipped{};
    unsigned char cut{};
    DetectionTileEnds tile_ends;
    unsigned seam_group{};
    bool seam_window{};
};

class Index {
public:
    std::vector<size_t> nearby(Box box) const;
    void add(Box box, size_t index);
private:
    template<class Callback> static void visit(Box box, Callback callback) {
        constexpr float cell = 128;
        const int x0 = static_cast<int>(std::floor(box.left / cell));
        const int x1 = static_cast<int>(std::floor(box.right / cell));
        const int y0 = static_cast<int>(std::floor(box.top / cell));
        const int y1 = static_cast<int>(std::floor(box.bottom / cell));
        if(x1 < x0 || y1 < y0 || static_cast<std::int64_t>(x1 - x0 + 1) * (y1 - y0 + 1) > 16384)
            throw std::length_error("Text geometry exceeds its spatial bound.");
        for(int y = y0; y <= y1; ++y)
            for(int x = x0; x <= x1; ++x)
                callback((static_cast<std::uint64_t>(static_cast<std::uint32_t>(x)) << 32) | static_cast<std::uint32_t>(y));
    }
    std::unordered_map<std::uint64_t, std::vector<size_t>> buckets_;
};

gpu::Quad union_frame(const gpu::Quad& a, const gpu::Quad& b);
void collect(std::vector<Candidate>& output, Index& index, Candidate candidate, bool join_seam_pieces = false);
void drop_seam_slivers(std::vector<Candidate>& candidates);
bool split_stylized_line(const Candidate& a, const Candidate& b);
std::vector<gpu::Quad> windows(const gpu::Quad& q);
bool overlaps_privacy(const Word& word, std::span<const gpu::Region> masks);
void collect_word(std::vector<Word>& output, Index& index, Word word, bool reading_fallback = false);

struct DeviceClocks {
    std::mutex mutex;
    std::map<int, std::unique_ptr<ClockRequest>> requests;
    ClockRequest& of(int device);
};
DeviceClocks& device_clocks();

struct GpuTiming {
    std::array<cudaEvent_t, 12> events{};
    explicit GpuTiming(bool enabled) {
        if(enabled)for(auto& event : events)check(cudaEventCreate(&event), "create_profile_event");
    }
    ~GpuTiming() {
        for(const auto event : events)if(event)check(cudaEventDestroy(event), "destroy_profile_event");
    }
    GpuTiming(const GpuTiming&) = delete;
    GpuTiming& operator=(const GpuTiming&) = delete;
};

struct Pipeline::Impl {
    verified::State cache;
    struct CachedResult {verified::Digest source,tokens;OcrResult result;};
    std::vector<CachedResult> recent_results;verified::Digest result_domain{};
    Stream stream;
    size_t initial_free{};bool extra_models_enabled{true};
    EngineWorkspace workspace;
    EngineOutputScratch stage_scratch;
    // Every engine's model and plan verification starts before the first
    // engine loads, so CPU hashing overlaps serial GPU loading. The engines
    // consume these; the GPU order, admission and outputs are unchanged.
    struct PrefetchedFiles {
        std::array<std::unique_ptr<EngineFiles>,5> files;
        PrefetchedFiles(const std::filesystem::path& data,int device,const Cancel& cancel,bool proposal,bool routed,EnginePrecision precision,EngineProfile retries) {
            if(verified::flag(L"OKUREAD_TEST_SERIAL_ENGINE_FILES"))return;
            files[0]=std::make_unique<EngineFiles>(data,true,cancel);
            files[1]=std::make_unique<EngineFiles>(data,false,cancel);
            if(proposal)files[2]=std::make_unique<EngineFiles>(data,true,cancel,true,false);
            if(routed)files[3]=std::make_unique<EngineFiles>(data,false,cancel,false,true);
            if(routed && retries==EngineProfile::compact_retry)
                files[4]=std::make_unique<EngineFiles>(data,false,cancel,false,false,retries);
            for(auto& entry:files)if(entry)entry->prefetch_plan(device,precision);
        }
        EngineFiles* operator[](size_t index) const noexcept {return files[index].get();}
    } prefetched;
    Engine detector,recognizer;
    std::unique_ptr<Engine> proposal,small_recognizer,compact_medium;
    CompactRetryStats compact_stats;
    size_t medium_bytes() const noexcept {
        return recognizer.memory_bytes()+(compact_medium?compact_medium->memory_bytes():0);
    }
    size_t replay_bytes() const noexcept {
        return detector.replay_reservation_bytes()+recognizer.replay_reservation_bytes()+
            (proposal?proposal->replay_reservation_bytes():0)+(small_recognizer?small_recognizer->replay_reservation_bytes():0)+
            (compact_medium?compact_medium->replay_reservation_bytes():0);
    }
    cudaEvent_t warmup_begin{},warmup_end{};
    std::chrono::steady_clock::time_point warmup_last_request{};bool warmup_active{};
    // Full GPU clocks from the request hint until this read's analysis ends
    // (decision 0023). OKUREAD_TEST_CLOCK_REQUEST_OFF=1 on a private test
    // desktop restores the scratch load of request_wake as the only remedy.
    // The request belongs to the CUDA device and outlives this pipeline.
    ClockRequest& clock;
    // The first inference of a new pipeline is slower, and the scratch load of
    // the first hint absorbs that. It is kept until one analysis has run.
    std::atomic_bool analyzed{};
    std::vector<std::string> dictionary;
    struct DetectorPacket {gpu::DetectionStatus status;gpu::Quad quads[gpu::detection_capacity];};
    struct RecognizerPacket {int counts[gpu::recognition_batch];gpu::Token tokens[gpu::recognition_batch*1024];};
    static_assert(sizeof(DetectorPacket)==24592 && sizeof(RecognizerPacket)==131104);
    DeviceBuffer<DetectorPacket> ahead_detection;
    DeviceBuffer<RecognizerPacket> ahead_recognition;
    std::array<HostBuffer<DetectorPacket>,4> ahead_host_detection;
    std::array<HostBuffer<RecognizerPacket>,4> ahead_host_recognition;
    DeviceBuffer<int> labels,ids,counts,ribbon_offsets;
    DeviceBuffer<DetectorPacket> detector_packet;
    DeviceBuffer<float> scores;
    DeviceBuffer<int> proposal_union,route_heights,route_diagnostic_count;DeviceBuffer<int> probability_counts;std::array<DeviceBuffer<gpu::Region>,8> probability_regions;
    gpu::Component* components() const noexcept { return static_cast<gpu::Component*>(stage_scratch.data()); }
    DeviceBuffer<gpu::Quad> crops,searches;
    DeviceBuffer<gpu::Colors> colors;
    DeviceBuffer<gpu::OrientedFit> fits;
    DeviceBuffer<gpu::Token> tokens;
    DeviceBuffer<gpu::Region> privacy;
    HostBuffer<int> host_counts,host_proposal_counts,host_route_heights;
    // Two sets: detector lookahead queues the next same-shape tile into the
    // other set before the current tile's wait.
    std::array<HostBuffer<DetectorPacket>,2> host_detector_packet;std::array<HostBuffer<int>,2> host_slot_touched;
    std::array<HostBuffer<gpu::SlotBorderRequest>,2> host_slot_requests;std::array<HostBuffer<gpu::AtlasSlotRequest>,2> host_atlas_requests;
    std::array<cudaEvent_t,2> packet_ready{};
    HostBuffer<gpu::Region> host_proposal_regions,host_tall_regions;
    HostBuffer<gpu::Token> host_tokens;
    HostBuffer<gpu::Colors> host_colors;
    HostBuffer<gpu::OrientedFit> host_fits;
    DeviceBuffer<unsigned> fit_mask_pool;
    DeviceBuffer<gpu::InkMaskRequest> ink_mask_requests;
    DeviceBuffer<unsigned char> ink_mask_state,ink_mask_output;
    HostBuffer<unsigned char> host_ink_mask_output;
    DeviceBuffer<unsigned char> ink_fill_packed;
    DeviceBuffer<int> ink_fill_offsets;
    HostBuffer<unsigned char> host_ink_fill_packed;
    HostBuffer<int> host_ink_fill_offsets;
    Impl(const std::filesystem::path& data,int device,const Progress& progress,PipelineSetupTiming* timing,StreamPriority priority,const Cancel& cancel,bool reuse,bool prepare_missing,const EnginePreparation& preparation,size_t residency_budget,bool extra_models,EnginePrecision precision,EngineProfile retries):
        stream(priority),
        initial_free([&]{size_t free{},total{};check(cudaMemGetInfo(&free,&total),"mandatory_budget_before");return free;}()),extra_models_enabled(extra_models),
        workspace(stream.get()),stage_scratch(stream.get(),960*960*sizeof(gpu::Component)),
        prefetched(data,device,cancel,extra_models && !verified::flag(L"OKUREAD_TEST_ATLAS_OFF"),extra_models && !verified::flag(L"OKUREAD_TEST_RECOGNIZER_OFF"),precision,retries),
        detector(data,true,device,stream.get(),false,cancel,progress,precision,timing?&timing->engines[0]:nullptr,prepare_missing,preparation,false,false,&workspace,nullptr,prefetched[0]),
        recognizer(data,false,device,stream.get(),false,cancel,progress,precision,timing?&timing->engines[1]:nullptr,prepare_missing,preparation,false,false,&workspace,&stage_scratch,prefetched[1]),
        clock(device_clocks().of(device)) {
        if(cancel())throw std::runtime_error("Model loading cancelled.");
        auto phase=std::chrono::steady_clock::now();dictionary=load_dictionary(data);
        if(timing)timing->dictionary_ms=elapsed_ms(phase);
        phase=std::chrono::steady_clock::now();
        // Prepare the maximum accepted tensors/scratch before OS capture. Warm
        // inference never allocates a new per-call GPU or pinned-host buffer.
        const std::array<std::int64_t,4> det_shape{1,3,960,960},rec_shape{8,3,48,1024};
        (void)detector.bind(det_shape,true);(void)recognizer.bind(rec_shape);
        (void)labels.reserve(960*960);(void)detector_packet.reserve(2);
        (void)ribbon_offsets.reserve(3600);
        for(auto& packet:host_detector_packet)(void)packet.reserve(1);
        (void)crops.reserve(maximum_words);(void)privacy.reserve(128);
        (void)searches.reserve(maximum_words);(void)colors.reserve(maximum_words);(void)fits.reserve(maximum_words);
        (void)host_colors.reserve(maximum_words);(void)host_fits.reserve(maximum_words);
        (void)fit_mask_pool.reserve(gpu::fit_mask_pool_bytes/sizeof(unsigned));
        (void)ink_mask_requests.reserve(maximum_ink_masks);(void)ink_mask_state.reserve(ink_mask_state_bytes);
        (void)ink_mask_output.reserve(ink_mask_output_bytes);(void)host_ink_mask_output.reserve(ink_mask_output_bytes);
        (void)ink_fill_packed.reserve(ink_fill_packed_bytes);
        (void)ink_fill_offsets.reserve(maximum_ink_masks);(void)host_ink_fill_offsets.reserve(maximum_ink_masks);(void)host_ink_fill_packed.reserve(ink_fill_packed_bytes);
        (void)ids.reserve(8*1024);(void)scores.reserve(8*1024);(void)tokens.reserve(8*1024);(void)counts.reserve(2*gpu::pack_capacity);
        (void)host_tokens.reserve(8*1024);(void)host_counts.reserve(2*gpu::pack_capacity); // Packed calls need two counts per slot; no growth inside a warm read.
        if(verified::flag(L"OKUREAD_TEST_ENQUEUE_AHEAD")) {
            ahead_detection.reserve(4);ahead_recognition.reserve(4);
            check(cudaMemsetAsync(ahead_detection.get(),0,ahead_detection.bytes(),stream.get()),"ahead_initialize_detection");
            check(cudaMemsetAsync(ahead_recognition.get(),0,ahead_recognition.bytes(),stream.get()),"ahead_initialize_recognition");
            for(auto& slot:ahead_host_detection)slot.reserve(1);
            for(auto& slot:ahead_host_recognition)slot.reserve(1);
            stream.wait();
        }
        // Mandatory Medium engines and their maximum tensors are resident first.
        size_t optional_before{},optional_total{};
        check(cudaMemGetInfo(&optional_before,&optional_total),"optional_budget_before");
        size_t admitted=initial_free>optional_before?initial_free-optional_before:0;
        struct OptionalAllocation {
            bool old=optional_model_allocation;
            OptionalAllocation(){optional_model_allocation=true;}
            ~OptionalAllocation(){optional_model_allocation=old;}
        };
        const auto optional=[&](bool tiny,std::unique_ptr<Engine>& target){
            if(cancel())throw std::runtime_error("Model loading cancelled.");
            // Sharing scratch lowers the allocation, but admitting Small at
            // these caps changes which recognizer reads the page.
            const bool preserve_medium_route=!tiny && residency_budget<=640ULL*1024*1024;
            if(!extra_models_enabled || preserve_medium_route || verified::flag(tiny?L"OKUREAD_TEST_ATLAS_OFF":L"OKUREAD_TEST_RECOGNIZER_OFF")){if(preparation)preparation(tiny,PreparationPhase::ready);return;}
            try {
                OptionalAllocation allocation_scope;
                auto engine=std::make_unique<Engine>(data,tiny,device,stream.get(),false,cancel,Progress{[](const std::string&){}},precision,nullptr,prepare_missing,[&](bool d,PreparationPhase phase){if(preparation && phase!=PreparationPhase::ready)preparation(d,phase);},tiny,!tiny,&workspace,tiny?nullptr:&stage_scratch,prefetched[tiny?2:3]);
                if(tiny)(void)engine->bind(det_shape,true);else (void)engine->bind(rec_shape);
                size_t free{},total{};check(cudaMemGetInfo(&free,&total),"optional_budget_after");
                const auto charge=(optional_before>free?optional_before-free:0)+engine->replay_reservation_bytes();
                if(admitted+charge<=residency_budget && free>=640ULL*1024*1024){admitted+=charge;optional_before=free;target=std::move(engine);}
            } catch(const std::exception&) {
                // Optional accelerators never turn a usable Medium read into an error.
                stream.wait();
            }
            if(cancel())throw std::runtime_error("Model loading cancelled.");
            if(preparation)preparation(tiny,PreparationPhase::ready);
        };
        optional(true,proposal);optional(false,small_recognizer);
        (void)host_proposal_counts.reserve(2+2*verified::ProposalLevel::max_tiles);
        for(int b=0;b<2;++b){(void)host_slot_touched[b].reserve(gpu::slot_border_capacity);(void)host_slot_requests[b].reserve(gpu::slot_border_capacity);
            (void)host_atlas_requests[b].reserve(gpu::slot_border_capacity);check(cudaEventCreateWithFlags(&packet_ready[b],cudaEventDisableTiming|cudaEventBlockingSync),"create_packet_event");}
        (void)host_proposal_regions.reserve(8192);(void)host_tall_regions.reserve(8192);
        (void)host_route_heights.reserve(32768+1); // Shared by route heights and the bounded edge-cell list.
        verified::Bytes dict;for(const auto& value:dictionary)verified::string(dict,value);cache.dictionary=verified::sha(dict);
        // Itemized allocated CUDA buffers plus engine-reported context/tensors.
        // This is not a device-global delta or an exclusive process measurement.
        size_t known=detector.memory_bytes()+medium_bytes()+(proposal?proposal->memory_bytes():0)+(small_recognizer?small_recognizer->memory_bytes():0);
        known+=ahead_detection.bytes()+ahead_recognition.bytes();
        known+=labels.bytes()+detector_packet.bytes()+ribbon_offsets.bytes()+crops.bytes()+privacy.bytes()+searches.bytes()+colors.bytes()+fits.bytes()+ids.bytes()+scores.bytes()+tokens.bytes()+counts.bytes();
        // Reserve optional graph metadata before verified-cache admission.
        // This is a policy charge, separate from allocated context/tensors.
        cache.configure(known+replay_bytes(),reuse);

        // This is an optional, prebuilt specialization. Never invoke the
        // builder or add another setup step to a live read. Keep all four
        // ordinary plans if the file is missing or the extra plan cannot fit.
        if(retries==EngineProfile::compact_retry && proposal && small_recognizer) {
            if(cancel())throw std::runtime_error("Model loading cancelled.");
            // Charge the verified cache and reservations for the four
            // ordinary plans first. An extra plan must not evict either.
            check(cudaMemGetInfo(&optional_before,&optional_total),"compact_retry_before");
            const auto start=std::chrono::steady_clock::now();
            try {
                OptionalAllocation allocation_scope;
                auto engine=std::make_unique<Engine>(data,false,device,stream.get(),false,cancel,
                    Progress{[](const std::string&){}},precision,timing?&timing->compact_retry:nullptr,
                    false,EnginePreparation{},false,false,&workspace,&stage_scratch,prefetched[4],retries);
                if(engine->model_plan().precision!=recognizer.model_plan().precision)
                    throw std::runtime_error("Compact and full Medium precision do not match.");
                const std::array<std::int64_t,4> shape{compact_retries::batch,3,48,compact_retries::input_width};
                (void)engine->bind(shape);
                size_t free{},total{};
                check(cudaMemGetInfo(&free,&total),"compact_retry_admission");
                const auto observed=initial_free>free?initial_free-free:0;
                const auto reservation=engine->replay_reservation_bytes();
                const auto reserved=replay_bytes()+reservation;
                const auto charge=observed+reserved;
                const bool fits_cache=!cache.enabled ||
                    verified::State::fits_budget(std::max(observed,known+engine->memory_bytes())+reserved);
                if(fits_cache && charge<=residency_budget && free>=640ULL*1024*1024) {
                    compact_stats.setup_ns=std::chrono::duration_cast<std::chrono::nanoseconds>(
                        std::chrono::steady_clock::now()-start).count();
                    compact_stats.observed_bytes=optional_before>free?optional_before-free:0;
                    compact_stats.replay_reservation_bytes=reservation;
                    compact_medium=std::move(engine);
                }
            } catch(const std::exception&) {
                stream.wait();
            }
            if(cancel())throw std::runtime_error("Model loading cancelled.");
        }

        prefetched.files={};
        if(timing)timing->buffers_ms=elapsed_ms(phase);
    }
    std::vector<float> coarse_probabilities(gpu::Image image,const Cancel& cancel={}) {
    if(static_cast<size_t>(image.width)*image.height>64ULL*1024*1024)throw std::length_error("Private coarse map exceeds its fixture bound.");
    std::vector<float> map(static_cast<size_t>(image.width)*image.height,0.F);

    const auto tiles=tile_screen({image.width,image.height},1);unsigned coarse_index{};
    for(const auto& tile:tiles) {
        if(cancel && cancel())throw std::runtime_error("Private coarse refinement cancelled.");
        const std::array<std::int64_t,4> shape{1,3,tile.scaled.height,tile.scaled.width};
        const auto binding=detector.bind(shape);
        gpu::Normalize(image,{{tile.valid.x,tile.valid.y,tile.valid.width,tile.valid.height},1},binding.input,tile.scaled.width,tile.scaled.height,stream.get());
        check(cudaGetLastError(),"coarse_normalize");detector.enqueue(stream.get(),std::min(2U,static_cast<unsigned>(tiles.size())-++coarse_index));
        const int h=static_cast<int>(binding.output_shape[2]),w=static_cast<int>(binding.output_shape[3]);
        std::vector<float> probabilities(static_cast<size_t>(w)*h);
        check(cudaMemcpyAsync(probabilities.data(),binding.output,probabilities.size()*sizeof(float),cudaMemcpyDeviceToHost,stream.get()),"coarse_fixture_probabilities");stream.wait();
        for(int y=0;y<tile.valid.height;++y)for(int x=0;x<tile.valid.width;++x) {
            const int mx=x*w/tile.scaled.width,my=y*h/tile.scaled.height;
            auto& value=map[static_cast<size_t>(y+tile.valid.y)*image.width+x+tile.valid.x];
            const auto probability=probabilities[static_cast<size_t>(my)*w+mx];
            if(!std::isfinite(probability) || probability<0 || probability>1)throw std::runtime_error("Private coarse probability is invalid.");
            value=std::max(value,probability);
        }
    }
        return map;
    }
    ~Impl() { stream.wait();for(const auto event:packet_ready)if(event)check(cudaEventDestroy(event),"destroy_packet_event");if(warmup_begin)check(cudaEventDestroy(warmup_begin),"warmup_release_begin");if(warmup_end)check(cudaEventDestroy(warmup_end),"warmup_release_end"); }

    struct AnalyzeContext {
        Pipeline::Impl& p;
        gpu::Image image;
        std::span<const gpu::Region> masks;
        unsigned scale{};
        bool curved{};
        const Cancel& cancel;
        const Progress& progress;
        const Pipeline::Observation& observe;
        const Pipeline::DetectionObservation& detect;
        const Pipeline::InkObservation& ink_observe;
        PipelineTiming* timing{};
        std::chrono::steady_clock::time_point started;
        std::chrono::steady_clock::time_point phase;
        const verified::Bytes& authority;
        AnalyzeOptions opts;
        GpuTiming gpu_timing;
        GpuTiming ink_timing;
        OcrResult result;

        // Detection -> recognition -> appearance handoff state.
        std::vector<Candidate> candidates, flat_fallbacks;
        Index fallback_index;
        std::vector<Box> unsupported, cut_unsupported, retry_sources;
        std::vector<std::vector<gpu::Quad>> seam_choices;
        bool ahead{};

        bool cancelled() {
            if(cancel()) {
                result.cancelled = true;
                result.complete = false;
                result.words.clear();
                return true;
            }
            return false;
        }
        void mark(double PipelineTiming::* field) {
            if(timing) {
                timing->*field = elapsed_ms(phase);
                phase = std::chrono::steady_clock::now();
            }
        }
    };

    static void run_detection_stage(AnalyzeContext& ctx, bool regional_reuse);
    static void run_recognition_stage(AnalyzeContext& ctx, bool regional_reuse);
    static void run_appearance_stage(AnalyzeContext& ctx);
};

} // namespace okuread::prototype
