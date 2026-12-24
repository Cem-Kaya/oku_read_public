# OkuFlow reuse map — revision 3

Pinned source: `c0e33a22bcdd9e711a114d3c155134b36242534d` (2026-10-27).
Inspected in a dedicated OkuFlow worktree;
do not import from the unrelated/stale Y: OkuFlow checkout. The 2026-10-29
experimental prototype now has a 49-file pristine reference snapshot and
selected derived CUDA/precision/engine code. A separate rendering inventory
adds the owner-requested color, ink, ribbon and reprojection sources. See
[`PROVENANCE.md`](../third_party/okuflow/PROVENANCE.md) and the immutable hash/
include manifests. Compilation and generated-source OCR/rendering checks pass;
broader parity and actual-source acceptance remain separate. The import is not
an accepted production engine.
The 2026-10-29 [owner clarification](decisions/0002-gpu-resident-handoff.md)
permits GPU-to-GPU handoff copies; CPU image round trips remain forbidden.

## Import and licensing procedure

Local 2026-10-31 title recovery changes are described in
[native title and toggle](reviews/2026-10-31-native-title-toggle.md). The original
color decision math is retained; body sampling now preserves the old grids
within their budget and adapts larger words to bounded sample counts. The
flat-retry ink fitter adds a foreground-core bounds check. These are reviewed
OkuRead port changes, not new imports or proven OkuFlow runtime fixes. Pristine
snapshots remain unchanged.

The 2026-11-02 [caption ink recovery](reviews/2026-11-02-caption-ink-recovery.md)
adds a bounded retry for confident straight words rejected by unrelated scene
colour at a search edge. `tools/generate_ocr_port.py` applies the local
`foreground_band_fit` policy to the generated `cuda/ocr_*.cu` / `cuda/ocr_*.cuh` units;
`include/okuread/prototype/gpu.hpp` carries the opt-in search flag and
`src/prototype/pipeline.cpp` retries only complete `UnanchoredInk` refusals.
Successful original fits and the pinned Medium models/plans are unchanged.
This is an OkuRead port divergence, not a new import or an implemented OkuFlow
repair. The pristine `c0e33a22bcdd9e711a114d3c155134b36242534d` snapshot stays
unchanged. The follow-up also measures a source-supported line band and
remeasures an inverted, incorrectly sized word in its own pixels through
`src/prototype/line_appearance.hpp`. The generated retry preserves the
recognized word span and uses the measured band height for its margin.
The review retains the failed owner trial of the 85-check build and records
the corrected 87-check qualification, scaled native-pixel cases and thirteen
paired image comparisons. Owner-visible acceptance of the corrected
full-screen failure remains pending.

The [small-title seam repair](reviews/2026-10-31-small-video-titles.md) changes
OkuRead's whole-screen tile collector: a complete interior detection supersedes
its covered edge fragment, and genuine unions use the wider baseline. This is
local screen-tiling code, not an additional OkuFlow import or a demonstrated
OkuFlow defect. It does not alter the pinned detector/recognizer models.

The [native latency work](reviews/2026-10-31-native-latency.md) adds an OkuRead
override for the extracted CUDA component-root lookup in
`tools/generate_ocr_port.py`: atomic ancestor path compression preserves the
same minimum-root eight-connectivity. Optional CUDA event checkpoints are
emitted only for requested profiling. An attempted probability reduction was
reverted. These are local adaptations to the same pinned source, not new
imports; pristine reference files remain unchanged.

The [responsiveness/loading follow-up](reviews/2026-10-31-native-responsiveness.md)
keeps the same models, prepared-plan recipes and SHA-256 checks while replacing
whole-file verification copies with bounded streaming verification and reusing
the verified payload digest. Explicit preparation still verifies owned ONNX
bytes before parsing. Optional setup/stream-priority diagnostics are local
OkuRead tooling, not new imports or an OkuFlow runtime performance claim. The
normal product stream priority is unchanged, and pristine snapshots remain
unchanged.

