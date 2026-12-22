# 0020 — Two-stage detection and recognizer cascade

Status: selected for 0.2.12 with owner-accepted reading tradeoffs; full release qualification pending.
Date: 2026-11-13.

The owner explicitly accepts very small reading differences for speed. Medium
remains mandatory; Tiny detection and Small recognition are independent optional
accelerators. This acceptance does not waive detector gates.

Atlas v1.1: Tiny scales 1 and 0.5, threshold 0.1, dilation 32, half padding 64,
halo 64, atlas 960 square, tall threshold 64, cutoff 0.6. Preserve no-split,
tall, half-only, artificial-edge guards and page fallback.

Small handles source crops at or below 48 px. Medium retries on zero tokens,
any word confidence below 0.8, minimum token confidence below 0.5, mean below
0.95, or tokens*48/valid_width below 0.12. R8 is selected after I6 labelled and warm timing gates. Retries collect per
recognition pass, at most eight per call, on the existing Medium context and
N1..8/H48/W1024 profile. Final partial calls bind the actual valid N, with no
zero-tensor padding or new plans. Private `OKUREAD_TEST_RETRY_BATCH1=1` retains
the batch-one control; R4 remains a private comparison. Reuse authority includes
the effective retry policy. Both timing cohorts are complete; final build and
selected-policy revalidation are recorded in the phase-3 report.

## Round 5 blank-crop veto amendment

Status: accepted by the owner on 2026-11-25. Enabled by default for 0.2.21.
Date: 2026-11-24.

When Small emits zero tokens over the valid prefix, skip the Medium retry
only if the rectified crop spans at least 512 recognizer columns and the
minimum blank posterior over that prefix is at least 0.35. Keep every other
Medium retry condition. The width is in model coordinates. The existing CTC
readback carries the blank posterior, and verified-result reuse includes the
thresholds and effective policy. Private qualification can restore the
previous retry rule with `OKUREAD_TEST_DISABLE_BLANK_VETO=1`.

Calibration used 5,413 Small crops across 44 TUNE pages, including 24 synthetic
menus. The calibration excluded candidate thresholds that dropped a Medium
word from a crop intersecting a supplied label. The selected 0.35 threshold
includes the predeclared 0.10 margin. Long blank windows over actual lettering
were rare in TUNE. On the 170-page Round 5 proposal audit, the veto removed
133 unaccepted raw words from 18 menu pages and preserved all exact labels.
The largest change, on held4-menu-01, removed 25 unaccepted raw words.

## Accuracy

B is main, C the full release. Percentages and percentage-point deltas are
copied from phase 2, including losses.

| Group | Labels | Exact B/C/delta | Recall B/C/delta | CER B/C/delta | False B/C/delta |
|---|---|---|---|---|---|
| LEGACY | 3417 | 3409/3409/+0 | 99.766/99.766/+0.000 | 0.148/0.148/+0.000 | 74/68/-6 |
| TUNE | 8154 | 6550/6654/+104 | 80.329/81.604/+1.275 | 8.153/7.870/-0.283 | 84/79/-5 |
| HELD-OUT | 8140 | 6579/6647/+68 | 80.823/81.658/+0.835 | 7.749/7.721/-0.028 | 95/93/-2 |
| HELD2 | 4040 | 3198/3211/+13 | 79.158/79.480/+0.322 | 8.629/8.704/+0.075 | 78/75/-3 |
| HELD3 | 2317 | 1418/1398/-20 | 61.200/60.337/-0.863 | 18.883/19.145/+0.262 | 344/191/-153 |
| HELD4 | 2408 | 1484/1477/-7 | 61.628/61.337/-0.291 | 17.961/18.001/+0.040 | 318/187/-131 |
| HELD5 | 1810 | 1129/1123/-6 | 62.376/62.044/-0.331 | 17.647/17.736/+0.089 | 343/204/-139 |

LEGACY recognizer raw: 180 lost / 180 gained of 9983. Detector raw: 4/9983 lost.
HELD3 exact labels −20/2317; HELD4 −7/2408; HELD5 −6/1810.

## Timing and memory

Complete delivery improves on 16 of 24 warm pages and 24 of 24 after-idle pages.
Supplied warm complete 251.52/253.63 ms is slightly slower. Dense warm complete
1432.90/1057.26 ms; dense reuse OCR 32.55/3.28 ms and complete 544.29/553.58 ms.
File requests do not measure OS capture latency.

Engine context plus maximum-shape tensor buffers (excludes weights and shared
pipeline/driver allocations): Medium detector 304358400 bytes, Medium recognizer
251224064, Tiny detector 89683456, Small recognizer 168632320. Sum On 813898240,
Off 555582464 bytes. CUDA resident allocation 1050 versus 794 MiB. Default
admission cap 1536 MiB; On charge 1306.00 MiB includes 256 MiB graph reservation,
leaving 230.00 MiB. Off charge 922.00 MiB leaves 614.00 MiB. Source/capture and
persistent driver allocations remain separate.

## Settings and fallback

