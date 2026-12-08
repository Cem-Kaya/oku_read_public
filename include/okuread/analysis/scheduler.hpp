#pragma once
#include <array>
#include <cstdint>
#include <map>
#include <optional>
#include <vector>

namespace okuread {
using Tick = std::uint64_t; // caller-supplied monotonic microseconds
enum class Stage : unsigned { capture, analysis, verification, ocr, composition, preparation, count };
struct StageBudget { double solo_us_per_second{}, burst_us{}, max_chunk_us{}; };
class Governor {
public:
    explicit Governor(std::array<StageBudget,static_cast<size_t>(Stage::count)> budgets, Tick now = 0);
    [[nodiscard]] bool grant(Stage stage, double estimated_solo_us, Tick now);
    void completion(Stage stage, double estimated_solo_us, double loaded_interval_us);
    [[nodiscard]] double balance(Stage stage) const;
    [[nodiscard]] double throttle() const noexcept { return throttle_; }
    [[nodiscard]] double admitted(Stage stage) const;
private:
    struct Account { StageBudget budget; double credits{}, admitted{}; Tick updated{}; };
    std::array<Account,static_cast<size_t>(Stage::count)> accounts_{};
    double throttle_{1};
    unsigned slow_{}, recovering_{};
};
struct TileKey {
    std::uint64_t monitor{}, tile{};
    auto operator<=>(const TileKey&) const = default;
};
enum class Coverage { unread, changed, unstable, accepted, inspected_empty, capacity_unresolved, unavailable };
struct Obligation {
    TileKey key;
    std::uint64_t generation{};
    Tick first_due{}, retry_at{};
    unsigned priority{3}, backoff{};
    Coverage state{Coverage::unread};
};
struct WorkGrant { TileKey key; std::uint64_t generation{}; };
// The ledger outlives pending descriptors. Incomplete/capacity results retain age.
class Ledger {
public:
    explicit Ledger(Tick discovery_ceiling_us, size_t max_tiles = 65536);
    void add(TileKey key, Tick now);
    void changed(TileKey key, std::uint64_t generation, unsigned priority, Tick now);
    [[nodiscard]] std::optional<WorkGrant> next(Tick now);
    void finish(WorkGrant grant, Coverage result, bool complete, Tick now);
    void cancel(WorkGrant grant);
    [[nodiscard]] const Obligation& get(TileKey key) const;
    [[nodiscard]] size_t due_count() const noexcept;
    [[nodiscard]] bool active() const noexcept { return active_.has_value(); }
private:
    std::map<TileKey,Obligation> entries_;
    std::optional<WorkGrant> active_;
    Tick ceiling_, p0_updated_{};
    double p0_tokens_{2};
    size_t max_tiles_;
    unsigned regular_grants_{};
};
struct JobDescriptor { std::uint64_t id{}; unsigned priority{}; Tick deadline{}; };
class ChunkQueue {
public:
    [[nodiscard]] bool submit(JobDescriptor job);
    [[nodiscard]] std::optional<JobDescriptor> start(Tick now);
    void completed(std::uint64_t id);
    void cancel_pending() noexcept { pending_.reset(); }
    [[nodiscard]] bool active() const noexcept { return active_.has_value(); }
private:
    std::optional<JobDescriptor> active_, pending_;
};
}
