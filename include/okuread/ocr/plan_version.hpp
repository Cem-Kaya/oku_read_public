#pragma once
#include <array>
#include <cstddef>

namespace okuread {
// How the prepared models (TensorRT plans) of one kind are built. Preparing
// them is slow, so an app update keeps every plan whose version is current.
// Raise a version only when users must prepare that kind of model again: its
// optimization level or another build setting changed, or TensorRT did.
//
// The recipe hash in engine.cpp decides whether a plan fits this GPU, runtime,
// model and build. The version also tells setup, which cannot compute that
// hash, which plans are worth keeping.
struct PlanBuild {
    unsigned version;
    int optimization_level;
};
// Level 4 recognizers read pages about 9% faster than level 2. Level 4
// detectors gain about 1%, more on some small changes. Level 5 is no faster
// and takes far longer to prepare.
inline constexpr PlanBuild detector_plan{2, 4};
inline constexpr PlanBuild recognizer_plan{2, 4};

// The first eight bytes of a prepared plan file. The recipe hash follows, then
// the SHA-256 of the model file.
using PlanMagic = std::array<char, 8>;
inline constexpr std::size_t plan_model_offset = 40;
constexpr PlanMagic plan_magic(unsigned version) {
    return {'O', 'R', 'E', 'N', 'G', static_cast<char>('0' + version / 100 % 10),
            static_cast<char>('0' + version / 10 % 10), static_cast<char>('0' + version % 10)};
}
} // namespace okuread
