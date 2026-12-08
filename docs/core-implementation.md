# OkuRead core implementation design

> Current prototype UI, 2026-10-31: the normal app uses the owner-readable native
> Windows overlay and controls. The former Qt Widgets shell is excluded from
> the build. Capture/OCR/core components remain; offscreen Qt Core/Gui helpers
> handle metadata/geometry. Earlier UI architecture in this
> design is historical where it conflicts with that implemented path.

Status: revision 3, 2026-10-28, reconciled against the independent Sol and
Muse revision-2 reviews. This is an implementation specification with open
Phase 0 qualification gates, not a claim that those gates passed.
The 2026-10-29 [GPU-resident handoff clarification](decisions/0002-gpu-resident-handoff.md)
supersedes this revision's original direct-only capture requirement. Preliminary manual overlay-probe observations
do not close the production acceptance gates. Evidence tags used throughout:

- **[DOC]** official documentation (source listed in §17).
- **[OKF]** implemented and/or measured in OkuFlow at `origin/main` `c0e33a22`.
- **[OBS]** third-party observation (forums, community research).
- **[HYP]** hypothesis that a Phase 0 spike must confirm (spike IDs S1–S12 refer
  to the Phase 0 feasibility spikes).

Owner decisions that shape this revision (2026-10-28):

1. **OCR covers the whole screen**, never just the magnified area.
2. **OkuRead takes no information from Windows Magnifier**: no Magnification
   API calls, no Magnifier settings or windows, no inferred zoom or position.
   It must simply work while Magnifier runs.
3. **Every aspect ratio and resolution is supported** (4:3 to 32:9 and wider,
   portrait included).
4. **GPU-resident capture-to-CUDA (clarified 2026-10-29):** no CPU image round
   trip. A measured GPU-to-GPU copy into an owned allocation is allowed.
   Direct captured-allocation access is an optional candidate. Actual handoff
   correctness, lifetime and cost remain Phase 0 gates.
5. **One-shot by default:** Ctrl+Alt+G opens the overlay and captures one
   whole-screen OCR request; ongoing refresh is an explicit movable switch.
6. **Close overlay, keep the app:** X stops capture/OCR and closes the UI,
   while the tray process remains available. Resident GPU models are a
   configurable low-latency policy, not ongoing inference.
7. **Prototype rendering amendment (2026-10-29):** the owner requested
   OkuFlow's source-background colors, reprojection fixes and curved-page
   geometry. The selected pinned ribbon/color/ink/layout port supersedes the
   original exclusion of curved/ribbon code below. Its scope and differences
   are recorded in [decision 0003](decisions/0003-one-shot-prototype.md) and
   [the reuse map](okuflow-reuse.md); this does not accept the remaining gates.
8. **Game/screen-reader amendment (2026-10-29):** a labelled one-shot document
   survives ordinary foreground changes and background animation. Confident
   OCR remains screen-reader eligible when visual placement is refused.
   Capture-boundary privacy replaces focus-triggered one-shot cancellation in
   the experimental path. [Decision 0004](decisions/0004-stable-screen-reader-snapshot.md)
   defines this scope; live-mode privacy/revocation gates remain separate.

## 1. What OkuRead does

OkuRead is a tray-resident Windows OCR overlay for desktop apps and games.
**Ctrl+Alt+G** opens a Game Bar-style overlay and requests one whole-screen OCR
pass over every enabled monitor. Every admitted detected line is redrawn in
desktop coordinates. The text layer passes clicks, scrolling and normal game
input through. A small movable control strip contains **Refresh**, a
**Continuous refresh** switch (off initially), and **Close overlay (X)**.
Only those controls receive pointer input; equivalent keyboard/UIA actions
remain available without a mouse.

One request may contain many detector tiles and recognition chunks; it is not
one inference call. Once the pass completes, the default mode stops capture,
analysis and inference and retains a clearly identified snapshot overlay.
Text can therefore become outdated if the underlying app changes: automatic
tracking belongs to Continuous refresh, not a hidden background loop. Manual
Refresh or Ctrl+Alt+G while open requests a fresh OCR pass. It preserves the
current Continuous refresh switch setting and never closes the overlay.
Enabling the switch
starts change-driven continuous capture/OCR. Disabling it cancels future work,
safely drains an already-submitted GPU chunk, and keeps the last completed
snapshot. X hides all overlay/control windows immediately, revokes pending
publication/speech and stops work; it never quits the background application.

OCR uses an unmagnified whole-monitor source selected through S1 and a
GPU-resident CUDA handoff qualified in S11. It takes no information from Windows
Magnifier; aligned windows are enlarged along with their underlying desktop
content. Sharpness, UIA reading, input pass-through and capture exclusion are
separate acceptance gates, not promises proved by the current label probe.

Optional **Keep models ready** retains selected engine/context/weights on the
GPU for later requests. It is enabled as a provisional low-latency default only
when initialization succeeds within the measured VRAM budget; users can disable
it or select an idle unload policy. Resident does not mean executing. Report
model-not-ready/cold preparation separately from capture-to-OCR latency.

```text
Tray idle (optional resident models; no capture/inference)
    Ctrl+Alt+G -> one whole-monitor capture -> GPU-resident CUDA image view
              -> tiled/chunked OCR -> snapshot text + movable controls + UIA
                                          |
                      Continuous refresh ON -> capture/change-driven OCR
                      Continuous refresh OFF -> snapshot, no capture/OCR
                      X -> cancel/revoke/hide -> tray idle, app stays running
```

## 2. Goals, non-goals, quality bar

### Goals

- **G1 Readable text.** Replace small, stylized, low-contrast or blurred
  text with crisp glyphs in a hyperlegible font and a high-contrast style,
  aligned with the original.
- **G2 Works with Magnifier, never talks to it.** OCR uses the
  pre-magnification desktop frame. The overlay lives in desktop coordinates,
  so Magnifier enlarges it along with the content and alignment holds at every
  zoom and pan. OkuRead makes no Magnification API calls, reads no Magnifier
  settings, inspects no Magnifier windows and infers no zoom or position.
- **G3 Game-safe performance.** Run beside GPU-bound games with bounded,
  measured impact. No injection, hooks into games, memory reads or synthetic
  input.
- **G4 UI Automation.** OCR text is a first-class UIA text source: tree,
  TextPattern, bounding rectangles, change events and opt-in announcements.
- **G5 Honest mode and validity.** Continuous mode revokes unverified text.
  One-shot mode deliberately retains a labelled capture snapshot without
  background tracking; it never calls that snapshot verified live content.
  Uncertain OCR, privacy violations and invalid authority remain fail-closed
  in either mode. Display/topology changes invalidate snapshot geometry.
- **G6 Local and private.** All processing on the device; nothing persisted
  by default.
- **G7 Whole screen, any shape.** OCR covers the entire screen of every
  enabled monitor, whatever its resolution, aspect ratio (4:3, 5:4, 16:10,
  16:9, 21:9, 32:9, spanned surround displays) or orientation (landscape or
  portrait). Nothing assumes a fixed aspect anywhere (§7.3, §8.5).

### Non-goals for the first complete version

- True exclusive-fullscreen games (Windows Magnifier cannot magnify those
  either).
- Special handling of Magnifier lens or docked mode. OkuRead behaves the same
  in every mode. S2 records how each mode shows the overlay, and the docs say
  what users can expect.
- Hybrid-graphics laptops where the display hangs off another GPU (best
  effort via WGC).
- Non-NVIDIA GPUs (Windows OCR fallback only), handwriting, translation.

### Users and scenarios

| ID | Scenario | What success looks like |
| --- | --- | --- |
| U1 | Game menu/dialogue with Magnifier | Ctrl+Alt+G reads the whole screen once; the user reads the snapshot or enables continuous tracking for changing dialogue |
| U2 | Desktop apps with inaccessible screen text | One-shot leaves no capture/analysis/OCR loop after completion; continuous mode reuses verified unchanged content |
| U3 | Screen-reader user in a game | New dialogue lines announced (opt-in); on-demand "read text under pointer"; full reading mode; every line on screen reachable |
| U4 | No magnifier, text simply too small | "Enlarge" style draws larger text in place, with plates |
| U5 | Ultrawide (21:9, 32:9), 4:3 or portrait monitor; game letterboxed or pillarboxed | Same behaviour; bars skipped; panels placed where the user is working |

## 3. Platform facts and open questions

