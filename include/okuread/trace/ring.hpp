#pragma once
#include <array>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <vector>

namespace okuread {
enum class TraceKind : std::uint32_t {
    request, acquire, map, reader, unmap, return_frame, quarantine,
    revoke, chunk, admission, defer, commit, uia, model, capacity, health
};
struct TraceRecord {
    std::uint64_t ticks{}, session{}, epoch{}, source{}, job{};
    TraceKind kind{};
    std::array<std::uint64_t,4> values{};
};
template<size_t Capacity = 4096> class TraceRing {
public:
    void enabled(bool value) noexcept { enabled_.store(value,std::memory_order_relaxed); }
    template<class Clock> void record(TraceRecord record, Clock&& now) {
        if (!enabled_.load(std::memory_order_relaxed)) return;
        record.ticks = now();
        std::lock_guard lock(mutex_);
        data_[next_ % Capacity] = record; ++next_;
    }
    [[nodiscard]] std::vector<TraceRecord> snapshot() const {
        std::lock_guard lock(mutex_);
        const auto count = next_ < Capacity ? next_ : Capacity;
        std::vector<TraceRecord> result; result.reserve(count);
        for (size_t i = 0; i < count; ++i) result.push_back(data_[(next_ - count + i) % Capacity]);
        return result;
    }
private:
    static_assert(Capacity > 0);
    std::atomic<bool> enabled_{};
    mutable std::mutex mutex_;
    std::array<TraceRecord,Capacity> data_{};
    size_t next_{};
};
}
