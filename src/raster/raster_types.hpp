#pragma once
// Shared raster data types, scratch workspaces, and per-pixel inline helpers.
// DIBs contain application-generated glyphs only, never capture frames.
#include "source_line.hpp"
#include "native_diagnostics.hpp"
#include "display_registration.hpp"
#include <windows.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#ifndef OKUREAD_RASTER_LINE_REUSE
#define OKUREAD_RASTER_LINE_REUSE 1
#endif
#ifndef OKUREAD_GLYPH_HEIGHT_STEPS
#define OKUREAD_GLYPH_HEIGHT_STEPS 8
#endif
#ifndef OKUREAD_GLYPH_WIDTH_STEPS
#define OKUREAD_GLYPH_WIDTH_STEPS 6
#endif
#ifndef OKUREAD_GLYPH_PLANE_SLACK
#define OKUREAD_GLYPH_PLANE_SLACK .25
#endif

namespace okuread::reading_fixture::native
{
// Words and lines the raster left undrawn since the counters were last
// cleared. Raster workers add to them; the publishing thread reads them.
inline std::atomic<unsigned> undrawn_words{}, inkless_lines{};
inline void demand(bool condition, const char *reason,
                   std::source_location where = std::source_location::current())
{
    if (!condition)
    {
        checked_failure(where);
        throw std::runtime_error(reason);
    }
}
// A baseline origin is stable when GDI realizes a font at the target scale.
// TA_TOP introduces a second, independently rounded ascent at draw time.
struct BaselineAlignment
{
    HDC dc;
    UINT previous;
    explicit BaselineAlignment(HDC target) : dc(target), previous(SetTextAlign(dc, TA_LEFT | TA_BASELINE))
    {
        demand(previous != GDI_ERROR, "Native glyph alignment failed.");
    }
    ~BaselineAlignment() { SetTextAlign(dc, previous); }
    BaselineAlignment(const BaselineAlignment&) = delete;
    BaselineAlignment& operator=(const BaselineAlignment&) = delete;
};
inline std::wstring label(const SourceLine &source)
{
    auto text = source.text();
    std::replace(text.begin(), text.end(), L'\t', L' ');
    return text;
}

// GDI draws application-generated glyphs only. The DIB never contains a
// captured screen image. Cache it for input-mode changes; do not rasterize on
// every Toggle or UIA query.
struct Bitmap
{
    HDC dc{};
    HBITMAP bitmap{};
    HGDIOBJ previous{};
    unsigned *pixels{};
    int width{}, height{};
    explicit Bitmap(SourceBox box) : width(box.width), height(box.height)
    {
        BITMAPINFO info{};
        info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        info.bmiHeader.biWidth = width;
        info.bmiHeader.biHeight = -height;
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        info.bmiHeader.biCompression = BI_RGB;
        dc = CreateCompatibleDC(nullptr);
        void *raw{};
        bitmap = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &raw, nullptr, 0);
        if (!dc || !bitmap)
        {
            if (bitmap)
                DeleteObject(bitmap);
            if (dc)
                DeleteDC(dc);
            bitmap = nullptr;
            dc = nullptr;
            throw std::runtime_error("Native batch bitmap allocation failed.");
        }
        previous = SelectObject(dc, bitmap);
        pixels = static_cast<unsigned *>(raw);
    }
    ~Bitmap()
    {
        if (dc && previous)
            SelectObject(dc, previous);
        if (bitmap)
            DeleteObject(bitmap);
        if (dc)
            DeleteDC(dc);
    }
    void publish(HWND window, SourceBox box)
    {
        POINT target{box.x, box.y}, zero{};
        SIZE size{box.width, box.height};
        BLENDFUNCTION blend{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
        demand(UpdateLayeredWindow(window, nullptr, &target, &size, dc, &zero, 0, &blend, ULW_ALPHA) != FALSE,
               "Native batch layered publication failed.");
    }
};
enum class Appearance
{
    diagnostic_outline,
    source_colors,
    high_contrast
};
// Decision 0026, an opt-in setting: cover the original letters so they no longer
// show beside the new ones. ink (what the setting does): paint only the original
// letter pixels of the word's seeded ink mask with the background measured around
// them, then the new letters; a word without a mask gets its whole box in the
// paper colour when the paper around it was measured flat. flat: that whole-box
// fill alone (the round 7 option; the scorer's comparison column only).
enum class PaperCover : unsigned char
{
    none,
    flat,
    ink
};
// Colors are read once by the publishing thread. Raster workers never touch
// USER; every line of one publication uses one palette.
struct RasterPalette
{
    COLORREF window{}, window_text{};
    static RasterPalette current() { return {GetSysColor(COLOR_WINDOW), GetSysColor(COLOR_WINDOWTEXT)}; }
    bool operator==(const RasterPalette &) const = default;
};
// Numeric raster sub-spans, summed over every raster thread of a
// publication (CPU time, not wall time). Diagnostics only.
struct RasterProfile
{
    enum Part : unsigned { glyphs, pixels, copy, clear, present, projected, compressed, compose, projected_glyph, count };
    std::array<std::atomic<long long>, count> ticks{};
    static RasterProfile &get() noexcept { static RasterProfile value; return value; }
    static long long now() noexcept { LARGE_INTEGER v{}; QueryPerformanceCounter(&v); return v.QuadPart; }
    void add(Part part, long long began) noexcept { ticks[part].fetch_add(now() - began, std::memory_order_relaxed); }
    void reset() noexcept { for (auto &t : ticks) t.store(0, std::memory_order_relaxed); }
    long long microseconds(Part part) const noexcept
    {
        LARGE_INTEGER f{}; QueryPerformanceFrequency(&f);
        return ticks[part].load(std::memory_order_relaxed) * 1000000 / f.QuadPart;
    }
};

// Outline bounds of Latin text without asking GDI for a path per word.
// Methods implemented in src/raster/glyph_fit.cpp.
struct LatinOutlines
{
    static constexpr wchar_t first = 0x20, last = 0x17f;
    static constexpr unsigned blocks = 3;
    struct Glyph { LONG left{}, top{}, right{}, bottom{}, advance{}; bool ink{}; };
    static constexpr unsigned block_of(wchar_t c) noexcept
    {
        return c >= 0x20 && c <= 0x7e ? 1U : c >= 0xa0 && c <= 0xff && c != 0xad ? 2U : c >= 0x100 && c <= 0x17f ? 3U : 0U;
    }
    bool bounds(std::wstring_view text, LONG &left, LONG &top, LONG &right, LONG &bottom, bool &any,
                unsigned *unmeasured = nullptr) const noexcept;
    void extend(unsigned wanted, HDC dc) const noexcept;
    static bool enabled() noexcept;
    static void prepare(HFONT font) noexcept;
    static const LatinOutlines *of(HFONT font, HDC dc) noexcept;

