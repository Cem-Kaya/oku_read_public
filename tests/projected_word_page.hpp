#pragma once
// Generated projected words for tests and benches (no HWND, capture, input,
// saved text or pixels): a page of distinct words with real outline boxes,
// each in a box of its own size as OCR fits them, and for every untilted word
// the rectangle the fitted transform intends for its ink.
#include "block_visual.hpp"
#include <random>
#include <set>

namespace okuread::reading_fixture::generated
{
namespace n = okuread::reading_fixture::native;
struct ProjectedWordPage
{
    SourceLines source;
    std::vector<ReadingBlock> blocks;
    // Intended ink rectangle in page pixels, by (line, word), in drawing order.
    // `plain` marks a word without a quad, whose ink fills its box.
    struct Target { std::size_t line{}, word{}; double left{}, top{}, right{}, bottom{}; bool plain{}; };
    std::vector<Target> targets;
};
// Outline bounds as rasterize_line measures them.
inline SourceBox outline_bounds(HDC dc, const std::wstring &text)
{
    const auto saved = SaveDC(dc);
    SetTextAlign(dc, TA_LEFT | TA_BASELINE);
    SetBkMode(dc, TRANSPARENT); // An opaque background would add the character cells to the path.
    BeginPath(dc);
    TextOutW(dc, 0, 0, text.data(), static_cast<int>(text.size()));
    EndPath(dc);
    const auto count = GetPath(dc, nullptr, nullptr, 0);
    std::vector<POINT> points(static_cast<std::size_t>(std::max(count, 0)));
    std::vector<BYTE> kinds(points.size());
    if (count > 0)
        GetPath(dc, points.data(), kinds.data(), count);
    AbortPath(dc);
    RestoreDC(dc, saved);
    if (points.empty())
        return {};
    LONG left = points[0].x, right = left, top = points[0].y, bottom = top;
    for (const auto point : points)
    {
        left = std::min(left, point.x);
        right = std::max(right, point.x);
        top = std::min(top, point.y);
        bottom = std::max(bottom, point.y);
    }
    return {left, top, right - left, bottom - top};
}
// mix 0: lines at `body` pixels of em height, some at 1.3 and 2.2 times that;
// mix 1: line sizes spread evenly over 10 to 60 pixels. `font` is the -32 glyph font.
// With `plain_every` above zero, every word whose number leaves a remainder
// of one by it is an approximate word without a quad, stretched to its box
// as the product draws a word whose ink could not be fitted.
inline ProjectedWordPage projected_word_page(unsigned words, int body, int mix, HFONT font, unsigned plain_every = 0)
{
    static const wchar_t *const syllables[]{L"re", L"ad", L"ing", L"set", L"ti", L"ngs", L"win", L"dow", L"dis", L"play", L"mo",
                                            L"ni", L"tor", L"con", L"ue", L"op", L"ons", L"que", L"st", L"in", L"ven", L"ry",
                                            L"he", L"al", L"th", L"sa", L"ve", L"for", L"est", L"ri", L"ver", L"qui", L"et",
                                            L"ma", L"p", L"gy", L"ju", L"ly", L"ko", L"x", L"z"};
    ProjectedWordPage page;
    std::mt19937 random(20261124U + words * 7U + static_cast<unsigned>(body));
    std::uniform_real_distribution<double> unit(0, 1);
    n::Bitmap measure({0, 0, 8, 8});
    const auto previous = SelectObject(measure.dc, font);
    std::vector<std::size_t> paragraph;
    std::set<std::wstring> used;
    int y = 10;
    for (unsigned i = 0, line = 0; i < words; ++line)
    {
        SourceLine row{{0, 0, 16384, 30720}, {}};
        // One text size per line, as on a page.
        const double pick = unit(random);
        const double size = mix ? 10 + 50 * unit(random) : pick < .7 ? body : pick < .9 ? body * 1.3 : body * 2.2;
        int x = 10, tallest = 0;
        for (int k = 0; k < 8 && i < words; ++k, ++i)
        {
            std::wstring text;
            do
            {
                text.clear();
                for (unsigned part = 0, parts = 1 + random() % 3; part < parts; ++part)
                    text += syllables[random() % std::size(syllables)];
                if (random() % 5 == 0)
                    text[0] = static_cast<wchar_t>(text[0] - L'a' + L'A');
            } while (text.size() < 2 || !used.insert(text).second);
            const auto natural = outline_bounds(measure.dc, text);
            n::demand(natural.width > 0 && natural.height > 0, "Generated word outline failed.");
            // The box is the source ink of another font at about this size:
            // an em of `size` pixels with a few percent of fitting noise, and
            // a width up to a seventh narrower or a quarter wider than ours.
            const double scale = size / 32 * (.96 + .08 * unit(random)), aspect = .85 + .40 * unit(random);
            const int width = std::max(3, static_cast<int>(std::lround(natural.width * scale * aspect))),
                      height = std::max(3, static_cast<int>(std::lround(natural.height * scale)));
            row.words.push_back({{x, y, width, height}, text, 0, 0xffffff, false});
            auto &word = row.words.back();
            const float w = static_cast<float>(width), h = static_cast<float>(height);
            if (plain_every && i % plain_every == 1)
            {
                // The unit draws below are spent on a projected word; spend
                // them here too so the rest of the page stays the same.
                for (int draws = 0; draws < 4; ++draws)
                    (void)unit(random);
                word.drawing = SourceWord::Drawing::approximate;
                word.approximate = true;
                page.targets.push_back({line, row.words.size() - 1, static_cast<double>(x), static_cast<double>(y),
                                        static_cast<double>(x + width), static_cast<double>(y + height), true});
                x += width + std::max(4, height / 2);
                tallest = std::max(tallest, height);
                continue;
            }
            const bool tilted = i % 6 == 5;
            const float t = tilted ? static_cast<float>(1 + i % 3) : 0.F;
            const float l = static_cast<float>(-.4 + .8 * unit(random)), r = w + static_cast<float>(-.4 + .8 * unit(random)),
                        top = static_cast<float>(-.4 + .8 * unit(random)), bottom = h + static_cast<float>(-.4 + .8 * unit(random));
            word.quad = tilted ? std::array<float, 8>{0.F, t, w, 0.F, w, h - t, 0.F, h}
                               : std::array<float, 8>{l, top, r, top, r, bottom, l, bottom};
            word.has_quad = true;
            word.drawing = SourceWord::Drawing::tilted;
            const auto projection = source_projection(word.quad, width, height);
            n::demand(projection.has_value(), "Generated word projection failed.");
            if (!tilted)
            {
                const auto &p = *projection;
                const auto transform = n::fitted_glyph_transform(natural, p.width, p.height, p.raster_width / p.width,
                                                                 p.raster_height / p.height);
                const double sx = p.width / p.raster_width, sy = p.height / p.raster_height;
                const double left = l + (transform.eDx + static_cast<double>(transform.eM11) * natural.x) * sx,
                             upper = top + (transform.eDy + static_cast<double>(transform.eM22) * natural.y) * sy;
                page.targets.push_back({line, row.words.size() - 1, x + left, y + upper,
                                        x + left + static_cast<double>(transform.eM11) * natural.width * sx,
                                        y + upper + static_cast<double>(transform.eM22) * natural.height * sy});
            }
            x += width + std::max(4, height / 2);
            tallest = std::max(tallest, height);
        }
        row.validate();
        page.source.lines.push_back(std::move(row));
        paragraph.push_back(line);
        y += tallest + std::max(6, tallest / 2);
    }
    SelectObject(measure.dc, previous);
    SourceBox bounds = page.source.lines.front().bounds();
    for (const auto &line : page.source.lines)
        bounds = united(bounds, line.bounds());
    page.blocks.push_back({paragraph, bounds, {}});
    return page;
}
// Signed distance in pixels of each drawn ink edge from the intended
// rectangle, one entry per untilted word that left ink. Ink is alpha at or
// above 16, as in the placement audit. Draws line by line with `workspace`.
struct ProjectedWordFit
{
    std::vector<double> left, right, top, bottom, worst;
    std::uint64_t coverage{}, squares{};
    std::size_t inkless{};
    // The words without a quad alone.
    std::vector<double> plain_worst;
    std::uint64_t plain_coverage{}, plain_squares{};
    double plain_sharpness() const { return plain_coverage ? static_cast<double>(plain_squares) / (255.0 * static_cast<double>(plain_coverage)) : 0.0; }
    double plain_over(double limit) const
    {
        return plain_worst.empty() ? 0.0
                                   : static_cast<double>(std::count_if(plain_worst.begin(), plain_worst.end(), [&](double v) { return v > limit; })) / plain_worst.size();
    }
    // 1 for ink that is only full or empty; lower the softer the edges are.
    double sharpness() const { return coverage ? static_cast<double>(squares) / (255.0 * static_cast<double>(coverage)) : 0.0; }
    double over(double limit) const
    {
        return worst.empty() ? 0.0
                             : static_cast<double>(std::count_if(worst.begin(), worst.end(), [&](double v) { return v > limit; })) / worst.size();
    }
};
inline ProjectedWordFit projected_word_fit(const ProjectedWordPage &page, HFONT font, n::RasterWorkspace &workspace)
{
    ProjectedWordFit fit;
    std::size_t next{};
    for (std::size_t index = 0; index < page.source.lines.size(); ++index)
    {
        const auto &line = page.source.lines[index];
        const auto b = line.bounds();
        n::Bitmap canvas({0, 0, b.width, b.height});
        n::rasterize_line(line, n::Appearance::source_colors, true, n::RasterPalette::current(), font, canvas, workspace);
        for (; next < page.targets.size() && page.targets[next].line == index; ++next)
        {
            const auto &target = page.targets[next];
            const auto &box = line.words[target.word].box;
            int l = box.width, r = -1, t = box.height, bottom = -1;
            for (int y = 0; y < box.height; ++y)
                for (int x = 0; x < box.width; ++x)
                {
                    const auto alpha = workspace.coverage[static_cast<std::size_t>(box.y - b.y + y) * b.width + box.x - b.x + x];
                    fit.coverage += alpha;
                    fit.squares += static_cast<unsigned>(alpha) * alpha;
                    if (target.plain)
                    {
                        fit.plain_coverage += alpha;
                        fit.plain_squares += static_cast<unsigned>(alpha) * alpha;
                    }
                    if (alpha >= 16)
                    {
                        l = std::min(l, x);
                        r = std::max(r, x);
                        t = std::min(t, y);
                        bottom = std::max(bottom, y);
                    }
                }
            if (r < 0)
            {
                ++fit.inkless;
                continue;
            }
            const double el = box.x + l - target.left, er = box.x + r + 1 - target.right, et = box.y + t - target.top,
                         eb = box.y + bottom + 1 - target.bottom;
            fit.left.push_back(el);
            fit.right.push_back(er);
            fit.top.push_back(et);
            fit.bottom.push_back(eb);
            fit.worst.push_back(std::max({std::abs(el), std::abs(er), std::abs(et), std::abs(eb)}));
            if (target.plain)
                fit.plain_worst.push_back(fit.worst.back());
        }
    }
    return fit;
}
} // namespace okuread::reading_fixture::generated