| Topic | What we rely on | Level |
| --- | --- | --- |
| Desktop Duplication (DDA) | GPU-resident desktop frames per output, with dirty rects, move rects and separate pointer shape/position; pull model via `AcquireNextFrame` | [DOC] |
| DDA and Magnifier | Earlier assumptions are superseded: the local report suggests magnified output, but has no positive stable geometric proof for DDA | [OBS] local research; S1 still open |
| Windows.Graphics.Capture (WGC) | Monitor and window capture into a D3D11 frame pool; cursor capture can be disabled; border can be removed on Windows 11 after an access request; dirty regions and min update interval on newer Windows 11 builds | [DOC] (exact build gates verified in P1) |
| WGC monitor capture and Magnifier | Local marker observed at unmagnified desktop coordinates; preferred prototype source, subject to full S1 qualification | Local research; not a universal OS guarantee |
| WGC border | Border removal requires the relevant API, package capability and consent; another session may still require a border | [DOC] [IsBorderRequired](https://learn.microsoft.com/en-us/uwp/api/windows.graphics.capture.graphicscapturesession.isborderrequired); identity tested in Phase 0 |
| DDA on rotated outputs | `DXGI_OUTDUPL_DESC::Rotation` reports output rotation; the frame may need rotating into desktop orientation | [DOC] (handling verified in P1.5) |
| `SetWindowDisplayAffinity(WDA_EXCLUDEFROMCAPTURE)` | Window stays on the monitor and is omitted by supported capture paths; Windows 10 2004+ | [DOC]; owner confirms probe visibility, enlargement and expected panning while their screenshot omits it; exact mode/zoom unknown, per-mode and production WGC checks remain S2/S4 |
| Topmost click-through window over games | Visible over windowed, borderless and fullscreen-optimized (flip-model) games; not over true exclusive fullscreen | [DOC]/[OBS] → S5 |
| Overlay sharpness under magnification | Whether DWM samples a supersampled overlay surface (detail factor `k`, §8.2) through the combined transform, keeping glyphs sharper than a 1× layer | [HYP] S3 |
| Game Bar overlay technique | Research delivered; shell-hosted Game Bar properties are not conferred on an ordinary Win32 app | Local research; S5/S6 remain open |
| Covering overlay and game presentation | A window over a game can move it from independent flip to composed flip; capture and magnification can independently affect presentation | [DOC]/[HYP] S6 |

## 4. Process architecture

One unelevated per-monitor-V2-aware application, `oku_read.exe`; no service,
driver, game injection or privileged band calls. Qt 6 Widgets is the working
panel-framework default (D2), chosen before foundation work; the OCR engine
and raw providers remain Qt-free. The shell initializes COM STA and owns
`QApplication`. A framework change reopens this thread/hosting decision.

| Thread | Owns | Wakes on |
| --- | --- | --- |
| Shell, normal STA | tray, hotkeys, Qt panels, settings, session/display model, spoken status | window/Qt messages, display and health events |
| Attention, normal | filtered WinEvent hints, pointer/focus coordinate confidence, generic window-layout snapshot | coalesced events and low-rate sampling |
| Privacy query worker, bounded to one outstanding call | foreign UIA queries; never a critical-thread dependency | focus-policy request; timeout handled by scene independently |
| Capture, one per enabled output | WGC item/pool or qualified DDA, D3D11 immediate context, direct capture-image leases and frame sequencing | callback handoff/acquisition, stop, health timer |
| Analysis/transfer, normal | CUDA streams, surface-reading kernels, K1–K4 and completion joins, GPU completion receipts | bounded frame/verification leases |
| Scene/scheduler, normal single writer | work ledger, admission/revocation, cache metadata, privacy masks, reading order, authority and snapshots | analysis/result events, capture invalidation, attention, P0, independent health/expiry timer |
| OCR worker, below normal CPU | TensorRT/ORT contexts, resumable inference continuation and preparation state | admitted chunk, cancellation; event-driven result delivery |
| Presenter, normal | visual HWNDs, private D3D11/D2D/DComp device, raster allocations and commit order | newest authorized revision, hide request, compositor clock |
| UIA host STA + bounded MTA event worker | independent HWND roots, notification queue, provider lifetime | messages/events; agile providers serve concurrent client calls |

The scene prioritizes invalidation and privacy messages ahead of grouping or
job packing. Initial CPU target: p95 mutation tick <= 1 ms at 1,000 lines;
long grouping work is sliced and cannot delay a clear. No foreign COM call,
GPU wait, provider traversal or heavy-object destruction holds the scene gate.

Devices share an adapter, not an immediate context. Capture callbacks from
`CreateFreeThreaded` execute on the pool's thread: hand off bounded frames to
the capture owner, dispose replaced frames, and serialize all context calls.
The presenter has a separate device and no capture-resource dependency.

Match monitor DXGI adapter LUID/node to CUDA LUID and call `cudaSetDevice` on
every CUDA-using thread. Initialize blocking scheduling before creating the
primary context; audit all completion events for blocking-sync flags. One
adapter has a shared OCR budget; a second NVIDIA adapter requires a separate
worker/context/budget and S11 qualification. WGC does not by itself make a
foreign-adapter texture CUDA-importable. Hybrid/cross-adapter monitors are
explicitly unavailable until a transfer path is qualified, never silently
treated as covered. Clone paths sharing an output are captured once.

Attention callbacks only enqueue latest hints: `WINEVENT_OUTOFCONTEXT |
WINEVENT_SKIPOWNPROCESS`, narrow event ranges, caret-only location changes
(`OBJID_CARET`), no COM in callbacks. Query generic layout outside callbacks
at bounded cadence. A stalled query disables the hint, not capture. Passive
state tracking never targets Magnifier windows/processes (§6.1).

Shutdown closes admission first, increments authority, empties publications,
disables callbacks, then joins known GPU completion and disconnects providers.
A watchdog can announce a worker stall while the shell is alive. A native
process crash cannot promise speech from that process; Windows removes its
windows and a user relaunch is required. No automatic crash/restart loop.

## 5. Capture

### 5.1 API choice and platform qualification

**WGC monitor capture is the preferred prototype source**, because the local
Game Bar probe observed unmagnified marker
pixels. S1 must positively qualify scale, position, whole-monitor coverage
and freshness across owner-labelled conditions before shipping. DDA is an
optional backend only for configurations where the same contract is proved.
Selection is explicit/configured; never detect Magnifier or switch from an
inferred zoom. If no whole-monitor source qualifies, disable aligned OCR on
that monitor and explain why. Capturing individual windows is not a fallback:
occlusion, transparency and timestamps do not reconstruct the visible desktop.

WGC requires `IsSupported`, `CreateForMonitor`, supported formats and a bounded
free-threaded frame pool, `ContentSize`/resize handling, cursor policy and
item `Closed` handling. API/property presence is tested at runtime. Borderless
consent and `graphicsCaptureWithoutBorder` package identity are an early
Phase 0 experiment (sparse identity or MSIX), not deferred to packaging.
Do not install identity or request consent without owner authorization.
Denied/unavailable consent keeps a visible border with an announced status,
or the user pauses capture; never select an unqualified DDA just to hide it.
A successful setter is not proof that the border disappeared. Another
application's border requirement can win. Windows 10 best effort allows a
border and reduced features; unsupported capabilities are reported honestly.

### 5.2 GPU-resident frame representation and lifetime

The owner requires **no CPU image round trip**. The 2026-10-29 clarification
permits a GPU-to-GPU copy into an application-owned allocation. S11 compares
that explicit path with optional direct access. Log every handoff copy and
its bytes, synchronization, GPU duration, allocation and VRAM. A copied path is
GPU-resident, not zero GPU copies. Windows' compositor/capture internals are
outside this application boundary; API-level absence of copies cannot establish
driver-internal behavior.

For a copied path, documented D3D11 commands copy the held capture texture into
an owned compatible texture. A GPU-copy completion receipt permits returning
the OS frame. CUDA subsequently maps the separate owned allocation; its closed
reader set, joined completions and completed unmap permit owned-buffer reuse.
The OS-frame and owned-buffer lifetimes are distinct:

```text
OS frame: Acquired -> CopyQueued -> CopyComplete -> ReturnFrame
Owned image: CopyDestination -> CopyComplete -> CUDA ReadersOpen/Closed
           -> JoinPending -> UnmappedAndComplete -> ReuseOrRelease
any uncertain completion -> QuarantinedEpoch, never timeout-based reuse
```

Begin with one owned image per active monitor; any double buffering/overlap
requires an explicit bounded pool and measured VRAM/coverage benefit. An owned
destination cannot be copied over while CUDA reads it. One-shot completion
releases image resources and capture; optional resident models remain separate.
Asynchronous copies may overlap independent work, while same-frame OCR waits
for its own copy. CPU wait time, cold preparation and GPU copy time are separate
measurements. The owner's roughly-1-ms question is not an accepted latency ceiling.

CUDA imports of D3D textures produce arrays/surface or texture views, not the
pitched pointers expected by the existing OkuFlow kernels. **Port sampling
kernels to a typed `DeviceImageView` that reads the selected GPU surface.**
Normalize/rectify combine crop, channel handling, rotation and HDR mapping while
writing required model tensors. Tensor/activation outputs and compact metadata
are real computations, accounted separately from any explicit handoff copy.
K1/K2/K3/K4 and color reads use the same versioned virtual canonical sampler.
Small bounded validation references may be retained for continuous comparison;
their device writes are itemized separately from capture handoff.

S11 evaluates the actual WGC-provided texture, not just an app-created resource.
The direct-access candidate additionally requires:

1. Obtain `ID3D11Texture2D` via the captured surface's documented interop.
   Inspect descriptor, format, adapter LUID/node, available share handles and
   pool lifetime. Try supported D3D11 graphics registration/map on that actual
   resource, or external-resource import when the allocation exposes sufficient
   sharing metadata. A D3D12 bridge may provide allocation size/identity **without
   copying pixels**, but opening an arbitrary WGC texture is not assumed to work.
2. For external memory, require correct allocation size, dedicated import,
   format/extent/mip flags, NT-handle ownership and a proved producer-ready
   synchronization contract. For graphics interop, use the documented map/unmap
   contract on the matching device and measure its stalls. Failure is reported;
   no undocumented pointer extraction or game hooking is allowed.
3. Register once only if an API-supported reusable allocation lifetime can be
   proved. WGC forbids retaining its surface after returning the frame to the
   pool; a COM reference does not override that rule. Initially keep registration
   scoped to a held frame and measure that cost. Reuse requires a separately
   supported lifetime contract; do not cache stale frame-pool resource pointers.
4. A `CapturedSurfaceLease` retains the OS frame, texture, CUDA mapping and
   synchronization closure until **all** readers finish. State machine:

```text
Acquired -> Mapping/Ready -> ReadersOpen -> ReadersClosed
         -> JoinPending -> UnmappedAndComplete -> ReturnFrame
any uncertain GPU completion -> QuarantinedEpoch (never ReturnFrame by timeout)
```

Every reader waits on producer readiness and registers its stream before the
reader set closes. Record completion on every reader stream, wait on all of
them in one join stream, unmap/release CUDA access there and verify completion
before closing a directly read WGC frame or releasing a directly read DDA
acquisition. For a copied path, the OS frame was returned after copy completion;
these reader receipts instead protect reuse of the owned image. CPU refcounts,
cancellation and a later higher fence value are not completion receipts.
Pending replacement releases only unused reservations; an in-flight chunk still
drains. Unknown completion quarantines the entire resource/device epoch.

Bound held frames and outstanding work (initial continuous pool capacity 3,
at most one OCR chunk in flight); never assume three buffers guarantee progress.
One-shot holds its chosen GPU image per monitor through the complete tiled pass,
then unmaps/releases it and closes capture entirely. The OS frame may already
have been returned after a proved GPU copy. Continuous readers release promptly;
if safe direct holding stalls the source, S11 must quantify it. A lease-pressure
drop retains work obligations and invalidates affected live publications.

`DeviceImageView` carries surface/texture handles, dimensions, source format,
orientation/virtual canonical recipe, readiness and coverage, plus monitor,
capture epoch, monotonic source sequence and policy/job authority. A pitched
CPU-fixture/backend image is an explicitly different variant, never presented
as proof of production OS capture. No full-frame GPU image is downloaded.

For DDA, accumulate all dirty and move source/destination invalidations since
each analysis baseline, including dropped acquisitions; unknown metadata forces
full rehash. Finite acquisition waits and a guard ensure exactly one release.
Unlike a copied pipeline, a direct DDA lease necessarily delays `ReleaseFrame`
until CUDA readers complete: measure that tradeoff, never conceal it. DDA can
include a composited pointer; pointer-obscured references cannot prove equality.
WGC cursor suppression/format features are presence-checked. Continuous mode
with unavailable dirty metadata conservatively considers the full frame changed.

**Hard gate:** qualify a supported whole-monitor source and safe GPU-resident
handoff on actual OS frames. A measured GPU copy is now permitted; a CPU image
round trip does not satisfy this requirement. Direct-import failure alone no
longer blocks the copied candidate. Source correctness, ownership, resource
limits and real runtime acceptance remain mandatory.

### 5.3 Canonical color and HDR

All analysis, hashing, recognition and measured colors use the **same virtual
upright display-referred BGRA8 sampler** over the captured surface. It is not
a materialized full-frame BGRA8 allocation. Normalize, rectify and analysis
call the same versioned sampling/quantization helper. Read the acquired texture's format;
never derive it solely from the monitor HDR flag. Supported recipes are
BGRA8 SDR and FP16 scRGB HDR. Unsupported/ambiguous formats (including 10-bit
without declared encoding) require a qualified conversion or unavailable
status. DDA's requested-format list is not a promise of returned FP16.

The initial scRGB recipe is versioned: Windows scRGB linear unit = 80 nits;
derive white `W` nits from `DISPLAYCONFIG_SDR_WHITE_LEVEL` units (1000 =
80 nits). For linear channel `c`, set `u=max(0,80*c/W)`, apply the monotone
clip `v=min(1,u)`, then the standard sRGB transfer and nearest 8-bit rounding.
Composite alpha against a declared background if nonopaque; never hash
uninitialized bytes. A more advanced highlight knee is a new recipe requiring
tests, not an implicit OCR-only normalization change. Rotation/format changes
cannot be performed by `CopyResource`; use fused typed surface sampling.

Overlay presets are sRGB colors converted back to linear scRGB and multiplied
by `W/80` for an explicitly scRGB FP16 D2D target. SDR uses sRGB target
semantics. Recipe/white-level changes invalidate frame and cache authority.
Headless HDR patches test canonical RGB within 2 codes and overlay math
within 2% of reference linear white; real-display brightness/tone acceptance
is separate and records instrument or owner-observation limits.

### 5.4 Resolutions, aspect ratios, rotation and spans

- Nothing in capture depends on the aspect ratio. Frame size comes from the
  output description at duplication time, and any mode change re-creates the
  session in a new generation.
- **Rotated outputs** (portrait monitors): if `DXGI_OUTDUPL_DESC::Rotation`
  is not identity, direct surface sampling maps coordinates to upright desktop
  pixels and transforms dirty/move metadata; no full-frame rotation copy. WGC orientation is checked separately (P1.5).
- **Spanned displays** (NVIDIA Surround, e.g. 5760×1080 or 7680×1440) appear
  as one large output and are handled like any very wide monitor. Record
  driver-exposed bezel-hidden columns; if unavailable, document that OCR may
  include hidden pixels rather than claiming invisible-column detection.
- **Non-native modes and scaling** (e.g. 1920×1080 on a 2560×1440 panel with
  GPU scaling): capture runs at the desktop mode resolution, which is the
  coordinate space every other part of OkuRead uses.

### 5.5 Robustness

| Event | Handling |
| --- | --- |
| Access lost, resize, display sleep or item closed | Revoke epoch, clear overlay/UIA, dispose pool callbacks/frames, recreate with cancellable 50 ms–1 s backoff |
| DDA wait timeout | Backend no-change observation only with a healthy acquisition loop; not a worker heartbeat by itself (§9.3) |
| DDA duplication limit / unavailable | Switch only to an already-qualified WGC monitor path; announce failure otherwise; never stop another capture app |
| D3D device removal/TDR, CUDA fault | Revoke whole device generation; quarantine uncertain work; shell reports restart-required if safe in-process rebuild is impossible |
| Lock, secure desktop, session disconnect | Stop publication/announcements, hide text, empty current UIA content; requalify on resume |
| Protected pixels | Use explicit backend indicators such as DDA `ProtectedContentMaskedOut`; uniformly black alone is ambiguous, not proof of blocking |
| Adapter move / clone topology | Re-enumerate/deduplicate outputs; require supported adapter transfer; announce unavailable monitors |

The one-shot prototype implements own-session WTS lock/logoff/disconnect
revocation and current-session checks on explicit work requests. Resume requires
Refresh and never republishes the old document. Generated messages and native
registration pass headlessly; actual lock and secure-desktop qualification remain
open. This does not establish the complete production event/health lifecycle.

### 5.6 Never capture ourselves

All overlapping OkuRead windows request and read back capture exclusion.
Qualification also inspects actual chosen WGC pixels: source Y changes under
an opaque overlay word X, and captured/OCR content must contain Y, never X.
The owner's manual probe supports visible and
magnifiable exclusion on this setup; it does not establish that WGC test.

If exclusion fails or the source beneath a plate cannot be obtained, revoke
aligned text, stop related cache insertion, and announce the limitation. A
reading panel may remain available only with a qualified unobscured source.
Border-only verification or masking one's own pixels cannot establish what
changed underneath. An exclusion-off recording mode is deferred; it requires
a separately proved feedback-free source, not reduced confidence.

## 6. Coordinates and working with Magnifier

### 6.1 How OkuRead works with Magnifier

OkuRead treats Windows Magnifier like any other app does: it ignores it.

- It uses a whole-monitor capture backend qualified to return unmagnified
  pixels (S1); the prototype preference is WGC monitor capture.
- It draws its text layer in desktop coordinates, exactly over the source text.
- In the qualified test conditions, Magnifier enlarges OkuRead's layer together
  with the content beneath it. Alignment is correct at every zoom and pan,
  because both are transformed by the same composition step. OkuRead never
  needs to know the zoom or the position.
- Magnifier's own behaviour (following the pointer, keyboard focus, text
  cursor or Narrator) brings OkuRead's text into view the same way it does for
  any other app's text. OkuRead's UIA rectangles (§11) let Magnifier follow a
  screen reader into OCR text.

