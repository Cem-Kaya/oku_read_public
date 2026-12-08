# 0012: Unattended model installation

Decision [0020](0020-two-stage-detection-and-recognizer-cascade.md) adds optional Tiny/Small downloads and OKUREAD_EXTRA_MODELS=0. Mandatory download failure still rolls back; optional failure falls back to Medium.

Date: 2026-11-04. Corrects WinGet's failed unattended validation for 0.2.3.

The WinGet service reported a long-running installation that failed; its public
report contains no MSI trace or precise underlying error. The source also made
GPU/display probing mandatory before downloading assets and could emit custom
error/retry dialogs. These paths were unsuitable for headless/basic installation.
The CLA check already passed; its remaining label is stale.

Default MSI installation downloads and verifies all pinned Medium assets and
the bundled dictionary, then publishes the owned asset generation atomically.
It does not start the app, inspect displays, load CUDA or prepare engines.
This is a complete app/model installation on a machine without NVIDIA hardware;
OCR still requires the documented supported GPU/display topology.

`OKUREAD_PREPARE_GPU=1` explicitly requests the existing setup-time GPU probe,
preparation and fresh-process numeric smoke checks. Default is zero. Engine
preparation on a requested installed-app read is entirely offline. Missing plans
may be built from hash-verified local models; damaged plans still fail closed
without normal reading quarantining or replacing them. Startup and optional
model preload do not build missing engines. Development builds do not gain
permission to prepare shared models during ordinary reads.

Deferred MSI actions receive validated UI/preparation flags in CustomActionData.
Only reduced/full UI can offer Retry. Quiet/basic installs perform three bounded
attempts and return the actual failure on exhaustion. Custom errors go to MSI's
information/log channel, leaving final error presentation to Windows Installer.
An overall model-installation watchdog bounds repeated progress/retries. No
unverified assets, fake success exit codes or unprepared GPU-ready claims are used.

Existing atomic activation, rollback, per-user identity checks, model-download
hash/size checks and safe uninstall ownership rules remain in force. GPU engines
are keyed to each device/runtime recipe and are never copied between devices.
Hardware-free unattended install/uninstall, network-failure rollback and first-read
engine preparation require separate runtime receipts from CPU contract tests.
