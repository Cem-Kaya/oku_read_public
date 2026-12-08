# 0004 — Stable screen-reader snapshots

Status: experimental prototype behavior, 2026-10-29. Actual game and assistive-
technology acceptance remain open.

The owner clarified that a central purpose is making unreadable game content
available to a screen reader, and that foreground changes happen during real
use. The existing-desktop test reached capture/detection/recognition, then
discarded its work on a focus notification. That behavior also risked erasing
a completed document when the user moved to a reader. It conflicts with the
intended labelled one-shot snapshot.

## Reading and rendering

[Decision 0017](0017-visual-row-reading-groups.md) corrects native paragraph
grouping for recovered interior words and centred rows, independently of
detector fragment boundaries. It preserves source positions and stock Text
providers; actual speech acceptance remains an owner check.

For opt-in Auto refresh, [decision 0014](0014-retained-auto-overlay.md) now permits
unchanged current text to retain native providers within the same overlay
session. Changed text always receives a fresh provider. Manual Refresh and
Close/invalidation retain their retirement contract.

The ordinary-punctuation correction in
[decision 0010](0010-readable-punctuation.md) supersedes the imported token-risk
rule only for non-connector Unicode punctuation. Confidence and explicit
verification gates remain unchanged.

[Decision 0016](0016-identifiers-and-tile-fragments.md) additionally accepts
the literal ASCII underscore in identifiers, without inferring subscript
layout, and removes independently confirmed clipped tile duplicates.

Ctrl+Alt+G requests whole-screen OCR. Ctrl+Alt+T opens the separate focusable
reading document for Magnifier reading/NVDA/Narrator. The game does not need to expose its own
text through UI Automation. OkuRead recognizes the rendered pixels and exposes
its own text document. The visual text layer remains pass-through.

The owner uses Windows Magnifier reading. The reading-view shortcut is now
Ctrl+Alt+T; Ctrl+Alt+R is left available for Magnifier's documented lens shortcut.
The normal app retains its document until explicit Refresh/Close or a privacy/
display/session invalidation. Moving focus or interacting with text does not
clear it. The prepared manual reading check holds one document for 60 seconds
without automatic Refresh; the separate two-snapshot integration check is not
a manual reading trial.

The original Qt `QPlainTextEdit` supplied document text but could not resolve
a text point. `QTextEdit` passed that method check. The owner still reported
failed reading, then clarified they were targeting the words over the desktop.
That feedback does not establish acceptance or failure of the separate Qt
document. The painted canvas had no Text provider and needed its own fix.

The canvas now exposes read-only UIA text and UTF-16 character bounds derived
from the same shaped glyphs and four-corner projection as painting. Actual
Windows point discovery skips the default click-through window. The experimental
**Read words on screen** switch removes click-through only on painted word
plates, with native region holes elsewhere. It is off and non-persisted at
startup. Enabling it is an explicit tradeoff: clicks on those words stay in
OkuRead until disabled, while other areas pass through. This does not authorize
changing the owner's default pass-through decision or establish actual speech.
Close destroys these providers; an external client holding a range must lose
access to its previous text.