Forbidden in product code: Magnification API calls (`Mag*`), reading
`HKCU\Software\Microsoft\ScreenMagnifier`, enumerating or inspecting
Magnifier's windows or process, and estimating zoom or position from any
signal. Test harnesses may use Magnifier only as a manual test condition set
by the owner.

### 6.2 Coordinate spaces

| Space | Meaning |
| --- | --- |
| `D` | Virtual desktop, physical pixels (per-monitor-V2 aware). Origin = primary monitor top-left; can be negative. UIA bounding rectangles use `D`. |
| `M` | Monitor-local pixels: `D − monitorOrigin`. Captured frames (after rotation) live here. |
| `T` | Tile pixels: `M − tileOrigin`, optionally scaled by the detection scale `s_det`. |
| `P` | Overlay surface pixels: `M · k`, where `k` is the detail factor (§8.2). |

Attention coordinates have a separate contract: S1 records `GetCursorPos`,
generic focus/caret rectangles and source marker hit tests in the owner-set
conditions. A point has a space/confidence tag. An unqualified point can order
monitor-wide work only; read-under-pointer abstains with a status instead of
guessing a zoom transform. Panels fall back to qualified focus or normal
keyboard navigation. The aligned text geometry never depends on these hints.
D2D uses explicit 96-DPI pixel units for surface drawing (or exactly one
documented DIP-to-pixel conversion); OS DPI must not be applied twice.

### 6.3 Authority identities

Use `(MonitorId, CaptureEpoch, FrameSequence, PolicyGeneration,
ModelRecipeId, JobAuthority, LineId, LineRevision, SceneRevision)` rather
than a single generation. Epoch changes cover capture/device recreation;
policy changes cover display/DPI/orientation/HDR, profiles and privacy.
Sequences identify content observations within an epoch. Every result retains
source coverage and these identities. Revocation watermarks and tombstones
survive old result arrival. Current scene authority (§9) is the only acceptance
source; a retained immutable snapshot is not perpetual authority.

