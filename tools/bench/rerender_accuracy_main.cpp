// Standalone numeric comparison of the native overlay bitmaps, before any
// HWND, capture, toolbar clipping or display compositor is involved.
#include "accuracy_pipe.hpp"
#ifdef OKUREAD_BENCH_OCR
#include "accuracy_ocr.hpp"
#endif
#include "block_visual.hpp"
#include "rerender_fit.hpp"
#include <climits>
#include <format>
#include <string_view>

namespace
{
using namespace okuread::bench;
using namespace okuread::reading_fixture;
namespace fit = okuread::rerender_fit;
constexpr Size input_magic = 0x3149524f;  // ORI1
constexpr Size layout_magic = 0x314c524f; // ORL1
constexpr Size output_magic = 0x3346524f; // ORF3
using Plane = std::vector<std::uint32_t>;

// Renderer-only controls. These words come from the independent fixture
// layout. This path is never used for an OCR result, even an empty one.
SourceLines read_layout(const Image &input)
{
    const SourceBox monitor{0, 0, static_cast<int>(input.width), static_cast<int>(input.height)};
    SourceLines batch;
    const auto lines = read_value<Size>();
    if (lines > maximum_source_lines) throw std::runtime_error("Invalid layout");
    unsigned total{};
    for (Size i = 0; i < lines; ++i)
    {
        SourceLine row{monitor, {}};
        const auto count = read_value<Size>();
        if (!count || count > 32 || total + count > maximum_source_batch_words)
            throw std::runtime_error("Invalid word count");
        for (Size j = 0; j < count; ++j)
        {
            SourceWord word;
            word.box = read_value<SourceBox>();
            const auto [ink, paper, weight, flat, units] = read_value<std::array<Size, 5>>();
            if (!units || units > 2048 || weight > 3 || flat > 1)
                throw std::runtime_error("Invalid word style");
            word.text.resize(units);
            read_pipe(word.text.data(), units * 2);
            word.origin = total++;
            word.foreground = ink;
            word.background = paper;
            word.weight_tier = static_cast<std::uint8_t>(weight);
            word.has_colors = true;
            word.flat_paper = flat != 0;
            const auto w = static_cast<float>(word.box.width), h = static_cast<float>(word.box.height);
            word.has_quad = true;
            word.quad = {0, 0, w, 0, w, h, 0, h};
            row.words.push_back(std::move(word));
        }
        batch.lines.push_back(std::move(row));
    }
    if (!batch.lines.empty()) batch.validate();
    return batch;
}

struct Renderer
{
    native::GlyphFontSet fonts{native::create_glyph_font_set(-32)};
    native::RasterPool pool{2};
    native::RasterWorkspace scratch;
    ~Renderer() { native::destroy_glyph_font_set(fonts); }

    void draw(const SourceLines &source, int width, int height, Plane &ink, Plane &covered,
              unsigned &planned, unsigned &filled, Size repeats, std::vector<Latency> &timings)
    {
        if (source.lines.empty()) return;
        native::demand(!fonts.empty(), "Native fonts unavailable");
        const auto groups = drawing_blocks(source, reading_blocks(source));
        native::BlockVisuals visuals;
        for (const auto &block : groups)
        {
            visuals.push_back(std::make_unique<native::BlockVisual>(source, block, native::Appearance::source_colors, true));
            for (auto line : block.lines)
                for (std::size_t i = 0; i < source.lines[line].words.size(); ++i)
                    planned += word_is_drawn(source, line, i);
        }
        // Null planes make present() memory-only. Repaint the same decoded
        // words as Settings does, so both passes share identical OCR.
        const auto paint = [&](native::PaperCover mode, Plane &out) {
            for (const auto &v : visuals) v->cover = mode;
            const auto start = Clock::now();
            native::rasterize_visuals(visuals, fonts.fonts[0], &pool, false, scratch, {}, &fonts);
            for (const auto &v : visuals)
            {
                const auto b = v->block.bounds;
                fit::compose_over(out, width, height, v->bitmap.pixels, b.x, b.y, b.width, b.height);
            }
            return elapsed_ns(start);
        };
        paint(native::PaperCover::none, ink);
        paint(native::PaperCover::ink, covered);
        for (const auto &v : visuals) filled += v->covered_words.load();
        // Keep the scored planes untouched. Reuse the same prepared layout,
        // excluding allocation, clearing the destination and scoring.
        if (repeats && planned)
        {
            Plane scratch_plane(ink.size());
            for (Size n = 0; n < repeats; ++n)
            {
                auto &times = timings.emplace_back();
                std::fill(scratch_plane.begin(), scratch_plane.end(), 0U);
                times[0] = paint(native::PaperCover::none, scratch_plane);
                std::fill(scratch_plane.begin(), scratch_plane.end(), 0U);
                times[1] = paint(native::PaperCover::ink, scratch_plane);
            }
        }
    }
};

struct Bounds
{
    int left{INT_MAX}, top{INT_MAX}, right{-1}, bottom{-1};
    void include(int x, int y)
    {
        left = std::min(left, x);
        right = std::max(right, x);
        top = std::min(top, y);
        bottom = std::max(bottom, y);
    }
};

struct Placement
{
    unsigned source_strokes{}, drawn_strokes{}, source_near{}, drawn_near{};
    unsigned seen{}, colour_samples{}, missing_gaps{}, closed_gaps{}, gap_error{};
    double centre_error{}, width_error{}, height_error{}, colour_error{};

