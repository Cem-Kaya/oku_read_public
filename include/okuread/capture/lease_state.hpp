#pragma once
#include <cstdint>
#include <stdexcept>
#include <vector>

namespace okuread {
enum class LeasePhase { acquired, readers_open, readers_closed, join_pending, unmapped_complete, returned, quarantined };
// Executable specification for S11 ownership. Completion values must be actual
// per-reader receipts; callers cannot replace this with a highest-fence test.
class LeaseState {
public:
    void mapped() { require(LeasePhase::acquired); phase_ = LeasePhase::readers_open; }
    void reader(std::uint64_t stream) {
        require(LeasePhase::readers_open);
        for (const auto& r : readers_) if (r.id == stream) throw std::logic_error("Duplicate reader.");
        readers_.push_back({stream,false});
    }
    void close_readers() { require(LeasePhase::readers_open); phase_ = LeasePhase::readers_closed; }
    void completed(std::uint64_t stream) {
        if (phase_ != LeasePhase::readers_closed && phase_ != LeasePhase::join_pending) throw std::logic_error("Reader set is not closed.");
        for (auto& r : readers_) if (r.id == stream) { r.complete = true; return; }
        throw std::logic_error("Unknown completion.");
    }
    void joining() { require(LeasePhase::readers_closed); phase_ = LeasePhase::join_pending; }
    void unmap_completed() {
        require(LeasePhase::join_pending);
        for (const auto& r : readers_) if (!r.complete) throw std::logic_error("Outstanding reader.");
        phase_ = LeasePhase::unmapped_complete;
    }
    void return_frame() { require(LeasePhase::unmapped_complete); phase_ = LeasePhase::returned; }
    void quarantine() noexcept { if (phase_ != LeasePhase::returned) phase_ = LeasePhase::quarantined; }
    [[nodiscard]] LeasePhase phase() const noexcept { return phase_; }
private:
    void require(LeasePhase expected) const { if (phase_ != expected) throw std::logic_error("Invalid lease transition."); }
    struct Reader { std::uint64_t id; bool complete; };
    LeasePhase phase_{LeasePhase::acquired};
    std::vector<Reader> readers_;
};
}
