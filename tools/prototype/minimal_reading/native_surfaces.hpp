#pragma once
// Shared native drawing path. DIBs contain generated glyphs, never capture frames.
#include "source_line.hpp"
#include "native_diagnostics.hpp"
#include "display_registration.hpp"
#include <windows.h>
#include <commctrl.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <unordered_map>
#include <memory>
#include <mutex>
#include <string_view>
#include <cstring>
#include <optional>
#include <span>
#include <vector>
#include <utility>
#include <cmath>

#ifndef OKUREAD_FAST_REGION
#define OKUREAD_FAST_REGION 1
#endif
namespace okuread::reading_fixture::native
{
constexpr wchar_t line_class[] = L"OkuReadSourceLine-v1", plane_class[] = L"OkuReadSourceLineDrawing-v1";
constexpr unsigned text_id = 1001;
// System menus of our own roots are not capture-excluded windows. The app
// installs a hook that records such an exposure; fixtures leave it empty.
inline std::atomic<void (*)() noexcept> menu_exposure_hook{nullptr};
inline void menu_exposure(UINT message) noexcept
{
    if (message == WM_ENTERMENULOOP || message == WM_EXITMENULOOP)
        if (const auto hook = menu_exposure_hook.load())
            hook();
}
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
// Numeric in-memory publication profiling; no source strings or pixels.
struct WindowTiming
{
    enum Phase : unsigned { visual_create, visual_policy, visual_region, visual_raster,
                            target_create, target_child, target_names, target_policy, target_region,
                            target_mode, phase_count };
    std::array<long long, phase_count> ticks{};
    static long long now() { LARGE_INTEGER value{}; QueryPerformanceCounter(&value); return value.QuadPart; }
    void mark(Phase phase, long long &start) { const auto end=now(); ticks[phase]+=end-start; start=end; }
    void publish(HWND owner) const
    {
        constexpr const wchar_t* phases[]{L"VisualCreateUs",L"VisualPolicyUs",L"VisualRegionUs",L"VisualRasterUs",
            L"TargetCreateUs",L"TargetChildUs",L"TargetNamesUs",L"TargetPolicyUs",L"TargetRegionUs",L"TargetModeUs"};
        static_assert(std::size(phases)==phase_count);
        LARGE_INTEGER frequency{};QueryPerformanceFrequency(&frequency);
        for(unsigned i=0;i<phase_count;++i){const auto name=std::wstring(L"OkuRead.Latency.")+phases[i];
            SetPropW(owner,name.c_str(),reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(ticks[i]*1000000/frequency.QuadPart)));}
    }
};
// Clip shape is word geometry minus the controls' intersection. Moving the
// strip elsewhere does not change this window's region. Cache only geometry;
// each newly created HWND starts without a cached region.
inline bool clip_words(HWND window, SourceBox bounds, HRGN words, RECT controls, std::optional<RECT>& previous)
{
    RECT outer{bounds.x,bounds.y,static_cast<LONG>(bounds.right()),static_cast<LONG>(bounds.bottom())},cut{};
    const bool intersects=IntersectRect(&cut,&outer,&controls)!=FALSE;
    if(intersects)OffsetRect(&cut,-bounds.x,-bounds.y);
    if(previous && EqualRect(&*previous,&cut))return false;
    const auto region=CreateRectRgn(0,0,0,0);
    demand(region!=nullptr,"Native word clipping allocation failed.");
    auto result=CombineRgn(region,words,nullptr,RGN_COPY);
    if(result!=ERROR && intersects){
        const auto removal=CreateRectRgn(cut.left,cut.top,cut.right,cut.bottom);
        if(!removal){DeleteObject(region);throw std::runtime_error("Native clipping cut allocation failed.");}
        result=CombineRgn(region,region,removal,RGN_DIFF);DeleteObject(removal);
    }
    if(result==ERROR || !SetWindowRgn(window,region,TRUE)){
        DeleteObject(region);throw std::runtime_error("Native word clipping failed.");
    }
    previous=cut;return true;
}
// Region covering exactly the union of `boxes` (empty list: empty region).
// The balanced pairwise merge is the reference construction. With
// OKUREAD_FAST_REGION the same union is built by one ExtCreateRegion call.
// RGNDATA requires sorted, non-overlapping rectangles. Word boxes may overlap
// and arrive in reading order, so canonicalize the union before crossing the
// API boundary; never rely on Windows accepting noncanonical input.
inline HRGN merged_region_balanced(std::span<const RECT> boxes)
{
    if (boxes.empty())
        return CreateRectRgn(0, 0, 0, 0);
    if (boxes.size() == 1)
        return CreateRectRgnIndirect(&boxes.front());
    const auto half = boxes.size() / 2;
    const auto left = merged_region_balanced(boxes.first(half)), right = merged_region_balanced(boxes.subspan(half));
    const bool merged = left && right && CombineRgn(left, left, right, RGN_OR) != ERROR;
    if (right)
        DeleteObject(right);
    if (!merged && left)
        DeleteObject(left);
    return merged ? left : nullptr;
}
// Sweep y boundaries over a compressed-x coverage tree. Emit disjoint bands
// in top/left order, coalescing vertically identical bands. Work follows the
// input and emitted boundary complexity instead of repeatedly merging GDI
// regions. A bounded output falls back to the original balanced GDI union.
inline bool canonical_word_rectangles(std::span<const RECT> boxes, std::vector<RECT> &out)
{
    out.clear();
    if (boxes.empty())
        return true;
    constexpr std::size_t maximum_rectangles = 1U << 20;
    if (boxes.size() > maximum_rectangles)
        return false;
    std::vector<LONG> xs;
    xs.reserve(boxes.size() * 2);
    for (const auto &b : boxes)
    {
        if (b.left >= b.right || b.top >= b.bottom)
            return false;
        xs.push_back(b.left);
        xs.push_back(b.right);
    }
    std::sort(xs.begin(), xs.end());
    xs.erase(std::unique(xs.begin(), xs.end()), xs.end());
    struct Edge { LONG y; std::size_t left, right; int delta; };
    std::vector<Edge> edges;
    edges.reserve(boxes.size() * 2);
    for (const auto &b : boxes)
    {
        const auto left = static_cast<std::size_t>(std::lower_bound(xs.begin(), xs.end(), b.left) - xs.begin());
        const auto right = static_cast<std::size_t>(std::lower_bound(xs.begin(), xs.end(), b.right) - xs.begin());
        edges.push_back({b.top, left, right, 1});
        edges.push_back({b.bottom, left, right, -1});
    }
    std::sort(edges.begin(), edges.end(), [](const Edge &a, const Edge &b) { return a.y < b.y; });
    struct Coverage
    {
        struct Node { int count{}; bool any{}; };
        const std::vector<LONG> &xs;
        std::vector<Node> nodes;
        explicit Coverage(const std::vector<LONG> &coordinates) : xs(coordinates), nodes(coordinates.size() * 4) {}
        void add(std::size_t node, std::size_t left, std::size_t right,
                 std::size_t first, std::size_t last, int delta)
        {
            auto &value = nodes[node];
            if (first <= left && right <= last)
                value.count += delta;
            else
            {
                const auto middle = left + (right - left) / 2;
                if (first < middle)
                    add(node * 2, left, middle, first, last, delta);
                if (last > middle)
                    add(node * 2 + 1, middle, right, first, last, delta);
            }
            value.any = value.count > 0 ||
                        (right - left > 1 && (nodes[node * 2].any || nodes[node * 2 + 1].any));
        }
        void spans(std::size_t node, std::size_t left, std::size_t right,
                   std::vector<std::pair<LONG, LONG>> &out) const
        {
            if (!nodes[node].any)
                return;
            if (nodes[node].count > 0)
            {
                if (!out.empty() && out.back().second == xs[left])
                    out.back().second = xs[right];
                else
                    out.emplace_back(xs[left], xs[right]);
                return;
            }
            const auto middle = left + (right - left) / 2;
            spans(node * 2, left, middle, out);
            spans(node * 2 + 1, middle, right, out);
        }
    } coverage(xs);
    std::vector<std::pair<LONG, LONG>> previous, band;
    LONG previous_bottom{};
    for (std::size_t i = 0; i < edges.size();)
    {
        const auto top = edges[i].y;
        do
        {
            const auto &edge = edges[i++];
            coverage.add(1, 0, xs.size() - 1, edge.left, edge.right, edge.delta);
        } while (i < edges.size() && edges[i].y == top);
        if (i == edges.size())
            break;
        const auto bottom = edges[i].y;
        band.clear();
        coverage.spans(1, 0, xs.size() - 1, band);
        if (band == previous && previous_bottom == top)
        {
            for (std::size_t j = out.size() - band.size(); j < out.size(); ++j)
                out[j].bottom = bottom;
        }
        else
        {
            if (band.size() > maximum_rectangles - out.size())
            {
                out.clear();
                return false;
            }
            for (const auto &[left, right] : band)
                out.push_back({left, top, right, bottom});
        }
        previous.swap(band);
        previous_bottom = bottom;
    }
    return true;
}
inline HRGN words_region(std::span<const RECT> boxes)
{
#if OKUREAD_FAST_REGION
    std::vector<RECT> canonical;
    if (!boxes.empty() && canonical_word_rectangles(boxes, canonical))
    {
        const auto bytes = sizeof(RGNDATAHEADER) + canonical.size() * sizeof(RECT);
        std::vector<unsigned char> buffer(bytes);
        auto *data = reinterpret_cast<RGNDATA *>(buffer.data());
        data->rdh.dwSize = sizeof(RGNDATAHEADER);
        data->rdh.iType = RDH_RECTANGLES;
        data->rdh.nCount = static_cast<DWORD>(canonical.size());
        data->rdh.nRgnSize = static_cast<DWORD>(canonical.size() * sizeof(RECT));
        data->rdh.rcBound = canonical.front();
        auto *rects = reinterpret_cast<RECT *>(data->Buffer);
        for (std::size_t i = 0; i < canonical.size(); ++i)
        {
            rects[i] = canonical[i];
            data->rdh.rcBound.left = std::min(data->rdh.rcBound.left, canonical[i].left);
            data->rdh.rcBound.top = std::min(data->rdh.rcBound.top, canonical[i].top);
            data->rdh.rcBound.right = std::max(data->rdh.rcBound.right, canonical[i].right);
            data->rdh.rcBound.bottom = std::max(data->rdh.rcBound.bottom, canonical[i].bottom);
        }
        if (const auto region = ExtCreateRegion(nullptr, static_cast<DWORD>(bytes), data))
            return region;
    }
#endif
    return merged_region_balanced(boxes);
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
#ifndef OKUREAD_RASTER_LINE_REUSE
#define OKUREAD_RASTER_LINE_REUSE 1
#endif
// Outline bounds of Latin text without asking GDI for a path per word
// (council round 5). TextOutW puts each glyph of such text at the sum of the
// integer advances before it, so the outline bounds of a word are the union
// of the outline bounds of its characters at those pens. The table holds the
// outline bounds and advance of every character of three blocks: printable
// ASCII, Latin-1 (U+00A0 to U+00FF without the soft hyphen) and Latin
// Extended-A (U+0100 to U+017F). A block is measured once per font and
// process, from its constant character set alone: the table holds font
// metrics and nothing of what was read. The app measures all three when it
// creates its glyph font (prepare); a caller that did not prepare measures
// ASCII at its first line and a later block when a word first needs it.
// A block is used only when it reproduces, point for point,
// the path GDI gives its whole set as one string; ASCII also has to give the
// bounds of two more strings (digits on their own, which a locale that
// substitutes digits fails, and pairs that fonts kern). A word with any
// other character, or with a character of a block that failed, is measured
// by its own path, as before.
struct LatinOutlines
{
    static constexpr wchar_t first = 0x20, last = 0x17f;
    static constexpr unsigned blocks = 3;
    struct Glyph { LONG left{}, top{}, right{}, bottom{}, advance{}; bool ink{}; };
    // 0 for a character the table never holds, else its block plus one.
    static constexpr unsigned block_of(wchar_t c) noexcept
    {
        return c >= 0x20 && c <= 0x7e ? 1U : c >= 0xa0 && c <= 0xff && c != 0xad ? 2U : c >= 0x100 && c <= 0x17f ? 3U : 0U;
    }

    // The outline bounds of `text` drawn at the origin, exactly as a path of
    // TextOutW gives them. False when a character is outside the table or in
    // a block that is not usable; `unmeasured` then has a bit per block that
    // extend() has not tried yet. `any` is false when no character has an outline.
    bool bounds(std::wstring_view text, LONG &left, LONG &top, LONG &right, LONG &bottom, bool &any,
                unsigned *unmeasured = nullptr) const noexcept
    {
        unsigned seen = 0;
        for (const auto c : text)
        {
            const auto block = block_of(c);
            if (!block)
                return false;
            seen |= 1U << (block - 1);
        }
        // Acquire the state of every needed block before reading its glyphs.
        bool ready = true;
        for (unsigned i = 0; i < blocks; ++i)
            if (seen & (1U << i))
            {
                const auto state = states[i].load(std::memory_order_acquire);
                ready = ready && state == usable;
                if (state == unmeasured_block && unmeasured)
                    *unmeasured |= 1U << i;
            }
        if (!ready)
            return false;

        LONG pen = 0, l = 0, t = 0, r = 0, b = 0;
        bool found = false;
        for (const auto c : text)
        {
            const auto &glyph = glyphs[static_cast<std::size_t>(c - first)];
            if (glyph.ink)
            {
                if (!found)
                    l = pen + glyph.left, r = pen + glyph.right, t = glyph.top, b = glyph.bottom;
                else
                {
                    l = std::min(l, pen + glyph.left);
                    r = std::max(r, pen + glyph.right);
                    t = std::min(t, glyph.top);
                    b = std::max(b, glyph.bottom);
                }
                found = true;
            }
            pen += glyph.advance;
        }
        left = l, top = t, right = r, bottom = b, any = found;
        return true;
    }
    // Measures the blocks of `wanted` that were not tried yet. `dc` has the
    // table's font selected, in the state rasterize_line measures in.
    void extend(unsigned wanted, HDC dc) const noexcept
    try
    {
        const std::lock_guard lock(guard());
        for (unsigned i = 0; i < blocks; ++i)
            if ((wanted & (1U << i)) && states[i].load(std::memory_order_relaxed) == unmeasured_block)
                states[i].store(measure(i, dc) ? usable : unusable, std::memory_order_release);
    }
    catch (...)
    {
    }
    // OKUREAD_TEST_OUTLINE_TABLE=0 measures every word by its own path again,
    // as does OKUREAD_TEST_TRANSFORMED_GLYPHS=1.
    static bool enabled() noexcept
    {
        wchar_t value[2]{};
        return (GetEnvironmentVariableW(L"OKUREAD_TEST_OUTLINE_TABLE", value, 2) != 1 || value[0] != L'0') &&
               (GetEnvironmentVariableW(L"OKUREAD_TEST_TRANSFORMED_GLYPHS", value, 2) != 1 || value[0] != L'1');
    }
    // Measures every block of `font` now, away from a read. The app calls
    // this when it creates its glyph font, while the models load, so that no
    // read pays for the table and no block depends on what was read.
    static void prepare(HFONT font) noexcept
    try
    {
        if (!font || !enabled())
            return;
        Bitmap canvas({0, 0, 8, 8});
        if (!canvas.dc)
            return;
        // The state rasterize_line measures in.
        const auto previous = SelectObject(canvas.dc, font);
        const auto alignment = SetTextAlign(canvas.dc, TA_LEFT | TA_BASELINE);
        SetBkMode(canvas.dc, TRANSPARENT);
        if (const auto *table = of(font, canvas.dc))
            table->extend((1U << blocks) - 1, canvas.dc);
        if (alignment != GDI_ERROR)
            SetTextAlign(canvas.dc, alignment);
        SelectObject(canvas.dc, previous);
    }
    catch (...)
    {
    }
    // The table of the font selected into `dc`, with ASCII measured. Null
    // when ASCII cannot be used.
    static const LatinOutlines *of(HFONT font, HDC dc) noexcept
    try
    {
        LOGFONTW face{};
        if (GetObjectW(font, sizeof face, &face) != sizeof face)
            return nullptr;
        static std::vector<std::unique_ptr<LatinOutlines>> known;
        const LatinOutlines *table{};
        {
            const std::lock_guard lock(guard());
            for (const auto &entry : known)
                if (std::memcmp(&entry->face, &face, sizeof face) == 0)
                    table = entry.get();
            if (!table)
            {
                if (known.size() >= 16)
                    return nullptr;
                known.push_back(std::make_unique<LatinOutlines>());
                known.back()->face = face;
                table = known.back().get();
            }
        }
        if (table->states[0].load(std::memory_order_acquire) == unmeasured_block)
            table->extend(1, dc);
        return table->states[0].load(std::memory_order_acquire) == usable ? table : nullptr;
    }
    catch (...)
    {
        return nullptr;
    }

  private:
    enum : int { unmeasured_block, usable, unusable };
    mutable std::array<Glyph, last - first + 1> glyphs{};
    mutable std::array<std::atomic<int>, blocks> states{};
    LOGFONTW face{};
    static std::mutex &guard() noexcept
    {
        static std::mutex value;
        return value;
    }
    static bool path(HDC dc, std::wstring_view text, const INT *advances, std::vector<POINT> &points)
    {
        points.clear();
        if (!BeginPath(dc))
            return false;
        const bool drawn = ExtTextOutW(dc, 0, 0, 0, nullptr, text.data(), static_cast<UINT>(text.size()), advances) && EndPath(dc);
        const auto size = drawn ? GetPath(dc, nullptr, nullptr, 0) : -1;
        bool read = size == 0;
        if (size > 0 && size <= 262144)
        {
            points.resize(static_cast<std::size_t>(size));
            std::vector<BYTE> kinds(points.size());
            read = GetPath(dc, points.data(), kinds.data(), size) == size;
        }
        AbortPath(dc);
        return read;
    }
    // Whether the glyphs measured so far give `text` the bounds of its path.
    bool same_as_path(HDC dc, std::wstring_view text, std::vector<POINT> &points) const
    {
        if (!path(dc, text, nullptr, points) || points.empty())
            return false;
        LONG pen = 0, left = 0, top = 0, right = 0, bottom = 0;
        bool found = false;
        for (const auto c : text)
        {
            const auto &glyph = glyphs[static_cast<std::size_t>(c - first)];
            if (glyph.ink)
            {
                left = found ? std::min(left, pen + glyph.left) : pen + glyph.left;
                right = found ? std::max(right, pen + glyph.right) : pen + glyph.right;
                top = found ? std::min(top, glyph.top) : glyph.top;
                bottom = found ? std::max(bottom, glyph.bottom) : glyph.bottom;
                found = true;
            }
            pen += glyph.advance;
        }
        LONG l = points[0].x, r = l, t = points[0].y, b = t;
        for (const auto point : points)
        {
            l = std::min(l, point.x);
            r = std::max(r, point.x);
            t = std::min(t, point.y);
            b = std::max(b, point.y);
        }
        return found && l == left && r == right && t == top && b == bottom;
    }
    // Measures one block into `glyphs`. Called with the guard held.
    bool measure(unsigned block, HDC dc) const
    {
        const auto saved = SaveDC(dc);
        if (!saved)
            return false;
        struct Restore { HDC dc; int saved; ~Restore() { AbortPath(dc); RestoreDC(dc, saved); } } restore{dc, saved};
        std::wstring set;
        if (block == 0)
        {
            // Letters first: where digits take the form of the text before
            // them, they are measured as they appear inside Latin words.
            for (wchar_t c = L'A'; c <= L'Z'; ++c) set.push_back(c);
            for (wchar_t c = L'a'; c <= L'z'; ++c) set.push_back(c);
            for (wchar_t c = L'0'; c <= L'9'; ++c) set.push_back(c);
        }
        for (wchar_t c = first; c <= last; ++c)
            if (block_of(c) == block + 1 && set.find(c) == std::wstring::npos)
                set.push_back(c);
        const wchar_t low = *std::min_element(set.begin(), set.end()), high = *std::max_element(set.begin(), set.end());
        std::vector<INT> widths(static_cast<std::size_t>(high - low) + 1);
        TEXTMETRICW metrics{};
        if (!GetCharWidth32W(dc, low, high, widths.data()) || !GetTextMetricsW(dc, &metrics) || metrics.tmHeight <= 0 ||
            metrics.tmHeight > 4096)
            return false;
        // Once with every glyph far from its neighbours, so that each point
        // belongs to one glyph, and once as TextOutW lays the string out.
        const LONG spacing = 8 * metrics.tmHeight;
        const std::vector<INT> apart(set.size(), static_cast<INT>(spacing));
        std::vector<POINT> spread, natural;
        if (!path(dc, set, apart.data(), spread) || !path(dc, set, nullptr, natural) || spread.empty() ||
            spread.size() != natural.size())
            return false;
        std::vector<LONG> pens(set.size());
        std::vector<Glyph> measured(set.size());
        LONG pen = 0;
        for (std::size_t k = 0; k < set.size(); ++k)
        {
            pens[k] = pen;
            const auto advance = widths[static_cast<std::size_t>(set[k] - low)];
            if (advance < 0 || advance > spacing / 4)
                return false;
            measured[k].advance = advance;
            pen += advance;
        }
        for (std::size_t i = 0; i < spread.size(); ++i)
        {
            const LONG shifted = spread[i].x + spacing / 2;
            if (shifted < 0)
                return false;
            const auto k = static_cast<std::size_t>(shifted / spacing);
            const LONG x = spread[i].x - static_cast<LONG>(k) * spacing, y = spread[i].y;
            if (k >= set.size() || x <= -spacing / 4 || x >= spacing / 4 || natural[i].x != pens[k] + x || natural[i].y != y)
                return false;
            auto &glyph = measured[k];
            if (!glyph.ink)
                glyph.left = glyph.right = x, glyph.top = glyph.bottom = y;
            else
            {
                glyph.left = std::min(glyph.left, x);
                glyph.right = std::max(glyph.right, x);
                glyph.top = std::min(glyph.top, y);
                glyph.bottom = std::max(glyph.bottom, y);
            }
            glyph.ink = true;
        }
        for (std::size_t k = 0; k < set.size(); ++k)
            glyphs[static_cast<std::size_t>(set[k] - first)] = measured[k];
        return block != 0 || (same_as_path(dc, L"0123456789", natural) && same_as_path(dc, L"AVATo.Wy,f1LT", natural));
    }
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
// Fit natural ink uniformly, then stretch the axis with room.
inline std::pair<double, double> glyph_scales(double box_width, double box_height,
                                              double natural_width, double natural_height)
{
    const double sx = box_width / natural_width, sy = box_height / natural_height;
    const double uniform = std::min(sx, sy);
    // Cap horizontal stretch at 33%. Above 25%, allow at most another
    // 30% of the local ink height in width, even for long words.
    const double stretch_x = std::min(uniform * 1.33, uniform * 1.25 + .30 * box_height / natural_width);
    return {std::min(sx, stretch_x), std::min(sy, uniform * 1.10)};
}

inline XFORM fitted_glyph_transform(SourceBox natural, double width, double height,
                                    double raster_scale_x, double raster_scale_y, int x = 0, int y = 0)
{
    const auto [scale_x, scale_y] = glyph_scales(width, height, natural.width, natural.height);
    const double margin_x = (width - natural.width * scale_x) * .5;
    const double margin_y = (height - natural.height * scale_y) * .5;
    // GDI can leave a gap at the lower edge. Bias the origin down by up to
    // half a raster pixel where slack permits, keeping one pixel of the
    // existing bottom margin and preserving the vertical stroke scale.
    const double downward = std::clamp(margin_y - 1 / raster_scale_y, 0.0, .5 / raster_scale_y);

    XFORM transform{};
    transform.eM11 = static_cast<FLOAT>(scale_x * raster_scale_x);
    transform.eM22 = static_cast<FLOAT>(scale_y * raster_scale_y);
    transform.eDx = static_cast<FLOAT>(x + (margin_x - natural.x * scale_x) * raster_scale_x);
    transform.eDy = static_cast<FLOAT>(y + (margin_y + downward - natural.y * scale_y) * raster_scale_y);
    return transform;
}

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
inline RowTypography row_typography(const SourceLine &source, std::span<const SourceBox> outlines,
                                    std::span<const int> cap_heights = {})
{
    // A validated line contains at most 32 words.
    std::array<RowTypography, 32> votes{};
    if (source.words.size() > votes.size())
        return {};
    std::size_t count{};
    for (std::size_t i = 0; i < source.words.size(); ++i)
    {
        const auto &word = source.words[i];
        const auto natural = outlines[i];
        const int cap = cap_heights.empty() ? 1 : cap_heights[i];
        // Punctuation, detached marks, uncertain boxes and abnormally tall
        // boxes cannot supply the row's reference height.
        if (cap <= 0 || !word.has_quad || word.drawing != SourceWord::Drawing::replace || natural.height < 10 || word.text.size() < 2 ||
            !std::all_of(word.text.begin(), word.text.end(), row_letter))
            continue;
        const auto frame = upright_frame(word, 2);
        if (!frame)
            continue;
        const auto scale = (frame->bottom - frame->top) / natural.height;
        if (scale <= 0 || scale * natural.width > 1.22 * (frame->right - frame->left))
            continue;
        votes[count++] = {scale * cap, word.box.y + frame->top - natural.y * scale};
    }
    if (count < 2)
        return {};
    const auto median = [&](auto metric) {
        auto first = votes.begin(), middle = first + count / 2, last = first + count;
        std::nth_element(first, middle, last, [&](auto a, auto b) { return a.*metric < b.*metric; });
        const auto upper = (*middle).*metric;
        return count % 2 ? upper : .5 * (upper + (*std::max_element(first, middle,
            [&](auto a, auto b) { return a.*metric < b.*metric; })).*metric);
    };
    const RowTypography row{median(&RowTypography::scale), median(&RowTypography::baseline)};
    // Require agreement in size and in the baseline implied by the full
    // outline. The latter accounts for letters with descenders.
    const auto baseline_tolerance = std::max(1.5, (cap_heights.empty() ? 2.5 : .11) * row.scale);
    const auto agreeing = std::count_if(votes.begin(), votes.begin() + count, [&](auto vote) {
        return std::abs(vote.scale - row.scale) <= .12 * row.scale &&
               std::abs(vote.baseline - row.baseline) <= baseline_tolerance;
    });
    return agreeing >= 2 && static_cast<std::size_t>(agreeing) * 2 > count ? row : RowTypography{};
}

inline void align_to_row(XFORM &transform, const SourceWord &word, SourceBox natural, RowTypography row,
                         double width, double height, double top, double raster_x, double raster_y,
                         int x = 0, int y = 0)
{
    if (row.scale <= 0 || word.displaced || word.drawing == SourceWord::Drawing::approximate_separate)
        return;
    if (!word.is_approximate())
    {
        if (!row.has_baseline)
            return;
        const auto baseline = row.baseline - word.box.y - top;
        const auto ink_top = baseline + natural.y * row.scale;
        const auto ink_bottom = ink_top + natural.height * row.scale;
        if (ink_top < -.45 || ink_bottom > height + .45)
            return;
        // At small sizes, a single hinted row is a large share of a glyph.
        // Keep the tight per-word fit for precise small text.
        if (height <= 16)
            return;
        const auto source_scale = height / natural.height;
        const auto width_scale = width / natural.width;
        // A deliberate display size has matching width as well as height.
        // A tall box around ordinary-sized letters does not.
        if (source_scale > 1.18 * row.scale &&
            (width_scale < .72 * row.scale || width_scale > 1.24 * row.scale))
            return;
        transform.eM22 = static_cast<FLOAT>(row.scale * raster_y);
        transform.eDy = static_cast<FLOAT>(y + baseline * raster_y);
        return;
    }
    if (width < .50 * natural.width * row.scale)
        return;
    const double glyph_h = natural.height * row.scale;
    if (glyph_h > height + .9)
        return;
    double baseline{};
    if (row.has_baseline)
    {
        baseline = row.baseline - word.box.y - top;
        const double min_base = -natural.y * row.scale;
        const double max_base = height - (natural.y + natural.height) * row.scale;
        if (baseline < min_base)
        {
            if (min_base - baseline > 3.5)
                return;
            baseline = min_base;
        }
        else if (baseline > max_base)
        {
            if (baseline - max_base > 3.5)
                return;
            baseline = max_base;
        }
    }
    else
    {
        baseline = (height - glyph_h) * .5 - natural.y * row.scale;
    }
    // Single-character or punctuation-only approximate tokens carry relatively
    // large box padding, so cap them at isotropic row scale instead of widening
    // thin glyphs ("I", "-", "...") into heavy blocks.
    const bool narrow_or_punct =
        word.text.size() == 1 ||
        std::none_of(word.text.begin(), word.text.end(), [](wchar_t c) {
            return row_letter(c) || (c >= L'0' && c <= L'9');
        });
    const double max_x_scale = (narrow_or_punct ? 1.0 : 1.25) * row.scale;
    const auto scale_x = std::min(width / natural.width, max_x_scale);
    transform.eM11 = static_cast<FLOAT>(scale_x * raster_x);
    transform.eDx = static_cast<FLOAT>(x + ((width - natural.width * scale_x) * .5 - natural.x * scale_x) * raster_x);
    transform.eM22 = static_cast<FLOAT>(row.scale * raster_y);
    transform.eDy = static_cast<FLOAT>(y + baseline * raster_y);
}

inline XFORM plain_glyph_transform(const SourceWord &word, SourceBox natural, RowTypography row, int x = 0, int y = 0)
{
    const auto width = word.box.width, height = word.box.height;
    auto transform = fitted_glyph_transform(natural, width, height, 1, 1, x, y);
    // An isolated fallback has no row information to replace its approved
    // frame. Keep its existing fit, including very long and narrow words.
    if (word.is_approximate())
    {
        transform.eM11 = static_cast<FLOAT>(width) / natural.width;
        transform.eM22 = static_cast<FLOAT>(height) / natural.height;
        transform.eDx = static_cast<FLOAT>(x) + (width - natural.width * transform.eM11) * .5F - natural.x * transform.eM11;
        transform.eDy = static_cast<FLOAT>(y) + (height - natural.height * transform.eM22) * .5F - natural.y * transform.eM22;
    }
    align_to_row(transform, word, natural, row, width, height, 0, 1, 1, x, y);
    return transform;
}

inline SourceBox measure_ink_path(HDC dc, const SourceWord &word, RasterWorkspace &workspace)
{
    demand(BeginPath(dc), "Native batch glyph path start failed.");
    demand(TextOutW(dc, 0, 0, word.text.data(), static_cast<int>(word.text.size())) && EndPath(dc),
           "Native batch glyph path failed.");
    const auto count = GetPath(dc, nullptr, nullptr, 0);
    if (count <= 0 || count > 262144)
    {
        AbortPath(dc);
        return {};
    }
    auto &points = workspace.points;
    auto &kinds = workspace.kinds;
    points.resize(count);
    kinds.resize(count);
    workspace.note_peak();
    demand(GetPath(dc, points.data(), kinds.data(), count) == count, "Native batch glyph path read failed.");
    AbortPath(dc);
    auto left = points[0].x, top = points[0].y, right = left, bottom = top;
    for (const auto p : points)
    {
        left = std::min(left, p.x);
        right = std::max(right, p.x);
        top = std::min(top, p.y);
        bottom = std::max(bottom, p.y);
    }
    return {left, top, right - left, bottom - top};
}

inline int font_cap_height(HDC dc, const LatinOutlines *outlines)
{
    LONG left{}, top{}, right{}, bottom{};
    bool ink{};
    if (outlines && outlines->bounds(L"H", left, top, right, bottom, ink) && ink)
        return bottom - top;
    constexpr MAT2 identity{{0, 1}, {}, {}, {0, 1}};
    GLYPHMETRICS metrics{};
    return GetGlyphOutlineW(dc, L'H', GGO_METRICS, &metrics, 0, nullptr, &identity) == GDI_ERROR
        ? 0 : static_cast<int>(metrics.gmBlackBoxY);
}

inline HFONT condensed_display_font(std::uint8_t tier = 0)
{
    // One condensed face per measured stroke weight (round 7: Sol's face with
    // Neon's tiers). Bahnschrift has no weight above Bold, so Black uses Bold.
    struct Fonts
    {
        std::array<HFONT, RasterWorkspace::condensed_weight_count> value{};
        Fonts()
        {
            struct Spec { int weight; const wchar_t *face; };
            constexpr std::array<Spec, 3> specs{{
                {FW_NORMAL, L"Bahnschrift Condensed"},
                {FW_SEMIBOLD, L"Bahnschrift SemiBold Condensed"},
                {FW_BOLD, L"Bahnschrift Bold Condensed"},
            }};
            for (std::size_t i = 0; i < value.size(); ++i)
                value[i] = CreateFontW(-32, 0, 0, 0, specs[i].weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                       OUT_TT_ONLY_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH,
                                       specs[i].face);
        }
        ~Fonts()
        {
            for (const auto font : value)
                if (font)
                    DeleteObject(font);
        }
    };
    static const Fonts fonts;
    const auto found = fonts.value[std::min<std::size_t>(tier, fonts.value.size() - 1)];
    return found ? found : fonts.value[0];
}

// The normal sans capital I is a bare stem. A tall initial whose source band
// is substantially wider can instead have full top and bottom bars.
struct BarredCapitalI
{
    HFONT font{};
    LONG left{}, top{}, right{}, bottom{};

    BarredCapitalI()
    {
        font = CreateFontW(-64, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                           OUT_TT_ONLY_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH, L"Verdana");
        if (!font) return;
        Bitmap bitmap({0, 0, 8, 8});
        const auto old = SelectObject(bitmap.dc, font);
        const BaselineAlignment alignment(bitmap.dc);
        SetBkMode(bitmap.dc, TRANSPARENT);
        bool ink{};
        const auto table = LatinOutlines::of(font, bitmap.dc);
        if (!table || !table->bounds(L"I", left, top, right, bottom, ink) || !ink)
            right = left;
        SelectObject(bitmap.dc, old);
    }
    ~BarredCapitalI() { if (font) DeleteObject(font); }
};

struct PlacedLetter { wchar_t character{}; XFORM transform{}; HFONT font{}; };
using LetterPlacement = std::array<PlacedLetter,LetterBands::capacity>;

inline bool source_has_i_bars(const SourceWord& word, LetterBand band)
{
    const auto& mask = word.ink_cover;
    const auto window = letter_mask_window(word);
    if (!window) return false;
    const auto frame = word.has_quad ? source_projection(word.quad, word.box.width, word.box.height) :
                                      std::optional<SourceProjection>{};
    if (word.has_quad && !frame) return false;
    const auto width_at = [&](double position) {
        int count = 0;
        const double v = (band.top + position*(band.bottom-band.top))/255.;
        for (int i=0; i<9; ++i) {
            const double u = (band.left + (i+.5)*(band.right-band.left)/9.)/255.;
            const auto point = frame ? SourceProjection::map(frame->forward,u,v) :
                                       std::optional(ProjectionPoint{u*window->width,v*window->height});
            if (point && point->x>=0 && point->x<window->width && point->y>=0 && point->y<window->height)
                count += mask->masked(window->x+static_cast<unsigned>(point->x),window->y+static_cast<unsigned>(point->y));
        }
        return count;
    };
    const int top = std::max(width_at(.09),width_at(.16));
    const int bottom = std::max(width_at(.84),width_at(.91));
    const int middle = std::max(width_at(.43),width_at(.57));
    return middle >= 2 && std::min(top,bottom) >= std::max(6,middle+2);
}

inline bool place_letters(const SourceWord& word, int width, int height,
                          const LatinOutlines* outlines, LetterPlacement& placement)
{
    const auto& bands=word.letters;
    if (!outlines || !bands.count || bands.count!=word.text.size())
        return false;
    // Ordinary typography keeps its shaped run. Require a source gap large
    // enough to distinguish deliberate tracking from the font's side bearings.
    double gap_sum{}, minimum_gap=width;
    for(unsigned i=1;i<bands.count;++i) {
        const double gap=(bands.values[i].left-bands.values[i-1].right)*width/255.;
        gap_sum+=gap;
        minimum_gap=std::min(minimum_gap,gap);
    }
    const bool punctuation=word.text.find_first_of(L"'!")!=std::wstring::npos;
    const bool tracked=word.has_quad && !punctuation && bands.count>=3 && minimum_gap>=height*.20 && gap_sum/(bands.count-1)>=height*.25;
    // In a sloping word the fitted quad's lower edge need not be the
    // lettering baseline. Compare heights and baseline residuals separately.
    const auto& first=bands.values[0];
    const auto& last=bands.values[bands.count-1];
    const double first_x=first.left+first.right, last_x=last.left+last.right;
    const auto baseline_at=[&](LetterBand band) {
        const double fraction=(band.left+band.right-first_x)/(last_x-first_x);
        return first.bottom+fraction*(last.bottom-first.bottom);
    };
    int tallest=0;
    for(unsigned i=0;i<bands.count;++i)
        tallest=std::max(tallest,bands.values[i].bottom-bands.values[i].top);
    const bool capitals=std::none_of(word.text.begin(),word.text.end(),[](wchar_t c){return c>=L'a' && c<=L'z';});
    bool mixed=tallest>=(last.bottom-last.top==tallest && word.text.back()==L'!' ? 150 : 180) && std::abs(last.bottom-first.bottom)<=64;
    int shortest=255,longest_short=0;
    unsigned short_letters=0;
    bool short_cap=false;
    for(unsigned i=0;i<bands.count;++i) {
        const auto b=bands.values[i];
        const auto c=word.text[i];
        const int h=b.bottom-b.top;
        if(c==0x27) {
            mixed=mixed && h<=.50*tallest && b.bottom<baseline_at(b)-.22*tallest;
            continue;
        }
        mixed=mixed && std::abs(b.bottom-baseline_at(b))<=25;
        if(h>=.85*tallest) {
            if(!capitals && i!=0 && c!=L'!') mixed=false;
            continue;
        }
        shortest=std::min(shortest,h);
        longest_short=std::max(longest_short,h);
        mixed=mixed && h>=.43*tallest && h<=.77*tallest && (capitals || i!=0 || word.text.back()==L'!');
        ++short_letters;
        short_cap=short_cap || (c>=L'A' && c<=L'Z') || std::wstring_view(L"bdfhklt").find(c)!=std::wstring_view::npos;
    }
    mixed=mixed && short_letters>=2 && short_cap && longest_short-shortest<=.20*tallest;
    // Outlined display letters often have narrow gaps between the coloured
    // cores. A complete set of bands permits direct placement of those cores.
    const bool outlined = word.has_quad && word.seeded_bands && word.has_outline && bands.count >= 3;
    if (!tracked && !mixed && !outlined) return false;
    for(unsigned i=0;i<bands.count;++i) {
        const auto b=bands.values[i];
        wchar_t c=word.text[i];
        if(mixed && c>=L'a' && c<=L'z') c=static_cast<wchar_t>(c-L'a'+L'A');
        LONG l{},t{},r{},bottom{}; bool ink{};
        if (!outlines->bounds(std::wstring_view(&c,1),l,t,r,bottom,ink) || !ink || r<=l || bottom<=t)
            return false;
        const double span=(b.right-b.left)*width/255.;
        const double band_height=height*(b.bottom-b.top)/255.;
        HFONT alternate{};
        if (mixed && c==L'I' && band_height>=28 && span>=.32*band_height && source_has_i_bars(word,b)) {
            static const BarredCapitalI barred;
            if (barred.right>barred.left && barred.bottom>barred.top) {
                l=barred.left; r=barred.right; t=barred.top; bottom=barred.bottom;
                alternate=barred.font;
            }
        }
        const double sy=band_height/(bottom-t);
        const double sx=std::min((tracked || alternate ? 1.15 : 1.)*sy,span/(r-l));
        const double baseline=height*(c==0x27 ? b.bottom : baseline_at(b))/255.;
        const double origin_y=mixed ? baseline-bottom*sy :
                              height*b.bottom/255.-bottom*sy;
        const double cx=(b.left+b.right)*width/510.;
        placement[i]={c,{static_cast<float>(sx),0,0,static_cast<float>(sy),
                         static_cast<float>(cx-(r+l)*.5*sx),static_cast<float>(origin_y)},alternate};
    }
    return true;
}
inline HFONT fit_condensed_display(HDC dc, const SourceWord &word, SourceBox &natural, RowTypography &row,
                                   RasterWorkspace &workspace, HFONT source_font = nullptr, int previous_cap = 0)
{
    const bool approximate = word.drawing == SourceWord::Drawing::approximate && !word.displaced;
    // An unsupported rectangle alone is weak evidence of a narrow face.
    // A local approximation can retain the bands measured at its source.
    if ((!approximate && word.drawing != SourceWord::Drawing::replace) ||
        (approximate && word.letters.count != word.text.size()) ||
        word.box.height < (approximate ? 48 : 28) || natural.height < 14 ||
        word.text.size() < 2 || word.text.size() > 32 ||
        !std::all_of(word.text.begin(), word.text.end(), row_letter))
        return nullptr;
    const auto frame = upright_frame(word, 1.5);
    if (!frame)
        return nullptr;
    const auto width = frame->right - frame->left, height = frame->bottom - frame->top;
    const auto regular_fill = width * natural.height / (height * natural.width);
    if (regular_fill >= .82 || regular_fill < .48)
        return nullptr;
    // If the established row already explains this tall box, keep the row's
    // face. A condensed font would magnify a stray mark or detector fringe.
    if (row.scale > 0 && width >= .80 * row.scale * natural.width && width <= 1.24 * row.scale * natural.width)
        return nullptr;

    // A tall initial narrows the whole-word aspect ratio too. Keep the
    // measured weight when its own glyphs fit the individual source bands.
    if (word.letters.count) {
        LetterPlacement placement{};
        if (place_letters(word, static_cast<int>(std::lround(width)),
                          static_cast<int>(std::lround(height)), workspace.outlines_known(source_font), placement))
            return nullptr;
    }

    const auto font = condensed_display_font(word.weight_tier);
    if (!font)
        return nullptr;
    const auto saved = SaveDC(dc);
    if (!saved)
        return nullptr;
    struct Restore { HDC dc; int state; ~Restore() { RestoreDC(dc, state); } } restore{dc, saved};
    const auto previous = SelectObject(dc, font);
    wchar_t name[LF_FACESIZE]{};
    if (!previous || previous == HGDI_ERROR || !GetTextFaceW(dc, LF_FACESIZE, name) ||
        !std::wstring_view(name).starts_with(L"Bahnschrift"))
        return nullptr;
    const auto condensed = measure_ink_path(dc, word, workspace);
    if (condensed.width <= 0 || condensed.height <= 0)
        return nullptr;
    const auto condensed_fill = width * condensed.height / (height * condensed.width);
    if (condensed_fill < regular_fill + .08 || condensed_fill > 1.17)
        return nullptr;
    // The per-letter renderer must see outlines for the face that draws the
    // word. The ordinary measurement pass only records the Segoe faces.
    const auto *outlines = workspace.reuse_outlines && workspace.compose_outlines
        ? workspace.outlines_for(font, dc) : nullptr;
    if (row.scale > 0)
    {
        const auto condensed_cap = previous_cap > 0 ? font_cap_height(dc, outlines) : 0;
        row.scale *= condensed_cap > 0 ? double(previous_cap) / condensed_cap
                                       : double(natural.height) / condensed.height;
    }
    natural = condensed;
    return font;
}
// Windows keeps one glyph bitmap cache per font realization, that is per font
// and transform scale, and keeps only about a hundred realizations warm
// (measured: speed council r4-fable). A scale that is unique to a word makes
// Windows rasterize every glyph of that word from its outline. This grid
// gives all words of about one size the same scale, so they share glyph
// bitmaps within a read and across reads. The height is the grid step
// nearest to the fitted height, and the width the step nearest to the fitted
// width at that height. A drawn size is at most half a step from the fitted
// size (4.4% in height, 5.9% in width); the projection sampler, which already
// resamples the glyph plane, applies that remainder.
#ifndef OKUREAD_GLYPH_HEIGHT_STEPS
#define OKUREAD_GLYPH_HEIGHT_STEPS 8
#endif
#ifndef OKUREAD_GLYPH_WIDTH_STEPS
#define OKUREAD_GLYPH_WIDTH_STEPS 6
#endif
// Extra glyph plane width, as a share of the word's width, for ink that
// Windows lays out wider at the grid size than the size ratio predicts.
#ifndef OKUREAD_GLYPH_PLANE_SLACK
#define OKUREAD_GLYPH_PLANE_SLACK .25
#endif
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
inline bool compressed_approximation(const SourceWord& word) {
    return word.is_approximate() && static_cast<std::size_t>(word.box.width)<word.text.size()*2;
}
// GDI can suppress glyphs with subpixel advances. Render generated text at
// two pixels per UTF-16 unit, then area-average complete columns into the
// requested box. Scratch stays below 1 MP; row prefixes bound resampling to
// scratch pixels plus output pixels rather than multiplying their dimensions.
inline void compressed_coverage(const SourceLine& source,const SourceWord& word,SourceBox natural,HFONT font,
        std::span<unsigned char> coverage,std::span<unsigned char> paper,RasterWorkspace& workspace) {
    const int width=static_cast<int>(word.text.size()*2);
    const int height=std::min(word.box.height,static_cast<int>(RasterWorkspace::maximum_pixels/width));
    auto& glyph=workspace.acquire(width,height);
    for(int y=0;y<height;++y)std::fill_n(glyph.pixels+static_cast<std::size_t>(y)*glyph.width,width,0x00ffffffU);
    const auto state=SaveDC(glyph.dc);demand(state!=0,"Compressed glyph state failed.");
    demand(SetTextAlign(glyph.dc, TA_LEFT | TA_BASELINE) != GDI_ERROR, "Compressed glyph alignment failed.");
    SelectObject(glyph.dc,font);SetBkMode(glyph.dc,TRANSPARENT);SetTextColor(glyph.dc,RGB(0,0,0));
    demand(SetGraphicsMode(glyph.dc,GM_ADVANCED)!=0,"Compressed glyph mode failed.");
    XFORM transform{};transform.eM11=static_cast<FLOAT>(width)/natural.width;transform.eM22=static_cast<FLOAT>(height)/natural.height;
    transform.eDx=-natural.x*transform.eM11;transform.eDy=-natural.y*transform.eM22;
    demand(SetWorldTransform(glyph.dc,&transform) && TextOutW(glyph.dc,0,0,word.text.data(),static_cast<int>(word.text.size())),"Compressed glyph reference failed.");
    RestoreDC(glyph.dc,state);GdiFlush();
    auto& sums=workspace.row_sums;sums.resize(static_cast<std::size_t>(width)+1);workspace.note_peak();
    const auto bounds=source.bounds();int previous=-1;
    for(int y=0;y<word.box.height;++y){
        const int row=std::min(height-1,static_cast<int>((y+.5)*height/word.box.height));
        if(row!=previous){
            sums[0]=0;for(int x=0;x<width;++x){const auto p=glyph.pixels[static_cast<std::size_t>(row)*glyph.width+x];sums[x+1]=sums[x]+255-std::min({p&255U,(p>>8)&255U,(p>>16)&255U});}
            previous=row;
        }
        const auto integral=[&](double x){if(x>=width)return double(sums[width]);const int i=static_cast<int>(x);return sums[i]+(x-i)*(sums[i+1]-sums[i]);};
        for(int x=0;x<word.box.width;++x){
            const double left=double(x)*width/word.box.width,right=double(x+1)*width/word.box.width;
            const auto at=static_cast<std::size_t>(word.box.y-bounds.y+y)*bounds.width+word.box.x-bounds.x+x;
            coverage[at]=static_cast<unsigned char>(std::clamp(std::lround((integral(right)-integral(left))/(right-left)),0L,255L));paper[at]=1;
        }
    }
}
// Only the trailing 12% of the reference can contain an eligible right edge.
// Ink closer than one output pixel to the edge immediately rules out filling.
inline int projected_column_request(std::span<const unsigned char> alpha, int width, int height, int frame_width)
{
    const int first = (88 * width + 99) / 100 - 1;
    const int greatest_right = width - (width + frame_width - 1) / frame_width;
    int right = first;
    for (int y = 0; y < height; ++y)
    {
        const auto* row = alpha.data() + static_cast<std::size_t>(y + 1) * (width + 2) + 1;
        for (int x = width - 1; x >= right; --x)
            if (row[x])
            {
                right = x + 1;
                if (right > greatest_right)
                    return 0;
                break;
            }
    }
    if (right == first)
        return 0;
    return static_cast<int>(std::lround(static_cast<double>(width - right) * frame_width / width));
}

// The same request for a glyph plane drawn at a grid size. A reference raster
// coordinate X lies at plane coordinate X * scale + shift. The right ink edge
// is read in plane columns and judged in reference columns.
inline int projected_column_request(std::span<const unsigned char> alpha, int plane_width, int plane_height,
                                    int frame_width, int width, double scale, double shift)
{
    const int first = (88 * width + 99) / 100 - 1;
    const int greatest_right = width - (width + frame_width - 1) / frame_width;
    const int plane_first = std::clamp(static_cast<int>(std::floor(first * scale + shift)), 0, plane_width);
    int right = plane_first;
    for (int y = 0; y < plane_height; ++y)
    {
        const auto* row = alpha.data() + static_cast<std::size_t>(y + 1) * (plane_width + 2) + 1;
        for (int x = plane_width - 1; x >= right; --x)
            if (row[x])
            {
                right = x + 1;
                break;
            }
    }
    if (right == plane_first)
        return 0;
    const double reference_right = (right - shift) / scale;
    if (reference_right > greatest_right)
        return 0;
    return static_cast<int>(std::lround((width - reference_right) * frame_width / width));
}

// Ink extent of a padded glyph plane in continuous plane coordinates. An
// edge inside a pixel is placed by the strongest alpha of that edge column
// or row. `inside` is false when ink touches the plane border, where it may
// have been cut off.
struct GlyphPlaneInk
{
    double left{}, top{}, right{}, bottom{};
    bool any{}, inside{};
};
inline GlyphPlaneInk glyph_plane_ink(std::span<const unsigned char> alpha, int width, int height)
{
    int left = width, right = -1, top = height, bottom = -1;
    const auto stride = static_cast<std::size_t>(width) + 2;
    for (int y = 0; y < height; ++y)
    {
        const auto *row = alpha.data() + static_cast<std::size_t>(y + 1) * stride + 1;
        int x = 0;
        while (x < width && !row[x])
            ++x;
        if (x == width)
            continue;
        left = std::min(left, x);
        x = width - 1;
        while (!row[x])
            --x;
        right = std::max(right, x);
        top = std::min(top, y);
        bottom = y;
    }
    if (right < 0)
        return {};
    unsigned char left_alpha{}, right_alpha{}, top_alpha{}, bottom_alpha{};
    for (int y = top; y <= bottom; ++y)
    {
        const auto *row = alpha.data() + static_cast<std::size_t>(y + 1) * stride + 1;
        left_alpha = std::max(left_alpha, row[left]);
        right_alpha = std::max(right_alpha, row[right]);
    }
    const auto *first = alpha.data() + static_cast<std::size_t>(top + 1) * stride + 1;
    const auto *last = alpha.data() + static_cast<std::size_t>(bottom + 1) * stride + 1;
    for (int x = left; x <= right; ++x)
    {
        top_alpha = std::max(top_alpha, first[x]);
        bottom_alpha = std::max(bottom_alpha, last[x]);
    }
    return {left + 1 - left_alpha / 255.0, top + 1 - top_alpha / 255.0, right + right_alpha / 255.0,
            bottom + bottom_alpha / 255.0, true, left > 0 && top > 0 && right < width - 1 && bottom < height - 1};
}

// Input rows of paper come from a convex quad, so each row's paper interval
// is contiguous. Keep every original alpha sample in order, duplicating one
// faint column per existing visible gap when every affected row has space on its right.
inline void fill_projected_columns(std::span<unsigned char> coverage, std::span<const unsigned char> paper,
                                   int stride, int width, int height, int requested, ProjectedColumnScratch& scratch)
{
    auto& capacity = scratch.capacity;
    auto& mass = scratch.mass;
    enum : unsigned char { gap, visible, duplicate };
    auto& state = scratch.column_state;
    capacity.assign(width, width);
    mass.assign(width, 0);
    state.assign(width, gap);
    int left = width, right = 0, visible_left = width, visible_right = 0;
    for (int y = 0; y < height; ++y)
    {
        const auto offset = static_cast<std::size_t>(y) * stride;
        int ink_end = 0, paper_end = 0;
        for (int x = 0; x < width; ++x)
        {
            if (paper[offset + x])
                paper_end = x + 1;
            if (const auto alpha = coverage[offset + x])
            {
                mass[x] += alpha;
                left = std::min(left, x);
                ink_end = x + 1;
                if (alpha >= 16)
                {
                    state[x] = visible;
                    visible_left = std::min(visible_left, x);
                    visible_right = std::max(visible_right, x + 1);
                }
            }
        }
        if (ink_end)
        {
            capacity[ink_end - 1] = std::min(capacity[ink_end - 1], paper_end - ink_end);
            right = std::max(right, ink_end);
        }
    }
    int runs = 0;
    for (int x = visible_left + 1; x < visible_right; ++x)
        if (state[x] == gap && state[x - 1] == visible)
            ++runs;
    const int steps = std::min({requested, width - right, runs});
    if (steps <= 0)
        return;
    for (int x = right - 2; x >= left; --x)
        capacity[x] = std::min(capacity[x], capacity[x + 1]);

    int visited = 0, inserted = 0;
    for (int x = visible_left + 1; x < visible_right && inserted < steps;)
    {
        if (state[x] == visible)
        {
            ++x;
            continue;
        }
        const int begin = x;
        int least = mass[x];
        while (x < visible_right && state[x] == gap)
        {
            least = std::min(least, mass[x]);
            ++x;
        }
        const int end = x;
        // Share the available pixels across gaps. A clipped insertion can
        // use a later gap, but each gap can grow by at most one output pixel.
        ++visited;
        if (inserted >= (static_cast<std::int64_t>(visited) * steps + runs / 2) / runs)
            continue;
        const int centre = begin + end - 1;
        int best = -1;
        for (int j = begin; j < end; ++j)
            if (mass[j] == least && capacity[j] > inserted &&
                (best < 0 || std::abs(2 * j - centre) < std::abs(2 * best - centre)))
                best = j;
        if (best >= 0)
        {
            state[best] = duplicate;
            ++inserted;
        }
    }
    if (!inserted)
        return;
    for (int y = 0; y < height; ++y)
    {
        auto* row = coverage.data() + static_cast<std::size_t>(y) * stride;
        int dest = right + inserted;
        for (int src = right - 1; src >= left; --src)
        {
            const auto alpha = row[src];
            row[--dest] = alpha;
            if (state[src] == duplicate)
                row[--dest] = alpha;
        }
    }
}

// A word drawn into workspace.glyph_alpha: a plane of width x height pixels
// inside a one-pixel empty border (padded_width bytes per row). A reference
// raster coordinate (X, Y) lies at plane coordinate
// (X * scale_x + shift_x, Y * scale_y + shift_y). At the word's own exact
// scale the plane is the reference raster.
struct GlyphPlane
{
    int width{}, height{}, padded_width{};
    double scale_x{1}, scale_y{1}, shift_x{}, shift_y{};
    bool grid{}, placed{};
};

struct SpacedTextRun { std::wstring_view text; XFORM transform; };

// Registration acts on whole shaped substrings. Only a clear source space
// close to an actual glyph boundary may divide a single OCR token.
inline std::vector<SpacedTextRun> space_caption_runs(const SourceWord& word, const LatinOutlines* outlines,
                                                     int raster_width, XFORM exact)
{
    if (!outlines || word.flat_paper || (!word.has_outline && !word.is_approximate()) ||
        !word.ink_cover || word.box.height<24 ||
        !std::all_of(word.text.begin(),word.text.end(),[](wchar_t c){return c>32 && c<=126;}))
        return {};
    const auto frame = upright_frame(word, std::max(2., word.box.height*.15));
    if (!frame || frame->right <= frame->left) return {};
    const auto spans = caption_word_spans(word);
    if (spans.empty()) return {};
    const std::wstring_view text = word.text;
    const auto bounds = [&](std::wstring_view part, LONG& left, LONG& right) {
        LONG top{},bottom{}; bool ink{};
        return outlines->bounds(part,left,top,right,bottom,ink) && ink && right>left;
    };
    LONG full_left{},full_right{};
    if (!bounds(text,full_left,full_right)) return {};
    const double measured = spans.back().right-spans.front().left;
    const double unit = raster_width/(frame->right-frame->left);
    std::vector<SpacedTextRun> runs;
    std::size_t first = 0;
    for (std::size_t i=0; i<spans.size(); ++i) {
        std::size_t end = text.size();
        if (i+1<spans.size()) {
            const double middle = .5*(spans[i].right+spans[i+1].left);
            double nearest = std::max(3.,.30*word.box.height);
            for (std::size_t cut=first+1; cut<text.size(); ++cut) {
                LONG left{},right{},glyph_left{},glyph_right{};
                if (!bounds(text.substr(0,cut),left,right) || !bounds(text.substr(cut,1),glyph_left,glyph_right)) continue;
                LONG next_left{},next_right{};
                if (!bounds(text.substr(0,cut+1),next_left,next_right)) continue;
                const double pen_mid = .5*(right+next_right-(glyph_right-glyph_left));
                const double predicted = spans.front().left + measured*(pen_mid-full_left)/(full_right-full_left);
                const double error = std::abs(predicted-middle);
                if (error<nearest) { nearest=error; end=cut; }
            }
            if (end==text.size()) return {};
        }
        const auto part=text.substr(first,end-first);
        LONG left{},right{};
        if (!bounds(part,left,right)) return {};
        const auto span=spans[i];
        XFORM transform=exact;
        transform.eM11=static_cast<FLOAT>((span.right-span.left)*unit/(right-left));
        if (transform.eM11 < .62*exact.eM11 || transform.eM11 > 1.5*exact.eM11) return {};
        transform.eDx=static_cast<FLOAT>((span.left-frame->left)*unit-left*transform.eM11);
        runs.push_back({part,transform});
        first=end;
    }
    return runs;
}
// Draws `word` for a reference raster of raster_width x raster_height pixels
// in which `exact` places its glyphs: at a size from GlyphSizeGrid when the
// workspace asks for that and the drawn ink can be placed, else at `exact`.
inline GlyphPlane draw_glyph_plane(const SourceWord &word, SourceBox natural, HFONT font, const XFORM &exact,
                                   int raster_width, int raster_height, RasterWorkspace &workspace, bool projected,
                                   bool below = false)
{
    auto transform = exact;
    int plane_width = raster_width, plane_height = raster_height, padded_width = plane_width + 2;
    double scale_x = 1, scale_y = 1, shift_x = 0, shift_y = 0;
    bool grid = false;
    auto &alpha_plane = workspace.glyph_alpha;
    // The exact coverage cache is restricted to ASCII, whose glyphs the
    // selected product font supplies without linking.
    LetterPlacement placement_by_letter{};
    const auto* outlines=workspace.outlines_known(font);
    const bool letters_placed=(projected || word.drawing==SourceWord::Drawing::approximate) && place_letters(word,raster_width,raster_height,outlines,placement_by_letter);
    const auto runs = letters_placed ? std::vector<SpacedTextRun>{} : space_caption_runs(word,outlines,raster_width,exact);
    const bool placed=letters_placed || !runs.empty();
    const bool cacheable = !placed && workspace.reuse_projected && std::all_of(word.text.begin(), word.text.end(),
        [](wchar_t c) { return c >= 32 && c <= 126; });
    // Draws the word with `transform` into the plane, or takes the same
    // drawing from the cache.
    const auto draw = [&] {
        padded_width = plane_width + 2;
        std::wstring key;
        if(cacheable) {
            // Include exact float bits, plane extent and font identity.
            key = word.text;
            key.push_back(0);
            const auto append = [&](const auto& value) {
                const auto at=key.size();key.resize(at+sizeof(value)/sizeof(wchar_t));
                std::memcpy(key.data()+at,&value,sizeof(value));
            };
            append(font);append(transform);append(plane_width);append(plane_height);
        }
        const auto hit=cacheable?workspace.projected_alpha.find(key):workspace.projected_alpha.end();
        if(cacheable && hit!=workspace.projected_alpha.end()) {
            alpha_plane=hit->second;
            return;
        }
        auto &glyph = workspace.acquire(plane_width, plane_height);
        for (int y = 0; y < plane_height; ++y)
            std::fill_n(glyph.pixels + static_cast<std::size_t>(y) * glyph.width, plane_width, 0x00ffffffU);
        const auto previous = SelectObject(glyph.dc, font);
        const BaselineAlignment alignment(glyph.dc);
        SetBkMode(glyph.dc, TRANSPARENT);
        SetTextColor(glyph.dc, RGB(0, 0, 0));
        demand(SetGraphicsMode(glyph.dc, GM_ADVANCED) != 0, "Native glyph reference mode failed.");
        if (!runs.empty()) {
            for (const auto& run : runs)
                demand(SetWorldTransform(glyph.dc,&run.transform) && TextOutW(glyph.dc,0,0,run.text.data(),static_cast<int>(run.text.size())),
                       "Native spaced word run failed.");
        } else if (letters_placed) {
            for(unsigned i=0;i<word.letters.count;++i) {
                const auto& letter=placement_by_letter[i];
                if(letter.font) SelectObject(glyph.dc,letter.font);
                demand(SetWorldTransform(glyph.dc,&letter.transform) && TextOutW(glyph.dc,0,0,&letter.character,1),
                       "Native placed glyph failed.");
                if(letter.font) SelectObject(glyph.dc,font);
            }
        } else demand(SetWorldTransform(glyph.dc, &transform) &&
                   TextOutW(glyph.dc, 0, 0, word.text.data(), static_cast<int>(word.text.size())),
               "Native projected glyph reference failed.");
        SelectObject(glyph.dc, previous);
        GdiFlush();
        alpha_plane.assign(static_cast<std::size_t>(padded_width) * (plane_height + 2), 0);
        for (int y = 0; y < plane_height; ++y) {
            const auto *row = glyph.pixels + static_cast<std::size_t>(y) * glyph.width;
            auto *out = alpha_plane.data() + static_cast<std::size_t>(y + 1) * padded_width + 1;
            for (int x = 0; x < plane_width; ++x) {
                const auto rgb = row[x];
                out[x] = static_cast<unsigned char>(255 - std::min({rgb & 255U, (rgb >> 8) & 255U, (rgb >> 16) & 255U}));
            }
        }
        const auto bytes=alpha_plane.size()+key.size()*sizeof(wchar_t)+128;
        if(cacheable && workspace.projected_alpha.size()<8192 && bytes<=RasterWorkspace::maximum_projected_bytes-workspace.projected_bytes) {
            workspace.projected_alpha.emplace(std::move(key),alpha_plane);workspace.projected_bytes+=bytes;
        }
    };
    auto placement = RasterWorkspace::GlyphPlacement::exact;
    float width_ratio = 0;
    GlyphSizeGrid::Size size{};
    if (!placed && workspace.snap_glyph_sizes)
        size = GlyphSizeGrid::nearest(exact.eM11, exact.eM22, below);
    if (size)
    {
        const double rx = static_cast<double>(size.x) / exact.eM11, ry = static_cast<double>(size.y) / exact.eM22;
        const double wide = raster_width * rx, high = raster_height * ry;
        // Room around the scaled raster for ink that Windows lays out wider
        // or taller at the grid size, so it is measured, not cut: two
        // pixels and a twenty-fifth of the height on every side, and the
        // slack on the right, where advance widths add up.
        const int margin = 2 + static_cast<int>(std::ceil(high * .04));
        const auto columns = std::ceil(wide) + 2 * margin + std::ceil(wide * OKUREAD_GLYPH_PLANE_SLACK),
                   rows = std::ceil(high) + 2 * margin;
        // Keep the scratch bound; a word that would exceed it is drawn at
        // its own scale as before.
        if (columns * rows <= static_cast<double>(RasterWorkspace::maximum_pixels))
        {
            transform.eM11 = size.x;
            transform.eM22 = size.y;
            transform.eDx = static_cast<FLOAT>(exact.eDx * rx + margin);
            transform.eDy = static_cast<FLOAT>(exact.eDy * ry + margin);
            plane_width = static_cast<int>(columns);
            plane_height = static_cast<int>(rows);
            scale_x = rx;
            scale_y = ry;
            shift_x = shift_y = margin;
            grid = true;
            placement = RasterWorkspace::GlyphPlacement::ratio;
            draw();
            if (workspace.fit_glyph_ink)
            {
                // Map the drawn ink onto the rectangle the fitted transform
                // gives the natural ink box. Tiny ink keeps the size ratio.
                // Ink that is missing, cut at the plane border, or lies far from
                // where the size ratio puts it, is not trusted: the word is
                // drawn again at its own exact scale, as before the grid.
                enum class Fit { fitted, tiny, distant }; // `far` is a Windows macro.
                const auto fit = [](double drawn_low, double drawn_high, double target_low, double target_high,
                                    double &scale, double &shift, float *ratio) {
                    const double drawn = drawn_high - drawn_low, target = target_high - target_low;
                    if (!(drawn >= 3) || !(target >= 3))
                        return Fit::tiny;
                    const double measured = drawn / target;
                    if (ratio)
                        *ratio = static_cast<float>(measured / scale);
                    if (!(measured > scale * .8 && measured < scale * 1.25) ||
                        !(std::abs(drawn_low - (target_low * scale + shift)) <= 2 + .04 * drawn))
                        return Fit::distant;
                    shift = drawn_low - target_low * measured;
                    scale = measured;
                    return Fit::fitted;
                };
                const auto ink = glyph_plane_ink(alpha_plane, plane_width, plane_height);
                const double left = exact.eDx + static_cast<double>(exact.eM11) * natural.x;
                const auto fitted = ink.any && ink.inside
                                        ? fit(ink.left, ink.right, left, left + static_cast<double>(exact.eM11) * natural.width,
                                              scale_x, shift_x, &width_ratio)
                                        : Fit::distant;
                if (fitted == Fit::fitted)
                {
                    placement = RasterWorkspace::GlyphPlacement::fitted;
                    if (workspace.fit_glyph_ink >= 2)
                    {
                        const double top = exact.eDy + static_cast<double>(exact.eM22) * natural.y;
                        (void)fit(ink.top, ink.bottom, top, top + static_cast<double>(exact.eM22) * natural.height, scale_y, shift_y, nullptr);
                    }
                }
                else if (fitted == Fit::distant)
                {
                    using Placement = RasterWorkspace::GlyphPlacement;
                    placement = !ink.any ? Placement::redrawn_empty : ink.inside ? Placement::redrawn_far : Placement::redrawn_cut;
                    transform = exact;
                    plane_width = raster_width;
                    plane_height = raster_height;
                    scale_x = scale_y = 1;
                    shift_x = shift_y = 0;
                    grid = false;
                }
            }
        }
    }
    if (!grid)
        draw();
    if (workspace.glyph_scale_log)
        workspace.glyph_scale_log->push_back({exact.eM11, exact.eM22, transform.eM11, transform.eM22, placement, width_ratio, projected});
    return {plane_width, plane_height, padded_width, scale_x, scale_y, shift_x, shift_y, grid, placed};
}

// Whether a word without a quad is drawn through the glyph plane at a grid
// size (plain_coverage) and not straight into the line. Its box must fit the
// plane scratch, which also holds its drawing at exact scale when the grid
// size cannot be used.
inline bool plain_on_grid(const SourceWord &word, const RasterWorkspace &workspace) noexcept
{
    return ((workspace.snap_glyph_sizes && workspace.snap_plain_words) || word.letters.count) && !word.has_quad && !compressed_approximation(word) &&
           word.box.width > 0 && word.box.height > 0 &&
           static_cast<std::uint64_t>(word.box.width) * word.box.height <= RasterWorkspace::maximum_pixels;
}
// A word without a quad is fitted into its box. Its glyph plane is
// resampled onto the box pixels by one scale and
// one shift per axis: the remainder of the grid step and the measured ink
// placement. At exact scale that is a copy. Boxes of one line may overlap;
// as when such words were drawn into one canvas, the stronger ink is kept.
inline void plain_coverage(const SourceLine &source, const SourceWord &word, SourceBox natural, HFONT font,
                           std::span<unsigned char> coverage, std::span<unsigned char> paper,
                           RasterWorkspace &workspace, RowTypography typography)
{
    const int width = word.box.width, height = word.box.height;
    const auto exact = plain_glyph_transform(word, natural, typography);
    auto plane = draw_glyph_plane(word, natural, font, exact, width, height, workspace, false, workspace.plain_copy == 2);
    if (plane.grid && workspace.plain_copy)
    {
        // Copy pixel rows (and, when the ink is no wider than the box, pixel
        // columns) one to one, with the drawn ink centred in the box.
        const auto ink = glyph_plane_ink(workspace.glyph_alpha, plane.width, plane.height);
        if (ink.any)
        {
            plane.scale_y = 1;
            plane.shift_y = std::round((ink.top + ink.bottom - height) / 2);
            if (workspace.plain_copy == 2 && ink.right - ink.left <= width)
            {
                plane.scale_x = 1;
                plane.shift_x = std::round((ink.left + ink.right - width) / 2);
            }
        }
    }
    // Per output column and row: the first of two neighbouring plane samples
    // (stored plus two; zero when both lie outside) and the weight of the
    // second in 1/256.
    auto &taps = workspace.plain_taps;
    taps.assign(static_cast<std::size_t>(width) + height, 0);
    workspace.note_peak();
    const auto tap = [](int at, double scale, double shift, int extent) -> std::uint32_t {
        const double position = (at + .5) * scale + shift - .5;
        const double low = std::floor(position);
        if (!(low >= -1) || !(low < extent))
            return 0;
        return static_cast<std::uint32_t>(static_cast<int>(low) + 2) << 9 |
               static_cast<std::uint32_t>(std::lround((position - low) * 256));
    };
    for (int x = 0; x < width; ++x)
        taps[static_cast<std::size_t>(x)] = tap(x, plane.scale_x, plane.shift_x, plane.width);
    for (int y = 0; y < height; ++y)
        taps[static_cast<std::size_t>(width) + y] = tap(y, plane.scale_y, plane.shift_y, plane.height);
    const auto &alpha = workspace.glyph_alpha;
    const auto b = source.bounds();
    const auto padded = static_cast<std::size_t>(plane.padded_width);
    for (int y = 0; y < height; ++y)
    {
        const auto at = static_cast<std::size_t>(word.box.y - b.y + y) * b.width + word.box.x - b.x;
        std::fill_n(paper.data() + at, width, static_cast<unsigned char>(1));
        const auto row = taps[static_cast<std::size_t>(width) + y];
        if (!row)
            continue;
        // Plane row r is at padded row r + 1, plane column c at padded column c + 1.
        const auto *upper = alpha.data() + static_cast<std::size_t>((row >> 9) - 1) * padded;
        const auto *lower = upper + padded;
        const unsigned fy = row & 511U;
        auto *out = coverage.data() + at;
        for (int x = 0; x < width; ++x)
        {
            const auto column = taps[static_cast<std::size_t>(x)];
            if (!column)
                continue;
            const auto c = static_cast<std::size_t>((column >> 9) - 1);
            const unsigned fx = column & 511U;
            const unsigned value = ((upper[c] * (256 - fx) + upper[c + 1] * fx) * (256 - fy) +
                                    (lower[c] * (256 - fx) + lower[c + 1] * fx) * fy + 32768) >> 16;
            out[x] = std::max(out[x], static_cast<unsigned char>(std::min(value, 255U)));
        }
    }
}

struct NativePixelCopy
{
    int left, top, right, bottom, sx, sy;
};

inline std::optional<NativePixelCopy> native_pixel_copy(const SourceWord &word, const SourceProjection &projection,
                                                       const GlyphPlane &plane, int first, int width, int height)
{
    const auto frame = upright_frame(word, .25);
    if (!frame)
        return {};
    const auto edge = [](double v) { return static_cast<int>(std::ceil(v - .5)); };
    const auto &q = word.quad;
    // Both ends of each edge must enclose the same screen pixels.
    if (edge(q[0]) != edge(q[6]) || edge(q[2]) != edge(q[4]) ||
        edge(q[1]) != edge(q[3]) || edge(q[5]) != edge(q[7]))
        return {};
    NativePixelCopy copy{std::clamp(edge(frame->left) - first, 0, width),
                         std::clamp(edge(frame->top), 0, height),
                         std::clamp(edge(frame->right) - first, 0, width),
                         std::clamp(edge(frame->bottom), 0, height), 0, 0};
    if (copy.right <= copy.left || copy.bottom <= copy.top)
        return {};
    const auto plane_at = [&](int x, int y) -> std::optional<ProjectionPoint> {
        const auto unit = SourceProjection::map(projection.inverse, first + x + .5, y + .5);
        if (!unit || unit->x < 0 || unit->y < 0 || unit->x >= 1 || unit->y >= 1)
            return {};
        return ProjectionPoint{unit->x * (projection.raster_width * plane.scale_x) + (plane.shift_x - .5),
                               unit->y * (projection.raster_height * plane.scale_y) + (plane.shift_y - .5)};
    };
    const auto origin = plane_at(copy.left, copy.top);
    if (!origin)
        return {};
    copy.sx = static_cast<int>(std::lround(origin->x));
    copy.sy = static_cast<int>(std::lround(origin->y));
    if (copy.sx < 0 || copy.sy < 0 || copy.sx + copy.right - copy.left > plane.width ||
        copy.sy + copy.bottom - copy.top > plane.height)
        return {};
    // Keep the selected glyph size and ink fit. Every corner must map close
    // to the pixel reached by an integer translation of the existing plane.
    for (const int y : {copy.top, copy.bottom - 1})
        for (const int x : {copy.left, copy.right - 1})
        {
            const auto point = plane_at(x, y);
            constexpr double maximum_phase_error = .16;
            if (!point || std::abs(point->x - (copy.sx + x - copy.left)) > maximum_phase_error ||
                std::abs(point->y - (copy.sy + y - copy.top)) > maximum_phase_error)
                return {};
        }
    return copy;
}

inline void project_coverage(const SourceLine &source, const SourceWord &word, SourceBox natural, HFONT font,
                             std::span<unsigned char> coverage, std::span<unsigned char> paper,
                             RasterWorkspace &workspace, RowTypography row = {})
{
    const auto glyph_began = RasterProfile::now();
    const auto projection = source_projection(word.quad, word.box.width, word.box.height);
    demand(projection.has_value(), "Native source projection is not qualified.");
    const auto &p = *projection;
    const auto b = source.bounds();
    const auto start = static_cast<std::size_t>(word.box.y - b.y) * b.width + word.box.x - b.x;
    const auto raster_x = p.raster_width / p.width, raster_y = p.raster_height / p.height;
    auto exact = fitted_glyph_transform(natural, p.width, p.height, raster_x, raster_y);
    if (row.scale > 0 && word.drawing == SourceWord::Drawing::replace)
        if (const auto frame = upright_frame(word, .75))
            align_to_row(exact, word, natural, row, p.width, p.height, frame->top, raster_x, raster_y);
    const auto plane = draw_glyph_plane(word, natural, font, exact, p.raster_width, p.raster_height, workspace, true);
    const int plane_width = plane.width, plane_height = plane.height, padded_width = plane.padded_width;
    const double scale_x = plane.scale_x, scale_y = plane.scale_y, shift_x = plane.shift_x, shift_y = plane.shift_y;
    const bool grid = plane.grid;
    const auto &alpha_plane = workspace.glyph_alpha;
    const double extent_x = p.raster_width * scale_x, extent_y = p.raster_height * scale_y,
                 offset_x = shift_x - .5, offset_y = shift_y - .5;
    const int height = word.box.height;
    int first = 0, width = word.box.width, stride = b.width, requested = 0;
    auto output = coverage.subspan(start);
    auto output_paper = paper.subspan(start);
    auto& scratch = workspace.column_scratch;
    bool clip_fringe = false;
    if (workspace.fill_projected_slack && !plane.placed && word.text.size() >= 3)
    {
        const auto& q = word.quad;
        // Use the same screen-space columns before and after a one-column
        // horizontal trim. Apply fill in this frame, then respect the box.
        const int frame_first = static_cast<int>(std::ceil(std::min({q[0], q[2], q[4], q[6]}) - .5));
        const int frame_end = static_cast<int>(std::floor(std::max({q[0], q[2], q[4], q[6]}) - .5)) + 1;
        const int frame_width = frame_end - frame_first;
        if (frame_width > 0 && static_cast<std::uint64_t>(frame_width) * height <= RasterWorkspace::maximum_pixels)
            requested = grid ? projected_column_request(alpha_plane, plane_width, plane_height, frame_width,
                                                        p.raster_width, scale_x, shift_x)
                             : projected_column_request(alpha_plane, p.raster_width, p.raster_height, frame_width);
        if (requested)
        {
            first = frame_first;
            width = frame_width;
            clip_fringe = first < 0 || frame_end > word.box.width;
            if (clip_fringe)
            {
                const auto pixels = static_cast<std::size_t>(width) * height;
                scratch.fringe_alpha.assign(pixels, 0);
                scratch.fringe_paper.assign(pixels, 0);
                output = scratch.fringe_alpha;
                output_paper = scratch.fringe_paper;
                stride = width;
            }
            else
            {
                output = output.subspan(first);
                output_paper = output_paper.subspan(first);
            }
        }
    }
    workspace.note_peak();
    RasterProfile::get().add(RasterProfile::projected_glyph, glyph_began);
    const auto sample = [&](int x, int y) {
        if (x < 0 || y < 0 || x >= plane_width || y >= plane_height)
            return 0.0;
        return static_cast<double>(alpha_plane[static_cast<std::size_t>(y+1)*padded_width+x+1]);
    };
    std::optional<NativePixelCopy> copy;
    if (workspace.snap_glyph_sizes && word.drawing == SourceWord::Drawing::replace && height <= 16)
        copy = native_pixel_copy(word, p, plane, first, width, height);
    if (copy)
    {
        for (int y = copy->top; y < copy->bottom; ++y)
        {
            const auto at = static_cast<std::size_t>(y) * stride + copy->left;
            const auto from = static_cast<std::size_t>(y - copy->top + copy->sy + 1) * padded_width + copy->sx + 1;
            std::copy_n(alpha_plane.data() + from, copy->right - copy->left, output.data() + at);
            std::fill_n(output_paper.data() + at, copy->right - copy->left, static_cast<unsigned char>(1));
        }
        if (workspace.glyph_scale_log)
            workspace.glyph_scale_log->back().placement = RasterWorkspace::GlyphPlacement::native_pixels;
    }
    for (int y = 0; !copy && y < height; ++y)
        for (int x = 0; x < width; ++x)
        {
            const auto unit = SourceProjection::map(p.inverse, first + x + .5, y + .5);
            if (!unit || unit->x < 0 || unit->y < 0 || unit->x >= 1 || unit->y >= 1)
                continue;
            const auto at = static_cast<std::size_t>(y) * stride + x;
            output_paper[at] = 1;
            const auto rx = unit->x * extent_x + offset_x, ry = unit->y * extent_y + offset_y;
            const auto ix = static_cast<int>(std::floor(rx)), iy = static_cast<int>(std::floor(ry));
            const auto fx = rx - ix, fy = ry - iy;
            double s00, s10, s01, s11;
            if (ix >= -1 && iy >= -1 && ix < plane_width && iy < plane_height)
            {
                const auto *tap = alpha_plane.data() + static_cast<std::size_t>(iy + 1) * padded_width + (ix + 1);
                s00 = tap[0];
                s10 = tap[1];
                s01 = tap[padded_width];
                s11 = tap[padded_width + 1];
            }
            else
            {
                s00 = sample(ix, iy);
                s10 = sample(ix + 1, iy);
                s01 = sample(ix, iy + 1);
                s11 = sample(ix + 1, iy + 1);
            }
            const auto alpha = (s00 * (1 - fx) + s10 * fx) * (1 - fy) + (s01 * (1 - fx) + s11 * fx) * fy;
            output[at] = static_cast<unsigned char>(std::clamp(std::lround(alpha), 0L, 255L));
        }
    if (requested)
    {
        fill_projected_columns(output, output_paper, stride, width, height, requested, scratch);
        workspace.note_peak();
    }
    if (clip_fringe)
        for (int y = 0; y < height; ++y)
            for (int x = std::max(0, first); x < std::min(word.box.width, first + width); ++x)
            {
                const auto from = static_cast<std::size_t>(y) * width + x - first;
                if (!output_paper[from])
                    continue;
                const auto at = start + static_cast<std::size_t>(y) * b.width + x;
                coverage[at] = output[from];
                paper[at] = 1;
            }
}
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
inline GlyphFontSet create_glyph_font_set(int height = -32) noexcept
{
    struct Spec { int weight; const wchar_t *face; };
    constexpr std::array<Spec, GlyphFontSet::count> specs{{
        {FW_NORMAL, L"Segoe UI"},
        {FW_SEMIBOLD, L"Segoe UI Semibold"},
        {FW_BOLD, L"Segoe UI"},
        {FW_HEAVY, L"Segoe UI Black"},
    }};
    GlyphFontSet set;
    for (std::size_t i = 0; i < GlyphFontSet::count; ++i)
        set.fonts[i] = CreateFontW(height, 0, 0, 0, specs[i].weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                   OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH,
                                   specs[i].face);
    return set;
}
inline void destroy_glyph_font_set(GlyphFontSet &set) noexcept
{
    for (auto &f : set.fonts)
        if (f)
        {
            DeleteObject(f);
            f = nullptr;
        }
}
inline void prepare_glyph_font_set(const GlyphFontSet &set) noexcept
{
    for (const auto f : set.fonts)
        if (f)
            LatinOutlines::prepare(f);
}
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
inline unsigned rasterize_line(const SourceLine &source, Appearance appearance, bool text_only, RasterPalette colors,
                               HFONT font, Bitmap &canvas, RasterWorkspace &workspace,
                               const std::atomic<bool> *revoked = nullptr,
                               const GlyphFontSet *weight_fonts = nullptr, PaperCover cover = PaperCover::none,
                               std::atomic<unsigned> *covered_words = nullptr,
                               std::span<const SourceLine> context = {})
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
struct Surface
{
    const SourceLine &source;
    HWND root{}, body{}, plane{}, controller{};
    Bitmap bitmap;
    HRGN word_region{};
    unsigned ink{}, rasterizations{};
    long long present_us{};
    Appearance appearance;
    bool text_only{};
    std::optional<bool> holds_clicks;
    std::array<std::optional<RECT>,2> clipped;
    explicit Surface(const SourceLine &value, Appearance style = Appearance::diagnostic_outline,
                     bool transparent_paper = false)
        : source(value), bitmap(value.bounds()), appearance(style), text_only(transparent_paper)
    {
    }
    ~Surface()
    {
        if (root && IsWindow(root))
            DestroyWindow(root);
        if (plane && IsWindow(plane))
            DestroyWindow(plane);
        if (word_region)
            DeleteObject(word_region);
    }
    static LRESULT CALLBACK procedure(HWND window, UINT message, WPARAM wp, LPARAM lp) noexcept
    {
        auto *self = reinterpret_cast<Surface *>(GetWindowLongPtrW(window, GWLP_USERDATA));
        if (message == WM_NCCREATE)
        {
            self = static_cast<Surface *>(reinterpret_cast<CREATESTRUCTW *>(lp)->lpCreateParams);
            SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        }
        const auto owner = GetWindow(window, GW_OWNER);
        menu_exposure(message);
        if (message == WM_CLOSE)
        {
            if (owner)
                PostMessageW(owner, WM_CLOSE, 0, 0);
            return 0;
        }
        if (message == WM_DPICHANGED && self)
        {
            const auto b = self->source.bounds();
            SetWindowPos(window, nullptr, b.x, b.y, b.width, b.height, SWP_NOZORDER | SWP_NOACTIVATE);
            return 0;
        }
        return DefWindowProcW(window, message, wp, lp);
    }
    static LRESULT CALLBACK text_procedure(HWND window, UINT message, WPARAM wp, LPARAM lp, UINT_PTR id,
                                           DWORD_PTR) noexcept
    {
        if (message == WM_NCDESTROY)
            RemoveWindowSubclass(window, text_procedure, id);
        if (message == WM_ERASEBKGND || message == WM_PRINT || message == WM_PRINTCLIENT)
            return 1;
        if (message == WM_PAINT)
        {
            PAINTSTRUCT paint{};
            BeginPaint(window, &paint);
            EndPaint(window, &paint);
            return 0;
        }
        return DefSubclassProc(window, message, wp, lp);
    }
    void rasterize(HFONT font, RasterWorkspace *workspace = nullptr, const GlyphFontSet *weight_fonts = nullptr)
    {
        LARGE_INTEGER start{}, frequency{};
        QueryPerformanceCounter(&start);
        QueryPerformanceFrequency(&frequency);
        const auto b = source.bounds();
        RasterWorkspace local;
        ink = 0;
        ink = rasterize_line(source, appearance, text_only, RasterPalette::current(), font, bitmap,
                             workspace ? *workspace : local, nullptr, weight_fonts);
        if (plane)
            bitmap.publish(plane, b);
        ++rasterizations;
        LARGE_INTEGER end{};
        QueryPerformanceCounter(&end);
        present_us = (end.QuadPart - start.QuadPart) * 1000000 / frequency.QuadPart;
        SetPropW(root, L"OkuReadLines.Ink", reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(ink)));
        SetPropW(root, L"OkuReadLines.Rasterizations", reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(rasterizations)));
        SetPropW(root, L"OkuReadLines.PresentUs", reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(present_us)));
        if (plane)
        {
            SetPropW(plane, L"OkuReadLines.Ink", reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(ink)));
            SetPropW(plane, L"OkuReadLines.Rasterizations",
                     reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(rasterizations)));
            SetPropW(plane, L"OkuReadLines.PresentUs", reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(present_us)));
        }
    }
    void mode(bool holds)
    {
        if (!root)
            return;
        if(holds_clicks==holds)return;
        const auto b = source.bounds();
        std::fill_n(bitmap.pixels, static_cast<std::size_t>(b.width) * b.height, 0U);
        if (holds)
            for (const auto &word : source.words)
                for (int y = word.box.y - b.y; y < word.box.bottom() - b.y; ++y)
                    std::fill_n(bitmap.pixels + static_cast<std::size_t>(y) * b.width + word.box.x - b.x,
                                word.box.width, 0x01000000U);
        bitmap.publish(root, b);
        holds_clicks=holds;
        SetPropW(root, L"OkuReadLines.ReadingTargets", reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(holds)));
    }
    void create(HWND owner, unsigned index, HFONT font, bool visual_only = false,bool screenshots=true,bool deferred=false,const GlyphFontSet *weight_fonts=nullptr)
    {
        const auto b = source.bounds();
        controller = owner;
        if (!visual_only)
        {
            root = CreateWindowExW(WS_EX_LAYERED, line_class, L"OkuRead snapshot line", WS_POPUP | WS_SYSMENU, b.x, b.y,
                                   b.width, b.height, owner, nullptr, GetModuleHandleW(nullptr), this);
            demand(root != nullptr, "Native batch source root failed.");
            SetPropW(root, L"OkuReadLines.Index", reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(index + 1)));
        }
        plane = CreateWindowExW(WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, plane_class,
                                L"", WS_POPUP, b.x, b.y, b.width, b.height, root ? root : owner, nullptr,
                                GetModuleHandleW(nullptr), nullptr);
        demand(plane != nullptr, "Native batch drawing plane failed.");
        SetPropW(root, L"OkuReadLines.VisualPlane", plane);
        SetPropW(plane, L"OkuReadLines.Index", reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(index + 1)));
        if (!visual_only)
        {
            body = CreateWindowExW(0, L"STATIC", label(source).c_str(),
                                   WS_CHILD | WS_VISIBLE | SS_LEFT | SS_NOPREFIX | SS_NOTIFY, 0, 0, b.width, b.height,
                                   root, reinterpret_cast<HMENU>(static_cast<UINT_PTR>(text_id)),
                                   GetModuleHandleW(nullptr), nullptr);
            demand(body && SetWindowSubclass(body, text_procedure, 1, 0), "Native batch Text child failed.");
        }
        demand((!root || SetWindowDisplayAffinity(root, screenshots?WDA_NONE:WDA_EXCLUDEFROMCAPTURE)) && SetWindowDisplayAffinity(plane, screenshots?WDA_NONE:WDA_EXCLUDEFROMCAPTURE),
               "Native batch screenshot policy failed.");
        word_region = CreateRectRgn(0, 0, 0, 0);
        demand(word_region != nullptr, "Native source region allocation failed.");
        for (const auto &word : source.words)
        {
            const auto part =
                CreateRectRgn(word.box.x - b.x, word.box.y - b.y, static_cast<int>(word.box.right() - b.x),
                              static_cast<int>(word.box.bottom() - b.y));
            if (!part)
                throw std::runtime_error("Native source word region allocation failed.");
            const auto combined = CombineRgn(word_region, word_region, part, RGN_OR);
            DeleteObject(part);
            demand(combined != ERROR, "Native source word region failed.");
        }
        rasterize(font, nullptr, weight_fonts);
        mode(false);
        if(!deferred)ShowWindow(plane, SW_SHOWNOACTIVATE);
        if (root && !deferred)
            ShowWindow(root, SW_SHOWNOACTIVATE);
    }
    void exclude(RECT controls)
    {
        const auto b = source.bounds();
        const std::array<HWND,2> windows{root,plane};
        for (unsigned i=0;i<windows.size();++i)
        {
            const auto window=windows[i];
            if (!window)
                continue;
            (void)clip_words(window,b,word_region,controls,clipped[i]);
        }
    }
    void hide() noexcept
    {
        if (root)
            ShowWindow(root, SW_HIDE);
        if (plane)
            ShowWindow(plane, SW_HIDE);
    }
};
} // namespace okuread::reading_fixture::native
