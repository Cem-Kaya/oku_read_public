# Native overlay toggle and independently fitted fallback

Owner decision, 2026-10-31. This updates the repeat behavior in decision 0003
and the earlier Ctrl+Alt+G refresh rule.

Ctrl+Alt+G turns the overlay on or off. From closed, it starts a new one-shot
read of every enabled monitor. While the overlay is open, including during a
read, it closes and clears the snapshot, revokes late-result authority and
cancels work. The tray app stays available. The next press starts a fresh read;
it does not resurrect a stale snapshot. Refresh OCR remains the explicit action
for replacing an open snapshot, retaining the previous result on failure.
Ctrl+Alt+O and Ctrl+Alt+T keep their existing controls/document actions.
Ctrl+Alt+R remains unused.

The first integrated native-app owner trial confirmed visible controls and
sampled Magnifier point reading with hold-clicks off. The title was reported
as readable character by character but absent from replacement drawing. That
is partial acceptance and a visual defect, not complete OCR or speech coverage.

The source-file regression already distinguished the recognition hypotheses:
the original rectangle recognized the full title while the optional curve fit
did not. The earlier repair recovered reading but refused all fallback drawing,
even after a successful source-ink fit. That blanket refusal is removed.

A fallback may draw only if its original rectangle independently passed the
detector qualification, recognition is confident and does not require review,
and the source-pixel ink fitter completed with a successful, unambiguous result.
Its fitted mapping must be finite, convex and inside the source image. A ribbon
mapping, incomplete/ambiguous fit, low-confidence result or invalid mapping
cannot gain drawing authority through this fallback. Full reading text stays
independent of visual success.

The recovered drawing is a fitted rectangular alternative, not proof that the
rejected curve model was correct or that arbitrary curved typography can be
replaced exactly. The supplied images exercise production native glyph
rasterization in memory on an isolated test desktop. Owner-visible fitting and
speech still require a reserved trial; no screen capture or input is involved
in the offline regressions.

The newer supplied title also exposed split detector components with different
slants. A bounded adjacent-region retry recognizes the source pixels together.
It does not concatenate predicted strings; superseded fragments must agree
with the separately recognized whole word. Genuine ribbon mappings remain
separate. Retry geometry still requires the independent source-ink fit.

Large words must not lose colors solely at the former 262,144-pixel cutoff.
The foreground/background scalar decisions are retained, while the body grid
adapts to a maximum of 65,536 samples. Flat recoveries measure bounds from actual
foreground-core pixels so a connected bright/dark scene patch cannot inflate
the fitted glyph box. Ordinary non-fallback fitting keeps its prior behavior.
The native spatial line retains the same pixel budget with symmetric dimension
limits, instead of an unrelated 256-pixel height cutoff.
