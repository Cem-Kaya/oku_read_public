# OCR accuracy benchmark

Run this on demand to measure the text that reaches **Read document**. The
executable is excluded from normal builds. There is no CTest entry, CI step,
installer dependency or release threshold. A successful run means the
measurement finished, even when recognition was poor.

For placement, stroke overlap, colour, word spacing and the cover behind
the redrawn text, use the separate [re-render accuracy benchmark](RERENDER.md).
Neither benchmark runs the other.

## Run from the repository root

```powershell
python -B tools/bench/ocr_accuracy.py --prepare-missing
```

Use the local Windows prototype toolchain (Visual Studio C++, CUDA,
TensorRT, PowerShell), an NVIDIA GPU, Python 3.11+ with Pillow, the Segoe UI,
Arial, Consolas, Georgia and Tahoma fonts and the pinned local OCR models
and dictionary. PowerShell 7 is
preferred. No Qt or desktop reservation is required. The command builds only
the standalone target and its dependencies in `.work\build\msvc-ocr-accuracy`.
`--prepare-missing` permits local TensorRT plan creation from the pinned
models. It downloads nothing. Omit it to require previously prepared engines.

The default run loads Medium alone, then Medium with the optional Tiny
detector and Small recognizer, in fresh processes. Both receive the same
pixels, with a new verified-cache epoch per case. Engine digests prove which
models loaded. An unavailable extra model makes that measurement incomplete.

```powershell
# Run the scoring and protocol checks independently, without a GPU.
python -B tools/bench/test_ocr_accuracy.py

# Rerun an existing build with only the Medium engines.
python -B tools/bench/ocr_accuracy.py --no-build --mode medium

# Run just the long strings and their controls, also included in the default set.
python -B tools/bench/ocr_accuracy.py --suite long-words
python -B tools/bench/rerender_accuracy.py --suite long-words

# Compare a new build with an earlier run on identical references and pixels.
python -B tools/bench/ocr_accuracy.py --baseline '.work/evidence/ocr-accuracy-<id>/results.json'
```

Replace `<id>` with the earlier run ID. `--mode extra` runs only the four-model
configuration. Use `--no-build` only if the existing executable is the one you
intend to measure. `OKUREAD_WORK_DIR` overrides `.work` throughout.

## Compare two builds while the GPU is in use

Use the optional [paired runner](ocr_paired.py) to compare two trusted
standalone OCR benchmark executables. It requires one NVIDIA adapter and
the same four prepared native FP16 plans in each worker. It does not build
plans or run the tray application. Start by saving a reference immediately
after building that version. Keep the executable name unchanged.

```powershell
python -B tools/bench/ocr_accuracy.py --mode extra --precision fp16 --suite desktop
$base = New-Item -ItemType Directory -Path (Join-Path .work\evidence ([guid]::NewGuid().ToString('N')))
$reference = Join-Path $base.FullName 'oku_read_ocr_accuracy.exe'
Copy-Item -LiteralPath .work\build\msvc-ocr-accuracy\oku_read_ocr_accuracy.exe -Destination $reference
```

After changing the code, rebuild the candidate and run paired reads.

```powershell
python -B tools/bench/ocr_accuracy.py --mode extra --precision fp16 --suite desktop
python -B tools/bench/ocr_paired.py --reference $reference --suite desktop --rounds 6 --timing-runs 3
```

Use a fresh reference under the configured work folder. Both workers must
support the current protocol. The runner keeps them resident together and
waits for each response before sending the other worker the same frame.
Each frame gets one warm-up and the requested number of timed reads per
worker. First position alternates across frames and across rounds. The
workers restart at each round. Use an even round count. Pass the current
executable as the reference for a same-build control. Use
`--profile-recognition` in a separate run to record CUDA events.

Each results file under `.work/evidence/ocr-paired-*` includes the builds'
SHA-256 values, plan identities, per-arm accuracy, warm document times,
and the share of pairs the candidate won. The headline speedup is the
median of reference time divided by candidate time within each pair.
Each time in a pair is the median for that frame. The report also gives
the 10th and 90th percentiles and groups results by which build ran first.
The latency columns pool individual reads. On a refresh sequence the
headline omits the unchanged first frame. The complete series retains it.

