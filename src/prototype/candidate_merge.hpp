#pragma once
// Pure, CUDA-free candidate merging, seam-sliver pruning, long-line window
// splitting, and word deduplication shared by Windows (pipeline.cpp) and
// Linux (src/gpu/ocr_pipeline.cpp).
#include "candidate_geometry.hpp"
#include "ocr_word.hpp"
#include <okuread/prototype/snapshot_limits.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <span>
#include <stdexcept>
#include <vector>

namespace okuread::prototype {

inline constexpr std::size_t maximum_candidates = 16384;
inline constexpr std::size_t maximum_words = snapshot_limits::words_per_display;

struct TileObservationProvenance {
    bool in_valid_roi{};
    bool edge{};
    bool clipped{};
    unsigned char cut{};
    DetectionTileEnds tile_ends;
};

// Shared tile-border provenance matching pipeline_detect.cpp: rejects
// detections whose centre lies in the 32-pixel padded margin beyond roi,
// flags 8-pixel tile borders for cross-tile continuation, and records
// 0.5-pixel internal cuts and inner tile ends.
inline TileObservationProvenance tile_edge_provenance(const gpu::Quad& tile_local_quad,
                                                      gpu::Region roi,
                                                      int image_width,
                                                      int image_height,
                                                      int scale, int divisor = 1) noexcept {
    TileObservationProvenance out;
    const auto box = bounds(tile_local_quad.xy);
    if ((box.left + box.right) * 0.5F >= static_cast<float>(roi.width) ||
        (box.top + box.bottom) * 0.5F >= static_cast<float>(roi.height)) {
        return out;
    }
    out.in_valid_roi = true;
    out.edge = box.left < 8 || box.top < 8 ||
               box.right > static_cast<float>(roi.width) - 8 ||
               box.bottom > static_cast<float>(roi.height) - 8;
    const int scaled_w = (image_width * scale + divisor - 1) / divisor;
    const int scaled_h = (image_height * scale + divisor - 1) / divisor;
    if (roi.x > 0 && box.left <= 0.5F) out.cut |= seam_cut_left;
    if (roi.y > 0 && box.top <= 0.5F) out.cut |= seam_cut_top;
    if (roi.x + roi.width < scaled_w && box.right >= static_cast<float>(roi.width) - 0.5F) out.cut |= seam_cut_right;
    if (roi.y + roi.height < scaled_h && box.bottom >= static_cast<float>(roi.height) - 0.5F) out.cut |= seam_cut_bottom;
    out.clipped = out.cut != 0;
    const float qs = static_cast<float>(scale) / static_cast<float>(divisor);
    if (roi.x > 0 && box.left < 8) out.tile_ends.left = static_cast<float>(roi.x) / qs;
    if (roi.x + roi.width < scaled_w && box.right > static_cast<float>(roi.width) - 8) {
        out.tile_ends.right = static_cast<float>(roi.x + roi.width) / qs;
    }
    return out;
}

inline int seam_piece(const Candidate& previous, const Candidate& candidate) noexcept {
    if (seam_piece_continues_line(previous.quad, previous.edge, candidate.quad, candidate.edge)) return 1;
    if (seam_piece_continues_line(candidate.quad, candidate.edge, previous.quad, previous.edge)) return 2;
    return 0;
}

inline gpu::Quad union_frame(const gpu::Quad& a, const gpu::Quad& b) {
    auto result = a;
    const float w = std::max(1.0F, width(a));
    const float ux = (a.xy[2] - a.xy[0]) / w, uy = (a.xy[3] - a.xy[1]) / w, vx = -uy, vy = ux;
    float u0 = 1e20F, u1 = -1e20F, v0 = 1e20F, v1 = -1e20F;
    for (const auto* points : {a.xy, b.xy}) {
        for (int i = 0; i < 4; ++i) {
            const auto u = points[i * 2] * ux + points[i * 2 + 1] * uy;
            const auto v = points[i * 2] * vx + points[i * 2 + 1] * vy;
            u0 = std::min(u0, u);
            u1 = std::max(u1, u);
            v0 = std::min(v0, v);
            v1 = std::max(v1, v);
        }
    }
    for (int i = 0; i < 4; ++i) {
        const auto u = (i == 0 || i == 3) ? u0 : u1;
        const auto v = i < 2 ? v0 : v1;
        result.xy[i * 2] = u * ux + v * vx;
        result.xy[i * 2 + 1] = u * uy + v * vy;
    }
    result.score = std::min(a.score, b.score);
    result.validWidth = std::max(1, static_cast<int>(std::ceil(48 * (u1 - u0) / std::max(1.0F, v1 - v0))));
    return result;
}

inline void collect(std::vector<Candidate>& output, Index& index, Candidate candidate, bool join_seam_pieces = false) {
    auto box = bounds(candidate.quad.xy);
    Box search{box.left - 4, box.top - 4, box.right + 4, box.bottom + 4};
    for (const auto i : index.nearby(search)) {
        auto& previous = output[i];
        const bool closed_gap = join_seam_pieces &&
            ((previous.edge && !candidate.edge && closed_tile_gap(previous.quad, previous.tile_ends, candidate.quad)) ||
             (candidate.edge && !previous.edge && closed_tile_gap(candidate.quad, candidate.tile_ends, previous.quad)));
        const bool opposite_cuts = ((previous.cut & seam_cut_top) && (candidate.cut & seam_cut_bottom)) ||
                                   ((previous.cut & seam_cut_bottom) && (candidate.cut & seam_cut_top));
        if (compatible_detection_frames(previous.quad, previous.edge, candidate.quad, candidate.edge, !closed_gap, opposite_cuts)) {
            if (complete_detection_covers_fragment(candidate.quad, candidate.edge, previous.quad, previous.edge)) {
                previous.quad = candidate.quad;
                previous.edge = false;
                previous.reframed = candidate.reframed;
                previous.clipped = false;
                previous.cut = 0;
            } else if (!complete_detection_covers_fragment(previous.quad, previous.edge, candidate.quad, candidate.edge)) {
                // Re-frame only a short clipped fragment beside a dominant
                // observation. Comparable halves retain their corner geometry.
                const bool reframe = previous.reframed || candidate.reframed ||
                    provisional_edge_fragment(previous.quad, previous.edge, candidate.quad, candidate.edge);
                if (reframe) previous.quad = union_continuation_frames(previous.quad, candidate.quad);
                else previous.quad = width(previous.quad) >= width(candidate.quad)
                    ? union_frame(previous.quad, candidate.quad)
                    : union_frame(candidate.quad, previous.quad);
                previous.reframed = reframe;
                previous.edge = previous.edge && candidate.edge;
                previous.clipped = previous.edge && (previous.clipped || candidate.clipped);
                previous.cut = previous.clipped ? static_cast<unsigned char>(previous.cut | candidate.cut)
                                                : static_cast<unsigned char>(0);
            }
        } else if (const int seam = join_seam_pieces ? seam_piece(previous, candidate) : 0; seam) {
            // The anchor keeps its frame and band; the piece only lengthens it.
            if (seam == 1) previous.quad = union_seam_piece(previous.quad, candidate.quad);
            else {
                previous.quad = union_seam_piece(candidate.quad, previous.quad);
                previous.reframed = candidate.reframed;
            }
            previous.clipped = previous.clipped || candidate.clipped;
            previous.cut |= candidate.cut;
        } else {
            continue;
        }
        if (previous.edge) previous.tile_ends.include(candidate.tile_ends);
        else previous.tile_ends = {};
        previous.recognition_retry = previous.recognition_retry || candidate.recognition_retry;
        previous.fragment_retry = previous.fragment_retry || candidate.fragment_retry;
        index.add(bounds(previous.quad.xy), i);
        return;
    }
    if (output.size() >= maximum_candidates) {
        throw std::length_error("The screen has more text regions than this prototype can safely process.");
    }
    index.add(box, output.size());
    output.push_back(candidate);
}

// A cut sliver of a letter that lies inside another primary line is read by
// that line's crop; read on its own it speaks a stray letter
// (seam_sliver_inside_line). Runs once every tile, atlas slot and seam
// window is collected.
inline void drop_seam_slivers(std::vector<Candidate>& candidates) {
    Index index;
    for (std::size_t i = 0; i < candidates.size(); ++i) index.add(bounds(candidates[i].quad.xy), i);
    std::vector<bool> gone(candidates.size());
    bool any{};
    for (std::size_t j = 0; j < candidates.size(); ++j) {
        const auto& piece = candidates[j];
        // A detector sliver can contain a complete short label. Only prune
        // pieces already assigned to a geometrically validated seam window.
        if (!piece.cut || !piece.seam_group) continue;
        const auto box = bounds(piece.quad.xy);
        for (const auto i : index.nearby({box.left - 4, box.top - 4, box.right + 4, box.bottom + 4})) {
            if (i == j || gone[i] || piece.seam_group != candidates[i].seam_group ||
                piece.seam_window != candidates[i].seam_window ||
                !seam_sliver_inside_line(candidates[i].quad, piece.quad, piece.cut)) continue;
            auto& line = candidates[i];
            line.recognition_retry = line.recognition_retry || piece.recognition_retry;
            line.fragment_retry = line.fragment_retry || piece.fragment_retry;
            gone[j] = any = true;
            break;
        }
    }
    if (!any) return;
    std::size_t kept = 0;
    for (std::size_t i = 0; i < candidates.size(); ++i) {
        if (!gone[i]) candidates[kept++] = candidates[i];
    }
    candidates.resize(kept);
}

inline bool split_stylized_line(const Candidate& a, const Candidate& b) {
    // Differently slanted glyph clusters can split one otherwise flat label.
    // Retry the source pixels as a whole; do not concatenate OCR strings or
    // alter either primary detection before the retry has been recognized.
    if (a.quad.ribbon.valid || b.quad.ribbon.valid || a.quad.ribbon.unsupported || b.quad.ribbon.unsupported) return false;
    const auto aw = width(a.quad), bw = width(b.quad), ah = height(a.quad), bh = height(b.quad);
    if (aw < 2 || bw < 2 || ah < 2 || bh < 2 || ah > bh * 2 || bh > ah * 2) return false;
    const auto ax = (a.quad.xy[2] - a.quad.xy[0]) / aw, ay = (a.quad.xy[3] - a.quad.xy[1]) / aw;
    const auto bx = (b.quad.xy[2] - b.quad.xy[0]) / bw, by = (b.quad.xy[3] - b.quad.xy[1]) / bw;
    const auto cosine = ax * bx + ay * by;
    if (ax < .9F || bx < .9F || cosine < .9F || cosine >= .985F) return false;
    const auto aa = bounds(a.quad.xy), bb = bounds(b.quad.xy);
    const auto h = std::min(aa.bottom - aa.top, bb.bottom - bb.top), w = std::min(aa.right - aa.left, bb.right - bb.left);
    const auto overlap_x = std::min(aa.right, bb.right) - std::max(aa.left, bb.left);
    const auto overlap_y = std::min(aa.bottom, bb.bottom) - std::max(aa.top, bb.top);
    const auto combined_w = std::max(aa.right, bb.right) - std::min(aa.left, bb.left);
    const auto combined_h = std::max(aa.bottom, bb.bottom) - std::min(aa.top, bb.top);
    if (!(overlap_x >= -.1F * h && overlap_x <= .35F * w && overlap_y >= .7F * h && combined_w >= 2.5F * combined_h)) return false;
    // Where the two halves meet horizontally, their centrelines must stay on
    // one text band; tilted neighbouring lines whose upright boxes overlap
    // have vertically separated meeting ends.
    const float meet_x = (std::min(aa.right, bb.right) + std::max(aa.left, bb.left)) * .5F;
    const auto y_at = [](const gpu::Quad& q, float x) {
        const float x0 = (q.xy[0] + q.xy[6]) * .5F, y0 = (q.xy[1] + q.xy[7]) * .5F;
        const float x1 = (q.xy[2] + q.xy[4]) * .5F, y1 = (q.xy[3] + q.xy[5]) * .5F;
        const float dx = x1 - x0;
        const float t = dx > 1e-3F ? std::clamp((x - x0) / dx, 0.0F, 1.0F) : .5F;
        return y0 + t * (y1 - y0);
    };
    return std::abs(y_at(a.quad, meet_x) - y_at(b.quad, meet_x)) <= .5F * std::max(ah, bh);
}

inline std::vector<gpu::Quad> windows(const gpu::Quad& q) {
    std::vector<gpu::Quad> result;
    const auto w = width(q), h = height(q);
    if (h < 1 || w / h <= 20) return {q};
    // Fixed 1024-wide recognizer inputs need enough windows for any source
    // width. Do not silently cap a very wide display at eight crops or add an
    // aggressively compressed whole-line reading alongside its detail crops.
    const int n = std::max(2, static_cast<int>(std::ceil((w / h - 8) / 12)));
    if (n > 4096) throw std::length_error("A detected line exceeds the prototype's bounded recognition window count.");
    const auto span = std::max(20.0F, (w / h + 8 * (n - 1)) / n);
    const auto fraction = std::min(1.0F, span * h / w);
    for (int i = 0; i < n; ++i) {
        const float start = i * (1 - fraction) / (n - 1);
        const float end = start + fraction;
        auto part = q;
        for (int axis = 0; axis < 2; ++axis) {
            part.xy[axis] = q.xy[axis] * (1 - start) + q.xy[2 + axis] * start;
            part.xy[2 + axis] = q.xy[axis] * (1 - end) + q.xy[2 + axis] * end;
            part.xy[4 + axis] = q.xy[6 + axis] * (1 - end) + q.xy[4 + axis] * end;
            part.xy[6 + axis] = q.xy[6 + axis] * (1 - start) + q.xy[4 + axis] * start;
        }
        if (q.ribbon.valid) {
            part.ribbon.start = q.ribbon.start + (q.ribbon.end - q.ribbon.start) * start;
            part.ribbon.end = q.ribbon.start + (q.ribbon.end - q.ribbon.start) * end;
            for (int k = 0; k < 4; ++k) {
                const auto p = part.ribbon.At(k == 0 || k == 3 ? 0 : 1, k < 2 ? 0 : 1);
                part.xy[k * 2] = static_cast<float>(p.x);
                part.xy[k * 2 + 1] = static_cast<float>(p.y);
            }
        }
        part.validWidth = std::max(1, static_cast<int>(std::ceil(48 * width(part) / std::max(height(part), 1.0F))));
        gpu::SetCutEdges(part, i > 0, i + 1 < n);
        result.push_back(part);
    }
    return result;
}

// The frame a refused curve keeps from being painted over. Pulling single
// corners of a tilted frame back to the display edge cuts away ink that is
// still visible, so such a frame protects its whole upright box.
inline std::array<float, 8> protected_frame(const gpu::Quad& q,bool cut_by_display) {
    std::array<float, 8> frame{};
    std::copy(std::begin(q.xy), std::end(q.xy), frame.begin());
    if (!cut_by_display) return frame;
    const auto b = bounds(q.xy);
    return {b.left, b.top, b.right, b.top, b.right, b.bottom, b.left, b.bottom};
}

inline bool overlaps_privacy(const Word& word, std::span<const gpu::Region> masks) {
    const auto box = bounds(word.quad.data());
    return std::any_of(masks.begin(), masks.end(), [&](const auto& mask) {
        return box.right > mask.x && box.bottom > mask.y &&
               box.left < mask.x + mask.width && box.top < mask.y + mask.height;
    });
}

inline void collect_word(std::vector<Word>& output, Index& index, Word word, bool reading_fallback = false) {
    const auto box = bounds(word.quad.data());
    const float word_area = quad_area(word.quad.data());
    if (reading_fallback && verified_reading(word.confidence, word.needs_verification)) {
        std::vector<std::size_t> fragments;
        for (const auto i : index.nearby(box)) {
            const auto& previous = output[i];
            if (previous.text.empty()) continue;
            const auto old = bounds(previous.quad.data());
            const bool agrees = word.text.size() > previous.text.size() &&
                std::search(word.text.begin(), word.text.end(), previous.text.begin(), previous.text.end(),
                            [](unsigned char a, unsigned char b) {
                                const auto fold = [](unsigned char c) { return c >= 'A' && c <= 'Z' ? c + ('a' - 'A') : int(c); };
                                return fold(a) == fold(b);
                            }) != word.text.end();
            const float old_area = quad_area(previous.quad.data());
            if (agrees && area(box) >= 1.25F * area(old) && intersection(box, old) >= .8F * area(old) &&
                word_area >= 1.25F * old_area &&
                quad_intersection(word.quad.data(), previous.quad.data()) >= .35F * old_area) fragments.push_back(i);
        }
        if (fragments.size() >= 2) {
            // All removed observations agree with the independently recognized
            // larger word. Retain indices until recognition finishes so the
            // spatial index never references moved or freed entries.
            for (const auto i : fragments) output[i].text.clear();
            index.add(box, output.size());
            output.push_back(std::move(word));
            return;
        }
    }
    for (const auto i : index.nearby(box)) {
        auto& previous = output[i];
        const auto old = bounds(previous.quad.data());
        if (previous.text.empty()) continue;
        if (intersection(box, old) < .5F * std::min(area(box), area(old))) continue;
        const float old_area = quad_area(previous.quad.data());
        const float q_overlap = quad_intersection(word.quad.data(), previous.quad.data());
        if (q_overlap < .25F * std::min(word_area, old_area)) continue;
        if (reading_fallback && verified_reading(word.confidence, word.needs_verification) &&
            word.confidence >= previous.confidence && intersection(box, old) >= .8F * area(old) &&
            q_overlap >= .35F * old_area &&
            ((word.text.size() > previous.text.size() && word.text.find(previous.text) != std::string::npos) ||
             (!previous.geometry_valid && area(box) >= 1.25F * area(old)))) {
            // A qualified whole-word retry supersedes its earlier overlapping
            // suffix, rather than letting that suffix hide the complete word.
            previous = std::move(word);
            index.add(box, i);
            return;
        }
        if (word.text == previous.text) {
            if ((word.geometry_valid && !previous.geometry_valid) ||
                (word.from_curve && word.geometry_valid && !previous.from_curve) ||
                (word.from_curve == previous.from_curve && word.confidence > previous.confidence)) {
                previous = std::move(word);
                index.add(box, i);
            }
            return;
        }
        // A larger phrase may legitimately overlap individual CTC words; keep
        // only the clearer overlapping reading, never concatenate guesses.
        if (intersection(box, old) > .7F * std::max(area(box), area(old)) &&
            q_overlap > .35F * std::max(word_area, old_area)) {
            if (word.confidence > previous.confidence + .05F) {
                previous = std::move(word);
                index.add(box, i);
            } else if (std::abs(word.confidence - previous.confidence) <= .05F) {
                previous.needs_verification = true;
            }
            return;
        }
    }
    if (output.size() >= maximum_words) {
        throw std::length_error("Recognized text exceeds this prototype's safe result bound.");
    }
    index.add(box, output.size());
    output.push_back(std::move(word));
}

} // namespace okuread::prototype
