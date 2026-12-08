#include "process_deadline.hpp"
#include <windows.h>

namespace okuread::prototype {
struct ProcessDeadline::Entry {
    HANDLE process{};std::chrono::steady_clock::time_point deadline;
    ~Entry() { if(process)CloseHandle(process); }
};
ProcessDeadline::ProcessDeadline():thread_([this] { run(); }) { }
ProcessDeadline::~ProcessDeadline() {
    { std::lock_guard lock(mutex_);stopping_=true;pending_.reset(); }changed_.notify_one();thread_.join();
}
bool ProcessDeadline::arm(std::uint32_t pid,std::chrono::milliseconds delay) noexcept {
    try {
        auto entry=std::make_shared<Entry>();entry->process=OpenProcess(PROCESS_TERMINATE|SYNCHRONIZE,FALSE,pid);
        if(!entry->process)return false;entry->deadline=std::chrono::steady_clock::now()+delay;
        { std::lock_guard lock(mutex_);pending_=std::move(entry); }changed_.notify_one();return true;
    }catch(...) { return false; }
}
void ProcessDeadline::cancel() noexcept { { std::lock_guard lock(mutex_);pending_.reset(); }changed_.notify_one(); }
void ProcessDeadline::run() noexcept {
    std::unique_lock lock(mutex_);
    while(!stopping_) {
        if(!pending_) { changed_.wait(lock,[this] { return stopping_ || pending_; });continue; }
        const auto entry=pending_;
        if(changed_.wait_until(lock,entry->deadline,[&] { return stopping_ || pending_!=entry; }))continue;
        pending_.reset();lock.unlock();
        if(WaitForSingleObject(entry->process,0)==WAIT_TIMEOUT && TerminateProcess(entry->process,124))++terminations_;
        lock.lock();
    }
}
}
