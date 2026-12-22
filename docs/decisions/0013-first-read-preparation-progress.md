# 0013 — First-read preparation progress

Decision [0020](0020-two-stage-detection-and-recognizer-cascade.md) extends preparation to four component checkpoints per GPU, including truthful optional availability; the historical two-component count below is superseded.

Date: 2026-11-04

The owner requested visible progress for the offline engine preparation moved
out of unattended installation by decision 0012.

An installed-app read that encounters a missing device-specific engine opens
a compact modeless **One-time setup for this GPU** card. It reports Preparing, Checking and
Saving for text detection and recognition. Its stock Windows progress bar
counts completed components, two per distinct enabled-display GPU. It does
not present component counts as a percentage of time or show a countdown.
At the owner's request on 2026-11-05, the card explains how long setup takes.
It says **This can take several minutes. Works offline.** since 2026-12-22, when
[decision 0030](0030-prepared-model-versions.md) made preparation slower. This is
rough setup-duration guidance, not a measured remaining-time estimate. The toolbar says **One-time setup**.
Warm reads and cached-engine reloads open no preparation card.

UI council round 6 (2026-11-30): a row under the step count shows the measured
time since the card opened, for example **1 minute 5 seconds so far**. It
counts up once a second from the fifth second and is said once at each full
minute through the row's own polite live-region event; no hidden text control
is used. It is not a percentage, a countdown or a remaining-time estimate, and
it does not show that the worker is advancing. The row's room is kept from the
start, so the count and the card do not move, and setup continues without the
row when no timer is available.

The engine emits typed checkpoints only after the corresponding work is
reached. Ready follows validation and safe publication. The worker sends
bounded numeric metadata, scoped to the current request. The broker coalesces
UI updates; Close, Pause, cancellation and request replacement revoke old
updates. Ordinary OCR retains its request deadline. Missing-engine preparation
has a separate bounded 40-minute watchdog (20 before 2026-12-22), followed by the ordinary read
deadline; progress updates do not indefinitely extend preparation.

Cancel and Escape cancel the request. Automatic refresh stops on the resulting
failure, and an earlier snapshot remains available. Already completed engine
files remain reusable; Refresh retries the missing work. Close and Pause keep
their existing snapshot and timer semantics. A sign-in launch remains idle,
without model preparation or a preparation window.

The card uses stock text, progress and button controls, with a named read-only
UIA RangeValue and a polite live status. It follows appearance, contrast and
control text scaling, reflows within the monitor work area and scrolls when
needed. It opens without activating over the source application. Ctrl+Alt+O
focuses Cancel while preparation is active, so all actions remain keyboard
reachable without forcing a capture-source change.

The card is always capture-excluded, including in screenshot-testing mode.
Its exclusion is verified before it is shown. The worker retains the original
foreground privacy hint through preparation and checks privacy around the
actual capture. No model download, OCR text, capture image or runtime log is
added to this UI path. Magnifier is not inspected.

Acceptance includes private-desktop success, cancellation, keyboard, Close,
Pause, failure, timeout, invalid-message, stale-authority, multiple-GPU,
appearance and narrow-work-area cases; fresh-process GPU tests verify real
build checkpoints and cached reloads. These automated checks do not establish
Narrator, NVDA or Magnifier read-aloud speech acceptance. The next owner check
must include those workflows and retain a completed snapshot for 60 seconds.
