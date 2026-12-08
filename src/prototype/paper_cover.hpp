#pragma once
// Decision 0026: how flat the paper is around a word, for the opt-in fill that
// covers the original letters. One byte of bounded metadata per word; no pixel
// leaves the GPU.
#include <cstdint>
#include <optional>

namespace okuread::prototype {
// The worker reports, for the two pixel rings just outside a word's drawn box,
// the 85th percentile of the largest channel difference from the measured paper
// colour (0..254). 255: not measured.
inline constexpr unsigned paper_spread_unknown=255;
// At or below this the paper counts as flat and may be painted over the original
// letters without showing as a box.
inline constexpr unsigned flat_paper_limit=6;
// The colour field of a worker word: bit 0 colours valid; bits 8..15 hold the paper
// spread plus one, and zero there means not measured. A plain 0 or 1, as every
// earlier producer wrote, therefore still means "colours, paper not measured".
[[nodiscard]] constexpr std::uint32_t encode_color_flags(int valid,unsigned spread) noexcept {
    return (valid==1?1U:0U)|((spread>=paper_spread_unknown?0U:spread+1U)<<8);
}
struct ColorFlags { bool has_colors{},flat_paper{};unsigned spread{paper_spread_unknown}; };
[[nodiscard]] constexpr std::optional<ColorFlags> decode_color_flags(std::uint32_t value) noexcept {
    if(value&~0xff01U)return {};
    const bool valid=(value&1U)!=0;const unsigned stored=(value>>8)&255U,spread=stored?stored-1U:paper_spread_unknown;
    return ColorFlags{valid,valid && spread<=flat_paper_limit,spread};
}
}
