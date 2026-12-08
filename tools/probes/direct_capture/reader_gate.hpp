#pragma once
#include <d3d11_4.h>
#include <winrt/base.h>
#include <cuda_runtime_api.h>

// Research-only CPU-controlled fence. Queued readers cannot start until the
// source-changing callback finishes. Waiting consumes no busy-wait kernel.
class ProbeReaderGate {
public:
    explicit ProbeReaderGate(ID3D11Texture2D* held);
    ~ProbeReaderGate();
    ProbeReaderGate(const ProbeReaderGate&)=delete;
    ProbeReaderGate& operator=(const ProbeReaderGate&)=delete;
    void enqueue_wait(cudaStream_t stream);
    void release() noexcept;
    void finish_after_join();
private:
    winrt::com_ptr<ID3D11DeviceContext4> context_;
    winrt::com_ptr<ID3D11Fence> fence_;
    HANDLE shared_{};
    cudaExternalSemaphore_t semaphore_{};
};
