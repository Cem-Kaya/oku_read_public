#include "settings_flyout.hpp"
#include "control_auto_hide.hpp"
#include <UIAutomation.h>
#include <algorithm>
#include <stdexcept>
#include <utility>

namespace okuread::native_ui
{
void SettingsFlyout::open(Input input)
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
    heading_ = text(L"Settings", 0, SS_NOPREFIX);
    groups_[0] = text(L"Reading", 0, SS_NOPREFIX);
    labels_[0] = text(L"Auto refresh &interval");
    combos_[0] = combo(interval_control_id);
    labels_[1] = text(L"&Appearance");
    combos_[1] = combo(appearance_control_id);
    cover_ = CreateWindowExW(0, L"BUTTON", L"&Cover original letters", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX | BS_MULTILINE,
                             0, 0, 1, 1, popup_, reinterpret_cast<HMENU>(static_cast<UINT_PTR>(cover_control_id)), GetModuleHandleW(nullptr), nullptr);
    SendMessageW(cover_, WM_SETFONT, reinterpret_cast<WPARAM>(style.font), FALSE);
    SendMessageW(cover_, BM_SETCHECK, input_.settings.cover_letters ? BST_CHECKED : BST_UNCHECKED, 0);
    paint_as(cover_, ControlKind::setting, style);
    cover_hint_ = text(cover_line(input_.settings.cover_letters, style.palette.high_contrast), cover_hint_id, SS_NOPREFIX);
    // Decision 0027: the strip hides while idle unless this is off.
    auto_hide_ = CreateWindowExW(0, L"BUTTON", prototype::auto_hide_label, WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX | BS_MULTILINE,
                                 0, 0, 1, 1, popup_, reinterpret_cast<HMENU>(static_cast<UINT_PTR>(auto_hide_control_id)), GetModuleHandleW(nullptr), nullptr);
    SendMessageW(auto_hide_, WM_SETFONT, reinterpret_cast<WPARAM>(style.font), FALSE);
    SendMessageW(auto_hide_, BM_SETCHECK, input_.settings.auto_hide_controls ? BST_CHECKED : BST_UNCHECKED, 0);
    paint_as(auto_hide_, ControlKind::setting, style);
    auto_hide_hint_ = text(prototype::auto_hide_state_line(input_.settings.auto_hide_controls), auto_hide_hint_id, SS_NOPREFIX);
    screenshots_ = CreateWindowExW(0, L"BUTTON", L"Include OkuRead text in &screenshots", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX | BS_MULTILINE,
                                   0, 0, 1, 1, popup_, reinterpret_cast<HMENU>(static_cast<UINT_PTR>(screenshots_control_id)), GetModuleHandleW(nullptr), nullptr);
    SendMessageW(screenshots_, WM_SETFONT, reinterpret_cast<WPARAM>(style.font), FALSE);
    SendMessageW(screenshots_, BM_SETCHECK, input_.screenshots ? BST_CHECKED : BST_UNCHECKED, 0);
    paint_as(screenshots_, ControlKind::setting, style);
    screenshots_hint_ = text(screenshots_line(input_.screenshots), screenshots_hint_id, SS_NOPREFIX);
    extra_models_ = CreateWindowExW(0, L"BUTTON", L"Use &extra models for faster reading (uses more GPU memory)", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX | BS_MULTILINE,
                                    0, 0, 1, 1, popup_, reinterpret_cast<HMENU>(static_cast<UINT_PTR>(extra_models_control_id)), GetModuleHandleW(nullptr), nullptr);
    SendMessageW(extra_models_, WM_SETFONT, reinterpret_cast<WPARAM>(style.font), FALSE);
    SendMessageW(extra_models_, BM_SETCHECK, input_.settings.extra_models ? BST_CHECKED : BST_UNCHECKED, 0);
    compact_label(extra_models_, L"&Extra models");
    paint_as(extra_models_, ControlKind::setting, style);
    extra_hint_ = text(L"Faster reading. Uses more GPU memory.", 0, SS_NOPREFIX);
    startup_ = CreateWindowExW(0, L"BUTTON", L"Start with &Windows", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX,
                               0, 0, 1, 1, popup_, reinterpret_cast<HMENU>(static_cast<UINT_PTR>(startup_control_id)), GetModuleHandleW(nullptr), nullptr);
    SendMessageW(startup_, WM_SETFONT, reinterpret_cast<WPARAM>(style.font), FALSE);
    SendMessageW(startup_, BM_SETCHECK, input_.startup_enabled ? BST_CHECKED : BST_UNCHECKED, 0);
    paint_as(startup_, ControlKind::setting, style);
    constexpr auto startup_help = L"When on, OkuRead starts in the tray at sign-in. Models load on the first read.";
    startup_hint_ = text(startup_help, startup_hint_id, SS_NOPREFIX);
    shortcuts_ = button(L"&Keyboard shortcuts", shortcuts_control_id, ControlKind::quiet);
    set_control_icon(shortcuts_, L'\xE70D');
    shortcuts_note_ = text(L"", shortcuts_note_id, SS_NOPREFIX);
    shortcut_labels_[0] = text(L"Acti&on");
    shortcut_combos_[0] = combo(shortcut_action_id);
    shortcut_labels_[1] = text(L"Modi&fiers");
    shortcut_combos_[1] = combo(shortcut_modifiers_id);
    shortcut_labels_[2] = text(L"Ke&y");
    shortcut_combos_[2] = combo(shortcut_key_id);
    shortcut_apply_ = button(L"Apply shortc&ut", shortcut_apply_id, ControlKind::primary);
    shortcut_reset_ = button(L"Reset all shor&tcuts", shortcut_reset_id);
    shortcut_status_ = text(L"", shortcut_status_id, SS_NOPREFIX);
    for (const auto &row : prototype::shortcut_rows)
        SendMessageW(shortcut_combos_[0], CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(row.name));
    for (const auto name : prototype::modifier_names)
        SendMessageW(shortcut_combos_[1], CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(name.data()));
    for (const auto key : prototype::shortcut_keys)
        SendMessageW(shortcut_combos_[2], CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(prototype::key_name(key).c_str()));
    // Start on the first unavailable action in the same order as the tray menu.
    unsigned first = 0;
    for (unsigned i = 0; i < prototype::shortcut_count; ++i)
        if (!prototype::shortcut_registered(input_.shortcuts, prototype::shortcut_rows[i].id))
        {
            first = i;
            break;
        }
    SendMessageW(shortcut_combos_[0], CB_SETCURSEL, first, 0);
    for (unsigned i = 0; i < shortcut_rows_.size(); ++i)
        shortcut_rows_[i] = text(L"", shortcut_first_id + i, SS_NOPREFIX);
    document_keys_note_ = text(prototype::document_keys_note, document_keys_note_id, SS_NOPREFIX);
    for (unsigned i = 0; i < document_key_rows_.size(); ++i)
        document_key_rows_[i] = text(prototype::document_key_line(i).c_str(), document_key_first_id + i, SS_NOPREFIX);
    advanced_ = button(L"Ad&vanced", advanced_control_id, ControlKind::quiet);
    set_control_icon(advanced_, L'\xE70D');
    advanced_hint_ = text(L"", advanced_hint_id, SS_NOPREFIX);
    document_ = button(prototype::workflow_labels::read_document.text, advanced_document_id);
    model_state_ = text((L"Models: " + input_.model_location).c_str(), advanced_models_id, SS_NOPREFIX);
    ocr_engine_label_ = text(L"OCR e&ngine");
    for (unsigned i = 0; i < engines_.size(); ++i)
    {
        const auto id = static_cast<UINT_PTR>(ocr_engine_control_id + i);
        const auto flags = WS_CHILD | BS_AUTORADIOBUTTON | BS_MULTILINE | (i == 0 ? WS_GROUP : 0);
        engines_[i] = CreateWindowExW(0, L"BUTTON", prototype::ocr_engine_labels[i], flags, 0, 0, 1, 1,
                                      popup_, reinterpret_cast<HMENU>(id), GetModuleHandleW(nullptr), nullptr);
        if (!engines_[i])
            throw std::runtime_error("OCR engine control could not be created.");
        SendMessageW(engines_[i], WM_SETFONT, reinterpret_cast<WPARAM>(style.font), FALSE);
        paint_as(engines_[i], ControlKind::radio, style);
    }
    ocr_engine_hint_ = text(L"", ocr_engine_hint_id, SS_NOPREFIX | WS_GROUP);
    groups_[1] = text(L"Model memory", 0, SS_NOPREFIX);
    labels_[2] = text(L"Keep in &GPU");
    combos_[2] = combo(gpu_control_id);
    labels_[3] = text(L"Keep in system &RAM");
    combos_[3] = combo(memory_control_id);
    help_button_ = button(L"About model &memory", memory_help_id, ControlKind::quiet);
    set_control_icon(help_button_, L'\xE70D');
    help_ = text(L"Timers start after the last read. CPU models use only the RAM timer. GPU models may also use RAM.\n"
                 L"Auto refresh keeps models ready and pauses here and in Read document. Show text off keeps reading available.",
                 0, SS_NOPREFIX);
    ShowWindow(help_, SW_HIDE);
    notice_ = text(input_.notice.c_str(), notice_control_id, SS_NOPREFIX);
    close_ = button(L"C&lose settings", close_settings_id);
    quit_ = button(L"&Quit OkuRead", quit_control_id);
    fill(combos_[0], prototype::interval_choices, input_.settings.interval_ms);
    for (const auto *label : prototype::appearance_labels)
        SendMessageW(combos_[1], CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(label));
    SendMessageW(combos_[1], CB_SETCURSEL, static_cast<unsigned>(input_.settings.appearance), 0);
    fill(combos_[2], prototype::gpu_choices, input_.settings.gpu_ms);
    fill(combos_[3], prototype::memory_choices, input_.settings.memory_ms);
    populate_ocr_engines();
    update_shortcut_text();
    select_shortcut();
    if (input_.properties)
    {
        for (const auto property : {PROPID_ACC_DESCRIPTION, HelpText_Property_GUID})
            (void)input_.properties->SetHwndPropStr(startup_, static_cast<DWORD>(OBJID_CLIENT), CHILDID_SELF, property, startup_help);
        for (const auto property : {PROPID_ACC_DESCRIPTION, HelpText_Property_GUID})
        {
            (void)input_.properties->SetHwndPropStr(shortcut_apply_, static_cast<DWORD>(OBJID_CLIENT), CHILDID_SELF,
                property, L"Save the selected shortcut. If it is unavailable, the previous shortcut stays in place.");
            (void)input_.properties->SetHwndPropStr(shortcut_reset_, static_cast<DWORD>(OBJID_CLIENT), CHILDID_SELF,
                property, L"Restore all nine global shortcuts to their defaults.");
        }
        (void)input_.properties->SetHwndPropStr(combos_[0], static_cast<DWORD>(OBJID_CLIENT), CHILDID_SELF,
                                                PROPID_ACC_DESCRIPTION, L"FPS is the maximum refresh rate. Actual speed depends on the screen and GPU.");
        for (const auto property : {PROPID_ACC_DESCRIPTION, HelpText_Property_GUID})
            (void)input_.properties->SetHwndPropStr(extra_models_, static_cast<DWORD>(OBJID_CLIENT), CHILDID_SELF, property,
                                                    L"Turn off to use less GPU memory. Reading uses the two standard models. Takes effect on the next read.");
        for (const auto property : {PROPID_ACC_DESCRIPTION, HelpText_Property_GUID})
            (void)input_.properties->SetHwndPropStr(cover_, static_cast<DWORD>(OBJID_CLIENT), CHILDID_SELF, property, cover_help);
        for (const auto property : {PROPID_ACC_DESCRIPTION, HelpText_Property_GUID})
            (void)input_.properties->SetHwndPropStr(auto_hide_, static_cast<DWORD>(OBJID_CLIENT), CHILDID_SELF, property, prototype::auto_hide_help);
        for (const auto property : {PROPID_ACC_DESCRIPTION, HelpText_Property_GUID})
            (void)input_.properties->SetHwndPropStr(screenshots_, static_cast<DWORD>(OBJID_CLIENT), CHILDID_SELF, property, screenshots_help);
        for (const auto property : {PROPID_ACC_DESCRIPTION, HelpText_Property_GUID})
            for (const auto engine : engines_)
                (void)input_.properties->SetHwndPropStr(engine, static_cast<DWORD>(OBJID_CLIENT), CHILDID_SELF, property, ocr_engine_help);
        VARIANT polite{};
        polite.vt = VT_I4;
        polite.lVal = 1;
        for (const auto status : {notice_, startup_hint_, extra_hint_, screenshots_hint_, cover_hint_, auto_hide_hint_, ocr_engine_hint_, shortcut_status_})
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
    GetObjectW(style.font, sizeof(strong), &strong);
    strong.lfWeight = FW_SEMIBOLD;
    section_font_ = CreateFontIndirectW(&strong);
    if (section_font_)
        for (const auto group : groups_)
            SendMessageW(group, WM_SETFONT, reinterpret_cast<WPARAM>(section_font_), FALSE);
    for (const auto item : {document_, model_state_, ocr_engine_label_, ocr_engine_hint_, groups_[1], labels_[2], combos_[2], labels_[3], combos_[3], help_button_, help_})
        ShowWindow(item, SW_HIDE);
    for (const auto item : shortcut_items())
        ShowWindow(item, SW_HIDE);
    arrange();
    native_app::capture_exposure().note(native_app::CaptureExposure::settings_open);
    ShowWindow(popup_, SW_SHOW);
    SetForegroundWindow(popup_);
    SetFocus(combos_[0]);
}

void SettingsFlyout::close(bool restore_focus)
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

bool SettingsFlyout::route(MSG &message)
{
    if (!popup_ || (message.hwnd != popup_ && !IsChild(popup_, message.hwnd)))
        return false;
    const auto focus = GetFocus();
    const bool combo = is_combo(focus);
    if (advanced_open_ && message.message == WM_SYSKEYDOWN && message.wParam == 'N' && (message.lParam & (1L << 29)))
    {
        for (const auto engine : engines_)
            if (SendMessageW(engine, BM_GETCHECK, 0, 0) == BST_CHECKED)
                SetFocus(engine);
        return true;
    }
    if (message.message == WM_KEYDOWN && message.wParam == VK_ESCAPE)
    {
        if (combo && SendMessageW(focus, CB_GETDROPPEDSTATE, 0, 0))
        {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
        else
            PostMessageW(input_.owner, settings_dismiss_message, 1, 0);
        return true;
    }
    if (message.message == WM_KEYDOWN && message.wParam == VK_RETURN &&
        (focus == quit_ || focus == close_ || focus == help_button_ || focus == startup_ || focus == extra_models_ || focus == advanced_ || focus == document_ || focus == shortcuts_ || focus == shortcut_apply_ || focus == shortcut_reset_ || focus == screenshots_ || focus == cover_ || focus == auto_hide_ ||
         std::find(engines_.begin(), engines_.end(), focus) != engines_.end()))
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

void SettingsFlyout::repaint()
{
    if (!popup_)
        return;
    caption_theme(popup_, input_.style->palette);
    if (const auto *line = cover_line(input_.settings.cover_letters, input_.style->palette.high_contrast);
        cover_hint_ && control_text(cover_hint_) != line)
    {
        SetWindowTextW(cover_hint_, line);
        arrange();
    }
    RedrawWindow(popup_, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
}

void SettingsFlyout::affinity(DWORD value)
{
    input_.affinity = value;
    if (popup_)
    {
        SetWindowDisplayAffinity(popup_, value);
        native_app::capture_exposure().note(native_app::CaptureExposure::settings_affinity);
    }
}

void SettingsFlyout::model_location(const std::wstring &location)
{
    if (input_.model_location == location)
        return;
    input_.model_location = location;
    if (model_state_)
    {
        SetWindowTextW(model_state_, (L"Models: " + location).c_str());
        if (advanced_open_)
            arrange();
    }
}

void SettingsFlyout::ocr_engines(unsigned available_mask)
{
    const unsigned sanitized = prototype::engine_availability(available_mask);
    if (!popup_ || !engines_[0])
    {
        input_.available_ocr_engines = sanitized;
        return;
    }
    if (sanitized == input_.available_ocr_engines)
        return;
    input_.available_ocr_engines = sanitized;
    const auto previous_hint = ocr_engine_hint_ ? control_text(ocr_engine_hint_) : std::wstring{};
    populate_ocr_engines();
    if (advanced_open_)
    {
        arrange();
        RedrawWindow(popup_, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
        if (ocr_engine_hint_ && control_text(ocr_engine_hint_) != previous_hint)
            NotifyWinEvent(EVENT_OBJECT_LIVEREGIONCHANGED, ocr_engine_hint_, OBJID_CLIENT, CHILDID_SELF);
    }
}

void SettingsFlyout::toggle_advanced()
{
    advanced_open_ = !advanced_open_;
    const auto contents = {document_, model_state_, ocr_engine_label_, ocr_engine_hint_, groups_[1], labels_[2], combos_[2], labels_[3], combos_[3], help_button_};
    if (advanced_open_)
        ShowWindow(advanced_hint_, SW_HIDE);
    else
    {
        for (const auto engine : engines_)
            ShowWindow(engine, SW_HIDE);
        for (const auto item : contents)
            ShowWindow(item, SW_HIDE);
        ShowWindow(help_, SW_HIDE);
        if (GetFocus() && IsChild(popup_, GetFocus()) && !IsWindowVisible(GetFocus()))
            SetFocus(advanced_);
    }
    SetWindowTextW(advanced_, advanced_open_ ? L"Hide ad&vanced" : L"Ad&vanced");
    set_control_icon(advanced_, advanced_open_ ? L'\xE70E' : L'\xE70D');
    arrange();
    if (advanced_open_)
    {
        for (const auto engine : engines_)
            ShowWindow(engine, SW_SHOW);
        for (const auto item : contents)
            ShowWindow(item, SW_SHOW);
        if (help_open_)
            ShowWindow(help_, SW_SHOW);
    }
    else
        ShowWindow(advanced_hint_, SW_SHOW);
    ensure_visible(advanced_, advanced_open_ ? document_ : nullptr);
    NotifyWinEvent(EVENT_OBJECT_NAMECHANGE, advanced_, OBJID_CLIENT, CHILDID_SELF);
    NotifyWinEvent(EVENT_OBJECT_STATECHANGE, advanced_, OBJID_CLIENT, CHILDID_SELF);
}

void SettingsFlyout::toggle_shortcuts()
{
    shortcuts_open_ = !shortcuts_open_;
    if (!shortcuts_open_)
    {
        for (const auto item : shortcut_items())
            ShowWindow(item, SW_HIDE);
        if (GetFocus() && IsChild(popup_, GetFocus()) && !IsWindowVisible(GetFocus()))
            SetFocus(shortcuts_);
    }
    else
        select_shortcut();
    SetWindowTextW(shortcuts_, shortcuts_open_ ? L"Hide &keyboard shortcuts" : L"&Keyboard shortcuts");
    set_control_icon(shortcuts_, shortcuts_open_ ? L'\xE70E' : L'\xE70D');
    arrange();
    if (shortcuts_open_)
        for (const auto item : shortcut_items())
            ShowWindow(item, SW_SHOW);
    ensure_visible(shortcuts_, shortcuts_open_ ? document_key_rows_.back() : nullptr);
    RedrawWindow(popup_, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
    NotifyWinEvent(EVENT_OBJECT_NAMECHANGE, shortcuts_, OBJID_CLIENT, CHILDID_SELF);
    NotifyWinEvent(EVENT_OBJECT_STATECHANGE, shortcuts_, OBJID_CLIENT, CHILDID_SELF);
}

std::vector<HWND> SettingsFlyout::shortcut_items() const
{
    std::vector<HWND> items{shortcuts_note_};
    for (unsigned i = 0; i < shortcut_combos_.size(); ++i)
    {
        items.push_back(shortcut_labels_[i]);
        items.push_back(shortcut_combos_[i]);
    }
    items.insert(items.end(), {shortcut_apply_, shortcut_reset_, shortcut_status_});
    items.insert(items.end(), shortcut_rows_.begin(), shortcut_rows_.end());
    items.push_back(document_keys_note_);
    items.insert(items.end(), document_key_rows_.begin(), document_key_rows_.end());
    return items;
}

bool SettingsFlyout::is_combo(HWND item) const noexcept
{
    return std::find(combos_.begin(), combos_.end(), item) != combos_.end() ||
           std::find(shortcut_combos_.begin(), shortcut_combos_.end(), item) != shortcut_combos_.end();
}

void SettingsFlyout::update_shortcut_text()
{
    using namespace prototype;
    const auto &keys = input_.settings.shortcuts;
    const bool available = shortcut_registered(input_.shortcuts, ShortcutAction::show_document);
    const auto chord = shortcut_of(keys, ShortcutAction::show_document).chord();
    const auto hint = available ? L"Read document (" + chord + L"), OCR engine, model memory"
                                : L"Read document, OCR engine, model memory";
    SetWindowTextW(advanced_hint_, hint.c_str());
    SetWindowTextW(shortcuts_note_, shortcut_note(input_.shortcuts).c_str());
    for (unsigned i = 0; i < shortcut_rows_.size(); ++i)
        SetWindowTextW(shortcut_rows_[i], shortcut_line(i, input_.shortcuts, keys).c_str());
    if (!input_.properties) return;
    const auto set = [&](HWND item, const MSAAPROPID &property, const std::wstring &text) {
        (void)input_.properties->SetHwndPropStr(item, static_cast<DWORD>(OBJID_CLIENT), CHILDID_SELF, property, text.c_str());
    };
    std::wstring help = L"Show or hide Read document, OCR engine and model memory options.";
    if (available) help += L" " + chord + L" opens the document directly.";
    for (const auto property : {PROPID_ACC_DESCRIPTION, HelpText_Property_GUID})
    {
        set(advanced_, property, help);
        set(shortcuts_, property, shortcuts_help(input_.shortcuts));
    }
    set(document_, PROPID_ACC_DESCRIPTION, control_help(workflow_labels::read_document, chord, available, HelpFor::description));
    set(document_, HelpText_Property_GUID, control_help(workflow_labels::read_document, chord, available, HelpFor::help_text));
    set(document_, AcceleratorKey_Property_GUID, available ? chord : L"");
}

void SettingsFlyout::shortcut_status(const std::wstring &message, bool speak)
{
    SetWindowTextW(shortcut_status_, message.c_str());
    if (!IsWindowVisible(shortcut_status_)) return;
    arrange();
    if (const auto focus = GetFocus(); focus && IsChild(popup_, focus))
        ensure_visible(focus, shortcut_status_);
    if (speak)
    {
        NotifyWinEvent(EVENT_OBJECT_NAMECHANGE, shortcut_status_, OBJID_CLIENT, CHILDID_SELF);
        NotifyWinEvent(EVENT_OBJECT_LIVEREGIONCHANGED, shortcut_status_, OBJID_CLIENT, CHILDID_SELF);
    }
}

std::optional<prototype::Shortcut> SettingsFlyout::selected_chord() const
{
    using namespace prototype;
    const auto mods = static_cast<unsigned>(SendMessageW(shortcut_combos_[1], CB_GETCURSEL, 0, 0));
    const auto key = static_cast<unsigned>(SendMessageW(shortcut_combos_[2], CB_GETCURSEL, 0, 0));
    if (mods >= modifier_names.size() || key >= shortcut_keys.size()) return {};
    return Shortcut{shortcut_keys[key], static_cast<ShortcutModifiers>(mods)};
}

void SettingsFlyout::shortcut_edited()
{
    using namespace prototype;
    const auto row = static_cast<unsigned>(SendMessageW(shortcut_combos_[0], CB_GETCURSEL, 0, 0));
    if (row >= shortcut_count) return;
    // Escape in a dropped list also sends CBN_CLOSEUP. Preserve any pending
    // edit when the action didn't change, and show the active key on undo.
    if (row != shortcut_row_)
        select_shortcut();
    else if (const auto key = selected_chord())
    {
        const auto &keys = input_.settings.shortcuts;
        shortcut_status(*key == shortcut_of(keys, shortcut_rows[row].id) ? shortcut_line(row, input_.shortcuts, keys)
                                                            : key->chord() + L". Choose Apply shortcut to save.", false);
    }
}

void SettingsFlyout::select_shortcut(bool show_status)
{
    using namespace prototype;
    const auto row = static_cast<unsigned>(SendMessageW(shortcut_combos_[0], CB_GETCURSEL, 0, 0));
    if (row >= shortcut_count) return;
    shortcut_row_ = row;
    const auto key = shortcut_of(input_.settings.shortcuts, shortcut_rows[row].id);
    const auto index = std::find(shortcut_keys.begin(), shortcut_keys.end(), key.key) - shortcut_keys.begin();
    SendMessageW(shortcut_combos_[1], CB_SETCURSEL, static_cast<unsigned>(key.modifiers), 0);
    SendMessageW(shortcut_combos_[2], CB_SETCURSEL, static_cast<WPARAM>(index), 0);
    if (show_status)
        shortcut_status(shortcut_line(row, input_.shortcuts, input_.settings.shortcuts), true);
}

void SettingsFlyout::apply_shortcut(bool reset)
{
    using namespace prototype;
    const auto row = shortcut_row_;
    const auto key = selected_chord();
    if (!key || !input_.change_shortcuts) return;
    const auto bit = shortcut_rows[row].bit();
    auto next = reset ? default_shortcuts : input_.settings.shortcuts;
    if (!reset) next[bit] = *key;
    const auto result = input_.change_shortcuts(next, reset ? std::nullopt : std::optional{bit});
    std::wstring message;
    switch (result.error)
    {
    case ShortcutError::none:
        input_.settings.shortcuts = next;
        input_.shortcuts = result.registered;
        update_shortcut_text();
        if (reset) select_shortcut(false);
        message = reset ? L"All shortcuts restored to defaults." : L"Saved. " + shortcut_line(row, input_.shortcuts, next);
        break;
    case ShortcutError::invalid:
        message = next[result.bit].chord() + L" is reserved. Choose another key.";
        break;
    case ShortcutError::duplicate:
        for (const auto &action : shortcut_rows)
            if (action.bit() == result.bit)
                message = next[bit].chord() + L" is assigned to " + action.name + L". Choose another key.";
        break;
    case ShortcutError::unavailable:
        message = L"Windows could not register " + next[result.bit].chord() + L". It may be in use.";
        break;
    case ShortcutError::save_failed:
        message = L"OkuRead could not save the settings file.";
        break;
    }
    if (result.error != ShortcutError::none) message += L" Shortcuts unchanged.";
    shortcut_status(message, true);
}

void SettingsFlyout::populate_ocr_engines()
{
    const unsigned mask = input_.available_ocr_engines | prototype::default_ocr_engines_mask;
    const auto saved = static_cast<unsigned>(input_.settings.ocr_engine);
    const auto selected = saved < engines_.size() && (mask & (1U << saved)) ? saved : 0U;
    const auto focus = GetFocus();
    bool move_focus = false;
    for (unsigned i = 0; i < engines_.size(); ++i)
    {
        const auto item = engines_[i];
        const bool enabled = (mask & (1U << i)) != 0;
        if (focus == item && !enabled)
            move_focus = true;
        std::wstring name = prototype::ocr_engine_labels[i];
        if (!enabled)
            name += !input_.available_ocr_engines ? L" (checking)" : L" (unavailable)";
        if (control_text(item) != name)
            SetWindowTextW(item, name.c_str());
        EnableWindow(item, enabled);
        SendMessageW(item, BM_SETCHECK, i == selected ? BST_CHECKED : BST_UNCHECKED, 0);
        const auto bits = GetWindowLongPtrW(item, GWL_STYLE);
        SetWindowLongPtrW(item, GWL_STYLE, i == selected ? bits | WS_TABSTOP : bits & ~WS_TABSTOP);
    }
    if (move_focus)
        SetFocus(engines_[selected]);
    SetWindowTextW(ocr_engine_hint_, ocr_engine_line(input_.settings.ocr_engine, input_.available_ocr_engines).c_str());
}

void SettingsFlyout::ocr_engine_edited(unsigned index)
{
    if (!advanced_open_ || index >= engines_.size() || !IsWindowEnabled(engines_[index]))
        return;
    input_.settings.ocr_engine = static_cast<prototype::OcrEngine>(index);
    populate_ocr_engines();
    selection_changed();
    ensure_visible(engines_[index], ocr_engine_hint_);
    NotifyWinEvent(EVENT_OBJECT_LIVEREGIONCHANGED, ocr_engine_hint_, OBJID_CLIENT, CHILDID_SELF);
}

void SettingsFlyout::selection_changed()
{
    auto next = input_.settings;
    next.extra_models = SendMessageW(extra_models_, BM_GETCHECK, 0, 0) == BST_CHECKED;
    next.cover_letters = SendMessageW(cover_, BM_GETCHECK, 0, 0) == BST_CHECKED;
    next.auto_hide_controls = SendMessageW(auto_hide_, BM_GETCHECK, 0, 0) == BST_CHECKED;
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
    if (!result.memory_raised)
        SetWindowTextW(notice_, input_.notice.c_str());
    arrange();
    if (result.memory_raised)
    {
        NotifyWinEvent(EVENT_OBJECT_LIVEREGIONCHANGED, notice_, OBJID_CLIENT, CHILDID_SELF);
        NotifyWinEvent(EVENT_SYSTEM_ALERT, notice_, OBJID_CLIENT, CHILDID_SELF);
    }
    if (input_.changed)
        input_.changed(result.value, result.memory_raised);
}

void SettingsFlyout::arrange()
{
    const auto &style = *input_.style;
    const auto dc = GetDC(popup_);
    GdiPick font(dc, style.font);
    const auto pad = style.scale(12), gap = style.scale(6), margin = style.scale(8);
    const auto line = text_extent(dc, L"M").cy;
    const auto row = std::max<int>(style.scale(34), line + style.scale(10));
    int label_width{}, combo_width{};
    for (std::size_t i = 0; i < (advanced_open_ ? labels_.size() : 2); ++i)
        label_width = std::max<int>(label_width, text_extent(dc, control_text(labels_[i])).cx);
    if (advanced_open_)
        label_width = std::max<int>(label_width, text_extent(dc, control_text(ocr_engine_label_)).cx);
    for (const auto item : {cover_, auto_hide_, screenshots_, extra_models_, startup_})
        label_width = std::max<int>(label_width, setting_label_width(dc, item));
    const auto widest = [&](auto &&choices) {
        for (const auto &choice : choices)
            combo_width = std::max<int>(combo_width, text_extent(dc, choice.label).cx);
    };
    widest(prototype::interval_choices);
    widest(prototype::gpu_choices);
    widest(prototype::memory_choices);
    for (const auto *label : prototype::ocr_engine_labels)
        combo_width = std::max<int>(combo_width, text_extent(dc, label).cx);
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
        const auto setting = [&](HWND item, HWND hint) {
            const auto reach = style.scale(8);
            value_width(item, stacked ? 0 : combo_width);
            add(item, pad - reach, content + 2 * reach, setting_height(dc, style, item, content + 2 * reach));
            y -= gap / 2;
            add(hint, pad, content, text_extent(dc, control_text(hint), content).cy);
        };
        const auto shortcut_block = [&] {
            rules_.push_back(y);
            shortcuts_rule_ = y;
            y += gap;
            add(shortcuts_, pad, content, button_height(dc, style, control_text(shortcuts_), content, true));
            if (!shortcuts_open_)
                return;
            const auto paragraph = [&](HWND item) {
                add(item, pad, content, text_extent(dc, control_text(item), content).cy);
            };
            paragraph(shortcuts_note_);
            // Use full rows when the selected action or its modifiers need
            // the width. Tab order stays the same in either arrangement.
            for (unsigned i = 0; i < shortcut_combos_.size(); ++i)
            {
                const auto label = shortcut_labels_[i];
                const auto field = shortcut_combos_[i];
                if (!i || stacked)
                {
                    paragraph(label);
                    add(field, pad, content, row);
                }
                else
                {
                    placed.push_back({label, {pad, y + (row - line) / 2, label_width, line}});
                    add(field, pad + content - combo_width, combo_width, row);
                }
            }
            for (const auto item : {shortcut_apply_, shortcut_reset_})
                add(item, pad, content, button_height(dc, style, control_text(item), content, false));
            paragraph(shortcut_status_);
            y += gap;
            const auto rows = [&](std::span<const HWND> lines) {
                for (const auto r : lines)
                {
                    add(r, pad, content, text_extent(dc, control_text(r), content).cy);
                    y -= gap / 2;
                }
                y += gap / 2;
            };
            rows(shortcut_rows_);
            y += gap / 2;
            paragraph(document_keys_note_);
            rows(document_key_rows_);
        };
        add(heading_, pad, content, line * 5 / 4 + style.scale(2));
        for (std::size_t i = 0; i < (advanced_open_ ? labels_.size() : 2); ++i)
        {
            if (i == 0 || i == 2)
            {
                if (i == 2)
                {
                    setting(cover_, cover_hint_);
                    setting(auto_hide_, auto_hide_hint_);
                    setting(screenshots_, screenshots_hint_);
                    setting(extra_models_, extra_hint_);
                    setting(startup_, startup_hint_);
                    shortcut_block();
                    add(advanced_, pad, content, button_height(dc, style, control_text(advanced_), content, true));
                    add(document_, pad, content, button_height(dc, style, control_text(document_), content, false));
                    add(model_state_, pad, content, text_extent(dc, control_text(model_state_), content).cy);
                    add(ocr_engine_label_, pad, content, text_extent(dc, control_text(ocr_engine_label_), content).cy);
                    for (const auto engine : engines_)
                    {
                        const auto text_width = std::max<int>(1, content - line - style.scale(32));
                        const auto height = text_extent(dc, control_text(engine), text_width).cy + style.scale(10);
                        add(engine, pad, content, std::max<int>(row, height));
                    }
                    add(ocr_engine_hint_, pad, content, text_extent(dc, control_text(ocr_engine_hint_), content).cy);
                }
                y += gap;
                if (i == 2)
                    rules_.push_back(y - gap / 2);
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
        if (!advanced_open_)
        {
            setting(cover_, cover_hint_);
            setting(auto_hide_, auto_hide_hint_);
            setting(screenshots_, screenshots_hint_);
            setting(extra_models_, extra_hint_);
            setting(startup_, startup_hint_);
            shortcut_block();
            add(advanced_, pad, content, button_height(dc, style, control_text(advanced_), content, true));
            add(advanced_hint_, pad, content, text_extent(dc, control_text(advanced_hint_), content).cy);
        }
        else
        {
            add(help_button_, pad, content, button_height(dc, style, control_text(help_button_), content, true));
            if (help_open_)
                add(help_, pad, content, text_extent(dc, control_text(help_), content).cy);
        }
        if (!control_text(notice_).empty())
            add(notice_, pad, content, text_extent(dc, control_text(notice_), content).cy);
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
    if (scrolls_)
        SetScrollPos(popup_, SB_VERT, offset_, TRUE);
    content_height_ = height;
    SetWindowPos(popup_, HWND_TOPMOST, place.bounds.x, place.bounds.y, place.bounds.width, place.bounds.height,
                 SWP_NOACTIVATE | SWP_FRAMECHANGED);
    if (square())
        SetWindowRgn(popup_, nullptr, TRUE);
    else
        round_window(popup_, style.scale(44));
    for (const auto item : combos_)
        SendMessageW(item, CB_SETITEMHEIGHT, static_cast<WPARAM>(-1), std::max(1, row - style.scale(6)));
    for (const auto item : shortcut_combos_)
        SendMessageW(item, CB_SETITEMHEIGHT, static_cast<WPARAM>(-1), std::max(1, row - style.scale(6)));
    move_children();
    SetPropW(popup_, L"OkuRead.Settings.ShortcutsRule", reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(shortcuts_rule_ + 1)));
    SetPropW(popup_, L"OkuRead.Settings.RuleHeight", reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(rule_height())));
    ReleaseDC(popup_, dc);
}

void SettingsFlyout::paint_rules(HDC dc, const RECT &area) const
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

void SettingsFlyout::move_children()
{
    for (const auto &[item, box] : placed_)
    {
        MoveWindow(item, box.x, box.y - offset_, box.width, is_combo(item) ? box.height * 8 : box.height, TRUE);
    }
}

void SettingsFlyout::scroll_to(int value)
{
    RECT area{};
    GetClientRect(popup_, &area);
    offset_ = std::clamp(value, 0, std::max<int>(0, content_height_ - area.bottom));
    SetScrollPos(popup_, SB_VERT, offset_, TRUE);
    move_children();
    InvalidateRect(popup_, nullptr, TRUE);
}

void SettingsFlyout::ensure_visible(HWND item, HWND following)
{
    RECT area{}, box{};
    GetClientRect(popup_, &area);
    GetWindowRect(item, &box);
    MapWindowPoints(nullptr, popup_, reinterpret_cast<POINT *>(&box), 2);
    if (is_combo(item))
        box.bottom = box.top + std::max<LONG>(1, static_cast<LONG>(SendMessageW(item, CB_GETITEMHEIGHT, static_cast<WPARAM>(-1), 0)) + 6);
    if (following)
    {
        RECT next{};
        GetWindowRect(following, &next);
        MapWindowPoints(nullptr, popup_, reinterpret_cast<POINT *>(&next), 2);
        box.bottom = std::min(next.bottom, box.top + area.bottom);
    }
    if (box.top < 0)
        scroll_to(offset_ + box.top);
    else if (box.bottom > area.bottom)
        scroll_to(offset_ + box.bottom - area.bottom);
}

HWND SettingsFlyout::line_under(HWND item) const noexcept
{
    if (std::find(engines_.begin(), engines_.end(), item) != engines_.end())
        return ocr_engine_hint_;
    if (item == shortcut_apply_ || item == shortcut_reset_)
        return shortcut_status_;
    return item == cover_ ? cover_hint_ : item == auto_hide_ ? auto_hide_hint_ : item == extra_models_ ? extra_hint_ : item == startup_ ? startup_hint_
           : item == screenshots_ ? screenshots_hint_ : nullptr;
}

void SettingsFlyout::destroy() noexcept
{
    if (!popup_)
        return;
    const auto window = popup_;
    popup_ = nullptr;
    native_app::capture_exposure().note(native_app::CaptureExposure::settings_close);
    heading_ = help_ = help_button_ = notice_ = quit_ = close_ = extra_models_ = extra_hint_ = startup_ = startup_hint_ = advanced_ = advanced_hint_ = document_ = model_state_ = shortcuts_ = shortcuts_note_ = document_keys_note_ = screenshots_ = screenshots_hint_ = cover_ = cover_hint_ = auto_hide_ = auto_hide_hint_ = ocr_engine_label_ = ocr_engine_hint_ = nullptr;
    engines_.fill(nullptr);
    groups_.fill(nullptr);
    shortcut_apply_ = shortcut_reset_ = shortcut_status_ = nullptr;
    shortcut_labels_.fill(nullptr);
    shortcut_combos_.fill(nullptr);
    shortcut_rows_.fill(nullptr);
    document_key_rows_.fill(nullptr);
    help_open_ = false;
    advanced_open_ = false;
    shortcuts_open_ = false;
    rules_.clear();
    shortcuts_rule_ = -1;
    RemovePropW(window, L"OkuRead.Settings.ShortcutsRule");
    RemovePropW(window, L"OkuRead.Settings.RuleHeight");
    combos_.fill(nullptr);
    labels_.fill(nullptr);
    offset_ = 0;
    placed_.clear();
    DestroyWindow(window);
    native_app::capture_exposure().note(native_app::CaptureExposure::settings_close);
    if (heading_font_)
        DeleteObject(heading_font_);
    heading_font_ = nullptr;
    if (section_font_)
        DeleteObject(section_font_);
    section_font_ = nullptr;
    scrolls_ = false;
}

LRESULT CALLBACK SettingsFlyout::procedure(HWND window, UINT message, WPARAM wp, LPARAM lp) noexcept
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
            const auto dc = reinterpret_cast<HDC>(wp);
            RECT area{};
            GetClientRect(window, &area);
            paint_shell(dc, area, style, self->square() ? 0 : 44);
            self->paint_rules(dc, area);
            return 0;
        }
        case toolbar_focus_message:
            if (GetParent(reinterpret_cast<HWND>(wp)) == window)
                self->ensure_visible(reinterpret_cast<HWND>(wp), self->line_under(reinterpret_cast<HWND>(wp)));
            return 0;
        case WM_CTLCOLORSTATIC:
        case WM_CTLCOLORLISTBOX: {
            const auto item = reinterpret_cast<HWND>(lp);
            const bool quiet = item == self->extra_hint_ || item == self->startup_hint_ || item == self->advanced_hint_ ||
                               item == self->model_state_ || item == self->help_ || item == self->shortcuts_note_ || item == self->document_keys_note_ ||
                               item == self->screenshots_hint_ || item == self->cover_hint_ || item == self->auto_hide_hint_ ||
                               item == self->ocr_engine_hint_;
            SetTextColor(reinterpret_cast<HDC>(wp), colorref(quiet ? style.palette.muted : style.palette.text));
            SetBkColor(reinterpret_cast<HDC>(wp), colorref(style.palette.window));
            return reinterpret_cast<LRESULT>(style.window);
        }
        case WM_COMMAND: {
            const auto id = LOWORD(wp), code = HIWORD(wp);
            if (id == advanced_control_id) { if (code == BN_CLICKED) self->toggle_advanced(); return 0; }
            if (id == shortcuts_control_id) { if (code == BN_CLICKED) self->toggle_shortcuts(); return 0; }
            if (id == shortcut_apply_id || id == shortcut_reset_id)
            {
                if (code == BN_CLICKED && self->shortcuts_open_) self->apply_shortcut(id == shortcut_reset_id);
                return 0;
            }
            if (id >= shortcut_action_id && id <= shortcut_key_id && (code == CBN_SELCHANGE || code == CBN_CLOSEUP))
            {
                // Moving a dropped list while updating the status can dismiss
                // it mid-selection. Wait until Windows settles Enter or Escape.
                if (code == CBN_SELCHANGE && SendMessageW(self->shortcut_combos_[id - shortcut_action_id], CB_GETDROPPEDSTATE, 0, 0))
                    return 0;
                self->shortcut_edited();
                return 0;
            }
            if (id >= ocr_engine_control_id && id < ocr_engine_hint_id)
            {
                if (code == BN_CLICKED)
                    self->ocr_engine_edited(id - ocr_engine_control_id);
                return 0;
            }
            if (id == advanced_document_id) { PostMessageW(self->input_.owner, WM_COMMAND, advanced_document_id, reinterpret_cast<LPARAM>(window)); return 0; }
            if (code == CBN_SELCHANGE)
                self->selection_changed();
            else if (code == CBN_SETFOCUS)
                PostMessageW(window, toolbar_focus_message, static_cast<WPARAM>(lp), 0);
            else if (id == close_settings_id)
                PostMessageW(self->input_.owner, settings_dismiss_message, 1, 0);
            else if (id == extra_models_control_id && code == BN_CLICKED)
            {
                self->selection_changed();
                SetWindowTextW(self->extra_hint_, self->input_.settings.extra_models ? L"Extra models are on. The next read can use more GPU memory." : L"Extra models are off. The next read uses less GPU memory.");
                self->arrange();
                self->ensure_visible(self->extra_models_, self->extra_hint_);
                NotifyWinEvent(EVENT_OBJECT_STATECHANGE, self->extra_models_, OBJID_CLIENT, CHILDID_SELF);
                NotifyWinEvent(EVENT_OBJECT_LIVEREGIONCHANGED, self->extra_hint_, OBJID_CLIENT, CHILDID_SELF);
            }
            else if (id == startup_control_id && code == BN_CLICKED)
            {
                const bool requested = SendMessageW(self->startup_, BM_GETCHECK, 0, 0) == BST_CHECKED;
                const bool applied = self->input_.startup_changed && self->input_.startup_changed(requested);
                if (applied)
                    self->input_.startup_enabled = requested;
                else
                    SendMessageW(self->startup_, BM_SETCHECK, self->input_.startup_enabled ? BST_CHECKED : BST_UNCHECKED, 0);
                SetWindowTextW(self->startup_hint_, startup_line(self->input_.startup_enabled, applied));
                self->arrange();
                self->ensure_visible(self->startup_, self->startup_hint_);
                NotifyWinEvent(EVENT_OBJECT_LIVEREGIONCHANGED, self->startup_hint_, OBJID_CLIENT, CHILDID_SELF);
                NotifyWinEvent(EVENT_OBJECT_STATECHANGE, self->startup_, OBJID_CLIENT, CHILDID_SELF);
            }
            else if (id == cover_control_id && code == BN_CLICKED)
            {
                self->selection_changed();
                SetWindowTextW(self->cover_hint_, cover_line(self->input_.settings.cover_letters, style.palette.high_contrast));
                self->arrange();
                self->ensure_visible(self->cover_, self->cover_hint_);
                NotifyWinEvent(EVENT_OBJECT_STATECHANGE, self->cover_, OBJID_CLIENT, CHILDID_SELF);
                NotifyWinEvent(EVENT_OBJECT_LIVEREGIONCHANGED, self->cover_hint_, OBJID_CLIENT, CHILDID_SELF);
            }
            else if (id == auto_hide_control_id && code == BN_CLICKED)
            {
                self->selection_changed();
                SetWindowTextW(self->auto_hide_hint_, prototype::auto_hide_state_line(self->input_.settings.auto_hide_controls));
                self->arrange();
                self->ensure_visible(self->auto_hide_, self->auto_hide_hint_);
                NotifyWinEvent(EVENT_OBJECT_STATECHANGE, self->auto_hide_, OBJID_CLIENT, CHILDID_SELF);
                NotifyWinEvent(EVENT_OBJECT_LIVEREGIONCHANGED, self->auto_hide_hint_, OBJID_CLIENT, CHILDID_SELF);
            }
            else if (id == screenshots_control_id && code == BN_CLICKED)
            {
                const bool requested = SendMessageW(self->screenshots_, BM_GETCHECK, 0, 0) == BST_CHECKED;
                const bool applied = self->input_.screenshots_changed && self->input_.screenshots_changed(requested);
                if (applied)
                    self->input_.screenshots = requested;
                else
                    SendMessageW(self->screenshots_, BM_SETCHECK, self->input_.screenshots ? BST_CHECKED : BST_UNCHECKED, 0);
                SetWindowTextW(self->screenshots_hint_, screenshots_line(self->input_.screenshots, !applied));
                self->arrange();
                self->ensure_visible(self->screenshots_, self->screenshots_hint_);
                NotifyWinEvent(EVENT_OBJECT_LIVEREGIONCHANGED, self->screenshots_hint_, OBJID_CLIENT, CHILDID_SELF);
                NotifyWinEvent(EVENT_OBJECT_STATECHANGE, self->screenshots_, OBJID_CLIENT, CHILDID_SELF);
            }
            else if (id == memory_help_id && code == BN_CLICKED)
            {
                self->help_open_ = !self->help_open_;
                if (!self->help_open_)
                    ShowWindow(self->help_, SW_HIDE);
                SetWindowTextW(self->help_button_, self->help_open_ ? L"Hide model &memory help" : L"About model &memory");
                set_control_icon(self->help_button_, self->help_open_ ? L'\xE70E' : L'\xE70D');
                self->arrange();
                if (self->help_open_)
                    ShowWindow(self->help_, SW_SHOW);
                self->ensure_visible(self->help_button_, self->help_open_ ? self->help_ : nullptr);
                RedrawWindow(window, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
                NotifyWinEvent(EVENT_OBJECT_NAMECHANGE, self->help_button_, OBJID_CLIENT, CHILDID_SELF);
                NotifyWinEvent(EVENT_OBJECT_STATECHANGE, self->help_button_, OBJID_CLIENT, CHILDID_SELF);
            }
            else if (id == quit_control_id)
                PostMessageW(self->input_.owner, WM_COMMAND, quit_control_id, 0);
            return 0;
        }
        case WM_ACTIVATE:
            if (LOWORD(wp) == WA_INACTIVE)
            {
                const auto next = reinterpret_cast<HWND>(lp);
                const bool internal = next == self->input_.owner ||
                                      (next && (IsChild(self->input_.owner, next) || IsChild(window, next)));
                SetPropW(self->input_.owner, L"OkuRead.Test.SettingsActivation",
                         reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(internal ? 1 : next ? 2 : 3)));
                if (internal)
                    return 0;
                ShowWindow(window, SW_HIDE);
                PostMessageW(self->input_.owner, settings_dismiss_message, 0, 0);
            }
            return 0;
        case WM_CLOSE:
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
            case SB_LINEUP: self->scroll_to(self->offset_ - style.scale(48)); break;
            case SB_LINEDOWN: self->scroll_to(self->offset_ + style.scale(48)); break;
            case SB_PAGEUP: self->scroll_to(self->offset_ - page); break;
            case SB_PAGEDOWN: self->scroll_to(self->offset_ + page); break;
            case SB_TOP: self->scroll_to(0); break;
            case SB_BOTTOM: self->scroll_to(self->content_height_); break;
            case SB_THUMBTRACK:
            case SB_THUMBPOSITION: self->scroll_to(info.nTrackPos); break;
            default: break;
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
} // namespace okuread::native_ui
