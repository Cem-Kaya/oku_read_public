# 0002 — GPU-resident handoff may copy between GPU allocations

Status: **owner constraint clarification accepted, 2026-10-29; backend acceptance open**.

The owner clarified: "zero copy to cpu gpu to gpu copy" is permitted. This
supersedes the 2026-10-28 requirement that CUDA must read the original captured
allocation. Screen images must remain GPU-resident; no CPU image staging or
image readback is an accepted production handoff.

A documented GPU-to-GPU copy into an application-owned texture/buffer is now
an allowed candidate. Log its bytes, allocation/residency, GPU duration and
completion interval separately. It must not be described as zero GPU copies.
Direct access remains a possible measured optimization, not a mandatory gate.

The intended copy ownership sequence is:

```text
Acquire OS frame -> enqueue GPU copy -> prove copy complete -> return OS frame
                       |
                       v
Owned GPU image -> CUDA map/readers -> close readers/join -> unmap complete
                -> reuse or release owned allocation
```

All reader joins, cancellation, generation/privacy authority and bounded work
requirements remain. A timeout is not a completion receipt. Copy completion
cannot be inferred from CPU command submission. An owned buffer cannot be
overwritten while CUDA still reads it. One-shot completion stops capture and
releases image resources; optional model residency remains a separate policy.

The owner's question about roughly 1 ms is a performance hypothesis, not an
accepted end-to-end latency limit. Measure warm GPU copy time, CPU submission/
completion waiting, allocation and CUDA handoff separately. Asynchronous copies
may overlap independent work; same-frame readers still wait for their copy.
Game-loaded behavior, actual WGC formats and retained-frame recovery need
separate evidence.

This clarification does not close S1 source correctness, S11 actual handoff/
lifetime qualification, S12 window/input qualification, accessibility or resource
gates. It authorizes no desktop reservation. A later, separately authorized
BGRA8 source-pattern/FP16 copied-frame batch passed and released the desktop;
new visible runs still require current availability. Backend acceptance remains
open despite that positive feasibility evidence.
