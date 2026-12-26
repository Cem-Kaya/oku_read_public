#pragma once
#include "gpu_runtime.hpp"
#include "preparation_progress.hpp"
#include <okuread/prototype/model_ops.hpp>
#include <filesystem>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <vector>
#include <array>

namespace okuread::prototype {
using Progress=std::function<void(const std::string&)>;
using Cancel=std::function<bool()>;
struct TensorBinding {
    float* input{};float* output{};std::vector<std::int64_t> output_shape;
    // Recognizers: the size of the dictionary. A native FP16 plan returns
    // gpu::class_scores values per timestep instead of one per class.
    int classes{};
    [[nodiscard]] bool compact_scores() const noexcept { return classes && output_shape.back()==gpu::class_scores; }
};
struct ReplayStats {
    std::uint64_t captures{},replays{},plain{},releases{},refused{},peak_observed_bytes{},nodes{},binds{},shortcuts{};
    std::array<std::uint64_t,6> reasons{};
};
// Diagnostic graphs keep FLOAT operators, with TF32 explicitly off or allowed.
// Neither diagnostic plan is eligible for the ordinary model fallback.
enum class EnginePrecision { preferred,diagnostic_fp32,diagnostic_tf32 };
enum class EngineProfile { standard, compact_retry };
enum class PlanPrecision : std::uint8_t { absent, fallback_float, native_fp16, strict_fp32, tf32_allowed };
struct ModelPlan {
    std::string sha256;
    PlanPrecision precision{PlanPrecision::absent};
    std::uint64_t plain{}, replays{};
};
// Opt-in setup measurements. No model bytes or text leave the process.
struct EngineLoadTiming {
    // Asset verification runs concurrently with runtime loading. These phase
    // durations overlap; total setup latency must be measured independently.
    double assets_ms{}, plan_ms{}, deserialize_ms{}, context_ms{}, digest_ms{};
    double runtime_verification_ms{}, runtime_loading_ms{};
    size_t model_bytes{}, plan_bytes{};
};
// One-time model preparation. The app keeps these defaults; only development
// measurement tools override them, before their first build.
struct EngineBuildTuning {
    int builder_threads{0}; // 0: the bounded default
    bool timing_cache{true}; // later builds on a GPU reuse earlier kernel timings
};
void set_engine_build_tuning(const EngineBuildTuning& tuning);
// Serialized size of this process's shared builder timing caches.
[[nodiscard]] size_t engine_timing_cache_bytes();
// Pipeline contexts use a single stream. Keep its activation allocation at a
// fixed address for the lifetime of every context and captured graph.
class EngineWorkspace {
public:
    explicit EngineWorkspace(cudaStream_t stream):stream_(stream) {}
    ~EngineWorkspace();
    EngineWorkspace(const EngineWorkspace&)=delete;
    EngineWorkspace& operator=(const EngineWorkspace&)=delete;
private:
    friend class Engine;
    void* attach(cudaStream_t stream,std::int64_t required,size_t alignment,size_t& charge);
    void begin_inference(const void* context);
    cudaStream_t stream_;
    void* memory_{};
    std::int64_t bytes_{};
    bool initialized_{};
    const void* last_context_{};
};
// One stream orders the detector's temporary data, recognizer writes and
// their decoders. The first bind fixes the allocation for all captured graphs.
class EngineOutputScratch {
public:
    EngineOutputScratch(cudaStream_t stream,size_t minimum_bytes):stream_(stream),minimum_bytes_(minimum_bytes) {}
    [[nodiscard]] void* data() const noexcept { return storage_.get(); }
private:
    friend class Engine;
    float* borrow(cudaStream_t stream,size_t elements,size_t& charge);
    cudaStream_t stream_;
    size_t minimum_bytes_;
    DeviceBuffer<std::byte> storage_;
};
// CPU-only verification of one engine's pinned model files and its cached
// plan, started before the engine is constructed. A pipeline starts every
// engine's files together, so this hashing overlaps the serial GPU loading of
// earlier engines. It touches no GPU state and changes no admission charge.
// A failure here is not reported: the Engine repeats its usual serial path,
// which raises the usual error.
class EngineFiles {
public:
    // Starts verifying the pinned model and configuration files.
    EngineFiles(const std::filesystem::path& data,bool detection,const Cancel& cancel,bool proposal_tiny=false,bool recognizer_small=false,
                EngineProfile profile=EngineProfile::standard);
    ~EngineFiles();
    EngineFiles(const EngineFiles&)=delete;EngineFiles& operator=(const EngineFiles&)=delete;
    // Loads the TensorRT runtime on the calling thread if needed, then starts
    // verifying the cached plan for ordinary (non-preparing) inference.
    void prefetch_plan(int device,EnginePrecision precision=EnginePrecision::preferred);
private:
    friend class Engine;
    struct State;std::unique_ptr<State> state_;
};
class Engine {
public:
    Engine(const std::filesystem::path& data,bool detection,int device,cudaStream_t stream,
        bool allow_preparation,const Cancel& cancel,const Progress& progress,EnginePrecision precision=EnginePrecision::preferred,
        EngineLoadTiming* timing=nullptr,bool prepare_missing=false,const EnginePreparation& preparation={},bool proposal_tiny=false,bool recognizer_small=false,
        EngineWorkspace* workspace=nullptr,EngineOutputScratch* shared_output=nullptr,EngineFiles* files=nullptr,
        EngineProfile profile=EngineProfile::standard);
    ~Engine();
    Engine(const Engine&)=delete;Engine& operator=(const Engine&)=delete;
    // scratch: a preload or wake binding that analyses no screen. It never
    // counts as a tile shape of the page, so it never asks for a spare context.
    [[nodiscard]] TensorBinding bind(std::span<const std::int64_t> shape,bool scratch=false);
    void enqueue(cudaStream_t stream,unsigned same_shape_upcoming=0);
    [[nodiscard]] bool bf16() const noexcept;
    [[nodiscard]] const std::string& plan_digest() const noexcept;
    [[nodiscard]] ModelPlan model_plan() const;
    // Counts shared activation and output allocations once, against their first owner.
    [[nodiscard]] size_t memory_bytes() const noexcept;
    // Upfront policy charge for optional, lazily-created graph metadata.
    // Device-global allocation deltas are telemetry, never this admission charge.
    [[nodiscard]] size_t replay_reservation_bytes() const noexcept;
    [[nodiscard]] ReplayStats replay_stats() const noexcept;
    // Detector engines keep a captured graph per tile shape in spare execution
    // contexts. A spare is asked for only when analysis switches between two
    // page tile shapes; a page with one shape costs no memory (scratch binds
    // never count). After a read, create_requested_contexts starts creating,
    // off this thread, one spare that a read asked for. Before the next read's
    // first inference, adopt_requested_contexts waits for it.
    // Recognizers and the proposer can keep smaller batches the same way. Each
    // saves a call about 1 ms, but its context takes 50 to 150 ms, and a read
    // that follows at once waits for that. So callers report every call that
    // had to use a larger batch, and `patience` of them ask for the contexts.
    static constexpr unsigned patience=32;
    void want_shapes(unsigned count) noexcept;
    // True if the caller can alternate `count` shapes without losing a graph.
    [[nodiscard]] bool keeps_shapes(unsigned count) const noexcept;
    // The most rows of a recognizer call.
    [[nodiscard]] int rows_per_call() const noexcept;
    // Tiles of this size that one call should read together.
    [[nodiscard]] int tiles_per_call(int height,int width) const noexcept;
    // all: every spare that a read asked for or missed even once, for
    // measurements that repeat a read. Returns whether any is being created.
    bool create_requested_contexts(bool all=false) noexcept;
    void adopt_requested_contexts() noexcept;
    void disable_replay_before_inference();
    void test_fail_next_bind();
    [[nodiscard]] std::string test_layer_information() const;
private:struct Impl;std::unique_ptr<Impl> impl_;
};
std::vector<std::string> load_dictionary(const std::filesystem::path& data);
// Worker-thread controls for verified host model/plan residency. No inference,
// captured pixels or recognized text are retained by this model-only cache.
void retain_model_bytes(bool enabled);
[[nodiscard]] size_t retained_model_bytes();
}
