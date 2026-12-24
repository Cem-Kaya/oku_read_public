# 0031 — GPU worker selection and portable OCR

Use CUDA and TensorRT first on supported Windows RTX systems. The Windows
x64 fallbacks are DirectML, Vulkan and CPU, in order. Linux has offscreen
Vulkan (ncnn) and CPU workers. Decisions [0028](0028-linux-build.md) and
[0029](0029-cross-platform-architecture.md) describe the Linux port and the
shared process boundary. All paths operate locally.

## Where another accelerator fits

The Windows broker walks the ordered worker descriptors in
`src/prototype/accelerator.hpp`. A missing driver or a typed startup decline
can advance to another worker. After readiness, one worker owns the request.
A damaged model, capture failure, cancellation or timeout cannot trigger
another capture. The native app and shared decoder remain independent of
each worker's inference libraries.

A new accelerator needs an executable, a descriptor, build and offline
staging rules, and tests for ORP3 readiness, cancellation, residency and
snapshot authority. Keep vendor libraries and device selection local to the
worker. Reuse the verified ONNX sources, OCR policy and snapshot decoder.
Prove a device-resident tensor handoff and measure synchronization before
enabling a provider. GPU workers never stage captured pixels in host memory.

[DirectML](https://onnxruntime.ai/docs/execution-providers/DirectML-ExecutionProvider.html)
runs on DirectX GPUs. For an NPU, investigate a separate ONNX Runtime provider.
[Windows ML](https://learn.microsoft.com/en-us/windows/ai/new-windows-ml/supported-execution-providers)
lists QNN for Qualcomm, VitisAI for AMD and OpenVINO for Intel. Hardware,
driver, operator coverage, precision, model conversion, licensing and offline
deployment need independent qualification. Do not enable runtime downloads.

## Execution

The DirectML worker enumerates hardware adapters in DXGI performance order
and checks for Direct3D 12, Shader Model 6 and DirectML FP16. It requests
Windows Graphics Capture BGRA8 frames on D3D11. A shared fence protects the
copy to a shared texture and the subsequent D3D12 copy to a packed buffer.
Transfer metrics include both GPU copies and any extra unaligned row copy.
The frame stays alive through
the source copy. Preload uses monitor dimensions to compile the matching
detector tile and an initial recognition graph. It starts no capture or
inference. Cold graph compilation counts toward page latency and is excluded
from the pacing sample used to size later batches.

The pipelines share page tiling, detection, retry, width grouping, token
decoding and color estimation in `src/gpu`. The build compiles the same GLSL
to SPIR-V for Vulkan and signed DXIL for Direct3D 12. The DirectML and CPU workers have no Vulkan or ncnn dependency. DirectML binds contiguous FP32 input
and output buffers on the compute queue, with mixed FP16 inside fixed-shape
graphs. CPU provider fallback is disabled. Vulkan uses ncnn FP16 storage
with FP32 arithmetic and groups single-image graphs into submissions. Each
path reuses page scratch and reads back compact status, boxes, tokens and
optional palettes. Reading remains independent of drawing eligibility.
Estimated colors permit approximate drawing without granting ink-fit or
flat-background authority.

## Windows CPU and Vulkan

Settings under Advanced shows every engine. A background capability check
enables usable choices. A preference changes the first startup attempt.
Missing executables or drivers and explicit pre-readiness declines can
advance the automatic sequence. A read is never replayed. The screenshot
switch is in top-level Settings and continues to reset at app exit.

The x64 Vulkan worker matches the D3D11 and Vulkan adapter LUIDs. It uses
a shared texture, a D3D11 completion fence and a keyed mutex. The ncnn
device enables the Win32 external-memory and keyed-mutex extensions.
The CPU worker alone can map the D3D11 staging texture and temporarily
copy BGRA into local RAM. It clears owned page buffers on release. No
image or text files are written by the worker. CPU inference still needs
Windows Graphics Capture. The CPU model lifetime uses the RAM preference.

ONNX Runtime selects CPU kernels at runtime. Inference uses seven eighths of the available physical cores, rounded down with
a minimum of one. This leaves capacity for foreground applications. The preprocessing and token passes partition independent
rows or crops across the Windows thread pool, then join before the next
inference. Optional instruction sets depend on the processor and graph.
The app has no fixed core ceiling and requires no optional x86 extensions.
The ARM64 ZIP uses native ARM64 binaries. The x64 ZIP omits NVIDIA SDKs.

## CPU implementation selection

Windows and Linux CPU workers share the original, verified FP32 Medium
graphs. The ONNX Runtime CPU provider selects inference kernels. The token
decoder independently selects a row scanner. Native x64 keeps a baseline
SSE2 build with separate AVX2 and AVX-512 translation units. Runtime selection
checks CPU and OS state. ARM64 uses Neon. Other architectures can use the
scalar reference. The vector paths preserve first-index ties and reject
invalid probabilities. They operate on recognition scores, never raw frames.

The build options OKUREAD_CPU_ONEDNN and OKUREAD_CPU_ARM_BF16 default to
OFF. The first tries a oneDNN-enabled ONNX Runtime and limits OpenMP threads
to the worker budget. The second permits ARM64 MLAS to use BF16 for eligible
GEMMs. Unsupported session configurations fall back before capture.
Neither option supplies a new runtime, an NPU provider or a quantized
graph. In particular, AVX-512 alone does not imply FP16 or BF16 arithmetic.
Do not claim AMX execution from a CPU feature flag. Check provider placement,
accuracy and instruction samples on the target machine.

## Linux CPU worker

The Arch presets build a standalone CPU worker against onnxruntime-cpu.
It uses original, hash-pinned Medium detector and recognizer ONNX files
and the shared dictionary. No Vulkan device or loader is required.
On Linux the worker and tests operate on generated offscreen input.
Live Wayland capture and UI integration remain part of the Linux port.
Run tools/wsl.ps1 -Preset linux-cpu to check the worker. With models in
.work/models the test also decodes a generated word through the app wire.

## CPU measurements

Windows 11 x64, Ryzen 9 5900X, RTX 4090 driver 621.47, MSVC 19.52
Release and ONNX Runtime 1.24.4. Two generated 640×192 screens contain
the same three lines. The Python performance counter brackets each ORP3
read through the worker reply. The app decoder verifies both copies of
the expected text outside the timer. The test keeps both workers warm,
discards two warmup pairs, and shuffles five AB and five BA pairs.
Results are median paired speed ratios. Normalized text matched throughout.

| Comparison | Median | AB | BA | Seed |
| --- | ---: | ---: | ---: | ---: |
| 10 CPU threads over one | 3.658× | 3.669× | 3.647× | 3688772306 |
| Tuned over previous 10-thread worker | 1.077× | 1.079× | 1.076× | 1197043264 |

The second comparison combines the compiler, normalization, work distribution
and SSE2 changes. It cannot attribute a gain to one change. The sample
excludes live screen capture and covers one computer. Full fast math
would compromise the invalid probability checks. Release builds use
floating-point contraction and keep the finite checks. Processor affinity
stays under scheduler control.

A follow-up run used the same generated input and CPU settings, with
12 shuffled, adjacent AB/BA pairs per GPU (six of each order, seed
4053478527). All 24 pairs returned matching normalized Read documents.
The worker's OCR clock excludes the input fixture. The reply clock includes
the test-only file read, GPU texture creation where applicable, and IPC.
These numbers are warm medians, and do not measure desktop capture.

| Compared workers | CPU OCR | GPU OCR | CPU reply | GPU reply |
| --- | ---: | ---: | ---: | ---: |
| CPU and DirectML | 926.7 ms | 27.4 ms | 933.3 ms | 92.0 ms |
| CPU and Vulkan | 930.7 ms | 58.9 ms | 937.7 ms | 273.3 ms |

### Tuning follow-up

The preceding CPU versus GPU comparisons predate the switch to original
FP32 weights. Later comparisons used the same test inputs and hardware.
Each row below is an independent experiment. Pair orders were shuffled
and balanced. All decoded text matched. The worker measurements use the
OCR interval only.

| Change | Control median | Candidate median | Paired speed ratio | Pairs | Seed |
| --- | ---: | ---: | ---: | ---: | ---: |
| Mixed model to FP32 on CPU | 710.66 ms | 563.97 ms | 1.262× | 8 | 740889183 |
| SSE2 to AVX2, 384 synthetic rows of 18,710 scores | 1.104 ms | 0.655 ms | 1.687× | 60 | 36920533 |
| SSE2 to AVX2, same CPU worker | 797.92 ms | 816.44 ms | 0.996× | 28 | 4073924212 |
| Vulkan command reuse, batched descriptors and direct geometry uploads | 64.40 ms | 61.24 ms | 1.055× | 28 | 377709284 |

The synthetic row test checks every index and uses the C++ steady clock.
An earlier run with different CPU processes gave 0.914× for AVX2 (seed
2569937528). Alternating the decoder within one process removed most of
that difference. The full OCR readings do not establish a net AVX2 gain.
The generated GPU test creates a D3D11 device for each fixture surface.
Its reply time cannot predict live capture latency.

### Final worker comparison

After the CPU and Vulkan changes, the same generated two-screen scenario
ran with seven AB and seven BA pairs against each GPU worker. The pairs
were shuffled together with seed 3098049415 after four warmup pairs.
The CPU used ten threads, FP32 graphs and AVX2 decoding on the Ryzen 9
5900X. The GPU was the same RTX 4090 with driver 621.47. All 28 pairs
matched on normalized text. Times are medians in milliseconds. Speed
ratios are medians of individual CPU/GPU time ratios, so they can differ
from the ratio of the two medians.

| Pair | CPU OCR | GPU OCR | GPU speed ratio | CPU reply | GPU reply |
| --- | ---: | ---: | ---: | ---: | ---: |
| CPU and DirectML | 832.81 | 29.14 | 28.57× | 841.29 | 97.30 |
| CPU and Vulkan | 840.89 | 58.47 | 14.25× | 849.21 | 316.23 |

These generated worker tests exclude live capture, app layout and speech.
The separate TensorRT experiments below only measure inference. Their
times cannot be combined with these worker results to infer a page time.

## Windows build

Use Windows 11 x64, MSVC, Python 3.11, Pillow and the build tools glslc,
spirv-cross and dxc. Place the following NuGet archives under
`.work/deps/directml`, with the filenames below. Use a dedicated Python
environment with NumPy 1.26.4, onnx 1.24.0 and onnxruntime-directml 1.24.4.

- [Microsoft.ML.OnnxRuntime.DirectML 1.24.4](https://api.nuget.org/v3-flatcontainer/microsoft.ml.onnxruntime.directml/1.24.4/microsoft.ml.onnxruntime.directml.1.24.4.nupkg) as `microsoft.ml.onnxruntime.directml.zip`
- [Microsoft.AI.DirectML 1.15.4](https://api.nuget.org/v3-flatcontainer/microsoft.ai.directml/1.15.4/microsoft.ai.directml.1.15.4.nupkg) as `microsoft.ai.directml.zip`

Supply the pinned Medium detector and recognizer at
`.work/models/{det,rec}/medium/inference.onnx` and the Medium dictionary at
`.work/models/rec/medium/dictionary.bin`. The offline preparation step
checks package and source hashes, converts the two models and checks the
output against `tools/directml/payload.json`. Staging verifies all files.

```powershell
python -B tools/directml/prepare.py
$env:OKUREAD_DIRECTML_REQUIRE_EXECUTION = '1'
./tools/build.ps1 -Preset msvc-directml
./tools/build.ps1 -Preset msvc-hybrid
./tools/wsl.ps1 -Preset linux-vulkan
```

The DirectML-only preset needs no CUDA SDK. The hybrid preset also requires
the existing CUDA and TensorRT toolchains. See the
[installer instructions](../../installer/README.md) for packaging. The hybrid
MSI bundles the DirectML assets. Setup can skip CUDA downloads on unsupported
devices. Repair can provision CUDA later.

## Why these defaults

Generated Medium-model inputs, GeForce RTX 4090, driver 621.47, MSVC 19.52
Release, ONNX Runtime DirectML 1.24.4, ncnn 20261020 and cached native FP16
TensorRT plans. Each table entry is a median paired speed ratio. The first
backend in each heading is faster above 1. Both workers stay warm. For
each shape, randomly shuffle four AB and four BA pairs of adjacent 20-call
bursts after 40 warmups per backend. Use identical tensors within each pair.
This reduces sensitivity to GPU load changes without guaranteeing isolation.

| Input per call | TensorRT / DirectML | DirectML / Vulkan |
| --- | ---: | ---: |
| One 960×960 detector tile | 1.609× | 1.031× |
| Four 960×960 tiles | — | 1.188× |
| One 1024×48 crop | 1.290× | — |
| Eight 1024×48 crops | 1.605× | — |
| One 512×48 crop | — | 4.046× |
| Eight 512×48 crops | — | 11.617× |

These are inference-only comparisons with device-bound tensors, including
submission and completion. They exclude capture, compilation, preprocessing,
postprocessing and reading layout. CTC token sequences agreed on the matched
recognizer shapes. Detector threshold masks had approximately 99.95% intersection
over union between the compared backends. The cached TensorRT recognizer
uses width 1024. Comparing that plan to DirectML at width 512 on the same
short text gave a near tie at batch eight. This is a different workload.

The native DirectML CLI also ran a generated 1920×1080 page at scale 2.
After four warmups per worker, 16 randomized pairs of three reads measured
a 1.064× median speedup over serial processing (middle half 1.061–1.067×).
AB and BA medians were 1.065× and 1.063×. This includes upload and page OCR
through the word list. The benchmark independently compared normalized
decoded reading text for every read. All matched.

In a separate 16-pair comparison against the previous build, queueing
preprocessing and inference through to the postprocessing fence yielded
1.119× (middle half 1.110–1.131×, seed 1415309641). On cancellation or
failure the batch guard drains the shared queue before input buffers go out
of scope. Stage timings are CPU intervals and can overlap GPU work.

A direct comparison to the initial batched DirectML implementation gave a
1.175× median speedup across 20 randomized pairs (middle half 1.165–1.199×,
seed 1297751329). Every pair favored the final implementation. Normalized
documents matched throughout. This comparison includes the buffer, kernel,
batch policy, graph preparation and queue changes together.

The 1536 MiB default uses a single detector tile at a time and recognition
batches of one or four. An 8192 MiB setting enabled the larger profile,
up to eight tiles and sixteen crops subject to pacing, shape and a 64 MiB
probability buffer limit. Over 12 paired blocks the default achieved 0.980×
the speed of that profile. DXGI reported about 1.13 GiB versus 4.82 GiB of
process allocations after warmup. These are retained allocations on this
fixture, not peak memory bounds. Both the configured and DXGI local budgets
must reach 6144 MiB for larger batches. Below 1536 MiB the worker uses single
items. It evicts older graphs after a read as needed and releases the runtime
if residency cannot be verified within budget.

The CLI option `--trim-after-page` invokes the same cache trimming code
after each input and reports the before/after allocations. A separate
generated test alternated 1280×720, 1920×1080 and 1080×1920 twice across
both profiles in shuffled AB/BA order (seed 3908775109). All six pairs
produced matching normalized text. On the first portrait page the default
profile went from 1788 to 1471 MiB, and the larger profile went from 9206
to 7008 MiB. The real worker checks residency after the entire snapshot.

### When page dimensions change

For DirectML on hardware with enough spare memory, the Windows option
`--vram-budget-mib 2048` can avoid repeated graph compilation. To isolate
retention, the CLI compared 1536 and 2048 MiB with `--trim-after-page`.
Both used identical batch counts. Each worker cycled through the three
sizes above twice to warm up, then eight more times. Each size had four
AB pairs and four BA pairs in shuffled order (seed 2088007886).

The smaller cache evicted graphs after all 24 measured pages and retained
1471 MiB. The larger cache retained up to 1788 MiB without eviction. The
next reads include the cost of rebuilding missing graphs. The 2048 MiB
setting won all 24 pairs with a 4.022× median page speedup (AB 4.025×,
BA 4.022×). Normalized reading text matched throughout. This measures
repeated changes in page size. It does not predict a gain for a fixed
screen or a simultaneous multi-monitor snapshot. The default remains
1536 MiB to leave room for other applications.

## Reproduce the comparisons

All commands are opt-in. Each run writes the seed, order and samples to a new
directory under `.work/evidence`. See [benchmark instructions](../../tools/bench/README.md).
The Vulkan comparison alone needs the Vulkan SDK and
[ncnn 20261020](https://github.com/Tencent/ncnn/releases/download/20261020/ncnn-20261020-windows-vs2022.zip)
under `.work/deps` or a matching `ncnn_DIR`. Use the verified ncnn conversions
in `.work/models/ncnn` and the existing local TensorRT plans in `.work`.

```powershell
./tools/build.ps1 -Preset msvc-vulkan -SkipTests -BenchmarkTarget oku_read_vulkan_inference
./tools/build.ps1 -Preset msvc-hybrid -SkipTests -BenchmarkTarget oku_read_tensorrt_inference
./tools/build.ps1 -Preset msvc-directml -SkipTests -BenchmarkTarget oku_read_directml_ocr_cli
python -B tools/bench/compare_gpu.py --seed 2127571220
python -B tools/bench/compare_trt.py --exe .work/build/msvc-hybrid/oku_read_tensorrt_inference.exe --seed 293262036
$cli = '.work/build/msvc-directml/oku_read_directml_ocr_cli.exe'
python -B tools/bench/compare_directml_pages.py --exe $cli --blocks 16 --seed 982341123
python -B tools/bench/compare_directml_pages.py --exe $cli --baseline-budget 8192 --blocks 12 --seed 846062387
```

## Qualification limits

Windows tests used generated D3D11 textures and generated reading fixtures
on one RTX 4090. Verify real WGC textures, different display and inference
adapters, HDR, device loss, non-RTX hardware and screen readers separately.
The native Windows ARM64 ZIP needs on-device testing. No NPU worker ships.
Linux validation covers
the offscreen worker and kernels. Wayland capture and shell integration
remain separate work.
