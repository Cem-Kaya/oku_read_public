#include "context.hpp"
#include <dxgi1_6.h>
#include <algorithm>
#include <cstring>
#include <format>
#include <limits>
#include <new>

namespace okuread::directml {
namespace {

using Microsoft::WRL::ComPtr;

constexpr std::uint64_t zero_buffer_bytes = 64 * 1024;
constexpr std::uint32_t max_root_dwords = 64;

[[noreturn]] void throw_hr(HRESULT result, const char* operation) {
    if (result == E_OUTOFMEMORY) throw std::bad_alloc{};
    throw std::runtime_error(std::format("Direct3D 12 {} failed (HRESULT=0x{:08x}).", operation,
                                         static_cast<std::uint32_t>(result)));
}

std::string to_utf8(const wchar_t* text) {
    const int length = WideCharToMultiByte(CP_UTF8, 0, text, -1, nullptr, 0, nullptr, nullptr);
    if (length <= 1) return {};
    std::string out(static_cast<std::size_t>(length), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text, -1, out.data(), length, nullptr, nullptr);
    out.pop_back();
    return out;
}

bool is_hardware(const DXGI_ADAPTER_DESC1& desc) {
    const bool basic_render_driver = desc.VendorId == 0x1414 && desc.DeviceId == 0x8c;
    return !(desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) && !basic_render_driver;
}

bool supports_shader_model_6(ID3D12Device* device) {
    D3D12_FEATURE_DATA_SHADER_MODEL model{D3D_SHADER_MODEL_6_0};
    return SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_SHADER_MODEL, &model, sizeof(model))) &&
           model.HighestShaderModel >= D3D_SHADER_MODEL_6_0;
}

D3D12_RESOURCE_BARRIER transition(ID3D12Resource* resource, D3D12_RESOURCE_STATES before,
                                  D3D12_RESOURCE_STATES after) {
    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition.pResource = resource;
    barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    barrier.Transition.StateBefore = before;
    barrier.Transition.StateAfter = after;
    return barrier;
}

void record_barriers(ID3D12GraphicsCommandList* list, std::span<const D3D12_RESOURCE_BARRIER> barriers) {
    if (!barriers.empty()) list->ResourceBarrier(static_cast<UINT>(barriers.size()), barriers.data());
}

// Orders all earlier shader writes on the queue before later shader access.
void record_uav_barrier(ID3D12GraphicsCommandList* list) {
    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
    list->ResourceBarrier(1, &barrier);
}

void record_copy(ID3D12GraphicsCommandList* list, ID3D12Resource* src, ID3D12Resource* dst,
                 std::uint64_t bytes, std::uint64_t src_offset, std::uint64_t dst_offset) {
    const std::array<D3D12_RESOURCE_BARRIER, 2> enter{
        transition(src, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE),
        transition(dst, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_DEST)};
    const std::array<D3D12_RESOURCE_BARRIER, 2> leave{
        transition(src, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS),
        transition(dst, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_UNORDERED_ACCESS)};
    record_barriers(list, enter);
    list->CopyBufferRegion(dst, dst_offset, src, src_offset, bytes);
    record_barriers(list, leave);
}

// One barrier pair covers every target, however many buffers are cleared.
void record_zero_fill(ID3D12GraphicsCommandList* list, ID3D12Resource* zeros,
                      std::span<const Buffer* const> targets) {
    if (targets.empty()) return;
    std::vector<D3D12_RESOURCE_BARRIER> barriers;
    barriers.reserve(targets.size());
    for (const Buffer* target : targets)
        barriers.push_back(transition(target->handle(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                                      D3D12_RESOURCE_STATE_COPY_DEST));
    record_barriers(list, barriers);
    for (const Buffer* target : targets) {
        const std::uint64_t width = target->handle()->GetDesc().Width;
        for (std::uint64_t offset = 0; offset < width; offset += zero_buffer_bytes)
            list->CopyBufferRegion(target->handle(), offset, zeros, 0,
                                   std::min(zero_buffer_bytes, width - offset));
    }
    for (auto& barrier : barriers) std::swap(barrier.Transition.StateBefore, barrier.Transition.StateAfter);
    record_barriers(list, barriers);
}

void validate_step(const Context* ctx, const Context::DispatchStep& step) {
    if (!step.pipeline || !step.pipeline->pipeline())
        throw std::invalid_argument("Null pipeline in Direct3D 12 dispatch batch.");
    if (step.storage_buffers.size() != step.pipeline->binding_count())
        throw std::invalid_argument("Direct3D 12 dispatch binding count does not match its pipeline.");
    if (step.push_constants.size() != step.pipeline->push_constant_size())
        throw std::invalid_argument("Direct3D 12 dispatch push constants do not match their pipeline.");
    if (!step.offsets.empty() && step.offsets.size() != step.storage_buffers.size())
        throw std::invalid_argument("Direct3D 12 dispatch needs one offset per binding.");
    for (std::size_t i = 0; i < step.storage_buffers.size(); ++i) {
        const Buffer* buffer = step.storage_buffers[i];
        if (!buffer || !buffer->valid() || buffer->owner() != ctx)
            throw std::invalid_argument("Null or foreign Direct3D 12 buffer binding in batch.");
        if (!step.offsets.empty() && (step.offsets[i] % 4 || step.offsets[i] >= buffer->size()))
            throw std::invalid_argument("Direct3D 12 buffer offset is misaligned or out of range.");
    }
    if (step.zero_fill_before && step.zero_fill_before->valid() && step.zero_fill_before->owner() != ctx)
        throw std::invalid_argument("Foreign Direct3D 12 buffer in zero fill.");
    if (std::max({step.groups_x, step.groups_y, step.groups_z}) >
        D3D12_CS_DISPATCH_MAX_THREAD_GROUPS_PER_DIMENSION)
        throw std::invalid_argument("Direct3D 12 dispatch exceeds the thread group limit.");
}

} // namespace

