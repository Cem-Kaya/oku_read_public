#include "ncnn_engine.hpp"
#ifdef _WIN32
#include "d3d11_interop_extensions.hpp"
#endif
#include <okuread/ocr/artifacts.hpp>
#include <okuread/ocr/verified_file.hpp>
#include <ncnn/allocator.h>
#include <ncnn/command.h>
#include <ncnn/datareader.h>
#include <ncnn/gpu.h>
#include <ncnn/layer.h>
#include <ncnn/net.h>
#include <algorithm>
#include <charconv>
#include <cstring>
#include <initializer_list>
#include <mutex>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <utility>

static_assert(sizeof(VkBuffer) == sizeof(std::uint64_t), "OkuRead's Vulkan backend is 64-bit only.");

#ifdef OKUREAD_NCNN_HIDES_VULKAN
// ncnn's own function pointers are not available, as in the shared library of
// a Linux distribution. Call the same system loader directly.
extern "C" {
VKAPI_ATTR VkResult VKAPI_CALL vkCreateFence(VkDevice, const VkFenceCreateInfo*, const VkAllocationCallbacks*, VkFence*);
VKAPI_ATTR void VKAPI_CALL vkDestroyFence(VkDevice, VkFence, const VkAllocationCallbacks*);
VKAPI_ATTR VkResult VKAPI_CALL vkResetFences(VkDevice, std::uint32_t, const VkFence*);
VKAPI_ATTR VkResult VKAPI_CALL vkWaitForFences(VkDevice, std::uint32_t, const VkFence*, VkBool32, std::uint64_t);
VKAPI_ATTR VkResult VKAPI_CALL vkCreateCommandPool(VkDevice, const VkCommandPoolCreateInfo*,
                                                   const VkAllocationCallbacks*, VkCommandPool*);
VKAPI_ATTR void VKAPI_CALL vkDestroyCommandPool(VkDevice, VkCommandPool, const VkAllocationCallbacks*);
VKAPI_ATTR VkResult VKAPI_CALL vkResetCommandPool(VkDevice, VkCommandPool, VkCommandPoolResetFlags);
VKAPI_ATTR VkResult VKAPI_CALL vkAllocateCommandBuffers(VkDevice, const VkCommandBufferAllocateInfo*, VkCommandBuffer*);
VKAPI_ATTR VkResult VKAPI_CALL vkBeginCommandBuffer(VkCommandBuffer, const VkCommandBufferBeginInfo*);
VKAPI_ATTR VkResult VKAPI_CALL vkEndCommandBuffer(VkCommandBuffer);
VKAPI_ATTR void VKAPI_CALL vkCmdCopyBuffer(VkCommandBuffer, VkBuffer, VkBuffer, std::uint32_t, const VkBufferCopy*);
VKAPI_ATTR void VKAPI_CALL vkCmdPipelineBarrier(VkCommandBuffer, VkPipelineStageFlags, VkPipelineStageFlags,
                                                VkDependencyFlags, std::uint32_t, const VkMemoryBarrier*, std::uint32_t,
                                                const VkBufferMemoryBarrier*, std::uint32_t, const VkImageMemoryBarrier*);
VKAPI_ATTR VkResult VKAPI_CALL vkQueueSubmit(VkQueue, std::uint32_t, const VkSubmitInfo*, VkFence);
}
#endif

namespace okuread::vulkan {
#ifdef OKUREAD_NCNN_HIDES_VULKAN
namespace vk {
using ::vkAllocateCommandBuffers;
using ::vkBeginCommandBuffer;
using ::vkCmdCopyBuffer;
using ::vkCmdPipelineBarrier;
using ::vkCreateCommandPool;
using ::vkCreateFence;
using ::vkDestroyCommandPool;
using ::vkDestroyFence;
using ::vkEndCommandBuffer;
using ::vkQueueSubmit;
using ::vkResetCommandPool;
using ::vkResetFences;
using ::vkWaitForFences;
} // namespace vk
#else
namespace vk = ncnn;
#endif
namespace {

constexpr std::uint64_t kMaxParamBytes = 16ULL * 1024 * 1024;
constexpr std::uint64_t kMaxBinBytes = 512ULL * 1024 * 1024;

VerifiedBytes model_file(const std::filesystem::path& path, std::uint64_t limit) {
    try {
        return read_verified(path, limit);
    } catch (const std::runtime_error& e) {
        throw ModelVerificationError(e.what());
    }
}

// Bounds-checked ncnn::DataReader over a verified in-memory weight buffer so
// truncated or malformed .ncnn.bin payloads can never read past buffer end.
class BoundedMemoryReader final : public ncnn::DataReader {
public:
    BoundedMemoryReader(const unsigned char* data, std::size_t size) noexcept
        : data_(data), size_(size), pos_(0) {}

    std::size_t read(void* buf, std::size_t n) const override {
        if (pos_ >= size_) return 0;
        const std::size_t avail = size_ - pos_;
        const std::size_t to_copy = std::min(n, avail);
        if (to_copy > 0) {
            std::memcpy(buf, data_ + pos_, to_copy);
            pos_ += to_copy;
        }
        return to_copy;
    }

    [[nodiscard]] std::size_t position() const noexcept { return pos_; }

private:
    const unsigned char* data_;
    std::size_t size_;
    mutable std::size_t pos_;
};

// Always the system loader. By default ncnn would dlopen the driver named by
// VK_ICD_FILENAMES directly, and handles from a bare driver crash inside the
// loader entry points Context uses. The loader honours that variable itself.
#if defined(_WIN32)
constexpr const char* kVulkanLoader = "vulkan-1.dll";
#else
constexpr const char* kVulkanLoader = "libvulkan.so.1";
#endif

// ncnn records a graph for one submission and offers no way to submit it
// again, but recording takes a CPU far longer than a fast GPU needs to run
// the result. ncnn calls Vulkan through public function pointers. Replace
// the one that begins a recording, and ask for a reusable command buffer
// while a Recording is alive on the calling thread.
class Recording {
public:
    Recording() noexcept { active_ = this; }
    ~Recording() { active_ = nullptr; }
    Recording(const Recording&) = delete;
    Recording& operator=(const Recording&) = delete;

