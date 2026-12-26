#pragma once
// The neck and head of the Tiny detector as one operation: everything between
// the four feature maps of the backbone and the text probability.
// The plan builder arranges the weights in this order; the kernels read them.
#include "operand_order.hpp"
#include <cstddef>
#include <cuda_runtime_api.h>

namespace okuread::prototype::gpu::tiny {
// Level 0 has a quarter of the image size. Each further level is half as large.
inline constexpr int levels=4;
inline constexpr int features[levels]{32,48,64,160};
// Channels of the sums over the levels and of the parts that are joined.
inline constexpr int wide=64,narrow=16;
// The channels of both are scaled. The factors are made from the channel means
// through a small dense layer; the kernels round its size up to eight.
inline constexpr int wide_inner=16,narrow_inner=8;

// FP16 values of the tensor core operands of one layer, for every 16 inputs
// and 8 outputs of a tap 32 lanes with four values.
constexpr std::size_t packed(int taps,int inputs,int outputs) noexcept {
    return static_cast<std::size_t>(taps)*(inputs/16)*(outputs/8)*128;
}
// A depthwise 5x5 layer: for each channel and two rows of taps, the operands
// for 16 distances between a lane's inputs and its output.
inline constexpr int side=5,distances=16,row_pairs=3;
inline constexpr std::size_t packed_depthwise=std::size_t{wide}*row_pairs*distances*8;
// Kernels load weights ahead of their use, at the end beyond the layer.
inline constexpr std::size_t slack=4096;

// The channels of a sum are staged in groups of 16, those that a lane loads at
// once: place `i` of group `q` holds this channel.
constexpr int staged(int q,int i) noexcept { return q/2*32+i%8/2*8+q%2*4+i/8*2+i%2; }

// Offsets count FP16 values. The levels of one layer follow each other.
struct Layout {
    // The factors of the lateral layers: [16][features], 16, [64][16], 64.
    static constexpr std::size_t means=0;
    static constexpr std::size_t means_bias=means+std::size_t{wide_inner}*(features[0]+features[1]+features[2]+features[3]);
    static constexpr std::size_t factors=means_bias+std::size_t{levels}*wide_inner;
    static constexpr std::size_t factors_bias=factors+std::size_t{levels}*wide*wide_inner;
    // The factors of the parts: [8][16], 8, [16][8], 16.
    static constexpr std::size_t part_means=factors_bias+std::size_t{levels}*wide;
    static constexpr std::size_t part_means_bias=part_means+std::size_t{levels}*narrow_inner*narrow;
    static constexpr std::size_t part_factors=part_means_bias+std::size_t{levels}*narrow_inner;
    static constexpr std::size_t part_factors_bias=part_factors+std::size_t{levels}*narrow*narrow_inner;
    static constexpr std::size_t lateral=part_factors_bias+std::size_t{levels}*narrow;
    static constexpr std::size_t spread=lateral+packed(1,features[0]+features[1]+features[2]+features[3],wide);
    static constexpr std::size_t reduce=spread+levels*packed_depthwise;
    static constexpr std::size_t reduce_bias=reduce+levels*packed(1,wide,narrow);
    static constexpr std::size_t join=reduce_bias+std::size_t{levels}*narrow;
    static constexpr std::size_t join_bias=join+packed(9,wide,narrow);
    static constexpr std::size_t enlarge=join_bias+narrow;
    static constexpr std::size_t enlarge_bias=enlarge+4*packed(1,narrow,narrow);
    static constexpr std::size_t last=enlarge_bias+narrow;
    static constexpr std::size_t last_bias=last+std::size_t{narrow}*4;
    static constexpr std::size_t count=last_bias+8+slack;
};

// The channel sums are made in pieces of 1,920 eights of values.
inline constexpr int sum_threads=240,sum_loads=8;
constexpr int piece_pixels(int channels) noexcept { return sum_threads*sum_loads/(channels/8); }
constexpr int pieces(int pixels,int channels) noexcept { return (pixels+piece_pixels(channels)-1)/piece_pixels(channels); }
// The tiles of the main kernel.
inline constexpr int tile=16;
constexpr int tiles(int height,int width) noexcept { return ((height+tile-1)/tile)*((width+tile-1)/tile); }

// Bytes for `images` maps with this size of level 0: the sums of levels 1 to
// 3, the parts, the channel sums of both and the factors.
constexpr std::size_t workspace(int images,int height,int width) noexcept {
    std::size_t each=0;
    for(int level=0;level<levels;++level) {
        const int h=height>>level,w=width>>level;const auto pixels=static_cast<std::size_t>(h)*w;
        each+=(level?pixels*wide*2:0)+pixels*narrow*2;
        each+=static_cast<std::size_t>(pieces(h*w,features[level]))*features[level]*4+static_cast<std::size_t>(tiles(h,w))*narrow*4;
        each+=(wide+narrow)*2;
    }
    // Every part starts at a multiple of 128 bytes.
    return each*images+std::size_t{32}*128;
}
// Two tiles of 960x960 pixels take their turn at once. Their maps stay in the
// L2 cache of an RTX 4090; with six tiles each took 40 % longer.
inline constexpr std::size_t group_bytes=workspace(2,240,240);
constexpr int group(int images,int height,int width) noexcept {
    while(images>1 && workspace(images,height,width)>group_bytes)--images;
    return images;
}
// Enough for all maps up to this size and number.
constexpr std::size_t largest_workspace(int images,int height,int width) noexcept {
    const auto all=workspace(images,height,width),one=workspace(1,height,width),turn=one>group_bytes?one:group_bytes;
    return all<turn?all:turn;
}
}

namespace okuread::prototype::gpu {
// maps: four FP16 maps, channels last, [images][height>>level][width>>level][features].
// height and width are those of level 0 and multiples of 8. out: FP32,
// [images][4*height][4*width]. workspace: largest_workspace() bytes. Needs
// SM 8.0. Returns a cudaError_t; never throws.
int TinyHead(const void* const* maps,const void* weights,void* workspace,float* out,int images,int height,int width,cudaStream_t stream) noexcept;
}