## 7. OCR engine

### 7.1 Imported core

From OkuFlow `c0e33a22` [OKF] (inventory in [okuflow-reuse.md](okuflow-reuse.md)):

- **Models:** PP-OCRv6 detector and recognizer, tiny/small/medium tiers,
  hash-pinned ONNX graphs, dictionaries and model cards.
- **Runtime:** TensorRT 11.4.0.106 on CUDA 12.9. **BF16 is preferred for both
  roles at every tier**: BF16 Conv/MatMul/Gemm islands with FP32 tensor I/O,
  with same-tier FP32 fallback for supported build/artifact refusals. Owner
  policy (OkuFlow `agents.md`, 2026-10-23): reduced accuracy is accepted;
  BF16/FP32 agreement and golden-corpus passes are **not** startup or
  precision-selection gates; accuracy comparisons are diagnostic only. Real
  CUDA/API/inference faults retire the backend; never retry on an uncertain
  stream.
- **GPU pre/post-processing:** normalize, detector connected components,
  recognition windows, batched rectification, CTC decode, compact token
  metadata download. No probability maps or logits cross to the CPU [OKF].
- **Batching:** recognizer N8 for small/medium, N1 for tiny; fixed 1024-wide
  canvas; optional width buckets 128/256/512/1024 [OKF].
- **Engine cache:** recipe identity (graph digest, precision recipe,
  profile, GPU UUID, TensorRT version), 32-byte digest prefix, atomic
  non-replacing publish, 256 MiB bound [OKF]. OkuRead keeps its own cache
  directory (`%LOCALAPPDATA%\OkuRead\engines`) and never shares plan files
  with OkuFlow.
- **Fallbacks:** ONNX Runtime CPU (tiny/small) and `Windows.Media.Ocr` [OKF].
  CPU engines serve while TensorRT engines prepare; a failed backend is
  retired for the session [OKF].

Historical RTX 4090 camera-worker pilots [OKF], not OkuRead service costs:

| Source | Campaign `f80caeb`: medium recognizer FP32 / private BF16 | Campaign `0d0b932`: small / tiny diagnostic BF16 recognizer |
| --- | --- | --- |
| Menu | 41.80 / 34.37 ms | 26.59 / 22.48 ms |
| Book | 120.17 / 78.40 ms | 41.00 / 30.57 ms |
| Dense frame 55 | 450.34 / 274.98 ms | 153.70 / 104.85 ms |

Both campaigns held the **medium FP32 detector** and N8 recognition capacity;
tiny's production default is N1. These are separate executable/campaign worker
medians, not both-role BF16 measurements, isolated GPU time, game-loaded
latency or capture-to-paint time. Do not rank across campaigns. Book outputs
around 424 records were not the independently transcribed 550 printed words.
Exact executables, plans, runtime identities and evidence paths are in
OkuFlow `docs/uct_worker_pilots_2026_10_23.md`. S7 measures actual per-shape
service demand before any OkuRead budget or tier decision.

### 7.2 Screen-text adaptations

| Area | OkuFlow (camera) | OkuRead (screen/game) |
| --- | --- | --- |
| Detector input | Whole scene, long edge ≤ 960 | Whole monitor in tiles at native scale (`s_det = 1`), up to 2× for text under ~10 px x-height; each tile ≤ 960×960 with 32-px-aligned sides, so existing profile bounds are retained; OkuRead plans are independently prepared; layout per resolution and aspect (§7.3) |
| Geometry | Perspective, curved ribbons, keystone | Quad rectification for tilted text; owner-requested prototype additionally ports bounded quadratic ribbons, per-word source reprojection and source-ink fitting. Unsupported curves retain source ink; arbitrary page dewarping remains unqualified |
| Stability | Camera motion probes, NCC, two-read agreement | Exact pixel fingerprints for UI; edge-pattern similarity for text over animated backgrounds; one read accepted when the source is pixel-exact and verified (§9.2) |
| Caching | Scene references | **Exact-pixel caches** for tiles and line crops (§7.4) |
| Throughput | One full job per refresh interval | Many small jobs: changed tiles plus uncached crops, bounded by a GPU budget (§10) |

**Capacity and seams are explicit engine output.** Preserve total eligible
component count, emitted count, overflow and clipped-edge flags before
`RecognitionWindows` overwrites its count. The inherited 128-component output
limit cannot mark a tile complete. Recursively split saturated regions with
overlap (until the 32-px minimum); unresolved minimum-size overflow is reported
as unavailable, not inspected-empty, and remains visible in coverage metrics.

Complete boxes use deterministic centre ownership and IoU duplicate removal.
Clipped fragments enter a seam ledger. Try shifted overlapping detector
regions within 960×960 to obtain a whole box; for longer lines, join only
collinear baseline/height-compatible fragments, map the union to the original
full-frame coordinates and submit `RecognizeLine` windows across that union.
Use overlapping recognizer windows and geometry-aware token alignment to join
words, never concatenate partial strings blindly. Ambiguous joins stay
unpublished. Test headings taller than 48 px, 2,000-px subtitles, diagonal
lines, boundary-centred words and portrait seams with known geometry/text.
The default 48-px grid overlap is a coverage parameter, not proof that every
line fits: S7 may increase it or require shifted recovery for a profile.

### 7.3 Whole-screen tiling for any resolution and aspect ratio

The tile layout is computed from the monitor size; no aspect ratio is special.
With maximum tile side `T = 960`, overlap `o = 48` and stride `T − o = 912`,
for each axis of length `L` (at detection scale `s_det`):

```text
n = max(1, ceil((L − o) / (T − o)))                tiles along the axis
t = ceil32((L + (n − 1) · o) / n)          tile length (≤ 960, multiple of 32)
x_i = 0 if n == 1 else round(i * (L - t) / (n - 1))
```

`L` is positive and measured after detection scaling; pad single short axes
to at least 32 and mask padding. Tile coordinates map back by `1/s_det`.
Single-tile origins stay zero even when padded size exceeds the source.

Equal tiles keep every detector call within the existing 32..960 profile, and
the padding overhead stays between 6% and 16% for every common shape at
`s_det = 1` (design arithmetic, not a measurement):

| Display | Aspect | Megapixels | Tiles | Tile size | Processed MP | Overhead |
| --- | --- | ---: | ---: | --- | ---: | ---: |
| 1024×768 | 4:3 | 0.79 | 2×1 | 544×768 | 0.84 | 6% |
| 1600×1200 | 4:3 | 1.92 | 2×2 | 832×640 | 2.13 | 11% |
| 1920×1080 | 16:9 | 2.07 | 3×2 | 672×576 | 2.32 | 12% |
| 1920×1200 | 16:10 | 2.30 | 3×2 | 672×640 | 2.58 | 12% |
| 1080×1920 | 9:16 portrait | 2.07 | 2×3 | 576×672 | 2.32 | 12% |
| 2560×1080 | 21:9 | 2.76 | 3×2 | 896×576 | 3.10 | 12% |
| 2560×1440 | 16:9 | 3.69 | 3×2 | 896×768 | 4.13 | 12% |
| 3840×1080 | 32:9 | 4.15 | 5×2 | 832×576 | 4.79 | 16% |
| 3440×1440 | 21:9 | 4.95 | 4×2 | 896×768 | 5.51 | 11% |
| 5760×1080 | 48:9 (surround) | 6.22 | 7×2 | 864×576 | 6.97 | 12% |
| 5120×1440 | 32:9 | 7.37 | 6×2 | 896×768 | 8.26 | 12% |
| 3840×2160 | 16:9 | 8.29 | 5×3 | 832×768 | 9.58 | 16% |
| 7680×2160 | 32:9 | 16.59 | 9×3 | 896×768 | 18.58 | 12% |

Consequences:

- **Cost scales with pixels, not with aspect.** A 32:9 5120×1440 monitor costs
  about the same as 4K. A 7680×2160 monitor costs about twice that, which is
  why OCR is change-driven and cached rather than periodic over the whole frame.
- **Detection-scale 2×** (for tiny text) quadruples the tile count of the
  affected region, so it is applied per tile where small text is expected
  (from DPI scaling and earlier detections), never to a whole monitor by default.
- **Content rectangle.** Letterbox and pillarbox bars (a 16:9 game on a 32:9
  or 4:3 monitor, a 4:3 game on 16:9) are detected as flat border tiles by
  analysis (§9.1). Flatness is a current-frame optimization, never a persistent exclusion:
  changed/non-flat bars immediately re-enter discovery, including subtitles
  in black bars. Uncertain low-contrast edges receive periodic inspection.
  The content rectangle is a hysteretic placement/region hint, not OCR coverage
  clipping. Default region anchoring is the full content area, not 16:9.

### 7.4 Verified-content caches

K1 fast 64-bit hashes are change hints, not exactness proof. Cache keys use
domain-separated SHA-256 over every virtual-canonical pixel in raster order (including
dimensions/stride-independent row lengths), or the inherited strong leaf/tree
scheme with all partial leaves and ordering defined. Do not aggregate a few
statistics and call the result a pixel identity. Cache reuse still requires
current source verification, authority and privacy eligibility.

Tile identity includes upright dimensions, region size, detection scale,
conversion/white recipe, detector graph/precision/profile and policy identity.
Line identity additionally includes recognizer/dictionary digest, quad and
window cuts, normalized width/canvas, sampler/padding and preprocessing version.
Text/token content is reusable; geometry and measured colors come from the
current frame, not a translated cached result. Forced hash-collision fixtures
must fail source confirmation; document cryptographic residual risk honestly.