1. Verify the pinned commit and clean source bytes. Snapshot every selected
   original and its resolved dependency closure under
   `third_party/okuflow/<original path>`, with immutable SHA-256/line-count/
   include-edge inventory in `PROVENANCE.md` and retained original notices.
2. Classify each file/type/function as retained, extracted, replaced or removed.
   Build-generated headers, non-inline function definitions, linked libraries
   and runtime artifacts require explicit entries; static includes alone do
   not prove complete linkage. P2.1 standalone compile/link is the final check.
3. Port to mirrored `src/ocr`, `src/analysis`, `cuda` and public includes; start
   each derived file with original path/commit. Never edit pristine snapshots.
4. Preserve deterministic scalar math where intended; version deliberate
   sampling/ABI/tiling differences and validate them separately. Future upstream
   deltas are reviewed against this snapshot, not wholesale merged.

OkuFlow provides GPL-3.0-only/commercial licensing. Confirm the owner's applicable
rights/agreements for each selected contribution; do not assume third-party
files are relicensable. PaddleOCR, ORT, NVIDIA runtime/model distribution and
font terms require retained notices/review before redistribution. NIS/FSR1 are
not imported because OkuRead itself does not magnify. This document adds no
new third-party code or distribution clearance.

## Load-bearing port decisions

| Area | Explicit disposition |
| --- | --- |
| Input representation | Typed GPU image leases/views for direct surfaces or explicitly copied owned images. No CPU image round trip; label and measure GPU copies |
| GPU sampling | Existing code already samples four-byte BGRA-like pitched data. New work is direct array/surface sampling, common virtual-canonical HDR/rotation and lifetime, not simply adding BGRA |
| GPU structs | Versioned `okuread` PODs with MSVC/nvcc assertions. Prototype ABI 2 restores 144-byte ribbon geometry but uses a deliberately different 192-byte Quad with componentRoot at 44 and ribbon at 48; it does not reuse OkuFlow's 200-byte ABI |
| Detector shape | Bounds come from `uct_tensorrt.cpp` profile creation/identity: N1 C3 H/W32..960, opt544×960. `uct_tensorrt_profile.hpp` is optional timing instrumentation |
| Recognizer shape | Retain supported fixed-canvas N1..N8 C3×48×1024 contracts; tiny production N1, diagnostic N16/width variants only if explicitly qualified |
| Production BF16 | Trace `uct_public_bf16_runtime.hpp` -> `uct_public_bf16.hpp` -> `uct_precision_artifacts.hpp` -> runtime policy and model pins; retain production artifact identity, completion/failure receipts and bounded memo/publication ownership |
| Legacy/candidate BF16 | Remove local-manifest approval/candidate-corpus/diagnostic gates from production selection. Keep owner preference: BF16 both roles where supported, same-tier FP32 on supported refusal/pre-Ampere; real faults retire |
| Scalar preprocessing | Extract `DetectorInputSize` and any genuinely needed processing helpers from `ultra_clear_text.cpp`; camera `DetectorRegions` is replaced by OkuRead whole-screen tiling, not linked by importing the camera scheduler |
| Camera-facing headers | Split minimal OCR/POD contracts out of `uct_paddle.hpp` / `ultra_clear_text.hpp` dependencies; no hidden dependency on a Qt/camera controller |
| Cache publisher | Port identity/size bounds, lock/temp-file ownership, destination-race checks, atomic nonreplace semantics and receipt validation, not just Qt file names |
| Engine work | Replace implicit multi-group lookahead with resumable admission between indivisible detector/recognizer calls; preserve completion and cancellation ownership |
| Capacity/seams | Preserve eligible count/overflow before RecognitionWindows resets count; add deterministic subdivision/seam recovery and explicit unresolved status |
| Other GPU include tails | Split selected color/oriented-ink/ribbon functions explicitly. Formula and ink-outline remain excluded. The owner's later rendering request supersedes the original ribbon exclusion for the prototype |

## Owner-requested rendering and geometry amendment (2026-10-29)

