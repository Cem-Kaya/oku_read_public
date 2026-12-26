#pragma once
// One unit of the OCR backbones as one operation. All four models repeat it: a
// depthwise 3x3 layer, in some units a scale for every channel, and two 1x1
// layers with GELU between them and a shortcut around both. The operation can
// also leave the 1x1 layers to TensorRT.
// The plan builder arranges the weights in this order; the kernels read them.
#include "operand_order.hpp"
#include <cstddef>
#include <cuda_runtime_api.h>

namespace okuread::prototype::gpu::unit {
// The strides belong to the depthwise layer. The 1x1 layers go through twice
// as many channels as they get; the shortcut exists if inputs == outputs.
// Without them outputs is 0.
struct Unit {
    int inputs{},outputs{},down{1},across{1};
    bool scaled{};
    constexpr int hidden() const noexcept { return 2*inputs; }
    // The scales are made from the channel means through a small dense layer,
    // here with a size that is a multiple of 8.
    constexpr int squeezed() const noexcept { return (inputs/4+7)/8*8; }
};
// Channels of an image whose scales are made together.
inline constexpr int chunk=32;
constexpr int chunks(int channels) noexcept { return (channels+chunk-1)/chunk; }

// `split` warps share the outputs of the 1x1 layers for the same pixels. They
// make the hidden channels in turns of `tiles` tensor core operands per warp,
// exchange them and add their part to the sums of their own outputs.
struct Mix {
    int inputs{},outputs{},split{},tiles{};
    constexpr int hidden() const noexcept { return 2*inputs; }
    constexpr int turn() const noexcept { return split*tiles*8; }
    constexpr int turns() const noexcept { return hidden()/turn(); }
    // Tensor core operands (16 inputs, 8 outputs) of one warp and turn.
    constexpr int output_tiles() const noexcept { return outputs/split/8; }
    constexpr int joints() const noexcept { return turn()/16; }
    constexpr int first() const noexcept { return inputs/16*tiles; }
    constexpr int second() const noexcept { return joints()*output_tiles(); }
    // Loads of 512 bytes: the bias of the hidden channels, then two operands each.
    constexpr int steps() const noexcept { return 1+(first()+second())/2; }
};
// Fastest on an RTX 4090: about 100 hidden channels in a turn and at least two
// operands per warp.
inline constexpr Mix mixes[]{
    {32,32,1,4},{32,48,2,4},{48,48,3,4},{48,64,1,4},{64,64,4,4},{64,160,4,2},{160,160,5,4},
    {96,96,4,3},{96,192,4,3},{192,192,6,2},{192,384,6,2},{384,384,6,2},
    {128,128,4,4},{128,256,4,4},{256,256,8,2},{256,512,8,2},
};
constexpr const Mix* mix_of(int inputs,int outputs) noexcept {
    for(const auto& mix:mixes)if(mix.inputs==inputs && mix.outputs==outputs)return &mix;
    return nullptr;
}
// Layers with more channels keep their hidden map in GPU memory.
constexpr bool is_wide(int inputs,int outputs) noexcept { return inputs>=512 && inputs<=1024 && inputs%128==0 && outputs>=512 && outputs<=1024 && outputs%128==0; }
constexpr bool supported(const Unit& unit) noexcept {
    return unit.inputs>=16 && unit.inputs<=1024 && unit.inputs%16==0 && (unit.outputs==0 || mix_of(unit.inputs,unit.outputs) || is_wide(unit.inputs,unit.outputs)) &&
        (unit.down==1 || unit.down==2) && (unit.across==1 || unit.across==2);
}

// Weights are requested this many loads before their use, at the end beyond
// the last turn, where the first loads are repeated.
inline constexpr int ahead=4;
// Offsets count FP16 values.
struct Layout {
    std::size_t depthwise{},squeeze{},squeeze_bias{},expand{},expand_bias{},bias{},stream{},expand_offsets{},project{},count{};
    constexpr explicit Layout(const Unit& unit) noexcept {
        const auto solid=[](std::size_t values) { return (values+255)/256*256; };
        const auto inputs=static_cast<std::size_t>(unit.inputs),small=static_cast<std::size_t>(unit.squeezed());
        const auto dense=unit.scaled?solid(static_cast<std::size_t>(chunks(unit.inputs))*chunk*small):0;
        // Nine taps and the bias, [tap][channel].
        squeeze=solid(inputs*10);
        // [chunk of inputs][output][input], then [output][input]
        squeeze_bias=squeeze+dense;expand=squeeze_bias+(unit.scaled?solid(small):0);
        expand_bias=expand+dense;bias=expand_bias+(unit.scaled?solid(inputs):0);
        stream=bias+solid(static_cast<std::size_t>(unit.outputs));count=stream;
        if(const auto* mix=mix_of(unit.inputs,unit.outputs))
            count+=static_cast<std::size_t>(mix->split)*(static_cast<std::size_t>(mix->turns())*mix->steps()+ahead)*256;
        else if(is_wide(unit.inputs,unit.outputs)) {
            // Both layers as [16 outputs][16 inputs][256 values], and the bias of the first.
            const auto hidden=static_cast<std::size_t>(unit.hidden());
            expand_offsets=stream+hidden*inputs;project=expand_offsets+solid(hidden);count=project+hidden*static_cast<std::size_t>(unit.outputs);
        }
    }
};
constexpr int reduced(int size,int stride) noexcept { return (size+stride-1)/stride; }
// The hidden map of the wide layers, in groups of 16 pixels.
constexpr std::size_t hidden_bytes(const Unit& unit,int pixels) noexcept { return static_cast<std::size_t>((pixels+15)/16)*unit.hidden()*32; }
// Bytes: the depthwise map, the channel sums of its parts, the inner values of
// the scales and the scales.
constexpr std::size_t workspace(const Unit& unit,int images,int height,int width) noexcept {
    const auto h=static_cast<std::size_t>(reduced(height,unit.down)),w=static_cast<std::size_t>(reduced(width,unit.across));
    const auto inputs=static_cast<std::size_t>(unit.inputs);std::size_t each=unit.outputs?h*w*inputs*2:0;
    if(unit.scaled)each+=(h*w/16+h+w+1)*inputs*4+static_cast<std::size_t>(chunks(unit.inputs))*unit.squeezed()*4+inputs*2;
    return each*images+(is_wide(unit.inputs,unit.outputs)?hidden_bytes(unit,static_cast<int>(h*w)*images):0)+1024;
}
}

namespace okuread::prototype::gpu {
// in: [images][height][width][inputs] FP16. out: the same with the reduced
// height and width, and with the unit's outputs if it has 1x1 layers. Needs
// SM 8.0. Returns a cudaError_t; never throws.
int BackboneUnit(const void* in,const void* weights,void* workspace,void* out,const unit::Unit& unit,int images,int height,int width,cudaStream_t stream) noexcept;
}
