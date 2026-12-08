#include "line_raster.hpp"
#include <cstdio>

namespace okuread::reading_fixture::native
{
namespace
{
// Block-aware row typography for an approximate word. Looks first for fitted
// peers on the same visual row across the drawing block (handling split lines
// and single adjacent multi-character peers), then falls back to the block's
// uniform adjacent-row scale for an isolated whole-row approximate word without
// shrinking genuinely larger headings.
template <class MeasureFn, class PeerCapFn>
inline RowTypography approx_row_typography(const SourceWord &word, const SourceBox &monitor,
                                           SourceBox word_natural, std::span<const SourceLine> context,
                                           MeasureFn &&measure_outline, int word_cap, PeerCapFn &&peer_cap)
{
    if (!word.is_approximate() || word.displaced || word.drawing == SourceWord::Drawing::approximate_separate ||
        word_natural.width <= 0 || word_natural.height <= 0)
        return {};
    struct Vote { double scale{}, baseline{}, gap{}; std::size_t chars{}; double width_ratio{}; };
    std::vector<Vote> strict_row, loose_row;
    const int word_luma = surface_luma(word.foreground);
    const double wy0 = word.box.y, wy1 = static_cast<double>(word.box.bottom()), wh = word.box.height;
    const double wx0 = word.box.x, wx1 = static_cast<double>(word.box.right());
    const auto peer_scale = [&](const SourceWord &peer, double scale) {
        const int cap = word_cap > 0 ? peer_cap(peer) : 0;
        return cap > 0 && cap != word_cap ? scale * cap / word_cap : scale;
    };

    const auto same_mon = [&](const SourceBox &m) noexcept {
        return m.x == monitor.x && m.y == monitor.y && m.width == monitor.width && m.height == monitor.height;
    };

    for (const auto &line : context)
    {
        if (!same_mon(line.monitor))
            continue;
        for (const auto &other : line.words)
        {
            if (other.origin == word.origin || !other.has_quad ||
                (other.drawing != SourceWord::Drawing::replace && other.drawing != SourceWord::Drawing::tilted))
                continue;
            const bool strict = approx_peer_text(other.text, true);
            const bool loose = strict || approx_peer_text(other.text, false);
            if (!loose)
                continue;
            const auto frame = upright_frame(other, 5.0);
            if (!frame)
                continue;
            const double oy0 = other.box.y + frame->top, oy1 = other.box.y + frame->bottom;
            const double oh = oy1 - oy0, ow = frame->right - frame->left;
            if (oh <= 0 || ow <= 0)
                continue;
            const double ov = std::min(wy1, oy1) - std::max(wy0, oy0);
            const double min_h = std::min(wh, oh), max_h = std::max(wh, oh);
            if (ov < min_h * .40 || min_h < max_h * .35)
                continue;
            const double ox0 = other.box.x + frame->left, ox1 = other.box.x + frame->right;
            const double gap = std::max(0.0, std::max(wx0 - ox1, ox0 - wx1));
            if (gap > std::max(200.0, oh * 12.0))
                continue;
            if (word.has_colors && other.has_colors && std::abs(word_luma - surface_luma(other.foreground)) > 64)
                continue;
            const auto nat = measure_outline(other);
            if (nat.height < 8 || nat.width <= 0)
                continue;
            const double scale = oh / nat.height;
            const double width_ratio = (scale * nat.width) / ow;
            if (!(scale > 0) || width_ratio > 1.32)
                continue;
            const Vote v{peer_scale(other, scale), oy0 - nat.y * scale, gap, other.text.size(), width_ratio};
            if (strict)
                strict_row.push_back(v);
            loose_row.push_back(v);
        }
    }

    const auto resolve_row = [](std::vector<Vote> &votes) -> RowTypography {
        if (votes.size() >= 2)
        {
            const auto med = [&](auto proj) {
                const auto mid = votes.begin() + votes.size() / 2;
                std::nth_element(votes.begin(), mid, votes.end(), [&](const auto &a, const auto &b) { return proj(a) < proj(b); });
                const double upper = proj(*mid);
                if (votes.size() % 2)
                    return upper;
                const double lower = proj(*std::max_element(votes.begin(), mid,
                                                            [&](const auto &a, const auto &b) { return proj(a) < proj(b); }));
                return .5 * (lower + upper);
            };
            const double scale = med([](const Vote &v) { return v.scale; });
            const double baseline = med([](const Vote &v) { return v.baseline; });
            const auto agreeing = std::count_if(votes.begin(), votes.end(), [&](const Vote &v) {
                return std::abs(v.scale - scale) <= .15 * scale &&
                       std::abs(v.baseline - baseline) <= std::max(2.0, 3.0 * scale);
            });
            if (agreeing >= 2 && static_cast<std::size_t>(agreeing) * 2 > votes.size())
                return {scale, baseline, true};
        }
        return {};
    };

    if (const auto fit = resolve_row(strict_row); fit.scale > 0)
        return fit;
    if (const auto fit = resolve_row(loose_row); fit.scale > 0)
        return fit;
    // Single immediate multi-character fitted neighbour (e.g. trailing "-" or "..." on a short row).
    if (loose_row.size() == 1)
    {
        const auto &v = loose_row[0];
        if (v.chars >= 3 && v.gap <= std::max(40.0, 3.0 * wh) && v.width_ratio >= .55 && v.width_ratio <= 1.25)
            return {v.scale, v.baseline, true};
    }

    // Tier 2: Whole-row approximate word surrounded by uniform rows in the same
    // drawing block (no same-row peers). Only shrink an over-tall approximate box
    // whose width matches the block scale, never a genuinely larger heading.
    if (!loose_row.empty() || word.text.size() < 3)
        return {};
    std::vector<double> block_scales;
    const double wcy = .5 * (wy0 + wy1);
    for (const auto &line : context)
    {
        if (!same_mon(line.monitor))
            continue;
        for (const auto &other : line.words)
        {
            if (other.origin == word.origin || !other.has_quad ||
                (other.drawing != SourceWord::Drawing::replace && other.drawing != SourceWord::Drawing::tilted) ||
                !approx_peer_text(other.text, true))
                continue;
            if (word.has_colors && other.has_colors)
            {
                if (std::abs(word_luma - surface_luma(other.foreground)) > 48)
                    continue;
                if (word.has_outline != other.has_outline)
                    continue;
            }
            const auto frame = upright_frame(other, 5.0);
            if (!frame)
                continue;
            const double oy0 = other.box.y + frame->top, oy1 = other.box.y + frame->bottom;
            const double oh = oy1 - oy0, ow = frame->right - frame->left;
            if (oh <= 0 || ow <= 0)
                continue;
            const double dy = std::abs(.5 * (oy0 + oy1) - wcy);
            if (dy > std::max(64.0, 3.0 * std::max(wh, oh)))
                continue;
            const double ox0 = other.box.x + frame->left, ox1 = other.box.x + frame->right;
            const double horiz_gap = std::max(0.0, std::max(wx0 - ox1, ox0 - wx1));
            if (horiz_gap > std::max(64.0, 2.5 * oh))
                continue;
            const auto nat = measure_outline(other);
            if (nat.height < 8 || nat.width <= 0)
                continue;
            const double scale = oh / nat.height;
            if (!(scale > 0) || scale * nat.width > 1.30 * ow)
                continue;
            block_scales.push_back(peer_scale(other, scale));
        }
    }
    if (block_scales.size() < 3)
        return {};
    std::sort(block_scales.begin(), block_scales.end());
    const double med = block_scales[block_scales.size() / 2];
    const auto agreeing = std::count_if(block_scales.begin(), block_scales.end(),
                                        [&](double s) { return std::abs(s - med) <= .15 * med; });
    if (agreeing < 3 || static_cast<std::size_t>(agreeing) * 2 <= block_scales.size())
        return {};
    const double pred_h = word_natural.height * med;
    const double pred_w = word_natural.width * med;
    if (pred_h >= wh * .92 || wh > pred_h * 2.2)
        return {};
    if (word.box.width < pred_w * .55 || word.box.width > pred_w * 1.40)
        return {};
    return {med, 0.0, false};
}
// Council round 9 (Neon): small ordinary text was drawn too light (ink mass
// 0.6-0.7 of the source on the owner's dark pages, measured weight right).
// Glyph coverage is the share of a pixel inside the outline, and the overlay
// is composed with it in sRGB, so a half covered pixel of light letters on
// dark paper shows half the sRGB step. The source's text renderer blends
// closer to linear light and adds contrast: that pixel is much brighter there
// and the letters look heavier. So the coverage of a partly covered pixel is
// raised along an ease-out curve, more for light ink on darker paper than for
// dark ink on lighter paper. Coverage at or below 16 (the faint fringe) is
// kept, so the drawn footprint does not grow (no blur, no halo) and covered
// pixels stay full: only the anti-aliased stroke edge inside it gets stronger.
} // namespace

unsigned rasterize_line(const SourceLine &source, Appearance appearance, bool text_only, RasterPalette colors,
                               HFONT font, Bitmap &canvas, RasterWorkspace &workspace,
                               const std::atomic<bool> *revoked,
                               const GlyphFontSet *weight_fonts, PaperCover cover,
                               std::atomic<unsigned> *covered_words,
                               std::span<const SourceLine> context)
try
{
    auto &profile = RasterProfile::get();
    auto profile_began = RasterProfile::now();
    struct PixelSpan { RasterProfile &profile; long long &began; bool &armed; ~PixelSpan() { if (armed) profile.add(RasterProfile::pixels, began); } };
    bool pixels_armed{};
    PixelSpan pixel_span{profile, profile_began, pixels_armed};
    const auto b = source.bounds();
    const auto stride = static_cast<std::size_t>(canvas.width);
    demand(canvas.width >= b.width && canvas.height >= b.height, "Native line canvas is smaller than its line.");
    const bool outlined = appearance == Appearance::diagnostic_outline;
    const COLORREF bg = outlined ? colors.window : RGB(255, 255, 255),
                   fg = outlined ? colors.window_text : RGB(0, 0, 0);
    const auto paper_fill = static_cast<unsigned>(GetRValue(bg)) << 16 | static_cast<unsigned>(GetGValue(bg)) << 8 | GetBValue(bg);
    for (int y = 0; y < b.height; ++y)
        std::fill_n(canvas.pixels + y * stride, b.width, paper_fill);
    const auto word_font = [&](const SourceWord &word) noexcept {
        return (weight_fonts && !weight_fonts->empty()) ? weight_fonts->select(drawing_weight(word)) : font;
    };
    const bool mixed_faces = source.words.size() > 1 && std::any_of(source.words.begin(), source.words.end(),
        [&](const auto &word) { return word_font(word) != word_font(source.words.front()); });
    // Validated source lines contain at most 32 words.
    std::array<int, 32> row_caps{};
    std::array<int, GlyphFontSet::count> tier_caps{};
    tier_caps.fill(-1);
    const auto previous_font = SelectObject(canvas.dc, font);
    HFONT active_font = font;
    const auto cap_for = [&](const SourceWord &word) {
        auto &cap = tier_caps[std::min<std::size_t>(drawing_weight(word), tier_caps.size() - 1)];
        if (cap < 0)
        {
            const auto face = word_font(word);
            if (face != active_font)
            {
                SelectObject(canvas.dc, face);
                active_font = face;
            }
            cap = font_cap_height(canvas.dc, workspace.outlines_known(face));
        }
        return cap;
    };
    const BaselineAlignment alignment(canvas.dc);
    SetBkMode(canvas.dc, TRANSPARENT);
    SetTextColor(canvas.dc, fg);
    unsigned word_index{};
    auto &natural_ink = workspace.natural_ink;
    natural_ink.clear();
    natural_ink.reserve(source.words.size());
    workspace.note_peak();
    for (const auto &word : source.words)
    {
        failure_context.word = ++word_index;
        if (revoked && revoked->load(std::memory_order_relaxed))
            throw std::runtime_error("Publication revoked.");
        const HFONT wf = word_font(word);
        if (wf != active_font)
        {
            SelectObject(canvas.dc, wf);
            active_font = wf;
        }
        const LatinOutlines *table =
            (workspace.reuse_outlines && workspace.compose_outlines) ? workspace.outlines_for(wf, canvas.dc) : nullptr;
        if (mixed_faces || word.is_approximate())
            row_caps[word_index - 1] = cap_for(word);
        int saved{};
        LONG left{}, top{}, right{}, bottom{};
        // The outline bounds depend only on the selected font and the text:
        // every word starts from the same restored DC state. Reuse them for
        // repeated words within this publication (bit-identical bounds).
        bool outlined_glyphs{};
        unsigned unmeasured{};
        bool composed = table && table->bounds(word.text, left, top, right, bottom, outlined_glyphs, &unmeasured);
        if (!composed && unmeasured)
        {
            // The first word of this process with a character of a later block.
            table->extend(unmeasured, canvas.dc);
            composed = table->bounds(word.text, left, top, right, bottom, outlined_glyphs);
        }
        const auto known = composed ? workspace.outline_bounds.end() : workspace.outline_bounds.find(word.text);
        if (composed)
        {
            // As for a path without points below.
            if (!outlined_glyphs)
            {
                natural_ink.push_back({});
                undrawn_words.fetch_add(1, std::memory_order_relaxed);
                continue;
            }
        }
        else if (workspace.reuse_outlines && known != workspace.outline_bounds.end() && known->second.font == wf)
        {
            left = known->second.left;
            top = known->second.top;
            right = known->second.right;
            bottom = known->second.bottom;
        }
        else
        {
            saved = SaveDC(canvas.dc);
            demand(saved != 0, "Native batch glyph path state failed.");
            const auto bounds = measure_ink_path(canvas.dc, word, workspace);
            // The selected font and its linked fonts may give this text no
            // outline at all (a colour or bitmap glyph, a blank character),
            // or more points than the bound. Such a word is left undrawn:
            // its accessible text stays and the rest of the overlay is drawn.
            if (bounds.width <= 0 || bounds.height <= 0)
            {
                RestoreDC(canvas.dc, saved);
                natural_ink.push_back({});
                undrawn_words.fetch_add(1, std::memory_order_relaxed);
                continue;
            }
            left = bounds.x;
            top = bounds.y;
            right = left + bounds.width;
            bottom = top + bounds.height;
            if (workspace.outline_bounds.size() < RasterWorkspace::maximum_outlines)
            {
                workspace.outline_bounds.insert_or_assign(word.text, RasterWorkspace::Outline{wf, left, top, right, bottom});
                workspace.outline_text_bytes += word.text.size() * sizeof(wchar_t);
                workspace.note_peak();
            }
        }
        if (right <= left || bottom <= top)
        {
            // An outline without area (see above): leave the word undrawn.
            if (saved)
                RestoreDC(canvas.dc, saved);
            natural_ink.push_back({});
            undrawn_words.fetch_add(1, std::memory_order_relaxed);
            continue;
        }
        natural_ink.push_back({left, top, right - left, bottom - top});
        if (saved)
            RestoreDC(canvas.dc, saved);
    }
    const auto row = row_typography(source, natural_ink, mixed_faces ? std::span(row_caps).first(source.words.size())
                                                                   : std::span<int>{});
    std::vector<RowTypography> approx_rows;
    const bool has_approx = std::any_of(source.words.begin(), source.words.end(),
                                        [](const auto &w) { return w.is_approximate(); });
    if (has_approx)
    {
        const std::span<const SourceLine> peer_lines =
            context.empty() ? std::span<const SourceLine>(&source, 1) : context;
        const auto measure_peer = [&](const SourceWord &peer) -> SourceBox {
            const HFONT wf = word_font(peer);
            const LatinOutlines *table =
                (workspace.reuse_outlines && workspace.compose_outlines) ? workspace.outlines_known(wf) : nullptr;
            if (!table && workspace.reuse_outlines && workspace.compose_outlines)
            {
                if (wf != active_font)
                {
                    SelectObject(canvas.dc, wf);
                    active_font = wf;
                }
                table = workspace.outlines_for(wf, canvas.dc);
            }
            LONG left{}, top{}, right{}, bottom{};
            bool outlined_glyphs{};
            unsigned unmeasured{};
            bool composed = table && table->bounds(peer.text, left, top, right, bottom, outlined_glyphs, &unmeasured);
            if (!composed && unmeasured)
            {
                if (wf != active_font)
                {
                    SelectObject(canvas.dc, wf);
                    active_font = wf;
                }
                table->extend(unmeasured, canvas.dc);
                composed = table->bounds(peer.text, left, top, right, bottom, outlined_glyphs);
            }
            if (composed)
                return (outlined_glyphs && right > left && bottom > top) ? SourceBox{left, top, right - left, bottom - top}
                                                                         : SourceBox{};
            const auto known = workspace.outline_bounds.find(peer.text);
            if (workspace.reuse_outlines && known != workspace.outline_bounds.end() && known->second.font == wf)
                return (known->second.right > known->second.left && known->second.bottom > known->second.top)
                           ? SourceBox{known->second.left, known->second.top, known->second.right - known->second.left,
                                       known->second.bottom - known->second.top}
                           : SourceBox{};
            if (wf != active_font)
            {
                SelectObject(canvas.dc, wf);
                active_font = wf;
            }
            const auto saved = SaveDC(canvas.dc);
            if (!saved)
                return {};
            const auto bounds = measure_ink_path(canvas.dc, peer, workspace);
            RestoreDC(canvas.dc, saved);
            if (bounds.width <= 0 || bounds.height <= 0)
                return {};
            if (workspace.outline_bounds.size() < RasterWorkspace::maximum_outlines)
            {
                workspace.outline_bounds.insert_or_assign(
                    peer.text, RasterWorkspace::Outline{wf, bounds.x, bounds.y, bounds.x + bounds.width, bounds.y + bounds.height});
                workspace.outline_text_bytes += peer.text.size() * sizeof(wchar_t);
                workspace.note_peak();
            }
            return bounds;
        };
        approx_rows.resize(source.words.size()); // scale 0: no fit
        for (std::size_t i = 0; i < source.words.size(); ++i)
        {
            const auto &w = source.words[i];
            if (!w.is_approximate() || natural_ink[i].width <= 0)
                continue;
            const auto peer_cap = [&](const SourceWord &peer) {
                return word_font(peer) == word_font(w) ? row_caps[i] : cap_for(peer);
            };
            const auto fit = approx_row_typography(w, source.monitor, natural_ink[i], peer_lines, measure_peer, row_caps[i], peer_cap);
            if (fit.scale > 0)
                approx_rows[i] = fit;
        }
    }
    std::array<HFONT, 32> approximate_faces{};
    std::array<RowTypography, 32> word_rows{};
    for (std::size_t i = 0; i < source.words.size(); ++i)
    {
        const auto &word = source.words[i];
        if (!mixed_faces)
            word_rows[i] = row;
        else if (row_caps[i] > 0)
            word_rows[i] = {row.scale / row_caps[i], row.baseline};
        // An unsure word takes the row fitted from its drawn peers (Neon, round 8);
        // a measured condensed face (Sol) may still replace that below.
        if (!approx_rows.empty() && approx_rows[i].scale > 0)
            word_rows[i] = approx_rows[i];
        if (word.drawing == SourceWord::Drawing::approximate)
            approximate_faces[i] = fit_condensed_display(canvas.dc, word, natural_ink[i], word_rows[i], workspace, word_font(word), row_caps[i]);
    }
    const auto drawing_font = [&](std::size_t i) {
        return approximate_faces[i] ? approximate_faces[i] : word_font(source.words[i]);
    };
    for (std::size_t i = 0; i < source.words.size(); ++i)
    {
        const auto &word = source.words[i];
        if (natural_ink[i].width <= 0 || word.has_quad || compressed_approximation(word) || plain_on_grid(word, workspace))
            continue;
        failure_context.word = static_cast<unsigned>(i + 1);
        if (revoked && revoked->load(std::memory_order_relaxed))
            throw std::runtime_error("Publication revoked.");
        // The rows are fitted after every word is measured, so this second
        // pass selects the word's weight again before it draws.
        if (const HFONT wf = drawing_font(i); wf != active_font)
        {
            SelectObject(canvas.dc, wf);
            active_font = wf;
        }
        const auto saved = SaveDC(canvas.dc);
        demand(saved!=0,"Native batch glyph state failed.");
        IntersectClipRect(canvas.dc, word.box.x - b.x, word.box.y - b.y, static_cast<int>(word.box.right() - b.x),
                          static_cast<int>(word.box.bottom() - b.y));
        demand(SetGraphicsMode(canvas.dc, GM_ADVANCED) != 0, "Native batch transform mode failed.");
        const int x = word.box.x - b.x, y = word.box.y - b.y;
        const auto transform = plain_glyph_transform(word, natural_ink[i], word_rows[i], x, y);
        const auto runs=space_caption_runs(word,workspace.outlines_known(drawing_font(i)),word.box.width,transform);
        if (runs.empty()) {
            demand(SetWorldTransform(canvas.dc, &transform) &&
                       TextOutW(canvas.dc, 0, 0, word.text.data(), static_cast<int>(word.text.size())),
                   "Native batch glyph transform failed.");
        } else {
            for (const auto& run : runs) {
                auto positioned=run.transform;
                positioned.eDx+=x;
                demand(SetWorldTransform(canvas.dc,&positioned) &&
                           TextOutW(canvas.dc,0,0,run.text.data(),static_cast<int>(run.text.size())),
                       "Native batch spaced word run failed.");
            }
        }
        RestoreDC(canvas.dc, saved);
    }
    SelectObject(canvas.dc, previous_font);
    GdiFlush();
    profile.add(RasterProfile::glyphs, profile_began);
    profile_began = RasterProfile::now();
    pixels_armed = true;
    const std::array<int, 3> background{GetBValue(bg), GetGValue(bg), GetRValue(bg)},
        foreground{GetBValue(fg), GetGValue(fg), GetRValue(fg)};
    workspace.clear_masks(static_cast<std::size_t>(b.width) * b.height);
    auto &coverage = workspace.coverage;
    auto &paper = workspace.paper;
    unsigned ink{};
    for (std::size_t i = 0; i < source.words.size(); ++i)
    {
        const auto &word = source.words[i];
        if (word.has_quad || natural_ink[i].width <= 0 || plain_on_grid(word, workspace))
            continue;
        for (int y = word.box.y - b.y; y < word.box.bottom() - b.y; ++y)
            for (int x = word.box.x - b.x; x < word.box.right() - b.x; ++x)
            {
                const auto at = static_cast<std::size_t>(y) * b.width + x;
                const auto pixel = canvas.pixels[y * stride + x];
                paper[at] = 1;
                int alpha{};
                for (unsigned c = 0; c < 3; ++c)
                    if (foreground[c] != background[c])
                        alpha = std::max(alpha, std::abs(static_cast<int>((pixel >> (8 * c)) & 255) - background[c]) *
                                                    255 / std::abs(foreground[c] - background[c]));
                coverage[at] = static_cast<unsigned char>(std::clamp(alpha, 0, 255));
            }
    }
    // Words without a quad first, as when they were drawn into the canvas
    // before any projected word. Counted with the outlines, like that drawing.
    const auto plain_began = RasterProfile::now();
    for (std::size_t i = 0; i < source.words.size(); ++i)
        if (natural_ink[i].width > 0 && plain_on_grid(source.words[i], workspace))
            plain_coverage(source, source.words[i], natural_ink[i], drawing_font(i), coverage, paper, workspace, word_rows[i]);
    profile.add(RasterProfile::glyphs, plain_began);
    for (std::size_t i = 0; i < source.words.size(); ++i)
        if (natural_ink[i].width <= 0)
            continue;
        else if(compressed_approximation(source.words[i])) {
            const auto began=RasterProfile::now();
            compressed_coverage(source,source.words[i],natural_ink[i],drawing_font(i),coverage,paper,workspace);
            profile.add(RasterProfile::compressed,began);
        }
        else if (source.words[i].has_quad) {
            const auto began=RasterProfile::now();
            const auto &word = source.words[i];
            auto natural = natural_ink[i];
            auto word_row = word_rows[i];
            const auto display_font = fit_condensed_display(canvas.dc, word, natural, word_row, workspace, word_font(word), row_caps[i]);
            project_coverage(source, word, natural, display_font ? display_font : word_font(word), coverage, paper, workspace, word_row);
            profile.add(RasterProfile::projected,began);
        }
    const auto compose_began=RasterProfile::now();
    struct ComposeSpan { RasterProfile &profile; long long began; ~ComposeSpan() { profile.add(RasterProfile::compose, began); } } compose_span{profile, compose_began};
    for (int y = 0; y < b.height; ++y)
        std::fill_n(canvas.pixels + y * stride, b.width, 0U);
    const auto expected =
        static_cast<unsigned>(GetRValue(fg)) << 16 | static_cast<unsigned>(GetGValue(fg)) << 8 | GetBValue(fg);
    for (const auto &word : source.words)
    {
        const auto system_rgb = [](COLORREF color) {
            return (std::uint32_t(GetRValue(color)) << 16) | (std::uint32_t(GetGValue(color)) << 8) |
                   GetBValue(color);
        };
        const bool measured = appearance == Appearance::source_colors && word.has_colors;
        if (measured && text_only) {
            const auto start = static_cast<std::size_t>(word.box.y-b.y)*b.width + word.box.x-b.x;
            auto alpha=std::span(coverage).subspan(start);
            if (word.has_outline) register_caption_letters(word,alpha,std::span(paper).subspan(start),b.width);
            else retain_small_word_bearings(word,alpha,b.width);
        }
        const auto ink_rgb = measured ? word.foreground : system_rgb(colors.window_text);
        const auto paper_rgb = measured ? word.background : system_rgb(colors.window);
        // Decision 0026: the whole box of a covered word is opaque paper, so no
        // stroke of the original letters shows beside or between the new ones.
        // Round 8: the seeded ink mask (decision 0026 amended). Round 9: its
        // rectangle may reach past this box; that part is painted with the block.
        const bool masked = measured && text_only && !outlined && cover == PaperCover::ink && word.ink_cover;
        const bool covered = !masked && measured && text_only && !outlined &&
                             (cover == PaperCover::flat || cover == PaperCover::ink) && word.flat_paper;
        if ((covered || masked) && covered_words)
            covered_words->fetch_add(1, std::memory_order_relaxed);
        // High contrast must keep opaque system paper behind word ink so
        // letters remain legible over arbitrary screen backgrounds.
        const bool opaque_paper = !text_only || appearance == Appearance::high_contrast || covered;
        const bool matched_outline = measured && word.has_outline && !opaque_paper && !outlined;
        const bool fallback_outline = word.is_approximate() && !word.has_colors && !opaque_paper;
        // Crisp 1-pixel 4-neighbour matched rim seeded only from solid core
        // pixels: in transparent mode the screen already shows the source
        // outline, so a tight rim preserves contrast at the stroke edge without
        // closing letter counters or spilling wide dark halos over photos.
        const int bx0 = word.box.x - b.x, bx1 = static_cast<int>(word.box.right() - b.x - 1);
        const int by0 = word.box.y - b.y, by1 = static_cast<int>(word.box.bottom() - b.y - 1);
        const unsigned rim_weight = word.box.height < 25 ? 44U : 76U;
        const std::uint8_t *contrast = measured ? ink_contrast_for(ink_rgb, paper_rgb) : nullptr;
        for (int y = word.box.y - b.y; y < word.box.bottom() - b.y; ++y)
            for (int x = word.box.x - b.x; x < word.box.right() - b.x; ++x)
            {
                const auto at = static_cast<std::size_t>(y) * b.width + x;
                if (!paper[at])
                {
                    // Box pixels outside the word's quad (a sub-pixel edge, a tilt).
                    if (covered)
                        canvas.pixels[y * stride + x] = 0xff000000U | paper_rgb;
                    continue;
                }
                if (!outlined && !fallback_outline && !matched_outline)
                {
                    const unsigned alpha = contrast ? contrast[coverage[at]] : coverage[at];
                    unsigned rgb{};
                    for (unsigned c = 0; c < 3; ++c)
                    {
                        const auto ink_channel = (ink_rgb >> (8 * c)) & 255,
                                   paper_channel = (paper_rgb >> (8 * c)) & 255;
                        rgb |= ((ink_channel * alpha + (opaque_paper ? paper_channel * (255 - alpha) : 0) + 127) /
                                255) << (8 * c);
                    }
                    canvas.pixels[y * stride + x] = ((opaque_paper ? 255U : alpha) << 24) | rgb;
                    ink += alpha > 0;
                    continue;
                }
                if (matched_outline)
                {
                    const unsigned alpha = coverage[at];
                    if (alpha == 255)
                    {
                        canvas.pixels[y * stride + x] = 0xff000000U | ink_rgb;
                        ++ink;
                        continue;
                    }
                    unsigned core_nbr{};
                    if (x > bx0) core_nbr = std::max(core_nbr, static_cast<unsigned>(coverage[at - 1]));
                    if (x < bx1) core_nbr = std::max(core_nbr, static_cast<unsigned>(coverage[at + 1]));
                    if (y > by0) core_nbr = std::max(core_nbr, static_cast<unsigned>(coverage[at - b.width]));
                    if (y < by1) core_nbr = std::max(core_nbr, static_cast<unsigned>(coverage[at + b.width]));
                    const unsigned halo = core_nbr >= matched_outline_seed ? (core_nbr * rim_weight + 127U) / 255U : 0U;
                    const unsigned behind = halo * (255U - alpha) / 255U, composed = alpha + behind;
                    unsigned rgb{};
                    for (unsigned c = 0; c < 3; ++c)
                    {
                        const auto fg_c = (ink_rgb >> (8 * c)) & 255, out_c = (word.outline >> (8 * c)) & 255;
                        rgb |= ((fg_c * alpha + out_c * behind + 127) / 255) << (8 * c);
                    }
                    canvas.pixels[y * stride + x] = (composed << 24) | rgb;
                    ink += composed > 0;
                    continue;
                }
                unsigned edge{};
                for (int dy = -1; dy <= 1; ++dy)
                    for (int dx = -1; dx <= 1; ++dx)
                        if (x + dx >= word.box.x - b.x && x + dx < word.box.right() - b.x &&
                            y + dy >= word.box.y - b.y && y + dy < word.box.bottom() - b.y)
                            edge =
                                std::max(edge, static_cast<unsigned>(
                                                   coverage[static_cast<std::size_t>(y + dy) * b.width + x + dx]));
                const unsigned alpha = coverage[at], behind = edge * (255 - alpha) / 255, composed = alpha + behind;
                unsigned rgb{};
                for (unsigned c = 0; c < 3; ++c) {
                    const auto channel=fallback_outline?((ink_rgb>>(8*c))&255):static_cast<unsigned>(foreground[c]);
                    rgb |= (channel * alpha / 255 + (255 - channel) * behind / 255) << (8 * c);
                }
                canvas.pixels[y * stride + x] = (composed << 24) | rgb;
                ink += fallback_outline?composed>0:composed >= 200 && rgb == expected;
            }
        if (masked)
        {
            // The new letters, as drawn above with transparent paper, go over the
            // background measured around the original letters, on their pixels only
            // (inside this box; the rest of the rectangle goes with the block).
            const auto r = cover_rectangle(word);
            word.ink_cover->each_masked_if(
                [&](unsigned mx, unsigned my) {
                    const int x = r.x + static_cast<int>(mx), y = r.y + static_cast<int>(my);
                    return x >= word.box.x && x < word.box.right() && y >= word.box.y && y < word.box.bottom();
                },
                [&](unsigned mx, unsigned my, std::uint32_t fill) {
                    const int x = r.x + static_cast<int>(mx), y = r.y + static_cast<int>(my);
                    under_cover(canvas.pixels[static_cast<std::size_t>(y - b.y) * stride + x - b.x], fill);
                });
        }
    }
    // A valid 1x4 source token has at most four foreground pixels. Require
    // positive glyph coverage, not a size-dependent five-pixel minimum.
    if(!ink) {
        unsigned covered{},masked{},quads{},approx{},compressed{},units{};
        for(size_t i=0;i<static_cast<size_t>(b.width)*b.height;++i){covered+=coverage[i]>0;masked+=paper[i]!=0;}
        for(const auto& word:source.words){quads+=word.has_quad;approx+=word.is_approximate();compressed+=compressed_approximation(word);units+=static_cast<unsigned>(word.text.size());}
        std::fprintf(stderr,"{\"event\":\"raster_zero_ink\",\"words\":%zu,\"width\":%d,\"height\":%d,\"coverage_pixels\":%u,\"paper_pixels\":%u,\"quad_words\":%u,\"approximate_words\":%u,\"outlined\":%s,\"text_only\":%s}\n",source.words.size(),b.width,b.height,covered,masked,quads,approx,outlined?"true":"false",text_only?"true":"false");
        std::fprintf(stderr,"{\"event\":\"raster_zero_geometry\",\"compressed_words\":%u,\"utf16_units\":%u,\"natural_width\":%d,\"natural_height\":%d}\n",compressed,units,natural_ink.empty()?0:natural_ink.front().width,natural_ink.empty()?0:natural_ink.front().height);
    }
    // A line that leaves no ink (every word undrawable, or coverage that
    // rounds to nothing) is not a reason to refuse the whole overlay: the
    // caller draws nothing for it and its accessible text stays.
    if (!ink)
        inkless_lines.fetch_add(1, std::memory_order_relaxed);
    return ink;
}
catch (...)
{
    workspace.discard();
    throw;
}
} // namespace okuread::reading_fixture::native
