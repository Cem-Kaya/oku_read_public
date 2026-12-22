# 0026 — A setting covers the original letters

On 2026-12-19 the owner changed the default to **on**. This supersedes the
original default and storage rule below. See [decision 0027](0027-controls-and-issue-reports.md).

Status: built in UI council rounds 7, 8 and 9 on the owner's decision of 2026-11-30,
and rewritten in round 9 as one record of the rule as it stands ("History" at the
end says what each round did). Originally off by default. Checked with window-free tests, a
GPU kernel test on generated boxes, the four owner images through the private file
diagnostic, and private-desktop Settings tests (also in Windows high contrast and
at 225% text). No owner hands-on check on a real screen, and no Narrator, NVDA or
Magnifier check, exists yet; `evidence/ui-council-20261128/r9-fable/OWNER-CHECKS.md`
lists what to look at.

## What the owner decided

"Make it a Settings option (off by default): a fill behind the drawn text that covers
the original letters, so the double image goes away." This revises the rejection of
word background fills of 2026-10-31:
the default stays text only, with nothing painted behind it; covering exists only as
an opt-in setting. The owner's flood-fill idea of round 8 made it work over pictures.

## Rule

- Settings, Reading group, contains the stock checkbox **Cover original
  letters** (Alt+C). The current default is on. Older releases omitted the
  preference when off.
- When it is on, each drawn word is handled in this order:
  1. **A word with an ink mask**: only the pixels of the mask (the original letter
     ink) are painted, each with the background measured around the original letters
     at that place: one colour on flat paper, a grid of colours on a gradient, and on
     a picture a colour of its own for each pixel. The new letters are drawn over
     them, with their matched outline when they have one. Every other pixel stays
     transparent, so a photo, a gradient or anything between the letters still shows.
  2. **A word without a mask whose paper was measured flat**: its whole word box is
     filled with the measured paper colour and the new letters are drawn over it.
  3. **Any other word** is drawn exactly as with the option off (text only).
- The mask is measured on the word's cover rectangle: its drawn box padded by a few
  pixels, so letter ink just outside a tight box is covered too. Nothing is painted
  outside that rectangle, and never inside another drawn word's box.
- Windows high contrast is unchanged: it already draws an opaque system background
  behind every word, so the option paints nothing more there. It is still stored.
- Switching the option repaints the text on screen at once; no read is started. The
  mask and the paper spread are measured on every read, also with the option off,
  for that reason.
- The text given to screen readers and to Read document is not changed by the option.

### What Settings says

The line under the checkbox is its state and its announcement (a polite live
region); the checkbox also raises a state change.

- Off: "Off. The original letters stay visible under OkuRead's text."
- On: "On. The original letters are painted over with the colours around them."
- In Windows high contrast: "Off. In Windows high contrast OkuRead's text already has
  its own background." and "On. No change in Windows high contrast: OkuRead's text
  already has its own background." The line follows when high contrast is switched
  while Settings is open.
- Help text: "Paints over the original letters with the colours around them, then
  draws OkuRead's text, so the original letters do not show beside it. Where letters
  cannot be told apart from a picture behind them, they stay. The text that screen
  readers get does not change."

## Which words get a mask

A mask is measured for a word with measured colours whose cover rectangle is at most
8,192 pixels on a side and at most 262,144 pixels in all.

- **The cover rectangle.** The mask is measured on the drawn box padded by a tenth of
  its height (2 to 6 px) plus the outline width; a detector box that was not fitted
  to the ink gets a fifth of its height plus 2 (3 to 16 px), because it can cut a
  letter. Only region pixels that the box reaches through the region within the
  padding stay, so a neighbouring word's ink in the padding is not taken.

There is one mask per word (round 9; before, the letter measurement of decision 0018
and the cover each grew their own). For a word with a refined fit the region is the ink
that fit measured, projected into the cover rectangle and extended for the outline; no
second seed or flood runs for it. Only a word without a refined fit uses the box
classifier, one block per rectangle, in a fixed number of parallel passes:

- seeds: pixels within a quarter of the ink-to-paper contrast (at least 12 levels) of
  the measured ink colour, and nearer the ink than the paper;
