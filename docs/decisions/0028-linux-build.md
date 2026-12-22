# 0028 — A Linux build, aimed at Omarchy

Status: started on 2026-12-21. There is no Linux release yet. The core library, its
window-free tests, the OCR CUDA kernels, and the vendor-neutral Vulkan compute
and `ncnn` offscreen OCR pipeline build and pass on Linux in WSL. Nothing
has run on an Omarchy machine yet.
There is no Linux capture, overlay, shortcut, tray or screen-reader code, so no
such check exists. The Windows build remains the product.

## Rule

Omarchy is Arch Linux with the Hyprland Wayland compositor.

- **Target.** Omarchy comes first. Packages, compilers and desktop protocols
  follow Arch Linux and Hyprland. Other distributions and compositors are not
  ruled out, but they are not tested.
- **The product rules do not change.** Whole screen of every output in any
  shape and orientation. Magnifier-agnostic: on Linux that covers Hyprland's
  cursor zoom, GNOME Magnifier and KWin's zoom effect, and the independence
  guard rejects their spellings. No game intrusion: no `LD_PRELOAD`, `ptrace`,
  `/proc/<pid>/mem`, injected Vulkan layers or `uinput` input. Everything stays
  on the device. Keyboard-only use and a screen reader (Orca) are
  requirements, not polish.
- **Windows code stays as it is.** Linux code sits in `#ifndef _WIN32` and
  `if(NOT WIN32)` branches beside it, so a Linux change cannot alter Windows
  behaviour. Shared logic is only reorganized, as with `cmake/OcrKernels.cmake`.
- **Build and test in WSL.** `tools/wsl.ps1 -Setup` installs Arch's
  official WSL image as `arch`. Setup installs the packages from
  `tools/linux/setup_arch.sh` (the same list works on Omarchy). With `-User`
  it adds that account to `wheel`, lets `wheel` use sudo and makes it the
  default user. The image's other settings, such as systemd and the Windows
  `PATH`, stay as shipped. Setup restarts a distribution only if it just
  installed it, so it never stops one that is in use. Each run of
  `tools/wsl.ps1`, setup included, then calls `tools/linux/build.sh`.
- **Work directory.** Build trees stay on the Linux file system
  (`~/okuread-work/<checkout>` when the checkout is on a Windows drive). Windows
  drives mounted in WSL lack the symbolic links, FIFOs and inode identity the
  file tests check. Run records go to `<repo>/.work/evidence`, so removing a
  distribution cannot delete them, unless `--work-dir` or `OKUREAD_WORK_DIR`
  names another work directory; then both go there. On Omarchy both default
  to `<repo>/.work`.
- **No test may reach a desktop.** In WSL, `DISPLAY` and `WAYLAND_DISPLAY`
  point at WSLg, whose windows appear on the Windows desktop. Every Linux test
  has `DISPLAY`, `WAYLAND_DISPLAY`, `WAYLAND_SOCKET` and `XDG_RUNTIME_DIR`
  removed (a CTest environment modification, repeated by the test presets and
  the runner); without `WAYLAND_DISPLAY`, Wayland clients would still find
  `$XDG_RUNTIME_DIR/wayland-0`. That is a backstop, not proof:
  `tools/linux/build.sh` runs only the audited window-free tests in
  `tools/linux/test_catalog.py`. The desktop reservation rule applies to
  Omarchy as it does to Windows.
- **Verified files without deny-write.** Linux cannot stop another writer, so a
  read is checked instead:
  - The final symbolic link is refused (`O_NOFOLLOW`, reported like a reparse
    point), and so is anything that is not an ordinary file (`S_ISREG`;
    `O_NONBLOCK` keeps a FIFO from blocking).
  - After the last byte, one more read must find the end of the file, and the
    identity must be unchanged: device, inode, size, modification time and
    status-change time.
  - Consumers keep the bytes that were hashed.
  - Publication normalizes the root lexically and refuses one that is not a
    directory, including a symbolic link spelled with a trailing `/` or `/.`.
    It then works relative to one root
    descriptor opened with `O_NOFOLLOW`, so the root cannot be swapped
    mid-way. It never replaces a name (`renameat2(RENAME_NOREPLACE)`, or a
    hard link where the file system lacks it). It syncs the file and its
    directory, and a failed directory sync is an error.

  Installed models must therefore be root-owned and read-only. Verified model
  files (`model.ncnn.param`, `model.ncnn.bin`, `dictionary.bin`) are read once
  through `read_verified` (never reopened by path after hashing) and loaded
  directly from the verified in-memory byte buffers. Any future TensorRT
  loader would likewise open through a held descriptor.
  SHA-256 comes from OpenSSL libcrypto and random bytes from `getrandom`.

