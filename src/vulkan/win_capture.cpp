#include "win_capture.hpp"
#include <d3d11_4.h>
#include <dxgi1_6.h>
#include <vulkan/vulkan_win32.h>
#include <bit>
#include <chrono>
#include <utility>

namespace okuread::vulkan {
namespace {
using prototype::FrameCaptureError;
using prototype::check_capture;
using Stage = FrameCaptureError::Stage;
using Clock = std::chrono::steady_clock;
using winrt::com_ptr;

constexpr DWORD kSyncTimeoutMs = 5000;
// Keyed-mutex turns: D3D11 writes under the first key, Vulkan reads under the second.
constexpr UINT64 kD3D11Turn = 0, kVulkanTurn = 1;

double elapsed_ms(Clock::time_point start) noexcept {
    return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
}

void check_vk(VkResult result, const char* operation, Stage stage) {
    if (result == VK_SUCCESS) return;
    if (result == VK_ERROR_OUT_OF_DEVICE_MEMORY || result == VK_ERROR_OUT_OF_HOST_MEMORY) throw std::bad_alloc{};
    throw FrameCaptureError(std::string(operation) + " failed.", stage,
                            result == VK_ERROR_DEVICE_LOST ? DXGI_ERROR_DEVICE_REMOVED : E_FAIL);
}

std::uint64_t adapter_luid(ID3D11Device* device) {
    com_ptr<IDXGIDevice> dxgi;
    com_ptr<IDXGIAdapter> adapter;
    DXGI_ADAPTER_DESC desc{};
    check_capture(device->QueryInterface(__uuidof(IDXGIDevice), dxgi.put_void()), "IDXGIDevice", Stage::validate);
    check_capture(dxgi->GetAdapter(adapter.put()), "GetAdapter", Stage::validate);
    check_capture(adapter->GetDesc(&desc), "GetDesc", Stage::validate);
    return std::bit_cast<std::uint64_t>(desc.AdapterLuid);
}

// One allocation seen by both APIs. It holds pixels, so never keep it longer
// than a snapshot, and drop it whenever a hand-over does not finish.
class SharedTexture {
public:
    SharedTexture(const Context& context, ID3D11Device* device, UINT width, UINT height)
        : context_(&context), width_(width), height_(height) {
        try {
            create(device);
        } catch (...) {
            destroy();
            throw;
        }
    }
    ~SharedTexture() { destroy(); }
    SharedTexture(const SharedTexture&) = delete;
    SharedTexture& operator=(const SharedTexture&) = delete;

    [[nodiscard]] bool matches(ID3D11Device* device, UINT width, UINT height) const noexcept {
        return device_.get() == device && width_ == width && height_ == height;
    }

    // Copies on the D3D11 device and waits until that copy has finished.
    void write(ID3D11Texture2D* source) {
        // WAIT_TIMEOUT and WAIT_ABANDONED are success codes, so compare exactly.
        const HRESULT turn = mutex_->AcquireSync(kD3D11Turn, kSyncTimeoutMs);
        if (turn != S_OK)
            throw FrameCaptureError("The shared texture is busy.", Stage::frame_copy,
                                    FAILED(turn) ? turn : DXGI_ERROR_WAIT_TIMEOUT);
        d3d_->CopyResource(texture_.get(), source);
        check_capture(mutex_->ReleaseSync(kVulkanTurn), "ReleaseSync", Stage::frame_copy);

        const winrt::handle done{CreateEventW(nullptr, FALSE, FALSE, nullptr)};
        if (!done) check_capture(HRESULT_FROM_WIN32(GetLastError()), "CreateEvent", Stage::frame_copy);
        check_capture(d3d_->Signal(fence_.get(), ++fence_value_), "Signal", Stage::frame_copy);
        check_capture(fence_->SetEventOnCompletion(fence_value_, done.get()), "SetEventOnCompletion",
                      Stage::frame_copy);
        d3d_->Flush();
        const DWORD wait = WaitForSingleObject(done.get(), kSyncTimeoutMs);
        // A removed device also signals the event and reports UINT64_MAX.
        check_capture(device_->GetDeviceRemovedReason(), "D3D11 device", Stage::frame_copy);
        if (wait != WAIT_OBJECT_0 || fence_->GetCompletedValue() < fence_value_)
            throw FrameCaptureError("The frame copy did not finish.", Stage::frame_copy, DXGI_ERROR_WAIT_TIMEOUT);
    }

