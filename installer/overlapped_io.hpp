#pragma once
#include <windows.h>

namespace okuread::setup {
// Windows may still access the OVERLAPPED and its buffer after cancellation.
// Drain the exact operation before either stack allocation leaves its scope.
class PendingPipeIo final {
public:
    PendingPipeIo(HANDLE pipe,OVERLAPPED& operation,bool pending) noexcept
        :pipe_(pipe),operation_(&operation),pending_(pending){}
    ~PendingPipeIo(){
        if(pending_){
            CancelIoEx(pipe_,operation_);
            DWORD transferred{};
            (void)GetOverlappedResult(pipe_,operation_,&transferred,TRUE);
        }
    }
    PendingPipeIo(const PendingPipeIo&)=delete;
    PendingPipeIo& operator=(const PendingPipeIo&)=delete;
    void completed() noexcept{pending_=false;}
private:
    HANDLE pipe_;OVERLAPPED* operation_;bool pending_;
};
}
