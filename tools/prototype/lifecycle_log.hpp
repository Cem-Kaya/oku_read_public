#pragma once
#include <cstdio>
#include <share.h>

namespace okuread::prototype {
// A live numeric observer has one writer and concurrent read-only consumers.
// Secure freopen opens exclusively and prevents the launcher's readiness read.
class LifecycleLog {
    FILE* stream_{stdout};
public:
    LifecycleLog()=default;
    LifecycleLog(const LifecycleLog&)=delete;
    LifecycleLog& operator=(const LifecycleLog&)=delete;
    ~LifecycleLog() { if(stream_!=stdout)std::fclose(stream_); }
    bool open(const wchar_t* path) noexcept {
        const auto next=_wfsopen(path,L"wb",_SH_DENYWR);if(!next)return false;
        if(stream_!=stdout)std::fclose(stream_);stream_=next;return true;
    }
    FILE* stream() const noexcept { return stream_; }
};
}
