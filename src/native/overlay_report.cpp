// Report an issue (decision 0027): one question on every use, then either
// nothing, a GitHub link alone, or pictures of every monitor on the clipboard
// followed by the link. OkuRead submits nothing, has no GitHub credentials and
// makes no network request; the browser opens a fixed https address.
//
// Order of the pictures path, all on this UI thread while `reporting` holds
// off every read: the question is answered and destroyed, nothing reads or
// publishes, every OkuRead window is verified excluded from capture, the
// composition barrier composes every recorded exposure, the capture runs once
// and the previous screenshot policy comes back (or stays excluded if it
// cannot). Private desktops and fixtures ask the question but never capture,
// copy or open a browser.
#include "overlay_view.hpp"
#include "report_capture.hpp"
#include "report_consent.hpp"
#include "report_issue.hpp"
#include <shellapi.h>
#include <algorithm>

namespace okuread::native_ui
{
namespace
{
// The browser only ever receives the draft link report_issue_url() builds.
static_assert(report_url_prefix == issue_report::new_issue_url);
static_assert(report_url_limit == issue_report::maximum_url_length);

constexpr int question_with_id = 1301, question_without_id = 1302, question_heading_id = 1303, question_body_id = 1304;

struct Question
{
    Application &app;
    const wchar_t *title, *heading_text, *message;
    const wchar_t *first_label, *second_label, *cancel_label, *first_help, *second_help, *cancel_help;
    const wchar_t *open_property;
    int choice{IDCANCEL};
    HWND window{}, heading{}, body{}, with{}, without{}, cancel{};
};

// A dialog template with no controls: the children are stock controls made in
// WM_INITDIALOG, sized from the strip's own font, DPI and text scale.
struct alignas(DWORD) QuestionTemplate
{
    DLGTEMPLATE header{};
    WORD menu{}, type{}, title{};
};

void describe(const Question &question, HWND control, const wchar_t *help) noexcept
{
    if (!question.app.names || !control)
        return;
    for (const auto &property : {PROPID_ACC_DESCRIPTION, HelpText_Property_GUID})
        (void)question.app.names->SetHwndPropStr(control, static_cast<DWORD>(OBJID_CLIENT), CHILDID_SELF, property, help);
}

void forget(const Question &question) noexcept
{
    if (!question.app.names)
        return;
    MSAAPROPID properties[]{PROPID_ACC_DESCRIPTION, HelpText_Property_GUID};
    for (const auto control : {question.with, question.without, question.cancel})
        if (control)
            (void)question.app.names->ClearHwndProps(control, static_cast<DWORD>(OBJID_CLIENT), CHILDID_SELF, properties,
                                                     static_cast<int>(std::size(properties)));
}

[[nodiscard]] std::wstring plain(const wchar_t *label)
{
    std::wstring text(label);
    std::erase(text, L'&');
    return text;
}

void build_question(Question &q)
{
    auto &app = q.app;
    const auto dialog = q.window;
    const auto &style = app.style;
    SetWindowTextW(dialog, q.title);
    caption_theme(dialog, style.palette);
    const auto instance = GetModuleHandleW(nullptr);
    const auto child = [&](const wchar_t *type, const wchar_t *text, DWORD flags, int id) {
        const auto made = CreateWindowExW(0, type, text, WS_CHILD | WS_VISIBLE | flags, 0, 0, 1, 1, dialog,
                                          reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), instance, nullptr);
        demand(made != nullptr, "Question control failed.");
        SendMessageW(made, WM_SETFONT, reinterpret_cast<WPARAM>(app.font), FALSE);
        return made;
    };

