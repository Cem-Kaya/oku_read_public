# 0019 — Read visible pixels on every display

Status: owner decision, 2026-11-08.

Manual and automatic reads use the GPU image of every enabled monitor,
including during games. OCR works independently of the foreground application
and its accessibility provider. This supersedes the capture checks in
decisions 0004 and 0011.

Screen images and recognized text remain on the device. No runtime network
calls, default image/text logging, game input, process injection or game memory
access are introduced. Our own overlay and controls remain excluded before
capture so OCR cannot feed on its previous output. Display/session authority,
Close/Pause cancellation, topology checks and GPU buffer ownership remain.

GPU utilization can increase read latency. Auto continues to run one read at a
time and schedules the next only after completion. GPU load alone is not a
reason to publish an empty result. Existing finite request deadlines and
resource-admission errors remain explicit failure paths.

The non-shipping accessibility probe remains available for generated and
own-window read-aloud/UIA acceptance.
