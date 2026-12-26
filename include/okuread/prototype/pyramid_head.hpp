#pragma once
// The neck and head of the Medium detector as one operation: everything
// between the four feature maps of the backbone and the text probability.
// The plan builder arranges the weights in this order; the kernels read them.
#include <cstddef>
#include <cuda_runtime_api.h>

namespace okuread::prototype::gpu::pyramid {
// Level 0 has a quarter of the image size. Each further level is half as large.
inline constexpr int levels=4;
inline constexpr int features[levels]{128,256,512,896};
inline constexpr int wide=256,narrow=64,slim=32;
// The last convolution reads maps that were enlarged 1, 2, 4 and 8 times. An
// enlarged map has few different neighbourhoods: at the start, inside and at
// the end of a cell, in each direction.
inline constexpr int half_places=4,places=9,place_taps=4,table_levels=2;

// FP16 values of the tensor core operands of one layer, for every 16 inputs
// and 8 outputs of a tap 32 lanes with four values.
constexpr std::size_t packed(int taps,int inputs,int outputs) noexcept {
    return static_cast<std::size_t>(taps)*(inputs/16)*(outputs/8)*128;
}
// A depthwise 9x9 layer: for each channel and two rows of taps, the operands
// for 16 distances between a lane's inputs and its output.
inline constexpr int distances=16,row_pairs=5;
constexpr std::size_t packed_depthwise(int channels) noexcept {
    return static_cast<std::size_t>(channels)*row_pairs*distances*8;
}
// Kernels load weights ahead of their use, at the end beyond the layer.
inline constexpr std::size_t slack=4096;

// Offsets count FP16 values. The levels of one layer follow each other.
struct Layout {
    static constexpr std::size_t place_size=packed(place_taps,narrow,narrow),enlarge_size=packed(1,narrow,narrow);
    static constexpr std::size_t lateral=0;
    static constexpr std::size_t reduce9=lateral+packed(1,features[0]+features[1]+features[2]+features[3],wide);
    static constexpr std::size_t reduce=reduce9+levels*packed_depthwise(wide);
    static constexpr std::size_t reduce_bias=reduce+levels*packed(1,wide,narrow);
    static constexpr std::size_t down=reduce_bias+levels*narrow;
    static constexpr std::size_t refine9=down+(levels-1)*packed(9,narrow,narrow);
    static constexpr std::size_t split=refine9+levels*packed_depthwise(narrow);
    static constexpr std::size_t split_bias=split+levels*packed(1,narrow,narrow+slim);
    static constexpr std::size_t seven=split_bias+levels*(narrow+slim);
    static constexpr std::size_t seven_bias=seven+levels*packed(49,slim,slim);
    static constexpr std::size_t five=seven_bias+levels*slim;
    static constexpr std::size_t five_bias=five+levels*packed(25,slim,slim);
    static constexpr std::size_t three=five_bias+levels*slim;
    static constexpr std::size_t three_bias=three+levels*packed(9,slim,narrow);
    static constexpr std::size_t fine=three_bias+levels*narrow;
    static constexpr std::size_t half=fine+packed(9,narrow,narrow);
    static constexpr std::size_t table=half+half_places*place_size;
    static constexpr std::size_t join_bias=table+std::size_t{table_levels}*places*place_size;
    static constexpr std::size_t enlarge=join_bias+narrow;
    static constexpr std::size_t enlarge_bias=enlarge+4*enlarge_size;
    static constexpr std::size_t last=enlarge_bias+narrow;
    static constexpr std::size_t last_bias=last+4*narrow;
    static constexpr std::size_t count=last_bias+8+slack;
};

// The maps between the first layers are stored in strips: eight neighbouring
// pixels of one channel lie side by side, and the first strip of a row starts
// four pixels before the map. A 9x9 layer then finds the 16 inputs of eight
// outputs in two whole strips.
inline constexpr int strip=8,lead=4;
constexpr int strips(int width) noexcept { return (width+lead+strip-1)/strip; }
constexpr std::size_t strip_values(int height,int width,int channels) noexcept {
    std::size_t total=0;
    for(int level=0;level<levels;++level)total+=static_cast<std::size_t>(height>>level)*strips(width>>level)*strip*channels;
    return total;
}
constexpr std::size_t pixels(int height,int width) noexcept {
    std::size_t total=0;
    for(int level=0;level<levels;++level)total+=static_cast<std::size_t>(height>>level)*(width>>level);
    return total;
}
constexpr std::size_t table_pixels(int height,int width) noexcept {
    return static_cast<std::size_t>(height>>2)*(width>>2)+static_cast<std::size_t>(height>>3)*(width>>3);
}
// Bytes. The 256-channel sums are by far the largest maps. Their memory holds
// all later maps as well, except the one that is made from them.
constexpr std::size_t workspace(int height,int width) noexcept {
    return 2*(strip_values(height,width,wide)+strip_values(height,width,narrow));
}
}

namespace okuread::prototype::gpu {
// maps: four FP16 maps, channels last, [height>>level][width>>level][features].
// height and width are those of level 0 and multiples of 8. out: FP32,
// [4*height][4*width]. Needs SM 8.0. Returns a cudaError_t; never throws.
int PyramidHead(const void* const* maps,const void* weights,void* workspace,float* out,int height,int width,cudaStream_t stream) noexcept;
}
