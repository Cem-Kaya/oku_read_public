#pragma once
// Arranges the weights of the recognizers' transformer layers for the kernels
// in cuda/ocr_text_encoder.cu. Host code only.
#include "dense_weights.hpp"
#include <okuread/prototype/text_encoder.hpp>
#include <array>
#include <cstdint>
#include <cstring>
#include <stdexcept>
#include <vector>

namespace okuread::prototype::gpu::encoder {
struct Norm { std::vector<float> factor,offset; };
// Layer normalization, attention and the shortcut around both, then the same
// with two dense layers and SiLU between them. `offer` makes queries, keys and
// values; the queries are multiplied by `scale`.
struct Block { Norm first,second;Dense offer,join,widen,narrow;float scale{}; };
// Both `side` and `line` see the mean of 3x2 pixels. SiLU follows each layer in
// front of the blocks. `filter` has a shortcut. `side` is added at the end.
struct Model { Shape shape;Dense side,line,filter;std::array<Block,layers> blocks;Norm last; };

// narrow_value rounds a float to FP16 bits.
template<class Narrow>
std::vector<std::uint16_t> pack(const Model& model,Narrow narrow_value) {
    const Sizes sizes{model.shape};const Layout layout(sizes);const auto [inputs,width,hidden]=model.shape;
    std::vector<std::uint16_t> blob(layout.count);
    const auto need=[](const std::vector<float>& values,std::size_t count) { if(values.size()!=count)throw std::runtime_error("Unexpected OCR layer size."); };
    const auto dense=[&](const Dense& layer,int in,int out) { need(layer.weights,static_cast<std::size_t>(in)*out);need(layer.bias,static_cast<std::size_t>(out)); };
    const auto put=[&](std::size_t offset,double value) { blob[offset]=narrow_value(static_cast<float>(value)); };
    const auto put_float=[&](std::size_t offset,float value) { std::memcpy(&blob[offset],&value,4); };
    // The channel at a position, or -1.
    const auto plain=[width=width](int p) { return p<width?p:-1; };
    const auto headed=[&](int p) { const int own=width/heads,at=p%sizes.head;return at<own?p/sizes.head*own+at:-1; };
    const auto between=[hidden=hidden](int p) { return p<hidden?p:-1; };
    // The products of a layer for each warp. Lane 4g+t holds the weights of
    // output g of a tile for inputs 2t, 2t+1, 2t+8 and 2t+9 of a step.
    // `start` is where the layer begins in the stream with `length` pieces.
    const auto products=[&](std::size_t stream,int length,int start,int steps,int tiles,auto value) {
        for(int warp=0;warp<warps;++warp)for(int step=0;step<steps;++step)for(int n=0;n<tiles;++n) {
            const int product=step*tiles+n;const auto at=stream+((static_cast<std::size_t>(warp)*length+start+product/2)*32)*8+static_cast<std::size_t>(product%2)*4;
            for(int lane=0;lane<32;++lane)for(int j=0;j<4;++j)put(at+static_cast<std::size_t>(lane)*8+j,value(warp,n,lane/4,step*16+lane%4*2+(j>>1)*8+(j&1)));
        }
    };
    const auto weight=[](const Dense& layer,int columns,int row,int column) { return row<0 || column<0?0.:static_cast<double>(layer.weights[static_cast<std::size_t>(row)*columns+column]); };
    const auto bias=[&](std::size_t offset,int positions,const Dense& layer,auto channel,double factor=1) {
        for(int p=0;p<positions;++p) { const int c=channel(p);put(offset+static_cast<std::size_t>(p),c<0?0.:factor*layer.bias[static_cast<std::size_t>(c)]); }
    };
    // Lane t of a tile has the factors of two channels, then their offsets.
    const auto norm=[&](std::size_t offset,const Norm& layer) {
        need(layer.factor,static_cast<std::size_t>(width));need(layer.offset,static_cast<std::size_t>(width));
        for(int c=0;c<width;++c) {
            const auto at=offset+static_cast<std::size_t>(c/2)*8+static_cast<std::size_t>(c%2)*2;
            put_float(at,layer.factor[static_cast<std::size_t>(c)]);put_float(at+4,layer.offset[static_cast<std::size_t>(c)]);
        }
    };
    // What makes queries, keys and values: `at` has the normalization in front
    // of the biases.
    const auto offers=[&](std::size_t stream,int length,int start,std::size_t at,const Block& block) {
        norm(at,block.first);const auto offset=at+static_cast<std::size_t>(sizes.next_bias-sizes.next_norm)*8;
        dense(block.offer,width,3*width);const double factor[]{block.scale,1.,1.};
        const auto output=[&](int part,int p) { const int c=headed(p);return c<0?-1:part*width+c; };
        products(stream,length,start,sizes.width/16,3*sizes.tiles,[&](int warp,int n,int g,int i) {
            const int part=n/sizes.tiles;return factor[part]*weight(block.offer,width,output(part,(warp*sizes.tiles+n%sizes.tiles)*8+g),plain(i));
        });
        for(int part=0;part<3;++part)bias(offset+static_cast<std::size_t>(part)*sizes.width,sizes.width,block.offer,[&](int p) { return output(part,p); },factor[part]);
    };

    dense(model.side,inputs,width);dense(model.line,inputs,width);dense(model.filter,taps,width);
    // The kernel adds six pixels up.
    for(int share=0;share<sizes.shares;++share)products(layout.gather+static_cast<std::size_t>(share)*Layout::stream(sizes.gather),sizes.gather,0,inputs/16,2/sizes.shares*sizes.tiles,[&](int warp,int n,int g,int i) {
        return weight(share+n/sizes.tiles?model.line:model.side,inputs,plain((warp*sizes.tiles+n%sizes.tiles)*8+g),i)/6;
    });
    bias(layout.gather_bias,sizes.width,model.side,plain);bias(layout.gather_bias+static_cast<std::size_t>(sizes.width),sizes.width,model.line,plain);
    for(int c=0;c<width;++c)for(int k=0;k<=taps;++k)
        put(layout.filter+static_cast<std::size_t>(c/2)*2*(taps+1)+k*2+c%2,k<taps?model.filter.weights[static_cast<std::size_t>(c)*taps+k]:model.filter.bias[static_cast<std::size_t>(c)]);
    offers(layout.offer,sizes.offer,0,layout.first,model.blocks[0]);
    for(int l=0;l<layers;++l) {
        const auto& block=model.blocks[static_cast<std::size_t>(l)];const auto& at=layout.layer[l];const bool last=l+1==layers;
        const int length=sizes.refine+(last?0:sizes.offer);
        dense(block.join,width,width);dense(block.widen,width,hidden);dense(block.narrow,hidden,width);
        products(at.stream,length,0,sizes.width/16,sizes.tiles,[&](int warp,int n,int g,int i) { return weight(block.join,width,plain((warp*sizes.tiles+n)*8+g),headed(i)); });
        products(at.stream,length,sizes.widen,sizes.width/16,sizes.hidden_tiles,[&](int warp,int n,int g,int i) { return weight(block.widen,width,between((warp*sizes.hidden_tiles+n)*8+g),plain(i)); });
        products(at.stream,length,sizes.narrow,sizes.hidden/16,sizes.tiles,[&](int warp,int n,int g,int i) { return weight(block.narrow,hidden,plain((warp*sizes.tiles+n)*8+g),between(i)); });
        const auto unit=[&](int constant) { return at.constants+static_cast<std::size_t>(constant)*8; };
        bias(unit(0),sizes.width,block.join,plain);norm(unit(sizes.norm),block.second);
        bias(unit(sizes.widen_bias),sizes.hidden,block.widen,between);bias(unit(sizes.narrow_bias),sizes.width,block.narrow,plain);
        if(last)norm(unit(sizes.next_norm),model.last);
        else offers(at.stream,length,sizes.refine,unit(sizes.next_norm),model.blocks[static_cast<std::size_t>(l)+1]);
    }
    return blob;
}
}
