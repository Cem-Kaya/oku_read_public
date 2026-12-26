#include "ocr_pipeline.hpp"
#if defined(OKUREAD_USE_CPU)
#include "../cpu/model_pins.hpp"
#elif defined(OKUREAD_USE_ORT)
#include "../directml/model_pins.hpp"
#endif
#include "candidate_merge.hpp"
#include "large_type.hpp"
#include "recognition_schedule.hpp"
#include "recognition_trials.hpp"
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

// An absent optional model needs no pin.
bool pinned(const NcnnModelFiles& files) noexcept {
    return files.param.empty() || (is_valid_sha256_hex(files.param_sha256) && is_valid_sha256_hex(files.bin_sha256));
}

void validate_model_pins(const OcrPipelineConfig& config) {
    if (!config.allow_unpinned_models) {
        if (!is_valid_sha256_hex(config.det_param_sha256) ||
            !is_valid_sha256_hex(config.det_bin_sha256) ||
            !is_valid_sha256_hex(config.rec_param_sha256) ||
            !is_valid_sha256_hex(config.rec_bin_sha256) ||
            !pinned(config.small_recognizer) || !pinned(config.tiny_detector) ||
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
// Input width of a row whose labels end at this column. DirectML compiles a
// graph for every shape, which costs more than blank columns.
int row_width([[maybe_unused]] int columns) noexcept {
#ifdef OKUREAD_USE_DIRECTML
    return prototype::gpu::pack_width;
#else
    return columns <= 256 ? 256 : columns <= 512 ? 512 : prototype::gpu::pack_width;
#endif
}

// The tiles of one pass over a page, and the least size of their detector
// tensors. White fills the rest of a tile.
struct TileGrid {
    std::vector<AxisTile> columns, rows;
    Size tensor;
};

// Every detector shape on DirectML needs a compiled graph with several hundred
// MiB. native_tiles may widen a tile by 32 pixels to end it between two labels,
// or use more and smaller ones, so give them all one size there. A new page
// then never waits for another graph.
Size detector_tensor([[maybe_unused]] Size page) {
#ifdef OKUREAD_USE_DIRECTML
    const auto side = [](int length) {
        const auto tiles = tile_axis(length);
        return tiles.size() < 2 ? tiles.front().padded : std::min(960, tiles.front().padded + 32);
    };
    return {side(page.width), side(page.height)};
#else
    return {};
#endif
}

// Tiles of a page at double scale. A large screen on DirectML reuses the graph
// for its own scale, with more tiles if they must be smaller.
TileGrid double_scale(Size page) {
    const Size enlarged{page.width * 2, page.height * 2};
#ifdef OKUREAD_USE_DIRECTML
    if (tile_axis(page.width).size() > 1 && tile_axis(page.height).size() > 1) {
        const auto tensor = detector_tensor(page);
        const auto tiles = [](int length, int side) {
            return tile_axis(length, (length - 48 + side - 49) / (side - 48));
        };
        return {tiles(enlarged.width, tensor.width), tiles(enlarged.height, tensor.height), tensor};
    }
#endif
    return {tile_axis(enlarged.width), tile_axis(enlarged.height), {}};
}

#ifdef OKUREAD_USE_DIRECTML
// Rows of a recognizer call. Fewer rows run in the graph for four too: blank
// rows cost less than compiling and keeping another graph.
constexpr int kRecognizerRows = 4;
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

std::unique_ptr<InferenceEngine> load_extra(const NcnnModelFiles& files, const OcrPipelineConfig& config,
                                            const std::shared_ptr<NcnnRuntime>& runtime) {
    if (files.param.empty()) return nullptr;
    return std::make_unique<InferenceEngine>(files.param, files.bin, vulkan::NcEngineOptions{
        config.inference_backend, config.fp16, config.cpu_threads, files.param_sha256, files.bin_sha256,
        files.param_bytes, files.bin_bytes, runtime});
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
      small_recognizer_(std::make_unique<Engine>(ctx_, config.small_recognizer, cpu::kSmallRecognizerPin, false)),
      tiny_detector_(std::make_unique<Engine>(ctx_, config.tiny_detector, cpu::kTinyDetectorPin, true)),
      dictionary_(load_verified_dictionary(config.dictionary)) {}
#elif defined(OKUREAD_USE_DIRECTML)
OcrPipeline::OcrPipeline(const OcrPipelineConfig& config)
    : budget_mib_(config.budget_mib), max_buffer_range_(1ULL << 30), ctx_(Engine::supports_fp16), kernels_(ctx_),
      detector_(ctx_.device(), ctx_.queue(), config.detector, kDetectorPin, true),
      recognizer_(ctx_.device(), ctx_.queue(), config.recognizer, kRecognizerPin, false),
      small_recognizer_(std::make_unique<Engine>(ctx_.device(), ctx_.queue(), config.small_recognizer,
                                                 kSmallRecognizerPin, false)),
      tiny_detector_(std::make_unique<Engine>(ctx_.device(), ctx_.queue(), config.tiny_detector, kTinyDetectorPin, true)),
      dictionary_(load_verified_dictionary(config.dictionary)) {}

void OcrPipeline::prepare_screen(int width, int height) {
    // Compile what an ordinary page of this screen needs. Other detector
    // shapes and larger batches wait for a page that asks for them.
    const auto tiles = tile_screen({width, height}, 2);
    Size tensor{tiles.front().scaled.width, tiles.front().scaled.height};
    if (tiles.size() >= 4) {
        const auto native = tile_screen({width, height}, 1).front().scaled;
        tiny_detector_->prepare(1, native.height, native.width);
        tensor = detector_tensor({width, height});
    }
    detector_.prepare(1, tensor.height, tensor.width);
    const int rows = Engine::batch_size(kRecognizerRows, false, budget_mib_);
    recognizer_.prepare(rows, 48, prototype::gpu::pack_width);
    small_recognizer_->prepare(rows, 48, prototype::gpu::pack_width);
}

bool OcrPipeline::trim_to_budget() noexcept {
    const auto limit = std::uint64_t{budget_mib_} << 20;
    do {
        const auto used = ctx_.resident_bytes();
        if (used && used <= limit) return true;
    } while (Engine::evict_oldest(std::array{&detector_, &recognizer_, small_recognizer_.get(), tiny_detector_.get()}));
    return false;
}

#else
void load_ncnn_manifest(const std::filesystem::path& manifest_path,
                        std::string_view det_key,
                        std::string_view rec_key,
                        OcrPipelineConfig& config,
                        std::string_view expected_manifest_sha256,
                        std::string_view small_rec_key,
                        std::string_view tiny_det_key) {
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
    const auto extra = [&](std::string_view key, NcnnModelFiles& files) {
        if (key.empty()) return;
        const auto entry = extract_manifest_entry(root, key);
        files = {base / key / "model.ncnn.param", base / key / "model.ncnn.bin",
                 entry.param_sha256, entry.bin_sha256, entry.param_bytes, entry.bin_bytes};
    };
    extra(small_rec_key, config.small_recognizer);
    extra(tiny_det_key, config.tiny_detector);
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
      small_recognizer_(load_extra(config.small_recognizer, config, runtime_)),
      tiny_detector_(load_extra(config.tiny_detector, config, runtime_)),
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
        const std::unique_ptr<InferenceEngine>& small;
        const std::unique_ptr<InferenceEngine>& tiny;
        ~ReleaseScratch() {
            detector.release_scratch();
            recognizer.release_scratch();
            if (small) small->release_scratch();
            if (tiny) tiny->release_scratch();
        }
    } release{detector_, recognizer_, small_recognizer_, tiny_detector_};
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
    // Color and ink height are advisory. Never confer replacement or
    // flat-paper authority. No sample may come from a protected pixel, so
    // skip a word within a pixel of a mask.
    std::vector<WordFrame> frames;
    std::vector<prototype::Word*> selected;
    for (auto& word : page.result.words) {
        if (word.needs_verification || word.from_curve || frames.size() == 65535) continue;
        const auto b = prototype::bounds(word.quad.data());
        if (std::ranges::any_of(page.masks, [&](const auto& mask) {
                return b.right + 1 > static_cast<float>(mask.x) && b.bottom + 1 > static_cast<float>(mask.y) &&
                       b.left - 1 < static_cast<float>(mask.x + mask.width) && b.top - 1 < static_cast<float>(mask.y + mask.height);
            })) continue;
        const auto frame = word_frame(word.quad);
        if (!frame.valid()) continue;
        frames.push_back(frame);
        selected.push_back(&word);
    }
    const auto inks = kernels_.measure_words(pixels, width, height, frames);
    for (std::size_t i = 0; i < inks.size(); ++i) {
        if (!inks[i].valid()) continue;
        auto& dst = selected[i]->colors;
        for (int c = 0; c < 3; ++c) {
            dst.foreground[c] = (inks[i].ink >> (16 - c * 8)) & 255u;
            dst.background[c] = (inks[i].paper >> (16 - c * 8)) & 255u;
        }
        dst.valid = 1;
        fit_height(selected[i]->quad, ink_rows(inks[i], frames[i].rows), frames[i].rows);
    }
    return std::move(page.result);
}

// One detector input: a tile of the page at scale / divisor, or a sheet with
// close-up patches of single labels.
struct OcrPipeline::Tile {
    prototype::gpu::Region roi;
    int scale{1}, divisor{1};
    int out_w{}, out_h{};
    int depth{};
    std::vector<prototype::large_type::Recheck> patches;
    // Results, in pixels of the tile.
    std::vector<DetectQuad> quads;
    std::vector<Rect> regions;
    std::optional<std::array<std::size_t, 2>> split; // overflow: read these instead, in order
};

// Runs count tiles of one batch, then hands their maps to post while the
// shared buffers still hold them. Returns how many tiles it read: tiles of one
// shape only on some backends, and never more than the pace of this GPU allows.
std::size_t OcrPipeline::read_tiles(Page& page, InferenceEngine& model, Pacer& pace, DetectorBuffers& buffers,
                                    std::span<Tile> tiles,
                                    const std::function<void(std::span<const DetectPostJob>)>& post) const {
    auto& timing = page.result.timing;
    std::size_t count = 0;
    double units = 0.0;
    while (count < tiles.size() && count < kMaxDetectorBatch) {
        const auto& tile = tiles[count];
#ifdef OKUREAD_USE_ORT
        if (tile.out_h != tiles[0].out_h || tile.out_w != tiles[0].out_w) break;
#endif
        const double next = units + static_cast<double>(tile.out_w) * tile.out_h;
        if (count > 0 && !pace.allows(next)) break;
        units = next;
        ++count;
    }

    throw_if_cancelled(page.cancelled);
    const auto t_pre = std::chrono::steady_clock::now();
#ifdef OKUREAD_USE_ORT
    count = InferenceEngine::batch_size(static_cast<int>(count), true, ctx_.batch_budget(budget_mib_));
    const int w = tiles[0].out_w, h = tiles[0].out_h;
    const std::size_t map_bytes = sizeof(float) * static_cast<std::size_t>(w) * h;
    units = static_cast<double>(count) * w * h;
    // Compile outside the pacing sample. The page timer still includes
    // cold compilation, but it must not throttle later GPU submissions.
    model.prepare(static_cast<int>(count), h, w);
    throw_if_cancelled(page.cancelled);
    ensure(ctx_, buffers.inputs[0], count * 3 * map_bytes);
    ensure(ctx_, buffers.maps[0], count * map_bytes);
#endif
    std::vector<DetectInput> dispatches, inputs;
    for (std::size_t i = 0; i < count; ++i) {
        const auto& tile = tiles[i];
        DetectInput whole{{tile.roi.x, tile.roi.y, tile.roi.width, tile.roi.height},
                          tile.scale, tile.divisor, tile.out_w, tile.out_h};
#ifdef OKUREAD_USE_ORT
        whole.out_tensor = &buffers.inputs[0];
        whole.tensor_offset = i * 3 * map_bytes;
#else
        ensure(ctx_, buffers.inputs[i], static_cast<std::size_t>(3) * tile.out_w * tile.out_h * sizeof(float));
        whole.out_tensor = &buffers.inputs[i];
#endif
        inputs.push_back(whole);
        if (tile.patches.empty()) {
            dispatches.push_back(whole);
            continue;
        }
        whole.outside = DetectInput::Outside::clear;
        dispatches.push_back(whole);
        for (const auto& patch : tile.patches) {
            const auto& from = patch.source;
            auto part = whole;
            part.roi = {from.x * tile.scale, from.y * tile.scale, from.width * tile.scale, from.height * tile.scale};
            part.out_w = patch.sheet.width;
            part.out_h = patch.sheet.height;
            part.tensor_w = tile.out_w;
            part.tensor_h = tile.out_h;
            part.x = patch.sheet.x;
            part.y = patch.sheet.y;
            part.outside = DetectInput::Outside::edge;
            dispatches.push_back(part);
        }
    }
    InferenceBatch batch;
    kernels_.normalize_detect_batch(page.pixels, page.width, page.height, page.privacy, dispatches, &batch);
    timing.det_pre_ms += elapsed_ms(t_pre);

    throw_if_cancelled(page.cancelled);
    const auto t_inf = std::chrono::steady_clock::now();
    std::vector<DetectPostJob> jobs(count);
#ifdef OKUREAD_USE_ORT
    model.run(buffers.inputs[0].handle(), buffers.maps[0].handle(), static_cast<int>(count), h, w);
    for (std::size_t i = 0; i < count; ++i)
        jobs[i] = {&buffers.maps[0], w, h, w, h, i * map_bytes};
#else
    const GpuOutputSink sink = [&](std::size_t i, int h, int w) -> GpuTensor {
        const std::size_t bytes = align_slot(static_cast<std::size_t>(h) * static_cast<std::size_t>(w) * sizeof(float));
        ensure(ctx_, buffers.maps[i], bytes);
        jobs[i] = {&buffers.maps[i], w, h, tiles[i].out_w, tiles[i].out_h};
        return {handle_bits(buffers.maps[i]), 0, bytes};
    };
    if (runtime_) {
        std::vector<GpuInput> graphs;
        for (const auto& d : inputs) {
            graphs.push_back({{handle_bits(*d.out_tensor), 0, static_cast<std::size_t>(d.out_tensor->size())}, d.out_h, d.out_w});
        }
        model.run_detector_gpu(graphs, sink);
    } else {
        for (std::size_t i = 0; i < count; ++i) {
            const auto& d = inputs[i];
            std::vector<float> host(static_cast<std::size_t>(3) * d.out_w * d.out_h);
            d.out_tensor->download(host.data(), host.size() * sizeof(float));
            const DetectorOutput out = model.run_detector(host, d.out_h, d.out_w);
            (void)sink(i, out.height, out.width);
            buffers.maps[i].upload(out.map.data(), out.map.size() * sizeof(float));
        }
    }
#endif
    timing.det_infer_ms += elapsed_ms(t_inf);
    ++page.result.detector_batches;

    throw_if_cancelled(page.cancelled);
    const auto t_post = std::chrono::steady_clock::now();
    post(jobs);
    batch.readback_complete();
    // Pace from submission through the actual readback fence, excluding
    // graph compilation. Individual stage timings are CPU intervals.
    pace.observe(units, elapsed_ms(t_inf));
    timing.det_post_ms += elapsed_ms(t_post);
    return count;
}

// Where the Tiny detector sees text, in source pixels. Empty when it cannot
// tell: the caller then reads the page at double scale.
std::vector<prototype::gpu::Region> OcrPipeline::propose(Page& page, DetectorBuffers& buffers) const {
    constexpr float threshold = 0.1f;
    constexpr int capacity = 8192;
    std::vector<Tile> tiles;
    for (const auto& tile : tile_screen({page.width, page.height}, 1)) {
        tiles.push_back({{tile.valid.x, tile.valid.y, tile.valid.width, tile.valid.height},
                         1, 1, tile.scaled.width, tile.scaled.height});
    }
    std::vector<prototype::gpu::Region> found;
    for (std::size_t first = 0; first < tiles.size();) {
        bool usable = true;
        first += read_tiles(page, *tiny_detector_, tiny_pace_, buffers, std::span(tiles).subspan(first),
            [&](std::span<const DetectPostJob> maps) {
                std::vector<DetectPostJob> jobs(maps.begin(), maps.end());
                for (std::size_t i = 0; i < jobs.size(); ++i) {
                    const auto& tile = tiles[first + i];
                    usable = usable && jobs[i].map_w == tile.out_w && jobs[i].map_h == tile.out_h;
                    jobs[i].source_w = tile.roi.width;
                    jobs[i].source_h = tile.roi.height;
                }
                if (!usable) return;
                const auto parts = kernels_.propose_batch(jobs, threshold, capacity, &buffers.scratch);
                for (std::size_t i = 0; i < parts.size(); ++i) {
                    usable = usable && !parts[i].overflow && !parts[i].invalid_probability;
                    const auto& roi = tiles[first + i].roi;
                    for (const auto& r : parts[i].boxes) found.push_back({roi.x + r.x, roi.y + r.y, r.width, r.height});
                }
            });
        if (!usable || found.size() > capacity) return {};
    }
    // The GPU emits regions in no fixed order.
    std::ranges::sort(found, {}, [](const auto& r) { return std::array{r.y, r.x, r.height, r.width}; });
    return found;
}

// Detects all tiles, reading a tile with too many lines in two halves. New
// tiles are appended. False: labels that Tiny found are missing at this scale,
// so the page needs a larger one.
bool OcrPipeline::read_layout(Page& page, DetectorBuffers& buffers, std::deque<Tile>& tiles,
                              prototype::large_type::NativeTrial* trial) const {
    const Size size{page.width, page.height};
    for (std::size_t first = 0; first < tiles.size();) {
        // Pages that fail the trial nearly always show it in their first tile.
        const std::size_t limit = trial && first == 0 ? 1 : kMaxDetectorBatch;
        std::vector<Tile> batch;
        for (std::size_t i = first; i < tiles.size() && batch.size() < limit; ++i) batch.push_back(std::move(tiles[i]));
        std::vector<DetectPostResult> found;
        const auto count = read_tiles(page, detector_, detector_pace_, buffers, batch,
            [&](std::span<const DetectPostJob> maps) {
                found = kernels_.detect_post_batch(maps, prototype::gpu::detection_capacity, &buffers.scratch);
            });
        for (std::size_t i = 0; i < batch.size(); ++i) tiles[first + i] = std::move(batch[i]);
        page.result.detector_calls += static_cast<int>(count);

        for (std::size_t i = 0; i < count; ++i) {
            auto& tile = tiles[first + i];
            if (found[i].status.invalid_probability != 0) {
                throw std::runtime_error("Detector produced non-finite or out-of-range probabilities.");
            }
            if (found[i].status.eligible <= prototype::gpu::detection_capacity) {
                tile.quads = std::move(found[i].quads);
                if (!trial || !tile.patches.empty()) continue;
                const float shrink = static_cast<float>(tile.divisor) / static_cast<float>(tile.scale);
                for (const auto& q : tile.quads) {
                    const auto box = prototype::bounds(q.xy.data());
                    const auto x = static_cast<float>(tile.roi.x), y = static_cast<float>(tile.roi.y);
                    trial->detected((box.left + x) * shrink, (box.top + y) * shrink,
                                    (box.right + x) * shrink, (box.bottom + y) * shrink);
                }
                if (!trial->holds_after(prototype::large_type::source_box({tile.roi, tile.scale, tile.divisor}), size)) return false;
                continue;
            }
            tile.split = std::array<std::size_t, 2>{tiles.size(), tiles.size() + 1};
            if (!tile.patches.empty()) {
                // Optional patches: read them in two halves, or keep what the page had.
                if (tile.patches.size() < 2) { tile.split.reset(); continue; }
                const auto middle = tile.patches.begin() + static_cast<std::ptrdiff_t>(tile.patches.size() / 2);
                Tile left = tile, right = tile;
                left.split.reset(); right.split.reset();
                left.patches.assign(tile.patches.begin(), middle);
                right.patches.assign(middle, tile.patches.end());
                tiles.push_back(std::move(left));
                tiles.push_back(std::move(right));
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
            for (const auto& part : {left, right}) {
#ifdef OKUREAD_USE_DIRECTML
                const int pw = tile.out_w, ph = tile.out_h; // the graph is ready
#else
                const int pw = std::max(32, ((part.width + 31) / 32) * 32);
                const int ph = std::max(32, ((part.height + 31) / 32) * 32);
#endif
                tiles.push_back({part, tile.scale, tile.divisor, pw, ph, tile.depth + 1});
            }
        }
        first += count;
    }
    return !trial || trial->holds();
}

void OcrPipeline::detect(Page& page) const {
    namespace large_type = prototype::large_type;
    const Size size{page.width, page.height};
    DetectorBuffers buffers;
    TileGrid regular{tile_axis(size.width * page.scale), tile_axis(size.height * page.scale), {}};
    // Most pages read as well at their own scale, with a quarter of the
    // pixels. Tiny shows where to expect text, so a page where that does not
    // hold is noticed and read at double scale instead. Same policy as with
    // TensorRT (pipeline_detect.cpp).
    std::vector<prototype::gpu::Region> components;
    std::optional<large_type::NativeGrid> native;
    if (tiny_detector_ && page.scale == 2 && regular.columns.size() * regular.rows.size() >= 4) {
        regular = double_scale(size);
        components = propose(page, buffers);
        native = large_type::trial_grid(components, size);
    }

    std::deque<Tile> tiles; // stable references while splits are appended
    std::size_t roots = 0;
    for (;;) {
        tiles.clear();
        std::optional<large_type::NativeTrial> trial;
        auto layout = regular;
        prototype::gpu::DetectorRegion grid{{}, page.scale, 1};
        if (native) {
            grid = {{}, native->scale(), native->divisor()};
            const Size scaled{grid.extent(size.width), grid.extent(size.height)};
            auto [columns, rows] = large_type::native_tiles(large_type::detector_boxes(components, grid), scaled);
            layout = {std::move(columns), std::move(rows), detector_tensor(scaled)};
            trial.emplace(components);
        }
        for (const auto& y : layout.rows)
            for (const auto& x : layout.columns)
                tiles.push_back({{x.origin, y.origin, x.valid, y.valid}, grid.scale, grid.divisor,
                                 std::max(layout.tensor.width, x.padded),
                                 std::max(layout.tensor.height, y.padded)});
        roots = tiles.size();
        page.result.detector_tiles = static_cast<int>(roots);
        if (read_layout(page, buffers, tiles, trial ? &*trial : nullptr)) {
            if (!trial) break;
            // Read the few labels without a detection once more, close up.
            const int w = tiles.front().out_w, h = tiles.front().out_h;
            std::deque<Tile> sheets;
            for (auto& patches : large_type::recheck_sheets(trial->missing(), size, w, h))
                sheets.push_back({{0, 0, w, h}, 2, 1, w, h, 0, std::move(patches)});
            if (sheets.empty()) break;
            (void)read_layout(page, buffers, sheets, nullptr);
            for (auto& sheet : sheets) {
                sheet.split.reset(); // the halves follow in this list
                tiles.push_back(std::move(sheet));
            }
            break;
        }
        // Large type can still hold at the page's own scale.
        native = native->shrunk ? large_type::trial_grid(components, size, false) : std::nullopt;
    }

    // Merging depends on order: visit tiles in layout order with each split
    // tile replaced by its parts, exactly as one-at-a-time detection would.
    prototype::Index merge_index;
    std::deque<std::size_t> pending(roots);
    std::iota(pending.begin(), pending.end(), std::size_t{0});
    for (std::size_t i = roots; i < tiles.size(); ++i)
        if (!tiles[i].patches.empty()) pending.push_back(i);
    while (!pending.empty()) {
        const auto& tile = tiles[pending.front()];
        pending.pop_front();
        if (tile.split) {
            pending.insert(pending.begin(), tile.split->begin(), tile.split->end());
            continue;
        }
        const float qs = static_cast<float>(tile.scale) / static_cast<float>(tile.divisor);
        for (const auto& device_quad : tile.quads) {
            prototype::gpu::Quad q = to_shared_quad(device_quad);
            prototype::TileObservationProvenance prov;
            float dx = static_cast<float>(tile.roi.x), dy = static_cast<float>(tile.roi.y);
            if (tile.patches.empty()) {
                prov = prototype::tile_edge_provenance(q, tile.roi, page.width, page.height, tile.scale, tile.divisor);
                if (!prov.in_valid_roi) continue;
            } else {
                // A patch owns only what is centred on its own label.
                const auto box = prototype::bounds(q.xy);
                const float cx = (box.left + box.right) / 2, cy = (box.top + box.bottom) / 2;
                const auto within = [](const prototype::gpu::Region& r, float x, float y) {
                    return x >= static_cast<float>(r.x) && y >= static_cast<float>(r.y) &&
                           x < static_cast<float>(r.x + r.width) && y < static_cast<float>(r.y + r.height);
                };
                const auto patch = std::ranges::find_if(tile.patches, [&](const auto& p) {
                    return within(p.sheet, cx, cy) &&
                           within(p.core, (cx - static_cast<float>(p.sheet.x)) / qs + static_cast<float>(p.source.x),
                                  (cy - static_cast<float>(p.sheet.y)) / qs + static_cast<float>(p.source.y));
                });
                if (patch == tile.patches.end()) continue;
                dx = qs * static_cast<float>(patch->source.x) - static_cast<float>(patch->sheet.x);
                dy = qs * static_cast<float>(patch->source.y) - static_cast<float>(patch->sheet.y);
            }
            for (int k = 0; k < 4; ++k) {
                q.xy[2 * k]     = std::clamp((q.xy[2 * k] + dx) / qs, 0.0f, static_cast<float>(page.width));
                q.xy[2 * k + 1] = std::clamp((q.xy[2 * k + 1] + dy) / qs, 0.0f, static_cast<float>(page.height));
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

    // One label and, after read_crops, its decoded tokens.
    struct Crop {
        prototype::gpu::Quad quad; // gives every word its place on screen
        prototype::gpu::Quad view; // what the recognizer sees, often a little tighter
        bool repeat{};             // an earlier crop, read in another direction
        int steps{};               // recognizer steps that belong to this label
        float weakest_blank{1.0f};
        std::vector<prototype::gpu::Token> tokens;
    };
    std::vector<Crop> crops;
    const auto add_crop = [&](const prototype::gpu::Quad& quad, bool repeat = false) {
        crops.push_back({quad, quad, repeat, 0, 1.0f, {}});
        return crops.size() - 1;
    };

    Buffer input_buf, probs_buf;
    ArgmaxScratch argmax_scratch;
    // One input row: a single label or several with gaps between them.
    struct Row {
        std::size_t first{}, count{}; // records of its labels
        int width{};
    };
    // Reads the planned rows and stores the tokens of every label in them.
    // Call slots index into order, and order into crops.
    const auto read_rows = [&](InferenceEngine& model, Pacer& pace, std::span<const std::size_t> order,
                               std::span<const prototype::RecognizerCall> calls) {
        std::vector<Row> rows;
        for (const auto& call : calls) {
            for (int r = 0; r < call.layout.rows; ++r) {
                const int first = call.layout.rowFirst[r], last = call.layout.rowFirst[r + 1];
                const auto& end = call.layout.slot[last - 1];
                rows.push_back({call.first + static_cast<std::size_t>(first), static_cast<std::size_t>(last - first),
                                row_width(end.offset + end.width)});
            }
        }
        if (rows.empty()) return;
        std::stable_sort(rows.begin(), rows.end(), [](const Row& a, const Row& b) { return a.width < b.width; });
        std::vector<DetectQuad> device_quads;
        std::vector<std::size_t> sources;
        for (const auto& call : calls) {
            for (int s = 0; s < call.layout.slots; ++s) {
                const auto& slot = call.layout.slot[s];
                sources.push_back(order[static_cast<std::size_t>(slot.crop)]);
                device_quads.push_back(to_device_quad(crops[sources.back()].view));
                device_quads.back().column = slot.offset;
            }
        }
        for (std::size_t r = 0; r < rows.size(); ++r) {
            device_quads[r].row_first = static_cast<int>(rows[r].first);
            device_quads[r].row_slots = static_cast<int>(rows[r].count);
        }
        throw_if_cancelled(page.cancelled);
        const auto t_quads = std::chrono::steady_clock::now();
        const QuadBuffer quads = kernels_.upload_quads(device_quads);
        timing.rec_pre_ms += elapsed_ms(t_quads);

        for (std::size_t begin = 0; begin < rows.size();) {
            const int row_w = rows[begin].width;
            const std::uint64_t probability_bytes =
                static_cast<std::uint64_t>(row_w / 8) * dictionary_.size() * sizeof(float);
            const std::size_t limit = std::clamp<std::size_t>(
                static_cast<std::size_t>(std::min(kMaxProbabilityBytes, max_buffer_range_) / probability_bytes),
                1, kMaxRecognizerBatch);
            std::size_t count = 1;
            while (count < limit && begin + count < rows.size() && rows[begin + count].width == row_w &&
                   pace.allows(static_cast<double>(count + 1) * row_w)) {
                ++count;
            }
            int batch_rows = static_cast<int>(count);
#ifdef OKUREAD_USE_DIRECTML
            // A GPU of unknown speed starts with a full call. A slow one reads
            // row by row, so that it can still draw the desktop.
            batch_rows = Engine::batch_size(kRecognizerRows, false, ctx_.batch_budget(budget_mib_));
            if (pace.known() && !pace.allows(static_cast<double>(batch_rows) * row_w)) batch_rows = 1;
            count = std::min(static_cast<std::size_t>(batch_rows), rows.size() - begin);
#elif defined(OKUREAD_USE_CPU)
            batch_rows = Engine::batch_size(batch_rows, false, 0);
            count = static_cast<std::size_t>(batch_rows);
#endif

            throw_if_cancelled(page.cancelled);
#ifdef OKUREAD_USE_ORT
            model.prepare(batch_rows, 48, row_w);
            throw_if_cancelled(page.cancelled);
#endif
            const auto t_pre = std::chrono::steady_clock::now();
            const std::size_t row_elems = static_cast<std::size_t>(3) * 48 * static_cast<std::size_t>(row_w);
            const std::size_t row_bytes = row_elems * sizeof(float); // 576 * row_w: slot-aligned
            ensure(ctx_, input_buf, static_cast<std::size_t>(batch_rows) * row_bytes);
            InferenceBatch batch;
            kernels_.rectify_batch(page.pixels, page.width, page.height, page.privacy, quads,
                                   static_cast<int>(begin), static_cast<int>(count), row_w,
                                   page.normalize_labels, input_buf, &batch);
            timing.rec_pre_ms += elapsed_ms(t_pre);

            throw_if_cancelled(page.cancelled);
            const auto t_inf = std::chrono::steady_clock::now();
#ifdef OKUREAD_USE_ORT
            constexpr bool logits = false;
            const int steps = row_w / 8;
            const int classes = static_cast<int>(dictionary_.size());
            const auto slot_bytes = static_cast<std::size_t>(steps) * classes * sizeof(float);
            ensure(ctx_, probs_buf, static_cast<std::size_t>(batch_rows) * slot_bytes);
            model.run(input_buf.handle(), probs_buf.handle(), batch_rows, 48, row_w);
#else
            const bool logits = model.returns_logits();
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
                    graphs.push_back({{handle_bits(input_buf), i * row_bytes, row_bytes}, 48, row_w});
                }
                model.run_recognizer_gpu(graphs, sink);
            } else {
                std::vector<float> host(count * row_elems);
                input_buf.download(host.data(), host.size() * sizeof(float));
                for (std::size_t i = 0; i < count; ++i) {
                    const RecognizerOutput out =
                        model.run_recognizer(std::span<const float>(host).subspan(i * row_elems, row_elems), row_w);
                    const GpuTensor slot = sink(i, out.steps, out.classes);
                    probs_buf.upload(out.probs.data(), out.probs.size() * sizeof(float), slot.offset);
                }
            }
            if (steps != row_w / 8) throw std::runtime_error("Recognizer output has an unexpected step count.");
#endif
            const double inference_ms = elapsed_ms(t_inf);
            timing.rec_infer_ms += inference_ms;
            page.result.recognizer_calls += static_cast<int>(count);
            ++page.result.recognizer_batches;

            throw_if_cancelled(page.cancelled);
            const auto t_post = std::chrono::steady_clock::now();
            const ArgmaxResult best = kernels_.decode_argmax(probs_buf, static_cast<int>(count), steps, classes,
                                                             slot_bytes / sizeof(float), &argmax_scratch, logits);
            batch.readback_complete();
            pace.observe(static_cast<double>(batch_rows) * row_w, elapsed_ms(t_inf));
            for (std::size_t i = 0; i < count; ++i) {
                const auto& row = rows[begin + i];
                for (std::size_t s = row.first; s < row.first + row.count; ++s) {
                    auto& crop = crops[sources[s]];
                    // Columns are multiples of eight, one step each. Decode
                    // just the steps that this label can reach.
                    const int column = device_quads[s].column / 8;
                    crop.steps = std::min(steps - column, prototype::packed_crop_width(crop.view.validWidth) / 8 +
                                                          (crop.view.validWidth % 8 != 0));
                    const auto from = i * static_cast<std::size_t>(steps) + static_cast<std::size_t>(column);
                    const auto length = static_cast<std::size_t>(crop.steps);
                    const auto compact = OcrKernels::compact_tokens(
                        crop.steps, classes,
                        std::span<const int>(best.ids).subspan(from, length),
                        std::span<const float>(best.scores).subspan(from, length),
                        std::span<const float>(best.space_scores).subspan(from, length),
                        crop.steps * 8, crop.steps * 8, /*recover_spaces=*/true);
                    if (!compact.valid) {
                        throw std::runtime_error("OCR recognizer produced non-finite probabilities.");
                    }
                    crop.weakest_blank = compact.weakest_blank;
                    crop.tokens.clear();
                    crop.tokens.reserve(compact.tokens.size());
                    for (const auto& t : compact.tokens) {
                        crop.tokens.push_back({t.id, t.first, t.last, t.confidence});
                    }
                }
            }
            timing.rec_post_ms += elapsed_ms(t_post);
            begin += count;
        }
    };
    const auto decode = [&](std::size_t index, unsigned line, prototype::WindowCuts* cuts_out) {
        const auto t_post = std::chrono::steady_clock::now();
        const auto& crop = crops[index];
        auto words = prototype::decode_recognition_words(
            crop.quad, crop.tokens, crop.steps, dictionary_, line, cuts_out);
        timing.rec_post_ms += elapsed_ms(t_post);
        return words;
    };
    // Whether the Small model's reading needs a second one by Medium. Same
    // evidence as the TensorRT worker, with a stricter mean confidence: one
    // more row costs little here, and it restores some very small text.
    const auto doubtful = [&](std::size_t index) {
        const auto& crop = crops[index];
        const auto n = static_cast<int>(crop.tokens.size());
        if (crop.repeat && n < 2) return false; // one letter in another direction decides nothing
        if (n == 0) return crop.view.validWidth < prototype::blank_veto_min_width ||
                           crop.weakest_blank < prototype::blank_veto_threshold;
        prototype::WindowCuts cuts;
        const auto words = decode(index, 0, &cuts);
        float minimum = 1.0f, mean = 0.0f;
        for (const auto& token : crop.tokens) {
            minimum = std::min(minimum, token.confidence);
            mean += token.confidence / static_cast<float>(n);
        }
        return cuts.weak || minimum < 0.5f || mean < 0.97f ||
               static_cast<float>(n) * 48.0f / static_cast<float>(std::max(1, crop.view.validWidth)) < 0.12f ||
               std::any_of(words.begin(), words.end(), [](const prototype::Word& w) {
                   return w.confidence < minimum_reading_confidence; });
    };
    // Reads crops[first..]. Text of up to 48 pixels goes to the Small model,
    // and to Medium only when that reading is in doubt. A trial only counts
    // when Medium confirms it, so it goes there at once.
    const auto read_crops = [&](std::size_t first, bool trial) {
        std::vector<prototype::gpu::Quad> run;
        for (std::size_t i = first; i < crops.size(); ++i) run.push_back(crops[i].quad);
        const bool squares = small_recognizer_ && prototype::square_label_group(run);
        std::vector<std::size_t> small, medium;
        for (std::size_t i = first; i < crops.size(); ++i) {
            auto& crop = crops[i];
            if (small_recognizer_) {
                if (squares && prototype::square_label(crop.quad)) crop.view = prototype::sample_square_label(crop.quad, false);
                else prototype::sample_short_label(crop.view);
            }
            const bool easy = small_recognizer_ && !trial && prototype::small_recognition_crop(crop.quad);
            (easy ? small : medium).push_back(i);
        }
#ifdef OKUREAD_USE_DIRECTML
        // Medium reads this few in one call, so a call to Small first saves
        // nothing.
        if (!squares && small.size() + medium.size() <= std::size_t{kRecognizerRows}) {
            medium.insert(medium.begin(), small.begin(), small.end());
            small.clear();
        }
#endif
        std::vector<int> widths;
        const auto measure = [&](std::span<const std::size_t> order) {
            widths.clear();
            for (const auto i : order) widths.push_back(crops[i].view.validWidth);
        };
        const auto plan = [&](int gap, int row_columns, std::size_t alone) {
            return prototype::plan_recognizer_calls(widths, 0, widths.size(), true, gap, prototype::gpu::recognition_batch,
                                                    prototype::gpu::pack_width, 0, row_columns, alone);
        };
        std::vector<std::pair<std::size_t, char>> glyphs; // lone square labels that Small read with doubt
        const std::size_t direct = medium.size();
        if (!small.empty()) {
            measure(small);
            const bool dense = small.size() >= prototype::dense_run_minimum;
            const auto labels = prototype::label_packing(widths);
            read_rows(*small_recognizer_, small_pace_, small,
                      plan(labels.columns ? labels.gap : prototype::PackPolicy::regular_gap,
                           labels.columns ? labels.columns : prototype::gpu::pack_width,
                           dense || labels.columns ? std::dynamic_extent : 0));
            for (const auto i : small) {
                if (!doubtful(i)) continue;
                medium.push_back(i);
                if (!squares || !prototype::square_label(crops[i].quad)) continue;
                const auto words = decode(i, 0, nullptr);
                if (words.size() == 1 && words[0].text.size() == 1 && words[0].confidence < minimum_reading_confidence)
                    glyphs.emplace_back(i, words[0].text[0]);
                crops[i].view = prototype::sample_square_label(crops[i].quad, true);
            }
        }
        if (medium.empty()) return;
        // Narrow second readings share rows. The rest keep a row each: a
        // neighbour can cost a long line a letter.
        const auto shares = [&](std::size_t i) {
            const auto& q = crops[i].view;
            return q.validWidth > 0 && q.validWidth <= 320 && prototype::gpu::WholeWindow(q);
        };
        std::rotate(medium.begin(), medium.begin() + static_cast<std::ptrdiff_t>(direct), medium.end());
        const auto retried = medium.end() - static_cast<std::ptrdiff_t>(direct);
        const auto alone = std::stable_partition(medium.begin(), retried, shares);
        std::stable_sort(medium.begin(), alone, [&](std::size_t a, std::size_t b) {
            return crops[a].view.validWidth < crops[b].view.validWidth; });
        measure(medium);
        read_rows(recognizer_, recognizer_pace_, medium,
                  plan(48, prototype::gpu::pack_width, static_cast<std::size_t>(alone - medium.begin())));
        for (const auto& [i, glyph] : glyphs) {
            if (prototype::conflicting_glyph(glyph, decode(i, 0, nullptr))) crops[i].tokens.clear();
        }
    };

    // Read every window and its other possible directions together. Only the
    // trials below need the first words.
    std::vector<std::size_t> lines;  // index into ordered, per window
    std::vector<std::size_t> turned; // window, per repeated crop
    std::vector<prototype::gpu::Quad> frames; // reading direction of each window
    for (std::size_t oi = 0; oi < ordered.size(); ++oi) {
        for (const auto& quad : prototype::windows(ordered[oi].candidate.quad)) {
            lines.push_back(oi);
            // A lone upright letter shares its box shape with a turned label.
            frames.push_back(prototype::lone_glyph_frame(quad).value_or(quad));
            add_crop(frames.back());
        }
    }
    const std::size_t windows = lines.size();
    for (std::size_t oi = 0, i = 0; oi < ordered.size(); ++oi) {
        for (const auto& quad : prototype::windows(ordered[oi].candidate.quad)) {
            const auto also_read = [&](const prototype::gpu::Quad& frame) {
                turned.push_back(i);
                add_crop(frame, true);
            };
            if (prototype::lone_glyph_frame(quad)) also_read(quad);
            if (const auto opposite = prototype::opposite_vertical(quad)) also_read(*opposite);
            ++i;
        }
    }
    read_crops(0, false);

    std::vector<std::vector<prototype::Word>> readings(windows);
    std::vector<prototype::WindowCuts> cuts(windows);
    std::vector<char> redirected(windows); // read better in another direction
    const auto adopt = [&](std::size_t i, const prototype::gpu::Quad& quad) {
        frames[i] = quad;
        const float w = std::max(1.0f, prototype::width(quad));
        auto& line = line_meta[lines[i]];
        line.ox = quad.xy[0];
        line.oy = quad.xy[1];
        line.ux = (quad.xy[2] - quad.xy[0]) / w;
        line.uy = (quad.xy[3] - quad.xy[1]) / w;
    };
    for (std::size_t i = 0; i < windows; ++i) readings[i] = decode(i, ordered[lines[i]].line, &cuts[i]);
    for (const auto i : turned) adopt(i, frames[i]);
    prototype::RecognitionTrials::Hints column_hints;
    for (std::size_t k = 0; k < turned.size(); ++k) {
        const std::size_t i = turned[k];
        const auto& frame = crops[windows + k].quad;
        auto words = decode(windows + k, ordered[lines[i]].line, nullptr);
        // Even a reading that is too weak to use can break a tie between two
        // strong samples of a column of upright letters.
        if (prototype::stack_frame(frames[i])) {
            const auto& top_down = frame.xy[3] > frame.xy[1] ? words : readings[i];
            if (auto hint = prototype::stack_hint(top_down); hint.size() >= prototype::trial_policy::minimum_cells)
                column_hints.emplace(i, std::move(hint));
        }
        const bool upright = orientation::near_horizontal_right(frames[i].xy);
        if (!(upright ? prototype::prefer_turned(readings[i], words) : prototype::prefer_opposite_vertical(readings[i], words))) continue;
        readings[i] = std::move(words);
        adopt(i, frame);
        redirected[i] = 1;
    }

    // Letter-spaced capitals, stacked columns, upside-down lines and long
    // captions can get one more reading, on the same evidence as with TensorRT.
    auto trials = prototype::RecognitionTrials::prepare(frames, readings, column_hints, frames.size() + 256,
        [&](std::size_t i) {
            const auto& candidate = ordered[lines[i]].candidate;
            return !candidate.clipped && candidate.cut == 0;
        });
    if (!trials.samples().empty()) {
        const std::size_t extra = crops.size();
        for (const auto& sample : trials.samples()) add_crop(sample.frame);
        read_crops(extra, true);
        for (std::size_t k = 0; k < trials.samples().size(); ++k)
            trials.record(k, decode(extra + k, ordered[lines[trials.samples()[k].source]].line, nullptr));
        trials.apply(readings, [&](const prototype::Word& w) { return prototype::overlaps_privacy(w, page.masks); },
            [&](std::size_t i, const prototype::gpu::Quad& frame) {
                adopt(i, frame);
                redirected[i] = 1;
            });
    }

    for (std::size_t next = 0; next < windows;) {
        const std::size_t oi = lines[next];
        const auto& entry = ordered[oi];
        std::vector<prototype::gpu::Quad> win_quads;
        std::vector<prototype::WindowCuts> win_cuts;
        std::vector<unsigned> win_parents;

        const bool from_cut_candidate = entry.candidate.clipped || entry.candidate.cut != 0;

        for (; next < windows && lines[next] == oi; ++next) {
            auto& words = readings[next];
            const auto& active_quad = frames[next];

            // Guard against publishing steep-rotated or upside-down gibberish as verified.
            // Count ASCII letters, digits, AND non-ASCII UTF-8 codepoints (so valid
            // vertical numbers, Cyrillic, Turkish, and CJK are never penalized).
            const float aw = std::max(1.0f, prototype::width(active_quad));
            const float active_ux = (active_quad.xy[2] - active_quad.xy[0]) / aw;
            const bool steep_or_inverted = active_ux < 0.866f; // > 30 deg from upright L-to-R
            bool weak_rotated_line = false;
            if (steep_or_inverted && !redirected[next]) {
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
            win_quads.push_back(crops[next].quad);
            win_cuts.push_back(std::move(cuts[next]));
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
