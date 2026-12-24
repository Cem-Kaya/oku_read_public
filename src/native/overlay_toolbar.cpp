#include "overlay_view.hpp"
#include <okuread/prototype/snapshot_limits.hpp>
#include <winrt/Windows.UI.h>
#include <winrt/Windows.UI.ViewManagement.h>
#include <algorithm>
#include <cmath>

namespace okuread::native_ui
{
namespace
{
using okuread::prototype::ShortcutAction;
// The one map from a strip control to the global shortcut its hints name and
// the label whose help it extends. Minimize has its own help (minimize_help).
struct KeyedControl
{
    HWND control;
    ShortcutAction action;
    const okuread::prototype::WorkflowLabel *label;
};
[[nodiscard]] std::array<KeyedControl, 8> keyed_controls(const Application &app)
{
    namespace labels = okuread::prototype::workflow_labels;
    return {{{app.pause_button, ShortcutAction::pause, &labels::pause},
             {app.refresh, ShortcutAction::refresh, &labels::refresh},
             {app.auto_button, ShortcutAction::auto_refresh, &labels::auto_refresh},
             {app.targets, ShortcutAction::click_through, &labels::click_through},
             {app.show_button, ShortcutAction::show_text, &labels::show_text},
             {app.more_button, ShortcutAction::settings, &labels::settings},
             {app.minimize_button, ShortcutAction::show_controls, nullptr},
             {app.close, ShortcutAction::toggle_overlay, &labels::close_overlay}}};
}
} // namespace

std::wstring Application::window_title() const
{
    using namespace okuread::prototype;
    std::wstring title = shortcut_registered(shortcut_mask, ShortcutAction::toggle_overlay)
                             ? L"OkuRead — " + shortcut_of(preferences.shortcuts, ShortcutAction::toggle_overlay).chord()
                             : L"OkuRead";
    if (screenshots && screenshot_testing)
        title += L" (screenshots allowed)";
    if (diagnostics_enabled)
        title += L" (numeric diagnostics on)";
    return title;
}

std::wstring Application::testing_notice() const
{
    std::wstring text = screenshots && screenshot_testing ? L"Screenshot testing on" : L"";
    if (diagnostics_enabled)
    {
        if (!text.empty())
            text += L" \u00b7 ";
        text += L"Numeric diagnostics on";
    }
    return text;
}

std::wstring Application::description() const
{
    auto text = workflow.brief();
    if (workflow.hold_clicks() && workflow.overlay_open() && !workflow.paused() && !busy)
        text += L" · Clicks on words";
    return text;
}

std::wstring Application::transcript() const
{
    std::wstring text;
    for (const auto &line : view->source.lines)
    {
        if (!text.empty())
            text += L'\n';
        text += label(line);
    }
    return text;
}

void Application::set_status(const std::wstring &text, bool speak)
{
    if (control_text(status) != text)
    {
        SetWindowTextW(status, text.c_str());
        if (toolbar.width)
            fit_status();
        if (hooks.status_changed)
            hooks.status_changed();
    }
    if (speak)
    {
        NotifyWinEvent(EVENT_OBJECT_NAMECHANGE, status, OBJID_CLIENT, CHILDID_SELF);
        NotifyWinEvent(EVENT_SYSTEM_ALERT, status, OBJID_CLIENT, CHILDID_SELF);
        NotifyWinEvent(EVENT_OBJECT_LIVEREGIONCHANGED, status, OBJID_CLIENT, CHILDID_SELF);
        const auto spoken = reinterpret_cast<UINT_PTR>(GetPropW(root, L"OkuRead.App.StatusSpoken"));
        SetPropW(root, L"OkuRead.App.StatusSpoken", reinterpret_cast<HANDLE>(spoken + 1));
    }
}

void Application::shortcut_hints(unsigned available)
{
    shortcut_mask = available;
    if (root)
        SetPropW(root, L"OkuRead.App.ShortcutHints", reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(available)));
    if (root && !GetPropW(root, L"OkuRead.Latency.OwnerMode"))
        SetWindowTextW(root, window_title().c_str());
    if (!names)
        return;
    using namespace okuread::prototype;
    const auto set = [&](HWND control, const MSAAPROPID &property, const std::wstring &value) {
        (void)names->SetHwndPropStr(control, static_cast<DWORD>(OBJID_CLIENT), CHILDID_SELF, property, value.c_str());
    };
    for (const auto &item : keyed_controls(*this))
    {
        if (!item.control)
            continue;
        const bool enabled = shortcut_registered(available, item.action);
        if (!item.label)
        {
            const auto back = minimize_help(enabled, tray_available, preferences.shortcuts);
            set(item.control, PROPID_ACC_DESCRIPTION, back);
            set(item.control, HelpText_Property_GUID, back);
            continue;
        }
        const auto chord = shortcut_of(preferences.shortcuts, item.action).chord();
        set(item.control, PROPID_ACC_DESCRIPTION, control_help(*item.label, chord, enabled, HelpFor::description));
        set(item.control, HelpText_Property_GUID, control_help(*item.label, chord, enabled, HelpFor::help_text));
        set(item.control, AcceleratorKey_Property_GUID, enabled ? chord : L"");
    }
    if (update_button)
    {
        const auto help = L"Review the available OkuRead update. WinGet installs it only if you choose Yes.";
        set(update_button, PROPID_ACC_DESCRIPTION, help);
        set(update_button, HelpText_Property_GUID, help);
    }
    // Report an issue has no global shortcut: its help says what it asks first.
    if (report_button)
    {
        const std::wstring help = okuread::prototype::workflow_labels::report_issue.help;
        set(report_button, PROPID_ACC_DESCRIPTION, help);
        set(report_button, HelpText_Property_GUID, help);
    }
}

