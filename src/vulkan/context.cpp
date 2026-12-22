#include "context.hpp"
#include <algorithm>
#include <cctype>
#include <cstring>
#include <format>
#include <stdexcept>
#include <utility>

namespace okuread::vulkan {
namespace {

void check_vk(VkResult result, const char* operation) {
    if (result != VK_SUCCESS) {
        throw std::runtime_error(std::format("Vulkan {} failed (VkResult={}).", operation, static_cast<int>(result)));
    }
}

bool contains_icase(std::string_view haystack, std::string_view needle) {
    if (needle.empty()) return true;
    auto lower = [](unsigned char c) { return static_cast<char>(std::tolower(c)); };
    auto it = std::search(haystack.begin(), haystack.end(), needle.begin(), needle.end(),
                          [&](char a, char b) { return lower(static_cast<unsigned char>(a)) == lower(static_cast<unsigned char>(b)); });
    return it != haystack.end();
}

VkInstance create_headless_instance() {
    VkApplicationInfo app{};
    app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    app.pApplicationName = "OkuRead";
    app.applicationVersion = VK_MAKE_VERSION(0, 2, 34);
    app.pEngineName = "OkuRead";
    app.engineVersion = VK_MAKE_VERSION(0, 2, 34);
    app.apiVersion = VK_API_VERSION_1_2;

    VkInstanceCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    info.pApplicationInfo = &app;
    // Deliberately zero surface/WSI extensions: pure headless compute.
    VkInstance instance = VK_NULL_HANDLE;
    const VkResult result = vkCreateInstance(&info, nullptr, &instance);
    if (result == VK_ERROR_INCOMPATIBLE_DRIVER) {
        app.apiVersion = VK_API_VERSION_1_1;
        check_vk(vkCreateInstance(&info, nullptr, &instance), "vkCreateInstance(1.1)");
        return instance;
    }
    check_vk(result, "vkCreateInstance");
    return instance;
}

bool has_extension(const std::vector<VkExtensionProperties>& extensions, std::string_view name) {
    return std::any_of(extensions.begin(), extensions.end(),
                       [&](const VkExtensionProperties& ext) { return std::string_view(ext.extensionName) == name; });
}

DeviceInfo query_device_info(VkPhysicalDevice physical) {
    VkPhysicalDeviceProperties props{};
    vkGetPhysicalDeviceProperties(physical, &props);

    VkPhysicalDeviceFeatures features{};
    vkGetPhysicalDeviceFeatures(physical, &features);

    std::uint32_t ext_count = 0;
    vkEnumerateDeviceExtensionProperties(physical, nullptr, &ext_count, nullptr);
    std::vector<VkExtensionProperties> extensions(ext_count);
    if (ext_count > 0) {
        vkEnumerateDeviceExtensionProperties(physical, nullptr, &ext_count, extensions.data());
    }

    DeviceInfo info{};
    info.name = props.deviceName;
    info.api_version = props.apiVersion;
    info.driver_version = props.driverVersion;
    info.vendor_id = props.vendorID;
    info.device_id = props.deviceID;
    info.device_type = props.deviceType;
    info.shader_float64 = features.shaderFloat64 != VK_FALSE;
    info.shader_int64 = features.shaderInt64 != VK_FALSE;
    info.subgroup_size_control = has_extension(extensions, VK_EXT_SUBGROUP_SIZE_CONTROL_EXTENSION_NAME);
    info.external_memory_dma_buf = has_extension(extensions, VK_EXT_EXTERNAL_MEMORY_DMA_BUF_EXTENSION_NAME);

    if (props.apiVersion >= VK_API_VERSION_1_1) {
        VkPhysicalDeviceSubgroupProperties subgroup{};
        subgroup.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES;
        VkPhysicalDeviceProperties2 props2{};
        props2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
        props2.pNext = &subgroup;
        vkGetPhysicalDeviceProperties2(physical, &props2);
        info.subgroup_size = subgroup.subgroupSize;

        if (has_extension(extensions, VK_KHR_SHADER_ATOMIC_INT64_EXTENSION_NAME) ||
            props.apiVersion >= VK_API_VERSION_1_2) {
            VkPhysicalDeviceShaderAtomicInt64Features atomics{};
            atomics.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_ATOMIC_INT64_FEATURES;
            VkPhysicalDeviceFeatures2 features2{};
            features2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
            features2.pNext = &atomics;
            vkGetPhysicalDeviceFeatures2(physical, &features2);
            info.buffer_int64_atomics = atomics.shaderBufferInt64Atomics != VK_FALSE;
        }
    }
    return info;
}

int preference_rank(VkPhysicalDeviceType type) {
    switch (type) {
    case VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU: return 0;
    case VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU: return 1;
    case VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU: return 2;
    case VK_PHYSICAL_DEVICE_TYPE_CPU: return 3;
    default: return 4;
    }
}

bool matches_preference(VkPhysicalDeviceType type, DevicePreference preference) {
    switch (preference) {
    case DevicePreference::prefer_gpu:
        return true;
    case DevicePreference::gpu_only:
        return type == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU ||
               type == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU;
    case DevicePreference::cpu_only:
        return type == VK_PHYSICAL_DEVICE_TYPE_CPU;
    }
    return false;
}

std::uint32_t find_compute_queue_family(VkPhysicalDevice physical) {
    std::uint32_t count = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, nullptr);
    std::vector<VkQueueFamilyProperties> families(count);
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, families.data());
    for (std::uint32_t i = 0; i < count; ++i) {
        if ((families[i].queueFlags & VK_QUEUE_COMPUTE_BIT) != 0 && families[i].queueCount > 0) {
            return i;
        }
    }
    return UINT32_MAX;
}

} // namespace

