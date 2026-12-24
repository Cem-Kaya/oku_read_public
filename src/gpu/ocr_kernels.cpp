#include "ocr_kernels.hpp"
#include <okuread/prototype/ocr_types.hpp>
#ifdef OKUREAD_USE_DIRECTML
#include <okuread/directml/ocr_detect_axes_dxil.hpp>
#include <okuread/directml/ocr_detect_boxes_dxil.hpp>
#include <okuread/directml/ocr_detect_connect_dxil.hpp>
#include <okuread/directml/ocr_detect_extents_dxil.hpp>
#include <okuread/directml/ocr_detect_init_dxil.hpp>
#include <okuread/directml/ocr_detect_input_dxil.hpp>
#include <okuread/directml/ocr_detect_moments_dxil.hpp>
#include <okuread/directml/ocr_recognize_argmax_dxil.hpp>
#include <okuread/directml/ocr_recognize_rectify_dxil.hpp>
#include <okuread/directml/ocr_word_palette_dxil.hpp>
#else
#include <okuread/vulkan/spirv/ocr_detect_axes_spv.hpp>
#include <okuread/vulkan/spirv/ocr_detect_boxes_spv.hpp>
#include <okuread/vulkan/spirv/ocr_detect_connect_spv.hpp>
#include <okuread/vulkan/spirv/ocr_detect_extents_spv.hpp>
#include <okuread/vulkan/spirv/ocr_detect_init_spv.hpp>
#include <okuread/vulkan/spirv/ocr_detect_input_spv.hpp>
#include <okuread/vulkan/spirv/ocr_detect_moments_spv.hpp>
#include <okuread/vulkan/spirv/ocr_recognize_argmax_spv.hpp>
#include <okuread/vulkan/spirv/ocr_recognize_rectify_spv.hpp>
#include <okuread/vulkan/spirv/ocr_word_palette_spv.hpp>
#endif
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <stdexcept>

