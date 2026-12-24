#pragma once
// Native Settings popup: stock STATIC, COMBOBOX and BUTTON children on an owned
// window. It stores nothing itself; choices go to the caller.
// Implemented in src/native/settings_flyout.cpp.
#include "capture_exposure.hpp"
#include "toolbar_layout.hpp"
#include "toolbar_paint.hpp"
#include "native_workflow.hpp"
#include "shortcut_registration.hpp"
#include <oleacc.h>
#include <array>
#include <functional>
#include <span>
#include <vector>

namespace okuread::native_ui
{
inline constexpr wchar_t settings_class[] = L"OkuReadSettings-v1";
inline constexpr unsigned quit_control_id = 1008;
inline constexpr unsigned interval_control_id = 1101, appearance_control_id = 1102, gpu_control_id = 1103,
                          memory_control_id = 1104, close_settings_id = 1105, notice_control_id = 1106,
                          memory_help_id = 1107, startup_control_id = 1108, advanced_control_id = 1109, extra_models_control_id = 1110,
                          startup_hint_id = 1111, advanced_hint_id = 1112, advanced_document_id = 1006, advanced_models_id = 1011,
                          shortcuts_control_id = 1113, shortcuts_note_id = 1114, shortcut_first_id = 1120,
                          document_keys_note_id = 1129, document_key_first_id = 1130,
                          shortcut_action_id = 1140, shortcut_modifiers_id = 1141, shortcut_key_id = 1142,
                          shortcut_apply_id = 1143, shortcut_reset_id = 1144, shortcut_status_id = 1145,
                          screenshots_control_id = 1117, screenshots_hint_id = 1118,
                          cover_control_id = 1115, cover_hint_id = 1116,
                          auto_hide_control_id = 1150, auto_hide_hint_id = 1151,
                          ocr_engine_control_id = 1152, ocr_engine_hint_id = ocr_engine_control_id + prototype::ocr_engine_count;

[[nodiscard]] constexpr const wchar_t *startup_line(bool enabled, bool applied = true) noexcept
{
    return applied ? (enabled ? L"Start with Windows is on. OkuRead starts in the tray at your next sign-in."
                              : L"Start with Windows is off.")
                   : (enabled ? L"Could not change Start with Windows. It is still on."
                              : L"Could not change Start with Windows. It is still off.");
}
[[nodiscard]] constexpr const wchar_t *cover_line(bool enabled, bool high_contrast = false) noexcept
{
    return high_contrast ? (enabled ? L"On. No change in Windows high contrast: OkuRead's text already has its own background."
                                    : L"Off. In Windows high contrast OkuRead's text already has its own background.")
           : enabled ? L"On. The original letters are painted over with the colours around them."
                     : L"Off. The original letters stay visible under OkuRead's text.";
}
inline constexpr wchar_t cover_help[] =
    L"Paints over the original letters with the colours around them, then draws OkuRead's text, so the original letters do not show beside it. Where letters cannot be told apart from a picture behind them, they stay. The text that screen readers get does not change.";
[[nodiscard]] constexpr const wchar_t *screenshots_line(bool enabled, bool refused = false) noexcept
{
    return refused ? L"Could not change this. Screenshots still leave out OkuRead's text and controls."
           : enabled ? L"On until OkuRead quits. Screenshots and screen sharing show OkuRead's text and controls."
                     : L"Off. Screenshots and screen sharing leave out OkuRead's text and controls.";
}
inline constexpr wchar_t screenshots_help[] =
    L"Lets screenshots, recordings and screen sharing show the text OkuRead draws. Turns off when OkuRead quits. OkuRead saves no picture.";
inline constexpr wchar_t ocr_engine_help[] =
    L"Choose which compatible engine reads text on this PC. Unavailable engines are disabled. CUDA/TensorRT requires a compatible NVIDIA GPU and driver. "
    L"CPU temporarily copies the screen image to system RAM only and never writes it to disk. "
    L"Changes take effect on the next read.";
[[nodiscard]] inline std::wstring ocr_engine_line(prototype::OcrEngine selected, unsigned available_mask)
{
    if (!available_mask)
        return L"Checking available OCR engines. Your saved choice still applies.";
    const auto id = static_cast<unsigned>(selected);
    const auto mask = (available_mask & prototype::all_ocr_engines_mask) | prototype::default_ocr_engines_mask;
    if (id >= prototype::ocr_engine_count)
        return L"Automatic. Picks the best compatible engine on this PC. CPU temporarily copies the screen image to system RAM only, never to disk. Changes take effect on the next read.";
    if (selected != prototype::OcrEngine::automatic && (mask & (1U << id)) == 0)
        return std::wstring(prototype::ocr_engine_labels[id]) +
               L" is not available on this PC. Using Automatic on the next read.";
    switch (selected)
    {
    case prototype::OcrEngine::automatic:
        return L"Automatic. Picks the best compatible engine on this PC. CPU temporarily copies the screen image to system RAM only, never to disk. Changes take effect on the next read.";
    case prototype::OcrEngine::cuda:
        return L"CUDA/TensorRT. Runs OCR on an NVIDIA GPU. Changes take effect on the next read.";
    case prototype::OcrEngine::directml:
        return L"DirectML. Runs OCR on a DirectX 12 GPU. Changes take effect on the next read.";
    case prototype::OcrEngine::vulkan:
        return L"Vulkan. Runs OCR on a Vulkan GPU. Changes take effect on the next read.";
    case prototype::OcrEngine::cpu:
        return L"CPU. Temporarily copies the screen image to system RAM only, never to disk. Changes take effect on the next read.";
    }
    return {};
}
inline constexpr UINT settings_dismiss_message = WM_APP + 152;

class SettingsFlyout
{
  public:
    struct Input
    {
        HWND owner{}, anchor{};
        const ToolbarStyle *style{};
        prototype::UiSettings settings;
        LayoutRect work;
        DWORD affinity{};
        IAccPropServices *properties{};
        std::wstring notice;
        std::wstring model_location;
        unsigned available_ocr_engines{prototype::default_ocr_engines_mask};
        unsigned shortcuts{prototype::all_shortcuts_mask};
        std::function<prototype::ShortcutChange(const prototype::ShortcutSet &, std::optional<unsigned>)> change_shortcuts;
        bool startup_enabled{};
        std::function<bool(bool)> startup_changed;
        bool screenshots{};
        std::function<bool(bool)> screenshots_changed;
        std::function<void(const prototype::UiSettings &, bool)> changed;
    };
    ~SettingsFlyout() { destroy(); }
    [[nodiscard]] bool opened() const noexcept { return popup_ != nullptr; }
    [[nodiscard]] HWND window() const noexcept { return popup_; }
    void open(Input input);
    void close(bool restore_focus);
    bool route(MSG &message);
    void repaint();
    void affinity(DWORD value);
    void model_location(const std::wstring &location);
    void ocr_engines(unsigned available_mask);
    void toggle_advanced();
    void toggle_shortcuts();

