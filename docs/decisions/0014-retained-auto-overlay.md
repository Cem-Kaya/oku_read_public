# 0014 — Retained Auto-refresh overlay

Owner request, 2026-11-05: an Auto refresh must update the existing overlay,
without clearing it for the duration of the next read. Keep unchanged text
and reading targets in place, including at As fast as possible.

## Capture and publication

Before each product read, verify `WDA_EXCLUDEFROMCAPTURE` on every own top-level
control, drawing and reading window. Leave the accepted snapshot visible. The
existing broker composition barrier still precedes worker capture (since 0021
it flushes only after a recorded exposure of an own window); failure
rejects the request without starting capture. The separate document window
still closes before capture. Screenshot-testing mode restores its indicated
policy only after the request ends; new staged windows stay excluded while busy.

Build replacement glyphs and changed stock Text providers without revealing
them. Once request authority is checked, publish new pixels onto existing
drawing planes when their packed origins match, including bounded resizing.
Before their pixels change, apply the union of old/new word regions minus the
controls; immediately afterward apply the exact new region. This avoids clipping
new words against an old region during a retained update.
Reuse an entire drawing object
when source geometry, text, drawing eligibility and palette match. Reveal new
windows and hide retired ones in one deferred visibility batch. Close, Pause,
session invalidation and reentrant cancellation hide both presentations.

Within Auto and the same overlay session, reuse unchanged paragraph providers.
Reading hosts may survive shrinking content and bounded growth down/right on
the same monitor, retaining their origin and the existing per-host/aggregate
pixel budgets. New hosts have up to 64 pixels of allocation slack where the
monitor and budget permit. Changed word regions are prepared separately.
An unambiguous nearby paragraph with identical text and line structure may move
its existing provider. Matching must be mutual across old and new paragraphs,
so an inserted duplicate cannot steal an unchanged paragraph's provider.
Its owned geometry and word shape are staged and rolled
back together. A changed Name always gets a new child HWND, and retired
children are destroyed even when their host survives. Kept objects own bounded
copies of their own chunk, so they do not reference a destroyed presentation or
pin complete historical batches. Child IDs are unique across staged and retained
children, and sibling/UIA order is restored to current paragraph reading order.
Manual Refresh still retires old providers. Queued result messages wait until
publication ends; accepted rollback does not hide the retained presentation.

If a retained replacement cannot be prepared, preserve the previous accepted
snapshot, report failure and stop Auto. Initial visual failure retains the
existing document-only fallback. No automatic retry or background queue is added.

## Position stability and fresh evidence

Match freshly recognized identical words one-to-one on the same monitor,
independently of OCR line segmentation. Ignore export-local provenance when
comparing rendering. A unique match may keep its displayed word box and
fractional drawing corners when every box edge and every corner in desktop
coordinates is within **64 physical pixels**. The owner requested a 50–100 pixel
position range on 2026-11-06. For projected words, compare desktop corners after
removing their common translation: independent origin rounding may change box
dimensions by two pixels, but relative corner shape noise remains limited to
one pixel. Non-projected width/height tolerance remains one pixel; resizing is
not treated as translation jitter.
Text and drawing eligibility must match. Fresh colours remain fresh; a colour
change does not disable placement anchoring. Compare against the displayed
anchor, so successive observations cannot drift. Validate all adjusted lines
and the batch. Resolve conflicts by reverting only affected anchors in at most
eight monotonic rounds. A left-to-right pass releases a whole reflow chain in
one round; the final round also releases any still-invalid line. If anchoring
grows the aggregate surface beyond its pixel budget, release positive-growth
lines, largest growth first, until it fits. Other lines keep their anchors.
Only a remaining global validation failure abandons all snapping. Numeric
in-memory counters distinguish local reverts, global abandon, ambiguity, shape
and position rejection, consensus matches and fresh colour changes.

