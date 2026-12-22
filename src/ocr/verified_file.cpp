// Adoption target: src/ocr/verified_file.cpp (oku_read_core).
#include <okuread/ocr/verified_file.hpp>
#include "sha256_stream.hpp"
#ifndef _WIN32
#include "posix_file.hpp"
#endif
#include <algorithm>
#include <atomic>
#include <thread>

namespace okuread {
namespace {
using StreamHash = detail::Sha256Stream;

#ifdef _WIN32
using NativeFile = HANDLE;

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

void close_file(HANDLE file) noexcept { CloseHandle(file); }

std::uint32_t read_chunk(HANDLE file, std::byte* destination, std::uint32_t requested) {
    DWORD count{};
    if (!ReadFile(file, destination, requested, &count, nullptr))
        throw std::runtime_error("Local OCR asset read failed.");
    return count;
}
#else
using NativeFile = int;

FileIdentity identity_of(int file) {
    FileIdentity identity;
    if (!detail::ordinary_identity(file, identity))
        throw std::runtime_error("OCR assets must be ordinary local files.");
    return identity;
}

int open_asset(const std::filesystem::path& path) {
    const auto file = detail::open_read_only(path);
    if (file < 0) {
        // O_NOFOLLOW reports a final symbolic link as ELOOP, which Windows
        // reports as a reparse point: not an ordinary local file.
        if (errno == ELOOP) throw std::runtime_error("OCR assets must be ordinary local files.");
        throw std::runtime_error("A required local OCR asset is missing or unavailable.");
    }
    return file;
}

void close_file(int file) noexcept { ::close(file); }

std::uint32_t read_chunk(int file, std::byte* destination, std::uint32_t requested) {
    const auto count = detail::read_some(file, destination, requested);
    if (count < 0) throw std::runtime_error("Local OCR asset read failed.");
    return static_cast<std::uint32_t>(count);
}
#endif

struct Close {
    NativeFile file;
    ~Close() { close_file(file); }
};

void check_cancel(const VerifyCancel& cancel) {
    if (cancel && cancel()) throw std::runtime_error("Asset verification cancelled.");
}

// After reading exactly identity.size bytes: the file must not have grown,
// and its identity must be unchanged. A writer that was already open before
// us (sharing modes cannot revoke it) is caught here or by the digest pin.
void check_stable(NativeFile file, const FileIdentity& before) {
    std::byte extra{};
    if (read_chunk(file, &extra, 1) != 0 || !(identity_of(file) == before))
        throw std::runtime_error("Local OCR asset changed while it was being verified.");
}
VerifiedBytes read_contents(NativeFile file,std::uint64_t size_limit,const VerifyCancel& cancel,bool retain_bytes) {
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
        auto* destination = buffer.data() + (retain_bytes ? static_cast<std::size_t>(offset) : 0);
        const auto requested = static_cast<std::uint32_t>(std::min<std::uint64_t>(chunk,before.size - offset));
        const auto count = read_chunk(file, destination, requested);
        if (!count)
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

#ifdef _WIN32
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
#else
ResidentVerifiedFile::ResidentVerifiedFile(const AssetRequest& request,const VerifyCancel& cancel) {
    detail::Descriptor file(open_asset(request.path));
    verified_=read_contents(file.value,request.size_limit,cancel,request.retain_bytes);
    handle_=file.release();
}
ResidentVerifiedFile::~ResidentVerifiedFile(){if(handle_>=0)::close(handle_);}
bool ResidentVerifiedFile::path_still_same(const std::filesystem::path& path) const {
    return handle_>=0 && same_file(path,verified_.identity);
}
#endif

#ifdef _WIN32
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
#else
HeldVerifiedFile::HeldVerifiedFile(const std::filesystem::path& path, std::uint64_t size_limit,
                                   const VerifyCancel& cancel) {
    detail::Descriptor file(open_asset(path));
    const auto verified = read_contents(file.value,size_limit,cancel,false);
    identity_ = verified.identity;
    digest_ = verified.digest;
    handle_ = file.release(); // keeps the hashed inode until close()/destruction
}
HeldVerifiedFile::~HeldVerifiedFile() { close(); }
void HeldVerifiedFile::close() noexcept {
    if (handle_ >= 0) ::close(handle_);
    handle_ = -1;
}
bool HeldVerifiedFile::path_still_same(const std::filesystem::path& path) const {
    return handle_ >= 0 && same_file(path,identity_);
}
#endif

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
