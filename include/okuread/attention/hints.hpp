#pragma once
#include <okuread/display/geometry.hpp>
#include <array>
#include <cstdint>
#include <mutex>
#include <optional>

namespace okuread {
enum class CoordinateConfidence { unknown, qualified_desktop };
struct AttentionPoint {
    Point desktop;
    CoordinateConfidence confidence{CoordinateConfidence::unknown};
    std::uint64_t display_epoch{}, observation{};
    [[nodiscard]] std::optional<Point> qualified(std::uint64_t current_epoch) const noexcept {
        if (confidence != CoordinateConfidence::qualified_desktop || current_epoch != display_epoch) return {};
        return desktop;
    }
};
enum class HintKind { foreground, focus, caret_location };
struct AttentionHint { HintKind kind{}; std::uint64_t window{}, object{}, sequence{}; };
// Hook callbacks only replace numeric hints. No COM/window inspection here.
class HintMailbox {
public:
    void push(AttentionHint hint) {
        std::lock_guard lock(mutex_);
        auto& slot = slots_.at(static_cast<unsigned>(hint.kind));
        if (!slot || slot->sequence < hint.sequence) slot = hint;
    }
    [[nodiscard]] std::array<std::optional<AttentionHint>,3> take() {
        std::lock_guard lock(mutex_);
        auto result=slots_; slots_={}; return result;
    }
private:
    std::mutex mutex_;
    std::array<std::optional<AttentionHint>,3> slots_{};
};
}