Device-wide samples include the benchmark itself. Busy percentage, clock
and free memory cannot identify what another application is doing. The
runner checks free memory before loading both workers and between pairs.
Timing can still vary with competing work. Keep small effects in perspective
by repeating the same-build control and checking both first-worker groups.
The runner keeps pixels, documents and per-document comparison digests in
memory only. File and screen capture, upload, engine startup, speech and
drawing are outside the timed interval.

## Compare FP32, TF32 and FP16

```powershell
# Prepare missing plans locally and measure all three configurations.
python -B tools/bench/ocr_accuracy.py --mode extra --precision compare --prepare-missing

# Measure warmed reads from cached plans on the same executable.
python -B tools/bench/ocr_accuracy.py --no-build --mode extra --precision compare --timing-runs 5
python -B tools/bench/ocr_accuracy.py --no-build --mode extra --precision compare --suite screens --timing-runs 20
python -B tools/bench/ocr_accuracy.py --no-build --mode extra --precision fp16 --suite desktop --timing-runs 10
python -B tools/bench/ocr_accuracy.py --no-build --mode extra --precision fp16 --suite recognition --timing-runs 5 --profile-recognition
python -B tools/bench/ocr_accuracy.py --no-build --mode extra --precision fp16 --suite numeric --timing-runs 5 --profile-recognition
python -B tools/bench/ocr_accuracy.py --no-build --mode extra --precision fp16 --suite single-glyphs --timing-runs 5 --profile-recognition
python -B tools/bench/ocr_accuracy.py --no-build --mode extra --precision fp16 --suite colour --timing-runs 5 --profile-recognition
python -B tools/bench/ocr_accuracy.py --no-build --mode extra --precision fp16 --suite mixed-scale --timing-runs 5 --profile-recognition
python -B tools/bench/ocr_accuracy.py --no-build --mode extra --precision fp16 --suite list-order
python -B tools/bench/ocr_accuracy.py --no-build --mode extra --precision fp16 --suite tables --timing-runs 5 --profile-recognition
python -B tools/bench/ocr_accuracy.py --no-build --mode extra --precision compare --suite small-desktop --timing-runs 5
python -B tools/bench/ocr_accuracy.py --no-build --mode extra --precision fp16 --suite refresh --timing-runs 10
python -B tools/bench/ocr_accuracy.py --no-build --mode extra --precision fp16 --suite refresh-motion --timing-runs 5
python -B tools/bench/ocr_accuracy.py --no-build --mode extra --precision fp16 --suite refresh-4k --timing-runs 5
python -B tools/bench/ocr_accuracy.py --no-build --mode extra --precision fp16 --suite refresh-scale --timing-runs 5
python -B tools/bench/ocr_accuracy.py --no-build --mode extra --precision fp16 --suite refresh-ultrawide --timing-runs 5
```

The default `--precision preferred` follows the app policy. Choose `fp32`,
`tf32` or `fp16` to require a specific plan for every loaded engine.
`compare` runs all three in that order. Add `--reverse` to counterbalance
order effects in a repeat. Leave out `--mode extra` to also measure Medium
without the two optional models.

- FP32 uses the original FLOAT graph with TensorRT's TF32 builder flag
  cleared. TF32 uses the same FLOAT graph with TF32 tactics allowed. The
  builder can select ordinary FP32 operations in the TF32 configuration.
  The two diagnostic plan keys are distinct from normal fallback plans.
- FP16 uses the product's native half-precision graph with FLOAT input and
  output tensors. The worker checks the actual cached or newly built plan
  for every model. A fallback, missing optional engine or incompatible
  precision fails an explicit measurement. Each worker removes the
  TF32 environment override from its own environment only.
- The FP16 path normally allows CUDA Graph replay. The two FLOAT diagnostics
  use ordinary enqueues. Use `--no-replay` to disable replay for all three.
  The JSON contains each engine's launch and replay counts including warm-ups.
  A loaded optional model can legitimately have zero launches.

The OCR-only `list-order` suite pairs four sets of aligned lists with
striped and plain tables. All three versions keep the exact same labels
and positions. The expected order runs down each two-column list on
distinct backgrounds and across each row in both tables. Compare misplaced
words and order retention as well as recognition scores.

