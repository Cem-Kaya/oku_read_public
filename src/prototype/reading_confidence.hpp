#pragma once

#include <cmath>

namespace okuread {
// The worker and both snapshot decoders use the same default reading gate.
// Geometry and stronger evidence for replacing a reading are separate policies.
inline constexpr float minimum_reading_confidence = .8F;

inline bool verified_reading(float confidence, bool needs_verification) noexcept {
    return !needs_verification && std::isfinite(confidence) && confidence >= minimum_reading_confidence;
}
}
