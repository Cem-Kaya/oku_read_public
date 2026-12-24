#include "overlay_view.hpp"
#include <algorithm>
#include <cmath>
#include <utility>

namespace okuread::native_ui
{
namespace
{
// One of the strip's fixed timer IDs (1-10; refresh deadlines start at 256).
constexpr UINT_PTR auto_hide_timer = 8;
} // namespace

unsigned word_count(const SourceLines &source)
{
    unsigned count{};
    for (const auto &line : source.lines)
        count += static_cast<unsigned>(line.words.size());
    return count;
}

std::wstring label(const SourceLine &source)
{
    auto text = source.text();
    std::replace(text.begin(), text.end(), L'\t', L' ');
    return text;
}

void register_class(const wchar_t *name, WNDPROC procedure, HBRUSH brush)
{
    WNDCLASSEXW type{sizeof(type)};
    type.lpfnWndProc = procedure;
    type.hInstance = GetModuleHandleW(nullptr);
    type.lpszClassName = name;
    type.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    type.hbrBackground = brush;
    if (std::wstring_view(name) == control_class)
        okuread::native_app::app_class_icons(type);
    demand(RegisterClassExW(&type) != 0, "Native batch class registration failed.");
}

Application::Application(SourceLines value, CoverageNumbers counts, unsigned control_scale,
                         bool reading_together, bool high_contrast, bool transparent_paper,
                         bool can_refresh, bool fail_publication)
    : grouped(reading_together), force_high_contrast(high_contrast),
      text_only(transparent_paper), test_control_scale(control_scale),
      refreshable(can_refresh), fail_replacement(fail_publication)
{
    view = std::make_unique<Presentation>(std::move(value), counts);
}

Application::~Application()
{
    closing = true;
    preparation.close();
    hide();
    view->block_targets.clear();
    view->reading_hosts.clear();
    view->group_surfaces.clear();
    view->surfaces.clear();
    if (root && IsWindow(root))
        DestroyWindow(root);
    if (font)
        DeleteObject(font);
    if (brand_font)
        DeleteObject(brand_font);
    native::destroy_glyph_font_set(glyph_fonts);
    glyph_font = nullptr;
}

void Application::close_overlay(bool quit)
{
    if (closing_overlay || clearing_view || closing)
        return;
    SetPropW(root, L"OkuRead.Test.CloseSettled", nullptr);
    struct Guard
    {
        bool &value;
        Guard(bool &flag) : value(flag) { value = true; }
        ~Guard() { value = false; }
    } guard{closing_overlay};
    last_read_request = 0;
    if (report_dialog)
        EndDialog(report_dialog, IDCANCEL);
    if (hooks.stop_activation)
        hooks.stop_activation();
    desktop_controls_visible = desktop_manual_refresh = false;
    controls_minimized = false;
    SetPropW(root, L"OkuRead.App.ControlsMinimized", nullptr);
    controls_auto_hidden = false;
    SetPropW(root, L"OkuRead.App.ControlsAutoHidden", nullptr);
    KillTimer(root, auto_hide_timer);
    desktop_changing = false;
    pause_auto(AutoRefreshPolicy::Pause::desktop, false);
    SetPropW(root, L"OkuRead.App.DesktopChanging", nullptr);
    if (publishing)
        SetPropW(root, L"OkuRead.Test.CloseDuringPublication", reinterpret_cast<HANDLE>(1));
    (void)workflow.dispatch(quit ? okuread::prototype::WorkflowCommand::quit : okuread::prototype::WorkflowCommand::close_overlay);
    busy = false;
    stop_refresh_timers();
    auto_request = false;
    auto_refresh.request_abandoned();
    const bool auto_was_on = auto_refresh.enabled();
    auto_refresh.disable();
    if (auto_was_on)
        auto_stopped();
    else
    {
        KillTimer(root, 2);
        auto_properties();
    }
    pause_auto(AutoRefreshPolicy::Pause::user, false);
    pause_control();
    close_settings(false);
    show_drawings = true;
    hide();
    if (hooks.cancel)
        hooks.cancel();
    if (hooks.hide_document)
        hooks.hide_document();
    if (publishing)
        deferred_clear = true;
    else
        clear_view();
    publication_properties();
    SetPropW(root, L"OkuReadLines.Busy", nullptr);
    SetPropW(root, L"OkuReadLines.Ready", reinterpret_cast<HANDLE>(1));
    enable_refresh(!channel_failed);
    SendMessageW(targets, BM_SETCHECK, BST_CHECKED, 0);
    SendMessageW(show_button, BM_SETCHECK, BST_CHECKED, 0);
    SetPropW(root, L"OkuRead.App.ShowText", reinterpret_cast<HANDLE>(1));
    SetPropW(root, L"OkuReadLines.ReadingTargets", nullptr);
    announce(workflow.brief());
    close_settled();
    if (quit)
    {
        closing = true;
        if (hooks.quit)
            hooks.quit();
        PostQuitMessage(0);
    }
}

bool Application::leave_virtual_desktop()
{
    if (desktop_changing)
        return true;
    if (publishing || clearing_view || closing_overlay || closing)
        return false;
    desktop_controls_visible = !controls_minimized && (IsWindowVisible(root) || workflow.overlay_open());
    desktop_changing = true;
    last_read_request = 0;
    if (report_dialog)
        EndDialog(report_dialog, IDCANCEL);
    desktop_manual_refresh = false;
    pause_auto(AutoRefreshPolicy::Pause::desktop, true);
    (void)workflow.virtual_desktop_changed();
    busy = false;
    auto_request = false;
    read_clock = {};
    stop_refresh_timers();
    auto_refresh.request_abandoned();
    end_preparation();
    close_settings(false);
    hide_text();
    ShowWindow(root, SW_HIDE);
    if (hooks.cancel)
        hooks.cancel();
    if (hooks.hide_document)
        hooks.hide_document();
    clear_view();
    publication_properties();
    pause_control();
    SetPropW(root, L"OkuReadLines.Busy", nullptr);
    SetPropW(root, L"OkuReadLines.Ready", reinterpret_cast<HANDLE>(1));
    enable_refresh(!channel_failed);
    SetPropW(root, L"OkuRead.App.DesktopChanging", reinterpret_cast<HANDLE>(1));
    return true;
}

void Application::enter_virtual_desktop()
{
    if (!desktop_changing || closing)
        return;
    desktop_changing = false;
    SetPropW(root, L"OkuRead.App.DesktopChanging", nullptr);
    pause_auto(AutoRefreshPolicy::Pause::desktop, false);
    if (screenshots)
        demand(capture_policy(WDA_NONE), "Virtual desktop screenshot policy failed.");
    else if (!check_idle_exclusion())
    {
        desktop_manual_refresh = false;
        ShowWindow(root, SW_SHOWNOACTIVATE);
        return;
    }
    if (desktop_controls_visible)
        ShowWindow(root, SW_SHOWNOACTIVATE);
    const bool requested = desktop_manual_refresh;
    desktop_manual_refresh = false;
    if (requested || (auto_refresh.enabled() && !workflow.paused()))
    {
        auto_request = !requested;
        refresh_request();
    }
    else if (desktop_controls_visible)
    {
        announce(workflow.paused() ? L"Paused" : L"Desktop changed · Refresh to read");
    }
}

void Application::minimize_controls()
{
    close_settings(false);
    controls_minimized = true;
    controls_auto_hidden = false;
    SetPropW(root, L"OkuRead.App.ControlsAutoHidden", nullptr);
    KillTimer(root, auto_hide_timer);
    exclusions();
    SetPropW(root, L"OkuRead.App.ControlsMinimized", reinterpret_cast<HANDLE>(1));
    const bool can_restore = okuread::prototype::shortcut_registered(shortcut_mask, okuread::prototype::ShortcutAction::show_controls);
    announce(okuread::prototype::minimized_line(can_restore, tray_available, preferences.shortcuts));
    ShowWindow(root, SW_HIDE);
}

void Application::show_controls(bool focus)
{
    // Auto-hide is undone like Minimize: Show controls says where the person is.
    const bool was_minimized = controls_minimized || controls_auto_hidden;
    controls_minimized = false;
    SetPropW(root, L"OkuRead.App.ControlsMinimized", nullptr);
    if (preparation.opened())
    {
        if (!IsWindowVisible(root))
            ShowWindow(root, SW_SHOWNOACTIVATE);
        if (focus)
            preparation.focus();
        return;
    }
    (void)workflow.dispatch(okuread::prototype::WorkflowCommand::show_controls);
    ShowWindow(root, focus ? SW_SHOWNORMAL : SW_SHOWNOACTIVATE);
    if (focus)
    {
        SetForegroundWindow(root);
        SetFocus(resting_focus());
    }
    exclusions();
    if (was_minimized)
        announce(description());
    strip_shown();
}

okuread::prototype::AutoHideFacts Application::auto_hide_facts() const
{
    using okuread::prototype::WorkflowState;
    okuread::prototype::AutoHideFacts facts;
    facts.enabled = preferences.auto_hide_controls && auto_hide_limit().count() > 0;
    facts.overlay_open = workflow.overlay_open();
    facts.strip_shown = root && IsWindowVisible(root);
    facts.minimized = controls_minimized;
    facts.leaving = closing || closing_overlay || desktop_changing;
    // Hide only over drawn text at rest: a manual read, Pause, an empty or
    // failed read and text that could not be drawn keep the strip and its line.
    // Automatic reads leave the strip as it is.
    const auto *snapshot = workflow.snapshot();
    const auto state = workflow.state();
    facts.settled = snapshot && snapshot->visual_available && !publishing && !clearing_view &&
                    (state == WorkflowState::ready || (state == WorkflowState::busy && busy && auto_request));
    facts.settings_open = flyout.opened() || reporting || update_question; // Report an issue's question counts as a popup.
    facts.setup_open = preparation.opened();
    if (private_desktop)
    {
        // The private test desktop has no keyboard or pointer. Its tests state use instead.
        facts.keyboard_inside = GetPropW(root, L"OkuRead.Test.KeyboardInside") != nullptr;
        facts.pointer_inside = GetPropW(root, L"OkuRead.Test.PointerInside") != nullptr;
        return facts;
    }
    if (const auto front = GetForegroundWindow(); front && root)
        facts.keyboard_inside = front == root || GetAncestor(front, GA_ROOTOWNER) == root;
    POINT pointer{};
    RECT strip{};
    facts.pointer_inside = root && GetCursorPos(&pointer) && GetWindowRect(root, &strip) && PtInRect(&strip, pointer);
    return facts;
}

std::chrono::milliseconds Application::auto_hide_limit() const
{
    // Private tests choose their own idle time; without one the strip never
    // hides there, so generated UI checks keep it in view.
    if (private_desktop)
        return std::chrono::milliseconds(std::min<UINT_PTR>(60000, reinterpret_cast<UINT_PTR>(GetPropW(root, L"OkuRead.Test.AutoHideMs"))));
    return okuread::prototype::auto_hide_idle;
}

void Application::arm_auto_hide()
{
    if (!root || closing)
        return;
    const auto limit = auto_hide_limit();
    if (!preferences.auto_hide_controls || limit.count() <= 0)
    {
        KillTimer(root, auto_hide_timer);
        return;
    }
    const auto poll = std::clamp<std::int64_t>(limit.count() / 4, 50, okuread::prototype::auto_hide_poll.count());
    (void)SetTimer(root, auto_hide_timer, static_cast<UINT>(poll), nullptr);
}

void Application::auto_hide_tick()
{
    using Step = okuread::prototype::AutoHideStep;
    const auto step = okuread::prototype::auto_hide_step(auto_hide_facts());
    SetPropW(root, L"OkuRead.App.AutoHideStep", reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(step) + 1));
    if (step == Step::stop)
    {
        KillTimer(root, auto_hide_timer);
        return;
    }
    const auto now = steady_now();
    if (step == Step::wait)
    {
        strip_active_since = now;
        return;
    }
    if (!okuread::prototype::auto_hide_due(std::chrono::duration_cast<std::chrono::milliseconds>(now - strip_active_since), auto_hide_limit()))
        return;
    KillTimer(root, auto_hide_timer);
    // As Minimize does: text under the strip is unclipped first, the way back is
    // said (once per run), then the strip hides. Overlay text, reading hosts,
    // Read document and Auto refresh are untouched.
    controls_auto_hidden = true;
    SetPropW(root, L"OkuRead.App.ControlsAutoHidden", reinterpret_cast<HANDLE>(1));
    const auto hides = reinterpret_cast<UINT_PTR>(GetPropW(root, L"OkuRead.App.AutoHides"));
    SetPropW(root, L"OkuRead.App.AutoHides", reinterpret_cast<HANDLE>(hides + 1));
    exclusions();
    if (!std::exchange(auto_hide_said, true))
    {
        const bool can_show = okuread::prototype::shortcut_registered(shortcut_mask, okuread::prototype::ShortcutAction::show_controls);
        announce(okuread::prototype::auto_hidden_line(can_show, tray_available, preferences.shortcuts));
    }
    ShowWindow(root, SW_HIDE);
}

