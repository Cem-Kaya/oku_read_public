# 0025 — A Settings switch lets screenshots include the overlay text

Status: built in UI council round 7 at the owner's request of 2026-11-30, polished in
round 8, and rewritten in round 9 as one record of the rule as it stands ("History" at
the end). Tested on a private desktop only, also in Windows high contrast and at 225%
text. No owner hands-on, Narrator, NVDA or Magnifier check of this build exists yet,
and no screenshot has been taken with it on a real desktop;
`evidence/ui-council-20261128/r9-fable/OWNER-CHECKS.md` lists what to look at.

## What the owner asked for

"A way to take a screenshot of the screen with the recognized text drawn on top of the
image", corrected the same day: not a "save picture" action, but a switch under
Settings, Advanced, so that ordinary screenshots (Win+Shift+S, Print Screen, any capture
tool) include the text OkuRead draws and the owner can share them. With the switch on
there is no badge: a badge would be in the owner's screenshots.

## Rule

- Settings, Advanced, last row, under its own group name "Screenshots": the stock
  checkbox **Include OkuRead text in screenshots** (Alt+S). Its label wraps inside the
  label column, so opening Advanced does not make Settings wider at any text size.
- It is off at every start. It is not a stored preference: it lives in memory and is
  never written to `settings.txt`.
- On: every OkuRead window (the drawn text, the reading windows, the control strip,
  its hints, Settings and Read document) is given `WDA_NONE` while no read is running, so
  screenshots, recordings and screen sharing show them as they are on screen. The control
  strip is part of what is shown; Minimize controls takes it out of the picture.
- It is the existing `screenshots_allowed()` path, with one difference: no "Screenshot
  testing on" badge, no "(screenshots allowed)" title note and no Settings notice. Those
  three stay with the test-only path (`--allow-screenshots` and the private tray item)
  and nowhere else.
- Reading is unchanged and stays protected. Before every read all own windows get
  `WDA_EXCLUDEFROMCAPTURE` again and are verified, Read document is closed, and the
  composition barrier of decision 0021 flushes once, because capturable windows are a
  recorded exposure. OkuRead's text is therefore never fed back into recognition. After
  the read the windows are capturable again.
- A window that refuses the change leaves every window excluded, and the line says that
  nothing changed.
- OkuRead still saves no image and no recognized text. The picture is made, and kept, by
  the capture tool the person uses.
- What the picture shows is what is on screen. With **Cover original letters**
  (decision 0026) also on, that is OkuRead's reading in place of the original letters,
  so a misread word looks like the original in the picture.

### What Settings says

The line under the checkbox is its state and its announcement (a polite live region);
the checkbox also raises a state change. The words are the same in Windows high
contrast.

- Off: "Off. Screenshots and screen sharing leave out OkuRead's text and controls."
- On: "On until OkuRead quits. Screenshots and screen sharing show OkuRead's text and
  controls."
- Refused: "Could not change this. Screenshots still leave out OkuRead's text and
  controls."
- Help text: "Lets screenshots, recordings and screen sharing show the text OkuRead
  draws. Turns off when OkuRead quits. OkuRead saves no picture."

## Why not kept across restarts

With the switch on, screen sharing and recording tools also show the drawn text, which
can repeat private text from other windows. Starting excluded is the safe default, and
the owner did not object to it. If the owner wants it kept, it becomes one line in
`settings.txt`; say so in this record first.

## Cost while it is on

One composition flush before every read (decision 0021), as with screenshot testing:
about one display refresh. Nothing is added while it is off.

## What leaves the GPU

Nothing is added by this decision. It changes the capture policy of windows only; the
list of what a read brings back is in decision 0018.

## What was checked

- `native_runtime_settings_screenshots` (private desktop, generated text, no capture):
  the checkbox role, name, help and Tab path; Space and Enter; the state-change and
  live-region events and the text they announce; the group name, and that Settings
  keeps its width when Advanced opens; the capture policy of every OkuRead window
  before, during and after reads with the switch off and on; no badge, title note or
  notice; Read document follows the switch without a badge; nothing is written to the
  settings file; off after a restart.
- `native_runtime_settings_options_contrast`, `_225` and `_narrow`: the option reached
  with Tab alone through Advanced, in view when focused, changed with Space and Enter,
  its announced line in view under it, Settings capturable while it is on, no badge or
  notice; in Windows high contrast, at 225% text, and at 225% in a 390 by 640 work
  area where Settings scrolls.

Not checked: a real screenshot on a composed desktop (the owner's desktop was not used),
screen readers, Magnifier.

## History

- Round 7 (`ui-r7-fable`): the switch, from the test-only path, without its badge.
- Round 8 (`ui-r8-fable`): the group name "Screenshots" (before, the option read as part
  of Model memory) and the wrapped label (before, opening Advanced widened Settings).
- Round 9 (`ui-r9-fable`): this rewrite; the note on what a picture shows with Cover
  original letters on; tests in high contrast and at 225% text.

## Related

Decision 0008 (screenshot testing is absent from the release
controls and visibly indicated), decisions 0014 and 0021 (exclusion and the composition
barrier before every read), decision 0026 (cover original letters).
