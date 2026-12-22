#pragma once
#include "compact_retries.hpp"
#include <NvInfer.h>
#include <stdexcept>
#include <vector>

namespace okuread::prototype::compact_retries {
// This transformation is specific to the verified Medium model. Rectification
// preserves all source pixels and the first padding columns. Restoring the
// full width at every global operation keeps the original spatial averages,
// attention context and right border. FP16 tactics can still change scores.
class PaddingWeights {
    const decltype(ChannelGate::indices()) gate_=ChannelGate::indices();
    const decltype(Attention::indices()) pool_=Attention::indices();

    static nvinfer1::ITensor& indices(nvinfer1::INetworkDefinition& net, const auto& values) {
        using namespace nvinfer1;
        const auto size=static_cast<std::int64_t>(values.size());
        auto* constant=net.addConstant(Dims{1,{size}},{DataType::kINT32,values.data(),size});
        if(!constant)throw std::runtime_error("Could not prepare OCR padding indices.");
        return *constant->getOutput(0);
    }
    static nvinfer1::ITensor& restore(nvinfer1::INetworkDefinition& net,nvinfer1::ITensor& input,
                                      nvinfer1::ITensor& table,int columns) {
        const auto shape=input.getDimensions();
        if(shape.nbDims!=4 || shape.d[3]!=columns)throw std::runtime_error("Unexpected OCR padding input.");
        auto* gather=net.addGather(input,table,3);
        if(!gather)throw std::runtime_error("Could not restore OCR padding.");
        return *gather->getOutput(0);
    }
public:
    // TensorRT retains the two index arrays through the serialized build.
    void apply(nvinfer1::INetworkDefinition& net) const {
        using namespace nvinfer1;
        if(net.getNbInputs()!=1 || net.getNbOutputs()!=1)
            throw std::runtime_error("Unexpected compact OCR graph.");
        auto* input=net.getInput(0);
        const auto original_shape=input->getDimensions();
        if(original_shape.nbDims!=4 || original_shape.d[1]!=input_channels || original_shape.d[2]!=input_height ||
           original_shape.d[0]!=-1 || original_shape.d[3]!=-1)
            throw std::runtime_error("Unexpected compact OCR input.");
        // Resolve the dynamic axes at the only supported profile while
        // validating every gather, then restore the parsed input contract.
        input->setDimensions(Dims4{batch,input_channels,input_height,input_width});
        std::vector<ILayer*> original;
        for(int i=0;i<net.getNbLayers();++i)original.push_back(net.getLayer(i));
        auto& gate_indices=indices(net,gate_);
        auto& pool_indices=indices(net,pool_);
        int gates{},pools{},heads{};
        for(auto* layer:original) {
            if(layer->getType()==LayerType::kREDUCE) {
                auto& reduce=static_cast<IReduceLayer&>(*layer);
                if(reduce.getOperation()!=ReduceOperation::kAVG || reduce.getReduceAxes()!=0xC)continue;
                // Only the spatial reduction reads the expanded copy. Keep the
                // convolution branch and its channel scaling at the short width.
                reduce.setInput(0,restore(net,*reduce.getInput(0),gate_indices,ChannelGate::columns));
                ++gates;
            } else if(layer->getType()==LayerType::kPOOLING &&
                      static_cast<IPoolingLayer&>(*layer).getPoolingType()==PoolingType::kAVERAGE) {
                auto* feature=layer->getOutput(0);
                auto& full=restore(net,*feature,pool_indices,Attention::columns);
                int readers{};
                for(auto* reader:original)for(int i=0;i<reader->getNbInputs();++i) {
                    if(reader->getInput(i)!=feature)continue;
                    reader->setInput(i,full);
                    ++readers;
                }
                if(!readers)throw std::runtime_error("Missing OCR attention input.");
                ++pools;
            } else if(layer->getType()==LayerType::kMATRIX_MULTIPLY) {
                const auto output=layer->getOutput(0)->getDimensions();
                if(output.nbDims!=3 || output.d[2]!=18710)continue;
                // The class projection is independent per timestep. CTC never
                // consumes the tail after ceil(validWidth/8).
                auto* features=layer->getInput(0);
                const auto shape=features->getDimensions();
                if(shape.nbDims!=3 || shape.d[0]!=batch || shape.d[1]!=full_width/8 || shape.d[2]!=192)
                    throw std::runtime_error("Unexpected OCR readout.");
                auto* prefix=net.addSlice(*features,Dims3{0,0,0},Dims3{batch,readout_width/8,192},Dims3{1,1,1});
                if(!prefix)throw std::runtime_error("Could not prepare OCR readout.");
                layer->setInput(0,*prefix->getOutput(0));
                ++heads;
            }
        }
        input->setDimensions(original_shape);
        if(gates!=6 || pools!=1 || heads!=1)throw std::runtime_error("Incompatible compact Medium graph.");
    }
};
} // namespace okuread::prototype::compact_retries
