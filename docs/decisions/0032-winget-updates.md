# 0032. Check for Windows installer updates through WinGet

Accepted 2026-12-25 at the owner's request.

At launch, a non-elevated, registered Windows MSI installation may ask
Windows Package Manager for the exact package OkuFlow.OkuRead through the
winget source. This is an exception for updates only. WinGet may contact
its source. Only fixed package options, the native build architecture
and, for installation, a validated numeric version go to WinGet. Capture,
OCR, reading, user settings and model loading remain local. The portable
ZIP, Linux builds and isolated tests never run the updater.

A version alone is insufficient. Require a newer version with a matching
per-user MSI for this build in the public release repository. A failed
check leaves reading available. Ask once per process when the strip is visible and idle, with No focused.
If a snapshot is already open, offer the arrow and postpone the question
until the controls are shown without a snapshot. Explain the unsigned installer and the
restart. Leave a keyboard-accessible download button beside Report an
issue after deferral. Only Yes starts the pinned WinGet upgrade. Windows
and WinGet retain their own checks and prompts.

## Startup and validation

The [0.2.37 validation](https://github.com/microsoft/winget-pkgs/pull/516530)
installed the ARM64 MSI but observed the main program exit with code 2
when started without arguments. The log does not identify the failing
Windows call. An empty strip can now stay open if Windows cannot exclude
it from screen capture. Report the problem and block reading until
exclusion is verified. Keep the existing protection for populated windows
and the required arguments for worker programs.

The release workflow starts the installed application without arguments
on disposable x64 and ARM64 Windows runners, verifies idle readiness and
requests a clean exit. Private-desktop tests use a synthetic offer and
exercise both choices without running a package manager. They do not
establish actual SmartScreen behavior, speech or a live catalog upgrade.