void Buffer::upload(const void* data, std::size_t bytes, std::size_t offset) const {
    if (bytes == 0) return;
    if (!valid() || !data || offset > size_ || bytes > size_ - offset)
        throw std::invalid_argument("Direct3D 12 buffer upload exceeds buffer bounds.");
    if (mapped_) std::memcpy(mapped_ + offset, data, bytes);
    else ctx_->upload(*this, data, bytes, offset);
}

void Buffer::download(void* data, std::size_t bytes, std::size_t offset) const {
    if (bytes == 0) return;
    if (!valid() || !data || offset > size_ || bytes > size_ - offset)
        throw std::invalid_argument("Direct3D 12 buffer download exceeds buffer bounds.");
    if (mapped_) std::memcpy(data, mapped_ + offset, bytes);
    else ctx_->download(*this, data, bytes, offset);
}

Context::Context(DeviceFilter accept) {
    ComPtr<IDXGIFactory6> factory;
    if (FAILED(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory))))
        throw NoDeviceError("DXGI 1.6 is unavailable.");
    ComPtr<IDXGIAdapter1> adapter;
    for (UINT i = 0; SUCCEEDED(factory->EnumAdapterByGpuPreference(
             i, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, IID_PPV_ARGS(adapter.ReleaseAndGetAddressOf()))); ++i) {
        DXGI_ADAPTER_DESC1 desc{};
        ComPtr<ID3D12Device> device;
        if (FAILED(adapter->GetDesc1(&desc)) || !is_hardware(desc) ||
            FAILED(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device))) ||
            !supports_shader_model_6(device.Get()) || (accept && !accept(device.Get())))
            continue;
        D3D12_FEATURE_DATA_ARCHITECTURE architecture{};
        (void)device->CheckFeatureSupport(D3D12_FEATURE_ARCHITECTURE, &architecture, sizeof(architecture));
        info_ = {to_utf8(desc.Description), desc.VendorId, desc.DeviceId,
                 desc.DedicatedVideoMemory, desc.AdapterLuid, architecture.UMA != FALSE};
        (void)adapter.As(&adapter_);
        device_ = std::move(device);
        break;
    }
    if (!device_) throw NoDeviceError("No hardware Direct3D 12 adapter with Shader Model 6.0 was found.");

    D3D12_COMMAND_QUEUE_DESC queue_desc{};
    queue_desc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    check(device_->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&queue_)), "CreateCommandQueue");
    check(device_->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence_)), "CreateFence");
    for (auto& submission : submissions_) {
        check(device_->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT,
                                              IID_PPV_ARGS(&submission.allocator)), "CreateCommandAllocator");
        check(device_->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, submission.allocator.Get(),
                                         nullptr, IID_PPV_ARGS(&submission.list)), "CreateCommandList");
        check(submission.list->Close(), "CommandList::Close(initial)");
    }
    // D3D12 zero-initializes committed resources, so this buffer needs no upload.
    zeros_ = create_storage_buffer(zero_buffer_bytes).resource_;
    // Last: the destructor does not run if this constructor throws.
    event_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!event_) check(HRESULT_FROM_WIN32(GetLastError()), "CreateEvent");
}

