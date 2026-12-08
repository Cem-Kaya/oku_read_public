# 0010: Ordinary printed characters must not suppress a recognized phrase

Date: 2026-11-03. The owner reported missing orange headings and asked to
reduce similar omissions beyond that example.

The Medium recognizer confidently returned a heading as two chunks, with a
middle dot joining the first two printed words. The imported token-risk rule
rejected the dot and marked the complete joined chunk uncertain. Both drawing
and the reading document then omitted those words. Detector coverage, model
confidence and fitted source ink were already sufficient.

Ordinary Unicode punctuation is now accepted by the token-risk classifier.
This includes middle dots, bullets and language-specific commas, quotation
marks and stops. Connector punctuation and backslash retain their previous
notation/file-token rules. Confidence thresholds, explicit verification flags,
control/encoding checks, source-position validation and memory budgets are
unchanged. This is a local policy correction to the pinned import
described in decision 0004, not a different OCR model or precision.

Literal recognized punctuation is retained. We do not split every dotted token
or delete its dot: doing so could change proper names and mathematical text,
and would change token confidence and geometry rather than repair the filter.
Existing average-confidence semantics are also used for accepted hyphenated,
slashed and other compound tokens. Read-aloud pronunciation of joined dotted
words remains part of the owner trial.

Independent reviews found the same whole-chunk omission in other classes that
the pinned Medium dictionary can emit. The bounded extensions also preserve:

- Currency symbols, full-width decimal digits, copyright/registered/trademark
  signs and Celsius/Fahrenheit signs, without changing their literal meaning.
- Nine Japanese spelling marks: U+3005, U+3035, U+309D, U+309E, U+30FC,
  U+30FD, U+30FE, U+FF9E and U+FF9F. Other modifier letters keep their gate.
- Valid supplementary letters classified as complete Unicode scalars. The
  previous per-unit loop rejected both halves of genuine CJK letters. Emoji,
  unassigned scalars, isolated surrogates and malformed encodings stay refused.

U+3000 IDEOGRAPHIC SPACE is the dictionary's second whitespace class. CTC word
decoding now uses it as a word boundary alongside ASCII space, keeping each
side's confidence and source span separate. Document word spacing is normalized
as for the existing ASCII boundary. Arbitrary punctuation is not a boundary.

The native classification table is regenerated from exhaustive measurements of
the independent Qt oracle: all BMP units and all 1,048,576 supplementary scalars.
Against the prior qualified table, 671 previously refused BMP units become
accepted (592 punctuation, 55 currencies, nine spelling marks, ten full-width
digits and five printed symbols). BMP acceptance is 50,690; whitespace is
unchanged. Supplementary acceptance is 96,518 letters in 296 measured ranges,
including all 204 supplementary CJK classes in the pinned dictionary. These
counts are decoder-policy measurements, not measured real-screen recognition
rates. Both implementations must pass byte-exact differential tests, including
negative confidence and verification controls.

The supplied crop, clean slide and browser scene are retained as opt-in local
fixtures. Source-position checks accept different correct word segmentation,
reject matching words elsewhere on the screen, and require native pixels for
positioned readable targets. Zoom, phase, placement, contrast and tilt variants
record recognition misses separately from filter/export/drawing omissions.

Numeric diagnostics now distinguish token-policy refusal from model confidence.
Their finite geometry trace covers 512 observations per mode, and the file-test
wrapper accepts the diagnostic's numeric origin field instead of discarding
all source-position evidence. No recognized text or images are saved by these
tests. Runtime inference, capture, model weights and plans are unchanged.

Retained failures include an early over-broad punctuation branch that admitted
backslash and failed the independent unit invariant. The final branch explicitly
keeps the file-token restriction. Another full run had a transient GDI-object
excursion; the original failure and passing focused controls are retained. No
resource threshold was loosened. Wider script/notation exclusions and arbitrary
pictograms remain separate policy limits; this change does not claim universal
Unicode or real speech qualification.
