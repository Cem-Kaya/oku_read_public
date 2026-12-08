# 0003 — Isolated one-shot prototype

Status: experimental implementation direction, 2026-10-29; user-test readiness
and production qualification remain open.

The owner requested a minimum viable prototype ready for user testing. Its
first workflow captures every enabled monitor once, performs local medium-tier
OCR, presents a labelled snapshot and offers Refresh, reading view and Close.
Continuous refresh remains unavailable until separately qualified. Closing
revokes result authority immediately; optional warm models perform no idle OCR.

The prototype uses an unelevated Qt Widgets shell and a private unelevated
worker process. A GPU/driver stall must not block keyboard controls or make the
owner's interface unresponsive. Local bounded pipes carry commands, numeric
status and recognized text in memory. No images or recognized text are logged
or saved by default. The worker receives one current and one replaceable pending
request, drains known GPU work on cancellation and exits on uncertain completion.
The shell reports worker failure accessibly and can create a clean worker.

The capture candidate is WGC with its normal border and one explicit same-GPU
copy into an owned image. Copy completion precedes return of the OS frame;
capture stops before CUDA analysis/inference. An owned image remains mapped
through its closed OCR reader set, then is unmapped and released after a real
completion receipt. There is no forced parallel reader gate in this path.
The failed parallel/direct research remains retained and unqualified.

The private experimental image/sampler types are not a finalized production
S11 ABI. One-shot actual-source/cancellation/teardown and source-coordinate
acceptance still precede a readiness claim. The exact overlay/input/exclusion
recipe is experimental until S12/S4 checks pass. A separate focusable reading
view must expose all accepted OCR text to assistive technology. Native controls,
large text/high contrast and keyboard/status behavior are part of the prototype.

Pinned pristine OkuFlow source and notices live under `third_party/okuflow`;
the manifest records hashes and local include edges. Derived CUDA extraction
retains deterministic connected components/CTC and replaces sampling with
GPU-surface access, canonical color, explicit padding and privacy masking.
No camera pipeline, Magnifier input, network runtime or tier downshift is added.

The owner subsequently requested OkuFlow's measured background colors,
reprojection fixes and curved-page detection. For this prototype that replaces
revision 3's original exclusion of ribbon geometry. The pinned 24-bin quadratic
ribbon fit and exact sampler are retained; recognition windows map back through
the original geometry. A word is redrawn only within the pinned chord-error
bound (at most 1 source pixel and 8% of its local unclip height) and after GPU
source-ink fitting. Unsupported curves and uncertain words retain source ink.
This is bounded text-line geometry, not a qualified arbitrary page dewarper.

The selected pinned color endpoint/adjacent-paper estimator reads the owned
GPU image through the same canonical sampler and privacy masks. Source colors
are quantized using OkuFlow's 64-level paper policy; replacement contrast is
at least 7:1, including saturated paper. Windows high contrast overrides source
colors. Cached Qt glyph paths, line baselines and four-corner homographies are
prepared once per snapshot/style, rather than rebuilt on each paint. Required
word plates are opaque; the canvas background stays transparent. The separate
generated source fixture has an opaque page and accessible native text labels.

Deliberate port changes, the valid-prefix CTC projection correction and failed
fixtures are recorded in the reuse/status documents. Generated corpus checks
do not establish actual-desktop or general OCR quality. The first integrated
desktop run reached its bounded timeout without a snapshot; its numeric
failure is retained, all test processes closed, and desktop acceptance is open.

A later existing-desktop run passed two actual snapshots and complete first-
document MTA UIA access. It does not establish owner reading acceptance: its
automatic refresh/short hold removed text before the owner could use Magnifier
reading. The prepared reading check is now separate from the automated two-
snapshot check and retains one unchanged document for 60 seconds. The normal
application has no reading timeout; only the bounded test closes automatically.

The later [game/screen-reader amendment](0004-stable-screen-reader-snapshot.md)
keeps labelled one-shot documents through ordinary focus changes and applies
privacy around the captured frame. Readable OCR is independent of refused
visual placement. This replaces the prototype's early focus-cancellation and
extra numeric-review behavior; it does not enable continuous refresh.

This scoped prototype does not assert completion of revision 3, minimum hardware
qualification, game acceptance, continuous validity or private distribution
licensing/signing. See the implementation status for actual evidence.
