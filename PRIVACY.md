# OkuRead privacy policy

Cem Kaya · 25 December 2026

OkuRead reads your screen on your PC. OCR runs offline and sends no
screen images, recognized text or usage data to the developer.

## What OkuRead can see

OkuRead reads the text visible on every enabled display.

Screen readers can access the snapshot until you refresh or close it.
Auto refresh starts off. Pause hides the text and keeps the snapshot.
Close the overlay to clear it.

## What stays on your PC

When the CPU engine is active, OkuRead temporarily copies the captured
image into system memory for recognition and clears its image buffers
after use. GPU engines keep captured images on the GPU.

By default, OkuRead saves no screen images, recognized text or app logs.
Settings, models and GPU files stay in your Windows user profile. Optional
sign-in startup opens the tray app without reading the screen.

In **Settings**, **Include OkuRead text in screenshots** lets
other apps capture the text in screenshots, recordings or screen shares.
It resets when you quit. The separate screenshot testing mode shows an
indicator. Neither option saves a picture. OkuRead excludes its own windows
before each read.

## Windows updates

Starting with version 0.2.38, the installed Windows app asks WinGet once
at launch whether an update is available. WinGet may contact Microsoft's
community catalog. If you choose Yes, WinGet downloads the matching
installer from GitHub. These services can see your IP address and request
details. OkuRead gives WinGet the package ID, installer options, architecture
and, on approval, the version to install. No screen images, recognized
text or reading history go to WinGet. Portable copies skip the check.

## When setup goes online

When provisioning CUDA, setup contacts Hugging Face for OCR models and checks their sizes and
SHA-256 hashes. The download service receives your IP address and the
requested file names. Setup does not capture your screen. GPU preparation
runs locally, usually on the first read.

## When you report an issue

**Report an issue** asks first. If you agree, your browser opens a draft on
GitHub. Opening it sends GitHub your Windows version, GPUs, displays, OkuRead
settings and the status of the last read. It leaves out recognized text,
window titles, file paths and account names. Your browser may keep the link
in its history. OkuRead never submits the draft. If you submit it, the issue
is public.

You can also choose to copy a picture of all your screens to the clipboard.
OkuRead does not upload it. If you paste it into the draft, GitHub uploads it
at once. Anyone with its link can then see it, even if you never submit the
issue.

[Read the policy online](https://okuread.okuflow.com/privacy/) or email
[info@okuflow.com](mailto:info@okuflow.com). Keep private screen content
out of public issues.
