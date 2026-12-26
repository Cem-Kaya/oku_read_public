#pragma once
// Arranges the weights of the first layers for cuda/ocr_stem.cu. Host code
// only.
#include "dense_weights.hpp"
#include <okuread/prototype/operand_order.hpp>
#include <okuread/prototype/stem.hpp>
#include <cstdint>
#include <stdexcept>
#include <vector>

namespace okuread::prototype::gpu::stem {
struct Model { int width{};Dense first,narrow,wide,joined,last; };

// narrow_value rounds a float to FP16 bits.
template<class Narrow>
std::vector<std::uint16_t> pack(const Model& model,Narrow narrow_value) {
    const int width=model.width;if(!supported(width))throw std::runtime_error("Unexpected OCR stem.");
    const Split s{width};
    const auto need=[](const Dense& layer,int from,int to,int side) {
        if(layer.weights.size()!=static_cast<std::size_t>(from)*to*side*side || layer.bias.size()!=static_cast<std::size_t>(to))throw std::runtime_error("Unexpected OCR layer size.");
    };
    need(model.first,channels,width,3);need(model.narrow,width,width/2,2);need(model.wide,width/2,width,2);need(model.joined,2*width,width,3);need(model.last,width,2*width,1);
    std::vector<std::uint16_t> blob(s.count());
    // One layer, or the part of it that some warps make, from step `at` on.
    // output(tile, i) is output i of a tile; weight(output, input) counts the
    // inputs in the order of the kernels.
    const auto layer=[&](int at,int inputs,int tiles,bool biased,const Dense& dense,const auto& output,const auto& weight) {
        auto* const start=blob.data()+static_cast<std::size_t>(at)*256;
        for(int n=0;biased && n<tiles;++n)for(int lane=0;lane<32;++lane)for(int e=0;e<2;++e)
            start[static_cast<std::size_t>(n/4*32+lane)*8+n%4*2+e]=narrow_value(dense.bias[static_cast<std::size_t>(output(n,lane%4*2+e))]);
        auto* const products=start+static_cast<std::size_t>(Split::bias_steps(tiles))*256;
        // Lane 4g+t holds the weights of output g for inputs 2t, 2t+1, 2t+8 and 2t+9.
        for(int k=0;k<inputs;++k)for(int n=0;n<tiles;++n)for(int lane=0;lane<32;++lane)for(int j=0;j<4;++j) {
            const int f=k*tiles+n;
            products[static_cast<std::size_t>((f/2*32+lane)*2+f%2)*4+j]=narrow_value(weight(output(n,lane/4),k*16+lane%4*2+(j>>1)*8+(j&1)));
        }
    };
    const auto at=[](const Dense& dense,int output,int inputs,int input,int side,int row,int column) {
        return dense.weights[((static_cast<std::size_t>(output)*inputs+input)*side+row)*side+column];
    };
    const auto stored=[](int tiles) { return [tiles](int n,int i) { return output_at(tiles,n,i/2)+i%2; }; };
    layer(0,s.first_inputs(),s.full(),true,model.first,stored(s.full()),[&](int output,int input) {
        const auto tap=tap_of(input);return tap.row<0?0.F:at(model.first,output,channels,tap.row/3,3,tap.row%3,tap.column);
    });
    // Eight inputs are neighbouring channels of one tap.
    const auto spatial=[&](const Dense& dense,int inputs,int side,int slices,int begin) {
        return [&dense,at,inputs,side,slices,begin](int output,int input) { const int unit=input/8,tap=unit/slices;return at(dense,output,inputs,begin+unit%slices*8+input%8,side,tap/side,tap%side); };
    };
    layer(s.narrow_at(),s.narrow_inputs(),s.half(),true,model.narrow,stored(s.half()),spatial(model.narrow,width,2,s.full(),0));
    layer(s.wide_at(),s.wide_inputs(),s.full(),true,model.wide,stored(s.full()),spatial(model.wide,width/2,2,s.half(),0));
    for(int side=0;side<2;++side)for(int part=0;part<s.joined_parts();++part)
        layer(s.joined_at()+(side*s.joined_parts()+part)*s.joined_steps(),s.joined_inputs(),s.joined_tiles(),side==0,model.joined,
              [&](int n,int i) { return (part*s.joined_tiles()+n)*8+i; },spatial(model.joined,2*width,3,s.full(),side*width));
    for(int part=0;part<s.last_parts();++part)
        layer(s.joined_at()+2*s.joined_parts()*s.joined_steps()+part*s.last_steps(),s.last_inputs(),s.last_tiles(),true,model.last,
              [&](int n,int i) { return part*s.last_tiles()*8+output_at(s.last_tiles(),n,i/2)+i%2; },[&](int output,int input) { return at(model.last,output,width,input,1,0,0); });
    return blob;
}
}
