# 0029 — Shared OCR architecture

Windows and Linux share OCR geometry, text decoding, document layout and
the bounded worker protocol. Each platform owns its capture, UI and
accessibility code. A worker keeps its runtime and device selection local
to its process. The app receives a snapshot and handles cancellation,
reading and drawing independently of the chosen engine.

The Windows workers use CUDA with TensorRT, DirectML, Vulkan or CPU.
The Linux Vulkan and CPU workers currently handle generated offscreen
input. Linux capture, accessibility and desktop integration are pending.

See [Linux development](0028-linux-build.md) and
[worker selection and benchmarks](0031-portable-gpu-worker.md).