    // A one-pixel neighbourhood tolerates common differences in font hinting.
    // Measure both directions: thickening every stroke should hurt precision.
    void proximity(const fit::Reference &reference, const Plane &ink)
    {
        const int w = reference.width, h = reference.height;
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x)
            {
                const int i = y * w + x;
                const bool source = reference.ink(i) >= 128, drawn = (ink[i] >> 24) >= 128;
                if (!source && !drawn) continue;
                source_strokes += source;
                drawn_strokes += drawn;
                bool nearby = source && drawn;
                for (int row = std::max(0, y - 1); !nearby && row <= std::min(h - 1, y + 1); ++row)
                    for (int col = std::max(0, x - 1); !nearby && col <= std::min(w - 1, x + 1); ++col)
                    {
                        const int j = row * w + col;
                        nearby = source ? (ink[j] >> 24) >= 128 : reference.ink(j) >= 128;
                    }
                source_near += source && nearby;
                drawn_near += drawn && nearby;
            }
    }

    void region(const fit::Reference &reference, const std::uint8_t *pixels, const Plane &ink, SourceBox b)
    {
        Bounds target, drawn;
        bool hit{};
        for (int y = b.y; y < b.bottom(); ++y)
            for (int x = b.x; x < b.right(); ++x)
            {
                const auto i = static_cast<std::size_t>(y) * reference.width + x;
                const bool here = reference.ink(i) >= 128, there = (ink[i] >> 24) >= 128;
                if (here) target.include(x, y);
                if (there) drawn.include(x, y);
                hit |= here && there;
            }
        if (target.right < 0) throw std::runtime_error("Empty target");
        if (!hit) return;
        ++seen;
        centre_error += .5 * std::hypot(target.left + target.right - drawn.left - drawn.right,
                                        target.top + target.bottom - drawn.top - drawn.bottom);
        width_error += std::abs((target.right - target.left) - (drawn.right - drawn.left));
        height_error += std::abs((target.bottom - target.top) - (drawn.bottom - drawn.top));
        const auto s = fit::rectangle_sums(reference, pixels, ink, b.x, b.y, b.width, b.height);
        if (s.source_pixels >= 4 && s.drawn_pixels >= 4)
        {
            ++colour_samples;
            for (unsigned c = 0; c < 3; ++c)
                colour_error += std::abs(s.source_rgb[c] / static_cast<double>(s.source_pixels) -
                                         s.drawn_rgb[c] / static_cast<double>(s.drawn_pixels)) / 3;
        }
    }

    void gap(const fit::Reference &reference, const Plane &ink, int x, int top, int bottom)
    {
        const int width = reference.width;
        if (x < 0 || x >= width || top < 0 || bottom <= top || bottom > reference.height)
            throw std::runtime_error("Invalid separator");
        const int expected = fit::word_gap(width, x, top, bottom, [&](int col, int row) {
            return reference.ink(static_cast<std::size_t>(row) * width + col);
        });
        const int actual = fit::word_gap(width, x, top, bottom, [&](int col, int row) {
            return ink[static_cast<std::size_t>(row) * width + col] >> 24;
        });
        if (expected <= 0) throw std::runtime_error("Missing reference separator");
        if (actual < 0) ++missing_gaps;
        else
        {
            closed_gaps += actual == 0;
            gap_error += static_cast<unsigned>(std::abs(actual - expected));
        }
    }
};