    // Copies into a tightly packed device-local buffer and waits.
    [[nodiscard]] Buffer read() {
        Buffer packed = context_->create_storage_buffer(VkDeviceSize{width_} * height_ * 4);
        const UINT64 acquire_key = kVulkanTurn, release_key = kD3D11Turn;
        const std::uint32_t timeout = kSyncTimeoutMs;
        VkWin32KeyedMutexAcquireReleaseInfoKHR turn{};
        turn.sType = VK_STRUCTURE_TYPE_WIN32_KEYED_MUTEX_ACQUIRE_RELEASE_INFO_KHR;
        turn.acquireCount = turn.releaseCount = 1;
        turn.pAcquireSyncs = turn.pReleaseSyncs = &memory_;
        turn.pAcquireKeys = &acquire_key;
        turn.pAcquireTimeouts = &timeout;
        turn.pReleaseKeys = &release_key;
        context_->submit_and_wait([&](VkCommandBuffer cmd) {
            // Textures shared with D3D11 change hands in the general layout.
            VkImageMemoryBarrier image{};
            image.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
            image.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
            image.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
            image.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
            image.srcQueueFamilyIndex = VK_QUEUE_FAMILY_EXTERNAL;
            image.dstQueueFamilyIndex = context_->compute_queue_family();
            image.image = image_;
            image.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0,
                                 0, nullptr, 0, nullptr, 1, &image);

            VkBufferImageCopy region{}; // zero row length means tightly packed
            region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            region.imageExtent = {width_, height_, 1};
            vkCmdCopyImageToBuffer(cmd, image_, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, packed.handle(), 1, &region);

            image.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
            image.dstAccessMask = 0;
            image.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
            image.newLayout = VK_IMAGE_LAYOUT_GENERAL;
            std::swap(image.srcQueueFamilyIndex, image.dstQueueFamilyIndex);
            VkBufferMemoryBarrier pixels{};
            pixels.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
            pixels.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            pixels.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT;
            pixels.srcQueueFamilyIndex = pixels.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            pixels.buffer = packed.handle();
            pixels.size = VK_WHOLE_SIZE;
            vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT,
                                 VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT, 0,
                                 0, nullptr, 1, &pixels, 1, &image);
        }, &turn);
        return packed;
    }

private:
    void create(ID3D11Device* device) {
        device_.copy_from(device);
        com_ptr<ID3D11DeviceContext> immediate;
        device->GetImmediateContext(immediate.put());
        com_ptr<ID3D11Device5> device5;
        check_capture(immediate->QueryInterface(__uuidof(ID3D11DeviceContext4), d3d_.put_void()),
                      "ID3D11DeviceContext4", Stage::device_setup);
        check_capture(device->QueryInterface(__uuidof(ID3D11Device5), device5.put_void()), "ID3D11Device5",
                      Stage::device_setup);
        check_capture(device5->CreateFence(0, D3D11_FENCE_FLAG_NONE, __uuidof(ID3D11Fence), fence_.put_void()),
                      "CreateFence", Stage::device_setup);

        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = width_;
        desc.Height = height_;
        desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
        desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
        desc.MiscFlags = D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX | D3D11_RESOURCE_MISC_SHARED_NTHANDLE;
        check_capture(device->CreateTexture2D(&desc, nullptr, texture_.put()), "CreateTexture2D", Stage::gpu_import);
        check_capture(texture_->QueryInterface(__uuidof(IDXGIKeyedMutex), mutex_.put_void()), "IDXGIKeyedMutex",
                      Stage::gpu_import);
        com_ptr<IDXGIResource1> resource;
        check_capture(texture_->QueryInterface(__uuidof(IDXGIResource1), resource.put_void()), "IDXGIResource1",
                      Stage::gpu_import);
        // Unnamed, so no other process can open it. Importing takes no
        // ownership: close the handle here and let the memory keep the texture.
        winrt::handle handle;
        check_capture(resource->CreateSharedHandle(nullptr, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE,
                                                   nullptr, handle.put()),
                      "CreateSharedHandle", Stage::gpu_import);
        import(handle.get());
    }