void Application::create_hints()
{
    INITCOMMONCONTROLSEX classes{sizeof(classes), ICC_WIN95_CLASSES};
    if (!InitCommonControlsEx(&classes))
        return;
    hints = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOPMOST | WS_EX_TOOLWINDOW, TOOLTIPS_CLASSW, nullptr, WS_POPUP | TTS_ALWAYSTIP | TTS_NOPREFIX,
                            CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, root, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!hints)
        return;
    DWORD actual{};
    if (!SetWindowDisplayAffinity(hints, WDA_EXCLUDEFROMCAPTURE) ||
        !GetWindowDisplayAffinity(hints, &actual) || actual != WDA_EXCLUDEFROMCAPTURE)
    {
        DestroyWindow(hints);
        hints = nullptr;
        return;
    }
    const auto tools = keyed_controls(*this);
    std::array<HWND, std::tuple_size_v<decltype(tools)> + 2> hinted{};
    std::transform(tools.begin(), tools.end(), hinted.begin(), [](const KeyedControl &item) { return item.control; });
    hinted[tools.size()] = update_button;
    hinted.back() = report_button;
    for (const auto control : hinted)
    {
        if (!control)
            continue;
        TOOLINFOW tool{};
        tool.cbSize = TTTOOLINFOW_V2_SIZE;
        tool.uFlags = TTF_IDISHWND | TTF_SUBCLASS;
        tool.hwnd = root;
        tool.uId = reinterpret_cast<UINT_PTR>(control);
        tool.lParam = reinterpret_cast<LPARAM>(control);
        tool.lpszText = LPSTR_TEXTCALLBACKW;
        if (!SendMessageW(hints, TTM_ADDTOOLW, 0, reinterpret_cast<LPARAM>(&tool)))
        {
            DestroyWindow(hints);
            hints = nullptr;
            return;
        }
    }
    SendMessageW(hints, TTM_SETDELAYTIME, TTDT_AUTOPOP, 30000);
    hint_style();
}

void Application::hint_style()
{
    if (!hints)
        return;
    SendMessageW(hints, WM_SETFONT, reinterpret_cast<WPARAM>(font), FALSE);
    const auto &p = style.palette;
    SendMessageW(hints, TTM_SETTIPBKCOLOR, p.high_contrast ? GetSysColor(COLOR_INFOBK) : colorref(p.control), 0);
    SendMessageW(hints, TTM_SETTIPTEXTCOLOR, p.high_contrast ? GetSysColor(COLOR_INFOTEXT) : colorref(p.text), 0);
    const auto pad = style.scale(6);
    RECT margin{pad, pad / 2, pad, pad / 2};
    SendMessageW(hints, TTM_SETMARGIN, 0, reinterpret_cast<LPARAM>(&margin));
    MONITORINFO monitor{sizeof(monitor)};
    if (GetMonitorInfoW(MonitorFromWindow(root, MONITOR_DEFAULTTONEAREST), &monitor))
        SendMessageW(hints, TTM_SETMAXTIPWIDTH, 0, std::max<LONG>(1, usable_work(monitor.rcWork).width / 2));
}

