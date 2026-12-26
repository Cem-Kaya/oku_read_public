# Installer publication and CI

`CPU validation` runs on pushes, pull requests, tags and manual dispatches on
GitHub-hosted Windows 2022 runners without CUDA, TensorRT, models or
owner-desktop fixtures (Debug on pushes/PRs, Release on version tags and when
called from `Publish qualified installer`). The audited window-free selection
covers core contracts, workflow policy, asset verification, native snapshot
decoding, drawing/reading layout, capture exposure, control placement and
independence guards. Reports are retained on failure.

The same workflow builds Linux (decision 0028) in an `archlinux:latest`
container with `linux-cpu` (GCC), `linux-clang-cpu`, and `linux-vulkan` (GCC,
SPIR-V shaders and `ncnn` verified on `vulkan-swrast` / Lavapipe). It runs
`tools/linux/setup_arch.sh` and then `tools/linux/build.sh` as an ordinary
user, so only the audited window-free tests in `tools/linux/test_catalog.py`
run. Arch is rolling, so the image is a tag and not a pinned digest, and a
new compiler can fail this job without a source change. A release passes a
tag `ref` and skips the Linux job; the Windows installer never waits for it.

The source stays in the checkout; ephemeral build and test storage stays under
`$RUNNER_TEMP/okuread-work` via `OKUREAD_WORK_DIR` (locally `<repo>/.work/`).
Action revisions are pinned to complete commit hashes. Test jobs have read-only
repository permission.

`Publish qualified installer` accepts an existing version tag and draft release.
It runs Release CPU validation at that tag in parallel with verifying the
draft's x64 and ARM64 MSIs and ZIPs, checksums and manifests, then
runs parallel unattended MSI (`quiet` and `skip`, `/qn`) and running-upgrade
(`fresh-launch`, `quiet-upgrade`, `cancel-upgrade`) shards. Publication requires
complete passing local application qualification with zero skipped tests, clean
private-desktop teardown, installed-layout checks, exact source-file identity
(canonical line endings), matching package hashes, the expected MSI transaction
structure, and unchanged draft asset identity right before publication. The verification job needs write access to read draft assets. Only the
publication job changes the release. Release candidates remain marked as
prereleases unless explicitly chosen otherwise at dispatch.

The release manifest describes actual local GPU evidence. GitHub-hosted CPU
checks do not establish GPU OCR, capture, physical input, visible rendering or
screen-reader speech. Never commit model weights or device engines. The hybrid
MSI ships all four x64 workers. CPU and DirectML share the pinned ONNX
Runtime. CPU uses FP32 graphs and DirectML uses mixed precision. Vulkan uses static ncnn with pinned
models, app-local OpenMP and the system Vulkan loader. All three ship Medium, Small and Tiny and share
the same dictionary. Setup can skip CUDA
downloads when the CUDA probe declines. The CUDA-only package downloads the
pinned Medium and optional Tiny/Small models even without an attached GPU.
No MSI contains TensorRT plans. The first requested CUDA read prepares missing
engines locally and offline. See [decision 0031](decisions/0031-portable-gpu-worker.md).
An update keeps the engines already prepared. Raise a version in
`include/okuread/ocr/plan_version.hpp` only if this release must prepare them
again ([decision 0030](decisions/0030-prepared-model-versions.md)).
`OKUREAD_PREPARE_GPU=1` optionally performs preparation during setup.
Quiet/basic installation has no custom retry/error dialogs; mandatory download failures
return a real failure and roll back. Optional failures complete with Medium.
`OKUREAD_EXTRA_MODELS=0` skips both optional pairs and saves Extra models Off;
absent preserves the saved choice (new users default On) and skips optional
downloads when Off; explicit `OKUREAD_EXTRA_MODELS=1` saves On and downloads. Validate this path separately from GPU OCR.