Defaults remain metadata-bounded LRU capacities of 1,024 tiles/8,192 lines,
with separate byte limits and privacy purge. If byte confirmation is used
instead of strong hashes, its retained pixel memory belongs in the budget.
After device `RecognitionWindows`, fingerprint all valid crop descriptors,
copy initialized bounded hash + descriptor buffers with the device count
before the existing host wait, then inspect only its valid prefix. This may
keep the number of waits unchanged; GPU work and transfer bytes are not free.
Compact cache misses in deterministic order for contiguous `RectifyBatch`
input; altered batching is measured separately from baseline port parity.

### 7.5 Model and precision policy

- Default GPU tiers follow OkuFlow (medium detector, medium recognizer, BF16).
  Game-profile tiers are an **owner decision (D3)**, informed by S7 and the P7
  measurements. There is no automatic tier switching unless the owner
  approves it.
- Each line carries its configured BCP-47 OCR language/script identity for
  UIA Culture and speech; settings list supported scripts per tier.
- Tiny's dictionary lacks Japanese kana and much CJK [OKF]. The settings UI
  must say so when a tier with reduced script coverage is selected.

### 7.6 Engine interface and resumable work

The Qt-free interface carries `CapturedSurfaceLease {DeviceImageView, readiness, coverage, authority}` and `Job {id, regions, priority, deadline,
authority}`. Regions are `DetectAndRecognize` or `RecognizeLine`, in declared
monitor coordinates plus detection scale. Results include quads, UTF-16 text,
CTC spans/confidence, language, measured colors, source stamps, capacity flags
and timing boundaries.

`Submit` reserves one active continuation and one bounded pending descriptor;
only same/lower-priority pending work can be replaced. The work ledger survives
replacement. Expired pre-submit jobs return obligations to the ledger;
already-submitted chunks complete safely but lose publication authority.
Result/continuation availability signals an event, never periodic polling.

`RunNextChunk(grant)` admits one detector call or one measured recognizer group,
then returns a continuation with retained input leases. Disable imported
lookahead initially (at most one GPU chunk outstanding); check cancellation,
deadline and budget before every enqueue. Actual N1..N8 group sizes require
profile support and their own costs. One TensorRT call is indivisible here;
6 ms is a measured target, not a preemption promise. Oversize calls are
reported and require smaller regions/batches or a stated unsupported profile.

Plan preparation is a separate explicit state: missing engines serve a
bounded CPU fallback, with GPU building deferred while a Game profile is
active unless the user explicitly selects preparation. Preparation cost is
recorded separately; it cannot bypass the live-work budget invisibly.

## 8. Overlay

### 8.1 Window and composition

Separate visual text windows, a stable accessibility host, and focusable
reading/panel windows. Never turn the live click-through HWND into a reading
window by changing styles underneath its composition target.

The text layer is ordinary topmost, nonactivating, one monitor-local target
placed once at that monitor's desktop origin. DComp `topmost=TRUE` positions
visuals relative to the HWND's children, not above privileged OS windows.
Reassert ordinary topmost only on foreground transitions, without activation.
Hide the visual HWND when empty; independently measure capture/UIA idle cost.

**S12 selects the exact rendering/input recipe.** Candidate A uses
`WS_POPUP | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE |
WS_EX_NOREDIRECTIONBITMAP` with DComp and explicit hit testing. `HTTRANSPARENT`
alone is not proof of cross-process pass-through. Candidate B uses the
documented layered `WS_EX_LAYERED | WS_EX_TRANSPARENT` input path, with its
rendering/redirection costs measured. Qualify any DComp/layered combination
independently: DComp supports layered target HWNDs, but that does not establish
the old all-flags recipe's performance/input/exclusion behavior. No candidate
ships until two-process input, capture-exclusion, source alignment and game
presentation tests pass. If neither qualifies, reopen the window design.

UIAccess is a separate signed/secure-install candidate for panels only if
ordinary topmost fails S5. The text plane must still pass S2 at every accepted
mode. Successful unsigned band-16 magnification in the manual probe does not
authorize undocumented APIs in shipping code. Default remains ordinary windows.
Antialiasing is grayscale; ClearType is unsuitable for transparent/scaled glyphs.

### 8.2 Detail factor, coordinates and allocation

Baseline `k=1`. S3 may qualify `k` in {2,3,4} as an optional fixed user setting;
no zoom information is acquired. A visual in a monitor-local HWND uses:

```text
HWND desktop origin = monitorOrigin
visual local offset = (0,0); scale = 1/k
surface logical size = monitorSize*k
surface glyph position P = (D-monitorOrigin)*k
```

Test positive/negative secondary-monitor origins and mixed DPI; never add
monitor origin to the visual a second time. Use separate visuals/atlases per
detail factor, not one scaled surface pretending low-detail lines save memory.
The 256 MiB layer cap is application-wide, including allocation granularity,
FP16, cached rasters and temporary old/new surfaces. Demote optional `k` before
evicting valid content; publish the demotion through normal raster authority.

Track realized virtual-surface rectangles. Every `BeginDraw` update accounts
for its returned offset and fully initializes the update region; redraw
surviving overlaps after clearing old/new extents. `Trim` frees unused realized
regions: painting transparent does not free allocation. Stress moving lines
across a full 7680×2160 extent and HDR surfaces for a memory plateau.

S3 compares checkerboards/zone plates and glyph edge ramps per owner-labelled
mode and smoothing condition, supported by external photographs/HDMI where
available. A smoother edge alone is not extra resolution. If the surface is
flattened before magnification, record no detail gain and keep `k=1`; do not
claim sharper text from a setting that only adds memory. Owner readability
acceptance remains required even when an objective pattern survives.

### 8.3 Glyph layout and style

- Per line: one font size fitted to the measured x-height and cap height,
  and one shared baseline (OkuFlow found per-word fitting distorts ascenders
  and descenders [OKF]). Word x-positions come from CTC spans, each word
  fitted to its recognized width.
- Styles: **Match** (same footprint), **Bold** (heavier weight, same
  footprint), **Enlarge ×e** (scaled around the line centre, with plates that
  cover the original line), **Halo** (outlined glyphs without a plate, for HUD
  text over scenes).
- Font: Atkinson Hyperlegible Next (SIL OFL 1.1, designed for low vision),
  bundled, with DirectWrite fallback for scripts it does not cover;
  user-selectable.
- Color: plate and ink colors measured on the GPU per line (OkuFlow's
  `LineColors` kernel [OKF]). Contrast follows OkuFlow's color policy [OKF]:
  at least 7:1, ink snaps to black or white first, background moves minimally,
  and a 64-level background grid with hysteresis stops colors shimmering.
  Presets: preserve colors, black on white, white on black, yellow on black,
  custom.
- Magnifier color inversion and Windows color filters are applied by DWM
  after composition, to OkuRead's layer as well. OkuRead does not detect
  them. Instead, every preset is chosen so that it stays high contrast when
  inverted, and S3 checks this.

### 8.4 Reading panel

A focusable, high-contrast panel, docked or floating, that shows the OCR text
of the area around the pointer or focus, or of the line under the pointer, in
a large font with reading order and auto-scroll. It needs no alignment and
is qualified separately in each Magnifier mode. It is also the accessible
"reading view" (§11.5), available whenever an eligible snapshot/source exists.

### 8.5 Layout for any aspect ratio

- Panel sizes derive from DPI and the monitor's **height**, never its width.
  The reading panel's line length is capped (about 70 characters at the chosen
  font size) however wide the screen is.
- The quick panel and the reading panel open **near the pointer or keyboard
  focus**, clamped to the monitor and to the content rectangle (§7.3), never at
  a fixed corner. On a 32:9 monitor a corner is far outside where the user is
  working. Because Magnifier follows focus and the pointer, the panels also
  appear inside the magnified view without OkuRead knowing where it is.
- Docked-panel positions are user-selectable (left, right, top, bottom). On
  very wide monitors the default dock is the side nearest the pointer.
- Banners and dimming in reading mode cover the content rectangle, not the
  letterbox bars.

### 8.6 Presentation timing

Coalesce to the newest authorized scene revision per compositor opportunity;
hide/revocation outranks expensive rasterization. The presenter serializes
commit submissions and rejects any lower revision than its last submitted
clear. Immediately before submission recheck epoch, policy and revocation
watermarks through the short publication gate (§9). A newer observation after
that linearization schedules the next clear; no zero-latency physical guarantee
is claimed. It must never redraw an older snapshot after a newer clear.
Use feature-checked compositor-clock APIs or a measured fallback, with stop
events. A DComp commit/commit-completion receipt is not visible disappearance.

### 8.7 Rejected alternatives

- **Unmagnified layer positioned from Magnifier's transform**, and **OkuRead's
  own zoom replacing Magnifier**: both need Magnifier information or replace
  it. Rejected by owner decision on 2026-10-28.
- **Injecting into games or hooking `Present`**: violates the zero-intrusion
  policy.

## 9. Text scene, admission and revocation

One-shot and continuous modes deliberately differ. A one-shot scene carries
`SnapshotSessionId`, source timestamps and a visible/spoken “Snapshot” state.
After completion no capture, K1/K2/K3, polling or live-expiry timer runs. It can
remain while the source moves; Refresh replaces it and continuous mode is the
choice for tracking. X, privacy policy changes and display/topology changes
revoke it immediately. Live-freshness rules below apply to **continuous mode**.
Ordinary focus changes do not revoke a captured one-shot document. The
prototype applies the union of capture-boundary privacy checks before reading
source pixels, rather than discarding the immutable image on later foreground
activity. Reader eligibility is separate from aligned visual geometry; see
[decision 0004](decisions/0004-stable-screen-reader-snapshot.md).

### 9.1 Analysis and ordered observations

