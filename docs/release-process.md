# Installer publication and CI

`CPU validation` runs on pushes, pull requests, tags and manual dispatches on
GitHub-hosted Windows 2022 runners without CUDA, TensorRT, models or
owner-desktop fixtures (Debug on pushes/PRs, Release on version tags and when
called from `Publish qualified installer`). The audited window-free selection
covers core contracts, workflow policy, asset verification, native snapshot
decoding, drawing/reading layout, capture exposure, control placement and
independence guards. Reports are retained on failure.

The same workflow builds Linux in an `archlinux:latest` container with
`linux-cpu` (GCC), `linux-clang-cpu`, and `linux-vulkan` (GCC, SPIR-V shaders and
`ncnn` verified on `vulkan-swrast` / Lavapipe). It runs
`tools/linux/setup_arch.sh` and then `tools/linux/build.sh` as an ordinary
user, so only the audited window-free tests in `tools/linux/test_catalog.py`
run. Arch is rolling, so the image is a tag and not a pinned digest, and a
new compiler can fail this job without a source change. A release passes a
tag `ref` and skips the Linux job; the Windows installer never waits for it.
There is no Linux release yet.

The source stays in the checkout; ephemeral build and test storage stays under
`$RUNNER_TEMP/okuread-work` via `OKUREAD_WORK_DIR` (locally `<repo>/.work/`).
Action revisions are pinned to complete commit hashes. Test jobs have read-only
repository permission.

`Publish qualified installer` accepts an existing version tag and draft release.
It runs Release CPU validation at that tag in parallel with verifying the
draft's MSI, SHA256SUMS, package-manifest.json and release-manifest.json, then
runs parallel unattended MSI (`quiet` and `skip`, `/qn`) and running-upgrade
(`fresh-launch`, `quiet-upgrade`, `cancel-upgrade`) shards. Publication requires
complete passing local application qualification with zero skipped tests, clean
private-desktop teardown, installed-layout checks, exact source-file identity
(canonical line endings), matching package hashes, the expected MSI transaction
structure, and unchanged draft asset identity right before publication. Only the
publication job receives write permission. Release candidates remain marked as
prereleases unless explicitly chosen otherwise at dispatch.

The release manifest describes actual local GPU evidence. GitHub-hosted CPU
checks do not establish GPU OCR, capture, physical input, visible rendering or
screen-reader speech. Models and TensorRT engines are never committed or bundled
in the MSI; setup downloads pinned Medium models and optional Tiny/Small models without requiring a GPU.
The first requested read prepares missing device engines locally and offline.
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
build the installed-layout MSI, and bind its hashes and qualified source files
in the release manifest. Commit that exact source, push its version tag, and
upload the four assets to a draft release. Dispatch `Publish qualified installer`
with the tag. The release workflow also performs real unattended (`/qn`) quiet
and skip-extra-models installation/uninstallation across parallel shards on
disposable Windows runners, verifies all payload/model hashes and retains the
MSI logs. No GPU preparation or capture is required for this gate; parallel
running-app transaction shards (`fresh-launch`, `quiet-upgrade`, `cancel-upgrade`)
launch the idle tray. A failed gate leaves the release in draft. Keep failed
local runs; do not replace their evidence with a later passing report.

Signing is separate from checksums: the current MSI is unsigned. No GitHub
artifact attestation is claimed for a binary built and GPU-qualified locally.

The owner-selected icon is embedded in every shipping executable and is used
by the main window, reading document, notification area and MSI shortcut/Apps
entry. Resource checks compare every embedded frame to the ICO without running
the inspected executables. Qualification binds PNG/ICO source assets as binary
bytes; line-ending normalization applies only to text sources.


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
