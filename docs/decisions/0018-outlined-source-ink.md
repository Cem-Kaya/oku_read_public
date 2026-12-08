# Outlined source text: measure glyph cores and keep their surface

Status: the original decision, and the amendments of UI council rounds 7, 8 and 9,
rewritten in round 9 as one record of the rules as they stand. "History" at the
end lists what each round added. Decisions 0025 (screenshots) and 0026 (cover
original letters) refer to this record for everything that leaves the GPU.
Checked with generated pages, supplied files through the private file
diagnostic, and private-desktop tests. Physical display output and
Magnifier/Narrator/NVDA speech need the owner's separate acceptance check.

## Context

The owner reported uneven replacement sizes and shifted words after the
caption-grouping changes. Comparing 80 saved supplied-file modes between the
two latest qualified grouping builds found identical source fits, exported
word boxes, rendered ink bounds and colour measurements. This establishes
that comparison only; it does not establish physical scanout equivalence.

The supplied caption also reproduces older fitting problems. A two-colour
measurement can select the dark outline of a light glyph on a grey surface.
Pruning that connected outline can leave only a small part of a word. An
incomplete or refused fit uses the existing approximate drawing path; its
detector rectangle can be much taller than the actual letters. Nearby rows
can also contribute a detached stroke to a word that cannot contain an accent.

The owner's request of 2026-11-30 (rounds 7 to 9) added display lettering:
hand-lettered dialogue with mixed sizes, thumbnail titles, captions drawn over
photos.

## Rules

### 1. Outlined cores (the original decision)

- Detect a light core only in the word's own GPU-resident source pixels.
  Require a measured dark outline, an intermediate measured surface, at least
  eight light samples, opposite-side dark-rim support for at least 70% of
  light samples, and at least 24 luma levels of core/surface contrast.
- Keep the measured surface colour. Substituting the outline as the surface
  misclassifies actual grey counters and gaps as foreign ink.
- Fit qualified bright cores using actual compatible foreground samples.
  Allow bounded convergence up to twice the sampled row count, capped at
  256 passes. Other palettes retain their 64-pass cap. Incomplete propagation
  still supplies no precise drawing authority.
- Exclude detached components only for ASCII letters/digits whose literal
  cannot contain them. Lowercase i/j, Unicode and punctuation retain detached
  marks. Bound detached-mark distance by the measured dominant ink band,
  rather than the padded detector rectangle. Preserve real accent controls.
- A palette-confirmation search must extend beyond its unchanged accepted
  band error. Increase its search padding to 25% of measured ink height;
  acceptance remains within its existing 20% band error and requires a
  complete, unclipped fit in that word's own pixels.

Correct fits exposed two caption-grouping regressions in the wider sweep:
the endpoint word `cuz` has only x-height letters, while its neighbours have
ascenders and descenders. Such a short endpoint can join a shared ink band
only with two larger peer words, comparable median horizontal character
advances (ratio at least 0.8), and a height ratio of at least 0.45. Other
font-size changes, single-word headings, column gutters, displaced words
and monitor boundaries retain their existing guards. The measured source
geometry from both failures is retained as shuffled-order regression data.

The original decision changed no model, dictionary, confidence, recognized
literal, native wire format, glyph painter or retained-overlay rule. Rules 2
to 4 below did change the fit receipt, the wire and the painter; what they
added is listed under "What leaves the GPU". Runtime capture, privacy and
cancellation rules remain as they were.

### 2. Separated letters of display lettering

A complete fit may return a one-to-one sequence of separated ink bands for
2–16 ASCII letters. The GPU fit uses its retained foreground cells inside the
accepted row span. It reduces each occupied run of columns to a left, right,
top and bottom edge, quantized to 0–255 in the fitted quad. Intersecting
runs, count mismatches, short fragments and fitted heights outside 25–240
source pixels supply no layout.