// Every path that shows the strip comes here through WM_SHOWWINDOW (sent before
// it is visible), and Show controls too when the strip was already visible.
void Application::strip_shown()
{
    if (update_pending)
        PostMessageW(root, WM_TIMER, updates::retry_timer, 0);
    if (controls_auto_hidden)
    {
        controls_auto_hidden = false;
        SetPropW(root, L"OkuRead.App.ControlsAutoHidden", nullptr);
        const bool can_show = okuread::prototype::shortcut_registered(shortcut_mask, okuread::prototype::ShortcutAction::show_controls);
        if (status && control_text(status) == okuread::prototype::auto_hidden_line(can_show, tray_available, preferences.shortcuts))
            set_status(description(), false);
    }
    strip_active_since = steady_now();
    arm_auto_hide();
}

void Application::auto_hide_changed()
{
    SetPropW(root, L"OkuRead.App.AutoHide", reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(preferences.auto_hide_controls)));
    if (preferences.auto_hide_controls)
    {
        strip_active_since = steady_now();
        arm_auto_hide();
        return;
    }
    KillTimer(root, auto_hide_timer);
    // Off: a strip that hid itself comes back without taking the keyboard.
    // Close, Minimize, a desktop change and Pause keep their own rules.
    if (controls_auto_hidden && workflow.overlay_open() && !desktop_changing && !closing && !closing_overlay)
    {
        ShowWindow(root, SW_SHOWNOACTIVATE);
        exclusions();
    }
    controls_auto_hidden = false;
    SetPropW(root, L"OkuRead.App.ControlsAutoHidden", nullptr);
}

