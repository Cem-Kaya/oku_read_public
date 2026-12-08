#pragma once
// Test-broker/native-UI boundary. Only bounded metadata/text crosses these
// anonymous pipes. No captured pixels, files, capture API or input injection.
#include "source_lines.hpp"
#include <windows.h>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <optional>
#include <thread>

namespace okuread::reading_fixture {
inline constexpr std::uint32_t refresh_magic=0x3153524f; // ORS1
inline constexpr UINT refresh_message=WM_APP+131;
struct RefreshHeader {
    std::uint32_t magic{refresh_magic},kind{},bytes{},reserved{};
    std::uint64_t session{},request{};
};
static_assert(sizeof(RefreshHeader)==32);
struct RefreshUpdate {
    RefreshHeader header;
    SourceLines source;
    unsigned recognized{},uncertain{};
    bool transport_failed{};
    // In-process only: why a failed read failed (prototype::WorkflowFailure); 0 names no cause.
    std::uint8_t failure{};
    std::optional<std::wstring> document;
    unsigned document_words{},document_lines{};
    LARGE_INTEGER posted{}; // In-process QPC only; never part of either wire format.
};
struct RefreshEvent {
    RefreshHeader header;
    std::uint64_t source_window{}; // Privacy-query hint only; capture still covers every monitor.
};
inline bool refresh_read(HANDLE pipe,void* target,std::size_t bytes,const std::atomic_bool* stopped=nullptr) {
    auto* out=static_cast<std::byte*>(target);
    while(bytes) {
        if(stopped && stopped->load())return false;
        DWORD available{};
        if(!PeekNamedPipe(pipe,nullptr,0,nullptr,&available,nullptr))return false;
        if(!available) { Sleep(10);continue; }
        DWORD got{};
        if(!ReadFile(pipe,out,static_cast<DWORD>(std::min<std::size_t>(bytes,available)),&got,nullptr) || !got)return false;
        out+=got;bytes-=got;
    }
    return true;
}
inline RefreshUpdate read_refresh(HANDLE pipe,const std::atomic_bool* stopped=nullptr) {
    RefreshUpdate value;
    if(!refresh_read(pipe,&value.header,sizeof(value.header),stopped))throw std::runtime_error("Native refresh channel closed.");
    const auto& h=value.header;
    if(h.magic!=refresh_magic || h.reserved || !h.session || !h.request ||
       (h.kind!=1 && h.kind!=2) || (h.kind==2 && h.bytes) ||
       (h.kind==1 && (h.bytes<8 || h.bytes>maximum_source_batch_wire_bytes+8)))
        throw std::runtime_error("Invalid native refresh header.");
    if(h.kind==1) {
        std::vector<std::byte> payload(h.bytes);
        if(!refresh_read(pipe,payload.data(),payload.size(),stopped))throw std::runtime_error("Truncated native refresh.");
        std::memcpy(&value.recognized,payload.data(),4);std::memcpy(&value.uncertain,payload.data()+4,4);
        if(h.bytes>8)value.source=decode_source_lines(std::span(payload).subspan(8));
        unsigned shown{};for(const auto& line:value.source.lines)shown+=static_cast<unsigned>(line.words.size());
        if(value.recognized>65536 || value.recognized<shown || value.uncertain>value.recognized-shown)
            throw std::runtime_error("Invalid native refresh accounting.");
    }
    return value;
}
class RefreshStream {
    HANDLE input_{GetStdHandle(STD_INPUT_HANDLE)},output_{GetStdHandle(STD_OUTPUT_HANDLE)};
    HWND owner_{};
    std::atomic_bool stopped_{};
    std::mutex mutex_;
    std::condition_variable wake_;
    std::deque<RefreshEvent> outgoing_;
    std::deque<RefreshUpdate> incoming_;
    std::thread reader_,writer_;
public:
    explicit RefreshStream(HWND owner):owner_(owner) {
        reader_=std::thread([this] {
            try { while(!stopped_) {
                auto value=read_refresh(input_,&stopped_);
                { std::lock_guard lock(mutex_);if(incoming_.size()>=2)throw std::runtime_error("Native refresh queue is full.");incoming_.push_back(std::move(value)); }
                if(!PostMessageW(owner_,refresh_message,0,0))break;
            }}catch(...) {
                if(!stopped_) {
                    { std::lock_guard lock(mutex_);incoming_.clear();RefreshUpdate error;error.transport_failed=true;incoming_.push_back(std::move(error)); }
                    PostMessageW(owner_,refresh_message,0,0);
                }
            }
        });
        writer_=std::thread([this] {
            for(;;) {
                RefreshEvent value;
                { std::unique_lock lock(mutex_);wake_.wait(lock,[this]{return stopped_ || !outgoing_.empty();});
                  if(stopped_)return;value=outgoing_.front();outgoing_.pop_front(); }
                DWORD done{};
                if(!WriteFile(output_,&value.header,sizeof(value.header),&done,nullptr) || done!=sizeof(value.header))return;
                if(value.header.bytes &&
                   (!WriteFile(output_,&value.source_window,sizeof(value.source_window),&done,nullptr) || done!=sizeof(value.source_window)))return;
            }
        });
    }
    ~RefreshStream() {
        stopped_=true;wake_.notify_all();
        if(writer_.joinable()) { CancelSynchronousIo(static_cast<HANDLE>(writer_.native_handle()));writer_.join(); }
        if(reader_.joinable())reader_.join();
    }
    RefreshStream(const RefreshStream&)=delete;
    RefreshStream& operator=(const RefreshStream&)=delete;
    void send_event(unsigned kind,std::uint64_t session,std::uint64_t request,std::uint64_t source_window=0) {
        if((kind!=101 && kind!=103 && kind!=104) || !session || !request ||
           (kind==101 ? !source_window : source_window!=0))throw std::runtime_error("Invalid native refresh event.");
        std::lock_guard lock(mutex_);
        if(outgoing_.size()>=4)throw std::runtime_error("Native refresh events are not being drained.");
        outgoing_.push_back({{refresh_magic,kind,kind==101?8U:0U,0,session,request},source_window});wake_.notify_one();
    }
    std::optional<RefreshUpdate> take() {
        std::lock_guard lock(mutex_);if(incoming_.empty())return {};
        auto value=std::move(incoming_.front());incoming_.pop_front();return value;
    }
};
} // namespace okuread::reading_fixture
