# 0001 — Capture and overlay qualification

Status: **proposed; Phase 0 acceptance blocked**.

The [2026-10-29 owner clarification](0002-gpu-resident-handoff.md) permits a
measured GPU-to-GPU copy; CPU image round trips remain forbidden. This record's
direct-access experiments are historical candidates, not a mandatory direct-only
architecture requirement.

The owner requirements and revision 3 of the core design remain authoritative. This
record reports evidence and unresolved dependencies; it does not approve an
unmeasured architecture or an undocumented shipping window band.

WGC whole-monitor capture is still the preferred source candidate. Actual WGC
graphics registration failed on the local setup. Its original shared allocation
can be opened for allocation metadata; an external-memory CUDA view has passed
offscreen reference fixtures and actual BGRA8/FP16 read/completion/release probes.
The reserved source-pattern campaign did not pass reproducibly: a clean repeat
was followed by localized mismatches in both generations. An independent
D3D11 reference passed offscreen and four subsequent actual-frame runs, but
the existing failure has not been explained or waived. An allowed owned-GPU-copy
candidate passes offscreen checks and one authorized actual WGC batch: both
BGRA8 known-source generations and FP16 two-reader completion/release passed.
It still awaits bounded reuse/retirement, loaded cost and full qualification.
Actual source correctness, producer ordering, safe OS-frame lifetime,
backpressure and application/driver command traces remain open. No supported
production direct-capture contract has been accepted.

The overlay/window/input/UIA host recipe remains unselected pending S12, S4,
S5 and S8. Ordinary documented windows are the default candidate. UIAccess,
certificate installation and undocumented bands are not enabled by this record.
Qt6 Widgets remains the working shell/panel default. Detail factor k remains 1.

Package identity and border-consent policy, script coverage, measured resident
model/overlay/frame-pool/owned-image VRAM, finite monitor/density coverage ages, quality
floors, minimum hardware and UIA exposure policy remain unresolved. No tier
drop or CPU image staging silently resolves a conflict. An explicit GPU copy is
now an allowed candidate requiring its own real-source/lifetime/cost evidence.

Production capture/frame interfaces and final window recipes stay gated until
their corresponding feasibility tests pass. Testable independent core work is
tracked separately.

The experimental application has since passed two existing-desktop snapshots,
native window recipe checks, complete first-document MTA UIA access and Close
clearing in `prototype-desktop-0a40ad33ce394bd0a9c76443c6c222d2`. This scoped
mechanical pass does not select the production host recipe or accept known-source
exclusion, physical input, Magnifier/Narrator/NVDA reading, game behavior or the
remaining Phase 0 evidence. The owner's subsequent reading feedback and corrected
manual test are recorded separately in the implementation status.
