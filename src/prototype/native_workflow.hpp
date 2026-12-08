#pragma once
#include "read_failure.hpp"
#include <okuread/app/session.hpp>
#include <array>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace okuread::prototype
{
// Commands, state and wording for the native reading path. It creates no
// windows, starts no work and writes nothing. One owner thread calls it and
// applies the returned effects. After a native call that can reenter, recheck
// accepts() with the same ticket, as with Session.
enum class WorkflowCommand
{
    toggle_overlay,
    refresh,
    show_controls,
    show_document,
    toggle_pause,
    close_overlay,
    quit
};
enum class WorkflowState
{
    closed,
    busy,
    ready,
    empty,
    error,
    paused,
    quitting
};
enum class WorkflowInvalidation
{
    display_changed,
    session_unavailable
};

struct ShortcutBinding
{
    WorkflowCommand command;
    wchar_t key;
    const wchar_t *chord;
};
// Owner decision 2026-10-31: Ctrl+Alt+G opens a fresh snapshot when closed,
// or closes/cancels the open overlay. Refresh remains a separate control.
// Ctrl+Alt+R stays free for Magnifier's lens shortcut.
inline constexpr std::array<ShortcutBinding, 3> workflow_shortcuts{{
    {WorkflowCommand::toggle_overlay, L'G', L"Ctrl+Alt+G"},
    {WorkflowCommand::show_controls, L'O', L"Ctrl+Alt+O"},
    {WorkflowCommand::show_document, L'T', L"Ctrl+Alt+T"},
}};

// Extra Shift avoids the Ctrl+Alt shortcuts used by Magnifier, including
// its lens resize (R) and optional viewport lock (P). Existing G/O/T stay put.
enum class ToolbarCommand { pause, refresh, auto_refresh, click_through, show_text, settings };
struct ToolbarShortcutBinding
{
    ToolbarCommand command;
    wchar_t key;
    const wchar_t *chord;
};
inline constexpr std::array<ToolbarShortcutBinding, 6> toolbar_shortcuts{{
    {ToolbarCommand::pause, L'P', L"Ctrl+Alt+Shift+P"},
    {ToolbarCommand::refresh, L'R', L"Ctrl+Alt+Shift+R"},
    {ToolbarCommand::auto_refresh, L'A', L"Ctrl+Alt+Shift+A"},
    {ToolbarCommand::click_through, L'C', L"Ctrl+Alt+Shift+C"},
    {ToolbarCommand::show_text, L'T', L"Ctrl+Alt+Shift+T"},
    {ToolbarCommand::settings, L'S', L"Ctrl+Alt+Shift+S"},
}};
inline constexpr unsigned shortcut_count = static_cast<unsigned>(workflow_shortcuts.size()+toolbar_shortcuts.size());
inline constexpr unsigned all_shortcuts_mask = (1U << shortcut_count)-1;

// Stays false until Continuous is implemented. The switch is shown unchecked
// and disabled, so there is deliberately no command for it.
inline constexpr bool continuous_available = false;

struct WorkflowLabel
{
    const wchar_t *text;
    const wchar_t *name;
    const wchar_t *help;
}; // Control text, accessible name, what it does. The help names no shortcut: control_help() adds it.
// One vocabulary for the strip, the tray menu, Settings, Read document and
// speech (UI council round 4). A command has one name everywhere; its control
// text carries the access key, and the name is that text without the "&".
namespace workflow_labels
{
inline constexpr WorkflowLabel refresh{L"&Refresh", L"Refresh",
                                       L"Reads every enabled monitor once. Auto refresh keeps its current On or Off setting."};
inline constexpr WorkflowLabel show_controls{L"&Show controls", L"Show OkuRead controls",
                                             L"Shows the controls and puts the keyboard there."};
inline constexpr WorkflowLabel read_document{
    L"Read &document", L"Read document",
    L"Opens all the text that was read, including words not drawn on screen."};
inline constexpr WorkflowLabel hold_clicks{L"&Hold clicks on words", L"Hold clicks on words",
                                           L"Off: clicks and scrolling reach the app underneath. On: clicks on words "
                                           L"stay in OkuRead. Reading text stays available either way."};
inline constexpr WorkflowLabel continuous{L"Continuous refresh", L"Continuous refresh, unavailable in this prototype",
                                          L"Refresh reads the screen again."};
inline constexpr WorkflowLabel close_overlay{L"&Close overlay", L"Close overlay",
                                             L"Clears the text and stops reading. OkuRead stays in the tray."};
inline constexpr WorkflowLabel quit{L"&Quit OkuRead", L"Quit OkuRead", L"Exits OkuRead and removes it from the tray."};
inline constexpr WorkflowLabel settings{L"&Settings", L"Settings", L"Opens or closes OkuRead settings."};
inline constexpr WorkflowLabel auto_refresh{L"&Auto refresh", L"Auto refresh",
                                            L"Off by default. On: reads again after each interval and replaces the "
                                            L"text."};
inline constexpr WorkflowLabel click_through{L"Clic&k through", L"Click through",
                                             L"On: clicks and scrolling reach the app underneath. Off: clicks on "
                                             L"words stay in OkuRead. Reading text stays available either way."};
inline constexpr WorkflowLabel show_text{L"Show &text", L"Show text",
                                         L"Off hides the drawn text only. Screen readers and Read document keep the "
                                         L"text."};
inline constexpr WorkflowLabel pause{L"&Pause", L"Pause",
                                     L"Pauses or resumes. Pause stops reads and removes the text from the screen and screen readers. Resume restores it."};
inline constexpr WorkflowLabel resume{L"Res&ume", L"Resume",
                                      L"Restores the paused text and resumes Auto refresh if it is on."};
inline constexpr WorkflowLabel minimize{L"&Minimize controls", L"Minimize controls",
                                        L"Hides only the controls. Overlay text and Auto refresh continue."};
inline constexpr WorkflowLabel smaller_text{L"&Smaller text", L"Smaller text", L"Makes the text in Read document smaller."};
inline constexpr WorkflowLabel larger_text{L"&Larger text", L"Larger text", L"Makes the text in Read document larger."};
// The name of the text itself in Read document.
inline constexpr wchar_t document_text_name[] = L"Text read from the screen";
// A notice with no text read is named apart from text read from the screen.
inline constexpr wchar_t document_status_name[] = L"Read status";
} // namespace workflow_labels

// A shortcut is said once, and never when Windows refused it. UI Automation
// has its own AcceleratorKey property, so the HelpText leaves the shortcut
// out. MSAA has no such property, so its description starts with it.
enum class HelpFor
{
    description, // MSAA accDescription.
    help_text    // UI Automation HelpText, beside AcceleratorKey.
};
[[nodiscard]] inline std::wstring control_help(const WorkflowLabel &label, const wchar_t *chord, bool registered,
                                               HelpFor target)
{
    std::wstring text;
    if (registered && target == HelpFor::description)
    {
        text = chord;
        text += L". ";
    }
    text += label.help;
    if (!registered)
        text += L" Its shortcut is unavailable; use this button or the tray menu.";
    return text;
}
// Settings lists every shortcut in one place (UI council round 6). Until now
// they were shown one at a time: in the tray menu, in a hover hint and in each
// button's accessibility help. The names are the ones the strip and the tray
// menu use. Round 10: the rows follow the tray menu from top to bottom (the
// order people already know; native_app_main.cpp, menu()), not the bit order
// of the registered-shortcut mask. `bit` is a row's place in that mask.
struct ShortcutRow
{
    const wchar_t *action;
    unsigned bit;
};
inline constexpr std::array<ShortcutRow, shortcut_count> shortcut_rows{{
    {L"Turn overlay on or off", 0},
    {workflow_labels::refresh.name, 4},
    {L"Show controls", 1},
    {L"Pause or resume", 3},
    {workflow_labels::auto_refresh.name, 5},
    {workflow_labels::click_through.name, 6},
    {workflow_labels::show_text.name, 7},
    {workflow_labels::settings.name, 8},
    {workflow_labels::read_document.name, 2},
}};
[[nodiscard]] inline const wchar_t *shortcut_chord(unsigned bit)
{
    const auto first = static_cast<unsigned>(workflow_shortcuts.size());
    return bit < first ? workflow_shortcuts.at(bit).chord : toolbar_shortcuts.at(bit - first).chord;
}
// One line per shortcut: "Refresh: Ctrl+Alt+Shift+R". A shortcut that Windows
// refused keeps its line and says so, instead of silently having no key. A
// comma, not brackets: it is heard as a pause, not as "left paren".
[[nodiscard]] inline std::wstring shortcut_line(unsigned row, unsigned registered)
{
    const auto &item = shortcut_rows.at(row);
    std::wstring text = item.action;
    text += L": ";
    text += shortcut_chord(item.bit);
    if (!(registered & (1U << item.bit)))
        text += L", unavailable";
    return text;
}
[[nodiscard]] constexpr unsigned refused_shortcuts(unsigned registered) noexcept
{
    unsigned count{};
    for (unsigned bit = 0; bit < shortcut_count; ++bit)
        count += !(registered & (1U << bit));
    return count;
}
// The line above the list. It explains "unavailable" only when one is, and it
// does not claim to know why Windows refused the key.
[[nodiscard]] inline std::wstring shortcut_note(unsigned registered)
{
    return !refused_shortcuts(registered)
               ? L"These work from any app."
               : L"These work from any app. Unavailable means OkuRead could not get that key, usually because "
                 L"another app uses it. The buttons and the tray menu still work.";
}
// Help text of the "Keyboard shortcuts" button: a person hears that some are
// unavailable before opening the list. No count when all of them work.
[[nodiscard]] inline std::wstring shortcuts_help(unsigned registered)
{
    std::wstring text = L"Show or hide the list of keyboard shortcuts.";
    if (const auto refused = refused_shortcuts(registered); refused == 1)
        text += L" 1 of them is unavailable; the list says which.";
    else if (refused)
        text += L" " + std::to_wstring(refused) + L" of them are unavailable; the list says which.";
    return text;
}
// Read document's own keys, under the list (round 10). They are not registered
// with Windows: they work while that window has the keyboard, so every row
// names the window, in the tray menu's words ("Larger text in Read document").
struct DocumentKey
{
    const wchar_t *action;
    const wchar_t *key;
};
inline constexpr std::array<DocumentKey, 4> document_keys{{
    {L"Refresh in Read document", L"F5"},
    {L"Larger text in Read document", L"Ctrl+Plus"},
    {L"Smaller text in Read document", L"Ctrl+Minus"},
    {L"Default text size in Read document", L"Ctrl+0"},
}};
inline constexpr wchar_t document_keys_note[] = L"These work only inside Read document.";
[[nodiscard]] inline std::wstring document_key_line(unsigned index)
{
    const auto &item = document_keys.at(index);
    return std::wstring(item.action) + L": " + item.key;
}
// Minimize hides the strip, so it names only a way back that works now.
[[nodiscard]] inline std::wstring minimized_line(bool shortcut, bool tray)
{
    return shortcut ? L"Controls minimized · Ctrl+Alt+O to restore"
           : tray   ? L"Controls minimized · OkuRead tray icon to restore"
                    : L"Controls minimized · start OkuRead again to restore";
}
[[nodiscard]] inline std::wstring minimize_help(bool shortcut, bool tray)
{
    return std::wstring(workflow_labels::minimize.help) +
           (shortcut ? L" Ctrl+Alt+O restores the controls."
            : tray   ? L" The OkuRead tray icon restores the controls."
                     : L" Starting OkuRead again restores the controls.");
}
// One spoken form for the three switches: the switch's own name, then on or
// off, then what that means when it is easy to misread.
enum class Switch
{
    auto_refresh,
    click_through,
    show_text
};
[[nodiscard]] inline std::wstring switch_line(Switch which, bool on, bool paused)
{
    const auto &label = which == Switch::auto_refresh    ? workflow_labels::auto_refresh
                        : which == Switch::click_through ? workflow_labels::click_through
                                                         : workflow_labels::show_text;
    std::wstring line = paused ? L"Paused · " : L"";
    line += label.name;
    line += on ? L" on" : L" off";
    if (which == Switch::click_through && !on)
        line += L" · Clicks on words";
    // "Text off" was heard as "reading is off". Only the drawing stops.
    if (which == Switch::show_text && !on && !paused)
        line += L" · reading stays available";
    return line;
}
// Read document could not be opened, and the overlay could not be drawn: the
// text is kept either way, and the line says where it is.
inline constexpr wchar_t document_failed_line[] = L"Read document did not open · text kept · choose Read document again";
inline constexpr wchar_t document_failed_no_text_line[] = L"Read document did not open · choose Read document again";
[[nodiscard]] inline std::wstring placement_failed_line(const std::wstring &code)
{
    return L"Words could not be drawn on screen · text in Read document · problem code " + code;
}

// Immutable once accepted. visual_available is about source-positioned drawing
// only: text stays readable after refused or failed overlay geometry.
struct WorkflowSnapshot
{
    RequestToken token;
    std::wstring text;
    unsigned words{}, lines{};
    bool visual_available{true};
};

struct WorkflowEffects
{
    std::optional<RequestToken> start; // Verify capture exclusion, then submit; otherwise failed(capture_exclusion).
    bool cancel{};                     // Ask the worker to cancel its in-flight request.
    bool show_controls{}, focus_controls{};
    bool show_document{};
    bool publish{};  // Replace surfaces and any open document from snapshot().
    bool hide_all{}; // Hide every surface and retire its text providers.
    bool apply_hold_clicks{};
    bool exit_process{};
    bool rejected{};       // A stale result; it changed no published text.
    bool status_changed{}; // Show and announce status().
};

class NativeWorkflow
{
  public:
    [[nodiscard]] WorkflowEffects dispatch(WorkflowCommand command)
    {
        switch (command)
        {
        case WorkflowCommand::toggle_overlay:
            return open_ ? close(Closed::user) : refresh();
        case WorkflowCommand::refresh:
            return refresh();
        case WorkflowCommand::show_controls:
            return show_controls();
        case WorkflowCommand::show_document:
            return show_document();
        case WorkflowCommand::toggle_pause:
            return toggle_pause();
        case WorkflowCommand::close_overlay:
            return close(Closed::user);
        case WorkflowCommand::quit:
            return quit();
        }
        return {};
    }
    [[nodiscard]] WorkflowEffects completed(RequestToken token, std::wstring text, unsigned words, unsigned lines)
    {
        WorkflowEffects e;
        const bool consistent = text.empty() == (words == 0) && (lines == 0) == (words == 0) && lines <= words;
        if (!retire(token, e, consistent))
            return e;
        e.status_changed = true;
        if (!consistent)
        {
            failure_ = WorkflowFailure::invalid_result;
            return e;
        }
        failure_.reset();
        e.publish = true;
        if (text.empty())
            snapshot_.reset();
        else
            snapshot_ = WorkflowSnapshot{token, std::move(text), words, lines};
        return e;
    }
    // A failed replacement never touches the retained snapshot.
    [[nodiscard]] WorkflowEffects failed(RequestToken token, WorkflowFailure failure)
    {
        WorkflowEffects e;
        if (!retire(token, e, false))
            return e;
        failure_ = failure;
        e.status_changed = true;
        return e;
    }
    // Drawing failed for an accepted snapshot; its text remains the reading path.
    [[nodiscard]] WorkflowEffects overlay_unavailable(RequestToken token)
    {
        WorkflowEffects e;
        if (!snapshot_ || snapshot_->token != token)
        {
            e.rejected = true;
            return e;
        }
        snapshot_->visual_available = false;
        e.show_controls = true;
        e.status_changed = true;
        controls_visible_ = true;
        return e;
    }
    // Display, suspend and session changes clear text and never resume by themselves.
    [[nodiscard]] WorkflowEffects invalidate(WorkflowInvalidation reason)
    {
        if (reason == WorkflowInvalidation::session_unavailable)
            desktop_available_ = false;
        return close(reason == WorkflowInvalidation::display_changed ? Closed::display_changed
                                                                     : Closed::session_unavailable);
    }
    [[nodiscard]] WorkflowEffects desktop_restored()
    {
        WorkflowEffects e;
        if (quitting_ || desktop_available_)
            return e;
        desktop_available_ = true;
        closed_ = Closed::startup;
        e.status_changed = true;
        return e;
    }
    // The floating controls follow Windows virtual desktops. Keep the user's
    // open/paused state but revoke every old request and positioned snapshot.
    [[nodiscard]] WorkflowEffects virtual_desktop_changed()
    {
        WorkflowEffects e;
        if(quitting_ || !desktop_available_)return e;
        (void)authority_.close();
        snapshot_.reset();failure_.reset();
        e.hide_all=e.status_changed=true;e.cancel=active_.has_value();
        return e;
    }
    // Off at startup, kept across Refresh, off again after Close. Never gates text.
    [[nodiscard]] WorkflowEffects set_hold_clicks(bool enabled)
    {
        WorkflowEffects e;
        if (quitting_ || (!open_ && !controls_visible_) || hold_clicks_ == enabled)
            return e;
        hold_clicks_ = enabled;
        e.apply_hold_clicks = true;
        return e;
    }
    [[nodiscard]] bool accepts(RequestToken token) const noexcept
    {
        return open_ && !paused_ && !quitting_ && authority_.accepts(token);
    }
    [[nodiscard]] WorkflowState state() const noexcept
    {
        if (quitting_)
            return WorkflowState::quitting;
        if (!open_)
            return WorkflowState::closed;
        if (paused_)
            return WorkflowState::paused;
        if (authority_.pending() || (active_ && accepts(*active_)))
            return WorkflowState::busy;
        if (failure_)
            return WorkflowState::error;
        return snapshot_ ? WorkflowState::ready : WorkflowState::empty;
    }
    [[nodiscard]] const WorkflowSnapshot *snapshot() const noexcept
    {
        return snapshot_ ? &*snapshot_ : nullptr;
    }
    [[nodiscard]] std::optional<RequestToken> active_request() const noexcept
    {
        return active_;
    } // For failed() after a worker loss.
    [[nodiscard]] bool hold_clicks() const noexcept
    {
        return hold_clicks_;
    }
    [[nodiscard]] bool controls_visible() const noexcept
    {
        return controls_visible_;
    }
    [[nodiscard]] bool overlay_open() const noexcept { return open_; }
    // Why the latest read failed, while the state is error (Read document repeats it).
    [[nodiscard]] std::optional<WorkflowFailure> failure() const noexcept
    {
        return state() == WorkflowState::error ? failure_ : std::nullopt;
    }
    [[nodiscard]] bool paused() const noexcept { return paused_; }
    [[nodiscard]] std::wstring status() const
    {
        if (quitting_)
            return L"Quitting OkuRead.";
        if (!desktop_available_)
            return L"The Windows session is locked or unavailable. Refresh after returning to your desktop.";
        switch (state())
        {
        case WorkflowState::paused:
            return L"Paused. Snapshot text is hidden from the screen and screen readers. Choose Resume to restore it.";
        case WorkflowState::busy:
            return snapshot_ ? L"Reading the screen. The previous snapshot stays available until the new one is ready."
                             : L"Reading the screen.";
        case WorkflowState::ready:
            return L"Snapshot ready: " + counted(snapshot_->words, L"word") + L" on " +
                   counted(snapshot_->lines, L"line") + L". Capture and OCR are stopped." +
                   (snapshot_->visual_available ? L""
                                                : L" Words could not be drawn on screen. Read document has the text.");
        case WorkflowState::empty:
            return L"No text was recognized. Capture and OCR are stopped.";
        case WorkflowState::error:
            return std::wstring(failure_text(*failure_)) +
                   (snapshot_ ? L" The previous snapshot is still available." : L" No snapshot is available.") +
                   failure_advice(*failure_);
        default:
            break;
        }
        const std::wstring_view tail =
            active_ ? L"Finishing in-flight GPU work safely." : L"Capture and OCR are stopped.";
        switch (closed_)
        {
        case Closed::user:
            return std::wstring(L"Overlay closed. OkuRead remains in the tray. ") + std::wstring(tail);
        case Closed::display_changed:
            return std::wstring(L"The display changed, so the snapshot was cleared. Press Refresh or Ctrl+Alt+G to "
                                L"read again. ") +
                   std::wstring(tail);
        default:
            return std::wstring(L"Ready. Press Refresh or Ctrl+Alt+G. ") + std::wstring(tail);
        }
    }
    // One short line for the strip; status() keeps the full explanation.
    [[nodiscard]] std::wstring brief() const
    {
        if (quitting_)
            return L"Quitting";
        if (!desktop_available_)
            return L"Session locked";
        switch (state())
        {
        case WorkflowState::paused:
            return L"Paused";
        case WorkflowState::busy:
            return L"Reading the screen";
        case WorkflowState::ready:
            return L"Ready · " + counted(snapshot_->words, L"word") +
                   (snapshot_->visual_available ? L"" : L" · text in Read document");
        // A resting line names the state, then the next step: "State · next step".
        case WorkflowState::empty:
            return L"No text found · Refresh to try again";
        case WorkflowState::error:
            return failure_line(*failure_, snapshot_.has_value());
        default:
            break;
        }
        return closed_ == Closed::user              ? L"Overlay off · Refresh to read"
               : closed_ == Closed::display_changed ? L"Display changed · Refresh to read"
                                                    : L"Press Refresh to read the screen";
    }
    // The notification-area tooltip, which is also the tray icon's accessible
    // name. State first, then the one way back that works right now. Windows
    // keeps at most 127 characters.
    [[nodiscard]] std::wstring tray_tip(bool toggle_shortcut, bool pause_shortcut, bool auto_on) const
    {
        std::wstring tip = L"OkuRead: ";
        const auto now = state();
        if (now == WorkflowState::closed)
        {
            tip += closed_ == Closed::display_changed ? L"Overlay off, the display changed" : L"Overlay off";
            tip += toggle_shortcut ? L"\nCtrl+Alt+G reads the screen" : L"\nSelect to show the controls";
        }
        else if (now == WorkflowState::paused)
            tip += pause_shortcut ? L"Paused\nCtrl+Alt+Shift+P resumes" : L"Paused\nSelect to show the controls";
        else
        {
            tip += brief();
            if (auto_on && now != WorkflowState::quitting)
                tip += L"\nAuto refresh on";
        }
        if (tip.size() > 127)
            tip.resize(127);
        return tip;
    }
    [[nodiscard]] std::wstring document_title() const
    {
        constexpr std::wstring_view prefix = L"OkuRead — reading document — ";
        std::wstring_view suffix = L"no snapshot; Refresh to read";
        if (snapshot_)
        {
            const auto now = state();
            suffix = now == WorkflowState::busy    ? L"previous snapshot; new read running"
                     : now == WorkflowState::error ? L"previous snapshot; latest read failed"
                                                   : L"snapshot; Refresh to update";
        }
        return std::wstring(prefix) + std::wstring(suffix);
    }

  private:
    enum class Closed
    {
        startup,
        user,
        display_changed,
        session_unavailable
    };
    [[nodiscard]] static std::wstring counted(unsigned count, std::wstring_view noun)
    {
        return std::to_wstring(count) + L" " + std::wstring(noun) + (count == 1 ? L"" : L"s");
    }
    // The full status ends with what will help (failure_step), as a sentence.
    [[nodiscard]] static std::wstring failure_advice(WorkflowFailure failure)
    {
        switch (failure)
        {
        case WorkflowFailure::nvidia_gpu:
            return L" Install or update the NVIDIA driver, then press Refresh.";
        case WorkflowFailure::monitor_gpu:
            return L" Connect every enabled monitor to the NVIDIA GPU, then press Refresh.";
        case WorkflowFailure::gpu_memory:
            return L" Close a GPU-heavy app, then press Refresh.";
        case WorkflowFailure::files:
            return L" Repair OkuRead in Installed apps.";
        case WorkflowFailure::reader_lost:
            return L" Quit OkuRead and start it again.";
        default:
            return L" Press Refresh to try again.";
        }
    }
    // Clears the in-flight request. Only a current result may change the model;
    // a stale one releases the worker for the latest queued request, or exit.
    [[nodiscard]] bool retire(RequestToken token, WorkflowEffects &e, bool success)
    {
        if (!active_ || *active_ != token)
        {
            e.rejected = true;
            return false;
        }
        const bool current = accepts(token);
        active_.reset();
        const auto result = authority_.completed(token, true, success);
        if (result.start)
        {
            active_ = result.start;
            e.start = result.start;
        }
        if (current)
            return true;
        e.rejected = true;
        e.status_changed = true;
        e.exit_process = quitting_;
        return false;
    }
    [[nodiscard]] WorkflowEffects refresh()
    {
        WorkflowEffects e;
        if (quitting_)
            return e;
        e.status_changed = true;
        if (!desktop_available_)
            return e;
        paused_ = false;
        open_ = true;
        failure_.reset();
        controls_visible_ = true;
        e.show_controls = true;
        e.cancel = active_.has_value();
        const auto result = authority_.refresh();
        if (result.start)
        {
            active_ = result.start;
            e.start = result.start;
        }
        return e;
    }
    [[nodiscard]] WorkflowEffects show_controls()
    {
        WorkflowEffects e;
        if (quitting_)
            return e;
        controls_visible_ = true;
        e.show_controls = true;
        e.focus_controls = true;
        e.status_changed = true;
        return e;
    }
    [[nodiscard]] WorkflowEffects show_document()
    {
        WorkflowEffects e;
        if (quitting_)
            return e;
        if (snapshot_ && !paused_)
            e.show_document = true;
        else
        {
            controls_visible_ = true;
            e.show_controls = true;
            e.focus_controls = true;
            e.status_changed = true;
        }
        return e;
    }
    [[nodiscard]] WorkflowEffects toggle_pause()
    {
        if (quitting_ || !desktop_available_)
            return {};
        if (paused_)
        {
            paused_ = false;
            if (!snapshot_)
                return refresh();
            WorkflowEffects e;
            e.publish = e.show_controls = e.status_changed = true;
            return e;
        }
        // Revoke first. A cancelled result stays stale even after Resume.
        (void)authority_.close();
        open_ = controls_visible_ = paused_ = true;
        WorkflowEffects e;
        e.hide_all = e.show_controls = e.status_changed = true;
        e.cancel = active_.has_value();
        return e;
    }
    // Revocation comes first: the caller hides surfaces and drains GPU work after.
    [[nodiscard]] WorkflowEffects close(Closed reason)
    {
        WorkflowEffects e;
        if (quitting_)
            return e;
        e.status_changed = true;
        if (!open_ && !controls_visible_)
        {
            closed_ = reason;
            return e;
        }
        (void)authority_.close();
        open_ = false;
        paused_ = false;
        snapshot_.reset();
        failure_.reset();
        hold_clicks_ = false;
        controls_visible_ = false;
        closed_ = reason;
        e.hide_all = true;
        e.cancel = active_.has_value();
        return e;
    }
    [[nodiscard]] WorkflowEffects quit()
    {
        if (quitting_)
            return {};
        auto e = close(Closed::user);
        (void)authority_.quit();
        quitting_ = true;
        e.hide_all = true;
        e.exit_process = !active_;
        return e;
    }
    // Session is the single source of request authority; this view model owns
    // only presentation and retained text, not a second generation counter.
    Session authority_;
    std::optional<RequestToken> active_;
    std::optional<WorkflowSnapshot> snapshot_;
    std::optional<WorkflowFailure> failure_;
    Closed closed_{Closed::startup};
    bool open_{}, controls_visible_{}, hold_clicks_{}, desktop_available_{true}, quitting_{}, paused_{};
};
} // namespace okuread::prototype
