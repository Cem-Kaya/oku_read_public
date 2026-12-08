// Generated glyphs only; no HWND, capture, input, saved text or pixels.
// The optimized projected-word coverage (padded glyph-alpha plane) must be
// byte-identical to the original bounds-checked sampling, kept verbatim here
// as the reference, over generated tilted, perspective and clipped quads.
// That comparison runs with each word's own exact glyph scale. The product
// default draws at a size from GlyphSizeGrid (council round 4), which cannot
// be byte-identical; it is compared with the exact drawing by paper mask,
// ink box and coverage.
#include "projected_word_page.hpp"
#include <cstdio>
#include <limits>
#include <random>
#include <thread>

using namespace okuread::reading_fixture;
namespace n = okuread::reading_fixture::native;

namespace
{
// Council round 2 track B reference: project_coverage before the alpha plane.
void reference_coverage(const SourceLine &source, const SourceWord &word, SourceBox natural, HFONT font,
                        std::span<unsigned char> coverage, std::span<unsigned char> paper, n::RasterWorkspace &workspace)
{
    const auto projection = source_projection(word.quad, word.box.width, word.box.height);
    n::demand(projection.has_value(), "Native source projection is not qualified.");
    const auto &p = *projection;
    auto &glyph = workspace.acquire(p.raster_width, p.raster_height);
    for (int y = 0; y < p.raster_height; ++y)
        std::fill_n(glyph.pixels + static_cast<std::size_t>(y) * glyph.width, p.raster_width, 0x00ffffffU);
    const auto previous = SelectObject(glyph.dc, font);
    SetTextAlign(glyph.dc, TA_LEFT | TA_BASELINE);
    SetBkMode(glyph.dc, TRANSPARENT);
    SetTextColor(glyph.dc, RGB(0, 0, 0));
    n::demand(SetGraphicsMode(glyph.dc, GM_ADVANCED) != 0, "Native glyph reference mode failed.");
    // Compute the expected ink size and origin directly in raster pixels.
    const double uniform = std::min(p.width / natural.width, p.height / natural.height);
    const double uniform_width = natural.width * uniform;
    const double ink_width = std::min({p.width, uniform_width * 1.33,
                                      uniform_width * 1.25 + .30 * p.height});
    const double ink_height = std::min(p.height, natural.height * uniform * 1.10);
    const double raster_width = ink_width / p.width * p.raster_width;
    const double raster_height = ink_height / p.height * p.raster_height;
    const double scale_x = raster_width / natural.width, scale_y = raster_height / natural.height;
    const double left = (p.raster_width - raster_width) / 2;
    const double top = (p.raster_height - raster_height) / 2;
    // Shift down at most half a pixel, with a bottom margin of at least one
    // pixel whenever the original centered fit leaves that much room.
    const double bias = std::max(0.0, std::min(.5, top - 1));
    const XFORM transform{static_cast<FLOAT>(scale_x), 0, 0, static_cast<FLOAT>(scale_y),
                          static_cast<FLOAT>(left - natural.x * scale_x),
                          static_cast<FLOAT>(top + bias - natural.y * scale_y)};
    n::demand(SetWorldTransform(glyph.dc, &transform) &&
                  TextOutW(glyph.dc, 0, 0, word.text.data(), static_cast<int>(word.text.size())),
              "Native projected glyph reference failed.");
    SelectObject(glyph.dc, previous);
    GdiFlush();
    const auto b = source.bounds();
    const auto sample = [&](int x, int y) {
        if (x < 0 || y < 0 || x >= p.raster_width || y >= p.raster_height)
            return 0.0;
        const auto rgb = glyph.pixels[static_cast<std::size_t>(y) * glyph.width + x];
        return static_cast<double>(255 - std::min({rgb & 255U, (rgb >> 8) & 255U, (rgb >> 16) & 255U}));
    };
    for (int y = 0; y < word.box.height; ++y)
        for (int x = 0; x < word.box.width; ++x)
        {
            const auto unit = SourceProjection::map(p.inverse, x + .5, y + .5);
            if (!unit || unit->x < 0 || unit->y < 0 || unit->x >= 1 || unit->y >= 1)
                continue;
            const auto at = static_cast<std::size_t>(word.box.y - b.y + y) * b.width + word.box.x - b.x + x;
            paper[at] = 1;
            const auto rx = unit->x * p.raster_width - .5, ry = unit->y * p.raster_height - .5;
            const auto ix = static_cast<int>(std::floor(rx)), iy = static_cast<int>(std::floor(ry));
            const auto fx = rx - ix, fy = ry - iy;
            const auto alpha = (sample(ix, iy) * (1 - fx) + sample(ix + 1, iy) * fx) * (1 - fy) +
                               (sample(ix, iy + 1) * (1 - fx) + sample(ix + 1, iy + 1) * fx) * fy;
            coverage[at] = static_cast<unsigned char>(std::clamp(std::lround(alpha), 0L, 255L));
        }
}

void projected_column_insertion()
{
    // Same column map for all rows, with different lengths of available
    // paper. The gap must be duplicated exactly, including faint alpha.
    const std::array<unsigned char, 16> paper{
        1, 1, 1, 1, 1, 1, 0, 0,
        0, 1, 1, 1, 1, 1, 1, 0,
    };
    std::array<unsigned char, 16> alpha{
        0, 200, 7, 66, 5, 0, 0, 0,
        0, 180, 0, 65, 0, 0, 0, 0,
    };
    const std::array<unsigned char, 16> expected{
        0, 200, 7, 7, 66, 5, 0, 0,
        0, 180, 0, 0, 65, 0, 0, 0,
    };
    n::ProjectedColumnScratch scratch;
    n::fill_projected_columns(alpha, paper, 8, 8, 2, 3, scratch);
    n::demand(alpha == expected, "Projected insertion changed an original alpha column or crossed the paper edge.");
    const std::array<unsigned char, 8> full_paper{1, 1, 1, 1, 1, 1, 1, 1};
    std::array<unsigned char, 8> touching{0, 180, 16, 200, 32, 0, 0, 0};
    const auto original = touching;
    n::fill_projected_columns(touching, full_paper, 8, 8, 1, 3, scratch);
    n::demand(touching == original, "Fill widened a visible stroke in a word with no gap.");
}

void size_grid()
{
    // Every pair of scales lands on a grid size within half a step on each
    // axis, and a grid size is its own nearest size, so all words of one
    // size pass GDI the same bits.
    const double half_height = std::exp2(.5 / n::GlyphSizeGrid::height_steps_per_octave) * 1.0001,
                 half_width = std::exp2(.5 / n::GlyphSizeGrid::width_steps_per_octave) * 1.0001;
    for (double y = .01; y < 64; y *= 1.0137)
        for (const double aspect : {.71, .9, 1., 1.047, 1.33, 1.9})
        {
            const double x = y * aspect;
            const auto drawn = n::GlyphSizeGrid::nearest(static_cast<FLOAT>(x), static_cast<FLOAT>(y));
            n::demand(static_cast<bool>(drawn) && drawn.y / y < half_height && y / drawn.y < half_height &&
                          drawn.x / x < half_width && x / drawn.x < half_width,
                      "A grid size is more than half a step from the fitted size.");
            const auto again = n::GlyphSizeGrid::nearest(drawn.x, drawn.y);
            n::demand(again.x == drawn.x && again.y == drawn.y, "A grid size is not stable.");
        }
    const auto inf = std::numeric_limits<FLOAT>::infinity(), nan = std::numeric_limits<FLOAT>::quiet_NaN();
    n::demand(!n::GlyphSizeGrid::nearest(0, 1) && !n::GlyphSizeGrid::nearest(1, -1) && !n::GlyphSizeGrid::nearest(inf, 1) &&
                  !n::GlyphSizeGrid::nearest(1, nan),
              "The size grid accepted a scale it cannot draw.");
}
// Real outlines: words drawn at grid sizes must lie on the rectangle the
// fitted transform intends for their ink, no worse than words drawn at
// their own exact scale, and far fewer sizes than words must be drawn.
void grid_fit()
{
    namespace g = okuread::reading_fixture::generated;
    const auto font = CreateFontW(-32, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0, ANTIALIASED_QUALITY, 0, L"Segoe UI");
    n::demand(font != nullptr, "Grid fit font failed.");
    for (const auto [body, mix] : {std::pair{14, 0}, std::pair{22, 0}, std::pair{16, 1}})
    {
        const auto page = g::projected_word_page(320, body, mix, font);
        n::RasterWorkspace exact, grid;
        exact.snap_glyph_sizes = false;
        exact.compose_outlines = false;
        grid.snap_glyph_sizes = true;
        grid.fit_glyph_ink = 1;
        exact.fill_projected_slack = grid.fill_projected_slack = false; // Judge the glyph drawing alone.
        std::vector<n::RasterWorkspace::GlyphScales> scales;
        grid.glyph_scale_log = &scales;
        const auto before = g::projected_word_fit(page, font, exact), after = g::projected_word_fit(page, font, grid);
        std::vector<std::pair<FLOAT, FLOAT>> sizes;
        for (const auto &scale : scales)
            sizes.push_back({scale.drawn_x, scale.drawn_y});
        std::sort(sizes.begin(), sizes.end());
        sizes.erase(std::unique(sizes.begin(), sizes.end()), sizes.end());
        const double coverage = static_cast<double>(after.coverage) / static_cast<double>(before.coverage);
        std::printf("{\"event\":\"native_projection_grid_fit\",\"body_px\":%d,\"mix\":%d,\"words\":%zu,\"fit_words\":%zu,\"distinct_sizes\":%zu,\"exact_edge_over_1px\":%.4f,\"grid_edge_over_1px\":%.4f,\"exact_edge_over_2px\":%.4f,\"grid_edge_over_2px\":%.4f,\"coverage_ratio\":%.4f}\n",
                    body, mix, scales.size(), after.worst.size(), sizes.size(), before.over(1), after.over(1), before.over(2), after.over(2), coverage);
        n::demand(scales.size() == 320 && after.inkless == 0 && after.worst.size() == before.worst.size() && after.worst.size() > 200,
                  "A grid size lost a word's ink.");
        n::demand(after.over(1) <= before.over(1) && after.over(2) <= before.over(2) && after.over(2) <= .02,
                  "Words at grid sizes lie further from their fitted rectangle than words at exact scale.");
        n::demand(coverage > .95 && coverage < 1.06, "Grid sizes changed the drawn coverage.");
        n::demand(sizes.size() * 2 <= scales.size(), "The size grid did not group words.");
    }
    DeleteObject(font);
}

bool preserves_columns(std::span<const unsigned char> before, std::span<const unsigned char> after,
                       int width, int height)
{
    int last = 0;
    for (int y = 0; y < height; ++y)
        for (int x = 0; x < width; ++x)
            if (before[static_cast<std::size_t>(y) * width + x])
                last = std::max(last, x + 1);
    int matched = 0;
    for (int x = 0; x < width && matched < last; ++x)
    {
        bool equal = true;
        for (int y = 0; equal && y < height; ++y)
        {
            const auto row = static_cast<std::size_t>(y) * width;
            equal = before[row + matched] == after[row + x];
        }
        matched += equal;
    }
    return matched == last;
}

void empty_grid_redraw()
{
    namespace g = okuread::reading_fixture::generated;
    const auto font = CreateFontW(-32, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0,
                                  ANTIALIASED_QUALITY, 0, L"Segoe UI");
    n::demand(font != nullptr, "Empty grid test font failed.");
    auto page = g::projected_word_page(1, 14, 0, font);
    auto &line = page.source.lines.front();
    auto &word = line.words.front();
    n::Bitmap measurement({0, 0, 8, 8});
    const auto previous = SelectObject(measurement.dc, font);
    const auto natural = g::outline_bounds(measurement.dc, word.text);
    SelectObject(measurement.dc, previous);
    const auto bounds = line.bounds();
    const auto pixels = static_cast<std::size_t>(bounds.width) * bounds.height;
    std::vector<unsigned char> expected(pixels), expected_paper(pixels), coverage(pixels), paper(pixels);
    n::RasterWorkspace exact, grid;
    exact.snap_glyph_sizes = false;
    exact.fill_projected_slack = grid.fill_projected_slack = false;
    grid.snap_glyph_sizes = grid.reuse_projected = true;
    grid.fit_glyph_ink = 0;
    std::vector<n::RasterWorkspace::GlyphScales> scales;
    grid.glyph_scale_log = &scales;
    n::project_coverage(line, word, natural, font, expected, expected_paper, exact);
    n::demand(std::ranges::any_of(expected, [](auto alpha) { return alpha >= 16; }), "Exact word has no visible ink.");
    n::project_coverage(line, word, natural, font, coverage, paper, grid);
    n::demand(grid.projected_alpha.size() == 1 && scales.back().placement == n::RasterWorkspace::GlyphPlacement::ratio,
              "Failed to prime one snapped glyph plane.");
    // Simulate a snapped draw that lost all ink while exact scale is visible.
    constexpr unsigned char clear = 0;
    std::ranges::fill(grid.projected_alpha.begin()->second, clear);
    std::ranges::fill(coverage, clear);
    std::ranges::fill(paper, clear);
    grid.fit_glyph_ink = 1;
    n::project_coverage(line, word, natural, font, coverage, paper, grid);
    n::demand(scales.back().placement == n::RasterWorkspace::GlyphPlacement::redrawn_empty &&
                  coverage == expected && paper == expected_paper,
              "An empty snapped plane did not restore the exact word and quad mask.");
    word.text = L" ";
    std::ranges::fill(coverage, clear);
    std::ranges::fill(paper, clear);
    n::project_coverage(line, word, natural, font, coverage, paper, grid);
    n::demand(scales.back().placement == n::RasterWorkspace::GlyphPlacement::redrawn_empty &&
                  std::ranges::none_of(coverage, [](auto alpha) { return alpha != 0; }) && paper == expected_paper,
              "A blank glyph must remain blank after exact redraw.");
    DeleteObject(font);
}
} // namespace

