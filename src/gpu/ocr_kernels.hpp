#pragma once
// GPU compute OCR kernels shared by Windows and Linux:
//   - normalize_detect: BGRA8 -> NCHW float[3, oh, ow] with privacy masking
//   - detect_post: 6-pass connected components, 64-bit moments, PCA axes,
//     rotated extents, box scoring, 1.4x unclipping -> up to 128 quads
//   - rectify_batch: BGRA8 + quads -> [samples, 3, 48, ow] with optional
//     dark-theme label contrast normalization and several labels per row
//   - decode_argmax + compact_tokens: CTC argmax & greedy compaction with
//     internal space recovery
// The *_batch forms record several tiles or crops into one queue submission.
// Each item reads and writes exactly what its single-item form would.
#include "context.hpp"
#include "word_ink.hpp"
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace okuread::gpu_ocr {

#ifdef OKUREAD_USE_CPU
namespace backend = cpu;
#elif defined(OKUREAD_USE_DIRECTML)
namespace backend = directml;
#else
namespace backend = vulkan;
#endif
using backend::Buffer;
#ifndef OKUREAD_USE_CPU
using backend::ComputePipeline;
#endif
using backend::Context;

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
    // Recognizer row r reads record first_quad + r. With row_slots 0 it holds
    // only that quad. Otherwise it holds row_slots quads starting at record
    // row_first, each from its own column, in ascending order.
    int column{};
    int row_first{};
    int row_slots{};
};

struct Token {
    int id{};
    int first{};
    int last{};
    float confidence{};
};

// One detector tile of normalize_detect_batch: roi in pixels of the image at
// scale / divisor, written to an out_w x out_h tensor.
struct DetectInput {
    enum class Outside { white, edge, clear };
    Rect roi;
    int scale{1};
    int divisor{1};
    int out_w{};
    int out_h{};
    const Buffer* out_tensor{};
    std::size_t tensor_offset{};
    // For a patch of a larger tensor: that tensor's size and the patch's
    // place in it. Zero when the tile is the whole tensor.
    int tensor_w{};
    int tensor_h{};
    int x{};
    int y{};
    // Pixels beyond roi are white, or repeat its edge. Clear writes zeros and
    // reads nothing: neutral ground between patches.
    Outside outside{Outside::white};

    [[nodiscard]] int full_w() const noexcept { return tensor_w ? tensor_w : out_w; }
    [[nodiscard]] int full_h() const noexcept { return tensor_h ? tensor_h : out_h; }
};

// One probability map of detect_post_batch.
struct DetectPostJob {
    const Buffer* prob_map{};
    int map_w{};
    int map_h{};
    int source_w{};
    int source_h{};
    std::size_t map_offset{};
};

// Reuse across all batches of one page, including overflow splits.
struct DetectScratch {
    Buffer labels, components, summary;
    std::vector<Buffer> status, quads;
};

// Boxes of the regions that a proposer marked in one map, in map pixels.
struct DetectProposals {
    bool overflow{}; // more regions than the caller allowed; boxes are partial
    bool invalid_probability{};
    std::vector<Rect> boxes;
};

struct DetectPostResult {
    DetectStatus status;
    std::vector<DetectQuad> quads;
};

// Device-local inputs uploaded once and shared by every dispatch of a page.
#ifdef OKUREAD_USE_CPU
using PrivacyBuffer = std::span<const Rect>;
using QuadBuffer = std::span<const DetectQuad>;
#else
struct PrivacyBuffer {
    Buffer buffer;
    int count{};
};

struct QuadBuffer {
    Buffer buffer;
    int count{};
};

#endif

// CTC readback for [samples, steps]. space_scores holds the posterior of the
// final (space) class, the only non-winning probability compaction needs.
struct ArgmaxScratch {
    Buffer ids, scores, spaces;
};

struct ArgmaxResult {
    std::vector<int> ids;
    std::vector<float> scores;
    std::vector<float> space_scores;
};

struct CompactResult {
    bool valid{true};
    std::vector<Token> tokens;
    float weakest_blank{1.0f};
};

// Matches okuread::prototype::gpu::CanNormalizeLabel for straight labels.
[[nodiscard]] bool can_normalize_label(const DetectQuad& quad) noexcept;
// Throws unless every shared row names existing quads in ascending columns.
void check_rows(std::span<const DetectQuad> quads);

// Own the interval between preprocessing and synchronous postprocessing.
// Destroy this before releasing the tile/crop buffers or pipeline objects.
class InferenceBatch {
public:
    InferenceBatch() = default;
    InferenceBatch(const InferenceBatch&) = delete;
    InferenceBatch& operator=(const InferenceBatch&) = delete;
#ifdef OKUREAD_USE_CPU
    void readback_complete() noexcept {}
#else
    ~InferenceBatch();
    void preprocess(const Context& ctx, std::span<const Context::DispatchStep> steps);
    void readback_complete() noexcept { pending_ = nullptr; }
private:
    const Context* pending_{};
#endif
};

