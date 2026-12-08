// Adoption target: src/ocr/verified_file.cpp (oku_read_core).
#include <okuread/ocr/verified_file.hpp>
#include <windows.h>
#include <bcrypt.h>
#include <algorithm>
#include <atomic>
#include <thread>

namespace okuread {
namespace {
void checked(NTSTATUS status) {
    if (status < 0) throw std::runtime_error("Local cryptographic operation failed.");
}
struct StreamHash {
    BCRYPT_ALG_HANDLE algorithm{};
    BCRYPT_HASH_HANDLE hash{};
    std::vector<UCHAR> state;
    StreamHash() {
        checked(BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0));
        try {
            DWORD length = 0, returned = 0;
            checked(BCryptGetProperty(algorithm, BCRYPT_OBJECT_LENGTH, reinterpret_cast<PUCHAR>(&length),
                                      sizeof(length), &returned, 0));
            state.resize(length);
            checked(BCryptCreateHash(algorithm, &hash, state.data(), length, nullptr, 0, 0));
        } catch (...) {
            BCryptCloseAlgorithmProvider(algorithm, 0);
            throw;
        }
    }
    ~StreamHash() {
        if (hash) BCryptDestroyHash(hash);
        if (algorithm) BCryptCloseAlgorithmProvider(algorithm, 0);
    }
    StreamHash(const StreamHash&) = delete;
    StreamHash& operator=(const StreamHash&) = delete;
    void add(std::span<const std::byte> bytes) {
        while (!bytes.empty()) {
            const auto count = static_cast<ULONG>(std::min<size_t>(bytes.size(), 1024U * 1024U));
            checked(BCryptHashData(hash, reinterpret_cast<PUCHAR>(const_cast<std::byte*>(bytes.data())), count, 0));
            bytes = bytes.subspan(count);
        }
    }
    Digest finish() {
        Digest digest{};
        checked(BCryptFinishHash(hash, digest.data(), static_cast<ULONG>(digest.size()), 0));
        return digest;
    }
};

FileIdentity identity_of(HANDLE file) {
    BY_HANDLE_FILE_INFORMATION info{};
    if (!GetFileInformationByHandle(file, &info) ||
        (info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)))
        throw std::runtime_error("OCR assets must be ordinary local files.");
    FileIdentity identity;
    identity.size = (static_cast<std::uint64_t>(info.nFileSizeHigh) << 32) | info.nFileSizeLow;
    identity.volume_serial = info.dwVolumeSerialNumber;
    identity.file_index = (static_cast<std::uint64_t>(info.nFileIndexHigh) << 32) | info.nFileIndexLow;
    identity.write_time = static_cast<std::int64_t>(
        (static_cast<std::uint64_t>(info.ftLastWriteTime.dwHighDateTime) << 32) |
        info.ftLastWriteTime.dwLowDateTime);
    return identity;
}

HANDLE open_asset(const std::filesystem::path& path) {
    const auto file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                                  FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (file == INVALID_HANDLE_VALUE)
        throw std::runtime_error("A required local OCR asset is missing or unavailable.");
    return file;
}

struct Close {
    HANDLE file;
    ~Close() { CloseHandle(file); }
};

void check_cancel(const VerifyCancel& cancel) {
    if (cancel && cancel()) throw std::runtime_error("Asset verification cancelled.");
}

// After reading exactly identity.size bytes: the file must not have grown,
// and its identity must be unchanged. A writer that was already open before
// us (sharing modes cannot revoke it) is caught here or by the digest pin.
void check_stable(HANDLE file, const FileIdentity& before) {
    std::byte extra{};
    DWORD count{};
    if (!ReadFile(file, &extra, 1, &count, nullptr))
        throw std::runtime_error("Local OCR asset read failed.");
    if (count != 0 || !(identity_of(file) == before))
        throw std::runtime_error("Local OCR asset changed while it was being verified.");
}
VerifiedBytes read_contents(HANDLE file,std::uint64_t size_limit,const VerifyCancel& cancel,bool retain_bytes) {
    const auto before = identity_of(file);
    if (!before.size || before.size > size_limit)
        throw std::runtime_error("OCR asset exceeds its declared size limit.");
    VerifiedBytes result;
    result.identity = before;
    constexpr std::size_t chunk = 1024 * 1024;
    // Keep just one chunk for a digest-only receipt. For byte consumers,
    // ReadFile and the hash operate on the same owned snapshot.
    const auto buffer_size = retain_bytes ? before.size : std::min<std::uint64_t>(before.size,chunk);
#if SIZE_MAX < UINT64_MAX
    if (buffer_size > SIZE_MAX)
        throw std::runtime_error("OCR asset exceeds its declared size limit.");
#endif
    std::vector<std::byte> buffer(static_cast<std::size_t>(buffer_size));
    StreamHash hash;
    std::uint64_t offset = 0;
    while (offset < before.size) {
        check_cancel(cancel);
        DWORD count{};
        auto* destination = buffer.data() + (retain_bytes ? static_cast<std::size_t>(offset) : 0);
        const auto requested = static_cast<DWORD>(std::min<std::uint64_t>(chunk,before.size - offset));
        if (!ReadFile(file, destination, requested, &count, nullptr) || !count)
            throw std::runtime_error("Local OCR asset read failed.");
        hash.add(std::span(destination, count));
        offset += count;
    }
    check_stable(file, before);
    check_cancel(cancel);
    result.digest = hash.finish();
    if(retain_bytes)result.bytes = std::move(buffer);
    return result;
}
bool same_file(const std::filesystem::path& path,const FileIdentity& identity) {
    try {
        Close close{open_asset(path)};
        return identity_of(close.file)==identity;
    }catch(...){return false;}
}
} // namespace