// The outline table must give every word the outline bounds its own path
// gives (council round 5): every pair of characters, which covers every
// advance and every kerning pair, and generated words.
void outline_table()
{
    namespace g = okuread::reading_fixture::generated;
    std::wstring all;
    for (wchar_t c = n::LatinOutlines::first; c <= n::LatinOutlines::last; ++c)
        if (n::LatinOutlines::block_of(c))
            all.push_back(c);
    n::demand(all.size() == 95 + 95 + 128 && n::LatinOutlines::block_of(0xad) == 0 && n::LatinOutlines::block_of(0x7f) == 0 &&
                  n::LatinOutlines::block_of(0x180) == 0 && n::LatinOutlines::block_of(L'\t') == 0,
              "The outline table blocks changed.");
    for (const int font_height : {-28, -32, -256})
    {
        const auto font = CreateFontW(font_height, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0, ANTIALIASED_QUALITY, 0, L"Segoe UI");
        n::demand(font != nullptr, "Outline table font failed.");
        n::Bitmap canvas({0, 0, 8, 8});
        const auto previous = SelectObject(canvas.dc, font);
        SetTextAlign(canvas.dc, TA_LEFT | TA_BASELINE);
        SetBkMode(canvas.dc, TRANSPARENT);
        LONG left{}, top{}, right{}, bottom{};
        bool any{};
        unsigned unmeasured{};
        const std::wstring turkish = L"\x00e7\x0131k\x0131\x015f";
        // The largest size is prepared as the app prepares its glyph font:
        // every block is measured before any word asks.
        if (font_height == -256)
            n::LatinOutlines::prepare(font);
        const auto *table = n::LatinOutlines::of(font, canvas.dc);
        n::demand(table != nullptr && table == n::LatinOutlines::of(font, canvas.dc), "The outline table of the product font is not usable.");
        // Otherwise a later block is measured when a word first needs it.
        if (!table->bounds(turkish, left, top, right, bottom, any, &unmeasured))
        {
            n::demand(font_height != -256 && unmeasured == 0b110, "A word of later blocks did not ask for both.");
            const auto expected = g::outline_bounds(canvas.dc, turkish);
            bool consistent = true;
            std::atomic<bool> reading{};
            std::atomic<bool> extended{};
            std::jthread reader([&] {
                reading.store(true, std::memory_order_release);
                do
                {
                    LONG l{}, t{}, r{}, b{};
                    bool ink{};
                    if (table->bounds(turkish, l, t, r, b, ink))
                        consistent &= ink && l == expected.x && t == expected.y &&
                                      r - l == expected.width && b - t == expected.height;
                } while (!extended.load(std::memory_order_acquire));
            });
            while (!reading.load(std::memory_order_acquire))
                std::this_thread::yield();
            table->extend(unmeasured, canvas.dc);
            extended.store(true, std::memory_order_release);
            reader.join();
            n::demand(consistent, "An extending outline table returned inconsistent bounds.");
            unmeasured = 0;
            n::demand(table->bounds(turkish, left, top, right, bottom, any, &unmeasured) && !unmeasured,
                      "Latin-1 and Latin Extended-A are not usable with the product font.");
        }
        unsigned compared{}, inkless{};
        const auto same = [&](const std::wstring &text) {
            n::demand(table->bounds(text, left, top, right, bottom, any), "The outline table refused a character it holds.");
            const auto path = g::outline_bounds(canvas.dc, text);
            ++compared;
            if (!any)
            {
                ++inkless;
                n::demand(path.width == 0 && path.height == 0, "The outline table lost an outline.");
                return;
            }
            n::demand(path.x == left && path.y == top && path.width == right - left && path.height == bottom - top,
                      "The outline table and the path of a word disagree.");
        };
        // Every pair for the product size; for the others every ASCII pair
        // and a sample of the rest.
        std::mt19937 random(20261124);
        for (const auto a : all)
        {
            same(std::wstring(1, a));
            for (const auto b : all)
                if (font_height == -32 || (a <= 0x7e && b <= 0x7e) || random() % 16 == 0)
                    same(std::wstring{a, b});
        }
        for (unsigned trial = 0; trial < 3000; ++trial)
        {
            std::wstring text;
            for (unsigned i = 0, length = 1 + random() % 24; i < length; ++i)
                text.push_back(all[1 + random() % (trial % 2 ? 94 : all.size() - 1)]);
            same(text);
        }
        n::demand(!table->bounds(L"a\x4e2d", left, top, right, bottom, any) && !table->bounds(L"a\tb", left, top, right, bottom, any) &&
                      !table->bounds(L"a\x00ad" L"b", left, top, right, bottom, any) && !table->bounds(L"\x0627" L"b", left, top, right, bottom, any),
                  "The outline table accepted a character it does not hold.");
        SelectObject(canvas.dc, previous);
        DeleteObject(font);
        n::demand(compared > 318 + 95 * 95 + 3000 + 5000 && inkless >= 2, "Too few outline bounds were compared.");
        std::printf("{\"event\":\"native_outline_table\",\"font_height\":%d,\"compared\":%u,\"inkless\":%u,\"passed\":true}\n", font_height, compared, inkless);
    }
}
// Words without a quad at grid sizes (council round 5, behind
// snap_plain_words): none loses its ink, their ink fills the box as well as
// at exact scale, and with the switch off, the default, they are drawn
// exactly as before.
void plain_grid_fit()
{
    namespace g = okuread::reading_fixture::generated;
    const auto font = CreateFontW(-32, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0, ANTIALIASED_QUALITY, 0, L"Segoe UI");
    n::demand(font != nullptr, "Plain grid font failed.");
    for (const auto [body, mix] : {std::pair{12, 0}, std::pair{20, 0}, std::pair{16, 1}})
    {
        const auto page = g::projected_word_page(320, body, mix, font, 3);
        n::RasterWorkspace exact, before, grid;
        exact.snap_glyph_sizes = false;
        exact.compose_outlines = false;
        before.snap_plain_words = false; // The product default.
        before.compose_outlines = false;
        grid.snap_plain_words = true;
        exact.fill_projected_slack = before.fill_projected_slack = grid.fill_projected_slack = false;
        std::vector<n::RasterWorkspace::GlyphScales> scales;
        grid.glyph_scale_log = &scales;
        const auto a = g::projected_word_fit(page, font, exact), b = g::projected_word_fit(page, font, before),
                   c = g::projected_word_fit(page, font, grid);
        for (const int copy : {0, 1, 2})
        {
            n::RasterWorkspace trial;
            trial.fill_projected_slack = false;
            trial.snap_plain_words = true;
            trial.plain_copy = copy;
            const auto t = g::projected_word_fit(page, font, trial);
            std::printf("{\"event\":\"plain_copy_trial\",\"body_px\":%d,\"mix\":%d,\"copy\":%d,\"edge_over_1px\":%.4f,\"edge_over_2px\":%.4f,\"edge_over_3px\":%.4f,\"sharpness\":%.4f,\"exact_sharpness\":%.4f,\"coverage_ratio\":%.4f,\"inkless\":%zu}\n",
                        body, mix, copy, t.plain_over(1), t.plain_over(2), t.plain_over(3), t.plain_sharpness(), a.plain_sharpness(),
                        static_cast<double>(t.plain_coverage) / static_cast<double>(a.plain_coverage), t.inkless);
            // Copying keeps every word's ink; copying rows and columns is
            // sharper than resampling and draws no more than a step less ink.
            const double ratio = static_cast<double>(t.plain_coverage) / static_cast<double>(a.plain_coverage);
            n::demand(t.inkless == 0 && t.plain_worst.size() == a.plain_worst.size() && ratio > .80 && ratio < 1.06,
                      "A copied word without a quad lost its ink.");
            n::demand(copy != 2 || t.plain_sharpness() > c.plain_sharpness(), "Copied words without a quad are not sharper than resampled ones.");
        }
        std::vector<std::pair<FLOAT, FLOAT>> sizes;
        unsigned plain{}, redrawn{};
        for (const auto &scale : scales)
        {
            sizes.push_back({scale.drawn_x, scale.drawn_y});
            plain += !scale.projected;
            redrawn += !scale.projected && scale.placement != n::RasterWorkspace::GlyphPlacement::fitted;
        }
        std::sort(sizes.begin(), sizes.end());
        sizes.erase(std::unique(sizes.begin(), sizes.end()), sizes.end());
        const double coverage = static_cast<double>(c.plain_coverage) / static_cast<double>(a.plain_coverage);
        std::printf("{\"event\":\"native_plain_grid_fit\",\"body_px\":%d,\"mix\":%d,\"plain_words\":%u,\"not_fitted\":%u,\"distinct_sizes\":%zu,\"exact_edge_over_1px\":%.4f,\"grid_edge_over_1px\":%.4f,\"exact_edge_over_2px\":%.4f,\"grid_edge_over_2px\":%.4f,\"coverage_ratio\":%.4f,\"exact_sharpness\":%.4f,\"grid_sharpness\":%.4f}\n",
                    body, mix, plain, redrawn, sizes.size(), a.plain_over(1), c.plain_over(1), a.plain_over(2), c.plain_over(2), coverage,
                    a.plain_sharpness(), c.plain_sharpness());
        n::demand(scales.size() == 320 && plain > 90 && a.plain_worst.size() == plain, "The generated page has too few words without a quad.");
        n::demand(b.plain_worst == a.plain_worst && b.plain_coverage == a.plain_coverage && b.plain_squares == a.plain_squares,
                  "Words without a quad changed with their grid switch off.");
        n::demand(c.inkless == 0 && c.plain_worst.size() == a.plain_worst.size(), "A grid size lost the ink of a word without a quad.");
        n::demand(c.plain_over(2) <= a.plain_over(2) + .01 && c.plain_over(1) <= a.plain_over(1) + .05,
                  "Words without a quad lie further from their box at grid sizes.");
        n::demand(coverage > .95 && coverage < 1.06, "Grid sizes changed the coverage of words without a quad.");
    }
    DeleteObject(font);
}

