#pragma once
// Device-resident OCR. Both platforms share tile coverage, retry, token,
// geometry and snapshot policies. The inference API is selected at build time.
#include "dictionary.hpp"
#if defined(OKUREAD_USE_DIRECTML) || defined(OKUREAD_USE_CPU)
#define OKUREAD_USE_ORT 1
#include "engine.hpp"
#else
#include "ncnn_engine.hpp"
#endif
#include "ocr_kernels.hpp"
#include "ocr_word.hpp"
#include <array>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace okuread::gpu_ocr {

#ifdef OKUREAD_USE_ORT
using InferenceEngine = backend::Engine;
#else
using InferenceEngine = vulkan::NcnnEngine;
using vulkan::DevicePreference;
using vulkan::InferenceBackend;
using vulkan::NcnnRuntime;
#endif

struct OcrTiming {
    double upload_ms{};
    double det_pre_ms{};
    double det_infer_ms{};
    double det_post_ms{};
    double rec_pre_ms{};
    double rec_infer_ms{};
    double rec_post_ms{};
    double total_ms{};
};

struct OcrPageResult {
    std::vector<prototype::Word> words;
    std::string reading_text;
    int detector_calls{};     // tiles inferred, including overflow splits
    int detector_tiles{};
    int recognizer_calls{};   // crops inferred, including directional retries
    int detector_batches{};   // groups of tiles recorded and waited for together
    int recognizer_batches{}; // groups of crops recorded and waited for together
    OcrTiming timing;
};

// Thrown between GPU submissions once the caller's cancellation callback
// returns true. No GPU work is in flight by then.
struct OcrCancelled : std::runtime_error {
    OcrCancelled() : std::runtime_error("OCR was cancelled.") {}
};

#ifdef OKUREAD_USE_ORT
struct OcrPipelineConfig {
    std::filesystem::path detector, recognizer, dictionary;
    unsigned budget_mib{1536};
#ifdef OKUREAD_USE_CPU
    unsigned threads{}; // zero selects the bounded multicore default
#endif
};

#else
struct OcrPipelineConfig {
    std::filesystem::path det_param;
    std::filesystem::path det_bin;
    std::filesystem::path rec_param;
    std::filesystem::path rec_bin;
    std::filesystem::path dictionary;
    // Required 64-char lowercase SHA-256 hex digests unless allow_unpinned_models is true.
    std::string det_param_sha256;
    std::string det_bin_sha256;
    std::string rec_param_sha256;
    std::string rec_bin_sha256;
    std::string dictionary_sha256{kPinnedDictionarySha256};
    std::uint64_t det_param_bytes{};
    std::uint64_t det_bin_bytes{};
    std::uint64_t rec_param_bytes{};
    std::uint64_t rec_bin_bytes{};
    bool allow_unpinned_models{false};
    DevicePreference vulkan_preference{DevicePreference::prefer_gpu};
    InferenceBackend inference_backend{InferenceBackend::vulkan_gpu};
    bool fp16{true};
    int cpu_threads{4};
};

// Loads and strictly validates detector + recognizer entries from a verified
// ncnn manifest.json (refuses symlinks, malformed JSON, duplicate keys, missing
// digests, or invalid byte counts). Optional expected_manifest_sha256 pins the
// manifest itself. Populates model paths (relative to manifest directory when
// not already set) and expected SHA-256 digests + byte counts.
void load_ncnn_manifest(const std::filesystem::path& manifest_path,
                        std::string_view det_key,
                        std::string_view rec_key,
                        OcrPipelineConfig& config,
                        std::string_view expected_manifest_sha256 = {});

#endif
class OcrPipeline {
public:
    explicit OcrPipeline(const OcrPipelineConfig& config);

    // Device that analyze_buffer reads from. Buffers created on it must be
    // destroyed before this pipeline. inference uses the same queue, so
    // never use the context while an analyze call is running.
    [[nodiscard]] const Context& context() const noexcept { return ctx_; }
#ifndef OKUREAD_USE_CPU
    [[nodiscard]] const backend::DeviceInfo& compute_device() const noexcept { return ctx_.device_info(); }
#ifdef OKUREAD_USE_DIRECTML
    // The command loop owns this pipeline. Update only between reads.
    void set_budget(unsigned mib) noexcept { budget_mib_ = mib; }
    void prepare_screen(int width, int height);
    [[nodiscard]] bool trim_to_budget() noexcept;
#else
    [[nodiscard]] const std::string& inference_device() const noexcept { return detector_.device_name(); }
    [[nodiscard]] const std::string& det_param_sha256() const noexcept { return detector_.param_sha256(); }
    [[nodiscard]] const std::string& det_bin_sha256() const noexcept { return detector_.bin_sha256(); }
    [[nodiscard]] const std::string& rec_param_sha256() const noexcept { return recognizer_.param_sha256(); }
    [[nodiscard]] const std::string& rec_bin_sha256() const noexcept { return recognizer_.bin_sha256(); }

#endif
#endif
    // Runs whole-image offscreen OCR on an opaque BGRA8 pixel buffer.
    // scale: 1 (native) or 2 (2x upscaled tiles for small UI text).
    [[nodiscard]] OcrPageResult analyze_bgra(std::span<const std::uint8_t> bgra_pixels,
                                             int width, int height,
                                             std::span<const Rect> privacy = {},
                                             int scale = 2,
                                             bool normalize_labels = true,
                                             const std::function<bool()>& cancelled = {}) const;

    // Same, for tightly packed BGRA8 pixels already in a buffer of context().
    // All writes to the buffer must have completed.
    [[nodiscard]] OcrPageResult analyze_buffer(const Buffer& bgra_pixels,
                                               int width, int height,
                                               std::span<const Rect> privacy = {},
                                               int scale = 2,
                                               bool normalize_labels = true,
                                               const std::function<bool()>& cancelled = {}) const;

private:
    // Sizes the next submission from measured speed, so slow GPUs keep
    // rendering the desktop and stay clear of driver timeouts.
    struct Pacer {
        double ms_per_unit{};
        [[nodiscard]] bool allows(double units) const noexcept;
        void observe(double units, double ms) noexcept;
    };
    struct Page;
    [[nodiscard]] OcrPageResult analyze_locked(const Buffer& pixels, int width, int height,
                                               std::span<const Rect> privacy, int scale,
                                               bool normalize_labels,
                                               const std::function<bool()>& cancelled) const;
    void detect(Page& page) const;
    void recognize(Page& page) const;

    mutable std::mutex mutex_; // one analysis at a time per device queue
#ifdef OKUREAD_USE_ORT
    unsigned budget_mib_{};
#endif
    mutable Pacer detector_pace_;
    mutable Pacer recognizer_pace_;
#ifndef OKUREAD_USE_ORT
    std::shared_ptr<NcnnRuntime> runtime_; // owns the VkDevice ctx_ borrows
#endif
    std::uint64_t max_buffer_range_{};
    Context ctx_;
    OcrKernels kernels_;
    mutable InferenceEngine detector_;
    mutable InferenceEngine recognizer_;
    std::vector<std::string> dictionary_;
};

} // namespace okuread::gpu_ocr
