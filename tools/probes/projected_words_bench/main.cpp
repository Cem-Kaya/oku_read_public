// Speed council r4 and r5 probe (window-free; generated words only), derived
// from the r3 wildcard projected-words bench and tests/native_raster_bench.cpp.
//
// A page of distinct generated words with real outline boxes, each in a box of
// its own size as OCR fits them (tests/projected_word_page.hpp), drawn through
// the product's own BlockVisual::rasterize. Drawings of the same page:
//   exact    each word at its own exact glyph scale, outlines by path (R3 final).
//   grid0    grid sizes, ink scaled by the size ratio alone.
//   grid1    grid sizes for projected words, drawn ink mapped horizontally onto
//            the fitted rectangle (R4; the r5 base).
//   grid2    grid sizes, drawn ink mapped on both axes.
//   table    grid1 with outline bounds from the Latin table (r5; product default).
//   plain    grid1 with words without a quad at grid sizes (r5, behind a switch).
//   r5       both.
// Reported per drawing: serial raster time (first pass after the Windows font
// cache was displaced, then the best and median of the following passes), the
// raster profile split, the number of distinct sizes, and how far each word's
// drawn ink lies from the rectangle the fitted transform intends for it.
// With a fifth argument it also writes the page drawn exact and grid1 as two
// 8-bit PGM images of generated words, for a look at glyph sharpness.
// No HWND, capture, input or saved screen content. Numeric JSON rows.
//
// Usage: projected_words_bench [words] [body_px] [mix] [repeats] [image_prefix] [plain_every] [modes]
//   mix 0: one body size with a second size and headings; 1: sizes spread over 10..60 px.
//   image_prefix "-" writes no images. plain_every N: every Nth word has no quad (0: none).
//   modes: comma-separated names from the list above (default: all).
#include "projected_word_page.hpp"
#include <chrono>
#include <cstdio>
#include <fstream>
#include <string>

using namespace okuread::reading_fixture;
namespace n = okuread::reading_fixture::native;
namespace g = okuread::reading_fixture::generated;

namespace
{
struct Mode { const char *name; bool grid; int fit; bool table, plain; };
const Mode modes[]{{"exact", false, 0, false, false}, {"grid0", true, 0, false, false}, {"grid1", true, 1, false, false},
                   {"grid2", true, 2, false, false},  {"table", true, 1, true, false},  {"plain", true, 1, false, true},
                   {"r5", true, 1, true, true}};
void configure(n::RasterWorkspace &workspace, const Mode &mode, bool fill)
{
    workspace.snap_glyph_sizes = mode.grid;
    workspace.fit_glyph_ink = mode.fit;
    workspace.fill_projected_slack = fill;
    workspace.compose_outlines = mode.table;
    workspace.snap_plain_words = mode.plain;
}
// Push the page's sizes out of the Windows font cache: draw one short word at
// several hundred scales that no page word uses.
void displace(HFONT font)
{
    n::Bitmap canvas({0, 0, 256, 128});
    const auto previous = SelectObject(canvas.dc, font);
    SetGraphicsMode(canvas.dc, GM_ADVANCED);
    for (int i = 0; i < 400; ++i)
    {
        XFORM transform{};
        transform.eM11 = static_cast<FLOAT>(.3331 + i * .00371);
        transform.eM22 = static_cast<FLOAT>(.3517 + i * .00291);
        SetWorldTransform(canvas.dc, &transform);
        TextOutW(canvas.dc, 0, 40, L"Wq", 2);
    }
    GdiFlush();
    ModifyWorldTransform(canvas.dc, nullptr, MWT_IDENTITY);
    SelectObject(canvas.dc, previous);
}
double quantile(std::vector<double> values, double q)
{
    if (values.empty())
        return 0;
    std::sort(values.begin(), values.end());
    return values[std::min(values.size() - 1, static_cast<std::size_t>(q * values.size()))];
}
std::vector<double> absolute(std::vector<double> values)
{
    for (auto &value : values)
        value = std::abs(value);
    return values;
}
} // namespace

