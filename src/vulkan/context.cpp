#include "context.hpp"
#ifdef _WIN32
#include "d3d11_interop_extensions.hpp"
#endif
#include <algorithm>
#include <cctype>
#include <cstring>
#include <cstdlib>
#include <format>
#include <optional>
#include <stdexcept>
#include <utility>

namespace okuread::vulkan {
namespace {

void check_vk(VkResult result, const char* operation) {
    if (result == VK_ERROR_OUT_OF_DEVICE_MEMORY || result == VK_ERROR_OUT_OF_HOST_MEMORY)
        throw std::bad_alloc{};
    if (result != VK_SUCCESS) {
        throw std::runtime_error(std::format("Vulkan {} failed (VkResult={}).", operation, static_cast<int>(result)));
    }
}

// Only a completed submission or a lost device permits resource teardown.
constexpr bool drained(VkResult result) noexcept {
    return result==VK_SUCCESS || result==VK_ERROR_DEVICE_LOST;
}
static_assert(drained(VK_SUCCESS) && drained(VK_ERROR_DEVICE_LOST));
static_assert(!drained(VK_TIMEOUT) && !drained(VK_NOT_READY) &&
              !drained(VK_ERROR_OUT_OF_HOST_MEMORY) && !drained(VK_ERROR_OUT_OF_DEVICE_MEMORY));

void wait_for_completion(VkDevice device, VkFence fence, const char* operation) {
    const auto status = vkWaitForFences(device, 1, &fence, VK_TRUE, 10'000'000'000ULL);
    if (status==VK_SUCCESS) return;
    if (!drained(status) && !drained(vkDeviceWaitIdle(device)) && !drained(vkGetFenceStatus(device,fence))) {
        // Even waiting for idle can fail with OOM. Terminate this isolated
        // worker without running destructors on potentially in-flight objects.
        std::_Exit(EXIT_FAILURE);
    }
    check_vk(status, operation);
}

bool contains_icase(std::string_view haystack, std::string_view needle) {
    if (needle.empty()) return true;
    auto lower = [](unsigned char c) { return static_cast<char>(std::tolower(c)); };
    auto it = std::search(haystack.begin(), haystack.end(), needle.begin(), needle.end(),
                          [&](char a, char b) {
                              return lower(static_cast<unsigned char>(a)) == lower(static_cast<unsigned char>(b));
                          });
    return it != haystack.end();
}

VkInstance create_headless_instance() {
    VkApplicationInfo app{};
    app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    app.pApplicationName = "OkuRead";
    app.applicationVersion = VK_MAKE_VERSION(0, 2, 35);
    app.pEngineName = "OkuRead";
    app.engineVersion = VK_MAKE_VERSION(0, 2, 35);
    app.apiVersion = VK_API_VERSION_1_2;

    VkInstanceCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    info.pApplicationInfo = &app;
    // Deliberately zero surface/WSI extensions: pure headless compute.
    VkInstance instance = VK_NULL_HANDLE;
    const VkResult result = vkCreateInstance(&info, nullptr, &instance);
    if (result == VK_ERROR_INCOMPATIBLE_DRIVER) {
        app.apiVersion = VK_API_VERSION_1_1;
        const auto retry = vkCreateInstance(&info, nullptr, &instance);
        if (retry == VK_ERROR_INCOMPATIBLE_DRIVER || retry == VK_ERROR_INITIALIZATION_FAILED)
            throw NoDeviceError("No Vulkan 1.1 driver available.");
        check_vk(retry, "vkCreateInstance(1.1)");
        return instance;
    }
    if (result == VK_ERROR_INITIALIZATION_FAILED) throw NoDeviceError("Vulkan driver initialization failed.");
    check_vk(result, "vkCreateInstance");
    return instance;
}

bool has_extension(const std::vector<VkExtensionProperties>& extensions, std::string_view name) {
    return std::any_of(extensions.begin(), extensions.end(),
                       [&](const VkExtensionProperties& ext) { return std::string_view(ext.extensionName) == name; });
}

template <class Fn>
Fn load_instance_fn(VkInstance instance, const char* name, Fn fallback) noexcept {
    if (instance != VK_NULL_HANDLE) {
        if (auto pfn = reinterpret_cast<Fn>(vkGetInstanceProcAddr(instance, name))) {
            return pfn;
        }
    }
    return fallback;
}

#ifdef _WIN32
// Whether a shared BGRA8 D3D11 texture can be imported and copied from.
bool imports_d3d11_textures(VkInstance instance, VkPhysicalDevice physical,
                            const std::vector<VkExtensionProperties>& extensions) {
    for (const char* name : kD3D11InteropExtensions)
        if (!has_extension(extensions, name)) return false;
    const auto get_format = load_instance_fn<PFN_vkGetPhysicalDeviceImageFormatProperties2>(
        instance, "vkGetPhysicalDeviceImageFormatProperties2", &vkGetPhysicalDeviceImageFormatProperties2);
    VkPhysicalDeviceExternalImageFormatInfo external{};
    external.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_IMAGE_FORMAT_INFO;
    external.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT;
    VkPhysicalDeviceImageFormatInfo2 format{};
    format.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2;
    format.pNext = &external;
    format.format = VK_FORMAT_B8G8R8A8_UNORM;
    format.type = VK_IMAGE_TYPE_2D;
    format.tiling = VK_IMAGE_TILING_OPTIMAL;
    format.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    VkExternalImageFormatProperties support{};
    support.sType = VK_STRUCTURE_TYPE_EXTERNAL_IMAGE_FORMAT_PROPERTIES;
    VkImageFormatProperties2 properties{};
    properties.sType = VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2;
    properties.pNext = &support;
    return get_format(physical, &format, &properties) == VK_SUCCESS &&
           (support.externalMemoryProperties.externalMemoryFeatures & VK_EXTERNAL_MEMORY_FEATURE_IMPORTABLE_BIT) != 0;
}
#endif

DeviceInfo query_device_info(VkInstance instance, VkPhysicalDevice physical) {
    VkPhysicalDeviceProperties props{};
    vkGetPhysicalDeviceProperties(physical, &props);

    VkPhysicalDeviceFeatures features{};
    vkGetPhysicalDeviceFeatures(physical, &features);

    std::uint32_t ext_count = 0;
    std::vector<VkExtensionProperties> extensions;
    if (vkEnumerateDeviceExtensionProperties(physical, nullptr, &ext_count, nullptr) == VK_SUCCESS && ext_count > 0) {
        extensions.resize(ext_count);
        if (vkEnumerateDeviceExtensionProperties(physical, nullptr, &ext_count, extensions.data()) != VK_SUCCESS) {
            extensions.clear();
        } else {
            extensions.resize(ext_count);
        }
    }

    DeviceInfo info{};
    // The detector binds five independent storage buffers. All OCR kernels
    // use at most 128 lanes and fit the Vulkan minimum compute limits.
    info.ocr_limits = props.limits.maxPerStageDescriptorStorageBuffers >= 5 &&
                      props.limits.maxDescriptorSetStorageBuffers >= 5;
    info.name = props.deviceName;
    info.api_version = props.apiVersion;
    info.driver_version = props.driverVersion;
    info.vendor_id = props.vendorID;
    info.device_id = props.deviceID;
    info.device_type = props.deviceType;
    info.shader_float64 = features.shaderFloat64 != VK_FALSE;
    info.shader_int64 = features.shaderInt64 != VK_FALSE;
#ifdef VK_EXT_SUBGROUP_SIZE_CONTROL_EXTENSION_NAME
    info.subgroup_size_control = has_extension(extensions, VK_EXT_SUBGROUP_SIZE_CONTROL_EXTENSION_NAME);
#endif
#ifdef VK_EXT_EXTERNAL_MEMORY_DMA_BUF_EXTENSION_NAME
    info.external_memory_dma_buf = has_extension(extensions, VK_EXT_EXTERNAL_MEMORY_DMA_BUF_EXTENSION_NAME);
#endif

    if (props.apiVersion >= VK_API_VERSION_1_1) {
        const auto get_props2 = load_instance_fn<PFN_vkGetPhysicalDeviceProperties2>(
            instance, "vkGetPhysicalDeviceProperties2", &vkGetPhysicalDeviceProperties2);
        const auto get_feats2 = load_instance_fn<PFN_vkGetPhysicalDeviceFeatures2>(
            instance, "vkGetPhysicalDeviceFeatures2", &vkGetPhysicalDeviceFeatures2);

        VkPhysicalDeviceSubgroupProperties subgroup{};
        subgroup.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES;

        VkPhysicalDeviceIDProperties id{};
        id.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES;
        id.pNext = &subgroup;

        VkPhysicalDeviceProperties2 props2{};
        props2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
        props2.pNext = &id;
        get_props2(physical, &props2);

#ifdef _WIN32
        static_assert(sizeof(info.adapter_luid) == VK_LUID_SIZE);
        if (id.deviceLUIDValid) std::memcpy(&info.adapter_luid, id.deviceLUID, sizeof(info.adapter_luid));
        info.d3d11_texture_import = info.adapter_luid && imports_d3d11_textures(instance, physical, extensions);
#endif

        info.subgroup_size = subgroup.subgroupSize;
        if (has_extension(extensions, VK_KHR_SHADER_ATOMIC_INT64_EXTENSION_NAME) ||
            props.apiVersion >= VK_API_VERSION_1_2) {
            VkPhysicalDeviceShaderAtomicInt64Features atomics{};
            atomics.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_ATOMIC_INT64_FEATURES;
            VkPhysicalDeviceFeatures2 features2{};
            features2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
            features2.pNext = &atomics;
            get_feats2(physical, &features2);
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
    case DevicePreference::capture_gpu:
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
    if (count == 0) return UINT32_MAX;
    std::vector<VkQueueFamilyProperties> families(count);
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, families.data());
    for (std::uint32_t i = 0; i < count; ++i)
        if (families[i].queueCount && (families[i].queueFlags & VK_QUEUE_COMPUTE_BIT)) return i;
    return UINT32_MAX;
}

bool is_valid_compute_queue_family(VkPhysicalDevice physical, std::uint32_t family) {
    std::uint32_t count = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, nullptr);
    if (family >= count) return false;
    std::vector<VkQueueFamilyProperties> families(count);
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, families.data());
    return families[family].queueCount > 0 && (families[family].queueFlags & VK_QUEUE_COMPUTE_BIT) != 0;
}

// ncnn's last GPU writes have no trailing barrier of their own; serialize all
// prior queue writes before compute or transfer operations on a shared queue.
void record_entry_barrier(VkCommandBuffer cmd) {
    VkMemoryBarrier barrier{};
    barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    barrier.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
    barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT |
                            VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
    vkCmdPipelineBarrier(cmd,
                         VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                         VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
                         0, 1, &barrier, 0, nullptr, 0, nullptr);
}

std::optional<std::uint32_t> try_find_memory_type(VkPhysicalDevice physical,
                                                  std::uint32_t type_bits,
                                                  VkMemoryPropertyFlags required) {
    VkPhysicalDeviceMemoryProperties mem{};
    vkGetPhysicalDeviceMemoryProperties(physical, &mem);
    for (std::uint32_t i = 0; i < mem.memoryTypeCount; ++i) {
        if ((type_bits & (1u << i)) != 0 && (mem.memoryTypes[i].propertyFlags & required) == required) {
            return i;
        }
    }
    return std::nullopt;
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
                    result.push_back(query_device_info(instance, dev));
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

VkPhysicalDevice Context::select_physical_device(VkInstance instance,
                                                 std::span<const VkPhysicalDevice> candidates,
                                                 const ContextOptions& options) {
    if (candidates.empty()) {
        throw NoDeviceError("No Vulkan physical devices available.");
    }
    VkPhysicalDevice chosen = VK_NULL_HANDLE;
    int best_rank = 100;
    for (VkPhysicalDevice candidate : candidates) {
        if (candidate == VK_NULL_HANDLE) continue;
        if (find_compute_queue_family(candidate) == UINT32_MAX) continue;
        const DeviceInfo info = query_device_info(instance, candidate);
        if (!matches_preference(info.device_type, options.preference)) continue;
        if (!contains_icase(info.name, options.name_filter)) continue;
        if (!info.ocr_limits) continue;
        if (options.preference == DevicePreference::capture_gpu && !info.d3d11_texture_import) continue;
        const int rank = preference_rank(info.device_type);
        if (rank < best_rank) {
            best_rank = rank;
            chosen = candidate;
        }
    }
    if (chosen == VK_NULL_HANDLE) {
        throw NoDeviceError("No matching Vulkan compute device available.");
    }
    return chosen;
}

Context::Context(const ContextOptions& options) {
    try {
        if (options.borrowed.device != VK_NULL_HANDLE) {
            if (options.borrowed.physical == VK_NULL_HANDLE) {
                throw std::invalid_argument("Borrowed Vulkan device requires a valid VkPhysicalDevice.");
            }
            if (options.borrowed.queue == VK_NULL_HANDLE) {
                throw std::invalid_argument("Borrowed Vulkan device requires a valid VkQueue.");
            }
            if (!is_valid_compute_queue_family(options.borrowed.physical, options.borrowed.queue_family)) {
                throw std::invalid_argument("Borrowed Vulkan queue family does not support compute.");
            }
            borrowed_ = true;
            instance_ = options.borrowed.instance;
            physical_ = options.borrowed.physical;
            device_ = options.borrowed.device;
            queue_ = options.borrowed.queue;
            queue_family_ = options.borrowed.queue_family;
            info_ = query_device_info(instance_, physical_);
        } else {
            instance_ = create_headless_instance();

            std::uint32_t count = 0;
            const VkResult enum_res = vkEnumeratePhysicalDevices(instance_, &count, nullptr);
            if (enum_res != VK_SUCCESS || count == 0) {
                throw NoDeviceError("No Vulkan physical devices available.");
            }
            std::vector<VkPhysicalDevice> devices(count);
            check_vk(vkEnumeratePhysicalDevices(instance_, &count, devices.data()), "vkEnumeratePhysicalDevices");

            physical_ = select_physical_device(instance_, devices, options);
            queue_family_ = find_compute_queue_family(physical_);
            if (queue_family_ == UINT32_MAX) {
                throw NoDeviceError("Selected Vulkan device has no compute queue family.");
            }
            info_ = query_device_info(instance_, physical_);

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
        }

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

void Context::clear_dispatch() const noexcept {
    if (dispatch_.command) vkFreeCommandBuffers(device_,command_pool_,1,&dispatch_.command);
    if (dispatch_.fence) vkDestroyFence(device_,dispatch_.fence,nullptr);
    if (dispatch_.pool) vkDestroyDescriptorPool(device_,dispatch_.pool,nullptr);
    dispatch_={};
}

void Context::destroy() noexcept {
    clear_dispatch();
    if (device_ != VK_NULL_HANDLE) {
        if (borrowed_) {
            if (command_pool_ != VK_NULL_HANDLE) {
                vkDestroyCommandPool(device_, command_pool_, nullptr);
            }
        } else {
            vkDeviceWaitIdle(device_);
            if (command_pool_ != VK_NULL_HANDLE) {
                vkDestroyCommandPool(device_, command_pool_, nullptr);
            }
            vkDestroyDevice(device_, nullptr);
        }
    }
    if (!borrowed_ && instance_ != VK_NULL_HANDLE) {
        vkDestroyInstance(instance_, nullptr);
    }
    command_pool_ = VK_NULL_HANDLE;
    queue_ = VK_NULL_HANDLE;
    device_ = VK_NULL_HANDLE;
    physical_ = VK_NULL_HANDLE;
    instance_ = VK_NULL_HANDLE;
    borrowed_ = false;
}

std::uint32_t Context::find_memory_type(std::uint32_t type_bits, VkMemoryPropertyFlags required) const {
    if (auto found = try_find_memory_type(physical_, type_bits, required)) {
        return *found;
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

    std::uint32_t memory_type_index = 0;
    if (host_visible) {
        memory_type_index = find_memory_type(
            req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    } else if (auto local = try_find_memory_type(physical_, req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)) {
        memory_type_index = *local;
    } else {
        memory_type_index = find_memory_type(req.memoryTypeBits, 0);
    }

    VkDeviceMemory memory = VK_NULL_HANDLE;
    try {
        VkMemoryAllocateInfo alloc{};
        alloc.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        alloc.allocationSize = req.size;
        alloc.memoryTypeIndex = memory_type_index;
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

        record_entry_barrier(cmd);

        VkBufferCopy region{};
        region.srcOffset = src_offset;
        region.dstOffset = dst_offset;
        region.size = bytes;
        vkCmdCopyBuffer(cmd, src, dst, 1, &region);
        VkMemoryBarrier host{};
        host.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
        host.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        host.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
                             0, 1, &host, 0, nullptr, 0, nullptr);
        check_vk(vkEndCommandBuffer(cmd), "vkEndCommandBuffer(copy)");

        VkSubmitInfo submit{};
        submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        submit.commandBufferCount = 1;
        submit.pCommandBuffers = &cmd;
        check_vk(vkQueueSubmit(queue_, 1, &submit, fence), "vkQueueSubmit(copy)");
        wait_for_completion(device_, fence, "vkWaitForFences(copy)");
    } catch (...) {
        if (fence != VK_NULL_HANDLE) vkDestroyFence(device_, fence, nullptr);
        vkFreeCommandBuffers(device_, command_pool_, 1, &cmd);
        throw;
    }
    vkDestroyFence(device_, fence, nullptr);
    vkFreeCommandBuffers(device_, command_pool_, 1, &cmd);
}

void Context::submit_and_wait(const std::function<void(VkCommandBuffer)>& record, const void* submit_next) const {
    VkCommandBufferAllocateInfo alloc{};
    alloc.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    alloc.commandPool = command_pool_;
    alloc.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    alloc.commandBufferCount = 1;
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    check_vk(vkAllocateCommandBuffers(device_, &alloc, &cmd), "vkAllocateCommandBuffers(submit)");
    VkFence fence = VK_NULL_HANDLE;
    const auto release = [&] {
        if (fence != VK_NULL_HANDLE) vkDestroyFence(device_, fence, nullptr);
        vkFreeCommandBuffers(device_, command_pool_, 1, &cmd);
    };
    try {
        VkFenceCreateInfo fence_info{};
        fence_info.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
        check_vk(vkCreateFence(device_, &fence_info, nullptr, &fence), "vkCreateFence(submit)");
        VkCommandBufferBeginInfo begin{};
        begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        check_vk(vkBeginCommandBuffer(cmd, &begin), "vkBeginCommandBuffer(submit)");
        record_entry_barrier(cmd);
        record(cmd);
        check_vk(vkEndCommandBuffer(cmd), "vkEndCommandBuffer(submit)");

        VkSubmitInfo submit{};
        submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        submit.pNext = submit_next;
        submit.commandBufferCount = 1;
        submit.pCommandBuffers = &cmd;
        check_vk(vkQueueSubmit(queue_, 1, &submit, fence), "vkQueueSubmit(submit)");
        wait_for_completion(device_, fence, "vkWaitForFences(submit)");
    } catch (...) {
        release();
        throw;
    }
    release();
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
        record_entry_barrier(cmd);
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
        wait_for_completion(device_, fence, "vkWaitForFences(fill)");
    } catch (...) {
        if (fence != VK_NULL_HANDLE) vkDestroyFence(device_, fence, nullptr);
        vkFreeCommandBuffers(device_, command_pool_, 1, &cmd);
        throw;
    }
    vkDestroyFence(device_, fence, nullptr);
    vkFreeCommandBuffers(device_, command_pool_, 1, &cmd);
}

void Context::dispatch_batch_and_wait(std::span<const DispatchStep> steps,
                                      std::span<const Buffer> records, const Buffer* readback) const {
    if (!records.empty()) {
        const auto stride = records.front().size();
        if (!readback || readback->owner() != this || !stride || stride % 4 ||
            readback->size() / stride < records.size() || steps.empty())
            throw std::invalid_argument("Invalid Vulkan status readback.");
        for (const auto& record : records)
            if (record.owner() != this || record.size() != stride || record.handle() == readback->handle())
                throw std::invalid_argument("Invalid Vulkan status record.");
    }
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

    auto& cache=dispatch_;
    auto& cmd=cache.command;
    auto& fence=cache.fence;
    try {
        if (cmd) check_vk(vkResetCommandBuffer(cmd,0),"vkResetCommandBuffer(batch)");
        if (cache.sets<pool_info.maxSets || cache.descriptors<pool_size.descriptorCount) {
            if (cache.pool) vkDestroyDescriptorPool(device_,cache.pool,nullptr);
            cache.pool=VK_NULL_HANDLE;
            // Keep the high-water marks for both independent capacities.
            pool_info.maxSets=std::max(cache.sets,pool_info.maxSets);
            pool_size.descriptorCount=std::max(cache.descriptors,pool_size.descriptorCount);
            VkDescriptorPool pool{};
            check_vk(vkCreateDescriptorPool(device_,&pool_info,nullptr,&pool),"vkCreateDescriptorPool(batch)");
            cache.pool=pool;
            cache.sets=pool_info.maxSets;
            cache.descriptors=pool_size.descriptorCount;
        } else {
            check_vk(vkResetDescriptorPool(device_,cache.pool,0),"vkResetDescriptorPool(batch)");
        }
        std::vector<VkDescriptorSetLayout> layouts;
        layouts.reserve(steps.size());
        for (const auto& step : steps) layouts.push_back(step.pipeline->descriptor_layout());
        std::vector<VkDescriptorSet> sets(steps.size());
        VkDescriptorSetAllocateInfo ds_alloc{};
        ds_alloc.sType=VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
        ds_alloc.descriptorPool=cache.pool;
        ds_alloc.descriptorSetCount=static_cast<std::uint32_t>(layouts.size());
        ds_alloc.pSetLayouts=layouts.data();
        check_vk(vkAllocateDescriptorSets(device_,&ds_alloc,sets.data()),"vkAllocateDescriptorSets(batch)");

        std::vector<VkDescriptorBufferInfo> buf_infos(total_descriptors);
        std::vector<VkWriteDescriptorSet> writes(total_descriptors);
        std::size_t cursor=0;
        for (std::size_t s=0;s<steps.size();++s) {
            const auto& step=steps[s];
            for (std::size_t i = 0; i < step.storage_buffers.size(); ++i, ++cursor) {
                if (!step.storage_buffers[i] || !step.storage_buffers[i]->valid()) {
                    throw std::invalid_argument("Null or invalid Vulkan buffer binding in batch.");
                }
                buf_infos[cursor].buffer = step.storage_buffers[i]->handle();
                buf_infos[cursor].offset = 0;
                buf_infos[cursor].range = VK_WHOLE_SIZE;

                writes[cursor].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
                writes[cursor].dstSet = sets[s];
                writes[cursor].dstBinding = static_cast<std::uint32_t>(i);
                writes[cursor].descriptorCount = 1;
                writes[cursor].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
                writes[cursor].pBufferInfo = &buf_infos[cursor];
            }
        }
        if (!writes.empty())
            vkUpdateDescriptorSets(device_,static_cast<std::uint32_t>(writes.size()),writes.data(),0,nullptr);

        if (!cmd) {
            VkCommandBufferAllocateInfo alloc{};
            alloc.sType=VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
            alloc.commandPool=command_pool_;
            alloc.level=VK_COMMAND_BUFFER_LEVEL_PRIMARY;
            alloc.commandBufferCount=1;
            VkCommandBuffer fresh{};
            check_vk(vkAllocateCommandBuffers(device_,&alloc,&fresh),"vkAllocateCommandBuffers(batch)");
            cmd=fresh;
        }
        if (!fence) {
            VkFenceCreateInfo info{};
            info.sType=VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
            VkFence fresh{};
            check_vk(vkCreateFence(device_,&info,nullptr,&fresh),"vkCreateFence(batch)");
            fence=fresh;
        } else {
            check_vk(vkResetFences(device_,1,&fence),"vkResetFences(batch)");
        }

        VkCommandBufferBeginInfo begin{};
        begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        check_vk(vkBeginCommandBuffer(cmd, &begin), "vkBeginCommandBuffer(batch)");

        record_entry_barrier(cmd);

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

        if (!records.empty()) {
            // Each compute barrier above makes writes visible to transfer reads.
            VkDeviceSize offset{};
            for (const auto& record : records) {
                const VkBufferCopy copy{0, offset, record.size()};
                vkCmdCopyBuffer(cmd, record.handle(), readback->handle(), 1, &copy);
                offset += record.size();
            }
            VkMemoryBarrier host{};
            host.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
            host.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            host.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
            vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
                                 0, 1, &host, 0, nullptr, 0, nullptr);
        }
        check_vk(vkEndCommandBuffer(cmd), "vkEndCommandBuffer(batch)");

        VkSubmitInfo submit{};
        submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        submit.commandBufferCount = 1;
        submit.pCommandBuffers = &cmd;
        check_vk(vkQueueSubmit(queue_, 1, &submit, fence), "vkQueueSubmit(batch)");
        wait_for_completion(device_, fence, "vkWaitForFences(batch)");
    } catch (...) {
        // Failed recording or submission must never poison the next batch.
        // wait_for_completion drains the device before reporting an error.
        clear_dispatch();
        throw;
    }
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
