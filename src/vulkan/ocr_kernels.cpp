#include "ocr_kernels.hpp"
#include <okuread/prototype/ocr_types.hpp>
#include <okuread/vulkan/spirv/ocr_detect_axes_spv.hpp>
#include <okuread/vulkan/spirv/ocr_detect_boxes_spv.hpp>
#include <okuread/vulkan/spirv/ocr_detect_connect_spv.hpp>
#include <okuread/vulkan/spirv/ocr_detect_extents_spv.hpp>
#include <okuread/vulkan/spirv/ocr_detect_init_spv.hpp>
#include <okuread/vulkan/spirv/ocr_detect_input_spv.hpp>
#include <okuread/vulkan/spirv/ocr_detect_moments_spv.hpp>
#include <okuread/vulkan/spirv/ocr_recognize_argmax_spv.hpp>
#include <okuread/vulkan/spirv/ocr_recognize_rectify_spv.hpp>
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <stdexcept>

namespace okuread::vulkan {
namespace {

std::vector<VkDescriptorSetLayoutBinding> storage_bindings(std::uint32_t count) {
    std::vector<VkDescriptorSetLayoutBinding> bindings(count);
    for (std::uint32_t i = 0; i < count; ++i) {
        bindings[i].binding = i;
        bindings[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        bindings[i].descriptorCount = 1;
        bindings[i].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    }
    return bindings;
}

template <class T>
std::vector<std::uint8_t> to_bytes(const T& value) {
    std::vector<std::uint8_t> out(sizeof(T));
    std::memcpy(out.data(), &value, sizeof(T));
    return out;
}

struct DetectInputPush {
    int img_w, img_h, privacy_count;
    int roi_x, roi_y, roi_w, roi_h;
    int scale, divisor, out_w, out_h;
};

struct DetectStatusGpu {
    int eligible;
    int invalid_probability;
    int above_threshold;
    std::uint32_t max_bits;
};
static_assert(sizeof(DetectStatusGpu) == 16);

struct ComponentGpu {
    int n;
    float score;
    std::uint32_t x_lo, x_hi;
    std::uint32_t y_lo, y_hi;
    std::uint32_t xx_lo, xx_hi;
    std::uint32_t yy_lo, yy_hi;
    std::uint32_t xy_lo, xy_hi;
    float c, s;
    int u0_bits, u1_bits, v0_bits, v1_bits;
    int pad0, pad1;
};
static_assert(sizeof(ComponentGpu) == 80);

struct EmittedQuadGpu {
    float xy[8];
    float score;
    int valid_width;
    int component_root;
    int reserved;
};
static_assert(sizeof(EmittedQuadGpu) == 48);

struct RectifyQuadGpu {
    float xy[8];
    int valid_width;
    int can_normalize;
    int stack_cells;
    int reserved;
};
static_assert(sizeof(RectifyQuadGpu) == 48);

struct RectifyPush {
    int img_w, img_h, privacy_count;
    int first_quad, samples, out_w, normalize_labels;
};

struct ArgmaxPush {
    int steps, classes;
};

struct DetectBoxesPush {
    int w, h, sw, sh, max_quads;
};

struct Dim2Push {
    int w, h;
};

struct CountPush {
    int n;
};

Buffer make_privacy_buffer(const Context& ctx, std::span<const Rect> privacy) {
    if (privacy.empty()) {
        return ctx.create_storage_buffer(sizeof(Rect));
    }
    Buffer buf = ctx.create_storage_buffer(privacy.size_bytes());
    buf.upload(privacy.data(), privacy.size_bytes());
    return buf;
}

} // namespace

bool can_normalize_label(const DetectQuad& quad) noexcept {
    if (quad.stack_cells < 0 || quad.stack_cells > 255) return false;
    prototype::gpu::Quad shared{};
    std::copy(quad.xy.begin(), quad.xy.end(), shared.xy);
    prototype::gpu::SetStackCells(shared, quad.stack_cells);
    return prototype::gpu::CanNormalizeLabel(shared);
}

OcrKernels::OcrKernels(const Context& context) : ctx_(&context) {
    if (!ctx_->device_info().shader_float64) {
        throw std::runtime_error("Vulkan OCR post-processing requires shaderFloat64 support.");
    }
    detect_input_pipe_ = ctx_->create_compute_pipeline(
        spirv::ocr_detect_input, storage_bindings(3), sizeof(DetectInputPush));
    detect_init_pipe_ = ctx_->create_compute_pipeline(
        spirv::ocr_detect_init, storage_bindings(4), sizeof(CountPush));
    detect_connect_pipe_ = ctx_->create_compute_pipeline(
        spirv::ocr_detect_connect, storage_bindings(1), sizeof(Dim2Push));
    detect_moments_pipe_ = ctx_->create_compute_pipeline(
        spirv::ocr_detect_moments, storage_bindings(2), sizeof(Dim2Push));
    detect_axes_pipe_ = ctx_->create_compute_pipeline(
        spirv::ocr_detect_axes, storage_bindings(1), sizeof(CountPush));
    detect_extents_pipe_ = ctx_->create_compute_pipeline(
        spirv::ocr_detect_extents, storage_bindings(2), sizeof(Dim2Push));
    detect_boxes_pipe_ = ctx_->create_compute_pipeline(
        spirv::ocr_detect_boxes, storage_bindings(5), sizeof(DetectBoxesPush));
    rectify_pipe_ = ctx_->create_compute_pipeline(
        spirv::ocr_recognize_rectify, storage_bindings(4), sizeof(RectifyPush));
    argmax_pipe_ = ctx_->create_compute_pipeline(
        spirv::ocr_recognize_argmax, storage_bindings(3), sizeof(ArgmaxPush));
}

void OcrKernels::normalize_detect(const Buffer& bgra_pixels, int img_w, int img_h,
                                  std::span<const Rect> privacy,
                                  Rect roi, int scale, int divisor,
                                  int out_w, int out_h,
                                  const Buffer& out_tensor) const {
    if (!bgra_pixels.valid() || !out_tensor.valid() || img_w < 1 || img_h < 1 ||
        roi.x < 0 || roi.y < 0 || roi.width < 1 || roi.height < 1 ||
        (scale != 1 && scale != 2) || (divisor != 1 && divisor != 2 && divisor != 4) ||
        roi.x > (img_w + divisor - 1) / divisor * scale - roi.width ||
        roi.y > (img_h + divisor - 1) / divisor * scale - roi.height ||
        out_w < 32 || out_h < 32 || out_w > 960 || out_h > 960 ||
        (out_w % 32) != 0 || (out_h % 32) != 0 || roi.width > out_w || roi.height > out_h) {
        throw std::invalid_argument("Unsupported Vulkan detector surface/shape.");
    }
    const VkDeviceSize needed_out = static_cast<VkDeviceSize>(3) * out_w * out_h * sizeof(float);
    if (out_tensor.size() < needed_out) {
        throw std::invalid_argument("Vulkan detector output tensor buffer is too small.");
    }
    Buffer priv_buf = make_privacy_buffer(*ctx_, privacy);
    const DetectInputPush push{
        img_w, img_h, static_cast<int>(privacy.size()),
        roi.x, roi.y, roi.width, roi.height,
        scale, divisor, out_w, out_h,
    };
    const std::array<const Buffer*, 3> buffers{&bgra_pixels, &priv_buf, &out_tensor};
    const std::uint32_t groups = static_cast<std::uint32_t>((out_w * out_h + 255) / 256);
    ctx_->dispatch_and_wait(detect_input_pipe_, buffers, &push, sizeof(push), groups, 1, 1);
}

void OcrKernels::detect_post(const Buffer& prob_map, int map_w, int map_h,
                             int source_w, int source_h,
                             DetectStatus& out_status,
                             std::vector<DetectQuad>& out_quads,
                             int max_quads) const {
    if (!prob_map.valid() || map_w < 1 || map_h < 1 || map_w > 960 || map_h > 960 ||
        source_w < 1 || source_h < 1 || max_quads < 1 || max_quads > 1024) {
        throw std::invalid_argument("Unsupported Vulkan detector post-processing dimensions.");
    }
    const int n = map_w * map_h;
    if (prob_map.size() < static_cast<VkDeviceSize>(n) * sizeof(float)) {
        throw std::invalid_argument("Vulkan probability map buffer is too small.");
    }

    Buffer labels = ctx_->create_storage_buffer(static_cast<VkDeviceSize>(n) * sizeof(int));
    Buffer comps = ctx_->create_storage_buffer(static_cast<VkDeviceSize>(n) * sizeof(ComponentGpu));
    Buffer status_buf = ctx_->create_storage_buffer(sizeof(DetectStatusGpu));
    Buffer quads_buf = ctx_->create_storage_buffer(static_cast<VkDeviceSize>(max_quads) * sizeof(EmittedQuadGpu));

    const std::uint32_t groups = static_cast<std::uint32_t>((n + 255) / 256);
    const CountPush count_push{n};
    const Dim2Push dim_push{map_w, map_h};
    const DetectBoxesPush boxes_push{map_w, map_h, source_w, source_h, max_quads};

    std::array<Context::DispatchStep, 6> steps{};
    steps[0] = {&detect_init_pipe_, {&prob_map, &labels, &comps, &status_buf}, to_bytes(count_push), groups, 1, 1, &status_buf};
    steps[1] = {&detect_connect_pipe_, {&labels}, to_bytes(dim_push), groups, 1, 1, nullptr};
    steps[2] = {&detect_moments_pipe_, {&labels, &comps}, to_bytes(dim_push), groups, 1, 1, nullptr};
    steps[3] = {&detect_axes_pipe_, {&comps}, to_bytes(count_push), groups, 1, 1, nullptr};
    steps[4] = {&detect_extents_pipe_, {&labels, &comps}, to_bytes(dim_push), groups, 1, 1, nullptr};
    steps[5] = {&detect_boxes_pipe_, {&prob_map, &labels, &comps, &status_buf, &quads_buf}, to_bytes(boxes_push), groups, 1, 1, nullptr};

    ctx_->dispatch_batch_and_wait(steps);

    DetectStatusGpu gpu_status{};
    status_buf.download(&gpu_status, sizeof(gpu_status));
    out_status.eligible = gpu_status.eligible;
    out_status.invalid_probability = gpu_status.invalid_probability;
    out_status.above_threshold = gpu_status.above_threshold;
    out_status.maximum = std::bit_cast<float>(gpu_status.max_bits);

    out_quads.clear();
    const int emitted = std::clamp(gpu_status.eligible, 0, max_quads);
    if (emitted == 0) return;

    std::vector<EmittedQuadGpu> raw(static_cast<std::size_t>(emitted));
    quads_buf.download(raw.data(), raw.size() * sizeof(EmittedQuadGpu));
    out_quads.reserve(raw.size());
    for (const auto& q : raw) {
        DetectQuad dq{};
        std::memcpy(dq.xy.data(), q.xy, sizeof(q.xy));
        dq.score = q.score;
        dq.valid_width = q.valid_width;
        dq.component_root = q.component_root;
        out_quads.push_back(dq);
    }
    std::sort(out_quads.begin(), out_quads.end(), [](const DetectQuad& a, const DetectQuad& b) {
        return a.component_root < b.component_root;
    });
}

void OcrKernels::rectify_batch(const Buffer& bgra_pixels, int img_w, int img_h,
                               std::span<const Rect> privacy,
                               std::span<const DetectQuad> quads,
                               int first_quad, int samples, int out_w,
                               bool normalize_labels,
                               const Buffer& out_tensor) const {
    if (!bgra_pixels.valid() || !out_tensor.valid() || img_w < 1 || img_h < 1 ||
        samples < 1 || samples > 32 || first_quad < 0 ||
        static_cast<std::size_t>(first_quad + samples) > quads.size() ||
        (out_w != 256 && out_w != 512 && out_w != 1024)) {
        throw std::invalid_argument("Unsupported Vulkan recognizer surface/shape.");
    }
    const VkDeviceSize needed = static_cast<VkDeviceSize>(samples) * 3 * 48 * out_w * sizeof(float);
    if (out_tensor.size() < needed) {
        throw std::invalid_argument("Vulkan recognizer input buffer is too small.");
    }

    std::vector<RectifyQuadGpu> gpu_quads(quads.size());
    for (std::size_t i = 0; i < quads.size(); ++i) {
        std::memcpy(gpu_quads[i].xy, quads[i].xy.data(), sizeof(gpu_quads[i].xy));
        gpu_quads[i].valid_width = quads[i].valid_width;
        gpu_quads[i].can_normalize = can_normalize_label(quads[i]) ? 1 : 0;
        gpu_quads[i].stack_cells = quads[i].stack_cells;
        gpu_quads[i].reserved = 0;
    }
    Buffer quad_buf = ctx_->create_storage_buffer(gpu_quads.size() * sizeof(RectifyQuadGpu));
    quad_buf.upload(gpu_quads.data(), gpu_quads.size() * sizeof(RectifyQuadGpu));
    Buffer priv_buf = make_privacy_buffer(*ctx_, privacy);

    const RectifyPush push{
        img_w, img_h, static_cast<int>(privacy.size()),
        first_quad, samples, out_w, normalize_labels ? 1 : 0,
    };
    const std::array<const Buffer*, 4> buffers{&bgra_pixels, &priv_buf, &quad_buf, &out_tensor};
    const std::uint32_t groups_x = static_cast<std::uint32_t>((out_w * 48 + 255) / 256);
    ctx_->dispatch_and_wait(rectify_pipe_, buffers, &push, sizeof(push),
                            groups_x, static_cast<std::uint32_t>(samples), 1);
}

void OcrKernels::decode_argmax(const Buffer& probs, int samples, int steps, int classes,
                               std::vector<int>& out_ids,
                               std::vector<float>& out_scores) const {
    if (!probs.valid() || samples < 1 || samples > 32 || steps < 1 || steps > 1024 ||
        classes < 1 || classes > 32768) {
        throw std::invalid_argument("Unsupported Vulkan CTC argmax shape.");
    }
    const std::size_t total_steps = static_cast<std::size_t>(samples) * static_cast<std::size_t>(steps);
    if (probs.size() < total_steps * static_cast<std::size_t>(classes) * sizeof(float)) {
        throw std::invalid_argument("Vulkan probability buffer is smaller than CTC shape.");
    }
    Buffer ids_buf = ctx_->create_storage_buffer(total_steps * sizeof(int));
    Buffer scores_buf = ctx_->create_storage_buffer(total_steps * sizeof(float));

    const ArgmaxPush push{steps, classes};
    const std::array<const Buffer*, 3> buffers{&probs, &ids_buf, &scores_buf};
    ctx_->dispatch_and_wait(argmax_pipe_, buffers, &push, sizeof(push),
                            static_cast<std::uint32_t>(steps), static_cast<std::uint32_t>(samples), 1);

    out_ids.resize(total_steps);
    out_scores.resize(total_steps);
    ids_buf.download(out_ids.data(), out_ids.size() * sizeof(int));
    scores_buf.download(out_scores.data(), out_scores.size() * sizeof(float));
}

CompactResult OcrKernels::compact_tokens(std::span<const float> row_probs,
                                         int steps, int classes,
                                         std::span<const int> row_ids,
                                         std::span<const float> row_scores,
                                         int valid_width, int crop_width,
                                         bool recover_spaces) {
    CompactResult result;
    if (steps < 1 || classes < 1 || crop_width < 1 ||
        static_cast<int>(row_ids.size()) < steps ||
        static_cast<int>(row_scores.size()) < steps ||
        row_probs.size() < static_cast<std::size_t>(steps) * static_cast<std::size_t>(classes)) {
        throw std::invalid_argument("Invalid CTC compaction inputs.");
    }
    for (int t = 0; t < steps; ++t) {
        if (!std::isfinite(row_scores[static_cast<std::size_t>(t)])) {
            result.valid = false;
            return result;
        }
    }
    const int clamped_width = std::clamp(valid_width, 1, crop_width);
    const int limit = std::min(steps, static_cast<int>(std::ceil(steps * clamped_width / static_cast<float>(crop_width))));
    const int space = classes - 1;
    int previous = 0;
    int split = -1;
    float best = 0.0f;

    for (int t = 0; t < limit; ++t) {
        const int id = row_ids[static_cast<std::size_t>(t)];
        if (id == 0) {
            if (recover_spaces && !result.tokens.empty() && result.tokens.back().id != space) {
                const float conf = row_probs[static_cast<std::size_t>(t) * static_cast<std::size_t>(classes) + static_cast<std::size_t>(space)];
                if (conf > best) {
                    best = conf;
                    split = t;
                }
            }
        } else if (id == previous) {
            result.tokens.back().last = t;
        } else {
            if (id != space && best >= 0.01f) {
                result.tokens.push_back({space, split, split, best});
            }
            result.tokens.push_back({id, t, t, row_scores[static_cast<std::size_t>(t)]});
            best = 0.0f;
        }
        previous = id;
    }

    if (result.tokens.empty() && limit > 0) {
        float weakest = row_scores[0];
        for (int t = 1; t < limit; ++t) {
            weakest = std::min(weakest, row_scores[static_cast<std::size_t>(t)]);
        }
        result.weakest_blank = weakest;
    }
    return result;
}

} // namespace okuread::vulkan
