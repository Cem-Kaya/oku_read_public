# 0008: Release toolbar and Settings

Date: 2026-11-03. Status: implemented; owner-manual acceptance outstanding.

The initial reviewer choice was concept 9. The owner subsequently selected
Opus 1 (Strip and Flyout), combined with Astra 5's rounded surfaces and colours,
from the 21 interactive alternatives on 2026-11-03. This supersedes the initial
visual selection and preserves its workflow and privacy contracts.

## Decisions

- Stock `BUTTON`, `STATIC` and `COMBOBOX` remain the controls. Only their paint is
  subclassed, so roles and patterns stay the platform's. The manifest does not
  change, so qualified stock reading controls keep their control version.
- The toolbar has a draggable client header, an accessible Close overlay button,
  and a single compact row: Pause/Resume, Read, Refresh, Auto, Click through,
  Text and an icon-only Settings button. Accessible names match the visible
  words (owner, 2026-11-29: Refresh, not Refresh OCR; one label table for the
  strip, tray, Settings and Read document).
  Buttons wrap in that order
  as space runs out. Tab visits every action; arrows, Home and End also move
  between tiles without starting OCR. Close lives in the header and remains
  available by Tab and Escape. Its Windows accessible name is unchanged.
- Dark surfaces use Astra 5's slate palette and soft blue accent; light and
  system appearances remain available. The owner rejected the oversized tiles
  and switch tracks. Inline buttons now show On/Off text and a selected colour,
  retaining native Toggle patterns. Default control text is 11 point, with
  measured labels, smaller padding and Windows text scaling still applied.
  Functional borders and focus rings retain measured contrast; Windows high
  contrast overrides all decorative colour choices.
- Settings is a rounded, anchored flyout with Reading and Model memory groups.
  Model-memory help expands on request. Opening/closing help preserves the
  reading snapshot; resizing the flyout keeps focused controls reachable.
- 2026-11-30 (decision 0025): Settings, Advanced has a switch that lets ordinary
  screenshots include the overlay text. It shows no indicator; the indicators below
  belong to the test-only path.
- Screenshot testing is off at release startup and absent from the normal tray
  menu. Explicit developer launch flags retain the opt-in test capability.
  Screenshot-testing and numeric-diagnostics indicators remain visible in the
  client area when enabled, including without a native caption. They save
  nothing by themselves.
- Control IDs are kept where meaning is unchanged. ID 1003 now reads Click through,
  checked by default, the inverse of Hold clicks. ID 1007 is Settings. Quit (1008)
  moved to Settings and the tray.
- Show text controls drawing planes alone. Reading hosts, providers, the snapshot
  and Read document do not read it. Capture still hides every own window and
  publication restores them according to the switch.
- Pause revokes any in-flight read, disarms automatic reads, closes Read document
  and destroys the current drawing and accessibility windows. The snapshot is
  retained privately in memory. Resume restores that same snapshot with new
  providers, without capture or OCR; if no snapshot exists it starts one read.
  Auto refresh retains its On/Off preference during Pause and resumes after one
  full interval, subject to Settings/Read document pauses. Paused models follow
  the configured idle retention timers. A late cancelled result cannot publish
  after Resume. Refresh explicitly resumes and requests a replacement. Close,
  lock and display invalidation clear both the paused state and retained text.
- Auto refresh is off at start, one-shot after completion, never while busy, and
  paused while Settings or Read document is open. A resume waits a full interval.
  Close, lock, suspend, display change and any failed read turn it off. Only a
  person turns it on. It is not `Session` continuous mode: each tick is an ordinary
  Refresh through the normal exclusion, composition and privacy gates.
- On 2026-11-05 the owner requested faster choices: As fast as possible, 2 FPS,
  5 FPS and 15 FPS. These are persisted as 0, 500, 200 and 67 milliseconds in
  the existing settings format. FPS periods include time spent on the read;
  a read that outlasts its period owes only one next read, never a catch-up
  queue. The fastest choice has no configured wait and uses the normal Windows
  timer/message loop rather than a busy loop. Windows timer resolution and
  capture/OCR/publication time limit the actual rate. The 15 FPS period rounds
  up to 67 ms. Existing second-based choices retain their pause after completion,
  and the default remains 3 seconds. All pause, cancellation and stop rules apply
  to every rate. Auto stays off at startup, including with the fastest setting.
- Routine automatic reads keep Refresh enabled and do not rewrite Pause/Resume,
  reapply control state, reshow an already visible strip, or alternate its status
  between Reading and Ready. Identical status text is not rewritten. A changed
  result count, explicit action, preparation phase or failure still updates the
  appropriate status. Manual Refresh can replace an automatic read through the
  existing request authority and retains its normal busy feedback. Private tests
  observe actual Win32 control-change messages across successive reads at every
  sub-second rate. Capture exclusion and the no-source foreground restoration
  path are unchanged; these checks do not establish physical display output.
- Refresh has no app-selection step. As confirmed by the owner on 2026-11-04,
  it takes one whole-screen snapshot when Auto is off and keeps the existing
  timer when Auto is on. Missing or closed previous-app hints cannot suppress
  either explicit Refresh or an Auto tick. Capture-time privacy checks resolve
  their target automatically; see [decision 0011](0011-refresh-without-selection.md).