unsigned Context::local_budget_mib() const noexcept {
    DXGI_QUERY_VIDEO_MEMORY_INFO memory{};
    if (!adapter_ || FAILED(adapter_->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &memory)))
        return 0;
    return static_cast<unsigned>(memory.Budget >> 20);
}

std::uint64_t Context::resident_bytes() const noexcept {
    if (!adapter_) return 0;
    std::uint64_t total{};
    for (auto group : {DXGI_MEMORY_SEGMENT_GROUP_LOCAL, DXGI_MEMORY_SEGMENT_GROUP_NON_LOCAL}) {
        DXGI_QUERY_VIDEO_MEMORY_INFO memory{};
        if (FAILED(adapter_->QueryVideoMemoryInfo(0, group, &memory)) ||
            memory.CurrentUsage > memory.Budget || memory.CurrentUsage > UINT64_MAX - total) return 0;
        total += memory.CurrentUsage;
    }
    return total;
}

Context::~Context() {
    try {
        wait_idle();
    } catch (...) {
        // Only a removed device gets here, and it no longer runs any work.
    }
    CloseHandle(event_);
}

void Context::check(HRESULT result, const char* operation) const {
    if (SUCCEEDED(result)) return;
    if (device_ && (result == DXGI_ERROR_DEVICE_REMOVED || result == DXGI_ERROR_DEVICE_RESET)) {
        const HRESULT reason = device_->GetDeviceRemovedReason();
        if (FAILED(reason)) result = reason;
    }
    throw_hr(result, operation);
}

Buffer Context::create_storage_buffer(std::uint64_t bytes, bool host_visible) const {
    if (bytes > std::numeric_limits<std::uint64_t>::max() - 3) throw std::bad_alloc{};
    if (bytes == 0) bytes = 4;
    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    if (host_visible) {
        // READBACK heaps forbid UAVs. This custom heap is the same cached
        // system memory with shader access.
        heap.Type = D3D12_HEAP_TYPE_CUSTOM;
        heap.CPUPageProperty = D3D12_CPU_PAGE_PROPERTY_WRITE_BACK;
        heap.MemoryPoolPreference = D3D12_MEMORY_POOL_L0;
    }
    D3D12_RESOURCE_DESC desc{};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    desc.Width = (bytes + 3) & ~std::uint64_t{3}; // raw UAVs address whole dwords
    desc.Height = 1;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    desc.SampleDesc.Count = 1;
    desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;

    ComPtr<ID3D12Resource> resource;
    check(device_->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_COMMON,
                                           nullptr, IID_PPV_ARGS(&resource)), "CreateCommittedResource");
    void* mapped = nullptr;
    if (host_visible) check(resource->Map(0, nullptr, &mapped), "Resource::Map");
    return Buffer(this, std::move(resource), bytes, static_cast<std::byte*>(mapped));
}

ComputePipeline Context::create_compute_pipeline(std::span<const std::uint8_t> dxil,
                                                 std::uint32_t binding_count,
                                                 std::uint32_t push_bytes) const {
    if (dxil.empty()) throw std::invalid_argument("DXIL shader is empty.");
    // Constants take one root dword each, root descriptors two.
    if (push_bytes % 4 || push_bytes / 4 > max_root_dwords || binding_count > max_root_dwords / 2 ||
        push_bytes / 4 + binding_count * 2 > max_root_dwords)
        throw std::invalid_argument("Shader parameters do not fit a Direct3D 12 root signature.");

    std::vector<D3D12_ROOT_PARAMETER> parameters;
    parameters.reserve(binding_count + 1);
    if (push_bytes) {
        D3D12_ROOT_PARAMETER constants{};
        constants.ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        constants.Constants.Num32BitValues = push_bytes / 4;
        parameters.push_back(constants);
    }
    for (std::uint32_t i = 0; i < binding_count; ++i) {
        D3D12_ROOT_PARAMETER uav{};
        uav.ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
        uav.Descriptor.ShaderRegister = i;
        parameters.push_back(uav);
    }
    D3D12_ROOT_SIGNATURE_DESC root_desc{};
    root_desc.NumParameters = static_cast<UINT>(parameters.size());
    root_desc.pParameters = parameters.data();

    ComputePipeline out;
    ComPtr<ID3DBlob> blob;
    check(D3D12SerializeRootSignature(&root_desc, D3D_ROOT_SIGNATURE_VERSION_1, &blob, nullptr),
          "SerializeRootSignature");
    check(device_->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(),
                                       IID_PPV_ARGS(&out.root_)), "CreateRootSignature");
    D3D12_COMPUTE_PIPELINE_STATE_DESC state{};
    state.pRootSignature = out.root_.Get();
    state.CS = {dxil.data(), dxil.size()};
    check(device_->CreateComputePipelineState(&state, IID_PPV_ARGS(&out.state_)), "CreateComputePipelineState");
    out.binding_count_ = binding_count;
    out.push_constant_size_ = push_bytes;
    return out;
}

