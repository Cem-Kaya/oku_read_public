#pragma once
// Headless Vulkan compute runtime for OkuRead on Windows and Linux (Omarchy / WSL).
// Creates a compute-only VkInstance with no surface or window-system
// extensions, so it can never open or touch a desktop session. Can also wrap a
// borrowed VkDevice (e.g. owned by ncnn) so compute kernels and inference share
// device memory without CPU round trips.
#include <vulkan/vulkan.h>
#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace okuread::vulkan {

enum class DevicePreference {
    prefer_gpu, // discrete -> integrated -> virtual -> cpu
    gpu_only,   // discrete or integrated only (throws NoDeviceError if only CPU exists)
    cpu_only,   // CPU software rasterizer (e.g. Lavapipe) only
    capture_gpu, // gpu_only that can also import D3D11 textures (Windows screen capture)
};

struct NoDeviceError : std::runtime_error {
    using std::runtime_error::runtime_error;
};

struct DeviceInfo {
    std::string name;
    std::uint32_t api_version{};
    std::uint32_t driver_version{};
    std::uint32_t vendor_id{};
    std::uint32_t device_id{};
    VkPhysicalDeviceType device_type{VK_PHYSICAL_DEVICE_TYPE_OTHER};
    std::uint32_t subgroup_size{};
    bool shader_float64{};
    bool shader_int64{};
    bool buffer_int64_atomics{};
    bool subgroup_size_control{};
    bool external_memory_dma_buf{};
    bool d3d11_texture_import{};  // BGRA8 D3D11 textures with a keyed mutex
    std::uint64_t adapter_luid{}; // Windows adapter LUID bits, 0 when unknown
    bool ocr_limits{};
};

struct BorrowedDevice { // not owned; must outlive the Context
    VkInstance instance{};
    VkPhysicalDevice physical{};
    VkDevice device{};
    VkQueue queue{};
    std::uint32_t queue_family{};
};

struct ContextOptions {
    DevicePreference preference{DevicePreference::prefer_gpu};
    std::string name_filter; // optional case-insensitive substring match on deviceName
    BorrowedDevice borrowed{}; // active when borrowed.device != VK_NULL_HANDLE

};

class Context;

class Buffer {
public:
    Buffer() = default;
    ~Buffer();
    Buffer(Buffer&& other) noexcept;
    Buffer& operator=(Buffer&& other) noexcept;
    Buffer(const Buffer&) = delete;
    Buffer& operator=(const Buffer&) = delete;

    [[nodiscard]] VkBuffer handle() const noexcept { return buffer_; }
    [[nodiscard]] VkDeviceMemory memory() const noexcept { return memory_; }
    [[nodiscard]] VkDeviceSize size() const noexcept { return size_; }
    [[nodiscard]] bool valid() const noexcept { return buffer_ != VK_NULL_HANDLE; }
    [[nodiscard]] const Context* owner() const noexcept { return ctx_; }

    void upload(const void* data, std::size_t bytes, VkDeviceSize offset = 0) const;
    void download(void* data, std::size_t bytes, VkDeviceSize offset = 0) const;

private:
    friend class Context;
    Buffer(const Context* ctx, VkBuffer buffer, VkDeviceMemory memory, VkDeviceSize size, bool host_visible) noexcept
        : ctx_(ctx), buffer_(buffer), memory_(memory), size_(size), host_visible_(host_visible) {}
    void reset() noexcept;

    const Context* ctx_{};
    VkBuffer buffer_{VK_NULL_HANDLE};
    VkDeviceMemory memory_{VK_NULL_HANDLE};
    VkDeviceSize size_{};
    bool host_visible_{};
};

class ComputePipeline {
public:
    ComputePipeline() = default;
    ~ComputePipeline();
    ComputePipeline(ComputePipeline&& other) noexcept;
    ComputePipeline& operator=(ComputePipeline&& other) noexcept;
    ComputePipeline(const ComputePipeline&) = delete;
    ComputePipeline& operator=(const ComputePipeline&) = delete;

    [[nodiscard]] VkPipeline pipeline() const noexcept { return pipeline_; }
    [[nodiscard]] VkPipelineLayout layout() const noexcept { return layout_; }
    [[nodiscard]] VkDescriptorSetLayout descriptor_layout() const noexcept { return descriptor_layout_; }
    [[nodiscard]] std::uint32_t push_constant_size() const noexcept { return push_constant_size_; }

private:
    friend class Context;
    ComputePipeline(VkDevice device, VkDescriptorSetLayout dsl, VkPipelineLayout layout, VkPipeline pipeline,
                    std::uint32_t push_constant_size) noexcept
        : device_(device), descriptor_layout_(dsl), layout_(layout), pipeline_(pipeline),
          push_constant_size_(push_constant_size) {}
    void reset() noexcept;

