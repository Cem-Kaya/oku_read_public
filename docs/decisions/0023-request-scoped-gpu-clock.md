# 0023 — Request-scoped GPU clock request

Status: accepted by the owner on 2026-11-22 (speed council round 2); merged on `perf/speed-council-20261122`; not released.
Date: 2026-11-22. Narrows the rejected alternative "Holding GPU clocks" of decision 0020: persistent GPU
policy stays excluded; a request that lasts for one read is allowed.

## Rule

- When the broker's request hint reaches a worker with resident models, the worker asks the NVIDIA driver
  for full GPU clocks, and withdraws the request when that read's analysis ends.
- Round 3 amendment, accepted by the owner on 2026-11-23: the same holds when the hint finds the
  models released from the GPU. See "Amendment accepted in round 3".
- The request is the public NVAPI call `NvAPI_D3D_SetSleepMode` with `bLowLatencyBoost` set, on a private
  D3D11 device that the worker creates on the adapter of its CUDA device. Function identifiers and the
  parameter structure come from the public NVAPI SDK (MIT licence); the driver's own `nvapi64.dll` is
  loaded from the system directory. No NVAPI code or library is added to OkuRead.
- Nothing persistent changes: no driver profile, no registry value, no Control Panel setting, no clock
  lock. The request belongs to the private device and ends with it.
- The helper withdraws the request at a 1000 ms watchdog deadline measured from the first hint in a live
  request. Repeated hints cannot extend it. This bounds the software request. An in-flight driver call
  or device teardown can delay physical release. If the driver refuses withdrawal, the helper retires
  the private device before reporting the request inactive.
- No GPU work is added. With the request ready, the scratch detector load of the hint is not run, once the
  pipeline has completed one analysis (that load also absorbs the slower first inference of a new pipeline).
  The scratch load remains for the first hint while the interface is being prepared, and for drivers
  that lack the interface or refuse the call. Residency still adds no background inference.
- All driver calls run on one helper thread. A read never waits for them.
- `OKUREAD_TEST_CLOCK_REQUEST_OFF=1` on a private test desktop restores the scratch load as the only
  remedy; `OKUREAD_TEST_WAKE_LOAD_KEEP=1` runs both.

## Evidence

`Z:/Projects/OkuRead/local-work-data/evidence/speed-council-20261122/r2-fable/README.md` (RTX 4090,
driver 621.14, private file-fixture harness). After 6 s without GPU work the card is at 210 MHz, and
load alone raises the clock in one step after 140 to 350 ms. The request raises it in about 17 ms
(median; 10 to 47 ms observed). Reads after a 6 s idle gap: complete delivery 1.79x against the round 1
integrated build (geometric mean of nine pages), and the same as a warm read on every page.

## Limits

Measured on one GPU and one driver. The private device costs about 13 MiB of device memory. In the file
harness the first read that follows preload at once is about 3% slower. NVIDIA documents the field as a request; a driver may accept the
call without changing the clock, and such a system then has no scratch load either. Not measured with
OS capture, a visible overlay or a game.

## Amendment accepted in round 3 (2026-11-23)

Round 2 kept the request inside the pipeline, and the pipeline is destroyed when the GPU retention timer
(default 60 s) releases the models. The read that follows had no request: it reloaded the models and
analysed at the idle clock. That is the usual read of a one-shot reader who takes more than a minute
over a page.

- The request belongs to the CUDA device of the worker process and lasts until the worker exits. It is
  kept when the models leave the GPU. The private D3D11 device (about 10 MiB of device memory) therefore
  also remains while no models are on the GPU.
- A hint that finds no resident pipeline posts the request on every device the process has loaded models
  on. The read that follows reloads its models and analyses at full clock. The analysis withdraws the
  request, and the 1000 ms watchdog from the hint is unchanged, so a slow reload can outlast it.
- A hint that finds no resident pipeline never starts a preparation. It posts the request only where
  the interface is ready, so no private device is created while that read loads its models.
- The helper creates the private device only while no read is in flight: 250 ms after the models became
  resident, or, when a request arrived earlier, when the analysis of that read has ended. In round 2 the
  device was created at once and the first read ran beside it.
- Unchanged: nothing persistent, no GPU work added, no request without a hint, a read never waits for a
  driver call. A preload without a request still raises no clock.
- `OKUREAD_TEST_CLOCK_REQUEST_RESIDENT_ONLY=1` on a private test desktop restores the round 2 rule.

Evidence: `Z:/Projects/OkuRead/local-work-data/evidence/speed-council-20261122/r3-fable/README.md`.