std::wstring Application::hint_for(HWND control) const
{
    using namespace okuread::prototype;
    auto text = control_text(control);
    std::erase(text, L'&');
    const auto controls = keyed_controls(*this);
    const auto item = std::find_if(controls.begin(), controls.end(), [&](const auto &c) { return c.control == control; });
    if (item == controls.end() || !shortcut_registered(shortcut_mask, item->action))
        return text;
    const auto chord = shortcut_of(preferences.shortcuts, item->action).chord();
    if (control == minimize_button && preparation.opened())
        return text + L" (" + chord + L" focuses Cancel)";
    return text + L" (" + chord + (control == minimize_button ? L" shows them again)" : L")");
}

void Application::enable_refresh(bool value)
{
    if (!refresh)
        return;
    const bool focused = GetFocus() == refresh;
    if ((IsWindowEnabled(refresh) != FALSE) != value)
        EnableWindow(refresh, value);
    if (!value && focused)
    {
        focus_parked = true;
        SetFocus(root);
    }
    else if (value && focus_parked)
    {
        focus_parked = false;
        if (GetFocus() == root && GetActiveWindow() == root && IsWindowVisible(root))
            SetFocus(resting_focus());
    }
}

HWND Application::resting_focus() const
{
    if (workflow.paused() && pause_button && IsWindowEnabled(pause_button))
        return pause_button;
    if (refresh && IsWindowEnabled(refresh))
        return refresh;
    return root;
}

std::wstring Application::setup_line() const
{
    std::wstring line = L"One-time setup";
    line += okuread::prototype::shortcut_registered(shortcut_mask, ShortcutAction::show_controls)
                ? L" · " + okuread::prototype::shortcut_of(preferences.shortcuts, ShortcutAction::show_controls).chord() + L" for Cancel"
                : L" · F6 for Cancel";
    return line;
}

void Application::preparation_update(okuread::RequestToken token, const okuread::prototype::PreparationProgress &progress)
{
    if (!busy || closing || !workflow.accepts(token) || workflow.active_request() != token)
        return;
    progress.validate();
    if (!preparation_started)
    {
        preparation_started = true;
        arm_refresh_deadline(token, 1205000);
    }
    SetPropW(root, L"OkuRead.App.PreparationComponent", reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(progress.component)));
    SetPropW(root, L"OkuRead.App.PreparationComponents", reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(progress.components)));
    SetPropW(root, L"OkuRead.App.PreparationPhase", reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(progress.phase)));
    if (progress.finished())
    {
        preparation.close();
        SetPropW(root, L"OkuRead.App.PreparationOpen", nullptr);
        arm_refresh_deadline(token, 125000);
        announce(L"Setup finished · Reading the screen");
        return;
    }
    MONITORINFO monitor{sizeof(monitor)};
    demand(GetMonitorInfoW(MonitorFromWindow(root, MONITOR_DEFAULTTONEAREST), &monitor) != FALSE, "Preparation work area unavailable.");
    const bool opening = !preparation.opened();
    set_status(setup_line(), opening);
    preparation.update(root, style, names.get(), usable_work(monitor.rcWork), progress);
    if (opening)
    {
        const auto shows = reinterpret_cast<UINT_PTR>(GetPropW(root, L"OkuRead.App.PreparationShows"));
        SetPropW(root, L"OkuRead.App.PreparationShows", reinterpret_cast<HANDLE>(shows + 1));
    }
    SetPropW(root, L"OkuRead.App.PreparationOpen", reinterpret_cast<HANDLE>(1));
}

