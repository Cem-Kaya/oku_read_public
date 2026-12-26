# OkuRead

<img src="assets/okuread.png" width="96" height="96" alt="OkuRead: a picture, speaker, sparkle and magenta magnifier">

OkuRead makes text in screen images available to screen readers. It creates a
whole-screen OCR snapshot and can display replacement text at its source
positions. Reading text remains available when replacement text is hidden.

[Download the Windows installer or portable ZIP](https://github.com/Cem-Kaya/oku_read_public/releases)
or [report a problem](https://github.com/Cem-Kaya/oku_read_public/issues).

[Website](https://okuread.okuflow.com/) · [Privacy](https://okuread.okuflow.com/privacy/) · [License](https://okuread.okuflow.com/license/)

Install from the WinGet community catalog with
`winget install --exact --id OkuFlow.OkuRead --source winget`.
[Catalog releases](https://github.com/microsoft/winget-pkgs/tree/master/manifests/o/OkuFlow/OkuRead)
can lag behind GitHub and may differ by architecture.

Starting with 0.2.38, the installed app asks WinGet about updates at
launch when running without administrator privileges. If a newer MSI is available for this architecture, choose **Yes**
to install and restart, or **No** to keep reading. The yellow download
arrow next to **Report an issue** lets you return to the offer. Use Tab
or Alt+N to reach **Install OkuRead update**. High contrast uses Windows
colors. Portable copies do not check for updates.

## Install

Choose a package for your Windows 11 PC. Open **Settings → System → About**
in Windows to check your system type.

| Package | When to use it | Available OCR engines |
| --- | --- | --- |
| x64 MSI | Install or upgrade on an Intel or AMD PC. Recommended for NVIDIA RTX. | CUDA with TensorRT, DirectML, Vulkan, CPU |
| ARM64 MSI | Install on Windows on Arm, including Snapdragon PCs. RTX Spark acceleration is experimental. | CUDA with TensorRT for RTX on RTX Spark, DirectML, CPU |
| x64 portable ZIP | Run from an extracted folder on an Intel or AMD PC. | DirectML, Vulkan, CPU |
| ARM64 portable ZIP | Run from an extracted folder on Windows on Arm. | DirectML, CPU |

For a ZIP, extract the entire archive into a new folder and start
`oku_read.exe`. Keep its files together. Quit any running copy of OkuRead
first. Portable and installed copies use settings in the same Windows profile.

Both MSIs install for the current user. All four packages include the offline
Medium, Small and Tiny models. On compatible NVIDIA systems, setup also downloads and
verifies CUDA models, including optional Tiny and Small models by default.
The first CUDA read prepares missing TensorRT engines locally.

Setup closes a running OkuRead from its own installation folder before updating,
repairing or removing it. After a successful interactive setup, the checked
**Start OkuRead** box on Finish starts OkuRead in the notification area without
starting a read.

| Setup property | Effect |
| --- | --- |
| `OKUREAD_EXTRA_MODELS=0` | Skip the optional models and save Extra models Off |
| `OKUREAD_EXTRA_MODELS=1` | Download the optional models and save Extra models On |
| `OKUREAD_LAUNCH=1` / `0` | Request / prevent starting OkuRead after successful setup |
| `OKUREAD_PREPARE_GPU=1` | Prepare GPU engines during setup instead of on the first read |

When a requested read needs to prepare engines, a compact **One-time setup for
this GPU** window shows component progress and explains that preparation can
take several minutes. Cancel or Escape stops the request; completed
engine files remain reusable. Cached reads skip this window. Preparation stays
offline. Updates keep the prepared engines unless a release has to change them;
**Repair** prepares them again.

OkuRead is currently unsigned. Verify the installer against the SHA256SUMS
published with its release. Included NVIDIA and other third-party components
retain their own license terms, which are included in the installation.

## Requirements and current limits

- Windows 11 with Windows Graphics Capture and a working display driver.
  The CPU engine also requires screen capture support.
- DirectML needs Direct3D 12, Shader Model 6 and FP16 support. Vulkan needs a
  compatible driver with support for sharing images with Direct3D 11.
- CUDA with TensorRT needs a compatible NVIDIA RTX GPU and driver.
- Hybrid laptop support remains experimental. The built-in panel can
  stay connected to Intel or AMD graphics. The CUDA engine asks Windows to deliver
  the screen image to the NVIDIA GPU for recognition. This still needs a
  live check on a laptop with both GPUs. If any enabled display fails,
  OkuRead reports the failure and preserves the last completed snapshot.
- Starting with 0.2.33, the installer includes the native TensorRT files
  for RTX 20, 30, 40 and 50 series GPUs, including the RTX 5070 Ti.
  GPU testing covers the RTX 4090. The ARM64 installer includes CUDA 13.5
  and TensorRT for RTX 1.8 components for RTX Spark. Physical testing on
  RTX Spark, Qualcomm GPUs and other GPU families is still needed.
  Linux DGX Spark uses a separate offscreen worker for development.

## Use

- **Settings → Advanced → OCR engine** lets you select a compatible engine.
  Unavailable choices are disabled. Automatic tries the engines in the order
  listed for your package.
- **Settings → Include OkuRead text in screenshots** lets screenshots and
  screen sharing include the overlay. This setting resets when you quit.
- **Ctrl+Alt+G** opens a new snapshot or closes the current overlay by default.
- **Refresh:** take a whole-screen snapshot without selecting an app. With Auto
  off this runs once. With Auto on, the configured timer continues. If a
  read times out, the most recent queued Refresh can still run.
- **Pause / Resume:** remove or restore the snapshot's visual and accessible text.
- **Settings → Advanced → Read document:** open the snapshot as a reading
  document, or use Ctrl+Alt+T.
- **Auto:** refresh automatically; off by default. Settings includes As fast as
  possible, 2 FPS, 5 FPS and 15 FPS targets alongside the longer intervals. Reads
  run one at a time; actual speed depends on the GPU and screen content.
- **Settings → Start with Windows:** opt in to starting in the tray. Models stay
  unloaded until the first explicit read.
- **Settings → Use extra models for faster reading:** on by default for CUDA. Uses the
  smaller Tiny/Small models alongside Medium and more GPU memory; off uses the
  Medium-only path. Reading can differ slightly between the two.
- **Settings → Cover original letters:** on by default. Draws a fill behind the
  replacement text so the original letters underneath no longer show through.
  Off draws only the text.
- **Settings → Auto-hide controls:** on by default. The strip hides after five
  idle seconds following a successful read. Turn it off to keep the strip visible.
- **Minimize controls:** hide only the strip. Replacement text and Auto remain
  active; Ctrl+Alt+O restores the controls.
- **Report an issue:** after you confirm, opens a draft issue in your browser with
  OkuRead, system and display details. It can also put a before-and-after picture
  of your screens on the clipboard. Nothing is posted until you submit the draft.

The controls follow Windows virtual desktops. Switching clears the previous
desktop's positioned text and cancels its pending read. Auto On reads the new
desktop; Auto Off waits for Refresh. Paused and minimized states are preserved.

Automatic reads retain unchanged replacement text and reading targets to reduce
flicker. Text recognition, visual placement and accessibility grouping remain
separate so text can be read even when it cannot be drawn precisely.

The installer creates desktop and Start menu shortcuts. The app, notification
area, taskbar, executables and installer use the same OkuRead icon.

Use **Settings → Keyboard shortcuts** to reassign a shortcut. Choose the
action, modifiers and key, then activate **Apply shortcut**. If another app
has the new shortcut, OkuRead keeps the previous assignment. **Reset all
shortcuts** restores the defaults together. Read document navigation keys
remain fixed.

| Action | Default shortcut |
| --- | --- |
| Toggle overlay | Ctrl+Alt+G |
| Read document | Ctrl+Alt+T |
| Refresh | Ctrl+Alt+Shift+R |
| Pause / Resume | Ctrl+Alt+Shift+P |
| Auto on / off | Ctrl+Alt+Shift+A |
| Click through on / off | Ctrl+Alt+Shift+C |
| Show text on / off | Ctrl+Alt+Shift+T |
| Settings | Ctrl+Alt+Shift+S |
| Show controls | Ctrl+Alt+O |

Closing the overlay keeps OkuRead in the tray. Quit exits the application.
For a reading check, keep one snapshot unchanged for at least 60 seconds.

## Privacy

Screen capture and OCR processing stay on the computer. WinGet may
go online to check for updates. OkuRead does not save images, recognized text or
product logs by default. CPU mode briefly holds a copy of the captured image
in system memory. Setup downloads models for CUDA when needed. Report an issue opens
your browser, which sends the drafted details to GitHub. Its picture stays on the
clipboard unless you paste it. GitHub issues are public. See the
[privacy policy](PRIVACY.md) for details, including how to control screenshots.

OkuRead reads the text visible on every enabled display.
It excludes its own windows from capture to avoid reading its previous output.
OkuRead waits for Windows to compose the screen before a read only on its first
read and when one of its own menus, Settings or reading document may have been
visible without that exclusion.

## Source code

This repository holds the OkuRead source code and the official Windows
installers. OkuRead builds on 64-bit Windows with Visual Studio 2022 or 2026 (MSVC),
CMake, Ninja and Python 3.11+. The NVIDIA application build also needs a global
CUDA Toolkit (12.9+, via `CUDA_PATH`) and TensorRT SDK (via `TENSORRT_ROOT`).
See the [Windows and Linux OCR backend guide](docs/decisions/0031-portable-gpu-worker.md)
for build requirements, benchmarks and hardware limits.
The `msvc-cpu` preset builds and tests the core and Win32 front end without either.

The CMake presets write build output under `.work/build/<preset>` inside the
checkout (gitignored, overridable via `OKUREAD_WORK_DIR`). From a Visual Studio
developer PowerShell prompt:

```powershell
cmake --preset msvc-cpu
cmake --build .work/build/msvc-cpu
ctest --test-dir .work/build/msvc-cpu -L '^window-free$' --output-on-failure
```

Two independent benchmarks measure [word recognition, reading order and
latency](tools/bench/README.md) and [how accurately replacement letters fit
the original text](tools/bench/RERENDER.md). Both use generated images and run
without desktop capture. They run separately from the release checks.

Design notes are in [docs](docs/core-implementation.md) and the
[decision records](docs/decisions). Installer packaging and publication are
described in [installer/README.md](installer/README.md) and the
[release process](docs/release-process.md). OkuRead reuses parts of
[OkuFlow](https://github.com/Cem-Kaya/okuflow-public); see
[third_party/okuflow](third_party/okuflow/PROVENANCE.md).

## License

OkuRead is free software under GPL-3.0-only with an additional permission for
linking NVIDIA runtime components. See the [full terms](LICENSE). A commercial license
and support are also available; see [COMMERCIAL.md](COMMERCIAL.md).
Contributions are accepted under the [contributor license agreement](CLA.md).
Third-party components keep their own license terms.
