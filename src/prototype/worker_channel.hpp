#pragma once
#include "protocol.hpp"
#include <windows.h>
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <optional>
#include <thread>

namespace okuread::prototype {
inline bool exact_read(void* output,DWORD bytes) {
    auto* cursor=static_cast<std::byte*>(output);
    while(bytes) { DWORD n{};if(!ReadFile(GetStdHandle(STD_INPUT_HANDLE),cursor,bytes,&n,nullptr) || !n)return false;cursor+=n;bytes-=n; }return true;
}
class Channel {
public:
    void send(ipc::Kind kind,const ipc::Writer& writer) {
        const auto bytes=ipc::packet(kind,writer);std::lock_guard lock(mutex_);size_t offset{};
        while(offset<bytes.size()) {
            DWORD n{};if(!WriteFile(GetStdHandle(STD_OUTPUT_HANDLE),bytes.data()+offset,static_cast<DWORD>(bytes.size()-offset),&n,nullptr) || !n)ExitProcess(0);
            offset+=n;
        }
    }
    void message(ipc::Kind kind,RequestToken token,const std::string& text) { ipc::Writer w;w.token(token);w.text(text);send(kind,w); }
private:std::mutex mutex_;
};
struct Commands {
    std::mutex mutex;std::condition_variable cv;std::optional<ipc::Command> pending;
    std::atomic<std::uint64_t> generation{};std::atomic<bool> quit{},keep{true},keep_memory{},purge{},release_targets{};std::atomic<bool> extra_models{true};std::atomic<unsigned> budget_mib{1536};bool reconfigure{};RequestToken residency_token{};
    void read() {
        for(;;) {
            ipc::Header header{};if(!exact_read(&header,sizeof(header)))break;
            if(header.magic!=ipc::magic || header.bytes!=28)ExitProcess(2);
            std::array<std::byte,28> bytes{};if(!exact_read(bytes.data(),static_cast<DWORD>(bytes.size())))break;
            const auto cmd=ipc::command(static_cast<ipc::Kind>(header.kind),bytes);
            std::lock_guard lock(mutex);
            if(cmd.kind==ipc::Kind::quit) { ++generation;quit=true;pending.reset();cv.notify_one();return; }
            if(cmd.kind==ipc::Kind::cancel) {
                ++generation;purge=true;
                // In-flight work acknowledges its own cancellation after it
                // drains. A queued request still needs one terminal reply.
                if(pending) pending->kind=ipc::Kind::cancel;
            }
            // The overlay session ended (Close, Pause, desktop change or a
            // cancelled read): drop capture targets. Not a request; no reply.
            else if(cmd.kind==ipc::Kind::preload && cmd.parameter==0xf101) { release_targets=true; }
            else if(cmd.kind==ipc::Kind::residency) {
                const auto options=ipc::ResidencyOptions::decode(cmd.parameter);
                keep=options.gpu;keep_memory=options.memory;extra_models=options.extra_models;budget_mib=options.budget_mib;
                residency_token=cmd.token;reconfigure=true;
            } else { ++generation;pending=cmd; }
            cv.notify_one();
        }
        std::lock_guard lock(mutex);quit=true;++generation;pending.reset();cv.notify_one();
    }
};
// Do not leave a blocked pipe reader or a joinable thread on exit.
class CommandReader {
    Commands& commands_;
    std::thread input_;
public:
    explicit CommandReader(Commands& commands)
        : commands_(commands),input_([this] {try{commands_.read();}catch(...){ExitProcess(2);}}) {}
    ~CommandReader() {
        commands_.quit=true;
        ++commands_.generation;
        // CancelSynchronousIo can race the gap just before ReadFile.
        while(WaitForSingleObject(input_.native_handle(),1)==WAIT_TIMEOUT)
            CancelSynchronousIo(input_.native_handle());
        input_.join();
    }
};
}
