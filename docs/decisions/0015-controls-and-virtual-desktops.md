# 0015 — Advanced controls, minimize, and Windows virtual desktops

The owner requested on 2026-11-07 that Read and model-residency details leave
the main strip, that Minimize hide only the controls, and that controls and
Auto follow Windows virtual desktops.

The six main actions are Pause/Resume, Refresh, Auto, Click through, Text and
Settings. Minimize and Close are separate labelled accessible header buttons.
Read document, current model location and retention settings live under
Settings → Advanced. Ctrl+Alt+T continues to open the same document. The tray
also groups reading-document utilities under Advanced.

Minimize hides the strip to the tray. It does not use Windows' owner-window
minimization, which can hide owned overlay windows. It neither pauses nor
clears recognition, drawing or reading providers. Automatic results do not
restore the strip. Ctrl+Alt+O and Show controls restore it. Close revokes the
snapshot and resets this presentation preference for the next open.

## Following the active virtual desktop

Use only documented IVirtualDesktopManager calls. A Shell COM worker checks
whether our control window is on the current desktop. If not, a transparent,
non-activating, unowned OkuRead helper is shown there and supplies its desktop
identifier. Microsoft documents newly shown windows joining the current desktop:
https://devblogs.microsoft.com/oldnewthing/20171002-00/?p=97116

Before moving controls, the UI thread revokes request authority, cancels the
read, closes Settings/preparation/document windows and retires old drawing and
reading providers. Preserve Auto, Pause, Click through and Text preferences.
The old spatial snapshot does not travel onto a different workspace. The
cancelled worker drains safely; a late result cannot republish after arrival.

MoveWindowToDesktop joins our controls to the helper's desktop. No desktops
are created, selected, renamed or deleted. Only our own HWNDs are queried or
moved. No global enumeration, Magnifier inspection, registry discovery or
undocumented Shell COM is used. Recheck the helper before moving in case the
person switches again. Unknown results cause another check, not a guessed move.

On arrival, preserve minimized controls and user pause. Auto On requests one
fresh read immediately when not paused; Auto Off waits for Refresh. Resume
without a snapshot reads the new desktop. Close/Pause revoke queued activations
so a delayed Shell response cannot restart a cancelled read. Session lock and
suspend stop following and discard pending activations.

Shell calls run away from the controls thread. Shutdown requests COM call
cancellation and uses a bounded join. A stuck call owns only shared stopped
state, without callback references to a destroyed application.

## Verification

Window-free cases cover revocation, draining and paused state. A private-desktop
fake Shell exercises real helper HWNDs, transparency/exclusion, move ordering,
missing identifiers, suspension and cancellation of posted activations.
Runtime fixtures simulate departure/arrival with Auto Off/On, Pause, an active
read and Close. Minimize fixtures check retained targets, drawing visibility
and automatic publication while the strip stays hidden.

These do not establish real Win+Tab / Ctrl+Win+Arrow acceptance. That check
requires current owner desktop availability. No automated fixture switches
the owner's virtual desktop.
