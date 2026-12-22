#pragma once
// Adoption target: include/okuread/ocr/verified_file.hpp (oku_read_core).
// Sequencing-correct verified file reads for OCR assets. Every byte a caller
// consumes was read once, from one deny-write handle, and hashed whole; the
// file identity is re-checked after the read so a concurrent mutation fails
// verification instead of producing mixed bytes with a valid-looking receipt.
// Nothing here removes a check the baseline performs (hash_file,
// read_snapshot, plan filename + envelope + payload hashes all stay); it only
// lets independent verifications run concurrently and be cancelled between
// chunks. Error strings for the shared cases match src/ocr/artifacts.cpp and
// src/prototype/engine.cpp so user-visible failures do not change wording.
#include <okuread/ocr/artifacts.hpp>
#include <functional>
#include <optional>

namespace okuread {

struct FileIdentity {
    std::uint64_t size{};
#ifdef _WIN32
    std::uint32_t volume_serial{};
    std::uint64_t file_index{};
    std::int64_t write_time{}; // FILETIME ticks
#else
    std::uint64_t volume_serial{}; // st_dev
    std::uint64_t file_index{};    // inode number
    std::int64_t write_time{};     // st_mtim nanoseconds
    std::int64_t change_time{};    // st_ctim nanoseconds; no writer can set it
#endif
    bool operator==(const FileIdentity&) const = default;
};

struct VerifiedBytes {
    std::vector<std::byte> bytes; // the exact bytes that were hashed
    Digest digest{};
    FileIdentity identity{};
};

using VerifyCancel = std::function<bool()>;

struct AssetRequest {
    std::filesystem::path path;
    std::uint64_t size_limit{};
    bool retain_bytes{true}; // false: stream-hash only, bytes stay empty
};

// One ordinary local file, held against writes while reading (FILE_SHARE_READ,
// reparse points refused, same gates as hash_file). Reads the whole file into
// owned bytes, hashes those bytes, and verifies size/write-time/index are
// unchanged afterwards. Cancel is polled between 1 MiB chunks.
// Linux cannot deny writes: a final symbolic link is refused, and any change
// to the identity (including the status-change time) during the read fails
// verification. See src/ocr/posix_file.hpp.
[[nodiscard]] VerifiedBytes read_verified(const std::filesystem::path& path, std::uint64_t size_limit,
                                          const VerifyCancel& cancel = {});

// Hold the original deny-write handle from before hashing through last use.
// Byte consumers also keep the exact snapshot that was hashed. Source pin
// checks need only the digest and file identity.
class ResidentVerifiedFile final {
public:
    ResidentVerifiedFile(const std::filesystem::path& path,std::uint64_t size_limit,
                         const VerifyCancel& cancel={}):ResidentVerifiedFile(AssetRequest{path,size_limit},cancel){}
    explicit ResidentVerifiedFile(const AssetRequest& request,const VerifyCancel& cancel={});
    ~ResidentVerifiedFile();
    ResidentVerifiedFile(const ResidentVerifiedFile&)=delete;
    ResidentVerifiedFile& operator=(const ResidentVerifiedFile&)=delete;
    [[nodiscard]] std::span<const std::byte> bytes() const noexcept{return verified_.bytes;}
    [[nodiscard]] const Digest& digest() const noexcept{return verified_.digest;}
    [[nodiscard]] const FileIdentity& identity() const noexcept{return verified_.identity;}
    [[nodiscard]] bool path_still_same(const std::filesystem::path& path) const;
private:
#ifdef _WIN32
    void* handle_{};
#else
    int handle_{-1}; // file descriptor
#endif
    VerifiedBytes verified_;
};

// Streaming whole-file hash that keeps the deny-write handle open, for the
// TensorRT runtime: the caller loads the DLL while the handle is held, so the
// hashed file cannot be replaced between verification and LoadLibrary.
// On Linux the held descriptor keeps the hashed inode alive but does not deny
// writes; a loader must open the library through this descriptor and recheck
// identity(), not reopen the path.
class HeldVerifiedFile {
public:
    HeldVerifiedFile(const std::filesystem::path& path, std::uint64_t size_limit,
                     const VerifyCancel& cancel = {});
    ~HeldVerifiedFile();
    HeldVerifiedFile(const HeldVerifiedFile&) = delete;
    HeldVerifiedFile& operator=(const HeldVerifiedFile&) = delete;
    [[nodiscard]] const Digest& digest() const noexcept { return digest_; }
    [[nodiscard]] const FileIdentity& identity() const noexcept { return identity_; }
    // True while the path still names the same file object this handle holds.
    [[nodiscard]] bool path_still_same(const std::filesystem::path& path) const;
    void close() noexcept;

private:
    struct Impl;
#ifdef _WIN32
    void* handle_{}; // HANDLE, kept opaque to keep windows.h out of this header
#else
    int handle_{-1}; // file descriptor
#endif
    Digest digest_{};
    FileIdentity identity_{};
};

struct VerifiedAsset {
    Digest digest{};
    FileIdentity identity{};
    std::vector<std::byte> bytes; // empty unless retain_bytes was set
};

// Verifies every request concurrently (bounded worker pool), preserving each
// whole-file hash. Results are indexed like the requests. A failure cancels
// later requests at chunk boundaries, while earlier requests finish so the
// lowest-index failure is deterministic. Every worker joins before return.
[[nodiscard]] std::vector<VerifiedAsset> verify_assets(std::span<const AssetRequest> requests,
                                                       const VerifyCancel& cancel = {});
} // namespace okuread