Turning Extra models On without the optional files retains silent Medium fallback.
Re-run setup with `OKUREAD_EXTRA_MODELS=1`, or use Repair after saving On,
to fetch the optional models.

To prepare a release, finish local application and installed-layout qualification,
build both installed-layout MSIs, and bind their hashes and qualified source files
in the release manifest. Commit that exact source, push its version tag, and
upload the ten assets to a draft release. Dispatch `Publish qualified installer`
with the tag. The release workflow also performs real unattended (`/qn`) quiet
and skip-extra-models installation/uninstallation across parallel shards on
native Windows x64 and ARM64 runners. Each checks installed hashes, decodes a
fixture and recognizes generated text with the CPU worker. CI retains the
MSI logs. No GPU preparation or capture is required for this gate; parallel
running-app transaction shards (`fresh-launch`, `quiet-upgrade`, `cancel-upgrade`)
launch the idle tray. A failed gate leaves the release in draft. Keep failed
local runs; do not replace their evidence with a later passing report.

Signing is separate from checksums: both MSIs are unsigned. No GitHub
artifact attestation is claimed for a binary built and GPU-qualified locally.

The owner-selected icon is embedded in every shipping executable and is used
by the main window, reading document, notification area and MSI shortcut/Apps
entry. Resource checks compare every embedded frame to the ICO without running
the inspected executables. Qualification binds PNG/ICO source assets as binary
bytes; line-ending normalization applies only to text sources.

## Spark and Windows on Arm

