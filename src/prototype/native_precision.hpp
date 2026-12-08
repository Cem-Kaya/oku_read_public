// Derived from OkuFlow src/common/uct_native_precision.hpp at c0e33a22bcdd9e711a114d3c155134b36242534d.
// Retains upstream notices in third_party/okuflow/LICENSE. Qt IO/identity replaced.
// Extended for OkuRead: converts the full strongly-typed TensorRT 11 graph to
// native FP16 (kHALF) with FLOAT network I/O boundaries instead of wrapping
// individual Conv/MatMul layers in per-layer BF16/FP32 cast islands.
#pragma once
#include <NvInfer.h>
#include <cstdint>
#include <cstring>
#include <deque>
#include <functional>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>
namespace okuread::prototype::native_precision {
inline std::uint16_t Float16(std::uint32_t bits) {
    const std::uint32_t sign = (bits >> 16) & 0x8000u;
    const std::uint32_t exp_raw = (bits >> 23) & 0xffu;
    const std::uint32_t mant = bits & 0x7fffffu;
    if (exp_raw == 0xffu)
        throw std::runtime_error("Non-finite native FP16 weight.");
    const int exp = static_cast<int>(exp_raw) - 127 + 15;
    if (exp >= 31)
        throw std::runtime_error("Native FP16 weight overflow.");
    if (exp <= 0) {
        if (exp_raw == 0 || exp < -10) return static_cast<std::uint16_t>(sign);
        const std::uint32_t sig = mant | 0x800000u;
        const int shift = 14 - exp;
        const std::uint32_t half_bit = 1u << (shift - 1);
        const std::uint32_t rem = sig & ((1u << shift) - 1u);
        std::uint32_t rounded = sig >> shift;
        if (rem > half_bit || (rem == half_bit && (rounded & 1u))) ++rounded;
        return static_cast<std::uint16_t>(sign | rounded);
    }
    std::uint32_t rounded = (static_cast<std::uint32_t>(exp) << 10) | (mant >> 13);
    const std::uint32_t rem = mant & 0x1fffu;
    if (rem > 0x1000u || (rem == 0x1000u && (rounded & 1u))) ++rounded;
    if ((rounded & 0x7c00u) == 0x7c00u)
        throw std::runtime_error("Native FP16 weight overflow.");
    return static_cast<std::uint16_t>(sign | rounded);
}

struct Weights {
    // Parser/build may retain these pointers. Keep this whole object in the
    // exact preparation closure through confirmed completion or quarantine.
    std::deque<std::vector<std::uint16_t>> buffers;
    nvinfer1::Weights Convert(nvinfer1::Weights original) {
        if (original.type != nvinfer1::DataType::kFLOAT || original.count < 0 ||
            original.count > 64ll * 1024 * 1024 || (original.count && !original.values))
            throw std::runtime_error("Unsupported native FP16 weight.");
        buffers.emplace_back(std::size_t(original.count));
        auto& converted = buffers.back();
        const auto* bytes = static_cast<const unsigned char*>(original.values);
        for (std::int64_t i = 0; i < original.count; ++i) {
            std::uint32_t bits{};
            std::memcpy(&bits, bytes + i * 4, 4);
            converted[std::size_t(i)] = Float16(bits);
        }
        return {nvinfer1::DataType::kHALF, converted.data(), original.count};
    }
};

inline int Apply(nvinfer1::INetworkDefinition& network, Weights& weights,
                 const std::function<bool()>& stop) {
    using namespace nvinfer1;
    if (network.getNbInputs() != 1 || network.getNbOutputs() != 1 ||
        network.getInput(0)->getType() != DataType::kFLOAT ||
        network.getOutput(0)->getType() != DataType::kFLOAT)
        throw std::runtime_error("Native FP16 requires original FLOAT interfaces.");
    const auto count = network.getNbLayers();
    if (count < 1 || count > 16384) throw std::runtime_error("Native FP16 network bound.");
    std::vector<ILayer*> originals;
    originals.reserve(static_cast<std::size_t>(count));
    for (int i = 0; i < count; ++i) originals.push_back(network.getLayer(i));

    // TensorRT 11 strongly-typed IResizeLayer requires FLOAT scale/ROI inputs.
    std::set<ITensor*> keep_fp32_constants;
    for (auto* layer : originals) {
        if (layer->getType() == LayerType::kRESIZE) {
            for (int input = 1; input < layer->getNbInputs(); ++input)
                if (auto* tensor = layer->getInput(input)) keep_fp32_constants.insert(tensor);
        }
    }

    auto* original_input = network.getInput(0);
    auto* input_cast = network.addCast(*original_input, DataType::kHALF);
    if (!input_cast) throw std::runtime_error("Native FP16 cast creation failed.");
    auto* half_input = input_cast->getOutput(0);
    for (auto* layer : originals) {
        for (int input = 0; input < layer->getNbInputs(); ++input)
            if (layer->getInput(input) == original_input) layer->setInput(input, *half_input);
    }

    int converted = 0;
    for (auto* layer : originals) {
        if (stop()) throw std::runtime_error("Native FP16 preparation cancelled.");
        switch (layer->getType()) {
            case LayerType::kCONVOLUTION: {
                auto& conv = static_cast<IConvolutionLayer&>(*layer);
                conv.setKernelWeights(weights.Convert(conv.getKernelWeights()));
                if (conv.getBiasWeights().count > 0)
                    conv.setBiasWeights(weights.Convert(conv.getBiasWeights()));
                ++converted;
                break;
            }
            case LayerType::kDECONVOLUTION: {
                auto& deconv = static_cast<IDeconvolutionLayer&>(*layer);
                deconv.setKernelWeights(weights.Convert(deconv.getKernelWeights()));
                if (deconv.getBiasWeights().count > 0)
                    deconv.setBiasWeights(weights.Convert(deconv.getBiasWeights()));
                ++converted;
                break;
            }
            case LayerType::kMATRIX_MULTIPLY: {
                ++converted;
                break;
            }
            case LayerType::kSCALE: {
                auto& scale = static_cast<IScaleLayer&>(*layer);
                if (scale.getShift().count > 0) scale.setShift(weights.Convert(scale.getShift()));
                if (scale.getScale().count > 0) scale.setScale(weights.Convert(scale.getScale()));
                if (scale.getPower().count > 0) scale.setPower(weights.Convert(scale.getPower()));
                break;
            }
            case LayerType::kCONSTANT: {
                auto& constant = static_cast<IConstantLayer&>(*layer);
                if (constant.getWeights().type == DataType::kFLOAT &&
                    !keep_fp32_constants.count(layer->getOutput(0)))
                    constant.setWeights(weights.Convert(constant.getWeights()));
                break;
            }
            default:
                break;
        }
    }
    if (!converted) throw std::runtime_error("No eligible native FP16 linear operators.");

    auto* original_output = network.getOutput(0);
    if (original_output->getType() != DataType::kFLOAT) {
        const std::string output_name(original_output->getName());
        network.unmarkOutput(*original_output);
        original_output->setName((output_name + "__native_fp16").c_str());
        auto* restore = network.addCast(*original_output, DataType::kFLOAT);
        if (!restore) throw std::runtime_error("Native FP16 FLOAT restoration failed.");
        restore->getOutput(0)->setName(output_name.c_str());
        network.markOutput(*restore->getOutput(0));
    }
    return converted;
}

}