    MONITORINFO monitor{sizeof(monitor)};
    demand(GetMonitorInfoW(MonitorFromWindow(app.root, MONITOR_DEFAULTTONEAREST), &monitor) != FALSE,
           "Question work area unavailable.");
    const auto work = app.usable_work(monitor.rcWork);
    RECT frame{0, 0, 100, 100};
    AdjustWindowRectExForDpi(&frame, static_cast<DWORD>(GetWindowLongPtrW(dialog, GWL_STYLE)), FALSE,
                             static_cast<DWORD>(GetWindowLongPtrW(dialog, GWL_EXSTYLE)), GetDpiForWindow(dialog));
    const int chrome_width = (frame.right - frame.left) - 100, chrome_height = (frame.bottom - frame.top) - 100;
    const int pad = style.scale(16), gap = style.scale(10);

    const auto dc = GetDC(dialog);
    int line{}, content{}, heading_height{}, body_height{}, total{};
    std::array<int, 3> button_heights{};
    const std::array<const wchar_t *, 3> labels{q.first_label, q.second_label, q.cancel_label};
    {
        GdiPick picked(dc, app.font);
        line = text_extent(dc, L"M").cy;
        // About 30 lines of the strip's text wide, never wider than the work area.
        content = std::max(1, std::min(line * 30, work.width - chrome_width - 2 * pad));
        body_height = text_extent(dc, q.message, content).cy;
        for (std::size_t i = 0; i < labels.size(); ++i)
            if (labels[i])
                button_heights[i] = button_height(dc, style, plain(labels[i]), content, false);
        {
            GdiPick bold(dc, app.brand_font ? app.brand_font : app.font);
            heading_height = text_extent(dc, q.heading_text, content).cy;
        }
    }
    ReleaseDC(dialog, dc);
    const int buttons = button_heights[0] + button_heights[1] + button_heights[2] + (q.second_label ? 2 : 1) * gap;
    total = pad + heading_height + gap + body_height + 2 * gap + buttons + pad;
    const int room = std::max(1, work.height - chrome_height);
    // Very large text on a small display: the explanation scrolls in a
    // read-only box (still in the tab order) and the choices stay whole.
    const bool scrolls = total > room;
    if (scrolls)
    {
        body_height = std::max(line, room - (total - body_height));
        total = pad + heading_height + gap + body_height + 2 * gap + buttons + pad;
    }

    q.heading = child(L"STATIC", q.heading_text, SS_LEFT | SS_NOPREFIX, question_heading_id);
    SendMessageW(q.heading, WM_SETFONT, reinterpret_cast<WPARAM>(app.brand_font ? app.brand_font : app.font), FALSE);
    q.body = scrolls ? child(L"EDIT", q.message, WS_TABSTOP | WS_VSCROLL | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL,
                             question_body_id)
                     : child(L"STATIC", q.message, SS_LEFT | SS_NOPREFIX | SS_EDITCONTROL, question_body_id);
    q.with = child(L"BUTTON", q.first_label, WS_TABSTOP | WS_GROUP | BS_PUSHBUTTON | BS_MULTILINE, question_with_id);
    if (q.second_label)
        q.without = child(L"BUTTON", q.second_label, WS_TABSTOP | BS_PUSHBUTTON | BS_MULTILINE, question_without_id);
    q.cancel = child(L"BUTTON", q.cancel_label, WS_TABSTOP | BS_DEFPUSHBUTTON | BS_MULTILINE, IDCANCEL);
    paint_as(q.with, ControlKind::push, style);
    if (q.without)
        paint_as(q.without, ControlKind::push, style);
    paint_as(q.cancel, ControlKind::primary, style); // The default: the one Enter chooses.
    describe(q, q.with, q.first_help);
    describe(q, q.without, q.second_help);
    // Some screen readers only announce the initially focused button.
    const auto help = std::wstring(q.cancel_help) + L" " + q.message;
    describe(q, q.cancel, help.c_str());

