#pragma once
#include <cuda_runtime_api.h>
#include <cstdint>

struct ProbeSum {
    unsigned long long sum{}, weighted{}, canonical_sum{}, canonical_weighted{}, marker_samples{}, marker_mismatches{};
    unsigned marker_x_min{0xffffffffU}, marker_y_min{0xffffffffU}, marker_x_end{}, marker_y_end{};
};
// A small result buffer is the only device-to-host output. Never a frame copy.
cudaError_t sample_capture_array(cudaSurfaceObject_t surface, int width, int height,
    bool fp16, int parity, bool delay, ProbeSum* result, cudaStream_t stream, unsigned marker_generation = 0);
