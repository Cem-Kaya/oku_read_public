# 0021 — Exposure-gated composition barrier

Status: shipped default on in 0.2.15 as a release candidate, after council round 1
review and fixes on integration branch `perf/council-fivefold`. No owner hands-on,
Narrator, NVDA or Magnifier read-aloud acceptance of this build exists yet.
Date: 2026-11-15. Amends the barrier sentence of decision 0014.

## Rule

Before each product read the UI still verifies `WDA_EXCLUDEFROMCAPTURE` on
every own top-level control, drawing and reading window, and the separate
document window still closes before capture. The broker still calls the
composition barrier after that acknowledgement and before any worker read;
a failed barrier still rejects the request without starting capture.

The barrier now calls `DwmFlush` only when an own window may have been
composed without capture exclusion since its last successful flush, and on
the first read of every process. Every own window is created hidden and
excluded before its first show, so it never enters a capturable frame. The
recorded exposure sources (`src/native/capture_exposure.hpp`) are any
affinity change or capturable policy applied by the overlay (screenshot
testing and every exclusion transition), system and tray menu loops
of the control strip and of every reading-host and line root, the settings
flyout (its drop-down lists are system windows without exclusion; recorded on
open, on affinity change, and both before and after its window is destroyed),
and every reading-document process teardown. The document's own system menu
is reported to the owner asynchronously, so teardown is recorded
unconditionally rather than trusting that message to arrive first; a read
with a reading document open therefore always flushes. Each source records
when it starts and again after it stops being capturable. A source added
later must do the same.

Known limit, unchanged by this decision: Auto refresh can queue a read while a
tray or system menu of ours is still open. No flush, before or after this
change, keeps a visible unexcluded menu out of that capture.

The unconditional flush also throttled publication to DWM's pace. Without it,
16 back-to-back 512-window publications on a never-composed desktop left the
next process's flush blocked for 30.1 s. A composition pacer therefore
flushes on its own thread after every publication, and the next read's
barrier waits for whatever remains of it, bounded at 5 s, before capture. If
it has not finished by then the barrier fails closed: the read is rejected
without capture and the retained snapshot stays. The pacer is backpressure
only and never certifies an exposure, because a window teardown may still be
in progress on the UI thread while it runs; only the barrier's own flush on
the request path marks exposures as composed. Its shutdown is bounded: a
flush still blocked when the app exits is left to finish on its own thread.
At most one publication is ahead of composition, capture and OCR never
compete with DWM draining it, and the wait is zero unless a read arrives
before DWM has composed the previous result.

`OKUREAD_TEST_ALWAYS_COMPOSITION_FLUSH=1` restores the unconditional flush
for comparisons; it only ever adds a flush.

## Evidence

On the owner's PC (RTX 4090, 60 Hz, display on) a window-free `DwmFlush`
costs a median 70–78 ms on an idle desktop. With the display off it costs
250–265 ms, on both the input desktop and a never-switched private desktop.
That explains the 83–263 ms CaptureBarrierUs in the shared scoreboard.
`oku_read_exclusion_probe` (real desktop, fresh WGC monitor session per
capture, 20 trials per case) found 0/20 marker frames for a window excluded
before its first show and captured with no flush, 0/20 for a steadily
excluded window, and 20/20 for the non-excluded positive control. Exclusion
transitions and hides were also 0/20 without a flush; that ordering is not
documented by Windows, so transitions keep their flush. The probe used one
opaque non-layered window on one monitor with the display on; it bounds the
per-capture leak rate only to roughly 14% at 95% confidence and does not cover
layered or region windows, display-off composition or menus.