class OcrKernels {
public:
    explicit OcrKernels(const Context& context);

    // Reads the pixels under each frame, clamped to the image. The caller
    // submits only words that no privacy mask touches.
    [[nodiscard]] std::vector<WordInk> measure_words(const Buffer& pixels, int width, int height,
                                                     std::span<const WordFrame> words) const;

    // BGRA8 pixels -> NCHW float[3 * out_h * out_w] on device.
    void normalize_detect(const Buffer& bgra_pixels, int img_w, int img_h,
                          std::span<const Rect> privacy,
                          Rect roi, int scale, int divisor,
                          int out_w, int out_h,
                          const Buffer& out_tensor) const;

    [[nodiscard]] PrivacyBuffer upload_privacy(std::span<const Rect> privacy) const;
    [[nodiscard]] QuadBuffer upload_quads(std::span<const DetectQuad> quads) const;

    // Normalizes every tile in one submission.
    void normalize_detect_batch(const Buffer& bgra_pixels, int img_w, int img_h,
                                const PrivacyBuffer& privacy,
                                std::span<const DetectInput> tiles,
                                InferenceBatch* batch = nullptr) const;

    // 6-pass probability map -> connected components -> oriented unclipped quads.
    // Quads are sorted deterministically by component_root to match CUDA emit order.
    void detect_post(const Buffer& prob_map, int map_w, int map_h,
                     int source_w, int source_h,
                     DetectStatus& out_status,
                     std::vector<DetectQuad>& out_quads,
                     int max_quads = 128) const;

    // Post-processes every map in one submission, sharing one scratch set.
    [[nodiscard]] std::vector<DetectPostResult> detect_post_batch(std::span<const DetectPostJob> jobs,
                                                                  int max_quads = 128,
                                                                  DetectScratch* scratch = nullptr) const;

    // Upright boxes of all connected regions above the threshold, without the
    // score, size or orientation policy of detect_post. source_w x source_h is
    // the part of the map with image content. Boxes come in no fixed order.
    [[nodiscard]] std::vector<DetectProposals> propose_batch(std::span<const DetectPostJob> jobs, float threshold,
                                                             int max_boxes, DetectScratch* scratch = nullptr) const;

    // Rectify straight text quads into [samples, 3, 48, out_w] NCHW float tensor.
    void rectify_batch(const Buffer& bgra_pixels, int img_w, int img_h,
                       std::span<const Rect> privacy,
                       std::span<const DetectQuad> quads,
                       int first_quad, int samples, int out_w,
                       bool normalize_labels,
                       const Buffer& out_tensor) const;

    // Same, over quads already uploaded for the whole page.
    void rectify_batch(const Buffer& bgra_pixels, int img_w, int img_h,
                       const PrivacyBuffer& privacy,
                       const QuadBuffer& quads,
                       int first_quad, int samples, int out_w,
                       bool normalize_labels,
                       const Buffer& out_tensor, InferenceBatch* batch = nullptr) const;

    // Argmax over [samples, steps, classes] float probabilities, or over the
    // logits of a model without its final softmax. Either way the scores are
    // probabilities. Sample s starts at s * sample_stride floats; 0 means
    // tightly packed.
    [[nodiscard]] ArgmaxResult decode_argmax(const Buffer& probs, int samples, int steps, int classes,
                                             std::size_t sample_stride = 0, ArgmaxScratch* scratch = nullptr,
                                             bool logits = false) const;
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

    // Same decoding from the per-step space posterior, so the full
    // [steps, classes] tensor never has to leave the GPU.
    [[nodiscard]] static CompactResult compact_tokens(int steps, int classes,
                                                      std::span<const int> row_ids,
                                                      std::span<const float> row_scores,
                                                      std::span<const float> row_space_scores,
                                                      int valid_width, int crop_width,
                                                      bool recover_spaces);

private:
    const Context* ctx_;
#ifndef OKUREAD_USE_CPU
    ComputePipeline detect_input_pipe_;
    ComputePipeline detect_init_pipe_;
    ComputePipeline detect_connect_pipe_;
    ComputePipeline detect_moments_pipe_;
    ComputePipeline detect_axes_pipe_;
    ComputePipeline detect_extents_pipe_;
    ComputePipeline detect_boxes_pipe_;
    ComputePipeline proposal_bounds_pipe_;
    ComputePipeline proposal_boxes_pipe_;
    ComputePipeline rectify_pipe_;
    ComputePipeline argmax_pipe_;
    ComputePipeline palette_pipe_;
#endif
};

} // namespace okuread::gpu_ocr
