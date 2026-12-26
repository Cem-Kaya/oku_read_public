#pragma once
// What the recognizers have between their backbone and their class head, as one
// operation. A feature map of three rows becomes a line of up to 128 tokens,
// which two transformer layers refine. The plan builder arranges the weights in
// this order; the kernels read them.
#include <cstddef>
#include <cuda_runtime_api.h>

namespace okuread::prototype::gpu::encoder {
// Channels of the feature map, of a token, and between the two dense layers
// that follow each attention.
struct Shape { int inputs,width,hidden; };
inline constexpr Shape small_shape{384,120,240},medium_shape{768,192,768};
inline constexpr int layers=2,heads=8,map_rows=3,taps=7;
inline constexpr float epsilon=1e-5F,last_epsilon=1e-6F;
// A block takes 32 tokens of an image. Each of its eight warps makes an eighth
// of the outputs of every layer, which is one head of an attention.
inline constexpr int warps=heads,groups=2,block_tokens=groups*16,most_blocks=4;

// Sizes with whole tensor core operands. The channels of a head are rounded up,
// not those of all heads together. Positions without a channel hold zeros.
struct Sizes {
    Shape shape;
    // Tiles of eight outputs per warp: of a token, and between the dense layers.
    int tiles,hidden_tiles;
    int width,hidden,head;
    // The two layers behind the feature map, `side` and `line`, share a block
    // or have one each. Reading the weights of both takes too long for the wide
    // model.
    int shares;
    // Pieces per warp. A piece has 16 bytes for each lane, the weights of two
    // products. In a transformer layer the dense layers `widen` and `narrow`
    // follow the one that joins the heads, after `refine` pieces `offer`.
    int gather,offer,widen,narrow,refine;
    // Biases and normalization of a transformer layer in units of 16 bytes: one
    // for the biases of a tile, four for its factors and offsets in FP32.
    int norm,widen_bias,narrow_bias,next_norm,next_bias,constants;
    static constexpr int pieces(int inputs,int tiles) noexcept { return inputs/16*tiles/2; }
    constexpr explicit Sizes(const Shape& s) noexcept:shape(s),tiles((s.width+63)/64),hidden_tiles((s.hidden+63)/64),width(tiles*64),hidden(hidden_tiles*64),head(tiles*8),shares(s.inputs>512?2:1),
        gather(pieces(s.inputs,2/shares*tiles)),offer(pieces(width,3*tiles)),widen(pieces(width,tiles)),narrow(widen+pieces(width,hidden_tiles)),refine(narrow+pieces(hidden,tiles)),
        norm(width/8),widen_bias(norm+width/2),narrow_bias(widen_bias+hidden/8),next_norm(narrow_bias+width/8),next_bias(next_norm+width/2),constants(next_bias+width/8*3) {}
};

// Offsets count FP16 values. A stream has the pieces of each warp in the order
// of their use.
struct Layout {
    static constexpr std::size_t stream(int pieces) noexcept { return static_cast<std::size_t>(warps)*pieces*32*8; }
    std::size_t gather,gather_bias,filter,first,offer;
    // The stream of all layers but the last ends with the queries, keys and
    // values for the next. The last one normalizes the result.
    struct Layer { std::size_t stream,constants; } layer[layers];
    std::size_t count;
    constexpr explicit Layout(const Sizes& s) noexcept:gather(0),gather_bias(stream(s.gather)*static_cast<std::size_t>(s.shares)),filter(gather_bias+static_cast<std::size_t>(s.width)*2),
        first(filter+static_cast<std::size_t>(s.width)*(taps+1)),offer(first+static_cast<std::size_t>(s.constants-s.next_norm)*8),layer{},count(offer+stream(s.offer)) {
        for(int l=0;l<layers;++l) {
            const bool last=l+1==layers;
            layer[l].stream=count;count+=stream(s.refine+(last?0:s.offer));
            layer[l].constants=count;count+=static_cast<std::size_t>(last?s.next_bias:s.constants)*8;
        }
    }
};
// Queries, keys, values and tokens between two kernels: `tiles` pieces of each
// for every warp.
constexpr std::size_t state_bytes(const Sizes& s,int images,int tokens) noexcept { return static_cast<std::size_t>(images)*(tokens/block_tokens)*warps*s.tiles*4*512; }
constexpr std::size_t line_bytes(const Sizes& s,int images,int tokens) noexcept { return static_cast<std::size_t>(images)*tokens*s.width*2; }
constexpr std::size_t workspace(const Sizes& s,int images,int tokens) noexcept { return 2*state_bytes(s,images,tokens)+2*line_bytes(s,images,tokens); }
constexpr bool supported(const Shape& s) noexcept {
    return (s.inputs==small_shape.inputs && s.width==small_shape.width && s.hidden==small_shape.hidden) ||
        (s.inputs==medium_shape.inputs && s.width==medium_shape.width && s.hidden==medium_shape.hidden);
}
constexpr Shape shape_of(int inputs) noexcept { return inputs==small_shape.inputs?small_shape:inputs==medium_shape.inputs?medium_shape:Shape{}; }
}
namespace okuread::prototype::gpu {
// `map` has [images][3][2*tokens][inputs] FP16 values, `out` gets
// [images][tokens][width]. `tokens` is a multiple of 32 up to 128.
int TextEncoder(const void* map,const void* weights,void* workspace,void* out,int inputs,int images,int tokens,cudaStream_t stream) noexcept;
}