One interior ASCII apostrophe, or a final exclamation mark, may be part of
the sequence in words of at least four characters. The CPU supplies the mark
position in the existing fit request; the GPU returns the same four quantized
coordinates per accepted band. A raised apostrophe can be shorter than a
letter. A trailing exclamation mark can exclude peripheral columns below its
neighbours' baseline.

Drawing uses the measured horizontal centres for deliberately spaced letters.
When two or more shorter capitals or short ascenders and a tall initial share
a lower edge, it may draw capital shapes on their median baseline. For
all-capital literals the tall tier can occur anywhere in the run. The painter
fits two measured capital heights against the selected weight's own outlines
before considering a condensed face. A slightly sloping baseline is allowed.
An in-place approximate drawing that retains at least 90% of each original
fitted dimension can carry the original tall initial's bands mapped into the
available rectangle; the drawing remains approximate.

Round 9 display lettering (`ui-r9-astra-a`):

Tracked letters use the measured top and bottom of each band at the selected
font weight. For a broad capital I in mixed-size lettering, a wider top and
bottom than middle in the word's existing ink mask selects a barred glyph.
For outlined lettering on uneven backgrounds, the painter can move separated
parts of its generated glyph run by whole pixels to better fit the interior
of that same mask. The existing word edges anchor the fit. The parts keep
their order, spacing of at least one clear column and alpha values. A move
that changes the visible word bounds, including its outline, is discarded.
Sampling uses the word's position within a padded mask. This uses the bounded mask already
available with either cover setting. It adds no GPU readback and leaves the
reading document and its text intact.

The painter also uses clear columns in the padded mask to locate word
boundaries. On uneven paper, a wide source gap near a font glyph boundary
can divide one recognized token into shaped drawing runs. Each run fits
between its own ink edges. The middle 80% of the measured paper grid must
span at least 48 levels in one colour channel before refitting a run. This
keeps an accurate ordinary word fit on paper with isolated outliers or
low-contrast texture. Interior letter registration limits how far it
can open the space between neighbouring pieces.

The mask kernel measures clear columns at both ends of the original word
before growing the cover. For small text it checks source contrast against
the measured ink and paper. For larger text it counts samples close to the
measured ink colour. Two four-bit insets occupy one previously reserved
byte of the 20-byte OIC2 header, with flag bit 1 indicating their presence.
The GPU readback size, wire length and stream waits stay the same. Earlier
records have zero insets. Re-anchoring drops the measurements. The painter
uses these bounds to keep the fringe of small flat text translucent over
source paper and to bound the search for caption word spans.

These rules affect the visual plane only. The original recognized literal
remains the authority for reading and UI Automation.

### 3. Seeded core measurement

After fitting, outlined words at least 25 pixels tall, smaller chromatic
outlined words, and large dark or chromatic simple letter runs can use a
bounded region grow inside the fitted grid. An outline must differ from the
paper by more than one growth radius plus the eight-level separation margin
(84 channel levels). Soft shadows that fail this contrast check retain the
previous measurement. Strong seeds match the measured foreground within 22
channel levels and belong to retained ink. Four parallel four-neighbour steps
admit pixels within 76 levels that also favour the core over the paper and
measured rim. Sparse seed support, a large change in mass, or coverage over
three quarters of the fitted box keeps the two-class measurement of rule 1.
The fit and OCR have already completed before this measurement runs.

Accepted cells supply the area, exposed edges and separated column bands.
The foreground colour averages the strong seeds. The rim colour averages
outline-compatible neighbours of the grown core when eight or more are
available. Outlined cores can supply bands from 16 pixels tall. If growth
bridges letters, two progressively stricter seed-column tests can separate
them. Drawing requires a complete band for every letter. The four working
bitmaps reuse existing block-local shared memory on the GPU.

