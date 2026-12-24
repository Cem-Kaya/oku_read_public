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
#include <cstring>
#include <mutex>
#include <sstream>
#include <stdexcept>
#include <utility>

static_assert(sizeof(VkBuffer) == sizeof(std::uint64_t), "OkuRead's Vulkan backend is 64-bit only.");

namespace okuread::vulkan {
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

// Ref-counted process-lifetime ncnn Vulkan instance so multiple NcnnEngine
// instances share one VkInstance safely without premature teardown.
struct NcnnGpuGuard {
    NcnnGpuGuard() {
        std::lock_guard lock(mutex_);
        if (refs_ == 0 && ncnn::create_gpu_instance(kVulkanLoader) != 0) {
            ncnn::destroy_gpu_instance(); // clears the failed attempt
            throw std::runtime_error("ncnn could not create a Vulkan instance.");
        }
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
    std::vector<std::byte> verified_bin; // kept alive for load_model(const unsigned char*)
    std::string device_name;
    std::string param_sha;
    std::string bin_sha;
    InferenceBackend backend{InferenceBackend::cpu};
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
    } else {
        impl_->net.opt.use_vulkan_compute = false;
        impl_->net.opt.use_fp16_packed = false;
        impl_->net.opt.use_fp16_storage = false;
        impl_->device_name = "ncnn-cpu";
    }

    // Null-terminate the verified param text in memory.
    std::string param_text(reinterpret_cast<const char*>(param_file.bytes.data()), param_file.bytes.size());
    if (impl_->runtime && replace_cpu_squeeze(param_text) &&
        impl_->net.register_custom_layer(kSqueezeHeightType, create_squeeze_height) != 0) {
        throw std::runtime_error("Failed to register the Vulkan squeeze layer.");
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
    if (impl_->blob_allocator) impl_->blob_allocator->clear();
    if (impl_->staging_allocator) impl_->staging_allocator->clear();
}

const std::string& NcnnEngine::device_name() const noexcept { return impl_->device_name; }
const std::string& NcnnEngine::param_sha256() const noexcept { return impl_->param_sha; }
const std::string& NcnnEngine::bin_sha256() const noexcept { return impl_->bin_sha; }
InferenceBackend NcnnEngine::active_backend() const noexcept { return impl_->backend; }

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
    if (inputs.empty()) return;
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

    // Each graph frees its working memory as it is recorded, so the next one
    // reuses it. The barrier on every borrowed input orders the graphs.
    ncnn::VkCompute cmd(device);
    for (std::size_t i = 0; i < inputs.size(); ++i) {
        const GpuInput& in = inputs[i];
        BorrowedRange input_range(device, in.tensor);
        ncnn::VkMat input(in.width, in.height, 3, 4u, 1, &input_range);
        if (input.empty()) fail("input tensor range is invalid.");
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
        BorrowedRange output_range(device, output(i, height, out.w));
        ncnn::Option to_caller = opt;
        to_caller.blob_vkallocator = &output_range;
        ncnn::VkMat unpacked;
        device->convert_packing(out, unpacked, 1, cast_fp32, cmd, to_caller);
        if (unpacked.empty()) fail("output tensor range is too small.");
    }
    if (cmd.submit_and_wait() != 0) fail("GPU submission failed.");
}

} // namespace okuread::vulkan