    // Null if ncnn split the graph into several submissions, or if its
    // function pointers cannot be replaced. The caller then records again.
    [[nodiscard]] VkCommandBuffer commands() const noexcept { return begun_ == 1 ? commands_ : nullptr; }

    // Call after ncnn has loaded its function pointers, before any recording.
    static void install() noexcept {
#ifndef OKUREAD_NCNN_HIDES_VULKAN
        if (vk::vkBeginCommandBuffer == &begin) return;
        original_ = vk::vkBeginCommandBuffer;
        vk::vkBeginCommandBuffer = &begin;
#endif
    }

private:
    static VkResult VKAPI_CALL begin(VkCommandBuffer commands, const VkCommandBufferBeginInfo* info) {
        if (!active_) return original_(commands, info);
        VkCommandBufferBeginInfo reusable = *info;
        reusable.flags = VK_COMMAND_BUFFER_USAGE_SIMULTANEOUS_USE_BIT;
        const VkResult result = original_(commands, &reusable);
        active_->commands_ = commands;
        ++active_->begun_;
        // ncnn tracks accesses only within the recording. Order each
        // submission after the previous user of the same working memory.
        if (result == VK_SUCCESS) barrier(commands);
        return result;
    }

public:
    static void barrier(VkCommandBuffer commands) noexcept {
        constexpr VkPipelineStageFlags stages = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT;
        VkMemoryBarrier memory{};
        memory.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
        memory.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
        memory.dstAccessMask = memory.srcAccessMask | VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT;
        vk::vkCmdPipelineBarrier(commands, stages, stages, 0, 1, &memory, 0, nullptr, 0, nullptr);
    }

private:
    static inline PFN_vkBeginCommandBuffer original_{};
    static inline thread_local Recording* active_{};
    VkCommandBuffer commands_{};
    int begun_{};
};

// Ref-counted process-lifetime ncnn Vulkan instance so multiple NcnnEngine
// instances share one VkInstance safely without premature teardown.
struct NcnnGpuGuard {
    NcnnGpuGuard() {
        std::lock_guard lock(mutex_);
        if (refs_ == 0 && ncnn::create_gpu_instance(kVulkanLoader) != 0) {
            ncnn::destroy_gpu_instance(); // clears the failed attempt
            throw std::runtime_error("ncnn could not create a Vulkan instance.");
        }
        if (refs_ == 0) Recording::install();
        ++refs_;
    }
    ~NcnnGpuGuard() {
        std::lock_guard lock(mutex_);
        if (refs_ > 0 && --refs_ == 0) {
            ncnn::destroy_gpu_instance();
        }
    }
    NcnnGpuGuard(const NcnnGpuGuard&) = delete;
    NcnnGpuGuard& operator=(const NcnnGpuGuard&) = delete;
private:
    static inline std::mutex mutex_;
    static inline int refs_{0};
};

int select_ncnn_gpu(InferenceBackend backend) {
    const int count = ncnn::get_gpu_count();
    int fallback_gpu = -1;
    for (int i = 0; i < count; ++i) {
        const auto& info = ncnn::get_gpu_info(i);
        const bool is_cpu = (info.type() == 3u) ||
                            (std::string_view(info.device_name()).find("llvmpipe") != std::string_view::npos);
        if (backend == InferenceBackend::vulkan_cpu) {
            if (is_cpu) return i;
        } else if (backend == InferenceBackend::vulkan_gpu) {
            if (!is_cpu) {
                if (info.type() == 0u) return i; // discrete GPU first
                if (fallback_gpu < 0) fallback_gpu = i; // integrated / virtual GPU
            }
        }
    }
    return fallback_gpu;
}

std::shared_ptr<NcnnRuntime> make_runtime(InferenceBackend backend) {
    return std::make_shared<NcnnRuntime>([backend](void*, std::span<void* const> candidates) -> void* {
        const int index = candidates.empty() ? -1 : select_ncnn_gpu(backend);
        if (index < 0) {
            throw std::runtime_error("No matching Vulkan device available for ncnn inference.");
        }
        return candidates[static_cast<std::size_t>(index)];
    });
}

// Presents a caller-owned buffer range to ncnn as a VkMat. Frees only ncnn's
// bookkeeping, never the memory. The access state makes ncnn place a
// compute-write barrier before its first use of the range.
class BorrowedRange final : public ncnn::VkAllocator {
public:
    BorrowedRange(const ncnn::VulkanDevice* device, const GpuTensor& range)
        : ncnn::VkAllocator(device), range_(range) {}