The reading document now uses the system `msftedit.dll` RichEdit control in
its own native topmost window. Plain Unicode streaming, read-only state and
disabled undo prevent markup interpretation/edit history. The standard system
control supplies UIA Text/Value and MSAA text; fixed accessibility annotations
name the document. The native Snapshot menu and title-bar close support the
keyboard without relying on Qt to forward native child key events.
The reading root is an independent top-level window available in Alt+Tab.
Control-window minimization or hiding must not control document visibility;
Shell Close and privacy/session invalidation still explicitly clear and hide it.
Reading-view X/Escape/menu Close now follows the same overlay Close rule. The
tray survives; Quit is separate.
See Microsoft's [RichEdit sample](https://github.com/microsoft/Windows-classic-samples/blob/main/Samples/DynamicDPI/cpp/SampleRichEditControl.cpp)
and [MSAA edit-control contract](https://learn.microsoft.com/en-us/windows/win32/winauto/edit-control).

The owner later reported blank native windows and unreliable closing as well
as failed reading. A combined review
keeps those failures distinct from earlier method passes. Hidden generated
tests reproduced RichEdit `GetBoundingRectangles` returning `E_UNEXPECTED` for
the full 100-paragraph range once it exceeded the viewport. The identical text
passed when the hidden control was experimentally enlarged; that experiment
is retained, not shipped. An earlier workaround exposed viewport-sized pages
and used a private measurement control. Muse's follow-up review identified
that this also shortened every AT client's public DocumentRange. A failing
100-paragraph regression confirmed it. The current prototype removes that
workaround and exposes the entire immutable snapshot in one RichEdit HWND.
The full-range bounds limitation remains recorded. External tests traverse all
text, select words and scroll small ranges at the start, middle and end through
standard Windows UIA without private page commands.

Native mutation still cancels superseded streams and coalesces the latest
request. Deferred shell review updates cannot resurrect text after Close.
Font changes preserve native source selection without restreaming the document.
A generated 72-point leading-separator fixture reproduced a blank memory
render; explicit initial line scrolling repairs that fixture while preserving
all source text. This does not identify the cause of the owner's white windows.

The canvas now subtracts visible own-window rectangles from painting, native
input regions and point discovery, including caption/Close regions. Window
changes update those holes without idle polling. Both Qt and native
pass-through flags are updated and checked after toggles. Native style result
handling follows the API's return-value contract rather than treating a last
error left by a synchronous callback as failure. Refresh/Read and Close/Quit
are fixed command rows outside scrolling content.

Headless tests keep the native root unshown and address only its own fixed
RichEdit child. Windows omits that child from an unshown root's UIA tree, so
these tests explicitly do not qualify tree/global-point discovery. Visible
qualification additionally requires normal tree discovery, global UIA point
discovery and MSAA hit testing within our own marked document. No input is
sent and no assistive-technology app is inspected. Actual read-aloud remains
an owner acceptance step. Reading-panel evidence is separate from discovery and
speech through the aligned visual overlay.

The owner also requested screenshots for testing. The explicit, non-persisted
Allow screenshots switch removes display affinity from all our windows after
work completes. A new OCR request verifies exclusion again before submission,
locks the switch while in flight and restores the selection afterward. The
application still records no images or recognized text. The prepared reading
check enables this mode so the owner can use their capture tool. Failure to
verify exclusion refuses OCR; capture-tool output still needs a visible check.

Confident OCR and visual placement have separate eligibility. A refused source-
ink fit or over-bound word warp suppresses aligned visual replacement; it does
not by itself discard confident recognized text from the reading document.
Low confidence, ambiguous recognition and the pinned high-risk-token policy
still require explicit review. Ordinary confident ASCII numbers follow the
pinned policy and are available by default, including HUD values. OCR can be
wrong; this changes no quality threshold or model tier.

The private IPC policy is versioned ORP3, so mismatched old app/worker builds
fail their protocol check instead of silently mixing these eligibility rules.

## Snapshot authority and privacy

The one-shot document describes captured pixels, not the current foreground.
Ordinary focus changes, background animation and opening the reading view do
not cancel its inference or clear its completed text. Refresh replaces it;
Close revokes it immediately. Display/topology changes and suspend invalidate
geometry. Windows session lock/logoff or console/remote disconnect closes the
overlay, clears its UIA document and cancels the current request. Spoken status
announcements are suppressed while the desktop is unavailable. The shell
registers for its own session only and rechecks current session availability
on explicit work requests. Unlock/reconnect leaves the document empty and
requires explicit Refresh. These are separate from ordinary focus changes.
Explicit privacy/exclusion policy changes must invalidate affected
snapshots; a normal focus change is not an exclusion-policy change.
Routine power-status/settings notifications do not revoke a held snapshot or
clear rendering caches.

The following password-query policy is historical, superseded on 2026-11-08
by the owner's [decision 0019](0019-visible-pixels-without-password-queries.md).
The runtime now reads visible pixels without password queries or masks.

Before each monitor capture, a bounded isolated helper queried password state.
After the GPU handoff copy, and before any OCR/color/source-pixel sampling, the
worker rechecks the original source window. If the foreground changed during
capture, it also checks the new foreground. It applies the union of protected
or unknown window rectangles from those checks to the immutable owned image.
Missing rectangle/identity refuses processing; an unknown/unresponsive provider
with a valid rectangle remains masked. Checks remain sequential. The native
worker may retain the isolated UI Automation helper between requests, but it
does not retain target elements or decisions: each check obtains a fresh root
and evaluates the current password condition. A request/reply identifier and
process identity prevent a stale reply from authorizing another target. Any
timeout, broken pipe or invalid reply kills and reaps the helper before a
replacement starts. No foreign names, values or text are read.

Subsequent focus or game motion cannot add pixels to that owned image. The
prototype therefore does not bind publication to foreground state after the
inference completes. It installs no idle WinEvent focus hooks and performs no
background privacy polling, capture or inference. This is the one-shot path;
continuous mode still needs separately qualified live privacy/revocation.
Reliable canvas-secret detection is not claimed. Data deliberately exposed to
assistive technology remains subject to that client's behavior.

Session notifications use the documented
[Windows registration API](https://learn.microsoft.com/en-us/windows/win32/api/wtsapi32/nf-wtsapi32-wtsregistersessionnotification)
and [state messages](https://learn.microsoft.com/en-us/windows/win32/termserv/wm-wtssession-change).
Registration is balanced before the own window is destroyed. Unknown, locked
or disconnected state refuses new work; no timer polls Windows session state.

## Validation and limits

`build-f176b15ac85f4801a07b573c23827eae` passes 16 headless/offscreen checks,
including capture-boundary mask union, negative origins, unknown/missing privacy,
ordinary focus loss during/after a request, source-ink refusal with retained
readable text, confident numbers, Close/late-result rejection, and native MTA
TextPattern access to the complete generated document. Two generated raster-only
game-like scenery states feed real TensorRT OCR into the reading document;
quest/dialogue text and Health 85 are required in both states.

`build-903a72d58abf4e029c44b1cedffca308` passes 16/16 checks after adding
session revocation and palette changes. In-memory Windows messages cover lock
after publication, disconnect during a request, rejection of late results,
unrelated-session filtering, no automatic resume and a stalled worker during
lock. A native host kept outside the viewable desktop successfully registers
and releases notifications for the current session. These checks do not lock,
disconnect or change settings on the owner's desktop and do not establish
actual lock/secure-desktop acceptance.

`build-b30e4c15a1fb42eeba79ba555d4cc32d` passes 17/17 checks, including the
new point/word access and a native-hidden reading trial that held one document
unchanged for a measured 60,000 ms before clearing it. No owner input, screen
capture or Magnifier interaction is used by that headless trial. Actual
Magnifier reading remains an owner-controlled acceptance step.

The retained failing actual-desktop run is
`prototype-desktop-dffbc49daa1d4da7a9c243b25bcf4fc4`. It is evidence of capture
and recognition starting, then focus cancellation, not a passing snapshot or
a measured game-quality result. After that failure all windows/processes closed
and its one-check reservation ended. Fresh actual-source, Narrator/NVDA and game
tests require current desktop availability. The default bounded runner keeps
the existing desktop visible. A later mechanical pass,
`prototype-desktop-0a40ad33ce394bd0a9c76443c6c222d2`, published two snapshots and
exposed the complete first document to an MTA client. Its short hold prevented
owner reading acceptance, which remains open. No game launch or input is
automated.
