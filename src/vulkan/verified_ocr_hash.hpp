#pragma once
#include "context.hpp"
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace okuread::vulkan {

// Vulkan compute counterpart of okuread::prototype::verified::hash_leaves
// (cuda/verified_ocr_hash.cu). Computes 32-byte SHA-256 leaf digests for
// every 4096-byte leaf of input.
class VerifiedLeafHasher {
public:
    explicit VerifiedLeafHasher(const Context& context);

    void hash_leaves_gpu(const Buffer& input, std::size_t input_bytes, const Buffer& output) const;
    [[nodiscard]] std::vector<std::uint8_t> hash_leaves(std::span<const std::byte> input) const;

private:
    const Context* context_;
    ComputePipeline pipeline_;
};

} // namespace okuread::vulkan