Since round 9 this measurement and the ink mask of decision 0026 are one mask
per word (`ui-r9-astra`, `evidence/ui-council-20261128/r9-mask-interface.md`).
A fit trial keeps its measured ink on the GPU, in a bounded device arena of 4 MiB
reserved with the models. After the retries the selected fit's ink is the
measured stroke; for an accepted seeded core it is that core. The cover of
decision 0026 projects this ink into its rectangle instead of growing a second
region. No oriented seed plane crosses to the CPU. When the arena is exhausted the
word's fit is replayed for its numbers alone and it gets no cover record. In
round 8 the two were computed separately; both come from the owner's flood-fill
idea.

### 4. The row colour vote

An outlined caption word can be measured inside out: its dark rim taken as the
ink and its light core as the paper, so it is drawn dark in a row of light
words. A neighbour's colour is otherwise never painted into a word that has
its own measured colours, because selected or highlighted text really is dark
on a light box inside such a row. The vote (`vote_row_colours`,
`include/okuread/prototype/text_style.hpp`) recolours a word only when all of
these hold:

- at least two words with a GPU-confirmed outline sit on its row or in its
  caption block and agree on ink and rim colour;
- its measured ink is their rim colour, its measured paper is their ink
  colour, and their ink and rim differ clearly in brightness;
- the paper ring of decision 0026 was measured and shows that the colour the
  word calls paper does not surround its box (at least 48 levels away at the
  85th percentile). A word that is dark on a light box has that box around it
  and keeps its own colours.

The word then takes the nearest agreeing word's ink, paper and rim. It loses
what was measured with the swapped colours: its flat-paper mark and its ink
mask (so the cover option of decision 0026 leaves it as it is), and it gives
no stroke weight vote, because its stroke was measured on the rim. Its fit,
box and recognized text do not change. The vote runs on the CPU over numbers
that already left the GPU.

## What leaves the GPU

No source image is copied to the CPU. This is the complete list of what one
read brings back about a recognized word, for this decision and for decision
0026. Each item is bounded, lives in memory only as long as the drawn text,
and is never written to disk. None of it contains recognized text.

| What | Size | Rule |
|---|---|---|
| Fit receipt: the fitted quad, completion and reason; ink area, exposed edges and sample step (stroke weight); the letter bands (a count and up to 16 bands of four quantized edges); the core colour and the rim colour | 144 bytes per downloaded fit, including retries and empty layouts | Rules 1 to 3 |
| Colours: ink and paper; since round 7 also the outline colour, whether an outline was measured, and its width | 48 bytes per word (28 before round 7) | Rule 1 |
| Paper spread: how flat the paper is in the two pixel rings outside the word's box | 1 byte per word | Decision 0026 |
| Ink mask: one bit per pixel of the word's cover rectangle (the drawn box padded by a few pixels), a background grid of at most 1,024 colours, and on paper that is not flat one fill colour per masked pixel | one record per word with measured colours; bounds per read and per message in decision 0026 | Decision 0026 |

The letter-band and seeded-core measurements return numbers only: no image,
column histogram, per-pixel mask or component labels. The ink mask of decision
0026 is the only per-pixel data that reaches the app, and it stays inside
word boxes.

The fit receipt uses the existing fit readback and its synchronization. Its
size by round: 48 bytes before round 7; 128 bytes with the merged round 7
letter bands and stroke numbers; 136 bytes with round 8's two packed
four-byte colours (each with a presence bit); 144 bytes in round 9, with a
signed 32-bit offset into the device arena and padding. That offset is private to
the worker: no new shape information is sent to the app.

On the wires between worker, app and overlay: an accepted letter costs four
bytes, signalled by existing flag fields. A word with a measured stroke
weight or outline costs four bytes in a style trailer (weight tier, outline
colour and width), sent only when some word has one. The projected source-line flags use
bit 0 for a quad, bit 1 for bands and bit 2 for bands from an accepted grown
core (bit 2 only with bit 1). Bands without a quad are valid only for an
in-place approximate word. A cut or moved drawing carries its source box in
quad slots it does not otherwise use. The paper spread travels in the unused
high byte of the word's colour-valid field, and the ink masks as a trailer
(both in decision 0026).