void Application::focus_strip_from_setup()
{
    if (!root)
        return;
    controls_minimized = false;
    SetPropW(root, L"OkuRead.App.ControlsMinimized", nullptr);
    ShowWindow(root, SW_SHOWNORMAL);
    SetForegroundWindow(root);
    SetFocus(resting_focus());
    exclusions();
}

void Application::end_preparation() noexcept
{
    preparation.close();
    preparation_started = false;
    if (root)
        SetPropW(root, L"OkuRead.App.PreparationOpen", nullptr);
}

void Application::cancel_preparation()
{
    if (!preparation.opened() || !busy)
        return;
    const auto active = workflow.active_request();
    if (!active || !workflow.accepts(*active))
    {
        end_preparation();
        return;
    }
    const bool focused = GetForegroundWindow() == preparation.window();
    if (auto_refresh.enabled())
    {
        auto_refresh.disable();
        auto_stopped();
    }
    fail_refresh(*active, okuread::prototype::WorkflowFailure::setup_cancelled, true);
    if (focused)
        show_controls();
}

bool Application::hold_requested() const
{
    return SendMessageW(targets, BM_GETCHECK, 0, 0) != BST_CHECKED;
}

bool Application::system_light() noexcept
{
    try
    {
        return winrt::Windows::UI::ViewManagement::UISettings().GetColorValue(winrt::Windows::UI::ViewManagement::UIColorType::Background).R > 127;
    }
    catch (...)
    {
        return false;
    }
}

void Application::shape_toolbar()
{
    if (style.palette.high_contrast)
        SetWindowRgn(root, nullptr, TRUE);
    else
        round_window(root, style.scale(24));
}

void Application::apply_theme()
{
    style.apply(resolve_palette(appearance_choice(), system_light(), system_contrast(force_high_contrast)));
    const auto stored = [](Rgb c) { return reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(0x1000000U | colorref(c))); };
    SetPropW(root, L"OkuRead.Test.TextColor", stored(style.palette.text));
    SetPropW(root, L"OkuRead.Test.WindowColor", stored(style.palette.window));
    caption_theme(root, style.palette);
    hint_style();
    if (toolbar.width)
        shape_toolbar();
    RedrawWindow(root, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
    flyout.repaint();
    preparation.reflow();
}

void Application::close_settings(bool restore_focus)
{
    if (!flyout.opened())
        return;
    flyout.close(restore_focus);
    SetPropW(root, L"OkuRead.App.SettingsFocus", reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(GetFocus() ? GetDlgCtrlID(GetFocus()) : 0)));
    SetPropW(root, L"OkuRead.App.SettingsOpen", nullptr);
    pause_auto(AutoRefreshPolicy::Pause::settings, false);
}

void Application::open_settings()
{
    if (flyout.opened())
    {
        close_settings(true);
        return;
    }
    MONITORINFO info{sizeof(info)};
    demand(GetMonitorInfoW(MonitorFromWindow(root, MONITOR_DEFAULTTONEAREST), &info) != FALSE, "Settings work area unavailable.");
    pause_auto(AutoRefreshPolicy::Pause::settings, true);
    SettingsFlyout::Input in;
    in.owner = root;
    in.anchor = more_button;
    in.style = &style;
    in.settings = preferences;
    in.work = usable_work(info.rcWork);
    in.affinity = screenshots && !busy ? WDA_NONE : WDA_EXCLUDEFROMCAPTURE;
    in.properties = names.get();
    if (screenshots && screenshot_testing)
        in.notice = L"Screenshot testing is on. Exclusion returns before every read.";
    in.screenshots = screenshots;
    in.screenshots_changed = [this](bool enabled) { return share_screenshots(enabled); };
    in.changed = [this](const okuread::prototype::UiSettings &value, bool) { preferences_changed(value); };
    in.startup_enabled = hooks.startup_enabled && hooks.startup_enabled();
    in.startup_changed = hooks.startup_changed;
    in.model_location = models_text;
    if (hooks.available_backends)
        ocr_engines_mask = okuread::prototype::engine_availability(hooks.available_backends());
    if (root)
        SetPropW(root, L"OkuRead.App.AvailableBackends", reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(ocr_engines_mask)));
    in.available_ocr_engines = ocr_engines_mask;
    in.shortcuts = shortcut_mask;
    in.change_shortcuts = hooks.change_shortcuts;
    flyout.open(std::move(in));
    SetPropW(root, L"OkuRead.App.SettingsOpen", reinterpret_cast<HANDLE>(1));
}

