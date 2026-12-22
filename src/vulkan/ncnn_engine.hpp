#pragma once
// Verified-asset ncnn inference engine for Linux (Vulkan GPU, Vulkan CPU, or CPU).
// Reads .ncnn.param, .ncnn.bin, and dictionary.bin via okuread::read_verified()
// and loads directly from verified in-memory byte buffers so paths are never
// reopened after verification.
#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace okuread::vulkan {

enum class InferenceBackend {
    vulkan_gpu, // discrete/integrated GPU via Vulkan (falls back only if caller asks)
    vulkan_cpu, // CPU software Vulkan (e.g. Lavapipe)
    cpu,        // ncnn CPU backend (FP32)
};

struct NcEngineOptions {
    InferenceBackend backend{InferenceBackend::vulkan_gpu};
    bool fp16{true};
    int cpu_threads{4};
    // Optional SHA-256 hex digest pins. Empty string skips pin comparison while
    // still computing and returning the verified digest.
    std::string expected_param_sha256;
    std::string expected_bin_sha256;
    // Optional exact verified byte-size checks (0 skips size pin). Checked
    // against the verified in-memory bytes, never a separate pathname stat().
    std::uint64_t expected_param_bytes{};
    std::uint64_t expected_bin_bytes{};
};

struct DetectorOutput {
    int height{};
    int width{};
    std::vector<float> map; // [height * width]
};

struct RecognizerOutput {
    int steps{};
    int classes{};
    std::vector<float> probs; // [steps * classes]
};

class NcnnEngine {
public:
    NcnnEngine(const std::filesystem::path& param_path,
               const std::filesystem::path& bin_path,
               const NcEngineOptions& options = {});
    ~NcnnEngine();
    NcnnEngine(const NcnnEngine&) = delete;
    NcnnEngine& operator=(const NcnnEngine&) = delete;

    [[nodiscard]] const std::string& device_name() const noexcept;
    [[nodiscard]] const std::string& param_sha256() const noexcept;
    [[nodiscard]] const std::string& bin_sha256() const noexcept;
    [[nodiscard]] InferenceBackend active_backend() const noexcept;

    [[nodiscard]] DetectorOutput run_detector(std::span<const float> nchw, int height, int width) const;
    [[nodiscard]] RecognizerOutput run_recognizer(std::span<const float> nchw, int width) const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// Pinned SHA-256 of the shipped ORDICT01 OCR dictionary (matches engine.cpp).
inline constexpr std::string_view kPinnedDictionarySha256 =
    "81cd1b0b70ba51cf7e7706cb9835c2b781f22f6b647863d4cd31b2c389ee787a";

// Loads the pinned ORDICT01 OCR dictionary (18,710 classes, final entry space)
// using okuread::read_verified().
[[nodiscard]] std::vector<std::string> load_verified_dictionary(
    const std::filesystem::path& path,
    std::string_view expected_sha256 = kPinnedDictionarySha256,
    unsigned expected_classes = 18710);

} // namespace okuread::vulkan