The OCR-only `mixed-scale` set places 60 small status cards in eight
departure boards, including portrait and 4K layouts. The cards use 8–12 px
type among 16–30 px labels. Each small card has a unique identifier. The
intact-card count scores those small labels separately, so an improvement
on the large text cannot hide a lost identifier. Check the per-case results
alongside the aggregate word scores.

`--timing-runs N` takes 1–50 samples per image after one untimed read of
that image. The default is zero timing samples. Every ordinary read gets a
fresh verified-cache epoch. Each refresh suite starts every pair in a
fresh epoch. A changed document across repetitions fails the run.
The native steady clock measures analysis through CUDA stream completion
and the cumulative time through worker serialization and native Read
document decoding. Neither interval includes setup, synthetic image upload,
screen capture, IPC transport, window presentation or evidence writing.
Setup runs after CUDA device selection and includes any plan building.
Use cached plans for setup comparisons.

Use `--profile-recognition` with a positive timing count to measure inference
separately. CUDA events bracket each Small, direct Medium and Medium retry
call on the worker stream. The worker checks the counts against actual model
launches and collects the durations after the normal completion waits.
`recognition_profile` in the JSON includes the raw samples, units, role counts
and timings for each image. Its GPU total sums the three intervals per read
before taking percentiles. A cache hit can take zero GPU time. The stage
time includes CPU work, rectification, decoding and fallback handling.
Profiled runs include instrumentation overhead. Use ordinary runs for
end-to-end comparisons and compare matching profile settings.

### Four-model scheduling

In the normal four-model path, the Small recognizer shares a row between
multiple labels on dense screens. It keeps the original policy at 256 or
more crops. It also packs runs of 96–255 crops averaging at most 64 rectified
columns, or 192–255 crops averaging at most 256 columns. The latter use a
larger gap to protect longer phrases. This decision uses the whole run,
so changes in the number or width of labels can change the model inputs.
Compare the accepted words on either side of these thresholds.

The four-model reader resamples short, straight labels before inference.
It preserves all source rows for tiny text. It can also combine the three
colour channels on neutral backgrounds and invert dark backgrounds for
the recognizer. Word locations, ink measurements and overlay fitting use
the original geometry and pixels. Check both the single-glyph and colour
suites when changing these rules.

Small still sends doubtful readings to Medium. In the fixed eight-row
batch, short retries of up to 320 columns can share a row with a 48-column
gap. The reader sorts them by width and only packs when this saves a call.
Long, curved and split samples and the remaining direct Medium crops each
get their own row. The profiler counts a mixed call once under Medium
retries. Direct-only batches count under direct Medium. The verified cache
binds each packed row to the model, every neighbour, the geometry and all
sampled pixels. Refresh checks compare against a fresh read of the same
image in the same configuration.

The Read document orders labels within rows, separates panes with
consistent gutters and keeps captions with their icons on repeated grids.
Accepted words with no drawn target can still use their source position
for reading order. Invalid locations fall back to the end of the monitor.
A change in reading order affects edit counts even when word F1 is unchanged.

### Compact Medium retries

`--compact-retries` is a separate experiment for `--mode extra`. It uses
its own retry policy and disables the label resampling and Medium row
sharing described above. Compare it with that difference in mind. The worker
loads the four normal plans and one more specialization of the same verified
Medium weights. The app keeps the full-width retry plan by default. The extra
plan consumes GPU memory and setup time even on a screen with no short retries.
With this flag, `--prepare-missing` starts a separate preparation process
without images. It checks or builds each plan in sequence, then exits before
the measurement worker loads the plans and checks its memory budget. See
`preparation` in the JSON for the exit code and elapsed wall time.

```powershell
# Prepare the additional plan before collecting timings.
python -B tools/bench/ocr_accuracy.py --mode extra --suite core --precision fp16 --compact-retries --prepare-missing
python -B tools/bench/ocr_accuracy.py --no-build --mode extra --suite numeric --precision fp16 --timing-runs 5 --profile-recognition
python -B tools/bench/ocr_accuracy.py --no-build --mode extra --suite numeric --precision fp16 --timing-runs 5 --profile-recognition --compact-retries
```

