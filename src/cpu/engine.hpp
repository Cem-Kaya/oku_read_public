#pragma once
#include "context.hpp"
#include <filesystem>
#include <string_view>

namespace okuread::cpu {
// The same dynamic ONNX graph handles every screen shape. MLAS selects
// kernels at runtime. Do not require optional x86 instructions at startup.
class Engine {
    struct Impl;
    std::unique_ptr<Impl> impl_;
public:
    Engine(const Context&, const std::filesystem::path&, std::string_view pin, bool detector);
    ~Engine();
    static bool supported() noexcept;
    static int batch_size(int available, bool detector, unsigned) noexcept {
        return detector ? 1 : (std::min)(available, 4);
    }
    void prepare(int, int, int) const noexcept {}
    void run(float* input, float* output, int batch, int height, int width);
};
}