## Vendor-neutral Vulkan + `ncnn` OCR path on Linux (2026-12-21)

Arch Linux's rolling CUDA 13.5 toolchain (`cuda 13.5.1-1`, `cudnn 9.29`,
`onnxruntime-cuda 1.32.0`) and 620.x NVIDIA drivers dropped Pascal (`sm_61`), TensorRT is absent from Arch's official
repositories, and CUDA does not run on AMD GPUs. Linux therefore adopts a **vendor-neutral Vulkan +
`ncnn`** OCR path alongside the existing optional `linux-cuda` preset, keeping
Windows CUDA/TensorRT code unchanged:

- **Shaders (`src/vulkan/shaders/*.comp`):** Ten GLSL 450 compute shaders
  compiled to SPIR-V at build time with `glslc --target-env=vulkan1.1 -O`,
  validated by `spirv-val`, and embedded into C++ headers via
  `tools/linux/embed_spv.py` so shipping binaries need no runtime shader
  compiler. They cover `verified_ocr_hash`, `ocr_detect_input`, the 6-pass
  `ocr_detect_post` (`init`, `connect`, `moments`, `axes`, `extents`, `boxes`),
  `ocr_recognize_rectify`, and `ocr_recognize_argmax`.
- **Portability constraints resolved:**
  - `VK_KHR_shader_atomic_int64` is absent on WSL2's Mesa Dozen (`dzn`). The
    detector moment shader emulates signed 64-bit `atomicAdd` with paired
    32-bit `atomicAdd`s, removing the 64-bit atomic extension requirement.
  - Lavapipe (`vulkan-swrast`) uses subgroup size 8 while NVIDIA uses 32 and
    AMD RDNA 2 uses 32/64. All reductions use workgroup shared memory instead
    of assuming 32-lane warps, so GPU and software Vulkan produce identical
    results.
  - `Context` creates a compute-only `VkInstance` with zero WSI/surface
    extensions, so headless tests can never open or touch a desktop session.
- **Inference (`src/vulkan/ncnn_engine.cpp`, `tools/linux/convert_models_ncnn.py`):**
  Arch `extra/ncnn` (`20261020-4`, BSD-3-Clause) runs all four pinned ONNX
  models (`det/tiny`, `det/medium`, `rec/small`, `rec/medium`) after dynamic-
  shape conversion via `pnnx` (`inputshape=[1,3,544,960]`/`[1,3,320,640]` for
  detection, `[1,3,48,1024]`/`[1,3,48,256]` for recognition). Verified bytes
  load from memory through `load_param_mem` and a bounds-checked
  `ncnn::DataReader` (`BoundedMemoryReader`) with fail-closed SHA-256 and byte-
  size verification (validated via a strict recursive-descent JSON manifest
  parser; release builds must pin the manifest or model digests in code).
- **Known host-transfer boundary (not yet zero-copy):** Today's Phase B
  `OcrPipeline` (`src/vulkan/ocr_pipeline.cpp`) runs Vulkan compute kernels on
  its standalone `Context` and neural-net inference on `ncnn`'s `VulkanDevice`,
  copying intermediate tensors through host memory between them. Unifying both
  onto `ncnn::VulkanDevice` (`ncnn::VkMat` / `ncnn::VkCompute`) and importing
  Wayland DMA-BUF capture frames via `VK_EXT_external_memory_dma_buf` removes
  those host copies and belongs to the Omarchy capture integration step.

## Build and test

The Linux presets have been built and tested in WSL and on GitHub-hosted runners.
Native Linux GPUs have not been tested yet.

```powershell
.\tools\wsl.ps1 -Setup -Vulkan -User yourname # once, then builds linux-cpu; -Location <folder> places the disk image
.\tools\wsl.ps1                               # linux-cpu
.\tools\wsl.ps1 -Preset linux-vulkan          # Vulkan compute kernels + ncnn OCR (vendor-neutral)
.\tools\wsl.ps1 -Preset linux-cuda            # optional CUDA kernels (requires -Setup -Cuda, RTX sm_75+)
```

On Omarchy itself: `sudo bash tools/linux/setup_arch.sh --vulkan --no-upgrade`,
then `bash tools/linux/build.sh --preset linux-vulkan`. Convert pinned ONNX
models with `python3 -B tools/linux/convert_models_ncnn.py --models-dir .work/models --out-dir .work/models-ncnn`.

