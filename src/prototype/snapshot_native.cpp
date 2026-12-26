#include "snapshot_native.hpp"
#include "unicode_tables.hpp"
#include "printed_alternatives.hpp"
#include "paper_cover.hpp"
#include "worker_word_flags.hpp"
#include "source_overlap.hpp"
#include "best_effort_source.hpp"
#include "reading_document.hpp"
#include <okuread/prototype/text_style.hpp>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <limits>
#include <optional>
#include <stdexcept>
#include <unordered_map>
#include <unordered_set>

namespace okuread::native_decode {

text_string decode_utf8_strict(const std::string& text) {
    const auto* p = reinterpret_cast<const unsigned char*>(text.data());
    const std::size_t n = text.size();
    if (n >= 3 && p[0] == 0xEF && p[1] == 0xBB && p[2] == 0xBF)
        throw std::runtime_error("Invalid recognized text encoding.");
    text_string out;
    out.reserve(n);
    std::size_t i = 0;
    const auto cont = [&](std::size_t k, unsigned lo, unsigned hi) {
        if (k >= n || p[k] < lo || p[k] > hi)
            throw std::runtime_error("Invalid recognized text encoding.");
        return static_cast<unsigned>(p[k] & 0x3F);
    };
    while (i < n) {
        const unsigned c = p[i];
        std::uint32_t cp{};
        if (c < 0x80) { cp = c; i += 1; }
        else if (c >= 0xC2 && c <= 0xDF) { cp = ((c & 0x1F) << 6) | cont(i + 1, 0x80, 0xBF); i += 2; }
        else if (c == 0xE0) { cp = ((c & 0x0F) << 12) | (cont(i + 1, 0xA0, 0xBF) << 6) | cont(i + 2, 0x80, 0xBF); i += 3; }
        else if (c >= 0xE1 && c <= 0xEC) { cp = ((c & 0x0F) << 12) | (cont(i + 1, 0x80, 0xBF) << 6) | cont(i + 2, 0x80, 0xBF); i += 3; }
        else if (c == 0xED) { cp = ((c & 0x0F) << 12) | (cont(i + 1, 0x80, 0x9F) << 6) | cont(i + 2, 0x80, 0xBF); i += 3; }
        else if (c >= 0xEE && c <= 0xEF) { cp = ((c & 0x0F) << 12) | (cont(i + 1, 0x80, 0xBF) << 6) | cont(i + 2, 0x80, 0xBF); i += 3; }
        else if (c == 0xF0) { cp = ((c & 0x07) << 18) | (cont(i + 1, 0x90, 0xBF) << 12) | (cont(i + 2, 0x80, 0xBF) << 6) | cont(i + 3, 0x80, 0xBF); i += 4; }
        else if (c >= 0xF1 && c <= 0xF3) { cp = ((c & 0x07) << 18) | (cont(i + 1, 0x80, 0xBF) << 12) | (cont(i + 2, 0x80, 0xBF) << 6) | cont(i + 3, 0x80, 0xBF); i += 4; }
        else if (c == 0xF4) { cp = ((c & 0x07) << 18) | (cont(i + 1, 0x80, 0x8F) << 12) | (cont(i + 2, 0x80, 0xBF) << 6) | cont(i + 3, 0x80, 0xBF); i += 4; }
        else throw std::runtime_error("Invalid recognized text encoding.");
        // The oracle rejects decoded units below 32 and unit 127. Only the
        // one-byte range can produce them, so this check is exact.
        if (cp < 32 || cp == 127)
            throw std::runtime_error("Invalid recognized text encoding.");
        if (cp < 0x10000) {
            out.push_back(static_cast<text_unit>(cp));
        } else {
            cp -= 0x10000;
            out.push_back(static_cast<text_unit>(0xD800 + (cp >> 10)));
            out.push_back(static_cast<text_unit>(0xDC00 + (cp & 0x3FF)));
        }
    }
    if (out.empty()) throw std::runtime_error("Invalid recognized text encoding.");
    return out;
}

bool high_risk_token(const text_string& text) {
    std::size_t first = 0, last = text.size();
    while (first < last && unit_is_space(static_cast<std::uint16_t>(text[first]))) ++first;
    while (last > first && unit_is_space(static_cast<std::uint16_t>(text[last - 1]))) --last;
    if (first == last) return true;
    const text_view token(text.data() + first, last - first);
    long long extension_at = -1;
    for (std::size_t k = token.size(); k-- > 0;) {
        if (token[k] == OKUREAD_TEXT('.')) { extension_at = static_cast<long long>(k); break; }
    }
    bool file_token = extension_at > 0 &&
                      token.size() - static_cast<std::size_t>(extension_at) >= 2 &&
                      token.size() - static_cast<std::size_t>(extension_at) <= 17;
    for (std::size_t k = static_cast<std::size_t>(extension_at + 1); file_token && k < token.size(); ++k)
        file_token = (token[k] >= OKUREAD_TEXT('a') && token[k] <= OKUREAD_TEXT('z')) || (token[k] >= OKUREAD_TEXT('A') && token[k] <= OKUREAD_TEXT('Z'));
    for (std::size_t i = 0; i < token.size(); ++i) {
        const text_unit ch = token[i];
        if (ch >= 0xd800 && ch <= 0xdbff) {
            if (i + 1 >= token.size() || token[i + 1] < 0xdc00 || token[i + 1] > 0xdfff) return true;
            const auto low = token[++i];
            const auto scalar = 0x10000U + ((static_cast<std::uint32_t>(ch) - 0xd800U) << 10) +
                                (static_cast<std::uint32_t>(low) - 0xdc00U);
            if (!scalar_accepted(scalar)) return true;
            continue;
        }
        if (unit_accepted(static_cast<std::uint16_t>(ch))) continue;
        if (file_token && ch == OKUREAD_TEXT('\\')) continue;
        if (ch == OKUREAD_TEXT('|') && prototype::printed_alternation(token.size(), i, [&](auto k) { return token[k]; })) continue;
        return true;
    }
    return false;
}

unsigned snapshot_error_code(std::string_view message) noexcept {
    constexpr std::string_view errors[]{"Invalid snapshot monitor count.", "Invalid snapshot display bounds.",
        "Snapshot text exceeds the result bound.", "Invalid recognized text encoding.",
        "Invalid recognized text coordinates.", "Invalid recognized text metadata.",
        "Unqualified curved word geometry.", "Invalid snapshot measurement.",
        "Truncated worker message.", "Invalid worker text size.", "Unexpected worker payload.",
        "Invalid worker packet.", "Unknown worker event."};
    for (unsigned i = 0; i < std::size(errors); ++i)
        if (errors[i] == message) return i + 1;
    return 99;
}

Snapshot decode_snapshot(prototype::ipc::Reader& r) {
    namespace word_flags = prototype::worker_word_flags;
    Snapshot result;
    result.token = r.token();
    const auto count = r.value<std::uint32_t>();
    if (!count || count > snapshot_limits::monitors) throw std::runtime_error("Invalid snapshot monitor count.");
    std::size_t words{};
    for (unsigned i = 0; i < count; ++i) {
        Page page;
        page.desktop = {r.value<int>(), r.value<int>(), r.value<int>(), r.value<int>()};
        // Rect::valid() is width>0 && height>0 (geometry.cpp); keep in step.
        // Guard 64-bit desktop right/bottom sums so adding monitor-local word
        // offsets never overflows signed 32-bit coordinates downstream.
        const auto right64 = static_cast<std::int64_t>(page.desktop.x) + static_cast<std::int64_t>(page.desktop.width);
        const auto bottom64 = static_cast<std::int64_t>(page.desktop.y) + static_cast<std::int64_t>(page.desktop.height);
        if (!page.desktop.valid() ||
            page.desktop.width > snapshot_limits::display_extent ||
            page.desktop.height > snapshot_limits::display_extent ||
            right64 > std::numeric_limits<int>::max() ||
            bottom64 > std::numeric_limits<int>::max() ||
            page.desktop.x < std::numeric_limits<int>::min() + snapshot_limits::display_extent ||
            page.desktop.y < std::numeric_limits<int>::min() + snapshot_limits::display_extent)
            throw std::runtime_error("Invalid snapshot display bounds.");
        const auto n = r.value<std::uint32_t>();
        if (n > snapshot_limits::words_per_display || words + n > maximum_recognized_words) throw std::runtime_error("Snapshot text exceeds the result bound.");
        words += n;
        page.words.reserve(n);
        for (unsigned j = 0; j < n; ++j) {
            Word word;
            word.text = decode_utf8_strict(r.text());
            for (std::size_t k = 0; k < word.quad.size(); ++k) {
                word.quad[k] = r.value<float>();
                const auto maximum = k % 2 ? page.desktop.height : page.desktop.width;
                if (!std::isfinite(word.quad[k]) || word.quad[k] < 0 || word.quad[k] > maximum)
                    throw std::runtime_error("Invalid recognized text coordinates.");
            }
            word.confidence = r.value<float>();
            const auto flags = r.value<std::uint32_t>();
            word.line = r.value<unsigned>();
            const auto foreground = r.value<std::uint32_t>(), background = r.value<std::uint32_t>(),
                       has_colors = r.value<std::uint32_t>();
            word.curve_error = r.value<float>();
            if (!std::isfinite(word.confidence) || word.confidence < 0 || word.confidence > 1 || !word_flags::valid(flags) ||
                word.line > snapshot_limits::words_per_display || word.bounds().empty || foreground > 0xffffff || background > 0xffffff ||
                !prototype::decode_color_flags(has_colors) || !std::isfinite(word.curve_error) || word.curve_error < -1 || word.curve_error > snapshot_limits::display_extent)
                throw std::runtime_error("Invalid recognized text metadata.");
            word.geometry_valid = !word_flags::has(flags, word_flags::geometry_invalid);
            word.from_curve = word_flags::has(flags, word_flags::from_curve);
            word.ink_fitted = word_flags::has(flags, word_flags::ink_fitted);
            word.verification = word_flags::has(flags, word_flags::needs_verification) || high_risk_token(word.text);
            word.has_colors = prototype::decode_color_flags(has_colors)->has_colors;
            word.flat_paper = prototype::decode_color_flags(has_colors)->flat_paper;
            word.foreground = foreground;
            word.background = background;
            if (word.from_curve && word.geometry_valid && (word.curve_error < 0 || word.curve_error > 1))
                throw std::runtime_error("Unqualified curved word geometry.");
            if (word_flags::has(flags, word_flags::letter_bands)) {
                if (!word_flags::valid_letter_bands_geometry(flags) || !simple_letter_run(word.text))
                    throw std::runtime_error("Invalid recognized text metadata.");
                word.seeded_bands = word_flags::has(flags, word_flags::seeded_bands);
                word.letters = read_letter_bands(static_cast<unsigned>(word.text.size()), [&] { return r.value<LetterBand>(); });
            }
            page.words.push_back(std::move(word));
        }
        result.pages.push_back(std::move(page));
    }
    result.elapsed_ms = r.value<double>();
    result.copy_bytes = r.value<std::uint64_t>();
    result.gpu_copy_ms = r.value<double>();
    result.copy_receipt_ms = r.value<double>();
    result.copy_timestamps = r.value<std::uint32_t>() != 0;
    result.masked_monitors = r.value<unsigned>();
    // Optional trailers, in this order: word styles, then (round 8) ink covers.
    bool styled{}, covered{};
    while (r.offset < r.bytes.size()) {
        if (r.bytes.size() - r.offset < 4) r.end();
        std::uint32_t ext_magic{};
        std::memcpy(&ext_magic, r.bytes.data() + r.offset, 4);
        if (ext_magic == prototype::worker_style_magic && !styled && !covered) {
            r.offset += 4;
            styled = true;
            for (auto& page : result.pages)
                for (auto& word : page.words) {
                    prototype::WordStyle style;
                    if (!prototype::unpack_word_style(r.value<std::uint32_t>(), style))
                        throw std::runtime_error("Invalid recognized text metadata.");
                    word.weight_tier = style.weight_tier;
                    word.has_outline = style.has_outline;
                    word.outline_width = style.outline_width;
                    word.outline = style.outline;
                }
        } else if (ext_magic == InkCover::magic && !covered) {
            r.offset += 4;
            covered = true;
            for (auto& page : result.pages)
                for (auto& word : page.words) {
                    try { word.ink_cover = read_ink_cover_entry(r.bytes, r.offset); }
                    catch (const std::runtime_error&) { throw std::runtime_error("Invalid recognized text metadata."); }
                    if (word.ink_cover && (word.ink_cover->width > page.desktop.width || word.ink_cover->height > page.desktop.height ||
                                           std::abs(word.ink_cover->dx) > InkCover::maximum_padding || std::abs(word.ink_cover->dy) > InkCover::maximum_padding))
                        throw std::runtime_error("Invalid recognized text metadata.");
                }
        } else r.end();
    }
    r.end();
    if (!std::isfinite(result.elapsed_ms) || result.elapsed_ms < 0 || !std::isfinite(result.gpu_copy_ms) ||
        result.gpu_copy_ms < 0 || !std::isfinite(result.copy_receipt_ms) || result.copy_receipt_ms < 0 ||
        result.masked_monitors > count)
        throw std::runtime_error("Invalid snapshot measurement.");
    return result;
}

text_string reading_text(const Snapshot& snapshot, bool uncertain) {
    text_string text;
    for (std::size_t i = 0; i < snapshot.pages.size(); ++i) {
        const auto& page = snapshot.pages[i];
        text += OKUREAD_TEXT("Monitor ") + text_number(i + 1) + OKUREAD_TEXT("\n");
        std::optional<unsigned> line;
        for (const auto& word : page.words) {
            if (word.can_read(uncertain)) {
                if (line && *line != word.line) text += OKUREAD_TEXT('\n');
                else if (line) text += OKUREAD_TEXT(' ');
                text += word.text;
                line = word.line;
            }
        }
        text += OKUREAD_TEXT("\n\n");
    }
    return text;
}

Export export_source_lines(const Snapshot& snapshot, bool retain_readable,
                           bool best_effort, bool preserve_unfitted_quad) {
    using namespace reading_fixture;
    Export result;
    auto& counts = result.coverage;
    counts.monitors = static_cast<unsigned>(snapshot.pages.size());
    std::vector<std::vector<SourceLine>> pages(snapshot.pages.size());
    std::vector<ApproximateCandidate> approximations;
    if (retain_readable && best_effort) {
        std::size_t words{};
        for (const auto& page : snapshot.pages) words += page.words.size();
        approximations.reserve(std::min(words, maximum_approximate_candidates));
    }
    // Without one fitted word this backend has no ink-fit pass, and the
    // detector's direction is the best evidence of tilted text.
    const bool detector_axes = retain_readable && best_effort && !preserve_unfitted_quad &&
        std::ranges::none_of(snapshot.pages, [](const auto& page) {
            return std::ranges::any_of(page.words, [](const auto& word) { return word.ink_fitted; });
        });
    std::unordered_set<std::uint32_t> redundant_fragments;
    std::size_t candidates{};
    for (std::size_t page_index = 0; page_index < snapshot.pages.size(); ++page_index) {
        const auto& page = snapshot.pages[page_index];
        const SourceBox monitor{page.desktop.x, page.desktop.y, page.desktop.width, page.desktop.height};
        std::vector<std::pair<unsigned, std::vector<SourceWord>>> grouped;
        std::unordered_map<unsigned, std::size_t> group_indices;
        group_indices.reserve(std::min<std::size_t>(page.words.size(), 32769));
        for (const auto& word : page.words) {
            ++counts.recognized_words;
            if (!word.can_read()) { ++counts.uncertain_words; continue; }
            if (!word.geometry_valid && !retain_readable) { ++counts.geometry_words; continue; }
            SourceWord::Drawing drawing{SourceWord::Drawing::replace};
            if (!word.geometry_valid || !word.ink_fitted) {
                if (!retain_readable) { ++counts.ink_words; continue; }
                drawing = SourceWord::Drawing::unfitted_ink;
            } else if (word.from_curve) {
                if (!retain_readable) { ++counts.curved_words; continue; }
                drawing = SourceWord::Drawing::curved;
            } else if (std::abs(word.quad[3] - word.quad[1]) > 2 || std::abs(word.quad[7] - word.quad[5]) > 2) {
                if (!retain_readable) { ++counts.rotated_words; continue; }
                drawing = SourceWord::Drawing::tilted;
            }
            if (std::any_of(word.text.begin(), word.text.end(),
                            [](text_unit c) { return unit_is_space(static_cast<std::uint16_t>(c)); })) {
                ++counts.unsupported_token_words;
                continue;
            }
            const auto bounds = word.bounds();
            const auto x = static_cast<int>(std::ceil(bounds.left - .5)),
                       y = static_cast<int>(std::ceil(bounds.top - .5));
            SourceWord native{{monitor.x + x, monitor.y + y, static_cast<int>(std::ceil(bounds.right - .5)) - x,
                               static_cast<int>(std::ceil(bounds.bottom - .5)) - y},
                              word.text};
            native.has_colors = word.has_colors;
            native.flat_paper = word.flat_paper;
            // Round 8: the mask was measured on this very box (pipeline.cpp);
            // round 9: its rectangle is that box padded, inside the monitor.
            if (word.ink_cover && word.has_colors && word.ink_cover->box_width == native.box.width && word.ink_cover->box_height == native.box.height) {
                native.ink_cover = word.ink_cover;
                if (!cover_within_reach(native, monitor)) native.ink_cover.reset();
            }
            native.drawing = drawing;
            native.origin = counts.recognized_words - 1;
            // Preserve reading-axis orientation when explicitly requested for
            // reading-only exports (preserve_unfitted_quad=true) so rotated
            // accessibility text keeps forward word order in reading_blocks,
            // while can_draw() stays false (drawing == Drawing::unfitted_ink).
            // Windows oracle modes keep preserve_unfitted_quad=false for exact
            // byte-for-byte parity.
            const bool attach_quad = retain_readable &&
                ((word.geometry_valid && word.ink_fitted) ||
                 (preserve_unfitted_quad && drawing == SourceWord::Drawing::unfitted_ink));
            if (attach_quad) {
                for (unsigned i = 0; i < 4; ++i) {
                    native.quad[2 * i] = word.quad[2 * i] - static_cast<float>(x);
                    native.quad[2 * i + 1] = word.quad[2 * i + 1] - static_cast<float>(y);
                }
                native.has_quad = source_projection(native.quad, native.box.width, native.box.height).has_value();
                if (native.has_quad && word.geometry_valid && word.ink_fitted) {
                    native.letters = word.letters;
                    native.seeded_bands = word.seeded_bands;
                }
                if (!native.has_quad) {
                    native.quad = {};
                    native.drawing = SourceWord::Drawing::unfitted_ink;
                }
            }
            if (detector_axes) {
                const auto& q = word.quad;
                native.reading_axis = {q[2] - q[0], q[3] - q[1], std::hypot(q[6] - q[0], q[7] - q[1])};
                if (std::hypot(q[2] - q[0], q[3] - q[1]) < 1) native.reading_axis = {};
            }
            // The oracle round-trips through QColor::fromRgb(0xff000000|v).rgb();
            // for the already-validated v <= 0xffffff that is the identity.
            native.foreground = word.foreground & 0xffffffU;
            native.background = word.background & 0xffffffU;
            native.weight_tier = word.weight_tier;
            if (native.has_colors && word.has_outline && word.outline_width >= 1 && word.outline_width <= 4) {
                native.has_outline = true;
                native.outline_width = word.outline_width;
                native.outline = word.outline & 0xffffffU;
            }
            auto approximate = retain_readable && best_effort && approximations.size() < maximum_approximate_candidates
                ? approximate_candidate(native, monitor, word.line, word.from_curve, word.confidence)
                : std::nullopt;
            try { SourceLineView{monitor, {&native, 1}}.validate(); }
            catch (const std::exception&) {
                if (approximate) { approximate->invalid_original = true; approximations.push_back(std::move(*approximate)); }
                ++counts.invalid_box_words;
                continue;
            }
            if (approximate) approximations.push_back(std::move(*approximate));
            const auto [found, inserted] = group_indices.emplace(word.line, grouped.size());
            if (inserted) grouped.push_back({word.line, {}});
            grouped[found->second].second.push_back(std::move(native));
        }
        for (auto& entry : grouped) {
            auto& words = entry.second;
            std::stable_sort(words.begin(), words.end(),
                             [](const auto& a, const auto& b) { return a.box.x < b.box.x; });
            // Single words were validated above. Find the same longest valid
            // prefixes as the greedy builder, and move each word only once.
            auto remaining = std::span(words);
            while (!remaining.empty()) {
                // Every constraint is monotone for a growing prefix. Test the
                // whole group first, then bisect only if it needs a split.
                std::size_t count = 1;
                auto high = std::min(remaining.size(), SourceLineView::max_words);
                for (auto probe = high; count < high; probe = (count + high + 1) / 2) {
                    try { SourceLineView{monitor, remaining.first(probe)}.validate(); }
                    catch (const std::runtime_error&) { high = probe - 1; continue; }
                    count = probe;
                }
                const auto row = remaining.first(count);
                pages[page_index].push_back({monitor, {std::make_move_iterator(row.begin()), std::make_move_iterator(row.end())}});
                ++candidates;
                remaining = remaining.subspan(count);
            }
        }
    }
    std::vector<SourceBox> accepted_boxes;
    std::vector<const SourceWord*> neighbour_words;
    // Bound look-ahead work independently of the raw snapshot cap. Above
    // this size retain the established omission policy rather than spending
    // unbounded work trying to rescue overlapping targets.
    std::vector<SourceBox> neighbour_boxes;
    bool rescue_bounded = true;
    bool any_styled{};
    for (const auto& page : pages)
        for (const auto& line : page)
            for (const auto& word : line.words) any_styled = any_styled || word.has_style();
    const std::uint64_t word_overhead = any_styled ? 76 : 72;
    std::uint64_t candidate_pixels{}, candidate_characters{}, candidate_words{}, candidate_bytes = 8;
    for (const auto& page : pages)
        for (const auto& line : page) {
            const auto b = line.bounds();
            candidate_pixels += std::uint64_t(b.width) * b.height;
            candidate_characters += line.text().size();
            candidate_words += line.words.size();
            candidate_bytes += 28;
            for (const auto& word : line.words) {
                candidate_bytes += word_overhead + 2 * word.text.size() + 4 * word.letters.count;
                if (neighbour_boxes.size() < maximum_source_batch_words * 2) {
                    neighbour_boxes.push_back(word.box);
                    neighbour_words.push_back(&word);
                } else rescue_bounded = false;
            }
        }
    const bool all_candidates_fit = candidates <= maximum_source_lines && candidate_words <= maximum_source_batch_words &&
        candidate_pixels <= maximum_source_batch_pixels && candidate_characters <= maximum_source_batch_characters && candidate_bytes <= maximum_source_batch_bytes;
    // Only overlapping words can compete for a target. Find those pairs in
    // vertical bands, keeping the actual arbitration in its original order.
    // A one-pixel trim can only shrink a previously accepted box.
    std::vector<bool> intersects;
    if (retain_readable && rescue_bounded && all_candidates_fit) {
        intersects.resize(counts.recognized_words);
        auto by_top = neighbour_words;
        std::sort(by_top.begin(), by_top.end(), [](const auto *a, const auto *b) { return a->box.y < b->box.y; });
        for (std::size_t i = 0; i < by_top.size(); ++i) {
            const auto &a = *by_top[i];
            for (auto j = i + 1; j < by_top.size() && by_top[j]->box.y < a.box.bottom(); ++j) {
                const auto &b = *by_top[j];
                if (source_boxes_overlap(a.box, b.box)) {
                    intersects[a.origin] = true;
                    intersects[b.origin] = true;
                }
            }
        }
    }
    std::uint64_t pixels{}, characters{}, packet_bytes{8};
    for (std::size_t row = 0; row < candidates; ++row) {
        bool any{};
        for (const auto& page : pages) {
            if (row >= page.size()) continue;
            any = true;
            const auto& candidate = page[row];
            if (result.batch.lines.size() == maximum_source_lines ||
                counts.displayed_words == maximum_source_batch_words || pixels == maximum_source_batch_pixels ||
                characters == maximum_source_batch_characters) {
                counts.budget_words += static_cast<unsigned>(candidate.words.size());
                continue;
            }
            SourceLine selected{candidate.monitor, {}};
            selected.words.reserve(candidate.words.size());
            std::int64_t common_top = candidate.monitor.y, common_bottom = candidate.monitor.bottom();
            for (const auto& word : candidate.words) {
                common_top = std::max(common_top, std::int64_t(word.box.y));
                common_bottom = std::min(common_bottom, word.box.bottom());
            }
            for (const auto& word : candidate.words) {
                const bool competing = !intersects.empty() && intersects[word.origin];
                if (competing && !word.can_draw() && word.text.size() <= 2 &&
                    reading_fixture::isolated_fitted_word_covers_reading_fragment(word, neighbour_words)) {
                    redundant_fragments.insert(word.origin);
                    ++counts.overlap_words;
                    continue;
                }
                if (competing && reading_fixture::fitted_partial_reading(word, neighbour_words)) {
                    redundant_fragments.insert(word.origin);
                    ++counts.overlap_words;
                    continue;
                }
                const auto& box = word.box;
                const bool overlap = (intersects.empty() || competing) && std::any_of(accepted_boxes.begin(), accepted_boxes.end(), [&](const auto& other) {
                    return source_boxes_overlap(box, other);
                });
                if (overlap) {
                    if (const auto reading = retain_readable && rescue_bounded ? reading_fixture::reading_overlap_fallback(word, accepted_boxes, common_top, common_bottom, neighbour_boxes) : std::nullopt) {
                        selected.words.push_back(*reading);
                        common_top = std::max(common_top, std::int64_t(reading->box.y));
                        common_bottom = std::min(common_bottom, reading->box.bottom());
                    } else ++counts.overlap_words;
                } else selected.words.push_back(word);
            }
            if (selected.words.empty()) continue;
            const auto b = selected.bounds();
            const auto next_pixels = pixels + std::uint64_t(b.width) * b.height;
            const auto next_characters = characters + selected.text().size();
            std::uint64_t line_bytes{28};
            for (const auto& word : selected.words) line_bytes += word_overhead + 2 * word.text.size() + 4 * word.letters.count;
            if (next_pixels > maximum_source_batch_pixels || next_characters > maximum_source_batch_characters ||
                counts.displayed_words + selected.words.size() > maximum_source_batch_words ||
                packet_bytes + line_bytes > maximum_source_batch_bytes) {
                counts.budget_words += static_cast<unsigned>(selected.words.size());
                continue;
            }
            for (const auto& word : selected.words) accepted_boxes.push_back(word.box);
            pixels = next_pixels;
            characters = next_characters;
            packet_bytes += line_bytes;
            counts.displayed_words += static_cast<unsigned>(selected.words.size());
            for (const auto& word : selected.words) {
                if (!word.can_draw()) {
                    ++counts.reading_only_words;
                    if (word.drawing == SourceWord::Drawing::unfitted_ink) ++counts.reading_only_ink_words;
                    else if (word.drawing == SourceWord::Drawing::curved) ++counts.reading_only_curved_words;
                    else ++counts.reading_only_rotated_words;
                }
            }
            result.batch.lines.push_back(std::move(selected));
        }
        if (!any) break;
    }
    if (retain_readable && best_effort) {
        std::erase_if(approximations, [&](const auto& item) { return redundant_fragments.contains(item.word.origin); });
        const auto completed = complete_approximate_drawing(result.batch, approximations, counts.budget_words == 0);
        for (const auto& word : completed.promoted) {
            --counts.reading_only_words;
            if (word.drawing == SourceWord::Drawing::unfitted_ink) --counts.reading_only_ink_words;
            else if (word.drawing == SourceWord::Drawing::curved) --counts.reading_only_curved_words;
            else --counts.reading_only_rotated_words;
        }
        for (const auto index : completed.added) {
            const auto& item = approximations[index];
            auto& reason = item.invalid_original ? counts.invalid_box_words : counts.overlap_words;
            if (!reason) throw std::runtime_error("Invalid approximate native coverage adjustment.");
            --reason;
            ++counts.displayed_words;
        }
    }
    counts.displayed_lines = static_cast<unsigned>(result.batch.lines.size());
    counts.validate();
    if (!result.batch.lines.empty()) result.batch.validate();
    return result;
}

std::vector<reading_fixture::SourceLine> source_candidates(const Snapshot& snapshot) {
    using namespace reading_fixture;
    std::vector<SourceLine> candidates;
    for (const auto& page : snapshot.pages) {
        std::vector<unsigned> lines;
        for (const auto& word : page.words) {
            if (word.can_draw() && !word.from_curve &&
                std::find(lines.begin(), lines.end(), word.line) == lines.end())
                lines.push_back(word.line);
        }
        for (const auto id : lines) {
            SourceLine line;
            line.monitor = {page.desktop.x, page.desktop.y, page.desktop.width, page.desktop.height};
            for (const auto& word : page.words) {
                if (word.line == id && word.can_draw() && !word.from_curve &&
                    !std::any_of(word.text.begin(), word.text.end(),
                                 [](text_unit c) { return unit_is_space(static_cast<std::uint16_t>(c)); })) {
                    const auto b = word.bounds();
                    const auto x = static_cast<int>(std::floor(b.left)), y = static_cast<int>(std::floor(b.top));
                    const auto right = static_cast<int>(std::ceil(b.right)), bottom = static_cast<int>(std::ceil(b.bottom));
                    if (std::abs(word.quad[3] - word.quad[1]) > 2 || std::abs(word.quad[7] - word.quad[5]) > 2) continue;
                    line.words.push_back({{page.desktop.x + x, page.desktop.y + y, right - x, bottom - y}, word.text});
                }
            }
            std::stable_sort(line.words.begin(), line.words.end(),
                             [](const auto& a, const auto& b) { return a.box.x < b.box.x; });
            try {
                line.validate();
                candidates.push_back(std::move(line));
            } catch (const std::exception&) {
            }
        }
    }
    return candidates;
}

std::vector<std::byte> source_line(const Snapshot& snapshot) {
    const auto candidates = source_candidates(snapshot);
    if (candidates.empty()) throw std::runtime_error("No eligible native source line.");
    const auto selected = std::find_if(candidates.begin(), candidates.end(),
                                       [](const auto& line) { return line.words.size() > 1; });
    return reading_fixture::encode_source_line(selected == candidates.end() ? candidates.front() : *selected);
}

EncodedAppStdout encode_app_stdout(const Snapshot& value, bool best_effort) {
    std::size_t words{};
    for (const auto& page : value.pages) words += page.words.size();
    const auto exported = export_source_lines(value, true, best_effort, !best_effort);
    std::vector<std::byte> source;
    if (!exported.batch.lines.empty()) source = reading_fixture::encode_source_lines(exported.batch);
    unsigned accepted{}, line_count{};
    for (const auto& page : value.pages) {
        std::optional<unsigned> line;
        for (const auto& word : page.words) {
            if (word.can_read()) {
                ++accepted;
                if (!line || *line != word.line) { ++line_count; line = word.line; }
            }
        }
    }
    // The Read document is built from the same reading groups as the native
    // accessibility view (council round 7): reading_blocks over this batch.
    std::vector<reading_fixture::DocumentPage> document_pages;
    std::uint32_t origin{};
    for (const auto& page : value.pages) {
        auto& target = document_pages.emplace_back();
        target.monitor = {page.desktop.x, page.desktop.y, page.desktop.width, page.desktop.height};
        for (const auto& word : page.words) {
            if (word.can_read()) target.words.push_back({origin, word.line, word.text, word.quad});
            ++origin;
        }
    }
    const auto document = accepted ? reading_fixture::block_reading_text(exported.batch, document_pages) : text_string{};
    if (document.size() > maximum_document_characters) return {2, {}};
    Oan1Header header;
    header.source_bytes = static_cast<unsigned>(source.size());
    header.document_characters = static_cast<unsigned>(document.size());
    header.recognized = static_cast<unsigned>(words);
    header.uncertain = static_cast<unsigned>(words) - accepted;
    header.words = accepted;
    header.lines = line_count;
    header.session = value.token.session;
    header.request = value.token.request;
    EncodedAppStdout out{0, {}};
    out.bytes.reserve(native_snapshot_wire::packet_bytes(source.size(), document.size()));
    const auto append = [&](const void* data, std::size_t size) {
        const auto* b = static_cast<const std::byte*>(data);
        out.bytes.insert(out.bytes.end(), b, b + size);
    };
    append(&header, sizeof(header));
    append(source.data(), source.size());
    append(document.data(), document.size() * native_snapshot_wire::document_character_bytes);
    return out;
}

} // namespace okuread::native_decode
