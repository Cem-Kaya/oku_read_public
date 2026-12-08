# 0022 — Session-scoped capture targets

Status: implemented but OFF by default on integration branch `perf/council-fivefold` after council round 2 review; not released.
Enabling it needs (1) tests that create, reuse and release real targets on every release path, (2) a check that a captured frame's
SystemRelativeTime is later than the capture barrier, and (3) the owner's acceptance of the refined capture-lifetime wording below.
`OKUREAD_TEST_FRESH_CAPTURE_TARGETS=0` enables it for measurement.
Date: 2026-11-15. Refines the capture-lifetime wording of decisions 0002 and 0003; decision 0021 is unchanged.

## Rule

A *capture target* is the worker's description of one enabled monitor: its
`GraphicsCaptureItem` (from `CreateForMonitor`) and the WinRT wrapper of the
adapter's D3D11 device. It owns no frame pool, no capture session and no
frame, so it captures nothing and shows no capture border.

- Every read still creates a new frame pool and a new session, and starts it
  only after the broker's composition barrier (decision 0021). The OS frame is
  still held until its GPU copy completes (decision 0002), and the session,
  pool and frame are still closed before OCR. A completed one-shot therefore
  still stops capture.
- The worker may create targets at the request hint, which the broker sends
  only for an accepted request (after the UI verified capture exclusion), and
  before the document hide and the barrier. No target is created for a
  scheduled Auto precursor hint or a generated test capture.
- Targets live for one overlay session at most. They are dropped when the
  broker's request epoch changes (Close, Pause, virtual-desktop change, a
  cancelled read), when a request carries a different session, on any monitor
  inventory difference (handle, rectangle, device name, adapter), when the
  item reports `Closed`, when a capture fails or is cancelled, on a Windows
  capture or graphics error, and when the worker exits.
- `OKUREAD_TEST_FRESH_CAPTURE_TARGETS=1` restores a new target for every read.

## Evidence

On the owner's PC (RTX 4090, one 60 Hz monitor, display on, desktop freed
2026-11-15), driving the product worker directly with the owner's screen
(`evidence/council-r2-b/worker-capture-*`), target creation took a median
52.5–61 ms of the 106–125 ms capture. A reused target costs 0.3 ms, but on
an idle desktop the first frame of a fresh session then waits longer
(≈95 ms instead of ≈50 ms), because DWM composes only about every 80 ms when
idle (`probe/dwm-*`). Net capture: 104–106 ms reused against 116–125 ms fresh;
targets made 100 ms before the read: 91.6 ms.

`oku_read_capture_timing_probe` (owner-visible, counts only, 12 trials per
case) showed 0 marker pixels in the first frame when the item, or the pool
and session, were created while an unexcluded marker was composed and the
session was started after the marker was hidden and `DwmFlush` returned; the
accepted frames were stamped 72–91 ms after the barrier. A session kept
running across the barrier delivered no frame stamped after the barrier on a
static screen within 1 s, so a warm session is neither allowed nor useful.
Limits: one monitor, one opaque non-layered marker, display on.