## What replaces what

Each row lists, in order, the work still to do.

| Area | Windows | Linux (Omarchy) |
| --- | --- | --- |
| Text units | `wchar_t` is UTF-16 | Done. `wchar_t` is 4 bytes, so the reading, snapshot, drawing and control-placement code uses `okuread::text_unit` (`include/okuread/prototype/text_unit.hpp`): `wchar_t` on Windows, so nothing there changes, and `char16_t` on Linux. The wire bytes are the same. Letters and digits of every script are classified with glibc's built-in C.UTF-8 locale; lower-casing covers A–Z only, as MSVC does in the C locale. The decoder self-test is a Win32 tool and stays Windows-only. The recognition-word suite belongs to the prototype engine (next row). |
| OCR engine | TensorRT DLLs found with `AddDllDirectory` | Phase A+B done (`linux-vulkan`): vendor-neutral Vulkan compute shaders (`src/vulkan/shaders/*.comp`) + `ncnn` (`extra/ncnn`, loaded from `read_verified` bytes via bounded reader + pinned dictionary/manifest digests). Measured so far on WSL2 `dzn` (RTX 4090) and CPU `llvmpipe`; targeted for AMD, NVIDIA and Intel GPUs on Omarchy (untested on native Linux hardware yet). Remaining: unify `Context` with `ncnn::VulkanDevice` (`VkMat`/`VkCompute`) to eliminate host tensor copies, seam-window re-detection, and Phase C visual-appearance shaders (`ocr_palette`, `ocr_ink_fit`, `ocr_ink_cover`). |
| Capture | DXGI Desktop Duplication, Windows.Graphics.Capture | Hyprland `ext-image-copy-capture` or `wlr-screencopy` with DMA-BUF frames imported directly into Vulkan (`VK_EXT_external_memory_dma_buf`). The ScreenCast portal is the fallback. Frames stay on the GPU (decision 0002). |
| Own text kept out of a read | `WDA_EXCLUDEFROMCAPTURE` | No Wayland equivalent. The decision 0021 barrier becomes: unmap OkuRead's surfaces, wait for a presented frame without them, then capture. Open. |
| Overlay and controls | Layered, topmost Win32 windows | One `wlr-layer-shell` overlay surface per output, with an empty input region for click-through. Scale and transform come from each output, for any shape or orientation. |
| Shortcut | `RegisterHotKey` (Ctrl+Alt+G) | A Hyprland bind that runs `oku_read --toggle`, or the GlobalShortcuts portal. No key grabbing and no `uinput`. |
| Tray | `Shell_NotifyIcon` | StatusNotifierItem, shown by Waybar |
| Screen reader | UI Automation (Narrator, NVDA) | AT-SPI2 for Orca. Open: GTK4 with `gtk4-layer-shell`, or OkuRead's own AT-SPI objects. |
| Worker processes | `CreateProcess`, job objects | Supervisor primitive done (`src/linux/process.hpp`, `src/linux/xdg_paths.hpp`, `tests/linux_process_tests.cpp`, plus one-shot `tools/linux/worker_main.cpp`): `fork`/`execv` in its own process group (`setpgid`), `waitid(WNOWAIT)` + unconditional `-pgid` `SIGKILL` before reap, cancellable nonblocking `AF_UNIX` `socketpair` stdin (`MSG_NOSIGNAL`), `pipe2(O_CLOEXEC)` stdout + bounded exec-error pipe, `pidfd_open`/`pidfd_send_signal`, `PR_SET_PDEATHSIG(SIGKILL)` + `getppid()` check, fail-closed descriptor isolation, shared-header `ORP3` framing, and `0700` `O_NOFOLLOW` XDG app dir. Persistent worker loop and broker are not started yet. |
| Private UI tests | A private, never-switched Win32 desktop | A headless compositor on a private `WAYLAND_DISPLAY`. Never WSLg or the person's own session. |
| Install | Direct MSI with model download | An Arch package (PKGBUILD/AUR). The installed layout is not designed yet, and `install_paths.hpp` refuses `OKUREAD_INSTALLED_LAYOUT` on Linux. |

## What WSL cannot show

WSLg is not Hyprland, and its windows would open on the Windows
desktop. Capture, the overlay, shortcuts, the tray and Orca therefore need an
Omarchy machine. Record the hardware, compositor version and driver of every
such check.
