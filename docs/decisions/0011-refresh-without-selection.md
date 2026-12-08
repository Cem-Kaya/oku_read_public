# 0011: Refresh without app selection

Date: 2026-11-04. Owner decision; implementation qualification recorded separately.

Update, 2026-11-08: [decision 0019](0019-visible-pixels-without-password-queries.md)
removes the password-query path described below, including its foreground
hint and strip-hiding workaround. The control strip now stays visible and
excluded during a read. The original Refresh/Auto/Pause/Resume behavior stands.

Refresh reads the complete desktop of every enabled monitor. The person never
has to select an application before reading. With Auto off it takes exactly
one new snapshot; with Auto on it also preserves the existing timed schedule.
Refresh does not change the Auto switch. Startup remains idle. Pause, Resume,
Close and session/display invalidation keep decision 0008's behavior.

The previous native UI required a remembered foreign HWND and otherwise said
"Select the game or app, then return to Refresh." The broker repeated that
requirement, although the HWND was only a password-privacy query hint, never a
capture boundary. A null activation message could also erase the hint.

That requirement is removed from the UI, automatic tick and broker. Valid
previous-app hints survive incomplete activation notifications and are checked
again at use. Without a hint, the strip hides before the existing composition
barrier so Windows can restore the foreground underneath. It returns without
activation after completion/failure or Pause; Close cannot resurrect it.

The worker resolves the current foreground at both capture endpoints. If our
controls have focus, it tries the optional valid external hint and then the
Windows shell window. Own/invalid windows cannot authorize pixels. The existing
isolated UIA helper still checks the chosen target before capture and rechecks
the original and new targets afterwards. Protected/unknown endpoint rectangles
are unioned and masked on the GPU before OCR. Missing targets still fail closed.
No new app enumeration, input, focus hooks, UI text reads or selection polling
are introduced. This retains decision 0004's foreground-only password policy;
it does not claim exhaustive detection of background or canvas secrets.

Tests cover Refresh with no activation hint, a dead hint, Auto off/on,
Pause/Resume during an unselected read, current/hint/shell target precedence,
own/invalid targets and the existing changing-password/fault mask checks.
Generated private-desktop tests do not establish actual input-desktop capture
or screen-reader speech acceptance.
