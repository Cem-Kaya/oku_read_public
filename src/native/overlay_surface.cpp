#include "overlay_surface.hpp"

namespace okuread::reading_fixture::native
{
// Clip shape is word geometry minus the controls' intersection. Moving the
// strip elsewhere does not change this window's region. Cache only geometry;
// each newly created HWND starts without a cached region.
bool clip_words(HWND window, SourceBox bounds, HRGN words, RECT controls, std::optional<RECT>& previous)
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
HRGN merged_region_balanced(std::span<const RECT> boxes)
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
bool canonical_word_rectangles(std::span<const RECT> boxes, std::vector<RECT> &out)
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
HRGN words_region(std::span<const RECT> boxes)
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

Surface::Surface(const SourceLine &value, Appearance style,
                 bool transparent_paper)
    : source(value), bitmap(value.bounds()), appearance(style), text_only(transparent_paper)
{
}

Surface::~Surface()
{
    if (root && IsWindow(root))
        DestroyWindow(root);
    if (plane && IsWindow(plane))
        DestroyWindow(plane);
    if (word_region)
        DeleteObject(word_region);
}

LRESULT CALLBACK Surface::procedure(HWND window, UINT message, WPARAM wp, LPARAM lp) noexcept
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

LRESULT CALLBACK Surface::text_procedure(HWND window, UINT message, WPARAM wp, LPARAM lp, UINT_PTR id,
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

void Surface::rasterize(HFONT font, RasterWorkspace *workspace, const GlyphFontSet *weight_fonts)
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

void Surface::mode(bool holds)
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

void Surface::create(HWND owner, unsigned index, HFONT font, bool visual_only, bool screenshots, bool deferred, const GlyphFontSet *weight_fonts)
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

void Surface::exclude(RECT controls)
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

void Surface::hide() noexcept
{
    if (root)
        ShowWindow(root, SW_HIDE);
    if (plane)
        ShowWindow(plane, SW_HIDE);
}
} // namespace okuread::reading_fixture::native
