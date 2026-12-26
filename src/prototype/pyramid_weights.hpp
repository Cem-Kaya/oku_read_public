#pragma once
// Arranges the dense weights of the Medium detector's neck and head for the
// kernels in cuda/ocr_pyramid_head.cu. Host code only.
#include "dense_weights.hpp"
#include <okuread/prototype/pyramid_head.hpp>
#include <array>
#include <cstdint>
#include <stdexcept>
#include <vector>

namespace okuread::prototype::gpu::pyramid {
// The enlarging layers have [inputs][outputs][height][width].
using gpu::Dense;
struct Model {
    // One layer per level, the finest level first. `lateral` has no bias.
    std::array<Dense,levels> lateral,reduce9,reduce,refine9,refine,slim_down,seven,five,three,widen;
    std::array<Dense,levels-1> down;
    // The last convolution sees the levels in the order 3, 2, 1, 0.
    Dense join,enlarge,last;
};

namespace detail {
// Which output a lane's result belongs to: `tile` is the operand, `index` its
// column. A lane holds two neighbouring columns of every operand.
inline int in_order(int tile,int index) { return tile*8+index; }
// A lane then owns neighbouring channels and stores them at once.
inline int by_lane(int tile,int index,int tiles) { return index/2*tiles*2+tile*2+index%2; }

template<class Narrow>
struct Packer {
    std::vector<std::uint16_t> blob;
    Narrow narrow_value;
    // One tap. value(output, input); order(tile, index) names the output.
    template<class Value,class Order>
    void tap(std::size_t offset,int inputs,int outputs,int number,Value value,Order order) {
        const int blocks=inputs/16,tiles=outputs/8;
        for(int k=0;k<blocks;++k)for(int n=0;n<tiles;++n)for(int lane=0;lane<32;++lane)for(int j=0;j<4;++j) {
            const auto step=static_cast<std::size_t>(number)*blocks+k;
            blob[offset+(((step*(tiles/2)+n/2)*32+lane)*2+n%2)*4+j]=narrow_value(value(order(n,lane/4),k*16+lane%4*2+(j>>1)*8+(j&1)));
        }
    }
    template<class Order>
    void convolution(std::size_t offset,const std::vector<float>& weights,int inputs,int outputs,int side,Order order) {
        if(weights.size()!=static_cast<std::size_t>(inputs)*outputs*side*side)throw std::runtime_error("Unexpected OCR layer size.");
        for(int k=0;k<side*side;++k)
            tap(offset,inputs,outputs,k,[&](int o,int i) { return weights[(static_cast<std::size_t>(o)*inputs+i)*side*side+k]; },order);
    }
    // The laterals write strips, so here the weights are the left operand (16
    // outputs, 16 inputs). A lane loads eight neighbouring inputs of a pixel
    // at once, four for each of two steps.
    void lateral(std::size_t offset,const std::vector<float>& weights,int inputs) {
        if(weights.size()!=static_cast<std::size_t>(inputs)*wide)throw std::runtime_error("Unexpected OCR lateral size.");
        for(int step=0;step<inputs/16;++step)for(int m=0;m<wide/16;++m)for(int lane=0;lane<32;++lane)for(int word=0;word<4;++word)for(int j=0;j<2;++j) {
            const int o=m*16+lane/4+(word&1)*8,i=step/2*32+lane%4*8+step%2*4+(word>>1)*2+j;
            blob[offset+(((static_cast<std::size_t>(step)*(wide/16)+m)*32+lane)*4+word)*2+j]=narrow_value(weights[static_cast<std::size_t>(o)*inputs+i]);
        }
    }
    void depthwise(std::size_t offset,const std::vector<float>& weights,int channels) {
        if(weights.size()!=static_cast<std::size_t>(channels)*81)throw std::runtime_error("Unexpected OCR depthwise size.");
        for(int c=0;c<channels;++c)for(int row=0;row<9;++row)for(int distance=0;distance<distances;++distance)for(int j=0;j<4;++j) {
            const int column=distance-distances/2+(j>>1)*8+(j&1);
            if(column>=0 && column<9)
                blob[offset+(((static_cast<std::size_t>(c)*row_pairs+row/2)*distances+distance)*2+row%2)*4+j]=narrow_value(weights[(static_cast<std::size_t>(c)*9+row)*9+column]);
        }
    }
    void bias(std::size_t offset,const std::vector<float>& values,int channels) {
        if(values.size()!=static_cast<std::size_t>(channels))throw std::runtime_error("Unexpected OCR bias size.");
        for(int c=0;c<channels;++c)blob[offset+c]=narrow_value(values[c]);
    }
};
// The 1x1 layer `after` applied to the outputs of `first`. No activation lies
// between them, so together they are one layer.
inline Dense compose(const Dense& first,int inputs,int middle,int side,const Dense& after,int outputs) {
    Dense result{std::vector<float>(static_cast<std::size_t>(outputs)*inputs*side*side),after.bias};
    if(first.weights.size()!=static_cast<std::size_t>(middle)*inputs*side*side || first.bias.size()!=static_cast<std::size_t>(middle) ||
       after.weights.size()!=static_cast<std::size_t>(outputs)*middle || result.bias.size()!=static_cast<std::size_t>(outputs))throw std::runtime_error("Unexpected OCR layer size.");
    const auto block=static_cast<std::size_t>(inputs)*side*side;
    for(int o=0;o<outputs;++o)for(int m=0;m<middle;++m) {
        const double factor=after.weights[static_cast<std::size_t>(o)*middle+m];
        for(std::size_t i=0;i<block;++i)result.weights[o*block+i]+=static_cast<float>(factor*first.weights[m*block+i]);
        result.bias[o]+=static_cast<float>(factor*first.bias[m]);
    }
    return result;
}
// The bias of a depthwise layer moved behind the 1x1 layer that follows it.
inline std::vector<float> moved_bias(const Dense& depthwise,int channels,const Dense& after,int outputs) {
    if(depthwise.bias.size()!=static_cast<std::size_t>(channels) || after.weights.size()!=static_cast<std::size_t>(channels)*outputs ||
       after.bias.size()!=static_cast<std::size_t>(outputs))throw std::runtime_error("Unexpected OCR bias size.");
    auto result=after.bias;
    for(int o=0;o<outputs;++o) {
        double sum=result[o];
        for(int c=0;c<channels;++c)sum+=static_cast<double>(after.weights[static_cast<std::size_t>(o)*channels+c])*depthwise.bias[c];
        result[o]=static_cast<float>(sum);
    }
    return result;
}
}

// narrow_value rounds a float to FP16 bits.
template<class Narrow>
std::vector<std::uint16_t> pack(const Model& model,Narrow narrow_value) {
    using namespace detail;
    Packer<Narrow> to{std::vector<std::uint16_t>(Layout::count),narrow_value};
    const auto slim_order=[](int n,int g) { return by_lane(n,g,slim/8); };
    const auto narrow_order=[](int n,int g) { return by_lane(n,g,narrow/8); };
    std::size_t lateral=Layout::lateral;
    for(int level=0;level<levels;++level) {
        const auto at=static_cast<std::size_t>(level);
        to.lateral(lateral,model.lateral[at].weights,features[level]);lateral+=packed(1,features[level],wide);
        to.depthwise(Layout::reduce9+at*packed_depthwise(wide),model.reduce9[at].weights,wide);
        to.convolution(Layout::reduce+at*packed(1,wide,narrow),model.reduce[at].weights,wide,narrow,1,in_order);
        to.bias(Layout::reduce_bias+at*narrow,moved_bias(model.reduce9[at],wide,model.reduce[at],narrow),narrow);
        to.depthwise(Layout::refine9+at*packed_depthwise(narrow),model.refine9[at].weights,narrow);
        // The kept map and the slim one are both made from the same input.
        auto split=model.refine[at];const auto slim_part=compose(split,narrow,narrow,1,model.slim_down[at],slim);
        split.weights.insert(split.weights.end(),slim_part.weights.begin(),slim_part.weights.end());
        split.bias.insert(split.bias.end(),slim_part.bias.begin(),slim_part.bias.end());
        to.convolution(Layout::split+at*packed(1,narrow,narrow+slim),split.weights,narrow,narrow+slim,1,
            [&](int n,int g) { return n<narrow/8?narrow_order(n,g):narrow+slim_order(n-narrow/8,g); });
        to.bias(Layout::split_bias+at*(narrow+slim),moved_bias(model.refine9[at],narrow,split,narrow+slim),narrow+slim);
        to.convolution(Layout::seven+at*packed(49,slim,slim),model.seven[at].weights,slim,slim,7,slim_order);
        to.bias(Layout::seven_bias+at*slim,model.seven[at].bias,slim);
        to.convolution(Layout::five+at*packed(25,slim,slim),model.five[at].weights,slim,slim,5,slim_order);
        to.bias(Layout::five_bias+at*slim,model.five[at].bias,slim);
        const auto three=compose(model.three[at],slim,slim,3,model.widen[at],narrow);
        to.convolution(Layout::three+at*packed(9,slim,narrow),three.weights,slim,narrow,3,narrow_order);
        to.bias(Layout::three_bias+at*narrow,three.bias,narrow);
    }
    for(int level=0;level+1<levels;++level)
        to.convolution(Layout::down+static_cast<std::size_t>(level)*packed(9,narrow,narrow),model.down[static_cast<std::size_t>(level)].weights,narrow,narrow,3,in_order);
    // tap(level, output, input, row, column) of the last convolution.
    const auto tap=[&](int level,int o,int i,int v,int u) {
        return model.join.weights[((static_cast<std::size_t>(o)*wide+(levels-1-level)*narrow+i)*3+v)*3+u];
    };
    if(model.join.weights.size()!=std::size_t{narrow}*wide*9)throw std::runtime_error("Unexpected OCR join size.");
    for(int k=0;k<9;++k)to.tap(Layout::fine,narrow,narrow,k,[&](int o,int i) { return tap(0,o,i,k/3,k%3); },narrow_order);
    // Which rows (or columns) of taps fall into the first and the second cell
    // that a place reads: at the start of a cell, inside it, at its end.
    const auto within=[](int place,int cell,int v) { return place==0?(v>0)==(cell>0):place==1?cell==0:(v==2)==(cell>0); };
    const auto place=[&](std::size_t offset,int level,int vertical,int horizontal) {
        for(int k=0;k<place_taps;++k)to.tap(offset,narrow,narrow,k,[&](int o,int i) {
            double sum=0;
            for(int v=0;v<3;++v)for(int u=0;u<3;++u)if(within(vertical,k/2,v) && within(horizontal,k%2,u))sum+=tap(level,o,i,v,u);
            return static_cast<float>(sum);
        },narrow_order);
    };
    // Cells of two pixels have only a start and an end.
    for(int p=0;p<half_places;++p)place(Layout::half+static_cast<std::size_t>(p)*packed(place_taps,narrow,narrow),1,p/2*2,p%2*2);
    for(int t=0;t<table_levels;++t)for(int p=0;p<places;++p)
        place(Layout::table+(static_cast<std::size_t>(t)*places+p)*packed(place_taps,narrow,narrow),levels-table_levels+t,p/3,p%3);
    to.bias(Layout::join_bias,model.join.bias,narrow);
    if(model.enlarge.weights.size()!=std::size_t{narrow}*narrow*4 || model.last.weights.size()!=std::size_t{narrow}*4 || model.last.bias.size()!=1)throw std::runtime_error("Unexpected OCR head size.");
    for(int part=0;part<4;++part)to.tap(Layout::enlarge+static_cast<std::size_t>(part)*packed(1,narrow,narrow),narrow,narrow,0,
        [&](int o,int i) { return model.enlarge.weights[(static_cast<std::size_t>(i)*narrow+o)*4+part]; },in_order);
    to.bias(Layout::enlarge_bias,model.enlarge.bias,narrow);
    // [channel pair][output][channel of the pair]
    for(int c=0;c<narrow;++c)for(int o=0;o<4;++o)to.blob[Layout::last+static_cast<std::size_t>(c/2)*8+o*2+c%2]=narrow_value(model.last.weights[static_cast<std::size_t>(c)*4+o]);
    to.blob[Layout::last_bias]=narrow_value(model.last.bias[0]);
    return std::move(to.blob);
}
}
