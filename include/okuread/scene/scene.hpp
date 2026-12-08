#pragma once
#include <okuread/display/geometry.hpp>
#include <cstdint>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace okuread {
struct Authority {
    std::uint64_t session{}, epoch{}, policy{}, model{}, job{};
    bool operator==(const Authority&) const = default;
};
struct LineHandle {
    std::uint64_t session{}, monitor{}, epoch{}, id{}, revision{};
    bool operator==(const LineHandle&) const = default;
};
struct LineResult {
    std::uint64_t monitor{}, id{}, source{}, verified_through{};
    Authority authority;
    Rect bounds;
    std::u16string text;
    std::string language;
    double confidence{};
    bool strong_source{}, high_risk{};
};
struct PublishedLine {
    LineHandle handle;
    Rect bounds;
    std::u16string text;
    std::string language;
    std::uint64_t source{};
};
struct SceneMonitor { std::uint64_t id{}, epoch{}; Rect bounds; };
// Serial publication gate shared by overlay, provider resolution and speech.
// Clients retain lightweight identities, never an authority-bearing old scene.
class Scene {
public:
    void open(std::uint64_t session, std::uint64_t policy, std::uint64_t model,
        std::vector<SceneMonitor> monitors, bool live, bool privacy_trusted = false);
    void close();
    void set_job(std::uint64_t monitor, std::uint64_t job);
    [[nodiscard]] bool observe(std::uint64_t monitor, std::uint64_t epoch, std::uint64_t source,
        std::uint64_t now, const std::vector<Rect>& changes, bool complete_metadata);
    [[nodiscard]] std::optional<LineHandle> admit(const LineResult& line, bool allow_high_risk = false);
    void policy(std::uint64_t generation, std::vector<Rect> masks, bool suspend);
    [[nodiscard]] bool eligible(const Rect& bounds) const;
    [[nodiscard]] bool quiet_proof(std::uint64_t monitor, std::uint64_t epoch,
        std::uint64_t observation, std::uint64_t now, bool backend_qualified);
    void expire(std::uint64_t now, std::uint64_t health_limit);
    [[nodiscard]] std::optional<PublishedLine> resolve(LineHandle handle) const;
    [[nodiscard]] std::vector<PublishedLine> document() const;
    [[nodiscard]] bool live() const;
private:
    struct Change { Rect bounds; std::uint64_t source; };
    struct Monitor {
        std::uint64_t epoch{}, observed{}, job{}, last_trust{}, full_watermark{}, next_revision{1};
        bool healthy{};
        Rect bounds;
        std::vector<Change> changes;
        std::map<std::uint64_t,PublishedLine> lines;
    };
    bool eligible_locked(const Rect&) const;
    mutable std::mutex mutex_;
    std::map<std::uint64_t,Monitor> monitors_;
    std::vector<Rect> masks_;
    std::uint64_t session_{}, policy_{}, model_{};
    bool open_{}, live_{}, suspended_{};
};
// One outstanding foreign call maximum. Expiry never grants a replacement while
// the original call may still be executing. Unknown focus fails closed.
class PrivacyQueryGate {
public:
    struct Ticket { std::uint64_t focus{}, call{}; bool operator==(const Ticket&) const = default; };
    void focus(std::uint64_t generation, std::optional<Rect> foreground);
    [[nodiscard]] std::optional<Ticket> begin();
    [[nodiscard]] bool finish(Ticket ticket, std::optional<Rect> password_rect, bool trustworthy);
    void timeout(Ticket ticket);
    [[nodiscard]] bool outstanding() const noexcept { return active_.has_value(); }
    [[nodiscard]] bool suspended() const noexcept { return suspended_; }
    [[nodiscard]] const std::vector<Rect>& masks() const noexcept { return masks_; }
private:
    void conservative();
    std::uint64_t focus_{}, call_{};
    std::optional<Rect> foreground_;
    std::optional<Ticket> active_;
    std::vector<Rect> masks_;
    bool suspended_{true};
};
}