Buffer::~Buffer() { reset(); }

Buffer::Buffer(Buffer&& other) noexcept
    : ctx_(std::exchange(other.ctx_, nullptr)),
      buffer_(std::exchange(other.buffer_, VK_NULL_HANDLE)),
      memory_(std::exchange(other.memory_, VK_NULL_HANDLE)),
      size_(std::exchange(other.size_, 0)),
      host_visible_(std::exchange(other.host_visible_, false)) {}

Buffer& Buffer::operator=(Buffer&& other) noexcept {
    if (this != &other) {
        reset();
        ctx_ = std::exchange(other.ctx_, nullptr);
        buffer_ = std::exchange(other.buffer_, VK_NULL_HANDLE);
        memory_ = std::exchange(other.memory_, VK_NULL_HANDLE);
        size_ = std::exchange(other.size_, 0);
        host_visible_ = std::exchange(other.host_visible_, false);
    }
    return *this;
}

void Buffer::reset() noexcept {
    if (ctx_ && ctx_->device() != VK_NULL_HANDLE) {
        if (buffer_ != VK_NULL_HANDLE) vkDestroyBuffer(ctx_->device(), buffer_, nullptr);
        if (memory_ != VK_NULL_HANDLE) vkFreeMemory(ctx_->device(), memory_, nullptr);
    }
    ctx_ = nullptr;
    buffer_ = VK_NULL_HANDLE;
    memory_ = VK_NULL_HANDLE;
    size_ = 0;
    host_visible_ = false;
}

void Buffer::upload(const void* data, std::size_t bytes, VkDeviceSize offset) const {
    if (bytes == 0) return;
    if (!valid() || !data || offset > size_ || bytes > size_ - offset) {
        throw std::invalid_argument("Vulkan buffer upload exceeds buffer bounds.");
    }
    if (host_visible_) {
        void* mapped = nullptr;
        check_vk(vkMapMemory(ctx_->device(), memory_, offset, bytes, 0, &mapped), "vkMapMemory(upload)");
        std::memcpy(mapped, data, bytes);
        vkUnmapMemory(ctx_->device(), memory_);
        return;
    }
    Buffer staging = ctx_->create_staging_buffer(bytes);
    staging.upload(data, bytes, 0);
    ctx_->copy_buffer(staging.handle(), buffer_, bytes, 0, offset);
}

