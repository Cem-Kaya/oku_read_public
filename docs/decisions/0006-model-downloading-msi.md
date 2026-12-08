# 0006: MSI installs and configures the Medium models

Status: owner requirement, 2026-11-03. Implementation and install acceptance
remain pending.

The owner chose an installer that downloads and configures the required
models. They clarified that this must happen during the MSI installation,
rather than installing only the application or requiring a separate manual
model-setup step after launch.

The installed application must be ready to use the Medium detector and Medium
recognizer. A smaller model may be an explicit option later; it must not
silently replace Medium. Model downloads need accessible progress,
cancellation, retry and actionable errors, with pinned artifact verification
and bounded cleanup of an incomplete installation. Hardware-dependent engine
preparation and asset-path setup belong to this installation/configuration
flow.

Setup-time model downloading is authorized. Normal capture, OCR, recognition
and reading remain entirely local and the application runtime makes no
network calls. Captured frames and recognized text are not installer inputs.

Bug fixes have priority over further inference optimization. UX, accessible
controls and this installation path are the next product focus; general
fresh fivefold latency is no longer the current optimization target.