`tools/import_okuflow.py --rendering` reads the same pinned Git objects and
publishes `provenance-rendering.json` separately, preserving the initial
49-file manifest. The rendering inventory has 20 files (with overlap), rooted
at `src/ui/ultra_clear_text_overlay.cpp` and `src/common/ultra_clear_text.cpp`.
Its SHA-256 is `804a956b28a9946266fe5033257159ec3e8ada7051dc772814b9bcdcc538dec4`.
No pristine source file is modified or compiled wholesale.

| Derived path | Selected pinned source and port |
| --- | --- |
| `include/okuread/prototype/ribbon.hpp` | `include/okuflow/common/uct_ribbon.hpp`: exact scalar 24-bin quadratic Fit/At/Inside/Error/Width/Height, namespace/macros only changed |
| `include/okuread/prototype/color_policy.hpp` | `src/common/uct_color_policy.hpp`: scalar foreground/background policy retained; local small-core and bounded large-body sampling changes are recorded below |
| `cuda/ocr_*.cu`, `cuda/ocr_*.cuh` (generated split of `prototype_ocr.cu`) | `src/cuda/uct_kernels.cu`: fitRibbons plus deterministic detector/CTC; `src/cuda/uct_validation_kernels.cuh`: selected colors and orientedInk with their explicit local helper closure. Canonical surface access replaces pitched pixels; no source image is read back |
| `src/prototype/render_colors.hpp` | `RelativeLuminance`/`ReadableColors` from overlay and `StableLineColors` from common text code: retained minimal-paper-change algorithm and 64-level grid; deliberate 7:1 floor for saturated paper too |
| `src/prototype/renderer.cpp` | Selected overlay font-path caching, shared line baselines/font scale, pixel-centre coverage, overlap protection and quad reprojection, adapted to immutable desktop snapshots; no camera/Magnifier/view transform |
| `src/prototype/pipeline.cpp` | CTC word/span construction and curved-word mapping informed by common text/Paddle processing; valid-prefix steps match the pinned caller. Source ink/color metadata comes from the owned GPU image |
| `src/prototype/text_policy.hpp` | Exact `IsHighRiskToken` excerpt from `src/common/ultra_clear_text.cpp` with name/namespace adaptation, verified by `tools/import_ocr_policy.py` and the separate excerpt manifest |

The spatial accessibility extension is OkuRead code, not an additional upstream
import. `renderer.cpp` shapes with `QTextLayout`, maps glyph clusters to UTF-16
character ink bounds, and uses the existing pinned projection for both painting
and accessibility. It bounds whole-word shapes and reusable per-font glyph
outlines in separate cost-accounted caches (8 MiB and 4 MiB). Close, privacy and
session revocation clear both; ordinary Refresh can reuse them. `overlay_canvas`
implements the read-only Qt accessibility interface and optional native word-
plate hit regions. Pristine pinned sources and generated ribbon/color excerpts
are unchanged.

The fixed Segoe UI renderer initializes before controls appear, with its startup
cost reported separately. Snapshot shaping disables automatic cross-family font
merging; a missing-glyph word retains protected source ink and remains in the
separate Unicode reading document. This avoids substituting missing-font boxes
and unbounded font searches during a snapshot. It does not qualify visual
replacement for every script. The existing 50 ms layout budget is unchanged.

Deliberate differences require separate evidence:

