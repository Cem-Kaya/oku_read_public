#include <okuread/analysis/scheduler.hpp>
#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <tuple>

namespace okuread {
Governor::Governor(std::array<StageBudget,static_cast<size_t>(Stage::count)> budgets, Tick now) {
    for (size_t i = 0; i < budgets.size(); ++i) {
        const auto& b = budgets[i];
        if (!std::isfinite(b.solo_us_per_second) || !std::isfinite(b.burst_us) || !std::isfinite(b.max_chunk_us) ||
            b.solo_us_per_second <= 0 || b.burst_us < 0 || b.max_chunk_us <= 0)
            throw std::invalid_argument("Every stage needs a finite service budget.");
        accounts_[i] = {b,b.burst_us,0,now};
    }
}
bool Governor::grant(Stage stage, double cost, Tick now) {
    auto& a = accounts_.at(static_cast<size_t>(stage));
    if (!std::isfinite(cost) || cost <= 0 || cost > a.budget.max_chunk_us || now < a.updated) return false;
    a.credits = std::min(a.budget.burst_us, a.credits + static_cast<double>(now - a.updated) / 1000000.0 * a.budget.solo_us_per_second * throttle_);
    a.updated = now;
    if (a.credits < 0) return false;
    a.credits -= cost; a.admitted += cost;
    return true;
}
void Governor::completion(Stage stage, double solo, double loaded) {
    (void)accounts_.at(static_cast<size_t>(stage));
    if (!std::isfinite(solo) || !std::isfinite(loaded) || solo <= 0 || loaded < 0) throw std::invalid_argument("Invalid completion interval.");
    const auto inflation = loaded / solo;
    if (inflation > 3) {
        recovering_ = 0;
        if (++slow_ >= 3) { throttle_ = std::max(0.25,throttle_ * 0.5); slow_ = 0; }
    } else if (inflation < 2) {
        slow_ = 0;
        if (++recovering_ >= 8) { throttle_ = std::min(1.0,throttle_ + 0.125); recovering_ = 0; }
    } else { slow_ = 0; recovering_ = 0; }
}
double Governor::balance(Stage stage) const { return accounts_.at(static_cast<size_t>(stage)).credits; }
double Governor::admitted(Stage stage) const { return accounts_.at(static_cast<size_t>(stage)).admitted; }
Ledger::Ledger(Tick ceiling, size_t maxTiles) : ceiling_(ceiling), max_tiles_(maxTiles) {
    if (!ceiling || !maxTiles) throw std::invalid_argument("Finite discovery ceiling and capacity required.");
}
void Ledger::add(TileKey key, Tick now) {
    if (entries_.contains(key)) return;
    if (entries_.size() >= max_tiles_) throw std::length_error("Coverage ledger full; monitor unavailable.");
    entries_.emplace(key,Obligation{key,1,now,now,3,0,Coverage::unread});
}
void Ledger::changed(TileKey key, std::uint64_t generation, unsigned priority, Tick now) {
    if (priority > 4) throw std::invalid_argument("Invalid priority.");
    auto& e = entries_.at(key);
    if (generation <= e.generation) return;
    if (e.state == Coverage::accepted || e.state == Coverage::inspected_empty) e.first_due = now;
    e.generation = generation; e.priority = priority; e.state = Coverage::changed;
    e.retry_at = now; e.backoff = 0;
}
std::optional<WorkGrant> Ledger::next(Tick now) {
    if (active_) return {};
    if (now < p0_updated_) throw std::invalid_argument("Non-monotonic scheduler clock.");
    p0_tokens_ = std::min(2.0,p0_tokens_ + static_cast<double>(now - p0_updated_) / 250000.0);
    p0_updated_ = now;
    auto best = entries_.end();
    const bool discoverySlot = regular_grants_ >= 4;
    auto rank = [&](const Obligation& e) {
        const bool aged = now >= e.first_due && now - e.first_due >= ceiling_;
        const bool explicitAllowed = e.priority == 0 && p0_tokens_ >= 1;
        const unsigned category = aged ? 0U : explicitAllowed ? 1U : discoverySlot ? 2U : 3U;
        // Aged/discovery grants use persistent due age before transient priority.
        const auto ageOrder = aged || discoverySlot ? e.first_due : Tick{};
        const unsigned priority = e.priority == 0 && !explicitAllowed ? 3 : e.priority;
        return std::tuple{category,ageOrder,priority,e.first_due,e.key};
    };
    for (auto i = entries_.begin(); i != entries_.end(); ++i) {
        const auto& e = i->second;
        if (e.state == Coverage::accepted || e.state == Coverage::inspected_empty || e.state == Coverage::unavailable || e.retry_at > now) continue;
        if (best == entries_.end() || rank(e) < rank(best->second)) best = i;
    }
    if (best == entries_.end()) return {};
    if (best->second.priority == 0 && p0_tokens_ >= 1 && !discoverySlot) p0_tokens_ -= 1;
    else if (discoverySlot) regular_grants_ = 0;
    else ++regular_grants_;
    active_ = WorkGrant{best->first,best->second.generation};
    return active_;
}
void Ledger::finish(WorkGrant grant, Coverage result, bool complete, Tick now) {
    if (!active_ || active_->key != grant.key || active_->generation != grant.generation) throw std::logic_error("Foreign chunk completion.");
    active_.reset();
    auto& e = entries_.at(grant.key);
    if (e.generation != grant.generation) return;
    if (complete && (result == Coverage::accepted || result == Coverage::inspected_empty)) {
        e.state = result; e.first_due = now; e.retry_at = now; e.backoff = 0;
    } else {
        e.state = result == Coverage::accepted || result == Coverage::inspected_empty ? Coverage::capacity_unresolved : result;
        if (result == Coverage::unstable) {
            e.backoff = std::min(8U,e.backoff + 1);
            e.retry_at = now + std::min<Tick>(ceiling_, 1000ULL << e.backoff);
        }
    }
}
void Ledger::cancel(WorkGrant grant) {
    if (!active_ || active_->key != grant.key || active_->generation != grant.generation) throw std::logic_error("Foreign cancellation.");
    active_.reset();
}
const Obligation& Ledger::get(TileKey key) const { return entries_.at(key); }
size_t Ledger::due_count() const noexcept {
    return static_cast<size_t>(std::count_if(entries_.begin(),entries_.end(),[](const auto& item) {
        return item.second.state != Coverage::accepted && item.second.state != Coverage::inspected_empty;
    }));
}
bool ChunkQueue::submit(JobDescriptor job) {
    if (!job.id || job.priority > 4) return false;
    if (pending_ && job.priority > pending_->priority) return false;
    pending_ = job;
    return true;
}
std::optional<JobDescriptor> ChunkQueue::start(Tick now) {
    if (active_ || !pending_) return {};
    if (now >= pending_->deadline) { pending_.reset(); return {}; }
    active_ = pending_; pending_.reset();
    return active_;
}
void ChunkQueue::completed(std::uint64_t id) {
    if (!active_ || active_->id != id) throw std::logic_error("Foreign queue completion.");
    active_.reset();
}
}
