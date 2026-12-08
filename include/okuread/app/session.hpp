#pragma once
#include <cstdint>
#include <optional>

namespace okuread {
struct RequestToken {
    std::uint64_t session{}, request{};
    bool operator==(const RequestToken&) const = default;
};
enum class AppState { tray_ready, one_shot_running, snapshot_visible, continuous, unavailable, quitting };
enum class ModelState { unloaded, preparing, resident };
struct SessionEffects {
    std::optional<RequestToken> start;
    bool show{}, hide{}, cancel{}, close_capture{}, publish_snapshot{};
    bool prepare_models{}, unload_models{}, status_changed{};
};
// One owner/event thread calls this model. It never schedules timers or GPU work.
class Session {
public:
    [[nodiscard]] SessionEffects refresh();
    [[nodiscard]] SessionEffects set_continuous(bool enabled);
    [[nodiscard]] SessionEffects source_changed();
    [[nodiscard]] SessionEffects completed(RequestToken token, bool full_coverage, bool success = true);
    [[nodiscard]] SessionEffects close();
    [[nodiscard]] SessionEffects quit();
    [[nodiscard]] SessionEffects invalidate();
    [[nodiscard]] SessionEffects set_keep_models_ready(bool enabled);
    [[nodiscard]] SessionEffects prepare(bool explicit_request, bool game_active);
    [[nodiscard]] SessionEffects prepared(bool success);
    [[nodiscard]] SessionEffects memory_pressure();
    [[nodiscard]] SessionEffects residency_budget(bool available);
    [[nodiscard]] bool accepts(RequestToken token) const noexcept;
    // Also identifies queued requests that have no start effect yet. Callers
    // recheck this ticket after native/accessibility calls that may reenter.
    [[nodiscard]] RequestToken request_token() const noexcept { return {session_,request_}; }
    [[nodiscard]] AppState state() const noexcept { return state_; }
    [[nodiscard]] ModelState model_state() const noexcept { return model_; }
    [[nodiscard]] bool continuous() const noexcept { return continuous_; }
    [[nodiscard]] bool pending() const noexcept { return pending_; }
    [[nodiscard]] bool draining() const noexcept { return active_.has_value(); }
    [[nodiscard]] bool has_snapshot() const noexcept { return snapshot_; }
    [[nodiscard]] bool recurring_work_allowed() const noexcept;
private:
    void start_if_ready(SessionEffects& effects);
    AppState state_{AppState::tray_ready};
    ModelState model_{ModelState::unloaded};
    std::uint64_t session_{}, request_{};
    std::optional<RequestToken> active_;
    bool open_{}, continuous_{}, pending_{}, snapshot_{}, keep_ready_{true}, unload_after_drain_{}, budget_available_{};
};
}
