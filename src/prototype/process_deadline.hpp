#pragma once
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <thread>

namespace okuread::prototype {
// No Qt, COM or GUI messages. A process handle pins the target's identity.
class ProcessDeadline final {
public:
    ProcessDeadline();~ProcessDeadline();
    ProcessDeadline(const ProcessDeadline&)=delete;
    ProcessDeadline& operator=(const ProcessDeadline&)=delete;
    bool arm(std::uint32_t pid,std::chrono::milliseconds delay) noexcept;
    void cancel() noexcept;
    [[nodiscard]] unsigned terminations() const noexcept { return terminations_.load(); }
private:
    struct Entry;void run() noexcept;
    std::mutex mutex_;std::condition_variable changed_;std::shared_ptr<Entry> pending_;bool stopping_{};
    std::atomic<unsigned> terminations_{};std::thread thread_;
};
}
