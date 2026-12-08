#include <okuread/app/session.hpp>

namespace okuread {
void Session::start_if_ready(SessionEffects& e) {
    if (!open_ || active_ || !pending_ || state_ == AppState::quitting) return;
    pending_ = false;
    active_ = RequestToken{session_,request_};
    e.start = active_;
    state_ = continuous_ ? AppState::continuous : AppState::one_shot_running;
    e.status_changed = true;
}
SessionEffects Session::refresh() {
    SessionEffects e;
    if (state_ == AppState::quitting) return e;
    if (!open_) {
        open_ = true; continuous_ = false; snapshot_ = false; ++session_;
        e.show = true;
    }
    ++request_; pending_ = true;
    start_if_ready(e);
    return e;
}
SessionEffects Session::set_continuous(bool enabled) {
    SessionEffects e;
    if (!open_ || state_ == AppState::quitting || continuous_ == enabled) return e;
    continuous_ = enabled;
    e.status_changed = true;
    if (enabled) {
        state_ = AppState::continuous;
        if (!active_) { ++request_; pending_ = true; start_if_ready(e); }
    } else {
        pending_ = false;
        // The submitted chunk drains and may complete the current snapshot.
        e.close_capture = !active_;
        state_ = active_ ? AppState::one_shot_running : snapshot_ ? AppState::snapshot_visible : AppState::unavailable;
    }
    return e;
}
SessionEffects Session::source_changed() {
    SessionEffects e;
    if (!recurring_work_allowed()) return e;
    // Changes during an active pass are ledger obligations, not parallel jobs.
    if (!pending_) { if (!active_) ++request_; pending_ = true; }
    start_if_ready(e);
    return e;
}
bool Session::accepts(RequestToken token) const noexcept {
    return open_ && state_ != AppState::quitting && token.session == session_ && token.request == request_;
}
bool Session::recurring_work_allowed() const noexcept {
    return open_ && continuous_ && state_ == AppState::continuous;
}
SessionEffects Session::completed(RequestToken token, bool full, bool success) {
    SessionEffects e;
    if (!active_ || *active_ != token) return e;
    const bool accepted = accepts(token);
    active_.reset();
    if (accepted && success && full) {
        snapshot_ = true; e.publish_snapshot = true;
        state_ = continuous_ ? AppState::continuous : AppState::snapshot_visible;
        e.status_changed = true;
    } else if (accepted && (!success || !full)) {
        state_ = AppState::unavailable; continuous_ = false; pending_ = false;
        e.status_changed = true;
    } else if (open_ && !pending_ && !continuous_) {
        state_ = snapshot_ ? AppState::snapshot_visible : AppState::unavailable;
        e.status_changed = true;
    }
    if (unload_after_drain_) {
        e.unload_models = model_ == ModelState::resident;
        if (model_ != ModelState::preparing) model_ = ModelState::unloaded;
        unload_after_drain_ = false;
    }
    if (pending_ && request_ == token.request) ++request_;
    start_if_ready(e);
    e.close_capture = !active_ && !recurring_work_allowed();
    return e;
}
SessionEffects Session::close() {
    SessionEffects e;
    if (state_ == AppState::quitting) return e;
    // Revocation precedes the caller's hide and asynchronous GPU drain.
    ++session_; ++request_; open_ = false; pending_ = false; continuous_ = false; snapshot_ = false;
    state_ = AppState::tray_ready;
    e.hide = true; e.cancel = active_.has_value(); e.close_capture = !active_; e.status_changed = true;
    return e;
}
SessionEffects Session::quit() {
    auto e = close();
    state_ = AppState::quitting; keep_ready_ = false;
    unload_after_drain_ = active_.has_value();
    e.unload_models = !active_ && model_ == ModelState::resident;
    if (!active_ && model_ != ModelState::preparing) model_ = ModelState::unloaded;
    return e;
}
SessionEffects Session::invalidate() {
    SessionEffects e;
    if (!open_ || state_ == AppState::quitting) return e;
    ++request_; pending_ = false; continuous_ = false; snapshot_ = false; state_ = AppState::unavailable;
    e.hide = true; e.cancel = active_.has_value(); e.close_capture = !active_; e.status_changed = true;
    return e;
}
SessionEffects Session::set_keep_models_ready(bool enabled) {
    SessionEffects e;
    keep_ready_ = enabled;
    if (enabled && budget_available_) unload_after_drain_ = false;
    if (!enabled) {
        unload_after_drain_ = active_.has_value();
        if (!active_ && model_ == ModelState::resident) { model_ = ModelState::unloaded; e.unload_models = true; }
    }
    return e;
}
SessionEffects Session::prepare(bool explicit_request, bool game_active) {
    SessionEffects e;
    if (state_ == AppState::quitting || !budget_available_ || model_ != ModelState::unloaded || active_ || (game_active && !explicit_request)) return e;
    model_ = ModelState::preparing; e.prepare_models = true; e.status_changed = true;
    return e;
}
SessionEffects Session::prepared(bool success) {
    SessionEffects e;
    if (model_ != ModelState::preparing) return e;
    model_ = success && keep_ready_ && budget_available_ && state_ != AppState::quitting ? ModelState::resident : ModelState::unloaded;
    e.unload_models = success && model_ == ModelState::unloaded;
    e.status_changed = true;
    return e;
}
SessionEffects Session::memory_pressure() {
    return residency_budget(false);
}
SessionEffects Session::residency_budget(bool available) {
    SessionEffects e;
    budget_available_ = available;
    if (available) { if (keep_ready_) unload_after_drain_ = false; return e; }
    unload_after_drain_ = active_.has_value();
    if (!active_ && model_ == ModelState::resident) { model_ = ModelState::unloaded; e.unload_models = true; e.status_changed = true; }
    return e;
}
}
