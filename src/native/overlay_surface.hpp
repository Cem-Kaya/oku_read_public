#pragma once
// Win32 layered drawing plane helpers, word-region builders, timing counters,
// and single-line Surface (including Surface::text_procedure used by BlockTarget).
// Implemented in src/native/overlay_surface.cpp.
#include "line_raster.hpp"
#include <commctrl.h>

#ifndef OKUREAD_FAST_REGION
#define OKUREAD_FAST_REGION 1
#endif

namespace okuread::reading_fixture::native
{
inline constexpr wchar_t line_class[] = L"OkuReadSourceLine-v1", plane_class[] = L"OkuReadSourceLineDrawing-v1";
inline constexpr unsigned text_id = 1001;

inline std::atomic<void (*)() noexcept> menu_exposure_hook{nullptr};
inline void menu_exposure(UINT message) noexcept
{
    if (message == WM_ENTERMENULOOP || message == WM_EXITMENULOOP)
        if (const auto hook = menu_exposure_hook.load())
            hook();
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

bool clip_words(HWND window, SourceBox bounds, HRGN words, RECT controls, std::optional<RECT> &previous);
HRGN merged_region_balanced(std::span<const RECT> boxes);
bool canonical_word_rectangles(std::span<const RECT> boxes, std::vector<RECT> &out);
HRGN words_region(std::span<const RECT> boxes);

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
    std::array<std::optional<RECT>, 2> clipped;
    explicit Surface(const SourceLine &value, Appearance style = Appearance::diagnostic_outline,
                     bool transparent_paper = false);
    ~Surface();
    static LRESULT CALLBACK procedure(HWND window, UINT message, WPARAM wp, LPARAM lp) noexcept;
    static LRESULT CALLBACK text_procedure(HWND window, UINT message, WPARAM wp, LPARAM lp, UINT_PTR id,
                                           DWORD_PTR) noexcept;
    void rasterize(HFONT font, RasterWorkspace *workspace = nullptr, const GlyphFontSet *weight_fonts = nullptr);
    void mode(bool holds);
    void create(HWND owner, unsigned index, HFONT font, bool visual_only = false, bool screenshots = true,
                bool deferred = false, const GlyphFontSet *weight_fonts = nullptr);
    void exclude(RECT controls);
    void hide() noexcept;
};
} // namespace okuread::reading_fixture::native