K1 emits per-32×32 change hints, luma/edge/flat metadata; strong hashes cover
cache identities. K2 measures exact/edge-pattern temporal stability. K3 verifies
accepted line references (including a ±3 px motion-search margin) and K4
measures colors. All use virtual-canonical pixels (§5.3); compact initialized metadata
alone crosses to the CPU. A BGRA8 7680×2160 scan reads 66.36 MB, not a few MB.

Capture ingress publishes sequence + coverage/invalidation metadata before
corresponding analysis/results can be accepted. Scene is the single writer;
newer potentially changed coverage makes affected lines unverifiable until
K3 clears that watermark. Dropped copies/gaps mean conservative invalidation,
not permission to validate against the most recently analyzed old frame.
Clean DDA metadata is usable only relative to the accumulated baseline (§5.2).

### 9.2 Admission and publication

1. Check current monitor/epoch, model, privacy generation, job authority,
   deadline and unrevoked source sequence.
2. Validate the crop against the newest relevant observed coverage, not just
   the newest completed analysis. Complete any pending verification first.
3. Apply confidence and OkuFlow high-risk-token rules (confusable isolated
   letters/numbers); explicit game-number policy remains configurable.
4. Strongly verified unchanged source permits one read. Changing backgrounds
   require two agreeing reads (same text and IoU >= 0.5); ambiguity stays hidden.
5. Under a short publication gate, recheck invalidation watermark and masks,
   then accept a new line revision. Old results cannot undo tombstones.

Publish one current immutable authority/content view to presenter and UIA.
Heavy snapshots are reclaimed on a cleanup worker; held provider handles are
light identities, not unbounded retained text/pixels. Queued announcements
recheck the same authority at emission. Already spoken/external text cannot
be recalled. Removal and policy changes do not wait for coalesced UIA events.

### 9.3 Static desktop versus failed capture

Validity is frame/coverage order, not time since the last OCR read. A verified
line can persist indefinitely through **qualified no-change observations** in
the same epoch. Re-reading the same old frame is never fresh evidence.

The independent health timer tracks acquisition-loop progress, callback/service
progress, errors, outstanding unknown coverage and last trustworthy observation.
A healthy DDA timeout/no-update cycle can renew a backend-qualified QuietProof;
a stalled acquisition thread cannot. WGC's empty frame pool by itself cannot
distinguish an idle item from a stalled producer. S1 must qualify its quiet-state
contract and, where unavailable, a fresh independent same-monitor snapshot
renewal (for example a bounded new capture session). That renewal's cost belongs
in the idle budget. Without a qualified renewal, expiry hides text and reports
capture uncertainty; do not declare WGC static-text acceptance complete.

Active unresolved observations have proposed 100 ms Game / 250 ms Desktop
health ceilings; S1/S6 must freeze actual renewal/health parameters before
acceptance. Timeouts mean unknown/stalled, not proof of pixel change. Tests
separately model healthy idle, silent hung source, stale cached frames and
renewal failure. No knowledge of a game's private Present stream is assumed.

### 9.4 Removal and motion measurements

Verification failure, epoch/policy change or unknown relevant coverage revokes
the line immediately in scene authority, empties UIA eligibility, cancels
pending speech and wakes the presenter to clear. Verified consistent small
translation can update geometry; a larger/ambiguous move requires re-OCR.
Continuous verification reads newly leased captured surfaces directly; no
unbudgeted full-frame/ROI copy shortcut. Tests deliberately drop captures and stall
analysis/presenter to reveal the real latency, including blanking on overload.

Record separate timestamps: synthetic source update/Present, OS source time,
acquire, analysis complete, revocation, commit submission, compositor processing,
observable disappearance, UIA unavailable and notification emission. Proposed
source-change-to-disappearance p99 target is <= 50 ms at 60 Hz and <= 25 ms at
120 Hz or above, to freeze after S6. Capture-to-commit remains a separate metric;
neither commit completion nor a source Present call proves sensor-to-photon time.

### 9.5 Reading order and identity

Group by baseline, x-overlap, vertical gap and height; detect columns and apply
script-appropriate bidi order. Generic window rectangles are layout hints only,
never Magnifier inspection. Stable `LineId` survives unchanged text/location;
each changed line gets a new revision. Privacy masks and current eligibility
apply before grouping. Reading mode uses a clearly labelled optional historical
document for stable navigation; its text never authorizes stale aligned plates.

## 10. Scheduling and budgets

### 10.1 Persistent obligations and fair priority

| Priority | Work |
| --- | --- |
| P0 | Bounded explicit read request |
| P1 | Newly settled changes near qualified pointer/focus/caret, then foreground |
| P2 | Other changed content on all enabled monitors |
| P3 | Discovery of never-inspected/aged tiles |
| P4 | Low-rate reconsideration of accepted text |

Retain a per-monitor/tile ledger: unread, changed, unstable, queued,
inspected-empty, accepted, capacity-unresolved or unavailable. Replacing a
pending job replaces its data, not its obligations. Tile age survives changes;
reset only after a complete qualifying inspection, never on enqueue/overflow.
Reserve initially 20% of non-P0 service credits for aged discovery, rotate
enabled monitors by deficit/fair share, and age P2/P3 ahead of repeat P1.
P0 has size/frequency tokens and shares the global cap; hotkey spam cannot
erase discovery service. S7 freezes maximum coverage ages by resolution and
capacity; budget compliance without those floors is failure.

Continuously unstable scenery backs off (bounded exponential recheck) while
edge-stable HUD references can promote a subregion. Backoff is reported in
coverage, not counted as a successful read. New text in formerly flat bars
immediately re-enters the ledger. Tiny-text discovery must work on the first
visit without previous OCR or an assumed DPI/text-size equivalence.

### 10.2 Admission versus loaded completion

Use solo S7 cost tables per tile shape/tier and actual recognition batch for
service-credit admission. Initial OCR targets: Game 50 ms of **estimated solo
service** per second, Desktop 200 ms/s, at most one chunk queued (§7.6).
CUDA event intervals under a game are **completion intervals**, affected by
launch gaps/preemption; do not call 50 ms/s a measured 5% GPU ownership.
Compare estimated demand, loaded completion, CPU waits and queue age separately.

Stage budgets include capture/map/unmap, fused HDR/rotation sampling, analysis,
verification, OCR, raster/composition, and preparation. No stage is free because
it uses another stream. DDA/WGC arrivals are output-activity hints, not per-game
FPS. External PresentMon/ETW supplies game-impact validation. A loaded-latency
throttle has hysteresis and a measured recovery ramp; log reason/credits for
every deferral. It cannot silently starve other monitors. Stream priority is
only a local scheduling hint and an inference enqueue is not a WDDM quantum.

### 10.3 Profiles and regions

Fullscreen geometry/activity hints select a configurable Game profile; manual
per-executable pinning wins. Image identity comes only from limited query
rights; unknown identity selects conservative defaults. Regions supply priority,
announcement or explicit privacy exclusions, never an automatic coverage crop.
Store nine-anchor normalized regions against full content bounds; optional
16:9 safe-area anchoring is user-selected. Test true corner HUDs as well as
centred safe areas. Content bounds use hysteresis and are not static bar masks.

### 10.4 Resource accounting and measurable gates

All targets below are **proposed**, not measurements or minimum-spec claims.
The aggregate app budget covers every enabled monitor on its adapter.

| Component | Accounting / provisional target |
| --- | --- |
| Capture | Actual OS/frame-pool allocations and direct lease/mapping overhead per output; BGRA8 nominal 4 bytes/pixel, FP16 8 |
| Canonical frames | No separate full-frame linear ring; canonical conversion is fused into direct sampling and required model tensor writes |
| Analysis | fingerprints, motion/reference pixels, integrals and in-flight metadata per monitor; enumerate actual allocations |
| OCR | plan/context/device resident memory, per-pixel labels/components, activations, buffers, retained continuations; plan disk-cache size is not this cap |
| Overlay | application-wide 256 MiB provisional cap including granularity, HDR, caches, simultaneous surfaces and stable UIA host cost |
| Total VRAM | provisional <= 1 GiB at <= 8.3 MP **aggregate enabled pixels**; S7 itemization must prove or revise before D12 |
| Stage latency | capture handoff (including any GPU copy)+mapping+analysis provisional p95 <= 0.3 ms at 1440p, 0.6 ms at 4K/5120×1440, 1.2 ms at 7680×2160; measure every constituent and CPU completion separately |
| Composition | provisional p95 <= 0.5 ms GPU per 100-line commit; include CPU/raster separately |
| CPU | <= 0.5 logical core average with static text, including health renewals/UIA work in stated client condition |
| UIA | proposed p95 provider-only call <= 2 ms at 1,000 lines; total provider CPU/memory and out-of-process RPC latency recorded separately |
| New settled nearby text | provisional p50 <= 150 ms, p95 <= 300 ms on development GPU under game load |
| Coverage | S7/D12 must set finite max discovery/refresh ages per resolution, density, enabled-monitor count and game-loaded configuration before final acceptance |

Arithmetic examples, **not allocation measurements**: 7680×2160 BGRA8 is
66.36 MB; FP16 is 132.71 MB per captured image. A nominal 3-image OS pool is
199.07 MB SDR or 398.13 MB FP16 before allocation/driver overhead. There is
an allowed copied path adds at least one owned image per active monitor, plus
any explicitly bounded overlap buffers. A full BGRA8 copy reads+writes at least
132.71 MB (3.98 GB/s at 30 Hz); these are arithmetic traffic counts, not timings.
Dual 4K has the same aggregate pixel count but different fixed overhead.