For crops up to 176 rectified columns wide, the worker processes batches of
16 with a 320-column input. It restores the original width for each spatial
average and before attention, then scores the first 192 columns for decoding.
The per-crop width rule is the same on fresh reads and refreshes. Empty
results and words within 0.03 of the 0.80 acceptance threshold trigger a
check through the original full-width plan. Different GPU kernels can still
affect scores, recognized text, boxes and reading order.

The JSON records the extra plan's SHA-256, precision, input width, readout
width, eligibility limit, batch size and launch counters under
`compact_retries`. Those calls are included in the Medium totals. The short
row count includes cached rows, warmups and refresh seeds. Each recheck passes
through the normal full-width cache lookup. Both cache keys include the plan
identity and shape, and each benchmark configuration has its own worker.
The extra setup interval includes engine binding. The device-wide free memory
change can include activity from other programs. Replay reservation is a
budget allowance and may exceed actual graph memory. A missing
plan, precision mismatch or unavailable model fails the experiment. Use the
same precision, corpus and timing settings for controls. Check the word scores,
reading order and [re-render results](RERENDER.md) alongside timings.

Reports pool the raw samples, with median, mean and nearest-rank 95th
percentile. The JSON retains nanosecond pairs in analysis, document order.
Compare monitor sizes separately. The small-fixture median describes a
different workload from a desktop-sized read. No claim about time from a
physical shortcut to visible text follows from these measurements.

### Optional development session

For a local prototype, prepare the FP16 plan with the first command above
using the same assets directory as the app. To opt in for a single
development session, set `$env:OKUREAD_COMPACT_RETRIES = '1'` in the
PowerShell session used to start a new prototype process. Keep extra models
enabled. The worker reports whether compact recognition is ready. If a
plan is missing, mismatched or exceeds the memory budget, the worker
continues with the standard route. It never builds this extra plan during a
read. Remove the variable with `Remove-Item Env:OKUREAD_COMPACT_RETRIES`
before launching the next session to return to the default.

Installed builds ignore the variable. The benchmarks require the explicit
`--compact-retries` option and fail the comparison if the plan is unavailable.

## What the cases measure

The default `expanded` suite shares 224 generated images with the re-render
benchmark, including 34 text-free controls. It includes 78 titles under thumbnails
at 8–14 px in light and dark layouts, muted and wrapped titles, short words,
dense lines, accents and text crossing tile boundaries. Repeated words and
repeated lines are intentional. The reading order is top to bottom, left to
right within a row of cards, and down the left column before the right in the
two-column example. Controls include a clear sentence, a blank frame and
icons, bar charts, waves, indicators and barcode-like patterns without text.
Other groups exercise game panels, contrast, font families, slanted and
softened lettering, numbers, punctuation, Turkish and accented Latin text.

Cases 193–220 also run separately with `--suite long-words`. They include
24 unbroken strings and four spaced prose controls. Compact JSON appears
alone, between labels, in a repeated array and inside a dialog with a heading
and footer. The other targets are URLs, Windows paths and qualified code
identifiers. The set uses light and dark backgrounds and type from 11 to 30 px.
The final four cases probe a three-word label at ±45° and ±90°. Use
`--suite expanded-220` for the set before these four, or `--suite expanded-192`
for the original set without the long strings.

Run `python -B tools/bench/ocr_accuracy.py --suite charts` to measure ten
charts. Three pairs keep the wording fixed while turning an axis title,
category ticks or trend annotations. Others combine opposing vertical axes,
slanted dates, gridlines and dark backgrounds. A separate count checks the
44 rotated labels. Each label's normalized words must appear consecutively
in the right order, anywhere in the document. This catches a reversed axis
title even at perfect word recall. It does not verify punctuation, uniqueness
of every occurrence or placement. Overall edit distance also counts changes
in reading order between chart elements. The reference follows the chart's
logical sections, which can differ from a spatial scan of individual ticks.

Use `--suite challenges` for the original 120 cases. The first 83 also run as
`--suite challenges-83` for comparisons with older runs. These include
the ten charts, nine binder, trend and diagram scenes, 13 interface scenes
and 51 isolated labels (three phrases at 17 angles each). The isolated
labels are scored for exact text. The interface cases include two-tone
progress bars, outlined subtitles, game counters, wide letter spacing,
terminal cursors, text decorations and keycaps. Four angle probes are also
in the default suite.

