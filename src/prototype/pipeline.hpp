#pragma once
#include "engine.hpp"
#include "clock_request.hpp"
#include "ocr_word.hpp"
#include <okuread/prototype/gpu.hpp>

namespace okuread::prototype {
// Opt-in numeric profiling. Wall-clock stages include their existing GPU
// completion waits; collecting them never adds a synchronization or a log.
struct PipelineTiming {
    double detection_ms{},primary_ms{},fallback_ms{},ink_ms{},post_ms{};
    double detector_enqueue_ms{},recognizer_enqueue_ms{},detector_gpu_ms{},components_gpu_ms{};
    std::array<double,9> component_stages_ms{};
    struct Inference { unsigned calls{}; double gpu_ms{}; };
    Inference small_recognition, medium_recognition, medium_retry;
};
struct PipelineSetupTiming {
    std::array<EngineLoadTiming,2> engines;
    EngineLoadTiming compact_retry;
    double dictionary_ms{}, buffers_ms{};
};
// Totals over the lifetime of the optional benchmark specialization. A
// recheck counts a routing decision, even when the wide result is cached.
struct CompactRetryStats {
    std::uint64_t rows{},cache_hits{},rechecks{};
    std::uint64_t setup_ns{},observed_bytes{},replay_reservation_bytes{};
};
class Pipeline {
public:
    using Observation=std::function<void(const Word&,const gpu::Quad&,bool)>;
    using DetectionObservation=std::function<void(const gpu::Quad&,bool,bool)>;
    // Optional file-diagnostic metadata; no image readback or runtime logging.
    using InkObservation=std::function<void(const Word&,const gpu::OrientedFit&)>;
    Pipeline(const std::filesystem::path& data,int device,const Progress& progress,PipelineSetupTiming* timing=nullptr,
             StreamPriority priority=StreamPriority::normal,const Cancel& cancel={},bool verified_reuse=false,bool prepare_missing=false,
             const EnginePreparation& preparation={},size_t residency_budget=1536ULL*1024*1024,bool extra_models=true,
             EnginePrecision precision=EnginePrecision::preferred,EngineProfile retries=EngineProfile::standard);
    ~Pipeline();
    Pipeline(const Pipeline&)=delete;Pipeline& operator=(const Pipeline&)=delete;
    [[nodiscard]] OcrResult analyze(gpu::Image image,std::span<const gpu::Region> privacy,unsigned scale,
        const Cancel& cancel,const Progress& progress,bool curved=true,const Observation& observe={},const DetectionObservation& detect={},PipelineTiming* timing=nullptr,const InkObservation& ink_observe={});
    [[nodiscard]] cudaStream_t stream() const noexcept;
    void wait() const;
    std::uint64_t test_wait_count() const noexcept;
    void refuse_verified_cache();
    void verified_cache_epoch(std::uint64_t);
    void test_cache_enabled(bool);
    size_t test_cache_entries() const;
    std::array<unsigned char,32> test_token_identity() const;
    void clear_verified_cache(); // Drain before session/privacy/Close authority purge
    [[nodiscard]] bool detector_bf16() const noexcept;
    [[nodiscard]] bool recognizer_bf16() const noexcept;
    [[nodiscard]] size_t replay_reservation_bytes() const noexcept;
    void disable_replay_before_inference();
    std::array<size_t,4> model_memory_bytes() const noexcept;
    // Detector, recognizer, optional Tiny and Small. Empty means not loaded.
    // The Medium totals include any compact calls. The separate receipt
    // identifies that plan and the subset of launches it executed.
    [[nodiscard]] std::array<ModelPlan, 4> model_plans() const;
    // Compact retries are opportunistic. A missing plan, incompatible
    // precision or memory limit leaves the standard route active.
    [[nodiscard]] ModelPlan compact_retry_plan() const;
    [[nodiscard]] CompactRetryStats compact_retry_stats() const noexcept;
    // The request-scoped clock request (decision 0023) belongs to a CUDA device
    // and lasts for the process, so it survives the release of the models.
    // Resident models only: prepare_wake schedules its preparation, which runs
    // while no read is in flight. No GPU work and no clock change happens until a hint.
    static void prepare_wake(int device) noexcept;
    // A hint that finds no resident pipeline (models released from the GPU):
    // posts the request on every device whose interface is ready, so the read
    // that follows reloads its models and analyses at full clock. That analysis
    // withdraws it, as does the 1000 ms bound. Never runs GPU work.
    static void request_wake_without_models() noexcept;
    void request_wake(const Cancel& stop);
    // After a whole request has been analysed (every monitor, not cancelled):
    // starts creating, off this thread, one of the spare contexts that requests
    // have asked for. Every later bind or inference, including request_wake,
    // first waits for that creation to finish, and the driver creates contexts
    // one after another. So a request never waits for more than one.
    // all: create every one of them, even for a batch size missed only once.
    // Repeated reads of a page then use the same batch sizes.
    void create_spare_contexts(bool all=false) noexcept;
    [[nodiscard]] ClockRequestState test_clock_request() const noexcept;
    void test_request_warmup(const Cancel& stop={});
    double test_request_warmup_ms() const;
    void test_coarse_evidence(gpu::Image image,const OcrResult& baseline,std::span<const unsigned> accepted);
private:struct Impl;std::unique_ptr<Impl> impl_;
};
}
