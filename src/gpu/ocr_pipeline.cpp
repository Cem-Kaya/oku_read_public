#include "ocr_pipeline.hpp"
#if defined(OKUREAD_USE_CPU)
#include "../cpu/model_pins.hpp"
#elif defined(OKUREAD_USE_ORT)
#include "../directml/model_pins.hpp"
#endif
#include "candidate_merge.hpp"
#include "recognition_words.hpp"
#include <okuread/display/geometry.hpp>
#include <okuread/ocr/artifacts.hpp>
#include <okuread/ocr/verified_file.hpp>
#include <okuread/prototype/orientation.hpp>
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cctype>
#include <deque>
#include <filesystem>
#include <limits>
#include <map>
#include <numeric>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <variant>

namespace okuread::gpu_ocr {
using namespace backend;
namespace {

double elapsed_ms(std::chrono::steady_clock::time_point start) {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
}

#ifndef OKUREAD_USE_ORT
bool is_valid_sha256_hex(std::string_view s) noexcept {
    if (s.size() != 64) return false;
    for (unsigned char c : s) {
        const bool ok = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
        if (!ok) return false;
    }
    return true;
}

// Strict recursive-descent JSON parser for manifest.json: enforces syntax,
// rejects duplicate object keys, trailing data, and type mismatches.
struct JsonValue {
    using Object = std::map<std::string, JsonValue>;
    using Array = std::vector<JsonValue>;
    std::variant<std::nullptr_t, bool, std::uint64_t, std::string, Array, Object> data{nullptr};
};

class StrictJsonParser {
public:
    explicit StrictJsonParser(std::string_view input) : s_(input) {}

    JsonValue parse() {
        skip_ws();
        JsonValue v = parse_value(0);
        skip_ws();
        if (pos_ != s_.size()) throw std::runtime_error("Trailing data in manifest JSON.");
        return v;
    }

private:
    static constexpr int kMaxDepth = 16;

    void skip_ws() noexcept {
        while (pos_ < s_.size() &&
               (s_[pos_] == ' ' || s_[pos_] == '\t' || s_[pos_] == '\r' || s_[pos_] == '\n')) {
            ++pos_;
        }
    }

    char peek() const {
        if (pos_ >= s_.size()) throw std::runtime_error("Unexpected end of manifest JSON.");
        return s_[pos_];
    }

    JsonValue parse_value(int depth) {
        if (depth > kMaxDepth) throw std::runtime_error("Manifest JSON exceeds nesting limit.");
        skip_ws();
        const char c = peek();
        if (c == '{') return parse_object(depth + 1);
        if (c == '[') return parse_array(depth + 1);
        if (c == '"') return JsonValue{parse_string()};
        if (c == 't' && s_.substr(pos_, 4) == "true") { pos_ += 4; return JsonValue{true}; }
        if (c == 'f' && s_.substr(pos_, 5) == "false") { pos_ += 5; return JsonValue{false}; }
        if (c == 'n' && s_.substr(pos_, 4) == "null") { pos_ += 4; return JsonValue{nullptr}; }
        if (c >= '0' && c <= '9') return JsonValue{parse_uint64()};
        throw std::runtime_error("Unsupported token in manifest JSON.");
    }

    JsonValue parse_object(int depth) {
        ++pos_; // '{'
        JsonValue::Object obj;
        skip_ws();
        if (peek() == '}') { ++pos_; return JsonValue{std::move(obj)}; }
        for (;;) {
            skip_ws();
            if (peek() != '"') throw std::runtime_error("Expected string key in manifest JSON object.");
            std::string key = parse_string();
            skip_ws();
            if (peek() != ':') throw std::runtime_error("Expected ':' in manifest JSON object.");
            ++pos_;
            JsonValue val = parse_value(depth);
            if (!obj.emplace(std::move(key), std::move(val)).second) {
                throw std::runtime_error("Duplicate key in manifest JSON object.");
            }
            skip_ws();
            const char sep = peek();
            if (sep == '}') { ++pos_; break; }
            if (sep != ',') throw std::runtime_error("Expected ',' or '}' in manifest JSON object.");
            ++pos_;
        }
        return JsonValue{std::move(obj)};
    }

    JsonValue parse_array(int depth) {
        ++pos_; // '['
        JsonValue::Array arr;
        skip_ws();
        if (peek() == ']') { ++pos_; return JsonValue{std::move(arr)}; }
        for (;;) {
            arr.push_back(parse_value(depth));
            skip_ws();
            const char sep = peek();
            if (sep == ']') { ++pos_; break; }
            if (sep != ',') throw std::runtime_error("Expected ',' or ']' in manifest JSON array.");
            ++pos_;
        }
        return JsonValue{std::move(arr)};
    }

    std::string parse_string() {
        ++pos_; // '"'
        std::string out;
        while (pos_ < s_.size()) {
            const unsigned char ch = static_cast<unsigned char>(s_[pos_++]);
            if (ch == '"') return out;
            if (ch < 0x20) throw std::runtime_error("Control character in manifest JSON string.");
            if (ch == '\\') {
                if (pos_ >= s_.size()) throw std::runtime_error("Unterminated escape in manifest JSON string.");
                const char esc = s_[pos_++];
                switch (esc) {
                case '"': case '\\': case '/': out.push_back(esc); break;
                case 'b': out.push_back('\b'); break;
                case 'f': out.push_back('\f'); break;
                case 'n': out.push_back('\n'); break;
                case 'r': out.push_back('\r'); break;
                case 't': out.push_back('\t'); break;
                default: throw std::runtime_error("Unsupported escape in manifest JSON string.");
                }
            } else {
                out.push_back(static_cast<char>(ch));
            }
        }
        throw std::runtime_error("Unterminated string in manifest JSON.");
    }

    std::uint64_t parse_uint64() {
        const std::size_t start = pos_;
        if (s_[pos_] == '0' && pos_ + 1 < s_.size() && std::isdigit(static_cast<unsigned char>(s_[pos_ + 1]))) {
            throw std::runtime_error("Leading zero in manifest JSON integer.");
        }
        std::uint64_t value = 0;
        while (pos_ < s_.size() && std::isdigit(static_cast<unsigned char>(s_[pos_]))) {
            const std::uint64_t d = static_cast<std::uint64_t>(s_[pos_++] - '0');
            if (value > (std::numeric_limits<std::uint64_t>::max() - d) / 10) {
                throw std::runtime_error("Integer overflow in manifest JSON.");
            }
            value = value * 10 + d;
        }
        if (pos_ == start) throw std::runtime_error("Expected integer in manifest JSON.");
        if (pos_ < s_.size() && (s_[pos_] == '.' || s_[pos_] == 'e' || s_[pos_] == 'E')) {
            throw std::runtime_error("Non-integer number in manifest JSON.");
        }
        return value;
    }

