#include <tuple>
#include <cmath>
#include "block_visual.hpp"
#include "drawing_blocks.hpp"
#include "reading_hosts.hpp"
#include <array>
#include <cstdio>
#include <map>
using namespace okuread::reading_fixture;

static void host_extent_contract() {
    native::diagnostic_stage(200);
    const std::array<SourceBox,4> displays{{{-30000,-10000,28000,9000},{1000,-1000,9000,28000},{12000,0,30720,2000},{50000,50000,320,320}}};
    SourceLines source;
    for(const auto monitor:displays)for(int i=0;i<8;++i) {
        const auto x=monitor.x+8+(i%4)*(monitor.width-80)/3;
        const auto y=monitor.y+8+(i/4)*(monitor.height-40)/2;
        source.lines.push_back({monitor,{{{x,y,64,18},L"Host"}}});
    }
    source.validate();const auto paragraphs=reading_blocks(source);
    const auto plans=reading_hosts(source,paragraphs),again=reading_hosts(source,paragraphs);
    std::vector<unsigned> found(paragraphs.size());std::uint64_t pixels{};
    native::demand(plans.size()==again.size() && plans.size()>displays.size(),"Sparse hosts were not partitioned.");
    for(std::size_t i=0;i<plans.size();++i) {
        const auto& host=plans[i];const auto size=std::uint64_t(host.bounds.width)*host.bounds.height;pixels+=size;
        native::demand(size<=maximum_reading_host_pixels && host.bounds.width<=8192 && host.bounds.height<=8192 &&
                       same_monitor(host.bounds,again[i].bounds) && host.paragraphs==again[i].paragraphs,"Host extent is unbounded or unstable.");
        for(const auto index:host.paragraphs) {
            ++found.at(index);const auto& block=paragraphs[index];
            native::demand(same_monitor(host.monitor,source.lines[block.lines.front()].monitor) &&
                           block.bounds.x>=host.bounds.x && block.bounds.y>=host.bounds.y &&
                           block.bounds.right()<=host.bounds.right() && block.bounds.bottom()<=host.bounds.bottom(),"Host split changed paragraph geometry.");
        }
    }
    native::demand(pixels<=maximum_reading_host_batch_pixels && std::all_of(found.begin(),found.end(),[](auto count){return count==1;}),"Host split lost text or exceeded aggregate area.");
    native::demand(reading_hosts({},{}).empty(),"Empty text allocated a reading host.");
    std::printf("{\"event\":\"native_reading_host_extents\",\"passed\":true,\"monitors\":4,\"paragraphs\":%zu,\"hosts\":%zu,\"extent_pixels\":%llu}\n",paragraphs.size(),plans.size(),static_cast<unsigned long long>(pixels));
}

static std::vector<ReadingBlock> individual_drawings(const SourceLines &source)
{
    std::vector<ReadingBlock> result;
    for (std::size_t i = 0; i < source.lines.size(); ++i)
    {
        std::optional<SourceBox> bounds;
        for (const auto &word : source.lines[i].words)
            if (word.can_draw())
                bounds = bounds ? united(*bounds, word.box) : word.box;
        if (bounds)
            result.push_back({{i}, *bounds, {}});
    }
    return result;
}

// An independently allocated, per-line image is the pixel oracle. Compare the
// desktop-coordinate ink, including alpha, rather than only new plane counts.
static auto atlas(const SourceLines &source, const std::vector<ReadingBlock> &blocks, HFONT font,
                  native::Appearance style, bool transparent)
{
    std::map<std::pair<int, int>, std::uint32_t> result;
    native::RasterWorkspace scratch;
    for (const auto &block : blocks)
    {
        native::BlockVisual visual(source, block, style, transparent);
        visual.rasterize(font, &scratch);
        for (int y = 0; y < block.bounds.height; ++y)
            for (int x = 0; x < block.bounds.width; ++x)
            {
                const auto pixel = visual.bitmap.pixels[static_cast<std::size_t>(y) * block.bounds.width + x];
                if (pixel)
                    native::demand(result.emplace(std::make_pair(x + block.bounds.x, y + block.bounds.y), pixel).second,
                                   "Packed visual fixture produced overlapping ink.");
            }
    }
    return result;
}

static void packing_contract(HFONT font)
{
    const SourceBox landscape{-1200, -800, 1024, 768}, portrait{1000, 600, 640, 1024};
    SourceLines source;
    // Interleave monitors and source order, with transparent gaps, per-word
    // palettes, refused ink and projected glyphs. The reading blocks stay put.
    for (int i = 0; i < 24; ++i)
    {
        const auto monitor = i % 2 ? portrait : landscape;
        const auto n = i / 2, columns = i % 2 ? 2 : 4;
        const int x = monitor.x + 20 + (n % columns) * 220, y = monitor.y + 30 + (n / columns) * 110;
        SourceWord first{{x, y, 55, 22}, L"Alpha", 0x123456, 0xc8b79a, true};
        SourceWord second{{x + 72, y, 55, 22}, L"gyQ", 0x214365, 0xf0dfbe, true};
        if (i % 3 == 0)
        {
            first.has_quad = true;
            first.quad = {3, 0, 55, 2, 52, 22, 0, 20};
        }
        if (i % 4 == 0)
            second.drawing = SourceWord::Drawing::tilted;
        if (i == 23)
            first.drawing = second.drawing = SourceWord::Drawing::unfitted_ink;
        source.lines.push_back({monitor, {first, second}});
    }
    source.validate();
    const auto paragraphs = reading_blocks(source), before = individual_drawings(source);
    const auto packed = drawing_blocks(source, paragraphs), repeated = drawing_blocks(source, paragraphs);
    native::demand(packed.size() == 2 && packed.size() < before.size() && repeated.size() == packed.size(),
                   "Drawing packing did not combine independent lines per monitor.");
    std::uint64_t pixels{};
    std::vector<unsigned> accounted(source.lines.size());
    for (std::size_t i = 0; i < packed.size(); ++i)
    {
        const auto &block = packed[i];
        pixels += std::uint64_t(block.bounds.width) * block.bounds.height;
        native::demand(block.lines == repeated[i].lines && same_monitor(block.bounds, repeated[i].bounds) &&
                           block.bounds.width <= 8192 && block.bounds.height <= 8192 &&
                           std::uint64_t(block.bounds.width) * block.bounds.height <= 1048576,
                       "Drawing packing is unstable or exceeds its per-plane budget.");
        for (const auto line : block.lines)
        {
            native::demand(same_monitor(source.lines[line].monitor, source.lines[block.lines.front()].monitor),
                           "Drawing packing joined distinct monitors.");
            ++accounted[line];
        }
    }
    native::demand(pixels <= maximum_source_batch_pixels, "Drawing packing exceeded its aggregate pixel budget.");
    for (std::size_t i = 0; i < source.lines.size(); ++i)
    {
        const bool drawn = std::any_of(source.lines[i].words.begin(), source.lines[i].words.end(),
                                      [](const auto &word) { return word.can_draw(); });
        native::demand(accounted[i] == static_cast<unsigned>(drawn), "Drawing packing dropped or duplicated a line.");
    }
    for (const auto style : {native::Appearance::source_colors, native::Appearance::high_contrast})
        for (const bool transparent : {false, true})
            native::demand(atlas(source, before, font, style, transparent) ==
                               atlas(source, packed, font, style, transparent),
                           "Drawing packing changed desktop-coordinate pixels or alpha.");
    const auto after = reading_blocks(source);
    native::demand(after.size() == paragraphs.size(), "Visual packing changed accessible paragraph count.");
    for (std::size_t i = 0; i < paragraphs.size(); ++i)
        native::demand(after[i].lines == paragraphs[i].lines && after[i].text == paragraphs[i].text &&
                           same_monitor(after[i].bounds, paragraphs[i].bounds),
                       "Visual packing changed accessible text, order or geometry.");

    SourceLines dense;
    for (int i = 0; i < 512; ++i)
        dense.lines.push_back({{0, 0, 4096, 2048}, {{{(i % 16) * 200, (i / 16) * 40, 64, 18}, L"Token"}}});
    const auto dense_text = reading_blocks(dense), dense_draw = drawing_blocks(dense, dense_text);
    native::demand(dense_text.size() == 512 && dense_draw.size() < 64,
                   "Dense visual packing retained a drawing window per text element.");
    std::printf("{\"event\":\"native_visual_packing\",\"passed\":true,\"pixel_comparisons\":4,"
                "\"source_lines\":24,\"drawing_planes\":%zu,\"dense_reading_targets\":%zu,\"dense_drawing_planes\":%zu,"
                "\"windows_created\":false}\n", packed.size(), dense_text.size(), dense_draw.size());
}

