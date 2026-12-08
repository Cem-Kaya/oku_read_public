#include "reader_gate.hpp"
#include <iostream>

namespace {
void checked(cudaError_t result,const char* operation) {
    if(result==cudaSuccess)return;
    std::cerr << "{\"event\":\"reader_gate_quarantine\",\"operation\":\"" << operation
        << "\",\"cuda_error\":" << static_cast<int>(result) << "}\n" << std::flush;
    ExitProcess(3);
}
}
ProbeReaderGate::ProbeReaderGate(ID3D11Texture2D* held) {
    winrt::com_ptr<ID3D11Device> device;held->GetDevice(device.put());
    auto device5=device.as<ID3D11Device5>();
    winrt::com_ptr<ID3D11DeviceContext> context;device->GetImmediateContext(context.put());
    context_=context.as<ID3D11DeviceContext4>();
    winrt::check_hresult(device5->CreateFence(0,D3D11_FENCE_FLAG_SHARED,__uuidof(ID3D11Fence),fence_.put_void()));
    winrt::check_hresult(fence_->CreateSharedHandle(nullptr,GENERIC_ALL,nullptr,&shared_));
    cudaExternalSemaphoreHandleDesc desc{};desc.type=cudaExternalSemaphoreHandleTypeD3D11Fence;desc.handle.win32.handle=shared_;
    checked(cudaImportExternalSemaphore(&semaphore_,&desc),"import_control_gate");
}
ProbeReaderGate::~ProbeReaderGate() { if(shared_)CloseHandle(shared_); }
void ProbeReaderGate::enqueue_wait(cudaStream_t stream) {
    cudaExternalSemaphoreWaitParams wait{};wait.params.fence.value=1;
    checked(cudaWaitExternalSemaphoresAsync(&semaphore_,&wait,1,stream),"wait_control_gate");
}
void ProbeReaderGate::release() noexcept {
    const auto signalled=context_->Signal(fence_.get(),1);
    if(FAILED(signalled)) {
        std::cerr << "{\"event\":\"reader_gate_quarantine\",\"hresult\":" << signalled << "}\n" << std::flush;
        ExitProcess(3);
    }
    context_->Flush();
}
void ProbeReaderGate::finish_after_join() {
    checked(cudaDestroyExternalSemaphore(semaphore_),"destroy_completed_control_gate");semaphore_=nullptr;
}