    int y = pad;
    MoveWindow(q.heading, pad, y, content, heading_height, FALSE);
    y += heading_height + gap;
    MoveWindow(q.body, pad, y, content, body_height, FALSE);
    y += body_height + 2 * gap;
    const std::array<HWND, 3> choices{q.with, q.without, q.cancel};
    for (std::size_t i = 0; i < choices.size(); ++i)
    {
        if (!choices[i])
            continue;
        MoveWindow(choices[i], pad, y, content, button_heights[i], FALSE);
        y += button_heights[i] + gap;
    }
    const int width = std::min(content + 2 * pad + chrome_width, work.width);
    const int height = std::min(total + chrome_height, work.height);
    const int x = work.x + std::max(0, (work.width - width) / 2);
    const int top = work.y + std::max(0, (work.height - height) / 2);
    SetWindowPos(dialog, HWND_TOPMOST, x, top, width, height, SWP_NOACTIVATE);
    SendMessageW(dialog, DM_SETDEFID, IDCANCEL, 0);
}

INT_PTR CALLBACK question_procedure(HWND dialog, UINT message, WPARAM wp, LPARAM lp) noexcept
{
    auto *q = reinterpret_cast<Question *>(GetWindowLongPtrW(dialog, DWLP_USER));
    try
    {
        switch (message)
        {
        case WM_INITDIALOG: {
            q = reinterpret_cast<Question *>(lp);
            SetWindowLongPtrW(dialog, DWLP_USER, lp);
            q->window = dialog;
            q->app.report_dialog = dialog;
            // Excluded before its first show, like every OkuRead window, so the
            // question never reaches a read or the report pictures.
            DWORD actual{};
            if (!SetWindowDisplayAffinity(dialog, WDA_EXCLUDEFROMCAPTURE) || !GetWindowDisplayAffinity(dialog, &actual) ||
                actual != WDA_EXCLUDEFROMCAPTURE)
                okuread::native_app::capture_exposure().note(okuread::native_app::CaptureExposure::transition);
            build_question(*q);
            SetPropW(q->app.root, q->open_property, reinterpret_cast<HANDLE>(1));
            SetFocus(q->cancel);
            return FALSE;
        }
        case WM_COMMAND:
            if (!q)
                break;
            switch (LOWORD(wp))
            {
            case question_with_id:
                q->choice = question_with_id;
                EndDialog(dialog, 1);
                return TRUE;
            case question_without_id:
                q->choice = question_without_id;
                EndDialog(dialog, 1);
                return TRUE;
            case IDCANCEL:
                q->choice = IDCANCEL;
                EndDialog(dialog, 1);
                return TRUE;
            default:
                break;
            }
            break;
        case WM_CTLCOLORDLG:
            if (q && q->app.style.window)
                return reinterpret_cast<INT_PTR>(q->app.style.window);
            break;
        case WM_CTLCOLORSTATIC:
            if (q && q->app.style.window)
            {
                const auto dc = reinterpret_cast<HDC>(wp);
                SetTextColor(dc, colorref(q->app.style.palette.text));
                SetBkColor(dc, colorref(q->app.style.palette.window));
                return reinterpret_cast<INT_PTR>(q->app.style.window);
            }
            break;
        case WM_ENTERMENULOOP:
        case WM_EXITMENULOOP:
            // The system menu is not capture-excluded.
            okuread::native_app::capture_exposure().note(okuread::native_app::CaptureExposure::menu);
            break;
        case WM_DESTROY:
            if (q)
            {
                q->app.report_dialog = nullptr;
                forget(*q);
                SetPropW(q->app.root, q->open_property, nullptr);
            }
            break;
        default:
            break;
        }
    }
    catch (...)
    {
        if (q)
            q->choice = IDCANCEL;
        EndDialog(dialog, 0);
        return TRUE;
    }
    return FALSE;
}

// Modal: the strip is disabled while the question is open. Returns nullopt if
// the question could not be shown.
[[nodiscard]] std::optional<int> ask(Question question)
{
    QuestionTemplate form;
    form.header.style = WS_POPUP | WS_CAPTION | WS_SYSMENU | DS_MODALFRAME;
    auto &app = question.app;
    const auto result = DialogBoxIndirectParamW(GetModuleHandleW(nullptr), &form.header, app.root, question_procedure,
                                                reinterpret_cast<LPARAM>(&question));
    // Whatever happened to the question window, it may have been composed
    // without exclusion (system menu, refusal): the next barrier flushes.
    okuread::native_app::capture_exposure().note(okuread::native_app::CaptureExposure::transition);
    if (app.root)
        SetPropW(app.root, question.open_property, nullptr);
    if (result == IDCANCEL)
        return IDCANCEL;
    if (result <= 0)
        return std::nullopt;
    return question.choice;
}

[[nodiscard]] std::optional<ReportChoice> ask_report(Application &app)
{
    const auto answer = ask({app, report_title, report_heading, report_body, report_with_label, report_without_label,
                             report_cancel_label, report_with_help, report_without_help, report_cancel_help,
                             L"OkuRead.App.ReportOpen"});
    if (!answer)
        return {};
    if (*answer == question_with_id)
        return ReportChoice::with_screenshots;
    return *answer == question_without_id ? ReportChoice::without_screenshots : ReportChoice::cancel;
}

[[nodiscard]] bool real_runtime(const Application &app) noexcept
{
    bool receives{};
    return app.report_allowed && !app.private_desktop && app.root && IsWindowVisible(app.root) &&
           !app.closing && !app.desktop_changing &&
           okuread::prototype::desktop_receives_input(GetThreadDesktop(GetCurrentThreadId()), receives) && receives;
}

[[nodiscard]] ReportFacts report_facts(const Application &app)
{
    using okuread::prototype::WorkflowState;
    ReportFacts facts;
    facts.reading = app.busy || app.workflow.active_request().has_value();
    facts.unsettled = app.publishing || app.clearing_view || app.closing_overlay || app.closing || app.desktop_changing ||
                      app.preparation.opened() || app.flyout.opened() || app.workflow.state() == WorkflowState::quitting;
    facts.document_capturable = app.hooks.report_document_capturable && app.hooks.report_document_capturable();
    return facts;
}

// The screenshot policy from before the report, or exclusion if that fails.
void restore_capture(Application &app, bool shared) noexcept
{
    if (!shared || app.busy)
    {
        (void)app.capture_policy(WDA_EXCLUDEFROMCAPTURE);
        return;
    }
    if (!app.capture_policy(WDA_NONE))
    {
        try
        {
            (void)app.share_screenshots(false);
        }
        catch (...)
        {
            app.screenshots = false;
            (void)app.capture_policy(WDA_EXCLUDEFROMCAPTURE);
        }
    }
}

void open_report(Application &app, bool copied)
{
    std::wstring url;
    try
    {
        url = report_issue_url(app, copied);
    }
    catch (...)
    {
        url.clear();
    }
    if (!report_url_acceptable(url))
    {
        app.announce(copied ? report_link_failed_copied_line : report_link_failed_line);
        return;
    }
    if (!real_runtime(app))
        return;
    // The default browser, never an in-process request. No error box: the
    // strip says what happened.
    SHELLEXECUTEINFOW request{sizeof(request)};
    request.fMask = SEE_MASK_FLAG_NO_UI;
    request.hwnd = app.root;
    request.lpVerb = L"open";
    request.lpFile = url.c_str();
    request.nShow = SW_SHOWNORMAL;
    if (!ShellExecuteExW(&request))
    {
        app.announce(copied ? report_browser_failed_copied_line : report_browser_failed_line);
        return;
    }
    app.announce(copied ? report_opened_with_line : report_opened_without_line);
}

void report_screenshots(Application &app)
{
    if (const auto refusal = report_screenshots_refusal(report_facts(app)); refusal != ReportRefusal::none)
    {
        app.announce(report_refusal_line(refusal));
        return;
    }
    const bool shared = app.screenshots;
    // Every OkuRead window, verified, before anything is captured.
    const bool excluded = app.capture_policy(WDA_EXCLUDEFROMCAPTURE);
    SetPropW(app.root, L"OkuRead.App.ReportExcluded", reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(excluded ? 1 : 2)));
    if (!excluded)
    {
        restore_capture(app, shared);
        app.announce(report_exclusion_failed_line);
        return;
    }
    if (!real_runtime(app))
    {
        restore_capture(app, shared);
        app.announce(report_test_line);
        return;
    }
    app.announce(L"Preparing screenshots of every monitor");
    const bool composed = app.hooks.report_barrier && app.hooks.report_barrier();
    const auto refusal = report_screenshots_refusal(report_facts(app));
    auto result = ReportCapture::not_ready;
    if (composed && refusal == ReportRefusal::none && real_runtime(app))
    {
        result = copy_report_screenshots(app);
        const auto count = reinterpret_cast<UINT_PTR>(GetPropW(app.root, L"OkuRead.App.ReportCaptures"));
        SetPropW(app.root, L"OkuRead.App.ReportCaptures", reinterpret_cast<HANDLE>(count + 1));
    }
    restore_capture(app, shared);
    if (!real_runtime(app))
        return;
    if (!composed || result == ReportCapture::not_excluded || result == ReportCapture::exposure_changed ||
        result == ReportCapture::composition_pending)
    {
        app.announce(report_exclusion_failed_line);
        return;
    }
    if (refusal != ReportRefusal::none)
    {
        app.announce(report_refusal_line(refusal));
        return;
    }
    switch (result)
    {
    case ReportCapture::copied:
        open_report(app, true);
        return;
    case ReportCapture::clipboard:
        app.announce(L"Could not copy the screenshots to the clipboard \u00b7 GitHub not opened \u00b7 Try again");
        return;
    case ReportCapture::too_large:
        app.announce(L"Image too large for GitHub \u00b7 Nothing copied or opened \u00b7 Choose Open without screenshots");
        return;
    case ReportCapture::capture_unavailable:
    case ReportCapture::capture_timeout:
        app.announce(L"Windows could not capture every monitor \u00b7 Nothing copied or opened \u00b7 Try without screenshots");
        return;
    default:
        app.announce(report_capture_failed_line);
        return;
    }
}
} // namespace