## Verification and limits

The source-size gate uses independently annotated word intervals on the
supplied original PNG and measures its light-core extents. It checks actual
native raster bounds, colour, displacement, source-relative height and centre
positions over five sizes and multiple tile placements. It does not assert
that a substituted font has identical letter shapes. Font/CTC latitude is
explicit in the test: height ratio 0.7–1.3 with two physical pixels of raster
rounding latitude, horizontal centre error at most
12% of word width or four scaled pixels, and vertical centre error at most
20% of word height or three scaled pixels.

Generated GPU cases cover outlined cores, ordinary dark text, an unoutlined
highlight, white paper, unoutlined light text and inverse outlined text.
Existing real-source caption, palette failure, accent, foreign-stroke,
identifier and tile-seam checks remain. A private fixture suppresses only
the outline-palette measurement to retain coverage of the established
independent palette-confirmation failure path.

An actual raster comparison additionally requires that grouped/packed drawing
and individual source-line drawing produce identical pixels, including
approximate and projected words at negative desktop coordinates.

The row colour vote has a window-free unit test
(`native_snapshot_decoder_unit`): it recolours the inside-out word with ring
evidence and drops its ink mask; it leaves a dark word on a light box, a word
without a measured ring, a word of another line far away and a word whose
paper is not the row's ink; it needs two agreeing outlined words. On the
frozen corpus of 58 pages it fired on 2 generated pages (4 words) and on none
of the owner's four target images (round 8).

The exploratory sweep retains conflicting/compound recognition cases
separately. A complete but competing OCR observation can still claim another
word's pixels and force a small or displaced fallback. A proposed exact-text
duplicate-selection experiment did not fix the supplied conflict and was
removed; its failed evidence is retained locally. Round 8 grouping reads a
second recognition of the same ink once inside its phrase
(`evidence/ui-council-20261128/r8-final/README.md`); this decision does not
invent word boundaries, discard conflicting readings or claim every placement
passes.

Physical display output and Magnifier/Narrator/NVDA speech require the owner's
separate acceptance check. Keep an unchanged caption for 60 seconds. No
Magnifier state is queried and no owner-desktop input is sent by private tests.

## History

- Original decision: rule 1, the caption-grouping guards, the verification.
- Round 7 (`ui-r7-astra`): rule 2, letter bands for 2–16 ASCII letters; the
  fit receipt grew from 48 to 120 bytes.
- Round 7 (`ui-r7-neon`): stroke numbers in the fit receipt (128 bytes
  merged), the outline colour and width beside the ink and paper colours,
  and the style trailer. No amendment was written for them then; they are
  listed here for the first time.
- Round 8 (`ui-r8-astra-a`): the apostrophe and the final exclamation mark;
  two capital heights fitted before a condensed face; bands kept by an
  in-place approximate drawing.
- Round 8 (`ui-r8-astra`): rule 3; two colours added to the fit receipt
  (136 bytes); flag bit 2.
- Round 8 (`ui-r8-fable`): rule 4.
- Round 8 (`ui-r8-opus`, decision 0026): the ink mask became the first
  per-pixel data to reach the app.
- Round 9 (`ui-r9-astra-a`): tracked letters at the selected weight, the barred
  capital I, and whole-pixel moves of glyph parts inside the word's mask (rule 2).
- Round 9 (`ui-r9-astra`): one mask per word for measurement and cover (rule 3);
  the fit receipt is 144 bytes.
- Round 9 (`ui-r9-opus`, decision 0026): the cover rectangle and the per-pixel fill.
- Round 9 (`ui-r9-fable`): this rewrite. A word recoloured by rule 4 also
  loses its ink mask (before, the cover option would have painted with a mask
  grown from the swapped colours). The private switch that turned the vote
  off (`OKUREAD_TEST_ROW_COLOUR_OFF`) is removed; nothing used it.
