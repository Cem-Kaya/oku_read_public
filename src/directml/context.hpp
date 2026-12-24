#pragma once
// Headless Direct3D 12 compute runtime for the Windows DirectML OCR path.
// Counterpart of src/vulkan/context.hpp: no window, swap chain or desktop
// access. One DIRECT queue is shared with inference and capture.
//
// Buffer state contract: every buffer is in UNORDERED_ACCESS for its users at
// the start and end of each ExecuteCommandLists. D3D12 buffers decay to COMMON
// between submissions and promote back implicitly, so no barrier is needed to
// hand one to another command list on queue(). D3D12 permits a promotable
// state as BeforeState for COMMON buffers, including UAV for explicit copies.
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>
#undef small // rpcndr.h, included by d3d12.h, defines it as char
#include <array>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <span>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace okuread::directml {

struct NoDeviceError : std::runtime_error {
    using std::runtime_error::runtime_error;
};

struct DeviceInfo {
    std::string name; // UTF-8
    std::uint32_t vendor_id{};
    std::uint32_t device_id{};
    std::uint64_t dedicated_video_memory{};
    LUID adapter_luid{};
    bool unified_memory{};
};

class Context;

// The Context must outlive its buffers' upload() and download() calls.
class Buffer {
public:
    Buffer() = default;
    Buffer(Buffer&& other) noexcept
        : ctx_(std::exchange(other.ctx_, nullptr)), resource_(std::move(other.resource_)),
          size_(std::exchange(other.size_, 0)), mapped_(std::exchange(other.mapped_, nullptr)) {}
    Buffer& operator=(Buffer&& other) noexcept {
        if (this != &other) {
            ctx_ = std::exchange(other.ctx_, nullptr);
            resource_ = std::move(other.resource_);
            size_ = std::exchange(other.size_, 0);
            mapped_ = std::exchange(other.mapped_, nullptr);
        }
        return *this;
    }
    Buffer(const Buffer&) = delete;
    Buffer& operator=(const Buffer&) = delete;

    [[nodiscard]] ID3D12Resource* handle() const noexcept { return resource_.Get(); }
    [[nodiscard]] std::uint64_t size() const noexcept { return size_; }
    [[nodiscard]] bool valid() const noexcept { return resource_ != nullptr; }
    [[nodiscard]] const Context* owner() const noexcept { return ctx_; }

    // Device-local uploads return once the data is staged and the copy is
    // queued. Later work on Context::queue() sees the new contents.
    // Host-visible buffers are plain memory: do not touch them while the GPU
    // may still be using them.
    void upload(const void* data, std::size_t bytes, std::size_t offset = 0) const;
    void download(void* data, std::size_t bytes, std::size_t offset = 0) const;

private:
    friend class Context;
    Buffer(const Context* ctx, Microsoft::WRL::ComPtr<ID3D12Resource> resource,
           std::uint64_t size, std::byte* mapped) noexcept
        : ctx_(ctx), resource_(std::move(resource)), size_(size), mapped_(mapped) {}

    const Context* ctx_{};
    Microsoft::WRL::ComPtr<ID3D12Resource> resource_;
    std::uint64_t size_{};
    std::byte* mapped_{}; // persistent mapping of host-visible buffers
};

// Root parameters: 32-bit constants at b0 when push_constant_size() > 0,
// followed by one raw-buffer root UAV per binding at u0, u1, ...
class ComputePipeline {
public:
    ComputePipeline() = default;
    ComputePipeline(ComputePipeline&&) noexcept = default;
    ComputePipeline& operator=(ComputePipeline&&) noexcept = default;
    ComputePipeline(const ComputePipeline&) = delete;
    ComputePipeline& operator=(const ComputePipeline&) = delete;

    [[nodiscard]] ID3D12PipelineState* pipeline() const noexcept { return state_.Get(); }
    [[nodiscard]] ID3D12RootSignature* root_signature() const noexcept { return root_.Get(); }
    [[nodiscard]] std::uint32_t binding_count() const noexcept { return binding_count_; }
    [[nodiscard]] std::uint32_t push_constant_size() const noexcept { return push_constant_size_; }

private:
    friend class Context;
    Microsoft::WRL::ComPtr<ID3D12RootSignature> root_;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> state_;
    std::uint32_t binding_count_{};
    std::uint32_t push_constant_size_{};
};

class Context {
public:
    // Picks the first adapter in DXGI high-performance order that is real
    // hardware with Shader Model 6.0. Never WARP. Throws NoDeviceError.
    using DeviceFilter = bool (*)(ID3D12Device*);
    explicit Context(DeviceFilter accept = nullptr);
    ~Context();
    Context(const Context&) = delete;
    Context& operator=(const Context&) = delete;