void Buffer::download(void* data, std::size_t bytes, VkDeviceSize offset) const {
    if (bytes == 0) return;
    if (!valid() || !data || offset > size_ || bytes > size_ - offset) {
        throw std::invalid_argument("Vulkan buffer download exceeds buffer bounds.");
    }
    if (host_visible_) {
        void* mapped = nullptr;
        check_vk(vkMapMemory(ctx_->device(), memory_, offset, bytes, 0, &mapped), "vkMapMemory(download)");
        std::memcpy(data, mapped, bytes);
        vkUnmapMemory(ctx_->device(), memory_);
        return;
    }
    Buffer staging = ctx_->create_staging_buffer(bytes);
    ctx_->copy_buffer(buffer_, staging.handle(), bytes, offset, 0);
    staging.download(data, bytes, 0);
}

ComputePipeline::~ComputePipeline() { reset(); }

ComputePipeline::ComputePipeline(ComputePipeline&& other) noexcept
    : device_(std::exchange(other.device_, VK_NULL_HANDLE)),
      descriptor_layout_(std::exchange(other.descriptor_layout_, VK_NULL_HANDLE)),
      layout_(std::exchange(other.layout_, VK_NULL_HANDLE)),
      pipeline_(std::exchange(other.pipeline_, VK_NULL_HANDLE)),
      push_constant_size_(std::exchange(other.push_constant_size_, 0)) {}

ComputePipeline& ComputePipeline::operator=(ComputePipeline&& other) noexcept {
    if (this != &other) {
        reset();
        device_ = std::exchange(other.device_, VK_NULL_HANDLE);
        descriptor_layout_ = std::exchange(other.descriptor_layout_, VK_NULL_HANDLE);
        layout_ = std::exchange(other.layout_, VK_NULL_HANDLE);
        pipeline_ = std::exchange(other.pipeline_, VK_NULL_HANDLE);
        push_constant_size_ = std::exchange(other.push_constant_size_, 0);
    }
    return *this;
}

void ComputePipeline::reset() noexcept {
    if (device_ != VK_NULL_HANDLE) {
        if (pipeline_ != VK_NULL_HANDLE) vkDestroyPipeline(device_, pipeline_, nullptr);
        if (layout_ != VK_NULL_HANDLE) vkDestroyPipelineLayout(device_, layout_, nullptr);
        if (descriptor_layout_ != VK_NULL_HANDLE) vkDestroyDescriptorSetLayout(device_, descriptor_layout_, nullptr);
    }
    device_ = VK_NULL_HANDLE;
    descriptor_layout_ = VK_NULL_HANDLE;
    layout_ = VK_NULL_HANDLE;
    pipeline_ = VK_NULL_HANDLE;
    push_constant_size_ = 0;
}

std::vector<DeviceInfo> Context::enumerate_devices() {
    VkInstance instance = create_headless_instance();
    std::vector<DeviceInfo> result;
    try {
        std::uint32_t count = 0;
        const VkResult r = vkEnumeratePhysicalDevices(instance, &count, nullptr);
        if (r == VK_SUCCESS && count > 0) {
            std::vector<VkPhysicalDevice> devices(count);
            check_vk(vkEnumeratePhysicalDevices(instance, &count, devices.data()), "vkEnumeratePhysicalDevices");
            result.reserve(count);
            for (VkPhysicalDevice dev : devices) {
                if (find_compute_queue_family(dev) != UINT32_MAX) {
                    result.push_back(query_device_info(dev));
                }
            }
        }
    } catch (...) {
        vkDestroyInstance(instance, nullptr);
        throw;
    }
    vkDestroyInstance(instance, nullptr);
    return result;
}

