# Pristine OkuFlow OCR reference snapshot

Source: private `Cem-Kaya/oku_flow`, commit
`c0e33a22bcdd9e711a114d3c155134b36242534d`.

`tools/import_okuflow.py` reads Git objects at that exact commit. It snapshots
49 files including the recursive quoted-include closure, pinned data inventories
and original license/CLA/commercial notices. `provenance.json` records every
SHA-256, line count and resolved local include edge; its initial digest is
`eea779195be2598221856f3524e26a5b8933ad9ef3ea2df44e08e28b0fb01e54`.
The script refuses to overwrite a changed snapshot. No file under this directory
is compiled wholesale or edited during the port.

The owner-requested rendering/geometry extension is recorded separately in
`provenance-rendering.json`, rooted at `src/ui/ultra_clear_text_overlay.cpp`
and `src/common/ultra_clear_text.cpp`, with 20 files including overlap. Its
SHA-256 is `804a956b28a9946266fe5033257159ec3e8ada7051dc772814b9bcdcc538dec4`.
The exact high-risk-token excerpt has its own `excerpts/provenance.json`;
its source blob and excerpt SHA-256 are recorded there. These inventories
supplement, rather than replace, the first manifest.

## Derived implementation inventory

| Derived path | Pinned source | Disposition |
| --- | --- | --- |
| `cuda/ocr_*.cu`, `cuda/ocr_*.cuh` | `src/cuda/uct_kernels.cu`, selected `src/cuda/uct_validation_kernels.cuh` functions | Extract deterministic components, moments, axes, prefix ordering, bounded ribbons, batched CTC, source colors and oriented ink across six compile units (`ocr_detect_input`, `ocr_detect_post`, `ocr_recognize`, `ocr_palette`, `ocr_ink_cover`, `ocr_ink_fit`) and two shared sampling headers (`ocr_sampling.cuh`, `ocr_color_sampling.cuh`). Replace pitched pixels with canonical BGRA8/scRGB surface sampling and privacy masks. Formula, ink-outline, camera validation and variable-width recognition experiments remain excluded |
| `src/prototype/native_precision.hpp` | `src/common/uct_native_precision.hpp` | Retain round-to-nearest-even BF16 weight conversion, finite/overflow rejection, Conv/MatMul BF16 islands and FLOAT restoration. Replace Qt output-name handling and exception dependency with standard C++ |
| `src/prototype/engine.cpp` | `src/common/uct_tensorrt.cpp`, native precision and model-pin headers | Extract absolute-path runtime factories and inventory/profile checks; use bounded same-handle snapshots and OkuRead atomic nonreplacing cache publication. No camera scheduler, Qt IO, legacy approval gate or implicit tier change |
| `tools/setup_local.py` | `scripts/uct/pins.json`; dictionary convention in `src/common/uct_paddle_processing.cpp` | Verify existing local model and SDK bytes; parse the same pinned dictionary subset with blank 0 and one appended space; no network or runtime installation |
| `include/okuread/prototype/ribbon.hpp` | `include/okuflow/common/uct_ribbon.hpp` | Exact scalar model-free geometry with namespace/macro adaptation; 144-byte geometry in explicit OkuRead ABI 2 |
| `include/okuread/prototype/color_policy.hpp` | `src/common/uct_color_policy.hpp` | Exact scalar color policy with namespace/macro adaptation |
| `src/prototype/render_colors.hpp` | Common text and overlay color functions | Preserve paper quantization/minimal changes; deliberate 7:1 floor includes saturated paper |
| `src/prototype/renderer.cpp` | Selected `src/ui/ultra_clear_text_overlay.cpp` layout/projection/coverage algorithms | Cached paths/line metrics, four-corner reprojection and source-ink protection for immutable desktop snapshots; no camera transform |
| `src/prototype/pipeline.cpp` | Common/Paddle processing and ribbon contracts | Adapt CTC words/valid-prefix projection, bounded curved-word mapping and source-ink/color metadata |
| `src/prototype/text_policy.hpp` | Exact `IsHighRiskToken` excerpt from common text code | Name/namespace adaptation with separate verified excerpt inventory |

The remaining pristine closure is reference-only. It does not imply those
functions, optional modes or dependencies were imported into the prototype.
System SDK/library edges are listed by the CMake targets and local asset
manifest, not inferred from the quoted-include graph.

The original GPL-3.0-only/commercial notice and NVIDIA linking exception are
retained in `LICENSE`. This internal prototype makes no new redistribution or
owner-relicensing claim for third-party contributions, NVIDIA or model assets.
Distribution remains behind the separate license inventory and packaging gate.

Standalone compilation, unchanged-math/reference comparisons, new sampler
fixtures and actual-source acceptance are distinct evidence. This inventory
alone does not accept the port or qualify the user-test prototype.
Deliberate mathematical/policy differences and evidence are listed in
[`docs/okuflow-reuse.md`](../../docs/okuflow-reuse.md).
