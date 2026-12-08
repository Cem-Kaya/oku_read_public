#pragma once
// Native Settings popup: stock STATIC, COMBOBOX and BUTTON children on an owned
// window. It stores nothing itself; choices go to the caller.
#include "capture_exposure.hpp"
#include "toolbar_layout.hpp"
#include "toolbar_paint.hpp"
#include "native_workflow.hpp"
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
                          shortcuts_control_id = 1113, shortcuts_note_id = 1114, shortcut_first_id = 1120, // 1120..1128: one per shortcut.
                          document_keys_note_id = 1129, document_key_first_id = 1130, // 1130..1133: Read document's own keys.
                          screenshots_control_id = 1117, screenshots_hint_id = 1118,
                          cover_control_id = 1115, cover_hint_id = 1116;
// The line under "Start with Windows" once it was changed (round 6 ballots,
// applied in round 10): the state first, then when it takes effect. A failed
// change says what the setting still is.
[[nodiscard]] constexpr const wchar_t *startup_line(bool enabled, bool applied = true) noexcept
{
    return applied ? (enabled ? L"Start with Windows is on. OkuRead starts in the tray at your next sign-in."
                              : L"Start with Windows is off.")
                   : (enabled ? L"Could not change Start with Windows. It is still on."
                              : L"Could not change Start with Windows. It is still off.");
}
// The line under "Cover original letters" (decision 0026): its state, and what is
// announced when it changes. Both states name the original letters first, so
// "Off" and "On" do not sound alike ("drawn over" against "paints over" did).
// In Windows high contrast every drawn word already has an opaque system
// background, so the option changes nothing there and the line says so.
[[nodiscard]] constexpr const wchar_t *cover_line(bool enabled, bool high_contrast = false) noexcept
{
    return high_contrast ? (enabled ? L"On. No change in Windows high contrast: OkuRead's text already has its own background."
                                    : L"Off. In Windows high contrast OkuRead's text already has its own background.")
           : enabled ? L"On. The original letters are painted over with the colours around them."
                     : L"Off. The original letters stay visible under OkuRead's text.";
}
inline constexpr wchar_t cover_help[] =
    L"Paints over the original letters with the colours around them, then draws OkuRead's text, so the original letters do not show beside it. Where letters cannot be told apart from a picture behind them, they stay. The text that screen readers get does not change.";