int wmain(int argc, wchar_t **argv)
{
    try
    {
        const unsigned words = argc > 1 ? static_cast<unsigned>(_wtoi(argv[1])) : 512;
        const int body = argc > 2 ? _wtoi(argv[2]) : 16, mix = argc > 3 ? _wtoi(argv[3]) : 0;
        const unsigned repeats = std::max(2U, argc > 4 ? static_cast<unsigned>(_wtoi(argv[4])) : 7U);
        const auto font = CreateFontW(-32, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0, ANTIALIASED_QUALITY,
                                      DEFAULT_PITCH, L"Segoe UI");
        n::demand(font != nullptr, "Bench font failed.");
        const unsigned plain_every = argc > 6 ? static_cast<unsigned>(_wtoi(argv[6])) : 0U;
        const std::wstring chosen = argc > 7 ? std::wstring(L",") + argv[7] + L"," : std::wstring();
        const bool images = argc > 5 && std::wstring(argv[5]) != L"-";
        const auto page = g::projected_word_page(words, body, mix, font, plain_every);
        auto &profile = n::RasterProfile::get();
        {
            // The one-time cost of the outline table, with the font's glyphs
            // pushed out of the Windows cache first, and of asking again.
            displace(font);
            n::Bitmap canvas({0, 0, 8, 8});
            const auto previous = SelectObject(canvas.dc, font);
            SetTextAlign(canvas.dc, TA_LEFT | TA_BASELINE);
            SetBkMode(canvas.dc, TRANSPARENT);
            const auto began = std::chrono::steady_clock::now();
            const auto *table = n::LatinOutlines::of(font, canvas.dc);
            const auto built = std::chrono::steady_clock::now();
            n::LatinOutlines::prepare(nullptr); // No-op; the app passes its glyph font at start-up.
            for (int i = 0; i < 1000; ++i)
                (void)n::LatinOutlines::of(font, canvas.dc);
            const auto asked = std::chrono::steady_clock::now();
            // The two later blocks, as the first word with such a character measures them.
            LONG left{}, top{}, right{}, bottom{};
            bool any{};
            if (table)
                table->extend(6, canvas.dc);
            const auto extended = std::chrono::steady_clock::now();
            const bool all = table && table->bounds(L"\x00e7\x011f\x0131\x015f" L"a", left, top, right, bottom, any);
            SelectObject(canvas.dc, previous);
            std::printf("{\"event\":\"outline_table\",\"usable\":%s,\"ascii_first_use_ms\":%.3f,\"later_use_us\":%.3f,\"latin_1_and_extended_a_first_use_ms\":%.3f,\"all_blocks_usable\":%s}\n",
                        table ? "true" : "false", std::chrono::duration<double, std::milli>(built - began).count(),
                        std::chrono::duration<double, std::micro>(asked - built).count() / 1000,
                        std::chrono::duration<double, std::milli>(extended - asked).count(), all ? "true" : "false");
        }
        for (const auto &mode : modes)
        {
            if (!chosen.empty())
            {
                const std::string name(mode.name);
                if (chosen.find(L"," + std::wstring(name.begin(), name.end()) + L",") == std::wstring::npos)
                    continue;
            }
            // Timing with the product's column fill on.
            std::vector<double> times;
            const auto gdi_before = GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS);
            DWORD gdi_during{};
            std::vector<n::RasterWorkspace::GlyphScales> scales;
            long long projected_glyph_us{}, projected_us{}, glyphs_us{};
            displace(font);
            for (unsigned r = 0; r < repeats; ++r)
            {
                n::BlockVisual visual(page.source, page.blocks[0], n::Appearance::source_colors, true);
                n::RasterWorkspace workspace;
                configure(workspace, mode, true);
                scales.clear();
                workspace.glyph_scale_log = &scales;
                profile.reset();
                const auto began = std::chrono::steady_clock::now();
                visual.rasterize(font, &workspace);
                times.push_back(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - began).count());
                // GDI objects while the drawn page and its workspace are alive.
                gdi_during = std::max(gdi_during, GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS));
                if (r + 1 == repeats)
                {
                    projected_glyph_us = profile.microseconds(n::RasterProfile::projected_glyph);
                    projected_us = profile.microseconds(n::RasterProfile::projected);
                    glyphs_us = profile.microseconds(n::RasterProfile::glyphs);
                    if (images)
                    {
                        // Generated words only: alpha of the drawn page as a PGM.
                        const auto b = page.blocks[0].bounds;
                        const std::string name(mode.name);
                        std::ofstream image(std::wstring(argv[5]) + L"-" + std::wstring(name.begin(), name.end()) + L".pgm", std::ios::binary);
                        image << "P5\n" << b.width << ' ' << b.height << "\n255\n";
                        std::vector<char> row(static_cast<std::size_t>(b.width));
                        for (int y = 0; y < b.height; ++y)
                        {
                            for (int x = 0; x < b.width; ++x)
                                row[static_cast<std::size_t>(x)] = static_cast<char>(255 - (visual.bitmap.pixels[static_cast<std::size_t>(y) * b.width + x] >> 24));
                            image.write(row.data(), static_cast<std::streamsize>(row.size()));
                        }
                    }
                }
            }
            std::set<std::pair<FLOAT, FLOAT>> sizes;
            std::array<unsigned, 6> placements{};
            std::vector<double> width_ratios;
            unsigned plain_drawn{};
            for (const auto &scale : scales)
            {
                sizes.insert({scale.drawn_x, scale.drawn_y});
                plain_drawn += !scale.projected;
                ++placements[static_cast<std::size_t>(scale.placement)];
                if (scale.width_ratio > 0)
                    width_ratios.push_back(scale.width_ratio);
            }
            // Fit against the intended rectangle, with column fill off so
            // only the glyph drawing is judged.
            n::RasterWorkspace workspace;
            configure(workspace, mode, false);
            const auto fit = g::projected_word_fit(page, font, workspace);
            const double best = *std::min_element(times.begin() + 1, times.end());
            std::printf("{\"event\":\"projected_words_bench\",\"mode\":\"%s\",\"words\":%u,\"body_px\":%d,\"mix\":%d,\"steps_per_octave\":[%d,%d],\"distinct_sizes\":%zu,\"placed_exact_fitted_ratio_redrawn_cut_redrawn_far\":[%u,%u,%u,%u,%u],\"width_ratio_min_median_p99_max\":[%.3f,%.3f,%.3f,%.3f],"
                        "\"first_ms\":%.3f,\"warm_best_ms\":%.3f,\"warm_median_ms\":%.3f,\"warm_us_per_word\":%.1f,"
                        "\"projected_glyph_ms\":%.3f,\"projected_ms\":%.3f,\"outline_and_plain_ms\":%.3f,"
                        "\"fit_words\":%zu,\"inkless\":%zu,\"edge_median_px\":%.3f,\"edge_p95_px\":%.3f,\"edge_greatest_px\":%.3f,\"edge_over_1px\":%.4f,\"edge_over_2px\":%.4f,"
                        "\"left_median\":%.3f,\"right_median\":%.3f,\"top_median\":%.3f,\"bottom_median\":%.3f,"
                        "\"right_abs_p95\":%.3f,\"bottom_abs_p95\":%.3f,\"sharpness\":%.4f,\"gdi_objects_before\":%lu,\"gdi_objects_while_drawn\":%lu,\"coverage_sum\":%llu,"
                        "\"plain_every\":%u,\"plain_words_through_plane\":%u,\"plain_fit_words\":%zu,\"plain_edge_median_px\":%.3f,\"plain_edge_p95_px\":%.3f,\"plain_edge_over_1px\":%.4f,\"plain_edge_over_2px\":%.4f,\"plain_sharpness\":%.4f,\"plain_coverage_sum\":%llu}\n",
                        mode.name, words, body, mix, n::GlyphSizeGrid::height_steps_per_octave, n::GlyphSizeGrid::width_steps_per_octave,
                        sizes.size(), placements[0], placements[1], placements[2], placements[3], placements[4],
                        quantile(width_ratios, 0), quantile(width_ratios, .5), quantile(width_ratios, .99), quantile(width_ratios, 1), times.front(), best, quantile({times.begin() + 1, times.end()}, .5), 1000.0 * best / words,
                        projected_glyph_us / 1000.0, projected_us / 1000.0, glyphs_us / 1000.0, fit.worst.size(), fit.inkless,
                        quantile(fit.worst, .5), quantile(fit.worst, .95), quantile(fit.worst, 1), fit.over(1), fit.over(2),
                        quantile(fit.left, .5), quantile(fit.right, .5), quantile(fit.top, .5), quantile(fit.bottom, .5),
                        quantile(absolute(fit.right), .95), quantile(absolute(fit.bottom), .95), fit.sharpness(), static_cast<unsigned long>(gdi_before), static_cast<unsigned long>(gdi_during),
                        static_cast<unsigned long long>(fit.coverage), plain_every, plain_drawn, fit.plain_worst.size(),
                        quantile(fit.plain_worst, .5), quantile(fit.plain_worst, .95), fit.plain_over(1), fit.plain_over(2), fit.plain_sharpness(),
                        static_cast<unsigned long long>(fit.plain_coverage));
            std::fflush(stdout);
        }
        DeleteObject(font);
        return 0;
    }
    catch (const std::exception &error)
    {
        std::printf("{\"event\":\"projected_words_bench\",\"failed\":\"%s\"}\n", error.what());
        return 1;
    }
}