    VkDevice device_{VK_NULL_HANDLE};
    VkDescriptorSetLayout descriptor_layout_{VK_NULL_HANDLE};
    VkPipelineLayout layout_{VK_NULL_HANDLE};
    VkPipeline pipeline_{VK_NULL_HANDLE};
    std::uint32_t push_constant_size_{};
};

class Context {
public:
    explicit Context(const ContextOptions& options = {});
    ~Context();
    Context(const Context&) = delete;
    Context& operator=(const Context&) = delete;

    [[nodiscard]] static std::vector<DeviceInfo> enumerate_devices();

    // Same preference/name ranking as the constructor, over the
    // given physical device handles. Throws NoDeviceError when nothing matches.
    [[nodiscard]] static VkPhysicalDevice select_physical_device(
        VkInstance instance,
        std::span<const VkPhysicalDevice> candidates,
        const ContextOptions& options);

    [[nodiscard]] const DeviceInfo& device_info() const noexcept { return info_; }
    [[nodiscard]] VkInstance instance() const noexcept { return instance_; }
    [[nodiscard]] VkPhysicalDevice physical_device() const noexcept { return physical_; }
    [[nodiscard]] VkDevice device() const noexcept { return device_; }
    [[nodiscard]] VkQueue compute_queue() const noexcept { return queue_; }
    [[nodiscard]] std::uint32_t compute_queue_family() const noexcept { return queue_family_; }
    [[nodiscard]] bool is_borrowed() const noexcept { return borrowed_; }

    [[nodiscard]] Buffer create_storage_buffer(VkDeviceSize bytes, bool host_visible = false) const;
    [[nodiscard]] Buffer create_staging_buffer(VkDeviceSize bytes) const;
    [[nodiscard]] ComputePipeline create_compute_pipeline(std::span<const std::uint32_t> spirv,
                                                          std::span<const VkDescriptorSetLayoutBinding> bindings,
                                                          std::uint32_t push_constant_bytes = 0) const;

    void copy_buffer(VkBuffer src, VkBuffer dst, VkDeviceSize bytes,
                     VkDeviceSize src_offset = 0, VkDeviceSize dst_offset = 0) const;
    void fill_buffer(const Buffer& buffer, std::uint32_t value,
                     VkDeviceSize offset = 0, VkDeviceSize bytes = VK_WHOLE_SIZE) const;

    struct DispatchStep {
        const ComputePipeline* pipeline{};
        std::vector<const Buffer*> storage_buffers;
        std::vector<std::uint8_t> push_constants;
        std::uint32_t groups_x{1};
        std::uint32_t groups_y{1};
        std::uint32_t groups_z{1};
        const Buffer* zero_fill_before{}; // optional buffer zeroed via vkCmdFillBuffer before this step
    };

    // Records one command buffer, submits it with an optional VkSubmitInfo
    // pNext chain and waits until the GPU has finished it.
    void submit_and_wait(const std::function<void(VkCommandBuffer)>& record,
                         const void* submit_next = nullptr) const;

    // Optionally gather equal-sized, device-local status records into one
    // host-visible buffer before signaling this submission's fence.
    void dispatch_batch_and_wait(std::span<const DispatchStep> steps,
                                 std::span<const Buffer> records = {},
                                 const Buffer* readback = nullptr) const;

    void dispatch_and_wait(const ComputePipeline& pipeline,
                           std::span<const Buffer* const> storage_buffers,
                           const void* push_constants,
                           std::uint32_t push_constant_bytes,
                           std::uint32_t groups_x,
                           std::uint32_t groups_y = 1,
                           std::uint32_t groups_z = 1) const;

private:
    friend class Buffer;
    [[nodiscard]] std::uint32_t find_memory_type(std::uint32_t type_bits, VkMemoryPropertyFlags required) const;
    void destroy() noexcept;

    VkInstance instance_{VK_NULL_HANDLE};
    VkPhysicalDevice physical_{VK_NULL_HANDLE};
    VkDevice device_{VK_NULL_HANDLE};
    VkQueue queue_{VK_NULL_HANDLE};
    VkCommandPool command_pool_{VK_NULL_HANDLE};
    // The context has one externally synchronized queue. Reuse command
    // storage only after dispatch_batch_and_wait has drained its fence.
    struct DispatchCache {
        VkCommandBuffer command{};
        VkFence fence{};
        VkDescriptorPool pool{};
        std::uint32_t sets{}, descriptors{};
    };
    mutable DispatchCache dispatch_;
    void clear_dispatch() const noexcept;
    std::uint32_t queue_family_{};
    DeviceInfo info_{};
    bool borrowed_{false};
};

} // namespace okuread::vulkan
