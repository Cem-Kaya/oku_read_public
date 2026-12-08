# 0007: Draw readable text when precise visual fitting fails

Status: owner decision, 2026-11-03; implementation acceptance pending.

The owner prefers visible recognized words even when their source-ink fitting
is imperfect. A failed precise fit must therefore use a best-effort drawing
instead of being sufficient reason to leave readable text undrawn. Some skew,
scaling or imperfect alignment is acceptable; completely missing drawing
should be uncommon.

Keep confidence/verification and the original OCR literal unchanged. A
best-effort rectangle does not make the original source-ink fit valid. First
retain every existing accepted target and precise drawing. Render an already
positioned reading-only word using the complete literal fitted into its box.
For otherwise omitted words, try a disjoint part of its OCR rectangle; if that
rectangle is fully occupied, bounded nearby placement on the same monitor is
allowed, with movement limited to one original word-height on each axis.
The complete literal may use independent horizontal and vertical scales.
Unknown or indistinguishable fallback colours use contrasting ink and an
outline, without a filled background in text-only mode. Precise words retain
their original palette and pixels. Newly added fallback lines stay separate
from the existing paragraph graph; promoting an already positioned word keeps
its paragraph. These drawing policies survive the source-wire round trip.
Preserve all existing text and targets. Monitor, allocation, packet,
privacy and cancellation bounds still apply. No missing OCR text is guessed.

The complete reading document stays independent. Tests must measure actual
word pixels and numeric instance identities, distinguish approximation from
precise fit, and report concrete coordinate/resource failures rather than
claiming every recognized word always fits on screen.