// The line under "Include OkuRead text in screenshots": its state, and what is
// announced when it changes (decision 0025).
[[nodiscard]] constexpr const wchar_t *screenshots_line(bool enabled, bool refused = false) noexcept
{
    return refused ? L"Could not change this. Screenshots still leave out OkuRead's text and controls."
           : enabled ? L"On until OkuRead quits. Screenshots and screen sharing show OkuRead's text and controls."
                     : L"Off. Screenshots and screen sharing leave out OkuRead's text and controls.";
}
inline constexpr wchar_t screenshots_help[] =
    L"Lets screenshots, recordings and screen sharing show the text OkuRead draws. Turns off when OkuRead quits. OkuRead saves no picture.";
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
        // Read document's description (MSAA, starts with a registered shortcut)
        // and help (UI Automation, beside AcceleratorKey): the shortcut is said once.
        std::wstring model_location, document_description, document_help;
        bool document_shortcut_available{true};
        // Which shortcuts Windows registered, for the list under "Keyboard shortcuts".
        unsigned shortcuts{prototype::all_shortcuts_mask};
        bool startup_enabled{};
        std::function<bool(bool)> startup_changed;
        // Not a stored preference: capture exclusion is back at every start.
        bool screenshots{};
        std::function<bool(bool)> screenshots_changed;
        std::function<void(const prototype::UiSettings &, bool)> changed;
    };
    ~SettingsFlyout() { destroy(); }
    [[nodiscard]] bool opened() const noexcept { return popup_ != nullptr; }
    [[nodiscard]] HWND window() const noexcept { return popup_; }
    void open(Input input)
    {
        input_ = std::move(input);
        const auto &style = *input_.style;
        static const bool registered = [] {
            WNDCLASSEXW type{sizeof(type)};
            type.lpfnWndProc = procedure;
            type.hInstance = GetModuleHandleW(nullptr);
            type.lpszClassName = settings_class;
            type.hCursor = LoadCursorW(nullptr, IDC_ARROW);
            return RegisterClassExW(&type) != 0;
        }();
        if (!registered)
            throw std::runtime_error("Settings class failed.");
        popup_ = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW, settings_class, L"OkuRead settings",
                                 WS_POPUP | WS_CLIPCHILDREN, 0, 0, 1, 1, input_.owner, nullptr,
                                 GetModuleHandleW(nullptr), this);
        if (!popup_)
            throw std::runtime_error("Settings window failed.");
        caption_theme(popup_, style.palette);
        SetWindowDisplayAffinity(popup_, input_.affinity);
        const auto text = [&](const wchar_t *value, unsigned id = 0, DWORD flags = 0) {
            const auto item = CreateWindowExW(0, L"STATIC", value, WS_CHILD | WS_VISIBLE | SS_LEFT | flags, 0, 0, 1, 1,
                                              popup_, reinterpret_cast<HMENU>(static_cast<UINT_PTR>(id)),
                                              GetModuleHandleW(nullptr), nullptr);
            SendMessageW(item, WM_SETFONT, reinterpret_cast<WPARAM>(style.font), FALSE);
            return item;
        };
        const auto combo = [&](unsigned id) {
            const auto item = CreateWindowExW(
                0, L"COMBOBOX", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_VSCROLL | CBS_DROPDOWNLIST | CBS_HASSTRINGS,
                0, 0, 1, 1, popup_, reinterpret_cast<HMENU>(static_cast<UINT_PTR>(id)), GetModuleHandleW(nullptr),
                nullptr);
            SendMessageW(item, WM_SETFONT, reinterpret_cast<WPARAM>(style.font), FALSE);
            paint_as(item, ControlKind::combo, style);
            return item;
        };
        const auto button = [&](const wchar_t *value, unsigned id, ControlKind kind = ControlKind::push) {
            const auto item = CreateWindowExW(0, L"BUTTON", value, WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON | BS_MULTILINE,
                                              0, 0, 1, 1, popup_, reinterpret_cast<HMENU>(static_cast<UINT_PTR>(id)),
                                              GetModuleHandleW(nullptr), nullptr);
            SendMessageW(item, WM_SETFONT, reinterpret_cast<WPARAM>(style.font), FALSE);
            paint_as(item, kind, style);
            return item;
        };
        // Creation order is the tab and label-association order.
        heading_ = text(L"Settings", 0, SS_NOPREFIX);
        groups_[0] = text(L"Reading", 0, SS_NOPREFIX);
        labels_[0] = text(L"Auto refresh &interval");
        combos_[0] = combo(interval_control_id);
        labels_[1] = text(L"&Appearance");
        combos_[1] = combo(appearance_control_id);
        // Owner decision of 2026-11-30 (decision 0026): off by default.
        cover_ = CreateWindowExW(0,L"BUTTON",L"&Cover original letters",WS_CHILD|WS_VISIBLE|WS_TABSTOP|BS_AUTOCHECKBOX|BS_MULTILINE,
            0,0,1,1,popup_,reinterpret_cast<HMENU>(static_cast<UINT_PTR>(cover_control_id)),GetModuleHandleW(nullptr),nullptr);
        SendMessageW(cover_,WM_SETFONT,reinterpret_cast<WPARAM>(style.font),FALSE);
        SendMessageW(cover_,BM_SETCHECK,input_.settings.cover_letters?BST_CHECKED:BST_UNCHECKED,0);
        paint_as(cover_,ControlKind::setting,style);
        cover_hint_ = text(cover_line(input_.settings.cover_letters,style.palette.high_contrast),cover_hint_id,SS_NOPREFIX);
        extra_models_ = CreateWindowExW(0,L"BUTTON",L"Use &extra models for faster reading (uses more GPU memory)",WS_CHILD|WS_VISIBLE|WS_TABSTOP|BS_AUTOCHECKBOX|BS_MULTILINE,
            0,0,1,1,popup_,reinterpret_cast<HMENU>(static_cast<UINT_PTR>(extra_models_control_id)),GetModuleHandleW(nullptr),nullptr);
        SendMessageW(extra_models_,WM_SETFONT,reinterpret_cast<WPARAM>(style.font),FALSE);
        SendMessageW(extra_models_,BM_SETCHECK,input_.settings.extra_models?BST_CHECKED:BST_UNCHECKED,0);
        // The stock text stays the complete accessible name; the row shows a short label.
        compact_label(extra_models_,L"&Extra models");
        paint_as(extra_models_,ControlKind::setting,style);
        extra_hint_ = text(L"Faster reading. Uses more GPU memory.",0,SS_NOPREFIX);
        startup_ = CreateWindowExW(0,L"BUTTON",L"Start with &Windows",WS_CHILD|WS_VISIBLE|WS_TABSTOP|BS_AUTOCHECKBOX,
            0,0,1,1,popup_,reinterpret_cast<HMENU>(static_cast<UINT_PTR>(startup_control_id)),GetModuleHandleW(nullptr),nullptr);
        SendMessageW(startup_,WM_SETFONT,reinterpret_cast<WPARAM>(style.font),FALSE);
        SendMessageW(startup_,BM_SETCHECK,input_.startup_enabled?BST_CHECKED:BST_UNCHECKED,0);
        paint_as(startup_,ControlKind::setting,style);
        constexpr auto startup_help=L"When on, OkuRead starts in the tray at sign-in. Models load on the first read.";
        startup_hint_ = text(startup_help,startup_hint_id,SS_NOPREFIX);
        // Every shortcut in one list (UI council round 6): closed by default, one
        // stock text line per shortcut, so it reads line by line at any text size.
        // Round 10: in the tray menu's order, then Read document's own keys.
        shortcuts_ = button(L"&Keyboard shortcuts", shortcuts_control_id, ControlKind::quiet);
        set_control_icon(shortcuts_, L'\xE70D');
        shortcuts_note_ = text(prototype::shortcut_note(input_.shortcuts).c_str(), shortcuts_note_id, SS_NOPREFIX);
        for (unsigned i = 0; i < shortcut_rows_.size(); ++i)
            shortcut_rows_[i] = text(prototype::shortcut_line(i, input_.shortcuts).c_str(), shortcut_first_id + i, SS_NOPREFIX);
        document_keys_note_ = text(prototype::document_keys_note, document_keys_note_id, SS_NOPREFIX);
        for (unsigned i = 0; i < document_key_rows_.size(); ++i)
            document_key_rows_[i] = text(prototype::document_key_line(i).c_str(), document_key_first_id + i, SS_NOPREFIX);
        advanced_ = button(L"Ad&vanced", advanced_control_id, ControlKind::quiet); // Alt+A is Appearance; the tray menu uses V too.
        set_control_icon(advanced_, L'\xE70D');
        advanced_hint_ = text(input_.document_shortcut_available ? L"Read document (Ctrl+Alt+T), model memory, screenshots"
                                                                : L"Read document, model memory, screenshots",
                              advanced_hint_id, SS_NOPREFIX);
        document_ = button(prototype::workflow_labels::read_document.text, advanced_document_id);
        model_state_ = text((L"Models: " + input_.model_location).c_str(), advanced_models_id, SS_NOPREFIX);
        groups_[1] = text(L"Model memory", 0, SS_NOPREFIX);
        labels_[2] = text(L"Keep in &GPU");
        combos_[2] = combo(gpu_control_id);
        labels_[3] = text(L"Keep in system &RAM");
        combos_[3] = combo(memory_control_id);
        help_button_ = button(L"About model &memory", memory_help_id, ControlKind::quiet);
        set_control_icon(help_button_, L'\xE70D');
        help_ = text(L"Models move from GPU to RAM, then unload. Timers start after the last read. OCR uses the GPU.\n"
                     L"Auto refresh keeps models ready and pauses here and in Read document. Show text off keeps reading available.",
                     0, SS_NOPREFIX);
        ShowWindow(help_, SW_HIDE);
        // Last in Advanced (owner, 2026-11-30): ordinary screenshots show OkuRead's text.
        // Its own group name, so it does not read as part of Model memory.
        groups_[2] = text(L"Screenshots", 0, SS_NOPREFIX);
        screenshots_ = CreateWindowExW(0,L"BUTTON",L"Include OkuRead text in &screenshots",WS_CHILD|WS_VISIBLE|WS_TABSTOP|BS_AUTOCHECKBOX|BS_MULTILINE,
            0,0,1,1,popup_,reinterpret_cast<HMENU>(static_cast<UINT_PTR>(screenshots_control_id)),GetModuleHandleW(nullptr),nullptr);
        SendMessageW(screenshots_,WM_SETFONT,reinterpret_cast<WPARAM>(style.font),FALSE);
        SendMessageW(screenshots_,BM_SETCHECK,input_.screenshots?BST_CHECKED:BST_UNCHECKED,0);
        paint_as(screenshots_,ControlKind::setting,style);
        screenshots_hint_ = text(screenshots_line(input_.screenshots),screenshots_hint_id,SS_NOPREFIX);
        notice_ = text(input_.notice.c_str(), notice_control_id, SS_NOPREFIX);
        close_ = button(L"C&lose settings", close_settings_id); // First in order; no accent fill (accent marks the main action).
        quit_ = button(L"&Quit OkuRead", quit_control_id);
        fill(combos_[0], prototype::interval_choices, input_.settings.interval_ms);
        for (const auto *label : prototype::appearance_labels)
            SendMessageW(combos_[1], CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(label));
        SendMessageW(combos_[1], CB_SETCURSEL, static_cast<unsigned>(input_.settings.appearance), 0);
        fill(combos_[2], prototype::gpu_choices, input_.settings.gpu_ms);
        fill(combos_[3], prototype::memory_choices, input_.settings.memory_ms);
        if (input_.properties)
        {
            for(const auto property:{PROPID_ACC_DESCRIPTION,HelpText_Property_GUID})
                (void)input_.properties->SetHwndPropStr(startup_,static_cast<DWORD>(OBJID_CLIENT),CHILDID_SELF,property,startup_help);
            const auto* advanced_help = input_.document_shortcut_available
                ? L"Show or hide Read document, model memory and the screenshot option. Ctrl+Alt+T opens the document directly."
                : L"Show or hide Read document, model memory and the screenshot option.";
            for (const auto property : {PROPID_ACC_DESCRIPTION, HelpText_Property_GUID})
                (void)input_.properties->SetHwndPropStr(advanced_,static_cast<DWORD>(OBJID_CLIENT),CHILDID_SELF,
                    property,advanced_help);
            // Says so when Windows refused some, before the list is opened.
            const auto shortcuts_help = prototype::shortcuts_help(input_.shortcuts);
            for (const auto property : {PROPID_ACC_DESCRIPTION, HelpText_Property_GUID})
                (void)input_.properties->SetHwndPropStr(shortcuts_,static_cast<DWORD>(OBJID_CLIENT),CHILDID_SELF,
                    property,shortcuts_help.c_str());
            (void)input_.properties->SetHwndPropStr(document_,static_cast<DWORD>(OBJID_CLIENT),CHILDID_SELF,
                PROPID_ACC_DESCRIPTION,input_.document_description.c_str());
            (void)input_.properties->SetHwndPropStr(document_,static_cast<DWORD>(OBJID_CLIENT),CHILDID_SELF,
                HelpText_Property_GUID,input_.document_help.c_str());
            (void)input_.properties->SetHwndPropStr(document_,static_cast<DWORD>(OBJID_CLIENT),CHILDID_SELF,
                AcceleratorKey_Property_GUID,input_.document_shortcut_available?L"Ctrl+Alt+T":L"");
            (void)input_.properties->SetHwndPropStr(combos_[0],static_cast<DWORD>(OBJID_CLIENT),CHILDID_SELF,
                PROPID_ACC_DESCRIPTION,L"FPS is the maximum refresh rate. Actual speed depends on the screen and GPU.");
            for(const auto property:{PROPID_ACC_DESCRIPTION,HelpText_Property_GUID})
                (void)input_.properties->SetHwndPropStr(extra_models_,static_cast<DWORD>(OBJID_CLIENT),CHILDID_SELF,property,
                    L"Turn off to use less GPU memory. Reading uses the two standard models. Takes effect on the next read.");
            for(const auto property:{PROPID_ACC_DESCRIPTION,HelpText_Property_GUID})
                (void)input_.properties->SetHwndPropStr(cover_,static_cast<DWORD>(OBJID_CLIENT),CHILDID_SELF,property,cover_help);
            for(const auto property:{PROPID_ACC_DESCRIPTION,HelpText_Property_GUID})
                (void)input_.properties->SetHwndPropStr(screenshots_,static_cast<DWORD>(OBJID_CLIENT),CHILDID_SELF,property,screenshots_help);
            VARIANT polite{};
            polite.vt = VT_I4;
            polite.lVal = 1; // UIAutomationCore LiveSetting Polite.
            for (const auto status : {notice_, startup_hint_, extra_hint_, screenshots_hint_, cover_hint_})
                (void)input_.properties->SetHwndProp(status, static_cast<DWORD>(OBJID_CLIENT), CHILDID_SELF,
                                                    LiveSetting_Property_GUID, polite);
        }
        LOGFONTW strong{};
        GetObjectW(style.font, sizeof(strong), &strong);
        strong.lfWeight = FW_SEMIBOLD;
        strong.lfHeight = strong.lfHeight * 5 / 4;
        heading_font_ = CreateFontIndirectW(&strong);
        if (heading_font_)
            SendMessageW(heading_, WM_SETFONT, reinterpret_cast<WPARAM>(heading_font_), FALSE);
        // Group names are semibold body text, so they outrank the muted hints.
        GetObjectW(style.font, sizeof(strong), &strong);
        strong.lfWeight = FW_SEMIBOLD;
        section_font_ = CreateFontIndirectW(&strong);
        if (section_font_)
            for (const auto group : groups_)
                SendMessageW(group, WM_SETFONT, reinterpret_cast<WPARAM>(section_font_), FALSE);
        for(const auto item:{document_,model_state_,groups_[1],labels_[2],combos_[2],labels_[3],combos_[3],help_button_,help_,groups_[2],screenshots_,screenshots_hint_})
            ShowWindow(item,SW_HIDE);
        for(const auto item:shortcut_items())ShowWindow(item,SW_HIDE);
        arrange();
        // Its drop-down lists are system windows without capture exclusion.
        native_app::capture_exposure().note(native_app::CaptureExposure::settings_open);
        ShowWindow(popup_, SW_SHOW);
        SetForegroundWindow(popup_);
        SetFocus(combos_[0]);
    }
    // Restores focus to the anchor for keyboard paths. The click-outside path
    // leaves focus where the click placed it.
    void close(bool restore_focus)
    {
        if (!popup_)
            return;
        restore_ = restore_focus;
        destroy();
        if (restore_focus && input_.anchor)
        {
            SetActiveWindow(input_.owner);
            SetFocus(input_.anchor);
        }
    }
    // Keyboard routing for messages in this popup. It returns false for others.
    bool route(MSG &message)
    {
        if (!popup_ || (message.hwnd != popup_ && !IsChild(popup_, message.hwnd)))
            return false;
        const auto focus = GetFocus();
        const bool combo = std::find(combos_.begin(), combos_.end(), focus) != combos_.end();
        if (message.message == WM_KEYDOWN && message.wParam == VK_ESCAPE)
        {
            if (combo && SendMessageW(focus, CB_GETDROPPEDSTATE, 0, 0))
            {
                TranslateMessage(&message);
                DispatchMessageW(&message);
            }
            else
                PostMessageW(input_.owner, settings_dismiss_message, 1, 0); // The one close path owns the pause.
            return true;
        }
        if (message.message == WM_KEYDOWN && message.wParam == VK_RETURN && (focus == quit_ || focus == close_ || focus == help_button_ || focus == startup_ || focus == extra_models_ || focus == advanced_ || focus == document_ || focus == shortcuts_ || focus == screenshots_ || focus == cover_))
        {
            SendMessageW(focus, BM_CLICK, 0, 0);
            return true;
        }
        if (!IsDialogMessageW(popup_, &message))
        {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
        return true;
    }
    void repaint()
    {
        if (!popup_)
            return;
        caption_theme(popup_, input_.style->palette);
        // Windows high contrast turned on or off while Settings is open.
        if (const auto *line = cover_line(input_.settings.cover_letters, input_.style->palette.high_contrast);
            cover_hint_ && control_text(cover_hint_) != line)
        {
            SetWindowTextW(cover_hint_, line);
            arrange();
        }
        RedrawWindow(popup_, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
    }
    void affinity(DWORD value)
    {
        input_.affinity = value;
        if (popup_)
        {
            SetWindowDisplayAffinity(popup_, value);
            native_app::capture_exposure().note(native_app::CaptureExposure::settings_affinity);
        }
    }

    void model_location(const std::wstring& location)
    {
        if(input_.model_location==location)return;
        input_.model_location=location;
        if(model_state_){SetWindowTextW(model_state_,(L"Models: "+location).c_str());if(advanced_open_)arrange();}
    }
    // The three disclosures (Advanced, Keyboard shortcuts, About model memory)
    // hide what leaves, lay out, and only then show what arrives: a line is
    // never on screen before it has its place (round 6 ballots; it used to
    // appear for a moment in the top left corner).
    void toggle_advanced()
    {
        advanced_open_=!advanced_open_;
        const auto contents={document_,model_state_,groups_[1],labels_[2],combos_[2],labels_[3],combos_[3],help_button_,groups_[2],screenshots_,screenshots_hint_};
        if(advanced_open_)ShowWindow(advanced_hint_,SW_HIDE);
        else{
            for(const auto item:contents)ShowWindow(item,SW_HIDE);
            ShowWindow(help_,SW_HIDE);
            if(GetFocus() && IsChild(popup_,GetFocus()) && !IsWindowVisible(GetFocus()))SetFocus(advanced_);
        }
        SetWindowTextW(advanced_,advanced_open_?L"Hide ad&vanced":L"Ad&vanced");
        set_control_icon(advanced_,advanced_open_?L'\xE70E':L'\xE70D');
        arrange();
        if(advanced_open_){
            for(const auto item:contents)ShowWindow(item,SW_SHOW);
            if(help_open_)ShowWindow(help_,SW_SHOW);
        }
        else ShowWindow(advanced_hint_,SW_SHOW);
        ensure_visible(advanced_,advanced_open_?document_:nullptr);
        // Same pair of events as About model memory: name and expanded state.
        NotifyWinEvent(EVENT_OBJECT_NAMECHANGE,advanced_,OBJID_CLIENT,CHILDID_SELF);
        NotifyWinEvent(EVENT_OBJECT_STATECHANGE,advanced_,OBJID_CLIENT,CHILDID_SELF);
    }
    void toggle_shortcuts()
    {
        shortcuts_open_=!shortcuts_open_;
        if(!shortcuts_open_)for(const auto item:shortcut_items())ShowWindow(item,SW_HIDE);
        SetWindowTextW(shortcuts_,shortcuts_open_?L"Hide &keyboard shortcuts":L"&Keyboard shortcuts");
        set_control_icon(shortcuts_,shortcuts_open_?L'\xE70E':L'\xE70D');
        arrange();
        if(shortcuts_open_)for(const auto item:shortcut_items())ShowWindow(item,SW_SHOW);
        ensure_visible(shortcuts_,shortcuts_open_?document_key_rows_.back():nullptr);
        RedrawWindow(popup_,nullptr,nullptr,RDW_INVALIDATE|RDW_ERASE|RDW_ALLCHILDREN);
        // Same pair of events as Advanced and About model memory: name and expanded state.
        NotifyWinEvent(EVENT_OBJECT_NAMECHANGE,shortcuts_,OBJID_CLIENT,CHILDID_SELF);
        NotifyWinEvent(EVENT_OBJECT_STATECHANGE,shortcuts_,OBJID_CLIENT,CHILDID_SELF);
    }
  private:
    // Everything under the "Keyboard shortcuts" button, in reading order.
    [[nodiscard]] std::vector<HWND> shortcut_items() const
    {
        std::vector<HWND> items{shortcuts_note_};
        items.insert(items.end(), shortcut_rows_.begin(), shortcut_rows_.end());
        items.push_back(document_keys_note_);
        items.insert(items.end(), document_key_rows_.begin(), document_key_rows_.end());
        return items;
    }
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
    void selection_changed()
    {
        auto next = input_.settings;
        next.extra_models=SendMessageW(extra_models_,BM_GETCHECK,0,0)==BST_CHECKED;
        next.cover_letters=SendMessageW(cover_,BM_GETCHECK,0,0)==BST_CHECKED;
        next.interval_ms = selected(combos_[0], prototype::interval_choices);
        next.appearance = static_cast<prototype::Appearance>(SendMessageW(combos_[1], CB_GETCURSEL, 0, 0));
        next.gpu_ms = selected(combos_[2], prototype::gpu_choices);
        next.memory_ms = selected(combos_[3], prototype::memory_choices);
        const auto result = prototype::normalize(next);
        input_.settings = result.value;
        if (result.memory_raised)
            select(combos_[3], prototype::memory_choices, result.value.memory_ms);
        SetWindowTextW(notice_, result.memory_raised ? L"Keep in system RAM was raised: it cannot be shorter than Keep in GPU." : L"");
        ShowWindow(notice_, result.memory_raised || !input_.notice.empty() ? SW_SHOW : SW_HIDE);
        if (!result.memory_raised) SetWindowTextW(notice_, input_.notice.c_str());
        arrange();
        if (result.memory_raised)
        {
            NotifyWinEvent(EVENT_OBJECT_LIVEREGIONCHANGED, notice_, OBJID_CLIENT, CHILDID_SELF);
            NotifyWinEvent(EVENT_SYSTEM_ALERT, notice_, OBJID_CLIENT, CHILDID_SELF);
        }
        if (input_.changed)
            input_.changed(result.value, result.memory_raised);
    }
    void arrange()
    {
        const auto &style = *input_.style;
        const auto dc = GetDC(popup_);
        GdiPick font(dc, style.font);
        const auto pad = style.scale(12), gap = style.scale(6), margin = style.scale(8);
        const auto line = text_extent(dc, L"M").cy;
        const auto row = std::max<int>(style.scale(34), line + style.scale(10));
        int label_width{}, combo_width{};
        for (std::size_t i=0;i<(advanced_open_?labels_.size():2);++i)
            label_width = std::max<int>(label_width, text_extent(dc, control_text(labels_[i])).cx);
        for (const auto item : {cover_, extra_models_, startup_})
            label_width = std::max<int>(label_width, setting_label_width(dc, item));
        // "Include OkuRead text in screenshots" wraps inside this column: opening
        // Advanced must not make the flyout wider (council round 8).
        const auto widest = [&](auto &&choices) {
            for (const auto &choice : choices)
                combo_width = std::max<int>(combo_width, text_extent(dc, choice.label).cx);
        };
        widest(prototype::interval_choices);
        widest(prototype::gpu_choices);
        widest(prototype::memory_choices);
        combo_width += line + 2 * style.scale(14);
        const auto available = input_.work.width - 2 * margin;
        const auto scroll = GetSystemMetricsForDpi(SM_CXVSCROLL, style.dpi);
        const auto measured = [&](int width, std::vector<std::pair<HWND, LayoutRect>> &placed, bool stacked) {
            placed.clear();
            rules_.clear();
            const auto content = width - 2 * pad;
            int y = pad;
            const auto add = [&](HWND item, int x, int w, int h) {
                placed.push_back({item, {x, y, w, h}});
                y += h + gap;
            };
            // Label left and state right, in the same two columns as the combos.
            // The row reaches a little past the text so its focus ring clears it.
            const auto setting = [&](HWND item, HWND hint) {
                const auto reach = style.scale(8);
                value_width(item, stacked ? 0 : combo_width);
                add(item, pad - reach, content + 2 * reach, setting_height(dc, style, item, content + 2 * reach));
                y -= gap / 2;
                add(hint, pad, content, text_extent(dc, control_text(hint), content).cy);
            };
            // The shortcuts disclosure, and under it a note and one line per shortcut,
            // then the same for Read document's own keys. The divider gets a gap of
            // its own above the button: drawn at the button's top edge it was hidden
            // behind the button (children clip the window's own painting).
            const auto shortcut_block = [&] {
                rules_.push_back(y);
                shortcuts_rule_ = y;
                y += gap;
                add(shortcuts_, pad, content, button_height(dc, style, control_text(shortcuts_), content, true));
                if (!shortcuts_open_)
                    return;
                const auto rows = [&](HWND note, std::span<const HWND> lines) {
                    add(note, pad, content, text_extent(dc, control_text(note), content).cy);
                    for (const auto row : lines)
                    {
                        add(row, pad, content, text_extent(dc, control_text(row), content).cy);
                        y -= gap / 2;
                    }
                    y += gap / 2;
                };
                rows(shortcuts_note_, shortcut_rows_);
                y += gap / 2;
                rows(document_keys_note_, document_key_rows_);
            };
            add(heading_, pad, content, line * 5 / 4 + style.scale(2));
            for (std::size_t i = 0; i < (advanced_open_?labels_.size():2); ++i)
            {
                if (i == 0 || i == 2)
                {
                    if(i==2){
                        setting(cover_,cover_hint_);
                        setting(extra_models_,extra_hint_);
                        setting(startup_,startup_hint_);
                        shortcut_block();
                        add(advanced_,pad,content,button_height(dc,style,control_text(advanced_),content,true));
                        add(document_,pad,content,button_height(dc,style,control_text(document_),content,false));
                        add(model_state_,pad,content,text_extent(dc,control_text(model_state_),content).cy);
                    }
                    y += gap;
                    if (i == 2) rules_.push_back(y - gap / 2);
                    add(groups_[i / 2], pad, content, line);
                }
                const auto label_height = text_extent(dc, control_text(labels_[i]), content).cy;
                if (stacked)
                {
                    add(labels_[i], pad, content, label_height);
                    add(combos_[i], pad, content, row);
                }
                else
                {
                    placed.push_back({labels_[i], {pad, y + (row - line) / 2, label_width, line}});
                    add(combos_[i], pad + content - combo_width, combo_width, row);
                }
            }
            if(!advanced_open_){
                setting(cover_,cover_hint_);
                setting(extra_models_,extra_hint_);
                setting(startup_,startup_hint_);
                shortcut_block();
                add(advanced_,pad,content,button_height(dc,style,control_text(advanced_),content,true));
                add(advanced_hint_,pad,content,text_extent(dc,control_text(advanced_hint_),content).cy);
            }else{
                add(help_button_, pad, content, button_height(dc, style, control_text(help_button_), content, true));
                if (help_open_) add(help_, pad, content, text_extent(dc, control_text(help_), content).cy);
                y += gap;
                add(groups_[2], pad, content, line);
                setting(screenshots_, screenshots_hint_);
            }
            if (!control_text(notice_).empty()) add(notice_, pad, content, text_extent(dc, control_text(notice_), content).cy);
            const auto half = (content - gap) / 2;
            if (std::max(button_width(dc, style, control_text(quit_), false),
                         button_width(dc, style, control_text(close_), false)) <= half)
            {
                placed.push_back({close_, {pad, y, half, row}});
                placed.push_back({quit_, {pad + content - half, y, half, row}});
                y += row + gap;
            }
            else
            {
                add(close_, pad, content, button_height(dc, style, control_text(close_), content, false));
                add(quit_, pad, content, button_height(dc, style, control_text(quit_), content, false));
            }
            return y - gap + pad;
        };
        const auto natural = label_width + 2 * gap + combo_width + 2 * pad;
        // Leave room in the preferred width for a scrollbar. A disclosure
        // can change the height without changing the label and value layout.
        const auto width = std::min(available, natural + scroll);
        const auto inner = std::max(1, width - scroll);
        const bool stacked = natural > inner;
        auto height = measured(width, placed_, stacked);
        RECT toolbar{}, anchor{};
        GetWindowRect(input_.owner, &toolbar);
        GetWindowRect(input_.anchor, &anchor);
        const LayoutRect bar{toolbar.left, toolbar.top, toolbar.right - toolbar.left, toolbar.bottom - toolbar.top};
        const LayoutRect button{anchor.left, anchor.top, anchor.right - anchor.left, anchor.bottom - anchor.top};
        auto place = place_flyout(bar, button, width, height, input_.work, gap);
        SetWindowLongPtrW(popup_, GWL_STYLE, GetWindowLongPtrW(popup_, GWL_STYLE) & ~WS_VSCROLL);
        scrolls_ = place.scrolls;
        if (place.scrolls)
        {
            SetWindowLongPtrW(popup_, GWL_STYLE, GetWindowLongPtrW(popup_, GWL_STYLE) | WS_VSCROLL);
            height = measured(inner, placed_, stacked);
            place = place_flyout(bar, button, width, height, input_.work, gap);
            SCROLLINFO info{sizeof(info), SIF_ALL};
            info.nMax = height - 1;
            info.nPage = static_cast<UINT>(place.bounds.height);
            SetScrollInfo(popup_, SB_VERT, &info, TRUE);
        }
        offset_ = std::clamp(offset_, 0, std::max(0, height - place.bounds.height));
        if(scrolls_)SetScrollPos(popup_,SB_VERT,offset_,TRUE);
        content_height_ = height;
        SetWindowPos(popup_, HWND_TOPMOST, place.bounds.x, place.bounds.y, place.bounds.width, place.bounds.height,
                     SWP_NOACTIVATE | SWP_FRAMECHANGED);
        // Square when scrolling (the round region cut the scroll bar ends) and in
        // high contrast (the system border must stay whole); else decision 0008's shape.
        if (square())
            SetWindowRgn(popup_, nullptr, TRUE);
        else
            round_window(popup_, style.scale(44));
        for (const auto item : combos_)
            SendMessageW(item, CB_SETITEMHEIGHT, static_cast<WPARAM>(-1), std::max(1, row - style.scale(6)));
        move_children();
        // Where the divider above "Keyboard shortcuts" is painted, for the probe:
        // its top in content coordinates plus one (zero means none), and its height.
        SetPropW(popup_, L"OkuRead.Settings.ShortcutsRule", reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(shortcuts_rule_ + 1)));
        SetPropW(popup_, L"OkuRead.Settings.RuleHeight", reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(rule_height())));
        ReleaseDC(popup_, dc);
    }
    [[nodiscard]] int rule_height() const noexcept { return std::max(1, input_.style->scale(1)); }
    // Dividers between parts of Settings. The window paints them itself, so each
    // sits in a gap that no control covers. In Windows high contrast they take
    // the border colour, which the system keeps readable.
    void paint_rules(HDC dc, const RECT &area) const
    {
        const auto &style = *input_.style;
        const auto brush = CreateSolidBrush(colorref(style.palette.high_contrast ? style.palette.border : style.palette.edge));
        const auto inset = style.scale(16);
        for (const auto top : rules_)
        {
            const RECT rule{inset, top - offset_, area.right - inset, top - offset_ + rule_height()};
            FillRect(dc, &rule, brush);
        }
        DeleteObject(brush);
    }
    void move_children()
    {
        for (const auto &[item, box] : placed_)
        {
            const bool combo = std::find(combos_.begin(), combos_.end(), item) != combos_.end();
            // A classic combo's window height includes its dropped list.
            MoveWindow(item, box.x, box.y - offset_, box.width, combo ? box.height * 8 : box.height, TRUE);
        }
    }
    void scroll_to(int value)
    {
        RECT area{};
        GetClientRect(popup_, &area);
        offset_ = std::clamp(value, 0, std::max<int>(0, content_height_ - area.bottom));
        SetScrollPos(popup_, SB_VERT, offset_, TRUE);
        move_children();
        InvalidateRect(popup_, nullptr, TRUE);
    }
    void ensure_visible(HWND item, HWND following = nullptr)
    {
        RECT area{}, box{};
        GetClientRect(popup_, &area);
        GetWindowRect(item, &box);
        MapWindowPoints(nullptr, popup_, reinterpret_cast<POINT *>(&box), 2);
        if (std::find(combos_.begin(), combos_.end(), item) != combos_.end())
            box.bottom = box.top + std::max<LONG>(1, static_cast<LONG>(SendMessageW(item, CB_GETITEMHEIGHT, static_cast<WPARAM>(-1), 0)) + 6);
        if (following)
        {
            RECT next{};
            GetWindowRect(following, &next);
            MapWindowPoints(nullptr, popup_, reinterpret_cast<POINT *>(&next), 2);
            // Keep the disclosure in view. If its contents exceed a page,
            // show as much as fits directly under the still-focused button.
            box.bottom = std::min(next.bottom, box.top + area.bottom);
        }
        if (box.top < 0)
            scroll_to(offset_ + box.top);
        else if (box.bottom > area.bottom)
            scroll_to(offset_ + box.bottom - area.bottom);
    }
    [[nodiscard]] HWND line_under(HWND item) const noexcept
    {
        return item == cover_ ? cover_hint_ : item == extra_models_ ? extra_hint_ : item == startup_ ? startup_hint_
               : item == screenshots_ ? screenshots_hint_ : nullptr;
    }
    void destroy() noexcept
    {
        if (!popup_)
            return;
        const auto window = popup_;
        popup_ = nullptr;
        native_app::capture_exposure().note(native_app::CaptureExposure::settings_close); // Leaving composition: the next barrier flushes.
        heading_ = help_ = help_button_ = notice_ = quit_ = close_ = extra_models_ = extra_hint_ = startup_ = startup_hint_ = advanced_ = advanced_hint_ = document_ = model_state_ = shortcuts_ = shortcuts_note_ = document_keys_note_ = screenshots_ = screenshots_hint_ = cover_ = cover_hint_ = nullptr;
        groups_.fill(nullptr);shortcut_rows_.fill(nullptr);document_key_rows_.fill(nullptr);help_open_=false;advanced_open_=false;shortcuts_open_=false;
        rules_.clear();shortcuts_rule_=-1;
        RemovePropW(window,L"OkuRead.Settings.ShortcutsRule");RemovePropW(window,L"OkuRead.Settings.RuleHeight");
        combos_.fill(nullptr);
        labels_.fill(nullptr);
        offset_ = 0;
        placed_.clear();
        DestroyWindow(window);
        // Recorded again once the window has really left: a flush that began
        // before this point cannot certify the teardown.
        native_app::capture_exposure().note(native_app::CaptureExposure::settings_close);
        if (heading_font_)
            DeleteObject(heading_font_);
        heading_font_ = nullptr;
        if (section_font_)
            DeleteObject(section_font_);
        section_font_ = nullptr;
        scrolls_ = false;
    }
    static LRESULT CALLBACK procedure(HWND window, UINT message, WPARAM wp, LPARAM lp) noexcept
    {
        auto *self = reinterpret_cast<SettingsFlyout *>(GetWindowLongPtrW(window, GWLP_USERDATA));
        if (message == WM_NCCREATE)
        {
            self = static_cast<SettingsFlyout *>(reinterpret_cast<CREATESTRUCTW *>(lp)->lpCreateParams);
            SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        }
        if (!self || self->popup_ != window)
            return DefWindowProcW(window, message, wp, lp);
        try
        {
            const auto &style = *self->input_.style;
            switch (message)
            {
            case WM_ERASEBKGND: {
                RECT area{};
                GetClientRect(window, &area);
                paint_shell(reinterpret_cast<HDC>(wp), area, style, self->square() ? 0 : 44);
                return 1;
            }
            case WM_PAINT: {
                PAINTSTRUCT paint{};
                const auto dc = BeginPaint(window, &paint);
                RECT area{};
                GetClientRect(window, &area);
                paint_shell(dc, area, style, self->square() ? 0 : 44);
                self->paint_rules(dc, area);
                EndPaint(window, &paint);
                return 0;
            }
            case WM_PRINTCLIENT: {
                const auto dc=reinterpret_cast<HDC>(wp);RECT area{};GetClientRect(window,&area);
                paint_shell(dc,area,style,self->square()?0:44);
                self->paint_rules(dc,area);return 0;
            }
            case toolbar_focus_message:
                // A setting comes into view together with the line under it: that line
                // is its state, and at large text sizes Settings scrolls.
                if(GetParent(reinterpret_cast<HWND>(wp))==window)self->ensure_visible(reinterpret_cast<HWND>(wp),self->line_under(reinterpret_cast<HWND>(wp)));
                return 0;
            case WM_CTLCOLORSTATIC:
            case WM_CTLCOLORLISTBOX:
                {
                    // Group names and the hint under a setting are secondary text.
                    const auto item=reinterpret_cast<HWND>(lp);
                    const bool quiet=item==self->extra_hint_ || item==self->startup_hint_ || item==self->advanced_hint_ ||
                                     item==self->model_state_ || item==self->help_ || item==self->shortcuts_note_ || item==self->document_keys_note_ ||
                                     item==self->screenshots_hint_ || item==self->cover_hint_;
                    SetTextColor(reinterpret_cast<HDC>(wp), colorref(quiet ? style.palette.muted : style.palette.text));
                }
                SetBkColor(reinterpret_cast<HDC>(wp), colorref(style.palette.window));
                return reinterpret_cast<LRESULT>(style.window);
            case WM_COMMAND: {
                const auto id = LOWORD(wp), code = HIWORD(wp);
                // A button reports more than clicks; only a click opens or closes.
                if(id==advanced_control_id){if(code==BN_CLICKED)self->toggle_advanced();return 0;}
                if(id==shortcuts_control_id){if(code==BN_CLICKED)self->toggle_shortcuts();return 0;}
                if(id==advanced_document_id){PostMessageW(self->input_.owner,WM_COMMAND,advanced_document_id,reinterpret_cast<LPARAM>(window));return 0;}
                if (code == CBN_SELCHANGE)
                    self->selection_changed();
                else if (code == CBN_SETFOCUS)
                    PostMessageW(window,toolbar_focus_message,static_cast<WPARAM>(lp),0);
                else if (id == close_settings_id)
                    PostMessageW(self->input_.owner, settings_dismiss_message, 1, 0);
                else if(id==extra_models_control_id && code==BN_CLICKED){
                    // Feedback sits under its own row, like Start with Windows, and never
                    // replaces the screenshot-testing notice.
                    self->selection_changed();SetWindowTextW(self->extra_hint_,self->input_.settings.extra_models?L"Extra models are on. The next read can use more GPU memory.":L"Extra models are off. The next read uses less GPU memory.");
                    self->arrange();self->ensure_visible(self->extra_models_,self->extra_hint_);
                    NotifyWinEvent(EVENT_OBJECT_STATECHANGE,self->extra_models_,OBJID_CLIENT,CHILDID_SELF);NotifyWinEvent(EVENT_OBJECT_LIVEREGIONCHANGED,self->extra_hint_,OBJID_CLIENT,CHILDID_SELF);
                }
                else if(id==startup_control_id && code==BN_CLICKED){
                    const bool requested=SendMessageW(self->startup_,BM_GETCHECK,0,0)==BST_CHECKED;
                    const bool applied=self->input_.startup_changed && self->input_.startup_changed(requested);
                    if(applied)self->input_.startup_enabled=requested;
                    else SendMessageW(self->startup_,BM_SETCHECK,self->input_.startup_enabled?BST_CHECKED:BST_UNCHECKED,0);
                    SetWindowTextW(self->startup_hint_,startup_line(self->input_.startup_enabled,applied));
                    self->arrange();self->ensure_visible(self->startup_,self->startup_hint_);
                    NotifyWinEvent(EVENT_OBJECT_LIVEREGIONCHANGED,self->startup_hint_,OBJID_CLIENT,CHILDID_SELF);
                    NotifyWinEvent(EVENT_OBJECT_STATECHANGE,self->startup_,OBJID_CLIENT,CHILDID_SELF);
                }
                else if(id==cover_control_id && code==BN_CLICKED){
                    // The caller repaints the text on screen; the line says what it now does.
                    self->selection_changed();SetWindowTextW(self->cover_hint_,cover_line(self->input_.settings.cover_letters,style.palette.high_contrast));
                    self->arrange();self->ensure_visible(self->cover_,self->cover_hint_);
                    NotifyWinEvent(EVENT_OBJECT_STATECHANGE,self->cover_,OBJID_CLIENT,CHILDID_SELF);NotifyWinEvent(EVENT_OBJECT_LIVEREGIONCHANGED,self->cover_hint_,OBJID_CLIENT,CHILDID_SELF);
                }
                else if(id==screenshots_control_id && code==BN_CLICKED){
                    const bool requested=SendMessageW(self->screenshots_,BM_GETCHECK,0,0)==BST_CHECKED;
                    const bool applied=self->input_.screenshots_changed && self->input_.screenshots_changed(requested);
                    if(applied)self->input_.screenshots=requested;
                    else SendMessageW(self->screenshots_,BM_SETCHECK,self->input_.screenshots?BST_CHECKED:BST_UNCHECKED,0);
                    SetWindowTextW(self->screenshots_hint_,screenshots_line(self->input_.screenshots,!applied));
                    self->arrange();self->ensure_visible(self->screenshots_,self->screenshots_hint_);
                    NotifyWinEvent(EVENT_OBJECT_LIVEREGIONCHANGED,self->screenshots_hint_,OBJID_CLIENT,CHILDID_SELF);
                    NotifyWinEvent(EVENT_OBJECT_STATECHANGE,self->screenshots_,OBJID_CLIENT,CHILDID_SELF);
                }
                else if (id == memory_help_id && code == BN_CLICKED)
                {
                    self->help_open_ = !self->help_open_;
                    if (!self->help_open_) ShowWindow(self->help_, SW_HIDE);
                    SetWindowTextW(self->help_button_, self->help_open_ ? L"Hide model &memory help" : L"About model &memory");
                    set_control_icon(self->help_button_, self->help_open_ ? L'\xE70E' : L'\xE70D');
                    self->arrange();
                    if (self->help_open_) ShowWindow(self->help_, SW_SHOW);
                    self->ensure_visible(self->help_button_,self->help_open_?self->help_:nullptr);
                    RedrawWindow(window,nullptr,nullptr,RDW_INVALIDATE|RDW_ERASE|RDW_ALLCHILDREN);
                    NotifyWinEvent(EVENT_OBJECT_NAMECHANGE,self->help_button_,OBJID_CLIENT,CHILDID_SELF);
                    NotifyWinEvent(EVENT_OBJECT_STATECHANGE,self->help_button_,OBJID_CLIENT,CHILDID_SELF);
                }
                else if (id == quit_control_id)
                    PostMessageW(self->input_.owner, WM_COMMAND, quit_control_id, 0);
                return 0;
            }
            case WM_ACTIVATE:
                if (LOWORD(wp) == WA_INACTIVE)
                {
                    // Stock UIA Toggle/Invoke may activate the toolbar owner
                    // before focusing an owned popup's child. Keep the popup
                    // alive across that internal activation so its provider
                    // remains available to assistive technology.
                    const auto next = reinterpret_cast<HWND>(lp);
                    const bool internal = next == self->input_.owner ||
                        (next && (IsChild(self->input_.owner,next) || IsChild(window,next)));
                    SetPropW(self->input_.owner,L"OkuRead.Test.SettingsActivation",
                        reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(internal?1:next?2:3)));
                    if(internal)return 0;
                    // Never destroy a window inside its own activation change.
                    ShowWindow(window, SW_HIDE);
                    PostMessageW(self->input_.owner, settings_dismiss_message, 0, 0);
                }
                return 0;
            case WM_CLOSE:
                // Alt+F4 and other close requests take the one close path, as
                // Escape does: it owns the pause, focus and exposure records.
                PostMessageW(self->input_.owner, settings_dismiss_message, 1, 0);
                return 0;
            case WM_MOUSEWHEEL:
                self->scroll_to(self->offset_ - GET_WHEEL_DELTA_WPARAM(wp) * style.scale(48) / WHEEL_DELTA);
                return 0;
            case WM_VSCROLL: {
                SCROLLINFO info{sizeof(info), SIF_ALL};
                GetScrollInfo(window, SB_VERT, &info);
                const auto page = static_cast<int>(info.nPage);
                switch (LOWORD(wp))
                {
                case SB_LINEUP:
                    self->scroll_to(self->offset_ - style.scale(48));
                    break;
                case SB_LINEDOWN:
                    self->scroll_to(self->offset_ + style.scale(48));
                    break;
                case SB_PAGEUP:
                    self->scroll_to(self->offset_ - page);
                    break;
                case SB_PAGEDOWN:
                    self->scroll_to(self->offset_ + page);
                    break;
                case SB_TOP:
                    self->scroll_to(0);
                    break;
                case SB_BOTTOM:
                    self->scroll_to(self->content_height_);
                    break;
                case SB_THUMBTRACK:
                case SB_THUMBPOSITION:
                    self->scroll_to(info.nTrackPos);
                    break;
                default:
                    break;
                }
                return 0;
            }
            default:
                break;
            }
        }
        catch (...)
        {
            PostMessageW(self->input_.owner, settings_dismiss_message, 1, 0);
            return 0;
        }
        return DefWindowProcW(window, message, wp, lp);
    }
    Input input_;
    HWND popup_{}, heading_{}, help_{}, help_button_{}, notice_{}, quit_{}, close_{}, extra_models_{}, extra_hint_{}, startup_{}, startup_hint_{}, advanced_{}, advanced_hint_{}, document_{}, model_state_{};
    std::array<HWND,3> groups_{};
    HWND shortcuts_{}, shortcuts_note_{}, document_keys_note_{}, screenshots_{}, screenshots_hint_{}, cover_{}, cover_hint_{};
    std::array<HWND, prototype::shortcut_count> shortcut_rows_{};
    std::array<HWND, prototype::document_keys.size()> document_key_rows_{};
    bool help_open_{},advanced_open_{},shortcuts_open_{};
    HFONT heading_font_{}, section_font_{};
    std::array<HWND, 4> labels_{}, combos_{};
    std::vector<std::pair<HWND, LayoutRect>> placed_;
    std::vector<int> rules_; // Tops of the painted dividers, in content coordinates.
    int offset_{}, content_height_{}, shortcuts_rule_{-1};
    bool restore_{}, scrolls_{};
    [[nodiscard]] bool square() const noexcept { return scrolls_ || input_.style->palette.high_contrast; }
};
} // namespace okuread::native_ui
