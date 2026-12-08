#pragma once
// GPU-measured stroke weight classification, row smoothing, and compact
// style wire packing. No image readback, no recognized text persistence,
// and no CUDA/Qt/Win32 header dependencies.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <span>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace okuread::prototype {

inline constexpr std::uint32_t worker_style_magic = 0x3154534fU; // OST1
inline constexpr std::uint8_t maximum_weight_tier = 3;           // 0=Regular, 1=Semibold, 2=Bold, 3=Black
inline constexpr std::uint8_t maximum_outline_width = 4;

struct WordStyle {
    std::uint8_t weight_tier{};
    bool has_outline{};
    std::uint8_t outline_width{};
    std::uint32_t outline{}; // 0xRRGGBB

    bool is_default() const noexcept { return weight_tier == 0 && !has_outline; }
    bool valid() const noexcept {
        if (weight_tier > maximum_weight_tier || outline > 0xffffffU)
            return false;
        if (!has_outline)
            return outline_width == 0 && outline == 0;
        return outline_width >= 1 && outline_width <= maximum_outline_width;
    }
};

// Bit layout (32 bits):
//   bits  0..1 : weight_tier (0..3)
//   bit   2    : has_outline (0..1)
//   bits  3..5 : outline_width (0..4)
//   bits  6..7 : reserved (must be 0)
//   bits  8..31: outline 0xRRGGBB (must be 0 when !has_outline)
inline std::uint32_t pack_word_style(const WordStyle& s) noexcept {
    if (!s.valid())
        return 0;
    return static_cast<std::uint32_t>(s.weight_tier & 3U) |
           (s.has_outline ? 4U : 0U) |
           (static_cast<std::uint32_t>(s.outline_width & 7U) << 3) |
           ((s.outline & 0xffffffU) << 8);
}

inline bool unpack_word_style(std::uint32_t packed, WordStyle& out) noexcept {
    if ((packed & 0xc0U) != 0)
        return false;
    WordStyle s;
    s.weight_tier = static_cast<std::uint8_t>(packed & 3U);
    s.has_outline = (packed & 4U) != 0;
    s.outline_width = static_cast<std::uint8_t>((packed >> 3) & 7U);
    s.outline = (packed >> 8) & 0xffffffU;
    if (!s.valid())
        return false;
    out = s;
    return true;
}

