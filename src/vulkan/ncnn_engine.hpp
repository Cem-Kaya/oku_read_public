#pragma once
// Verified-asset ncnn inference engine (Vulkan GPU, Vulkan CPU, or CPU),
// shared by Windows and Linux.
// Reads .ncnn.param, .ncnn.bin, and dictionary.bin via okuread::read_verified()
// and loads directly from verified in-memory byte buffers so paths are never
// reopened after verification.
//
// ncnn always creates its own VkDevice, so NcnnRuntime owns one and hands out
// its handles. A Context that borrows them shares buffers with the graphs, and
// images and tensors never pass through CPU memory. Handles are opaque here:
// ncnn's bundled Vulkan declarations cannot share a file with <vulkan/vulkan.h>.
#include "../gpu/dictionary.hpp"
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace okuread::vulkan {

using gpu_ocr::ModelVerificationError;
using gpu_ocr::load_verified_dictionary;
using gpu_ocr::kPinnedDictionarySha256;

enum class InferenceBackend {
    vulkan_gpu, // discrete/integrated GPU via Vulkan (falls back only if caller asks)
    vulkan_cpu, // CPU software Vulkan (e.g. Lavapipe)
    cpu,        // ncnn CPU backend (FP32)
};

struct NcnnDeviceHandles {
    void* instance{}; // VkInstance
    void* physical{}; // VkPhysicalDevice
    void* device{};   // VkDevice
    void* queue{};    // VkQueue ncnn also submits to; callers must not overlap
    std::uint32_t queue_family{};
};

class NcnnRuntime {
public:
    // Returns one of the candidate VkPhysicalDevice handles, or throws. Both
    // arguments are empty when this system has no usable Vulkan driver.
    using Selector = std::function<void*(void* instance, std::span<void* const> candidates)>;

    explicit NcnnRuntime(const Selector& select);
    ~NcnnRuntime();
    NcnnRuntime(const NcnnRuntime&) = delete;
    NcnnRuntime& operator=(const NcnnRuntime&) = delete;

    [[nodiscard]] const NcnnDeviceHandles& handles() const noexcept;
    [[nodiscard]] const std::string& device_name() const noexcept;
    [[nodiscard]] bool is_cpu() const noexcept; // software rasterizer

private:
    friend class NcnnEngine;
    struct Impl;
    std::unique_ptr<Impl> impl_;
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
    // Device shared with other engines and a borrowing Context. When null, a
    // Vulkan backend creates a private one.
    std::shared_ptr<NcnnRuntime> runtime;
};

// A byte range of a VkBuffer on the runtime's device. offset must be a
// multiple of 256, which covers every device's storage-buffer alignment.
struct GpuTensor {
    std::uint64_t buffer{}; // VkBuffer
    std::size_t offset{};
    std::size_t bytes{};
};

// FP32 [3, height, width] input already written by a completed submission.
struct GpuInput {
    GpuTensor tensor;
    int height{};
    int width{};
};

// Called once per input, in order, when its output shape is known. Returns
// room for a tightly packed FP32 [height, width] tensor, rounded up to 16 bytes.
using GpuOutputSink = std::function<GpuTensor(std::size_t index, int height, int width)>;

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
    // Drop temporary tensors only after all recorded work has drained.
    void release_scratch() const;
    NcnnEngine(const NcnnEngine&) = delete;
    NcnnEngine& operator=(const NcnnEngine&) = delete;

    [[nodiscard]] const std::string& device_name() const noexcept;
    [[nodiscard]] const std::string& param_sha256() const noexcept;
    [[nodiscard]] const std::string& bin_sha256() const noexcept;
    [[nodiscard]] InferenceBackend active_backend() const noexcept;
    // Whether a recognizer on a Vulkan backend leaves its final softmax to the
    // caller. ncnn's takes longer than the rest of the graph over this many
    // classes.
    [[nodiscard]] bool returns_logits() const noexcept;

    [[nodiscard]] DetectorOutput run_detector(std::span<const float> nchw, int height, int width) const;
    [[nodiscard]] RecognizerOutput run_recognizer(std::span<const float> nchw, int width) const;

    // Vulkan backends only. Records one single-image graph for each new input
    // shape, submits it once per input and waits once, so each result equals a
    // run of its own. ncnn splits a long recording to stay below the timeouts
    // of a slow device. Such a graph is recorded again for every input.
    // (ncnn's own batch dimension is not used: only its Reshape runs batched,
    // every other Vulkan layer is sliced and copied.)
    void run_detector_gpu(std::span<const GpuInput> inputs, const GpuOutputSink& output) const;
    void run_recognizer_gpu(std::span<const GpuInput> inputs, const GpuOutputSink& output) const;

private:
    struct Impl;
    void run_gpu(std::span<const GpuInput> inputs, const GpuOutputSink& output,
                 int output_dims, const char* model) const;
    std::unique_ptr<Impl> impl_;
};

} // namespace okuread::vulkan
