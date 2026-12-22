#pragma once
#include "reading_confidence.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <string_view>
#include <vector>

namespace okuread::prototype::compact_retries {
// One additional specialization of the pinned Medium weights. The complete
// W1024 plan remains authoritative for long and borderline retries.
inline constexpr int input_channels=3;
inline constexpr int input_height=48;
inline constexpr int full_batch=8;
inline constexpr int full_width=1024;
inline constexpr int input_width=320;
inline constexpr int readout_width=192;
inline constexpr int batch=16;
inline constexpr float confidence_margin=.03F;
inline constexpr std::string_view compact_cache_tag="medium-retry-compact-row";
inline constexpr std::string_view full_cache_tag="medium-retry-row";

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
static_assert(readout_width%8==0 && batch*readout_width<=full_batch*full_width);

// Declarative contract for one Medium retry pass (compact W320 or full W1024).
// Callers keep model selection and recognition_steps() in their own modules.
struct RetrySpec {
    bool compact{};
    int row_limit{};
    int input_width{};
    int readout_width{};
    std::string_view cache_tag{};

    [[nodiscard]] constexpr std::array<std::int64_t,4> shape(int rows) const {
        if(rows<1 || rows>row_limit || (compact && rows!=row_limit) || input_width<1)
            throw std::invalid_argument("Retry tensor shape is invalid.");
        return {rows,input_channels,input_height,input_width};
    }
    [[nodiscard]] constexpr std::array<std::int64_t,4> shape() const {
        return shape(row_limit);
    }
    [[nodiscard]] constexpr std::size_t sample_elements() const noexcept {
        return input_width>0
            ? static_cast<std::size_t>(input_channels)*input_height*static_cast<std::size_t>(input_width)
            : 0;
    }
    constexpr bool operator==(const RetrySpec&) const noexcept = default;
};

[[nodiscard]] constexpr RetrySpec retry_spec(bool compact,int full_row_limit=full_batch) {
    if(compact)return {true,batch,input_width,readout_width,compact_cache_tag};
    if(full_row_limit<1)throw std::invalid_argument("Full retry row limit must be positive.");
    return {false,full_row_limit,full_width,full_width,full_cache_tag};
}
static_assert(retry_spec(true).row_limit==batch && retry_spec(true).input_width==input_width &&
              retry_spec(true).readout_width==readout_width &&
              retry_spec(true).shape()==std::array<std::int64_t,4>{batch,input_channels,input_height,input_width} &&
              retry_spec(true).cache_tag==compact_cache_tag);
static_assert(retry_spec(false).row_limit==full_batch && retry_spec(false).input_width==full_width &&
              retry_spec(false).readout_width==full_width &&
              retry_spec(false).shape()==std::array<std::int64_t,4>{full_batch,input_channels,input_height,full_width} &&
              retry_spec(false).cache_tag==full_cache_tag);
static_assert(retry_spec(true).cache_tag!=retry_spec(false).cache_tag);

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
    return std::abs(confidence-minimum_reading_confidence)<=confidence_margin;
}
template<class Words>
bool needs_full_width(const Words& words) noexcept {
    return words.empty() || std::any_of(words.begin(),words.end(),[](const auto& word) {
        return borderline(word.confidence);
    });
}
} // namespace okuread::prototype::compact_retries
