#pragma once
// Authoritative Qt/CUDA/Win32-free wire contract for per-word flag bits
// exchanged between the OCR worker (worker_word_wire.hpp) and both snapshot
// decoders (snapshot_native.cpp, snapshot.hpp).
// Each decoder still validates received flag words independently.
#include <cstdint>

namespace okuread::prototype::worker_word_flags {

inline constexpr std::uint32_t needs_verification = 1U << 0; // 1
inline constexpr std::uint32_t geometry_invalid   = 1U << 1; // 2 (clear means geometry_valid)
inline constexpr std::uint32_t from_curve         = 1U << 2; // 4
inline constexpr std::uint32_t ink_fitted         = 1U << 3; // 8
// Bit 4 (1U << 4 == 16) is reserved and rejected by decoders.
inline constexpr std::uint32_t letter_bands       = 1U << 5; // 32
inline constexpr std::uint32_t seeded_bands       = 1U << 6; // 64

inline constexpr std::uint32_t known_mask =
    needs_verification | geometry_invalid | from_curve | ink_fitted | letter_bands | seeded_bands;

// Letter bands travel only with valid, non-curved, ink-fitted geometry.
inline constexpr std::uint32_t letter_bands_geometry_mask =
    geometry_invalid | from_curve | ink_fitted;
inline constexpr std::uint32_t letter_bands_required_geometry = ink_fitted;

[[nodiscard]] constexpr bool has(std::uint32_t flags, std::uint32_t bit) noexcept {
    return (flags & bit) != 0U;
}

// Header-level validity checked before curved-word error qualification.
[[nodiscard]] constexpr bool valid(std::uint32_t flags) noexcept {
    return (flags & ~known_mask) == 0U && (!has(flags, seeded_bands) || has(flags, letter_bands));
}

// Geometry prerequisite checked when letter_bands is set (after curved-word check).
[[nodiscard]] constexpr bool valid_letter_bands_geometry(std::uint32_t flags) noexcept {
    return (flags & letter_bands_geometry_mask) == letter_bands_required_geometry;
}

struct Fields {
    bool needs_verification{};
    bool geometry_valid{true};
    bool from_curve{};
    bool ink_fitted{};
    bool letter_bands{};
    bool seeded_bands{};
};

// Composes a worker-word flag word; letter-band bits are emitted only when the
// geometry prerequisites hold, keeping wire flags consistent with the payload.
[[nodiscard]] constexpr std::uint32_t encode(Fields f) noexcept {
    auto flags = (f.needs_verification ? needs_verification : 0U) |
                 (f.geometry_valid ? 0U : geometry_invalid) |
                 (f.from_curve ? from_curve : 0U) |
                 (f.ink_fitted ? ink_fitted : 0U);
    if (f.letter_bands && valid_letter_bands_geometry(flags))
        flags |= letter_bands | (f.seeded_bands ? seeded_bands : 0U);
    return flags;
}

static_assert(needs_verification == 1U && geometry_invalid == 2U && from_curve == 4U &&
              ink_fitted == 8U && letter_bands == 32U && seeded_bands == 64U);
static_assert(known_mask == 111U && (known_mask & (1U << 4)) == 0U);
static_assert(letter_bands_geometry_mask == 14U && letter_bands_required_geometry == 8U);
static_assert(!valid(1U << 4) && !valid(1U << 7) && !valid(0x80000000U) && !valid(0xffffffffU));
static_assert(!valid(seeded_bands) && !valid(seeded_bands | ink_fitted));

} // namespace okuread::prototype::worker_word_flags