Use `--suite typography` for the 37 additional cases. The first 19 test
upright letter stacks, tracked capitals, counters, progress labels and
selected text. The next 18 vary fonts, spacing and layout on maps, signs,
diagrams, spreadsheet headers and charts. Controls include a seat map,
separate key labels, columns of numbers and rows of graphics. The 22
rotated headers and axis labels use the same word-order metric as the
44 chart labels. Stacked letters are upright, so their words count in
the regular word and exact-text metrics. The suite uses local Windows
fonts, including Bahnschrift, Palatino Linotype and Trebuchet MS.

Run `--suite stress` for five additional rounds of 15 images each. Use
`--suite stress-1` through `--suite stress-5` to measure them separately.
Each round combines five office, five plot and five game scenes.

| Round | Scenes |
| --- | --- |
| 1 | Turned receipts, inverted stamps, rotated charts and cards |
| 2 | Exact file patterns, hashes, tiny signed ticks and HUD counters |
| 3 | Folder spines, stacks of upright letters, grids and tilted map labels |
| 4 | Marked documents, contrast changes across plotted bands and moving captions |
| 5 | Mixed tables, dashboards, game boards, ambiguous rotations and separate controls |

The exact-label count checks each nonempty reference line as a contiguous
sequence of whitespace-delimited strings. It preserves capitalization and
punctuation, normalizes whitespace and NFC, and assigns each occurrence
once, longest sequences first. It ignores order between labels and position
on screen. Check document edit rates separately for row and column order.
These scenes include controls without lettering and are development cases.
Keep them separate from the default set when comparing older reports.

Use `--suite inverted` to extend the three isolated phrases beyond 90
degrees. Each is rendered at ±95, ±110, ±135, ±160 and 180 degrees.
The score is exact document text on the 27 images.

Use `--suite slanted-lines` for 50 images with several lines on one tilted
card or page. The other rotation suites turn one line at a time, so they
cannot show two neighbouring lines being joined. The set holds 24 short
notes in plain and rainbow ink, ten long pages, three posters with mixed
type sizes and four steep signs. Five more repeat a word on every line, and
four stack long single words. Every group except the steep signs has
upright controls with the same words. The report counts how many tilted
lines stay in one piece. The re-render benchmark accepts this suite too.

Use `--suite user-hard` for screens that a user reported as unreadable.
The pictures can show a private desktop, so they live in
`private/user-hard-cases` of the private repository only. The suite stops
with a message where that folder is missing. Add a picture and an entry in
`cases.json` for each new report, then add a generated case for the same
failure to a public suite. Reports still hold counts and case names only.

Run `--suite separators` as a separate check on 18 short uppercase
headings such as “A NEW” and “TYPE A”. Their ordinary word spaces
should survive any changes to grouping widely spaced capitals.

The **Long unbroken strings** section scores the target independently of
surrounding text. Exact requires one complete, whitespace-delimited copy
with matching case and punctuation. Multiple copies count separately.
No matching words means that none of the target's alphanumeric words
appear in the output. Misspellings can also cause this. Check the character
error rate and individual case scores for partial readings. A dialog can
pass the page presence check even if its entire middle line is missing.

Eleven curved captions appear twice. Each pair uses identical glyph pixels.
A 448 px image fits a single detector tile at 2× and a 736 px image places
the same caption across a seam. The JSON records how many raw words the
recognizer marked as curved. This helps distinguish accuracy on curved input
from use of a particular recognition path.

`--suite core` retains the original 41 OCR cases. `--suite screens` uses
seven monitor-sized pages from 1280 × 720 through 3840 × 2160 and 5120 × 1440,
including a portrait page. These reuse the same 101 words in six cards.
The reference reads each card completely, then moves down that column before
beginning the next column. Panel recall counts cards whose words all occur
contiguously in order. This exposes interleaved lines even when F1 is high.

`--suite desktop` draws six busy workspaces from scratch, each with 552
reference words across a shortcut grid, navigation pane, chart, paragraphs
and file list. Sizes range from 2000 × 563 with eight-pixel text through
3840 × 2160 and 5120 × 1440. The reference finishes each pane in turn,
reading rows top to bottom and labels left to right. Check misplaced words
and WER alongside F1. A recognizer can find all the words and still
interleave different panes.