    [[nodiscard]] const DeviceInfo& device_info() const noexcept { return info_; }
    [[nodiscard]] unsigned local_budget_mib() const noexcept;
    [[nodiscard]] unsigned batch_budget(unsigned requested) const noexcept {
        const auto local = local_budget_mib();
        return requested < local ? requested : local;
    }
    // Combined process allocations on the selected adapter. Returns zero if
    // DXGI accounting is unavailable or the process exceeds a segment budget.
    [[nodiscard]] std::uint64_t resident_bytes() const noexcept;
    [[nodiscard]] ID3D12Device* device() const noexcept { return device_.Get(); }
    [[nodiscard]] ID3D12CommandQueue* queue() const noexcept { return queue_.Get(); }

    // host_visible buffers live in cached system memory that shaders can also
    // read and write directly.
    [[nodiscard]] Buffer create_storage_buffer(std::uint64_t bytes, bool host_visible = false) const;
    [[nodiscard]] ComputePipeline create_compute_pipeline(std::span<const std::uint8_t> dxil,
                                                          std::uint32_t binding_count,
                                                          std::uint32_t push_bytes = 0) const;

    // Both resources must be distinct buffers in COMMON or UNORDERED_ACCESS
    // (every Buffer is), not UPLOAD or READBACK heap resources.
    void copy_buffer(ID3D12Resource* src, ID3D12Resource* dst, std::uint64_t bytes,
                     std::uint64_t src_offset = 0, std::uint64_t dst_offset = 0) const;

    struct DispatchStep {
        const ComputePipeline* pipeline{};
        std::vector<const Buffer*> storage_buffers;
        std::vector<std::uint8_t> push_constants;
        std::uint32_t groups_x{1};
        std::uint32_t groups_y{1};
        std::uint32_t groups_z{1};
        const Buffer* zero_fill_before{}; // optional buffer zeroed before this step
        // Byte offset of each binding, or empty for all zero. Multiples of 4.
        std::vector<std::uint64_t> offsets{};
    };

    // Steps run in order with a full UAV barrier between them. Optionally
    // gathers equal-sized records into one readback buffer in the same
    // submission.
    void dispatch_batch_and_wait(std::span<const DispatchStep> steps,
                                 std::span<const Buffer> records = {},
                                 const Buffer* readback = nullptr) const {
        dispatch(steps, records, readback, true);
    }
    // All bindings and pipelines must outlive completion of the subsequent
    // readback on this same queue. The OCR batch guard drains on early exit.
    void enqueue_inputs(std::span<const DispatchStep> steps) const {
        dispatch(steps, {}, nullptr, false);
    }

    void dispatch_and_wait(const ComputePipeline& pipeline,
                           std::span<const Buffer* const> storage_buffers,
                           const void* push_constants,
                           std::uint32_t push_constant_bytes,
                           std::uint32_t groups_x,
                           std::uint32_t groups_y = 1,
                           std::uint32_t groups_z = 1) const;

    // Waits for everything already submitted to queue(), by any user of it.
    void wait_idle() const;

private:
    friend class Buffer;
    void dispatch(std::span<const DispatchStep> steps, std::span<const Buffer> records,
                  const Buffer* readback, bool wait) const;
    struct Submission {
        Microsoft::WRL::ComPtr<ID3D12CommandAllocator> allocator;
        Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList> list;
        Buffer staging;                                 // grows on demand
        Microsoft::WRL::ComPtr<ID3D12Resource> target;  // kept alive by an unwaited upload
        std::uint64_t fence_value{};
        bool recording{};
    };

    void upload(const Buffer& buffer, const void* data, std::size_t bytes, std::uint64_t offset) const;
    void download(const Buffer& buffer, void* data, std::size_t bytes, std::uint64_t offset) const;
    // The private helpers below require mutex_.
    Submission& begin() const;
    std::byte* reserve_staging(Submission& submission, std::uint64_t bytes) const;
    void submit(Submission& submission) const;
    void submit_and_wait(Submission& submission) const;
    std::uint64_t signal() const;
    void wait_for(std::uint64_t value) const;
    void check(HRESULT result, const char* operation) const;

    DeviceInfo info_{};
    Microsoft::WRL::ComPtr<IDXGIAdapter3> adapter_;
    Microsoft::WRL::ComPtr<ID3D12Device> device_;
    Microsoft::WRL::ComPtr<ID3D12CommandQueue> queue_;
    Microsoft::WRL::ComPtr<ID3D12Fence> fence_;
    Microsoft::WRL::ComPtr<ID3D12Resource> zeros_;
    HANDLE event_{};
    mutable std::mutex mutex_;
    mutable std::uint64_t last_fence_value_{};
    mutable std::array<Submission, 3> submissions_{};
};

} // namespace okuread::directml
