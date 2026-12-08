# 0024 — Words are drawn at shared glyph sizes

Status: accepted by the owner on 2026-11-25 (visual check of `r5-fable/visual-check`)
for the round 4 projected-word grid and the round 5 Latin outline table.
The round 5 grid for words without a quad remains proposed and off by default.

## Rule

- A projected word (a word with a qualified source quad) is drawn by GDI at the size of
  `GlyphSizeGrid` nearest to its fitted size: the height in steps of 2^(1/8) (9.1%) and the
  width in steps of 2^(1/6) (12.2%) at that height. The drawn size is therefore within 4.4%
  in height and 5.9% in width of the fitted size.
- The projection sampler, which already resamples the glyph plane into the word's quad,
  applies the remainder. No second resampling pass is added.
- The drawn ink is measured in the glyph plane and mapped horizontally onto the rectangle
  that the fitted transform gives the word's natural ink box. Vertically the size ratio
  alone is used.
- A word with an empty plane, ink touching the plane border, or ink far from its expected
  position is redrawn at its own exact scale. Measurable ink narrower than three pixels
  keeps the size ratio.
- Words without a quad (approximate words, stretched to their box) and compressed
  approximate words are drawn as before, each at its own scale.
- Round 5 built the same drawing for words without a quad and left it off: at the nearest
  grid size into the glyph plane, the ink measured and mapped horizontally onto the box,
  and the plane resampled onto the box pixels. `OKUREAD_TEST_PLAIN_GLYPH_GRID=1` enables
  it. With it, `OKUREAD_TEST_PLAIN_COPY=2` draws at the grid size just below the box and
  copies the plane without resampling, centred. Both are for measurement and for the
  owner's comparison.
- Round 5: the outline bounds of a Latin word come from `LatinOutlines`, a table of the
  outline bounds and advance of each character of three blocks: printable ASCII, Latin-1
  and Latin Extended-A (which hold the Turkish letters). It replaces one GDI path per
  distinct word. A block is measured once per font and process from its constant character
  set alone, so the table holds font metrics and nothing that was read. The app measures
  all three blocks when it creates its glyph font, while the models load. A block is used
  only if it reproduces, point for point, the path
  GDI gives its whole set as one string; ASCII must also give the bounds of a digit string
  and of a string of pairs that fonts kern. If a block does not (for example where the
  locale substitutes digits), and for every word with a character outside the three blocks,
  the word is measured by its own path as before. `OKUREAD_TEST_OUTLINE_TABLE=0` measures
  every word by its path.
- `OKUREAD_TEST_TRANSFORMED_GLYPHS=1` restores the exact scale per word, for words with
  and without a quad, and the path-measured outlines.
  `OKUREAD_TEST_GLYPH_INK_FIT=0|1|2` selects no ink mapping,
  horizontal mapping (the default) or mapping on both axes.

## Why

- Windows keeps glyph bitmaps per font realization, that is per font and transform scale,
  and keeps about a hundred realizations warm. With a scale that is unique to every word,
  every glyph of every word was rasterized from its outline on every read.
- Windows rounds advance widths per size. A word drawn at any one size is a few percent
  wider or narrower than the fitted scale implies, at small sizes up to a fifth wider. The
  drawing before this rule cut such a word at the edge of its raster, so small words could
  lose part of their last letter. Measuring the drawn ink removes that at grid sizes.

- Round 5, why words without a quad stay at their own scale: they are stretched to their
  box by any ratio in both directions, so even on the grid about every second such word
  needs a size no other word uses. The grid made first reads faster on the one timing page
  that sits at the font cache limit (93 realizations without it, 80 with it) and changed
  nothing on the other eight, while the resampling softens these words on every page.
  The non-quad grid remains an opt-in comparison.
- Round 5: after round 4 the outline path per word was the largest GDI cost left on a
  page of new words. The outline of a run of ASCII characters is the union of the
  characters' outlines at the sums of their integer advances, so it needs no GDI call.

## Evidence

`Z:/Projects/OkuRead/local-work-data/evidence/speed-council-20261122/r4-fable/README.md`
(private file-fixture harness, 170 pages, window-free benches, generated-word images).
Round 5: `Z:/Projects/OkuRead/local-work-data/evidence/speed-council-20261122/r5-fable/README.md`.

## Limits

- Glyph edges differ from the previous drawing, because hinting depends on the size.
  The text-fit scorer measures geometry. The owner reviewed the projected-word drawing
  separately in the visual check.
- The gain depends on the Windows font cache, which OkuRead does not control. A page with
  more than about a hundred distinct sizes gains less, and other programs that draw GDI text
  at many sizes share the same cache.
- The first read of a size still rasterizes its glyphs once.
- A word without a quad still asks Windows for a font realization of its own on every
  page of new content. A page with many of them draws more than a hundred sizes.
- Round 5: the outline table covers ASCII, Latin-1 and Latin Extended-A. Other scripts and
  linked fonts keep the path.