Keep the x64 installer on standard TensorRT. Build the native Windows ARM64
installer with the MSVC ARM64 target environment, the Windows CUDA 13.5
cross-compiler, its ARM64 libraries and the TensorRT for RTX 1.8.2.18 ARM64
SDK. Set `CUDA_PATH` and `TENSORRT_RTX_ROOT` for that build process. Configure
`msvc-spark`, then build `oku_read_shipping`. The preset selects SM 12.1
and PTX. Use the [MSI packaging command](../installer/README.md#msi) with
`--arch arm64`, the ARM64 build and CRT, the RTX SDK and its license, and a
separate output folder. Run `verify_msi.ps1 -Arch arm64`. Rename this
package's manifest to `package-arm64-manifest.json` for publication. The x64
manifest retains its original name. Verify the native machine types, CUDA
images and extracted payload independently for each installer.

Both Windows installers include offline DirectML and CPU models. Only the
x64 packages include Vulkan. A Windows ARM64 system without a suitable
NVIDIA driver skips CUDA setup. A native ARM64 installer run on a hosted
Windows runner does not validate Spark graphics or CUDA hardware.

On Linux DGX Spark use native CUDA and standard TensorRT 11.4 with the
ONNX parser and builder resources. Configure and build `linux-dgx-spark`.
Stage the pinned Medium files under `<OKUREAD_CUDA_ASSETS>/models` with a
writable engine cache alongside that folder. Add a non-system SDK's library
directory to `LD_LIBRARY_PATH` for manual runs. The Linux worker currently
accepts generated BGRA files and produces a reading document. It does not
provide live desktop capture. The same worker can be exercised on an x64
NVIDIA development machine with `linux-cuda` and `-DOKUREAD_LINUX_TENSORRT=ON`.

## Portable Windows releases

Use separate installed-layout builds and output directories following the
[Windows packaging commands](../installer/README.md#portable-zip).
The x64 ZIP includes CPU, DirectML and Vulkan. The native ARM64 ZIP
includes CPU and DirectML. Both include app-local Visual C++ runtimes,
offline models and notices. Neither contains CUDA, setup actions or shortcuts.

Keep the original build outputs. In a separate draft directory, copy each ZIP
with its corresponding manifest renamed to `portable-x64-manifest.json` or
`portable-arm64-manifest.json`. Append the two ZIP digests and two renamed
manifest digests to the MSI release `SHA256SUMS` using two spaces between
each lowercase hash and filename. The combined list has nine entries.
The release gate independently reopens the archives, checks the payloads
and verifies their machine types and imports before publication. The
running-upgrade test uses the previous 0.2.36 x64 installer.
The packager checks architecture and imports and verifies each archived
entry against the staged file hashes. Compare the ZIP digest against a
trusted release record before extraction. Check a clean extraction with
developer SDK directories removed from PATH. Record actual target hardware,
driver, worker selection, offline OCR, accessibility and cleanup evidence
separately for each architecture. A cross-build alone establishes no device
coverage. The publication workflow checks the MSI and both portable ZIPs together.

## MSI maintenance and launch


Setup closes OkuRead from this installation folder before validating, replacing
or removing payload files, including upgrades, reinstall, repair and uninstall.
It verifies executable paths and the installing user's SID; developer builds
elsewhere are ignored. The accessible status is “Closing OkuRead”. Setup asks
for Quit, allows 20 seconds to cancel/drain and save preferences, then terminates
remaining installation processes (helpers before the main app), waiting up to
5 seconds per termination. If closing fails, setup stops with “OkuRead is still
running and could not be closed. Close OkuRead from the notification area and
run setup again.” No payload changes have started. Failed or cancelled setup
never launches OkuRead. Existing settings, opt-in startup registration and
model-generation ownership/preservation are unchanged.

Successful full-UI setup offers the stock keyboard-accessible “Start OkuRead”
checkbox on Finish, checked by default. It launches the idle tray using
`--startup`, with no read/capture or engine preparation until a requested read.
Uninstall, failure and cancellation do not offer launch. Basic/quiet fresh
setup does not launch by default. Basic/quiet maintenance restarts OkuRead
only if setup closed it. Alongside `OKUREAD_EXTRA_MODELS` and
`OKUREAD_PREPARE_GPU`, secure public property `OKUREAD_LAUNCH=1` requests launch
on success at any UI level; `OKUREAD_LAUNCH=0` prevents launch and unchecks the
Finish default. Absent preserves the behavior above. The Finish checkbox still
allows the user to decline an interactive launch. Launch uses INSTALLFOLDER as
working directory, creates no console, and does not wait for app exit. The
existing single-instance event prevents a duplicate app. Launch verifies the installing user and session. Default or Limited token types launch directly with the installing user's token.
Full (split-token elevated) setup requires a verified Limited linked token or a
same-user/session interactive shell token; it skips launching if neither is
available. The child identity, session and elevation type are checked before it
runs. A skipped or failed launch never undoes setup: the log and status say
“OkuRead is installed. Start it from the Start menu.” The log records the failing
stage and Win32 code without user names. High integrity alone does not identify
a split token: a UAC-disabled runner can have a Default token.

Standard MSI progress actions use plain descriptions without per-file numeric
placeholders. Model-download progress retains its existing populated status
field. Restart Manager remains disabled in favor of this scoped close action.
The execute-sequence close runs after folder costing and before InstallValidate;
it is omitted only during nested old-product removal, whose processes were
already drained by the new package before InstallFiles. RemoveExistingProducts
remains after InstallExecute inside rollback coverage. Old packages without a
close action are covered by the new package's early close.

## WinGet and installed launch

The quiet and skip shards launch the installed reader with no arguments
after checking that setup left no application running. Both architectures
must reach ready, stay idle for 11 seconds without starting a read, and
exit normally on request. Each disposable runner retains startup stderr.

After publication, use the final per-user MSI product codes, architectures
and SHA-256 values to submit `OkuFlow.OkuRead` to microsoft/winget-pkgs.
Run `winget validate` on the manifest directory. Check catalog availability
separately for each architecture with `winget show --exact --id OkuFlow.OkuRead
--source winget --scope user --architecture x64` or `--architecture arm64`.
Confirm the installer URL in the output. A successful command can still
report that there is no applicable installer. See [decision 0032](decisions/0032-winget-updates.md).
