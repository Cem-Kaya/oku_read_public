#pragma once
// Faster versions of parts of the pinned OCR graphs, applied while a plan is
// built. The model files and their weights stay the same.
#include <NvInfer.h>
#include <cstdint>
#include <deque>
#include <vector>

namespace okuread::prototype::model_plugins {
// Owns the rearranged weights until the plan has been serialized.
struct Storage {
    std::deque<std::vector<std::uint16_t>> halves;
    std::deque<std::vector<float>> floats;
};
// `mixed` counts the units that include their 1x1 layers.
struct Changes { int merged{},detector_heads{},gelu{},stems{},units{},mixed{},class_heads{},encoders{}; };
// Builders and runtimes each need the creators before they meet a plugin.
void register_creators(nvinfer1::IPluginRegistry& registry);
// Expects the native FP16 graph. Plugins need SM 8.0 or later.
Changes apply(nvinfer1::INetworkDefinition& network,Storage& storage);
}
