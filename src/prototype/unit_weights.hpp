#pragma once
// Arranges the weights of a backbone unit for cuda/ocr_backbone_unit.cu. Host
// code only.
#include "dense_weights.hpp"
#include <okuread/prototype/backbone_unit.hpp>
#include <cstdint>
#include <stdexcept>
#include <vector>

namespace okuread::prototype::gpu::unit {
// The scale of a channel is slope*x+offset, limited to 0..1.
struct Model { Unit unit;Dense depthwise,reduce,restore,expand,project;float slope{},offset{}; };

// narrow_value rounds a float to FP16 bits.
template<class Narrow>
std::vector<std::uint16_t> pack(const Model& model,Narrow narrow_value) {
    const auto& unit=model.unit;if(!supported(unit))throw std::runtime_error("Unexpected OCR unit.");
    const int inputs=unit.inputs,outputs=unit.outputs,hidden=unit.hidden();
    const auto need=[](const Dense& layer,int from,int to,int side) {
        if(layer.weights.size()!=static_cast<std::size_t>(from)*to*side*side || layer.bias.size()!=static_cast<std::size_t>(to))throw std::runtime_error("Unexpected OCR layer size.");
    };
    need(model.depthwise,1,inputs,3);
    const Layout layout(unit);std::vector<std::uint16_t> blob(layout.count);
    for(int c=0;c<inputs;++c) {
        for(int k=0;k<9;++k)blob[layout.depthwise+static_cast<std::size_t>(k)*inputs+c]=narrow_value(model.depthwise.weights[static_cast<std::size_t>(c)*9+k]);
        blob[layout.depthwise+static_cast<std::size_t>(9)*inputs+c]=narrow_value(model.depthwise.bias[c]);
    }
    if(unit.scaled) {
        // The kernels round the inner size up; the additional weights are zero.
        const int small=inputs/4,wide=unit.squeezed();
        need(model.reduce,inputs,small,1);need(model.restore,small,inputs,1);
        for(int o=0;o<small;++o) {
            for(int c=0;c<inputs;++c)
                blob[layout.squeeze+(static_cast<std::size_t>(c/chunk)*wide+o)*chunk+c%chunk]=narrow_value(model.reduce.weights[static_cast<std::size_t>(o)*inputs+c]);
            blob[layout.squeeze_bias+o]=narrow_value(model.reduce.bias[o]);
        }
        for(int c=0;c<inputs;++c) {
            for(int o=0;o<small;++o)blob[layout.expand+static_cast<std::size_t>(c)*wide+o]=narrow_value(model.slope*model.restore.weights[static_cast<std::size_t>(c)*small+o]);
            blob[layout.expand_bias+c]=narrow_value(model.slope*model.restore.bias[c]+model.offset);
        }
    }
    if(!outputs)return blob;
    need(model.expand,inputs,hidden,1);need(model.project,hidden,outputs,1);
    if(is_wide(inputs,outputs)) {
        // Outputs are stored as four neighbours of two tiles; the hidden
        // channels keep that order as inputs of the second layer.
        const auto layer=[&](std::size_t begin,const std::vector<float>& weights,int from,int to,bool ordered) {
            for(int pair=0;pair<to/16;++pair)for(int step=0;step<from/16;++step)for(int lane=0;lane<32;++lane)for(int n=0;n<2;++n)for(int j=0;j<4;++j) {
                const int column=lane/4,output=pair*16+column/2*4+n*2+column%2,i=lane%4*2+(j&1),input=step*16+(ordered?i/2*4+(j>>1)*2+i%2:(j>>1)*8+i);
                blob[begin+(static_cast<std::size_t>(pair)*(from/16)+step)*256+static_cast<std::size_t>(lane*8+n*4+j)]=narrow_value(weights[static_cast<std::size_t>(output)*from+input]);
            }
        };
        layer(layout.stream,model.expand.weights,inputs,hidden,false);layer(layout.project,model.project.weights,hidden,outputs,true);
        for(int c=0;c<hidden;++c)blob[layout.expand_offsets+static_cast<std::size_t>(c)]=narrow_value(model.expand.bias[static_cast<std::size_t>(c)]);
        for(int c=0;c<outputs;++c)blob[layout.bias+static_cast<std::size_t>(c)]=narrow_value(model.project.bias[static_cast<std::size_t>(c)]);
        return blob;
    }
    const auto mix=*mix_of(inputs,outputs);const int own=mix.output_tiles();const std::size_t row=static_cast<std::size_t>(mix.turns())*mix.steps()+ahead;
    for(int member=0;member<mix.split;++member) {
        const int first_output=member*(outputs/mix.split);
        for(int pair=0;pair<4;++pair)for(int n=0;n<own;++n)for(int e=0;e<2;++e)
            blob[layout.bias+static_cast<std::size_t>((member*4+pair)*own+n)*2+e]=narrow_value(model.project.bias[first_output+output_at(own,n,pair)+e]);
        const std::size_t begin=layout.stream+member*row*256;
        for(int turn=0;turn<mix.turns();++turn) {
            const std::size_t base=begin+static_cast<std::size_t>(turn)*mix.steps()*256;
            // Operand f: lane 4g+t holds the weights of output g for inputs 2t, 2t+1, 2t+8 and 2t+9.
            const auto operand=[&](int f,const std::vector<float>& weights,int from,int start,const auto& output) {
                for(int lane=0;lane<32;++lane)for(int j=0;j<4;++j)
                    blob[base+static_cast<std::size_t>(((1+f/2)*32+lane)*2+f%2)*4+j]=narrow_value(weights[static_cast<std::size_t>(output(lane/4))*from+start+lane%4*2+(j>>1)*8+(j&1)]);
            };
            const int channel=(turn*mix.split+member)*mix.tiles*8;
            for(int n=0;n<mix.tiles;++n)for(int lane=0;lane<32;++lane)for(int e=0;e<2;++e)
                blob[base+static_cast<std::size_t>(lane)*8+n*2+e]=narrow_value(model.expand.bias[channel+n*8+lane%4*2+e]);
            for(int k=0;k<inputs/16;++k)for(int n=0;n<mix.tiles;++n)
                operand(k*mix.tiles+n,model.expand.weights,inputs,k*16,[&](int g) { return channel+n*8+g; });
            for(int j=0;j<mix.joints();++j)for(int n=0;n<own;++n)
                operand(mix.first()+j*own+n,model.project.weights,hidden,turn*mix.turn()+j*16,[&](int g) { return first_output+output_at(own,n,g/2)+g%2; });
        }
        for(std::size_t i=0;i<static_cast<std::size_t>(ahead)*256;++i)blob[begin+(row-ahead)*256+i]=blob[begin+i];
    }
    return blob;
}
}