- growth: three passes, each adding the 8-neighbours of the region whose colour stays
  within half the contrast (at least 24 levels) of the ink; for lettering with a
  measured outline (decision 0018), outline width + 2 more passes that also accept
  pixels near the outline colour. Growth stops at a colour jump and a few pixels from
  any seed;
- **Outline support near the letters only.** For outlined lettering the mask keeps
  outline-coloured pixels within outline width + 1 of the letter core. Over a dark
  picture the outline colour runs on into the picture; round 8 painted that too, as a
  soft dark patch.
- leak: a region larger than 75% of the box (85% with an outline) has run into a
  picture of the ink's colour. It falls back to the two-class split (every pixel
  nearer the ink than the paper) when that stays under 75%; when that leaks too, the
  next item applies. Heavy display lettering fills 55–70% of its tight box, so the limit sits
  above that;
- **A white word on a white shirt.** Where the region leaks into paper of the ink's
  own colour and the two-class split leaks too, areas wider than a stroke are found by
  erosion (a little under a fifth of the box height) and removed with what touches
  them; the thin strokes keep a mask (kind "thinned"). Strokes over the shirt are not
  covered; they look like the shirt anyway.
- fringe: every pixel within one pixel of the region (two in boxes from 40 px) is
  added, for the anti-aliased edge;
- **Fringe.** One more pixel where it is still nearer the ink than the paper.
- words with less than 32 levels between ink and paper get no mask.

The background is a grid of square cells (a quarter of the box height, 3 to 12 px,
larger when the box would need more than 1,024 cells). Each cell is the mean of its
pixels outside the mask; a cell under the letters takes the mean of its measured
neighbours, ring by ring (at most 64 passes), else the measured paper colour. The
painter interpolates between cell centres. Over flat paper, or when no two cells
differ by more than 4 levels, one colour travels instead of the grid.

- **Fill.** The grid measures the paper outside a one-pixel guard ring around the
  mask. On paper that is not flat and has texture (ring test above, grid cells
  differing by more than 4 levels, and the paper inside the cells varying by more
  than 5 levels of luma on average: a photo, not a smooth gradient), each masked
  pixel gets its own colour: in eight directions the nearest pixel around the
  letters (within 24 steps, the image itself past the rectangle), averaged with
  weight one over the squared distance. At the patch edge that is the unmasked
  neighbour, so the patch meets the picture without a seam; inside thick letters it
  blends the sides. A pixel with no such neighbour takes the grid. A one-block plan
  gives each such word its place in request order, and the fill runs on the same
  stream before the read's one wait.
  Round 10: for a masked pixel inside the drawn box, a pixel outside the box that is
  clearly nearer the word's ink or outline colour than its paper (at least 64 levels
  from the paper) is not paper; that direction looks further, and the mean leaves it
  out while another direction found paper. Lettering that touches a picture's edge
  (a thumbnail title) otherwise took the dark page beyond the edge and left dark
  specks in the patch. Pixels outside the box keep the mean of the nearest pixels.
- **Drawing allocations.** Which lines share a drawing allocation is decided from
  word boxes alone, as before; only then does each allocation grow to hold its words'
  cover rectangles, while the pixel budget allows (else the cover is clipped to it).
  So with the option off the drawing is the same as before, pixel for pixel.

A mask belongs to the place it was measured at, not to the drawing:

- **The cover stays on the original letters.** The record carries the rectangle's
  offset from the word box. When the drawn box is later trimmed, shrunk or moved (an
  approximate word placed in a free strip, a one-pixel overlap trim), the offset is
  re-anchored and the cover still paints where the letters were measured. The drawing
  block holds the rectangle; the part outside the word's own box is painted after all
  lines of the block, under what is drawn there, and never inside another drawn
  word's box (that word covers its own). A rectangle must lie in its monitor and
  within the padding plus half the box of the word's box or the place it was
  recognized at, else the word has no cover.
- a word that took another word's colours (an unsure word given its line's colours,
  or the row colour vote of decision 0018) has no mask and no flat mark: both were
  measured with other colours;