`--suite recognition` is an OCR-only test of 16 generated screens with
8,510 word occurrences. Four calendars and four file tables exercise short
labels. Four pages of longer phrases check for errors caused by neighbouring
text. Four additional cases downsample the first four `small-desktop`
images to 80% of their original width and height. They share those labels,
so report them separately from independent test screens. Words on calendar
pages follow date order. Phrase columns read down and file lists read across.

`--suite numeric` draws 12 independent grids of short values beside synthetic
icons. Each label is drawn at four times its final size and the screen is
reduced using bilinear, bicubic or Lanczos filtering. There are 3,408 labels
and 4,375 normalized word occurrences, including times, decimal numbers,
versions, percentages and short names. Only the labels count as text.
Use the same grids for each configuration and check false positives and
missed words separately. This OCR test has no re-render reference boxes.

`--suite single-glyphs` checks whether suppressing false positives on icons
also removes real characters. Ten pages show a total of 2,240 individual
letters and digits on light and dark surfaces, including gradients, badges
and outlined cells. Four pages contain only generated shapes. Compare recall
on each labelled surface and count false positives on the four controls.
Repeated letters can mask substitutions in a word tally, so inspect reading
order and character edits too. This suite is specific to OCR.

`--suite colour` repeats UI words and numbers in the same positions across
five palettes. Its 3,240 labels include text distinguished mainly by hue,
faint text, dark themes and reversed foreground and background colours.
Five controls retain only the panel boundaries. Check each palette's
recall and the extra words on the blank controls before changing input
colour handling. This suite also measures OCR alone.

`--suite tables` measures a different workload with 2,776 two-digit cells on
12 pages at six resolutions. It covers bold and regular text, dark and light
backgrounds, alternating bands and faint values. The reference reads across
each row. Repeated values make order and duplicate errors especially important.
The [rendering benchmark](RERENDER.md) uses the same pixels and independent
cell layouts. Neither test identifies a case to the OCR pipeline.

Different text lengths can change how crops share a recognition batch.
Use `--suite density` to test that sensitivity on 13 generated screens with
2,011 labelled occurrences. Each of four grids grows one cell at a time,
with no change to earlier pixels. The grids cover seat IDs, two-digit
scores, small codes and stock numbers around 96, 192 and 256 labels.
These are reference label counts. Detection can split or merge labels.

The nine comparisons use independent fresh reads. A new match requires an
increase in occurrences of the newly added word. Lost and extra count
other changes in normalized word occurrences from the previous read.
Lost matches and recovered count only words in the earlier reference. A
removed false positive is a lost occurrence with no lost match.
Misplaced counts common words outside a longest shared sequence. For example,
an earlier false positive equal to the added word cannot receive credit
twice. Use the absolute scores alongside these differences. A stable wrong
word still counts as an error. Values do not identify individual cells.

```powershell
python -B tools/bench/ocr_accuracy.py --no-build --mode extra --suite density --precision fp16 --profile-recognition --timing-runs 5
```

`--suite small-desktop` adds eight busy displays with 5,618 labelled words.
Each page is drawn at three times the final resolution, then reduced with
Lanczos or bilinear filtering. The smallest labels use 19–25 source pixels
(about 6–8 final pixels per em). They include icon initials, repeated navigation
items, chart values, times, percentages, filenames and muted text. The reference
comes from the original typography. The [separate rendering benchmark](RERENDER.md)
uses a matching resampled lettering mask for the same pages.

`--suite refresh` independently compares eight targets with fresh OCR.
The first target is an unchanged control. The others change an indicator,
shortcut, sidebar label, chart value, sentence or file size, or remove a
line. Before every measured refresh the worker reads the same original
2000 × 563 workspace in a new session. That initial analysis runs outside
the timer. The worker and native packets must match their fresh references
byte for byte, including confidence, reading order, word positions and styles. Even
without timing, the worker checks one refresh per target. The per-target
table compares the fresh detector and recognizer calls with the mean calls
on refresh. The engine totals also include the reference and initial reads.
Only the target refresh is timed. For all refresh suites the console and
report timing summaries pool only changed targets. The per-edit table
includes the unchanged control. JSON keeps both `timing.changed` and
`timing.overall` so the full sample set remains available.