Context::Context(const ContextOptions& options) {
    try {
        instance_ = create_headless_instance();

        std::uint32_t count = 0;
        const VkResult enum_res = vkEnumeratePhysicalDevices(instance_, &count, nullptr);
        if (enum_res != VK_SUCCESS || count == 0) {
            throw NoDeviceError("No Vulkan physical devices available.");
        }
        std::vector<VkPhysicalDevice> devices(count);
        check_vk(vkEnumeratePhysicalDevices(instance_, &count, devices.data()), "vkEnumeratePhysicalDevices");

        int best_rank = 100;
        for (VkPhysicalDevice candidate : devices) {
            const std::uint32_t qf = find_compute_queue_family(candidate);
            if (qf == UINT32_MAX) continue;
            DeviceInfo candidate_info = query_device_info(candidate);
            if (!matches_preference(candidate_info.device_type, options.preference)) continue;
            if (!contains_icase(candidate_info.name, options.name_filter)) continue;
            const int rank = preference_rank(candidate_info.device_type);
            if (rank < best_rank) {
                best_rank = rank;
                physical_ = candidate;
                queue_family_ = qf;
                info_ = std::move(candidate_info);
            }
        }
        if (physical_ == VK_NULL_HANDLE) {
            throw NoDeviceError("No matching Vulkan compute device available.");
        }

        const float priority = 1.0f;
        VkDeviceQueueCreateInfo queue_info{};
        queue_info.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
        queue_info.queueFamilyIndex = queue_family_;
        queue_info.queueCount = 1;
        queue_info.pQueuePriorities = &priority;

        VkPhysicalDeviceFeatures enabled_features{};
        if (info_.shader_float64) {
            enabled_features.shaderFloat64 = VK_TRUE;
        }
        if (info_.shader_int64) {
            enabled_features.shaderInt64 = VK_TRUE;
        }

        VkDeviceCreateInfo dev_info{};
        dev_info.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
        dev_info.queueCreateInfoCount = 1;
        dev_info.pQueueCreateInfos = &queue_info;
        dev_info.pEnabledFeatures = &enabled_features;
        check_vk(vkCreateDevice(physical_, &dev_info, nullptr, &device_), "vkCreateDevice");
        vkGetDeviceQueue(device_, queue_family_, 0, &queue_);

        VkCommandPoolCreateInfo pool_info{};
        pool_info.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
        pool_info.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT | VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        pool_info.queueFamilyIndex = queue_family_;
        check_vk(vkCreateCommandPool(device_, &pool_info, nullptr, &command_pool_), "vkCreateCommandPool");
    } catch (...) {
        destroy();
        throw;
    }
}

Context::~Context() { destroy(); }

void Context::destroy() noexcept {
    if (device_ != VK_NULL_HANDLE) {
        vkDeviceWaitIdle(device_);
        if (command_pool_ != VK_NULL_HANDLE) vkDestroyCommandPool(device_, command_pool_, nullptr);
        vkDestroyDevice(device_, nullptr);
    }
    if (instance_ != VK_NULL_HANDLE) {
        vkDestroyInstance(instance_, nullptr);
    }
    command_pool_ = VK_NULL_HANDLE;
    queue_ = VK_NULL_HANDLE;
    device_ = VK_NULL_HANDLE;
    physical_ = VK_NULL_HANDLE;
    instance_ = VK_NULL_HANDLE;
}

std::uint32_t Context::find_memory_type(std::uint32_t type_bits, VkMemoryPropertyFlags required) const {
    VkPhysicalDeviceMemoryProperties mem{};
    vkGetPhysicalDeviceMemoryProperties(physical_, &mem);
    for (std::uint32_t i = 0; i < mem.memoryTypeCount; ++i) {
        if ((type_bits & (1u << i)) != 0 && (mem.memoryTypes[i].propertyFlags & required) == required) {
            return i;
        }
    }
    throw std::runtime_error("No compatible Vulkan memory type found.");
}

