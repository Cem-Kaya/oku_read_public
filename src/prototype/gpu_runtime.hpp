#pragma once
#ifdef _WIN32
#include <windows.h>
#else
#include <cstdlib>
#endif
#include <cuda.h>
#include <cuda_runtime_api.h>
#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <span>
#include <stdexcept>
#include <type_traits>
#include <utility>
#include <new>

namespace okuread::prototype {
[[noreturn]] inline void gpu_fault(int error,const char* operation) {
    // Only the isolated worker/qualification process uses this policy. Never
    // unwind GPU allocations with uncertain work; the shell reports the exit.
    std::fprintf(stderr,"{\"event\":\"worker_gpu_fault\",\"error\":%d,\"operation\":\"%s\"}\n",error,operation);
#ifdef _WIN32
    std::fflush(stderr);ExitProcess(3);
#else
    std::fflush(stderr);std::_Exit(3);
#endif
}
// Optional loading has no in-flight inference. Allocation refusal can unwind
// its new buffers; device/execution failures retain the fatal drain policy.
inline thread_local bool optional_model_allocation=false;
inline void check(cudaError_t result,const char* operation) {
    if(result==cudaErrorMemoryAllocation && optional_model_allocation){cudaGetLastError();throw std::bad_alloc();}
    if(result!=cudaSuccess)gpu_fault(static_cast<int>(result),operation);
}
inline void select_device(int device) {
    auto status=cuInit(0);if(status!=CUDA_SUCCESS)gpu_fault(static_cast<int>(status),"driver_init");
    unsigned flags{};int active{};
    status=cuDevicePrimaryCtxGetState(device,&flags,&active);
    if(status!=CUDA_SUCCESS)gpu_fault(static_cast<int>(status),"primary_context_state");
    if(!active) {
        status=cuDevicePrimaryCtxSetFlags(device,CU_CTX_SCHED_BLOCKING_SYNC);
        if(status!=CUDA_SUCCESS)gpu_fault(static_cast<int>(status),"blocking_context_policy");
    } else if((flags&CU_CTX_SCHED_MASK)!=CU_CTX_SCHED_BLOCKING_SYNC) {
        throw std::runtime_error("GPU context was initialized with an unsupported wait policy.");
    }
    check(cudaSetDevice(device),"select_device");
}
enum class StreamPriority { normal,highest };
class Stream {
public:
    explicit Stream(StreamPriority priority=StreamPriority::normal) {
        if(priority==StreamPriority::highest){
            int least{},greatest{};
            check(cudaDeviceGetStreamPriorityRange(&least,&greatest),"ocr_priority_range");
            check(cudaStreamCreateWithPriority(&stream_,cudaStreamNonBlocking,greatest),"create_high_priority_ocr_stream");
        }else check(cudaStreamCreateWithFlags(&stream_,cudaStreamNonBlocking),"create_ocr_stream");
        check(cudaEventCreateWithFlags(&done_,cudaEventDisableTiming|cudaEventBlockingSync),"create_blocking_completion");
    }
    ~Stream() { wait();check(cudaEventDestroy(done_),"destroy_completed_event");check(cudaStreamDestroy(stream_),"destroy_completed_stream"); }
    Stream(const Stream&)=delete;Stream& operator=(const Stream&)=delete;
    [[nodiscard]] cudaStream_t get() const noexcept { return stream_; }
    [[nodiscard]] std::uint64_t wait_count() const noexcept {return waits_;}
    void wait() const {
        ++waits_;
        check(cudaEventRecord(done_,stream_),"record_ocr_completion");
        check(cudaEventSynchronize(done_),"wait_ocr_completion");
        ++drained_;
    }
    // Changes whenever everything queued so far has finished.
    [[nodiscard]] std::uint64_t drained() const noexcept { return drained_; }
    // Waits for one recorded point of this stream, not for later queued work.
    void wait_for(cudaEvent_t event) const {
        ++waits_;
        check(cudaEventSynchronize(event),"wait_ocr_event");
    }
private:
    cudaStream_t stream_{};cudaEvent_t done_{};mutable std::uint64_t waits_{},drained_{};
};
template<class T> class DeviceBuffer {
public:
    ~DeviceBuffer() { if(data_)check(cudaFree(data_),"release_completed_buffer"); }
    DeviceBuffer()=default;DeviceBuffer(const DeviceBuffer&)=delete;DeviceBuffer& operator=(const DeviceBuffer&)=delete;
    T* reserve(size_t count) {
        if(count>limit/sizeof(T))throw std::length_error("GPU tensor exceeds the prototype's per-buffer cap.");
        if(count>capacity_) {
            if(data_)check(cudaFree(data_),"resize_completed_buffer");data_=nullptr;capacity_=0;
            const auto allocation=cudaMalloc(reinterpret_cast<void**>(&data_),count*sizeof(T));
            if(allocation==cudaErrorMemoryAllocation && optional_model_allocation){cudaGetLastError();throw std::bad_alloc();}
            check(allocation,"allocate_tensor");capacity_=count;
        }
        return data_;
    }
    [[nodiscard]] T* get() const noexcept { return data_; }
    [[nodiscard]] size_t bytes() const noexcept { return capacity_*sizeof(T); }
private:
    static constexpr size_t limit=512ULL*1024*1024;
    T* data_{};size_t capacity_{};
};
template<class T> class HostBuffer {
public:
    ~HostBuffer() { if(data_)check(cudaFreeHost(data_),"release_completed_numeric_buffer"); }
    HostBuffer()=default;HostBuffer(const HostBuffer&)=delete;HostBuffer& operator=(const HostBuffer&)=delete;
    T* reserve(size_t count) {
        if(count>8ULL*1024*1024/sizeof(T))throw std::length_error("Numeric output exceeds its bound.");
        if(count>capacity_) {
            if(data_)check(cudaFreeHost(data_),"resize_completed_numeric_buffer");data_=nullptr;capacity_=0;
            check(cudaHostAlloc(reinterpret_cast<void**>(&data_),count*sizeof(T),cudaHostAllocDefault),"allocate_numeric_buffer");capacity_=count;
        }
        return data_;
    }
    [[nodiscard]] T* get() const noexcept { return data_; }
private:T* data_{};size_t capacity_{};
};
// Sends small tables to the GPU through pinned memory. A copy from ordinary
// memory can keep the caller waiting for the work queued before it. The space
// is free again after each complete wait of the stream.
class Uploads {
public:
    void reserve() { (void)memory_.reserve(capacity); }
    // `from` may change as soon as this returns.
    template<class T> void copy(T* to,std::span<const std::type_identity_t<T>> from,const Stream& stream,const char* operation) {
        static_assert(std::is_trivially_copyable_v<T>);
        if(from.empty())return;
        if(drained_!=stream.drained()) { drained_=stream.drained();used_=0; }
        const auto bytes=from.size_bytes();
        const void* source=from.data();
        if(bytes<=capacity-used_) {
            source=std::memcpy(memory_.reserve(capacity)+used_,source,bytes);
            used_=std::min(capacity,used_+(bytes+63)/64*64);
        }
        check(cudaMemcpyAsync(to,source,bytes,cudaMemcpyHostToDevice,stream.get()),operation);
    }
private:
    static constexpr size_t capacity=4ULL*1024*1024;
    HostBuffer<std::byte> memory_;size_t used_{};std::uint64_t drained_{};
};
inline double elapsed_ms(std::chrono::steady_clock::time_point start) {
    return std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-start).count();
}
}