Context::Submission& Context::begin() const {
    // Prefer an idle slot, so a slot's grown staging buffer is reused.
    const auto completed = fence_->GetCompletedValue();
    auto slot = std::find_if(submissions_.begin(), submissions_.end(),
                             [&](const Submission& s) { return s.fence_value <= completed; });
    if (slot == submissions_.end()) {
        slot = std::min_element(submissions_.begin(), submissions_.end(),
                                [](const Submission& a, const Submission& b) { return a.fence_value < b.fence_value; });
        wait_for(slot->fence_value);
    }
    slot->target.Reset();
    if (slot->recording) { // an earlier recording failed before submission
        (void)slot->list->Close();
        slot->recording = false;
    }
    check(slot->allocator->Reset(), "CommandAllocator::Reset");
    check(slot->list->Reset(slot->allocator.Get(), nullptr), "CommandList::Reset");
    slot->recording = true;
    // Inference may have written our inputs earlier on this queue.
    record_uav_barrier(slot->list.Get());
    return *slot;
}

std::byte* Context::reserve_staging(Submission& submission, std::uint64_t bytes) const {
    if (submission.staging.size() < bytes) {
        submission.staging = {};
        submission.staging = create_storage_buffer(bytes, true);
    }
    return submission.staging.mapped_;
}

std::uint64_t Context::signal() const {
    check(queue_->Signal(fence_.Get(), last_fence_value_ + 1), "CommandQueue::Signal");
    return ++last_fence_value_;
}

void Context::submit(Submission& submission) const {
    submission.recording = false;
    check(submission.list->Close(), "CommandList::Close");
    ID3D12CommandList* const lists[]{submission.list.Get()};
    queue_->ExecuteCommandLists(1, lists);
    submission.fence_value = signal();
}

void Context::submit_and_wait(Submission& submission) const {
    submit(submission);
    wait_for(submission.fence_value);
}