Buffer Context::create_storage_buffer(VkDeviceSize bytes, bool host_visible) const {
    if (bytes == 0) bytes = 4;
    VkBufferCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    info.size = bytes;
    info.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

    VkBuffer buffer = VK_NULL_HANDLE;
    check_vk(vkCreateBuffer(device_, &info, nullptr, &buffer), "vkCreateBuffer(storage)");

    VkMemoryRequirements req{};
    vkGetBufferMemoryRequirements(device_, buffer, &req);

    VkMemoryPropertyFlags flags = host_visible
        ? (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)
        : VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;

    VkDeviceMemory memory = VK_NULL_HANDLE;
    try {
        VkMemoryAllocateInfo alloc{};
        alloc.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        alloc.allocationSize = req.size;
        alloc.memoryTypeIndex = find_memory_type(req.memoryTypeBits, flags);
        check_vk(vkAllocateMemory(device_, &alloc, nullptr, &memory), "vkAllocateMemory(storage)");
        check_vk(vkBindBufferMemory(device_, buffer, memory, 0), "vkBindBufferMemory(storage)");
    } catch (...) {
        if (memory != VK_NULL_HANDLE) vkFreeMemory(device_, memory, nullptr);
        vkDestroyBuffer(device_, buffer, nullptr);
        throw;
    }
    return Buffer(this, buffer, memory, bytes, host_visible);
}

