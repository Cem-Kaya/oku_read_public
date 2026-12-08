#pragma once
// Paint for stock BUTTON and COMBOBOX controls. Window styles stay stock, so
// their roles, Invoke, Toggle and ExpandCollapse behaviour stay the platform's.
#include "toolbar_theme.hpp"
#include <windows.h>
#include <commctrl.h>
#include <dwmapi.h>
#include <optional>
#include <string>

namespace okuread::native_ui
{
inline constexpr UINT toolbar_focus_message=WM_APP+154;
inline constexpr UINT private_toolbar_focus_message=WM_APP+155;
[[nodiscard]] inline COLORREF colorref(Rgb c) noexcept
{
    return RGB(c.r, c.g, c.b);
}
[[nodiscard]] inline Rgb system_rgb(int index) noexcept
{
    const auto c = GetSysColor(index);
    return {GetRValue(c), GetGValue(c), GetBValue(c)};
}
[[nodiscard]] inline std::optional<ContrastColors> system_contrast(bool forced) noexcept
{
    HIGHCONTRASTW contrast{sizeof(contrast)};
    const bool active = SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(contrast), &contrast, 0) &&
                        (contrast.dwFlags & HCF_HIGHCONTRASTON);
    if (!active && !forced)
        return {};
    return ContrastColors{system_rgb(COLOR_WINDOW),    system_rgb(COLOR_WINDOWTEXT), system_rgb(COLOR_BTNFACE),
                          system_rgb(COLOR_BTNTEXT),   system_rgb(COLOR_HIGHLIGHT),  system_rgb(COLOR_HIGHLIGHTTEXT),
                          system_rgb(COLOR_GRAYTEXT)};
}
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
    ~ToolbarStyle()
    {
        if (window)
            DeleteObject(window);
        if (icon)
            DeleteObject(icon);
    }
    void apply(const Palette &value)
    {
        palette = value;
        if (window)
            DeleteObject(window);
        window = CreateSolidBrush(colorref(palette.window));
    }
    void fonts(HFONT text, int height, int value_dpi)
    {
        font = text;
        dpi = value_dpi;
        if (icon)
            DeleteObject(icon);
        icon = CreateFontW(-height, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0, DEFAULT_QUALITY,
                           DEFAULT_PITCH, L"Segoe MDL2 Assets");
    }
    [[nodiscard]] int scale(int value) const noexcept { return MulDiv(value, dpi, 96); }
};
inline void set_control_icon(HWND control, wchar_t glyph) noexcept
{
    SetPropW(control, L"OkuRead.Icon", reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(glyph)));
}
[[nodiscard]] inline wchar_t control_icon(HWND control) noexcept
{
    return static_cast<wchar_t>(reinterpret_cast<UINT_PTR>(GetPropW(control, L"OkuRead.Icon")));
}
inline void compact_label(HWND control, const wchar_t* label) noexcept
{
    // Static visible copy only. Stock control text remains its complete UIA name.
    SetPropW(control,L"OkuRead.CompactLabel",reinterpret_cast<HANDLE>(const_cast<wchar_t*>(label)));
}
inline void set_control_emphasis(HWND control, bool promoted, bool demoted = false) noexcept
{
    const bool was_promoted = GetPropW(control, L"OkuRead.Primary") != nullptr;
    const bool was_demoted = GetPropW(control, L"OkuRead.Demoted") != nullptr;
    if (was_promoted == promoted && was_demoted == demoted)
        return;
    if (promoted)
        SetPropW(control, L"OkuRead.Primary", reinterpret_cast<HANDLE>(1));
    else
        RemovePropW(control, L"OkuRead.Primary");
    if (demoted)
        SetPropW(control, L"OkuRead.Demoted", reinterpret_cast<HANDLE>(1));
    else
        RemovePropW(control, L"OkuRead.Demoted");
    InvalidateRect(control, nullptr, FALSE);
}
[[nodiscard]] inline SIZE text_extent(HDC dc, const std::wstring &text, int wrap = 0)
{
    RECT box{0, 0, wrap, 0};
    DrawTextW(dc, text.c_str(), -1, &box, DT_CALCRECT | (wrap ? DT_WORDBREAK : DT_SINGLELINE));
    return {box.right, box.bottom};
}
struct ToggleParts
{
    int state_width{}, track_width{}, track_height{}, padding{}, gap{};
};
[[nodiscard]] inline ToggleParts toggle_parts(HDC dc, const ToolbarStyle &style)
{
    ToggleParts parts;
    const auto line = text_extent(dc, L"Off");
    parts.state_width = std::max(line.cx, text_extent(dc, L"On").cx);
    parts.track_height = std::max<int>(style.scale(20), line.cy * 4 / 5);
    parts.track_width = parts.track_height * 2;
    parts.padding = style.scale(12);
    parts.gap = style.scale(8);
    return parts;
}
[[nodiscard]] inline int toggle_width(HDC dc, const ToolbarStyle &style, const std::wstring &label)
{
    const auto parts = toggle_parts(dc, style);
    return text_extent(dc, label).cx + parts.state_width + parts.track_width + 2 * parts.padding + 2 * parts.gap;
}
[[nodiscard]] inline int toggle_height(HDC dc, const ToolbarStyle &style, const std::wstring &label, int width)
{
    const auto parts = toggle_parts(dc, style);
    const auto text = width - parts.state_width - parts.track_width - 2 * parts.padding - 2 * parts.gap;
    return std::max<int>(style.scale(44), text_extent(dc, label, std::max(text, 1)).cy + style.scale(12));
}
[[nodiscard]] inline int button_width(HDC dc, const ToolbarStyle &style, const std::wstring &label, bool icon)
{
    auto width = text_extent(dc, label).cx + 2 * style.scale(14);
    if (icon)
        width += text_extent(dc, L"M").cy + style.scale(6);
    return width;
}
[[nodiscard]] inline int button_height(HDC dc, const ToolbarStyle &style, const std::wstring &label, int width,
                                       bool icon)
{
    auto text = width - 2 * style.scale(14);
    if (icon)
        text -= text_extent(dc, L"M").cy + style.scale(6);
    return std::max<int>(style.scale(44), text_extent(dc, label, std::max(text, 1)).cy + style.scale(12));
}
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
inline void round_box(HDC dc, const RECT &box, Rgb fill, Rgb line, int thickness, int radius, bool filled = true)
{
    const auto pen = CreatePen(PS_INSIDEFRAME, thickness, colorref(line));
    const auto brush = filled ? CreateSolidBrush(colorref(fill)) : static_cast<HBRUSH>(GetStockObject(NULL_BRUSH));
    {
        GdiPick picked_pen(dc, pen), picked_brush(dc, brush);
        RoundRect(dc, box.left, box.top, box.right, box.bottom, radius, radius);
    }
    DeleteObject(pen);
    if (filled)
        DeleteObject(brush);
}
inline void round_window(HWND window, int diameter)
{
    RECT area{};
    GetWindowRect(window, &area);
    const auto region = CreateRoundRectRgn(0, 0, area.right - area.left + 1, area.bottom - area.top + 1,
                                          diameter, diameter);
    if (region && !SetWindowRgn(window, region, TRUE)) DeleteObject(region);
}
inline void paint_shell(HDC dc, RECT area, const ToolbarStyle &style, int diameter)
{
    FillRect(dc, &area, style.window);
    round_box(dc, area, style.palette.window, style.palette.high_contrast ? style.palette.border : style.palette.edge,
              std::max(1, style.scale(1)), style.scale(diameter));
}
[[nodiscard]] inline int tile_width(HDC dc, const ToolbarStyle &style, std::wstring label)
{
    std::erase(label, L'&');
    int longest{};
    if (label != L"Read document") longest = text_extent(dc, label).cx;
    for (std::size_t begin = 0; begin < label.size();)
    {
        const auto end = label.find(L' ', begin);
        longest = std::max<int>(longest, text_extent(dc, label.substr(begin, end - begin)).cx);
        if (end == label.npos) break;
        begin = end + 1;
    }
    return std::max(style.scale(88), longest + style.scale(28));
}
[[nodiscard]] inline int tile_height(HDC dc, const ToolbarStyle &style, const std::wstring &label, int width,
                                     bool toggle)
{
    const auto line = text_extent(dc, L"M").cy;
    const auto icon = std::max<int>(style.scale(24), line * 5 / 4);
    const auto text = text_extent(dc, label, std::max(width - style.scale(24), 1)).cy;
    return style.scale(24) + icon + style.scale(8) + text +
           (toggle ? style.scale(8) + std::max<int>(toggle_parts(dc, style).track_height, line) : 0);
}
inline void centered_text(HDC dc, const std::wstring &text, RECT box, UINT horizontal)
{
    const auto size = text_extent(dc, text, std::max<int>(box.right - box.left, 1));
    box.top += std::max<LONG>(0, (box.bottom - box.top - size.cy) / 2);
    DrawTextW(dc, text.c_str(), -1, &box, horizontal | DT_WORDBREAK);
}
[[nodiscard]] inline std::wstring control_text(HWND control)
{
    std::wstring text(static_cast<std::size_t>(GetWindowTextLengthW(control)) + 1, L'\0');
    text.resize(static_cast<std::size_t>(GetWindowTextW(control, text.data(), static_cast<int>(text.size()))));
    return text;
}
[[nodiscard]] inline std::wstring compact_text(HWND control, bool toggle, bool on)
{
    const auto label=reinterpret_cast<const wchar_t*>(GetPropW(control,L"OkuRead.CompactLabel"));
    std::wstring text=label?label:control_text(control);
    if(toggle)text+=on?L" On":L" Off";
    return text;
}
[[nodiscard]] inline int compact_width(HDC dc,const ToolbarStyle& style,HWND control,bool toggle)
{
    auto label=compact_text(control,toggle,false);std::erase(label,L'&');
    const int icon=control_icon(control)?text_extent(dc,L"M").cy+(label.empty()?0:style.scale(6)):0;
    return (label.empty()?0:text_extent(dc,label).cx)+style.scale(20)+icon;
}
[[nodiscard]] inline int compact_height(HDC dc,const ToolbarStyle& style,HWND control,int width,bool toggle)
{
    auto label=compact_text(control,toggle,false);
    const int glyph_h=control_icon(control)?text_extent(dc,L"M").cy:0;
    const int icon=glyph_h?glyph_h+(label.empty()?0:style.scale(6)):0;
    const int text_h=label.empty()?0:text_extent(dc,label,std::max(1,width-style.scale(20)-icon)).cy;
    return std::max<int>(style.scale(34),std::max(glyph_h,text_h)+style.scale(10));
}
// A setting row: the label on the left, as beside a combo, and the state in a
// chip on the right. The whole row is still one stock checkbox.
inline void value_width(HWND control, int width) noexcept
{
    SetPropW(control, L"OkuRead.ValueWidth", reinterpret_cast<HANDLE>(static_cast<INT_PTR>(width)));
}
[[nodiscard]] inline int setting_chip(HDC dc, const ToolbarStyle &style, HWND control)
{
    const auto stored = static_cast<int>(reinterpret_cast<INT_PTR>(GetPropW(control, L"OkuRead.ValueWidth")));
    return std::max<int>(stored, std::max(text_extent(dc, L"Off").cx, text_extent(dc, L"On").cx) + style.scale(32));
}
[[nodiscard]] inline int setting_label_width(HDC dc, HWND control)
{
    auto label = compact_text(control, false, false);
    std::erase(label, L'&');
    return text_extent(dc, label).cx;
}
// A word cannot wrap. Where the widest word of the label does not fit beside the
// chip (very large text in a small work area: "screenshots" at 225 %), the chip
// goes under the label instead of over the end of the word.
[[nodiscard]] inline bool setting_stacks(HDC dc, const ToolbarStyle &style, HWND control, int width)
{
    auto label = compact_text(control, false, false);
    std::erase(label, L'&');
    const int beside = width - 3 * style.scale(8) - std::min<int>(setting_chip(dc, style, control), width / 2);
    int widest{};
    for (std::size_t at = 0; at < label.size();)
    {
        const auto end = std::min(label.find(L' ', at), label.size());
        widest = std::max<int>(widest, text_extent(dc, label.substr(at, end - at)).cx);
        at = end + 1;
    }
    return widest > beside;
}
[[nodiscard]] inline int setting_height(HDC dc, const ToolbarStyle &style, HWND control, int width)
{
    if (setting_stacks(dc, style, control, width))
        return text_extent(dc, compact_text(control, false, false), std::max(1, width - 2 * style.scale(8))).cy +
               text_extent(dc, L"M").cy + style.scale(10) + style.scale(6) + 2 * style.scale(5);
    const int text = width - 3 * style.scale(8) - setting_chip(dc, style, control);
    return std::max<int>(style.scale(34),
                         text_extent(dc, compact_text(control, false, false), std::max(1, text)).cy + style.scale(10));
}
inline void paint_setting(HWND control, HDC dc, const RECT &area, const ToolbarStyle &style)
{
    const auto &p = style.palette;
    const auto state = SendMessageW(control, BM_GETSTATE, 0, 0);
    const bool enabled = IsWindowEnabled(control) != FALSE, focused = GetFocus() == control;
    const bool hot = GetPropW(control, L"OkuRead.Hot") != nullptr;
    const bool pressed = (state & BST_PUSHED) != 0, on = (state & BST_CHECKED) != 0;
    const int line = std::max(1, style.scale(1)), edge = style.scale(8), radius = style.scale(14);
    FillRect(dc, &area, style.window);
    if ((hot || pressed) && enabled && !p.high_contrast)
        round_box(dc, area, p.control, p.control, line, radius);
    SetBkMode(dc, TRANSPARENT);
    GdiPick picked_font(dc, style.font);
    const UINT prefix = (SendMessageW(control, WM_QUERYUISTATE, 0, 0) & UISF_HIDEACCEL) ? DT_HIDEPREFIX : 0;
    const bool stacked = setting_stacks(dc, style, control, area.right - area.left);
    const int width = std::min<int>(setting_chip(dc, style, control), (area.right - area.left) / 2);
    const int height =
        std::min<int>(area.bottom - area.top - 2 * style.scale(5), text_extent(dc, L"M").cy + style.scale(10));
    const int top = stacked ? area.bottom - style.scale(5) - height : (area.top + area.bottom - height) / 2;
    const RECT chip{area.right - edge - width, top, area.right - edge, top + height};
    // The chip keeps its outline when Off, so the state never depends on fill alone.
    // On looks like an On toggle on the strip: selected tint with a 2 px accent
    // edge (solid accent is reserved for the main action). High contrast keeps
    // the system Highlight fill for On.
    const bool hc_on = on && p.high_contrast;
    round_box(dc, chip, hc_on ? p.accent : on ? p.selected : p.control, on ? (hc_on ? p.border : p.accent) : p.border,
              on ? std::max(2, style.scale(2)) : line, std::min<int>(radius, height));
    SetTextColor(dc, colorref(!enabled ? p.disabled : hc_on ? p.on_accent : p.control_text));
    centered_text(dc, on ? L"On" : L"Off", chip, DT_CENTER | DT_NOPREFIX);
    SetTextColor(dc, colorref(enabled ? p.text : p.disabled));
    const RECT label = stacked ? RECT{area.left + edge, area.top + style.scale(5), area.right - edge, chip.top - style.scale(6)}
                               : RECT{area.left + edge, area.top, chip.left - edge, area.bottom};
    centered_text(dc, compact_text(control, false, false), label, DT_LEFT | prefix);
    if (focused)
        round_box(dc, area, p.window, p.focus, std::max(2, style.scale(2)), radius, false);
}
inline void paint_face(HWND control, HDC dc, const RECT &area, ControlKind kind, const ToolbarStyle &style)
{
    if (kind == ControlKind::setting)
    {
        paint_setting(control, dc, area, style);
        return;
    }
    const auto &p = style.palette;
    const auto state = kind == ControlKind::combo ? 0 : SendMessageW(control, BM_GETSTATE, 0, 0);
    const bool enabled = IsWindowEnabled(control) != FALSE, focused = GetFocus() == control;
    const bool hot = GetPropW(control, L"OkuRead.Hot") != nullptr;
    const bool pressed = (state & BST_PUSHED) != 0, on = (state & BST_CHECKED) != 0;
    const bool compact=kind==ControlKind::compact || kind==ControlKind::compact_primary || kind==ControlKind::compact_toggle;
    const bool tile = kind == ControlKind::tile || kind == ControlKind::primary_tile || kind == ControlKind::toggle_tile;
    const auto radius = style.scale(compact ? 14 : tile ? 32 : 24), line = std::max(1, style.scale(1)); // Owner-chosen radii (decision 0008).
    const bool primary = (((kind == ControlKind::primary || kind == ControlKind::compact_primary) && !GetPropW(control, L"OkuRead.Demoted")) ||
                          GetPropW(control, L"OkuRead.Primary")) && enabled;
    const bool toggle_on = kind == ControlKind::compact_toggle && on;
    auto fill = p.control;
    // Resting buttons in the strip keep a 3:1 edge so they read as buttons
    // under Magnifier; header icon buttons and quiet disclosures stay flat.
    auto border = p.high_contrast ? p.border : (kind == ControlKind::combo || kind == ControlKind::push || compact ? p.border : p.edge);
    int border_w = line;
    auto text = enabled ? p.control_text : p.disabled;
    if (tile || kind == ControlKind::icon_button)
    {
        fill = on ? p.selected : p.window;
        border = p.high_contrast ? p.border : fill;
    }
    else if (kind == ControlKind::quiet)
    {
        fill = p.window;
        border = p.high_contrast ? p.border : p.edge;
    }
    if (primary && p.high_contrast)
    {
        // High contrast: Highlight marks an On toggle, so the main action is a
        // plain face with a heavy system border instead.
        fill = (hot || pressed) ? p.hot : p.control;
        border = p.border;
        border_w = std::max(3, style.scale(3));
        text = p.control_text;
    }
    else if (primary)
    {
        fill = p.accent;
        border = hot || pressed ? p.text : p.accent;
        text = p.on_accent;
    }
    else if (toggle_on)
    {
        if (p.high_contrast)
        {
            fill = p.accent;
            border = p.border;
            text = enabled ? p.on_accent : p.disabled;
        }
        else
        {
            fill = (hot || pressed) && enabled ? p.hot : p.selected;
            border = p.accent;
            text = enabled ? p.control_text : p.disabled;
        }
        border_w = std::max(2, style.scale(2));
    }
    else if ((hot || pressed) && enabled)
    {
        fill = p.hot;
        if (!p.high_contrast && (compact || kind == ControlKind::quiet))
            border = p.border;
    }
    if (kind == ControlKind::primary_tile && enabled)
        text = p.high_contrast ? p.control_text : p.accent;
    FillRect(dc, &area, style.window);
    round_box(dc, area, fill, border, border_w, radius);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, colorref(text));
    GdiPick picked_font(dc, style.font);
    const UINT prefix = (SendMessageW(control, WM_QUERYUISTATE, 0, 0) & UISF_HIDEACCEL) ? DT_HIDEPREFIX : 0;
    if (tile || kind == ControlKind::icon_button)
    {
        const auto label = control_text(control);
        const auto glyph = control_icon(control);
        const int icon_size = std::max<int>(style.scale(24), text_extent(dc, L"M").cy * 5 / 4);
        RECT icon{area.left, area.top + style.scale(12), area.right, area.top + style.scale(12) + icon_size};
        if (kind == ControlKind::icon_button) icon = area;
        {
            GdiPick picked_icon(dc, style.icon);
            DrawTextW(dc, &glyph, 1, &icon, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        }
        if (tile)
        {
            RECT label_box{area.left + style.scale(12), icon.bottom + style.scale(8),
                           area.right - style.scale(12), area.bottom - style.scale(12)};
            const auto label_height = text_extent(dc, label, std::max<LONG>(1, label_box.right - label_box.left)).cy;
            label_box.bottom = label_box.top + label_height;
            DrawTextW(dc, label.c_str(), -1, &label_box, DT_CENTER | DT_WORDBREAK | prefix);
            if (kind == ControlKind::toggle_tile)
            {
                const auto parts = toggle_parts(dc, style);
                const int width = parts.track_width + parts.gap + parts.state_width;
                const int x = (area.left + area.right - width) / 2;
                const int y = label_box.bottom + style.scale(8);
                const RECT track{x, y, x + parts.track_width, y + parts.track_height};
                round_box(dc, track, on ? p.accent : fill, on ? p.accent : p.border, line, parts.track_height);
                const int inset = std::max(2, parts.track_height / 5), knob = parts.track_height - 2 * inset;
                const int tx = on ? track.right - inset - knob : track.left + inset;
                const RECT thumb{tx, y + inset, tx + knob, y + inset + knob};
                round_box(dc, thumb, on ? p.on_accent : p.muted, on ? p.on_accent : p.muted, 1, knob);
                RECT word{track.right + parts.gap, y, track.right + parts.gap + parts.state_width,
                          y + std::max<int>(parts.track_height, text_extent(dc, L"M").cy)};
                SetTextColor(dc, colorref(enabled ? p.muted : p.disabled));
                centered_text(dc, on ? L"On" : L"Off", word, DT_LEFT | DT_NOPREFIX);
            }
        }
    }
    else if (kind == ControlKind::toggle)
    {
        const auto parts = toggle_parts(dc, style);
        const int middle = (area.top + area.bottom) / 2;
        RECT track{area.right - parts.padding - parts.track_width, middle - parts.track_height / 2,
                   area.right - parts.padding, middle + parts.track_height - parts.track_height / 2};
        RECT word{track.left - parts.gap - parts.state_width, area.top, track.left - parts.gap, area.bottom};
        RECT label{area.left + parts.padding, area.top, word.left - parts.gap, area.bottom};
        centered_text(dc, control_text(control), label, DT_LEFT);
        SetTextColor(dc, colorref(enabled && on ? (p.high_contrast ? p.control_text : p.focus) : text));
        centered_text(dc, on ? L"On" : L"Off", word, DT_RIGHT);
        round_box(dc, track, on ? p.accent : fill, on ? p.accent : p.muted, std::max(1, style.scale(2)),
                  parts.track_height);
        const auto inset = parts.track_height / 5, knob = parts.track_height - 2 * inset;
        const RECT thumb{on ? track.right - inset - knob : track.left + inset, track.top + inset,
                         on ? track.right - inset : track.left + inset + knob, track.bottom - inset};
        const auto color = on ? p.on_accent : p.muted;
        round_box(dc, thumb, color, color, 1, knob);
    }
    else if (kind == ControlKind::combo)
    {
        const auto index = SendMessageW(control, CB_GETCURSEL, 0, 0);
        std::wstring value;
        if (index >= 0)
        {
            value.resize(static_cast<std::size_t>(SendMessageW(control, CB_GETLBTEXTLEN, index, 0)) + 1);
            value.resize(static_cast<std::size_t>(
                SendMessageW(control, CB_GETLBTEXT, index, reinterpret_cast<LPARAM>(value.data()))));
        }
        const auto chevron = text_extent(dc, L"M").cy;
        RECT label{area.left + style.scale(12), area.top, area.right - chevron - style.scale(12), area.bottom};
        centered_text(dc, value, label, DT_LEFT | DT_NOPREFIX);
        GdiPick picked_icon(dc, style.icon);
        RECT icon{area.right - chevron - style.scale(8), area.top, area.right - style.scale(8), area.bottom};
        DrawTextW(dc, L"\xE70D", 1, &icon, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    }
    else
    {
        const auto label = compact?compact_text(control,kind==ControlKind::compact_toggle,on):control_text(control);
        const auto glyph = control_icon(control);
        const int padding=style.scale(compact?10:14);
        RECT box{area.left + padding, area.top, area.right - padding, area.bottom};
        if (glyph && label.empty())
        {
            RECT icon = area;
            GdiPick picked_icon(dc, style.icon);
            DrawTextW(dc, &glyph, 1, &icon, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        }
        else if (glyph)
        {
            const auto size = text_extent(dc, L"M").cy, plain = text_extent(dc, label).cx;
            const auto total = size + style.scale(6) + plain;
            const auto left = std::max<int>(box.left, (area.left + area.right - total) / 2);
            RECT icon{left, area.top, left + size, area.bottom};
            {
                GdiPick picked_icon(dc, style.icon);
                DrawTextW(dc, &glyph, 1, &icon, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
            }
            box.left = icon.right + style.scale(6);
            centered_text(dc, label, box, DT_LEFT | prefix);
        }
        else
            centered_text(dc, label, box, DT_CENTER | prefix);
    }
    if (focused)
    {
        // A second ring keeps focus visible on the accent fill as well.
        auto ring = area;
        const auto inset = style.scale(3);
        InflateRect(&ring, -inset, -inset);
        round_box(dc, ring, fill, (primary && !p.high_contrast) || (toggle_on && p.high_contrast) ? p.on_accent : p.focus, std::max(2, style.scale(2)),
                  std::max(1, radius - inset / 2), false);
    }
}
inline void paint_control(HWND control, HDC target, ControlKind kind, const ToolbarStyle &style)
{
    RECT area{};
    GetClientRect(control, &area);
    if (area.right <= 0 || area.bottom <= 0)
        return;
    const auto dc = CreateCompatibleDC(target);
    const auto bitmap = CreateCompatibleBitmap(target, area.right, area.bottom);
    if (dc && bitmap)
    {
        const auto previous = SelectObject(dc, bitmap);
        paint_face(control, dc, area, kind, style);
        BitBlt(target, 0, 0, area.right, area.bottom, dc, 0, 0, SRCCOPY);
        SelectObject(dc, previous);
    }
    if (bitmap)
        DeleteObject(bitmap);
    if (dc)
        DeleteDC(dc);
}
inline LRESULT CALLBACK control_procedure(HWND window, UINT message, WPARAM wp, LPARAM lp, UINT_PTR id,
                                          DWORD_PTR data) noexcept
{
    const auto kind = static_cast<ControlKind>(id);
    const auto &style = *reinterpret_cast<const ToolbarStyle *>(data);
    if (message == WM_NCDESTROY)
    {
        RemovePropW(window, L"OkuRead.Hot");
        RemovePropW(window, L"OkuRead.Icon");
        RemovePropW(window, L"OkuRead.CompactLabel");
        RemovePropW(window, L"OkuRead.ValueWidth");
        RemovePropW(window, L"OkuRead.Primary");
        RemovePropW(window, L"OkuRead.Demoted");
        RemoveWindowSubclass(window, control_procedure, id);
        return DefSubclassProc(window, message, wp, lp);
    }
    if (kind == ControlKind::combo && style.palette.high_contrast)
        return DefSubclassProc(window, message, wp, lp); // Contrast themes keep stock combo drawing.
    if(message==WM_KEYDOWN && kind!=ControlKind::combo){
        unsigned scroll=SB_ENDSCROLL;
        if(wp==VK_PRIOR)scroll=SB_PAGEUP;else if(wp==VK_NEXT)scroll=SB_PAGEDOWN;
        else if(wp==VK_HOME)scroll=SB_TOP;else if(wp==VK_END)scroll=SB_BOTTOM;
        if(scroll!=SB_ENDSCROLL){SendMessageW(GetParent(window),WM_VSCROLL,scroll,0);return 0;}
    }
    switch (message)
    {
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT paint{};
        const auto dc = BeginPaint(window, &paint);
        paint_control(window, dc, kind, style);
        EndPaint(window, &paint);
        return 0;
    }
    case WM_PRINTCLIENT:
        paint_control(window, reinterpret_cast<HDC>(wp), kind, style);
        return 0;
    case WM_PRINT:
        if (lp & PRF_CLIENT)
            paint_control(window, reinterpret_cast<HDC>(wp), kind, style);
        return 0;
    case WM_MOUSEMOVE:
        if (!GetPropW(window, L"OkuRead.Hot"))
        {
            SetPropW(window, L"OkuRead.Hot", reinterpret_cast<HANDLE>(1));
            TRACKMOUSEEVENT track{sizeof(track), TME_LEAVE, window, 0};
            TrackMouseEvent(&track);
            InvalidateRect(window, nullptr, FALSE);
        }
        break;
    case WM_MOUSELEAVE:
        RemovePropW(window, L"OkuRead.Hot");
        InvalidateRect(window, nullptr, FALSE);
        break;
    default:
        break;
    }
    const auto result = DefSubclassProc(window, message, wp, lp);
    // Moving controls during a stock provider's synchronous SetFocus can
    // re-enter that provider. Scroll after the focus call has returned.
    if(message==WM_SETFOCUS)PostMessageW(GetParent(window),toolbar_focus_message,reinterpret_cast<WPARAM>(window),0);
    switch (message)
    {
    // Stock controls draw these changes immediately; replace that drawing.
    case BM_SETCHECK:
    case BM_SETSTATE:
    case BM_CLICK:
    case WM_ENABLE:
    case WM_SETFOCUS:
    case WM_KILLFOCUS:
    case WM_SETTEXT:
    case WM_LBUTTONDOWN:
    case WM_LBUTTONUP:
    case WM_KEYDOWN:
    case WM_KEYUP:
    case WM_UPDATEUISTATE:
    case CB_SETCURSEL:
        InvalidateRect(window, nullptr, FALSE);
        break;
    default:
        break;
    }
    return result;
}
inline void paint_as(HWND control, ControlKind kind, const ToolbarStyle &style)
{
    SetWindowSubclass(control, control_procedure, static_cast<UINT_PTR>(kind), reinterpret_cast<DWORD_PTR>(&style));
}
inline void caption_theme(HWND window, const Palette &palette) noexcept
{
    constexpr DWORD immersive_dark = 20, corners = 33;
    const BOOL dark = !palette.high_contrast && luminance(palette.window) < 0.5;
    (void)DwmSetWindowAttribute(window, immersive_dark, &dark, sizeof(dark));
    const int round = 2;
    (void)DwmSetWindowAttribute(window, corners, &round, sizeof(round));
}
} // namespace okuread::native_ui