Accessible persisted Extra models defaults On. Off skips optional verification,
RAM retention, preparation and admission; phase 2 verifies main-equivalent output.
Missing, corrupt, unverified, failed or over-budget optional models fall back
independently. Changing the setting drains/replaces the pipeline and purges reuse;
the labelled document stays until Refresh or Close. Resident read wake hints and
300 ms Auto precursor are enabled. The resident trigger ends when the image
is available, on cancellation/Close, or at its 1000 ms bound plus completion
of submitted work; no periodic idle inference.
OKUREAD_EXTRA_MODELS=0 skips optional downloads and saves Off; absent preserves the saved choice (default On if missing), with downloads
skipped for saved Off; explicit 1 saves On and downloads. OKUREAD_PREPARE_GPU=1 prepares
available engines during setup; otherwise first-read preparation stays offline.

Turning Extra models On without the optional files retains silent Medium fallback.
Re-run setup with `OKUREAD_EXTRA_MODELS=1`, or use Repair after saving On,
to fetch the optional models.

## Rejected alternatives

- Coarse scale-1 gate: small-text losses.
- Lattice trim: not adopted in the frozen guarded route.
- Stride-2 proposer: no qualified accuracy advantage.
- Size-routed recognizer without retry: doubt fallback needed for reading quality.
- Width buckets/batch 32: separate profiles and unsuitable measured tradeoffs.
- Skip-only tiles: no qualified replacement for atlas refinement.
- Holding GPU clocks: persistent GPU policy changes excluded.

## Evidence boundary

Phase 2 binds the exact receipts,
per-bin accuracy, timing and memory qualifications. Hardware is limited to
RTX 4090 / driver 621.14 / Ryzen 5900X / MSVC 19.44 / CUDA 12.9.86 /
TensorRT 11.4.0.106. No real-desktop measurement, game acceptance, manual
Narrator/NVDA/speech acceptance or small-VRAM card result is established.
Manual acceptance requires keyboard, large text, high contrast and manually
configured Magnifier read-aloud with an unchanged 60-second document.


## I6 selection evidence

Both batched arms pass all seven corpus gates versus R1, with 23919 exact
labels each, equal overall, and zero raw losses on 20 protected files. R4's
aggregate recall/CER/false-word scores are unchanged; R8 adds 0.00869395118346361
CER points on TUNE and one false word on HELD3, within the accepted bounds.
R4 has zero text/segmentation changes; R8 has eleven, retained locally with both
strings and label associations. LEGACY raw R1 has 9979 words; both arms lose/gain
0/0 versus R1 (the earlier main denominator 9983 includes detector-side losses).

Warm timing uses B/R1/R4/R8/R8/R4/R1/B, ten non-first reads per arm/page and two
separate first reads on nine requested pages. R4 improves the two menu-01 targets
by 26.641526248098558% and 26.414379614139662%; its largest slowdown is game,
0.12094373325393093%, below 2%. R8 improves the targets by 29.240140233592093%
and 28.97488672444656% and improves all nine pages; its smallest improvement is
game, 0.6633298600773996%. R8 is faster than R4 on each measured warm page and
is selected. Complete-delivery values and first reads are retained separately.
The supplied page is frozen scene `full`; requested HELD5 menu-00/01 map to
`held5-final-menu-00/01`.

The separate 20-second caller-gap cohort also completes 72/72 hosts and 432
reads, with ten non-first reads per arm/page. R8 improves OCR on all nine pages
versus R1, including 29.303858032280196% and 29.246211026023307% on the two
menu-01 targets. R4 is 2.0855424786897503% slower on dense after the idle gap;
this exception is retained. The selection gate uses warm OCR, as requested.
Every recorded non-first caller gap is at least 20 seconds; this does not
establish exclusive physical GPU idle. All nine existing plans and all 170
frozen fixture images are unchanged after measurement.

Twenty identical GPU crop tensors were compared at N1, N8 duplicates and N8
with seven real neighbors. The model exposes post-Softmax probabilities, so
true pre-Softmax logit differences cannot be measured without a different plan.
Largest N1-relative probability difference in the selected twenty is
0.0312362015 in both N8 conditions. The inspector exposes 161 layer names and
FP32 I/O bindings, without internal BF16/FP16 precision; the recipe is BF16.
No new engine, profile or plan was built. This numeric diagnosis is excluded
from timings. See the phase-3 report for case tables and the exact local receipts.

## Amendment, 2026-12-22: native scale first, readings per label

- The Medium detector reads a page with enough text at native scale, or at two
  thirds of it for large type on a large screen, before it uses double scale.
  Tiny's labels decide whether that reading holds. With more than 9% of them
  missing, the page is read again at the next larger scale and nothing of the
  first pass is kept. The rejected coarse gate above is different: it skipped
  areas, while this pass still covers the whole screen.
- A character that stands alone and upright is read upright first. The sideways
  readings are alternatives and need better evidence to win.
- A refresh no longer has to be byte-identical to a fresh read. An unchanged
  label keeps its known frame when the detector finds it within half a pixel,
  and readings are saved per label instead of per recognizer row.
- One or two recognizer rows run in a batch of two. A saved reading serves both
  batch sizes.
