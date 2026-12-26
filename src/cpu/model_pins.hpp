#pragma once
#include <string_view>

namespace okuread::cpu {
// Original ONNX weights, shared with the offline conversion inputs.
inline constexpr std::string_view kDetectorPin = "eb13b44b25bb36f89528b68720af8a61d9cf381176107f465db1757b65d086e1";
inline constexpr std::string_view kTinyDetectorPin = "193bab7a04fca699a6c82e6abb5b81bdb28177f0abd4062552b04908dafb19f8";
inline constexpr std::string_view kSmallRecognizerPin = "5435fd747c9e0efe15a96d0b378d5bd157e9492ed8fd80edf08f30d02fa24634";
inline constexpr std::string_view kRecognizerPin = "9c09abf0957f7968c7586464b7397b84ad2387a0497a351af40e9acc71b673ba";
}
