#include "ocr_pipeline.hpp"
#include "candidate_merge.hpp"
#include "recognition_words.hpp"
#include <okuread/display/geometry.hpp>
#include <okuread/ocr/artifacts.hpp>
#include <okuread/ocr/verified_file.hpp>
#include <okuread/prototype/orientation.hpp>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cctype>
#include <deque>
#include <filesystem>
#include <limits>
#include <map>
#include <stdexcept>
#include <string>
#include <string_view>
#include <variant>

namespace okuread::vulkan {
namespace {

double elapsed_ms(std::chrono::steady_clock::time_point start) {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
}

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

prototype::gpu::Quad to_shared_quad(const DetectQuad& src) noexcept {
    prototype::gpu::Quad q{};
    std::copy(src.xy.begin(), src.xy.end(), q.xy);
    q.score = src.score;
    q.validWidth = src.valid_width;
    q.componentRoot = src.component_root;
    return q;
}

DetectQuad to_vulkan_quad(const prototype::gpu::Quad& src) noexcept {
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

} // namespace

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
    : ctx_([&] { validate_model_pins(config); return ContextOptions{config.vulkan_preference, {}}; }()),
      kernels_(ctx_),
      detector_(config.det_param, config.det_bin,
                {config.inference_backend, config.fp16, config.cpu_threads,
                 config.det_param_sha256, config.det_bin_sha256,
                 config.det_param_bytes, config.det_bin_bytes}),
      recognizer_(config.rec_param, config.rec_bin,
                  {config.inference_backend, config.fp16, config.cpu_threads,
                   config.rec_param_sha256, config.rec_bin_sha256,
                   config.rec_param_bytes, config.rec_bin_bytes}),
      dictionary_(load_verified_dictionary(config.dictionary, config.dictionary_sha256)) {}

OcrPageResult OcrPipeline::analyze_bgra(std::span<const std::uint8_t> bgra_pixels,
                                        int width, int height,
                                        std::span<const Rect> privacy,
                                        int scale,
                                        bool normalize_labels) const {
    const auto t_total = std::chrono::steady_clock::now();
    if (width < 1 || height < 1 || width > 16384 || height > 16384 || (scale != 1 && scale != 2)) {
        throw std::invalid_argument("Invalid Vulkan OCR image dimensions or scale.");
    }
    const std::size_t expected_bytes = static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4u;
    if (bgra_pixels.size() < expected_bytes) {
        throw std::invalid_argument("BGRA pixel buffer is smaller than width*height*4.");
    }

    std::vector<prototype::gpu::Region> gpu_privacy;
    gpu_privacy.reserve(privacy.size());
    for (const auto& r : privacy) {
        gpu_privacy.push_back({r.x, r.y, r.width, r.height});
    }

    OcrPageResult result;
    const auto t_upload = std::chrono::steady_clock::now();
    Buffer pixel_buf = ctx_.create_storage_buffer(expected_bytes);
    pixel_buf.upload(bgra_pixels.data(), expected_bytes);
    result.timing.upload_ms = elapsed_ms(t_upload);

    // Use the shared tile_screen layout (src/display/geometry.cpp), passing
    // tile.valid as the sampling ROI and tile.scaled as the padded tensor size.
    struct WorkTile {
        prototype::gpu::Region roi;
        int out_w{};
        int out_h{};
        int depth{};
    };
    const auto screen_tiles = tile_screen({width, height}, static_cast<unsigned>(scale));
    result.detector_tiles = static_cast<int>(screen_tiles.size());
    std::deque<WorkTile> work;
    for (const auto& tile : screen_tiles) {
        work.push_back({
            {tile.valid.x, tile.valid.y, tile.valid.width, tile.valid.height},
            tile.scaled.width,
            tile.scaled.height,
            0
        });
    }

    std::vector<prototype::Candidate> merged;
    prototype::Index merge_index;

    while (!work.empty()) {
        const WorkTile tile = work.front();
        work.pop_front();

        const std::size_t det_elems = static_cast<std::size_t>(3) * tile.out_w * tile.out_h;
        Buffer det_in_buf = ctx_.create_storage_buffer(det_elems * sizeof(float));

        const auto t_pre = std::chrono::steady_clock::now();
        kernels_.normalize_detect(pixel_buf, width, height, privacy,
                                  {tile.roi.x, tile.roi.y, tile.roi.width, tile.roi.height},
                                  scale, 1, tile.out_w, tile.out_h, det_in_buf);
        std::vector<float> det_in(det_elems);
        det_in_buf.download(det_in.data(), det_elems * sizeof(float));
        result.timing.det_pre_ms += elapsed_ms(t_pre);

        const auto t_inf = std::chrono::steady_clock::now();
        const DetectorOutput det_out = detector_.run_detector(det_in, tile.out_h, tile.out_w);
        result.timing.det_infer_ms += elapsed_ms(t_inf);
        ++result.detector_calls;

        const auto t_post = std::chrono::steady_clock::now();
        Buffer prob_buf = ctx_.create_storage_buffer(det_out.map.size() * sizeof(float));
        prob_buf.upload(det_out.map.data(), det_out.map.size() * sizeof(float));
        DetectStatus status{};
        std::vector<DetectQuad> tile_quads;
        kernels_.detect_post(prob_buf, det_out.width, det_out.height, tile.out_w, tile.out_h, status, tile_quads,
                             prototype::gpu::detection_capacity);
        result.timing.det_post_ms += elapsed_ms(t_post);

        if (status.invalid_probability != 0) {
            throw std::runtime_error("Detector produced non-finite or out-of-range probabilities.");
        }
        // Capacity overflow recovery matching Windows pipeline_detect.cpp.
        if (status.eligible > prototype::gpu::detection_capacity) {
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
            for (const auto part : {right, left}) {
                const int pw = std::max(32, ((part.width + 31) / 32) * 32);
                const int ph = std::max(32, ((part.height + 31) / 32) * 32);
                work.push_front({part, pw, ph, tile.depth + 1});
            }
            continue;
        }

        const float qs = static_cast<float>(scale);
        for (const auto& vk_quad : tile_quads) {
            prototype::gpu::Quad q = to_shared_quad(vk_quad);
            const auto prov = prototype::tile_edge_provenance(q, tile.roi, width, height, scale);
            if (!prov.in_valid_roi) continue;

            for (int k = 0; k < 4; ++k) {
                q.xy[2 * k]     = std::clamp((q.xy[2 * k] + static_cast<float>(tile.roi.x)) / qs,
                                             0.0f, static_cast<float>(width));
                q.xy[2 * k + 1] = std::clamp((q.xy[2 * k + 1] + static_cast<float>(tile.roi.y)) / qs,
                                             0.0f, static_cast<float>(height));
            }
            const float qw = prototype::width(q);
            const float qh = prototype::height(q);
            if (qw < 2.0f || qh < 2.0f) continue;
            q.validWidth = std::max(1, static_cast<int>(std::ceil(48.0f * qw / std::max(qh, 1.0f))));
            if (quad_overlaps_privacy(q, gpu_privacy)) continue;

            prototype::Candidate cand{};
            cand.quad = q;
            cand.edge = prov.edge;
            cand.clipped = prov.clipped;
            cand.cut = prov.cut;
            cand.tile_ends = prov.tile_ends;
            prototype::collect(merged, merge_index, cand, /*join_seam_pieces=*/true);
        }
    }

    const auto ordered = order_candidates_into_lines(merged);
    // Keep per-line axis basis for sorting words along their own baseline.
    std::vector<OrderedCandidate> line_meta = ordered;

    std::vector<prototype::Word> raw_words;
    prototype::Index word_index;

    auto recognize_quad = [&](const prototype::gpu::Quad& wq, unsigned line_id,
                              prototype::WindowCuts* cuts_out) -> std::vector<prototype::Word> {
        const int crop_w = wq.validWidth <= 256 ? 256 : (wq.validWidth <= 512 ? 512 : 1024);
        const std::size_t rec_elems = static_cast<std::size_t>(3) * 48 * crop_w;
        Buffer rec_in_buf = ctx_.create_storage_buffer(rec_elems * sizeof(float));

        const std::array<DetectQuad, 1> single_vk_quad{to_vulkan_quad(wq)};
        const auto t_pre = std::chrono::steady_clock::now();
        kernels_.rectify_batch(pixel_buf, width, height, privacy, single_vk_quad,
                               0, 1, crop_w, normalize_labels, rec_in_buf);
        std::vector<float> rec_in(rec_elems);
        rec_in_buf.download(rec_in.data(), rec_elems * sizeof(float));
        result.timing.rec_pre_ms += elapsed_ms(t_pre);

        const auto t_inf = std::chrono::steady_clock::now();
        const RecognizerOutput rec_out = recognizer_.run_recognizer(rec_in, crop_w);
        result.timing.rec_infer_ms += elapsed_ms(t_inf);
        ++result.recognizer_calls;

        if (rec_out.classes != static_cast<int>(dictionary_.size())) {
            throw std::runtime_error("Recognizer output class count does not match verified dictionary.");
        }

        const auto t_post = std::chrono::steady_clock::now();
        Buffer probs_buf = ctx_.create_storage_buffer(rec_out.probs.size() * sizeof(float));
        probs_buf.upload(rec_out.probs.data(), rec_out.probs.size() * sizeof(float));
        std::vector<int> ids;
        std::vector<float> scores;
        kernels_.decode_argmax(probs_buf, 1, rec_out.steps, rec_out.classes, ids, scores);

        const auto compact = OcrKernels::compact_tokens(
            rec_out.probs, rec_out.steps, rec_out.classes, ids, scores,
            wq.validWidth, crop_w, /*recover_spaces=*/true);
        if (!compact.valid) {
            throw std::runtime_error("OCR recognizer produced non-finite probabilities.");
        }

        std::vector<prototype::gpu::Token> gpu_tokens;
        gpu_tokens.reserve(compact.tokens.size());
        for (const auto& t : compact.tokens) {
            gpu_tokens.push_back({t.id, t.first, t.last, t.confidence});
        }
        const int active_steps = prototype::recognition_steps(rec_out.steps, crop_w, wq.validWidth);
        auto words = prototype::decode_recognition_words(
            wq, gpu_tokens, active_steps, dictionary_, line_id, cuts_out);
        result.timing.rec_post_ms += elapsed_ms(t_post);
        return words;
    };

    for (std::size_t oi = 0; oi < ordered.size(); ++oi) {
        const auto& entry = ordered[oi];
        const auto split_wins = prototype::windows(entry.candidate.quad);
        std::vector<prototype::gpu::Quad> win_quads;
        std::vector<prototype::WindowCuts> win_cuts;
        std::vector<unsigned> win_parents;
        win_quads.reserve(split_wins.size());
        win_cuts.reserve(split_wins.size());
        win_parents.reserve(split_wins.size());

        const bool from_cut_candidate = entry.candidate.clipped || entry.candidate.cut != 0;

        for (const auto& split_quad : split_wins) {
            // A lone upright letter shares its box shape with a turned label.
            const auto lone_glyph = prototype::lone_glyph_frame(split_quad);
            const prototype::gpu::Quad wq = lone_glyph.value_or(split_quad);
            prototype::WindowCuts cuts{};
            auto words = recognize_quad(wq, entry.line, &cuts);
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
            if (lone_glyph) {
                adopt(wq);
                const auto try_turned = [&](const prototype::gpu::Quad& quad) {
                    auto alt = recognize_quad(quad, entry.line, nullptr);
                    if (!(directional_rescued ? prototype::prefer_opposite_vertical(words, alt)
                                              : prototype::prefer_turned(words, alt)))
                        return;
                    words = std::move(alt);
                    adopt(quad);
                    directional_rescued = true;
                };
                try_turned(split_quad);
                if (const auto opp = prototype::opposite_vertical(split_quad)) try_turned(*opp);
            } else if (prototype::gpu::WholeWindow(wq)) {
                if (const auto opp = prototype::opposite_vertical(wq)) {
                    auto alt = recognize_quad(*opp, entry.line, nullptr);
                    if (prototype::prefer_opposite_vertical(words, alt)) {
                        words = std::move(alt);
                        adopt(*opp);
                        directional_rescued = true;
                    }
                } else if (prototype::try_inverted(wq, words, /*upright_page=*/false)) {
                    if (const auto rev = prototype::reversed_crop(wq)) {
                        auto alt = recognize_quad(*rev, entry.line, nullptr);
                        if (prototype::prefer_inverted(words, alt)) {
                            words = std::move(alt);
                            adopt(*rev);
                            directional_rescued = true;
                        }
                    }
                }
            }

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
                // Linux Vulkan has no GPU ink-fit or palette pass yet: stay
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
                if (!prototype::overlaps_privacy(w, gpu_privacy)) {
                    prototype::collect_word(raw_words, word_index, std::move(w));
                }
            };

            // Insert any recovered cut word BEFORE the window's other words
            // so collect_word ordering matches Windows pipeline_recognize.cpp.
            win_quads.push_back(wq);
            win_cuts.push_back(std::move(cuts));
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
    result.words.reserve(raw_words.size());
    for (auto& w : raw_words) {
        if (!w.text.empty()) result.words.push_back(std::move(w));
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
    std::stable_sort(result.words.begin(), result.words.end(), [&](const prototype::Word& a, const prototype::Word& b) {
        if (a.line != b.line) return a.line < b.line;
        return along_line(a) < along_line(b);
    });

    result.reading_text = format_plain_reading_text(result.words);
    result.timing.total_ms = elapsed_ms(t_total);
    return result;
}

} // namespace okuread::vulkan