S7 measures `cudaMemGetInfo`, DXGI usage/budget and peak transient allocation
after each stage. Optional `k`, caches and continuation concurrency degrade
before model tiers (which require owner consent). Insufficient remaining
capacity refuses an additional monitor with a spoken status, never silently
counts it covered. Minimum GPU/VRAM/monitor profile is D12; Turing+ is a
candidate compatibility family, not measured acceptance.

### 10.5 Lightweight modes and resident models

| State | Capture / analysis / inference | Resident resources |
| --- | --- | --- |
| TrayReady | stopped, no polling CUDA events or capture callbacks | optional prepared engines/context/weights; hotkey/tray/message loop only |
| OneShotRunning | one capture per enabled monitor, bounded tiled job | borrowed or owned GPU image leases, tensors/scratch until completion |
| SnapshotVisible | stopped; redraw only on UI/Magnifier/system requests | text/layout/raster/UIA and optional resident models; no held capture frames |
| Continuous | change-driven capture/verification/OCR under shared cap | bounded frame leases and working buffers |
| ClosingOverlay | stop admission, cancel/revoke, hide immediately; drain submitted chunk only | warm models may remain; capture/work leases freed on proven completion |

`Keep models ready` retains configured-tier weights/engines and initialized
execution contexts, without a warmup loop or background inference. Prepare
outside active gameplay or through an explicit first-use progress state;
measure cold launch, model load, first warm enqueue and later activations
separately. A limited warmup during explicit preparation is one-time and traced.
Persist only the preference, not a promise of VRAM availability. Under budget
pressure release transient scratch/caches first, then unload warm models with
a status; subsequent activation is cold. Do not continuously allocate/free
memory while gaming. Tests compare TrayReady with process absent and snapshot
visible with no capture, including GPU utilization, GPU power/clock implications,
CPU wakeups and total VRAM. Idle target: zero recurring capture/OCR submissions;
residency may still use substantial VRAM and does not guarantee zero GPU power.

## 11. UI Automation (core requirement)

### 11.1 Independent hosting and COM lifetime

Use a dedicated accessibility host independent of hidden visual text windows.
S8/S12 must qualify discovery from an empty scene, no-focus operation and the
host's own idle/game cost before selecting an always-present transparent HWND
or an ordinary accessible shell root. Do not assume an invisible/transparent
HWND is discoverable or free. One monitor fragment presents one text stream;
the focusable reading panel has a separate document and host.

Hosts handle `WM_GETOBJECT/UiaRootObjectId` with
`UiaReturnRawElementProvider`, integrate `UiaHostProviderFromHwnd`, and expose
Simple/Fragment/FragmentRoot, `ITextProvider` and popup `IWindowProvider` where
notifications originate. Use read-only/nonmodal WindowPattern semantics;
unsupported window actions return the documented errors. Choose TextPattern1
initially; no incomplete `ITextProvider2` promise. Runtime IDs are process/root/
monitor-qualified, not bare LineIds. Stable provider objects are agile/free-
threaded with explicit COM marshalling; out-of-process MTA tests must prove
calls do not marshal expensive work onto the presenter. Disconnect on host
teardown using the appropriate UIA API/thread contract and stop new calls.

### 11.2 Tree, scale and exposure

`Pane OkuRead text — <DisplayConfig friendly name>` contains block groups and
line leaves, with final-layout desktop rectangles. Device string is only the
name fallback. Reading order is §9.5; `Culture` uses configured OCR language,
not guessed speaker identity. UTF-16 indices map to DirectWrite grapheme/
cluster/ligature and bidi hit-test geometry; CTC spans guide source alignment
but are not final glyph geometry. Aggregate range rectangles by line fragment.

All valid whole-screen text remains available via OkuRead's explicit reading
view. Default content/control-view exposure outside that view is D13: S8
compares full-tree, Game-only and per-app choices to avoid duplicating already
accessible apps. Never silently reduce OCR coverage to solve UIA duplication.
Offscreen/visibility reflects actual host/document visibility and line clipping;
an enabled monitor alone does not make a hidden visual line onscreen. Magnifier
viewport is neither inspected nor inferred. Shape the tree without discarding
data; measure thousands-of-lines enumeration, client/provider CPU and retained
range memory rather than imposing a silent text cap.

### 11.3 Complete read-only TextPattern contract

| Member | Semantics |
| --- | --- |
| DocumentRange | current eligible monitor text, UTF-16 line breaks in reading order |
| SupportedTextSelection / GetSelection | None; empty selection array; selection mutation reports documented unsupported behavior |
| GetVisibleRanges | eligible actually visible document fragments; no Magnifier viewport claim |
| RangeFromChild / GetChildren | matching line/block descendants; reject foreign children; range returns overlapping child elements |
| RangeFromPoint | available even when OS hit testing passes through; map only a qualified desktop point to current layout |
| Units / Move / Expand / Find / Compare | Character at valid cluster boundaries, Word, Line, Paragraph, Page/Document; Format follows actual attributes; reject cross-root peer ranges |
| GetText / GetAttributeValue | bounded requested text; standard unsupported/mixed attributes; language/Culture and read-only state |
| Bounding rectangles / enclosing element | final DirectWrite geometry, clipped per visible fragment; stable root-qualified identities |
| ScrollIntoView | live desktop text cannot scroll another app; reading document scrolls itself; report the live no-scroll behavior explicitly |

Every method loads current authority and revalidates `(epoch, LineId,
LineRevision, offsets)` at its linearization. Deleted/revoked identities return
`UIA_E_ELEMENTNOTAVAILABLE`, even when a client holds an old range. Unchanged
lines preserve ranges; text-changing revisions invalidate or explicitly rebase
only under a documented mapping. No GPU, foreign UIA query or scene mutation
from a provider. Bound retained metadata/snapshots and cleanup off critical threads.

### 11.4 Events and announcements

Structure/text events are coalesced to <= 4 Hz on a bounded worker; authoritative
removal is immediate. Opt-in speech uses one qualified channel per client
policy (notification **or** live region), never both blindly. Default notification
processing is noninterruptive `All`, subject to actual Narrator/NVDA acceptance.
Dedupe key is region/block identity + text + occurrence/line revision; suppress
the same continuing occurrence, not a new repeated “Yes” after disappearance.
Throttle queued speech, recheck privacy/authority at emission, and suppress it
while the user navigates reading mode. No-client detection skips event work,
not essential authority maintenance. Speech already delivered is not retractable.

### 11.5 Reading mode and pointer reading

A separate focusable reading HWND provides keyboard/mouse UIA navigation,
explicit dimming/banner and Esc exit. Default reading document is a labelled
snapshot for stable navigation; a live option is explicit. Neither document
permits stale aligned text. Read-under-pointer uses a qualified point and
current authority without taking game focus. Optional built-in speech uses the
line language and user voice preference; do not infer screen-reader absence
solely from `UiaClientsAreListening`.

Save previous foreground HWND plus process identity, validate it before return,
and do not override a newer user-selected app. `SetForegroundWindow` can fail;
announce denial and leave normal keyboard navigation available, never inject
input. Record each game's pause/mute/menu behavior when focus is taken.

### 11.6 Verification

Headless method/authority/range tests plus out-of-process MTA clients cover
concurrency, teardown and 1,000/5,000-line trees. On a reserved desktop test
Accessibility Insights, Narrator and NVDA: empty-to-first-line discovery,
notifications with another app focused, repeated short dialogue, browse/object/
word navigation, duplicate accessible content, language and read-from-pointer.
Magnifier behavior remains an owner-controlled test condition, never a query.

## 12. Interaction model (Game Bar style)

| State | UI / input | Transition |
| --- | --- | --- |
| TrayReady | no overlay or capture; tray remains | Ctrl+Alt+G -> OneShotRunning |
| OneShotRunning | nonactivating pass-through overlay + movable controls, progress; normal app keeps input | completed request -> SnapshotVisible; X -> TrayReady |
| SnapshotVisible | last-capture text, Snapshot status; clicks/scroll pass through except controls | Refresh/Ctrl+Alt+G -> new one-shot; switch on -> Continuous; X -> TrayReady |
| Continuous | live change-driven text, switch visibly on | switch off -> cancel future work, keep last complete snapshot; X -> TrayReady |
| Reading view | separate focusable labelled snapshot or explicit live document | Esc closes reading view and attempts safe foreground return |
| Paused/Unavailable | no misleading aligned text; accessible reason | explicit resume after qualified recovery, X still works |

The floating strip contains a drag handle, **Refresh**, an accessible toggle
**Continuous refresh**, and **Close overlay** with visible X. The text plane
must not intercept clicks, double-clicks, right-clicks, wheel/precision scrolling
or drag gestures intended for the app. The control strip intentionally receives
its own hits; S12 tests that exact boundary across processes. Controls are
reachable via tray/hotkey and keyboard, have UIA names/toggle state, large
high-contrast targets and keyboard move commands. Persist clamped strip position
by display identity; never hard-code a screen corner or wide-aspect layout.

Ctrl+Alt+G is the owner's required default, registered with `MOD_NOREPEAT`.
Registration conflicts are announced with an accessible rebinding path; avoid
Windows-key/F12 reserved chords. A repeat activation while a one-shot is running
coalesces to at most one latest request rather than opening parallel jobs.
Continuous starts off on every overlay opening, even if it was on before X.
Refreshing with Ctrl+Alt+G or the button does not change the switch setting.
Controls can show while a new capture is taken only when S4 proves exclusion;
otherwise withhold the visual plane until capture is safe.

X revokes session authority before hiding all overlay/control windows, cancels
queued speech, discards pending requests and closes capture after safe GPU
drain. Late callbacks cannot reopen the UI or republish text. A distinct tray
**Quit OkuRead** action exits the process and unloads models. Reading-view focus
return follows §11.5; no-focus one-shot/refresh actions are the normal game path.
An optional future Game Bar widget is only another control surface; it is not
required for this interaction and grants no Game Bar window privileges.