void Context::wait_for(std::uint64_t value) const {
    // Short batches finish within a bounded spin, which avoids a thread wake-up.
    bool done = false;
    for (int spin = 0; spin < 1024 && !done; ++spin) {
        done = fence_->GetCompletedValue() >= value;
        if (!done) YieldProcessor();
    }
    bool late = false;
    if (!done) {
        check(fence_->SetEventOnCompletion(value, event_), "Fence::SetEventOnCompletion");
        // Never unwind while the queue still references resources. The worker
        // watchdog owns the hard deadline if the queue cannot drain.
        late = WaitForSingleObject(event_, 10'000) != WAIT_OBJECT_0;
        if (late) WaitForSingleObject(event_, INFINITE);
    }
    // Removal completes every fence with UINT64_MAX.
    if (fence_->GetCompletedValue() == std::numeric_limits<std::uint64_t>::max())
        check(DXGI_ERROR_DEVICE_REMOVED, "command execution");
    if (late) throw std::runtime_error("Direct3D 12 command execution timed out.");
}

void Context::wait_idle() const {
    const std::scoped_lock lock(mutex_);
    wait_for(signal());
}

void Context::upload(const Buffer& buffer, const void* data, std::size_t bytes, std::uint64_t offset) const {
    const std::scoped_lock lock(mutex_);
    Submission& submission = begin();
    std::memcpy(reserve_staging(submission, bytes), data, bytes);
    record_copy(submission.list.Get(), submission.staging.handle(), buffer.handle(), bytes, 0, offset);
    submission.target = buffer.resource_; // the caller may drop the buffer before the copy runs
    submit(submission);
}

void Context::download(const Buffer& buffer, void* data, std::size_t bytes, std::uint64_t offset) const {
    const std::scoped_lock lock(mutex_);
    Submission& submission = begin();
    const std::byte* staged = reserve_staging(submission, bytes);
    record_copy(submission.list.Get(), buffer.handle(), submission.staging.handle(), bytes, offset, 0);
    submit_and_wait(submission);
    std::memcpy(data, staged, bytes);
}

void Context::copy_buffer(ID3D12Resource* src, ID3D12Resource* dst, std::uint64_t bytes,
                          std::uint64_t src_offset, std::uint64_t dst_offset) const {
    if (bytes == 0) return;
    if (!src || !dst || src == dst) throw std::invalid_argument("Direct3D 12 copy needs two distinct buffers.");
    const std::uint64_t src_size = src->GetDesc().Width, dst_size = dst->GetDesc().Width;
    if (src_offset > src_size || bytes > src_size - src_offset ||
        dst_offset > dst_size || bytes > dst_size - dst_offset)
        throw std::invalid_argument("Direct3D 12 buffer copy exceeds buffer bounds.");
    const std::scoped_lock lock(mutex_);
    Submission& submission = begin();
    record_copy(submission.list.Get(), src, dst, bytes, src_offset, dst_offset);
    submit_and_wait(submission);
}

void Context::dispatch(std::span<const DispatchStep> steps, std::span<const Buffer> records,
                       const Buffer* readback, bool wait) const {
    if (!records.empty()) {
        const auto stride = records.front().size();
        if (!readback || readback->owner() != this || !stride || stride % 4 ||
            readback->size() / stride < records.size() || steps.empty())
            throw std::invalid_argument("Invalid Direct3D 12 status readback.");
        for (const auto& record : records)
            if (record.owner() != this || record.size() != stride || record.handle() == readback->handle())
                throw std::invalid_argument("Invalid Direct3D 12 status record.");
    }
    if (steps.empty()) return;
    for (const auto& step : steps) validate_step(this, step);

    // Clear every buffer that no earlier step touches up front, in one barrier
    // pair. Only a buffer reused within the batch needs its own clear in place.
    std::vector<const Buffer*> early;
    std::vector<bool> late(steps.size());
    for (std::size_t s = 0; s < steps.size(); ++s) {
        const Buffer* target = steps[s].zero_fill_before;
        if (!target || !target->valid()) continue;
        const auto touches = [&](const DispatchStep& step) {
            return (step.zero_fill_before && step.zero_fill_before->handle() == target->handle()) ||
                   std::ranges::any_of(step.storage_buffers,
                                       [&](const Buffer* b) { return b->handle() == target->handle(); });
        };
        if (std::ranges::any_of(steps.first(s), touches)) late[s] = true;
        else early.push_back(target);
    }

    const std::scoped_lock lock(mutex_);
    Submission& submission = begin();
    ID3D12GraphicsCommandList* list = submission.list.Get();
    record_zero_fill(list, zeros_.Get(), early);
    bool dispatched = false;
    for (std::size_t s = 0; s < steps.size(); ++s) {
        const auto& step = steps[s];
        if (late[s]) record_zero_fill(list, zeros_.Get(), std::span(&step.zero_fill_before, 1));
        if (step.groups_x == 0 || step.groups_y == 0 || step.groups_z == 0) continue;
        if (dispatched) record_uav_barrier(list);
        list->SetComputeRootSignature(step.pipeline->root_signature());
        list->SetPipelineState(step.pipeline->pipeline());
        UINT parameter = 0;
        if (!step.push_constants.empty())
            list->SetComputeRoot32BitConstants(parameter++, static_cast<UINT>(step.push_constants.size() / 4),
                                               step.push_constants.data(), 0);
        for (std::size_t i = 0; i < step.storage_buffers.size(); ++i)
            list->SetComputeRootUnorderedAccessView(
                parameter++, step.storage_buffers[i]->handle()->GetGPUVirtualAddress() +
                                 (step.offsets.empty() ? 0 : step.offsets[i]));
        list->Dispatch(step.groups_x, step.groups_y, step.groups_z);
        dispatched = true;
    }

    if (!records.empty()) {
        // A record may repeat, but a resource may appear only once per barrier call.
        std::vector<D3D12_RESOURCE_BARRIER> barriers;
        barriers.reserve(records.size() + 1);
        for (std::size_t i = 0; i < records.size(); ++i)
            if (std::ranges::none_of(records.first(i),
                                     [&](const Buffer& b) { return b.handle() == records[i].handle(); }))
                barriers.push_back(transition(records[i].handle(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                                              D3D12_RESOURCE_STATE_COPY_SOURCE));
        barriers.push_back(transition(readback->handle(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                                      D3D12_RESOURCE_STATE_COPY_DEST));
        record_barriers(list, barriers);
        std::uint64_t offset = 0;
        for (const auto& record : records) {
            list->CopyBufferRegion(readback->handle(), offset, record.handle(), 0, record.size());
            offset += record.size();
        }
        for (auto& barrier : barriers) std::swap(barrier.Transition.StateBefore, barrier.Transition.StateAfter);
        record_barriers(list, barriers);
    }
    if (wait) submit_and_wait(submission);
    else submit(submission);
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

} // namespace okuread::directml