- when the retained overlay puts a word back on its previous box, the word takes that
  box's previous mask, and with the option on a changed mask redraws the block.

## The flat fill (words without a mask)

"Flat" is measured on the GPU, once per read, for every word: the two pixel rings
just outside the word's drawn box are compared with the word's measured paper colour,
and the 85th percentile of the largest channel difference is reported (0 to 254). At
most 6 counts as flat. The percentile lets a descender of the row above or the edge
of a neighbouring word touch the ring without deciding. A word without measured
colours, and a word whose box was moved or shrunk for drawing, is never filled.

## What leaves the GPU

Decision 0018 holds the one list of everything a read brings back about a word. This
decision owns two items of it. No other pixel, image or histogram is part of them,
and neither contains recognized text.

- **Paper spread**, one byte per word: the number described under "The flat fill". It
  travels in the unused high byte of the word's colour-valid field
  (`src/prototype/paper_cover.hpp`); a producer that writes 0 or 1 there, as before
  round 7, means "not measured".
- **Ink mask**, inside the word's cover rectangle only
  (`include/okuread/prototype/ink_cover.hpp`):
  - per word with measured colours, one record (`InkCover`, trailer tag OIC2): a 20-byte
    header (rectangle size, cell size, kind, a fill flag, the rectangle's offset from
    the word box, that box's size, the number of fill pixels); one bit per rectangle
    pixel (at most 262,144); the background grid (at most 1,024 cells, 3 bytes each);
    and, on paper that is not flat, 3 bytes per masked pixel;
  - per read: at most 4,096 masked words, 4 MiB of GPU scratch (one byte per rectangle
    pixel, never read back), 2 MiB of records and at most 2 MiB of per-pixel fills read
    back with the same wait (the copy is bounded by 3 bytes per rectangle pixel); a word
    past the fill budget keeps its grid;
  - per message: the records travel as a trailer of at most 1 MiB in the worker message
    and again in the native source-line batch; a word past it falls back to the round 7
    fill. Nothing is written to disk and no recognized text is part of it.

The records live in memory as long as the drawn text. A mask is the shape of the
original letters, the same kind of information as the drawn overlay itself.

GPU memory added in round 8: 4 MiB + 2 MiB + 128 KiB of device buffers and 2 MiB of
pinned host memory, reserved once with the models.
GPU memory added by round 9: 2 MiB of device buffer for the fills and 16 KiB for
their offsets, and 2 MiB + 16 KiB of pinned host memory, reserved once with the models.

## Over photos and gradients

- **Letters over a photo** (a caption drawn over a photo, lettering on a thumbnail)
  are painted out pixel by pixel with the photo's colours measured just around them;
  the photo between and around the letters is untouched. Each painted pixel takes
  its colour from the nearest picture pixels around the letters, so the patch meets
  the picture without a seam; under thick letters the sides are blended, so a
  detailed photo is smoothed there, not re-created.
- **A gradient or grain** (the speech bubble of hand-lettered game dialogue) is
  followed by the grid.
- **Flat panel, page or terminal**: the letters are painted out in the paper colour.
- **Where the ink colour also fills a large part of the box** (a white word on a white
  shirt), the thin strokes keep a mask and the strokes over the shirt are left; they
  look like the shirt anyway.

## Known limits

Known limits (round 9): a detailed picture under thick letters is blended, not
re-created; ink more than the padding away from the box stays; a misread word still
hides the letters it was read from. Scores, pictures and milliseconds:
`evidence/ui-council-20261128/r9-opus/README.md`.

- A whole-box fill (a word without a mask on flat paper) hides whatever was inside
  the box, including something that was not text (an emoji fragment, an underline).
- With the option on, a misread word hides the letters it was read from, so the
  mistake can no longer be seen by comparing. Read document and the reading text are
  unaffected.
- With **Include OkuRead text in screenshots** (decision 0025) also on, a screenshot
  shows OkuRead's reading in place of the original letters. A misread word then looks
  like the original in the picture.
- Grey text stays grey: the cover uses the measured colours.

## Cost

Measured on the four owner images, on every read and also with the option off: the
paper rings add 0.1 to 0.4 ms to the ink stage
(`evidence/ui-council-20261128/r7-fable/README.md`) and the masks about 0.3 ms more
(`r8-opus/README.md`). Painting the masks with the option on adds about 1 ms of
raster preparation. Round 9's cover rectangle and per-pixel fill:
`evidence/ui-council-20261128/r9-opus/README.md`.

## What was checked

- Window-free: `ink_cover` (record, validation, crop, trailers and their budget),
  `native_projection_identity` (masked pixels are the glyph over the interpolated
  background; nothing outside the mask or the box changes; a flat word without a mask
  gets the whole-box fill; high contrast and the option off are unchanged),
  `native_snapshot_decoder_unit` (the mask trailer, malformed records, the row colour
  vote dropping a mask), `rerender_fit` (a cover scored as opacity and ink
  separately, and its seam), the settings file round trip.
- GPU: `prototype_gpu_algorithms` (`ink_mask_kernel`, the paper ring).
- Private desktop: `native_runtime_settings_cover` (off by default; role, name, help,
  Tab path, Space and Enter; the announced line; repaint without a read; the reading
  text unchanged; kept across a restart) and
  `native_runtime_settings_options_contrast`, `_225` and `_narrow` (the same in
  Windows high contrast, where it paints nothing; at 225% text; at 225% in a 390 by
  640 work area, where Settings scrolls and the announced line stays in view).
- Scores on the four owner images: the official scorer
  (`tools/prototype/rerender_score.py --cand-env OKUREAD_TEST_COVER=1`).

Not checked: a real screen, screen readers, Magnifier.

## History

- 2026-10-31: word background fills rejected (text only).
- Round 7 (`ui-r7-fable`): the option, as a whole-box fill where the paper is flat;
  the paper ring and its one byte. Over photos and gradients nothing was covered. A
  comparison mode that filled every box regardless of the paper showed as boxes in
  one colour over photos and was never offered; round 9 removed it.
- Round 8 (`ui-r8-opus`): the ink mask, so the option works over pictures; the flat
  fill became the fallback for a word without a mask. The Settings line and help were
  reworded to say so.
- Round 8 (`ui-r8-fable`): the line under the option in Windows high contrast.
- Round 9 (`ui-r9-astra`): one mask per word, shared by the letter measurement of
  decision 0018 and the cover (`evidence/ui-council-20261128/r9-mask-interface.md`).
- Round 9 (`ui-r9-opus`): the cover rectangle past a tight box, the cover staying
  where the letters were when the drawing moves, outline support near the letters
  only, the thinned mask for a word on paper of its own colour, and a fill colour per
  pixel on pictures; the record format OIC2.
  Status: built in UI council round 9 (branch `ui-r9-opus`), on the one shared GPU mask
  (flood-fill Astra's classifier in the same kernel; the interface is
  `evidence/ui-council-20261128/r9-mask-interface.md`). Checked with window-free tests,
  GPU kernel tests on generated boxes, private-desktop tests and the four owner images
  through the private file diagnostic. No owner check on a real screen, and no Narrator,
  NVDA or Magnifier check, exists yet.
  Behaviour that stays: off by default; high contrast, the reading text, UIA and Read
  document unchanged; masks measured on every read so switching the option repaints at
  once (the fills too); with the option off the drawn pixels are unchanged.
- Round 10 (`ui-r10-opus`): the per-pixel fill inside the drawn box no longer takes
  ink-coloured pixels beyond the box (the page around a picture whose edge the
  lettering touches). Scores and pictures: `evidence/ui-council-20261128/r10-opus/README.md`.
- Round 9 (`ui-r9-fable`): this rewrite; the Settings lines name the original letters
  first in both states ("drawn over" and "paints over" sounded alike); the help says
  that the text screen readers get does not change; a word recoloured by the row
  colour vote loses its mask; tests in high contrast and at 225% text.

## Related

Decisions 0007 (best-effort visible text), 0018 (outlined source ink and the list of
what leaves the GPU), 0024 (glyph sizes), 0025 (screenshots), and the 2026-10-31
text-only review.