  private:
    [[nodiscard]] std::vector<HWND> shortcut_items() const;
    [[nodiscard]] bool is_combo(HWND item) const noexcept;
    void update_shortcut_text();
    [[nodiscard]] std::optional<prototype::Shortcut> selected_chord() const;
    void shortcut_edited();
    void select_shortcut(bool show_status = true);
    void apply_shortcut(bool reset);
    void shortcut_status(const std::wstring &message, bool speak);
    template <std::size_t N>
    void fill(HWND combo, const std::array<prototype::UiChoice, N> &choices, std::int64_t value)
    {
        for (const auto &choice : choices)
            SendMessageW(combo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(choice.label));
        select(combo, choices, value);
    }
    template <std::size_t N>
    void select(HWND combo, const std::array<prototype::UiChoice, N> &choices, std::int64_t value)
    {
        for (std::size_t i = 0; i < N; ++i)
            if (choices[i].milliseconds == value)
                SendMessageW(combo, CB_SETCURSEL, i, 0);
    }
    template <std::size_t N>
    [[nodiscard]] std::int64_t selected(HWND combo, const std::array<prototype::UiChoice, N> &choices) const
    {
        return choices.at(static_cast<std::size_t>(SendMessageW(combo, CB_GETCURSEL, 0, 0))).milliseconds;
    }
    void selection_changed();
    void populate_ocr_engines();
    void ocr_engine_edited(unsigned index);
    void arrange();
    [[nodiscard]] int rule_height() const noexcept { return std::max(1, input_.style->scale(1)); }
    void paint_rules(HDC dc, const RECT &area) const;
    void move_children();
    void scroll_to(int value);
    void ensure_visible(HWND item, HWND following = nullptr);
    [[nodiscard]] HWND line_under(HWND item) const noexcept;
    void destroy() noexcept;
    static LRESULT CALLBACK procedure(HWND window, UINT message, WPARAM wp, LPARAM lp) noexcept;

    Input input_;
    HWND popup_{}, heading_{}, help_{}, help_button_{}, notice_{}, quit_{}, close_{}, extra_models_{}, extra_hint_{}, startup_{}, startup_hint_{}, advanced_{}, advanced_hint_{}, document_{}, model_state_{};
    std::array<HWND, 2> groups_{};
    HWND shortcuts_{}, shortcuts_note_{}, document_keys_note_{}, screenshots_{}, screenshots_hint_{}, cover_{}, cover_hint_{};
    HWND auto_hide_{}, auto_hide_hint_{};
    HWND ocr_engine_label_{}, ocr_engine_hint_{};
    std::array<HWND, prototype::ocr_engine_count> engines_{};
    HWND shortcut_apply_{}, shortcut_reset_{}, shortcut_status_{};
    unsigned shortcut_row_{};
    std::array<HWND, 3> shortcut_labels_{}, shortcut_combos_{};
    std::array<HWND, prototype::shortcut_count> shortcut_rows_{};
    std::array<HWND, prototype::document_keys.size()> document_key_rows_{};
    bool help_open_{}, advanced_open_{}, shortcuts_open_{};
    HFONT heading_font_{}, section_font_{};
    std::array<HWND, 4> labels_{}, combos_{};
    std::vector<std::pair<HWND, LayoutRect>> placed_;
    std::vector<int> rules_;
    int offset_{}, content_height_{}, shortcuts_rule_{-1};
    bool restore_{}, scrolls_{};
    [[nodiscard]] bool square() const noexcept { return scrolls_ || input_.style->palette.high_contrast; }
};
} // namespace okuread::native_ui
