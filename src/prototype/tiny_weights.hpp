#pragma once
// Arranges the dense weights of the Tiny detector's neck and head for the
// kernels in cuda/ocr_tiny_head.cu. Host code only.
#include "dense_weights.hpp"
#include <okuread/prototype/tiny_head.hpp>
#include <array>
#include <cstdint>
#include <stdexcept>
#include <vector>

namespace okuread::prototype::gpu::tiny {
// The factor of a channel is 1 + slope*x+offset, the latter limited to 0..1. x
// comes from the channel means through a dense layer, ReLU and another one.
struct Factors { Dense inner,outer;float slope{},offset{}; };
// The enlarging layers have [inputs][outputs][height][width].
struct Model {
    // One layer per level, the finest level first. Neither `lateral` nor
    // `reduce` has a bias.
    std::array<Dense,levels> lateral,spread,reduce;
    std::array<Factors,levels> wide_factors,narrow_factors;
    // The last convolution sees the levels in the order 3, 2, 1, 0.
    Dense join,enlarge,last;
};

// narrow_value rounds a float to FP16 bits.
template<class Narrow>
std::vector<std::uint16_t> pack(const Model& model,Narrow narrow_value) {
    std::vector<std::uint16_t> blob(Layout::count);
    const auto need=[](const std::vector<float>& values,std::size_t count) { if(values.size()!=count)throw std::runtime_error("Unexpected OCR layer size."); };
    const auto at=[](int row,int width,int column) { return static_cast<std::size_t>(row)*width+column; };
    const auto put=[&](std::size_t offset,double value) { blob[offset]=narrow_value(static_cast<float>(value)); };
    // The operand of 16 inputs and two tiles of eight outputs. Lane 4g+t holds
    // the weights of output g for inputs 2t, 2t+1, 2t+8 and 2t+9.
    const auto operands=[&](std::size_t offset,int tile,auto value) {
        for(int lane=0;lane<32;++lane)for(int n=0;n<2;++n)for(int j=0;j<4;++j)
            put(offset+static_cast<std::size_t>((lane*2+n)*4+j),value(tile+n,lane/4,lane%4*2+(j>>1)*8+(j&1)));
    };
    const auto natural=[](int channel) { return channel; };
    // Two dense layers behind the channel means. The means are those of the
    // `inputs` channels in front of `first`.
    const auto factors=[&](const Factors& layer,const Dense* first,int inputs,int outputs,int small,int inner,std::size_t in,std::size_t in_bias,std::size_t out,std::size_t out_bias,auto order) {
        need(layer.inner.weights,static_cast<std::size_t>(small)*outputs);need(layer.inner.bias,static_cast<std::size_t>(small));
        need(layer.outer.weights,static_cast<std::size_t>(small)*outputs);need(layer.outer.bias,static_cast<std::size_t>(outputs));
        for(int m=0;m<small;++m) {
            for(int i=0;i<inputs;++i) {
                double sum=0;
                if(first)for(int c=0;c<outputs;++c)sum+=static_cast<double>(layer.inner.weights[at(m,outputs,c)])*first->weights[at(c,inputs,i)];
                else sum=layer.inner.weights[at(m,outputs,i)];
                put(in+at(m,inputs,i),sum);
            }
            put(in_bias+static_cast<std::size_t>(m),layer.inner.bias[static_cast<std::size_t>(m)]);
        }
        for(int p=0;p<outputs;++p) {
            const int c=order(p);
            for(int m=0;m<small;++m)put(out+at(p,inner,m),static_cast<double>(layer.slope)*layer.outer.weights[at(c,small,m)]);
            put(out_bias+static_cast<std::size_t>(p),static_cast<double>(layer.slope)*layer.outer.bias[static_cast<std::size_t>(c)]+layer.offset);
        }
    };
    std::size_t means=Layout::means,lateral=Layout::lateral;
    for(int level=0;level<levels;++level) {
        const auto l=static_cast<std::size_t>(level);const int inputs=features[level];
        const auto &side_layer=model.lateral[l],&spread=model.spread[l],&reduce=model.reduce[l];
        need(side_layer.weights,static_cast<std::size_t>(inputs)*wide);need(spread.weights,std::size_t{wide}*side*side);need(spread.bias,wide);need(reduce.weights,std::size_t{wide}*narrow);
        // Row g of an operand has two channels in each of the four groups.
        const auto by_row=[](int p) { return staged(p/2%4,p/8+p%2*8); };
        const auto wide_factors=[&](auto order) {
            factors(model.wide_factors[l],&side_layer,inputs,wide,wide_inner,wide_inner,means,Layout::means_bias+l*wide_inner,Layout::factors+l*wide*wide_inner,Layout::factors_bias+l*wide,order);
        };
        if(level)wide_factors(natural);else wide_factors(by_row);
        factors(model.narrow_factors[l],nullptr,narrow,narrow,narrow/4,narrow_inner,Layout::part_means+l*narrow_inner*narrow,Layout::part_means_bias+l*narrow_inner,
                Layout::part_factors+l*narrow*narrow_inner,Layout::part_factors_bias+l*narrow,natural);
        means+=static_cast<std::size_t>(wide_inner)*inputs;
        if(level)
            for(int step=0;step<inputs/16;++step)for(int pair=0;pair<wide/16;++pair)
                operands(lateral+(static_cast<std::size_t>(step)*(wide/16)+pair)*256,pair*2,[&](int tile_number,int g,int i) {
                    return side_layer.weights[at(output_at(wide/8,tile_number,g/2)+g%2,inputs,step*16+i%8/2*4+i/8*2+i%2)];
                });
        else
            // Here the weights are the left operand: 16 channels of a group,
            // 16 inputs. Word 0 has row g, word 1 row g+8, both for inputs 2t
            // and 2t+1, words 2 and 3 the same for inputs 2t+8 and 2t+9.
            for(int q=0;q<wide/16;++q)for(int step=0;step<inputs/16;++step)for(int lane=0;lane<32;++lane)for(int word=0;word<4;++word)for(int j=0;j<2;++j)
                put(lateral+((static_cast<std::size_t>(q)*(inputs/16)+step)*32+lane)*8+static_cast<std::size_t>(word*2+j),
                    side_layer.weights[at(staged(q,lane/4+(word&1)*8),inputs,staged(step,lane%4*2+(word>>1)*8+j))]);
        lateral+=packed(1,inputs,wide);
        for(int place=0;place<wide;++place)for(int row=0;row<side;++row)for(int distance=0;distance<distances;++distance)for(int j=0;j<4;++j) {
            // The first output of a strip lies two pixels behind its first input.
            const int column=distance-distances/2+(j>>1)*8+(j&1)-2;
            if(column>=0 && column<side)
                put(Layout::spread+l*packed_depthwise+(((static_cast<std::size_t>(place)*row_pairs+row/2)*distances+distance)*2+row%2)*4+j,
                    spread.weights[(static_cast<std::size_t>(staged(place/16,place%16))*side+row)*side+column]);
        }
        for(int q=0;q<wide/16;++q)
            operands(Layout::reduce+l*packed(1,wide,narrow)+static_cast<std::size_t>(q)*256,0,[&](int tile_number,int g,int i) {
                return reduce.weights[at(output_at(narrow/8,tile_number,g/2)+g%2,wide,staged(q,i))];
            });
        // The bias of the depthwise layer, moved behind the 1x1 layer.
        for(int o=0;o<narrow;++o) {
            double sum=0;
            for(int c=0;c<wide;++c)sum+=static_cast<double>(reduce.weights[at(o,wide,c)])*spread.bias[static_cast<std::size_t>(c)];
            put(Layout::reduce_bias+l*narrow+static_cast<std::size_t>(o),sum);
        }
    }
    need(model.join.weights,std::size_t{narrow}*wide*9);need(model.join.bias,narrow);
    for(int tap=0;tap<9;++tap)for(int k=0;k<wide/16;++k)
        operands(Layout::join+(static_cast<std::size_t>(tap)*(wide/16)+k)*256,0,[&](int tile_number,int g,int i) {
            return model.join.weights[at(tile_number*8+g,wide,k*16+i)*9+tap];
        });
    need(model.enlarge.weights,std::size_t{narrow}*narrow*4);need(model.enlarge.bias,narrow);
    for(int part=0;part<4;++part)
        operands(Layout::enlarge+static_cast<std::size_t>(part)*256,0,[&](int tile_number,int g,int i) { return model.enlarge.weights[at(i,narrow,tile_number*8+g)*4+part]; });
    need(model.last.weights,std::size_t{narrow}*4);need(model.last.bias,1);
    for(int c=0;c<narrow;++c) {
        put(Layout::join_bias+static_cast<std::size_t>(c),model.join.bias[static_cast<std::size_t>(c)]);
        put(Layout::enlarge_bias+static_cast<std::size_t>(c),model.enlarge.bias[static_cast<std::size_t>(c)]);
        // [channel pair][output][channel of the pair]
        for(int o=0;o<4;++o)put(Layout::last+static_cast<std::size_t>(c/2)*8+o*2+c%2,model.last.weights[static_cast<std::size_t>(c)*4+o]);
    }
    put(Layout::last_bias,model.last.bias[0]);
    return blob;
}
}
