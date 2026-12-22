#include "verified_ocr_hash.hpp"
#include <okuread/vulkan/spirv/verified_ocr_hash_spv.hpp>
#include <array>
#include <stdexcept>

namespace okuread::vulkan {
namespace {

struct PushParams {
    std::uint32_t total_lo;
    std::uint32_t total_hi;
    std::uint32_t leaf_count;
};

} // namespace

VerifiedLeafHasher::VerifiedLeafHasher(const Context& context)
    : context_(&context) {
    std::array<VkDescriptorSetLayoutBinding, 2> bindings{};
    bindings[0].binding = 0;
    bindings[0].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    bindings[0].descriptorCount = 1;
    bindings[0].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    bindings[1].binding = 1;
    bindings[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    bindings[1].descriptorCount = 1;
    bindings[1].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;

    pipeline_ = context_->create_compute_pipeline(
        spirv::verified_ocr_hash, bindings, static_cast<std::uint32_t>(sizeof(PushParams)));
}

void VerifiedLeafHasher::hash_leaves_gpu(const Buffer& input, std::size_t input_bytes, const Buffer& output) const {
    if (input_bytes == 0) return;
    if (input_bytes > (std::size_t{1} << 31)) {
        throw std::invalid_argument("Vulkan verified leaf input exceeds 2 GiB bound.");
    }
    const std::uint64_t total = static_cast<std::uint64_t>(input_bytes);
    const std::uint32_t leaves = static_cast<std::uint32_t>((total + 4095u) / 4096u);
    const std::size_t padded_in = ((input_bytes + 3u) / 4u) * 4u;
    if (input.size() < padded_in || output.size() < static_cast<VkDeviceSize>(leaves) * 32u) {
        throw std::invalid_argument("Vulkan verified leaf buffer is smaller than required.");
    }

    const PushParams params{
        static_cast<std::uint32_t>(total & 0xffffffffu),
        static_cast<std::uint32_t>(total >> 32u),
        leaves,
    };
    const std::array<const Buffer*, 2> buffers{&input, &output};
    const std::uint32_t groups = (leaves + 63u) / 64u;
    context_->dispatch_and_wait(pipeline_, buffers, &params, sizeof(params), groups, 1, 1);
}

std::vector<std::uint8_t> VerifiedLeafHasher::hash_leaves(std::span<const std::byte> input) const {
    if (input.empty()) return {};
    const std::size_t leaves = (input.size() + 4095u) / 4096u;
    const std::size_t padded_in = ((input.size() + 3u) / 4u) * 4u;
    Buffer gpu_in = context_->create_storage_buffer(padded_in);
    Buffer gpu_out = context_->create_storage_buffer(leaves * 32u);
    gpu_in.upload(input.data(), input.size(), 0);
    hash_leaves_gpu(gpu_in, input.size(), gpu_out);
    std::vector<std::uint8_t> out(leaves * 32u);
    gpu_out.download(out.data(), out.size(), 0);
    return out;
}

} // namespace okuread::vulkan
