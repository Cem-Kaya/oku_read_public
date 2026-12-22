# 0027 — Control visibility, original letters and issue reports

On 2026-12-19 the owner asked for a way to leave the controls open while
learning them, to cover original letters by default and to draft a GitHub
issue with a comparison of the screen before and after drawing.

## Controls

Auto-hide controls starts on. The strip hides after five idle seconds
following a successful read. Keep it visible while the keyboard or pointer
is on it, during setup and while Settings or the report question is open.
Turn Auto-hide off in Settings to keep the strip visible.
Show controls remains available from the tray and its configured shortcut.
Minimize controls still hides only the strip. Close overlay clears the
snapshot. Hiding the strip must leave the reading document available.

Cover original letters starts on. A saved off choice must survive a restart.
Older builds omitted the value when off, so a missing entry cannot
distinguish an old off choice from someone who never used the setting.
The settings file now records both `cover_letters` and `auto_hide` as
explicit 0 or 1 values. Old files without these entries take the defaults.
An older build that predates Auto-hide will reject the new line and use
its own defaults if a user downgrades.
The painting and reading rules in [0026](0026-cover-original-letters.md)
still apply.

## Public issue draft

Report an issue asks for confirmation on every use. Cancel leaves the
browser and clipboard alone. A user can share technical details alone or
also request screenshots. The browser opens the public repository's
[new issue form](https://github.com/Cem-Kaya/oku_read_public/issues/new).
The user edits the draft and decides whether to submit it.

Opening the URL sends its contents to GitHub and can leave them in browser
history. Keep the text to a fixed template and selected system, display and
OkuRead details. Leave out recognized text, window titles, logs, file
paths, hardware identifiers and account names. Use Windows display scaling
and text size. Let the user describe any additional zoom.

List the GPU driving each display separately from the GPUs selected by
the OCR worker. The worker reports the adapters selected for the read,
including on a capture failure. Match those to model names locally, only
for a matching request. Never put an adapter identifier in the URL or
infer the OCR GPU from the order of the installed adapters. A failed
capture can show the intended selection even if OCR did not run.

[GitHub's issue URL parameters](https://docs.github.com/en/issues/tracking-your-work-with-issues/using-issues/creating-an-issue#creating-an-issue-from-a-url-query)
can prefill the title and body. They cannot attach local files. GitHub
[uploads an attachment immediately](https://docs.github.com/en/get-started/writing-on-github/working-with-advanced-formatting/attaching-files),
even if the user later discards the draft. On a public repository anyone
with the URL can access it. Removing the Markdown link does not retract
the upload.

For this reason OkuRead prepares both views locally for one optional
paste. It has no GitHub credentials and makes no network request. The
clipboard replaces the previous contents and other applications can
read it. Users should check every display and the retained overlay for
private information before sharing. They can skip the paste and copy
something else to replace the image.

## Screenshot scope

This explicit export is separate from OCR and the ordinary screenshot
switch in [0025](0025-screenshots-with-overlay-text.md). Take a fresh
image of each enabled display with OkuRead excluded. Use the same pixels
for both views, adding the visible drawing planes only to the lower one.
The displayed text can come from an earlier read. The two views describe
the screen at report time. Never initiate OCR, copy an OCR frame to the
CPU, save an image file or start an upload as part of preparing the pair.
The comparison omits the control strip and uses SDR colour. Large
captures can be scaled down to fit the image budget. A failed capture
leaves the user free to retry or open a text-only report.

## Acceptance

Use generated data for formatting, composition, layout and settings
tests. Private desktop fixtures must never take screenshots, change the
system clipboard or launch a browser.

On an explicitly available desktop with safe content on every monitor,
check Cancel, technical details alone, the comparison on the clipboard
and recovery from unavailable capture. Verify the ordinary screenshot
preference before and after, then refresh and check for feedback into OCR.
Check keyboard access, large text, high contrast, Narrator and NVDA.
Keep one document unchanged for a 60-second read with Windows Magnifier
read-aloud, configured by the owner. No public issue or upload is needed
for these checks.
