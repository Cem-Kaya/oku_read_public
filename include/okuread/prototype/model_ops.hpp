#pragma once
#include <cstddef>
#include <cuda_runtime_api.h>

namespace okuread::prototype::gpu {
// A recognizer timestep: best class, its softmax probability, P(space).
inline constexpr int class_scores=3;
inline constexpr int class_range=512;
inline constexpr int class_part_bytes=16;
constexpr int class_ranges(int classes) noexcept { return (classes+class_range-1)/class_range; }
// Weight rows are padded to whole 16-wide tensor core operands.
constexpr int class_columns(int channels) noexcept { return (channels+15)/16*16; }
constexpr int class_rows(int classes) noexcept { return (classes+7)/8*8; }
constexpr std::size_t class_workspace(int steps,int classes) noexcept {
    return static_cast<std::size_t>(steps)*class_ranges(classes)*class_part_bytes;
}
// features: [steps][channels] FP16. weights: [class_rows][class_columns] FP16.
// bias: [classes] FLOAT. parts: class_workspace bytes. Needs SM 8.0.
// Returns a cudaError_t; never throws.
int ScoreClasses(const void* features,const void* weights,const void* bias,void* parts,float* out,int steps,int channels,int classes,cudaStream_t stream) noexcept;
}
