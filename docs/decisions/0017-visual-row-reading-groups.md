# 0017 — Read visual rows independently of OCR fragments

Date: 2026-11-07. The owner reports that all caption words are present but
reading skips words, combines only part of a sentence and jumps between targets.

## Measured cause

Production Medium OCR replay of the supplied full-page image exposes the
15-word caption through four native paragraph targets. The main target omits
`are`, `robot` and `family`; those words are individually discoverable later.
The supplied isolated image divides the same caption across nine targets.
Both curve modes reproduce these boundaries. Measurements used the local
RTX 4090, driver 621.14, and the `reading-groups-20261107` diagnostic build.
File replay uploads only supplied local pixels, without screen capture.

Best-effort export marked every newly recovered word as `approximate_separate`,
even when it fitted inside its original source box. That deliberately excluded
it from horizontal and vertical continuation. Removing that exclusion alone is
insufficient: a recovered word can fill a gap *inside* an existing source
line's bounding interval. Ordering whole source lines then puts that word after
later words already present in the line.

## Decision

- Keep displaced best-effort words isolated. Their drawing location must not
  become evidence about where their source paragraph belongs.
- A recovered word contained in its original source box participates in
  ordinary reading continuation. Approximate drawing alone is not a reason
  to split a confident readable sentence.
- Before vertical continuation, unite same-row interleaved source intervals.
  Preserve the common alignment anchor, monitor separation and column-gutter
  checks. Sort the row's **words** by their source positions when building its
  literal accessible Name; do not concatenate sparse line chunks first.
- Permit nearby compatible rows to align by their left, right or centre
  positions. A short centred caption row must not be bypassed in favour of a
  later long row. Existing spacing, height, overlap and resource bounds apply.
  A real intervening row that fails continuation still blocks a jump to a
  later row in the same reading column.
- Keep a same-Name paragraph's stock provider across changed detector/fallback
  segmentation. Mutual spatial occurrence checks still distinguish duplicate
  paragraphs. Stage fresh geometry and word regions separately; changed text
  gets a fresh provider, and missing text is revoked as before.

The original word coordinates, source-sized glyphs, recognition confidence,
token policy, capture scope, models and kernels are unchanged. This revises
the earlier best-effort rule that *all* newly added words must stay separate.
No new TextPattern, caret, selection or semantic paragraph claim is made.
The established system STATIC Text providers and literal UIA/MSAA Names remain.
There is no new upstream code import.

## Verification and limits

Window-free tests use measured sparse-caption geometry, shuffled input,
centred lines, displaced negative controls, column gutters, monitor boundaries,
resource caps and same-text resegmentation. Supplied-file checks require all
15 caption words exactly once in one target and in independently specified
order. Real private-desktop application checks query every accepted source word
point, complete literal Names and UIA enumeration order. An Auto fixture changes
all eight paragraph segmentations while requiring the same HWND providers.

These checks establish grouping and native API behaviour for the fixtures.
They do not establish real read-aloud delivery or physical flicker. The owner
must test the unchanged caption for 60 seconds with their reading workflow;
Narrator and NVDA speech remain separate acceptance checks. No owner desktop
reservation or Magnifier inspection is used by the private tests.

## Fresh-read phrase split, 2026-11-07

The owner still found `for his family` separate after a manual Refresh. The
new 763 by 340 crop passes in isolation with the preceding implementation,
but putting it into a 3840 by 2160 local-file canvas reproduces the split at
different text sizes and tile positions. The earlier isolated/full-page
fixtures were insufficient to establish that boundary across placements.

The additional causes are geometric. A quarter-height centre restriction
can reject two fragments that already share at least 70% of the shorter
vertical ink band. A row's first fragment also imposed its own height on
all later fragments; a short x-height word then split a compatible chain.
Finally, bounding a row by its most exaggerated fitted or approximate word
can classify the last caption row as a different text size or as overlapping
its predecessor. No missing OCR words are needed to produce these failures.

Row construction now keeps the shared-band alignment anchor independently
of the first fragment's height. A short fragment gets extra height latitude
only when aligned, larger neighbours bracket it. Interleaved source chunks
share that band without moving any of their original word boxes.

Vertical continuation uses the median word centre and height rather than
the outermost drawing bounds. An approximate row with unusual ink height
can use an established neighbouring line pitch only when it has at least two
measurable words, comparable median character advances, bounded height and
overlap, and a mutual nearest row in the same column. Two ordered passes
carry that evidence through consecutive noisy rows; they do not introduce
a cubic search. Genuine size changes, paragraph gaps, displaced words,
ambiguous column neighbours and intervening rows retain separate guards.

Native hit regions, drawing bounds and glyph sizes keep the original boxes.
No individual recognized word is rewritten, inferred, promoted in confidence
or moved to manufacture grouping. This is still bounded geometric continuation,
not a claim of semantic paragraph recognition for arbitrary layouts.

The required checks now include the new crop, reproduced scaled/translated
canvases, seven sets of measured source geometry with shuffled arrival order,
a genuine-font-change negative control, and a private native-app fixture
requiring the complete caption after three consecutive manual Refreshes.
Actual read-aloud acceptance remains an owner check.

The supplemental sweep retains all 80 curve-mode/scale/placement results.
The recognized-text/confidence/line-order digest is identical in every mode
before and after this grouping change. All 49 fully matched modes without displaced fallback words now form
one ordered caption. Two other fully matched modes still have displaced or
severely shrunken word placements and remain split; this change does not grant
their drawing locations paragraph authority. The remaining 29 modes do not
match every reference word, so they cannot establish complete-caption grouping.
Those placement/recognition failures remain recorded in the local
`reading-phrase-20261107` evidence; the sweep is not reported as 80 passing modes.
