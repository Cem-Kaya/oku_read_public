#include "sampler.hpp"
#include <cuda_runtime.h>
#include <cuda_fp16.h>
#include <okuread/analysis/color.hpp>
#include "markers.hpp"

__global__ void sample(cudaSurfaceObject_t surface, int width, int height,
    bool fp16, int parity, bool delay, ProbeSum* result, unsigned markerGeneration) {
    if (delay) {
        const auto start = clock64();
        while (clock64() - start < 2000000ULL) { }
    }
    unsigned long long sum = 0, weighted = 0, canonicalSum = 0, canonicalWeighted = 0;
    unsigned long long markerSamples=0,markerMismatches=0;
    unsigned markerXMin=0xffffffffU,markerYMin=0xffffffffU,markerXEnd=0,markerYEnd=0;
    const auto count = static_cast<unsigned long long>(width) * height;
    for (auto i = static_cast<unsigned long long>(blockIdx.x * blockDim.x + threadIdx.x);
         i < count; i += static_cast<unsigned long long>(blockDim.x) * gridDim.x) {
        const int y = static_cast<int>(i / width);
        if ((y & 1) != parity) continue;
        const int x = static_cast<int>(i % width);
        unsigned long long value;
        okuread::color::Bgra canonical;
        if (fp16) {
            const auto p = surf2Dread<ushort4>(surface, x * static_cast<int>(sizeof(ushort4)), y);
            value = static_cast<unsigned long long>(p.x) + 3ULL * p.y + 5ULL * p.z + 7ULL * p.w;
            canonical = okuread::color::canonical_scrgb({__half2float(__ushort_as_half(p.x)),
                __half2float(__ushort_as_half(p.y)),__half2float(__ushort_as_half(p.z)),__half2float(__ushort_as_half(p.w))},{});
        } else {
            const auto p = surf2Dread<uchar4>(surface, x * static_cast<int>(sizeof(uchar4)), y);
            value = static_cast<unsigned long long>(p.x) + 3ULL * p.y + 5ULL * p.z + 7ULL * p.w;
            canonical = okuread::color::canonical_bgra8({p.x,p.y,p.z,p.w},{});
        }
        sum += value;
        weighted += value * (i + 1);
        const auto canonicalValue = static_cast<unsigned long long>(canonical.b) + 3ULL * canonical.g + 5ULL * canonical.r + 7ULL * canonical.a;
        canonicalSum += canonicalValue; canonicalWeighted += canonicalValue * (i + 1);
        if(markerGeneration && !marker_control_pixel(x,y,width,height)) {
            const auto expected=marker_pixel(static_cast<unsigned>(x),static_cast<unsigned>(y),markerGeneration);
            ++markerSamples;
            if(abs(static_cast<int>(canonical.b)-expected.b)>2 || abs(static_cast<int>(canonical.g)-expected.g)>2 ||
                abs(static_cast<int>(canonical.r)-expected.r)>2) {
                ++markerMismatches;
                markerXMin=min(markerXMin,static_cast<unsigned>(x));markerYMin=min(markerYMin,static_cast<unsigned>(y));
                markerXEnd=max(markerXEnd,static_cast<unsigned>(x+1));markerYEnd=max(markerYEnd,static_cast<unsigned>(y+1));
            }
        }
    }
    atomicAdd(&result->sum, sum);
    atomicAdd(&result->weighted, weighted);
    atomicAdd(&result->canonical_sum, canonicalSum);
    atomicAdd(&result->canonical_weighted, canonicalWeighted);
    atomicAdd(&result->marker_samples,markerSamples);
    atomicAdd(&result->marker_mismatches,markerMismatches);
    if(markerMismatches) {
        atomicMin(&result->marker_x_min,markerXMin);atomicMin(&result->marker_y_min,markerYMin);
        atomicMax(&result->marker_x_end,markerXEnd);atomicMax(&result->marker_y_end,markerYEnd);
    }
}
cudaError_t sample_capture_array(cudaSurfaceObject_t surface, int width, int height,
    bool fp16, int parity, bool delay, ProbeSum* result, cudaStream_t stream, unsigned markerGeneration) {
    sample<<<64, 128, 0, stream>>>(surface, width, height, fp16, parity, delay, result,markerGeneration);
    return cudaGetLastError();
}