    void import(HANDLE handle) {
        constexpr auto type = VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT;
        const VkDevice device = context_->device();
        // Null unless the device was created with the extension enabled.
        const auto handle_properties = reinterpret_cast<PFN_vkGetMemoryWin32HandlePropertiesKHR>(
            vkGetDeviceProcAddr(device, "vkGetMemoryWin32HandlePropertiesKHR"));
        if (!handle_properties)
            throw FrameCaptureError("The Vulkan device cannot import textures.", Stage::gpu_import, E_NOTIMPL);

        VkExternalMemoryImageCreateInfo external{};
        external.sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO;
        external.handleTypes = type;
        VkImageCreateInfo info{};
        info.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
        info.pNext = &external;
        info.imageType = VK_IMAGE_TYPE_2D;
        info.format = VK_FORMAT_B8G8R8A8_UNORM;
        info.extent = {width_, height_, 1};
        info.mipLevels = info.arrayLayers = 1;
        info.samples = VK_SAMPLE_COUNT_1_BIT;
        info.tiling = VK_IMAGE_TILING_OPTIMAL;
        info.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
        info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        check_vk(vkCreateImage(device, &info, nullptr, &image_), "vkCreateImage", Stage::gpu_import);

        VkMemoryRequirements needs{};
        vkGetImageMemoryRequirements(device, image_, &needs);
        VkMemoryWin32HandlePropertiesKHR allowed{};
        allowed.sType = VK_STRUCTURE_TYPE_MEMORY_WIN32_HANDLE_PROPERTIES_KHR;
        check_vk(handle_properties(device, type, handle, &allowed), "vkGetMemoryWin32HandlePropertiesKHR",
                 Stage::gpu_import);
        const std::uint32_t types = needs.memoryTypeBits & allowed.memoryTypeBits;
        if (!types) throw FrameCaptureError("No memory type fits the shared texture.", Stage::gpu_import, E_FAIL);

        VkMemoryDedicatedAllocateInfo dedicated{};
        dedicated.sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO;
        dedicated.image = image_;
        VkImportMemoryWin32HandleInfoKHR source{};
        source.sType = VK_STRUCTURE_TYPE_IMPORT_MEMORY_WIN32_HANDLE_INFO_KHR;
        source.pNext = &dedicated;
        source.handleType = type;
        source.handle = handle;
        VkMemoryAllocateInfo allocation{};
        allocation.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        allocation.pNext = &source;
        allocation.allocationSize = needs.size;
        allocation.memoryTypeIndex = static_cast<std::uint32_t>(std::countr_zero(types));
        check_vk(vkAllocateMemory(device, &allocation, nullptr, &memory_), "vkAllocateMemory(import)",
                 Stage::gpu_import);
        check_vk(vkBindImageMemory(device, image_, memory_, 0), "vkBindImageMemory", Stage::gpu_import);
    }

    // read() always waits, so no submission can still use these.
    void destroy() noexcept {
        if (image_ != VK_NULL_HANDLE) vkDestroyImage(context_->device(), image_, nullptr);
        if (memory_ != VK_NULL_HANDLE) vkFreeMemory(context_->device(), memory_, nullptr);
        image_ = VK_NULL_HANDLE;
        memory_ = VK_NULL_HANDLE;
    }

    const Context* context_;
    UINT width_, height_;
    com_ptr<ID3D11Device> device_;
    com_ptr<ID3D11DeviceContext4> d3d_;
    com_ptr<ID3D11Fence> fence_;
    UINT64 fence_value_{};
    com_ptr<ID3D11Texture2D> texture_;
    com_ptr<IDXGIKeyedMutex> mutex_;
    VkImage image_{VK_NULL_HANDLE};
    VkDeviceMemory memory_{VK_NULL_HANDLE};
};
} // namespace

struct WinCapturer::Impl {
    const Context& context;
    std::uint32_t max_extent{};
    com_ptr<IDXGIFactory4> factory;
    com_ptr<ID3D11Device> device;
    std::unique_ptr<SharedTexture> shared; // reused by equally sized monitors in one snapshot

    explicit Impl(const Context& c) : context(c) {
        if (!context.device_info().d3d11_texture_import)
            throw NoDeviceError("The Vulkan device cannot import D3D11 textures.");
        VkPhysicalDeviceProperties properties{};
        vkGetPhysicalDeviceProperties(context.physical_device(), &properties);
        max_extent = std::min<std::uint32_t>(properties.limits.maxImageDimension2D, D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION);
    }

    // The capture device must sit on the inference adapter. On hybrid systems
    // Windows delivers frames of the other adapter's monitors to it.
    ID3D11Device* capture_device() {
        if (device && factory->IsCurrent() && SUCCEEDED(device->GetDeviceRemovedReason())) return device.get();
        shared.reset();
        device = nullptr;
        factory = nullptr;
        check_capture(CreateDXGIFactory1(__uuidof(IDXGIFactory4), factory.put_void()), "CreateDXGIFactory",
                      Stage::device_setup);
        com_ptr<IDXGIAdapter> adapter;
        check_capture(factory->EnumAdapterByLuid(std::bit_cast<LUID>(context.device_info().adapter_luid),
                                                 __uuidof(IDXGIAdapter), adapter.put_void()),
                      "EnumAdapterByLuid", Stage::device_setup);
        com_ptr<ID3D11Device> created;
        com_ptr<ID3D11DeviceContext> immediate;
        check_capture(D3D11CreateDevice(adapter.get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr,
                                        D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION,
                                        created.put(), nullptr, immediate.put()),
                      "D3D11CreateDevice", Stage::device_setup);
        // The free-threaded frame pool uses this device from its own threads.
        com_ptr<ID3D11Multithread> threads;
        check_capture(immediate->QueryInterface(__uuidof(ID3D11Multithread), threads.put_void()),
                      "ID3D11Multithread", Stage::device_setup);
        (void)threads->SetMultithreadProtected(TRUE);
        device = std::move(created);
        return device.get();
    }

