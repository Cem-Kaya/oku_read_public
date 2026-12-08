#include "native_workflow.hpp"
#include <algorithm>
#include <cstdio>
#include <cwctype>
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
    CHECK(flow.tray_tip(true,true,false)==L"OkuRead: Overlay off\nCtrl+Alt+G reads the screen");
    CHECK(flow.tray_tip(false,true,false)==L"OkuRead: Overlay off\nSelect to show the controls");
    const auto token=begin(flow);
    CHECK(flow.tray_tip(true,true,false)==L"OkuRead: Reading the screen");
    (void)flow.completed(token,L"one two three",3,1);
    CHECK(flow.tray_tip(true,true,false)==L"OkuRead: Ready · 3 words");
    CHECK(flow.tray_tip(true,true,true)==L"OkuRead: Ready · 3 words\nAuto refresh on");
    // The tip names the state only: recognized text never reaches the tray.
    CHECK(!contains(flow.tray_tip(true,true,true),L"one two"));
    (void)flow.dispatch(Command::toggle_pause);
    CHECK(flow.tray_tip(true,true,true)==L"OkuRead: Paused\nCtrl+Alt+Shift+P resumes");
    CHECK(flow.tray_tip(true,false,true)==L"OkuRead: Paused\nSelect to show the controls");
    (void)flow.dispatch(Command::close_overlay);
    CHECK(flow.tray_tip(true,true,true)==L"OkuRead: Overlay off\nCtrl+Alt+G reads the screen");
    (void)flow.dispatch(Command::refresh);
    (void)flow.invalidate(WorkflowInvalidation::display_changed);
    CHECK(flow.tray_tip(true,true,false)==L"OkuRead: Overlay off, the display changed\nCtrl+Alt+G reads the screen");
    CHECK(flow.tray_tip(true,true,true).size()<=127);
}
void shortcuts_keep_toggle_separate_from_refresh()
{
    CHECK(workflow_shortcuts.size() == 3);
    std::set<wchar_t> keys;
    for (const auto &binding : workflow_shortcuts)
    {
        keys.insert(binding.key);
        CHECK(binding.command != Command::close_overlay);
        CHECK(binding.command != Command::quit);
    }
    CHECK((keys == std::set<wchar_t>{L'G', L'O', L'T'}));
    CHECK(!keys.contains(L'R'));
    CHECK(workflow_shortcuts[0].command == Command::toggle_overlay);
    CHECK(workflow_shortcuts[1].command == Command::show_controls);
    CHECK(workflow_shortcuts[2].command == Command::show_document);
    CHECK(toolbar_shortcuts.size()==6 && shortcut_count==9 && all_shortcuts_mask==511);
    std::set<wchar_t> shifted_keys;
    std::set<ToolbarCommand> actions;
    for(const auto& binding:toolbar_shortcuts){
        CHECK(shifted_keys.insert(binding.key).second);
        CHECK(actions.insert(binding.command).second);
        const auto chord=std::wstring(L"Ctrl+Alt+Shift+")+binding.key;
        CHECK(chord==binding.chord);
    }
    CHECK((shifted_keys==std::set<wchar_t>{L'P',L'R',L'A',L'C',L'T',L'S'}));
    CHECK(toolbar_shortcuts[0].command==ToolbarCommand::pause);
    CHECK(toolbar_shortcuts[1].command==ToolbarCommand::refresh);
    CHECK(toolbar_shortcuts[2].command==ToolbarCommand::auto_refresh);
    CHECK(toolbar_shortcuts[3].command==ToolbarCommand::click_through);
    CHECK(toolbar_shortcuts[4].command==ToolbarCommand::show_text);
    CHECK(toolbar_shortcuts[5].command==ToolbarCommand::settings);
}
void read_shortcut_toggles_and_refresh_remains_explicit()
{
    NativeWorkflow flow;
    const auto opened = flow.dispatch(workflow_shortcuts[0].command);
    CHECK(opened.start.has_value());
    CHECK(opened.show_controls);
    CHECK(!opened.focus_controls);
    CHECK(!opened.hide_all);
    CHECK(flow.overlay_open());
    CHECK(flow.state() == State::busy);
    (void)flow.completed(*opened.start, L"text", 1, 1);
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
    const auto closed = flow.dispatch(workflow_shortcuts[0].command);
    CHECK(closed.hide_all && !closed.start && !closed.exit_process);
    CHECK(!flow.overlay_open() && !flow.snapshot());
    CHECK(!flow.controls_visible());
    const auto reopened = flow.dispatch(workflow_shortcuts[0].command);
    CHECK(reopened.start && !reopened.hide_all);
    CHECK(reopened.start->session > opened.start->session);
    CHECK(flow.overlay_open());
    // A second press while capture is still running cancels instead of
    // queuing another read. A late result must not resurrect the overlay.
    const auto cancelled = flow.dispatch(workflow_shortcuts[0].command);
    CHECK(cancelled.hide_all && cancelled.cancel && !cancelled.start);
    CHECK(!flow.overlay_open());
    const auto late = flow.completed(*reopened.start, L"late", 1, 1);
    CHECK(late.rejected && !late.publish && !late.start);
    CHECK(!flow.snapshot() && flow.state() == State::closed);
    const auto next = flow.dispatch(workflow_shortcuts[0].command);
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
    const auto none = flow.dispatch(workflow_shortcuts[2].command);
    CHECK(!none.show_document);
    CHECK(none.show_controls);
    CHECK(none.focus_controls);
    CHECK(none.status_changed);
    CHECK(!none.start);
    CHECK(flow.state() == State::closed);
    (void)ready(flow);
    const auto shown = flow.dispatch(workflow_shortcuts[2].command);
    CHECK(shown.show_document);
    CHECK(!shown.start);
    CHECK(!shown.publish);
}
void controls_shortcut_does_not_capture()
{
    NativeWorkflow flow;
    const auto shown = flow.dispatch(workflow_shortcuts[1].command);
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
                             l::minimize,      l::smaller_text,  l::larger_text};
    for (const auto &label : product)
    {
        // The accessible name is the control text without its access key.
        std::wstring plain(label.text);
        CHECK(count_of(plain, L"&") == 1);
        std::erase(plain, L'&');
        CHECK(plain == label.name);
        // No help names a shortcut (control_help adds a registered one), and
        // nothing a person hears says "snapshot" or "OCR".
        for (const std::wstring text : {std::wstring(label.name), std::wstring(label.help)})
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
                              l::settings, l::minimize, l::close_overlay})
        CHECK(strip.insert(key(label)).second);
    for (const auto &label : {l::smaller_text, l::larger_text, l::refresh, l::close_overlay})
        CHECK(document.insert(key(label)).second);
    CHECK(key(l::refresh) == L'R' && key(l::minimize) == L'M' && key(l::smaller_text) == L'S' &&
          key(l::larger_text) == L'L');

    // A shortcut is said once. UI Automation: AcceleratorKey only, so the help
    // has no chord. MSAA: the description starts with it. Refused by Windows:
    // named nowhere, and both say so.
    for (const auto &binding : toolbar_shortcuts)
    {
        const std::wstring chord(binding.chord);
        const auto spoken = control_help(l::refresh, binding.chord, true, HelpFor::description);
        CHECK(spoken.starts_with(chord + L". ") && count_of(spoken, L"Ctrl+") == 1);
        CHECK(!contains(control_help(l::refresh, binding.chord, true, HelpFor::help_text), L"Ctrl+"));
        for (const auto target : {HelpFor::description, HelpFor::help_text})
        {
            const auto refused = control_help(l::refresh, binding.chord, false, target);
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
    for (const std::wstring line : {std::wstring(document_failed_line), placement_failed_line(L"3 120 457")})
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
// A failed read names its cause and what will help, the same way everywhere
// (Opus, UI round 5). The worker's own messages and exit codes name the cause.
void read_failures_name_the_cause()
{
    namespace m = worker_message;
    CHECK(failure_from_worker_message(m::no_nvidia_gpu) == WorkflowFailure::nvidia_gpu);
    CHECK(failure_from_worker_message(m::monitor_not_nvidia) == WorkflowFailure::monitor_gpu);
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
          L"Not read: a monitor is not on the NVIDIA GPU · earlier text kept · connect it to the NVIDIA GPU, then Refresh");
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
          L"Not read: the NVIDIA GPU reported a problem · Refresh to try again");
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
void exercise(const std::vector<Step> &sequence)
{
    NativeWorkflow flow;
    std::optional<RequestToken> running;
    std::vector<RequestToken> issued;
    bool quit{}, exited{};
    const auto observe = [&](const WorkflowEffects &e, Step step) {
        if (e.start)
        {
            CHECK(!running);
            CHECK(flow.accepts(*e.start));
            CHECK(!quit);
            running = e.start;
            issued.push_back(*e.start);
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
            CHECK(std::find(issued.begin(), issued.end(), held->token) != issued.end());
            CHECK(flow.state() != State::closed);
            CHECK(flow.state() != State::quitting);
        }
        CHECK(flow.active_request() == running);
    };
    for (const auto step : sequence)
    {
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
                continue;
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
                continue;
            {
                const auto token = *running;
                running.reset();
                e = flow.failed(token, WorkflowFailure::ocr_worker);
                CHECK(!e.publish);
            }
            break;
        case Step::stale:
            if (issued.empty() || (running && issued.front() == *running))
                continue;
            {
                e = flow.completed(issued.front(), L"stale", 1, 1);
                CHECK(e.rejected);
                CHECK(!e.publish);
            }
            break;
        }
        observe(e, step);
    }
    ++sequence_runs;
}
void walk(std::vector<Step> &sequence, std::size_t depth)
{
    exercise(sequence);
    if (depth == 0)
        return;
    for (const auto step : steps)
    {
        sequence.push_back(step);
        walk(sequence, depth - 1);
        sequence.pop_back();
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
    read_shortcut_toggles_and_refresh_remains_explicit();
    repeat_requests_coalesce_to_latest();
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
    read_failures_name_the_cause();
    std::vector<Step> sequence;
    walk(sequence, 6);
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
