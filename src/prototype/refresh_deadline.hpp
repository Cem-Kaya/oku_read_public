#pragma once
#include <okuread/app/session.hpp>
#include <cstdint>
#include <optional>

namespace okuread::prototype
{
// KillTimer cannot retract a WM_TIMER already in the queue. Give each read
// and each setup phase a fresh timer ID, above the strip's fixed IDs (1-10).
class RefreshDeadline
{
  public:
    [[nodiscard]] std::uintptr_t arm(RequestToken token) noexcept
    {
        token_ = token;
        if (++id_ < first_id)
            id_ = first_id;
        return id_;
    }
    [[nodiscard]] std::uintptr_t clear() noexcept
    {
        const auto id = token_ ? id_ : 0;
        token_.reset();
        return id;
    }
    [[nodiscard]] std::optional<RequestToken> expired(std::uintptr_t id, std::optional<RequestToken> active) const noexcept
    {
        return id == id_ && token_ == active ? token_ : std::nullopt;
    }

  private:
    static constexpr std::uintptr_t first_id = 256;
    std::optional<RequestToken> token_;
    std::uintptr_t id_{first_id - 1};
};
} // namespace okuread::prototype
