#pragma once

namespace okuread::cpu {
// A negative result means the row contains an invalid probability.
using Argmax = int (*)(const float*, int) noexcept;
enum class Isa { scalar, sse2, avx2, avx512, neon };
int scalar_argmax(const float* values, int count) noexcept;
Argmax available_argmax(Isa isa) noexcept;
Argmax best_argmax() noexcept;
}
