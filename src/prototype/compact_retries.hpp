#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <vector>

namespace okuread::prototype::compact_retries {
// One additional specialization of the pinned Medium weights. The complete
// W1024 plan remains authoritative for long and borderline retries.
inline constexpr int full_width=1024;
inline constexpr int input_width=320;
inline constexpr int readout_width=192;
inline constexpr int batch=16;
inline constexpr float confidence_margin=.03F;

// Columns are centred on multiples of stride. Before each spatial mean and
// before attention, insert the missing copies of an interior padding column.
// Leave both ends of the feature map intact, including its right edge.
template<int Stride,int Left,int Right,int Edge>
struct Padding {
    static constexpr int stride=Stride;
    static constexpr int edge=Edge;
    static constexpr int columns=input_width/stride;
    static constexpr int plateau=columns-edge-1;
    static constexpr int max_valid=plateau*stride-Left;
    static_assert(plateau*stride+Right<input_width);
    static_assert(max_valid>0 && input_width%stride==0 && full_width%stride==0);
    static constexpr auto indices() {
        std::array<std::int32_t,full_width/stride> result{};
        for(int i=0;i<full_width/stride;++i)
            result[i]=std::min(i,std::max(plateau,columns+i-full_width/stride));
        return result;
    }
};
// Receptive fields from the pinned convolutions before the last channel
// gate and the final 2-wide average pool. Earlier gates have less reach.
using ChannelGate=Padding<4,55,59,16>;
using Attention=Padding<8,59,67,9>;
inline constexpr int valid_limit=std::min(ChannelGate::max_valid,Attention::max_valid)/8*8;
static_assert(input_width<full_width && valid_limit<=readout_width && readout_width<=input_width);
static_assert(readout_width%8==0 && batch*readout_width<=8*full_width);

constexpr bool eligible(int width) noexcept { return width>0 && width<=valid_limit; }
// Split before any cache lookups. A crop keeps its plan when other crops
// change or when a refresh needs only a few of the original rows.
template<class Width>
std::vector<std::size_t> take_short(std::vector<std::size_t>& remaining,Width width) {
    std::vector<std::size_t> result;
    std::size_t kept{};
    for(const auto index:remaining) {
        if(eligible(width(index)))result.push_back(index);
        else remaining[kept++]=index;
    }
    remaining.resize(kept);
    return result;
}
inline bool borderline(float confidence) noexcept {
    return std::abs(confidence-.8F)<=confidence_margin;
}
template<class Words>
bool needs_full_width(const Words& words) noexcept {
    return words.empty() || std::any_of(words.begin(),words.end(),[](const auto& word) {
        return borderline(word.confidence);
    });
}
} // namespace okuread::prototype::compact_retries