`--suite refresh-motion` separately measures a file-list scroll, short
and long centre-pane scrolls, a one-pixel shift of the whole screen and
a completely different desktop at the same size. The first three move
existing pixels and remove fully scrolled-out rows from the transcript.
The whole-screen shift keeps the same words. A fresh desktop with tiny
labels tests the cost when almost nothing can be reused.

`--suite refresh-scale` shrinks the last file date on a 3840 × 2160 desktop
from 18 pixels to 8, 10 and 12 pixels. Only one label changes size. The
reference text and all other pixels stay fixed. Each edit is checked against
an independent fresh read so a cached detector scale cannot hide stale words.

`--suite refresh-4k` and `--suite refresh-ultrawide` use the same method at
3840 × 2160 and 5120 × 1440. Each contains the unchanged control and three
edits to the sidebar, a sentence and a file size. Four frames stay within the
128 MiB input limit. Compare each changed target separately from the control.
The control can reuse a complete result. A changed screen must still cover every
monitor region, including unchanged regions eligible for verified reuse.
The first table counts Medium detector calls and total recognition batches.
The next table reports actual launches of all four engines before and after
reuse. It includes CUDA Graph replays and excludes the initial desktop.
The worker reads these counters outside the timed interval.

The production OCR pipeline, worker serialization, native decoder and
reading-block grouping produce the accepted document. Only the generated
`Monitor 1` header is removed. The
benchmark does not capture a monitor, open windows, register hotkeys, run a
screen reader or test overlay placement. Synthetic scores describe these
fixtures and cannot establish accuracy on a live desktop.

## Reading the evidence

Each run creates a unique `.work\evidence\ocr-accuracy-<id>` folder.
`report.md` contains overall, group and per-case results. `results.json`
records counts, input identity, executable and engine hashes, OS, GPU,
driver and build details. Comparisons require the same corpus digest and a
complete matching configuration. Compare on the same machine and driver
when isolating a code change. Failed runs retain their stage and exit codes.

- Word scoring uses Unicode NFKC normalization and case folding. Letters and
  digits form words, with combining marks retained. Punctuation separates words.
- Matched words count shared occurrences. Missing words are unpaired reference
  occurrences. Duplicates are surplus occurrences of reference words.
  Unexpected words are output tokens absent from the reference. A misspelling
  may therefore add both a missing and an unexpected word.
- Word TP counts matches, FP counts duplicates plus unexpected words, and FN
  counts missing words. Precision is `TP / (TP + FP)`, recall is `TP / (TP + FN)`,
  and F1 is `2 TP / (2 TP + FP + FN)`. The false discovery rate is the
  fraction of reported word occurrences that were false positives.
- Page accuracy reports exact word sequences and exact normalized text.
  Positive-page accuracy excludes negative controls. Text presence has
  its own page-level confusion matrix. False-positive rate is the share of
  text-free controls with any nonblank output, including punctuation.
  The open-ended word vocabulary has no countable true-negative set here.
- Misplaced words equal matched occurrences minus the longest common
  subsequence length. A missed word alone does not create ordering errors.
  A complete title requires its words in sequence with no interruption. Each
  occurrence counts once, with longer titles matched before shorter ones.
  Swapped titles can both be intact while their page order is wrong.
- Word error rate (WER) and character error rate (CER) count insertions,
  deletions and substitutions divided by the reference length. Character
  scoring preserves case and punctuation after NFC normalization and whitespace
  folding. Rates can exceed 100%. Counts are pooled before division. A zero
  denominator produces `null` in JSON and `n/a` in the report.

## Optional private corpus

Use only local PNGs you explicitly choose for testing. Put them next to or
below a UTF-8 JSON file under the work folder, for example
`.work\accuracy-input\cases.json`. Supply the expected text in reading order.

```json
[
  {"image": "sample.png", "expected": "First line\nSecond line"},
  {"image": "no-text.png", "expected": ""}
]
```

```powershell
python -B tools/bench/ocr_accuracy.py --manifest .work/accuracy-input/cases.json
```

