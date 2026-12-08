#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <list>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace okuread {
using Digest = std::array<std::uint8_t,32>;
[[nodiscard]] Digest sha256(std::span<const std::byte> bytes);
struct FileDigest { Digest content{};std::uint64_t size{}; };
// Nonempty ordinary local file, held against writes while hashing. Bounded
// streaming storage avoids retaining a second full model/runtime image.
[[nodiscard]] FileDigest hash_file(const std::filesystem::path& path,std::uint64_t size_limit);
[[nodiscard]] std::string hex_digest(const Digest& digest);
[[nodiscard]] Digest parse_digest(const std::string& hex);
struct ArtifactIdentity {
    Digest recipe{}, content{};
    std::uint64_t size{};
};
enum class Publication { created, identical_destination, refused };
// No network calls; explicit installer/preparation supplies pinned bytes.
[[nodiscard]] Publication publish_artifact(const std::filesystem::path& root,
    const ArtifactIdentity& identity, std::span<const std::byte> bytes, std::uint64_t size_limit);
[[nodiscard]] bool verify_artifact(const std::filesystem::path& path,
    const ArtifactIdentity& identity, std::uint64_t size_limit);

struct ContentKey {
    Digest pixels{}, recipe{}, model{}, dictionary{}, geometry{};
    std::uint64_t policy{};
    unsigned width{}, height{}, scale{}, format{}, white_recipe{}, sampler_version{}, canvas{}, group{};
    bool operator==(const ContentKey&) const = default;
};
struct CachedText { std::u16string text; std::vector<float> confidence; };
class ContentCache {
public:
    ContentCache(size_t entries, size_t bytes);
    // Strong current-source confirmation is distinct from the dictionary key.
    [[nodiscard]] std::optional<CachedText> find(const ContentKey& key, const Digest& confirmed_source);
    [[nodiscard]] bool put(ContentKey key, CachedText value);
    void privacy_generation(std::uint64_t generation);
    [[nodiscard]] size_t bytes() const noexcept { return bytes_; }
    [[nodiscard]] size_t size() const noexcept { return entries_.size(); }
private:
    struct Entry { ContentKey key; CachedText value; size_t bytes; };
    size_t max_entries_, max_bytes_, bytes_{};
    std::uint64_t policy_{};
    std::list<Entry> entries_;
};
enum class Precision { bf16, fp32, unavailable };
enum class Refusal { none, unsupported_architecture, unsupported_bf16, missing_verified_artifact, corrupt_artifact, device_fault, uncertain_completion };
struct PrecisionChoice { Precision precision; bool retire_epoch; };
// Tier stays fixed. A device fault never becomes a precision fallback.
[[nodiscard]] PrecisionChoice select_precision(unsigned compute_major, Refusal refusal, bool same_tier_fp32_verified);
}