Buffer Context::create_staging_buffer(VkDeviceSize bytes) const {
    if (bytes == 0) bytes = 4;
    VkBufferCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    info.size = bytes;
    info.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

    VkBuffer buffer = VK_NULL_HANDLE;
    check_vk(vkCreateBuffer(device_, &info, nullptr, &buffer), "vkCreateBuffer(staging)");

    VkMemoryRequirements req{};
    vkGetBufferMemoryRequirements(device_, buffer, &req);

    VkDeviceMemory memory = VK_NULL_HANDLE;
    try {
        VkMemoryAllocateInfo alloc{};
        alloc.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        alloc.allocationSize = req.size;
        alloc.memoryTypeIndex = find_memory_type(
            req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        check_vk(vkAllocateMemory(device_, &alloc, nullptr, &memory), "vkAllocateMemory(staging)");
        check_vk(vkBindBufferMemory(device_, buffer, memory, 0), "vkBindBufferMemory(staging)");
    } catch (...) {
        if (memory != VK_NULL_HANDLE) vkFreeMemory(device_, memory, nullptr);
        vkDestroyBuffer(device_, buffer, nullptr);
        throw;
    }
    return Buffer(this, buffer, memory, bytes, true);
}

ComputePipeline Context::create_compute_pipeline(std::span<const std::uint32_t> spirv,
                                                 std::span<const VkDescriptorSetLayoutBinding> bindings,
                                                 std::uint32_t push_constant_bytes) const {
    if (spirv.empty()) {
        throw std::invalid_argument("SPIR-V shader module is empty.");
    }
    VkShaderModuleCreateInfo shader_info{};
    shader_info.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    shader_info.codeSize = spirv.size_bytes();
    shader_info.pCode = spirv.data();

    VkShaderModule shader = VK_NULL_HANDLE;
    check_vk(vkCreateShaderModule(device_, &shader_info, nullptr, &shader), "vkCreateShaderModule");

    VkDescriptorSetLayout dsl = VK_NULL_HANDLE;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    VkPipeline pipeline = VK_NULL_HANDLE;
    try {
        VkDescriptorSetLayoutCreateInfo dsl_info{};
        dsl_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
        dsl_info.bindingCount = static_cast<std::uint32_t>(bindings.size());
        dsl_info.pBindings = bindings.data();
        check_vk(vkCreateDescriptorSetLayout(device_, &dsl_info, nullptr, &dsl), "vkCreateDescriptorSetLayout");

        VkPushConstantRange range{};
        range.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
        range.offset = 0;
        range.size = push_constant_bytes;

        VkPipelineLayoutCreateInfo layout_info{};
        layout_info.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
        layout_info.setLayoutCount = 1;
        layout_info.pSetLayouts = &dsl;
        if (push_constant_bytes > 0) {
            layout_info.pushConstantRangeCount = 1;
            layout_info.pPushConstantRanges = &range;
        }
        check_vk(vkCreatePipelineLayout(device_, &layout_info, nullptr, &layout), "vkCreatePipelineLayout");

        VkPipelineShaderStageCreateInfo stage{};
        stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
        stage.module = shader;
        stage.pName = "main";

        VkComputePipelineCreateInfo pipe_info{};
        pipe_info.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
        pipe_info.stage = stage;
        pipe_info.layout = layout;
        check_vk(vkCreateComputePipelines(device_, VK_NULL_HANDLE, 1, &pipe_info, nullptr, &pipeline),
                 "vkCreateComputePipelines");
    } catch (...) {
        if (pipeline != VK_NULL_HANDLE) vkDestroyPipeline(device_, pipeline, nullptr);
        if (layout != VK_NULL_HANDLE) vkDestroyPipelineLayout(device_, layout, nullptr);
        if (dsl != VK_NULL_HANDLE) vkDestroyDescriptorSetLayout(device_, dsl, nullptr);
        vkDestroyShaderModule(device_, shader, nullptr);
        throw;
    }
    vkDestroyShaderModule(device_, shader, nullptr);
    return ComputePipeline(device_, dsl, layout, pipeline, push_constant_bytes);
}

void Context::copy_buffer(VkBuffer src, VkBuffer dst, VkDeviceSize bytes,
                          VkDeviceSize src_offset, VkDeviceSize dst_offset) const {
    if (bytes == 0) return;
    VkCommandBufferAllocateInfo alloc{};
    alloc.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    alloc.commandPool = command_pool_;
    alloc.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    alloc.commandBufferCount = 1;

    VkCommandBuffer cmd = VK_NULL_HANDLE;
    check_vk(vkAllocateCommandBuffers(device_, &alloc, &cmd), "vkAllocateCommandBuffers(copy)");

    VkFenceCreateInfo fence_info{};
    fence_info.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    VkFence fence = VK_NULL_HANDLE;
    try {
        check_vk(vkCreateFence(device_, &fence_info, nullptr, &fence), "vkCreateFence(copy)");

        VkCommandBufferBeginInfo begin{};
        begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        check_vk(vkBeginCommandBuffer(cmd, &begin), "vkBeginCommandBuffer(copy)");

        VkBufferCopy region{};
        region.srcOffset = src_offset;
        region.dstOffset = dst_offset;
        region.size = bytes;
        vkCmdCopyBuffer(cmd, src, dst, 1, &region);
        check_vk(vkEndCommandBuffer(cmd), "vkEndCommandBuffer(copy)");

        VkSubmitInfo submit{};
        submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        submit.commandBufferCount = 1;
        submit.pCommandBuffers = &cmd;
        check_vk(vkQueueSubmit(queue_, 1, &submit, fence), "vkQueueSubmit(copy)");
        check_vk(vkWaitForFences(device_, 1, &fence, VK_TRUE, UINT64_MAX), "vkWaitForFences(copy)");
    } catch (...) {
        if (fence != VK_NULL_HANDLE) vkDestroyFence(device_, fence, nullptr);
        vkFreeCommandBuffers(device_, command_pool_, 1, &cmd);
        throw;
    }
    vkDestroyFence(device_, fence, nullptr);
    vkFreeCommandBuffers(device_, command_pool_, 1, &cmd);
}

void Context::fill_buffer(const Buffer& buffer, std::uint32_t value,
                          VkDeviceSize offset, VkDeviceSize bytes) const {
    if (!buffer.valid()) {
        throw std::invalid_argument("Cannot fill an invalid Vulkan buffer.");
    }
    VkCommandBufferAllocateInfo alloc{};
    alloc.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    alloc.commandPool = command_pool_;
    alloc.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    alloc.commandBufferCount = 1;

    VkCommandBuffer cmd = VK_NULL_HANDLE;
    check_vk(vkAllocateCommandBuffers(device_, &alloc, &cmd), "vkAllocateCommandBuffers(fill)");

    VkFenceCreateInfo fence_info{};
    fence_info.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    VkFence fence = VK_NULL_HANDLE;
    try {
        check_vk(vkCreateFence(device_, &fence_info, nullptr, &fence), "vkCreateFence(fill)");
        VkCommandBufferBeginInfo begin{};
        begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        check_vk(vkBeginCommandBuffer(cmd, &begin), "vkBeginCommandBuffer(fill)");
        vkCmdFillBuffer(cmd, buffer.handle(), offset, bytes, value);
        VkMemoryBarrier barrier{};
        barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
        barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT,
                             VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
                             0, 1, &barrier, 0, nullptr, 0, nullptr);
        check_vk(vkEndCommandBuffer(cmd), "vkEndCommandBuffer(fill)");

        VkSubmitInfo submit{};
        submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        submit.commandBufferCount = 1;
        submit.pCommandBuffers = &cmd;
        check_vk(vkQueueSubmit(queue_, 1, &submit, fence), "vkQueueSubmit(fill)");
        check_vk(vkWaitForFences(device_, 1, &fence, VK_TRUE, UINT64_MAX), "vkWaitForFences(fill)");
    } catch (...) {
        if (fence != VK_NULL_HANDLE) vkDestroyFence(device_, fence, nullptr);
        vkFreeCommandBuffers(device_, command_pool_, 1, &cmd);
        throw;
    }
    vkDestroyFence(device_, fence, nullptr);
    vkFreeCommandBuffers(device_, command_pool_, 1, &cmd);
}