// Round 9 (decision 0026): a cover rectangle reaching past its word's box (the
// padding around a tight box) and a drawing moved off its measured place. The
// block paints each cover where the letters were measured, under the drawn
// letters, never inside another drawn word's box, and only with the option on.
static void cover_rectangle_contract(HFONT font)
{
    const SourceBox mon{0, 0, 1920, 1080};
    SourceWord first{{100, 100, 120, 40}, L"Cover", 0x101010, 0xd0c0a0, true};
    SourceWord second{{224, 100, 120, 40}, L"Words", 0x101010, 0xd0c0a0, true};
    SourceWord moved{{400, 100, 60, 30}, L"Moved", 0x101010, 0xd0c0a0, true};
    moved.drawing = SourceWord::Drawing::approximate;
    moved.approximate = true;
    moved.reading_box = {340, 100, 60, 30};
    okuread::InkCover ring;
    ring.width = 130;
    ring.height = 46;
    ring.dx = -3;
    ring.dy = -3;
    ring.box_width = 120;
    ring.box_height = 40;
    ring.kind = okuread::InkCover::grown;
    ring.bits.assign(static_cast<std::size_t>(ring.stride()) * ring.height, 0);
    for (unsigned y = 0; y < ring.height; ++y)
        for (unsigned x = 0; x < ring.width; ++x)
            if (x < 3 || x >= 123 || y < 3 || y >= 43)
                ring.bits[y * ring.stride() + (x >> 3)] |= static_cast<std::uint8_t>(1U << (x & 7U));
    ring.grid = {0x30, 0x60, 0x90};
    first.ink_cover = std::make_shared<const okuread::InkCover>(ring);
    okuread::InkCover left;
    left.width = 60;
    left.height = 30;
    left.dx = -60;
    left.box_width = 60;
    left.box_height = 30;
    left.kind = okuread::InkCover::grown;
    left.bits.assign(static_cast<std::size_t>(left.stride()) * left.height, 0xff);
    for (unsigned y = 0; y < left.height; ++y)
        left.bits[y * left.stride() + left.stride() - 1] &= static_cast<std::uint8_t>(0xffU >> (left.stride() * 8 - left.width));
    left.grid = {0x20, 0x50, 0x20};
    moved.ink_cover = std::make_shared<const okuread::InkCover>(left);
    SourceLines source{{{mon, {first, second, moved}}}};
    source.validate();
    const auto paragraphs = reading_blocks(source);
    const auto drawings = drawing_blocks(source, paragraphs);
    native::demand(drawings.size() == 1, "The cover fixture must draw as one block.");
    // Which lines share an allocation never depends on covers (only the bounds grow).
    auto bare = source;
    for (auto &line : bare.lines)
        for (auto &word : line.words)
            word.ink_cover.reset();
    const auto bare_drawings = drawing_blocks(bare, reading_blocks(bare));
    native::demand(bare_drawings.size() == drawings.size() && bare_drawings[0].lines == drawings[0].lines &&
                       bare_drawings[0].bounds.x == 100 && bare_drawings[0].bounds.right() == 460,
                   "Covers changed which lines share a drawing allocation.");
    const auto b = drawings[0].bounds;
    native::demand(b.x == 97 && b.y == 97 && b.right() == 460 && b.bottom() == 143,
                   "The drawing block does not hold the cover rectangles.");
    native::BlockVisual on(source, drawings[0], native::Appearance::source_colors, true), off(source, drawings[0], native::Appearance::source_colors, true);
    on.cover = native::PaperCover::ink;
    on.rasterize(font);
    off.rasterize(font);
    const auto at = [&](const native::BlockVisual &visual, int x, int y) {
        return visual.bitmap.pixels[static_cast<std::size_t>(y - b.y) * b.width + x - b.x];
    };
    const auto in = [](SourceBox box, int x, int y) { return x >= box.x && y >= box.y && x < box.right() && y < box.bottom(); };
    unsigned padding{}, moved_place{}, kept{};
    for (int y = b.y; y < b.bottom(); ++y)
        for (int x = b.x; x < b.right(); ++x)
        {
            const bool boxed = in(first.box, x, y) || in(second.box, x, y) || in(moved.box, x, y);
            if (!boxed)
                native::demand(at(off, x, y) == 0, "The cover option off drew outside a word box.");
            if (in(second.box, x, y))
            {
                native::demand(at(on, x, y) == at(off, x, y), "A cover painted inside another drawn word's box.");
                kept += x >= 224 && x < 227;
                continue;
            }
            if (!boxed && in({97, 97, 130, 46}, x, y) && !in({100, 100, 120, 40}, x, y) && x < 224)
            {
                native::demand(at(on, x, y) == 0xff306090U, "The padding around a tight box was not covered.");
                ++padding;
            }
            if (in({340, 100, 60, 30}, x, y))
            {
                native::demand(at(on, x, y) == 0xff205020U, "A moved drawing's original place was not covered.");
                ++moved_place;
            }
        }
    native::demand(padding > 500 && moved_place == 56 * 30 && kept == 3 * 40, "The cover rectangle fixture painted too little.");
    native::demand(on.covered_words.load() == 2 && off.covered_words.load() == 0, "The covered words were not counted.");
    std::printf("{\"event\":\"native_cover_rectangle\",\"passed\":true,\"padding\":%u,\"moved_place\":%u,\"kept_foreign\":%u}\n",
                padding, moved_place, kept);
}