  private:
    enum : int { unmeasured_block, usable, unusable };
    mutable std::array<Glyph, last - first + 1> glyphs{};
    mutable std::array<std::atomic<int>, blocks> states{};
    LOGFONTW face{};
    static std::mutex &guard() noexcept;
    static bool path(HDC dc, std::wstring_view text, const INT *advances, std::vector<POINT> &points);
    bool same_as_path(HDC dc, std::wstring_view text, std::vector<POINT> &points) const;
    bool measure(unsigned block, HDC dc) const;
};

// One publication (or one raster worker of it) owns this scratch space. Reuse
// only allocation, never glyph content: every use clears its logical rectangle
// and reads nothing outside it, and destroying the workspace releases it. A
// reused DIB may be wider than the logical line; index it by Bitmap::width. A
// wide word followed by a tall word must not multiply the largest dimensions
// into an unbounded allocation. An exception can leave a path, saved state or
// selected font behind in a DC, so failure discards the DCs rather than reusing them.
struct ProjectedColumnScratch
{
    std::vector<int> capacity, mass;
    std::vector<unsigned char> column_state, fringe_alpha, fringe_paper;
    std::size_t bytes() const noexcept
    {
        return (capacity.capacity() + mass.capacity()) * sizeof(int) +
               column_state.capacity() + fringe_alpha.capacity() + fringe_paper.capacity();
    }
};
struct RasterWorkspace
{
    static constexpr std::size_t maximum_pixels = 1048576;
    std::unique_ptr<Bitmap> glyph, line;
    std::vector<unsigned char> coverage, paper, glyph_alpha;
    std::vector<SourceBox> natural_ink;
    std::vector<POINT> points;
    std::vector<BYTE> kinds;
    std::vector<std::uint32_t> row_sums;
    // Per-publication outline bounds by text; the font is checked on use.
    struct Outline { HFONT font{}; LONG left{}, top{}, right{}, bottom{}; };
    static constexpr std::size_t maximum_outlines = 8192;
    std::unordered_map<std::wstring, Outline> outline_bounds;
    std::size_t outline_text_bytes{};
    // Exact transformed word coverage; worker-local and destroyed at job end.
    // No linked scripts enter this cache: their first-use GDI output can vary.
    std::unordered_map<std::wstring, std::vector<unsigned char>> projected_alpha;
    std::size_t projected_bytes{};
    static constexpr std::size_t maximum_projected_bytes = 4U * 1024 * 1024;
    // Off by default (council round 4 review): the key holds each word's exact
    // transform bits, so real pages almost never hit, and a miss pays the key,
    // the lookup and a second copy of the coverage plane.
    // OKUREAD_TEST_WORD_COVERAGE_CACHE=1 enables it for measurement.
    static bool exact_cache_enabled() {
        wchar_t value[2]{};
        return GetEnvironmentVariableW(L"OKUREAD_TEST_WORD_COVERAGE_CACHE",value,2)==1 && value[0]==L'1';
    }
    bool reuse_projected{exact_cache_enabled()};
    bool reuse_outlines{true}; // Identity tests compare against false.
    // Latin words take their outline bounds from LatinOutlines (council
    // round 5). OKUREAD_TEST_OUTLINE_TABLE=0 measures every word by its own
    // path again, as does OKUREAD_TEST_TRANSFORMED_GLYPHS=1.
    bool compose_outlines{LatinOutlines::enabled()};
    static constexpr std::size_t glyph_weight_count = 4;
    static constexpr std::size_t condensed_weight_count = 3;
    static constexpr std::size_t outline_face_count = glyph_weight_count + condensed_weight_count;
    std::array<HFONT, outline_face_count> latin_fonts{};
    std::array<const LatinOutlines *, outline_face_count> latin_tables{};
    // The table of a weight already measured in this workspace, else none
    // (letter placement then keeps the shaped run).
    const LatinOutlines *outlines_known(HFONT f) const noexcept
    {
        for (std::size_t i = 0; i < latin_fonts.size(); ++i)
            if (latin_fonts[i] == f)
                return latin_tables[i];
        return nullptr;
    }
    const LatinOutlines *outlines_for(HFONT f, HDC dc) noexcept
    {
        for (std::size_t i = 0; i < latin_fonts.size(); ++i)
            if (latin_fonts[i] == f)
                return latin_tables[i];
        const auto *found = LatinOutlines::of(f, dc);
        for (std::size_t i = 0; i < latin_fonts.size(); ++i)
            if (!latin_fonts[i])
            {
                latin_fonts[i] = f;
                latin_tables[i] = found;
                return found;
            }
        latin_fonts[0] = f;
        latin_tables[0] = found;
        return found;
    }
    // Draw each projected word at a size from GlyphSizeGrid (council round 4).
    // OKUREAD_TEST_TRANSFORMED_GLYPHS=1 restores the word's own exact scale.
    bool snap_glyph_sizes{[] {
        wchar_t value[2]{};
        return GetEnvironmentVariableW(L"OKUREAD_TEST_TRANSFORMED_GLYPHS", value, 2) != 1 || value[0] != L'1';
    }()};
    // Windows lays a word out a little wider or narrower at one size than at
    // another (advance widths are rounded per size), so ink drawn at a grid
    // size is measured and mapped onto the fitted ink rectangle: 1 maps the
    // horizontal extent, 2 the vertical one as well. A word whose ink cannot
    // be measured or lies far from where its size puts it is drawn again at
    // its own exact scale. 0 scales by the size ratio alone and never draws
    // again. OKUREAD_TEST_GLYPH_INK_FIT=0|1|2 selects it for measurement.
    int fit_glyph_ink{[] {
        wchar_t value[2]{};
        return GetEnvironmentVariableW(L"OKUREAD_TEST_GLYPH_INK_FIT", value, 2) == 1 && value[0] >= L'0' && value[0] <= L'2'
                   ? value[0] - L'0' : 1;
    }()};
    // Diagnostics only: when set, receives the exact and the drawn scale of
    // every projected word, how its ink was placed, and the measured ink
    // width over the width its size ratio predicts (numbers, no text).
    enum class GlyphPlacement : int { exact, fitted, ratio, redrawn_cut, redrawn_far, redrawn_empty, native_pixels };
    struct GlyphScales { float exact_x{}, exact_y{}, drawn_x{}, drawn_y{}; GlyphPlacement placement{}; float width_ratio{}; bool projected{true}; };
    std::vector<GlyphScales> *glyph_scale_log{};
    // Words without a quad can be drawn at grid sizes as well (council round
    // 5): into the glyph plane, then onto their box. Off by default: such
    // words are stretched to their box by any ratio, so they share few
    // sizes; a gain was measured only on first reads of a page near the
    // Windows font cache limit, and resampling softens them on every page.
    // They are drawn straight into the line at their own exact scale.
    // OKUREAD_TEST_PLAIN_GLYPH_GRID=1 enables the grid for measurement and
    // for the owner's comparison.
    bool snap_plain_words{[] {
        wchar_t value[2]{};
        return GetEnvironmentVariableW(L"OKUREAD_TEST_PLAIN_GLYPH_GRID", value, 2) == 1 && value[0] == L'1';
    }()};
    std::vector<std::uint32_t> plain_taps;
    // With snap_plain_words: how the glyph plane of a word without a quad
    // reaches its box. 0 resamples it on both axes so that the ink fills the box. 1
    // copies pixel rows one to one. 2 draws at the grid size just below the
    // box and copies rows and columns one to one, resampling columns only for
    // ink wider than the box: as crisp as drawing straight into the line, and
    // up to one grid step smaller than the box. OKUREAD_TEST_PLAIN_COPY=0|1|2
    // selects it for measurement and for the owner's comparison.
    int plain_copy{[] {
        wchar_t value[2]{};
        return GetEnvironmentVariableW(L"OKUREAD_TEST_PLAIN_COPY", value, 2) == 1 && value[0] >= L'0' && value[0] <= L'2' ? value[0] - L'0' : 0;
    }()};
    bool fill_projected_slack{[] {
        wchar_t value[2]{};
        return GetEnvironmentVariableW(L"OKUREAD_TEST_PROJECTED_COLUMN_FILL", value, 2) != 1 || value[0] != L'0';
    }()};
    ProjectedColumnScratch column_scratch;
    unsigned allocations{};
    // Maximum retained payload on this workspace: DIB pixels and vector
    // capacities. Excludes output bitmaps, job metadata and allocator overhead.
    std::size_t peak_bytes{};
    Bitmap &fit(std::unique_ptr<Bitmap> &slot, int width, int height)
    {
        demand(width > 0 && height > 0 && static_cast<std::uint64_t>(width) * height <= maximum_pixels,
               "Native glyph scratch exceeds its bound.");
        if (!slot || slot->width < width || slot->height < height)
        {
            auto next_width = slot ? std::max(width, slot->width) : width;
            auto next_height = slot ? std::max(height, slot->height) : height;
            if (static_cast<std::uint64_t>(next_width) * next_height > maximum_pixels)
            {
                next_width = width;
                next_height = height;
            }
            slot.reset();
            slot = std::make_unique<Bitmap>(SourceBox{0, 0, next_width, next_height});
            ++allocations;
            note_peak();
        }
        return *slot;
    }
    Bitmap &acquire(int width, int height) { return fit(glyph, width, height); }
    Bitmap &acquire_line(int width, int height)
    {
        if (!OKUREAD_RASTER_LINE_REUSE)
            line.reset();
        return fit(line, width, height);
    }
    void clear_masks(std::size_t pixels)
    {
        coverage.assign(pixels, 0);
        paper.assign(pixels, 0);
        note_peak();
    }
    void note_peak()
    {
        const auto bytes = [](const std::unique_ptr<Bitmap> &bitmap) {
            return bitmap ? static_cast<std::size_t>(bitmap->width) * bitmap->height * 4 : 0;
        };
        peak_bytes = std::max(peak_bytes, bytes(glyph) + bytes(line) + coverage.capacity() + paper.capacity() + glyph_alpha.capacity() +
                             natural_ink.capacity() * sizeof(SourceBox) + points.capacity() * sizeof(POINT) +
                             kinds.capacity() * sizeof(BYTE) + (row_sums.capacity() + plain_taps.capacity())*sizeof(std::uint32_t) +
                             column_scratch.bytes() + projected_bytes + outline_text_bytes +
                             outline_bounds.size() * (sizeof(Outline) + sizeof(std::wstring) + 32));
    }
    void discard() noexcept
    {
        glyph.reset();
        line.reset();
        projected_alpha.clear();
        projected_bytes = 0;
        outline_bounds.clear();
        outline_text_bytes = 0;
    }
};

struct UprightFrame
{
    double left, top, right, bottom;
};

// The coordinates are relative to the approved word box. A skewed quad
// still needs its own perspective transform and cannot vote on a flat row.
inline std::optional<UprightFrame> upright_frame(const SourceWord &word, double tolerance)
{
    if (!word.has_quad)
        return UprightFrame{0, 0, double(word.box.width), double(word.box.height)};
    const auto &q = word.quad;
    if (std::max({std::abs(q[0] - q[6]), std::abs(q[2] - q[4]), std::abs(q[1] - q[3]),
                  std::abs(q[5] - q[7])}) > tolerance)
        return {};
    return UprightFrame{.5 * (q[0] + q[6]), .5 * (q[1] + q[3]), .5 * (q[2] + q[4]), .5 * (q[5] + q[7])};
}

struct RowTypography
{
    double scale{}, baseline{};
    bool has_baseline{true};
};

inline bool row_letter(wchar_t c)
{
    return (c >= L'A' && c <= L'Z') || (c >= L'a' && c <= L'z');
}

inline bool approx_peer_char(wchar_t c) noexcept
{
    return row_letter(c) || (c >= L'0' && c <= L'9') || c == L'\'' || c == L'-' || c == L',' || c == L'.' || c == L':';
}

inline bool approx_peer_text(std::wstring_view text, bool strict_letters) noexcept
{
    if (text.size() < 2)
        return false;
    if (strict_letters)
        return std::all_of(text.begin(), text.end(), row_letter);
    unsigned alnum{};
    for (const wchar_t c : text)
    {
        if (!approx_peer_char(c))
            return false;
        if (row_letter(c) || (c >= L'0' && c <= L'9'))
            ++alnum;
    }
    return alnum >= 2;
}

inline int surface_luma(std::uint32_t rgb) noexcept
{
    return (77 * int((rgb >> 16) & 255U) + 150 * int((rgb >> 8) & 255U) + 29 * int(rgb & 255U)) / 256;
}

inline std::uint8_t drawing_weight(const SourceWord &word) noexcept
{
    // Where a tightly outlined display word has no trustworthy core bands,
    // the silhouette can include the outline in its weight vote. Leave room
    // for that rim instead of drawing it over an already heavy core.
    if (word.weight_tier == 1 && word.has_quad && word.has_colors && word.has_outline &&
        !word.letters.count && word.box.height >= 16 && word.box.height <= 32 && word.outline_width <= 2 &&
        word.text.size() >= 4 && std::all_of(word.text.begin(), word.text.end(), [](wchar_t c) {
            return c >= L'A' && c <= L'Z';
        }))
    {
        const unsigned r = (word.foreground >> 16) & 255, g = (word.foreground >> 8) & 255, b = word.foreground & 255;
        if (std::max({r, g, b}) - std::min({r, g, b}) >= 96)
            return 0;
    }
    return word.weight_tier;
}

// Mixed faces vote in physical cap-height units. Each word converts that
// height back to a scale using the cap metrics of the face that draws it.

struct GlyphSizeGrid
{
    static constexpr int height_steps_per_octave = OKUREAD_GLYPH_HEIGHT_STEPS,
                         width_steps_per_octave = OKUREAD_GLYPH_WIDTH_STEPS;
    struct Size { FLOAT x{}, y{}; explicit operator bool() const noexcept { return x > 0 && y > 0; } };
    // The grid size nearest to a pair of positive scales, as the exact FLOATs
    // that every word of that size passes to GDI: both are computed from the
    // two step numbers alone. Empty when there is none.
    // With `below`, the nearest size that is not larger than the scales on
    // either axis, for a word that is copied onto its box without resampling.
    static Size nearest(FLOAT scale_x, FLOAT scale_y, bool below = false) noexcept
    {
        if (!(scale_x > 0) || !(scale_y > 0) || !std::isfinite(scale_x) || !std::isfinite(scale_y))
            return {};
        const auto step = [below](double steps) { return below ? static_cast<long>(std::floor(steps + 1e-6)) : std::lround(steps); };
        const auto height = step(std::log2(static_cast<double>(scale_y)) * height_steps_per_octave);
        const double y = std::exp2(static_cast<double>(height) / height_steps_per_octave);
        const auto width = step(std::log2(scale_x / y) * width_steps_per_octave);
        const Size size{static_cast<FLOAT>(y * std::exp2(static_cast<double>(width) / width_steps_per_octave)), static_cast<FLOAT>(y)};
        return std::isfinite(size.x) && std::isfinite(size.y) ? size : Size{};
    }
};

struct GlyphPlaneInk
{
    double left{}, top{}, right{}, bottom{};
    bool any{}, inside{};
};

struct GlyphPlane
{
    int width{}, height{}, padded_width{};
    double scale_x{1}, scale_y{1}, shift_x{}, shift_y{};
    bool grid{}, placed{};
};

struct SpacedTextRun { std::wstring_view text; XFORM transform; };

// Registration acts on whole shaped substrings. Only a clear source space
// close to an actual glyph boundary may divide a single OCR token.

struct NativePixelCopy
{
    int left, top, right, bottom, sx, sy;
};


// Four Segoe UI weights matching the GPU-measured stroke weight tiers
// (0=Regular, 1=Semibold, 2=Bold, 3=Black). Falls back to Regular if any
// auxiliary face cannot be created.
struct GlyphFontSet
{
    static constexpr std::size_t count = RasterWorkspace::glyph_weight_count;
    std::array<HFONT, count> fonts{};
    HFONT select(std::uint8_t tier) const noexcept
    {
        const auto i = tier < count ? tier : 0;
        return fonts[i] ? fonts[i] : fonts[0];
    }
    bool empty() const noexcept { return fonts[0] == nullptr; }
};

inline constexpr unsigned ink_contrast_floor = 16;
inline std::array<std::uint8_t, 256> ink_contrast_curve(double strength) noexcept
{
    std::array<std::uint8_t, 256> table{};
    for (unsigned a = 0; a < 256; ++a)
    {
        if (a <= ink_contrast_floor || !(strength > 1.0))
        {
            table[a] = static_cast<std::uint8_t>(a);
            continue;
        }
        const double u = double(a - ink_contrast_floor) / double(255 - ink_contrast_floor);
        const double raised = ink_contrast_floor + (1.0 - std::pow(1.0 - u, strength)) * (255 - ink_contrast_floor);
        table[a] = static_cast<std::uint8_t>(std::clamp(std::lround(raised), static_cast<long>(a), 255L));
    }
    return table;
}
// Strengths chosen on the owner's four targets (light 2.0-3.5 and dark 1.0-2.0
// were compared with the official scorer and by eye): 3.0 brings small light
// text to the source's ink mass (image 4: 0.73 -> 0.95) and every labelled
// region's fit up; dark ink, already near the source's mass, gets a light touch.
// Council round 10 (Neon's line, built by Opus): the light strength follows the
// ink's own brightness. The source's text renderer brightens the anti-aliased
// edge of near-white letters much more than that of mid-grey ones (it corrects
// coverage by the text colour's luminance), so 3.0 drew grey text too heavy:
// measured as drawn brightness over source brightness per word box, the grey
// handle of a post header 0.99 without the curve and 1.39-1.43 with it, grey
// notice and video-page meta text 1.04-1.13, while white body text was 0.74-0.81
// without it and 1.03-1.05 with it. Light ink at or below luma 120 now takes
// 1.5, near-white ink (200 and above) keeps 3.0, linearly between.
inline constexpr double ink_contrast_light = 3.0, ink_contrast_dark = 1.5;
inline constexpr double ink_contrast_light_grey = 1.5;
inline constexpr int ink_contrast_grey_luma = 120, ink_contrast_white_luma = 200;
inline constexpr unsigned ink_contrast_light_steps = 12; // tables from grey to white strength
struct InkContrast
{
    std::array<std::array<std::uint8_t, 256>, ink_contrast_light_steps + 1> light;
    std::array<std::uint8_t, 256> dark;
};
inline const InkContrast &ink_contrast() noexcept
{
    static const InkContrast tables = [] {
        InkContrast t{};
        for (unsigned k = 0; k <= ink_contrast_light_steps; ++k)
            t.light[k] = ink_contrast_curve(ink_contrast_light_grey + (ink_contrast_light - ink_contrast_light_grey) * k /
                                                                         ink_contrast_light_steps);
        t.dark = ink_contrast_curve(ink_contrast_dark);
        return t;
    }();
    return tables;
}
// The light-ink table for ink of this luma: grey strength at or below
// ink_contrast_grey_luma, white strength at or above ink_contrast_white_luma.
inline unsigned ink_contrast_light_step(int ink_luma) noexcept
{
    const int span = ink_contrast_white_luma - ink_contrast_grey_luma;
    const int at = std::clamp(ink_luma - ink_contrast_grey_luma, 0, span);
    return static_cast<unsigned>((at * static_cast<int>(ink_contrast_light_steps) + span / 2) / span);
}
// The curve for a word drawn in its measured ink on its measured paper; none
// when the two are too close in brightness to tell which is lighter.
inline const std::uint8_t *ink_contrast_for(std::uint32_t ink, std::uint32_t paper) noexcept
{
    const int ink_luma = surface_luma(ink), step = ink_luma - surface_luma(paper);
    if (std::abs(step) < 24)
        return nullptr;
    return step > 0 ? ink_contrast().light[ink_contrast_light_step(ink_luma)].data() : ink_contrast().dark.data();
}
// Decision 0026 (round 8): a cover pixel goes under what is drawn there:
// premultiplied pixel plus the fill where it is not yet opaque.
inline void under_cover(std::uint32_t &pixel, std::uint32_t fill) noexcept
{
    const unsigned alpha = pixel >> 24;
    if (alpha == 255U)
        return;
    unsigned rgb{};
    for (unsigned c = 0; c < 3; ++c)
        rgb |= std::min(255U, ((pixel >> (8 * c)) & 255U) + (((fill >> (8 * c)) & 255U) * (255U - alpha) + 127U) / 255U) << (8 * c);
    pixel = 0xff000000U | rgb;
}
// Draws one line at (0,0) of canvas, whose physical stride may exceed the
// line's width, and returns its ink. Uses GDI on canvas's own DC and no USER
// state, so a worker may call this with its exclusively owned canvas and
// workspace. The caller keeps source and font alive and unchanged.
} // namespace okuread::reading_fixture::native
