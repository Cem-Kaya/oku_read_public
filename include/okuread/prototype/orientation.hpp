#pragma once
// Shared, Qt/CUDA/Win32-free baseline orientation predicates used across
// detection merging, recognition heuristics, and reading-block grouping.
#include <cmath>
#include <span>
#include <type_traits>

namespace okuread::orientation {

// Slope thresholds (|dy| / |dx|) for text-baseline orientation checks:
//  - near_vertical_slope (~82.9 deg): ambiguous principal-axis sign for
//    vertical text across detection, recognition and reading blocks.
//  - stack_vertical_slope (~85.2 deg): intentionally stricter verticality gate
//    for upright-letter stack column sampling.
//  - horizontal_tilt_slope (~8.5 deg): boundary between near-horizontal and
//    tilted baselines.
inline constexpr float near_vertical_slope = 8.F;
inline constexpr float stack_vertical_slope = 12.F;
inline constexpr float horizontal_tilt_slope = .15F;

static_assert(horizontal_tilt_slope > 0.F && horizontal_tilt_slope < 1.F);
static_assert(near_vertical_slope > 1.F && stack_vertical_slope > near_vertical_slope);

// Undirected near-vertical check (upward or downward): |dy| >= 8 * |dx|.
template <class Scalar>
requires std::is_floating_point_v<Scalar>
[[nodiscard]] inline bool near_vertical(Scalar dx, Scalar dy) noexcept {
    return std::abs(dy) >= static_cast<Scalar>(near_vertical_slope) * std::abs(dx);
}

[[nodiscard]] inline bool near_vertical(std::span<const float, 8> quad) noexcept {
    return near_vertical(quad[2] - quad[0], quad[3] - quad[1]);
}

// Stricter undirected vertical check for stacked-letter columns: |dy| >= 12 * |dx|.
template <class Scalar>
requires std::is_floating_point_v<Scalar>
[[nodiscard]] inline bool stack_vertical(Scalar dx, Scalar dy) noexcept {
    return std::abs(dy) >= static_cast<Scalar>(stack_vertical_slope) * std::abs(dx);
}

[[nodiscard]] inline bool stack_vertical(std::span<const float, 8> quad) noexcept {
    return stack_vertical(quad[2] - quad[0], quad[3] - quad[1]);
}

// Undirected tilt check (left-to-right and inverted horizontal baselines are
// both non-tilted): |dy| > .15F * |dx|.
template <class Scalar>
requires std::is_floating_point_v<Scalar>
[[nodiscard]] inline bool tilted(Scalar dx, Scalar dy) noexcept {
    return std::abs(dy) > static_cast<Scalar>(horizontal_tilt_slope) * std::abs(dx);
}

[[nodiscard]] inline bool tilted(std::span<const float, 8> quad) noexcept {
    return tilted(quad[2] - quad[0], quad[3] - quad[1]);
}

// Directed left-to-right near-horizontal check (rejects inverted dx < 0
// baselines): |dy| <= .15F * dx.
template <class Scalar>
requires std::is_floating_point_v<Scalar>
[[nodiscard]] inline bool near_horizontal_right(Scalar dx, Scalar dy) noexcept {
    return std::abs(dy) <= static_cast<Scalar>(horizontal_tilt_slope) * dx;
}

[[nodiscard]] inline bool near_horizontal_right(std::span<const float, 8> quad) noexcept {
    return near_horizontal_right(quad[2] - quad[0], quad[3] - quad[1]);
}

} // namespace okuread::orientation
