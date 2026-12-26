#pragma once
// Batched OCR inference with ONNX Runtime's DirectML provider. Tensors stay in
// the caller's D3D12 buffers. Any graph node that would need the CPU provider
// makes construction fail instead of running there.
#include <bit>
#include <filesystem>
#include <memory>
#include <span>
#include <stdexcept>
#include <string_view>

struct ID3D12CommandQueue;
struct ID3D12Device;
struct ID3D12Resource;

namespace okuread::directml {

// The model file is missing, changed or does not match its pin. Never retry
// with another backend.
struct ModelVerificationError : std::runtime_error {
    using std::runtime_error::runtime_error;
};

// This device, driver or ONNX Runtime cannot run the verified model.
struct UnsupportedError : std::runtime_error {
    using std::runtime_error::runtime_error;
};

// Not thread-safe. Engines that share a queue must not run concurrently.
class Engine {
public:
    static constexpr int max_detector_batch = 8;
    static constexpr int max_recognizer_batch = 16;

    // Called during DXGI enumeration. An unsupported adapter must not
    // prevent selection of the next compatible one.
    [[nodiscard]] static bool supports_fp16(ID3D12Device* device);

    // Each distinct shape keeps a compiled graph and its temporary tensors.
    // On a 1080p scale-2 page the full profile retained over 5 GiB. Reuse
    // just one detector graph and two crop sizes per width on smaller budgets.
    [[nodiscard]] static constexpr int batch_size(int available, bool detector, unsigned budget_mib) noexcept {
        if (available < 1) return 0;
        if (budget_mib < 6144) return !detector && available >= 4 && budget_mib >= 1536 ? 4 : 1;
        const int limit = detector ? max_detector_batch : max_recognizer_batch;
        return static_cast<int>(std::bit_floor(static_cast<unsigned>(available < limit ? available : limit)));
    }

    // Verify model bytes and initialize DirectML on the shared DIRECT queue.
    // Graphs are compiled for actual screen and crop dimensions by prepare().
    Engine(ID3D12Device* device, ID3D12CommandQueue* queue, const std::filesystem::path& path,
           std::string_view expected_sha256, bool detector);
    ~Engine();
    Engine(const Engine&) = delete;
    Engine& operator=(const Engine&) = delete;

    // Compile on cache miss without submitting any inference.
    void prepare(int batch, int height, int width);

    // Contiguous FP32 tensors starting at byte 0 of default-heap UAV buffers.
    // Larger buffers are fine. Detector: [batch, 3, height, width] to
    // [batch, 1, height, width]. Recognizer: [batch, 3, 48, width] to
    // [batch, width / 8, 18710].
    //
    // Returns once the work is submitted, not completed. Later submissions to
    // the same queue see the output. Signal a fence on that queue after this
    // call, and keep both buffers alive and unchanged until it completes.
    // A shape that is not cached is compiled first, which blocks.
    void run(ID3D12Resource* input, ID3D12Resource* output, int batch, int height, int width);

    // Drops the least recently used graph of all engines, but never the last
    // one of an engine. False when nothing is left to drop. Only call after
    // the queue drains.
    static bool evict_oldest(std::span<Engine* const> engines) noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace okuread::directml
