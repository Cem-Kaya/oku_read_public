# 0019 — Read visible pixels without password queries

Status: owner decision, 2026-11-08.

The owner explicitly requested complete removal of automatic privacy/password
checks and password-field skipping. This supersedes the capture-boundary UIA
password policy in decisions 0004 and 0011.

Every enabled monitor is read from its GPU-owned screen image. A foreign
application's accessibility support, password properties, foreground identity
or ability to respond to UIA calls is not a prerequisite for OCR. The runtime
does not launch a password helper, inspect password properties or construct
password/unknown-window masks. This applies equally to manual and automatic
reads, including games. OCR describes the pixels actually displayed; it does
not query a control's underlying value.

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
own-window read-aloud/UIA acceptance; it contains no password-query mode.