VerifiedBytes read_verified(const std::filesystem::path& path, std::uint64_t size_limit,
                            const VerifyCancel& cancel) {
    Close close{open_asset(path)};
    return read_contents(close.file,size_limit,cancel,true);
}

ResidentVerifiedFile::ResidentVerifiedFile(const AssetRequest& request,const VerifyCancel& cancel) {
    const auto file=open_asset(request.path);
    try{verified_=read_contents(file,request.size_limit,cancel,request.retain_bytes);}
    catch(...){CloseHandle(file);throw;}
    handle_=file;
}
ResidentVerifiedFile::~ResidentVerifiedFile(){if(handle_)CloseHandle(static_cast<HANDLE>(handle_));}
bool ResidentVerifiedFile::path_still_same(const std::filesystem::path& path) const {
    return handle_ && same_file(path,verified_.identity);
}

HeldVerifiedFile::HeldVerifiedFile(const std::filesystem::path& path, std::uint64_t size_limit,
                                   const VerifyCancel& cancel) {
    const auto file = open_asset(path);
    try {
        const auto verified = read_contents(file,size_limit,cancel,false);
        identity_ = verified.identity;
        digest_ = verified.digest;
    } catch (...) {
        CloseHandle(file);
        throw;
    }
    handle_ = file; // stays open (deny-write) until close()/destruction
}
HeldVerifiedFile::~HeldVerifiedFile() { close(); }
void HeldVerifiedFile::close() noexcept {
    if (handle_) CloseHandle(static_cast<HANDLE>(handle_));
    handle_ = nullptr;
}
bool HeldVerifiedFile::path_still_same(const std::filesystem::path& path) const {
    return handle_ && same_file(path,identity_);
}

std::vector<VerifiedAsset> verify_assets(std::span<const AssetRequest> requests, const VerifyCancel& cancel) {
    std::vector<VerifiedAsset> results(requests.size());
    if (requests.empty()) return results;
    std::vector<std::exception_ptr> failures(requests.size());
    // A later failure may cancel later work, but must not cancel an earlier
    // request and turn its result into a scheduling-dependent cancel error.
    std::atomic<std::size_t> first_failure{requests.size()};
    std::atomic<std::size_t> next{};
    const auto worker = [&] {
        for (;;) {
            const auto index = next.fetch_add(1);
            if (index >= requests.size()) return;
            try {
                const auto cancelled = [&] { return index > first_failure.load() || (cancel && cancel()); };
                const auto& request = requests[index];
                if (request.retain_bytes) {
                    auto verified = read_verified(request.path, request.size_limit, cancelled);
                    results[index] = {verified.digest, verified.identity, std::move(verified.bytes)};
                } else {
                    HeldVerifiedFile held(request.path, request.size_limit, cancelled);
                    results[index] = {held.digest(), held.identity(), {}};
                    held.close();
                }
            } catch (...) {
                failures[index] = std::current_exception();
                auto earliest=first_failure.load();
                while(index<earliest && !first_failure.compare_exchange_weak(earliest,index)) {}
            }
        }
    };
    const auto threads = std::min<std::size_t>(requests.size(),
                                               std::max(1u, std::thread::hardware_concurrency()));
    // If creating a thread throws, already-created workers still join.
    std::vector<std::jthread> pool;
    pool.reserve(threads);
    for (std::size_t i = 0; i < threads; ++i) pool.emplace_back(worker);
    for (auto& thread : pool) thread.join();
    for (const auto& failure : failures)
        if (failure) std::rethrow_exception(failure);
    check_cancel(cancel);
    return results;
}
} // namespace okuread