This replaces the generated set. Use 1–64 static, opaque grayscale or RGB
PNGs, up to 8192 px per side, 16,777,216 pixels per image and 128 MiB of BGRA
data in total. Each reference can contain up to 4096 characters. Oversized
or malformed inputs fail the run. Use a blank reference for negative cases.

Pixels and recognized text travel through local pipes. Reports use numbered
case IDs for private inputs and retain no filenames, references, recognized
text or images. The corpus digest covers both the pixels and the references.
Keep the original input files and evidence local.


## Portable backends

`oku_read_directml_accuracy`, `oku_read_vulkan_accuracy` and
`oku_read_cpu_accuracy` read the same images over the same pipe protocol as
`oku_read_ocr_accuracy` and pass through the worker packet and the app decoder.
Build one with `cmake --build <build folder> --target oku_read_directml_accuracy`
and start it with `extra fp16 <repeats> default`. The first read of a page is
scored. Later reads are timing samples. `OKUREAD_BENCH_BUDGET_MIB` sets the
DirectML memory budget. Results for all suites are in
[decision 0031](../../docs/decisions/0031-portable-gpu-worker.md#tiny-and-small-models).

## Comparing accelerator latency

Use [the GPU worker comparison instructions](../../docs/decisions/0031-portable-gpu-worker.md#reproduce-the-comparisons)
for generated offscreen inputs. The scripts compare DirectML with TensorRT
or ncnn Vulkan at the inference boundary and compare two native DirectML
configurations over a whole page. They need no live desktop or capture.

Keep both workers warm, shuffle a balanced set of adjacent AB and BA pairs
and record the seed, run order, hardware, driver and build. Use the median
of the paired speed ratios with quartiles and inspect AB and BA separately.
Choose a fresh seed for a new trial. Reuse a recorded seed to replay an order.
Reject comparisons with different workloads or changed reading output.
Keep inference speed separate from whole-page speed and report cold setup
separately from repeated reads. No benchmark runs as part of a normal build.

### Comparing TensorRT SDKs on Windows

Use an x64 MSVC developer PowerShell with CUDA, the two SDK roots, the
Medium models from local setup and the Python dependencies of
`compare_trt.py`. Each build needs a fresh output folder. Only load plans
you built locally from the pinned models. The builds below are isolated
from OkuRead's engine cache and from each other.

```powershell
$work = ".work\trt-sdk"
& tools/bench/build_trt_probe.ps1 -Sdk $env:TENSORRT_ROOT -Output "$work\standard"
& tools/bench/build_trt_probe.ps1 -Sdk $env:TENSORRT_RTX_ROOT -Output "$work\rtx" -FixedRecognition
python -B tools/bench/compare_trt_sdks.py `
    --probe standard "$work\standard" $env:TENSORRT_ROOT `
    --probe rtx "$work\rtx" $env:TENSORRT_RTX_ROOT `
    --fixed rtx --out ".work\evidence\trt-sdk-$(New-Guid)" --seed (Get-Random) --repeats 18
```

The first probe is the reference. Add a third `--probe` to compare another
SDK. Every repetition uses each permutation of the probes once in shuffled
order. For three probes, six repetitions yield 36 blocks per case. Finish
all plan builds before timing. Each process checks its DLL version, uses the
same FP16 conversion and replays a CUDA graph with resident tensors. Timings
cover the launch through stream synchronization. The separate `load_first_ms`
measurement includes deserialization, context creation, input upload and
first execution. It excludes file reads, plan construction and graph capture.
TensorRT-RTX uses eager shape specialization without a saved runtime cache.
Every probe gets the same graph. OkuRead's standard runtime also replaces some
layers with its own CUDA operations (decision 0033). They are left out here, so
its installed plans run faster than the `standard` probe.

The normal recognizer accepts batches 1–8. On the tested RTX 4090, RTX SDK
1.8.2.18 failed during cuDNN execution context creation with that profile.
`-FixedRecognition` builds separate static plans for one and eight crops.
Pass `--fixed LABEL` for each such probe. Repeat with both SDKs fixed to
separate the effect of specialization. Use `--recognition-only` to omit
detector cases. The benchmark checks nonempty, finite outputs, exact CTC token
sequences and detector mask intersection over union of at least 0.99. It
does not test full-page reading, capture, the overlay or other GPU models.
