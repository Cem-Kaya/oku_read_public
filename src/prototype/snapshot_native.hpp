#pragma once
#include "../../include/okuread/prototype/letter_bands.hpp"
// Qt-free mirror of the qualified snapshot decoder pipeline:
//   src/prototype/snapshot.hpp        (decode_snapshot, reading_text)
//   tools/prototype/minimal_reading/source_export.hpp
//                                     (export_source_lines, retain_readable
//                                      and strict paths, without target tracing)
//   tools/prototype/snapshot_check_main.cpp
//                                     (source_candidates/source_line diagnostic,
//                                      OAN1 packet assembly for --native-app-stdout)
// Wire formats, bounds, error strings, read order (Reader offsets in --stdin
// diagnostics) and float arithmetic match those sources exactly. The only
// deliberate omissions are the oracle's --trace-play target tracing (a
// test-only stderr side channel that stays with oku_read_snapshot_check.exe)
// and Snapshot::revoke, which the decoder executable never calls.
// The broker still re-validates every OAN1 packet with
// okuread::native_app::native_snapshot inside the app process; this helper
// replaces only the sacrificial decoder process, never that second gate.
#include "protocol.hpp"
#include "paper_cover.hpp"
#include "source_lines.hpp"
#include "source_overlap.hpp"
#include "best_effort_source.hpp"
#include "reading_document.hpp"
#include "text_policy_native.hpp"
#include <okuread/prototype/text_style.hpp>
#include <okuread/prototype/ink_cover.hpp>
#include <okuread/display/geometry.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <optional>
#include <string_view>
#include <unordered_map>

