# Re-render accuracy benchmark

Use this benchmark to check where OkuRead draws letters, how closely the
strokes fit, and how much original text remains visible with **Cover original
letters** off and on. The [OCR accuracy benchmark](README.md) measures the
words and reading order in Read document. Each command runs independently.

## Run from the repository root

```powershell
# All three modes on generated images
python -B tools/bench/rerender_accuracy.py

# Time OCR and drawing separately at three model precisions
python -B tools/bench/rerender_accuracy.py --mode extra --precision compare --timing-runs 5

# Only the native renderer, with no GPU or OCR models required
python -B tools/bench/rerender_accuracy.py --mode known

# Check the scorer, including native tests if the CPU target above is built
python -B tools/bench/test_rerender_accuracy.py
```

Use Windows, Visual Studio C++ with CMake and Ninja, PowerShell, Git,
Python 3.11 or newer with Pillow, and the Segoe UI, Arial, Tahoma,
Georgia and Consolas fonts. The OCR
modes also need the local NVIDIA prototype toolchain, pinned models and
dictionary described in the [OCR guide](README.md). Add `--prepare-missing`
to allow creation of missing TensorRT engines from local models.

For an offscreen check of [compact Medium retries](README.md#compact-medium-retries),
run the same desktop suite twice with `--mode extra --precision fp16 --suite desktop`.
Add `--compact-retries` on the second run. The OCR benchmark can prepare the
extra plan first. Known layouts bypass recognition and reject this option.

The script builds only its own target and dependencies. It uses
`.work/build/msvc-rerender-cpu` for `--mode known` and
`.work/build/msvc-rerender-accuracy` for the OCR-capable build. The default
run uses the latter for all three modes. Use `--no-build` only when that
binary is already up to date. `OKUREAD_WORK_DIR` overrides `.work`.

There is no screen capture, window, virtual desktop, shortcut registration
or simulated input. No Qt installation or desktop reservation is needed.
The target is excluded from ordinary builds, CTest, CI, packaging and
release checks. Exit code zero means the measurement completed. This
benchmark has no release threshold.

## What runs

| Mode | Input to the native renderer | Generated images |
| --- | --- | ---: |
| `known` | Supplied words, boxes, colours and weight tiers | 164 |
| `medium` | Medium OCR detector and recognizer, then native decoding | 224 |
| `extra` | Medium with the Tiny detector and Small recognizer, then native decoding | 224 |

The expanded set shares all 224 images with the [OCR benchmark](README.md).
It includes 78 small browser titles, 11 pairs of curved captions, numbers,
accents, rotations, softened edges, other fonts, game panels and 34 text-free
controls. An independent grayscale mask marks the input letters. Artwork,
rules and other background pixels have zero reference ink. Each curved
reference uses the same supersampled glyph layer as the source image.

Use `--suite long-words` for the 28 images with compact JSON, URLs, paths,
code identifiers and prose controls. Each unbroken string has its own
region, including the middle line of each dialog. Use `--suite expanded-192`
when comparing with a baseline from before these cases were added. Use
`--suite expanded-220` to omit only the four new angled label probes.

Use `--suite charts` for ten plots with per-label text masks, or
`--suite challenges` for 120 cases including those plots, diagrams, game
and interface text, and isolated labels at 17 angles. Use
`--suite challenges-83` to retain the earlier 83 cases or `--suite typography`
to measure the 37 new cases with letter stacks, spaced words, maps,
spreadsheets and interface text. Only three interface scenes have word
boxes for `known` mode. The charts, typography and separators suites require
OCR mode. The 18 separator controls have one region per heading.
Rotated masks follow the lettering and exclude axes, lines and symbols
drawn as artwork. See the OCR report for the separate label order score.

Use `--suite stress` for 75 office, chart and game scenes, or
`--suite stress-1` through `--suite stress-5` for individual rounds of 15.
Use `--suite inverted` for 27 labels turned beyond 90 degrees. These
suites use OCR and text-only masks. A region can cover a caption or a
whole card. Outlines and simulated motion trails count as text ink.
The controls without lettering check for unwanted painting.

Use `--suite slanted-lines` for 50 tilted cards, pages and posters with
several lines each. One region covers the text of an image, so centre and
size errors describe the whole block. This suite needs an OCR mode.

Use `--suite core` to retain the original 48 cases (38 with a known layout).
Use `--suite screens` for seven monitor-sized pages, including portrait,
ultrawide and 4K examples. All seven have known layouts.
Use `--suite desktop` for six multi-pane workspaces, each with 552 reference
words across a shortcut grid, navigation pane, chart, paragraphs and file
list. All six support known layouts and OCR. The separate OCR benchmark
checks that refreshes preserve the native snapshot for edited screens.

Use `--suite density` for the same 13 growing grids and 2,011 labels as the
OCR benchmark. Compare `--mode known` and `--mode extra` to separate
word-box placement from OCR errors. Only the OCR benchmark measures changes
in the reading document between adjacent grids.

Use `--suite tables` to check the same 2,776 short numeric labels as the OCR
benchmark. Each of the 12 images has an independent ink mask and a known box
for every cell. Compare `--mode known` with `--mode extra` using the same
suite. Cell values have no internal spaces, so the word-gap measure does
not apply. Add `--compact-retries` to the extra run to test the specialization.

Use `--suite small-desktop` for eight dense pages with text reduced from
three times the final resolution. For example, run
`python -B tools/bench/rerender_accuracy.py --mode extra --precision fp16 --suite small-desktop`.
Each mask contains just the lettering, reduced with the same filter as
the input. The 230 regions on each page cover individual labels and chart
rows, including the faint tick marks. They include the filter fringe.
These pages have no exact integer word boxes or labelled word gaps after
resampling. Use the OCR modes for this suite. `--mode all` runs both OCR
modes, and `--mode known` remains available with `--suite desktop`.

**Known** supplies upright word boxes from the source typography. Very short
words can have their boxes extended to satisfy the native four-pixel row
constraint. This leaves the scoring mask unchanged. Curved, slanted, softened and alternate-font
references use a whole-label mask and are omitted in this mode. Each OCR
mode also reports the same 164-image subset for a like-for-like comparison.
Known mode uses the flat-background fallback for cover where available. It
does not estimate an ink mask from the GPU.

**Medium** and **extra** each use a fresh process, the production OCR
pipeline, worker serialization and the native snapshot decoder. Each image
gets a separate cache epoch. The reference mask and labels are read only
after both drawing passes. An empty OCR result stays empty and is scored.

All modes use the native drawing blocks, glyph fitting, rasterization and
composition in memory. The same layout is painted twice in transparent
source-colour mode, with and without cover. The benchmark ends before
window presentation. It cannot verify physical display scaling, toolbar
clipping, high-contrast rendering, desktop composition or speech. Correct
placement alone cannot establish that the word was recognized correctly.

## Comparing precision and timing

Use the same [precision and timing options](README.md#compare-fp32-tf32-and-fp16)
as the OCR benchmark. Only OCR models change precision. The native drawing
code is the same in every run. The known-layout control runs once regardless
of the number of precisions. A requested precision must match every loaded
engine. TF32 enabled allows the builder to choose TF32 where suitable.

With `--timing-runs N`, each drawable case gets one initial pass and N
additional samples for both cover settings. The native steady clock measures
rasterization and offscreen composition on prepared layouts. Source parsing,
grouping, initial surface allocation, clearing the destination, scoring and
window presentation are outside these intervals. Cases with no drawable
words contribute to accuracy but have no drawing time. Timings reside in
`paint_timing` as paired nanoseconds, cover off then on. OCR timings are
recorded separately, with one warm-up followed by N fresh reads per image.

## Reading a run

The script prints a new `.work/evidence/rerender-accuracy-<id>` directory.
Open `report.md` for overall, group and individual image scores.
`results.json` contains the measurements, counts, input digest, executable
and tool hashes, engine digests, hardware, driver and build information.
Incomplete runs retain their stage and available exit codes. No source
images, masks, recognized text or private input filenames are saved there.

- **Ink overlap** is soft intersection over union. At each pixel take the
  minimum and maximum of the original and redrawn letter opacity. Divide
  the sum of minima by the sum of maxima. Higher is a closer fit. The
  entire image counts, including any stray ink in empty space. Paper
  painted by the cover earns no overlap credit.
- **Ink precision and recall** divide the shared opacity by drawn and
  original opacity respectively. **Ink F1** is twice the shared opacity
  divided by total original plus drawn opacity. These are pixel measures.
  The OCR benchmark scores word occurrences separately.
- **Recall and precision at one pixel** use opacity of at least 128 out of
  255. Recall counts original stroke pixels with a redrawn pixel in the
  surrounding 3 by 3 square, including the centre. Precision reverses the
  direction, so drawing much thicker letters can lower precision. Both
  measures are useful when different font rasterizers move an edge slightly.
- **Excess** is the extra stroke opacity outside the reference, divided by
  total original opacity. **Uncovered off** is the missing original opacity
  on the same scale. **Uncovered on** estimates the remaining original ink
  after accounting for the cover. With source opacity S, drawn ink D and
  total overlay opacity O, cover opacity is `F = (O - D) / (1 - D)` clamped
  to the unit interval for D below 1. Residual ink is
  `max(0, S * (1 - F) - D)`. Fully opaque drawn ink has zero residual.
  A low residual alone can mean that cover hid a poorly placed glyph.
- **Regions with overlap** counts labelled regions with at least one shared
  stroke pixel. Each upright word has a padded measurement region. Each
  transformed or alternate-font label is a single region. A partial drawing can qualify.
  Centre distance and absolute width and height errors use the tight
  bounds of strong pixels within overlapping regions. Missing regions
  are counted separately. Colour error averages the absolute difference
  between the mean source and drawn RGB channels, on a 0–255 scale.
  Each side must have at least four pixels at 75% opacity or higher.
- **Open gaps** require a clear labelled separator with ink on both sides
  within two line heights, with a minimum search radius of eight pixels.
  Ink at the separator closes the gap. A missing neighbour is counted
  separately and excluded from mean absolute gap width error.
- **Visible seams** counts the share of tested edges where a solid cover
  differs from an adjacent unpainted background pixel by more than 12
  levels in any RGB channel. This is an indicator of a possible edge,
  including on a naturally varying background.

Pixel totals are pooled before division. Large lettering therefore weighs
more in the overall overlap than small lettering. Use the group rows to
isolate small titles or curves. A zero denominator is `n/a` in the report
and `null` in JSON. Negative controls also count unexpected drawings.

## Compare two builds

```powershell
python -B tools/bench/rerender_accuracy.py --baseline '.work/evidence/rerender-accuracy-<id>/results.json'
```

Replace `<id>` with the previous run ID. An earlier run must be complete
and have the same benchmark schema, pixels and labels for the selected
modes. Compare on the same hardware, driver, fonts and engine versions
when isolating a code change. The report lists the largest drops in ink
overlap even if gains on other images offset them. JSON gives per-image,
group and overall changes. Rate changes are absolute fractions in JSON
and percentage points in the report.

## Optional local references

Use only images explicitly chosen for testing. Put a UTF-8 JSON manifest
and its PNG files under the work directory. Paths are relative to the
manifest and must stay in its directory or below. For example, a manifest
for a single image with two labelled words could contain the following.

```json
[
  {
    "image": "page.png",
    "mask": "letters.png",
    "regions": [[10, 20, 66, 24], [84, 20, 72, 24]],
    "gaps": [[80, 20, 44]]
  }
]
```

```powershell
python -B tools/bench/rerender_accuracy.py --manifest .work/fit-input/cases.json
```

Use an opaque PNG and a same-size, 8-bit grayscale PNG mask. Label all text
you expect to be drawn, with 0 for background, 255 for ink and intermediate
values for antialiasing. A blank mask is a negative control. Avoid using
OkuRead's output to make the reference.

Optional regions are `[left, top, width, height]` in pixels. They must
be disjoint, contain strong ink and account for all nonzero mask pixels.
Omitting regions measures a nonempty mask as a single region. Optional gaps
are `[centre_x, top, bottom_exclusive]` through clear space between letters.
Coordinates start at zero in the upper left. Each image accepts up to
2,048 regions and 2,048 gaps. Large gap searches are bounded.

The local set replaces the generated set and runs only OCR-capable modes.
Use 1–64 static images up to 8192 pixels per side, 16,777,216 pixels per
image and 128 MiB of decoded BGRA input in total. Evidence uses numbered
case IDs. Keep all originals and measurements local.
