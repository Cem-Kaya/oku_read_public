# OkuRead direct MSI

The setup terms and installed `licenses/NOTICE.txt` link to the
[privacy policy](https://okuread.okuflow.com/privacy/) and
[license](https://okuread.okuflow.com/license/). Keep both URLs accessible
without signing in or running JavaScript.

Build `msvc-prototype` in a Release build directory under `.work\build\` (or
`OKUREAD_WORK_DIR\build\`) with `OKUREAD_INSTALLED_LAYOUT=ON` and
`OKUREAD_BUILD_INSTALLER=ON`. Build `--target oku_read_shipping` (the five
shipping executables and `oku_read_setup_actions`), then run `build_msi.py`. Its required arguments
explicitly identify the installed build, global CUDA/TensorRT SDKs, Microsoft
x64 app-local CRT, dictionary, vendor notices, WiX executable and UI extension,
and a new output folder under `.work\` (or `OKUREAD_WORK_DIR`). It never
installs or launches.
`package-manifest.json` binds every payload byte and records imported DLLs.

The MSI is per-user, needs no runtime model download, and offers an optional launch on successful full-UI Finish. Its default deferred action downloads
the six immutable Medium files and four optional Tiny/Small files over HTTPS, checks sizes and complete SHA-256,
copies the bundled verified dictionary and activates the verified assets. No
NVIDIA GPU is required to install. The first requested read prepares missing
plans offline, with an accessible progress card and Cancel. Opting in with
`OKUREAD_PREPARE_GPU=1` also probes GPUs, builds local plans and validates
them in a fresh process during setup. The ordinary model admission and memory
checks still apply. No screen capture is part of setup.

`OKUREAD_EXTRA_MODELS=0` skips both optional pairs and saves Extra models Off
while preserving other settings. Absent preserves the saved choice; new users and upgrades without a saved
value default On. Saved Off skips both optional downloads. Explicit
`OKUREAD_EXTRA_MODELS=1` saves On and attempts both pairs. Each pair needs full size/SHA-256
verification. Optional failures are recorded in the owned generation and fall
back to Medium without a custom failure dialog. Mandatory failures roll back.
`OKUREAD_PREPARE_GPU=1` includes optional engines when available, using runtime
admission limits. Upgrade retains settings and replaces the owned Medium-only
generation; uninstall removes owned optional assets under the same safety rules.

Turning Extra models On without the optional files retains silent Medium fallback.
Re-run setup with `OKUREAD_EXTRA_MODELS=1`, or use Repair after saving On,
to fetch the optional models.

Setup creates OkuRead shortcuts in the current user's Start menu and desktop,
using the selected app icon. The desktop follows Windows' configured location,
including a redirected desktop. Both shortcuts launch the idle controls without
startup or diagnostic flags. Uninstall removes these shortcuts; it does not
remove the desktop folder or other desktop files.

Plans belong to their GPU, runtime, model, precision and profile recipe.
An update copies intact plans of a current version into the new generation, so
the next read prepares only what is missing. Repair prepares them all again.
[Decision 0030](../docs/decisions/0030-prepared-model-versions.md) says when to
raise a plan version.
No developer-machine plan is bundled. The Windows x64 installer targets RTX
desktop, laptop and workstation GPUs. Each native CUDA target (SM75, SM86,
SM89 and SM120) needs its own TensorRT 11.4 builder DLL in `runtime` for
offline first-read preparation. Loading the PTX resource alone can succeed
even when builder creation fails. A missing native file now leads to the
repair instruction. SM75 uses FP32. Driver and free-memory checks still apply.

The `msvc-cuda-release` preset in `CMakePresets.json` is the only list of
shipping CUDA targets. CMake defaults, `packaged_gpu`, `tools/setup_local.py`
and `build_msi.py` read it. The packager reads cabinet IDs from `Package.wxs`.
The `shipping_cuda_targets` test (`tools/cuda_targets.py --check`) checks
both those cabinets and the independent MSI audit against the preset.
Run `tools/setup_local.py` to generate the expanded
`local-assets-v3.json` when using the pinned SDK archive. The older inventory
only covered SM89 and PTX. Verify each new package with `verify_msi.ps1`.
Test first-read preparation with an empty plan cache and no SDK on PATH,
then reload the plans in a fresh process. Record actual hardware coverage
separately from the set of packaged architectures.

GPU setup and the worker select an NVIDIA device independently
of which GPU drives each monitor. A laptop panel can stay connected to Intel
or AMD graphics. The frame pool, owned texture and CUDA registration all use
the selected NVIDIA device. No application-side CPU image copy is used.

For hardware qualification, test the internal display on its own, an
external NVIDIA-driven display, and both together. Verify Read and Refresh
on each enabled display, including after unplugging the external display.
Check that a topology change mid-read keeps the previous document and that
a subsequent Refresh reads the new layout. This check requires the user's
desktop to be available. Generated textures exercise GPU interop alone.
Include a cold read and warm refreshes with SDR and, if available, HDR.
The numeric latency report includes `HybridMonitors`, which should
include the integrated panel. Treat time to the first Windows frame and the
subsequent owned-image copy as separate measurements.

Rollback is registered before model mutation. A prepared generation activates
only after validation and a ready marker. Failed installs restore the previous
generation. Cleanup never follows reparse points or deletes unrecognized
files. Major-upgrade removal must not delete the replacement's models.

The runtime uses `%LOCALAPPDATA%\OkuRead\assets\active.txt`, not developer
drive letters. The UI stores the refresh interval, appearance, GPU and RAM
retention, Extra models, Cover original letters, Auto-hide and customized
global shortcuts in `settings.txt`. The app saves no screenshots or recognized
text. Report an issue can open a GitHub draft in the default browser after
confirmation and optionally copy a comparison image to the clipboard.
Networking code remains confined to the installer custom-action DLL.

Start with Windows is off by default and uses a separate per-user Run value,
not `settings.txt`. Its `--startup` launch opens only the tray, with models on
disk until a read. The successful uninstall commit removes the Run value only
when it matches this installation's executable. Major upgrades preserve it.

The 0.2.1 prototype passed actual install, repair, download cancellation, engine
preparation cancellation, major-upgrade cancellation, successful upgrade,
uninstall and clean reinstall on the RTX 4090 / driver 621.01 machine. Upgrade
removal runs after `InstallExecute`, inside the transaction; all 24 component
identities and key paths remain stable. Cancellation preserves the previous
registered product, application and active models. Commit and uninstall reclaim
recognized owned generations, including interrupted setup folders, while
preserving unknown content. The final reinstall's 23 payload files match the
package manifest and its two engines pass setup validation.

Eight installed-layout private-desktop cases pass with developer PATH entries
removed, including generated Medium OCR and positioned reading. A separate real
worker test proves GPU release, retained verified assets in RAM, and worker
unload without inference or capture. These checks do not establish real speech,
physical input, every display topology, or qualification on other GPU variants.
Owner keyboard/speech acceptance remains outstanding.

The MSI is unsigned until a real owner signing certificate is supplied through
the build/signing environment; no generated or fake publisher identity is used.

GitHub CPU checks and the draft-to-release publication gate are described in
[the release process](../docs/release-process.md). They verify source and package
identity without claiming GPU or screen-reader acceptance on hosted runners.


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