    void copy_in(ID3D11Device* owner, ID3D11Texture2D* source, WinCaptureTiming& timing) {
        D3D11_TEXTURE2D_DESC desc{};
        source->GetDesc(&desc);
        // A mutex on the source would mean another producer we cannot order with.
        if (desc.Format != DXGI_FORMAT_B8G8R8A8_UNORM || desc.SampleDesc.Count != 1 || desc.MipLevels != 1 ||
            desc.ArraySize != 1 || desc.CPUAccessFlags || desc.Usage == D3D11_USAGE_STAGING ||
            desc.Width > max_extent || desc.Height > max_extent ||
            (desc.MiscFlags & D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX))
            throw FrameCaptureError("Unsupported frame texture.", Stage::validate, E_INVALIDARG);
        const auto importing = Clock::now();
        if (!shared || !shared->matches(owner, desc.Width, desc.Height)) {
            shared.reset(); // never hold two screens
            shared = std::make_unique<SharedTexture>(context, owner, desc.Width, desc.Height);
        }
        timing.import_ms = elapsed_ms(importing);
        const auto copying = Clock::now();
        shared->write(source);
        timing.d3d_copy_ms = elapsed_ms(copying);
        timing.copy_bytes = std::uint64_t{desc.Width} * desc.Height * 4 * 2;
    }

    Buffer copy_out(WinCaptureTiming& timing) {
        const auto copying = Clock::now();
        Buffer pixels = shared->read();
        timing.vulkan_copy_ms = elapsed_ms(copying);
        return pixels;
    }

    template <class Fn>
    Buffer guarded(Fn&& fn) {
        Stage stage = Stage::gpu_import;
        try {
            return fn(stage);
        } catch (const std::bad_alloc&) {
            shared.reset();
            throw FrameCaptureError("Out of GPU memory.", stage, E_OUTOFMEMORY);
        } catch (const FrameCaptureError&) {
            shared.reset(); // the mutex may be on either side's turn
            throw;
        } catch (const std::exception& error) {
            shared.reset();
            throw FrameCaptureError(error.what(), stage, E_FAIL);
        }
    }
};

WinCapturer::WinCapturer(const Context& context) : impl_(std::make_unique<Impl>(context)) {}
WinCapturer::~WinCapturer() = default;

Buffer WinCapturer::capture_monitor(HMONITOR monitor, int width, int height, WinCaptureTiming& timing,
                                    const std::function<bool()>& cancelled) {
    timing = {};
    return impl_->guarded([&](Stage& stage) {
        const auto start = Clock::now();
        ID3D11Device* device = impl_->capture_device();
        timing.setup_ms = elapsed_ms(start);
        const auto frame = prototype::capture_frame(device, monitor, width, height, cancelled,
            [&](ID3D11Texture2D* texture) { impl_->copy_in(device, texture, timing); });
        timing.first_frame_ms = frame.first_frame_ms;
        timing.close_ms = frame.close_ms;
        if (cancelled && cancelled()) throw FrameCaptureError("Capture cancelled.", Stage::wait_frame, E_ABORT);
        stage = Stage::gpu_copy;
        return impl_->copy_out(timing);
    });
}

Buffer WinCapturer::import_texture(ID3D11Texture2D* texture, WinCaptureTiming& timing) {
    timing = {};
    return impl_->guarded([&](Stage& stage) {
        if (!texture) throw FrameCaptureError("Missing texture.", Stage::validate, E_POINTER);
        com_ptr<ID3D11Device> owner;
        texture->GetDevice(owner.put());
        if (adapter_luid(owner.get()) != impl_->context.device_info().adapter_luid)
            throw FrameCaptureError("The texture is on another adapter.", Stage::validate, E_INVALIDARG);
        impl_->copy_in(owner.get(), texture, timing);
        stage = Stage::gpu_copy;
        return impl_->copy_out(timing);
    });
}

void WinCapturer::release_cached_storage() noexcept { impl_->shared.reset(); }

} // namespace okuread::vulkan
