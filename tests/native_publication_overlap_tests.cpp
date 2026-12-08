// Contract checks for staged raster publication and fast word regions.
// Generated glyphs only; entry guard requires the private test desktop.
// No HWND is shown, no capture/input, no saved text or pixels.
#include "block_visual.hpp"
#include "isolated_desktop.hpp"
#include <chrono>
#include <cstdio>
#include <thread>
#include <random>

using namespace okuread::reading_fixture;
namespace n = okuread::reading_fixture::native;

namespace
{
HFONT make_font()
{
    const auto result = CreateFontW(-32, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                    0, 0, ANTIALIASED_QUALITY, 0, L"Segoe UI");
    n::demand(result != nullptr, "Contract font failed.");
    return result;
}
// Reference construction: one CombineRgn per rectangle (former plane code).
HRGN incremental(std::span<const RECT> boxes)
{
    HRGN words = CreateRectRgn(0, 0, 0, 0);
    if (!words)
        return nullptr;
    for (const auto &b : boxes)
    {
        const auto part = CreateRectRgnIndirect(&b);
        if (!part || CombineRgn(words, words, part, RGN_OR) == ERROR)
        {
            if (part)
                DeleteObject(part);
            DeleteObject(words);
            return nullptr;
        }
        DeleteObject(part);
    }
    return words;
}
std::vector<RECT> grid(unsigned count, bool overlap, int ox = -960, int oy = -540)
{
    std::vector<RECT> out;
    out.reserve(count);
    for (unsigned i = 0; i < count; ++i)
    {
        const int x = ox + static_cast<int>((i % 64) * 48), y = oy + static_cast<int>((i / 64) * 36);
        out.push_back({x, y, x + (overlap ? 52 : 40), y + (overlap ? 39 : 28)});
    }
    return out;
}
bool canonical_bands(std::span<const RECT> boxes)
{
    for (std::size_t i = 0; i < boxes.size(); ++i)
    {
        const auto &b = boxes[i];
        if (b.left >= b.right || b.top >= b.bottom)
            return false;
        if (i)
        {
            const auto &a = boxes[i - 1];
            if (a.top == b.top)
            {
                if (a.bottom != b.bottom || a.right >= b.left)
                    return false;
            }
            else if (a.bottom > b.top)
                return false;
        }
    }
    return true;
}
void canonical_regions()
{
    std::mt19937 random(0x5245474eU);
    unsigned checked{};
    const auto check = [&](std::span<const RECT> boxes) {
        std::vector<RECT> canonical;
        n::demand(n::canonical_word_rectangles(boxes, canonical) && canonical_bands(canonical),
                  "Rectangle union is not canonical RGNDATA.");
        const auto reference = incremental(boxes), fast = n::words_region(boxes);
        n::demand(reference && fast && EqualRgn(reference, fast), "Canonical region changed its point set.");
        DeleteObject(reference);
        DeleteObject(fast);
        ++checked;
    };
    check(std::vector<RECT>{{-9, -2, 4, 8}, {-6, -8, 2, 3}, {4, -2, 9, 8}, {-1, 1, 5, 5}});
    check(std::vector<RECT>{{0, 0, 2, 4}, {0, 4, 2, 8}, {0, 8, 2, 12}});
    check(std::vector<RECT>{{-10, -10, 10, 10}, {-5, -5, 5, 5}, {-10, -10, 10, 10}});
    for (unsigned round = 0; round < 128; ++round)
    {
        std::vector<RECT> boxes;
        for (unsigned i = 0; i < round * 2; ++i)
        {
            const auto x = static_cast<LONG>(random() % 2000) - 1000;
            const auto y = static_cast<LONG>(random() % 2000) - 1000;
            boxes.push_back({x, y, x + 1 + static_cast<LONG>(random() % 200),
                            y + 1 + static_cast<LONG>(random() % 200)});
        }
        std::shuffle(boxes.begin(), boxes.end(), random);
        check(boxes);
    }
    auto scrambled = grid(16384, false);
    std::shuffle(scrambled.begin(), scrambled.end(), random);
    check(scrambled);
    n::demand(!canonical_bands(std::vector<RECT>{{10, 0, 20, 10}, {0, 0, 15, 10}}),
              "Canonical-layout negative control failed.");
    n::demand(!canonical_bands(std::vector<RECT>{{0, 0, 5, 10}, {0, 5, 5, 15}}),
              "Overlapping-band negative control failed.");
    std::printf("{\"event\":\"canonical_region_contract\",\"passed\":true,\"sets\":%u,\"negative_controls\":2}\n", checked);
}
void regions_equal()
{
    const std::vector<std::vector<RECT>> sets = {{}, grid(1, false), grid(512, false), grid(3322, false),
                                                 grid(3322, true), grid(16384, false), grid(777, true, 3000, 2000)};
    for (const auto &boxes : sets)
    {
        const auto reference = incremental(boxes);
        const auto balanced = n::merged_region_balanced(boxes);
        const auto fast = n::words_region(boxes);
        n::demand(reference && balanced && fast, "Region construction failed.");
        n::demand(EqualRgn(balanced, reference) && EqualRgn(fast, reference),
                  "Fast region differs from the reference union.");
        // Membership probes at rectangle corners and gaps agree as well.
        for (std::size_t i = 0; i < boxes.size(); i += 97)
        {
            const auto &b = boxes[i];
            n::demand(PtInRegion(fast, b.left, b.top) == PtInRegion(reference, b.left, b.top) &&
                          PtInRegion(fast, b.right, b.bottom) == PtInRegion(reference, b.right, b.bottom),
                      "Fast region membership differs.");
        }
        DeleteObject(reference);
        DeleteObject(balanced);
        DeleteObject(fast);
    }
    std::printf("{\"event\":\"words_region_union\",\"passed\":true,\"sets\":%zu}\n", sets.size());
}
struct Corpus
{
    SourceLines source;
    std::vector<ReadingBlock> blocks;
    explicit Corpus(unsigned lines = 48)
    {
        const wchar_t *texts[] = {L"Reading-plain-words", L"\u0130stanbul-\u015Feker", L"\u4E2D\u6587\u5B57\u7B26",
                                  L"Emoji-\xD83D\xDE00-mark", L"Mixed-\u4E2D-and-\xD83D\xDE00-end"};
        for (unsigned i = 0; i < lines; ++i)
        {
            SourceWord word{{-180, -80 + static_cast<int>(i) * 70, 1000, 64},
                            texts[i % 5], 0x123456, 0xeeeeee, true};
            if (i % 2 == 0)
            {
                word.has_quad = true;
                word.quad = {2, 0, 1000, 2, 998, 64, 0, 62};
                word.drawing = SourceWord::Drawing::tilted;
            }
            source.lines.push_back({{-200, -100, 1200, 5000}, {std::move(word)}});
            source.lines.back().validate();
            blocks.push_back({{i}, source.lines.back().bounds(), {}});
        }
    }
    n::BlockVisuals visuals() const
    {
        n::BlockVisuals result;
        for (const auto &block : blocks)
            result.push_back(std::make_unique<n::BlockVisual>(source, block, n::Appearance::source_colors, true));
        return result;
    }
};
void equal_visuals(const n::BlockVisuals &a, const n::BlockVisuals &b)
{
    n::demand(a.size() == b.size(), "Visual count changed.");
    for (std::size_t i = 0; i < a.size(); ++i)
    {
        const auto pixels = static_cast<std::size_t>(a[i]->bitmap.width) * a[i]->bitmap.height;
        n::demand(a[i]->ink == b[i]->ink &&
                      std::equal(a[i]->bitmap.pixels, a[i]->bitmap.pixels + pixels, b[i]->bitmap.pixels),
                  "Staged raster changed pixels.");
    }
}
// Independent GUI-thread GDI work standing in for hidden target creation.
void alongside_work(HFONT shared)
{
    const auto boxes = grid(3322, false);
    n::GlyphProbe probe(shared);
    std::vector<WORD> glyphs;
    for (unsigned i = 0; i < 24; ++i)
    {
        const auto region = n::words_region(boxes);
        n::demand(region != nullptr, "Alongside region failed.");
        DeleteObject(region);
        const std::wstring sample = L"Alongside-\u4E2D\u6587-\xD83D\xDE00-probe";
        glyphs.resize(sample.size());
        (void)GetGlyphIndicesW(probe.dc, sample.data(), static_cast<int>(sample.size()), glyphs.data(), GGI_MARK_NONEXISTING_GLYPHS);
    }
}
void staged_equivalence(HFONT shared)
{
    const Corpus corpus;
    n::RasterPool pool(2);
    // Warm serial reference (second render) so first-use linked-font
    // behaviour of the baseline cannot masquerade as a staging change.
    auto reference = corpus.visuals();
    n::RasterWorkspace serial, unused;
    (void)n::rasterize_visuals(reference, shared, nullptr, false, serial, {});
    (void)n::rasterize_visuals(reference, shared, nullptr, false, serial, {});
    for (unsigned round = 0; round < 8; ++round)
    {
        auto staged = corpus.visuals();
        n::PreparedRaster prepared(staged.size());
        n::prepare_raster_visuals(prepared, staged, shared, &pool, {});
        n::demand(prepared.parallel, "Staged corpus did not take the parallel path.");
        n::begin_plain_raster(prepared, &pool);
        alongside_work(shared);
        n::finish_plain_raster(prepared, &pool, false, {});
        n::RasterWorkspace spare;
        (void)n::complete_raster_visuals(prepared, staged, shared, &pool, false, spare, {});
        equal_visuals(reference, staged);
    }
    // complete without begin runs the plain job itself, identically.
    auto direct = corpus.visuals();
    n::PreparedRaster prepared(direct.size());
    n::prepare_raster_visuals(prepared, direct, shared, &pool, {});
    n::RasterWorkspace spare;
    (void)n::complete_raster_visuals(prepared, direct, shared, &pool, false, spare, {});
    equal_visuals(reference, direct);
    // Palette/appearance drift after a staged raster re-rasterizes serially
    // through the same call build_surfaces uses; pixels stay exact.
    n::RasterWorkspace drift;
    for (const auto &visual : direct)
        visual->rasterize(shared, &drift, {});
    for (const auto &visual : reference)
        visual->rasterize(shared, &serial, {});
    equal_visuals(reference, direct);
    std::printf("{\"event\":\"staged_raster_exact\",\"passed\":true,\"rounds\":8,\"drift_reraster\":true}\n");
}
void alongside_failure_drains(HFONT shared)
{
    const Corpus corpus;
    n::RasterPool pool(2);
    for (unsigned round = 0; round < 16; ++round)
    {
        auto staged = corpus.visuals();
        n::PreparedRaster prepared(staged.size());
        n::prepare_raster_visuals(prepared, staged, shared, &pool, {});
        n::begin_plain_raster(prepared, &pool);
        bool threw{};
        try
        {
            throw std::runtime_error("alongside");
        }
        catch (const std::runtime_error &)
        {
            threw = true;
            prepared.revoke();
        }
        n::demand(threw, "Alongside fault was not raised.");
        bool revoked{};
        n::RasterWorkspace spare;
        try
        {
            (void)n::complete_raster_visuals(prepared, staged, shared, &pool, false, spare, {});
        }
        catch (const std::runtime_error &)
        {
            revoked = true;
        }
        n::demand(revoked, "Revoked staged raster escaped as success.");
        const auto stopped = prepared.plain.next.load();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        n::demand(prepared.plain.next.load() == stopped, "Workers touched the job after the drain.");
    }
    // The pool stays usable and exact after every revoked drain.
    auto reference = corpus.visuals(), again = corpus.visuals();
    n::RasterWorkspace serial, unused;
    (void)n::rasterize_visuals(reference, shared, nullptr, false, serial, {});
    (void)n::rasterize_visuals(again, shared, &pool, false, unused, {});
    equal_visuals(reference, again);
    std::printf("{\"event\":\"staged_revoke_drain\",\"passed\":true,\"faults\":16,\"reused_exactly\":true}\n");
}

unsigned long long hash_visuals(const n::BlockVisuals &visuals)
{
    unsigned long long hash = 1469598103934665603ULL;
    const auto mix = [&hash](unsigned long long value) {
        hash ^= value;
        hash *= 1099511628211ULL;
    };
    for (const auto &visual : visuals)
    {
        mix(visual->ink);
        const auto pixels = static_cast<std::size_t>(visual->bitmap.width) * visual->bitmap.height;
        for (std::size_t i = 0; i < pixels; ++i)
            mix(visual->bitmap.pixels[i]);
    }
    return hash;
}
} // namespace