    ncnn::VkBufferMemory* fastMalloc(size_t size) override {
        if (range_.buffer == 0 || size > range_.bytes || (range_.offset % 256) != 0) return nullptr;
        auto* memory = new ncnn::VkBufferMemory{};
        memory->buffer = reinterpret_cast<VkBuffer>(range_.buffer);
        memory->offset = range_.offset;
        memory->capacity = size;
        memory->access_flags = VK_ACCESS_SHADER_WRITE_BIT;
        memory->stage_flags = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
        return memory;
    }
    void fastFree(ncnn::VkBufferMemory* memory) override { delete memory; }
    ncnn::VkImageMemory* fastMalloc(int, int, int, size_t, int) override { return nullptr; }
    void fastFree(ncnn::VkImageMemory*) override {}

private:
    GpuTensor range_;
};

// ncnn has no Vulkan Squeeze. Its CPU fallback downloads the recognizer's
// neck, waits for the GPU and uploads it again for every crop, which would
// also break up a batch. Dropping a height of one only changes the shape:
// [c, 1, w] and [c, w] have the same layout when rows are unpadded.
constexpr const char* kSqueezeHeightType = "OkuSqueezeHeight";

class SqueezeHeight final : public ncnn::Layer {
public:
    SqueezeHeight() {
        one_blob_only = true;
        support_inplace = false;
        support_vulkan = true;
        support_vulkan_packing = true;
        support_vulkan_any_packing = true;
    }
    using ncnn::Layer::forward;
    int forward(const ncnn::VkMat& bottom, ncnn::VkMat& top, ncnn::VkCompute&, const ncnn::Option&) const override {
        const std::size_t bytes = static_cast<std::size_t>(bottom.w) * static_cast<std::size_t>(bottom.c) * bottom.elemsize;
        if (bottom.dims != 3 || bottom.h != 1 || bottom.cstep != static_cast<std::size_t>(bottom.w) || bytes % 16 != 0) {
            return -1;
        }
        top = bottom; // shares the allocation
        top.dims = 2;
        top.h = bottom.c;
        top.c = 1;
        top.cstep = bytes / bottom.elemsize;
#if NCNN_BATCH
        top.nstep = top.total();
#endif
        return 0;
    }
};

// Stands in for the final softmax. See NcnnEngine::returns_logits().
constexpr const char* kLogitsType = "OkuLogits";

class Logits final : public ncnn::Layer {
public:
    Logits() {
        one_blob_only = true;
        support_inplace = false;
        support_vulkan = true;
        support_vulkan_packing = true;
        support_vulkan_any_packing = true;
    }
    using ncnn::Layer::forward;
    int forward(const ncnn::VkMat& bottom, ncnn::VkMat& top, ncnn::VkCompute&, const ncnn::Option&) const override {
        top = bottom;
        return 0;
    }
};

ncnn::Layer* create_logits(void*) { return new Logits; }

// Retargets a softmax over the columns that produces the graph's output.
bool drop_final_softmax(std::string& param) {
    std::size_t end = param.find_last_not_of(" \t\r\n");
    if (end == std::string::npos) return false;
    const std::size_t begin = param.rfind('\n', end) + 1;
    std::istringstream fields(param.substr(begin, ++end - begin));
    std::vector<std::string> t;
    for (std::string token; fields >> token;) t.push_back(std::move(token));
    if (t.size() != 8 || t[0] != "Softmax" || t[2] != "1" || t[3] != "1" || t[5] != "out0" || t[6] != "0=1" || t[7] != "1=1")
        return false;
    param.replace(begin, end - begin, std::string(kLogitsType) + ' ' + t[1] + " 1 1 " + t[4] + ' ' + t[5]);
    return true;
}

// Small command buffers that copy tensors in and out of recorded graphs, and
// the submissions that interleave the two.
class CopyCommands {
public:
    explicit CopyCommands(const ncnn::VulkanDevice* device) : device_(device) {
        VkCommandPoolCreateInfo pool{};
        pool.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
        pool.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
        pool.queueFamilyIndex = device->info.compute_queue_family_index();
        VkFenceCreateInfo fence{};
        fence.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
        if (vk::vkCreateFence(device->vkdevice(), &fence, nullptr, &fence_) != VK_SUCCESS ||
            vk::vkCreateCommandPool(device->vkdevice(), &pool, nullptr, &pool_) != VK_SUCCESS) {
            if (fence_) vk::vkDestroyFence(device->vkdevice(), fence_, nullptr);
            throw std::runtime_error("Could not create the Vulkan inference command pool.");
        }
    }
    ~CopyCommands() {
        wait();
        vk::vkDestroyFence(device_->vkdevice(), fence_, nullptr);
        vk::vkDestroyCommandPool(device_->vkdevice(), pool_, nullptr);
    }
    CopyCommands(const CopyCommands&) = delete;
    CopyCommands& operator=(const CopyCommands&) = delete;

    struct Range { VkBuffer buffer{}; std::size_t offset{}; };
    struct Copy { Range from, to; std::size_t bytes{}; };

    // Queues the copies, in order, before whatever add() is given next.
    void copy(std::initializer_list<Copy> copies) {
        if (used_ == buffers_.size()) {
            VkCommandBufferAllocateInfo info{};
            info.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
            info.commandPool = pool_;
            info.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
            info.commandBufferCount = 1;
            VkCommandBuffer added{};
            check(vk::vkAllocateCommandBuffers(device_->vkdevice(), &info, &added));
            buffers_.push_back(added);
        }
        const VkCommandBuffer commands = buffers_[used_++];
        VkCommandBufferBeginInfo begin{};
        begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        check(vk::vkBeginCommandBuffer(commands, &begin));
        Recording::barrier(commands);
        for (const auto& c : copies) {
            const VkBufferCopy region{c.from.offset, c.to.offset, c.bytes};
            vk::vkCmdCopyBuffer(commands, c.from.buffer, c.to.buffer, 1, &region);
        }
        Recording::barrier(commands);
        check(vk::vkEndCommandBuffer(commands));
        queued_.push_back(commands);
    }
    void add(VkCommandBuffer commands) { queued_.push_back(commands); }