void measure(Renderer &renderer, Size index, const Image &input, const SourceLines &source, Size repeats)
{
    const int width = static_cast<int>(input.width), height = static_cast<int>(input.height);
    const Size pixels = input.width * input.height;
    Plane ink(pixels), covered(pixels);
    unsigned planned{}, filled{};
    std::vector<Latency> timings;
    renderer.draw(source, width, height, ink, covered, planned, filled, repeats, timings);

    // Read the scoring reference only AFTER both passes. Every pixel is
    // labelled, including whitespace, decorations and negative controls.
    std::vector<std::uint8_t> mask(pixels);
    read_pipe(mask.data(), pixels);
    fit::Reference reference{width, height, std::vector<std::uint8_t>(input.pixels.size(), 255)};
    for (Size i = 0; i < pixels; ++i)
    {
        reference.bgra[4 * i] = 1;
        reference.bgra[4 * i + 2] = mask[i];
    }
    const auto sums = fit::image_sums(reference, input.pixels.data(), covered, &ink).regions[1];
    const auto [regions, gaps] = read_value<std::array<Size, 2>>();
    if (regions > maximum_source_batch_words || gaps > maximum_source_batch_words)
        throw std::runtime_error("Too many labels");
    Placement p;
    p.proximity(reference, ink);
    std::uint64_t remaining = pixels;
    for (Size i = 0; i < regions; ++i)
    {
        const auto b = read_value<SourceBox>();
        const auto area = static_cast<std::uint64_t>(b.width) * b.height;
        if (b.width <= 0 || b.height <= 0 || b.x < 0 || b.y < 0 ||
            b.x > width - b.width || b.y > height - b.height || area > remaining)
            throw std::runtime_error("Invalid reference box");
        remaining -= area;
        p.region(reference, input.pixels.data(), ink, b);
    }
    for (Size i = 0; i < gaps; ++i)
    {
        const auto [x, top, bottom] = read_value<std::array<int, 3>>();
        p.gap(reference, ink, x, top, bottom);
    }
    std::string row = "{";
    const auto field = [&](const char *name, auto value) {
        row += std::format("\"{}\":{},", name, value);
    };
    field("index", index);
    field("planned", planned);
    field("covered_words", filled);
    field("source", sums.source);
    field("drawn", sums.drawn);
    field("intersection", sums.intersection);
    field("union", sums.union_);
    field("spill", sums.spill);
    field("uncovered_on", sums.uncovered);
    field("repainted_paper", sums.fill_paper);
    field("seams", sums.seam_edges);
    field("visible_seams", sums.seam_visible);
    field("source_strokes", p.source_strokes);
    field("drawn_strokes", p.drawn_strokes);
    field("source_near", p.source_near);
    field("drawn_near", p.drawn_near);
    field("regions", regions);
    field("seen", p.seen);
    field("centre_error", p.centre_error);
    field("width_error", p.width_error);
    field("height_error", p.height_error);
    field("colour_samples", p.colour_samples);
    field("colour_error", p.colour_error);
    field("gaps", gaps);
    field("missing_gaps", p.missing_gaps);
    field("closed_gaps", p.closed_gaps);
    field("gap_error", p.gap_error);
    row += "\"paint_ns\":[";
    for (const auto &[off, on] : timings)
        row += std::format("[{},{}],", off, on);
    if (!timings.empty()) row.pop_back();
    row += "]}\n";
    write_pipe(row.data(), static_cast<DWORD>(row.size()));
}
} // namespace

int main(int argc, char **argv)
{
    if (!pipe_only() || argc < 2) return 2;
    unsigned stage = 10;
    try
    {
        Renderer renderer;
        native::prepare_glyph_font_set(renderer.fonts);
        if (argc == 3 && std::string_view(argv[1]) == "known")
        {
            Size repeats{};
            if (!parse_repeats(argv[2], repeats)) return 2;
            const auto count = read_count(layout_magic);
            const std::array<Size, 2> header{output_magic, count};
            write_pipe(header.data(), sizeof(header));
            std::uint64_t remaining = 128ULL * 1024 * 1024;
            for (Size i = 0; i < count; ++i)
            {
                stage = 20 + i;
                const auto input = read_image(remaining);
                measure(renderer, i, input, read_layout(input), repeats);
            }
            return 0;
        }
#ifdef OKUREAD_BENCH_OCR
        return run_ocr(argc, argv, input_magic, output_magic, [&](Size index, const Image &input, const Snapshot &result, Size repeats) {
            measure(renderer, index, input, result.update.source, repeats);
        });
#else
        return 2;
#endif
    }
    catch (...)
    {
        return static_cast<int>(stage);
    }
}