- Read document pressed during an automatic read opens after that read publishes,
  so the document is not replaced as it appears.
- Auto refresh, Click through and Show text are session state, reset on Close and
  never saved. Interval, appearance and the two retention timers are saved in
  `%LOCALAPPDATA%\OkuRead\settings.txt`. A damaged file means defaults.
- Start with Windows is a separate, opt-in per-user Windows Run entry. It uses
  `--startup` to start in the tray without model preload, even if GPU retention
  is enabled. Models remain on disk until an explicit read; showing controls
  and duplicate sign-in launches do not preload or begin OCR. The compact
  Settings checkbox exposes the stock UIA Toggle pattern and announces success
  or failure. After a change the line under it says the state first, then when
  it takes effect: "Start with Windows is on. OkuRead starts in the tray at your
  next sign-in." or "Start with Windows is off." (UI council round 10, from the
  round 6 ballots). A failed registry write retains its previous state. Successful
  uninstall removes only the command matching that installation. An upgrade
  preserves the option. Tests use an isolated volatile key, never the owner's
  actual Run entry.
- The system appearance comes from `UISettings`, not the registry. Windows high
  contrast overrides the appearance choice.
- Controls preserve the requested text scale through 225 percent. If wrapping
  exceeds the work area, the toolbar uses a vertical viewport; focusing a button
  scrolls it into view. Page Up/Down scroll the controls; Home/End select the first
  or last tile. Reading
  text is unaffected. Settings scrolls only when taller than the work area, and
  may cover the toolbar when no side has room.

## Main-button shortcuts (2026-11-05)

The owner requested direct keyboard control without resuming button churn during
Auto. Existing Ctrl+Alt+G/O/T retain their overlay/controls/document actions.
Ctrl+Alt+Shift+P pauses/resumes, R refreshes, A toggles Auto, C toggles click-through,
T toggles drawn text, and S opens/closes Settings. Ctrl+Alt+P and Ctrl+Alt+R remain
free for Magnifier; no Magnifier state is inspected. RegisterHotKey uses
MOD_NOREPEAT, and all successful registrations are released on exit. Conflicts
are named in the status and in the affected button's accessibility help.

Shortcuts invoke the same actions as buttons and tray commands. Changed state
updates the stock checkbox, the painted highlight and the accessibility state;
Pause/Resume changes the button name and icon. The UIA AcceleratorKey and HelpText
properties and the tray menu expose the bindings without widening the toolbar.
Actual state changes are announced, while identical automatic reads stay quiet.
UI council round 6 (2026-11-30): Settings also lists all nine shortcuts under a
**Keyboard shortcuts** button, closed by default, as one stock text line each
("Refresh: Ctrl+Alt+Shift+R"). A shortcut that Windows refused keeps its line,
marked ", unavailable", and the line above the list explains the word.
UI council round 10 (2026-12-01, the round 6 ballots' follow-ups):
- The rows follow the tray menu from top to bottom, with Read document last
  (the menu has it under Advanced).
- Under them, with a line of their own ("These work only inside Read document."),
  one row for each key that works inside Read document: F5, Ctrl+Plus, Ctrl+Minus
  and Ctrl+0. Each row names that window, in the tray menu's words.
- A refused shortcut is named in this list as unavailable, as the announcement
  at start already names it. That is the only exception to the round 1 rule:
  hover hints, the tray menu, AcceleratorKey and the help texts still never
  offer a refused shortcut as working.
  The line above the list says what unavailable means without claiming a cause
  ("usually because another app uses it"); the button's help text adds how many
  are unavailable, so it is heard before the list is opened.
- The three disclosures in Settings hide what leaves, lay out, then show what
  arrives. The divider above Keyboard shortcuts sits in a gap of its own and
  takes the border colour in Windows high contrast.
Refresh keeps the current Auto setting and never needs an app-selection step.

Generated-data private-desktop checks dispatch the product WM_HOTKEY route from
idle, ready, paused, automatically reading and preflight states, inspect the
stock UIA names/Toggle patterns, and check direct shortcut state changes at all
four sub-second rates. They do not register chords on the owner's desktop or
claim physical input delivery, spoken output or real GPU throughput.

## Customizable global shortcuts (2026-12-12)

The nine chords above are defaults. Settings → Keyboard shortcuts offers
stock Action, Modifiers and Key lists, Apply shortcut and Reset all shortcuts.
The four Read document keys still operate locally. Ctrl+Alt+P and Ctrl+Alt+R
remain reserved. Pressing Apply on an unavailable key retries registration.

OkuRead acquires each new chord before releasing an old one. A duplicate,
registration refusal or settings write failure keeps the previous assignments
and produces a live status message. Reset applies all defaults together.
The tray, toolbar and Read document help reflect the registered keys.
Older settings files without the optional shortcut list use the defaults.

## Not proven here

The owner-requested retained Auto publication in
[decision 0014](0014-retained-auto-overlay.md) supersedes hide-before-read and
fresh-provider-per-Auto-generation behavior. Close/Pause still remove both
drawing and accessible text; unchanged current text may keep its identity.

Private-desktop tests prove UIA structure and state. Speech from Narrator and NVDA,
the owner's reading workflow, physical keyboard and mouse dismissal, real DPI moves
and real high contrast themes still need owner acceptance.