int main()
{
    HFONT font{};
    try
    {
        {
            const auto close_to=[](double a,double b){return std::abs(a-b)<1e-12;};
            auto [x,y]=native::glyph_scales(200,20,20,20);    // short word: ratio limit
            native::demand(close_to(y,1) && close_to(x,1.33),"Horizontal glyph stretch is not capped at 1.33.");
            std::tie(x,y)=native::glyph_scales(400,20,200,20); // long word: added-width limit
            native::demand(close_to(y,1) && close_to(x,1.28),"Extra horizontal growth exceeded 30% of ink height.");
            std::tie(x,y)=native::glyph_scales(110,20,100,20); // slack below the cap is filled
            native::demand(close_to(y,1) && close_to(x,1.1),"Horizontal glyph stretch did not fill its box.");
            std::tie(x,y)=native::glyph_scales(100,80,100,20); // width-limited, tall box
            native::demand(close_to(x,1) && close_to(y,1.1),"Vertical glyph stretch is not capped at 1.10.");
            std::tie(x,y)=native::glyph_scales(50,10,100,20);  // exact aspect: uniform
            native::demand(close_to(x,.5) && close_to(y,.5),"An exact-aspect fit was stretched.");

            const SourceBox natural{2, 3, 20, 10};
            const auto biased = native::fitted_glyph_transform(natural, 20, 20, 2, 2, 7, 11);
            native::demand(std::abs(biased.eDy + natural.y * biased.eM22 - 20.5F) < .0001F &&
                               std::abs(biased.eM22 - 2.2F) < .0001F,
                           "The lower-edge adjustment changed stroke scale or exceeded half a raster pixel.");
            const auto centered = native::fitted_glyph_transform(natural, 20, 12, 1, 1, 7, 11);
            native::demand(std::abs(centered.eDy + natural.y * centered.eM22 - 11.5F) < .0001F,
                           "The lower-edge adjustment used the last pixel of bottom margin.");
        }
        const SourceBox monitor{-1920, -1080, 1920, 1080};
        SourceLines source{{{monitor,
                             {{{-1800, -900, 110, 25}, L"Alpha", 0x123456, 0xc8b79a, true},
                              {{-1650, -900, 90, 25}, L"Beta", 0x214365, 0xf0dfbe, true}}},
                            {monitor,
                             {{{-1800, -862, 100, 25}, L"Gamma", 0x345612, 0xb8a78a, true},
                              {{-1650, -862, 100, 25}, L"Delta", 0x436521, 0xe0cf9e, true}}}}};
        const auto blocks = reading_blocks(source);
        native::demand(blocks.size() == 1, "Generated visual fixture must have a continuation.");
        font = CreateFontW(-32, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0, ANTIALIASED_QUALITY,
                           DEFAULT_PITCH, L"Segoe UI");
        native::demand(font != nullptr, "Generated block font failed.");
        cover_rectangle_contract(font);
        native::BlockVisual visual(source, blocks[0], native::Appearance::source_colors);
        visual.rasterize(font);
        std::array<unsigned, 4> ink{}, paper{};
        unsigned clear{};
        const auto b = blocks[0].bounds;
        for (int y = 0; y < b.height; ++y)
            for (int x = 0; x < b.width; ++x)
            {
                const auto pixel = visual.bitmap.pixels[static_cast<std::size_t>(y) * b.width + x];
                bool inside{};
                unsigned index{};
                for (const auto &line : source.lines)
                    for (const auto &word : line.words)
                    {
                        if (x + b.x >= word.box.x && x + b.x < word.box.right() && y + b.y >= word.box.y &&
                            y + b.y < word.box.bottom())
                        {
                            native::demand(!inside && (pixel >> 24) == 255,
                                           "Word pixels moved or overlapped in block composition.");
                            inside = true;
                            ink[index] += pixel == (0xff000000U | word.foreground);
                            paper[index] += pixel == (0xff000000U | word.background);
                        }
                        ++index;
                    }
                if (!inside)
                {
                    native::demand(pixel == 0, "Generated block composition filled a transparent gap.");
                    ++clear;
                }
            }
        for (unsigned i = 0; i < 4; ++i)
            native::demand(ink[i] > 4 && paper[i] > 4, "Per-word source palette or location was lost in composition.");
        native::BlockVisual text_only(source, blocks[0], native::Appearance::source_colors, true);
        text_only.rasterize(font);
        unsigned removed_background{}, retained_ink{};
        for (std::size_t i = 0; i < static_cast<std::size_t>(b.width) * b.height; ++i)
        {
            const auto pixel = text_only.bitmap.pixels[i];
            const auto alpha = pixel >> 24;
            native::demand((pixel & 255) <= alpha && ((pixel >> 8) & 255) <= alpha &&
                               ((pixel >> 16) & 255) <= alpha,
                           "Text-only pixels are not premultiplied glyph coverage.");
            if (pixel == 0 && (visual.bitmap.pixels[i] >> 24) == 255)
                ++removed_background;
            if (alpha == 255)
            {
                native::demand(pixel == visual.bitmap.pixels[i], "Text-only mode changed opaque source ink.");
                ++retained_ink;
            }
        }
        native::demand(removed_background > 100 && retained_ink > 20 && text_only.ink == visual.ink,
                       "Text-only appearance lost glyphs or retained its filled background.");
        auto independent = source;
        independent.lines[0].words[0].drawing = SourceWord::Drawing::tilted;
        independent.lines[1].words[1].drawing = SourceWord::Drawing::curved;
        const auto independent_text = reading_blocks(independent);
        const auto independent_drawings = drawing_blocks(independent, independent_text);
        native::demand(independent_text[0].text == blocks[0].text && independent_drawings.size() == 1,
                       "Refused drawing removed recognized text from its reading paragraph.");
        native::BlockVisual separated(independent, independent_drawings[0], native::Appearance::source_colors, true);
        separated.rasterize(font);
        const auto separated_bounds = independent_drawings[0].bounds;
        for (const auto &line : independent.lines)
            for (const auto &word : line.words)
            {
                unsigned pixels{};
                for (int y = word.box.y; y < word.box.bottom(); ++y)
                    for (int x = word.box.x; x < word.box.right(); ++x)
                        if (x >= separated_bounds.x && x < separated_bounds.right() &&
                            y >= separated_bounds.y && y < separated_bounds.bottom())
                            pixels += separated.bitmap.pixels[static_cast<std::size_t>(y-separated_bounds.y) *
                                                                  separated_bounds.width + x-separated_bounds.x] != 0;
                native::demand(word.can_draw() ? pixels > 0 : pixels == 0,
                               "A reading-only target painted glyphs or a drawable word disappeared.");
            }
        for (auto &line : independent.lines)
            for (auto &word : line.words)
                word.drawing = SourceWord::Drawing::unfitted_ink;
        native::demand(reading_blocks(independent)[0].text == blocks[0].text &&
                           drawing_blocks(independent, reading_blocks(independent)).empty(),
                       "An all-reading snapshot lost text or allocated empty drawing surfaces.");
        SourceLines dense;
        for (int i = 0; i < 128; ++i)
            dense.lines.push_back({{0, 0, 5000, 5000}, {{{0, i * 14, 4096, 8}, L"Generated"}}});
        const auto paragraphs = reading_blocks(dense);
        const auto drawings = drawing_blocks(dense, paragraphs);
        native::demand(paragraphs.size() < drawings.size() && drawings.size() == 128,
                       "A drawing-budget split changed logical paragraph continuity.");
        std::uint64_t allocated{};
        std::vector<bool> accounted(128);
        for (const auto &block : drawings)
        {
            allocated += std::uint64_t(block.bounds.width) * block.bounds.height;
            for (const auto index : block.lines)
            {
                native::demand(!accounted[index], "Drawing split duplicated a source line.");
                accounted[index] = true;
            }
        }
        native::demand(allocated == maximum_source_batch_pixels &&
                           std::all_of(accounted.begin(), accounted.end(), [](bool value) { return value; }),
                       "A drawing-budget split lost data or exceeded the pixel budget.");
        // Valid source boxes can be much smaller than the generated stress
        // labels. One tiny token must not reject every other readable line.
        SourceLines small{{{monitor, {{{-1800, -800, 1, 4}, L"I", 0, 0xffffff, true}}},
                           {monitor, {{{-1800, -780, 110, 25}, L"Readable", 0, 0xffffff, true}}}}};
        const auto small_paragraphs = reading_blocks(small);
        for (const auto &paragraph : small_paragraphs)
        {
            native::BlockVisual tiny(small, paragraph, native::Appearance::source_colors);
            tiny.rasterize(font);
            native::demand(tiny.ink > 0, "A valid tiny source box lost all glyph coverage.");
        }
        // A word whose text has no glyph outline (a no-break space here; the
        // recognizer can emit such characters) is left undrawn. It must not
        // reject its neighbour, its own line or the rest of the overlay.
        SourceLines blank{{{monitor, {{{-1800, -740, 20, 25}, L"\u00a0", 0, 0xffffff, true},
                                      {{-1770, -740, 110, 25}, L"Readable", 0, 0xffffff, true}}},
                           {monitor, {{{-1800, -640, 20, 25}, L"\u00a0", 0, 0xffffff, true}}}}};
        for (const auto &line : blank.lines)
            line.validate();
        native::undrawn_words = 0;
        native::inkless_lines = 0;
        unsigned blank_ink{};
        for (const auto &paragraph : reading_blocks(blank))
        {
            native::BlockVisual partial(blank, paragraph, native::Appearance::source_colors);
            partial.rasterize(font);
            blank_ink += partial.ink;
        }
        native::demand(blank_ink > 0 && native::undrawn_words == 2 && native::inkless_lines == 1,
                       "A word without a glyph outline rejected drawable text.");
        // Independent allocation remains the pixel oracle. Exercise changing
        // strides, projection sizes, descenders and palettes in reused storage;
        // a larger old DIB must not change the logical glyph coordinates.
        native::RasterWorkspace workspace;
        unsigned pixel_comparisons{}, reference_refusals{};
        for (const auto style : {native::Appearance::source_colors, native::Appearance::high_contrast,
                                 native::Appearance::diagnostic_outline})
            for (const bool transparent : {false, true})
                for (const auto size : {SIZE{20, 10}, SIZE{180, 36}, SIZE{25, 130}, SIZE{200, 20},
                                       SIZE{32, 32}, SIZE{4, 8}, SIZE{90, 25}})
                {
                    native::diagnostic_stage(100 + pixel_comparisons);
                    SourceWord word{{-1700, -700, size.cx, size.cy}, size.cx == 4 ? L"I" : L"Reading",
                                    0x123456, 0xc8b79a, true};
                    word.has_quad = true;
                    const float w = static_cast<float>(size.cx), h = static_cast<float>(size.cy);
                    word.quad = {.1F * w, 0, w, .1F * h, .9F * w, h, 0, .9F * h};
                    SourceLine line{monitor, {word}};
                    line.validate();
                    native::Surface reference(line, style, transparent), reused(line, style, transparent);
                    bool refused{};
                    try { reference.rasterize(font); }
                    catch (const std::runtime_error &error)
                    {
                        // Diagnostic outlining already refuses some tiny
                        // antialiased glyphs without fully covered ink. Keep
                        // that outcome identical too; product palettes below
                        // must still render every supplied word.
                        if (style != native::Appearance::diagnostic_outline ||
                            std::string_view(error.what()) != "Native batch composed bitmap has no foreground ink.")
                            throw;
                        refused = true;
                    }
                    if (refused)
                    {
                        bool same_refusal{};
                        try { reused.rasterize(font, &workspace); }
                        catch (const std::runtime_error &error)
                        {
                            same_refusal = std::string_view(error.what()) ==
                                           "Native batch composed bitmap has no foreground ink.";
                        }
                        native::demand(same_refusal, "Glyph scratch changed a diagnostic ink refusal.");
                        ++reference_refusals;
                        ++pixel_comparisons;
                        continue;
                    }
                    reused.rasterize(font, &workspace);
                    const auto pixels = static_cast<std::size_t>(size.cx) * size.cy;
                    native::demand(reference.ink == reused.ink &&
                                       std::equal(reference.bitmap.pixels, reference.bitmap.pixels + pixels,
                                                  reused.bitmap.pixels),
                                   "Reused glyph scratch changed generated pixels.");
                    ++pixel_comparisons;
                }
        native::demand(workspace.allocations < pixel_comparisons && workspace.peak_bytes <= 4 * 1048576,
                       "Glyph scratch did not reuse bounded storage.");
        native::demand(pixel_comparisons == 42 && reference_refusals < 14,
                       "Glyph scratch equivalence did not cover the product palettes.");
        const auto before_reuse = workspace.allocations;
        (void)workspace.acquire(1, 1);
        native::demand(workspace.allocations == before_reuse, "A smaller glyph reallocated scratch storage.");
        (void)workspace.acquire(8192, 1);
        (void)workspace.acquire(1, 8192);
        native::demand(workspace.peak_bytes <= 4 * 1048576,
                       "Disparate glyph shapes multiplied scratch dimensions beyond the bound.");
        packing_contract(font);
        host_extent_contract();
        {
            auto weight_fonts = native::create_glyph_font_set(-32);
            native::demand(!weight_fonts.empty(), "Glyph weight font set failed.");
            native::prepare_glyph_font_set(weight_fonts);
            std::array<std::uint64_t, native::GlyphFontSet::count> alpha_mass{};
            for (std::uint8_t tier = 0; tier < native::GlyphFontSet::count; ++tier)
            {
                SourceWord w{{20, 20, 280, 48}, L"HEADING", 0x101010, 0xffffff, true};
                w.has_quad = true;
                w.quad = {0, 0, 280, 0, 280, 48, 0, 48}; // Wide enough for the regular face; a narrower box takes the condensed face (no weight above Bold).
                w.weight_tier = tier;
                SourceLines batch{{{{0, 0, 400, 200}, {w}}}};
                const auto bks = reading_blocks(batch);
                native::BlockVisual v(batch, bks[0], native::Appearance::source_colors, true);
                v.rasterize(weight_fonts.fonts[0], nullptr, {}, &weight_fonts);
                const auto n = static_cast<std::size_t>(bks[0].bounds.width) * bks[0].bounds.height;
                for (std::size_t k = 0; k < n; ++k)
                    alpha_mass[tier] += v.bitmap.pixels[k] >> 24;
            }
            native::destroy_glyph_font_set(weight_fonts);
            native::demand(alpha_mass[0] > 0 && alpha_mass[0] < alpha_mass[1] &&
                           alpha_mass[1] < alpha_mass[2] && alpha_mass[2] < alpha_mass[3],
                           "Weight tiers did not produce strictly heavier rendered ink mass.");
            // Condensed display face follows weight tiers Regular < Semibold < Bold (and Black uses Bold).
            auto condensed_fonts = native::create_glyph_font_set(-32);
            native::prepare_glyph_font_set(condensed_fonts);
            std::array<std::uint64_t, 3> condensed_mass{};
            for (std::uint8_t tier = 0; tier < 3; ++tier)
            {
                SourceWord w{{20, 20, 150, 48}, L"REQUEST", 0x101010, 0xffffff, true};
                w.has_quad = true;
                w.quad = {0, 0, 150, 0, 150, 48, 0, 48};
                w.weight_tier = tier;
                SourceLines batch{{{{0, 0, 400, 200}, {w}}}};
                const auto bks = reading_blocks(batch);
                native::BlockVisual v(batch, bks[0], native::Appearance::source_colors, true);
                v.rasterize(condensed_fonts.fonts[0], nullptr, {}, &condensed_fonts);
                const auto n = static_cast<std::size_t>(bks[0].bounds.width) * bks[0].bounds.height;
                for (std::size_t k = 0; k < n; ++k)
                    condensed_mass[tier] += v.bitmap.pixels[k] >> 24;
            }
            native::destroy_glyph_font_set(condensed_fonts);
            native::demand(condensed_mass[0] > 0 && condensed_mass[0] < condensed_mass[1] &&
                           condensed_mass[1] < condensed_mass[2],
                           "Condensed display face did not follow weight tiers Regular < Semibold < Bold.");
        }
        {
            // Matched outline rendering: draws both glyph core and dark rim in
            // transparent source_colors mode, stays premultiplied, matches
            // reused workspace pixels, and is suppressed in High Contrast mode.
            SourceWord w{{20, 20, 180, 48}, L"CAPTION", 0xfafafa, 0xa0a0a0, true};
            w.has_quad = true;
            w.quad = {0, 0, 180, 0, 180, 48, 0, 48};
            w.has_outline = true;
            w.outline = 0x101010;
            w.outline_width = 2;
            SourceLines batch{{{{0, 0, 400, 200}, {w}}}};
            batch.validate();
            const auto bks = reading_blocks(batch);
            native::BlockVisual outlined_ref(batch, bks[0], native::Appearance::source_colors, true);
            outlined_ref.rasterize(font);
            native::BlockVisual outlined_reused(batch, bks[0], native::Appearance::source_colors, true);
            outlined_reused.rasterize(font, &workspace);
            const auto n = static_cast<std::size_t>(bks[0].bounds.width) * bks[0].bounds.height;
            native::demand(outlined_ref.ink == outlined_reused.ink &&
                               std::equal(outlined_ref.bitmap.pixels, outlined_ref.bitmap.pixels + n,
                                          outlined_reused.bitmap.pixels),
                           "Matched outline changed pixels under reused glyph scratch.");
            SourceWord w_plain = w;
            w_plain.has_outline = false;
            w_plain.outline = 0;
            w_plain.outline_width = 0;
            SourceLines plain_batch{{{{0, 0, 400, 200}, {w_plain}}}};
            plain_batch.validate();
            const auto plain_bks = reading_blocks(plain_batch);
            native::BlockVisual plain_ref(plain_batch, plain_bks[0], native::Appearance::source_colors, true);
            plain_ref.rasterize(font);
            const int bw = bks[0].bounds.width, bh = bks[0].bounds.height;
            unsigned bright_core{}, dark_rim{}, heavy_dark_spill{}, two_px_spill{};
            for (int y = 0; y < bh; ++y)
                for (int x = 0; x < bw; ++x)
                {
                    const auto k = static_cast<std::size_t>(y) * bw + x;
                    const auto px = outlined_ref.bitmap.pixels[k];
                    const auto pa = plain_ref.bitmap.pixels[k] >> 24;
                    const auto a = px >> 24, r = (px >> 16) & 255, g = (px >> 8) & 255, b_ch = px & 255;
                    native::demand(r <= a && g <= a && b_ch <= a, "Matched outline pixel broke premultiplied alpha.");
                    if (a >= 200 && r >= 200 && g >= 200 && b_ch >= 200)
                        ++bright_core;
                    if (a > pa)
                    {
                        const auto ur = r * 255U / a, ug = g * 255U / a, ub = b_ch * 255U / a;
                        if (ur <= 160 && ug <= 160 && ub <= 160)
                            ++dark_rim;
                        if (pa == 0 && a > 100)
                            ++heavy_dark_spill;
                        // Added outline alpha must only appear on 4-neighbours of solid core pixels.
                        bool has_core_nbr{};
                        if (x > 0 && (plain_ref.bitmap.pixels[k - 1] >> 24) >= 140) has_core_nbr = true;
                        if (x + 1 < bw && (plain_ref.bitmap.pixels[k + 1] >> 24) >= 140) has_core_nbr = true;
                        if (y > 0 && (plain_ref.bitmap.pixels[k - bw] >> 24) >= 140) has_core_nbr = true;
                        if (y + 1 < bh && (plain_ref.bitmap.pixels[k + bw] >> 24) >= 140) has_core_nbr = true;
                        if (!has_core_nbr)
                            ++two_px_spill;
                    }
                }
            native::demand(bright_core > 100 && dark_rim > 100 && heavy_dark_spill == 0 && two_px_spill == 0,
                           "Matched outline did not render bright core with a tight 1-px 4-neighbour rim and zero spill.");
            native::BlockVisual hc(batch, bks[0], native::Appearance::high_contrast, true);
            hc.rasterize(font);
            for (std::size_t k = 0; k < n; ++k)
                native::demand((hc.bitmap.pixels[k] >> 24) == 255,
                               "High contrast mode did not keep opaque system paper on an outlined word.");
        }
        {
            // Round 8 (Neon): block-aware approximate row sizing and placement.
            // 1) A split-line approximate word in a tall box adopts the row's
            //    cap height and baseline from fitted peers on other lines in the same block.
            const auto ink_bounds = [](const native::BlockVisual &v, SourceBox box) {
                int top = static_cast<int>(box.bottom()), bottom = box.y, left = static_cast<int>(box.right()), right = box.x;
                const auto b = v.block.bounds;
                for (int y = box.y; y < box.bottom(); ++y)
                    for (int x = box.x; x < box.right(); ++x)
                        if ((v.bitmap.pixels[static_cast<std::size_t>(y - b.y) * b.width + (x - b.x)] >> 24) >= 32)
                        {
                            top = std::min(top, y);
                            bottom = std::max(bottom, y + 1);
                            left = std::min(left, x);
                            right = std::max(right, x + 1);
                        }
                return SourceBox{left, top, std::max(0, right - left), std::max(0, bottom - top)};
            };
            SourceWord p1{{20, 60, 70, 32}, L"SO", 0x101010, 0xf5f5f5, true};
            p1.has_quad = true; p1.quad = {0, 0, 70, 0, 70, 32, 0, 32}; p1.origin = 1;
            SourceWord p2{{360, 60, 120, 32}, L"WILL", 0x101010, 0xf5f5f5, true};
            p2.drawing = SourceWord::Drawing::tilted; // Slight hand-lettered tilt (<= 5 px) still informs row scale.
            p2.has_quad = true; p2.quad = {0, 2.5f, 120, 0, 120, 30, 0, 32}; p2.origin = 2;
            SourceWord approx_mid{{105, 42, 240, 64}, L"TESTING", 0x101010, 0xf5f5f5, true};
            approx_mid.drawing = SourceWord::Drawing::approximate; approx_mid.approximate = true; approx_mid.origin = 3;
            SourceLines split_batch{{
                {{0, 0, 600, 240}, {p1, p2}},
                {{0, 0, 600, 240}, {approx_mid}},
            }};
            split_batch.validate();
            const auto split_blocks = drawing_blocks(split_batch, reading_blocks(split_batch));
            native::demand(split_blocks.size() == 1, "Split approximate test expected one drawing block.");
            native::BlockVisual split_vis(split_batch, split_blocks[0], native::Appearance::source_colors, true);
            split_vis.rasterize(font);
            const auto p1_ink = ink_bounds(split_vis, p1.box);
            const auto mid_ink = ink_bounds(split_vis, approx_mid.box);
            native::demand(mid_ink.height >= p1_ink.height - 4 && mid_ink.height <= p1_ink.height + 4 &&
                               std::abs(mid_ink.bottom() - p1_ink.bottom()) <= 3,
                           "Split-line approximate word did not adopt its row height and baseline.");

            // 2) Short punctuation ("...") next to a single fitted neighbour adopts
            //    the neighbour's scale and baseline instead of stretching to box height.
            SourceWord lead{{20, 50, 120, 16}, L"Something", 0xf0f0f0, 0x101010, true};
            lead.has_quad = true; lead.quad = {0, 0, 120, 0, 120, 16, 0, 16}; lead.origin = 10;
            SourceWord dots{{146, 46, 18, 22}, L"...", 0xf0f0f0, 0x101010, true};
            dots.drawing = SourceWord::Drawing::approximate; dots.approximate = true; dots.origin = 11;
            SourceLines punct_batch{{{{0, 0, 400, 120}, {lead, dots}}}};
            punct_batch.validate();
            const auto punct_blocks = drawing_blocks(punct_batch, reading_blocks(punct_batch));
            native::BlockVisual punct_vis(punct_batch, punct_blocks[0], native::Appearance::source_colors, true);
            punct_vis.rasterize(font);
            const auto dots_ink = ink_bounds(punct_vis, dots.box);
            native::demand(dots_ink.height > 0 && dots_ink.height <= 8,
                           "Approximate ellipsis stretched vertically instead of keeping row scale.");

            // 3) Whole-row approximate word surrounded by uniform fitted rows adopts
            //    the block scale centered in its box, while a genuinely wide large
            //    heading is NOT shrunk.
            SourceWord r1a{{40, 20, 80, 28}, L"from", 0x101010, 0xffffff, true};
            r1a.has_quad = true; r1a.quad = {0, 0, 80, 0, 80, 28, 0, 28}; r1a.origin = 20;
            SourceWord r1b{{140, 20, 100, 36}, L"being", 0x101010, 0xffffff, true};
            r1b.has_quad = true; r1b.quad = {0, 0, 100, 0, 100, 36, 0, 36}; r1b.origin = 21;
            SourceWord r1c{{260, 20, 95, 36}, L"ready", 0x101010, 0xffffff, true};
            r1c.has_quad = true; r1c.quad = {0, 0, 95, 0, 95, 36, 0, 36}; r1c.origin = 22;
            SourceWord whole_row{{40, 66, 250, 56}, L"samplecompany", 0x101010, 0xffffff, true};
            whole_row.drawing = SourceWord::Drawing::approximate; whole_row.approximate = true; whole_row.origin = 23;
            SourceLines block_batch{{
                {{0, 0, 600, 240}, {r1a, r1b, r1c}},
                {{0, 0, 600, 240}, {whole_row}},
            }};
            block_batch.validate();
            const auto b_blocks = drawing_blocks(block_batch, reading_blocks(block_batch));
            native::BlockVisual b_vis(block_batch, b_blocks[0], native::Appearance::source_colors, true);
            b_vis.rasterize(font);
            const auto whole_ink = ink_bounds(b_vis, whole_row.box);
            native::demand(whole_ink.height >= 28 && whole_ink.height <= 42,
                           "Whole-row approximate word did not adopt its block's uniform row scale.");

            // Genuine wide heading above smaller body rows keeps its heading height.
            SourceWord head{{40, 10, 480, 60}, L"HEADING", 0x101010, 0xffffff, true};
            head.drawing = SourceWord::Drawing::approximate; head.approximate = true; head.origin = 30;
            SourceWord b1{{40, 86, 80, 22}, L"small", 0x101010, 0xffffff, true};
            b1.has_quad = true; b1.quad = {0, 0, 80, 0, 80, 22, 0, 22}; b1.origin = 31;
            SourceWord b2{{130, 86, 80, 22}, L"body", 0x101010, 0xffffff, true};
            b2.has_quad = true; b2.quad = {0, 0, 80, 0, 80, 22, 0, 22}; b2.origin = 32;
            SourceWord b3{{220, 86, 80, 22}, L"text", 0x101010, 0xffffff, true};
            b3.has_quad = true; b3.quad = {0, 0, 80, 0, 80, 22, 0, 22}; b3.origin = 33;
            SourceLines head_batch{{
                {{0, 0, 600, 240}, {head}},
                {{0, 0, 600, 240}, {b1, b2, b3}},
            }};
            head_batch.validate();
            const auto h_blocks = drawing_blocks(head_batch, reading_blocks(head_batch));
            native::BlockVisual h_vis(head_batch, h_blocks[0], native::Appearance::source_colors, true);
            h_vis.rasterize(font);
            const auto head_ink = ink_bounds(h_vis, head.box);
            native::demand(head_ink.height >= 50,
                           "Genuinely large wide approximate heading was shrunk to body row size.");
        }
        {
            // Round 8 (Neon, 2/3): duplicate approximate words (displaced over fitted
            // word, squashed sliver touching fitted word, and 0-px clipped 1-char
            // duplicate) are excluded from drawing_blocks while reading_blocks stays
            // intact and real approximate neighbours still draw.
            const SourceBox mon{0, 0, 1200, 800};
            SourceWord fitted_will{{784, 294, 168, 45}, L"RTASK", 0x101010, 0xf5f5f5, true};
            fitted_will.has_quad = true; fitted_will.quad = {0, 0, 168, 0, 168, 45, 0, 45}; fitted_will.origin = 1;
            SourceWord dup_will{{824, 259, 127, 35}, L"TASK", 0x101010, 0xf5f5f5, true};
            dup_will.drawing = SourceWord::Drawing::approximate_separate; dup_will.approximate = true; dup_will.displaced = true;
            dup_will.reading_box = {824, 295, 127, 43}; dup_will.origin = 2;
            SourceWord real_approx{{386, 275, 398, 70}, L"DEVELOPMENT", 0x101010, 0xf5f5f5, true};
            real_approx.drawing = SourceWord::Drawing::approximate; real_approx.approximate = true; real_approx.origin = 3;
            SourceWord fitted_went{{473, 387, 102, 28}, L"beta", 0xffffff, 0x202020, true};
            fitted_went.has_quad = true; fitted_went.quad = {0, 0, 102, 0, 102, 28, 0, 28}; fitted_went.origin = 4;
            SourceWord dup_sliver{{460, 376, 111, 11}, L"Alphabeta", 0x101010, 0xf0f0f0, true};
            dup_sliver.drawing = SourceWord::Drawing::approximate; dup_sliver.approximate = true; dup_sliver.origin = 5;
            SourceWord single_i{{291, 580, 9, 27}, L"I", 0xffffff, 0x101010, true};
            single_i.drawing = SourceWord::Drawing::approximate; single_i.approximate = true; single_i.origin = 6;
            SourceWord dup_i{{300, 585, 7, 17}, L"I", 0xffffff, 0x101010, true};
            dup_i.drawing = SourceWord::Drawing::approximate; dup_i.approximate = true; dup_i.origin = 7;
            // Non-duplicate displaced word whose source box lies under a huge unrelated
            // tilted word (e.g. body text crossing a large graphic) must STILL draw.
            SourceWord huge_tilted{{40, 200, 320, 120}, L"WATERMARK", 0x404040, 0xffffff, true};
            huge_tilted.drawing = SourceWord::Drawing::tilted; huge_tilted.has_quad = true;
            huge_tilted.quad = {0, 20, 320, 0, 320, 100, 0, 120}; huge_tilted.origin = 8;
            SourceWord distinct_displaced{{120, 322, 60, 14}, L"caption", 0x101010, 0xffffff, true};
            distinct_displaced.drawing = SourceWord::Drawing::approximate_separate;
            distinct_displaced.approximate = true; distinct_displaced.displaced = true;
            distinct_displaced.reading_box = {120, 304, 60, 14}; distinct_displaced.origin = 9;
            // Displaced duplicate with a 1-char OCR typo over the same ink IS suppressed.
            SourceWord fitted_sample{{175, 485, 145, 31}, L"Sample", 0xffffff, 0x202020, true};
            fitted_sample.has_quad = true; fitted_sample.quad = {0, 0, 145, 0, 145, 31, 0, 31}; fitted_sample.origin = 10;
            SourceWord dup_typo{{190, 469, 129, 16}, L"lample", 0xffffff, 0x202020, true};
            dup_typo.drawing = SourceWord::Drawing::approximate_separate; dup_typo.approximate = true; dup_typo.displaced = true;
            dup_typo.reading_box = {190, 485, 129, 16}; dup_typo.origin = 11;

            SourceLines dup_batch{{
                {mon, {fitted_will}},
                {mon, {dup_will}},
                {mon, {real_approx}},
                {mon, {fitted_went}},
                {mon, {dup_sliver}},
                {mon, {single_i}},
                {mon, {dup_i}},
                {mon, {huge_tilted}},
                {mon, {distinct_displaced}},
                {mon, {fitted_sample}},
                {mon, {dup_typo}},
            }};
            dup_batch.validate();
            const auto r_blocks = reading_blocks(dup_batch);
            std::size_t reading_words{};
            for (const auto &rb : r_blocks)
                for (const auto li : rb.lines)
                    reading_words += dup_batch.lines[li].words.size();
            native::demand(reading_words == 11, "Duplicate drawing suppression must leave reading_blocks intact.");
            const auto d_blocks = drawing_blocks(dup_batch, r_blocks);
            std::vector<std::size_t> drawn_lines;
            for (const auto &db : d_blocks)
                drawn_lines.insert(drawn_lines.end(), db.lines.begin(), db.lines.end());
            std::sort(drawn_lines.begin(), drawn_lines.end());
            const std::vector<std::size_t> expected_drawn{0, 2, 3, 5, 7, 8, 9}; // keeps distinct_displaced, drops dup_typo!
            native::demand(drawn_lines == expected_drawn,
                           "Duplicate approximate lines were not excluded from drawing_blocks or real words were lost.");
        }
        {
            // Round 9 (Neon): the coverage curve raises partly covered stroke pixels and
            // keeps the faint fringe, so the drawn footprint never grows.
            const auto strong = native::ink_contrast_curve(3.0), mild = native::ink_contrast_curve(1.5),
                       none = native::ink_contrast_curve(1.0);
            for (unsigned a = 0; a < 256; ++a)
            {
                native::demand(none[a] == a, "A curve of strength 1 changed coverage.");
                native::demand(strong[a] >= mild[a] && mild[a] >= a && (a == 0 || strong[a] >= strong[a - 1]),
                               "The coverage curve is not monotonic or lowers coverage.");
                native::demand(a > native::ink_contrast_floor || (strong[a] == a && mild[a] == a),
                               "The coverage curve changed the faint fringe.");
            }
            native::demand(strong[255] == 255 && strong[128] >= 200 && mild[128] > 128 && mild[128] < strong[128],
                           "The coverage curve does not strengthen half covered pixels.");
            const auto &white_curve = native::ink_contrast().light[native::ink_contrast_light_steps];
            const auto &grey_curve = native::ink_contrast().light[0];
            native::demand(native::ink_contrast_for(0xe7e9ea, 0x15181c) == white_curve.data() &&
                               native::ink_contrast_for(0x101010, 0xf5f5f5) == native::ink_contrast().dark.data() &&
                               !native::ink_contrast_for(0x808080, 0x8a8a8a),
                           "The coverage curve does not follow the measured ink and paper.");
            // Round 10 (Neon's line, built by Opus): the light curve follows the ink's
            // brightness: near-white ink takes the full strength, mid-grey ink (a post
            // header's handle) the grey strength, and the strength never falls as the
            // ink gets lighter.
            native::demand(white_curve == native::ink_contrast_curve(native::ink_contrast_light) &&
                               grey_curve == native::ink_contrast_curve(native::ink_contrast_light_grey) &&
                               native::ink_contrast_for(0x71767b, 0x000000) == grey_curve.data() &&
                               native::ink_contrast_for(0x71767b, 0x15181c) == grey_curve.data() &&
                               native::ink_contrast_for(0xffffff, 0x000000) == white_curve.data(),
                           "Light ink does not take the curve of its brightness.");
            for (int luma = 0; luma < 255; ++luma)
                native::demand(native::ink_contrast_light_step(luma) <= native::ink_contrast_light_step(luma + 1) &&
                                   native::ink_contrast_light_step(luma) <= native::ink_contrast_light_steps,
                               "The light curve strength falls as the ink gets lighter.");
            for (unsigned a = 0; a < 256; ++a)
                native::demand(grey_curve[a] <= white_curve[a] && grey_curve[a] >= a,
                               "The grey curve is stronger than the white one or lowers coverage.");
            native::demand(native::ink_contrast_for(0xaaaaaa, 0x0f0f0f) != grey_curve.data() &&
                               native::ink_contrast_for(0xaaaaaa, 0x0f0f0f) != white_curve.data(),
                           "Light grey ink does not take a curve between grey and white.");
            // Light letters on dark paper: same glyphs with and without measured colours.
            const SourceBox mon{0, 0, 800, 200};
            SourceWord light{{20, 20, 140, 34}, L"blocking", 0xe7e9ea, 0x15181c, true};
            light.has_quad = true; light.quad = {0, 0, 140, 0, 140, 34, 0, 34}; light.origin = 1;
            auto plain = light;
            plain.has_colors = false;
            SourceLines measured_batch{{{mon, {light}}}}, plain_batch{{{mon, {plain}}}};
            measured_batch.validate();
            plain_batch.validate();
            const auto m_blocks = drawing_blocks(measured_batch, reading_blocks(measured_batch));
            const auto p_blocks = drawing_blocks(plain_batch, reading_blocks(plain_batch));
            native::BlockVisual m_vis(measured_batch, m_blocks[0], native::Appearance::source_colors, true);
            native::BlockVisual p_vis(plain_batch, p_blocks[0], native::Appearance::source_colors, true);
            m_vis.rasterize(font);
            p_vis.rasterize(font);
            native::demand(m_vis.block.bounds.width == p_vis.block.bounds.width &&
                               m_vis.block.bounds.height == p_vis.block.bounds.height,
                           "Measured colours changed the drawing allocation.");
            std::uint64_t raised{}, partial{};
            for (std::size_t i = 0; i < static_cast<std::size_t>(m_vis.block.bounds.width) * m_vis.block.bounds.height; ++i)
            {
                const auto drawn = m_vis.bitmap.pixels[i] >> 24, reference = p_vis.bitmap.pixels[i] >> 24;
                native::demand(drawn >= reference && (reference > native::ink_contrast_floor || drawn == reference) &&
                                   (reference <= native::ink_contrast_floor || drawn > native::ink_contrast_floor),
                               "Light letters were drawn outside their footprint or lost coverage.");
                raised += drawn - reference;
                partial += reference > native::ink_contrast_floor && reference < 255;
            }
            native::demand(partial > 0 && raised > partial * 20, "Light letters on dark paper were not strengthened.");
        }
        {
            // Round 9 (Neon): a fitted word whose first letter is its neighbour's last
            // letter read again, with the rest recognized on its own and read once,
            // is drawn without that letter (image 1: a thin extra letter between
            // two words). Reading and the word itself are unchanged.
            const SourceBox mon{0, 0, 1200, 800};
            SourceWord neighbour{{386, 275, 398, 70}, L"TEACHER", 0x101010, 0xf5f5f5, true};
            neighbour.drawing = SourceWord::Drawing::approximate; neighbour.approximate = true; neighbour.origin = 1;
            neighbour.reading_box = {386, 275, 413, 74};
            SourceWord fitted{{784, 294, 168, 45}, L"RWORK", 0x101010, 0xf5f5f5, true};
            fitted.has_quad = true; fitted.quad = {0, 0, 168, 0, 168, 45, 0, 45}; fitted.origin = 2;
            fitted.letters.count = 5;
            const std::array<okuread::LetterBand, 5> bands{{{0, 22, 20, 235}, {60, 110, 20, 235}, {118, 160, 20, 235},
                                                   {168, 205, 20, 235}, {212, 250, 20, 235}}};
            std::copy(bands.begin(), bands.end(), fitted.letters.values);
            SourceWord second{{824, 259, 127, 35}, L"WORK", 0x101010, 0xf5f5f5, true};
            second.drawing = SourceWord::Drawing::approximate_separate; second.approximate = true; second.displaced = true;
            second.reading_box = {824, 295, 127, 43}; second.origin = 3;
            SourceLines batch{{{mon, {neighbour}}, {mon, {fitted}}, {mon, {second}}}};
            batch.validate();
            native::demand(!word_is_drawn(batch, 2, 0), "The second recognition is drawn.");
            const auto trimmed = drawing_trimmed_word(batch, 1, 0);
            native::demand(trimmed && trimmed->text == L"WORK" && trimmed->letters.count == 4 &&
                               trimmed->box.x == fitted.box.x && trimmed->box.width == fitted.box.width &&
                               std::abs(trimmed->quad[0] - 168.f * 41.f / 255.f) < .01f &&
                               std::abs(trimmed->quad[6] - 168.f * 41.f / 255.f) < .01f && trimmed->quad[2] == 168.f &&
                               trimmed->letters.values[0].left > 0 && trimmed->letters.values[3].right > 240,
                           "The borrowed first letter was not left out of the drawing.");
            native::demand(batch.lines[1].words[0].text == L"RWORK", "Trimming changed the source word.");
            const auto trim_blocks = drawing_blocks(batch, reading_blocks(batch));
            bool checked{};
            for (const auto &block : trim_blocks)
            {
                if (std::find(block.lines.begin(), block.lines.end(), std::size_t{1}) == block.lines.end())
                    continue;
                native::BlockVisual vis(batch, block, native::Appearance::source_colors, true);
                vis.rasterize(font);
                const auto vb = vis.block.bounds;
                unsigned left_ink{}, rest_ink{};
                for (int y = fitted.box.y; y < fitted.box.bottom(); ++y)
                    for (int x = fitted.box.x; x < fitted.box.right(); ++x)
                    {
                        const auto alpha = vis.bitmap.pixels[static_cast<std::size_t>(y - vb.y) * vb.width + (x - vb.x)] >> 24;
                        (x < fitted.box.x + 26 ? left_ink : rest_ink) += alpha >= 32;
                    }
                native::demand(left_ink == 0 && rest_ink > 200, "The drawing kept the borrowed letter.");
                checked = true;
            }
            native::demand(checked, "The fitted word was not drawn.");
            // Negative controls: no second recognition, a neighbour that does not end
            // with the letter, a word without letter bands.
            SourceLines alone{{{mon, {neighbour}}, {mon, {fitted}}}};
            native::demand(!drawing_trimmed_word(alone, 1, 0), "A word was trimmed without a second recognition.");
            auto other = neighbour;
            other.text = L"TEACHES";
            SourceLines unrelated{{{mon, {other}}, {mon, {fitted}}, {mon, {second}}}};
            native::demand(!drawing_trimmed_word(unrelated, 1, 0), "A word was trimmed beside an unrelated neighbour.");
            auto unbanded = fitted;
            unbanded.letters = {};
            SourceLines no_bands{{{mon, {neighbour}}, {mon, {unbanded}}, {mon, {second}}}};
            native::demand(!drawing_trimmed_word(no_bands, 1, 0), "A word without letter bands was trimmed.");
        }
        DeleteObject(font);
        font = nullptr;
        std::printf("{\"event\":\"native_block_visual\",\"passed\":true,\"words\":4,\"lines\":2,\"transparent_pixels\":"
                    "%u,\"rasterizations\":%u,\"windows_created\":false,\"generated_only\":true}\n",
                    clear, visual.rasterizations);
        return 0;
    }
    catch (const std::exception &failure)
    {
        std::fprintf(stderr, "{\"event\":\"native_block_visual_failure\",\"message_bytes\":%zu}\n%s\n",
                     std::strlen(failure.what()), failure.what());
        native::report_failure();
        if (font)
            DeleteObject(font);
        return 1;
    }
    catch (...)
    {
        native::report_failure();
        if (font)
            DeleteObject(font);
        return 1;
    }
}
