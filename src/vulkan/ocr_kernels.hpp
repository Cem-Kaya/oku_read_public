#pragma once
// Vulkan compute OCR kernels for Linux (Omarchy / WSL):
//   - normalize_detect: BGRA8 -> NCHW float[3, oh, ow] with privacy masking
//   - detect_post: 6-pass connected components, 64-bit moments, PCA axes,
//     rotated extents, box scoring, 1.4x unclipping -> up to 128 quads
//   - rectify_batch: BGRA8 + quads -> [samples, 3, 48, ow] with optional
//     dark-theme label contrast normalization
//   - decode_argmax + compact_tokens: CTC argmax & greedy compaction with
//     internal space recovery
#include "context.hpp"
#include <array>
#include <cstdint>
#include <span>
#include <vector>

namespace okuread::vulkan {

struct Rect {
    int x{};
    int y{};
    int width{};
    int height{};
};

struct DetectStatus {
    int eligible{};
    int invalid_probability{};
    int above_threshold{};
    float maximum{};
};

struct DetectQuad {
    std::array<float, 8> xy{};
    float score{};
    int valid_width{};
    int component_root{-1};
    int stack_cells{};
};

struct Token {
    int id{};
    int first{};
    int last{};
    float confidence{};
};

struct CompactResult {
    bool valid{true};
    std::vector<Token> tokens;
    float weakest_blank{1.0f};
};

// Matches okuread::prototype::gpu::CanNormalizeLabel for straight labels.
[[nodiscard]] bool can_normalize_label(const DetectQuad& quad) noexcept;

class OcrKernels {
public:
    explicit OcrKernels(const Context& context);

    // BGRA8 pixels -> NCHW float[3 * out_h * out_w] on device.
    void normalize_detect(const Buffer& bgra_pixels, int img_w, int img_h,
                          std::span<const Rect> privacy,
                          Rect roi, int scale, int divisor,
                          int out_w, int out_h,
                          const Buffer& out_tensor) const;

    // 6-pass probability map -> connected components -> oriented unclipped quads.
    // Quads are sorted deterministically by component_root to match CUDA emit order.
    void detect_post(const Buffer& prob_map, int map_w, int map_h,
                     int source_w, int source_h,
                     DetectStatus& out_status,
                     std::vector<DetectQuad>& out_quads,
                     int max_quads = 128) const;

    // Rectify straight text quads into [samples, 3, 48, out_w] NCHW float tensor.
    void rectify_batch(const Buffer& bgra_pixels, int img_w, int img_h,
                       std::span<const Rect> privacy,
                       std::span<const DetectQuad> quads,
                       int first_quad, int samples, int out_w,
                       bool normalize_labels,
                       const Buffer& out_tensor) const;

    // Argmax over [samples, steps, classes] float probabilities.
    void decode_argmax(const Buffer& probs, int samples, int steps, int classes,
                       std::vector<int>& out_ids,
                       std::vector<float>& out_scores) const;

    // Exact counterpart of compactTokens() in cuda/ocr_recognize.cu.
    [[nodiscard]] static CompactResult compact_tokens(std::span<const float> row_probs,
                                                      int steps, int classes,
                                                      std::span<const int> row_ids,
                                                      std::span<const float> row_scores,
                                                      int valid_width, int crop_width,
                                                      bool recover_spaces);

private:
    const Context* ctx_;
    ComputePipeline detect_input_pipe_;
    ComputePipeline detect_init_pipe_;
    ComputePipeline detect_connect_pipe_;
    ComputePipeline detect_moments_pipe_;
    ComputePipeline detect_axes_pipe_;
    ComputePipeline detect_extents_pipe_;
    ComputePipeline detect_boxes_pipe_;
    ComputePipeline rectify_pipe_;
    ComputePipeline argmax_pipe_;
};

} // namespace okuread::vulkan
