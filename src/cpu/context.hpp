#pragma once
#include <algorithm>
#include <cstddef>
#include <cstring>
#include <memory>
#include <stdexcept>
#include <thread>

namespace okuread::cpu {
class Context;
unsigned physical_threads() noexcept;

// Use the same budget throughout one worker lifetime. Leave at least an
// eighth of larger machines for foreground applications and accessibility.
constexpr unsigned thread_budget(unsigned cores) noexcept {
    return std::max(1u,cores-cores/8-unsigned(cores%8!=0));
}
static_assert(thread_budget(1)==1 && thread_budget(4)==3 && thread_budget(12)==10 &&
              thread_budget(16)==14 && thread_budget(32)==28 && thread_budget(64)==56);

// Page-local storage. Clearing on destruction covers failures and cancellation.
// Buffer owners are move-only and never reused across read requests.
class Buffer {
    struct Delete {
        std::size_t bytes{};
        void operator()(float* p) const noexcept;
    };
    const Context* owner_{};
    std::unique_ptr<float[], Delete> data_{nullptr, Delete{}};
public:
    Buffer() = default;
    Buffer(const Context* owner, std::size_t bytes)
        : owner_(owner), data_(new float[(bytes + 3) / 4], Delete{bytes}) {}
    float* handle() const noexcept { return data_.get(); }
    std::size_t size() const noexcept { return data_.get_deleter().bytes; }
    bool valid() const noexcept { return handle() != nullptr; }
    const Context* owner() const noexcept { return owner_; }
    void upload(const void* data, std::size_t bytes) const {
        if (!valid() || bytes > size()) throw std::out_of_range("CPU input size");
        std::memcpy(handle(), data, bytes);
    }
};

class Context {
public:
    const unsigned threads;
    explicit Context(unsigned requested)
        : threads(requested ? std::min(requested,thread_budget(physical_threads()))
                            : thread_budget(physical_threads())) {}
    Buffer create_storage_buffer(std::size_t bytes) const {
        if (!bytes || bytes > (1ULL << 30)) throw std::length_error("CPU buffer size");
        return {this, bytes};
    }
    unsigned batch_budget(unsigned) const noexcept { return threads; }
};
}
