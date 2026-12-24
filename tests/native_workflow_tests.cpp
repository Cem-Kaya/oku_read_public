#include "native_workflow.hpp"
#include "capture_route.hpp"
#include "accelerator.hpp"
#include "control_auto_hide.hpp"
#include "report_consent.hpp"
#include <okuread/prototype/packaged_gpu.hpp>
#include "protocol.hpp"
#include "refresh_deadline.hpp"
#include "shortcut_registration.hpp"
#include "tray_status.hpp"
#include "ui_settings.hpp"
#include <algorithm>
#include <array>
#include <cstdio>
#include <cwctype>
#include <map>
#include <set>
#include <vector>

// Window-free checks: no capture, windows, input, settings or Magnifier access.
namespace
{
using namespace okuread::prototype;
using okuread::RequestToken;
using Command = WorkflowCommand;
using State = WorkflowState;

unsigned failures{}, checks{};
void check(bool passed, const char *what, int line)
{
    ++checks;
    if (passed)
        return;
    ++failures;
    std::printf("FAILED line %d: %s\n", line, what);
}
#define CHECK(condition) check((condition), #condition, __LINE__)
bool contains(const std::wstring &text, std::wstring_view part)
{
    return text.find(part) != std::wstring::npos;
}

RequestToken begin(NativeWorkflow &flow)
{
    return flow.dispatch(Command::refresh).start.value();
}
RequestToken ready(NativeWorkflow &flow, const wchar_t *text = L"first snapshot text")
{
    const auto token = begin(flow);
    (void)flow.completed(token, text, 3, 1);
    return token;
}

void startup_is_idle()
{
    NativeWorkflow flow;
    CHECK(flow.state() == State::closed);
    CHECK(!flow.snapshot());
    CHECK(!flow.controls_visible());
    CHECK(!flow.hold_clicks());
    CHECK(!flow.active_request());
    CHECK(!continuous_available);
    CHECK(contains(flow.status(), L"Capture and OCR are stopped"));
    CHECK(contains(flow.document_title(), L"no snapshot"));
}
void pause_retires_authority_and_retains_snapshot()
{
    NativeWorkflow flow;
    const auto original=ready(flow);
    (void)flow.set_hold_clicks(true);
    const auto replacement=begin(flow);
    const auto pause=flow.dispatch(Command::toggle_pause);
    CHECK(pause.hide_all && pause.cancel && !pause.start && !pause.exit_process);
    CHECK(flow.state()==State::paused && flow.paused() && flow.overlay_open());
    CHECK(flow.snapshot()->token==original && flow.snapshot()->text==L"first snapshot text");
    CHECK(!flow.accepts(replacement) && !flow.dispatch(Command::show_document).show_document);
    const auto resume=flow.dispatch(Command::toggle_pause);
    CHECK(resume.publish && !resume.start && !flow.paused());
    CHECK(flow.state()==State::ready && flow.hold_clicks());
    CHECK(!flow.accepts(replacement)); // Resume must not revive cancelled authority.
    const auto late=flow.completed(replacement,L"late",1,1);
    CHECK(late.rejected && !late.publish && !late.start);
    CHECK(flow.snapshot()->token==original && flow.state()==State::ready);
    CHECK(flow.dispatch(Command::show_document).show_document);
    const auto next=begin(flow);
    CHECK(next.session>replacement.session && flow.accepts(next));
    CHECK(flow.completed(next,L"next",1,1).publish);
}
void pause_without_snapshot_and_close()
{
    NativeWorkflow flow;
    (void)flow.dispatch(Command::toggle_pause);
    CHECK(flow.paused() && !flow.active_request() && flow.brief()==L"Paused");
    const auto resumed=flow.dispatch(Command::toggle_pause);
    CHECK(resumed.start && flow.accepts(*resumed.start));
    (void)flow.dispatch(Command::toggle_pause);
    const auto stale=flow.completed(*resumed.start,L"late",1,1);
    CHECK(stale.rejected && flow.paused() && !flow.snapshot());
    (void)flow.dispatch(Command::close_overlay);
    CHECK(!flow.paused() && !flow.overlay_open() && !flow.snapshot());
    CHECK(flow.dispatch(Command::refresh).start.has_value());
    (void)flow.dispatch(Command::toggle_pause);
    (void)flow.invalidate(WorkflowInvalidation::display_changed);
    CHECK(!flow.paused() && !flow.overlay_open());
}
void tray_tip_states_and_shortcuts()
{
    NativeWorkflow flow;
    const auto tip=[&](unsigned available=all_shortcuts_mask,bool automatic=false,bool preparing=false) {
        return okuread::native_app::tray_tip(flow,automatic,preparing,available,default_shortcuts);
    };
    CHECK(contains(tip(),L"Ctrl+Alt+G turns the overlay on"));
    CHECK(contains(tip(0),L"Select to show the controls"));
    const auto token=begin(flow);
    CHECK(contains(tip(),L"Reading the screen"));
    CHECK(contains(tip(all_shortcuts_mask,false,true),L"One-time setup"));
    (void)flow.completed(token,L"one two three",3,1);
    CHECK(contains(tip(),L"Ready · 3 words") && contains(tip(),L"Ctrl+Alt+G turns the overlay off"));
    CHECK(contains(tip(all_shortcuts_mask,true),L"Auto refresh on"));
    CHECK(!contains(tip(),L"one two"));
    (void)flow.dispatch(Command::toggle_pause);
    CHECK(contains(tip(),L"Paused\nCtrl+Alt+Shift+P resumes"));
    CHECK(contains(tip(0),L"Paused\nSelect to show the controls"));
    (void)flow.dispatch(Command::close_overlay);
    CHECK(contains(tip(),L"Overlay off") && contains(tip(),L"Ctrl+Alt+G turns the overlay on"));
    (void)flow.dispatch(Command::refresh);
    (void)flow.invalidate(WorkflowInvalidation::display_changed);
    CHECK(contains(tip(),L"Display changed") && tip().size()<=127);
    CHECK(okuread::native_app::tray_tip(std::wstring(130,L'X'),false,true).size()==127);
}
void shortcuts_keep_toggle_separate_from_refresh()
{
    using A = ShortcutAction;
    CHECK(shortcut_count == 9 && all_shortcuts_mask == 511);
    // The v1 file stores chords in ShortcutAction order; this string is the
    // compatibility contract for settings files already on disk.
    CHECK(serialize_shortcuts(default_shortcuts) ==
          "Ctrl+Alt+G,Ctrl+Alt+O,Ctrl+Alt+T,Ctrl+Alt+Shift+P,Ctrl+Alt+Shift+R,Ctrl+Alt+Shift+A,Ctrl+Alt+Shift+C,"
          "Ctrl+Alt+Shift+T,Ctrl+Alt+Shift+S");
    const std::array persisted{A::toggle_overlay, A::show_controls, A::show_document, A::pause, A::refresh,
                               A::auto_refresh, A::click_through, A::show_text, A::settings};
    for (unsigned bit = 0; bit < persisted.size(); ++bit)
    {
        CHECK(shortcut_bit(persisted[bit]) == bit && shortcut_defaults[bit].action == persisted[bit]);
        CHECK(&shortcut_of(default_shortcuts, persisted[bit]) == &default_shortcuts[bit]);
        CHECK(shortcut_registered(1U << bit, persisted[bit]) && !shortcut_registered(all_shortcuts_mask & ~(1U << bit), persisted[bit]));
    }
    // Toggle and Refresh are distinct actions with distinct default keys.
    CHECK(shortcut_of(default_shortcuts, A::toggle_overlay).chord() == L"Ctrl+Alt+G");
    CHECK(shortcut_of(default_shortcuts, A::refresh).chord() == L"Ctrl+Alt+Shift+R");
}
void shortcut_rows_follow_the_tray_menu_and_remap_by_action()
{
    using A = ShortcutAction;
    // Display order (tray menu, top to bottom) differs from persisted order.
    const std::array display{A::toggle_overlay, A::refresh, A::show_controls, A::pause, A::auto_refresh,
                             A::click_through, A::show_text, A::settings, A::show_document};
    std::set<unsigned> bits;
    for (unsigned row = 0; row < shortcut_rows.size(); ++row)
    {
        CHECK(shortcut_rows[row].bit() == shortcut_bit(display[row]));
        CHECK(bits.insert(shortcut_rows[row].bit()).second);
    }
    CHECK(std::wstring(shortcut_rows[1].name) == workflow_labels::refresh.name);
    CHECK(std::wstring(shortcut_rows[8].name) == workflow_labels::read_document.name);
    // Remapping one action moves only that action's chord, in every consumer.
    auto keys = default_shortcuts;
    keys[shortcut_bit(A::show_controls)] = {'K', ShortcutModifiers::control_shift};
    keys[shortcut_bit(A::pause)] = {first_function_key + 3, ShortcutModifiers::control_shift};
    CHECK(parse_shortcuts(serialize_shortcuts(keys)) == keys);
    CHECK(shortcut_line(2, all_shortcuts_mask, keys) == L"Show controls: Ctrl+Shift+K");
    CHECK(shortcut_line(3, all_shortcuts_mask, keys) == L"Pause or resume: Ctrl+Shift+F4");
    CHECK(shortcut_line(1, all_shortcuts_mask, keys) == L"Refresh: Ctrl+Alt+Shift+R");
    CHECK(contains(minimized_line(true, false, keys), L"Ctrl+Shift+K"));
    CHECK(contains(okuread::native_app::tray_tip(L"Paused", true, true, true, true, keys), L"Ctrl+Shift+F4"));
    NativeWorkflow flow;
    (void)ready(flow);
    (void)flow.dispatch(Command::toggle_pause);
    CHECK(flow.paused() && contains(okuread::native_app::tray_tip(flow, false, false, all_shortcuts_mask, keys), L"Paused\nCtrl+Shift+F4 resumes"));
}
void shortcut_preferences_and_accessible_names()
{
    using enum ShortcutModifiers;
    UiSettings settings;
    const auto original = serialize(settings);
    CHECK(original.find("shortcuts=") == std::string::npos);
    CHECK(parse_settings(original) == settings);
    for(unsigned id=0;id<ocr_engine_count;++id) {
        auto choice=settings;
        choice.ocr_engine=static_cast<OcrEngine>(id);
        CHECK(parse_settings(serialize(choice))==choice);
    }
    CHECK(!parse_settings(original+"ocr_engine=cpu\n"));
    CHECK(!parse_settings(original.substr(0,original.find("ocr_engine="))+"ocr_engine=unsupported\n"));
    CHECK(parse_settings(original.substr(0, original.find("extra_models="))) == settings);
    auto &keys = settings.shortcuts;
    keys[0] = {'9', control_shift};
    keys[1] = {'U', control_alt_shift};
    keys[2] = {'D', control_shift};
    keys[3] = {first_function_key + 10, control_alt_shift};
    for (const bool cover : {false, true})
        for (const bool hide : {false, true})
        {
            settings.cover_letters = cover;
            settings.auto_hide_controls = hide;
            const auto saved = serialize(settings);
            CHECK(saved.size() <= maximum_settings_bytes && parse_settings(saved) == settings);
            CHECK(!parse_settings(saved + "shortcuts=" + serialize_shortcuts(keys) + "\n"));
            CHECK(!parse_settings(saved.substr(0, saved.size() - 1)));
        }
    for (const auto mods : {control_alt, control_alt_shift, control_shift})
        for (const auto key : shortcut_keys)
        {
            auto trial = keys;
            trial[0] = {key, mods};
            CHECK(parse_shortcuts(serialize_shortcuts(trial)).has_value() == valid_shortcuts(trial));
        }
    CHECK(!parse_shortcuts("Ctrl+Shift+F12"));
    for (const auto *part : {"Ctrl+Alt+P", "Ctrl+Alt+R", "Ctrl+Shift+F12", "G", "Alt+A", "Ctrl+Alt+O", "Ctrl+Alt+X,"})
    {
        const auto list = serialize_shortcuts(default_shortcuts);
        CHECK(!parse_settings(original + "shortcuts=" + part + list.substr(list.find(',')) + "\n"));
    }
    CHECK(shortcut_line(0, all_shortcuts_mask, keys) == L"Turn overlay on or off: Ctrl+Shift+9");
    CHECK(shortcut_line(8, 0, keys) == L"Read document: Ctrl+Shift+D, unavailable");
    CHECK(contains(minimized_line(true, false, keys), L"Ctrl+Alt+Shift+U"));
    CHECK(contains(minimize_help(true, false, keys), L"Ctrl+Alt+Shift+U"));
    CHECK(!contains(minimize_help(false, true, keys), L"Ctrl+"));
    CHECK(contains(okuread::native_app::tray_tip(L"Ready", false, true, false, false, keys), L"Ctrl+Shift+9"));
    CHECK(contains(okuread::native_app::tray_tip(L"Paused", true, true, true, true, keys), L"Ctrl+Alt+Shift+F11"));
    CHECK(!contains(okuread::native_app::tray_tip(L"Ready", false, false, false, false, keys), L"Ctrl+"));
}

// Decision 0027: Cover original letters and Auto-hide start on. Each saved
// choice is written explicitly, so an off choice survives a restart; a file
// from an older build without the line gets the current default.
void cover_and_auto_hide_defaults_keep_saved_choices()
{
    const UiSettings defaults;
    CHECK(defaults.cover_letters && defaults.auto_hide_controls);
    const auto saved = serialize(defaults);
    CHECK(saved.find("\ncover_letters=1\n") != std::string::npos);
    CHECK(saved.find("\nauto_hide=1\n") != std::string::npos);
    CHECK(saved.find("cover_letters=") < saved.find("auto_hide="));
    const std::string base = "okuread-ui-settings-v1\ninterval_ms=3000\nappearance=system\ngpu_ms=60000\nmemory_ms=900000\n";
    // Files written by earlier builds.
    for (const auto *legacy : {"", "extra_models=1\n", "extra_models=0\n"})
    {
        const auto value = parse_settings(base + legacy);
        CHECK(value && value->cover_letters && value->auto_hide_controls);
    }
    const auto old_on = parse_settings(base + "extra_models=1\ncover_letters=1\n");
    CHECK(old_on && old_on->cover_letters && old_on->auto_hide_controls);
    const auto old_keys = parse_settings(base + "extra_models=1\nshortcuts=" + serialize_shortcuts(default_shortcuts) + "\n");
    CHECK(old_keys && old_keys->cover_letters && old_keys->auto_hide_controls);
    // An explicit off is kept, written again, and read back.
    const auto cover_off = parse_settings(base + "extra_models=1\ncover_letters=0\n");
    CHECK(cover_off && !cover_off->cover_letters && cover_off->auto_hide_controls);
    CHECK(cover_off && serialize(*cover_off).find("\ncover_letters=0\n") != std::string::npos && parse_settings(serialize(*cover_off)) == cover_off);
    const auto hide_off = parse_settings(base + "extra_models=1\ncover_letters=1\nauto_hide=0\n");
    CHECK(hide_off && hide_off->cover_letters && !hide_off->auto_hide_controls);
    CHECK(hide_off && serialize(*hide_off).find("\nauto_hide=0\n") != std::string::npos && parse_settings(serialize(*hide_off)) == hide_off);
    const auto hide_only = parse_settings(base + "extra_models=1\nauto_hide=0\n");
    CHECK(hide_only && hide_only->cover_letters && !hide_only->auto_hide_controls);
    auto keyed = defaults;
    keyed.auto_hide_controls = false;
    keyed.cover_letters = false;
    keyed.shortcuts[0] = {'9', ShortcutModifiers::control_shift};
    CHECK(parse_settings(serialize(keyed)) == keyed);
    // All or nothing: order, repetition and range are checked.
    for (const auto *bad : {"extra_models=1\nauto_hide=1\ncover_letters=1\n", "extra_models=1\nauto_hide=1\nauto_hide=1\n",
                            "extra_models=1\nauto_hide=2\n", "extra_models=1\nauto_hide=-1\n", "extra_models=1\nauto_hide=\n",
                            "extra_models=1\nauto_hide=1", "extra_models=1\nautohide=1\n",
                            "extra_models=1\ncover_letters=1\ncover_letters=0\n", "extra_models=1\ncover_letters=2\n"})
        CHECK(!parse_settings(base + bad));
}

void auto_hide_rules()
{
    using Step = AutoHideStep;
    AutoHideFacts idle;
    idle.enabled = idle.overlay_open = idle.strip_shown = idle.settled = true;
    CHECK(auto_hide_step(idle) == Step::idle);
    // Off, closed or already hidden: nothing to do, even while in use.
    for (bool AutoHideFacts::*field : {&AutoHideFacts::enabled, &AutoHideFacts::overlay_open, &AutoHideFacts::strip_shown})
    {
        auto facts = idle;
        facts.*field = false;
        CHECK(auto_hide_step(facts) == Step::stop);
        facts.keyboard_inside = facts.pointer_inside = true;
        CHECK(auto_hide_step(facts) == Step::stop);
    }
    // Minimize, Close, Quit and a desktop change keep their own rules.
    for (bool AutoHideFacts::*field : {&AutoHideFacts::minimized, &AutoHideFacts::leaving})
    {
        auto facts = idle;
        facts.*field = true;
        CHECK(auto_hide_step(facts) == Step::stop);
    }
    // In use, or not settled: the idle time starts again.
    for (bool AutoHideFacts::*field : {&AutoHideFacts::settings_open, &AutoHideFacts::setup_open,
                                       &AutoHideFacts::keyboard_inside, &AutoHideFacts::pointer_inside})
    {
        auto facts = idle;
        facts.*field = true;
        CHECK(auto_hide_step(facts) == Step::wait);
    }
    auto reading = idle;
    reading.settled = false;
    CHECK(auto_hide_step(reading) == Step::wait);
    CHECK(!auto_hide_due(auto_hide_idle - std::chrono::milliseconds(1)) && auto_hide_due(auto_hide_idle));
    CHECK(auto_hide_poll < auto_hide_idle);
    CHECK(auto_hide_due(std::chrono::milliseconds(300), std::chrono::milliseconds(300)));
    // The spoken line names only a way back that works now.
    auto keys = default_shortcuts;
    keys[shortcut_bit(ShortcutAction::show_controls)] = {'K', ShortcutModifiers::control_shift};
    CHECK(auto_hidden_line(true, true, keys) == L"Controls hidden · Ctrl+Shift+K shows them");
    CHECK(contains(auto_hidden_line(true, false), shortcut_of(default_shortcuts, ShortcutAction::show_controls).chord()));
    CHECK(auto_hidden_line(false, true, keys) == L"Controls hidden · OkuRead tray icon shows them");
    CHECK(!contains(auto_hidden_line(false, false, keys), L"Ctrl+") && contains(auto_hidden_line(false, false, keys), L"start OkuRead again"));
    std::wstring label = auto_hide_label;
    std::erase(label, L'&');
    CHECK(label == auto_hide_name);
    CHECK(contains(auto_hide_state_line(true), L"On.") && contains(auto_hide_state_line(false), L"Off."));
    CHECK(contains(auto_hide_help, L"Show controls") && contains(auto_hide_help, L"Read document"));
}

// Decision 0027: Report an issue asks on every use and says what each choice does.
void report_question_and_link_rules()
{
    using namespace okuread::native_ui;
    const std::wstring body = report_body;
    for (const auto *part : {L"every monitor", L"clipboard", L"Ctrl+V", L"public", L"never submit", L"submits nothing",
                             L"private information", L"cannot attach", L"displays", L"OkuRead settings"})
        CHECK(contains(body, part));
    CHECK(!contains(body, L"OCR") && !contains(body, L"napshot"));
    const auto count_of = [](std::wstring_view text, wchar_t c) { return std::count(text.begin(), text.end(), c); };
    // Three choices with their own access keys; Cancel is plain (Esc and Enter choose it).
    const auto key = [](const wchar_t *label) {
        const std::wstring_view text(label);
        return text.find(L'&') == std::wstring_view::npos ? L'\0'
                                                          : static_cast<wchar_t>(std::towupper(text[text.find(L'&') + 1]));
    };
    CHECK(count_of(report_with_label, L'&') == 1 && count_of(report_without_label, L'&') == 1);
    CHECK(key(report_with_label) != key(report_without_label) && key(report_cancel_label) == L'\0');
    for (const auto *help : {report_with_help, report_without_help, report_cancel_help})
        CHECK(!std::wstring(help).empty() && !contains(help, L"Ctrl+Alt"));
    CHECK(contains(report_cancel_help, L"Nothing"));
    // Pictures are refused while anything could change under them.
    CHECK(report_screenshots_refusal({}) == ReportRefusal::none);
    CHECK(report_screenshots_refusal({true, false, false}) == ReportRefusal::reading);
    CHECK(report_screenshots_refusal({true, true, true}) == ReportRefusal::unsettled);
    CHECK(report_screenshots_refusal({false, false, true}) == ReportRefusal::document);
    for (const auto refusal : {ReportRefusal::reading, ReportRefusal::unsettled, ReportRefusal::document})
        CHECK(contains(report_refusal_line(refusal), L"not taken"));
    CHECK(std::wstring_view(report_refusal_line(ReportRefusal::none)).empty());
    // Every line says what did or did not happen.
    CHECK(contains(report_cancelled_line, L"Nothing copied or opened"));
    CHECK(contains(report_test_line, L"Nothing captured, copied or opened"));
    CHECK(contains(report_opened_with_line, L"Ctrl+V") && contains(report_opened_with_line, L"private"));
    CHECK(contains(report_capture_failed_line, L"not opened"));
    CHECK(contains(report_browser_failed_copied_line, L"Nothing was sent"));
    // Only the public repository's new-issue form, in URL characters only.
    const std::wstring base(report_url_prefix);
    CHECK(report_url_acceptable(base));
    CHECK(report_url_acceptable(base + L"?title=OkuRead%200.2&body=%E2%80%A6-._~"));
    for (const auto &bad :
         {std::wstring{}, std::wstring(L"http://github.com/Cem-Kaya/oku_read_public/issues/new"),
          std::wstring(L"https://github.com/Cem-Kaya/oku_read_public/issues/newer"),
          std::wstring(L"https://github.com.evil.example/Cem-Kaya/oku_read_public/issues/new"),
          std::wstring(L"https://github.com/Cem-Kaya/another_repository/issues/new"), base + L"/../x", base + L"?title=a b",
          base + L"?title=\"x\"", base + L"?title=%G0", base + L"?title=%4", base + L"?body=\u00e9",
          base + L"?body=a\r\nb", base + L"?" + std::wstring(report_url_limit, L'a')})
        CHECK(!report_url_acceptable(bad));
}

void shortcut_updates_are_transactional()
{
    using enum ShortcutModifiers;
    ShortcutRegistration registry;
    auto current = default_shortcuts;
    std::map<unsigned, Shortcut> owned;
    std::optional<Shortcut> occupied = current[2];
    const auto acquire = [&](unsigned id, Shortcut key) {
        CHECK(id && id <= 2 * shortcut_count && !owned.contains(id));
        for (const auto &[existing, chord] : owned)
            CHECK(existing != id && chord != key);
        if (occupied == key) return false;
        owned.emplace(id, key);
        return true;
    };
    const auto release = [&](unsigned id) { CHECK(owned.erase(id) == 1); };
    registry.start(current, acquire);
    CHECK(registry.mask() == (all_shortcuts_mask & ~4U));
    bool writable = true;
    unsigned saves{};
    const auto apply = [&](const ShortcutSet &next, std::optional<unsigned> bit) {
        const auto before = owned;
        const auto result = registry.change(current, next, bit, acquire, release, [&] {
            ++saves;
            // No working chord is released until the write succeeds.
            for (const auto &[id, key] : before)
                CHECK(owned.at(id) == key);
            return writable;
        });
        if (result.error == ShortcutError::none) current = next;
        else CHECK(owned == before);
        CHECK(result.registered == registry.mask() && !registry.action(0));
        for (const auto &[id, key] : owned)
            CHECK(current.at(registry.action(id).value()) == key);
        return result;
    };
    auto candidate = current;
    candidate[0] = current[4];
    CHECK(apply(candidate, 0).error == ShortcutError::duplicate);
    candidate[0] = {'R', control_alt};
    CHECK(apply(candidate, 0).error == ShortcutError::invalid);
    candidate[0] = {'B', control_shift};
    occupied = candidate[0];
    CHECK(apply(candidate, 0).error == ShortcutError::unavailable && !saves);
    occupied.reset();
    writable = false;
    CHECK(apply(candidate, 0).error == ShortcutError::save_failed && saves == 1);
    writable = true;
    CHECK(apply(candidate, 0).registered == (all_shortcuts_mask & ~4U));
    CHECK(!registry.action(1) && current == candidate && saves == 2);
    CHECK(apply(current, 2).registered == all_shortcuts_mask && saves == 2);
    candidate[1] = {'X', control_shift};
    CHECK(apply(candidate, 1).error == ShortcutError::none);
    occupied = default_shortcuts[1]; // Reset acquired G before finding O busy.
    CHECK(apply(default_shortcuts, std::nullopt).error == ShortcutError::unavailable);
    CHECK(current == candidate);
    occupied.reset();
    CHECK(apply(default_shortcuts, std::nullopt).error == ShortcutError::none);
    candidate = current;
    std::swap(candidate[0], candidate[1]);
    CHECK(apply(candidate, std::nullopt).error == ShortcutError::none);
    CHECK(apply(default_shortcuts, std::nullopt).error == ShortcutError::none);
    registry.stop(release);
    CHECK(!registry.mask() && owned.empty());
}
void read_shortcut_toggles_and_refresh_remains_explicit()
{
    NativeWorkflow flow;
    CHECK(flow.toggle_action() == Command::refresh && !flow.overlay_open());
    const auto opened = flow.dispatch(Command::toggle_overlay);
    CHECK(opened.start.has_value());
    CHECK(opened.show_controls);
    CHECK(!opened.focus_controls);
    CHECK(!opened.hide_all);
    CHECK(flow.overlay_open());
    CHECK(flow.state() == State::busy);
    CHECK(flow.toggle_action() == Command::close_overlay && flow.accepts(*opened.start));
    (void)flow.completed(*opened.start, L"text", 1, 1);
    CHECK(flow.toggle_action() == Command::close_overlay && flow.snapshot());
    for (unsigned press = 0; press < 3; ++press)
    {
        const auto again = flow.dispatch(Command::refresh);
        CHECK(!again.hide_all);
        CHECK(!again.exit_process);
        CHECK(flow.controls_visible());
        CHECK(flow.state() == State::busy);
        CHECK(flow.snapshot() && flow.snapshot()->text == L"text");
        const auto token = again.start.value();
        CHECK(token.session == opened.start->session);
        CHECK(token.request > opened.start->request);
        (void)flow.completed(token, L"text", 1, 1);
    }
    const auto closed = flow.dispatch(Command::toggle_overlay);
    CHECK(closed.hide_all && !closed.start && !closed.exit_process);
    CHECK(!flow.overlay_open() && !flow.snapshot());
    CHECK(!flow.controls_visible());
    const auto reopened = flow.dispatch(Command::toggle_overlay);
    CHECK(reopened.start && !reopened.hide_all);
    CHECK(reopened.start->session > opened.start->session);
    CHECK(flow.overlay_open());
    // A second press while capture is still running cancels instead of
    // queuing another read. A late result must not resurrect the overlay.
    const auto cancelled = flow.dispatch(Command::toggle_overlay);
    CHECK(cancelled.hide_all && cancelled.cancel && !cancelled.start);
    CHECK(!flow.overlay_open());
    const auto late = flow.completed(*reopened.start, L"late", 1, 1);
    CHECK(late.rejected && !late.publish && !late.start);
    CHECK(!flow.snapshot() && flow.state() == State::closed);
    const auto next = flow.dispatch(Command::toggle_overlay);
    CHECK(next.start && flow.accepts(*next.start));
}
void repeat_requests_coalesce_to_latest()
{
    NativeWorkflow flow;
    const auto first = begin(flow);
    const auto second = flow.dispatch(Command::refresh), third = flow.dispatch(Command::refresh);
    CHECK(!second.start);
    CHECK(!third.start);
    CHECK(second.cancel);
    CHECK(third.cancel);
    CHECK(!flow.accepts(first));
    const auto finished = flow.completed(first, L"stale screen", 2, 1);
    CHECK(finished.rejected);
    CHECK(!finished.publish);
    CHECK(!flow.snapshot());
    const auto latest = finished.start.value();
    CHECK(flow.accepts(latest));
    CHECK(flow.state() == State::busy);
    CHECK(flow.completed(latest, L"latest", 1, 1).publish);
    CHECK(flow.snapshot()->text == L"latest");
    CHECK(flow.state() == State::ready);
}
void timeout_retires_only_its_own_read()
{
    NativeWorkflow flow;
    RefreshDeadline deadline;
    const auto retained = ready(flow);
    const auto first = begin(flow);
    const auto initial_timer = deadline.arm(first);
    const auto setup_timer = deadline.arm(first);
    CHECK(!deadline.expired(initial_timer, first));
    CHECK(deadline.expired(setup_timer, first) == first);
    const auto read_timer = deadline.arm(first);
    CHECK(!deadline.expired(setup_timer, first));
    CHECK(!flow.dispatch(Command::refresh).start);
    CHECK(!flow.dispatch(Command::refresh).start);
    const auto expired = deadline.expired(read_timer, flow.active_request());
    CHECK(expired == first);
    CHECK(deadline.clear() == read_timer);
    const auto effect = flow.failed(expired.value(), WorkflowFailure::timed_out);
    CHECK(effect.rejected && effect.start && !effect.publish);
    const auto latest = effect.start.value();
    CHECK(latest.request == first.request + 2);
    CHECK(flow.snapshot()->token == retained && !flow.failure());
    const auto next_timer = deadline.arm(latest);
    CHECK(!deadline.expired(read_timer, latest));
    CHECK(!deadline.expired(next_timer, first));
    CHECK(flow.completed(first, L"late", 1, 1).rejected);
    CHECK(flow.failed(first, WorkflowFailure::timed_out).rejected);
    CHECK(flow.active_request() == latest && flow.accepts(latest));
    CHECK(flow.completed(latest, L"replacement", 1, 1).publish);
    CHECK(!deadline.expired(next_timer, flow.active_request()));
    CHECK(flow.snapshot()->text == L"replacement");

    const auto alone = begin(flow);
    CHECK(!flow.failed(alone, WorkflowFailure::timed_out).start);
    CHECK(!flow.active_request() && flow.failure() == WorkflowFailure::timed_out);
    CHECK(flow.snapshot()->token == latest);
    for (const auto stop : {Command::toggle_pause, Command::close_overlay, Command::quit})
    {
        NativeWorkflow stopped;
        const auto old = begin(stopped);
        const auto timer = deadline.arm(old);
        CHECK(!stopped.dispatch(Command::refresh).start);
        CHECK(stopped.dispatch(stop).cancel);
        CHECK(deadline.clear() == timer && !deadline.expired(timer, old));
        const auto drained = stopped.failed(old, WorkflowFailure::timed_out);
        CHECK(drained.rejected && !drained.start && !stopped.active_request());
    }
}
void snapshot_is_retained_during_replacement()
{
    NativeWorkflow flow;
    const auto first = ready(flow);
    const auto *held = flow.snapshot();
    CHECK(held && held->token == first);
    const auto second = begin(flow);
    CHECK(flow.snapshot() && flow.snapshot()->text == L"first snapshot text");
    CHECK(contains(flow.status(), L"previous snapshot stays available"));
    CHECK(contains(flow.document_title(), L"previous snapshot; new read running"));
    CHECK(flow.dispatch(Command::show_document).show_document);
    const auto replaced = flow.completed(second, L"second", 1, 1);
    CHECK(replaced.publish);
    CHECK(replaced.status_changed);
    CHECK(flow.snapshot()->text == L"second");
    CHECK(flow.snapshot()->token == second);
}
void failure_retains_and_recovers()
{
    for (const auto failure : {WorkflowFailure::ocr_worker, WorkflowFailure::invalid_result,
                               WorkflowFailure::capture_exclusion, WorkflowFailure::incomplete_capture})
    {
        NativeWorkflow flow;
        (void)ready(flow);
        const auto effects = flow.failed(begin(flow), failure);
        CHECK(effects.status_changed);
        CHECK(!effects.publish);
        CHECK(!effects.hide_all);
        CHECK(flow.state() == State::error);
        CHECK(flow.snapshot() && flow.snapshot()->text == L"first snapshot text");
        CHECK(contains(flow.status(), L"previous snapshot is still available"));
        CHECK(contains(flow.status(), L"Press Refresh"));
        CHECK(contains(flow.document_title(), L"latest read failed"));
        CHECK(flow.dispatch(Command::show_document).show_document);
        const auto retry = begin(flow);
        CHECK(flow.state() == State::busy);
        (void)flow.completed(retry, L"recovered", 1, 1);
        CHECK(flow.state() == State::ready);
        CHECK(flow.snapshot()->text == L"recovered");
        CHECK(!contains(flow.status(), L"Press Refresh"));
    }
    NativeWorkflow first_read;
    (void)first_read.failed(begin(first_read), WorkflowFailure::ocr_worker);
    CHECK(first_read.state() == State::error);
    CHECK(!first_read.snapshot());
    CHECK(contains(first_read.status(), L"No snapshot is available"));
}
void malformed_counts_cannot_replace_text()
{
    struct Case
    {
        const wchar_t *text;
        unsigned words, lines;
    };
    for (const auto &bad :
         {Case{L"", 1, 1}, Case{L"text", 0, 0}, Case{L"text", 1, 0}, Case{L"text", 0, 1}, Case{L"text", 2, 3}})
    {
        NativeWorkflow flow;
        (void)ready(flow);
        const auto effects = flow.completed(begin(flow), bad.text, bad.words, bad.lines);
        CHECK(!effects.publish);
        CHECK(flow.state() == State::error);
        CHECK(flow.snapshot()->text == L"first snapshot text");
    }
}
void empty_read_replaces_old_text()
{
    NativeWorkflow flow;
    (void)ready(flow);
    const auto effects = flow.completed(begin(flow), L"", 0, 0);
    CHECK(effects.publish);
    CHECK(flow.state() == State::empty);
    CHECK(!flow.snapshot());
    CHECK(contains(flow.status(), L"No text was recognized"));
    const auto reading = flow.dispatch(Command::show_document);
    CHECK(!reading.show_document);
    CHECK(reading.show_controls);
}
void busy_and_ready_status()
{
    NativeWorkflow flow;
    const auto token = begin(flow);
    CHECK(flow.status() == L"Reading the screen.");
    (void)flow.completed(token, L"one", 1, 1);
    CHECK(flow.status() == L"Snapshot ready: 1 word on 1 line. Capture and OCR are stopped.");
    (void)flow.completed(begin(flow), L"a b c", 3, 2);
    CHECK(flow.status() == L"Snapshot ready: 3 words on 2 lines. Capture and OCR are stopped.");
}
void close_revokes_and_keeps_tray()
{
    NativeWorkflow flow;
    const auto token = ready(flow);
    (void)flow.set_hold_clicks(true);
    const auto closed = flow.dispatch(Command::close_overlay);
    CHECK(closed.hide_all);
    CHECK(!closed.exit_process);
    CHECK(!closed.cancel);
    CHECK(flow.state() == State::closed);
    CHECK(!flow.snapshot());
    CHECK(!flow.controls_visible());
    CHECK(!flow.accepts(token));
    CHECK(contains(flow.status(), L"remains in the tray"));
    CHECK(contains(flow.status(), L"Capture and OCR are stopped"));
    CHECK(flow.overlay_unavailable(token).rejected);
    const auto reopened = flow.dispatch(Command::refresh).start.value();
    CHECK(reopened.session > token.session);
    CHECK(!flow.accepts(token));
    CHECK(flow.accepts(reopened));
}
void late_result_after_close_is_rejected()
{
    NativeWorkflow flow;
    const auto token = begin(flow);
    const auto closed = flow.dispatch(Command::close_overlay);
    CHECK(closed.cancel);
    CHECK(closed.hide_all);
    CHECK(!flow.accepts(token));
    CHECK(contains(flow.status(), L"Finishing in-flight GPU work"));
    const auto late = flow.completed(token, L"late secret", 2, 1);
    CHECK(late.rejected);
    CHECK(!late.publish);
    CHECK(!late.show_controls);
    CHECK(!late.show_document);
    CHECK(!late.start);
    CHECK(!late.exit_process);
    CHECK(flow.state() == State::closed);
    CHECK(!flow.snapshot());
    CHECK(contains(flow.status(), L"Capture and OCR are stopped"));
}
void refresh_during_drain_waits_for_worker()
{
    NativeWorkflow flow;
    const auto token = begin(flow);
    (void)flow.dispatch(Command::close_overlay);
    const auto queued = flow.dispatch(Command::refresh);
    CHECK(!queued.start);
    CHECK(flow.state() == State::busy);
    const auto drained = flow.failed(token, WorkflowFailure::ocr_worker);
    CHECK(drained.rejected);
    CHECK(flow.state() == State::busy);
    const auto started = drained.start.value();
    CHECK(started.session > token.session);
    CHECK(flow.accepts(started));
    CHECK(flow.completed(started, L"new", 1, 1).publish);
}
void results_retire_once()
{
    NativeWorkflow flow;
    const auto token = ready(flow);
    CHECK(flow.completed(token, L"again", 1, 1).rejected);
    CHECK(flow.failed(token, WorkflowFailure::ocr_worker).rejected);
    CHECK(flow.completed({token.session + 1, token.request}, L"forged", 1, 1).rejected);
    CHECK(flow.completed({token.session, token.request + 1}, L"forged", 1, 1).rejected);
    CHECK(flow.completed(RequestToken{}, L"forged", 1, 1).rejected);
    CHECK(!flow.accepts(RequestToken{}));
    CHECK(flow.state() == State::ready);
    CHECK(flow.snapshot()->text == L"first snapshot text");
    NativeWorkflow other;
    const auto current = begin(other);
    CHECK(other.completed({current.session, current.request + 1}, L"future", 1, 1).rejected);
    CHECK(other.state() == State::busy);
    CHECK(other.active_request() == current);
}
void quit_exits_after_drain()
{
    NativeWorkflow idle;
    (void)ready(idle);
    const auto now = idle.dispatch(Command::quit);
    CHECK(now.exit_process);
    CHECK(now.hide_all);
    CHECK(idle.state() == State::quitting);
    CHECK(!idle.snapshot());
    CHECK(!idle.dispatch(Command::quit).exit_process);

    NativeWorkflow busy;
    const auto token = begin(busy);
    const auto waiting = busy.dispatch(Command::quit);
    CHECK(waiting.cancel);
    CHECK(!waiting.exit_process);
    CHECK(waiting.hide_all);
    CHECK(!busy.dispatch(Command::refresh).start);
    CHECK(!busy.dispatch(Command::show_document).show_controls);
    CHECK(!busy.dispatch(Command::show_controls).show_controls);
    CHECK(!busy.dispatch(Command::close_overlay).status_changed);
    CHECK(!busy.set_hold_clicks(true).apply_hold_clicks);
    const auto drained = busy.completed(token, L"late", 1, 1);
    CHECK(drained.rejected);
    CHECK(drained.exit_process);
    CHECK(!drained.publish);
    CHECK(!busy.snapshot());
}
void hold_clicks_never_gates_text()
{
    NativeWorkflow flow;
    CHECK(!flow.set_hold_clicks(false).apply_hold_clicks); // Already the default.
    CHECK(!flow.set_hold_clicks(true).apply_hold_clicks);  // No hidden input preference before controls exist.
    CHECK(!flow.hold_clicks());
    const auto token = ready(flow);
    const std::wstring before = flow.status();
    for (const bool enabled : {true, false})
    {
        const auto effects = flow.set_hold_clicks(enabled);
        CHECK(effects.apply_hold_clicks);
        CHECK(!effects.start);
        CHECK(!effects.publish);
        CHECK(!effects.hide_all);
        CHECK(flow.hold_clicks() == enabled);
        CHECK(flow.state() == State::ready);
        CHECK(flow.snapshot() && flow.snapshot()->text == L"first snapshot text");
        CHECK(flow.status() == before);
        CHECK(flow.dispatch(Command::show_document).show_document);
        CHECK(flow.accepts(token));
    }
    (void)flow.set_hold_clicks(true);
    (void)flow.completed(begin(flow), L"second", 1, 1);
    CHECK(flow.hold_clicks());
    (void)flow.dispatch(Command::close_overlay);
    CHECK(!flow.hold_clicks());
    CHECK(!flow.set_hold_clicks(true).apply_hold_clicks);
    (void)flow.dispatch(Command::close_overlay);
    CHECK(!flow.hold_clicks());
    (void)ready(flow);
    CHECK(!flow.hold_clicks());
}
void text_survives_visual_failure()
{
    NativeWorkflow flow;
    const auto token = ready(flow);
    const auto effects = flow.overlay_unavailable(token);
    CHECK(!effects.rejected);
    CHECK(!effects.hide_all);
    CHECK(!effects.publish);
    CHECK(effects.show_controls);
    CHECK(effects.status_changed);
    CHECK(flow.state() == State::ready);
    CHECK(flow.snapshot()->text == L"first snapshot text");
    CHECK(!flow.snapshot()->visual_available);
    CHECK(contains(flow.status(), L"Read document has the text"));
    CHECK(flow.dispatch(Command::show_document).show_document);
    CHECK(flow.overlay_unavailable({token.session, token.request + 1}).rejected);
    (void)flow.completed(begin(flow), L"second", 1, 1);
    CHECK(flow.snapshot()->visual_available); // A new snapshot gets its own attempt.
    CHECK(flow.overlay_unavailable(token).rejected);
    CHECK(flow.snapshot()->visual_available);
}
void invalidation_clears_and_never_resumes()
{
    NativeWorkflow display;
    const auto token = ready(display);
    const auto changed = display.invalidate(WorkflowInvalidation::display_changed);
    CHECK(changed.hide_all);
    CHECK(!changed.exit_process);
    CHECK(!changed.start);
    CHECK(!display.snapshot());
    CHECK(!display.accepts(token));
    CHECK(contains(display.status(), L"display changed"));
    CHECK(display.dispatch(Command::refresh).start.has_value());

    NativeWorkflow locked;
    const auto request = begin(locked);
    const auto lost = locked.invalidate(WorkflowInvalidation::session_unavailable);
    CHECK(lost.cancel);
    CHECK(lost.hide_all);
    CHECK(contains(locked.status(), L"locked or unavailable"));
    const auto refused = locked.dispatch(Command::refresh);
    CHECK(!refused.start);
    CHECK(refused.status_changed);
    CHECK(locked.state() == State::closed);
    const auto late = locked.completed(request, L"late", 1, 1);
    CHECK(late.rejected);
    CHECK(!late.publish);
    CHECK(!late.start);
    const auto restored = locked.desktop_restored();
    CHECK(!restored.start);
    CHECK(!restored.show_controls);
    CHECK(locked.state() == State::closed);
    CHECK(!locked.snapshot());
    CHECK(locked.dispatch(Command::refresh).start.has_value());
}
void document_shortcut_needs_snapshot_not_capture()
{
    NativeWorkflow flow;
    const auto none = flow.dispatch(Command::show_document);
    CHECK(!none.show_document);
    CHECK(none.show_controls);
    CHECK(none.focus_controls);
    CHECK(none.status_changed);
    CHECK(!none.start);
    CHECK(flow.state() == State::closed);
    (void)ready(flow);
    const auto shown = flow.dispatch(Command::show_document);
    CHECK(shown.show_document);
    CHECK(!shown.start);
    CHECK(!shown.publish);
}
void controls_shortcut_does_not_capture()
{
    NativeWorkflow flow;
    const auto shown = flow.dispatch(Command::show_controls);
    CHECK(shown.show_controls);
    CHECK(shown.focus_controls);
    CHECK(!shown.start);
    CHECK(flow.state() == State::closed);
    CHECK(flow.controls_visible());
    CHECK(flow.dispatch(Command::close_overlay).hide_all);
    CHECK(!flow.controls_visible());
    CHECK(!flow.dispatch(Command::close_overlay).hide_all); // Nothing left to hide.
}
void labels_separate_close_from_quit()
{
    const std::array labels{workflow_labels::refresh,     workflow_labels::read_document,
                            workflow_labels::hold_clicks, workflow_labels::close_overlay,
                            workflow_labels::quit,        workflow_labels::show_controls};
    std::set<wchar_t> mnemonics;
    for (const auto &label : labels)
    {
        const std::wstring_view text{label.text};
        const auto at = text.find(L'&');
        CHECK(at != std::wstring_view::npos && at + 1 < text.size());
        CHECK(text.find(L'&', at + 1) == std::wstring_view::npos);
        CHECK(mnemonics.insert(static_cast<wchar_t>(std::towupper(text[at + 1]))).second);
        CHECK(!contains(label.name, L"&"));
        CHECK(*label.help != L'\0');
    }
    CHECK(contains(workflow_labels::close_overlay.help, L"stays in the tray"));
    CHECK(contains(workflow_labels::close_overlay.help, L"Clears"));
    CHECK(contains(workflow_labels::quit.help, L"Exits"));
    CHECK(!contains(workflow_labels::close_overlay.name, L"Quit"));
    CHECK(!contains(workflow_labels::quit.name, L"Close"));
    CHECK(contains(workflow_labels::continuous.name, L"unavailable"));
    CHECK(!contains(workflow_labels::continuous.text, L"&"));
}
// UI council round 4: one vocabulary on the strip, the tray menu, Settings,
// Read document and in speech.
std::size_t count_of(const std::wstring &text, std::wstring_view part)
{
    std::size_t found{};
    for (auto at = text.find(part); at != std::wstring::npos; at = text.find(part, at + part.size()))
        ++found;
    return found;
}
std::wstring lower(std::wstring text)
{
    for (auto &c : text)
        c = static_cast<wchar_t>(std::towlower(c));
    return text;
}
void one_vocabulary()
{
    namespace l = workflow_labels;
    // What the app shows and says: the strip, the tray menu, Settings and Read document.
    const std::array product{l::refresh,       l::read_document, l::close_overlay, l::quit,     l::settings,
                             l::auto_refresh,  l::click_through, l::show_text,     l::pause,    l::resume,
                             l::minimize,      l::smaller_text,  l::larger_text, l::report_issue};
    for (const auto &label : product)
    {
        // The accessible name is the control text without its access key.
        std::wstring plain(label.text);
        CHECK(count_of(plain, L"&") == 1);
        std::erase(plain, L'&');
        CHECK(plain == label.name);
        // No help names a shortcut (control_help adds a registered one), and
        // nothing a person hears says "snapshot" or "OCR".
        for (const std::wstring& text : {std::wstring(label.name), std::wstring(label.help)})
        {
            CHECK(!contains(text, L"Ctrl+"));
            CHECK(!contains(lower(text), L"snapshot"));
            CHECK(!contains(text, L"OCR"));
        }
    }
    CHECK(std::wstring_view(l::refresh.name) == L"Refresh"); // One name: strip, tray menu, Read document, status lines.
    CHECK(std::wstring_view(l::show_text.name) == L"Show text");
    CHECK(std::wstring_view(l::document_text_name) == L"Text read from the screen");
    // One access key for each command on the strip, and in Read document.
    const auto key = [](const WorkflowLabel &label) {
        const std::wstring_view text(label.text);
        return static_cast<wchar_t>(std::towupper(text[text.find(L'&') + 1]));
    };
    std::set<wchar_t> strip, document;
    for (const auto &label : {l::pause, l::resume, l::refresh, l::auto_refresh, l::click_through, l::show_text,
                              l::settings, l::report_issue, l::minimize, l::close_overlay})
        CHECK(strip.insert(key(label)).second);
    for (const auto &label : {l::smaller_text, l::larger_text, l::refresh, l::close_overlay})
        CHECK(document.insert(key(label)).second);
    CHECK(key(l::refresh) == L'R' && key(l::minimize) == L'M' && key(l::smaller_text) == L'S' &&
          key(l::larger_text) == L'L');

    // A shortcut is said once. UI Automation: AcceleratorKey only, so the help
    // has no chord. MSAA: the description starts with it. Refused by Windows:
    // named nowhere, and both say so.
    for (const auto &binding : default_shortcuts)
    {
        const auto chord = binding.chord();
        const auto spoken = control_help(l::refresh, chord, true, HelpFor::description);
        CHECK(spoken.starts_with(chord + L". ") && count_of(spoken, L"Ctrl+") == 1);
        CHECK(!contains(control_help(l::refresh, chord, true, HelpFor::help_text), L"Ctrl+"));
        for (const auto target : {HelpFor::description, HelpFor::help_text})
        {
            const auto refused = control_help(l::refresh, chord, false, target);
            CHECK(!contains(refused, L"Ctrl+") && contains(refused, L"unavailable"));
            CHECK(contains(refused, l::refresh.help));
        }
    }

    // Minimize hides the strip: it promises Ctrl+Alt+O only when Windows registered it.
    CHECK(minimized_line(true, true) == L"Controls minimized · Ctrl+Alt+O to restore");
    CHECK(minimized_line(true, false) == L"Controls minimized · Ctrl+Alt+O to restore");
    CHECK(minimized_line(false, true) == L"Controls minimized · OkuRead tray icon to restore");
    CHECK(minimized_line(false, false) == L"Controls minimized · start OkuRead again to restore");
    for (const bool tray : {false, true})
    {
        CHECK(contains(minimize_help(true, tray), L"Ctrl+Alt+O restores"));
        CHECK(!contains(minimize_help(false, tray), L"Ctrl+"));
        CHECK(contains(minimize_help(false, tray), tray ? L"tray icon" : L"Starting OkuRead again"));
        CHECK(minimize_help(true, tray).starts_with(l::minimize.help));
    }

    // The three switches are spoken one way: the name, on or off, then what
    // "off" means where it was misheard ("Text off" as "reading is off").
    CHECK(switch_line(Switch::show_text, false, false) == L"Show text off · reading stays available");
    CHECK(switch_line(Switch::show_text, true, false) == L"Show text on");
    CHECK(switch_line(Switch::show_text, false, true) == L"Paused · Show text off");
    CHECK(switch_line(Switch::auto_refresh, true, false) == L"Auto refresh on");
    CHECK(switch_line(Switch::auto_refresh, false, true) == L"Paused · Auto refresh off");
    CHECK(switch_line(Switch::click_through, true, false) == L"Click through on");
    CHECK(switch_line(Switch::click_through, false, false) == L"Click through off · Clicks on words");
    for (const auto which : {Switch::auto_refresh, Switch::click_through, Switch::show_text})
        for (const bool on : {false, true})
            for (const bool paused : {false, true})
            {
                const auto line = switch_line(which, on, paused);
                const auto &label = which == Switch::auto_refresh    ? l::auto_refresh
                                    : which == Switch::click_through ? l::click_through
                                                                     : l::show_text;
                CHECK(contains(line, label.name) && line.starts_with(L"Paused · ") == paused);
            }

    // Problem lines keep the text and say where it is, without "snapshot".
    for (const std::wstring& line : {std::wstring(document_failed_line), placement_failed_line(L"3 120 457")})
    {
        CHECK(!contains(lower(line), L"snapshot") && contains(line, L"Read document") && contains(line, L" · "));
    }
    CHECK(placement_failed_line(L"3 120 457").ends_with(L"problem code 3 120 457"));

    // Every status line the strip speaks, in every state: no "snapshot", no "OCR".
    NativeWorkflow flow;
    std::vector<std::wstring> spoken{flow.brief()};
    const auto first = begin(flow);
    spoken.push_back(flow.brief());
    (void)flow.completed(first, L"one two three", 3, 1);
    spoken.push_back(flow.brief());
    (void)flow.overlay_unavailable(first);
    spoken.push_back(flow.brief());
    for (unsigned kind = 0; kind < workflow_failure_count; ++kind)
    {
        (void)flow.failed(begin(flow), static_cast<WorkflowFailure>(kind));
        spoken.push_back(flow.brief());
    }
    (void)flow.completed(begin(flow), L"", 0, 0);
    spoken.push_back(flow.brief());
    (void)flow.dispatch(Command::toggle_pause);
    spoken.push_back(flow.brief());
    (void)flow.dispatch(Command::close_overlay);
    spoken.push_back(flow.brief());
    (void)flow.invalidate(WorkflowInvalidation::display_changed);
    spoken.push_back(flow.brief());
    (void)flow.invalidate(WorkflowInvalidation::session_unavailable);
    spoken.push_back(flow.brief());
    for (const auto &line : spoken)
        CHECK(!line.empty() && !contains(lower(line), L"snapshot") && !contains(line, L"OCR"));
}
void hybrid_capture_routes()
{
    const auto configured=configured_cuda_devices(4,[](int ordinal){return ordinal==1 || ordinal==3;});
    CHECK(configured==std::vector<int>({1,3}));
    CHECK(configured_cuda_devices(3,[](int){return false;}).empty());
    struct Adapter { std::uint64_t id; int cuda; };
    std::vector<Adapter> adapters{{10,2},{20,0},{30,-1}};
    std::vector<std::uint64_t> attempts;
    const auto pick = [&](std::uint64_t display) {
        attempts.clear();
        return choose_capture_route(display, adapters, [&](const auto& a) { attempts.push_back(a.id);return a.cuda; });
    };
    // The built-in screen is on the iGPU. Only the two NVIDIA adapters
    // have CUDA ordinals, and the first one need not be ordinal zero.
    auto laptop=pick(50);
    CHECK(laptop && laptop->hybrid() && laptop->display_adapter==50 && laptop->frame_adapter==10 && laptop->cuda_device==2);
    CHECK(attempts==std::vector<std::uint64_t>({10}));
    auto external=pick(20);
    CHECK(external && !external->hybrid() && external->cuda_device==0);
    CHECK(attempts==std::vector<std::uint64_t>({20}));
    auto second=pick(10);
    CHECK(second && laptop && second->cuda_device==laptop->cuda_device && *second!=*laptop);
    auto incompatible=pick(30);
    CHECK(incompatible && incompatible->frame_adapter==10 && incompatible->display_adapter==30);
    CHECK(attempts==std::vector<std::uint64_t>({30,10}));
    const auto probe=[](const auto& adapter){return adapter.cuda;};
    // A mirror may have several active paths under one display name.
    // If any one of them is local, don't use an earlier remote adapter.
    std::vector<DisplayPath> clone{{50,41,1,2},{20,42,2,3}};
    const auto mirrored=choose_capture_route(clone,adapters,probe);
    CHECK(mirrored && external && *mirrored==*external);
    std::reverse(clone.begin(),clone.end());
    CHECK(choose_capture_route(clone,adapters,probe)==mirrored);
    clone.clear();
    CHECK(!choose_capture_route(clone,adapters,probe));
    for(int sm:packaged_sms)CHECK(packaged_gpu(sm));
    CHECK(!packaged_gpu(61) && !packaged_gpu(70));
    adapters[0].cuda=-1;
    auto moved=pick(50);
    CHECK(moved && laptop && moved->frame_adapter==20 && *moved!=*laptop);
    CHECK(attempts==std::vector<std::uint64_t>({10,20}));
    adapters[1].cuda=-1;
    CHECK(!pick(50));
    adapters.clear();
    CHECK(!pick(50) && attempts.empty());
}

void hybrid_capture_metrics()
{
    using ipc::WorkerTiming;
    const RequestToken token{13,5};
    const auto read=[&](const ipc::Writer& packet){
        ipc::Reader reader{packet.bytes};
        CHECK(reader.token()==token);
        return WorkerTiming::decode(reader);
    };
    const auto invalid=[&](const ipc::Writer& packet){
        try { (void)read(packet); } catch(const std::runtime_error&) { return true; }
        return false;
    };
    WorkerTiming m;
    m.monitors=2;
    CHECK(!read(m.encode_for(token)).hybrid_monitors);
    m.hybrid_monitors=1;
    CHECK(read(m.encode_for(token)).hybrid_monitors==1);
    m.capture_failure_stage=4;
    CHECK(invalid(m.encode_for(token)));
    m.capture_hresult=0x800705b4;
    auto failure=read(m.encode_for(token));
    CHECK(failure.hybrid_monitors==1 && failure.capture_failure_stage==4 && failure.capture_hresult==0x800705b4);
    auto truncated=m.encode_for(token);
    truncated.bytes.pop_back();
    CHECK(invalid(truncated));
    m.hybrid_monitors=3;
    CHECK(invalid(m.encode_for(token)));
    m.hybrid_monitors=0;
    m.capture_failure_stage=7;
    CHECK(invalid(m.encode_for(token)));
    m.capture_failure_stage=0;
    CHECK(invalid(m.encode_for(token)));
    m.capture_failure_stage=2;
    m.capture_hresult=1;
    CHECK(invalid(m.encode_for(token)));
}

// A failed read names its cause and what will help, the same way everywhere
// (Opus, UI round 5). The worker's own messages and exit codes name the cause.
void read_failures_name_the_cause()
{
    namespace m = worker_message;
    using namespace accelerator;
    const auto hybrid = candidates({true, true}, false);
    CHECK(unavailable_failure({true, true}) == WorkflowFailure::monitor_gpu);
    CHECK(unavailable_failure({false, true}) == WorkflowFailure::monitor_gpu);
    CHECK(unavailable_failure({true, false}) == WorkflowFailure::nvidia_gpu);
    CHECK(hybrid[0] == &tensor && hybrid[1] == &portable);
    CHECK(candidates({true, false}, false)[1] == nullptr);
    CHECK(candidates({false, true}, false)[0] == nullptr);
    CHECK(candidates({false, true}, false)[1] == &portable);
    CHECK(candidates({true, true}, true)[1] == nullptr);
    constexpr Build all{true,true,true,true};
    CHECK(candidates(all,false)[2]==&vk && candidates(all,false)[3]==&host);
    const auto prefer_cpu=candidates(all,false,4);
    CHECK(prefer_cpu[0]==&host && prefer_cpu[1]==&tensor && prefer_cpu[2]==&portable && prefer_cpu[3]==&vk);
    CHECK(candidates(all,false,3)[0]==&vk && candidates(all,false,3)[1]==&tensor);
    CHECK(candidates(all,false,77)==priority);
    CHECK(candidates(all,true,4)[0]==&tensor && !candidates(all,true,4)[3]);
    CHECK(!candidates({false,true,false,true},false,3)[0]);
    CHECK(unsupported_cuda(m::no_nvidia_gpu) && unsupported_cuda(m::monitor_interop));
    CHECK(!unsupported_cuda(m::model_changed) && !unsupported_cuda(m::displays_changed));
    CHECK(declined(tensor,unavailable) && declined(portable,unavailable));
    for (auto code : {worker_exit_dll_not_found, worker_exit_entry_point_not_found}) {
        CHECK(declined(tensor,code) && !declined(portable,code));
        CHECK(exit_failure(portable,code)==WorkflowFailure::files);
        CHECK(exit_failure(tensor,code)==WorkflowFailure::nvidia_gpu);
    }
    for (auto worker : priority)
        CHECK(!declined(*worker,worker_exit_deadline) && !declined(*worker,worker_exit_gpu_fault) && !declined(*worker,0));
    CHECK(failure_from_worker_message(m::gpu_unavailable) == WorkflowFailure::monitor_gpu);
    CHECK(failure_from_worker_message(m::no_nvidia_gpu) == WorkflowFailure::nvidia_gpu);
    CHECK(failure_from_worker_message(m::monitor_interop) == WorkflowFailure::monitor_gpu);
    CHECK(failure_from_worker_message(m::hybrid_capture) == WorkflowFailure::hybrid_capture);
    CHECK(failure_from_worker_message(m::capture_unavailable) == WorkflowFailure::incomplete_capture);
    CHECK(m::recoverable_capture(m::hybrid_capture) && m::recoverable_capture(m::capture_unavailable));
    CHECK(!m::recoverable_capture(m::monitor_interop) && !m::recoverable_capture(m::adapter_disappeared));
    CHECK(!m::recoverable_capture(std::string(m::hybrid_capture)+" ..."));
    for (const auto *text : {m::gpu_memory_low, m::gpu_headroom_low, m::monitor_memory})
        CHECK(failure_from_worker_message(text) == WorkflowFailure::gpu_memory);
    for (const auto *text : {m::displays_changed, m::display_configuration_changed, m::adapter_disappeared})
        CHECK(failure_from_worker_message(text) == WorkflowFailure::display_changed);
    // Anything else keeps the plain line; a near match names no cause.
    CHECK(failure_from_worker_message("Generated preparation failure.") == WorkflowFailure::ocr_worker);
    CHECK(failure_from_worker_message("A CUDA-capable NVIDIA GPU is required") == WorkflowFailure::ocr_worker);
    CHECK(failure_from_worker_message("") == WorkflowFailure::ocr_worker);
    CHECK(failure_from_worker_exit(worker_exit_dll_not_found) == WorkflowFailure::nvidia_gpu);
    CHECK(failure_from_worker_exit(worker_exit_entry_point_not_found) == WorkflowFailure::nvidia_gpu);
    CHECK(failure_from_worker_exit(worker_exit_deadline) == WorkflowFailure::timed_out);
    CHECK(failure_from_worker_exit(worker_exit_gpu_fault) == WorkflowFailure::gpu_fault);
    for (const auto *text : {m::model_changed, m::runtime_unavailable, m::runtime_too_old, m::preparation_unavailable})
        CHECK(failure_from_worker_message(text) == WorkflowFailure::files);
    for (const std::uint32_t code : {0U, 1U, 2U, 9U, 77U})
        CHECK(!failure_from_worker_exit(code));

    // The strip's line, with and without earlier text.
    const auto line = [](WorkflowFailure failure, bool kept) {
        NativeWorkflow flow;
        if (kept)
            (void)ready(flow);
        (void)flow.failed(begin(flow), failure);
        CHECK(flow.failure() == failure);
        CHECK(flow.brief() == failure_line(failure, kept));
        CHECK(contains(flow.status(), L"Refresh") == refresh_can_help(failure));
        return flow.brief();
    };
    CHECK(line(WorkflowFailure::ocr_worker, true) == L"Read failed · earlier text kept · Refresh to try again");
    CHECK(line(WorkflowFailure::ocr_worker, false) == L"Read failed · Refresh to try again");
    CHECK(line(WorkflowFailure::nvidia_gpu, false) ==
          L"Not read: no working NVIDIA GPU · install or update the NVIDIA driver, then Refresh");
    CHECK(line(WorkflowFailure::monitor_gpu, true) ==
          L"Not read: graphics device unavailable · earlier text kept · check the graphics drivers, then Refresh");
    CHECK(line(WorkflowFailure::hybrid_capture, true) ==
          L"Not read: capture between GPUs failed · earlier text kept · check both graphics drivers, then Refresh");
    CHECK(line(WorkflowFailure::gpu_memory, true) ==
          L"Not read: not enough free GPU memory · earlier text kept · close a GPU-heavy app, then Refresh");
    CHECK(line(WorkflowFailure::display_changed, false) == L"Not read: the display changed · Refresh to read again");
    CHECK(line(WorkflowFailure::timed_out, true) == L"Read took too long · earlier text kept · Refresh to try again");
    // One-time setup: the strip's setup lines are the workflow's own, so the
    // tray and Read document repeat them instead of "Read failed".
    CHECK(line(WorkflowFailure::setup, false) == L"Setup did not finish · Refresh to continue");
    CHECK(line(WorkflowFailure::setup_cancelled, false) == L"Setup cancelled · Refresh to continue");
    CHECK(line(WorkflowFailure::setup, true) == L"Setup did not finish · earlier text kept · Refresh to continue");
    // Lines that must not promise Refresh: it cannot help (Fable, Neon).
    CHECK(line(WorkflowFailure::files, false) ==
          L"Not read: OkuRead files are missing or damaged · repair OkuRead in Installed apps");
    CHECK(line(WorkflowFailure::reader_lost, true) ==
          L"OkuRead can no longer read · earlier text kept · quit OkuRead and start it again");
    CHECK(line(WorkflowFailure::gpu_fault, false) ==
          L"Not read: the GPU reported a problem · Refresh to try again");
    for (unsigned kind = 0; kind < workflow_failure_count; ++kind)
        for (const bool kept : {false, true})
        {
            const auto failure = static_cast<WorkflowFailure>(kind);
            const auto text = line(failure, kept);
            // Plain words, Refresh named, and the whole line fits the tray tip
            // ("OkuRead — " + line, at most 127 characters).
            CHECK(!contains(lower(text), L"snapshot") && !contains(text, L"OCR") && !contains(text, L"CUDA"));
            CHECK(contains(text, L"Refresh") == refresh_can_help(failure));
            CHECK(text.size() + 10 <= 127);
            // Read document's header carries the same cause.
            CHECK(document_failure(document_failure_bits(failure)) == failure);
            CHECK((document_failure_bits(failure) & ~document_failure_mask) == 0);
            // Its title names the cause in the strip's words, then what was kept
            // (Opus, UI round 6): the line's first part, never a bare "read failed".
            const auto title = failure_title(document_failure(document_failure_bits(failure)), kept);
            CHECK(title == text.substr(0, text.find(L" · ")) + (kept ? L", earlier text kept" : L", no earlier text"));
            CHECK((title.rfind(L"Read failed,", 0) == 0) == (failure == WorkflowFailure::ocr_worker));
        }
    CHECK(failure_title(WorkflowFailure::setup_cancelled, false) == L"Setup cancelled, no earlier text");
    CHECK(failure_title(WorkflowFailure::setup, false) == L"Setup did not finish, no earlier text");
    CHECK(failure_title(WorkflowFailure::gpu_memory, true) == L"Not read: not enough free GPU memory, earlier text kept");
    // A header without a cause (an older owner) keeps the plain words.
    CHECK(failure_title(std::nullopt, true) == L"Read failed, earlier text kept");
    CHECK(!document_failure(document_failure_bits(std::nullopt)));
    for (std::uint32_t value = workflow_failure_count + 1; value < 16; ++value)
        CHECK(!document_failure(value << document_failure_shift));
    // The cause belongs to the failed state only.
    NativeWorkflow flow;
    (void)flow.failed(begin(flow), WorkflowFailure::gpu_memory);
    CHECK(flow.failure() == WorkflowFailure::gpu_memory);
    (void)flow.completed(begin(flow), L"recovered", 1, 1);
    CHECK(!flow.failure() && flow.brief() == L"Ready · 1 word");
}
void status_never_contains_recognized_text()
{
    NativeWorkflow flow;
    const auto token = begin(flow);
    (void)flow.completed(token, L"PRIVATEWORD", 1, 1);
    (void)flow.overlay_unavailable(token);
    const auto check_clean = [&] {
        CHECK(!contains(flow.status(), L"PRIVATEWORD"));
        CHECK(!contains(flow.document_title(), L"PRIVATEWORD"));
    };
    check_clean();
    (void)flow.failed(begin(flow), WorkflowFailure::ocr_worker);
    check_clean();
}

// Every short operation sequence must keep the worker single-flight, publish
// only the current request, and leave exit to Quit. Tokens are driven as a
// slow worker would, including results for retired requests.
enum class Step
{
    toggle,
    read,
    controls,
    document,
    close,
    quit,
    finish,
    fail,
    stale,
    display,
    hold
};
constexpr std::array steps{Step::toggle, Step::read,   Step::controls, Step::document, Step::close,   Step::quit,
                           Step::finish, Step::fail,     Step::stale,    Step::display, Step::hold};
unsigned long long sequence_runs{};
struct WalkState
{
    NativeWorkflow flow;
    std::optional<RequestToken> running;
    std::array<RequestToken, 8> issued{};
    std::size_t issued_count{};
    bool quit{};
    bool exited{};
};
bool apply_step(WalkState &state, Step step)
{
    auto &flow = state.flow;
    auto &running = state.running;
    auto &issued = state.issued;
    auto &issued_count = state.issued_count;
    auto &quit = state.quit;
    auto &exited = state.exited;
    WorkflowEffects e;
    switch (step)
    {
    case Step::toggle:
        e = flow.dispatch(Command::toggle_overlay);
        break;
    case Step::read:
        e = flow.dispatch(Command::refresh);
        break;
    case Step::controls:
        e = flow.dispatch(Command::show_controls);
        break;
    case Step::document:
        e = flow.dispatch(Command::show_document);
        break;
    case Step::close:
        e = flow.dispatch(Command::close_overlay);
        break;
    case Step::quit:
        quit = true;
        e = flow.dispatch(Command::quit);
        break;
    case Step::display:
        e = flow.invalidate(WorkflowInvalidation::display_changed);
        break;
    case Step::hold:
        e = flow.set_hold_clicks(!flow.hold_clicks());
        break;
    case Step::finish:
        if (!running)
            return false;
        {
            const auto token = *running;
            const bool current = flow.accepts(token);
            running.reset();
            e = flow.completed(token, L"text", 1, 1);
            CHECK(e.publish == current);
        }
        break;
    case Step::fail:
        if (!running)
            return false;
        {
            const auto token = *running;
            running.reset();
            e = flow.failed(token, WorkflowFailure::ocr_worker);
            CHECK(!e.publish);
        }
        break;
    case Step::stale:
        if (issued_count == 0 || (running && issued[0] == *running))
            return false;
        {
            e = flow.completed(issued[0], L"stale", 1, 1);
            CHECK(e.rejected);
            CHECK(!e.publish);
        }
        break;
    }
    if (e.start)
    {
        CHECK(!running);
        CHECK(flow.accepts(*e.start));
        CHECK(!quit);
        running = e.start;
        if (issued_count < issued.size())
            issued[issued_count++] = *e.start;
    }
    if (e.exit_process)
    {
        CHECK(quit);
        CHECK(!exited);
        CHECK(!running);
        exited = true;
    }
    if (step == Step::read)
        CHECK(!e.hide_all || quit);
    if (e.publish)
        CHECK(step == Step::finish);
    if (step == Step::document || step == Step::controls || step == Step::hold)
        CHECK(!e.start && !e.hide_all);
    if (e.hide_all)
    {
        CHECK(step == Step::toggle || step == Step::close || step == Step::quit || step == Step::display);
        CHECK(!flow.snapshot());
    }
    if (const auto *held = flow.snapshot())
    {
        CHECK(!held->text.empty());
        CHECK(std::find(issued.begin(), issued.begin() + static_cast<std::ptrdiff_t>(issued_count), held->token) !=
              issued.begin() + static_cast<std::ptrdiff_t>(issued_count));
        CHECK(flow.state() != State::closed);
        CHECK(flow.state() != State::quitting);
    }
    CHECK(flow.active_request() == running);
    return true;
}
void walk(const WalkState &state, std::size_t depth)
{
    ++sequence_runs;
    if (depth == 0)
        return;
    for (const auto step : steps)
    {
        WalkState next = state;
        if (apply_step(next, step))
            walk(next, depth - 1);
    }
}
} // namespace

