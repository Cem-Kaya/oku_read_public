# 0009 — Installed Medium models and two-tier retention

Decision [0020](0020-two-stage-detection-and-recognizer-cascade.md) extends this historical Medium-only model set with optional Tiny/Small accelerators and the Extra models preference.

Date: 2026-11-03. Owner requested direct MSI model download/configuration,
GPU and system-RAM idle timers, and portability including RTX 2060, RTX 3050
variants and RTX 5070 Ti. The Medium models remain the default and only model
size in this build.

## Installation

The per-user MSI includes the application, native helpers, app-local vendor
runtime DLLs, a pinned dictionary and component notices. It includes no ONNX
weights or prepared device plans. Its installer-only custom-action DLL uses
Windows HTTPS networking to download immutable Medium assets and verifies
complete size and SHA-256 before using them.

The original setup checked enabled display adapters, built engines for those devices, then
checks the engines in a fresh process and admits a simultaneous Medium pipeline
under the worker's memory budget. It does not capture the desktop. Activation
uses an owned generation, ready marker and atomic active pointer; normal
rollback restores the previous generation. Cleanup rejects reparse points and
unknown content. A killed installer/service remains an interrupted transaction,
not a qualified successful install.

Decision [0012](0012-unattended-model-install.md) supersedes the requirement to
prepare GPU engines during default installation. Decision
[0030](0030-prepared-model-versions.md) keeps prepared engines across updates. The MSI downloads and verifies
all assets without requiring an attached NVIDIA display. Explicit reading can
prepare missing device engines offline; optional setup-time preparation remains.

Runtime model discovery uses `%LOCALAPPDATA%\OkuRead\assets`; GPU runtime DLLs
come from the installed executable's `runtime` directory. The app and worker
have no downloader. Missing engines can be prepared on a requested read.
Damaged engines still require explicit Repair/setup and are never silently
quarantined or replaced during reading.

The CUDA binary covers SM75, SM86, SM89 and SM120, including the intended
GeForce RTX 20, 30, 40 and 50 families and the specifically requested RTX 3050.
BF16 availability remains a per-device decision; RTX 2060 uses the existing
FP32 path. Architecture coverage does not replace measurements on each actual
device/VRAM variant, driver and display topology.

Accept an active display on integrated graphics when
a suitable NVIDIA capture device is available. Windows identifies the
[monitor to capture](https://learn.microsoft.com/en-us/windows/win32/api/windows.graphics.capture.interop/nf-windows-graphics-capture-interop-igraphicscaptureiteminterop-createformonitor)
separately from the [device for the frame pool](https://learn.microsoft.com/en-us/uwp/api/windows.graphics.capture.direct3d11captureframepool.createfreethreaded).
Prefer the display's own adapter when compatible. Otherwise use an NVIDIA
D3D11 device with one [matching CUDA device](https://docs.nvidia.com/cuda/cuda-runtime-api/group__CUDART__D3D11.html).
The NVIDIA adapter can have no outputs. Each adapter retains
up to two owned textures under one 128 MiB limit so a laptop screen and a
different external display can both reuse their registrations. The application
never maps a captured image to the CPU. Enable
[immediate context protection](https://learn.microsoft.com/en-us/windows/win32/api/d3d11_4/nn-d3d11_4-id3d11multithread)
before starting a free-threaded pool. Reject foreign devices and surfaces
with an unknown producer mutex.

The numeric worker metrics include the count of displays whose frame adapter
differs from the source. For recoverable capture failures they include the
HRESULT and stage (1 item, 2 pool, 3 session, 4 first frame, 5 copy, 6 close).
The app clears the failed read and keeps its models only after the capture
resources are drained, subject to the residency setting. A removed device or
topology change requires fresh inventory.

Check the active path, frame adapter, CUDA ordinal and monitor metadata
again before publishing. Windows and the graphics drivers manage any
cross-adapter transfer before frame arrival. The recorded D3D copy time
covers only the copy into application-owned storage. A missing or failed
monitor still fails the full request. A live, hybrid-device capture remains
a separate hardware qualification step.

## Model memory

Default GPU retention is 60 seconds and system-memory retention is 15 minutes.
Both count from the last completed useful model operation. Auto refresh keeps
GPU models ready while enabled. Active requests prevent eviction; GPU work and
owned frame readers must drain before release.

After GPU eviction, verified serialized model assets can remain in system RAM
to speed reloads. This is not CPU inference, a screenshot cache, or a copy of
GPU activations into RAM. The longer deadline terminates the idle worker and
releases retained assets and runtime libraries. CUDA context memory can remain
until process termination, so GPU-model release does not promise that the
device-global allocation counter becomes zero.

The UI enforces RAM retention at least as long as GPU retention. Only interval,
appearance and these timers are persisted. Auto refresh, Click through and Show
text reset on Close. Retention adds no background inference, image/text files
or runtime network traffic.

## Qualification boundary

Private-desktop and generated-data tests cover timers, acknowledgements,
deadline failure, reload, cancellation and provider lifetime. Numeric fixture
state is not proof of real VRAM residency. Actual installation, repair and
cleanup, installed-layout execution, and owner keyboard/speech acceptance are
separate evidence gates. Signing needs a real publisher certificate; prototype
packages are explicitly unsigned.
