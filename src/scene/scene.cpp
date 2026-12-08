#include <okuread/scene/scene.hpp>
#include <algorithm>
#include <climits>
#include <cmath>
#include <stdexcept>
#include <tuple>

namespace okuread {
void Scene::open(std::uint64_t session, std::uint64_t policyValue, std::uint64_t model,
    std::vector<SceneMonitor> monitors, bool liveValue, bool privacyTrusted) {
    std::lock_guard lock(mutex_);
    if (!session || session <= session_ || monitors.empty()) throw std::invalid_argument("Scene needs a new session and monitors.");
    std::map<std::uint64_t,Monitor> next;
    for (const auto& m : monitors) {
        if (!m.id || !m.epoch || !m.bounds.valid() || next.contains(m.id)) throw std::invalid_argument("Invalid/duplicate monitor.");
        Monitor value; value.epoch = m.epoch; value.bounds = m.bounds;
        next.emplace(m.id,std::move(value));
    }
    monitors_ = std::move(next); masks_.clear();
    session_ = session; policy_ = policyValue; model_ = model;
    open_ = true; live_ = liveValue; suspended_ = !privacyTrusted;
}
void Scene::close() {
    std::lock_guard lock(mutex_);
    open_ = false; monitors_.clear(); masks_.clear();
}
void Scene::set_job(std::uint64_t monitor, std::uint64_t job) {
    std::lock_guard lock(mutex_);
    if (open_) {
        auto& m = monitors_.at(monitor);
        if (job <= m.job) throw std::invalid_argument("Job authority must advance.");
        m.job = job;
    }
}
bool Scene::observe(std::uint64_t monitor, std::uint64_t epoch, std::uint64_t source,
    std::uint64_t now, const std::vector<Rect>& changes, bool complete) {
    std::lock_guard lock(mutex_);
    const auto found = monitors_.find(monitor);
    if (!open_ || found == monitors_.end() || found->second.epoch != epoch) return false;
    auto& m = found->second;
    if (source <= m.observed) return false;
    m.observed = source; m.last_trust = now; m.healthy = true;
    if (!live_) return true;
    if (!complete || changes.size() + m.changes.size() > 128) {
        m.full_watermark = source; m.changes.clear(); m.lines.clear();
    } else {
        for (const auto& r : changes) {
            if (!r.valid()) continue;
            m.changes.push_back({r,source});
            std::erase_if(m.lines,[&](const auto& value) { return value.second.bounds.intersects(r); });
        }
    }
    return true;
}
bool Scene::eligible_locked(const Rect& bounds) const {
    if (!open_ || suspended_ || !bounds.valid()) return false;
    return std::none_of(masks_.begin(),masks_.end(),[&](const auto& mask) { return bounds.intersects(mask); });
}
bool Scene::eligible(const Rect& bounds) const { std::lock_guard lock(mutex_); return eligible_locked(bounds); }
std::optional<LineHandle> Scene::admit(const LineResult& line, bool allowRisk) {
    std::lock_guard lock(mutex_);
    const auto found = monitors_.find(line.monitor);
    if (!eligible_locked(line.bounds) || found == monitors_.end() || line.text.empty() || !line.id ||
        !std::isfinite(line.confidence) || line.confidence < 0.8 || line.confidence > 1.0 ||
        !line.strong_source || (line.high_risk && !allowRisk)) return {};
    auto& m = found->second;
    const Authority expected{session_,m.epoch,policy_,model_,m.job};
    const auto right = static_cast<std::int64_t>(line.bounds.x) + line.bounds.width - 1;
    const auto bottom = static_cast<std::int64_t>(line.bounds.y) + line.bounds.height - 1;
    if (line.authority != expected || (live_ && !m.healthy) || !line.source || line.source > m.observed ||
        line.verified_through < line.source || line.verified_through > m.observed ||
        !m.bounds.contains({line.bounds.x,line.bounds.y}) ||
        right > INT_MAX || bottom > INT_MAX || !m.bounds.contains({static_cast<int>(right),static_cast<int>(bottom)})) return {};
    auto watermark = m.full_watermark;
    for (const auto& change : m.changes) if (change.bounds.intersects(line.bounds)) watermark = std::max(watermark,change.source);
    if (live_ && line.verified_through < watermark) return {};
    const auto previous = m.lines.find(line.id);
    if (previous != m.lines.end()) {
        if (line.source < previous->second.source) return {};
        if (line.text == previous->second.text && line.bounds == previous->second.bounds && line.language == previous->second.language) {
            previous->second.source = line.source;
            return previous->second.handle;
        }
    }
    const LineHandle handle{session_,line.monitor,m.epoch,line.id,m.next_revision++};
    m.lines[line.id] = {handle,line.bounds,line.text,line.language,line.source};
    return handle;
}
void Scene::policy(std::uint64_t generation, std::vector<Rect> masks, bool suspend) {
    std::lock_guard lock(mutex_);
    if (generation <= policy_) throw std::invalid_argument("Privacy generation must advance.");
    policy_ = generation; masks_ = std::move(masks); suspended_ = suspend;
    for (auto& [id,m] : monitors_) {
        (void)id;
        std::erase_if(m.lines,[&](const auto& value) { return !eligible_locked(value.second.bounds); });
    }
}
bool Scene::quiet_proof(std::uint64_t monitor, std::uint64_t epoch, std::uint64_t observation,
    std::uint64_t now, bool qualified) {
    std::lock_guard lock(mutex_);
    const auto found = monitors_.find(monitor);
    if (!open_ || !live_ || !qualified || found == monitors_.end()) return false;
    auto& m = found->second;
    if (m.epoch != epoch || observation <= m.observed) return false;
    m.observed = observation; m.last_trust = now; m.healthy = true;
    return true;
}
void Scene::expire(std::uint64_t now, std::uint64_t limit) {
    std::lock_guard lock(mutex_);
    if (!open_ || !live_) return;
    for (auto& [id,m] : monitors_) {
        (void)id;
        if (now >= m.last_trust && now - m.last_trust >= limit) {
            m.lines.clear(); m.full_watermark = m.observed + 1; m.healthy = false;
        }
    }
}
std::optional<PublishedLine> Scene::resolve(LineHandle handle) const {
    std::lock_guard lock(mutex_);
    if (!open_ || handle.session != session_) return {};
    const auto monitor = monitors_.find(handle.monitor);
    if (monitor == monitors_.end() || monitor->second.epoch != handle.epoch) return {};
    const auto line = monitor->second.lines.find(handle.id);
    if (line == monitor->second.lines.end() || line->second.handle != handle || !eligible_locked(line->second.bounds)) return {};
    return line->second;
}
std::vector<PublishedLine> Scene::document() const {
    std::lock_guard lock(mutex_);
    std::vector<PublishedLine> result;
    for (const auto& [id,m] : monitors_) {
        (void)id;
        for (const auto& [line,value] : m.lines) { (void)line; if (eligible_locked(value.bounds)) result.push_back(value); }
    }
    // Stable spatial fallback. Column/script-aware ordering is a downstream gate.
    std::stable_sort(result.begin(),result.end(),[](const auto& a,const auto& b) {
        return std::tie(a.handle.monitor,a.bounds.y,a.bounds.x,a.handle.id) < std::tie(b.handle.monitor,b.bounds.y,b.bounds.x,b.handle.id);
    });
    return result;
}
bool Scene::live() const { std::lock_guard lock(mutex_); return open_ && live_; }
void PrivacyQueryGate::conservative() {
    masks_.clear(); suspended_ = !foreground_.has_value();
    if (foreground_) masks_.push_back(*foreground_);
}
void PrivacyQueryGate::focus(std::uint64_t generation, std::optional<Rect> foreground) {
    if (generation <= focus_) throw std::invalid_argument("Focus generation must advance.");
    focus_ = generation; foreground_ = foreground; conservative();
}
std::optional<PrivacyQueryGate::Ticket> PrivacyQueryGate::begin() {
    if (active_) return {};
    active_ = Ticket{focus_,++call_};
    return active_;
}
bool PrivacyQueryGate::finish(Ticket ticket, std::optional<Rect> password, bool trustworthy) {
    if (!active_ || *active_ != ticket) return false;
    active_.reset();
    if (ticket.focus != focus_ || !trustworthy) { conservative(); return false; }
    masks_.clear(); suspended_ = false;
    if (password) masks_.push_back(*password);
    return true;
}
void PrivacyQueryGate::timeout(Ticket ticket) { if (active_ && *active_ == ticket) conservative(); }
}