int main(int argc, char **argv)
{
    if (!okuread::prototype::on_isolated_test_desktop())
        return 77;
    const std::string_view mode = argc > 1 ? argv[1] : "all";
    HFONT shared{};
    try
    {
        shared = make_font();
        if (mode == "hash-serial" || mode == "hash-staged")
        {
            // First render in a fresh process: cold font-linking state.
            const Corpus corpus;
            auto visuals = corpus.visuals();
            if (mode == "hash-serial")
            {
                n::RasterWorkspace serial;
                (void)n::rasterize_visuals(visuals, shared, nullptr, false, serial, {});
            }
            else
            {
                n::RasterPool pool(2);
                n::PreparedRaster prepared(visuals.size());
                n::prepare_raster_visuals(prepared, visuals, shared, &pool, {});
                n::begin_plain_raster(prepared, &pool);
                alongside_work(shared);
                n::RasterWorkspace spare;
                (void)n::complete_raster_visuals(prepared, visuals, shared, &pool, false, spare, {});
            }
            std::printf("{\"event\":\"cold_first_render\",\"mode\":\"%s\",\"hash\":%llu}\n",
                        mode == "hash-serial" ? "serial" : "staged", hash_visuals(visuals));
            DeleteObject(shared);
            return 0;
        }
        canonical_regions();
        regions_equal();
        staged_equivalence(shared);
        alongside_failure_drains(shared);
        DeleteObject(shared);
        return 0;
    }
    catch (...)
    {
        n::report_failure();
        if (shared)
            DeleteObject(shared);
        return 1;
    }
}
