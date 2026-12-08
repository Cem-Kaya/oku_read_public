#pragma once
#include <algorithm>
#include <chrono>
#include <optional>

namespace okuread::prototype
{
// Opt-in, one-shot policy. Time is supplied by the caller and this class starts
// no work. A new due time exists only after a request finished, so overdue
// time can never accumulate into a backlog. Nothing re-enables it but enable().
// Sub-second FPS choices limit start-to-start cadence, including read time;
// second-based choices retain their existing pause after completion. Zero
// requests the next read through the normal UI timer, without a busy loop.
class AutoRefreshPolicy
{
  public:
    using Clock = std::chrono::steady_clock;
    using Time = Clock::time_point;
    enum class Pause : unsigned
    {
        settings = 1,
        document = 2,
        user = 4,
        desktop = 8
    };
    void interval(std::chrono::milliseconds value, Time now) noexcept
    {
        if (value.count() < 0)
            return;
        interval_ = value;
        if (due_)
            due_ = now + interval_;
    }
    void enable(Time now) noexcept
    {
        enabled_ = true;
        arm(now);
    }
    void disable() noexcept
    {
        enabled_ = false;
        due_.reset();
    }
    void request_started(Time now) noexcept
    {
        busy_ = true;
        started_ = now;
        due_.reset();
    }
    // Returns true when this failure turned the policy off.
    bool request_finished(Time now, bool success) noexcept
    {
        busy_ = false;
        const auto started = started_;
        started_.reset();
        if (!enabled_)
            return false;
        if (!success)
        {
            disable();
            return true;
        }
        arm(now, started);
        return false;
    }
    void request_abandoned() noexcept { busy_ = false; started_.reset(); }
    // Resuming waits one full interval.
    void pause(Pause reason, bool active, Time now) noexcept
    {
        const auto bit = static_cast<unsigned>(reason);
        paused_ = active ? paused_ | bit : paused_ & ~bit;
        if (paused_)
            due_.reset();
        else
            arm(now);
    }
    // The tick found nothing readable; no capture ran.
    void skipped(Time now) noexcept { arm(now); }
    [[nodiscard]] std::optional<std::chrono::milliseconds> delay(Time now) const noexcept
    {
        if (!due_)
            return {};
        if (*due_ <= now)
            return std::chrono::milliseconds(0);
        return std::chrono::ceil<std::chrono::milliseconds>(*due_ - now);
    }
    // Consumes the one due request. It stays disarmed until the request ends.
    [[nodiscard]] bool take(Time now) noexcept
    {
        if (!enabled_ || busy_ || paused_ || !due_ || now < *due_)
            return false;
        due_.reset();
        return true;
    }
    [[nodiscard]] bool enabled() const noexcept { return enabled_; }
    [[nodiscard]] bool paused() const noexcept { return paused_ != 0; }
    [[nodiscard]] bool armed() const noexcept { return due_.has_value(); }

  private:
    void arm(Time now, std::optional<Time> started = {}) noexcept
    {
        if (enabled_ && !busy_ && !paused_ && !due_)
            due_ = started && interval_ < std::chrono::seconds(1)
                       ? std::max(now, *started + interval_)
                       : now + interval_;
    }
    std::chrono::milliseconds interval_{3000};
    std::optional<Time> due_, started_;
    unsigned paused_{};
    bool enabled_{}, busy_{};
};
// Screen readers hear a change of meaning, never the routine of each tick.
[[nodiscard]] constexpr bool speak_status(bool automatic, bool failed) noexcept
{
    return !automatic || failed;
}
} // namespace okuread::prototype