int main()
{
    try
    {
        projected_column_insertion();
        size_grid();
        grid_fit();
        empty_grid_redraw();
        outline_table();
        plain_grid_fit();
        unsigned filled{}, filled_projective{};
        for(const int font_height : {-28, -32, -256}) {
        const auto font = CreateFontW(font_height, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0,
                                      ANTIALIASED_QUALITY, 0, L"Segoe UI");
        n::demand(font != nullptr, "Identity test font failed.");
        std::mt19937 random(20261115);
        std::uniform_real_distribution<float> jitter(-1.5F, 1.5F), skew(-.35F, .35F), unit(0.F, 1.F);
        const wchar_t *const words[]{L"Reading", L"Qy", L"ill", L"WWW", L"g", L"Settings,", L"\x00c7\x0131k\x0131\x015f", L"42%", L"\x4e2d\x6587", L"\x0639\x0631\x0628\x064a"};
        unsigned compared{}, painted{};
        n::RasterWorkspace fast, slow;
        fast.reuse_projected = true;
        fast.fill_projected_slack = false; // The independent reference tests the unmodified sampler.
        fast.snap_glyph_sizes = false;     // Byte identity holds for the word's own exact scale.
        n::RasterWorkspace fill;
        fill.reuse_projected = false;
        fill.fill_projected_slack = true;
        fill.snap_glyph_sizes = false;
        // The product default: grid sizes, with and without column fill.
        n::RasterWorkspace grid, grid_fill;
        grid.fill_projected_slack = false;
        grid.snap_glyph_sizes = true;
        grid_fill.fill_projected_slack = true;
        grid_fill.snap_glyph_sizes = true;
        unsigned grid_compared{};
        for (unsigned trial = 0; trial < 3000; ++trial)
        {
            const int width = 4 + static_cast<int>(random() % 320), height = 3 + static_cast<int>(random() % 90);
            SourceWord word{{5, 7, width, height}, words[trial % std::size(words)], 0, 0xffffff, false};
            word.has_quad = true;
            word.drawing = SourceWord::Drawing::tilted;
            // Qualified corners lie within half a pixel of the reading box:
            // rising/falling tilt, keystone perspective, and a clipped left column.
            const auto j = [&] { return jitter(random) * .3F; };
            const float tilt = unit(random) * height * .45F, keystone = unit(random) * height * .3F;
            const bool clip = trial % 7 == 0 && height >= 8 && width + 1 >= 2 * height;
            const float left = clip ? -1.2F : j();
            switch (trial % 4)
            {
            case 0: word.quad = {left, tilt, width + j(), j(), width + j(), height - tilt, left, height + j()}; break;
            case 1: word.quad = {left, j(), width + j(), tilt, width + j(), height + j(), left, height - tilt}; break;
            case 2: word.quad = {left, j(), width + j(), keystone, width + j(), height - keystone, left, height + j()}; break;
            default: word.quad = {left + skew(random), j(), width + j(), j(), width + j(), height + j(), left, height + j()}; break;
            }
            if (!source_projection(word.quad, width, height))
                continue;
            SourceLine line{{0, 0, 4096, 4096}, {word}};
            const auto b = line.bounds();
            const std::size_t pixels = static_cast<std::size_t>(b.width) * b.height;
            std::vector<unsigned char> c1(pixels), p1(pixels), c2(pixels), p2(pixels);
            const int units = std::max(1, -font_height / 32);
            const SourceBox natural{static_cast<int>(random() % 4) * units, -(20 + static_cast<int>(random() % 6)) * units,
                                    (20 + static_cast<int>(random() % 120)) * units, (14 + static_cast<int>(random() % 30)) * units};
            n::project_coverage(line, line.words[0], natural, font, c1, p1, fast);
            reference_coverage(line, line.words[0], natural, font, c2, p2, slow);
            n::demand(c1 == c2 && p1 == p2, "Optimized projected coverage differs from the reference.");
            const auto entries=fast.projected_alpha.size();
            const auto bytes=fast.projected_bytes;
            std::fill(c1.begin(),c1.end(),static_cast<unsigned char>(0));std::fill(p1.begin(),p1.end(),static_cast<unsigned char>(0));
            n::project_coverage(line,line.words[0],natural,font,c1,p1,fast);
            n::demand(c1==c2 && p1==p2 && fast.projected_alpha.size()==entries && fast.projected_bytes==bytes,
                      "Cached projection changed coverage or retained payload.");
            n::demand(bytes<=n::RasterWorkspace::maximum_projected_bytes,"Projection cache exceeded its bound.");
            // Grid sizes: the same paper as the exact scale. These natural
            // boxes are random, not real outlines, so ink is not compared
            // here; grid_fit() does that.
            std::vector<unsigned char> c3(pixels), p3(pixels);
            n::project_coverage(line, line.words[0], natural, font, c3, p3, grid);
            n::demand(p3 == p2, "A grid size changed the quad's paper mask.");
            for (std::size_t i = 0; i < pixels; ++i)
                n::demand(!c3[i] || p2[i], "A grid size painted beyond the quad.");
            ++grid_compared;
            if (!clip && trial % 4 < 3)
            {
                std::vector<unsigned char> c4(pixels), p4(pixels);
                n::project_coverage(line, line.words[0], natural, font, c4, p4, grid_fill);
                n::demand(p4 == p2, "Column fill at a grid size changed the quad's paper mask.");
                for (std::size_t i = 0; i < pixels; ++i)
                    n::demand(!c4[i] || p2[i], "Column fill at a grid size painted beyond the quad.");
                std::fill(c1.begin(), c1.end(), static_cast<unsigned char>(0));
                std::fill(p1.begin(), p1.end(), static_cast<unsigned char>(0));
                n::project_coverage(line, line.words[0], natural, font, c1, p1, fill);

                n::demand(p1 == p2, "Projected insertion changed the quad's paper mask.");
                for (std::size_t i = 0; i < pixels; ++i)
                    n::demand(!c1[i] || p2[i], "Projected insertion painted beyond the quad.");
                if (c1 != c2)
                {
                    n::demand(preserves_columns(c2, c1, width, height), "Projected insertion lost an original alpha column.");
                    const auto visible = [](unsigned char alpha) { return alpha >= 16; };
                    n::demand(std::count_if(c1.begin(), c1.end(), visible) ==
                                  std::count_if(c2.begin(), c2.end(), visible),
                              "Gap insertion duplicated a visible part of a glyph.");
                    ++filled;
                    filled_projective += trial % 4 == 2;
                    auto expected = c1;
                    std::fill(c1.begin(), c1.end(), static_cast<unsigned char>(0));
                    std::fill(p1.begin(), p1.end(), static_cast<unsigned char>(0));
                    fast.fill_projected_slack = true;
                    n::project_coverage(line, line.words[0], natural, font, c1, p1, fast);
                    fast.fill_projected_slack = false;
                    n::demand(c1 == expected && p1 == p2 && fast.projected_bytes == bytes,
                              "Cached references changed column insertion.");
                }
            }
            ++compared;
            painted += static_cast<unsigned>(std::count_if(c1.begin(), c1.end(), [](auto v) { return v != 0; }));
        }
        // Whole lines with repeated words: reused outline bounds must give the
        // same pixels and ink as extracting every outline.
        unsigned lines{};
        for (unsigned trial = 0; trial < 300; ++trial)
        {
            SourceLine line{{0, 0, 8192, 8192}, {}};
            int x = 3;
            const int height = 8 + static_cast<int>(random() % 60);
            for (unsigned k = 0; k < 2 + random() % 9; ++k)
            {
                const std::wstring text = trial%5==0 ? words[0] : words[random() % std::size(words)];
                const int width = static_cast<int>(text.size()) * height / 2 + static_cast<int>(random() % 9);
                SourceWord word{{x, 4, width, height}, text, 0x202020, 0xf0f0f0, true};
                if (trial%5==0) { word.box.width=static_cast<int>(text.size())*2-1;word.drawing=SourceWord::Drawing::approximate; }
                else if (random() % 2)
                {
                    word.has_quad = true;
                    word.drawing = SourceWord::Drawing::tilted;
                    const float t = unit(random) * height * .4F;
                    word.quad = {0.F, t, static_cast<float>(width), 0.F, static_cast<float>(width), height - t, 0.F, static_cast<float>(height)};
                    if (!source_projection(word.quad, width, height)) { word.has_quad = false; word.drawing = SourceWord::Drawing::replace; }
                }
                line.words.push_back(std::move(word));
                x += width + 4;
            }
            line.validate();
            const auto b = line.bounds();
            for(const auto style : {n::Appearance::source_colors,n::Appearance::diagnostic_outline,n::Appearance::high_contrast})
            // Outlined and high-contrast styles leave no ink on very small lines; source colours cover 8..67.
            if(style==n::Appearance::source_colors || height>=32)
            for (const bool transparent : {false, true})
            {
                n::Bitmap reused_canvas({0, 0, b.width, b.height}), plain_canvas({0, 0, b.width, b.height});
                // Both at the product default (grid sizes): drawing is a pure
                // function of the line, so reuse must not change a pixel.
                n::RasterWorkspace reused, plain;reused.reuse_projected=true;
                plain.reuse_outlines = false;plain.reuse_projected=false;
                reused.snap_glyph_sizes=plain.snap_glyph_sizes=true;
                const auto a = n::rasterize_line(line, style, transparent, n::RasterPalette::current(), font, reused_canvas, reused);
                const auto again = n::rasterize_line(line, style, transparent, n::RasterPalette::current(), font, reused_canvas, reused);
                const auto c = n::rasterize_line(line, style, transparent, n::RasterPalette::current(), font, plain_canvas, plain);
                const auto size = static_cast<std::size_t>(b.width) * b.height;
                n::demand(a == c && again == c && std::equal(reused_canvas.pixels, reused_canvas.pixels + size, plain_canvas.pixels),
                          "Reused outline bounds changed a rasterized line.");
            }
            ++lines;
        }
        {
            // Decision 0026: the opt-in fill behind drawn text. Three words with measured
            // colours on one line: an upright fitted word on flat paper, a tilted fitted
            // word on flat paper, and a fitted word whose paper was not measured flat.
            SourceLine line{{0, 0, 4096, 4096}, {}};
            SourceWord upright{{6, 6, 120, 40}, L"Cover", 0x202020, 0xe8d9b7, true};
            upright.has_quad=true;upright.quad={0.F,0.F,120.F,0.F,120.F,40.F,0.F,40.F};upright.flat_paper=true;
            SourceWord tilted{{134, 6, 130, 44}, L"Tilted", 0xf0f0f0, 0x203050, true};
            tilted.has_quad=true;tilted.drawing=SourceWord::Drawing::tilted;tilted.quad={0.F,8.F,130.F,0.F,130.F,36.F,0.F,44.F};tilted.flat_paper=true;
            SourceWord photo{{272, 6, 110, 40}, L"Photo", 0x101010, 0xc0c0c0, true};
            photo.has_quad=true;photo.quad={0.F,0.F,110.F,0.F,110.F,40.F,0.F,40.F};
            n::demand(source_projection(upright.quad,120,40).has_value() && source_projection(tilted.quad,130,44).has_value() && source_projection(photo.quad,110,40).has_value(),"Cover fixture quads are not qualified.");
            line.words={upright,tilted,photo};line.validate();
            const auto b=line.bounds();const auto size=static_cast<std::size_t>(b.width)*b.height;
            const auto draw=[&](n::PaperCover cover,n::Appearance style,std::vector<std::uint32_t>& pixels,unsigned& covered){
                n::Bitmap canvas({0,0,b.width,b.height});n::RasterWorkspace workspace;std::atomic<unsigned> count{};
                const auto ink=n::rasterize_line(line,style,true,n::RasterPalette::current(),font,canvas,workspace,nullptr,nullptr,cover,&count);
                pixels.assign(canvas.pixels,canvas.pixels+size);covered=count.load();return ink;
            };
            std::vector<std::uint32_t> none,flat,contrast,contrast_flat;unsigned covered_none{},covered_flat{},covered_contrast{};
            const auto ink_none=draw(n::PaperCover::none,n::Appearance::source_colors,none,covered_none);
            const auto ink_flat=draw(n::PaperCover::flat,n::Appearance::source_colors,flat,covered_flat);
            (void)draw(n::PaperCover::none,n::Appearance::high_contrast,contrast,covered_contrast);
            (void)draw(n::PaperCover::flat,n::Appearance::high_contrast,contrast_flat,covered_contrast);
            n::demand(ink_none>0 && ink_flat==ink_none,"The fill changed the drawn ink count.");
            n::demand(covered_none==0 && covered_flat==2 && covered_contrast==0,"The fill covered the wrong words.");
            n::demand(contrast==contrast_flat,"High contrast drawing changed with the fill option.");
            const auto at=[&](const std::vector<std::uint32_t>& pixels,int x,int y){return pixels[static_cast<std::size_t>(y-b.y)*b.width+x-b.x];};
            unsigned ink_pixels{},paper_pixels{},transparent_before{};
            for(const auto* word:{&line.words[0],&line.words[1],&line.words[2]}){
                const bool flat_word=word->flat_paper;
                for(int y=word->box.y;y<word->box.bottom();++y)for(int x=word->box.x;x<word->box.right();++x){
                    const auto before=at(none,x,y),with_flat=at(flat,x,y);
                    const auto alpha=before>>24;transparent_before+=alpha==0;
                    if(!flat_word){n::demand(with_flat==before,"A word on unmeasured paper was changed.");continue;}
                    // Every pixel of a covered box is opaque: nothing of the original shows through.
                    n::demand((with_flat>>24)==255,"A flat word was not covered.");
                    // Its colour is the measured paper where no ink was drawn, and ink over paper elsewhere.
                    for(unsigned c=0;c<3;++c){
                        const auto ink=(word->foreground>>(8*c))&255U,paper=(word->background>>(8*c))&255U;
                        const auto expected=(ink*alpha+paper*(255U-alpha)+127U)/255U;
                        n::demand(((with_flat>>(8*c))&255U)==expected,"A covered pixel is not ink over the measured paper.");
                    }
                    if(alpha)++ink_pixels;else{++paper_pixels;n::demand((with_flat&0xffffffU)==word->background,"Bare paper has the wrong colour.");}
                }
            }
            n::demand(ink_pixels>400 && paper_pixels>2000 && transparent_before>4000,"The cover fixture drew too little.");
            // Outside the three word boxes nothing is drawn in any mode.
            for(int y=b.y;y<b.bottom();++y)for(int x=b.x;x<b.right();++x){
                bool inside{};for(const auto& word:line.words)inside=inside || (x>=word.box.x && x<word.box.right() && y>=word.box.y && y<word.box.bottom());
                if(!inside)n::demand(at(none,x,y)==0 && at(flat,x,y)==0,"The fill left its word box.");
            }
            std::printf("{\"event\":\"native_paper_cover\",\"passed\":true,\"covered_flat\":%u,\"ink_pixels\":%u,\"paper_pixels\":%u}\n",covered_flat,ink_pixels,paper_pixels);
            // Round 8 (decision 0026 amended): the seeded ink mask. "Photo" (not flat)
            // gets a mask with a two-colour background grid, "Tilted" (flat) a mask
            // with one colour, "Cover" (flat, no mask) keeps the round 7 fill.
            okuread::InkCover band;band.width=110;band.height=40;band.cell=10;band.kind=okuread::InkCover::grown;band.box_width=110;band.box_height=40;
            band.bits.assign(static_cast<std::size_t>(band.stride())*band.height,0);
            for(unsigned y=8;y<32;++y)for(unsigned x=0;x<110;++x)if((x/3)%2==0)band.bits[y*band.stride()+(x>>3)]|=static_cast<std::uint8_t>(1U<<(x&7U));
            band.grid.assign(static_cast<std::size_t>(band.columns())*band.rows()*3,0);
            for(unsigned cy=0;cy<band.rows();++cy)for(unsigned cx=0;cx<band.columns();++cx){
                auto* rgb=&band.grid[(cy*band.columns()+cx)*3];rgb[0]=static_cast<std::uint8_t>(40+cx*12);rgb[1]=90;rgb[2]=static_cast<std::uint8_t>(200-cy*30);}
            okuread::InkCover dots;dots.width=130;dots.height=44;dots.cell=0;dots.kind=okuread::InkCover::two_class;dots.box_width=130;dots.box_height=44;
            dots.bits.assign(static_cast<std::size_t>(dots.stride())*dots.height,0);
            for(unsigned y=0;y<44;y+=2)for(unsigned x=0;x<130;x+=2)dots.bits[y*dots.stride()+(x>>3)]|=static_cast<std::uint8_t>(1U<<(x&7U));
            dots.grid={0x20,0x30,0x50};
            line.words[2].ink_cover=std::make_shared<const okuread::InkCover>(band);
            line.words[1].ink_cover=std::make_shared<const okuread::InkCover>(dots);
            line.validate();
            std::vector<std::uint32_t> masked,masked_none,masked_contrast;unsigned covered_ink{},covered_masked_none{};
            const auto ink_masked=draw(n::PaperCover::ink,n::Appearance::source_colors,masked,covered_ink);
            (void)draw(n::PaperCover::none,n::Appearance::source_colors,masked_none,covered_masked_none);
            (void)draw(n::PaperCover::ink,n::Appearance::high_contrast,masked_contrast,covered_contrast);
            n::demand(masked_none==none && ink_masked==ink_none,"A mask changed drawing with the cover off, or the ink count.");
            n::demand(covered_ink==3 && covered_contrast==0 && masked_contrast==contrast,"The masked cover covered the wrong words.");
            unsigned mask_pixels{},glyph_over_fill{};
            for(int y=b.y;y<b.bottom();++y)for(int x=b.x;x<b.right();++x){
                const auto before=at(none,x,y),after=at(masked,x,y);
                const okuread::InkCover* mask=nullptr;const SourceWord* owner=nullptr;
                for(const auto& word:line.words)if(x>=word.box.x && x<word.box.right() && y>=word.box.y && y<word.box.bottom()){owner=&word;mask=word.ink_cover.get();}
                if(!owner){n::demand(after==0,"The masked cover left its word box.");continue;}
                if(!mask){n::demand(after==at(flat,x,y),"A flat word without a mask lost the round 7 fill.");continue;}
                const auto lx=static_cast<unsigned>(x-owner->box.x),ly=static_cast<unsigned>(y-owner->box.y);
                if(!mask->masked(lx,ly)){n::demand(after==before,"A pixel outside the mask changed.");continue;}
                ++mask_pixels;
                // Opaque: the new letters (as drawn without a cover) over the interpolated background.
                n::demand((after>>24)==255,"A masked pixel is see-through.");
                const auto fill_rgb=mask->background(lx,ly);const auto alpha=before>>24;glyph_over_fill+=alpha>0;
                for(unsigned c=0;c<3;++c){
                    const auto expected=std::min(255U,((before>>(8*c))&255U)+(((fill_rgb>>(8*c))&255U)*(255U-alpha)+127U)/255U);
                    n::demand(((after>>(8*c))&255U)==expected,"A masked pixel is not the glyph over the measured background.");
                }
            }
            n::demand(mask_pixels>2000 && glyph_over_fill>100,"The masked cover fixture painted too little.");
            std::printf("{\"event\":\"native_ink_cover\",\"passed\":true,\"covered\":%u,\"mask_pixels\":%u,\"glyph_over_fill\":%u}\n",covered_ink,mask_pixels,glyph_over_fill);
        }
        DeleteObject(font);
        n::demand(compared > 1500 && painted > 0 && lines == 300, "Too few generated projections were compared.");
        n::demand(grid_compared == compared, "Too few grid-size projections were compared.");
        std::printf("{\"event\":\"native_projection_identity\",\"passed\":true,\"compared\":%u,\"painted_pixels\":%u,\"lines\":%u}\n", compared, painted, lines);
        }
        n::demand(filled > 20 && filled_projective > 0, "Column insertion did not exercise enough projected quads.");
        std::printf("{\"event\":\"projected_column_fill\",\"passed\":true,\"filled\":%u,\"projective\":%u}\n",
                    filled, filled_projective);
        return 0;
    }
    catch (const std::exception &error)
    {
        std::printf("{\"event\":\"native_projection_identity\",\"passed\":false,\"reason\":\"%s\"}\n", error.what());
        return 1;
    }
}
