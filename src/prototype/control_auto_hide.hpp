#pragma once
#include "shortcut_keys.hpp"
#include <chrono>
#include <string>

namespace okuread::prototype
{
// Decision 0027: the control strip hides itself while idle when Auto-hide is on
// (the default). It creates no windows and reads nothing; the strip polls these
// facts on its own thread and applies the step. Off keeps the strip visible
// whenever the overlay shows it. Minimize, Close, Quit, a desktop change and
// Pause keep their own rules and are never undone here.
inline constexpr std::chrono::milliseconds auto_hide_idle{5000};
// How often the strip looks again while it is shown and might hide.
inline constexpr std::chrono::milliseconds auto_hide_poll{500};

struct AutoHideFacts
{
    bool enabled{};       // The Auto-hide setting.
    bool overlay_open{};  // A snapshot session is open (never hides the closed-overlay strip).
    bool strip_shown{};   // The strip is visible now.
    bool minimized{};     // Minimize controls already hid it.
    bool leaving{};       // Closing, quitting, publishing or changing virtual desktop.
    bool settled{};       // Drawn text is shown and no manual read is running.
    bool settings_open{}; // Settings (or another strip popup) is open.
    bool setup_open{};    // One-time setup is shown.
    bool keyboard_inside{}; // The keyboard is in the strip or one of its popups.
    bool pointer_inside{};  // The pointer is over the strip.
};
enum class AutoHideStep
{
    stop, // Nothing to do until the strip is shown again.
    wait, // In use or not settled: the idle time starts again.
    idle  // Count idle time; hide once it reaches auto_hide_idle.
};
[[nodiscard]] constexpr AutoHideStep auto_hide_step(const AutoHideFacts &f) noexcept
{
    if (!f.enabled || !f.overlay_open || !f.strip_shown || f.minimized || f.leaving)
        return AutoHideStep::stop;
    if (!f.settled || f.settings_open || f.setup_open || f.keyboard_inside || f.pointer_inside)
        return AutoHideStep::wait;
    return AutoHideStep::idle;
}
[[nodiscard]] constexpr bool auto_hide_due(std::chrono::milliseconds idle_for, std::chrono::milliseconds limit = auto_hide_idle) noexcept
{
    return idle_for >= limit;
}

// Said once per run when the strip first hides itself. Like Minimize, it names
// only a way back that works now.
[[nodiscard]] inline std::wstring auto_hidden_line(bool shortcut, bool tray, const ShortcutSet &keys = default_shortcuts)
{
    return shortcut ? L"Controls hidden · " + shortcut_of(keys, ShortcutAction::show_controls).chord() + L" shows them"
           : tray   ? L"Controls hidden · OkuRead tray icon shows them"
                    : L"Controls hidden · start OkuRead again to show them";
}

// Settings checkbox text, its state line and its help.
inline constexpr wchar_t auto_hide_label[] = L"Auto-&hide controls";
inline constexpr wchar_t auto_hide_name[] = L"Auto-hide controls";
[[nodiscard]] constexpr const wchar_t *auto_hide_state_line(bool enabled) noexcept
{
    return enabled ? L"On. The controls hide after a few seconds without use. Show controls brings them back."
                   : L"Off. The controls stay visible while the overlay is open.";
}
inline constexpr wchar_t auto_hide_help[] =
    L"Hides the controls a few seconds after a read while you are not using them. They stay while they have the "
    L"keyboard or the pointer, while Settings is open, and while a read, Pause or a problem needs them. Show controls "
    L"from the tray or its shortcut brings them back with the keyboard. Overlay text and Read document are not affected.";
} // namespace okuread::prototype
