// Portable, CUDA-free, PCH-free OCR policy, candidate merge, and worker-to-decoder
// wire tests. Runs identically on Windows (MSVC) and Linux (GCC/Clang) to prove
// shared OCR geometry, recognition policy, and ORP3->OAN1 wire encoding stay
// unified without pulling in CUDA, Vulkan, ncnn, or Win32 headers.
#include "ocr_word.hpp"
#include "detection_merge.hpp"
#include "candidate_geometry.hpp"
#include "candidate_merge.hpp"
#include "large_type.hpp"
#include "verified_region.hpp"
#include "recognition_words.hpp"
#include "recognition_trials.hpp"
#include "recognition_schedule.hpp"
#include "recognition_results.hpp"
#include "retry_parity.hpp"
#include "compact_retries.hpp"
#include "worker_word_wire.hpp"
#include "worker_snapshot_wire.hpp"
#include "snapshot_native.hpp"
#include <okuread/prototype/ocr_types.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <span>
#include <string>
#include <vector>
#if defined(_MSC_VER) && defined(_DEBUG)
#include <crtdbg.h>
#endif

namespace {
using namespace okuread;
using namespace okuread::prototype;

int failures = 0;
int assertions = 0;

bool check(bool condition, const char* name) {
    ++assertions;
    if (!condition) {
        ++failures;
        std::fprintf(stderr, "FAIL %s\n", name);
    }
    return condition;
}

gpu::Quad rect_quad(float x0, float y0, float x1, float y1, int valid_width = 0) {
    gpu::Quad q{};
    q.xy[0] = x0; q.xy[1] = y0;
    q.xy[2] = x1; q.xy[3] = y0;
    q.xy[4] = x1; q.xy[5] = y1;
    q.xy[6] = x0; q.xy[7] = y1;
    q.score = 0.95F;
    q.validWidth = valid_width > 0 ? valid_width : std::max(1, static_cast<int>(std::ceil(48.0F * (x1 - x0) / std::max(1.0F, y1 - y0))));
    return q;
}

void ocr_types_and_word_contract() {
    gpu::Quad label = rect_quad(0, 0, 240, 22, 320);
    for (bool left : {false, true}) {
        for (bool right : {false, true}) {
            gpu::SetCutEdges(label, left, right);
            check(gpu::CanNormalizeLabel(label) && !gpu::StackCells(label) &&
                  gpu::WholeWindow(label) == (!left && !right),
                  "cuts preserve label normalization eligibility");
        }
    }
    gpu::SetStackCells(label, 5);
    check(!gpu::CanNormalizeLabel(label) && gpu::StackCells(label) == 5 && !gpu::CutEdges(label),
          "stacked cells disable label normalization");
    gpu::ClearStageEncoding(label);
    label.xy[7] = 23.0F;
    check(!gpu::CanNormalizeLabel(label), "quads taller than 22 px skip label normalization");
    label.xy[7] = 20.0F;
    label.ribbon.valid = true;
    check(!gpu::CanNormalizeLabel(label), "curved ribbons skip label normalization");

    Word word{};
    word.text = "PLAY";
    word.quad = {10, 20, 110, 20, 110, 50, 10, 50};
    word.search_quad = {6, 16, 114, 16, 114, 54, 6, 54};
    word.confidence = 0.96F;
    word.ink_fitted = true;
    word.reading_fallback = true;
    word.colors.valid = 1;
    gpu::OrientedFit fit{};
    fit.u0 = 4; fit.u1 = 104; fit.v0 = 4; fit.v1 = 34;
    fit.fitted = 1; fit.propagationComplete = 1;
    fit.reason = gpu::OrientedFitReason::Fitted;
    check(qualified_unwarped_ink(word, fit, 1920, 1080), "valid unwarped ink fit qualifies");
    check(qualified_flat_fallback(word, fit, 1920, 1080), "valid flat fallback qualifies");
    word.reading_fallback = false;
    check(!qualified_flat_fallback(word, fit, 1920, 1080), "non-fallback word fails flat fallback check");
    word.from_curve = true;
    check(!qualified_unwarped_ink(word, fit, 1920, 1080), "curved word rejected by unwarped ink check");

    const auto mapped = fitted_quad(word.search_quad, fit);
    check(std::abs(mapped[0] - 10.0) < 1e-4 && std::abs(mapped[2] - 110.0) < 1e-4 &&
          std::abs(mapped[1] - 20.0) < 1e-4 && std::abs(mapped[5] - 50.0) < 1e-4,
          "fitted_quad maps local fit coordinates bilinearly");

    const std::array<double, 8> tilted_q{10, 20, 210, 24, 210, 48, 10, 44};
    const std::array<double, 8> upright_q{10, 22, 210, 22, 210, 44, 10, 44};
    check(upright_refit_candidate(tilted_q), "near-flat tilted box is an upright refit candidate");
    gpu::OrientedFit tilted_fit{};
    tilted_fit.u0 = 5; tilted_fit.u1 = 205; tilted_fit.v0 = 3; tilted_fit.v1 = 27;
    tilted_fit.fitted = 1; tilted_fit.propagationComplete = 1;
    tilted_fit.reason = gpu::OrientedFitReason::Fitted;
    gpu::OrientedFit upright_fit = tilted_fit;
    upright_fit.v0 = 4; upright_fit.v1 = 26;
    check(prefer_upright_fit(tilted_fit, tilted_q, upright_fit, upright_q, 32.0),
          "shorter centred upright fit replaces slightly tilted fit");
    upright_fit.v0 = 0.5;
    check(!prefer_upright_fit(tilted_fit, tilted_q, upright_fit, upright_q, 32.0),
          "clipped upright fit touching search top is rejected");
}

void candidate_merge_and_seam_contract() {
    // 1. Tile provenance: padding rejection, odd origins, border/cut classification.
    const gpu::Region odd_roi{845, 0, 865, 960};
    const gpu::Quad in_padding = rect_quad(870, 100, 920, 124);
    check(!tile_edge_provenance(in_padding, odd_roi, 2560, 1440, 2).in_valid_roi,
          "detection centred in padded tensor margin is rejected");
    const gpu::Quad left_cut = rect_quad(0.2F, 100, 80, 124);
    const auto prov = tile_edge_provenance(left_cut, odd_roi, 2560, 1440, 2);
    check(prov.in_valid_roi && prov.edge && prov.clipped && (prov.cut & seam_cut_left) != 0 &&
          std::abs(prov.tile_ends.left - 422.5F) < 1e-4F,
          "odd-origin internal left cut records exact float tile end");

    // 2. Shared collect() orchestration: merge seam halves, replace fragment with complete,
    //    and prevent stale edge bits from bridging closed tile gaps.
    std::vector<Candidate> candidates;
    Index index;
    const gpu::Quad left_half = rect_quad(800, 100, 960, 130);
    const gpu::Quad right_half = rect_quad(940, 100, 1140, 130);
    Candidate c_left{};
    c_left.quad = left_half;
    c_left.edge = true;
    c_left.clipped = true;
    c_left.cut = seam_cut_right;
    c_left.tile_ends = {900.0F, 960.0F};
    Candidate c_right{};
    c_right.quad = right_half;
    c_right.edge = true;
    c_right.clipped = true;
    c_right.cut = seam_cut_left;
    c_right.tile_ends = {940.0F, 1140.0F};
    collect(candidates, index, c_left, true);
    collect(candidates, index, c_right, true);
    if (!check(candidates.size() == 1, "collect merges compatible clipped halves across seam")) return;
    const Box merged_box = bounds(candidates[0].quad.xy);
    check(merged_box.left <= 800.1F && merged_box.right >= 1139.9F,
          "collected seam union spans both halves");

    // Complete interior detection covering a seam fragment supersedes it cleanly.
    std::vector<Candidate> cover_list;
    Index cover_index;
    Candidate frag{};
    frag.quad = rect_quad(920, 200, 980, 224);
    frag.edge = true;
    frag.clipped = true;
    frag.cut = seam_cut_right;
    Candidate complete{};
    complete.quad = rect_quad(860, 200, 1040, 224);
    complete.edge = false;
    check(complete_detection_covers_fragment(complete.quad, false, frag.quad, true),
          "complete_detection_covers_fragment detects interior observation covering fragment");
    collect(cover_list, cover_index, frag, true);
    collect(cover_list, cover_index, complete, true);
    if (!check(cover_list.size() == 1 && !cover_list[0].edge && !cover_list[0].clipped,
               "collect lets complete interior detection replace seam fragment")) return;

    // 3. Turned seam piece continuation & seam sliver pruning.
    const gpu::Quad wide_caption = rect_quad(200, 300, 500, 340);
    gpu::Quad turned_end{};
    turned_end.xy[0] = 490; turned_end.xy[1] = 300;
    turned_end.xy[2] = 490; turned_end.xy[3] = 340;
    turned_end.xy[4] = 524; turned_end.xy[5] = 340;
    turned_end.xy[6] = 524; turned_end.xy[7] = 300;
    check(seam_piece_continues_line(wide_caption, true, turned_end, true),
          "seam_piece_continues_line accepts turned caption end piece");
    const gpu::Quad extended = union_seam_piece(wide_caption, turned_end);
    check(bounds(extended.xy).right > 505.0F, "union_seam_piece extends caption along its frame");

    const gpu::Quad sliver = rect_quad(470, 302, 482, 338);
    check(seam_sliver_inside_line(wide_caption, sliver, seam_cut_right),
          "seam_sliver_inside_line catches clipped end-letter sliver inside line");
    std::vector<Candidate> sliver_list;
    Candidate line_cand{};
    line_cand.quad = wide_caption;
    line_cand.seam_group = 1;
    Candidate sliver_cand{};
    sliver_cand.quad = sliver;
    sliver_cand.cut = seam_cut_right;
    sliver_cand.seam_group = 1;
    sliver_list.push_back(line_cand);
    sliver_list.push_back(sliver_cand);
    drop_seam_slivers(sliver_list);
    check(sliver_list.size() == 1, "drop_seam_slivers removes interior clipped sliver");

    // 4. Seam window judgement and replacement.
    const gpu::Quad det_whole = rect_quad(100, 500, 420, 552);
    const std::array<SeamPiece, 2> halves{{
        {rect_quad(100, 500, 420, 528), seam_cut_bottom, true},
        {rect_quad(100, 524, 420, 552), seam_cut_top, true},
    }};
    const auto judgement = seam_window_judge(det_whole, halves, {}, 1);
    check(judgement.verdict == SeamVerdict::agrees, "seam_window_judge accepts whole replacement of split halves");
    const std::array<gpu::Quad, 1> accepted{det_whole};
    check(seam_window_replaced(halves[0].quad, halves[0].cut, accepted),
          "seam_window_replaced marks covered split half as replaced");

    // 5. Long-line window splitting sets CutEdges properly.
    const gpu::Quad long_line = rect_quad(0, 600, 800, 624); // aspect 33.3 > 20
    const auto split = windows(long_line);
    if (!check(split.size() >= 2, "windows splits wide line (>20:1 aspect) into overlapping crops")) return;
    check(gpu::CutEdges(split.front()) == gpu::window_cut_right &&
          gpu::CutEdges(split.back()) == gpu::window_cut_left,
          "split recognition windows carry exact left/right cut-edge flags");

    // 6. collect_word deduplication (identical text upgrades confidence, conflicting overlap flags verification).
    std::vector<Word> collected_words;
    Index word_index;
    Word w1{};
    w1.text = "Health";
    w1.quad = {50, 50, 130, 50, 130, 70, 50, 70};
    w1.confidence = 0.88F;
    Word w2 = w1;
    w2.confidence = 0.96F;
    collect_word(collected_words, word_index, w1);
    collect_word(collected_words, word_index, w2);
    if (!check(collected_words.size() == 1 && collected_words[0].confidence == 0.96F,
               "collect_word deduplicates identical overlapping word keeping higher confidence")) return;
    Word w3 = w1;
    w3.text = "Wealth";
    w3.confidence = 0.95F;
    collect_word(collected_words, word_index, w3);
    check(collected_words.size() == 1 && collected_words[0].needs_verification,
          "collect_word flags close-confidence conflicting overlap for verification");

    // 7. Tilted multi-line overlap contracts: share_text_band, collect, collect_word,
    //    split_stylized_line, flat_retry, veto/prune, seam_windows, seam_window_overlaps_curve.
    const auto rotated_quad = [](float cx, float cy, float w, float h, float degrees) {
        const float r = degrees * 3.14159265F / 180.0F;
        const float ux = std::cos(r), uy = std::sin(r), vx = -uy, vy = ux;
        const float hw = w * 0.5F, hh = h * 0.5F;
        gpu::Quad q{};
        const float pts[8]{
            cx - hw * ux - hh * vx, cy - hw * uy - hh * vy,
            cx + hw * ux - hh * vx, cy + hw * uy - hh * vy,
            cx + hw * ux + hh * vx, cy + hw * uy + hh * vy,
            cx - hw * ux + hh * vx, cy - hw * uy + hh * vy,
        };
        std::copy(std::begin(pts), std::end(pts), q.xy);
        q.score = 0.95F;
        q.validWidth = std::max(1, static_cast<int>(std::ceil(48.0F * w / std::max(1.0F, h))));
        return q;
    };
    const auto to_arr = [](const gpu::Quad& q) {
        std::array<float, 8> a{};
        std::copy(std::begin(q.xy), std::end(q.xy), a.begin());
        return a;
    };

    // 7a. share_text_band & collect on neighbouring tilted lines (both arrival orders),
    //     overlapping tile duplicates of one tilted line, level text, half-height seam cuts,
    //     disjoint 45-deg same-baseline words, equal-width symmetry, and NaN rejection.
    {
        const auto line_a = rotated_quad(300, 200, 360, 20, 8.0F);
        const float r8 = 8.0F * 3.14159265F / 180.0F;
        const auto line_b = rotated_quad(300 - 24.0F * std::sin(r8), 200 + 24.0F * std::cos(r8), 360, 20, 8.0F);
        check(!share_text_band(line_a, line_b) && !share_text_band(line_b, line_a),
              "neighbouring 8-deg tilted lines do not share a text band");
        for (bool flip : {false, true}) {
            std::vector<Candidate> list;
            Index idx;
            Candidate ca{}, cb{};
            ca.quad = flip ? line_b : line_a;
            cb.quad = flip ? line_a : line_b;
            collect(list, idx, ca, true);
            collect(list, idx, cb, true);
            check(list.size() == 2, "collect keeps neighbouring tilted lines apart in both arrival orders");
        }
        // Very long lines at 2.5 deg (AABB overlap > 55%).
        const float r25 = 2.5F * 3.14159265F / 180.0F;
        const auto long_a = rotated_quad(600, 300, 1000, 20, 2.5F);
        const auto long_b = rotated_quad(600 - 26.0F * std::sin(r25), 300 + 26.0F * std::cos(r25), 1000, 20, 2.5F);
        check(!compatible_detection_frames(long_a, false, long_b, false) &&
              !compatible_detection_frames(long_b, false, long_a, false),
              "very long 2.5-deg neighbouring lines stay separate");

        // Overlapping tile duplicates of one tilted line still join in both orders (including 45 deg shifted along baseline).
        const float r45 = 45.0F * 3.14159265F / 180.0F;
        const auto dup_a = rotated_quad(300, 300, 160, 20, 45.0F);
        const auto dup_b = rotated_quad(300 + 50.0F * std::cos(r45), 300 + 50.0F * std::sin(r45), 160, 20, 45.0F);
        check(share_text_band(dup_a, dup_b) && compatible_detection_frames(dup_a, true, dup_b, true) &&
              compatible_detection_frames(dup_b, true, dup_a, true),
              "overlapping tile duplicates of one 45-deg tilted line still join in both orders");
        for (bool flip : {false, true}) {
            std::vector<Candidate> list;
            Index idx;
            Candidate ca{}, cb{};
            ca.quad = flip ? dup_b : dup_a; ca.edge = true;
            cb.quad = flip ? dup_a : dup_b; cb.edge = true;
            collect(list, idx, ca, true);
            collect(list, idx, cb, true);
            check(list.size() == 1, "collect joins overlapping tile duplicates of one tilted line");
        }

        // Level text unchanged.
        const auto lvl_a = rect_quad(100, 100, 300, 124);
        const auto lvl_b = rect_quad(120, 102, 320, 126);
        const auto lvl_next = rect_quad(100, 128, 300, 152);
        check(share_text_band(lvl_a, lvl_b) && compatible_detection_frames(lvl_a, false, lvl_b, false),
              "level overlapping text still joins");
        check(!share_text_band(lvl_a, lvl_next) && !compatible_detection_frames(lvl_a, false, lvl_next, false),
              "level neighbouring lines stay apart");

        // Half-height pieces of a line cut along its length by a horizontal tile seam (level and small tilt).
        const auto half_top = rect_quad(100, 344, 500, 384);
        const auto half_bot = rect_quad(100, 360, 500, 400);
        check(share_text_band(half_top, half_bot) && compatible_detection_frames(half_top, true, half_bot, true),
              "level half-height pieces cut along length still join");
        const float r3 = 3.0F * 3.14159265F / 180.0F;
        const auto tilted_top = rotated_quad(300, 364, 400, 34, 3.0F);
        const auto tilted_bot = rotated_quad(300 - 12.0F * std::sin(r3), 364 + 12.0F * std::cos(r3), 400, 34, 3.0F);
        check(share_text_band(tilted_top, tilted_bot) &&
              compatible_detection_frames(tilted_top, true, tilted_bot, true) &&
              compatible_detection_frames(tilted_bot, true, tilted_top, true),
              "small-tilt half-height pieces cut along length still join");

        // Disjoint interior detections on the same 45-deg baseline (AABB overlap > 55%, quad overlap == 0).
        const auto word_big = rotated_quad(200, 200, 100, 48, 45.0F);
        const auto word_small = rotated_quad(200 + 60.0F * std::cos(r45), 200 + 60.0F * std::sin(r45), 15, 25, 45.0F);
        check(share_text_band(word_big, word_small) &&
              !compatible_detection_frames(word_big, false, word_small, false) &&
              !compatible_detection_frames(word_small, false, word_big, false),
              "disjoint 45-deg detections on the same baseline do not falsely merge via AABB inflation");

        // Equal-width arrival-order symmetry and NaN rejection.
        // Both baselines are exactly 150 long. Seen along either of them the
        // frames are too far apart; along the mean of both they are in line.
        const gpu::Quad eq_a{{100, 100, 220, 190, 208, 206, 88, 116}};
        const gpu::Quad eq_b{{174, 167, 318, 209, 312.4F, 228.2F, 168.4F, 186.2F}};
        check(width(eq_a) == width(eq_b) && share_text_band(eq_a, eq_b) && share_text_band(eq_b, eq_a),
              "share_text_band uses the mean baseline when widths are equal");
        auto nan_q = lvl_a;
        nan_q.xy[4] = std::numeric_limits<float>::quiet_NaN();
        check(!share_text_band(lvl_a, nan_q) && !compatible_detection_frames(lvl_a, false, nan_q, false),
              "NaN corners are rejected by share_text_band and compatible_detection_frames");

        // A frame that crosses itself counts as its upright box in both its
        // area and its overlaps, so no overlap exceeds either frame.
        const gpu::Quad crossed{{100, 100, 200, 200, 100, 200, 200, 100}}, slanted{{100, 100, 110, 100, 200, 200, 190, 200}};
        check(quad_area(crossed.xy) == 10000 && quad_area(slanted.xy) == 1000 &&
              std::abs(quad_intersection(crossed.xy, slanted.xy) - 1000) < 1 &&
              std::abs(quad_intersection(slanted.xy, crossed.xy) - 1000) < 1 && !quad_intersection(lvl_a.xy, nan_q.xy),
              "overlap of an invalid frame never exceeds the other frame");
        // Nor does a frame without an area, though a point can lie inside a frame.
        const gpu::Quad point{{50, 50, 50, 50, 50, 50, 50, 50}}, around{{-10, -10, 110, -10, 110, 110, -10, 110}};
        check(!quad_intersection(around.xy, point.xy) && !quad_intersection(point.xy, around.xy) &&
              !quad_intersection(around.xy, nan_q.xy) && !quad_intersection(nan_q.xy, around.xy),
              "a frame without an area shares none with a frame around it");
    }

    // 7b. collect_word: neighbouring tilted words (identical, different long, and fallback) stay apart.
    {
        const float r40 = 40.0F * 3.14159265F / 180.0F;
        const auto qa = rotated_quad(300, 300, 180, 20, 40.0F);
        const auto qb = rotated_quad(300 - 24.0F * std::sin(r40), 300 + 24.0F * std::cos(r40), 180, 20, 40.0F);
        // Different long words whose upright bounds overlap by > 70%.
        std::vector<Word> tw;
        Index tidx;
        Word a{}, b{};
        a.text = "Administration"; a.quad = to_arr(qa); a.confidence = 0.98F; a.line = 1;
        b.text = "Implementation"; b.quad = to_arr(qb); b.confidence = 0.97F; b.line = 2;
        collect_word(tw, tidx, a);
        collect_word(tw, tidx, b);
        check(tw.size() == 2 && !tw[0].needs_verification && !tw[1].needs_verification,
              "collect_word keeps different long words on neighbouring 40-deg lines without flagging verification");
        // Identical word on neighbouring 15-deg lines.
        const float r15 = 15.0F * 3.14159265F / 180.0F;
        const auto s1 = rotated_quad(200, 200, 140, 20, 15.0F);
        const auto s2 = rotated_quad(200 - 24.0F * std::sin(r15), 200 + 24.0F * std::cos(r15), 140, 20, 15.0F);
        std::vector<Word> dup_w;
        Index dup_idx;
        Word d1{}, d2{};
        d1.text = "Saturday"; d1.quad = to_arr(s1); d1.confidence = 0.98F; d1.line = 1;
        d2.text = "Saturday"; d2.quad = to_arr(s2); d2.confidence = 0.97F; d2.line = 2;
        collect_word(dup_w, dup_idx, d1);
        collect_word(dup_w, dup_idx, d2);
        check(dup_w.size() == 2, "collect_word keeps identical words on neighbouring 15-deg lines");
        // Reading fallback on tilted line 1 does not erase substring on neighbouring tilted line 2.
        std::vector<Word> fb_w;
        Index fb_idx;
        Word sub1{}, sub2{}, whole_other{};
        sub1.text = "under"; sub1.quad = to_arr(rotated_quad(300 - 24.0F * std::sin(r40) - 35.0F * std::cos(r40), 300 + 24.0F * std::cos(r40) - 35.0F * std::sin(r40), 60, 20, 40.0F)); sub1.confidence = 0.95F;
        sub2.text = "stand"; sub2.quad = to_arr(rotated_quad(300 - 24.0F * std::sin(r40) + 35.0F * std::cos(r40), 300 + 24.0F * std::cos(r40) + 35.0F * std::sin(r40), 60, 20, 40.0F)); sub2.confidence = 0.95F;
        whole_other.text = "understand"; whole_other.quad = to_arr(qa); whole_other.confidence = 0.99F;
        collect_word(fb_w, fb_idx, sub1);
        collect_word(fb_w, fb_idx, sub2);
        collect_word(fb_w, fb_idx, whole_other, true);
        check(fb_w.size() == 3 && !fb_w[0].text.empty() && !fb_w[1].text.empty(),
              "tilted reading fallback does not erase substrings on a neighbouring line");
    }

    // 7c. split_stylized_line rejects disjoint tilted lines whose upright bounds overlap.
    {
        Candidate sa{}, sb{};
        sa.quad = rotated_quad(100, 100, 150, 20, 15.0F);
        sb.quad = rotated_quad(230, 100, 150, 20, 25.0F);
        check(!split_stylized_line(sa, sb) && !split_stylized_line(sb, sa),
              "split_stylized_line rejects vertically separated tilted lines");
        // Genuine split chevron label meeting on one band still passes.
        Candidate ca{}, cb{};
        ca.quad = rotated_quad(100, 100, 120, 24, -7.0F);
        cb.quad = rotated_quad(210, 100, 120, 24, 7.0F);
        check(split_stylized_line(ca, cb) && split_stylized_line(cb, ca),
              "split_stylized_line accepts split stylized halves meeting on one band");
    }

    // 7d. flat_retry::same_reversed_line, veto/prune, seam_window_overlaps_curve, seam_windows.
    {
        const float r35 = 35.0F * 3.14159265F / 180.0F;
        const auto fa = rotated_quad(400, 400, 400, 20, 35.0F);
        const auto fb = rotated_quad(400 - 24.0F * std::sin(r35), 400 + 24.0F * std::cos(r35), 400, 20, 35.0F);
        const auto fb_rev = reversed_crop(fb);
        const auto fa_rev = reversed_crop(fa);
        check(fb_rev && !flat_retry::same_reversed_line(fa, *fb_rev),
              "same_reversed_line rejects a neighbouring reversed tilted line");
        check(fa_rev && flat_retry::same_reversed_line(fa, *fa_rev),
              "same_reversed_line accepts the same tilted line reversed");

        // veto_unsupported_geometry & prune_replaced_fallbacks on neighbouring tilted quads.
        Word own1{};
        own1.text = "Administration"; own1.confidence = 0.99F; own1.geometry_valid = true;
        own1.quad = to_arr(rotated_quad(400 - 95.0F * std::cos(r35), 400 - 95.0F * std::sin(r35), 185, 20, 35.0F));
        std::vector<Word> veto_words{own1};
        const std::array<std::array<float, 8>, 1> other_unsup{to_arr(fb)};
        veto_unsupported_geometry(veto_words, other_unsup);
        check(veto_words[0].geometry_valid,
              "veto_unsupported_geometry leaves neighbouring tilted word valid");
        std::vector<std::array<float, 8>> unsup_list{to_arr(fb), to_arr(fa)};
        const std::array<std::array<float, 8>, 2> cut_unsup{to_arr(fb), to_arr(fa)};
        const std::vector<std::vector<gpu::Quad>> seam_choices{{fa}};
        std::vector<Candidate> empty_flat;
        Index empty_idx;
        prune_replaced_fallbacks(empty_flat, empty_idx, unsup_list, cut_unsup, seam_choices, {true});
        check(unsup_list.size() == 1 && unsup_list[0] == to_arr(fb),
              "prune_replaced_fallbacks keeps neighbouring tilted unsupported veto");

        // seam_window_overlaps_curve on neighbouring tilted lines vs overlapping curve.
        check(!seam_window_overlaps_curve(fb, fa) && seam_window_overlaps_curve(fa, fa),
              "seam_window_overlaps_curve ignores disjoint neighbouring tilted curve");

        // seam_windows oriented grouping keeps well-separated tilted lines in separate divisor-1 windows.
        std::vector<SeamCut> tilted_cuts;
        for (int i = 0; i < 6; ++i) {
            const auto q = rotated_quad(280.0F + i * 240.0F, 366.0F, 280.0F, 42.0F, 20.0F);
            const auto b = bounds(q.xy);
            tilted_cuts.push_back({b.left, b.top, b.right, b.bottom, 42.0F, true, to_arr(q)});
        }
        const auto sw = seam_windows(tilted_cuts, 1920, 1080, 832, 768);
        check(sw.size() == 6 && std::all_of(sw.begin(), sw.end(), [](const SeamWindow& w) { return w.divisor == 1; }),
              "seam_windows keeps well-separated tilted lines in separate divisor-1 windows");
    }
}

void large_type_and_regional_proof_contract() {
    std::vector<gpu::Region> proposals;
    proposals.push_back({945, 200, 30, 18});
    const auto axis = large_type::clear_axis(proposals, 1920, true);
    check(!axis.empty() && axis.front().origin == 0 && axis.back().origin + axis.back().valid == 1920,
          "clear_axis covers full monitor width");

    gpu::Region covered{};
    const gpu::DetectorRegion det{{100, 200, 320, 160}, 2};
    check(regionalproof::detector(det, 1920, 1080, covered) &&
          covered.x == 48 && covered.y == 98 && covered.width == 164 && covered.height == 84,
          "regionalproof::detector adds 2px bilinear halo");

    const gpu::WindowSlot slot{64, 64, 0, 0, 128, 64, 2};
    check(regionalproof::window(slot, 1920, 1080, covered) && covered.x == 62 && covered.y == 62,
          "regionalproof::window computes valid source region");

    std::vector<size_t> tile_leaves;
    const std::array<gpu::Region, 1> rects{{{32, 64, 32, 32}}};
    check(regionalproof::leaves(128, 128, 4, rects, tile_leaves) && tile_leaves.size() == 1 && tile_leaves[0] == 9,
          "regionalproof::leaves hashes exact 32x32 source tile index");
}

void recognition_policy_trials_schedule_and_compact_contract() {
    const std::vector<std::string> dict{"", "A", "B", "C", "D", "E", "F", "G", "H", "I", "O", "K", " "};
    const gpu::Quad line = rect_quad(100, 100, 300, 124, 400);
    const std::array<gpu::Token, 5> tokens{{
        {8, 1, 2, 0.98F},  // H
        {9, 3, 4, 0.96F},  // I
        {12, 5, 5, 0.99F}, // space
        {10, 6, 7, 0.95F}, // O
        {11, 8, 9, 0.94F}, // K
    }};
    const auto words = decode_recognition_words(line, tokens, 12, dict, 7);
    if (!check(words.size() == 2 && words[0].text == "HI" && words[1].text == "OK" && words[0].line == 7,
               "decode_recognition_words splits words on dictionary spaces")) return;

    // Cut-word splicing & recovery across adjacent split recognition windows.
    gpu::Quad w_left = rect_quad(0, 200, 400, 220, 960);
    gpu::Quad w_right = rect_quad(200, 200, 600, 220, 960);
    gpu::SetCutEdges(w_left, false, true);
    gpu::SetCutEdges(w_right, true, false);
    std::vector<gpu::Token> left_toks, right_toks;
    // Word "ABCDEFGH" spanning x in [210..390] (inside the shared overlap [200..400]).
    // 8 letters at x = 220, 240, 260, 280, 300, 320, 340, 360.
    // In w_left (len 400, 100 steps): step = x / 4 -> 55, 60, 65, 70, 75, 80, 85, 90.
    // In w_right (origin 200, len 400, 100 steps): step = (x - 200) / 4 -> 5, 10, 15, 20, 25, 30, 35, 40.
    for (int i = 0; i < 8; ++i) {
        const int id = 1 + i; // A..H
        const int lx = 55 + i * 5;
        const int rx = 5 + i * 5;
        left_toks.push_back({id, lx, lx, 0.97F});
        right_toks.push_back({id, rx, rx, 0.97F});
    }
    WindowCuts c_left{}, c_right{};
    const auto lw = decode_recognition_words(w_left, left_toks, 100, dict, 3, &c_left);
    const auto rw = decode_recognition_words(w_right, right_toks, 100, dict, 3, &c_right);
    check(lw.empty() && rw.empty() && !c_left.right.tokens.empty() && !c_right.left.tokens.empty(),
          "decode_recognition_words holds cut-margin word as WindowCuts evidence");
    const std::array<gpu::Quad, 2> win_pair{w_left, w_right};
    const std::array<WindowCuts, 2> cut_pair{c_left, c_right};
    const std::array<unsigned, 2> parents{3u, 3u};
    const auto recovered = recover_cut_word(win_pair, cut_pair, parents, dict);
    check(recovered.has_value() && recovered->text == "ABCDEFGH" && recovered->line == 3,
          "recover_cut_word splices cut word cleanly across adjacent windows");

    // RecognitionTrials: stacked upright column hint resolution.
    gpu::Quad column{};
    const float corners[]{10, 100, 10, 0, 30, 0, 30, 100};
    std::copy(std::begin(corners), std::end(corners), column.xy);
    std::vector<std::vector<Word>> primary(1);
    auto trial_plan = RecognitionTrials::prepare(std::span(&column, 1), primary, {{0, "LETTERS"}}, 4,
                                                 [](size_t) { return true; });
    check(trial_plan.samples().size() == 4, "RecognitionTrials prepares bounded stack samples with hint");
    Word alt0{}; alt0.text = "APPLE"; alt0.confidence = 0.99F;
    Word alt2{}; alt2.text = "LETTERS"; alt2.confidence = 0.99F;
    trial_plan.record(0, {alt0});
    trial_plan.record(2, {alt2});
    trial_plan.apply(primary, [](const Word&) { return false; }, [](size_t, const gpu::Quad&) {});
    check(primary[0].size() == 1 && primary[0][0].text == "LETTERS",
          "RecognitionTrials resolves two-way stack tie via matching hint");

    // RecognitionSchedule & append_independent_row.
    const std::array<int, 4> widths{120, 160, 200, 140};
    auto calls = plan_recognizer_calls(widths, 0, widths.size(), true, 48);
    if (!check(calls.size() == 1 && calls[0].packed && calls[0].layout.slots == 4,
               "plan_recognizer_calls packs narrow crops cleanly into W1024 rows")) return;
    RecognitionSchedule sched;
    sched.order = {0, 1, 2, 3};
    sched.calls = calls;
    sched.spare_small_call = 0;
    check(sched.append_speculative(4, 180) && sched.order.size() == 5 && sched.calls[0].layout.slots == 5,
          "RecognitionSchedule appends speculative crop on an independent packed row");

    // compact_retries::Padding sanity.
    check(compact_retries::input_width == 320 && compact_retries::readout_width == 192 &&
          compact_retries::valid_limit > 0 && compact_retries::ChannelGate::indices().size() == 256,
          "compact_retries constants and padding helper are portable");

    std::vector<Word> vetoed = words;
    const std::vector<std::array<float, 8>> unsupported{vetoed[0].quad};
    veto_unsupported_geometry(vetoed, unsupported);
    check(!vetoed[0].geometry_valid && vetoed[1].geometry_valid,
          "veto_unsupported_geometry invalidates only intersecting word geometry");

    std::vector<Word> shifted = words;
    shifted[1].confidence -= 0.01F;
    const auto cmp = retry_parity::compare(words, shifted, tokens, tokens);
    check(cmp.text_equal && cmp.confidence_failure() && cmp.differs(),
          "retry_parity flags confidence drift above tolerance");
    check(retry_parity::quoted(words) == "\"HI OK\"", "retry_parity::quoted formats space-joined JSON string");
}

void worker_wire_to_native_decoder_round_trip() {
    // 1. Multi-monitor, negative desktop origin, non-ASCII UTF-8, empty page,
    //    drawn word with style+cover trailers, Linux reading-only word
    //    (geometry_valid=false, ink_fitted=false, colors.valid=0), uncertain word,
    //    framed through the 12-byte ORP3 header and decoded into OAN1.
    Word drawn{};
    drawn.text = "Settings";
    drawn.quad = {40, 40, 160, 40, 160, 64, 40, 64};
    drawn.confidence = 0.97F;
    drawn.line = 1;
    drawn.geometry_valid = true;
    drawn.ink_fitted = true;
    drawn.colors.valid = 1;
    drawn.colors.foreground[0] = 20; drawn.colors.foreground[1] = 24; drawn.colors.foreground[2] = 28;
    drawn.colors.background[0] = 248; drawn.colors.background[1] = 248; drawn.colors.background[2] = 248;
    drawn.colors.has_outline = 1;
    drawn.colors.outline_width = 2;
    drawn.weight_tier = 2;
    drawn.paper_spread = 4;

    InkCover cover{};
    cover.width = 8; cover.height = 4; cover.cell = 0; cover.kind = InkCover::grown;
    cover.dx = -2; cover.dy = -2; cover.box_width = 120; cover.box_height = 24;
    cover.bits.assign(4, 0x0Fu);
    cover.grid = {248, 248, 248};
    drawn.ink_cover = std::make_shared<const InkCover>(std::move(cover));

    Word linux_reading_only{};
    linux_reading_only.text = "Caf\xC3\xA9"; // single non-ASCII UTF-8 word
    linux_reading_only.quad = {40, 96, 160, 96, 160, 120, 40, 120};
    linux_reading_only.confidence = 0.94F;
    linux_reading_only.line = 2;
    linux_reading_only.geometry_valid = false;
    linux_reading_only.ink_fitted = false;
    linux_reading_only.colors.valid = 0;

    Word uncertain{};
    uncertain.text = "noise";
    uncertain.quad = {40, 150, 120, 150, 120, 174, 40, 174};
    uncertain.confidence = 0.45F;
    uncertain.needs_verification = true;
    uncertain.line = 3;
    uncertain.geometry_valid = false;
    uncertain.ink_fitted = false;

    const std::vector<WorkerSnapshotPage> pages{
        {{-1920, 0, 1920, 1080}, {drawn, linux_reading_only, uncertain}},
        {{0, 0, 2560, 1440}, {}}, // empty second monitor
    };
    const WorkerSnapshotMetrics metrics{12.5, 1920ULL * 1080ULL * 4ULL, 1.2, 0.3, true, 0};

    const auto framed = encode_worker_snapshot_packet({11, 22}, pages, metrics);
    const auto parsed = parse_worker_packet(framed);
    if (!check(parsed.kind == ipc::Kind::result && !parsed.payload.empty(),
               "encode_worker_snapshot_packet produces valid 12-byte ORP3 result packet")) return;

    ipc::Reader r{parsed.payload};
    const auto snapshot = native_decode::decode_snapshot(r);
    if (!check(snapshot.token.session == 11 && snapshot.token.request == 22 &&
               snapshot.pages.size() == 2 && snapshot.pages[0].desktop.x == -1920 &&
               snapshot.pages[0].words.size() == 3 && snapshot.pages[1].words.empty(),
               "decoded snapshot preserves multi-monitor negative origin, empty page, and word counts")) return;

    const auto& d0 = snapshot.pages[0].words[0];
    const auto& d1 = snapshot.pages[0].words[1];
    const auto& d2 = snapshot.pages[0].words[2];
    check(d0.can_draw() && d0.weight_tier == 2 && d0.has_outline && d0.outline_width == 2 && d0.ink_cover != nullptr,
          "drawn word round-trips style trailer and ink cover trailer");
    check(d1.can_read() && !d1.can_draw() && !d1.geometry_valid && !d1.ink_fitted && !d1.has_colors,
          "Linux reading-only word stays readable without faking ink fit or palette");
    check(!d2.can_read() && d2.can_read(true), "uncertain word stays excluded from verified reading");

    const auto verified = native_decode::reading_text(snapshot, false);
    check(verified.find(OKUREAD_TEXT("Settings")) != text_string::npos &&
          verified.find(OKUREAD_TEXT("Caf\u00e9")) != text_string::npos &&
          verified.find(OKUREAD_TEXT("noise")) == text_string::npos,
          "verified reading_text retains non-ASCII reading-only text and omits uncertain word");

    const auto encoded = native_decode::encode_app_stdout(snapshot);
    if (!check(encoded.code == 0 && encoded.bytes.size() >= sizeof(native_decode::Oan1Header),
               "encode_app_stdout emits valid OAN1 packet from decoded worker wire")) return;
    native_decode::Oan1Header hdr{};
    std::memcpy(&hdr, encoded.bytes.data(), sizeof(hdr));
    if (!check(hdr.magic == native_decode::oan1_magic && hdr.recognized == 3 &&
               hdr.uncertain == 1 && hdr.words == 2 && hdr.lines == 2 &&
               hdr.session == 11 && hdr.request == 22 && hdr.document_characters > 0 &&
               encoded.bytes.size() == native_snapshot_wire::packet_bytes(hdr.source_bytes, hdr.document_characters),
               "OAN1 header matches recognized/accepted counts and exact packet size")) return;
    text_string doc(hdr.document_characters, text_unit{});
    std::memcpy(doc.data(), encoded.bytes.data() + sizeof(hdr) + hdr.source_bytes,
                hdr.document_characters * native_snapshot_wire::document_character_bytes);
    check(doc.find(OKUREAD_TEXT("Settings")) != text_string::npos &&
          doc.find(OKUREAD_TEXT("Caf\u00e9")) != text_string::npos &&
          doc.find(OKUREAD_TEXT("noise")) == text_string::npos,
          "OAN1 document retains non-ASCII reading-only text and omits uncertain word");

    // 2. Failure packet and malformed framing guards.
    const auto failure_pkt = encode_worker_failure_packet({11, 22}, "OCR overflow");
    const auto parsed_fail = parse_worker_packet(failure_pkt);
    check(parsed_fail.kind == ipc::Kind::failure, "failure packet frames with Kind::failure");

    auto truncated = framed;
    truncated.pop_back();
    bool threw_truncated = false;
    try { (void)parse_worker_packet(truncated); } catch (const std::runtime_error&) { threw_truncated = true; }
    check(threw_truncated, "parse_worker_packet rejects truncated ORP3 frame");

    auto bad_magic = framed;
    bad_magic[0] = std::byte{0};
    bool threw_magic = false;
    try { (void)parse_worker_packet(bad_magic); } catch (const std::runtime_error&) { threw_magic = true; }
    check(threw_magic, "parse_worker_packet rejects invalid ORP3 magic");

    // 3. UTF-8-safe failure message truncation never splits a multi-byte scalar.
    std::string multibyte;
    for (int i = 0; i < 10; ++i) multibyte += "\xC3\xA9"; // 20 bytes ("é" * 10)
    const std::string cut = truncate_utf8_bytes(multibyte, 5);
    check(cut.size() == 4 && cut == "\xC3\xA9\xC3\xA9",
          "truncate_utf8_bytes trims cleanly on UTF-8 codepoint boundary");

    // 4. Desktop-coordinate overflow rejection at both encoder and decoder.
    const std::vector<WorkerSnapshotPage> overflow_pages{
        {{std::numeric_limits<int>::max() - 10, 0, 100, 100}, {}}
    };
    bool threw_encode_overflow = false;
    try { (void)encode_worker_snapshot_packet({1, 1}, overflow_pages, metrics); }
    catch (const std::invalid_argument&) { threw_encode_overflow = true; }
    check(threw_encode_overflow, "encode_worker_snapshot_packet rejects overflowing desktop bounds");

    ipc::Writer bad_bounds;
    bad_bounds.token({1, 1});
    bad_bounds.value(std::uint32_t{1});
    bad_bounds.value(std::numeric_limits<int>::max() - 10);
    bad_bounds.value(0);
    bad_bounds.value(100);
    bad_bounds.value(100);
    bad_bounds.value(std::uint32_t{0});
    bad_bounds.value(double{1.0});
    bad_bounds.value(std::uint64_t{0});
    bad_bounds.value(double{0.0});
    bad_bounds.value(double{0.0});
    bad_bounds.value(std::uint32_t{0});
    bad_bounds.value(unsigned{0});
    bool threw_decode_overflow = false;
    try { ipc::Reader br{bad_bounds.bytes}; (void)native_decode::decode_snapshot(br); }
    catch (const std::runtime_error&) { threw_decode_overflow = true; }
    check(threw_decode_overflow, "decode_snapshot rejects overflowing desktop bounds");

    // 5. Overlapping palette-free reading-only words stay reading-only through
    //    encode_app_stdout(..., best_effort=false): zero drawable boxes fabricated.
    Word ro_a{};
    ro_a.text = "Alpha";
    ro_a.quad = {40, 40, 140, 40, 140, 64, 40, 64};
    ro_a.confidence = 0.96F;
    ro_a.line = 1;
    ro_a.geometry_valid = false;
    ro_a.ink_fitted = false;
    ro_a.colors.valid = 0;

    Word ro_b = ro_a;
    ro_b.text = "Beta";
    ro_b.quad = {90, 44, 190, 44, 190, 68, 90, 68}; // overlaps ro_a
    ro_b.line = 2;

    const std::vector<WorkerSnapshotPage> ro_pages{{{0, 0, 1920, 1080}, {ro_a, ro_b}}};
    const auto ro_pkt = encode_worker_snapshot_packet({5, 6}, ro_pages, metrics);
    const auto ro_parsed = parse_worker_packet(ro_pkt);
    ipc::Reader ro_r{ro_parsed.payload};
    const auto ro_snap = native_decode::decode_snapshot(ro_r);
    const auto ro_export = native_decode::export_source_lines(ro_snap, /*retain_readable=*/true, /*best_effort=*/false);
    bool any_drawable = false;
    for (const auto& line : ro_export.batch.lines) {
        for (const auto& w : line.words) {
            if (w.can_draw()) any_drawable = true;
        }
    }
    check(!any_drawable, "reading-only export policy never promotes palette-free overlapping words to drawable");
    const auto ro_oan1 = native_decode::encode_app_stdout(ro_snap, /*best_effort=*/false);
    if (!check(ro_oan1.code == 0 && ro_oan1.bytes.size() >= sizeof(native_decode::Oan1Header),
               "reading-only OAN1 encodes cleanly")) return;
    native_decode::Oan1Header ro_hdr{};
    std::memcpy(&ro_hdr, ro_oan1.bytes.data(), sizeof(ro_hdr));
    if (!check(ro_hdr.words == 2 && ro_hdr.document_characters > 0,
               "reading-only OAN1 retains both overlapping readable words")) return;
    text_string ro_doc(ro_hdr.document_characters, text_unit{});
    std::memcpy(ro_doc.data(), ro_oan1.bytes.data() + sizeof(ro_hdr) + ro_hdr.source_bytes,
                ro_hdr.document_characters * native_snapshot_wire::document_character_bytes);
    check(ro_doc.find(OKUREAD_TEXT("Alpha")) != text_string::npos &&
          ro_doc.find(OKUREAD_TEXT("Beta")) != text_string::npos,
          "reading-only OAN1 document preserves both overlapping words");

    // 6. Rotated reading-only words (90 deg CCW reading upward, and 180 deg reading
    //    right-to-left) must preserve exact forward sentence order in OAN1 while
    //    keeping can_draw() == false.
    auto check_rotated_order = [&](const char* label, const std::vector<Word>& rwords) {
        const std::vector<WorkerSnapshotPage> rpages{{{0, 0, 800, 800}, rwords}};
        const auto rpkt = encode_worker_snapshot_packet({8, 9}, rpages, metrics);
        const auto rparsed = parse_worker_packet(rpkt);
        ipc::Reader rr{rparsed.payload};
        const auto rsnap = native_decode::decode_snapshot(rr);
        const auto rexport = native_decode::export_source_lines(rsnap, true, false);
        bool any_rdraw = false;
        for (const auto& l : rexport.batch.lines)
            for (const auto& w : l.words)
                if (w.can_draw()) any_rdraw = true;
        check(!any_rdraw, (std::string(label) + ": rotated reading-only words stay non-drawable").c_str());
        const auto roan = native_decode::encode_app_stdout(rsnap, false);
        if (!check(roan.code == 0 && roan.bytes.size() >= sizeof(native_decode::Oan1Header),
                   (std::string(label) + ": rotated OAN1 encodes").c_str())) return;
        native_decode::Oan1Header rhdr{};
        std::memcpy(&rhdr, roan.bytes.data(), sizeof(rhdr));
        if (!check(rhdr.words == 3 && rhdr.document_characters > 0,
                   (std::string(label) + ": rotated OAN1 keeps 3 words").c_str())) return;
        text_string rdoc(rhdr.document_characters, text_unit{});
        std::memcpy(rdoc.data(), roan.bytes.data() + sizeof(rhdr) + rhdr.source_bytes,
                    rhdr.document_characters * native_snapshot_wire::document_character_bytes);
        const auto p0 = rdoc.find(OKUREAD_TEXT("Open"));
        const auto p1 = rdoc.find(OKUREAD_TEXT("the"));
        const auto p2 = rdoc.find(OKUREAD_TEXT("calendar"));
        check(p0 != text_string::npos && p1 != text_string::npos && p2 != text_string::npos &&
              p0 < p1 && p1 < p2,
              (std::string(label) + ": rotated OAN1 preserves forward reading order").c_str());
    };

    // 90 deg CCW: reading axis goes upward (0, -1), down-edge goes right (+1, 0).
    auto make_ro_word = [](const char* txt, std::array<float, 8> q) {
        Word w{};
        w.text = txt;
        w.quad = q;
        w.confidence = 0.96F;
        w.line = 1;
        w.geometry_valid = false;
        w.ink_fitted = false;
        w.colors.valid = 0;
        return w;
    };
    check_rotated_order("rot90", {
        make_ro_word("Open",     {100, 400, 100, 320, 128, 320, 128, 400}),
        make_ro_word("the",      {100, 300, 100, 240, 128, 240, 128, 300}),
        make_ro_word("calendar", {100, 220, 100, 100, 128, 100, 128, 220}),
    });
    // 180 deg upside-down: reading axis goes left (-1, 0), down-edge goes up (0, -1).
    check_rotated_order("rot180", {
        make_ro_word("Open",     {500, 200, 420, 200, 420, 172, 500, 172}),
        make_ro_word("the",      {400, 200, 340, 200, 340, 172, 400, 172}),
        make_ro_word("calendar", {320, 200, 200, 200, 200, 172, 320, 172}),
    });
}

} // namespace

int main() {
#if defined(_MSC_VER) && defined(_DEBUG)
    _CrtSetReportMode(_CRT_ASSERT, _CRTDBG_MODE_FILE);
    _CrtSetReportFile(_CRT_ASSERT, _CRTDBG_FILE_STDERR);
    _CrtSetReportMode(_CRT_ERROR, _CRTDBG_MODE_FILE);
    _CrtSetReportFile(_CRT_ERROR, _CRTDBG_FILE_STDERR);
#endif
    try {
        ocr_types_and_word_contract();
        candidate_merge_and_seam_contract();
        large_type_and_regional_proof_contract();
        recognition_policy_trials_schedule_and_compact_contract();
        worker_wire_to_native_decoder_round_trip();
    } catch (const std::exception& ex) {
        std::fprintf(stderr, "UNHANDLED EXCEPTION: %s\n", ex.what());
        return 1;
    }
    std::printf("ocr_policy: %d assertions, %d failures\n", assertions, failures);
    return failures == 0 ? 0 : 1;
}