- **2026-10-31 reading recovery:** preserve original straight-detector
  eligibility before ribbon scoring changes it. A bounded rectangular retry
  reuses the held GPU image only when curve-related primary recognition is
  inadequate. These retries are reading-only, never a fallback flat redraw.
  Native export separates confident reading from refused visual geometry;
  source-ink protection and confidence/resource bounds remain. This is a local
  adaptation, not a new upstream import. The exact supplied-title regression,
  generated eligibility check and porting details are recorded in
  [the Refresh/title record](reviews/2026-10-31-native-refresh.md) and
  [OkuFlow issue 18](https://github.com/Cem-Kaya/oku_flow/issues/18).

- The straight detector threshold stays unchanged. With curved support enabled,
  below-straight-threshold candidates can proceed only through the pinned
  supported ribbon fit and a complete-component probability mean of at least
  .4. Weak or unsupported curved hypotheses cannot become accepted rectangles.
- Full component labels survive prefix emission through separate bounded
  scratch. Curved geometry is transformed once from tile coordinates to the
  source; failed exact Inside/support checks preserve source ink.
- Recognition uses fixed 1024×48 canvases with a valid prefix, overlapping long
  line windows, explicit padding and BGRA8/scRGB surface sampling. Word projection
  divides CTC spans by valid-prefix steps, rather than the padded canvas count.
- Oriented ink fitting conservatively retains detached marks and bounds
  propagation to 64 passes. A 1e-6 source-pixel tolerance handles only final
  CPU/GPU double rounding at local frame edges. Fitted coordinates are then
  constrained to that exact frame; curved maps are never clamped into validity.
- A curved word's maximum chord error is bounded by both 1 source pixel and
  8% of local unclip height. Failed fits/curves remain source ink. Original
  unsupported envelopes also protect overlapping rectangle observations.
- Qt projection caches relative edge-height ratios and baseline fractions;
  application uses perpendicular height. Four-corner homographies preserve
  skew and perspective instead of treating the quad as a rotated rectangle.
- All replacement colors meet 7:1; the upstream saturated-paper 3:1 exception
  is removed to satisfy OkuRead's design. High contrast uses the Windows palette.
  One-shot snapshots have no temporal color hysteresis state to update.
  OkuRead retains source colors with each cached drawable glyph so a theme
  notification can switch to/from the current system palette without another
  font-layout pass, capture or inference. Geometry and protected ink stay fixed.
- The screen-reader amendment in decision 0004 separates recognized text from
  visual-fit eligibility. Confident ordinary ASCII numbers follow the pinned
  token policy and are readable by default; uncertain/ambiguous recognition
  still requires review. ORP3 versions this policy separately from the GPU ABI.

Generated fixtures test recovered paper/ink RGB, curved recognition and bounded
source reprojection, dense source-ink fitting, transparent canvas, four-corner
projection, contrast/high contrast and pinned risky-token behavior. The first
integrated desktop test timed out; these fixtures do not accept actual desktop
coordinates, assistive technology or general curved-page quality. Evidence and
failed runs are listed in [implementation status](implementation-status.md).

## Static local-include closure

The table below was regenerated from the pinned checkout on 2026-10-28 using
Python `Path.read_bytes()/splitlines()` and a recursive scan of quoted
`#include` directives, resolving current-file directory, repository `include/`,
then repository root. Conditional branches are included conservatively; system
angle-bracket dependencies are not a complete SDK/library manifest. Roots:
`uct_kernels.cu`, `uct_device_analysis.hpp`, `uct_analysis_pool.cpp`,
`uct_tensorrt.cpp`, Paddle/processing/ORT/Windows-OCR, color policy, installation/
preparation, trace, and `uct_device_image.hpp` (full paths in the table).

“Qt lines” counts lines matching Qt include prefixes or QString/QImage/
QByteArray/QDir/QFile names, not total Qt API usage. These are exact counts for
this scan, not an effort estimate. No table row authorizes wholesale import.

| Pinned OkuFlow path | Lines | Qt lines | Disposition |
| --- | ---: | ---: | --- |
| `include/okuflow/common/async_cleanup.hpp` | 79 | 0 | Extract bounded cleanup/lifetime contract into Qt-free runtime |
| `include/okuflow/common/immutable_corroboration.hpp` | 70 | 0 | Retain needed OCR/model/cache contract; port Qt dependencies and exclude unused camera paths |
| `include/okuflow/common/retained_cleanup.hpp` | 39 | 0 | Retain needed OCR/model/cache contract; port Qt dependencies and exclude unused camera paths |
| `include/okuflow/common/uct_device_image.hpp` | 102 | 10 | Replace pitched sampling/ownership with typed captured-surface views; retain verified algorithms |
| `include/okuflow/common/uct_formula.hpp` | 52 | 11 | Remove implementation; replace camera geometry with versioned OkuRead ABI |
| `include/okuflow/common/uct_formula_artifact.hpp` | 29 | 7 | Remove implementation; replace camera geometry with versioned OkuRead ABI |
| `include/okuflow/common/uct_formula_settings.hpp` | 14 | 3 | Remove implementation; replace camera geometry with versioned OkuRead ABI |
| `include/okuflow/common/uct_ink_outline.hpp` | 348 | 8 | Remove implementation; replace camera geometry with versioned OkuRead ABI |
| `include/okuflow/common/uct_ink_outline_core.hpp` | 192 | 0 | Remove implementation; replace camera geometry with versioned OkuRead ABI |
| `include/okuflow/common/uct_ink_outline_types.hpp` | 76 | 5 | Remove implementation; replace camera geometry with versioned OkuRead ABI |
| `include/okuflow/common/uct_model_installation.hpp` | 53 | 15 | Retain needed OCR/model/cache contract; port Qt dependencies and exclude unused camera paths |
| `include/okuflow/common/uct_model_pins.hpp` | 25 | 0 | Retain needed OCR/model/cache contract; port Qt dependencies and exclude unused camera paths |
| `include/okuflow/common/uct_model_preparation.hpp` | 15 | 2 | Retain needed OCR/model/cache contract; port Qt dependencies and exclude unused camera paths |
| `include/okuflow/common/uct_model_settings.hpp` | 34 | 3 | Retain needed OCR/model/cache contract; port Qt dependencies and exclude unused camera paths |
| `include/okuflow/common/uct_paddle.hpp` | 157 | 19 | Retain needed OCR/model/cache contract; port Qt dependencies and exclude unused camera paths |
| `include/okuflow/common/uct_ribbon.hpp` | 165 | 0 | Original exclusion superseded: selected exact model-free geometry retained for owner-requested prototype, with a versioned OkuRead ABI |
| `include/okuflow/common/uct_timing_trace.hpp` | 115 | 0 | Extract opt-in numeric instrumentation; profile header is not shape definitions |
| `include/okuflow/common/uct_windows_ocr.hpp` | 63 | 0 | Retain needed OCR/model/cache contract; port Qt dependencies and exclude unused camera paths |
| `include/okuflow/common/ultra_clear_text.hpp` | 1057 | 36 | Extract required scalar/POD helpers only; replace camera scheduler/state |
| `include/okuflow/common/view_transform.hpp` | 107 | 0 | Retain needed OCR/model/cache contract; port Qt dependencies and exclude unused camera paths |
| `include/okuflow/cuda/uct_analysis_pool.hpp` | 124 | 0 | Replace pitched sampling/ownership with typed captured-surface views; retain verified algorithms |
| `include/okuflow/cuda/uct_kernels.hpp` | 124 | 0 | Replace pitched sampling/ownership with typed captured-surface views; retain verified algorithms |
| `src/common/uct_bf16_detector.hpp` | 48 | 7 | Retain needed OCR/model/cache contract; port Qt dependencies and exclude unused camera paths |
| `src/common/uct_bf16_runtime.hpp` | 17 | 3 | Retain needed OCR/model/cache contract; port Qt dependencies and exclude unused camera paths |
| `src/common/uct_color_policy.hpp` | 98 | 0 | Retain needed OCR/model/cache contract; port Qt dependencies and exclude unused camera paths |
| `src/common/uct_download_catalog.hpp` | 184 | 0 | Retain needed OCR/model/cache contract; port Qt dependencies and exclude unused camera paths |
| `src/common/uct_engine_cache.hpp` | 40 | 5 | Retain needed OCR/model/cache contract; port Qt dependencies and exclude unused camera paths |
| `src/common/uct_formula_catalog.hpp` | 3419 | 11 | Remove implementation; replace camera geometry with versioned OkuRead ABI |
| `src/common/uct_formula_input_policy.hpp` | 29 | 0 | Remove implementation; replace camera geometry with versioned OkuRead ABI |
| `src/common/uct_formula_internal.hpp` | 32 | 12 | Remove implementation; replace camera geometry with versioned OkuRead ABI |
| `src/common/uct_formula_tensorrt.hpp` | 378 | 28 | Remove implementation; replace camera geometry with versioned OkuRead ABI |
| `src/common/uct_frozen_upload.hpp` | 61 | 0 | Retain needed OCR/model/cache contract; port Qt dependencies and exclude unused camera paths |
| `src/common/uct_model_installation.cpp` | 333 | 61 | Retain needed OCR/model/cache contract; port Qt dependencies and exclude unused camera paths |
| `src/common/uct_model_installation_internal.hpp` | 11 | 2 | Retain needed OCR/model/cache contract; port Qt dependencies and exclude unused camera paths |
| `src/common/uct_model_preparation.cpp` | 56 | 5 | Retain needed OCR/model/cache contract; port Qt dependencies and exclude unused camera paths |
| `src/common/uct_native_precision.hpp` | 120 | 5 | Retain needed OCR/model/cache contract; port Qt dependencies and exclude unused camera paths |
| `src/common/uct_onnx_cpu.cpp` | 96 | 7 | Retain needed OCR/model/cache contract; port Qt dependencies and exclude unused camera paths |
| `src/common/uct_paddle.cpp` | 453 | 17 | Retain needed OCR/model/cache contract; port Qt dependencies and exclude unused camera paths |
| `src/common/uct_paddle_processing.cpp` | 870 | 36 | Retain needed OCR/model/cache contract; port Qt dependencies and exclude unused camera paths |
| `src/common/uct_precision_artifacts.hpp` | 310 | 42 | Extract production identity/completion/failure policy; exclude legacy/candidate selection |
| `src/common/uct_precision_experiment.hpp` | 65 | 10 | Extract production identity/completion/failure policy; exclude legacy/candidate selection |
| `src/common/uct_public_bf16.hpp` | 264 | 46 | Extract production identity/completion/failure policy; exclude legacy/candidate selection |
| `src/common/uct_public_bf16_runtime.hpp` | 573 | 78 | Extract production identity/completion/failure policy; exclude legacy/candidate selection |
| `src/common/uct_recognition_groups.hpp` | 40 | 0 | Retain needed OCR/model/cache contract; port Qt dependencies and exclude unused camera paths |
| `src/common/uct_recognizer_width.hpp` | 54 | 0 | Retain needed OCR/model/cache contract; port Qt dependencies and exclude unused camera paths |
| `src/common/uct_runtime_paths.hpp` | 30 | 18 | Retain needed OCR/model/cache contract; port Qt dependencies and exclude unused camera paths |
| `src/common/uct_runtime_precision.hpp` | 222 | 49 | Extract production identity/completion/failure policy; exclude legacy/candidate selection |
| `src/common/uct_surface_geometry.hpp` | 341 | 0 | Retain needed OCR/model/cache contract; port Qt dependencies and exclude unused camera paths |
| `src/common/uct_tensorrt.cpp` | 2092 | 136 | Retain needed OCR/model/cache contract; port Qt dependencies and exclude unused camera paths |
| `src/common/uct_tensorrt_failures.hpp` | 38 | 0 | Retain needed OCR/model/cache contract; port Qt dependencies and exclude unused camera paths |
| `src/common/uct_tensorrt_identity.hpp` | 78 | 19 | Retain needed OCR/model/cache contract; port Qt dependencies and exclude unused camera paths |
| `src/common/uct_tensorrt_profile.hpp` | 242 | 9 | Extract opt-in numeric instrumentation; profile header is not shape definitions |
| `src/common/uct_timing_trace.cpp` | 262 | 0 | Extract opt-in numeric instrumentation; profile header is not shape definitions |
| `src/common/uct_windows_ocr.cpp` | 187 | 0 | Retain needed OCR/model/cache contract; port Qt dependencies and exclude unused camera paths |
| `src/cuda/uct_analysis_pool.cpp` | 512 | 16 | Replace pitched sampling/ownership with typed captured-surface views; retain verified algorithms |
| `src/cuda/uct_device_analysis.hpp` | 1017 | 5 | Replace pitched sampling/ownership with typed captured-surface views; retain verified algorithms |
| `src/cuda/uct_formula_kernels.cuh` | 70 | 0 | Remove implementation; replace camera geometry with versioned OkuRead ABI |
| `src/cuda/uct_ink_outline_kernels.cuh` | 132 | 0 | Remove implementation; replace camera geometry with versioned OkuRead ABI |
| `src/cuda/uct_kernels.cu` | 703 | 0 | Replace pitched sampling/ownership with typed captured-surface views; retain verified algorithms |
| `src/cuda/uct_validation_kernels.cuh` | 1188 | 0 | Replace pitched sampling/ownership with typed captured-surface views; retain verified algorithms |

Unresolved quoted includes in this static scan: none.


## Data, tooling and reference-only sources

- `scripts/uct/pins.json`, `download-models.json`, `distribution.json` and
  model cards/dictionaries: retain catalog/graph/runtime/hash and licensing
  provenance. Retain `bf16-models.json`/`precision_models.py` as recipe evidence,
  not alternate unreviewed activation. Adapt explicit installation from
  `scripts/prepare_uct_runtime.ps1` to private OkuRead caches.
- `sandbox/mf_dxva_minimal/interop_stress.cpp` and `src/cuda/cuda_interop.cpp`:
  reference for size/handle/fence/lifetime. GPU copies are now permitted, but
  this upstream video path is not proof of actual WGC capture ownership/cost.
- `src/ui/ultra_clear_text_overlay.cpp`: selected layout/color/reprojection
  algorithms now ported to the experimental Qt renderer; production DirectWrite
  remains a separate plan decision. `docs/uct_screen_text_accessibility.md` informs
  language/semantic modeling, not acceptance of native whole-screen UIA.
- `docs/uct_worker_pilots_2026_10_23.md`: historical separate campaigns, with
  medium FP32 detectors and recognizer-precision variants. Do not merge into
  a both-role BF16 budget or a cross-campaign ranking; core §7.1 corrects scope.
- `docs/uct_bf16_app_runtime_2026_10_23.md`, `uct_gpu_batching.md`,
  `uct_recognizer_width.md`, `uct_tensorrt_cache_policy.md`, `uct_timing_trace.md`
  and `agents.md` precision policy remain pinned background reading.

P2.1 must regenerate the full manifest from actual selected source bytes and
verify standalone compile/link, public ABI, model/failure matrix, atomic cache
races and plan/input-pinned parity before declaring the import accepted.

Local policy divergence, 2026-11-03: `src/prototype/text_policy.hpp`, originally
extracted from `src/common/ultra_clear_text.cpp` at `c0e33a22`, now accepts ordinary
non-connector Unicode punctuation, currency symbols, full-width decimal digits,
nine Japanese spelling marks, five common printed symbols and scalar-classified
supplementary letters. Backslash retains its file-token gate. CTC word decoding
also recognizes the pinned dictionary's U+3000 whitespace boundary. These changes
prevent an ordinary printed character from suppressing its confident neighbours.
The pristine excerpts and upstream
commit are unchanged; this is not a new import. The native classification table
was regenerated from the updated Qt oracle. See
[decision 0010](decisions/0010-readable-punctuation.md) for scope and guards.

Reference-only comparison, 2026-11-05: the current shadow region planner was
read at OkuFlow `origin/main` `8bc2c4a1144129fbd1325ab37f22cc1aada9b8c6`, paths
`include/okuflow/common/uct_region_planner.hpp`, `src/common/uct_region_planner.cpp`
and `docs/uct_region_planner.md`. No code was imported. Native retained Auto
publication uses distinct spatial occurrences, bounded ownership and fresh
result authority; it does not use the shadow plan to skip OCR or publish
unobserved text. See [decision 0014](decisions/0014-retained-auto-overlay.md).

Local identifier correction, 2026-11-07: the imported token-risk policy now
accepts literal ASCII underscores, including identifiers without a file
extension. No subscript layout is inferred. Backslash and other connector
restrictions are unchanged. The native table is regenerated from the Qt
oracle. Internal tile clipping also supplies provenance for removing a
confirmed one/two-character duplicate of an independently recognized complete
word before source export. This is OkuRead-specific whole-screen tiling work,
not a new upstream import. See [decision 0016](decisions/0016-identifiers-and-tile-fragments.md).

Local continuation correction, 2026-11-06: whole-screen tile merging in
`src/prototype/pipeline.cpp` now tests flat seam continuations using the wider
observation's baseline through `src/prototype/detection_merge.hpp`. A short
edge fragment's moment angle must not reject the rest of a heading. This is
an OkuRead-specific tiling correction; recognition confidence, token policy,
model files, and pristine upstream excerpts remain unchanged. No new upstream
code was imported. Numeric regression geometry covers both arrival orders and
negative controls for other rows, non-edge and unsupported curved hypotheses.

Local follow-up, 2026-11-07: a genuine continuation's union re-expresses the
short fragment's centre and own extents in the wider observation's frame.
Projecting its provisional tilted corners had inflated the recognition band
and degraded a neighbouring word's fit. The standalone stylized-line retry
keeps its original union. Interior overlapping detections also retain their
corner-preserving union. Re-framing applies only to an edge-clipped fragment
at most two line heights wide beside an observation at least four times wider;
the two baseline tests must disagree about continuation. Comparable halves and
already-agreeing observations retain their measured corners. Caption pixel regressions
guard that distinction. The wider-baseline continuation test has the same
short-fragment scope; ordinary joins keep their prior decisions and crop
identity. No upstream code, model or confidence policy changed.

The corrected-frame marker is local to one detector collection pass and follows
later continuations of that line. This keeps a third tile from re-inflating the
corrected band. An independent complete detection replaces it normally. No OCR
observation or marker survives into a subsequent screen read.


Local latency experiments, 2026-11-12 (private flags, off by default): the
existing generator still verifies the same pristine CUDA sources at
`c0e33a22bcdd9e711a114d3c155134b36242534d`. Cooperative box scoring retains
the original per-component raster-order float fold; four-bin ribbon merging
retains the original per-bin thread-order double fold. These transforms and
the scratch clock-load kernel are local code, with no new upstream imports.
The full-resolution gradient gate, bounded detector-probability worklists and
private padded-ROI study are also local transforms. No probability map or
source image is read back for these gates; only bounded region metadata is.
The Tiny/Small model experiments use the already imported model pins and
include both model and configuration digests in the engine recipe. Medium
remains the control for these experiments. Decision 0020 supersedes this
experimental default with the four-model route. No files were imported from
the Y: OkuFlow checkout.


Phase 3 installer pin import (2026-11-13): optional ONNX/YAML revisions, sizes
and SHA-256 values in `installer/setup_manifest.hpp` match the retained upstream
`origin/main` pin receipt from commit `8bc2c4a1144129fbd1325ab37f22cc1aada9b8c6`,
path `scripts/uct/pins.json`. The imported snapshot is
`third_party/okuflow/scripts/uct/pins.json`; the phase-3 receipt is
`Z:/Projects/OkuRead/local-work-data/evidence/release-phase3-20261113/upstream-pins.json`.
No model binaries are imported into source or payload.

A live read of OkuFlow `main` also agrees: `scripts/uct/pins.json` blob
`197d8deebfc7b3e85ccefd96d3ae0e5788f50028`, retained in the same evidence
directory as `live-upstream-main-pins.json`. All four optional sizes and
SHA-256 values agree with phase 2 and the installer manifest.

## Windows updates (2026-12-25)

Reviewed OkuFlow main at `b5b944e5cf8cdc46c6247428390a111faea1bccd`,
`src/app/app_update.cpp` and `src/launcher/update_helper.cpp`, for
installer detection, WinGet invocation and numeric version comparison.
OkuRead uses its own native controls and MSI restart path (decision 0032).
No source was imported.
