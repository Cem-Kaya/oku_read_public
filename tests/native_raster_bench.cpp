// Generated glyphs only: serial raster cost of synthetic reading lines, split by
// word count and painted area. No HWND, capture, input, saved text or pixels.
// Prints numeric JSON rows; not a pass/fail test.
#include "block_visual.hpp"
#include <chrono>
#include <cstdio>

using namespace okuread::reading_fixture;
namespace n = okuread::reading_fixture::native;

namespace
{
const wchar_t *const vocabulary[]{L"Reading", L"the", L"quiet", L"forest", L"river", L"Settings", L"window", L"display",
                                  L"monitor", L"and", L"Continue", L"Options", L"Quest", L"inventory", L"health", L"Save"};
double run(unsigned words, int height, int per_line, unsigned repeats, unsigned &ink)
{
    SourceLines source;
    std::vector<ReadingBlock> blocks;
    const auto font = CreateFontW(-height * 3 / 4, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0,
                                  ANTIALIASED_QUALITY, 0, L"Segoe UI");
    n::demand(font != nullptr, "Bench font failed.");
    std::vector<std::size_t> paragraph;
    for (unsigned i = 0, line = 0; i < words; ++line)
    {
        SourceLine row{{0, 0, 8192, 8192}, {}};
        int x = 10;
        for (int k = 0; k < per_line && i < words; ++k, ++i)
        {
            std::wstring text = vocabulary[i % std::size(vocabulary)];
            const int width = static_cast<int>(text.size()) * height * 9 / 16;
            row.words.push_back({{x, 10 + static_cast<int>(line) * height * 3 / 2, width, height}, text, 0, 0xffffff, false});
            x += width + height / 2;
        }
        row.validate();
        source.lines.push_back(std::move(row));
        paragraph.push_back(line);
    }
    SourceBox bounds = source.lines.front().bounds();
    for (const auto &line : source.lines) bounds = united(bounds, line.bounds());
    blocks.push_back({paragraph, bounds, {}});
    double best = 1e18;
    for (unsigned r = 0; r < repeats; ++r)
    {
        n::BlockVisual visual(source, blocks[0], n::Appearance::source_colors, true);
        n::RasterWorkspace workspace;
        const auto began = std::chrono::steady_clock::now();
        visual.rasterize(font, &workspace);
        best = std::min(best, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - began).count());
        ink = visual.ink;
    }
    DeleteObject(font);
    return best;
}
} // namespace

int main()
{
    for (const auto [words, height] : {std::pair{512U, 24}, std::pair{512U, 48}, std::pair{128U, 24}, std::pair{128U, 96}})
    {
        unsigned ink{};
        const auto ms = run(words, height, 8, 5, ink);
        std::printf("{\"event\":\"raster_bench\",\"words\":%u,\"height\":%d,\"serial_ms\":%.3f,\"ink\":%u}\n", words, height, ms, ink);
    }
    return 0;
}