void Application::ocr_engines_available(unsigned mask)
{
    ocr_engines_mask = okuread::prototype::engine_availability(mask);
    if (root)
        SetPropW(root, L"OkuRead.App.AvailableBackends", reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(ocr_engines_mask)));
    flyout.ocr_engines(ocr_engines_mask);
}

void Application::preferences_changed(const okuread::prototype::UiSettings &value)
{
    const bool appearance_changed = value.appearance != preferences.appearance;
    const bool cover_changed = value.cover_letters != preferences.cover_letters;
    const bool auto_hide_toggled = value.auto_hide_controls != preferences.auto_hide_controls;
    const bool ocr_engine_changed = value.ocr_engine != preferences.ocr_engine;
    preferences = value;
    if (auto_hide_toggled)
        auto_hide_changed();
    if (cover_changed)
    {
        SetPropW(root, L"OkuRead.App.CoverLetters", reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(value.cover_letters)));
        if (publishing)
            palette_pending = true;
        else
            refresh_palette();
    }
    if (ocr_engine_changed)
        SetPropW(root, L"OkuRead.App.PreferredBackend", reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(static_cast<unsigned>(value.ocr_engine))));
    if (!test_auto_interval_ms)
        auto_refresh.interval(std::chrono::milliseconds(value.interval_ms), steady_now());
    if (appearance_changed)
        apply_theme();
    apply_retention();
    if (hooks.preferences)
        hooks.preferences();
    if (ocr_engine_changed && hooks.prefer_backend)
        hooks.prefer_backend(static_cast<unsigned>(value.ocr_engine));
}

LayoutRect Application::usable_work(RECT work) const noexcept
{
    LayoutRect result{work.left, work.top, work.right - work.left, work.bottom - work.top};
    if (test_work.cx)
        result.width = std::min<int>(result.width, test_work.cx);
    if (test_work.cy)
        result.height = std::min<int>(result.height, test_work.cy);
    return result;
}

void Application::align_status_vertical(int measured_height)
{
    if (!status)
        return;
    const bool center = measured_height <= status_line && toolbar.status.height > status_line;
    const auto current = GetWindowLongPtrW(status, GWL_STYLE);
    const auto next = center ? (current | SS_CENTERIMAGE) : (current & ~static_cast<LONG_PTR>(SS_CENTERIMAGE));
    if (next != current)
    {
        SetWindowLongPtrW(status, GWL_STYLE, next);
        InvalidateRect(status, nullptr, TRUE);
    }
}

void Application::fit_status()
{
    const auto dc = GetDC(root);
    int height{};
    {
        GdiPick picked(dc, style.font);
        height = text_extent(dc, control_text(status), std::max(toolbar.status.width, 1)).cy;
    }
    ReleaseDC(root, dc);
    const int floor_height = toolbar.status.y == toolbar.brand.y ? std::max(status_line, toolbar.brand.height) : status_line;
    if (height > toolbar.status.height || (height < toolbar.status.height && toolbar.status.height > floor_height))
        layout_toolbar();
    else
        align_status_vertical(height);
}

void Application::place_toolbar_controls()
{
    const auto place = [&](HWND item, const LayoutRect &box) {
        MoveWindow(item, box.x, box.y - toolbar_scroll, box.width, box.height, TRUE);
    };
    place(status, toolbar.status);
    place(brand_label, toolbar.brand);
    place(pause_button, toolbar.pause);
    place(minimize_button, toolbar.minimize);
    if (available_update && (GetWindowLongPtrW(update_button, GWL_STYLE) & WS_VISIBLE))
        place(update_button, toolbar.update);
    if (report_button)
        place(report_button, toolbar.report);
    if (testing_label && !testing_notice().empty())
        place(testing_label, testing_box);
    const std::array<HWND, 3> commands{refresh, more_button, close};
    const std::array<HWND, 3> switches{auto_button, targets, show_button};
    for (std::size_t i = 0; i < commands.size(); ++i)
        place(commands[i], toolbar.commands[i]);
    for (std::size_t i = 0; i < switches.size(); ++i)
        place(switches[i], toolbar.switches[i]);
}

