#pragma once
// Paint for stock BUTTON and COMBOBOX controls. Window styles stay stock, so
// their roles, Invoke, Toggle and ExpandCollapse behaviour stay the platform's.
// Implemented in src/native/toolbar_paint.cpp.
#include "toolbar_theme.hpp"
#include <windows.h>
#include <commctrl.h>
#include <dwmapi.h>
#include <optional>
#include <string>

namespace okuread::native_ui
{
inline constexpr UINT toolbar_focus_message = WM_APP + 154;
inline constexpr UINT private_toolbar_focus_message = WM_APP + 155;

[[nodiscard]] inline COLORREF colorref(Rgb c) noexcept
{
    return RGB(c.r, c.g, c.b);
}
[[nodiscard]] inline Rgb system_rgb(int index) noexcept
{
    const auto c = GetSysColor(index);
    return {GetRValue(c), GetGValue(c), GetBValue(c)};
}
[[nodiscard]] std::optional<ContrastColors> system_contrast(bool forced) noexcept;

enum class ControlKind : UINT_PTR
{
    push = 1,
    primary,
    toggle,
    combo,
    tile,
    primary_tile,
    toggle_tile,
    icon_button,
    compact,
    compact_primary,
    compact_toggle,
    quiet,
    setting
};

struct ToolbarStyle
{
    Palette palette{dark_palette};
    HFONT font{}, icon{};
    int dpi{96};
    HBRUSH window{};
    ToolbarStyle() = default;
    ToolbarStyle(const ToolbarStyle &) = delete;
    ToolbarStyle &operator=(const ToolbarStyle &) = delete;
    ~ToolbarStyle();
    void apply(const Palette &value);
    void fonts(HFONT text, int height, int value_dpi);
    [[nodiscard]] int scale(int value) const noexcept { return MulDiv(value, dpi, 96); }
};

void set_control_icon(HWND control, wchar_t glyph) noexcept;
[[nodiscard]] wchar_t control_icon(HWND control) noexcept;
void compact_label(HWND control, const wchar_t *label) noexcept;
void set_control_emphasis(HWND control, bool promoted, bool demoted = false) noexcept;
[[nodiscard]] SIZE text_extent(HDC dc, const std::wstring &text, int wrap = 0);

struct ToggleParts
{
    int state_width{}, track_width{}, track_height{}, padding{}, gap{};
};
[[nodiscard]] ToggleParts toggle_parts(HDC dc, const ToolbarStyle &style);
[[nodiscard]] int toggle_width(HDC dc, const ToolbarStyle &style, const std::wstring &label);
[[nodiscard]] int toggle_height(HDC dc, const ToolbarStyle &style, const std::wstring &label, int width);
[[nodiscard]] int button_width(HDC dc, const ToolbarStyle &style, const std::wstring &label, bool icon);
[[nodiscard]] int button_height(HDC dc, const ToolbarStyle &style, const std::wstring &label, int width, bool icon);

class GdiPick
{
  public:
    GdiPick(HDC dc, HGDIOBJ object) noexcept : dc_(dc), previous_(SelectObject(dc, object)) {}
    ~GdiPick() { SelectObject(dc_, previous_); }
    GdiPick(const GdiPick &) = delete;
    GdiPick &operator=(const GdiPick &) = delete;

  private:
    HDC dc_;
    HGDIOBJ previous_;
};

void round_box(HDC dc, const RECT &box, Rgb fill, Rgb line, int thickness, int radius, bool filled = true);
void round_window(HWND window, int diameter);
void paint_shell(HDC dc, RECT area, const ToolbarStyle &style, int diameter);
[[nodiscard]] int tile_width(HDC dc, const ToolbarStyle &style, std::wstring label);
[[nodiscard]] int tile_height(HDC dc, const ToolbarStyle &style, const std::wstring &label, int width, bool toggle);
void centered_text(HDC dc, const std::wstring &text, RECT box, UINT horizontal);
[[nodiscard]] std::wstring control_text(HWND control);
[[nodiscard]] std::wstring compact_text(HWND control, bool toggle, bool on);
[[nodiscard]] int compact_width(HDC dc, const ToolbarStyle &style, HWND control, bool toggle);
[[nodiscard]] int compact_height(HDC dc, const ToolbarStyle &style, HWND control, int width, bool toggle);
void value_width(HWND control, int width) noexcept;
[[nodiscard]] int setting_chip(HDC dc, const ToolbarStyle &style, HWND control);
[[nodiscard]] int setting_label_width(HDC dc, HWND control);
[[nodiscard]] bool setting_stacks(HDC dc, const ToolbarStyle &style, HWND control, int width);
[[nodiscard]] int setting_height(HDC dc, const ToolbarStyle &style, HWND control, int width);
void paint_setting(HWND control, HDC dc, const RECT &area, const ToolbarStyle &style);
void paint_face(HWND control, HDC dc, const RECT &area, ControlKind kind, const ToolbarStyle &style);
void paint_control(HWND control, HDC target, ControlKind kind, const ToolbarStyle &style);
LRESULT CALLBACK control_procedure(HWND window, UINT message, WPARAM wp, LPARAM lp, UINT_PTR id,
                                   DWORD_PTR data) noexcept;
void paint_as(HWND control, ControlKind kind, const ToolbarStyle &style);
void caption_theme(HWND window, const Palette &palette) noexcept;
} // namespace okuread::native_ui