bool Application::share_screenshots(bool enabled)
{
    screenshot_testing = false;
    try
    {
        screenshots_allowed(enabled);
    }
    catch (...)
    {
        screenshots = false;
        (void)capture_policy(WDA_EXCLUDEFROMCAPTURE);
        flyout.affinity(WDA_EXCLUDEFROMCAPTURE);
    }
    SetPropW(root, L"OkuRead.App.ScreenshotsShared", reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(screenshots)));
    if (hooks.capture_changed)
        hooks.capture_changed();
    return screenshots == enabled;
}

// A session without a composited desktop may reject display affinity. It can
// still host the empty controls, but no read may run until exclusion succeeds.
bool Application::check_idle_exclusion()
{
    DWORD failure{};
    capture_blocked = !capture_policy(WDA_EXCLUDEFROMCAPTURE, &failure);
    SetPropW(root, L"OkuRead.App.CaptureBlocked", reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(capture_blocked)));
    SetPropW(root, L"OkuRead.App.ExclusionError", reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(failure)));
    if (capture_blocked)
    {
        if (auto_refresh.enabled())
            set_auto_refresh(false);
        if (hooks.automatic_hint_allowed)
            hooks.automatic_hint_allowed(false);
        announce(L"Windows cannot exclude OkuRead from capture \u00b7 Reading is off. Refresh to try again.");
    }
    return !capture_blocked;
}

void Application::screenshots_allowed(bool allowed)
{
    screenshots = allowed;
    const DWORD policy = allowed && !busy ? WDA_NONE : WDA_EXCLUDEFROMCAPTURE;
    demand(capture_policy(policy), "Native capture policy failed.");
    flyout.affinity(policy);
    SetWindowTextW(root, window_title().c_str());
    if (testing_label)
    {
        SetWindowTextW(testing_label, testing_notice().c_str());
        ShowWindow(testing_label, testing_notice().empty() ? SW_HIDE : SW_SHOW);
        layout_toolbar();
    }
}