void Application::scroll_toolbar_to(int position)
{
    const auto value = std::clamp(position, 0, std::max(0, toolbar.height - toolbar_viewport_height));
    if (value == toolbar_scroll)
        return;
    toolbar_scroll = value;
    SCROLLINFO info{sizeof(info), SIF_POS};
    info.nPos = value;
    SetScrollInfo(root, SB_VERT, &info, TRUE);
    place_toolbar_controls();
    InvalidateRect(root, nullptr, TRUE);
}

void Application::ensure_toolbar_control(HWND child)
{
    if (!toolbar.width || !child || GetParent(child) != root)
        return;
    RECT box{};
    GetWindowRect(child, &box);
    MapWindowPoints(nullptr, root, reinterpret_cast<POINT *>(&box), 2);
    if (box.top < 0)
        scroll_toolbar_to(toolbar_scroll + box.top);
    else if (box.bottom > toolbar_viewport_height)
        scroll_toolbar_to(toolbar_scroll + box.bottom - toolbar_viewport_height);
}

void Application::layout_toolbar()
{
    const std::array<HWND, 6> tiles{pause_button, refresh, auto_button, targets, show_button, more_button};
    MONITORINFO monitor{sizeof(monitor)};
    demand(GetMonitorInfoW(MonitorFromWindow(root, MONITOR_DEFAULTTONEAREST), &monitor) != FALSE, "Control work area unavailable.");
    const auto work = usable_work(monitor.rcWork);
    const auto dc = GetDC(root);
    {
        GdiPick picked(dc, style.font);
        const auto dpi = static_cast<int>(GetDpiForWindow(root));
        RECT frame{0, 0, 100, 100};
        AdjustWindowRectExForDpi(&frame, static_cast<DWORD>(GetWindowLongPtrW(root, GWL_STYLE)) & ~WS_VSCROLL, FALSE, WS_EX_TOPMOST | WS_EX_APPWINDOW, static_cast<UINT>(dpi));
        const int chrome_width = (frame.right - frame.left) - 100, chrome_height = (frame.bottom - frame.top) - 100;
        StripInput in;
        in.padding = style.scale(10);
        in.gap = style.scale(4);
        in.available_width = work.width - chrome_width;
        for (std::size_t i = 0; i < tiles.size(); ++i)
            in.tiles.widths.push_back(compact_width(dc, style, tiles[i], i >= 2 && i <= 4));
        in.tiles.widths[0] = std::max<int>(in.tiles.widths[0], text_extent(dc, L"Resume").cx + style.scale(26) + text_extent(dc, L"M").cy);
        in.tiles.height = [&](std::size_t i, int width) { return compact_height(dc, style, tiles[i], width, i >= 2 && i <= 4); };
        {
            GdiPick picked_brand(dc, brand_font ? brand_font : style.font);
            in.brand_width = text_extent(dc, L"OkuRead").cx + style.scale(8);
            in.brand_height = text_extent(dc, L"M").cy;
        }
        in.close_size = std::max(style.scale(28), in.brand_height + style.scale(4));
        in.close_floor = style.scale(28);
        in.report = report_button != nullptr;
        in.update = available_update.has_value() && (GetWindowLongPtrW(update_button, GWL_STYLE) & WS_VISIBLE);
        const auto status_value = control_text(status);
        const auto longest = L"Ready \u00b7 " + std::to_wstring(snapshot_limits::recognized_words) + L" words";
        const auto base_width = text_extent(dc, longest).cx;
        in.status_width = std::clamp(text_extent(dc, status_value).cx, base_width, 2 * base_width);
        status_line = text_extent(dc, L"M").cy;
        in.status_row_height = status_line;
        in.status_height = [&](int width) { return text_extent(dc, status_value, std::max(width, 1)).cy; };
        const auto measure_strip = [&](const StripInput &input) {
            auto result = strip_layout(input);
            const auto notice = testing_notice();
            if (!notice.empty())
            {
                const int width = result.width - 2 * input.padding;
                const int height = text_extent(dc, notice, std::max(width, 1)).cy;
                testing_box = {input.padding, result.height - input.padding + input.gap, width, height};
                result.height = testing_box.bottom() + input.padding;
            }
            return result;
        };
        toolbar = measure_strip(in);
        const auto maximum_height = std::max(1, work.height - chrome_height);
        const bool scroll = toolbar.height > maximum_height;
        const auto scroll_width = scroll ? GetSystemMetricsForDpi(SM_CXVSCROLL, static_cast<UINT>(dpi)) : 0;
        if (scroll)
        {
            in.available_width -= scroll_width;
            toolbar = measure_strip(in);
        }
        align_status_vertical(in.status_height(std::max(toolbar.status.width, 1)));
        toolbar_viewport_height = std::min(toolbar.height, maximum_height);
        toolbar_scroll = std::clamp(toolbar_scroll, 0, std::max(0, toolbar.height - toolbar_viewport_height));
        ShowScrollBar(root, SB_VERT, scroll);
        SCROLLINFO scrolling{sizeof(scrolling), SIF_RANGE | SIF_PAGE | SIF_POS};
        scrolling.nMax = toolbar.height - 1;
        scrolling.nPage = static_cast<UINT>(toolbar_viewport_height);
        scrolling.nPos = toolbar_scroll;
        SetScrollInfo(root, SB_VERT, &scrolling, TRUE);
        RECT old{};
        GetWindowRect(root, &old);
        const int fw = toolbar.width + chrome_width + scroll_width, fh = toolbar_viewport_height + chrome_height;
        SetPropW(root, L"OkuRead.App.ToolbarFits", reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(fh <= work.height && fw <= work.width)));
        SetPropW(root, L"OkuRead.App.ToolbarScrolls", reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(scroll)));
        const auto x = std::clamp<int>(old.left, work.x, std::max(work.x, work.right() - fw));
        const auto y = std::clamp<int>(old.top, work.y, std::max(work.y, work.bottom() - fh));
        SetWindowPos(root, nullptr, x, y, fw, fh, SWP_NOZORDER | SWP_NOACTIVATE);
        shape_toolbar();
    }
    ReleaseDC(root, dc);
    place_toolbar_controls();
}

