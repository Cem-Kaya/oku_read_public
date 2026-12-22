#pragma once
#include "native_workflow.hpp"
#include <string>
#include <string_view>

namespace okuread::native_app {
// What the tray says while the strip is hidden: one line, shared by the icon's
// tooltip (also its accessible name) and the first line of the tray menu.
// Counts only, never recognized text. While Auto refresh runs the line stays the
// same from read to read, so routine automatic reads never update the tray.
[[nodiscard]] inline std::wstring tray_status(const okuread::prototype::NativeWorkflow& flow,bool auto_on,bool preparing=false){
    using okuread::prototype::WorkflowState;
    const auto now=flow.state();
    if(preparing && now==WorkflowState::busy)
        return L"One-time setup";
    if(auto_on && flow.overlay_open() && (now==WorkflowState::busy || now==WorkflowState::ready || now==WorkflowState::empty))
        return L"Auto refresh on";
    return flow.brief();
}
// The tooltip is limited to 127 characters by the shell. The shortcut is named
// only when Windows actually registered it.
// The status takes priority. Add a second line only when the complete hint fits.
[[nodiscard]] inline std::wstring tray_tip(std::wstring_view status,bool overlay_open,bool toggle_shortcut,
                                          bool paused=false,bool resume_shortcut=false,
                                          const prototype::ShortcutSet& keys=prototype::default_shortcuts){
    constexpr std::size_t limit=127;
    std::wstring text=L"OkuRead — "+std::wstring(status);
    std::wstring hint=L"\nSelect to show the controls";
    if(paused && resume_shortcut)hint=L"\n"+prototype::shortcut_of(keys,prototype::ShortcutAction::pause).chord()+L" resumes";
    else if(toggle_shortcut)hint=L"\n"+prototype::shortcut_of(keys,prototype::ShortcutAction::toggle_overlay).chord()+(overlay_open?L" turns the overlay off":L" turns the overlay on");
    if(text.size()+hint.size()<=limit)text+=hint;
    else if(text.size()>limit)text.resize(limit);
    return text;
}
// Keep the workflow-to-tooltip mapping shared with the window-free tests.
[[nodiscard]] inline std::wstring tray_tip(const prototype::NativeWorkflow& flow, bool auto_on, bool preparing,
                                          unsigned registered, const prototype::ShortcutSet& keys) {
    using prototype::ShortcutAction;
    return tray_tip(tray_status(flow,auto_on,preparing),flow.overlay_open(),
                    prototype::shortcut_registered(registered,ShortcutAction::toggle_overlay),flow.paused(),
                    prototype::shortcut_registered(registered,ShortcutAction::pause),keys);
}
// Menu text: a literal ampersand must not become an access key.
[[nodiscard]] inline std::wstring tray_menu_status(std::wstring_view status){
    std::wstring text;
    for(const auto c:status){text+=c;if(c==L'&')text+=c;}
    return text;
}
} // namespace okuread::native_app