namespace okuread::gpu_ocr {
namespace {

#ifdef OKUREAD_USE_DIRECTML
namespace code = directml::dxil;
constexpr auto storage_bindings(std::uint32_t count) { return count; }
#else
namespace code = vulkan::spirv;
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
#endif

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
    int steps, classes, sample_stride;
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

void check_detect_input(const Buffer& bgra_pixels, int img_w, int img_h, const DetectInput& tile) {
    const Rect& roi = tile.roi;
    const int scale = tile.scale, divisor = tile.divisor, out_w = tile.out_w, out_h = tile.out_h;
    if (!bgra_pixels.valid() || !tile.out_tensor || !tile.out_tensor->valid() || img_w < 1 || img_h < 1 ||
        roi.x < 0 || roi.y < 0 || roi.width < 1 || roi.height < 1 ||
        (scale != 1 && scale != 2) || (divisor != 1 && divisor != 2 && divisor != 4) ||
        roi.x > (img_w + divisor - 1) / divisor * scale - roi.width ||
        roi.y > (img_h + divisor - 1) / divisor * scale - roi.height ||
        out_w < 32 || out_h < 32 || out_w > 960 || out_h > 960 ||
        (out_w % 32) != 0 || (out_h % 32) != 0 || roi.width > out_w || roi.height > out_h) {
        throw std::invalid_argument("Unsupported GPU detector surface/shape.");
    }
    if (tile.tensor_offset > tile.out_tensor->size() ||
        tile.out_tensor->size() - tile.tensor_offset < static_cast<std::uint64_t>(3) * out_w * out_h * sizeof(float)) {
        throw std::invalid_argument("GPU detector output tensor buffer is too small.");
    }
}

} // namespace

OcrKernels::OcrKernels(const Context& context) : ctx_(&context) {
    palette_pipe_ = ctx_->create_compute_pipeline(code::ocr_word_palette, storage_bindings(3), sizeof(int));
    detect_input_pipe_ = ctx_->create_compute_pipeline(
        code::ocr_detect_input, storage_bindings(3), sizeof(DetectInputPush));
    detect_init_pipe_ = ctx_->create_compute_pipeline(
        code::ocr_detect_init, storage_bindings(4), sizeof(CountPush));
    detect_connect_pipe_ = ctx_->create_compute_pipeline(
        code::ocr_detect_connect, storage_bindings(2), sizeof(Dim2Push));
    detect_moments_pipe_ = ctx_->create_compute_pipeline(
        code::ocr_detect_moments, storage_bindings(2), sizeof(Dim2Push));
    detect_axes_pipe_ = ctx_->create_compute_pipeline(
        code::ocr_detect_axes, storage_bindings(1), sizeof(CountPush));
    detect_extents_pipe_ = ctx_->create_compute_pipeline(
        code::ocr_detect_extents, storage_bindings(2), sizeof(Dim2Push));
    detect_boxes_pipe_ = ctx_->create_compute_pipeline(
        code::ocr_detect_boxes, storage_bindings(5), sizeof(DetectBoxesPush));
    rectify_pipe_ = ctx_->create_compute_pipeline(
        code::ocr_recognize_rectify, storage_bindings(4), sizeof(RectifyPush));
    argmax_pipe_ = ctx_->create_compute_pipeline(
        code::ocr_recognize_argmax, storage_bindings(4), sizeof(ArgmaxPush));
}

std::vector<Palette> OcrKernels::palettes(const Buffer& pixels, int width, int height,
                                           std::span<const Rect> boxes) const {
    static_assert(sizeof(Rect) == 16 && sizeof(Palette) == 8);
    if (boxes.empty()) return {};
    if (width <= 0 || height <= 0 || width > 32768 || height > 32768 ||
        pixels.size() < 4ULL * width * height || boxes.size() > 65535)
        throw std::invalid_argument("Invalid palette surface or count.");
    for (const auto& r : boxes) {
        if (r.width <= 0 || r.height <= 0 || r.x < 0 || r.y < 0 ||
            r.x > width - r.width || r.y > height - r.height)
            throw std::invalid_argument("Invalid palette bounds.");
    }
    auto regions = ctx_->create_storage_buffer(boxes.size_bytes(), true);
    regions.upload(boxes.data(), boxes.size_bytes());
    std::vector<Palette> result(boxes.size());
    auto output = ctx_->create_storage_buffer(result.size() * sizeof(Palette), true);
    const std::array<const Buffer*, 3> buffers{&pixels, &regions, &output};
    ctx_->dispatch_and_wait(palette_pipe_, buffers, &width, sizeof(width),
                            static_cast<std::uint32_t>(boxes.size()), 1, 1);
    output.download(result.data(), result.size() * sizeof(Palette));
    return result;
}

// These are small CPU-generated geometry records, never captured pixels.
// Vulkan can consume them directly without a staging submission and wait.
#ifdef OKUREAD_USE_DIRECTML
static constexpr bool host_geometry=false;
#else
static constexpr bool host_geometry=true;
#endif

PrivacyBuffer OcrKernels::upload_privacy(std::span<const Rect> privacy) const {
    PrivacyBuffer out;
    // Binding 1 is always present; a zero count keeps the shader from reading it.
    out.buffer = ctx_->create_storage_buffer(privacy.empty() ? sizeof(Rect) : privacy.size_bytes(), host_geometry);
    if (!privacy.empty()) out.buffer.upload(privacy.data(), privacy.size_bytes());
    out.count = static_cast<int>(privacy.size());
    return out;
}

QuadBuffer OcrKernels::upload_quads(std::span<const DetectQuad> quads) const {
    if (quads.empty()) throw std::invalid_argument("No quads to upload for GPU rectification.");
    std::vector<RectifyQuadGpu> gpu_quads(quads.size());
    for (std::size_t i = 0; i < quads.size(); ++i) {
        std::memcpy(gpu_quads[i].xy, quads[i].xy.data(), sizeof(gpu_quads[i].xy));
        gpu_quads[i].valid_width = quads[i].valid_width;
        gpu_quads[i].can_normalize = can_normalize_label(quads[i]) ? 1 : 0;
        gpu_quads[i].stack_cells = quads[i].stack_cells;
        gpu_quads[i].reserved = 0;
    }
    QuadBuffer out;
    out.buffer = ctx_->create_storage_buffer(gpu_quads.size() * sizeof(RectifyQuadGpu), host_geometry);
    out.buffer.upload(gpu_quads.data(), gpu_quads.size() * sizeof(RectifyQuadGpu));
    out.count = static_cast<int>(gpu_quads.size());
    return out;
}

InferenceBatch::~InferenceBatch() {
#ifdef OKUREAD_USE_DIRECTML
    if (pending_) {
        // A cancelled or failed stage skipped the usual readback fence.
        // A device removal or a drained timeout may already be unwinding.
        try { pending_->wait_idle(); } catch (...) {}
    }
#endif
}

void InferenceBatch::preprocess(const Context& ctx, std::span<const Context::DispatchStep> steps) {
#ifdef OKUREAD_USE_DIRECTML
    pending_ = &ctx;
    ctx.enqueue_inputs(steps);
#else
    ctx.dispatch_batch_and_wait(steps);
#endif
}

void OcrKernels::normalize_detect(const Buffer& bgra_pixels, int img_w, int img_h,
                                  std::span<const Rect> privacy,
                                  Rect roi, int scale, int divisor,
                                  int out_w, int out_h,
                                  const Buffer& out_tensor) const {
    const DetectInput tile{roi, scale, divisor, out_w, out_h, &out_tensor};
    check_detect_input(bgra_pixels, img_w, img_h, tile); // before any upload
    normalize_detect_batch(bgra_pixels, img_w, img_h, upload_privacy(privacy), std::span(&tile, 1));
}

void OcrKernels::normalize_detect_batch(const Buffer& bgra_pixels, int img_w, int img_h,
                                        const PrivacyBuffer& privacy,
                                        std::span<const DetectInput> tiles, InferenceBatch* batch) const {
    std::vector<Context::DispatchStep> steps;
    steps.reserve(tiles.size());
    for (const auto& tile : tiles) {
        check_detect_input(bgra_pixels, img_w, img_h, tile);
        const DetectInputPush push{
            img_w, img_h, privacy.count,
            tile.roi.x, tile.roi.y, tile.roi.width, tile.roi.height,
            tile.scale, tile.divisor, tile.out_w, tile.out_h,
        };
        const auto groups = static_cast<std::uint32_t>((tile.out_w * tile.out_h + 127) / 128);
        steps.push_back({&detect_input_pipe_, {&bgra_pixels, &privacy.buffer, tile.out_tensor},
                         to_bytes(push), groups, 1, 1, nullptr});
#ifdef OKUREAD_USE_DIRECTML
        steps.back().offsets = {0, 0, tile.tensor_offset};
#endif
    }
    if (batch) batch->preprocess(*ctx_, steps);
    else ctx_->dispatch_batch_and_wait(steps);
}

void OcrKernels::detect_post(const Buffer& prob_map, int map_w, int map_h,
                             int source_w, int source_h,
                             DetectStatus& out_status,
                             std::vector<DetectQuad>& out_quads,
                             int max_quads) const {
    const DetectPostJob job{&prob_map, map_w, map_h, source_w, source_h};
    auto results = detect_post_batch(std::span(&job, 1), max_quads);
    out_status = results.front().status;
    out_quads = std::move(results.front().quads);
}

std::vector<DetectPostResult> OcrKernels::detect_post_batch(std::span<const DetectPostJob> jobs,
                                                            int max_quads, DetectScratch* scratch) const {
    int largest = 0;
    for (const auto& job : jobs) {
        if (!job.prob_map || !job.prob_map->valid() || job.map_w < 1 || job.map_h < 1 ||
            job.map_w > 960 || job.map_h > 960 || job.source_w < 1 || job.source_h < 1 ||
            max_quads < 1 || max_quads > 1024) {
            throw std::invalid_argument("Unsupported GPU detector post-processing dimensions.");
        }
        const int n = job.map_w * job.map_h;
        if (job.map_offset > job.prob_map->size() ||
            job.prob_map->size() - job.map_offset < static_cast<std::uint64_t>(n) * sizeof(float)) {
            throw std::invalid_argument("GPU probability map buffer is too small.");
        }
        largest = std::max(largest, n);
    }
    std::vector<DetectPostResult> results(jobs.size());
    if (jobs.empty()) return results;

    // Pass 1 rewrites labels and components for its whole map, and every step
    // ends in a full compute barrier, so maps can share one scratch set.
    DetectScratch local;
    auto& [labels, comps, summary, status_bufs, quad_bufs] = scratch ? *scratch : local;
    const auto pixels = static_cast<std::uint64_t>(largest);
    if (labels.size() < pixels * sizeof(int))
        labels = ctx_->create_storage_buffer(pixels * sizeof(int));
    if (comps.size() < pixels * sizeof(ComponentGpu))
        comps = ctx_->create_storage_buffer(pixels * sizeof(ComponentGpu));
    while (status_bufs.size() < jobs.size()) status_bufs.push_back(ctx_->create_storage_buffer(sizeof(DetectStatusGpu)));
    if (quad_bufs.size() < jobs.size()) quad_bufs.resize(jobs.size());
    const auto quad_bytes = static_cast<std::uint64_t>(max_quads) * sizeof(EmittedQuadGpu);
    std::vector<Context::DispatchStep> steps;
    steps.reserve(jobs.size() * 6);
    for (std::size_t index = 0; index < jobs.size(); ++index) {
        const auto& job = jobs[index];
        const Buffer& status_buf = status_bufs[index];
        auto& quads_buf = quad_bufs[index];
        if (quads_buf.size() < quad_bytes)
            quads_buf = ctx_->create_storage_buffer(quad_bytes, true);
        const int n = job.map_w * job.map_h;
        const auto groups = static_cast<std::uint32_t>((n + 127) / 128);
        const CountPush count_push{n};
        const Dim2Push dim_push{job.map_w, job.map_h};
        const DetectBoxesPush boxes_push{job.map_w, job.map_h, job.source_w, job.source_h, max_quads};
        steps.push_back({&detect_init_pipe_, {job.prob_map, &labels, &comps, &status_buf}, to_bytes(count_push), groups, 1, 1, &status_buf});
#ifdef OKUREAD_USE_DIRECTML
        steps.back().offsets = {job.map_offset, 0, 0, 0};
#endif
        steps.push_back({&detect_connect_pipe_, {&labels, job.prob_map}, to_bytes(dim_push), groups, 1, 1, nullptr});
#ifdef OKUREAD_USE_DIRECTML
        steps.back().offsets = {0, job.map_offset};
#endif
        steps.push_back({&detect_moments_pipe_, {&labels, &comps}, to_bytes(dim_push), groups, 1, 1, nullptr});
        steps.push_back({&detect_axes_pipe_, {&comps}, to_bytes(count_push), groups, 1, 1, nullptr});
        steps.push_back({&detect_extents_pipe_, {&labels, &comps}, to_bytes(dim_push), groups, 1, 1, nullptr});
        steps.push_back({&detect_boxes_pipe_, {job.prob_map, &labels, &comps, &status_buf, &quads_buf}, to_bytes(boxes_push), groups, 1, 1, nullptr});
#ifdef OKUREAD_USE_DIRECTML
        steps.back().offsets = {job.map_offset, 0, 0, 0, 0};
#endif
    }
    // Keep high-contention atomics device-local. One compact readback for
    // the entire batch avoids submitting a transfer for every tile.
    std::vector<DetectStatusGpu> statuses(jobs.size());
    const auto bytes = statuses.size() * sizeof(DetectStatusGpu);
    if (summary.size() < bytes) summary = ctx_->create_storage_buffer(bytes, true);
    ctx_->dispatch_batch_and_wait(steps, std::span(status_bufs).first(jobs.size()), &summary);
    summary.download(statuses.data(), bytes);

    for (std::size_t i = 0; i < jobs.size(); ++i) {
        const auto& gpu_status = statuses[i];
        auto& [status, quads] = results[i];
        status.eligible = gpu_status.eligible;
        status.invalid_probability = gpu_status.invalid_probability;
        status.above_threshold = gpu_status.above_threshold;
        status.maximum = std::bit_cast<float>(gpu_status.max_bits);

        const int emitted = std::clamp(gpu_status.eligible, 0, max_quads);
        if (emitted == 0) continue;
        std::vector<EmittedQuadGpu> raw(static_cast<std::size_t>(emitted));
        quad_bufs[i].download(raw.data(), raw.size() * sizeof(EmittedQuadGpu));
        quads.reserve(raw.size());
        for (const auto& q : raw) {
            DetectQuad dq{};
            std::memcpy(dq.xy.data(), q.xy, sizeof(q.xy));
            dq.score = q.score;
            dq.valid_width = q.valid_width;
            dq.component_root = q.component_root;
            quads.push_back(dq);
        }
        std::sort(quads.begin(), quads.end(), [](const DetectQuad& a, const DetectQuad& b) {
            return a.component_root < b.component_root;
        });
    }
    return results;
}

void OcrKernels::rectify_batch(const Buffer& bgra_pixels, int img_w, int img_h,
                               std::span<const Rect> privacy,
                               std::span<const DetectQuad> quads,
                               int first_quad, int samples, int out_w,
                               bool normalize_labels,
                               const Buffer& out_tensor) const {
    rectify_batch(bgra_pixels, img_w, img_h, upload_privacy(privacy), upload_quads(quads),
                  first_quad, samples, out_w, normalize_labels, out_tensor);
}

void OcrKernels::rectify_batch(const Buffer& bgra_pixels, int img_w, int img_h,
                               const PrivacyBuffer& privacy,
                               const QuadBuffer& quads,
                               int first_quad, int samples, int out_w,
                               bool normalize_labels,
                               const Buffer& out_tensor, InferenceBatch* batch) const {
    if (!bgra_pixels.valid() || !out_tensor.valid() || img_w < 1 || img_h < 1 ||
        samples < 1 || samples > 32 || first_quad < 0 || samples > quads.count ||
        first_quad > quads.count - samples ||
        (out_w != 256 && out_w != 512 && out_w != 1024)) {
        throw std::invalid_argument("Unsupported GPU recognizer surface/shape.");
    }
    const std::uint64_t needed = static_cast<std::uint64_t>(samples) * 3 * 48 * out_w * sizeof(float);
    if (out_tensor.size() < needed) {
        throw std::invalid_argument("GPU recognizer input buffer is too small.");
    }
    const RectifyPush push{
        img_w, img_h, privacy.count,
        first_quad, samples, out_w, normalize_labels ? 1 : 0,
    };
    const std::uint32_t groups_x = static_cast<std::uint32_t>((out_w * 48 + 127) / 128);
    const Context::DispatchStep step{&rectify_pipe_, {&bgra_pixels, &privacy.buffer, &quads.buffer, &out_tensor},
                                     to_bytes(push), groups_x, static_cast<std::uint32_t>(samples), 1, nullptr};
    if (batch) batch->preprocess(*ctx_, std::span(&step, 1));
    else ctx_->dispatch_batch_and_wait(std::span(&step, 1));
}

void OcrKernels::decode_argmax(const Buffer& probs, int samples, int steps, int classes,
                               std::vector<int>& out_ids,
                               std::vector<float>& out_scores) const {
    auto result = decode_argmax(probs, samples, steps, classes);
    out_ids = std::move(result.ids);
    out_scores = std::move(result.scores);
}

ArgmaxResult OcrKernels::decode_argmax(const Buffer& probs, int samples, int steps, int classes,
                                       std::size_t sample_stride, ArgmaxScratch* scratch) const {
    if (!probs.valid() || samples < 1 || samples > 32 || steps < 1 || steps > 1024 ||
        classes < 1 || classes > 32768) {
        throw std::invalid_argument("Unsupported GPU CTC argmax shape.");
    }
    const std::size_t row = static_cast<std::size_t>(steps) * static_cast<std::size_t>(classes);
    if (sample_stride == 0) sample_stride = row;
    // row <= 2^25, so the bounds below cannot overflow for a sane stride.
    if (sample_stride < row || sample_stride > (std::size_t{1} << 26) ||
        probs.size() < ((static_cast<std::size_t>(samples) - 1) * sample_stride + row) * sizeof(float)) {
        throw std::invalid_argument("GPU probability buffer is smaller than CTC shape.");
    }
    const std::size_t total_steps = static_cast<std::size_t>(samples) * static_cast<std::size_t>(steps);
    // A few KiB written once and read by the CPU: host-visible memory saves
    // three copy submissions per batch.
    ArgmaxScratch local;
    auto& [ids_buf, scores_buf, space_buf] = scratch ? *scratch : local;
    const auto bytes = total_steps * sizeof(float);
    for (auto* buffer : {&ids_buf, &scores_buf, &space_buf})
        if (buffer->size() < bytes) *buffer = ctx_->create_storage_buffer(bytes, true);

    const ArgmaxPush push{steps, classes, static_cast<int>(sample_stride)};
    const std::array<const Buffer*, 4> buffers{&probs, &ids_buf, &scores_buf, &space_buf};
    ctx_->dispatch_and_wait(argmax_pipe_, buffers, &push, sizeof(push),
                            static_cast<std::uint32_t>(steps), static_cast<std::uint32_t>(samples), 1);

    ArgmaxResult result;
    result.ids.resize(total_steps);
    result.scores.resize(total_steps);
    result.space_scores.resize(total_steps);
    ids_buf.download(result.ids.data(), total_steps * sizeof(int));
    scores_buf.download(result.scores.data(), total_steps * sizeof(float));
    space_buf.download(result.space_scores.data(), total_steps * sizeof(float));
    return result;
}

} // namespace okuread::gpu_ocr