// Typographic vertical zone height relative to cap height (1.00) for an
// ASCII token, so x-height-only words ("even", "or") and ascender+descender
// words ("playing", "blocking") normalize to the same cap-height stroke ratio.
inline double word_vertical_zone_factor(std::string_view utf8) noexcept {
    bool has_cap{}, has_asc{}, has_desc{}, has_low{};
    for (const unsigned char ch : utf8) {
        if ((ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9')) {
            has_cap = true;
        } else if (ch >= 'a' && ch <= 'z') {
            has_low = true;
            if (ch == 'b' || ch == 'd' || ch == 'f' || ch == 'h' || ch == 'k' ||
                ch == 'l' || ch == 't' || ch == 'i' || ch == 'j')
                has_asc = true;
            if (ch == 'g' || ch == 'j' || ch == 'p' || ch == 'q' || ch == 'y')
                has_desc = true;
        } else if (ch == '@' || ch == '(' || ch == ')' || ch == '[' || ch == ']' || ch == '{' || ch == '}' ||
                   ch == '|' || ch == '$') {
            // Council round 9 (Neon): these reach about cap height and drop
            // below the baseline like a descender ("@levelsio" was measured
            // against an inflated cap height and drawn a weight too light).
            has_cap = true;
            has_desc = true;
        }
    }
    if (has_desc && (has_cap || has_asc))
        return 1.30;
    if (has_cap || has_asc)
        return 1.00;
    if (has_desc && has_low)
        return 1.02;
    if (has_low)
        return 0.72;
    return 1.00;
}

// Calibrated against Windows GDI 4-neighbour perimeter ratio (2*area/edges)/cap
// across Segoe UI Regular (0.074), Semibold (0.107), Bold (0.145), Black (0.188),
// plus Arial/Calibri/Consolas/Tahoma/Verdana/Georgia Regular (p90 <= 0.094).
// Council round 10 (Neon's line, built by Opus): the Semibold/Bold boundary
// moved from 0.128 to 0.120. Real bold faces at text sizes measure well under
// Segoe UI Bold's 0.145: Arial Bold on the generated TUNE pages 0.111-0.116
// (median, cap 11-20 px), the bold video title (Roboto Bold) 0.124, a bold
// post name and notice title 0.126-0.147, while Medium and Semibold faces
// measure 0.105-0.110 (video-page titles and chips). On nine traced TUNE pages
// the band that moves (0.120-0.128) held 26 Arial Bold and 14 Impact words and
// no Regular-face word, so only bold faces move.
inline constexpr double semibold_bold_ratio = 0.120;
inline std::uint8_t weight_tier_from_stroke_ratio(double ratio) noexcept {
    if (!std::isfinite(ratio) || ratio < 0.098)
        return 0;
    if (ratio < semibold_bold_ratio)
        return 1;
    if (ratio < 0.170)
        return 2;
    return 3;
}

struct StrokeVote {
    double ratio{};
    double implied_cap{};
    double stroke_px{};
    std::uint8_t tier{};
    bool has_vote{};
};

template <class Fit, class Colors>
inline StrokeVote measure_word_stroke_vote(std::string_view text, const Fit& fit, const Colors& colors) noexcept {
    StrokeVote out{};
    if (!fit.fitted || !fit.propagationComplete)
        return out;
    if (fit.inkArea < 20 || fit.inkEdges < 8 || fit.sampleStep < 1)
        return out;
    const double h = fit.v1 - fit.v0;
    const double w = fit.u1 - fit.u0;
    if (!std::isfinite(h) || !std::isfinite(w) || h < 11.0 || w < 4.0)
        return out;
    const double zone = word_vertical_zone_factor(text);
    const double cap = h / zone;
    if (cap < 11.0)
        return out;
    // Tiny single-character tokens ("I", "a", ".") have noisy area/perimeter ratios
    // and defer to their row's fitted consensus unless large display lettering.
    if (text.size() < 2 && fit.inkArea < 64)
        return out;
    double stroke_px = (2.0 * static_cast<double>(fit.inkArea) / static_cast<double>(fit.inkEdges)) *
                       static_cast<double>(fit.sampleStep);
    // Light ink on dark paper expands by ~0.55 px under sRGB midpoint thresholding
    // because 50% linear coverage maps to ~73% sRGB luma (>50% midpoint). Remove
    // that contrast-scaled bias so small dark-mode Regular text stays Regular,
    // except on outlined words whose cores are already strictly thresholded away
    // from their dark rim (no midpoint dilation).
    bool is_outlined{};
    if constexpr (requires { colors.has_outline; }) {
        is_outlined = colors.has_outline == 1;
    }
    if (colors.valid == 1 && fit.sampleStep == 1 && !is_outlined) {
        const int fl = (77 * colors.foreground[0] + 150 * colors.foreground[1] + 29 * colors.foreground[2]) / 256;
        const int bl = (77 * colors.background[0] + 150 * colors.background[1] + 29 * colors.background[2]) / 256;
        if (fl > bl + 24)
            stroke_px = std::max(0.5, stroke_px - 0.55 * static_cast<double>(fl - bl) / 255.0);
    }
    const double ratio = stroke_px / cap;
    if (!std::isfinite(ratio) || ratio <= 0.0 || ratio > 0.45)
        return out;
    out.ratio = ratio;
    out.implied_cap = cap;
    out.stroke_px = stroke_px;
    out.tier = weight_tier_from_stroke_ratio(ratio);
    out.has_vote = true;
    return out;
}

template <class Fit>
inline StrokeVote measure_word_stroke_vote(std::string_view text, const Fit& fit) noexcept {
    struct NeutralColors { int foreground[3]{0, 0, 0}, background[3]{255, 255, 255}; int valid{1}; };
    return measure_word_stroke_vote(text, fit, NeutralColors{});
}

// Council round 10 (Neon's line, built by Opus): one weight per run of
// same-style words. A single word's stroke vote scatters by about a quarter
// around its style's value (short words, letters over a photo, a split
// detector line), and the per-line snap below only reaches words within 0.028
// of the line median, so one caption or one title was drawn in two weights.
// Words are linked into style runs: a word and its nearest neighbour to the
// right on the same visual row, with the same ink brightness (within 40), the
// same outline state, a compatible letter height and at most a word space
// between them (an unmeasured word only within its own detector line). Runs on
// stacked rows of the same style (a paragraph, a caption) join when both are
// measured, they overlap horizontally, the row gap is small and their own
// medians agree; outlined caption rows join also when one is a lone unsure
// word. A group with two or more measured words that agree takes one weight:
// the one most of them already had from the line pass, the weight of their
// median ratio on a tie. A measured word keeps its own weight only when it
// differs from the median by real emphasis (1.4x): a bold word inside regular
// text (about 2x) stays bold, a word measured Semibold inside a bold title
// (noise, under 1.3x) does not. A different colour (a grey handle after a white
// name) is another run. Drawing only: no box, text or reading change.
inline constexpr double style_run_emphasis = 1.40;
template <class Word>
inline void vote_style_run_weights(std::span<Word> words, std::span<const StrokeVote> eff) {
    const std::size_t n = words.size();
    if (n < 2 || eff.size() != n)
        return;
    struct Geo {
        double x0{}, y0{}, x1{}, y1{}, cy{}, cap{};
        int luma{};
        bool outlined{}, valid{}, usable{};
    };
    std::vector<Geo> g(n);
    for (std::size_t i = 0; i < n; ++i) {
        const auto& q = words[i].quad;
        double x0 = q[0], x1 = q[0], y0 = q[1], y1 = q[1];
        for (int k = 1; k < 4; ++k) {
            x0 = std::min(x0, double(q[2 * k]));
            x1 = std::max(x1, double(q[2 * k]));
            y0 = std::min(y0, double(q[2 * k + 1]));
            y1 = std::max(y1, double(q[2 * k + 1]));
        }
        const auto& c = words[i].colors;
        const double h = y1 - y0;
        const double cap = eff[i].has_vote ? eff[i].implied_cap : h / word_vertical_zone_factor(words[i].text);
        bool outlined{};
        if constexpr (requires(const Word& word) { word.colors.has_outline; })
            outlined = c.valid == 1 && c.has_outline == 1;
        g[i] = {x0, y0, x1, y1, 0.5 * (y0 + y1), cap,
                (77 * c.foreground[0] + 150 * c.foreground[1] + 29 * c.foreground[2]) / 256, outlined, c.valid == 1,
                std::isfinite(cap) && cap >= 8.0 && x1 > x0 && h > 0};
    }
    std::vector<std::size_t> parent(n);
    for (std::size_t i = 0; i < n; ++i)
        parent[i] = i;
    const auto find = [&](std::size_t i) {
        while (parent[i] != i)
            i = parent[i] = parent[parent[i]];
        return i;
    };
    const auto same_style = [&](const Geo& a, const Geo& b, double min_cap) {
        if (a.outlined != b.outlined || (a.valid && b.valid && std::abs(a.luma - b.luma) > 40))
            return false;
        const double lo = std::min(a.cap, b.cap), hi = std::max(a.cap, b.cap);
        return lo >= hi * min_cap;
    };
    // 1. Row runs: each word and its nearest right-hand neighbour on its visual row.
    std::vector<std::size_t> by_y;
    for (std::size_t i = 0; i < n; ++i)
        if (g[i].usable)
            by_y.push_back(i);
    std::sort(by_y.begin(), by_y.end(), [&](auto a, auto b) { return g[a].cy < g[b].cy; });
    for (std::size_t k = 0; k < by_y.size(); ++k) {
        const auto i = by_y[k];
        const double hi_ = g[i].y1 - g[i].y0, window = 1.5 * hi_;
        std::size_t best = SIZE_MAX;
        double best_gap = 1e30;
        const auto consider = [&](std::size_t j) {
            const double hj = g[j].y1 - g[j].y0;
            const double ov = std::min(g[i].y1, g[j].y1) - std::max(g[i].y0, g[j].y0);
            if (ov < 0.5 * std::min(hi_, hj) || g[j].x0 < g[i].x1 - 0.3 * g[i].cap || g[j].x0 <= g[i].x0)
                return;
            if (const double gap = g[j].x0 - g[i].x1; gap < best_gap) {
                best_gap = gap;
                best = j;
            }
        };
        for (std::size_t m = k; m-- > 0 && g[i].cy - g[by_y[m]].cy <= window;)
            consider(by_y[m]);
        for (std::size_t m = k + 1; m < by_y.size() && g[by_y[m]].cy - g[i].cy <= window; ++m)
            consider(by_y[m]);
        if (best == SIZE_MAX)
            continue;
        const auto& a = g[i];
        const auto& b = g[best];
        const bool both_voted = eff[i].has_vote && eff[best].has_vote;
        const bool caption = a.outlined && b.outlined;
        // An unmeasured word joins only its own detector line, unless both are
        // outlined caption words (their boxes are often inflated or split).
        if (!both_voted && !caption && words[i].line != words[best].line)
            continue;
        if (best_gap <= std::max(6.0, 1.6 * std::min(a.cap, b.cap)) &&
            same_style(a, b, both_voted ? 0.75 : caption ? 0.55 : 0.68))
            parent[find(i)] = find(best);
    }
    // 2. Stacked rows of one style join (paragraphs, captions), unless their
    //    own medians differ by emphasis (a bold heading line over body text).
    struct Run {
        double x0{1e30}, y0{1e30}, x1{-1e30}, y1{-1e30};
        std::vector<double> caps, voted_caps, ratios;
        int luma{};
        bool outlined{}, valid{};
        double cap{}, median{};
    };
    std::unordered_map<std::size_t, Run> runs;
    for (std::size_t i = 0; i < n; ++i) {
        if (!g[i].usable)
            continue;
        auto& r = runs[find(i)];
        r.x0 = std::min(r.x0, g[i].x0);
        r.y0 = std::min(r.y0, g[i].y0);
        r.x1 = std::max(r.x1, g[i].x1);
        r.y1 = std::max(r.y1, g[i].y1);
        r.caps.push_back(g[i].cap);
        if (eff[i].has_vote) {
            r.ratios.push_back(eff[i].ratio);
            r.voted_caps.push_back(g[i].cap);
        }
        r.luma = g[i].luma;
        r.outlined = g[i].outlined;
        r.valid = g[i].valid;
    }
    const auto median_of = [](std::vector<double>& v) {
        std::sort(v.begin(), v.end());
        const auto m = v.size() / 2;
        return v.size() % 2 ? v[m] : std::sqrt(v[m - 1] * v[m]);
    };
    std::vector<std::size_t> run_order;
    for (auto& [root, r] : runs) {
        // Measured words give the run's letter height; an unsure word's box is often inflated.
        r.cap = r.voted_caps.empty() ? median_of(r.caps) : median_of(r.voted_caps);
        r.median = r.ratios.empty() ? 0.0 : median_of(r.ratios);
        run_order.push_back(root);
    }
    std::sort(run_order.begin(), run_order.end(), [&](auto a, auto b) { return runs[a].y0 < runs[b].y0; });
    const auto emphasis_apart = [](double a, double b) {
        return a > 0 && b > 0 && std::abs(std::log(a / b)) >= std::log(style_run_emphasis);
    };
    for (std::size_t k = 0; k < run_order.size(); ++k) {
        const auto& a = runs[run_order[k]];
        const double reach = std::max(4.0, 1.0 * a.cap);
        std::size_t best = SIZE_MAX;
        double best_gap = 1e30;
        for (std::size_t m = k + 1; m < run_order.size(); ++m) {
            const auto& b = runs[run_order[m]];
            if (b.y0 > a.y1 + reach)
                break;
            const double gap = b.y0 - a.y1;
            if (b.y0 < a.y0 + 0.5 * a.cap || std::min(a.x1, b.x1) <= std::max(a.x0, b.x0))
                continue;
            const Geo ga{0, 0, 0, 0, 0, a.cap, a.luma, a.outlined, a.valid, true};
            const Geo gb{0, 0, 0, 0, 0, b.cap, b.luma, b.outlined, b.valid, true};
            // Stacked rows join on measured evidence only: both runs measured, or
            // both outlined caption rows (one may be a single unsure word).
            const bool both_voted = !a.ratios.empty() && !b.ratios.empty();
            if (!both_voted && !(a.outlined && b.outlined))
                continue;
            if (!same_style(ga, gb, both_voted ? 0.80 : 0.55) || emphasis_apart(a.median, b.median))
                continue;
            if (gap < best_gap) {
                best_gap = gap;
                best = run_order[m];
            }
        }
        if (best != SIZE_MAX)
            parent[find(run_order[k])] = find(best);
    }
    // 3. One weight per group, emphasis kept.
    std::unordered_map<std::size_t, std::vector<std::size_t>> groups;
    for (std::size_t i = 0; i < n; ++i)
        if (g[i].usable)
            groups[find(i)].push_back(i);
    std::vector<double> ratios;
    for (const auto& [root, members] : groups) {
        (void)root;
        if (members.size() < 2)
            continue;
        ratios.clear();
        for (const auto i : members)
            if (eff[i].has_vote)
                ratios.push_back(eff[i].ratio);
        if (ratios.size() < 2)
            continue;
        double consensus = median_of(ratios);
        // Emphasis must not pull the consensus: take it again over the words
        // that agree with the first estimate.
        std::vector<double> agreeing;
        for (const double r : ratios)
            if (!emphasis_apart(r, consensus))
                agreeing.push_back(r);
        if (agreeing.size() < 2)
            continue;
        consensus = median_of(agreeing);
        // The group's weight is the one most of its agreeing measured words were
        // already given by the line pass above (the median ratio breaks a tie):
        // the run becomes consistent without a whole run flipping across a
        // boundary its median happens to sit on.
        std::array<unsigned, maximum_weight_tier + 1> count{};
        for (const auto i : members)
            if (eff[i].has_vote && !emphasis_apart(eff[i].ratio, consensus))
                ++count[std::min<std::uint8_t>(words[i].weight_tier, maximum_weight_tier)];
        auto tier = weight_tier_from_stroke_ratio(consensus);
        for (std::uint8_t t = 0; t <= maximum_weight_tier; ++t)
            if (count[t] > count[tier])
                tier = t;
        for (const auto i : members) {
            if (eff[i].has_vote && emphasis_apart(eff[i].ratio, consensus) && eff[i].tier != tier)
                words[i].weight_tier = eff[i].tier;
            else
                words[i].weight_tier = tier;
        }
    }
}

// Smooth per-word stroke weights along each detector line without erasing
// genuine inline bold emphasis. Unvoted words (short tokens, approximate/unfitted
// words) adopt their compatible row-mates' median tier; voted words snap only
// when within one tier-boundary noise band (0.028) of the row median ratio.
// Round 10: then one weight per run of same-style words (vote_style_run_weights).
template <class Word>
inline void smooth_line_weights(std::span<Word> words, std::span<const StrokeVote> votes) {
    if (words.size() != votes.size() || words.empty())
        return;
    std::unordered_map<unsigned, std::vector<std::size_t>> by_line;
    by_line.reserve(words.size());
    for (std::size_t i = 0; i < words.size(); ++i)
        by_line[words[i].line].push_back(i);

    const auto fg_luma = [](const auto& c) noexcept {
        return (77 * c.foreground[0] + 150 * c.foreground[1] + 29 * c.foreground[2]) / 256;
    };
    struct BoxInfo {
        double x0{}, y0{}, x1{}, y1{}, h{}, cy{}, cap{};
        int luma{};
    };
    std::vector<BoxInfo> info(words.size());
    std::vector<std::size_t> by_y;
    double max_voter_height = 0;
    for (std::size_t i = 0; i < words.size(); ++i) {
        const auto& q = words[i].quad;
        double x0 = q[0], x1 = q[0], y0 = q[1], y1 = q[1];
        for (int k = 1; k < 4; ++k) {
            x0 = std::min(x0, double(q[2 * k]));
            x1 = std::max(x1, double(q[2 * k]));
            y0 = std::min(y0, double(q[2 * k + 1]));
            y1 = std::max(y1, double(q[2 * k + 1]));
        }
        const double h = std::hypot(double(q[6]) - q[0], double(q[7]) - q[1]);
        const double z = word_vertical_zone_factor(words[i].text);
        const double cap = votes[i].has_vote ? votes[i].implied_cap : (h > 0 ? h / z : 0.0);
        info[i] = {x0, y0, x1, y1, std::max(1.0, y1 - y0), 0.5 * (y0 + y1), cap, fg_luma(words[i].colors)};
        if (votes[i].has_vote) {
            by_y.push_back(i);
            max_voter_height = std::max(max_voter_height, info[i].h);
        }
    }
    std::sort(by_y.begin(), by_y.end(), [&](auto a, auto b) { return info[a].cy < info[b].cy; });
    const auto nearby_votes = [&](double centre, double radius) {
        const auto first = std::lower_bound(by_y.begin(), by_y.end(), centre - radius,
            [&](auto j, double edge) { return info[j].cy < edge; });
        const auto last = std::upper_bound(first, by_y.end(), centre + radius,
            [&](double edge, auto j) { return edge < info[j].cy; });
        return std::span(first, last);
    };
    // A positive overlap is impossible outside this interval. The exact row
    // criteria still decide which of these candidates can vote.
    const auto overlap_radius = [&](std::size_t i) { return .5 * (info[i].h + max_voter_height); };

    const auto same_visual_row = [&](std::size_t i, std::size_t j, double min_overlap, double max_gap_mult) noexcept {
        const double ov = std::min(info[i].y1, info[j].y1) - std::max(info[i].y0, info[j].y0);
        const double ref_h = std::min(info[i].h, info[j].h);
        if (ov < ref_h * min_overlap)
            return false;
        const double gap_x = std::max(0.0, std::max(info[i].x0 - info[j].x1, info[j].x0 - info[i].x1));
        return gap_x <= std::max(180.0, max_gap_mult * ref_h);
    };

    // Pass 1: Normalize voted words whose box height was inflated by a tall
    // initial capital or tall punctuation mark (e.g., an exclamation mark).
    // Only triggers when measured stroke_px itself matches the shorter row peers,
    // so genuinely larger display headings (thicker strokes too) keep their own vote.
    std::vector<StrokeVote> eff(votes.begin(), votes.end());
    std::vector<double> peer_caps, peer_strokes;
    for (std::size_t i = 0; i < words.size(); ++i) {
        if (!votes[i].has_vote || !(votes[i].stroke_px > 0.0))
            continue;
        peer_caps.clear();
        peer_strokes.clear();
        const auto consider_shorter = [&](std::size_t j) {
            if (j == i || !votes[j].has_vote || !(votes[j].stroke_px > 0.0) ||
                votes[j].implied_cap >= votes[i].implied_cap * .80)
                return;
            if (words[i].colors.valid == 1 && words[j].colors.valid == 1 &&
                std::abs(info[i].luma - info[j].luma) > 56)
                return;
            peer_caps.push_back(votes[j].implied_cap);
            peer_strokes.push_back(votes[j].stroke_px);
        };
        std::size_t neighbour = SIZE_MAX;
        double neighbour_gap = 1e30;
        for (const auto j : by_line.at(words[i].line)) {
            const auto before = peer_caps.size();
            consider_shorter(j);
            if (peer_caps.size() > before) {
                const double gap = std::max(0.0, std::max(info[i].x0 - info[j].x1, info[j].x0 - info[i].x1));
                if (gap < neighbour_gap) {
                    neighbour_gap = gap;
                    neighbour = j;
                }
            }
        }
        for (const auto j : nearby_votes(info[i].cy, overlap_radius(i)))
            if (words[j].line != words[i].line && same_visual_row(i, j, 0.50, 8.0))
                consider_shorter(j);
        // Round 10 (Neon's line, built by Opus): one shorter neighbour is enough when
        // it is on the same line, a word space away, and its stroke width agrees
        // within a fifth ("Promotion" in a label chip, its box taken 27 px tall
        // beside "Unpaid/Self" at 19, both 1.8 px strokes: drawn Regular beside Bold).
        const bool one_neighbour = peer_caps.size() == 1 && neighbour != SIZE_MAX &&
                                   neighbour_gap <= std::max(6.0, 1.6 * votes[neighbour].implied_cap) &&
                                   votes[i].stroke_px >= votes[neighbour].stroke_px * 0.80 &&
                                   votes[i].stroke_px <= votes[neighbour].stroke_px * 1.25;
        if (peer_caps.size() < 2 && !one_neighbour)
            continue;
        std::sort(peer_caps.begin(), peer_caps.end());
        std::sort(peer_strokes.begin(), peer_strokes.end());
        const double row_cap = peer_caps[peer_caps.size() / 2];
        const double row_stroke = peer_strokes[peer_strokes.size() / 2];
        if (row_cap >= 11.0 && row_cap < votes[i].implied_cap * 0.80 &&
            votes[i].stroke_px >= row_stroke * 0.68 && votes[i].stroke_px <= row_stroke * 1.45) {
            const double norm_ratio = votes[i].stroke_px / row_cap;
            if (std::isfinite(norm_ratio) && norm_ratio > 0.0 && norm_ratio <= 0.45) {
                eff[i].ratio = norm_ratio;
                eff[i].implied_cap = row_cap;
                eff[i].tier = weight_tier_from_stroke_ratio(norm_ratio);
                info[i].cap = row_cap;
            }
        }
    }

    std::vector<double> ratios;
    std::vector<std::uint8_t> tiers;
    for (const auto& [line, indices] : by_line) {
        (void)line;
        for (const std::size_t i : indices) {
            const double cap_i = info[i].cap;
            if (!(cap_i >= 8.0)) {
                words[i].weight_tier = eff[i].has_vote ? eff[i].tier : 0;
                continue;
            }
            ratios.clear();
            tiers.clear();
            const int luma_i = info[i].luma;
            const auto consider = [&](std::size_t j, double min_height_ratio) {
                if (!eff[j].has_vote)
                    return;
                const double lo = std::min(cap_i, eff[j].implied_cap);
                const double hi = std::max(cap_i, eff[j].implied_cap);
                if (lo < hi * min_height_ratio)
                    return;
                if (words[i].colors.valid == 1 && words[j].colors.valid == 1 &&
                    std::abs(luma_i - info[j].luma) > 56)
                    return;
                ratios.push_back(eff[j].ratio);
                tiers.push_back(eff[j].tier);
            };
            for (const std::size_t j : indices)
                consider(j, eff[i].has_vote ? 0.68 : 0.40);
            // Split-line visual-row peers: also include close compatible same-row
            // neighbours on other detector lines so boundary noise is smoothed
            // consistently across a split row without merging unrelated columns.
            if (eff[i].has_vote) {
                for (const auto j : nearby_votes(info[i].cy, overlap_radius(i)))
                    if (words[j].line != words[i].line && same_visual_row(i, j, 0.50, 5.0))
                        consider(j, 0.72);
            }
            // Unfitted/approximate words split onto their own detector line still
            // inherit the weight of compatible fitted peers on the same visual row,
            // or from nearby outlined caption peers when part of an outlined caption block.
            if (ratios.empty() && !eff[i].has_vote) {
                const double nearby_radius = std::max(6.0, cap_i * .60);
                for (const auto j : nearby_votes(info[i].cy, std::max(overlap_radius(i), nearby_radius)))
                    if (same_visual_row(i, j, 0.40, 10.0) ||
                        (std::abs(info[j].cy - info[i].cy) <= nearby_radius &&
                         std::max(0.0, std::max(info[i].x0 - info[j].x1, info[j].x0 - info[i].x1)) <= std::max(200.0, cap_i * 10.0)))
                        consider(j, 0.35);
                if (ratios.empty()) {
                    bool outlined_i{};
                    if constexpr (requires(const Word& word) { word.colors.has_outline; }) {
                        outlined_i = words[i].colors.valid == 1 && words[i].colors.has_outline == 1;
                    }
                    if (outlined_i) {
                        const double radius = std::max(24.0, cap_i * 4.0);
                        for (const auto j : nearby_votes(info[i].cy, radius)) {
                            bool outlined_j{};
                            if constexpr (requires(const Word& word) { word.colors.has_outline; }) {
                                outlined_j = words[j].colors.valid == 1 && words[j].colors.has_outline == 1;
                            }
                            if (outlined_j && std::abs(info[j].cy - info[i].cy) <= radius)
                                consider(j, 0.40);
                        }
                    }
                }
            }
            if (ratios.empty()) {
                words[i].weight_tier = eff[i].has_vote ? eff[i].tier : 0;
                continue;
            }
            std::sort(ratios.begin(), ratios.end());
            std::sort(tiers.begin(), tiers.end());
            const double med_ratio = ratios[ratios.size() / 2];
            const std::uint8_t med_tier = tiers[tiers.size() / 2];
            if (!eff[i].has_vote) {
                words[i].weight_tier = med_tier;
            } else if (std::abs(eff[i].ratio - med_ratio) <= 0.028) {
                words[i].weight_tier = weight_tier_from_stroke_ratio(med_ratio);
            } else {
                words[i].weight_tier = eff[i].tier;
            }
        }
    }
    vote_style_run_weights<Word>(words, eff);
}

// Row colour vote (council round 8, Fable). An outlined caption word can be
// measured inside out: its dark rim taken as the ink and its light core as
// the paper, so it is drawn dark in a row of light words. The GPU rescue needs
// local evidence for the swap; this vote uses the row. A word is recoloured
// only when ALL of these hold:
//  - at least two words with a GPU-confirmed outline sit on its row or in its
//    caption block (the distance rules of propagate_line_outlines) and agree
//    on ink and rim colour;
//  - its ink is their rim colour, its paper is their ink colour, and their
//    ink and rim differ clearly in brightness;
//  - the paper ring (decision 0026) was measured and shows that the colour the
//    word calls paper does NOT surround its box. Selected or highlighted text,
//    which really is dark on a light box, has that box around it and stays.
// The word then takes their ink, paper and rim, and loses its flat-paper mark and
// its ink mask, which were measured with the swapped colours. No fit, box or text
// changes.
// Run it before propagate_line_outlines, while every outline is GPU-confirmed.
// Returns the indices of the recoloured words; their stroke measurement was
// taken on the rim and must not vote for a weight.
inline constexpr int row_colour_vote_ring = 48; // the ring differs from the "paper" by at least this
template <class Word>
inline std::vector<std::size_t> vote_row_colours(std::span<Word> words) {
    std::vector<std::size_t> changed;
    if (words.size() < 3)
        return changed;
    std::vector<std::size_t> donors;
    for (std::size_t i = 0; i < words.size(); ++i)
        if (words[i].colors.valid == 1 && words[i].colors.has_outline == 1 &&
            words[i].colors.outline_width >= 1 && words[i].colors.outline_width <= maximum_outline_width)
            donors.push_back(i);
    if (donors.size() < 2)
        return changed;
    const auto same_rgb = [](const int* a, const int* b, int tol) noexcept {
        return std::abs(a[0] - b[0]) <= tol && std::abs(a[1] - b[1]) <= tol && std::abs(a[2] - b[2]) <= tol;
    };
    const auto luma = [](const int* c) noexcept { return (77 * c[0] + 150 * c[1] + 29 * c[2]) / 256; };
    struct Extent { double height{}, cx{}, cy{}; };
    const auto extent = [](const std::array<float, 8>& q) noexcept {
        double x0 = q[0], x1 = q[0], y0 = q[1], y1 = q[1];
        for (int k = 1; k < 4; ++k) {
            x0 = std::min(x0, double(q[2 * k]));
            x1 = std::max(x1, double(q[2 * k]));
            y0 = std::min(y0, double(q[2 * k + 1]));
            y1 = std::max(y1, double(q[2 * k + 1]));
        }
        return Extent{y1 - y0, 0.5 * (x0 + x1), 0.5 * (y0 + y1)};
    };
    std::vector<std::size_t> nearby;
    for (std::size_t i = 0; i < words.size(); ++i) {
        auto& w = words[i];
        if (w.colors.valid != 1 || w.colors.has_outline == 1 || w.paper_spread == 255 ||
            w.paper_spread < row_colour_vote_ring)
            continue;
        const auto own = extent(w.quad);
        if (!(own.height >= 14.0))
            continue;
        nearby.clear();
        std::size_t nearest = SIZE_MAX;
        double best = 1e30;
        for (const auto d_idx : donors) {
            const auto& d = words[d_idx];
            if (!same_rgb(w.colors.foreground, d.colors.outline, 60) || !same_rgb(w.colors.background, d.colors.foreground, 60))
                continue;
            const int polarity = luma(d.colors.foreground) - luma(d.colors.outline);
            if (std::abs(polarity) < 80 || (luma(w.colors.foreground) - luma(w.colors.background)) * polarity >= 0)
                continue;
            const auto other = extent(d.quad);
            const double lo = std::min(own.height, other.height), hi = std::max(own.height, other.height);
            if (lo < hi * 0.58)
                continue;
            const double dy = std::abs(own.cy - other.cy), dx = std::abs(own.cx - other.cx);
            const bool same_line = w.line == d.line && dy <= hi * 1.5;
            if (!same_line && (dy > hi * 3.2 || dx > hi * 12.0))
                continue;
            nearby.push_back(d_idx);
            if (const double distance = dy * 2.0 + dx * 0.25; distance < best) {
                best = distance;
                nearest = d_idx;
            }
        }
        if (nearest == SIZE_MAX)
            continue;
        const auto& d = words[nearest];
        const auto agreeing = std::count_if(nearby.begin(), nearby.end(), [&](const auto other) {
            return same_rgb(words[other].colors.foreground, d.colors.foreground, 40) &&
                   same_rgb(words[other].colors.outline, d.colors.outline, 48);
        });
        if (agreeing < 2)
            continue;
        // Staged: a recoloured word never becomes a donor for the next one.
        changed.push_back(i);
        changed.push_back(nearest);
    }
    std::vector<std::size_t> result;
    for (std::size_t k = 0; k + 1 < changed.size(); k += 2) {
        auto& w = words[changed[k]];
        const auto& d = words[changed[k + 1]];
        for (int c = 0; c < 3; ++c) {
            w.colors.foreground[c] = d.colors.foreground[c];
            w.colors.background[c] = d.colors.background[c];
            w.colors.outline[c] = d.colors.outline[c];
        }
        w.colors.has_outline = 1;
        w.colors.outline_width = d.colors.outline_width;
        w.paper_spread = 255; // measured against the colour that was not the paper
        // The seeded ink mask (decision 0026) was grown from the same swapped colours:
        // it marks the rim, not the letters, so the cover must not paint with it.
        if constexpr (requires { w.ink_cover.reset(); })
            w.ink_cover.reset();
        result.push_back(changed[k]);
    }
    return result;
}

// Propagate GPU-confirmed matched outlines to words in the same caption block
// that sit wholly over a dark background matching the donor's outline (where
// local 3-colour separation is hidden), while never creating outlines on pages
// without a GPU-confirmed outlined donor.
template <class Word>
inline void propagate_line_outlines(std::span<Word> words) {
    if (words.size() < 2)
        return;
    std::vector<std::size_t> donors;
    for (std::size_t i = 0; i < words.size(); ++i)
        if (words[i].colors.valid == 1 && words[i].colors.has_outline == 1 &&
            words[i].colors.outline_width >= 1 && words[i].colors.outline_width <= maximum_outline_width)
            donors.push_back(i);
    if (donors.empty())
        return;

    const auto same_rgb = [](const int* a, const int* b, int tol) noexcept {
        return std::abs(a[0] - b[0]) <= tol && std::abs(a[1] - b[1]) <= tol && std::abs(a[2] - b[2]) <= tol;
    };
    const auto quad_bounds = [](const std::array<float, 8>& q) noexcept {
        double x0 = q[0], x1 = q[0], y0 = q[1], y1 = q[1];
        for (int k = 1; k < 4; ++k) {
            x0 = std::min(x0, double(q[2 * k]));
            x1 = std::max(x1, double(q[2 * k]));
            y0 = std::min(y0, double(q[2 * k + 1]));
            y1 = std::max(y1, double(q[2 * k + 1]));
        }
        return std::array<double, 4>{x0, y0, x1, y1};
    };

    for (std::size_t i = 0; i < words.size(); ++i) {
        auto& w = words[i];
        if (w.colors.valid != 1 || w.colors.has_outline == 1)
            continue;
        const auto wb = quad_bounds(w.quad);
        const double wh = wb[3] - wb[1];
        const double wcx = 0.5 * (wb[0] + wb[2]), wcy = 0.5 * (wb[1] + wb[3]);
        if (!(wh >= 14.0))
            continue;
        std::size_t best_donor = SIZE_MAX;
        double best_dist = 1e30;
        for (const std::size_t d_idx : donors) {
            const auto& d = words[d_idx];
            if (!same_rgb(w.colors.foreground, d.colors.foreground, 40))
                continue;
            const auto db = quad_bounds(d.quad);
            const double dh = db[3] - db[1];
            const double dcx = 0.5 * (db[0] + db[2]), dcy = 0.5 * (db[1] + db[3]);
            const double lo = std::min(wh, dh), hi = std::max(wh, dh);
            if (lo < hi * 0.58)
                continue;
            const bool same_line = (w.line == d.line) && std::abs(wcy - dcy) <= hi * 1.5;
            const double dy = std::abs(wcy - dcy);
            const double dx = std::abs(wcx - dcx);
            if (!same_line && (dy > hi * 3.2 || dx > hi * 12.0))
                continue;
            const int bg_luma = (77 * w.colors.background[0] + 150 * w.colors.background[1] + 29 * w.colors.background[2]) / 256;
            const int out_luma = (77 * d.colors.outline[0] + 150 * d.colors.outline[1] + 29 * d.colors.outline[2]) / 256;
            if (!same_line && std::abs(bg_luma - out_luma) > 90 && bg_luma > 100)
                continue;
            const double dist = dy * 2.0 + dx * 0.25;
            if (dist < best_dist) {
                best_dist = dist;
                best_donor = d_idx;
            }
        }
        if (best_donor != SIZE_MAX) {
            const auto& d = words[best_donor];
            w.colors.has_outline = 1;
            w.colors.outline_width = d.colors.outline_width;
            for (int c = 0; c < 3; ++c)
                w.colors.outline[c] = d.colors.outline[c];
        }
    }
}

} // namespace okuread::prototype