LRESULT CALLBACK Application::procedure(HWND window, UINT message, WPARAM wp, LPARAM lp) noexcept
{
    auto *self = reinterpret_cast<Application *>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (message == WM_NCCREATE)
    {
        self = static_cast<Application *>(reinterpret_cast<CREATESTRUCTW *>(lp)->lpCreateParams);
        self->root = window;
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    }
    if (!self)
        return DefWindowProcW(window, message, wp, lp);
    try
    {
        if (self->hooks.message && self->hooks.message(message, wp, lp))
            return 0;
        switch (message)
        {
        case WM_NOTIFY: {
            auto *info = reinterpret_cast<NMTTDISPINFOW *>(lp);
            if (self->hints && info && info->hdr.hwndFrom == self->hints && info->hdr.code == TTN_GETDISPINFOW)
            {
                self->hint_text = self->hint_for(reinterpret_cast<HWND>(info->lParam));
                info->lpszText = self->hint_text.data();
                info->hinst = nullptr;
                return 0;
            }
            break;
        }
        case WM_EXITSIZEMOVE:
            self->hint_style();
            break;
        case WM_SHOWWINDOW:
            if (!wp && self->hints)
                SendMessageW(self->hints, TTM_POP, 0, 0);
            if (wp && !self->closing)
                self->strip_shown();
            break;
        case WM_ENTERMENULOOP:
        case WM_EXITMENULOOP:
            okuread::native_app::capture_exposure().note(okuread::native_app::CaptureExposure::menu);
            break;
        case WM_ENTERSIZEMOVE:
            self->control_placed = true;
            break;
        case refresh_message:
            if (self->publishing)
            {
                self->deferred_refresh = true;
                return 0;
            }
            if (self->hooks.take && !self->closing)
                self->receive_refresh();
            return 0;
        case WM_TIMER:
            if (wp == 6)
            {
                KillTimer(window, 6);
                PostMessageW(window, WM_APP + 191, 0, 0);
                return 0;
            }
            if (wp == 2)
            {
                KillTimer(window, 2);
                self->auto_tick();
                return 0;
            }
            if (wp == auto_hide_timer)
            {
                self->auto_hide_tick();
                return 0;
            }
            if (wp == 7)
            {
                KillTimer(window, 7);
                const auto expected = std::exchange(self->slow_read_token, std::nullopt);
                const auto active = self->workflow.active_request();
                if (self->busy && !self->auto_request && !self->preparation.opened() &&
                    !self->publishing && !self->closing && expected && active && *active == *expected)
                {
                    self->announce(L"Still reading · Pause to stop");
                    const auto said = reinterpret_cast<UINT_PTR>(GetPropW(window, L"OkuRead.App.SlowReadSaid"));
                    SetPropW(window, L"OkuRead.App.SlowReadSaid", reinterpret_cast<HANDLE>(said + 1));
                }
                return 0;
            }
            if (self->busy && !self->publishing && !self->closing)
            {
                if (const auto token = self->refresh_deadline.expired(wp, self->workflow.active_request()))
                    self->fail_refresh(*token, self->preparation.opened() ? okuread::prototype::WorkflowFailure::setup
                                                                         : okuread::prototype::WorkflowFailure::timed_out, true);
            }
            return 0;
        case WM_COMMAND:
            if (LOWORD(wp) == minimize_id) { self->minimize_controls(); return 0; }
            if (LOWORD(wp) == update_id) { self->ask_update(true); return 0; }
            if (LOWORD(wp) == report_id) { self->report_issue(); return 0; }
            if (LOWORD(wp) == refresh_id) { self->refresh_request(); return 0; }
            if (LOWORD(wp) == pause_id) { self->toggle_pause(); return 0; }
            if (LOWORD(wp) == document_id && self->hooks.document)
            {
                if (lp && reinterpret_cast<HWND>(lp) != self->flyout.window())
                    return 0;
                self->close_settings(false);
                self->hooks.document();
                return 0;
            }
            if (LOWORD(wp) == more_id) { self->open_settings(); return 0; }
            if (LOWORD(wp) == auto_refresh_id && self->auto_button) { self->set_auto_refresh(SendMessageW(self->auto_button, BM_GETCHECK, 0, 0) == BST_CHECKED); return 0; }
            if (LOWORD(wp) == show_text_id && self->show_button) { self->set_show_text(SendMessageW(self->show_button, BM_GETCHECK, 0, 0) == BST_CHECKED); return 0; }
            if (LOWORD(wp) == quit_id) { self->close_overlay(true); return 0; }
            if (LOWORD(wp) == close_id) { SendMessageW(window, WM_CLOSE, 0, 0); return 0; }
            if (LOWORD(wp) == targets_id) { self->set_mode(self->hold_requested()); return 0; }
            break;
        case toolbar_focus_message:
            self->ensure_toolbar_control(reinterpret_cast<HWND>(wp));
            return 0;
        case private_toolbar_focus_message:
            if (okuread::prototype::on_isolated_test_desktop())
            {
                const auto child = reinterpret_cast<HWND>(wp);
                if (child && GetParent(child) == window && IsWindowEnabled(child))
                    SetFocus(child);
            }
            return 0;
        case WM_MOUSEWHEEL:
            if (self->toolbar_viewport_height)
            {
                self->scroll_toolbar_to(self->toolbar_scroll - GET_WHEEL_DELTA_WPARAM(wp) * self->style.scale(48) / WHEEL_DELTA);
                return 0;
            }
            break;
        case WM_VSCROLL:
            if (self->toolbar_viewport_height)
            {
                SCROLLINFO info{sizeof(info), SIF_ALL};
                GetScrollInfo(window, SB_VERT, &info);
                const auto page = std::max(1, self->toolbar_viewport_height - self->style.scale(24));
                switch (LOWORD(wp))
                {
                case SB_LINEUP: self->scroll_toolbar_to(self->toolbar_scroll - self->style.scale(48)); break;
                case SB_LINEDOWN: self->scroll_toolbar_to(self->toolbar_scroll + self->style.scale(48)); break;
                case SB_PAGEUP: self->scroll_toolbar_to(self->toolbar_scroll - page); break;
                case SB_PAGEDOWN: self->scroll_toolbar_to(self->toolbar_scroll + page); break;
                case SB_TOP: self->scroll_toolbar_to(0); break;
                case SB_BOTTOM: self->scroll_toolbar_to(self->toolbar.height); break;
                case SB_THUMBPOSITION:
                case SB_THUMBTRACK: self->scroll_toolbar_to(info.nTrackPos); break;
                default: break;
                }
                return 0;
            }
            break;
        case settings_dismiss_message:
            self->focus_settings = wp == 0 && GetForegroundWindow() != window;
            self->close_settings(wp != 0 || GetForegroundWindow() == window);
            return 0;
        case WM_ERASEBKGND:
            if (self->style.window)
            {
                RECT area{};
                GetClientRect(window, &area);
                paint_shell(reinterpret_cast<HDC>(wp), area, self->style, self->style.palette.high_contrast ? 0 : 24);
                return 1;
            }
            break;
        case WM_PAINT:
            if (self->style.window)
            {
                PAINTSTRUCT paint{};
                const auto dc = BeginPaint(window, &paint);
                RECT area{};
                GetClientRect(window, &area);
                paint_shell(dc, area, self->style, self->style.palette.high_contrast ? 0 : 24);
                EndPaint(window, &paint);
                return 0;
            }
            break;
        case WM_PRINTCLIENT:
            if (self->style.window)
            {
                RECT area{};
                GetClientRect(window, &area);
                paint_shell(reinterpret_cast<HDC>(wp), area, self->style, self->style.palette.high_contrast ? 0 : 24);
                return 0;
            }
            break;
        case WM_NCHITTEST: {
            POINT point{static_cast<short>(LOWORD(lp)), static_cast<short>(HIWORD(lp))};
            ScreenToClient(window, &point);
            if (point.y >= 0 && point.y < self->toolbar.brand.bottom() - self->toolbar_scroll &&
                (self->toolbar.brand_alone ||
                 point.x < (self->toolbar.report.width ? self->toolbar.report.x : self->toolbar.minimize.x)))
                return HTCAPTION;
            break;
        }
        case WM_CTLCOLORSTATIC:
            if (self->style.window)
            {
                const auto child = reinterpret_cast<HWND>(lp);
                const bool secondary = child == self->testing_label || child == self->brand_label;
                SetTextColor(reinterpret_cast<HDC>(wp), colorref(secondary ? self->style.palette.muted : self->style.palette.text));
                SetBkColor(reinterpret_cast<HDC>(wp), colorref(self->style.palette.window));
                return reinterpret_cast<LRESULT>(self->style.window);
            }
            break;
        case WM_THEMECHANGED:
            self->apply_theme();
            break;
        case WM_SETTINGCHANGE:
            if (self->toolbar.width)
            {
                self->close_settings(true);
                self->apply_theme();
                self->rescale_controls(static_cast<int>(GetDpiForWindow(window)));
            }
            break;
        case WM_DPICHANGED:
            okuread::native_app::app_window_icons(window);
            if (self->toolbar.width)
            {
                self->close_settings(false);
                const auto *suggested = reinterpret_cast<const RECT *>(lp);
                SetWindowPos(window, nullptr, suggested->left, suggested->top, suggested->right - suggested->left, suggested->bottom - suggested->top, SWP_NOZORDER | SWP_NOACTIVATE);
                self->rescale_controls(HIWORD(wp));
                return 0;
            }
            break;
        case WM_SETFOCUS:
            if (self->focus_settings && self->more_button)
            {
                self->focus_settings = false;
                SetFocus(self->more_button);
                return 0;
            }
            if (const auto target = self->resting_focus(); target != window)
                SetFocus(target);
            return 0;
        case WM_CLOSE:
            self->close_overlay();
            return 0;
        case WM_DESTROY:
            if (!self->closing)
                PostQuitMessage(0);
            return 0;
        case WM_NCDESTROY:
            self->root = nullptr;
            SetWindowLongPtrW(window, GWLP_USERDATA, 0);
            break;
        case WM_SYSCOMMAND:
            if ((wp & 0xfff0) == SC_MINIMIZE)
            {
                self->minimize_controls();
                return 0;
            }
            break;
        case WM_WINDOWPOSCHANGED:
            if (!self->closing)
                self->exclusions();
            break;
        case WM_SYSCOLORCHANGE:
            if (self->publishing)
            {
                self->palette_pending = true;
                const auto count = reinterpret_cast<UINT_PTR>(GetPropW(window, L"OkuRead.Test.PaletteDeferred"));
                SetPropW(window, L"OkuRead.Test.PaletteDeferred", reinterpret_cast<HANDLE>(count + 1));
            }
            else
                self->refresh_palette();
            self->set_mode(self->hold_requested());
            self->apply_theme();
            break;
        case WM_DISPLAYCHANGE:
            self->close_overlay();
            (void)self->workflow.invalidate(okuread::prototype::WorkflowInvalidation::display_changed);
            self->announce(self->workflow.brief());
            return 0;
        default:
            break;
        }
    }
    catch (...)
    {
        if (self->diagnostics_enabled)
            native::report_failure();
        self->hide();
        PostQuitMessage(1);
        return 0;
    }
    return DefWindowProcW(window, message, wp, lp);
}

