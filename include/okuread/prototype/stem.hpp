#pragma once
// The first layers of all four OCR models as one operation, from the image to
// a quarter of its height and width. C is the width of a model:
//   first   3x3, stride 2, 3 -> C, ReLU
//   narrow  2x2, C -> C/2, ReLU
//   wide    2x2, C/2 -> C, ReLU
//   joined  3x3, stride 2, 2C -> C, ReLU, on the 2x2 maximum of `first` and on `wide`
//   last    1x1, C -> 2C, ReLU
// Everything 2x2 has stride 1 and reaches one pixel to the right and down.
// The plan builder arranges the weights in this order; the kernels read them.
#include <cstddef>
#include <cuda_runtime_api.h>

namespace okuread::prototype::gpu::stem {
constexpr bool supported(int width) noexcept { return width==16 || width==48 || width==64; }
constexpr int channels=3,warps=8;

// How the eight warps of a block share the layers. Up to `wide` every warp has
// its own pixels. In `joined` half of them take the inputs from the maximum
// and half those from `wide`; `joined` and `last` also divide the outputs.
struct Split {
    int width{};
    // Outputs in tensor core operands of eight.
    constexpr int full() const noexcept { return width/8; }
    constexpr int half() const noexcept { return width/16; }
    constexpr int joined_parts() const noexcept { return width==16?1:2; }
    constexpr int joined_tiles() const noexcept { return full()/joined_parts(); }
    constexpr int last_parts() const noexcept { return width==16?2:4; }
    constexpr int last_tiles() const noexcept { return 2*full()/last_parts(); }
    // Warps with other pixels but the same weights in `joined` and `last`.
    constexpr int teams() const noexcept { return warps/last_parts(); }
    // Products of 16 inputs each.
    constexpr int first_inputs() const noexcept { return 2; }
    constexpr int narrow_inputs() const noexcept { return 4*full()/2; }
    constexpr int wide_inputs() const noexcept { return 4*half()/2; }
    constexpr int joined_inputs() const noexcept { return 9*full()/2; }
    constexpr int last_inputs() const noexcept { return full()/2; }
    // Loads of 512 bytes: the bias of the outputs, then two operands each.
    static constexpr int bias_steps(int tiles) noexcept { return (tiles+3)/4; }
    static constexpr int steps(int inputs,int tiles) noexcept { return bias_steps(tiles)+(inputs*tiles+1)/2; }
    constexpr int narrow_at() const noexcept { return steps(first_inputs(),full()); }
    constexpr int wide_at() const noexcept { return narrow_at()+steps(narrow_inputs(),half()); }
    constexpr int joined_at() const noexcept { return wide_at()+steps(wide_inputs(),full()); }
    constexpr int last_at() const noexcept { return joined_at()+steps(joined_inputs(),joined_tiles()); }
    constexpr int end() const noexcept { return last_at()+steps(last_inputs(),last_tiles()); }
    // The steps up to `wide` exist once, those of `joined` for every half of
    // the inputs and part of the outputs, those of `last` for every part.
    constexpr int joined_steps() const noexcept { return last_at()-joined_at(); }
    constexpr int last_steps() const noexcept { return end()-last_at(); }
    constexpr std::size_t count() const noexcept {
        return static_cast<std::size_t>(joined_at()+2*joined_parts()*joined_steps()+last_parts()*last_steps())*256;
    }
};
// The inputs of `first` are values of a 3x3x3 neighbourhood: 16 pairs of
// neighbours in memory. Pairs 0 to 8 are columns 1 and 2 of a row; the pairs
// behind them join column 0 of two rows. A row is channel*3 + line.
struct Taps { int row{},column{}; };
constexpr Taps tap_of(int input) noexcept {
    const int pair=input/16*8+input%16/8*4+input%8/2,side=input%2;
    if(pair<9)return {pair,1+side};
    const int row=(pair-9)*2+side;
    return row<9?Taps{row,0}:Taps{-1,0};
}
}

namespace okuread::prototype::gpu {
// image: [images][3][height][width] FP32, height and width multiples of 4.
// out: [images][height/4][width/4][2*channels] FP16. Needs SM 8.0. Returns a
// cudaError_t; never throws.
int Stem(const float* image,const void* weights,void* out,int channels,int images,int height,int width,cudaStream_t stream) noexcept;
}