    std::string_view s_;
    std::size_t pos_{0};
};

struct ManifestEntry {
    std::string param_sha256;
    std::string bin_sha256;
    std::uint64_t param_bytes{};
    std::uint64_t bin_bytes{};
};

ManifestEntry extract_manifest_entry(const JsonValue::Object& root, std::string_view key) {
    const auto it = root.find(std::string(key));
    if (it == root.end() || !std::holds_alternative<JsonValue::Object>(it->second.data)) {
        throw std::runtime_error("Model manifest is missing object entry: " + std::string(key));
    }
    const auto& obj = std::get<JsonValue::Object>(it->second.data);
    auto get_str = [&](const char* name) -> std::string {
        const auto fit = obj.find(name);
        if (fit == obj.end() || !std::holds_alternative<std::string>(fit->second.data)) {
            throw std::runtime_error(std::string("Manifest entry missing string field: ") + name);
        }
        return std::get<std::string>(fit->second.data);
    };
    auto get_u64 = [&](const char* name) -> std::uint64_t {
        const auto fit = obj.find(name);
        if (fit == obj.end() || !std::holds_alternative<std::uint64_t>(fit->second.data)) {
            throw std::runtime_error(std::string("Manifest entry missing integer field: ") + name);
        }
        return std::get<std::uint64_t>(fit->second.data);
    };
    ManifestEntry entry;
    entry.param_sha256 = get_str("param_sha256");
    entry.bin_sha256 = get_str("bin_sha256");
    entry.param_bytes = get_u64("param_bytes");
    entry.bin_bytes = get_u64("bin_bytes");
    if (!is_valid_sha256_hex(entry.param_sha256) || !is_valid_sha256_hex(entry.bin_sha256) ||
        entry.param_bytes == 0 || entry.bin_bytes == 0) {
        throw std::runtime_error("Manifest entry has invalid digest or byte count: " + std::string(key));
    }
    return entry;
}

void validate_model_pins(const OcrPipelineConfig& config) {
    if (!config.allow_unpinned_models) {
        if (!is_valid_sha256_hex(config.det_param_sha256) ||
            !is_valid_sha256_hex(config.det_bin_sha256) ||
            !is_valid_sha256_hex(config.rec_param_sha256) ||
            !is_valid_sha256_hex(config.rec_bin_sha256) ||
            !is_valid_sha256_hex(config.dictionary_sha256)) {
            throw std::invalid_argument(
                "Model and dictionary SHA-256 digests are required (supply a manifest or explicit digests, "
                "or opt in with allow_unpinned_models for development).");
        }
    }
}

#endif
prototype::gpu::Quad to_shared_quad(const DetectQuad& src) noexcept {
    prototype::gpu::Quad q{};
    std::copy(src.xy.begin(), src.xy.end(), q.xy);
    q.score = src.score;
    q.validWidth = src.valid_width;
    q.componentRoot = src.component_root;
    return q;
}

DetectQuad to_device_quad(const prototype::gpu::Quad& src) noexcept {
    DetectQuad q{};
    std::copy(std::begin(src.xy), std::end(src.xy), q.xy.begin());
    q.score = src.score;
    q.valid_width = src.validWidth;
    q.component_root = src.componentRoot;
    q.stack_cells = prototype::gpu::StackCells(src);
    return q;
}

bool quad_overlaps_privacy(const prototype::gpu::Quad& q, std::span<const prototype::gpu::Region> privacy) noexcept {
    const auto box = prototype::bounds(q.xy);
    return std::any_of(privacy.begin(), privacy.end(), [&](const auto& mask) {
        return box.right > static_cast<float>(mask.x) && box.bottom > static_cast<float>(mask.y) &&
               box.left < static_cast<float>(mask.x + mask.width) && box.top < static_cast<float>(mask.y + mask.height);
    });
}

// Sort merged candidates deterministically using a strict total order on
// (top, left, index) and assign each distinct candidate its own 1-based line ID.
struct OrderedCandidate {
    prototype::Candidate candidate;
    unsigned line{};
    prototype::Box box{};
    float ox{}, oy{}, ux{1.0f}, uy{0.0f};
};

std::vector<OrderedCandidate> order_candidates_into_lines(const std::vector<prototype::Candidate>& merged) {
    struct Item {
        std::size_t index;
        prototype::Box box;
    };
    std::vector<Item> items;
    items.reserve(merged.size());
    for (std::size_t i = 0; i < merged.size(); ++i) {
        items.push_back({i, prototype::bounds(merged[i].quad.xy)});
    }
    std::sort(items.begin(), items.end(), [](const Item& a, const Item& b) {
        if (a.box.top != b.box.top) return a.box.top < b.box.top;
        if (a.box.left != b.box.left) return a.box.left < b.box.left;
        return a.index < b.index;
    });

    std::vector<OrderedCandidate> out;
    out.reserve(merged.size());
    for (std::size_t i = 0; i < items.size(); ++i) {
        const auto& q = merged[items[i].index].quad;
        const float w = std::max(1.0f, prototype::width(q));
        const float ux = (q.xy[2] - q.xy[0]) / w;
        const float uy = (q.xy[3] - q.xy[1]) / w;
        out.push_back({merged[items[i].index], static_cast<unsigned>(i + 1), items[i].box,
                       q.xy[0], q.xy[1], ux, uy});
    }
    return out;
}

bool touches_neighbor_candidate(const prototype::Box& wb, unsigned own_line,
                                std::span<const OrderedCandidate> ordered) noexcept {
    constexpr float margin = 4.0f;
    for (const auto& other : ordered) {
        if (other.line == own_line) continue;
        if (wb.right + margin >= other.box.left && other.box.right + margin >= wb.left &&
            wb.bottom + margin >= other.box.top && other.box.bottom + margin >= wb.top) {
            return true;
        }
    }
    return false;
}

std::string format_plain_reading_text(std::span<const prototype::Word> words) {
    std::string out;
    unsigned current_line = 0;
    bool has_line = false;
    for (const auto& w : words) {
        if (w.text.empty()) continue;
        if (has_line) {
            out.push_back(w.line != current_line ? '\n' : ' ');
        }
        out += w.text;
        current_line = w.line;
        has_line = true;
    }
    return out;
}

// Bounds of one submission. Batches are also limited by Pacer.
constexpr std::size_t kMaxDetectorBatch = 8;
constexpr std::size_t kMaxRecognizerBatch = 16;
constexpr double kSubmissionTargetMs = 150.0;
// CTC output is [width/8, 18710] floats per crop: 9.6 MB at width 1024.
constexpr std::uint64_t kMaxProbabilityBytes = 64ULL * 1024 * 1024;
#ifndef OKUREAD_USE_ORT
constexpr std::size_t kSlotAlignment = 256;

constexpr std::size_t align_slot(std::size_t bytes) noexcept {
    return (bytes + kSlotAlignment - 1) / kSlotAlignment * kSlotAlignment;
}

std::uint64_t handle_bits(const Buffer& buffer) noexcept {
    static_assert(sizeof(VkBuffer) == sizeof(std::uint64_t), "OkuRead's Vulkan backend is 64-bit only.");
    return reinterpret_cast<std::uint64_t>(buffer.handle());
}

#endif
// Grow-only scratch for one page. Freed with the page, so no pixels or
// tensors of a finished snapshot stay allocated.
void ensure(const Context& ctx, Buffer& buffer, std::size_t bytes) {
    if (buffer.valid() && buffer.size() >= bytes) return;
    buffer = Buffer{};
    buffer = ctx.create_storage_buffer(bytes);
}

void throw_if_cancelled(const std::function<bool()>& cancelled) {
    if (cancelled && cancelled()) throw OcrCancelled();
}

#ifndef OKUREAD_USE_ORT
ContextOptions context_options(const OcrPipelineConfig& config, const NcnnRuntime* runtime) {
    ContextOptions options;
    options.preference = config.inference_backend == InferenceBackend::vulkan_cpu
        ? DevicePreference::cpu_only : config.vulkan_preference;
    if (runtime) {
        const auto& h = runtime->handles();
        options.borrowed.instance = static_cast<VkInstance>(h.instance);
        options.borrowed.physical = static_cast<VkPhysicalDevice>(h.physical);
        options.borrowed.device = static_cast<VkDevice>(h.device);
        options.borrowed.queue = static_cast<VkQueue>(h.queue);
        options.borrowed.queue_family = h.queue_family;
    }
    return options;
}

// The ncnn CPU backend needs no shared device: its tensors live in CPU memory.
std::shared_ptr<NcnnRuntime> create_runtime(const OcrPipelineConfig& config) {
    if (config.inference_backend == InferenceBackend::cpu) return nullptr;
    const ContextOptions options = context_options(config, nullptr);
    auto runtime = std::make_shared<NcnnRuntime>(
        [&options](void* instance, std::span<void* const> candidates) -> void* {
            std::vector<VkPhysicalDevice> devices;
            devices.reserve(candidates.size());
            for (void* candidate : candidates) devices.push_back(static_cast<VkPhysicalDevice>(candidate));
            return Context::select_physical_device(static_cast<VkInstance>(instance), devices, options);
        });
    if (runtime->is_cpu() != (config.inference_backend == InferenceBackend::vulkan_cpu)) {
        throw NoDeviceError("No matching Vulkan device available for ncnn inference.");
    }
    return runtime;
}

std::uint64_t max_storage_range(const Context& ctx) {
    VkPhysicalDeviceProperties properties{};
    vkGetPhysicalDeviceProperties(ctx.physical_device(), &properties);
    return properties.limits.maxStorageBufferRange;
}

#endif
} // namespace

bool OcrPipeline::Pacer::allows(double units) const noexcept {
    // Unknown speed: one item, whose timing sizes the next submission.
    return ms_per_unit > 0.0 && units * ms_per_unit <= kSubmissionTargetMs;
}

void OcrPipeline::Pacer::observe(double units, double ms) noexcept {
    const double current = ms / std::max(units, 1.0);
    // Fixed costs inflate small batches, so accept faster readings at once.
    ms_per_unit = ms_per_unit <= 0.0 || current < ms_per_unit ? current : 0.5 * (ms_per_unit + current);
}

#ifdef OKUREAD_USE_CPU
OcrPipeline::OcrPipeline(const OcrPipelineConfig& config)
    : max_buffer_range_(1ULL << 30), ctx_(config.threads), kernels_(ctx_),
      detector_(ctx_, config.detector, cpu::kDetectorPin, true),
      recognizer_(ctx_, config.recognizer, cpu::kRecognizerPin, false),
      dictionary_(load_verified_dictionary(config.dictionary)) {}
#elif defined(OKUREAD_USE_DIRECTML)
OcrPipeline::OcrPipeline(const OcrPipelineConfig& config)
    : budget_mib_(config.budget_mib), max_buffer_range_(1ULL << 30), ctx_(Engine::supports_fp16), kernels_(ctx_),
      detector_(ctx_.device(), ctx_.queue(), config.detector, kDetectorPin, true),
      recognizer_(ctx_.device(), ctx_.queue(), config.recognizer, kRecognizerPin, false),
      dictionary_(load_verified_dictionary(config.dictionary)) {}

void OcrPipeline::prepare_screen(int width, int height) {
    // All regular tiles of a screen have the same padded size. Overflow
    // splits and larger batches are compiled lazily, without preloading pixels.
    const auto tile = tile_screen({width, height}, 2).front().scaled;
    detector_.prepare(1, tile.height, tile.width);
    recognizer_.prepare(1, 48, 256);
}

bool OcrPipeline::trim_to_budget() noexcept {
    const auto limit = std::uint64_t{budget_mib_} << 20;
    do {
        const auto used = ctx_.resident_bytes();
        if (used && used <= limit) return true;
    } while (Engine::evict_oldest(detector_, recognizer_));
    return false;
}

#else
void load_ncnn_manifest(const std::filesystem::path& manifest_path,
                        std::string_view det_key,
                        std::string_view rec_key,
                        OcrPipelineConfig& config,
                        std::string_view expected_manifest_sha256) {
    constexpr std::uint64_t kMaxManifestBytes = 1024ULL * 1024ULL;
    const auto file = read_verified(manifest_path, kMaxManifestBytes);
    if (!expected_manifest_sha256.empty()) {
        if (!is_valid_sha256_hex(expected_manifest_sha256) ||
            hex_digest(file.digest) != expected_manifest_sha256) {
            throw std::runtime_error("Verified ncnn manifest SHA-256 mismatch.");
        }
    }
    const std::string_view text(reinterpret_cast<const char*>(file.bytes.data()), file.bytes.size());
    StrictJsonParser parser(text);
    const JsonValue root_val = parser.parse();
    if (!std::holds_alternative<JsonValue::Object>(root_val.data)) {
        throw std::runtime_error("Model manifest root must be a JSON object.");
    }
    const auto& root = std::get<JsonValue::Object>(root_val.data);
    const auto det = extract_manifest_entry(root, det_key);
    const auto rec = extract_manifest_entry(root, rec_key);
    const auto base = manifest_path.parent_path();
    if (config.det_param.empty()) config.det_param = base / det_key / "model.ncnn.param";
    if (config.det_bin.empty()) config.det_bin = base / det_key / "model.ncnn.bin";
    if (config.rec_param.empty()) config.rec_param = base / rec_key / "model.ncnn.param";
    if (config.rec_bin.empty()) config.rec_bin = base / rec_key / "model.ncnn.bin";
    config.det_param_sha256 = det.param_sha256;
    config.det_bin_sha256 = det.bin_sha256;
    config.det_param_bytes = det.param_bytes;
    config.det_bin_bytes = det.bin_bytes;
    config.rec_param_sha256 = rec.param_sha256;
    config.rec_bin_sha256 = rec.bin_sha256;
    config.rec_param_bytes = rec.param_bytes;
    config.rec_bin_bytes = rec.bin_bytes;
}

OcrPipeline::OcrPipeline(const OcrPipelineConfig& config)
    : runtime_([&] { validate_model_pins(config); return create_runtime(config); }()),
      ctx_(context_options(config, runtime_.get())),
      kernels_(ctx_),
      detector_(config.det_param, config.det_bin,
                {config.inference_backend, config.fp16, config.cpu_threads,
                 config.det_param_sha256, config.det_bin_sha256,
                 config.det_param_bytes, config.det_bin_bytes, runtime_}),
      recognizer_(config.rec_param, config.rec_bin,
                  {config.inference_backend, config.fp16, config.cpu_threads,
                   config.rec_param_sha256, config.rec_bin_sha256,
                   config.rec_param_bytes, config.rec_bin_bytes, runtime_}),
      dictionary_(load_verified_dictionary(config.dictionary, config.dictionary_sha256)) {
    max_buffer_range_ = max_storage_range(ctx_);
}

#endif
// Everything one analyze call shares between its stages.
struct OcrPipeline::Page {
    const Buffer& pixels;
    int width{};
    int height{};
    int scale{};
    bool normalize_labels{};
    const std::function<bool()>& cancelled;
    PrivacyBuffer privacy;
    std::vector<prototype::gpu::Region> masks;
    std::vector<prototype::Candidate> candidates;
    OcrPageResult result;
};

namespace {

void check_page(int width, int height, int scale, std::uint64_t max_range) {
    if (width < 1 || height < 1 || width > 16384 || height > 16384 || (scale != 1 && scale != 2)) {
        throw std::invalid_argument("Invalid GPU OCR image dimensions or scale.");
    }
    if (static_cast<std::uint64_t>(width) * static_cast<std::uint64_t>(height) * 4u > max_range) {
        throw std::runtime_error("The screen is larger than this GPU's storage buffer limit.");
    }
}

} // namespace

OcrPageResult OcrPipeline::analyze_bgra(std::span<const std::uint8_t> bgra_pixels,
                                        int width, int height,
                                        std::span<const Rect> privacy,
                                        int scale,
                                        bool normalize_labels,
                                        const std::function<bool()>& cancelled) const {
    const auto t_total = std::chrono::steady_clock::now();
    check_page(width, height, scale, max_buffer_range_);
    const std::size_t expected_bytes = static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4u;
    if (bgra_pixels.size() < expected_bytes) {
        throw std::invalid_argument("BGRA pixel buffer is smaller than width*height*4.");
    }
    std::lock_guard lock(mutex_);
    throw_if_cancelled(cancelled);
    const auto t_upload = std::chrono::steady_clock::now();
    Buffer pixels = ctx_.create_storage_buffer(expected_bytes);
    pixels.upload(bgra_pixels.data(), expected_bytes);
    const double upload_ms = elapsed_ms(t_upload);

    auto result = analyze_locked(pixels, width, height, privacy, scale, normalize_labels, cancelled);
    result.timing.upload_ms = upload_ms;
    result.timing.total_ms = elapsed_ms(t_total);
    return result;
}

OcrPageResult OcrPipeline::analyze_buffer(const Buffer& bgra_pixels,
                                          int width, int height,
                                          std::span<const Rect> privacy,
                                          int scale,
                                          bool normalize_labels,
                                          const std::function<bool()>& cancelled) const {
    const auto t_total = std::chrono::steady_clock::now();
    check_page(width, height, scale, max_buffer_range_);
    if (!bgra_pixels.valid() || bgra_pixels.owner() != &ctx_) {
        throw std::invalid_argument("The BGRA buffer does not belong to this pipeline's GPU.");
    }
    if (bgra_pixels.size() < static_cast<std::uint64_t>(width) * static_cast<std::uint64_t>(height) * 4u) {
        throw std::invalid_argument("BGRA pixel buffer is smaller than width*height*4.");
    }
    std::lock_guard lock(mutex_);
    auto result = analyze_locked(bgra_pixels, width, height, privacy, scale, normalize_labels, cancelled);
    result.timing.total_ms = elapsed_ms(t_total);
    return result;
}

OcrPageResult OcrPipeline::analyze_locked(const Buffer& pixels, int width, int height,
                                          std::span<const Rect> privacy, int scale,
                                          bool normalize_labels,
                                          const std::function<bool()>& cancelled) const {
    throw_if_cancelled(cancelled);
#ifndef OKUREAD_USE_ORT
    // Pools may be reused within a page. Release their blocks on success,
    // cancellation and exceptions before the worker measures model residency.
    struct ReleaseScratch {
        InferenceEngine& detector;
        InferenceEngine& recognizer;
        ~ReleaseScratch() { detector.release_scratch(); recognizer.release_scratch(); }
    } release{detector_, recognizer_};
#endif
    Page page{pixels, width, height, scale, normalize_labels, cancelled,
              kernels_.upload_privacy(privacy), {}, {}, {}};
    page.masks.reserve(privacy.size());
    for (const auto& r : privacy) {
        page.masks.push_back({r.x, r.y, r.width, r.height});
    }
    detect(page);
    recognize(page);
    throw_if_cancelled(cancelled);
    // Color is advisory. Never confer replacement or flat-paper authority.
    // For a masked page skip the pass entirely so rounding a tilted box cannot
    // accidentally sample a protected pixel.
    if (privacy.empty()) {
        std::vector<Rect> boxes;
        std::vector<prototype::Word*> selected;
        for (auto& word : page.result.words) {
            if (word.needs_verification || word.from_curve ||
                std::abs(word.quad[3] - word.quad[1]) > 2 || boxes.size() == 65535) continue;
            const auto b = prototype::bounds(word.quad.data());
            if (!(b.left >= 0 && b.top >= 0 && b.right <= width && b.bottom <= height)) continue;
            const int x = static_cast<int>(std::ceil(b.left)), y = static_cast<int>(std::ceil(b.top));
            const int w = static_cast<int>(b.right) - x, h = static_cast<int>(b.bottom) - y;
            if (w < 4 || h < 4) continue;
            boxes.push_back({x, y, w, h});
            selected.push_back(&word);
        }
        const auto colors = kernels_.palettes(pixels, width, height, boxes);
        for (std::size_t i = 0; i < colors.size(); ++i) {
            if (!colors[i].valid()) continue;
            auto& dst = selected[i]->colors;
            for (int c = 0; c < 3; ++c) {
                dst.foreground[c] = (colors[i].ink >> (16 - c * 8)) & 255u;
                dst.background[c] = (colors[i].paper >> (16 - c * 8)) & 255u;
            }
            dst.valid = 1;
        }
    }
    return std::move(page.result);
}

void OcrPipeline::detect(Page& page) const {
    // Use the shared tile_screen layout (src/display/geometry.cpp), passing
    // tile.valid as the sampling ROI and tile.scaled as the padded tensor size.
    struct Tile {
        prototype::gpu::Region roi;
        int out_w{};
        int out_h{};
        int depth{};
        std::vector<DetectQuad> quads;
        std::optional<std::array<std::size_t, 2>> split; // overflow: read these instead, in order
    };
    auto& timing = page.result.timing;
    std::deque<Tile> tiles; // stable references while splits are appended
    for (const auto& tile : tile_screen({page.width, page.height}, static_cast<unsigned>(page.scale))) {
        tiles.push_back({{tile.valid.x, tile.valid.y, tile.valid.width, tile.valid.height},
                         tile.scaled.width, tile.scaled.height, 0, {}, {}});
    }
    const std::size_t roots = tiles.size();
    page.result.detector_tiles = static_cast<int>(roots);

    DetectScratch scratch;
#ifdef OKUREAD_USE_ORT
    Buffer input_batch, map_batch;
    const auto budget = ctx_.batch_budget(budget_mib_);
#else
    std::array<Buffer, kMaxDetectorBatch> inputs, maps;
#endif
    // Splits are appended while this runs, so they form later batches.
    for (std::size_t first = 0; first < tiles.size();) {
        std::size_t count = 0;
        double units = 0.0;
        while (first + count < tiles.size() && count < kMaxDetectorBatch) {
            const auto& tile = tiles[first + count];
#ifdef OKUREAD_USE_ORT
            if (tile.out_h != tiles[first].out_h || tile.out_w != tiles[first].out_w) break;
#endif
            const double next = units + static_cast<double>(tile.out_w) * tile.out_h;
            if (count > 0 && !detector_pace_.allows(next)) break;
            units = next;
            ++count;
        }

        throw_if_cancelled(page.cancelled);
        const auto t_pre = std::chrono::steady_clock::now();
#ifdef OKUREAD_USE_ORT
        count = Engine::batch_size(static_cast<int>(count), true, budget);
        const int w = tiles[first].out_w, h = tiles[first].out_h;
        const std::size_t map_bytes = sizeof(float) * static_cast<std::size_t>(w) * h;
        units = static_cast<double>(count) * w * h;
        // Compile outside the pacing sample. The page timer still includes
        // cold compilation, but it must not throttle later GPU submissions.
        detector_.prepare(static_cast<int>(count), h, w);
        throw_if_cancelled(page.cancelled);
        ensure(ctx_, input_batch, count * 3 * map_bytes);
        ensure(ctx_, map_batch, count * map_bytes);
#endif
        std::vector<DetectInput> dispatches;
        for (std::size_t i = 0; i < count; ++i) {
            const auto& tile = tiles[first + i];
#ifdef OKUREAD_USE_ORT
            dispatches.push_back({{tile.roi.x, tile.roi.y, tile.roi.width, tile.roi.height},
                                  page.scale, 1, w, h, &input_batch, i * 3 * map_bytes});
#else
            ensure(ctx_, inputs[i], static_cast<std::size_t>(3) * tile.out_w * tile.out_h * sizeof(float));
            dispatches.push_back({{tile.roi.x, tile.roi.y, tile.roi.width, tile.roi.height},
                                  page.scale, 1, tile.out_w, tile.out_h, &inputs[i]});
#endif
        }
        InferenceBatch batch;
        kernels_.normalize_detect_batch(page.pixels, page.width, page.height, page.privacy, dispatches, &batch);
        timing.det_pre_ms += elapsed_ms(t_pre);

        throw_if_cancelled(page.cancelled);
        const auto t_inf = std::chrono::steady_clock::now();
        std::vector<DetectPostJob> jobs(count);
#ifdef OKUREAD_USE_ORT
        detector_.run(input_batch.handle(), map_batch.handle(), static_cast<int>(count), h, w);
        for (std::size_t i = 0; i < count; ++i)
            jobs[i] = {&map_batch, w, h, w, h, i * map_bytes};
#else
        const GpuOutputSink sink = [&](std::size_t i, int h, int w) -> GpuTensor {
            const std::size_t bytes = align_slot(static_cast<std::size_t>(h) * static_cast<std::size_t>(w) * sizeof(float));
            ensure(ctx_, maps[i], bytes);
            jobs[i] = {&maps[i], w, h, tiles[first + i].out_w, tiles[first + i].out_h};
            return {handle_bits(maps[i]), 0, bytes};
        };
        if (runtime_) {
            std::vector<GpuInput> graphs;
            for (const auto& d : dispatches) {
                graphs.push_back({{handle_bits(*d.out_tensor), 0, static_cast<std::size_t>(d.out_tensor->size())}, d.out_h, d.out_w});
            }
            detector_.run_detector_gpu(graphs, sink);
        } else {
            for (std::size_t i = 0; i < count; ++i) {
                const auto& d = dispatches[i];
                std::vector<float> host(static_cast<std::size_t>(3) * d.out_w * d.out_h);
                inputs[i].download(host.data(), host.size() * sizeof(float));
                const DetectorOutput out = detector_.run_detector(host, d.out_h, d.out_w);
                (void)sink(i, out.height, out.width);
                maps[i].upload(out.map.data(), out.map.size() * sizeof(float));
            }
        }
#endif
        const double inference_ms = elapsed_ms(t_inf);
        timing.det_infer_ms += inference_ms;
        page.result.detector_calls += static_cast<int>(count);
        ++page.result.detector_batches;

        throw_if_cancelled(page.cancelled);
        const auto t_post = std::chrono::steady_clock::now();
        auto found = kernels_.detect_post_batch(jobs, prototype::gpu::detection_capacity, &scratch);
        batch.readback_complete();
        // Pace from submission through the actual readback fence, excluding
        // graph compilation. Individual stage timings are CPU intervals.
        detector_pace_.observe(units, elapsed_ms(t_inf));
        timing.det_post_ms += elapsed_ms(t_post);

        for (std::size_t i = 0; i < count; ++i) {
            auto& tile = tiles[first + i];
            if (found[i].status.invalid_probability != 0) {
                throw std::runtime_error("Detector produced non-finite or out-of-range probabilities.");
            }
            if (found[i].status.eligible <= prototype::gpu::detection_capacity) {
                tile.quads = std::move(found[i].quads);
                continue;
            }
            // Capacity overflow recovery matching Windows pipeline_detect.cpp.
            if (tile.depth >= 6 || (tile.roi.width <= 96 && tile.roi.height <= 96)) {
                throw std::length_error("Text density exceeds safe capacity; coverage is incomplete.");
            }
            const bool horizontal = tile.roi.width >= tile.roi.height;
            const int extent = horizontal ? tile.roi.width : tile.roi.height;
            const int half = (extent + 48 + 1) / 2;
            auto left = tile.roi;
            auto right = tile.roi;
            if (horizontal) {
                left.width = right.width = half;
                right.x += extent - half;
            } else {
                left.height = right.height = half;
                right.y += extent - half;
            }
            tile.split = std::array<std::size_t, 2>{tiles.size(), tiles.size() + 1};
            for (const auto& part : {left, right}) {
                const int pw = std::max(32, ((part.width + 31) / 32) * 32);
                const int ph = std::max(32, ((part.height + 31) / 32) * 32);
                tiles.push_back({part, pw, ph, tile.depth + 1, {}, {}});
            }
        }
        first += count;
    }

    // Merging depends on order: visit tiles in layout order with each split
    // tile replaced by its parts, exactly as one-at-a-time detection would.
    prototype::Index merge_index;
    const float qs = static_cast<float>(page.scale);
    std::deque<std::size_t> pending(roots);
    std::iota(pending.begin(), pending.end(), std::size_t{0});
    while (!pending.empty()) {
        const auto& tile = tiles[pending.front()];
        pending.pop_front();
        if (tile.split) {
            pending.insert(pending.begin(), tile.split->begin(), tile.split->end());
            continue;
        }
        for (const auto& device_quad : tile.quads) {
            prototype::gpu::Quad q = to_shared_quad(device_quad);
            const auto prov = prototype::tile_edge_provenance(q, tile.roi, page.width, page.height, page.scale);
            if (!prov.in_valid_roi) continue;

            for (int k = 0; k < 4; ++k) {
                q.xy[2 * k]     = std::clamp((q.xy[2 * k] + static_cast<float>(tile.roi.x)) / qs,
                                             0.0f, static_cast<float>(page.width));
                q.xy[2 * k + 1] = std::clamp((q.xy[2 * k + 1] + static_cast<float>(tile.roi.y)) / qs,
                                             0.0f, static_cast<float>(page.height));
            }
            const float qw = prototype::width(q);
            const float qh = prototype::height(q);
            if (qw < 2.0f || qh < 2.0f) continue;
            q.validWidth = std::max(1, static_cast<int>(std::ceil(48.0f * qw / std::max(qh, 1.0f))));
            if (quad_overlaps_privacy(q, page.masks)) continue;

            prototype::Candidate cand{};
            cand.quad = q;
            cand.edge = prov.edge;
            cand.clipped = prov.clipped;
            cand.cut = prov.cut;
            cand.tile_ends = prov.tile_ends;
            prototype::collect(page.candidates, merge_index, cand, /*join_seam_pieces=*/true);
        }
    }
}

void OcrPipeline::recognize(Page& page) const {
    auto& timing = page.result.timing;
    const auto ordered = order_candidates_into_lines(page.candidates);
    // Keep per-line axis basis for sorting words along their own baseline.
    std::vector<OrderedCandidate> line_meta = ordered;

    std::vector<prototype::Word> raw_words;
    prototype::Index word_index;

    // One recognizer input and, after read_crops, its decoded tokens.
    struct Crop {
        prototype::gpu::Quad quad;
        int width{};
        int steps{};
        std::vector<prototype::gpu::Token> tokens;
    };
    std::vector<Crop> crops;
    const auto add_crop = [&](const prototype::gpu::Quad& quad) {
        // Keep enough same-width work together to amortize graph submission.
        const int width = quad.validWidth <= 256 ? 256 : (quad.validWidth <= 512 ? 512 : 1024);
        crops.push_back({quad, width, 0, {}});
        return crops.size() - 1;
    };

    Buffer input_buf, probs_buf;
    ArgmaxScratch argmax_scratch;
#ifdef OKUREAD_USE_ORT
    const auto budget = ctx_.batch_budget(budget_mib_);
#endif
    // Reads crops[first..], grouped by input width.
    const auto read_crops = [&](std::size_t first) {
        std::vector<std::size_t> order(crops.size() - first);
        if (order.empty()) return;
        std::iota(order.begin(), order.end(), first);
        std::stable_sort(order.begin(), order.end(),
                         [&](std::size_t a, std::size_t b) { return crops[a].width < crops[b].width; });
        std::vector<DetectQuad> device_quads;
        device_quads.reserve(order.size());
        for (const auto i : order) device_quads.push_back(to_device_quad(crops[i].quad));
        throw_if_cancelled(page.cancelled);
        const auto t_quads = std::chrono::steady_clock::now();
        const QuadBuffer quads = kernels_.upload_quads(device_quads);
        timing.rec_pre_ms += elapsed_ms(t_quads);

        for (std::size_t begin = 0; begin < order.size();) {
            const int crop_w = crops[order[begin]].width;
            const std::uint64_t probability_bytes =
                static_cast<std::uint64_t>(crop_w / 8) * dictionary_.size() * sizeof(float);
            const std::size_t limit = std::clamp<std::size_t>(
                static_cast<std::size_t>(std::min(kMaxProbabilityBytes, max_buffer_range_) / probability_bytes),
                1, kMaxRecognizerBatch);
            std::size_t count = 1;
            while (count < limit && begin + count < order.size() && crops[order[begin + count]].width == crop_w &&
                   recognizer_pace_.allows(static_cast<double>(count + 1) * crop_w)) {
                ++count;
            }

            throw_if_cancelled(page.cancelled);
#ifdef OKUREAD_USE_ORT
            count = Engine::batch_size(static_cast<int>(count), false, budget);
            recognizer_.prepare(static_cast<int>(count), 48, crop_w);
            throw_if_cancelled(page.cancelled);
#endif
            const auto t_pre = std::chrono::steady_clock::now();
            const std::size_t crop_elems = static_cast<std::size_t>(3) * 48 * static_cast<std::size_t>(crop_w);
            const std::size_t crop_bytes = crop_elems * sizeof(float); // 576 * crop_w: slot-aligned
            ensure(ctx_, input_buf, count * crop_bytes);
            InferenceBatch batch;
            kernels_.rectify_batch(page.pixels, page.width, page.height, page.privacy, quads,
                                   static_cast<int>(begin), static_cast<int>(count), crop_w,
                                   page.normalize_labels, input_buf, &batch);
            timing.rec_pre_ms += elapsed_ms(t_pre);

            throw_if_cancelled(page.cancelled);
            const auto t_inf = std::chrono::steady_clock::now();
#ifdef OKUREAD_USE_ORT
            const int steps = crop_w / 8;
            const int classes = static_cast<int>(dictionary_.size());
            const auto slot_bytes = static_cast<std::size_t>(steps) * classes * sizeof(float);
            ensure(ctx_, probs_buf, count * slot_bytes);
            recognizer_.run(input_buf.handle(), probs_buf.handle(), static_cast<int>(count), 48, crop_w);
#else
            int steps = 0, classes = 0;
            std::size_t slot_bytes = 0;
            const GpuOutputSink sink = [&](std::size_t i, int h, int w) -> GpuTensor {
                if (i == 0) {
                    if (w != static_cast<int>(dictionary_.size())) {
                        throw std::runtime_error("Recognizer output class count does not match verified dictionary.");
                    }
                    steps = h;
                    classes = w;
                    slot_bytes = align_slot(static_cast<std::size_t>(h) * static_cast<std::size_t>(w) * sizeof(float));
                    if (count * slot_bytes > max_buffer_range_) {
                        throw std::runtime_error("Recognizer output exceeds this GPU's storage buffer limit.");
                    }
                    ensure(ctx_, probs_buf, count * slot_bytes);
                } else if (h != steps || w != classes) {
                    throw std::runtime_error("Recognizer output shape changed within a batch.");
                }
                return {handle_bits(probs_buf), i * slot_bytes, slot_bytes};
            };
            if (runtime_) {
                std::vector<GpuInput> graphs;
                graphs.reserve(count);
                for (std::size_t i = 0; i < count; ++i) {
                    graphs.push_back({{handle_bits(input_buf), i * crop_bytes, crop_bytes}, 48, crop_w});
                }
                recognizer_.run_recognizer_gpu(graphs, sink);
            } else {
                std::vector<float> host(count * crop_elems);
                input_buf.download(host.data(), host.size() * sizeof(float));
                for (std::size_t i = 0; i < count; ++i) {
                    const RecognizerOutput out =
                        recognizer_.run_recognizer(std::span<const float>(host).subspan(i * crop_elems, crop_elems), crop_w);
                    const GpuTensor slot = sink(i, out.steps, out.classes);
                    probs_buf.upload(out.probs.data(), out.probs.size() * sizeof(float), slot.offset);
                }
            }
#endif
            const double inference_ms = elapsed_ms(t_inf);
            timing.rec_infer_ms += inference_ms;
            page.result.recognizer_calls += static_cast<int>(count);
            ++page.result.recognizer_batches;

            throw_if_cancelled(page.cancelled);
            const auto t_post = std::chrono::steady_clock::now();
            const ArgmaxResult best = kernels_.decode_argmax(probs_buf, static_cast<int>(count), steps, classes,
                                                             slot_bytes / sizeof(float), &argmax_scratch);
            batch.readback_complete();
            recognizer_pace_.observe(static_cast<double>(count) * crop_w, elapsed_ms(t_inf));
            const std::size_t row = static_cast<std::size_t>(steps);
            for (std::size_t i = 0; i < count; ++i) {
                auto& crop = crops[order[begin + i]];
                const auto compact = OcrKernels::compact_tokens(
                    steps, classes,
                    std::span<const int>(best.ids).subspan(i * row, row),
                    std::span<const float>(best.scores).subspan(i * row, row),
                    std::span<const float>(best.space_scores).subspan(i * row, row),
                    crop.quad.validWidth, crop_w, /*recover_spaces=*/true);
                if (!compact.valid) {
                    throw std::runtime_error("OCR recognizer produced non-finite probabilities.");
                }
                crop.steps = steps;
                crop.tokens.reserve(compact.tokens.size());
                for (const auto& t : compact.tokens) {
                    crop.tokens.push_back({t.id, t.first, t.last, t.confidence});
                }
            }
            timing.rec_post_ms += elapsed_ms(t_post);
            begin += count;
        }
    };
    const auto decode = [&](std::size_t index, unsigned line, prototype::WindowCuts* cuts_out) {
        const auto t_post = std::chrono::steady_clock::now();
        const auto& crop = crops[index];
        const int active_steps = prototype::recognition_steps(crop.steps, crop.width, crop.quad.validWidth);
        auto words = prototype::decode_recognition_words(
            crop.quad, crop.tokens, active_steps, dictionary_, line, cuts_out);
        timing.rec_post_ms += elapsed_ms(t_post);
        return words;
    };

    // Plan every reading that does not depend on another one, so a whole page
    // is batched together. Only the upside-down check needs the first words.
    struct Window {
        std::size_t line{}; // index into ordered
        prototype::gpu::Quad quad;
        bool lone_glyph{};
        std::size_t primary{};
        // Lone glyph: the turned box, then its opposite. Otherwise the
        // opposite of a near-vertical crop.
        std::vector<std::size_t> turned;
        std::optional<std::size_t> inverted;
        std::vector<prototype::Word> words;
        prototype::WindowCuts cuts{};
    };
    std::vector<Window> planned;
    for (std::size_t oi = 0; oi < ordered.size(); ++oi) {
        for (const auto& split_quad : prototype::windows(ordered[oi].candidate.quad)) {
            // A lone upright letter shares its box shape with a turned label.
            const auto lone_glyph = prototype::lone_glyph_frame(split_quad);
            Window window;
            window.line = oi;
            window.quad = lone_glyph.value_or(split_quad);
            window.lone_glyph = lone_glyph.has_value();
            window.primary = add_crop(window.quad);
            if (lone_glyph) {
                window.turned.push_back(add_crop(split_quad));
                if (const auto opp = prototype::opposite_vertical(split_quad)) window.turned.push_back(add_crop(*opp));
            } else if (prototype::gpu::WholeWindow(window.quad)) {
                if (const auto opp = prototype::opposite_vertical(window.quad)) window.turned.push_back(add_crop(*opp));
            }
            planned.push_back(std::move(window));
        }
    }
    read_crops(0);

    const std::size_t retries = crops.size();
    for (auto& window : planned) {
        window.words = decode(window.primary, ordered[window.line].line, &window.cuts);
        if (!window.lone_glyph && window.turned.empty() && prototype::gpu::WholeWindow(window.quad) &&
            prototype::try_inverted(window.quad, window.words, /*upright_page=*/false)) {
            if (const auto rev = prototype::reversed_crop(window.quad)) window.inverted = add_crop(*rev);
        }
    }
    read_crops(retries);

    for (std::size_t next = 0; next < planned.size();) {
        const std::size_t oi = planned[next].line;
        const auto& entry = ordered[oi];
        std::vector<prototype::gpu::Quad> win_quads;
        std::vector<prototype::WindowCuts> win_cuts;
        std::vector<unsigned> win_parents;

        const bool from_cut_candidate = entry.candidate.clipped || entry.candidate.cut != 0;

        for (; next < planned.size() && planned[next].line == oi; ++next) {
            auto& window = planned[next];
            const prototype::gpu::Quad& wq = window.quad;
            auto& words = window.words;
            prototype::gpu::Quad active_quad = wq;

            // Directional rescue for near-vertical and inverted whole crops
            // (mirrors Windows opposite_vertical / try_inverted) so 90/180/270-degree
            // text does not publish upside-down garbage as verified.
            bool directional_rescued = false;
            const auto adopt = [&](const prototype::gpu::Quad& quad) {
                active_quad = quad;
                const float aw = std::max(1.0f, prototype::width(active_quad));
                line_meta[oi].ox = active_quad.xy[0];
                line_meta[oi].oy = active_quad.xy[1];
                line_meta[oi].ux = (active_quad.xy[2] - active_quad.xy[0]) / aw;
                line_meta[oi].uy = (active_quad.xy[3] - active_quad.xy[1]) / aw;
            };
            const auto read_again = [&](std::size_t crop, bool preferred(std::span<const prototype::Word>,
                                                                         std::span<const prototype::Word>)) {
                auto alt = decode(crop, entry.line, nullptr);
                if (!preferred(words, alt)) return;
                words = std::move(alt);
                adopt(crops[crop].quad);
                directional_rescued = true;
            };
            if (window.lone_glyph) adopt(wq);
            for (const std::size_t crop : window.turned) {
                read_again(crop, window.lone_glyph && !directional_rescued ? prototype::prefer_turned
                                                                          : prototype::prefer_opposite_vertical);
            }
            if (window.inverted) read_again(*window.inverted, prototype::prefer_inverted);

            // Guard against publishing steep-rotated or upside-down gibberish as verified.
            // Count ASCII letters, digits, AND non-ASCII UTF-8 codepoints (so valid
            // vertical numbers, Cyrillic, Turkish, and CJK are never penalized).
            const float aw = std::max(1.0f, prototype::width(active_quad));
            const float active_ux = (active_quad.xy[2] - active_quad.xy[0]) / aw;
            const bool steep_or_inverted = active_ux < 0.866f; // > 30 deg from upright L-to-R
            bool weak_rotated_line = false;
            if (steep_or_inverted && !directional_rescued) {
                double conf_sum = 0.0;
                std::size_t glyphs = 0;
                for (const auto& w : words) {
                    if (w.needs_verification || w.confidence < prototype::trial_policy::directional_word) {
                        weak_rotated_line = true;
                        break;
                    }
                    for (unsigned char c : w.text) {
                        if ((c & 0xC0u) == 0x80u) continue; // UTF-8 continuation byte
                        if (c >= 0x80u || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) {
                            ++glyphs;
                            conf_sum += w.confidence;
                        }
                    }
                }
                if (glyphs < 2 || (conf_sum / static_cast<double>(glyphs)) < prototype::trial_policy::directional_mean) {
                    weak_rotated_line = true;
                }
            }

            auto accept_word = [&](prototype::Word&& w) {
                // This path has no GPU ink-fit pass yet: stay
                // honest about drawing authority so oku_read_native_decoder
                // retains readable text without fabricating replacement boxes.
                w.geometry_valid = false;
                w.ink_fitted = false;
                w.independently_qualified_rectangle = false;
                w.colors.valid = 0;
                if (weak_rotated_line) {
                    w.needs_verification = true;
                }
                // Guard against unpruned tile-seam stray letters (until seam-window
                // re-detection is ported): mark a standalone narrow 1-2 char word
                // from a cut candidate that touches another line as needing
                // verification, without penalizing genuine short words ("is", "at")
                // inside a multi-word line.
                const bool standalone_seam_sliver =
                    from_cut_candidate && words.size() == 1 &&
                    prototype::width(active_quad) <= 2.0f * prototype::height(active_quad);
                if (standalone_seam_sliver && w.text.size() <= 2 &&
                    touches_neighbor_candidate(prototype::bounds(w.quad.data()), entry.line, ordered)) {
                    w.needs_verification = true;
                }
                if (!prototype::overlaps_privacy(w, page.masks)) {
                    prototype::collect_word(raw_words, word_index, std::move(w));
                }
            };

            // Insert any recovered cut word BEFORE the window's other words
            // so collect_word ordering matches Windows pipeline_recognize.cpp.
            win_quads.push_back(wq);
            win_cuts.push_back(std::move(window.cuts));
            win_parents.push_back(entry.line);
            if (win_quads.size() >= 2) {
                if (auto recovered = prototype::recover_cut_word(win_quads, win_cuts, win_parents, dictionary_)) {
                    accept_word(std::move(*recovered));
                }
            }
            for (auto& w : words) {
                accept_word(std::move(w));
            }
        }
    }

    // Drop any tombstoned fragments and sort deterministically by line ID, then
    // along each line's own reading axis (matching Windows pipeline_appearance.cpp).
    page.result.words.reserve(raw_words.size());
    for (auto& w : raw_words) {
        if (!w.text.empty()) page.result.words.push_back(std::move(w));
    }
    auto along_line = [&](const prototype::Word& w) -> float {
        if (w.line >= 1 && w.line <= line_meta.size()) {
            const auto& m = line_meta[w.line - 1];
            const float cx = 0.25f * (w.quad[0] + w.quad[2] + w.quad[4] + w.quad[6]);
            const float cy = 0.25f * (w.quad[1] + w.quad[3] + w.quad[5] + w.quad[7]);
            return (cx - m.ox) * m.ux + (cy - m.oy) * m.uy;
        }
        return prototype::bounds(w.quad.data()).left;
    };
    std::stable_sort(page.result.words.begin(), page.result.words.end(), [&](const prototype::Word& a, const prototype::Word& b) {
        if (a.line != b.line) return a.line < b.line;
        return along_line(a) < along_line(b);
    });

    page.result.reading_text = format_plain_reading_text(page.result.words);
}

} // namespace okuread::gpu_ocr