Require mutual nearest spatial occurrences with a four-pixel lead over the next
candidate. If another identical label exists within the range, only offsets of
at most four pixels may anchor; a large move is never inferred solely from the
nearest duplicate. Two independently unambiguous words on the same old/fresh row
with shifts agreeing within two pixels may disambiguate repeated line-mates.
Existing mutual matches retain their four-pixel residual band when they agree
with the row consensus. All surviving mutual matches claim their old occurrence
before extensions are considered. An extension's residual must be unique,
within two pixels and one-to-one; ties or disagreeing
votes reject that extension. This does not create a match from repeated text
alone. Coherent-motion guard: four matched words across at least two
old and fresh OCR rows moving together (within two pixels) by more than eight
pixels follow the fresh result. Other words retain their own anchors. This is a
geometry heuristic for scrolling/layout motion, not an input or application
inspection. Small or sparsely recognized moving blocks can remain anchored
until they exceed the 64-pixel range.

Text edits, missing words, ambiguous matches, movement beyond the bound,
different monitors and changed drawing eligibility take effect in the next
accepted result. An edited neighbour does not move unchanged words. No absent
word is carried forward, no inference is skipped and repetition never becomes
evidence. A genuine isolated movement can remain anchored until it exceeds the
position range. Palette changes still repaint immediately.
Host repartitioning, growth left/up beyond allocation slack or resource bounds
may still retire unchanged children. A sustained isolated offset inside 64
pixels remains an explicit dead-band tradeoff. No previous raw observation or
temporal release rule is added without measurements of real jitter; two-state
flapping must not silently become a new source of visible jumps. Colour and
eligibility remain fresh; their new numeric counters allow measurement before
any hysteresis policy is considered.

Owner check, 2026-11-06: the retained build substantially reduced the blank
flashes, but small word jumps remained. Two generated counterexamples reproduced
gaps in the original whole-line rule: an edited neighbour disabled matching,
and exact fractional-quad equality disabled subpixel anchoring. The per-word,
desktop-corner comparison above corrects those gaps. The owner then requested
the larger position range, with conservative duplicate, shape and coherent-motion
guards. Neither revision retains unobserved text. This feedback is not a claim of
physical scanout acceptance for the revised build.

OkuFlow's shadow planner was read at `8bc2c4a1144129fbd1325ab37f22cc1aada9b8c6`:
`include/okuflow/common/uct_region_planner.hpp`,
`src/common/uct_region_planner.cpp`, and `docs/uct_region_planner.md`.
The relevant principles are distinct spatial occurrences, bounded state,
fresh-result authority and immediate edits. Its observation-only regional
scheduler is not copied or activated; this is native presentation retention.

## Acceptance

[Decision 0017](0017-visual-row-reading-groups.md) extends provider retention
to unchanged literal paragraphs with different detector/fallback segmentation.
The Auto fixture requires identical provider HWNDs across those changes.

Desktop-free fixtures cover anchored jitter, edited neighbours, fractional
corners, resegmented lines, fresh colours, omissions, movement, duplicate labels,
monitor/eligibility changes, overlap rejection and chunk ownership.
Private-desktop runtime fixtures check actual WinEvent hide/destroy events,
HWND geometry, capture affinity, held UIA names, partial edits, omitted lines,
empty results, resource stability, Pause/Resume and failed capture barriers.
Generated bitmap tests compare unchanged word pixels with alternating 48-pixel
position noise while a neighbouring counter changes. A rapid Auto fixture
includes fractional corner noise, 32/48-pixel word offsets and same-row edits,
preserving stable paragraph providers throughout.
Additional fixtures include a first-position counter that grows, independently
noisy corners crossing half-pixel boundaries, repeated prose with 5–8 pixel
offsets, growing/removed reading-host extents, moved same-Name targets, and actual
UIA descendant order plus unique child IDs after repeated edits.
Existing cancellation/publication, high-contrast and reading regressions remain
required. These checks cannot establish physical scanout flicker or actual
Narrator/NVDA/Magnifier speech acceptance; an owner-reserved reading check must
retain one unchanged snapshot for 60 seconds.