void Application::publication_messages()
{
    if (!publishing)
        return;
    MSG message{};
    const auto began = GetTickCount64();
    for (unsigned count = 0; count < 16 && GetTickCount64() - began < 2 && PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE); ++count)
    {
        if (message.message == WM_QUIT)
        {
            PostQuitMessage(static_cast<int>(message.wParam));
            break;
        }
        dispatch_message(message);
    }
}

void Application::dispatch_message(MSG &message)
{
    if (preparation.route(message))
        return;
    if (flyout.route(message))
        return;
    if (message.message == WM_SYSCHAR && (message.wParam == L'p' || message.wParam == L'P') && workflow.paused() &&
        (message.hwnd == root || IsChild(root, message.hwnd)))
    {
        toggle_pause();
        return;
    }
    if (message.message == WM_KEYDOWN && message.wParam == VK_RETURN && focus_parked && GetFocus() == root)
        return;
    if (message.message == WM_KEYDOWN && message.wParam == VK_F6 && preparation.opened() &&
        (message.hwnd == root || IsChild(root, message.hwnd)))
    {
        preparation.focus();
        return;
    }
    if (message.message == WM_KEYDOWN)
    {
        if (message.wParam == VK_RETURN && (GetFocus() == targets || GetFocus() == auto_button || GetFocus() == show_button))
        {
            SendMessageW(GetFocus(), BM_CLICK, 0, 0);
            return;
        }
        const std::array<HWND, 6> items{pause_button, refresh, auto_button, targets, show_button, more_button};
        const auto current = std::find(items.begin(), items.end(), GetFocus());
        if (current != items.end() && (message.wParam == VK_LEFT || message.wParam == VK_RIGHT || message.wParam == VK_UP || message.wParam == VK_DOWN || message.wParam == VK_HOME || message.wParam == VK_END))
        {
            const int direction = message.wParam == VK_LEFT || message.wParam == VK_UP ? -1 : 1;
            int index = message.wParam == VK_HOME ? -1 : message.wParam == VK_END ? static_cast<int>(items.size()) : static_cast<int>(current - items.begin());
            const int step = message.wParam == VK_HOME ? 1 : message.wParam == VK_END ? -1 : direction;
            for (std::size_t count = 0; count < items.size(); ++count)
            {
                index = (index + step + static_cast<int>(items.size())) % static_cast<int>(items.size());
                if (IsWindowEnabled(items[index]))
                {
                    SetFocus(items[index]);
                    break;
                }
            }
            return;
        }
    }
    if (message.message == WM_KEYDOWN && message.wParam == VK_RETURN && GetFocus() != close &&
        (GetFocus() == refresh || GetFocus() == root || GetFocus() == targets || GetFocus() == auto_button || GetFocus() == show_button))
    {
        if (refreshable)
        {
            refresh_request();
            return;
        }
        const auto ignored = reinterpret_cast<UINT_PTR>(GetPropW(root, L"OkuReadLines.EnterIgnored"));
        SetPropW(root, L"OkuReadLines.EnterIgnored", reinterpret_cast<HANDLE>(ignored + 1));
        return;
    }
    if (message.message == WM_KEYDOWN && message.wParam == VK_RETURN &&
        (GetFocus() == more_button || GetFocus() == pause_button || GetFocus() == report_button || GetFocus() == update_button ||
         GetFocus() == minimize_button || GetFocus() == close))
    {
        SendMessageW(GetFocus(), BM_CLICK, 0, 0);
        return;
    }
    if (message.message == WM_KEYDOWN && message.wParam == VK_ESCAPE)
    {
        SendMessageW(root, WM_CLOSE, 0, 0);
        return;
    }
    if (!IsDialogMessageW(root, &message))
    {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
}

int Application::run(bool reserved)
{
    LARGE_INTEGER began{}, frequency{};
    QueryPerformanceCounter(&began);
    QueryPerformanceFrequency(&frequency);
    if (!view->source.lines.empty())
        view->source.validate();
    if (!start_hidden)
        (void)workflow.dispatch(okuread::prototype::WorkflowCommand::show_controls);
    native::diagnostic_stage(3);
    register_class(control_class, procedure, GetSysColorBrush(COLOR_WINDOW));
    register_class(line_class, Surface::procedure);
    register_class(plane_class, DefWindowProcW);
    if (grouped)
    {
        winrt::check_hresult(CoCreateInstance(CLSID_AccPropServices, nullptr, CLSCTX_INPROC_SERVER,
                                              __uuidof(IAccPropServices), names.put_void()));
        register_class(native::block_class, native::ReadingHost::procedure,
                       static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
    }
    MONITORINFO primary{sizeof(primary)};
    demand(GetMonitorInfoW(MonitorFromPoint({0, 0}, MONITOR_DEFAULTTOPRIMARY), &primary) != FALSE, "Native control monitor missing.");
    const auto monitor = view->source.lines.empty()
                             ? SourceBox{primary.rcMonitor.left, primary.rcMonitor.top, primary.rcMonitor.right - primary.rcMonitor.left, primary.rcMonitor.bottom - primary.rcMonitor.top}
                             : view->source.lines.front().monitor;
    RECT hint{monitor.x, monitor.y, static_cast<LONG>(monitor.right()), static_cast<LONG>(monitor.bottom())};
    MONITORINFO information{sizeof(information)};
    demand(GetMonitorInfoW(MonitorFromRect(&hint, MONITOR_DEFAULTTONEAREST), &information) != FALSE,
           "Native batch control monitor is unavailable.");
    const auto work = information.rcWork;
    native::diagnostic_stage(4);
    const auto title = window_title();
    root = CreateWindowExW(WS_EX_TOPMOST | WS_EX_APPWINDOW, control_class,
                           title.c_str(), WS_POPUP | WS_SYSMENU | WS_CLIPCHILDREN, work.left,
                           work.top, 1, 1, nullptr, nullptr, GetModuleHandleW(nullptr), this);
    demand(root != nullptr, "Native batch control root failed.");
    okuread::native_app::app_window_icons(root);
    const auto dpi = GetDpiForWindow(root);
    const double text_scale = control_text_scale();
    const auto font_height = static_cast<int>(std::lround(MulDiv(11, dpi, 72) * text_scale));
    SetPropW(root, L"OkuReadLines.ControlScalePercent",
             reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(std::lround(text_scale * 100))));
    font = CreateFontW(-font_height, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0,
                       DEFAULT_QUALITY, DEFAULT_PITCH, L"Segoe UI");
    brand_font = CreateFontW(-font_height, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0,
                             DEFAULT_QUALITY, DEFAULT_PITCH, L"Segoe UI");
    native::diagnostic_stage(5);
    glyph_fonts = native::create_glyph_font_set(-32);
    glyph_font = glyph_fonts.fonts[0];
    demand(font && glyph_font, "Native batch fonts failed.");
    native::prepare_glyph_font_set(glyph_fonts);
    const auto desc = this->description();
    namespace labels = okuread::prototype::workflow_labels;
    if (refreshable)
        refresh = CreateWindowExW(0, L"BUTTON", labels::refresh.text, WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON,
                                  0, 0, 1, 1, root, reinterpret_cast<HMENU>(static_cast<UINT_PTR>(refresh_id)), GetModuleHandleW(nullptr), nullptr);
    status = CreateWindowExW(0, L"STATIC", desc.c_str(), WS_CHILD | WS_VISIBLE | SS_LEFT | SS_NOPREFIX, 0, 0,
                             1, 1, root, reinterpret_cast<HMENU>(static_cast<UINT_PTR>(status_id)),
                             GetModuleHandleW(nullptr), nullptr);
    targets = CreateWindowExW(
        0, L"BUTTON", labels::click_through.text, WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX | BS_MULTILINE, 0, 0, 1,
        1, root, reinterpret_cast<HMENU>(static_cast<UINT_PTR>(targets_id)), GetModuleHandleW(nullptr), nullptr);
    close = CreateWindowExW(
        0, L"BUTTON", labels::close_overlay.text, WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON | BS_MULTILINE, 0, 0, 1, 1,
        root, reinterpret_cast<HMENU>(static_cast<UINT_PTR>(close_id)), GetModuleHandleW(nullptr), nullptr);
    const auto button = [&](const wchar_t *text, unsigned id, DWORD kind = BS_PUSHBUTTON) {
        return CreateWindowExW(0, L"BUTTON", text, WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_MULTILINE | kind, 0, 0, 1, 1,
                               root, reinterpret_cast<HMENU>(static_cast<UINT_PTR>(id)), GetModuleHandleW(nullptr), nullptr);
    };
    more_button = button(labels::settings.text, more_id);
    minimize_button = button(labels::minimize.text, minimize_id);
    report_button = button(labels::report_issue.text, report_id);
    update_button = button(L"I&nstall update", update_id);
    ShowWindow(update_button, SW_HIDE);
    pause_button = button(labels::pause.text, pause_id);
    auto_button = button(labels::auto_refresh.text, auto_refresh_id, BS_AUTOCHECKBOX);
    show_button = button(labels::show_text.text, show_text_id, BS_AUTOCHECKBOX);
    brand_label = CreateWindowExW(0, L"STATIC", L"OkuRead", WS_CHILD | WS_VISIBLE | SS_LEFT | SS_CENTERIMAGE | SS_NOPREFIX, 0, 0, 1, 1, root, nullptr, GetModuleHandleW(nullptr), nullptr);
    testing_label = CreateWindowExW(0, L"STATIC", testing_notice().c_str(), WS_CHILD | SS_LEFT | SS_NOPREFIX, 0, 0, 1, 1, root, reinterpret_cast<HMENU>(static_cast<UINT_PTR>(1012)), GetModuleHandleW(nullptr), nullptr);
    ShowWindow(testing_label, testing_notice().empty() ? SW_HIDE : SW_SHOW);
    demand(status && targets && close && (!refreshable || refresh) &&
               pause_button && more_button && minimize_button && update_button && report_button && auto_button && show_button && brand_label && testing_label,
           "Native application controls failed.");
    SendMessageW(targets, BM_SETCHECK, BST_CHECKED, 0);
    SendMessageW(show_button, BM_SETCHECK, BST_CHECKED, 0);
    HWND previous = HWND_TOP;
    // Tab order: the six actions, then the header buttons from left to right.
    for (const auto child : {brand_label, status, pause_button, refresh, auto_button, targets, show_button, more_button, update_button, report_button, minimize_button, close})
    {
        SetWindowPos(child, previous, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        previous = child;
    }
    auto_refresh.interval(std::chrono::milliseconds(test_auto_interval_ms ? test_auto_interval_ms : preferences.interval_ms), steady_now());
    for (const auto child : {status, targets, close, pause_button, more_button, minimize_button, update_button, report_button, auto_button, show_button, testing_label})
        SendMessageW(child, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
    if (refresh)
        SendMessageW(refresh, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
    SendMessageW(brand_label, WM_SETFONT, reinterpret_cast<WPARAM>(brand_font ? brand_font : font), TRUE);
    style.fonts(font, font_height, static_cast<int>(dpi));
    apply_theme();
    set_control_icon(refresh, L'\xE72C');
    set_control_icon(pause_button, L'\xE769');
    set_control_icon(more_button, L'\xE713');
    set_control_icon(close, L'\xE711');
    set_control_icon(minimize_button, L'\xE921');
    set_control_icon(update_button, L'\xE896'); // Segoe MDL2 Assets "Download".
    set_control_icon(report_button, L'\xEBE8'); // Segoe MDL2 Assets "Bug".
    compact_label(auto_button, L"&Auto");
    compact_label(more_button, L"");
    paint_as(refresh, ControlKind::compact_primary, style);
    for (const auto child : {pause_button, more_button})
        paint_as(child, ControlKind::compact, style);
    paint_as(close, ControlKind::icon_button, style);
    paint_as(minimize_button, ControlKind::icon_button, style);
    paint_as(update_button, ControlKind::download, style);
    paint_as(report_button, ControlKind::icon_button, style);
    for (const auto child : {auto_button, targets, show_button})
        paint_as(child, ControlKind::compact_toggle, style);
    SetPropW(root, L"OkuRead.App.ShowText", reinterpret_cast<HANDLE>(1));
    SetPropW(root, L"OkuRead.App.CoverLetters", reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(preferences.cover_letters)));
    private_desktop = okuread::prototype::on_isolated_test_desktop();
    SetPropW(root, L"OkuRead.App.AutoHide", reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(preferences.auto_hide_controls)));
    SetPropW(root, L"OkuRead.App.PreferredBackend", reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(static_cast<unsigned>(preferences.ocr_engine))));
    auto_properties();
    if (names)
    {
        VARIANT polite{};
        polite.vt = VT_I4;
        polite.lVal = 1;
        (void)names->SetHwndProp(status, static_cast<DWORD>(OBJID_CLIENT), CHILDID_SELF, LiveSetting_Property_GUID, polite);
    }
    create_hints();
    shortcut_hints(okuread::prototype::all_shortcuts_mask);
    layout_toolbar();
    BOOL cues = FALSE;
    SystemParametersInfoW(SPI_GETKEYBOARDCUES, 0, &cues, 0);
    if (!cues)
        SendMessageW(root, WM_CHANGEUISTATE, MAKEWPARAM(UIS_SET, UISF_HIDEACCEL), 0);
    const bool empty_strip = !screenshots && view->source.lines.empty();
    if (!empty_strip)
        demand(SetWindowDisplayAffinity(root, screenshots ? WDA_NONE : WDA_EXCLUDEFROMCAPTURE) != FALSE, "Native batch control screenshot policy failed.");
    build_surfaces();
    native::diagnostic_stage(8);
    exclusions();
    LARGE_INTEGER ready{};
    QueryPerformanceCounter(&ready);
    SetPropW(root, L"OkuReadLines.CreateUs",
             reinterpret_cast<HANDLE>(
                 static_cast<UINT_PTR>((ready.QuadPart - began.QuadPart) * 1000000 / frequency.QuadPart)));
    SetPropW(root, L"OkuReadLines.GdiObjects",
             reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS))));
    SetPropW(root, L"OkuReadLines.UserObjects",
             reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(GetGuiResources(GetCurrentProcess(), GR_USEROBJECTS))));
    SetPropW(root, L"OkuReadLines.Count", reinterpret_cast<HANDLE>(view->source.lines.size()));
    SetPropW(root, L"OkuReadLines.Blocks", reinterpret_cast<HANDLE>(view->block_targets.size()));
    SetPropW(root, L"OkuReadLines.Grouped", reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(grouped)));
    SetPropW(root, L"OkuReadLines.TextOnly", reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(text_only)));
    SetPropW(root, L"OkuReadLines.RecognizedWords",
             reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(view->coverage.recognized)));
    SetPropW(root, L"OkuReadLines.UncertainWords",
             reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(view->coverage.uncertain)));
    native::diagnostic_stage(9);
    if (empty_strip)
        check_idle_exclusion();
    else
        screenshots_allowed(screenshots);
    if (hooks.ready)
        hooks.ready(root);
    if (capture_blocked)
    {
        start_hidden = false;
        check_idle_exclusion();
    }
    if (!start_hidden)
    {
        ShowWindow(root, SW_SHOWNORMAL);
        SetFocus(refresh ? refresh : targets);
    }
    if (reserved)
        SetForegroundWindow(root);
    SetPropW(root, L"OkuReadLines.Ready", reinterpret_cast<HANDLE>(1));
    MSG message{};
    BOOL received{};
    while ((received = GetMessageW(&message, nullptr, 0, 0)) > 0)
        dispatch_message(message);
    return received < 0 ? 2 : static_cast<int>(message.wParam);
}
} // namespace okuread::native_ui