int main()
{
    {
        NativeWorkflow flow;
        const auto initial=ready(flow);
        (void)flow.set_hold_clicks(true);
        const auto old=begin(flow);
        const auto changed=flow.virtual_desktop_changed();
        CHECK(changed.hide_all && changed.cancel && !changed.start);
        CHECK(flow.overlay_open() && flow.hold_clicks() && !flow.snapshot());
        CHECK(!flow.accepts(initial) && !flow.accepts(old));
        const auto queued=flow.dispatch(Command::refresh);
        CHECK(!queued.start);
        const auto retired=flow.completed(old,L"old workspace",2,1);
        CHECK(retired.rejected && retired.start && !flow.snapshot());
        const auto fresh=*retired.start;
        (void)flow.completed(fresh,L"new workspace",2,1);
        CHECK(flow.snapshot() && flow.snapshot()->token==fresh);
        (void)flow.dispatch(Command::toggle_pause);
        (void)flow.virtual_desktop_changed();
        CHECK(flow.paused() && !flow.snapshot());
        const auto resumed=flow.dispatch(Command::toggle_pause);
        CHECK(resumed.start && !flow.paused());
        (void)flow.dispatch(Command::close_overlay);
        (void)flow.virtual_desktop_changed();
        CHECK(!flow.overlay_open() && !flow.snapshot());
    }
    startup_is_idle();
    pause_retires_authority_and_retains_snapshot();
    pause_without_snapshot_and_close();
    tray_tip_states_and_shortcuts();
    shortcuts_keep_toggle_separate_from_refresh();
    shortcut_rows_follow_the_tray_menu_and_remap_by_action();
    shortcut_preferences_and_accessible_names();
    cover_and_auto_hide_defaults_keep_saved_choices();
    auto_hide_rules();
    report_question_and_link_rules();
    shortcut_updates_are_transactional();
    read_shortcut_toggles_and_refresh_remains_explicit();
    repeat_requests_coalesce_to_latest();
    timeout_retires_only_its_own_read();
    snapshot_is_retained_during_replacement();
    failure_retains_and_recovers();
    malformed_counts_cannot_replace_text();
    empty_read_replaces_old_text();
    busy_and_ready_status();
    close_revokes_and_keeps_tray();
    late_result_after_close_is_rejected();
    refresh_during_drain_waits_for_worker();
    results_retire_once();
    quit_exits_after_drain();
    hold_clicks_never_gates_text();
    text_survives_visual_failure();
    invalidation_clears_and_never_resumes();
    document_shortcut_needs_snapshot_not_capture();
    controls_shortcut_does_not_capture();
    labels_separate_close_from_quit();
    one_vocabulary();
    status_never_contains_recognized_text();
    hybrid_capture_routes();
    hybrid_capture_metrics();
    read_failures_name_the_cause();
    WalkState initial_state;
    walk(initial_state, 4);
    if (failures)
    {
        std::printf("{\"event\":\"native_workflow_contract\",\"passed\":false,\"checks\":%u,\"failures\":%u}\n", checks,
                    failures);
        return 1;
    }
    std::printf("{\"event\":\"native_workflow_contract\",\"passed\":true,\"checks\":%u,\"sequences\":%llu,\"windows_"
                "created\":false}\n",
                checks, sequence_runs);
    return 0;
}
