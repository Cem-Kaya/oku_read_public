#pragma once
#include "engine.hpp"
#include "clock_request.hpp"
#include <okuread/prototype/gpu.hpp>
#include <okuread/prototype/ink_cover.hpp>
#include <array>
#include <cmath>

namespace okuread::prototype {
struct Word {
    std::string text;
    std::array<float,8> quad{};
    std::array<float,8> search_quad{};
    gpu::Colors colors;
    float confidence{};
    float curve_error{};
    unsigned line{};
    bool needs_verification{};
    bool tracked_letters{};
    bool from_curve{},geometry_valid{true},ink_fitted{},reading_fallback{};
    // Original unwarped recognition authority, before an overlapping optional
    // ribbon hypothesis vetoes visual geometry. Never serialized as text.
    bool independently_qualified_rectangle{};
    // Reading-order key: the recognition quad's first edge before any ink fit,
    // so drawing refinements cannot reorder the worker's line order. (The
    // native export still orders a line's drawn boxes by x, as in 0.2.18.)
    std::array<float,4> order_edge{};
    // Final OrientedFitReason (diagnostics only; 255 when no fit ran).
    std::uint8_t fit_reason{255};
    bool seeded_core{}; // Signals measured core bands when a qualified layout is exported.
    // GPU-measured stroke weight tier (0=Regular, 1=Semibold, 2=Bold, 3=Black).
    std::uint8_t weight_tier{};
    LetterBands letters;
    // Decision 0026: paper spread around the exported box (paper_cover.hpp); 255 unknown.
    std::uint8_t paper_spread{255};
    // Round 8, decision 0026 amended: the seeded ink mask of the exported box and
    // the background around it, for the opt-in cover. Null when not measured.
    SharedInkCover ink_cover;
};
// A failed ribbon does not invalidate an independently detected rectangle.
// Give that retry drawing authority only after a complete source-pixel ink fit;
// never reuse the rejected ribbon, a partial fit or an out-of-image mapping.
inline bool qualified_unwarped_ink(const Word& word,const gpu::OrientedFit& fit,int width,int height) noexcept {
    if(word.from_curve || word.needs_verification || !std::isfinite(word.confidence) || word.confidence<.8F ||
       !word.ink_fitted || word.colors.valid!=1 || fit.fitted!=1 || fit.propagationComplete!=1 || fit.reason!=gpu::OrientedFitReason::Fitted ||
       width<1 || height<1 || !std::isfinite(fit.u0) || !std::isfinite(fit.u1) || !std::isfinite(fit.v0) || !std::isfinite(fit.v1) ||
       fit.u0<0 || fit.v0<0 || fit.u1<=fit.u0 || fit.v1<=fit.v0)return false;
    for(unsigned k=0;k<4;++k) {
        const auto x=word.quad[2*k],y=word.quad[2*k+1];
        if(!std::isfinite(x) || !std::isfinite(y) || x<0 || y<0 || x>width || y>height)return false;
        const unsigned a=(k+1)%4,b=(k+2)%4;
        const double cross=(word.quad[2*a]-double(x))*(word.quad[2*b+1]-double(y))-
                           (word.quad[2*a+1]-double(y))*(word.quad[2*b]-double(x));
        if(!std::isfinite(cross) || cross<=1e-6)return false;
    }
    return true;
}
inline bool qualified_flat_fallback(const Word& word,const gpu::OrientedFit& fit,int width,int height) noexcept {
    return word.reading_fallback && qualified_unwarped_ink(word,fit,width,height);
}
// Map a local ink fit through a search quad (bilinear, as the host does).
inline std::array<double,8> fitted_quad(const std::array<float,8>& q,const gpu::OrientedFit& fit) noexcept {
    const auto w=std::hypot(q[2]-double(q[0]),q[3]-double(q[1])),h=std::hypot(q[6]-double(q[0]),q[7]-double(q[1]));
    std::array<double,8> out{};
    if(!(w>0 && h>0))return out;
    for(int k=0;k<4;++k) {
        const double u=std::clamp(k==0||k==3?fit.u0:fit.u1,0.0,w)/w,v=std::clamp(k<2?fit.v0:fit.v1,0.0,h)/h;
        out[k*2]=q[0]*(1-u)*(1-v)+q[2]*u*(1-v)+q[4]*u*v+q[6]*(1-u)*v;
        out[k*2+1]=q[1]*(1-u)*(1-v)+q[3]*u*(1-v)+q[5]*u*v+q[7]*(1-u)*v;
    }
    return out;
}
// Detector line angles carry a small wobble, so straight text can receive a
// slightly tilted frame; its fitted rectangle and axis-aligned box then grow
// by about w*sin(angle) and reach the next line. A near-flat tilted fit is a
// candidate for one upright refit of the same search size.
inline bool upright_refit_candidate(const std::array<double,8>& tilted) noexcept {
    const double dx=std::hypot(tilted[2]-tilted[0],tilted[3]-tilted[1]);
    const double rise=std::max(std::abs(tilted[3]-tilted[1]),std::abs(tilted[5]-tilted[7]));
    return dx>0 && rise>1.0 && rise<=.10*dx;
}
// Keep the upright fit only when its own ink says the text is upright: a
// complete fit of about the same width, centred in place, and SHORTER than
// the tilted fit's height (straight ink in a tilted frame is taller than in
// an upright one; genuinely rotated ink is the reverse).
// The upright fit may not touch its search's top or bottom row (clipped ink
// is also shorter) and may shrink by no more than the tilted rise plus two
// pixels, so a dropped dot or accent cannot pass as an upright reading.
inline bool prefer_upright_fit(const gpu::OrientedFit& tilted,const std::array<double,8>& tilted_quad,
                               const gpu::OrientedFit& upright,const std::array<double,8>& upright_quad,double upright_height) noexcept {
    if(!upright.fitted || !upright.propagationComplete || upright.reason!=gpu::OrientedFitReason::Fitted)return false;
    const double tw=tilted.u1-tilted.u0,th=tilted.v1-tilted.v0,uw=upright.u1-upright.u0,uh=upright.v1-upright.v0;
    if(!(tw>0 && th>0 && uw>0 && uh>0) || uw<.9*tw || uw>1.1*tw || uh>th-.5)return false;
    if(upright.v0<1 || upright.v1>upright_height-1)return false;
    const double rise=std::max(std::abs(tilted_quad[3]-tilted_quad[1]),std::abs(tilted_quad[5]-tilted_quad[7]));
    if(uh<std::max(.75*th,th-rise-2.0))return false;
    const auto centre=[](const std::array<double,8>& q,int c){return (q[c]+q[c+2]+q[c+4]+q[c+6])*.25;};
    const double drift=std::max(2.0,.15*th);
    return std::abs(centre(tilted_quad,0)-centre(upright_quad,0))<=drift && std::abs(centre(tilted_quad,1)-centre(upright_quad,1))<=drift;
}
struct OcrResult {
    std::vector<Word> words;
    bool complete{true},cancelled{};
    unsigned detector_calls{},recognizer_calls{},eligible_components{},low_confidence{};
    unsigned detector_threshold_pixels{};
    unsigned curved_words{},geometry_refusals{},ink_fitted{};
    unsigned flat_fallback_regions{},flat_fallback_crops{};
    unsigned ink_gpu_fitted{};std::array<unsigned,7> ink_fit_reasons{}; unsigned row_colour_votes{}; // Council round 8: outlined words recoloured by their row.
    float detector_maximum{};
    double elapsed_ms{};
    size_t context_tensor_bytes{};
};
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
    // starts creating, off this thread, the spare detector contexts that the
    // request's tile-shape changes asked for. Every later bind or inference,
    // including request_wake, first waits for that creation to finish.
    void create_spare_contexts() noexcept;
    [[nodiscard]] ClockRequestState test_clock_request() const noexcept;
    void test_request_warmup(const Cancel& stop={});
    double test_request_warmup_ms() const;
    void test_coarse_evidence(gpu::Image image,const OcrResult& baseline,std::span<const unsigned> accepted);
private:struct Impl;std::unique_ptr<Impl> impl_;
};
}