namespace okuread::native_decode {

// Identical mapping to prototype::snapshot_error_code. Numeric diagnostics
// only; exception text and OCR text never leave the process.
inline unsigned snapshot_error_code(std::string_view message) noexcept {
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

struct Word {
    std::wstring text; // UTF-16 units (wchar_t is two bytes on Windows)
    std::array<float, 8> quad{};
    float confidence{}, curve_error{};
    bool verification{}, from_curve{}, geometry_valid{true}, ink_fitted{}, has_colors{};
    bool flat_paper{}; // Decision 0026: the paper around the word is flat.
    unsigned line{};
    std::uint32_t foreground{}, background{}; // 0xRRGGBB, as on the wire
    std::uint8_t weight_tier{};
    bool has_outline{};
    std::uint8_t outline_width{};
    std::uint32_t outline{};

    LetterBands letters;
    bool seeded_bands{};
    SharedInkCover ink_cover; // Round 8, decision 0026 amended.
    // Replicates QRectF bounds: float min/max, float width/height, then
    // right = (double)x + (double)width (not (double)max).
    struct Bounds { double left, top, right, bottom; bool empty; };
    Bounds bounds() const {
        float x = quad[0], y = quad[1], r = x, b = y;
        for (int i = 1; i < 4; ++i) {
            x = std::min(x, quad[i * 2]); y = std::min(y, quad[i * 2 + 1]);
            r = std::max(r, quad[i * 2]); b = std::max(b, quad[i * 2 + 1]);
        }
        const float w = r - x, h = b - y;
        return {(double)x, (double)y, (double)x + (double)w, (double)y + (double)h, w <= 0 || h <= 0};
    }
    bool can_read(bool include_uncertain = false) const {
        return include_uncertain || (!verification && confidence >= .8F);
    }
    bool can_draw() const { return can_read() && geometry_valid && ink_fitted; }
};
struct Page { Rect desktop; std::vector<Word> words; };
struct Snapshot {
    RequestToken token;
    std::vector<Page> pages;
    double elapsed_ms{}, gpu_copy_ms{}, copy_receipt_ms{};
    std::uint64_t copy_bytes{};
    unsigned masked_monitors{};
    bool copy_timestamps{};
};

inline Snapshot decode_snapshot(prototype::ipc::Reader& r) {
    Snapshot result;
    result.token = r.token();
    const auto count = r.value<std::uint32_t>();
    if (!count || count > 32) throw std::runtime_error("Invalid snapshot monitor count.");
    std::size_t words{};
    for (unsigned i = 0; i < count; ++i) {
        Page page;
        page.desktop = {r.value<int>(), r.value<int>(), r.value<int>(), r.value<int>()};
        // Rect::valid() is width>0 && height>0 (geometry.cpp); keep in step.
        if (!page.desktop.valid() || page.desktop.width > 30720 || page.desktop.height > 30720)
            throw std::runtime_error("Invalid snapshot display bounds.");
        const auto n = r.value<std::uint32_t>();
        if (n > 32768 || words + n > 65536) throw std::runtime_error("Snapshot text exceeds the result bound.");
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
            if (!std::isfinite(word.confidence) || word.confidence < 0 || word.confidence > 1 || ((flags & ~111U) || ((flags & 64U) && !(flags & 32U))) ||
                word.line > 32768 || word.bounds().empty || foreground > 0xffffff || background > 0xffffff ||
                !prototype::decode_color_flags(has_colors) || !std::isfinite(word.curve_error) || word.curve_error < -1 || word.curve_error > 30720)
                throw std::runtime_error("Invalid recognized text metadata.");
            word.geometry_valid = (flags & 2) == 0;
            word.from_curve = (flags & 4) != 0;
            word.ink_fitted = (flags & 8) != 0;
            word.verification = (flags & 1) != 0 || high_risk_token(word.text);
            word.has_colors = prototype::decode_color_flags(has_colors)->has_colors;
            word.flat_paper = prototype::decode_color_flags(has_colors)->flat_paper;
            word.foreground = foreground;
            word.background = background;
            if (word.from_curve && word.geometry_valid && (word.curve_error < 0 || word.curve_error > 1))
                throw std::runtime_error("Unqualified curved word geometry.");
            if (flags & 32U) {
                if ((flags & 14U)!=8U || !simple_letter_run(word.text))
                    throw std::runtime_error("Invalid recognized text metadata.");
                word.seeded_bands=(flags & 64U)!=0;
                word.letters=read_letter_bands(static_cast<unsigned>(word.text.size()),[&]{ return r.value<LetterBand>(); });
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

inline std::wstring reading_text(const Snapshot& snapshot, bool uncertain) {
    std::wstring text;
    for (std::size_t i = 0; i < snapshot.pages.size(); ++i) {
        const auto& page = snapshot.pages[i];
        text += L"Monitor " + std::to_wstring(i + 1) + L"\n";
        std::optional<unsigned> line;
        for (const auto& word : page.words) {
            if (word.can_read(uncertain)) {
                if (line && *line != word.line) text += L'\n';
                else if (line) text += L' ';
                text += word.text;
                line = word.line;
            }
        }
        text += L"\n\n";
    }
    return text;
}

// Field-identical mirror of reading_fixture::SourceCoverage (source_export.hpp,
// which itself needs Qt only for target tracing).
struct Coverage {
    unsigned monitors{}, recognized_words{}, displayed_words{}, displayed_lines{};
    unsigned uncertain_words{}, geometry_words{}, ink_words{}, curved_words{}, rotated_words{};
    unsigned unsupported_token_words{}, invalid_box_words{}, overlap_words{}, budget_words{};
    unsigned reading_only_words{}, reading_only_ink_words{}, reading_only_curved_words{}, reading_only_rotated_words{};
    unsigned omitted_words() const {
        return uncertain_words + geometry_words + ink_words + curved_words + rotated_words + unsupported_token_words +
               invalid_box_words + overlap_words + budget_words;
    }
    void validate() const {
        if (!monitors || monitors > 32 || recognized_words > 65536 ||
            displayed_words + omitted_words() != recognized_words ||
            displayed_words > reading_fixture::maximum_source_batch_words ||
            displayed_lines > reading_fixture::maximum_source_lines || reading_only_words > displayed_words ||
            reading_only_words != reading_only_ink_words + reading_only_curved_words + reading_only_rotated_words)
            throw std::runtime_error("Invalid native coverage accounting.");
    }
};
struct Export {
    reading_fixture::SourceLines batch;
    Coverage coverage;
};

// Mirror of reading_fixture::export_source_lines without target tracing.
// Identical grouping, half-pixel rounding (ceil(v - .5)), quad retention,
// row-major budget walk (28 + sum(72 + 2*chars) packet estimate), overlap
// rejection and reading-only accounting.
inline Export export_source_lines(const Snapshot& snapshot, bool retain_readable, bool best_effort = false) {
    using namespace reading_fixture;
    Export result;
    auto& counts = result.coverage;
    counts.monitors = static_cast<unsigned>(snapshot.pages.size());
    std::vector<std::vector<SourceLine>> pages(snapshot.pages.size());
    std::vector<ApproximateCandidate> approximations;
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
                            [](wchar_t c) { return unit_is_space(static_cast<std::uint16_t>(c)); })) {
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
            native.origin = counts.recognized_words-1;
            if (retain_readable && word.geometry_valid && word.ink_fitted) {
                for (unsigned i = 0; i < 4; ++i) {
                    native.quad[2 * i] = word.quad[2 * i] - static_cast<float>(x);
                    native.quad[2 * i + 1] = word.quad[2 * i + 1] - static_cast<float>(y);
                }
                native.has_quad = source_projection(native.quad, native.box.width, native.box.height).has_value();
                if (native.has_quad) { native.letters=word.letters; native.seeded_bands=word.seeded_bands; }
                if (!native.has_quad) {
                    native.quad = {};
                    native.drawing = SourceWord::Drawing::unfitted_ink;
                }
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
            auto approximate=retain_readable && best_effort && approximations.size()<maximum_approximate_candidates ? approximate_candidate(native,monitor,word.line,word.from_curve,word.confidence) : std::nullopt;
            try { SourceLine{monitor, {native}}.validate(); }
            catch (const std::exception&) {
                if(approximate){approximate->invalid_original=true;approximations.push_back(std::move(*approximate));}
                ++counts.invalid_box_words;continue;
            }
            if(approximate)approximations.push_back(std::move(*approximate));
            const auto [found, inserted] = group_indices.emplace(word.line, grouped.size());
            if (inserted) grouped.push_back({word.line, {}});
            grouped[found->second].second.push_back(std::move(native));
        }
        for (auto& entry : grouped) {
            auto& words = entry.second;
            std::stable_sort(words.begin(), words.end(),
                             [](const auto& a, const auto& b) { return a.box.x < b.box.x; });
            SourceLine current{monitor, {}};
            const auto commit = [&]() {
                if (!current.words.empty()) {
                    pages[page_index].push_back(std::move(current));
                    ++candidates;
                }
                current = {monitor, {}};
            };
            for (auto& word : words) {
                auto next = current;
                next.words.push_back(word);
                try { next.validate(); }
                catch (const std::exception&) { commit(); next = {monitor, {word}}; }
                current = std::move(next);
            }
            commit();
        }
    }
    std::vector<SourceBox> accepted_boxes;
    std::vector<const SourceWord*> neighbour_words;
    // Bound look-ahead work independently of the raw snapshot cap. Above
    // this size retain the established omission policy rather than spending
    // unbounded work trying to rescue overlapping targets.
    std::vector<SourceBox> neighbour_boxes;bool rescue_bounded=true;
    bool any_styled{};
    for(const auto& page:pages)for(const auto& line:page)for(const auto& word:line.words)any_styled=any_styled || word.has_style();
    const std::uint64_t word_overhead=any_styled?76:72;
    std::uint64_t candidate_pixels{},candidate_characters{},candidate_words{},candidate_bytes=8;
    for(const auto& page:pages)for(const auto& line:page) {
        const auto b=line.bounds();candidate_pixels+=std::uint64_t(b.width)*b.height;
        candidate_characters+=line.text().size();candidate_words+=line.words.size();candidate_bytes+=28;
        for(const auto& word:line.words) {
            candidate_bytes+=word_overhead+2*word.text.size()+4*word.letters.count;
            if(neighbour_boxes.size()<maximum_source_batch_words*2){neighbour_boxes.push_back(word.box);neighbour_words.push_back(&word);}
            else rescue_bounded=false;
        }
    }
    const bool all_candidates_fit=candidates<=maximum_source_lines && candidate_words<=maximum_source_batch_words &&
        candidate_pixels<=maximum_source_batch_pixels && candidate_characters<=maximum_source_batch_characters && candidate_bytes<=maximum_source_batch_bytes;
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
            std::int64_t common_top=candidate.monitor.y,common_bottom=candidate.monitor.bottom();
            for (const auto& word : candidate.words) {
                common_top=std::max(common_top,std::int64_t(word.box.y));
                common_bottom=std::min(common_bottom,word.box.bottom());
            }
            for (const auto& word : candidate.words) {
                if(retain_readable && rescue_bounded && all_candidates_fit && !word.can_draw() && word.text.size()<=2 &&
                    reading_fixture::isolated_fitted_word_covers_reading_fragment(word,neighbour_words)) {
                    redundant_fragments.insert(word.origin);
                    ++counts.overlap_words;continue;
                }
                if(retain_readable && rescue_bounded && all_candidates_fit && reading_fixture::fitted_partial_reading(word,neighbour_words)) {
                    redundant_fragments.insert(word.origin);
                    ++counts.overlap_words;continue;
                }
                const auto& box = word.box;
                const bool overlap = std::any_of(accepted_boxes.begin(), accepted_boxes.end(), [&](const auto& other) {
                    return box.x < other.right() && other.x < box.right() && box.y < other.bottom() && other.y < box.bottom();
                });
                if (overlap) {
                    if (const auto reading = retain_readable && rescue_bounded ? reading_fixture::reading_overlap_fallback(word, accepted_boxes,common_top,common_bottom,neighbour_boxes) : std::nullopt) {
                        selected.words.push_back(*reading);
                        common_top=std::max(common_top,std::int64_t(reading->box.y));
                        common_bottom=std::min(common_bottom,reading->box.bottom());
                    }
                    else ++counts.overlap_words;
                }
                else selected.words.push_back(word);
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
    if(retain_readable && best_effort) {
        std::erase_if(approximations,[&](const auto& item){return redundant_fragments.contains(item.word.origin);});
        const auto completed=complete_approximate_drawing(result.batch,approximations,counts.budget_words==0);
        for(const auto& word:completed.promoted){
            --counts.reading_only_words;
            if(word.drawing==SourceWord::Drawing::unfitted_ink)--counts.reading_only_ink_words;
            else if(word.drawing==SourceWord::Drawing::curved)--counts.reading_only_curved_words;
            else --counts.reading_only_rotated_words;
        }
        for(const auto index:completed.added){
            const auto& item=approximations[index];auto& reason=item.invalid_original?counts.invalid_box_words:counts.overlap_words;
            if(!reason)throw std::runtime_error("Invalid approximate native coverage adjustment.");
            --reason;++counts.displayed_words;
        }
    }
    counts.displayed_lines = static_cast<unsigned>(result.batch.lines.size());
    counts.validate();
    if (!result.batch.lines.empty()) result.batch.validate();
    return result;
}

// Mirror of the oracle's narrow --native-source-line-stdout diagnostic.
// Note its floor/ceil rounding, which deliberately differs from the batch
// export's half-pixel rule; both are reproduced as-is.
inline std::vector<reading_fixture::SourceLine> source_candidates(const Snapshot& snapshot) {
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
                                 [](wchar_t c) { return unit_is_space(static_cast<std::uint16_t>(c)); })) {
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

inline std::vector<std::byte> source_line(const Snapshot& snapshot) {
    const auto candidates = source_candidates(snapshot);
    if (candidates.empty()) throw std::runtime_error("No eligible native source line.");
    const auto selected = std::find_if(candidates.begin(), candidates.end(),
                                       [](const auto& line) { return line.words.size() > 1; });
    return reading_fixture::encode_source_line(selected == candidates.end() ? candidates.front() : *selected);
}

// OAN1 packet assembly identical to snapshot_check --native-app-stdout.
// Constants bind to src/native/snapshot_wire.hpp (snapshot_magic,
// maximum_document_characters, 48-byte header); the broker's
// native_snapshot() re-validation and the differential suite both fail
// loudly if these ever drift.
inline constexpr std::uint32_t oan1_magic = 0x314e414f;
inline constexpr std::size_t maximum_document_characters = 524288;
struct Oan1Header {
    std::uint32_t magic{oan1_magic}, source_bytes{}, document_characters{}, recognized{}, uncertain{}, words{}, lines{}, reserved{};
    std::uint64_t session{}, request{};
};
static_assert(sizeof(Oan1Header) == 48);
static_assert(sizeof(wchar_t) == 2);

struct EncodedAppStdout {
    int code{}; // 0 ok, 2 document exceeds bound (mirrors oracle exit 2)
    std::vector<std::byte> bytes;
};
inline EncodedAppStdout encode_app_stdout(const Snapshot& value) {
    std::size_t words{};
    for (const auto& page : value.pages) words += page.words.size();
    const auto exported = export_source_lines(value, true, true);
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
            if (word.can_read()) target.words.push_back({origin, word.line, word.text});
            ++origin;
        }
    }
    const auto document = accepted ? reading_fixture::block_reading_text(exported.batch, document_pages) : std::wstring{};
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
    const auto append = [&](const void* data, std::size_t size) {
        const auto* b = static_cast<const std::byte*>(data);
        out.bytes.insert(out.bytes.end(), b, b + size);
    };
    append(&header, sizeof(header));
    append(source.data(), source.size());
    append(document.data(), document.size() * 2);
    return out;
}

} // namespace okuread::native_decode