double Application::control_text_scale() const
{
    if (test_control_scale)
        return std::clamp(test_control_scale / 100.0, 1.0, 2.25);
    try
    {
        return std::clamp(winrt::Windows::UI::ViewManagement::UISettings().TextScaleFactor(), 1.0, 2.25);
    }
    catch (const winrt::hresult_error &)
    {
        return 1.0;
    }
}

void Application::rescale_controls(int dpi)
{
    const auto height = static_cast<int>(std::lround(MulDiv(11, dpi, 72) * control_text_scale()));
    const auto replacement = CreateFontW(-height, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0, DEFAULT_QUALITY, DEFAULT_PITCH, L"Segoe UI");
    demand(replacement != nullptr, "Native control font failed.");
    const auto next_brand = CreateFontW(-height, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0, DEFAULT_QUALITY, DEFAULT_PITCH, L"Segoe UI");
    const auto previous = font;
    font = replacement;
    style.fonts(font, height, dpi);
    const auto previous_brand = brand_font;
    if (next_brand)
        brand_font = next_brand;
    for (const auto child : {status, testing_label, refresh, pause_button, more_button, minimize_button, update_button, report_button, close, auto_button, targets, show_button})
        SendMessageW(child, WM_SETFONT, reinterpret_cast<WPARAM>(font), FALSE);
    SendMessageW(brand_label, WM_SETFONT, reinterpret_cast<WPARAM>(brand_font ? brand_font : font), FALSE);
    hint_style();
    if (previous)
        DeleteObject(previous);
    if (previous_brand && previous_brand != brand_font)
        DeleteObject(previous_brand);
    SetPropW(root, L"OkuReadLines.ControlScalePercent", reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(std::lround(control_text_scale() * 100))));
    layout_toolbar();
    RedrawWindow(root, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
    preparation.reflow();
}
} // namespace okuread::native_ui
