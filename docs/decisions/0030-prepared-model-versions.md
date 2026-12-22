# 0030: Keep prepared models across updates

Date: 2026-12-22. The owner asked why models are prepared again at every update
and asked for a version number that decides it. In the same message the owner
accepted a longer setup for faster text recognition.

## Problem

The first read prepares each model for the user's GPU. The result is a `.plan`
file in the installed asset generation. An update creates a new generation, and
setup copied only the downloaded models into it. The plans were still valid, but
they stayed behind and were deleted with the old generation. So every update
cost the user the whole preparation again.

## Decision

- Setup copies the prepared plans into the new generation when it updates
  OkuRead. It keeps a plan if the file is intact, its version is current and its
  model is installed. It copies at most 1 GiB.
- A plan that cannot be kept is prepared again on the next read. It never fails
  setup. The old generation is not changed, so a rollback still has its plans.
- `include/okuread/ocr/plan_version.hpp` holds one version for detectors and one
  for recognizers. The app and setup share it. The version is part of the plan
  header and of the recipe hash.
- Repair keeps no plans. It must be able to replace one that no longer works.

The recipe hash still decides whether a plan fits the GPU, the CUDA and
TensorRT runtime, the model and the build settings. The app checks it before it
uses a plan. Setup cannot compute that hash, because it has no GPU access, and
uses the version instead.

## When to raise a version

Raise it when users must prepare that kind of model again:

- the optimization level or another build setting changed;
- the TensorRT version changed;
- plans built by an earlier version turned out to be wrong.

Do not raise it for an app release, for a change in how pages are read, or for a
new model file. A new model file has a new hash, which already drops the old
plan. Raise only the kind that changed, so the other plans are kept.

## Optimization level

All four models now use TensorRT optimization level 4 instead of 2, as version 2.
This update therefore prepares all of them once more. Later updates keep them.

Measured on an RTX 4090 (driver 621.47, TensorRT 11.4.0.106, Windows build
26300, Ryzen 5900X). Every timing compares interleaved reads of the same
generated pages and includes the control twice.

| Recognizer level | Mean of 51 pages |
|---|---:|
| 2 | 40.2 ms |
| 2, again | 39.8 ms |
| 4 | 36.7 ms |
| 5 | 36.8 ms |

Level 5 recognizers are no faster than level 4 and take much longer to prepare.

| Detector level, with level 4 recognizers | 32 pages | 13 small changes |
|---|---:|---:|
| 2 | 30.0 ms | 12.0 ms |
| 2, again | 29.8 ms | 12.0 ms |
| 2, another build | 30.2 ms | 12.8 ms |
| 4 | 29.5 ms | 11.6 ms |
| 4, another build | 29.5 ms | 11.5 ms |

The detector gain is small. It is largest on small changes at 2000x563, about
1 ms, and not measurable at 5120x1440 or 3840x2160. The owner accepted about 2.5
minutes more of one-time setup for it, provided that updates do not repeat it.

The finished build prepared its own models from empty and was compared with
the previous build (level 2) and with the version before the reading changes of
the same day. Two rounds of three timed reads, no other OCR process running.

| | Pages | Before the reading changes | Level 2 | Level 2, again | Level 4 |
|---|---:|---:|---:|---:|---:|
| Fresh reads | 51 | 56.0 ms | 40.0 ms | 40.1 ms | 36.7 ms |
| Small changes | 13 | 15.0 ms | 12.2 ms | 12.2 ms | 11.3 ms |

50 of the 51 fresh pages and 12 of the 13 small changes are faster than at level
2. On all 42 generated suites (691 pages, 86,725 words), word edits went from
13,780 to 13,575, character edits from 40,661 to 39,851 and matched words from
85,802 to 85,827. 122 pages read differently, some worse. One
upside-down sign in `inverted` lost its three words. Two of three level 4
detector builds lose it; the third and all three level 2 builds read it.

Preparation from an empty cache, one run each:

| | Level 2 | Level 4 |
|---|---:|---:|
| Medium detector | 38 s | 131 s |
| Medium recognizer | 58 s | 137 s |
| Tiny detector | 28 s | 76 s |
| Small recognizer | 45 s | 100 s |
| All four | 169 s | 445 s |

The setup card now says **This can take several minutes**, and a first read that
prepares models is stopped after 40 minutes instead of 20, so that slower
computers keep the margin they had. Each finished model is saved, and the next
read continues from there.

## Tests

- Window-free Windows tests: 28 of 28 passed, including the new `setup_models`.
- Hidden private desktop (`run_native.ps1 -Mode Isolated`): 17 of 17 passed.
- Linux `linux-vulkan` preset: 22 of 22 passed in WSL.

## Real update

0.2.35 was installed over 0.2.34 on an RTX 4090 and prepared all four models
once, in 454 seconds with quiet setup. Another 0.2.35 package installed over that
took 15 seconds and kept all four models byte for byte. The settings and the
start with Windows entry did not change.

## Not tested

Only an RTX 4090 was measured; preparation takes longer on slower computers.