void Application::offer_update(updates::Version version)
{
    if (available_update || closing || !root)
        return;
    available_update = version;
    update_pending = true;
    ask_update();
}

void Application::ask_update(bool manual)
{
    if (!available_update || updating || update_question || !root || closing)
        return;
    if (!IsWindowVisible(root) || IsIconic(root))
        return;
    // An automatic question waits for the current read or another dialog.
    // A manual retry never starts a second automatic prompt.
    if (reporting || busy || publishing || clearing_view || closing_overlay || desktop_changing ||
        flyout.opened() || preparation.opened())
    {
        if (update_pending)
            SetTimer(root, updates::retry_timer, 500, nullptr);
        else
            announce(L"Finish the current task, then choose Install update again");
        return;
    }
    KillTimer(root, updates::retry_timer);
    const auto version = updates::display(*available_update);
    if (!IsWindowVisible(update_button))
    {
        const auto label = L"I&nstall OkuRead update " + version;
        SetWindowTextW(update_button, label.c_str());
        ShowWindow(update_button, SW_SHOWNA);
        layout_toolbar();
        NotifyWinEvent(EVENT_OBJECT_SHOW, update_button, OBJID_CLIENT, CHILDID_SELF);
    }
    // A late catalog response must not take focus from a snapshot or its
    // reading document. The arrow works now. Show controls retries later.
    if (!manual && workflow.overlay_open())
        return;
    update_pending = false;
    const auto heading = L"Install OkuRead " + version + L" now?";
    const auto body = L"When WinGet finishes downloading, OkuRead will close your current reading and restart in the notification area. Open OkuRead from Start to show the controls again.\r\n\r\n"
                      L"The installer is unsigned. If SmartScreen appears, check that the file is OkuRead " + version +
                      L" before choosing More info and Run anyway. If unsure, cancel.\r\n\r\n"
                      L"Choose No to keep reading. Use the download arrow beside Report an issue to update later.";
    update_question = true;
    const auto answer = ask({*this, L"OkuRead update available", heading.c_str(), body.c_str(), L"&Yes, install with WinGet",
                             nullptr, L"&No, remind me next launch", L"Download and install this version with WinGet.",
                             nullptr, L"Keep this version and leave Install update available.", L"OkuRead.App.UpdateOpen"});
    update_question = false;
    if (!root || closing || desktop_changing)
        return;
    if (IsWindowVisible(root) && GetActiveWindow() == root)
        SetFocus(update_button);
    if (answer != question_with_id)
    {
        announce(L"OkuRead " + version + L" available \u00b7 Choose Install update to install it later");
        return;
    }
    bool receives{};
    if (private_desktop || !prototype::desktop_receives_input(GetThreadDesktop(GetCurrentThreadId()), receives) || !receives)
    {
        announce(L"WinGet unavailable on this desktop \u00b7 Nothing installed");
        return;
    }
    updating = true;
    if (GetFocus() == update_button)
        SetFocus(resting_focus());
    EnableWindow(update_button, FALSE);
    announce(L"WinGet is updating OkuRead \u00b7 OkuRead will restart");
    if (!updater.install(root, *available_update))
        update_finished(false);
}