    // Submits everything queued. Call wait() before the next copy().
    void submit() {
        if (queued_.empty()) return;
        VkSubmitInfo info{};
        info.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        info.commandBufferCount = static_cast<std::uint32_t>(queued_.size());
        info.pCommandBuffers = queued_.data();
        const std::uint32_t family = device_->info.compute_queue_family_index();
        const VkQueue queue = device_->acquire_queue(family);
        const VkResult result = queue ? vk::vkQueueSubmit(queue, 1, &info, fence_) : VK_ERROR_DEVICE_LOST;
        if (queue) device_->reclaim_queue(family, queue);
        queued_.clear();
        check(result);
        pending_ = true;
    }
    bool wait() noexcept {
        queued_.clear();
        used_ = 0;
        if (!std::exchange(pending_, false))
            return vk::vkResetCommandPool(device_->vkdevice(), pool_, 0) == VK_SUCCESS;
        return vk::vkWaitForFences(device_->vkdevice(), 1, &fence_, VK_TRUE, UINT64_MAX) == VK_SUCCESS &&
               vk::vkResetFences(device_->vkdevice(), 1, &fence_) == VK_SUCCESS &&
               vk::vkResetCommandPool(device_->vkdevice(), pool_, 0) == VK_SUCCESS;
    }

private:
    static void check(VkResult result) {
        if (result != VK_SUCCESS) throw std::runtime_error("Vulkan inference submission failed.");
    }
    const ncnn::VulkanDevice* device_;
    VkCommandPool pool_{};
    VkFence fence_{};
    std::vector<VkCommandBuffer> buffers_, queued_;
    std::size_t used_{};
    bool pending_{};
};

// One input shape's graph between two tensors of its own.
struct RecordedGraph {
    int height{}, width{};
    int out_height{}, out_width{};
    ncnn::VkMat input, output;
    std::unique_ptr<ncnn::VkCompute> owner;
    VkCommandBuffer commands{}; // null when this graph cannot be submitted again
};

ncnn::Layer* create_squeeze_height(void*) { return new SqueezeHeight; }

// Retargets the verified graph's Squeeze layers in memory. Leaves the text
// alone unless every one of them only squeezes axis 1 (the height).
bool replace_cpu_squeeze(std::string& param) {
    std::istringstream lines(param);
    std::string line, output;
    bool replaced = false;
    while (std::getline(lines, line)) {
        std::istringstream fields(line);
        std::vector<std::string> tokens;
        for (std::string token; fields >> token;) tokens.push_back(std::move(token));
        if (!tokens.empty() && tokens.front() == "Squeeze") {
            if (tokens.size() != 7 || tokens[2] != "1" || tokens[3] != "1" || tokens[6] != "-23303=1,1") return false;
            line = std::string(kSqueezeHeightType) + ' ' + tokens[1] + " 1 1 " + tokens[4] + ' ' + tokens[5];
            replaced = true;
        }
        output += line;
        output += '\n';
    }
    if (replaced) param = std::move(output);
    return replaced;
}

// On NVIDIA, ncnn's MultiHeadAttention submits its commands and waits for them
// in the middle of the layer, a workaround for wrong results in some earlier
// driver. That stalls every graph twice and makes its recording unusable.
// Spell self-attention out with the newer SDPA layer, which has no such
// workaround. InnerProduct reads its weights in the format and order in which
// MultiHeadAttention stores them, so the verified weight file still fits.
void expand_attention(std::string& param) {
    std::istringstream lines(param);
    std::string line, body, magic;
    int layers = 0, blobs = 0;
    std::getline(lines, magic);
    std::getline(lines, line);
    if (!(std::istringstream(line) >> layers >> blobs)) return; // load_param reports it
    bool replaced = false;
    while (std::getline(lines, line)) {
        std::istringstream fields(line);
        std::vector<std::string> t;
        for (std::string token; fields >> token;) t.push_back(std::move(token));
        const auto value = [&](std::size_t i, std::string_view key) {
            int number = 0;
            const char* const end = t[i].data() + t[i].size();
            if (!t[i].starts_with(key) || std::from_chars(t[i].data() + key.size(), end, number).ptr != end) return 0;
            return number;
        };
        const bool attention = t.size() == 11 && t[0] == "MultiHeadAttention" && t[2] == "1" && t[3] == "1";
        const int width = attention ? value(6, "0=") : 0, heads = attention ? value(7, "1=") : 0;
        if (heads > 0 && width > 0 && width <= 4096 && width % heads == 0 && value(8, "2=") == width * width &&
            value(9, "3=") == width && value(10, "4=") == width) {
            const std::string& name = t[1];
            const auto layer = [&](const char* type, const std::string& id, const std::string& ports, const std::string& options) {
                body += std::string(type) + ' ' + name + '_' + id + ' ' + ports + ' ' + options + '\n';
                ++layers;
            };
            const auto blob = [&](const std::string& id) { ++blobs; return name + '_' + id; };
            const std::string linear = "0=" + std::to_string(width) + " 1=1 2=" + std::to_string(width * width);
            const std::string split = "0=" + std::to_string(width / heads) + " 1=" + std::to_string(heads) + " 2=-1";
            const std::string in[]{blob("in_q"), blob("in_k"), blob("in_v")};
            layer("Split", "split", "1 3 " + t[4] + ' ' + in[0] + ' ' + in[1] + ' ' + in[2], "");
            std::string inputs;
            const char* const names[]{"q", "k", "v"};
            for (int i = 0; i < 3; ++i) {
                const std::string id = names[i];
                const std::string rows = blob(id), cells = blob(id + "_cells"), part = blob(id + "_heads");
                layer("InnerProduct", id, "1 1 " + in[i] + ' ' + rows, linear);
                layer("Reshape", id + "_cells", "1 1 " + rows + ' ' + cells, split);
                layer("Permute", id + "_heads", "1 1 " + cells + ' ' + part, "0=2"); // [head, step, value]
                inputs += ' ' + part;
            }
            const std::string heads_out = blob("heads"), cells = blob("cells"), rows = blob("rows");
            layer("SDPA", "sdpa", "3 1" + inputs + ' ' + heads_out, "");
            layer("Permute", "cells", "1 1 " + heads_out + ' ' + cells, "0=2");
            layer("Reshape", "rows", "1 1 " + cells + ' ' + rows, "0=" + std::to_string(width) + " 1=-1");
            layer("InnerProduct", "out", "1 1 " + rows + ' ' + t[5], linear);
            --layers; // the layer replaced
            replaced = true;
            continue;
        }
        body += line;
        body += '\n';
    }
    if (replaced) param = magic + '\n' + std::to_string(layers) + ' ' + std::to_string(blobs) + '\n' + body;
}

#if defined(_WIN32)
// ncnn picks its device extensions itself and takes no extra ones, but its
// public header declares the function pointer it creates devices through.
// Redirect that pointer for one VulkanDevice so screen textures can be
// imported on the device that runs inference. Devices without the
// extensions are created unchanged; Context reports them as unsupported.
class D3D11InteropDevice {
public:
    D3D11InteropDevice() : lock_(mutex_), previous_(ncnn::vkCreateDevice) {
        create_ = previous_;
        ncnn::vkCreateDevice = &create;
    }
    ~D3D11InteropDevice() { ncnn::vkCreateDevice = previous_; }
    D3D11InteropDevice(const D3D11InteropDevice&) = delete;
    D3D11InteropDevice& operator=(const D3D11InteropDevice&) = delete;

private:
    static VkResult VKAPI_CALL create(VkPhysicalDevice physical, const VkDeviceCreateInfo* info,
                                      const VkAllocationCallbacks* allocator, VkDevice* device) {
        std::uint32_t count = 0;
        std::vector<VkExtensionProperties> available;
        if (ncnn::vkEnumerateDeviceExtensionProperties(physical, nullptr, &count, nullptr) == VK_SUCCESS) {
            available.resize(count);
            if (ncnn::vkEnumerateDeviceExtensionProperties(physical, nullptr, &count, available.data()) != VK_SUCCESS)
                count = 0;
            available.resize(count);
        }
        std::vector<const char*> names(info->ppEnabledExtensionNames,
                                       info->ppEnabledExtensionNames + info->enabledExtensionCount);
        for (const std::string_view name : kD3D11InteropExtensions) {
            if (std::ranges::any_of(names, [&](const char* enabled) { return name == enabled; })) continue;
            if (std::ranges::none_of(available, [&](const auto& e) { return name == e.extensionName; }))
                return create_(physical, info, allocator, device);
            names.push_back(name.data());
        }
        VkDeviceCreateInfo extended = *info;
        extended.enabledExtensionCount = static_cast<std::uint32_t>(names.size());
        extended.ppEnabledExtensionNames = names.data();
        return create_(physical, &extended, allocator, device);
    }
    static inline std::mutex mutex_;
    static inline PFN_vkCreateDevice create_{};
    std::lock_guard<std::mutex> lock_;
    PFN_vkCreateDevice previous_;
};
#endif

} // namespace


struct NcnnRuntime::Impl {
    std::unique_ptr<NcnnGpuGuard> guard; // released after the device
    std::unique_ptr<ncnn::VulkanDevice> device;
    NcnnDeviceHandles handles;
    std::string name;
    bool cpu{};
};

NcnnRuntime::NcnnRuntime(const Selector& select)
    : impl_(std::make_unique<Impl>()) {
    try {
        impl_->guard = std::make_unique<NcnnGpuGuard>();
    } catch (const std::runtime_error&) {
        (void)select(nullptr, {}); // reports "no device" in the caller's terms
        throw;
    }
    std::vector<void*> candidates;
    for (int i = 0; i < ncnn::get_gpu_count(); ++i) {
        candidates.push_back(ncnn::get_gpu_info(i).physicalDevice());
    }
    void* chosen = select(ncnn::get_gpu_instance(), candidates);
    const auto found = std::find(candidates.begin(), candidates.end(), chosen);
    if (!chosen || found == candidates.end()) {
        throw std::runtime_error("The selected Vulkan device is not available to ncnn.");
    }
    const int index = static_cast<int>(found - candidates.begin());

    {
#if defined(_WIN32)
        const D3D11InteropDevice interop;
#endif
        impl_->device = std::make_unique<ncnn::VulkanDevice>(index);
    }
    if (!impl_->device->is_valid()) {
        throw std::runtime_error("ncnn could not create a Vulkan device.");
    }
    const auto& info = impl_->device->info;
    impl_->name = info.device_name();
    impl_->cpu = info.type() == 3 || impl_->name.find("llvmpipe") != std::string::npos;

    // The queue ncnn takes for every submission while nobody else holds one.
    const std::uint32_t family = info.compute_queue_family_index();
    VkQueue queue = impl_->device->acquire_queue(family);
    if (!queue) throw std::runtime_error("ncnn has no Vulkan compute queue.");
    impl_->device->reclaim_queue(family, queue);
    impl_->handles = {ncnn::get_gpu_instance(), info.physicalDevice(), impl_->device->vkdevice(), queue, family};
}

NcnnRuntime::~NcnnRuntime() = default;

const NcnnDeviceHandles& NcnnRuntime::handles() const noexcept { return impl_->handles; }
const std::string& NcnnRuntime::device_name() const noexcept { return impl_->name; }
bool NcnnRuntime::is_cpu() const noexcept { return impl_->cpu; }

struct NcnnEngine::Impl {
    std::shared_ptr<NcnnRuntime> runtime; // outlives everything below
    // Reused by every batch: one graph's working memory, not one per crop.
    std::unique_ptr<ncnn::VkBlobAllocator> blob_allocator;
    std::unique_ptr<ncnn::VkStagingAllocator> staging_allocator;
    std::mutex gpu_mutex;
    ncnn::Net net;
    // Recordings refer to pipelines of net and to memory of blob_allocator.
    // They hold tensors of the page, so they only live until release_scratch().
    std::vector<RecordedGraph> graphs;
    std::unique_ptr<CopyCommands> copies;
    std::vector<std::byte> verified_bin; // kept alive for load_model(const unsigned char*)
    std::string device_name;
    std::string param_sha;
    std::string bin_sha;
    InferenceBackend backend{InferenceBackend::cpu};
    bool logits{};
};

NcnnEngine::NcnnEngine(const std::filesystem::path& param_path,
                       const std::filesystem::path& bin_path,
                       const NcEngineOptions& options)
    : impl_(std::make_unique<Impl>()) {
    auto param_file = model_file(param_path, kMaxParamBytes);
    auto bin_file = model_file(bin_path, kMaxBinBytes);

    impl_->param_sha = hex_digest(param_file.digest);
    impl_->bin_sha = hex_digest(bin_file.digest);
    if (!options.expected_param_sha256.empty() && impl_->param_sha != options.expected_param_sha256) {
        throw ModelVerificationError("Verified ncnn param digest mismatch.");
    }
    if (!options.expected_bin_sha256.empty() && impl_->bin_sha != options.expected_bin_sha256) {
        throw ModelVerificationError("Verified ncnn weights digest mismatch.");
    }
    if (options.expected_param_bytes != 0 && param_file.bytes.size() != options.expected_param_bytes) {
        throw ModelVerificationError("Verified ncnn param size mismatch.");
    }
    if (options.expected_bin_bytes != 0 && bin_file.bytes.size() != options.expected_bin_bytes) {
        throw ModelVerificationError("Verified ncnn weights size mismatch.");
    }

    impl_->backend = options.backend;
    impl_->net.opt.num_threads = std::max(1, options.cpu_threads);
    impl_->net.opt.use_fp16_arithmetic = false;
    impl_->net.opt.use_bf16_storage = false;

    if (options.backend == InferenceBackend::vulkan_gpu || options.backend == InferenceBackend::vulkan_cpu) {
        impl_->runtime = options.runtime ? options.runtime : make_runtime(options.backend);
        if (impl_->runtime->is_cpu() != (options.backend == InferenceBackend::vulkan_cpu)) {
            throw std::runtime_error("No matching Vulkan device available for ncnn inference.");
        }
        const ncnn::VulkanDevice* device = impl_->runtime->impl_->device.get();
        impl_->net.opt.use_vulkan_compute = true;
        const bool use_fp16 = options.fp16 && (options.backend == InferenceBackend::vulkan_gpu);
        impl_->net.opt.use_fp16_packed = use_fp16;
        impl_->net.opt.use_fp16_storage = use_fp16;
        impl_->net.set_vulkan_device(device);
        impl_->device_name = impl_->runtime->device_name();
        impl_->blob_allocator = std::make_unique<ncnn::VkBlobAllocator>(device);
        impl_->staging_allocator = std::make_unique<ncnn::VkStagingAllocator>(device);
        impl_->copies = std::make_unique<CopyCommands>(device);
    } else {
        impl_->net.opt.use_vulkan_compute = false;
        impl_->net.opt.use_fp16_packed = false;
        impl_->net.opt.use_fp16_storage = false;
        impl_->device_name = "ncnn-cpu";
    }

    // Null-terminate the verified param text in memory.
    std::string param_text(reinterpret_cast<const char*>(param_file.bytes.data()), param_file.bytes.size());
    constexpr std::uint32_t nvidia = 0x10de;
    if (impl_->runtime && impl_->runtime->impl_->device->info.vendor_id() == nvidia) expand_attention(param_text);
    if (impl_->runtime && replace_cpu_squeeze(param_text) &&
        impl_->net.register_custom_layer(kSqueezeHeightType, create_squeeze_height) != 0) {
        throw std::runtime_error("Failed to register the Vulkan squeeze layer.");
    }
    impl_->logits = impl_->runtime && drop_final_softmax(param_text);
    if (impl_->logits && impl_->net.register_custom_layer(kLogitsType, create_logits) != 0) {
        throw std::runtime_error("Failed to register the Vulkan logits layer.");
    }
    if (impl_->net.load_param_mem(param_text.c_str()) != 0) {
        throw ModelVerificationError("Failed to parse verified ncnn param graph.");
    }

    impl_->verified_bin = std::move(bin_file.bytes);
    if (impl_->verified_bin.empty()) {
        throw ModelVerificationError("Verified ncnn weight buffer is empty.");
    }
    // Load through a bounds-checked DataReader so truncated or corrupted
    // weights never read past the verified buffer. DataReader copies weights
    // into ncnn's own layer buffers, so release the temporary copy afterward.
    BoundedMemoryReader reader(reinterpret_cast<const unsigned char*>(impl_->verified_bin.data()),
                               impl_->verified_bin.size());
    const int loaded = impl_->net.load_model(reader);
    if (loaded == -100) throw std::bad_alloc{};
    if (loaded != 0 || reader.position() == 0 || reader.position() > impl_->verified_bin.size()) {
        throw ModelVerificationError("Failed to load verified ncnn model weights from memory.");
    }
    // A CPU-only layer makes ncnn download its inputs and upload its outputs.
    // Do not silently leave device memory in the accelerated path.
    if (impl_->runtime) {
        for (const auto* layer : impl_->net.layers()) {
            if (!layer || (!layer->bottoms.empty() && !layer->support_vulkan))
                throw std::runtime_error("A model layer has no Vulkan implementation.");
        }
    }
    impl_->verified_bin.clear();
    impl_->verified_bin.shrink_to_fit();
}

NcnnEngine::~NcnnEngine() = default;

void NcnnEngine::release_scratch() const {
    std::lock_guard lock(impl_->gpu_mutex);
    impl_->graphs.clear();
    if (impl_->blob_allocator) impl_->blob_allocator->clear();
    if (impl_->staging_allocator) impl_->staging_allocator->clear();
}

const std::string& NcnnEngine::device_name() const noexcept { return impl_->device_name; }
const std::string& NcnnEngine::param_sha256() const noexcept { return impl_->param_sha; }
const std::string& NcnnEngine::bin_sha256() const noexcept { return impl_->bin_sha; }
InferenceBackend NcnnEngine::active_backend() const noexcept { return impl_->backend; }
bool NcnnEngine::returns_logits() const noexcept { return impl_->logits; }

DetectorOutput NcnnEngine::run_detector(std::span<const float> nchw, int height, int width) const {
    if (height < 32 || width < 32 || height > 960 || width > 960 ||
        (height % 32) != 0 || (width % 32) != 0) {
        throw std::invalid_argument("Invalid detector input shape.");
    }
    const std::size_t plane = static_cast<std::size_t>(height) * static_cast<std::size_t>(width);
    if (nchw.size() < 3 * plane) {
        throw std::invalid_argument("Detector input tensor is smaller than 3*H*W.");
    }

    ncnn::Mat in(width, height, 3);
    for (int c = 0; c < 3; ++c) {
        std::memcpy(static_cast<float*>(in.channel(c)), nchw.data() + static_cast<std::size_t>(c) * plane,
                    plane * sizeof(float));
    }

    ncnn::Extractor ex = impl_->net.create_extractor();
    if (ex.input("in0", in) != 0) {
        throw std::runtime_error("ncnn detector input binding failed.");
    }
    ncnn::Mat out;
    if (ex.extract("out0", out) != 0) {
        throw std::runtime_error("ncnn detector inference failed.");
    }
    if (out.dims != 3 || out.c != 1 || out.h < 1 || out.w < 1) {
        throw std::runtime_error("Unexpected ncnn detector output dimensions.");
    }

    DetectorOutput result;
    result.height = out.h;
    result.width = out.w;
    result.map.resize(static_cast<std::size_t>(out.h) * static_cast<std::size_t>(out.w));
    const float* ch0 = static_cast<const float*>(out.channel(0));
    std::memcpy(result.map.data(), ch0, result.map.size() * sizeof(float));
    return result;
}

RecognizerOutput NcnnEngine::run_recognizer(std::span<const float> nchw, int width) const {
    if (width < 32 || width > 1024 || (width % 8) != 0) {
        throw std::invalid_argument("Invalid recognizer input width.");
    }
    if (impl_->runtime && (width % 64) != 0) {
        throw std::invalid_argument("Vulkan recognizer input width must be a multiple of 64.");
    }
    const std::size_t plane = 48u * static_cast<std::size_t>(width);
    if (nchw.size() < 3 * plane) {
        throw std::invalid_argument("Recognizer input tensor is smaller than 3*48*W.");
    }

    ncnn::Mat in(width, 48, 3);
    for (int c = 0; c < 3; ++c) {
        std::memcpy(static_cast<float*>(in.channel(c)), nchw.data() + static_cast<std::size_t>(c) * plane,
                    plane * sizeof(float));
    }

    ncnn::Extractor ex = impl_->net.create_extractor();
    if (ex.input("in0", in) != 0) {
        throw std::runtime_error("ncnn recognizer input binding failed.");
    }
    ncnn::Mat out;
    if (ex.extract("out0", out) != 0) {
        throw std::runtime_error("ncnn recognizer inference failed.");
    }
    if (out.dims != 2 || out.h < 1 || out.w < 1) {
        throw std::runtime_error("Unexpected ncnn recognizer output dimensions.");
    }

    RecognizerOutput result;
    result.steps = out.h;
    result.classes = out.w;
    result.probs.resize(static_cast<std::size_t>(out.h) * static_cast<std::size_t>(out.w));
    for (int y = 0; y < out.h; ++y) {
        const float* row = out.row(y);
        std::memcpy(result.probs.data() + static_cast<std::size_t>(y) * static_cast<std::size_t>(out.w),
                    row, static_cast<std::size_t>(out.w) * sizeof(float));
    }
    return result;
}

void NcnnEngine::run_detector_gpu(std::span<const GpuInput> inputs, const GpuOutputSink& output) const {
    for (const auto& in : inputs) {
        if (in.height < 32 || in.width < 32 || in.height > 960 || in.width > 960 ||
            (in.height % 32) != 0 || (in.width % 32) != 0) {
            throw std::invalid_argument("Invalid detector input shape.");
        }
    }
    run_gpu(inputs, output, 3, "detector");
}

void NcnnEngine::run_recognizer_gpu(std::span<const GpuInput> inputs, const GpuOutputSink& output) const {
    for (const auto& in : inputs) {
        if (in.height != 48 || in.width < 64 || in.width > 1024 || (in.width % 64) != 0) {
            throw std::invalid_argument("Invalid recognizer input shape.");
        }
    }
    run_gpu(inputs, output, 2, "recognizer");
}

void NcnnEngine::run_gpu(std::span<const GpuInput> inputs, const GpuOutputSink& output,
                         int output_dims, const char* model) const {
    if (!impl_->runtime) throw std::logic_error("GPU tensors need a Vulkan ncnn backend.");
    const auto fail = [&](const char* what) {
        throw std::runtime_error(std::string("ncnn ") + model + ' ' + what);
    };
    std::lock_guard lock(impl_->gpu_mutex);
    const ncnn::VulkanDevice* device = impl_->runtime->impl_->device.get();
    // Loading the graph has already dropped whatever this device lacks.
    ncnn::Option opt = impl_->net.opt;
    opt.blob_vkallocator = impl_->blob_allocator.get();
    opt.workspace_vkallocator = impl_->blob_allocator.get();
    opt.staging_vkallocator = impl_->staging_allocator.get();
    const bool half = opt.use_fp16_storage || opt.use_fp16_packed;
    constexpr int cast_fp32 = 1, cast_fp16 = 2;

    // Records the graph from an FP32 input to an FP32 output, which target()
    // allocates once the output shape is known.
    const auto record = [&](ncnn::VkCompute& cmd, const ncnn::VkMat& input, const auto& target) {
        ncnn::VkMat blob = input;
        if (half) {
            // Same precision step as ncnn's own upload path.
            blob.release();
            device->convert_packing(input, blob, 1, cast_fp16, cmd, opt);
            if (blob.empty()) fail("input conversion failed.");
        }
        ncnn::Extractor ex = impl_->net.create_extractor();
        ex.set_blob_vkallocator(opt.blob_vkallocator);
        ex.set_workspace_vkallocator(opt.workspace_vkallocator);
        ex.set_staging_vkallocator(opt.staging_vkallocator);
        const int bound = ex.input("in0", blob);
        if (bound == -100) throw std::bad_alloc{};
        if (bound != 0) fail("input binding failed.");
        blob.release(); // the graph frees it after its first layer
        ncnn::VkMat out;
        const int status = ex.extract("out0", out, cmd);
        if (status == -100) throw std::bad_alloc{};
        if (status != 0 || out.empty()) fail("inference failed.");
        ex.clear();

        const bool planar = out.dims == 3;
        const int height = planar ? out.h : out.h * out.elempack;
        if (out.dims != output_dims || (planar && out.c * out.elempack != 1) || height < 1 || out.w < 1) {
            fail("returned unexpected output dimensions.");
        }
        ncnn::Option to_target = opt;
        const auto allocator = target(height, out.w);
        to_target.blob_vkallocator = &*allocator;
        ncnn::VkMat unpacked;
        device->convert_packing(out, unpacked, 1, cast_fp32, cmd, to_target);
        if (unpacked.empty()) fail("output tensor range is too small.");
        return unpacked;
    };
    const auto borrowed = [](const GpuTensor& tensor, std::size_t bytes) {
        if (tensor.buffer == 0 || tensor.bytes < bytes) throw std::runtime_error("Vulkan tensor range is too small.");
        return CopyCommands::Range{reinterpret_cast<VkBuffer>(tensor.buffer), tensor.offset};
    };
    const auto owned = [](const ncnn::VkMat& mat) {
        return CopyCommands::Range{mat.buffer(), mat.buffer_offset()};
    };

    auto& copies = *impl_->copies;
    (void)copies.wait(); // drops what a failed call left queued
    for (std::size_t first = 0; first < inputs.size();) {
        const int height = inputs[first].height, width = inputs[first].width;
        std::size_t end = first + 1;
        while (end < inputs.size() && inputs[end].height == height && inputs[end].width == width) ++end;
        const std::size_t in_bytes = sizeof(float) * 3 * static_cast<std::size_t>(height) * static_cast<std::size_t>(width);

        auto graph = std::find_if(impl_->graphs.begin(), impl_->graphs.end(),
                                  [&](const RecordedGraph& g) { return g.height == height && g.width == width; });
        bool ran = false; // the graph's output holds the result of inputs[first]
        if (graph == impl_->graphs.end()) {
            RecordedGraph added{height, width};
            added.input.create(width, height, 3, 4u, 1, impl_->blob_allocator.get());
            if (added.input.empty()) throw std::bad_alloc{};
            // The first run is ncnn's own submission. Copy before recording,
            // because ncnn may already submit part of a long graph then.
            copies.copy({{borrowed(inputs[first].tensor, in_bytes), owned(added.input), in_bytes}});
            copies.submit();
            try {
                const Recording recording;
                added.owner = std::make_unique<ncnn::VkCompute>(device);
                added.output = record(*added.owner, added.input, [&](int h, int w) {
                    added.out_height = h;
                    added.out_width = w;
                    return impl_->blob_allocator.get();
                });
                if (added.owner->submit_and_wait() != 0) fail("GPU submission failed.");
                added.commands = recording.commands();
            } catch (...) {
                (void)copies.wait();
                throw;
            }
            if (!copies.wait()) fail("GPU submission failed.");
            impl_->graphs.push_back(std::move(added));
            graph = impl_->graphs.end() - 1;
            ran = true;
        }

        const std::size_t out_bytes =
            sizeof(float) * static_cast<std::size_t>(graph->out_height) * static_cast<std::size_t>(graph->out_width);
        const auto result = [&](std::size_t i) {
            const auto to = borrowed(output(i, graph->out_height, graph->out_width), out_bytes);
            return CopyCommands::Copy{owned(graph->output), to, out_bytes};
        };
        const auto source = [&](std::size_t i) {
            return CopyCommands::Copy{borrowed(inputs[i].tensor, in_bytes), owned(graph->input), in_bytes};
        };
        if (graph->commands) {
            if (!ran) {
                copies.copy({source(first)});
                copies.add(graph->commands);
            }
            for (std::size_t i = first + 1; i < end; ++i) {
                copies.copy({result(i - 1), source(i)});
                copies.add(graph->commands);
            }
            copies.copy({result(end - 1)});
            copies.submit();
            if (!copies.wait()) fail("GPU submission failed.");
        } else {
            if (ran) {
                copies.copy({result(first)});
                copies.submit();
                if (!copies.wait()) fail("GPU submission failed.");
            }
            // Each graph frees its working memory as it is recorded, so the
            // next one reuses it. The barrier on every borrowed input orders
            // the graphs.
            const std::size_t rest = first + (ran ? 1 : 0);
            if (rest < end) {
                ncnn::VkCompute cmd(device);
                for (std::size_t i = rest; i < end; ++i) {
                    BorrowedRange range(device, inputs[i].tensor);
                    const ncnn::VkMat input(width, height, 3, 4u, 1, &range);
                    if (input.empty()) fail("input tensor range is invalid.");
                    std::optional<BorrowedRange> target;
                    (void)record(cmd, input, [&](int h, int w) { target.emplace(device, output(i, h, w)); return &*target; });
                }
                if (cmd.submit_and_wait() != 0) fail("GPU submission failed.");
            }
        }
        first = end;
    }
}

} // namespace okuread::vulkan
