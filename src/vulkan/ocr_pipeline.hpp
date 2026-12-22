#pragma once
// Vendor-neutral offscreen Linux OCR pipeline:
//   BGRA8 pixels -> shared okuread::tile_screen -> Vulkan normalize_detect
//   -> ncnn Vulkan DBNet detector -> Vulkan 6-pass detect_post
//   -> shared candidate_merge (collect, windows) -> Vulkan rectify_batch
//   -> ncnn Vulkan SVTR recognizer -> Vulkan decode_argmax -> compact_tokens
//   -> shared decode_recognition_words / recover_cut_word / collect_word
//   -> prototype::Word (honest reading-only authority until Linux ink-fit lands).
// No window, display, capture, or CUDA dependency.
#include "context.hpp"
#include "ncnn_engine.hpp"
#include "ocr_kernels.hpp"
#include "ocr_word.hpp"
#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace okuread::vulkan {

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
    int detector_calls{};
    int detector_tiles{};
    int recognizer_calls{};
    OcrTiming timing;
};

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

class OcrPipeline {
public:
    explicit OcrPipeline(const OcrPipelineConfig& config);

    [[nodiscard]] const DeviceInfo& compute_device() const noexcept { return ctx_.device_info(); }
    [[nodiscard]] const std::string& inference_device() const noexcept { return detector_.device_name(); }
    [[nodiscard]] const std::string& det_param_sha256() const noexcept { return detector_.param_sha256(); }
    [[nodiscard]] const std::string& det_bin_sha256() const noexcept { return detector_.bin_sha256(); }
    [[nodiscard]] const std::string& rec_param_sha256() const noexcept { return recognizer_.param_sha256(); }
    [[nodiscard]] const std::string& rec_bin_sha256() const noexcept { return recognizer_.bin_sha256(); }

    // Runs whole-image offscreen OCR on an opaque BGRA8 pixel buffer.
    // scale: 1 (native) or 2 (2x upscaled tiles for small UI text).
    [[nodiscard]] OcrPageResult analyze_bgra(std::span<const std::uint8_t> bgra_pixels,
                                             int width, int height,
                                             std::span<const Rect> privacy = {},
                                             int scale = 2,
                                             bool normalize_labels = true) const;

private:
    Context ctx_;
    OcrKernels kernels_;
    NcnnEngine detector_;
    NcnnEngine recognizer_;
    std::vector<std::string> dictionary_;
};

} // namespace okuread::vulkan