## 13. Diagnostics

- **Trace ring:** a numeric-only ring buffer, enabled by a private flag, in the
  style of OkuFlow's timing trace [OKF]. It records QPC timestamps for acquire,
  surface map/unmap, observation sequence, health, revocation, job/chunk authority,
  analysis, detection, recognition, admission, overlay
  commit and DWM frame. No text, pixels or paths. Exported on request.
- **Developer HUD:** a capture-excluded corner readout of estimated solo-service credits and loaded completion intervals, queue
  state, cache hit rates, tiles pending per priority and capture rate.
- **Game impact:** PresentMon (external) captures the game's frame times; the
  test harness aligns them with the trace via QPC.

## 14. Security and privacy

Owner update, 2026-11-08: [decision 0019](decisions/0019-visible-pixels-without-password-queries.md)
removes automatic password queries, foreground-provider requirements and
password/unknown-window masks from all runtime OCR. The password-mask and
foreign-UIA designs below are historical, superseded design material. Runtime
processing remains local; our own capture exclusion and session/Close authority
remain in force.

Runtime capture/OCR is local and network-free. Explicit model installation
downloads pinned artifacts outside the live processing path. Debug persistence
is opt-in with a visible indicator, under `%LOCALAPPDATA%\OkuRead\debug\`;
development test evidence stays under the private Z: work-data root.

The privacy policy owns user app/region exclusions and focused password masks.
The following WinEvent/live-revocation design is for continuous mode. The
one-shot prototype instead brackets each capture with bounded privacy checks,
rechecks both original and changed foreground windows, and masks their protected
rectangle union before OCR. Later foreground movement preserves its historical
document. Missing privacy identity/geometry still refuses processing; unknown
providers still mask. [Decision 0004](decisions/0004-stable-screen-reader-snapshot.md)
records the owner-requested snapshot behavior and limitations.
WinEvent hints trigger a bounded foreign-UIA query on the dedicated worker,
never on capture/scene/presenter. One outstanding call maximum; timeout does
not terminate a foreign process or spawn unbounded replacement threads. Until
a trustworthy rectangle/identity arrives, mask the focused foreground window
(or suspend publication if unknown). Discard late results with obsolete focus
authority. Password-manager/credential-process exclusions are configurable;
do not claim reliable detection of every banking/password UI or canvas secret.

Apply masks before OCR dispatch/cache insertion and at the scene publication
choke point for overlay, UIA and speech. In continuous mode a focus/exclusion change immediately
revokes covered lines, cancels affected jobs/queued speech and purges reusable
sensitive entries. Test secrets appearing over previously accepted text,
unresponsive/elevated providers, identity failure and policy change mid-inference.
No recognized text/pixels/titles in normal logs. Local processing is not a
confidentiality guarantee after text is deliberately exposed through UIA.

Lock/secure desktop pause publication. Capture exclusion affects recordings;
the UI explicitly explains that replacement text is normally absent from them.

## 15. Build and dependencies

| Item | Choice |
| --- | --- |
| Language / toolchain | C++23, MSVC (same Visual Studio as OkuFlow), CMake + Ninja presets |
| GPU | CUDA 12.9 (candidate SM 7.5+ fatbin: 75, 86, 89, 120; highest compatible PTX retained), TensorRT 11.4.0.106 (pinned, private SDK cache) |
| Windows | Windows SDK 10.0.26100, C++/WinRT (WGC, Windows OCR, speech), WIL |
| Rendering | D3D11.4, DXGI 1.6, Direct2D 1.3, DirectWrite 3, DirectComposition |
| CPU OCR | ONNX Runtime 1.31.0 (pinned) |
| Settings / panel UI | Working D2 default: Qt 6 Widgets on the shell STA; overlay/engine/raw UIA remain Qt-free. Reopening framework choice also reopens hosting/thread tests |
| Layout | `src/{app,display,attention,capture,analysis,ocr,scene,overlay,uia,ui,trace}`, `include/okuread/...`, `cuda/`, `tests/`, `tools/probes/` |
| Banned in product code | `Magnification.h` / `Mag*` APIs, reads of Magnifier settings or windows (§6.1) |

## 16. Risks and mitigations

| ID | Risk | Mitigation |
| --- | --- | --- |
| R1 | Magnifier enlarges the text layer and glyphs soften | Detail factor `k` (S3); hyperlegible fonts with bold strokes; Enlarge style |
| R2 | Capture returns magnified pixels | Qualify WGC monitor source; optional separately qualified DDA; disable aligned OCR if neither passes S1 |
| R3 | Capture exclusion hides the overlay in some Magnifier modes | Document per mode (S2); fail closed if source cannot be verified; no border-only fallback (§5.6) |
| R4 | GPU contention causes game stutter | Change-driven work, exact caches, budget governor, small submissions, PresentMon gates (P7) |
| R5 | Whole-screen OCR is expensive on very large displays (7680×2160 has 8× the pixels of 1080p) | Priority around pointer/focus, flat/letterbox skipping, caches, stability gating, shared budget; coverage time measured per resolution class |
| R6 | A visible overlay forces composed flip or upsets VRR | Hide when idle, minimal windows, measure present modes (S6) |
| R7 | OCR quality on stylized game fonts | Owner-approved tier/scale quality floors on synthetic and game-rendered slices; Windows OCR comparison; fine-tuning later |
| R8 | Anti-cheat reactions | Zero-intrusion policy; documented capture APIs only; test with the owner's games (P7) |
| R9 | HDR tone and brightness errors | FP16 capture path, SDR white level, HDR test matrix |
| R10 | Screen-reader noise | Opt-in announcements, dedupe, rate limits, regions |
| R11 | First-run TensorRT engine builds | Background preparation; CPU/Windows OCR serves meanwhile [OKF] |
| R12 | Layout code quietly assumes 16:9 | Aspect matrix in headless tests and on real displays (S10, P7) |
| R13 | Undocumented APIs tempt shortcuts (window bands) | Allowed in probes only; shipping needs a recorded owner decision (D5) |

## 17. Sources

- Magnification API overview (recommends WGC/DDA for screen capture; OkuRead
  itself uses no Magnification API):
  https://learn.microsoft.com/en-us/windows/win32/winauto/magapi/magapi-intro
- Desktop Duplication API:
  https://learn.microsoft.com/en-us/windows-hardware/drivers/display/desktop-duplication-api
- `SetWindowDisplayAffinity`:
  https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-setwindowdisplayaffinity
- `UiaRaiseNotificationEvent`:
  https://learn.microsoft.com/en-us/windows/win32/api/uiautomationcoreapi/nf-uiautomationcoreapi-uiaraisenotificationevent
- OBS: display capture does not show Magnifier zoom:
  https://obsproject.com/forum/threads/why-doesnt-obs-capture-windows-magnifier.169459/
- OBS: cursor position wrong with Magnifier on:
  https://obsproject.com/forum/threads/bug-report-display-capture-the-cursor-position-wrong-when-windows-magnifier-is-on.153070/
- Window bands (community reverse engineering): https://gist.github.com/ADeltaX/a0b5366f91df26c5fa2aeadf439346c9
- UIAccess overlays and topmost behaviour (Microsoft Q&A):
  https://learn.microsoft.com/answers/questions/594361/how-to-make-my-wpfwinform-window-over-a-uwp-full-s.html
- OkuFlow evidence at `c0e33a22`: `docs/uct_worker_pilots_2026_10_23.md`,
  `docs/uct_bf16_app_runtime_2026_10_23.md`, `docs/uct_gpu_batching.md`,
  `docs/uct_recognizer_width.md`, `docs/uct_tensorrt_cache_policy.md`,
  `docs/uct_screen_text_accessibility.md`, `docs/ultra_clear_text.md`,
  `agents.md` (owner BF16 precision decision).


Revision-3 primary references (platform contracts remain subject to runtime gates):

- [WGC border capability and consent](https://learn.microsoft.com/en-us/uwp/api/windows.graphics.capture.graphicscapturesession.isborderrequired).
- [CUDA 12.9 external-resource interoperability](https://docs.nvidia.com/cuda/archive/12.9.1/cuda-runtime-api/group__CUDART__EXTRES__INTEROP.html).
- [D3D11 Signal](https://learn.microsoft.com/en-us/windows/win32/api/d3d11_3/nf-d3d11_3-id3d11devicecontext4-signal).
- [DComp target HWND and layered targets](https://learn.microsoft.com/en-us/windows/win32/api/dcomp/nf-dcomp-idcompositiondevice-createtargetforhwnd).
- [DComp BeginDraw](https://learn.microsoft.com/en-us/windows/win32/api/dcomp/nf-dcomp-idcompositionsurface-begindraw).
- [Text/TextRange provider requirements](https://learn.microsoft.com/en-us/windows/win32/winauto/uiauto-implementingtextandtextrange).
- [Flip-model presentation](https://learn.microsoft.com/en-us/windows/win32/direct3ddxgi/for-best-performance--use-dxgi-flip-model).

- [CUDA D3D11 resource registration, arrays and lifetime](https://docs.nvidia.com/cuda/archive/12.9.1/cuda-runtime-api/group__CUDART__D3D11.html).
- [WGC frame ownership and return-to-pool rules](https://learn.microsoft.com/en-us/windows/apps/develop/media-authoring-processing/screen-capture).
- [SDR white-level units](https://learn.microsoft.com/en-us/windows/win32/api/wingdi/ns-wingdi-displayconfig_sdr_white_level).