void Application::update_finished(bool success)
{
    if (!updating || closing)
        return;
    updating = false;
    if (success)
    {
        ShowWindow(update_button, SW_HIDE);
        available_update.reset();
        layout_toolbar();
        announce(L"WinGet finished \u00b7 Restart OkuRead to use the update");
    }
    else
    {
        EnableWindow(update_button, TRUE);
        announce(L"WinGet could not update OkuRead \u00b7 Choose Install update to try again");
    }
}

void Application::report_issue()
{
    if (reporting || update_question || !root || closing || closing_overlay || clearing_view || desktop_changing)
        return;
    struct Holding
    {
        bool &flag;
        explicit Holding(bool &value) : flag(value) { flag = true; }
        ~Holding() { flag = false; }
        Holding(const Holding &) = delete;
        Holding &operator=(const Holding &) = delete;
    } holding{reporting};
    const auto asked = reinterpret_cast<UINT_PTR>(GetPropW(root, L"OkuRead.App.ReportAsked"));
    SetPropW(root, L"OkuRead.App.ReportAsked", reinterpret_cast<HANDLE>(asked + 1));
    SetPropW(root, L"OkuRead.App.ReportChoice", nullptr);
    SetPropW(root, L"OkuRead.App.ReportExcluded", nullptr);
    // A read or its publication would change the screen under the question.
    if (busy || publishing || preparation.opened())
    {
        announce(report_wait_line);
        return;
    }
    // Auto refresh skips its ticks while `reporting` holds (automatic_start_allowed).
    close_settings(false);
    const auto choice = ask_report(*this);
    if (closing || !root || desktop_changing || !IsWindowVisible(root))
        return;
    SetPropW(root, L"OkuRead.App.ReportChoice",
             reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(choice ? static_cast<unsigned>(*choice) : 0U)));
    // The keyboard comes back to the button that asked.
    if (report_button && IsWindowVisible(root) && GetActiveWindow() == root)
        SetFocus(report_button);
    if (!choice)
    {
        announce(L"Report an issue could not open \u00b7 Nothing copied or opened");
        return;
    }
    switch (*choice)
    {
    case ReportChoice::with_screenshots:
        report_screenshots(*this);
        break;
    case ReportChoice::without_screenshots:
        if (real_runtime(*this))
            open_report(*this, false);
        else
            announce(report_test_line);
        break;
    case ReportChoice::cancel:
    case ReportChoice::none:
        announce(report_cancelled_line);
        break;
    }
}
} // namespace okuread::native_ui