void Context::dispatch_batch_and_wait(std::span<const DispatchStep> steps) const {
    if (steps.empty()) return;

    std::uint32_t total_descriptors = 0;
    for (const auto& step : steps) {
        if (!step.pipeline) throw std::invalid_argument("Null pipeline in Vulkan dispatch batch.");
        total_descriptors += static_cast<std::uint32_t>(step.storage_buffers.size());
    }

    VkDescriptorPoolSize pool_size{};
    pool_size.type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    pool_size.descriptorCount = std::max<std::uint32_t>(1u, total_descriptors);

    VkDescriptorPoolCreateInfo pool_info{};
    pool_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    pool_info.maxSets = static_cast<std::uint32_t>(steps.size());
    pool_info.poolSizeCount = 1;
    pool_info.pPoolSizes = &pool_size;

    VkDescriptorPool desc_pool = VK_NULL_HANDLE;
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    VkFence fence = VK_NULL_HANDLE;
    try {
        check_vk(vkCreateDescriptorPool(device_, &pool_info, nullptr, &desc_pool), "vkCreateDescriptorPool(batch)");

        std::vector<VkDescriptorSet> sets(steps.size(), VK_NULL_HANDLE);
        for (std::size_t s = 0; s < steps.size(); ++s) {
            const auto& step = steps[s];
            VkDescriptorSetLayout dsl = step.pipeline->descriptor_layout();
            VkDescriptorSetAllocateInfo ds_alloc{};
            ds_alloc.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
            ds_alloc.descriptorPool = desc_pool;
            ds_alloc.descriptorSetCount = 1;
            ds_alloc.pSetLayouts = &dsl;
            check_vk(vkAllocateDescriptorSets(device_, &ds_alloc, &sets[s]), "vkAllocateDescriptorSets(batch)");

            std::vector<VkDescriptorBufferInfo> buf_infos(step.storage_buffers.size());
            std::vector<VkWriteDescriptorSet> writes(step.storage_buffers.size());
            for (std::size_t i = 0; i < step.storage_buffers.size(); ++i) {
                if (!step.storage_buffers[i] || !step.storage_buffers[i]->valid()) {
                    throw std::invalid_argument("Null or invalid Vulkan buffer binding in batch.");
                }
                buf_infos[i].buffer = step.storage_buffers[i]->handle();
                buf_infos[i].offset = 0;
                buf_infos[i].range = VK_WHOLE_SIZE;

                writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
                writes[i].dstSet = sets[s];
                writes[i].dstBinding = static_cast<std::uint32_t>(i);
                writes[i].descriptorCount = 1;
                writes[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
                writes[i].pBufferInfo = &buf_infos[i];
            }
            if (!writes.empty()) {
                vkUpdateDescriptorSets(device_, static_cast<std::uint32_t>(writes.size()), writes.data(), 0, nullptr);
            }
        }

        VkCommandBufferAllocateInfo cmd_alloc{};
        cmd_alloc.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
        cmd_alloc.commandPool = command_pool_;
        cmd_alloc.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        cmd_alloc.commandBufferCount = 1;
        check_vk(vkAllocateCommandBuffers(device_, &cmd_alloc, &cmd), "vkAllocateCommandBuffers(batch)");

        VkFenceCreateInfo fence_info{};
        fence_info.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
        check_vk(vkCreateFence(device_, &fence_info, nullptr, &fence), "vkCreateFence(batch)");

        VkCommandBufferBeginInfo begin{};
        begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        check_vk(vkBeginCommandBuffer(cmd, &begin), "vkBeginCommandBuffer(batch)");

        for (std::size_t s = 0; s < steps.size(); ++s) {
            const auto& step = steps[s];
            if (step.zero_fill_before && step.zero_fill_before->valid()) {
                vkCmdFillBuffer(cmd, step.zero_fill_before->handle(), 0, VK_WHOLE_SIZE, 0u);
                VkMemoryBarrier fb{};
                fb.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
                fb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
                fb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
                vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                                     0, 1, &fb, 0, nullptr, 0, nullptr);
            }
            if (step.groups_x == 0 || step.groups_y == 0 || step.groups_z == 0) continue;
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, step.pipeline->pipeline());
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, step.pipeline->layout(),
                                    0, 1, &sets[s], 0, nullptr);
            if (!step.push_constants.empty()) {
                vkCmdPushConstants(cmd, step.pipeline->layout(), VK_SHADER_STAGE_COMPUTE_BIT, 0,
                                   static_cast<std::uint32_t>(step.push_constants.size()),
                                   step.push_constants.data());
            }
            vkCmdDispatch(cmd, step.groups_x, step.groups_y, step.groups_z);

            VkMemoryBarrier barrier{};
            barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
            barrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
            barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT |
                                    VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_HOST_READ_BIT;
            vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                                 VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_HOST_BIT,
                                 0, 1, &barrier, 0, nullptr, 0, nullptr);
        }

        check_vk(vkEndCommandBuffer(cmd), "vkEndCommandBuffer(batch)");

        VkSubmitInfo submit{};
        submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        submit.commandBufferCount = 1;
        submit.pCommandBuffers = &cmd;
        check_vk(vkQueueSubmit(queue_, 1, &submit, fence), "vkQueueSubmit(batch)");
        check_vk(vkWaitForFences(device_, 1, &fence, VK_TRUE, UINT64_MAX), "vkWaitForFences(batch)");
    } catch (...) {
        if (fence != VK_NULL_HANDLE) vkDestroyFence(device_, fence, nullptr);
        if (cmd != VK_NULL_HANDLE) vkFreeCommandBuffers(device_, command_pool_, 1, &cmd);
        if (desc_pool != VK_NULL_HANDLE) vkDestroyDescriptorPool(device_, desc_pool, nullptr);
        throw;
    }
    vkDestroyFence(device_, fence, nullptr);
    vkFreeCommandBuffers(device_, command_pool_, 1, &cmd);
    vkDestroyDescriptorPool(device_, desc_pool, nullptr);
}

void Context::dispatch_and_wait(const ComputePipeline& pipeline,
                                std::span<const Buffer* const> storage_buffers,
                                const void* push_constants,
                                std::uint32_t push_constant_bytes,
                                std::uint32_t groups_x,
                                std::uint32_t groups_y,
                                std::uint32_t groups_z) const {
    if (groups_x == 0 || groups_y == 0 || groups_z == 0) return;
    DispatchStep step;
    step.pipeline = &pipeline;
    step.storage_buffers.assign(storage_buffers.begin(), storage_buffers.end());
    if (push_constant_bytes > 0 && push_constants != nullptr) {
        const auto* bytes = static_cast<const std::uint8_t*>(push_constants);
        step.push_constants.assign(bytes, bytes + push_constant_bytes);
    }
    step.groups_x = groups_x;
    step.groups_y = groups_y;
    step.groups_z = groups_z;
    dispatch_batch_and_wait(std::span(&step, 1));
}

} // namespace okuread::vulkan
