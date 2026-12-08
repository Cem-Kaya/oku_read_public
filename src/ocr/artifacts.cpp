#include <okuread/ocr/artifacts.hpp>
#include <windows.h>
#include <bcrypt.h>
#include <algorithm>
#include <limits>
#include <stdexcept>

namespace okuread {
namespace {
void checked(NTSTATUS status) { if (status < 0) throw std::runtime_error("Local cryptographic operation failed."); }
struct Hash {
    BCRYPT_ALG_HANDLE algorithm{};
    BCRYPT_HASH_HANDLE hash{};
    std::vector<UCHAR> state;
    Hash() {
        checked(BCryptOpenAlgorithmProvider(&algorithm,BCRYPT_SHA256_ALGORITHM,nullptr,0));
        try {
            DWORD length = 0, returned = 0;
            checked(BCryptGetProperty(algorithm,BCRYPT_OBJECT_LENGTH,reinterpret_cast<PUCHAR>(&length),sizeof(length),&returned,0));
            state.resize(length);
            checked(BCryptCreateHash(algorithm,&hash,state.data(),length,nullptr,0,0));
        } catch (...) { BCryptCloseAlgorithmProvider(algorithm,0); throw; }
    }
    ~Hash() { if (hash) BCryptDestroyHash(hash); if (algorithm) BCryptCloseAlgorithmProvider(algorithm,0); }
    Hash(const Hash&) = delete;
    Hash& operator=(const Hash&) = delete;
    void add(std::span<const std::byte> bytes) {
        while (!bytes.empty()) {
            const auto count = static_cast<ULONG>(std::min<size_t>(bytes.size(),1024U * 1024U));
            checked(BCryptHashData(hash,reinterpret_cast<PUCHAR>(const_cast<std::byte*>(bytes.data())),count,0));
            bytes = bytes.subspan(count);
        }
    }
    Digest finish() { Digest d{}; checked(BCryptFinishHash(hash,d.data(),static_cast<ULONG>(d.size()),0)); return d; }
};
struct Handle {
    HANDLE value{INVALID_HANDLE_VALUE};
    explicit Handle(HANDLE h) : value(h) { }
    ~Handle() { if (value != INVALID_HANDLE_VALUE) CloseHandle(value); }
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
};
size_t entry_bytes(const ContentKey&, const CachedText& value) {
    return sizeof(ContentKey) + sizeof(CachedText) + 3 * sizeof(void*) + value.text.capacity() * sizeof(char16_t) + value.confidence.capacity() * sizeof(float);
}
}
Digest sha256(std::span<const std::byte> bytes) { Hash h; h.add(bytes); return h.finish(); }
FileDigest hash_file(const std::filesystem::path& path,std::uint64_t limit) {
    Handle file(CreateFileW(path.c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,
        FILE_FLAG_OPEN_REPARSE_POINT|FILE_FLAG_SEQUENTIAL_SCAN,nullptr));
    if(file.value==INVALID_HANDLE_VALUE)throw std::runtime_error("A required local OCR asset is missing or unavailable.");
    BY_HANDLE_FILE_INFORMATION info{};
    if(!GetFileInformationByHandle(file.value,&info) || (info.dwFileAttributes&(FILE_ATTRIBUTE_DIRECTORY|FILE_ATTRIBUTE_REPARSE_POINT)))
        throw std::runtime_error("OCR assets must be ordinary local files.");
    const auto size=(static_cast<std::uint64_t>(info.nFileSizeHigh)<<32)|info.nFileSizeLow;
    if(!size || size>limit)throw std::runtime_error("OCR asset exceeds its declared size limit.");
    Hash hash;
    std::vector<std::byte> buffer(static_cast<size_t>(std::min<std::uint64_t>(size,1024U*1024U)));
    std::uint64_t offset{};
    while(offset<size){
        DWORD count{};
        const auto requested=static_cast<DWORD>(std::min<std::uint64_t>(buffer.size(),size-offset));
        if(!ReadFile(file.value,buffer.data(),requested,&count,nullptr) || !count)
            throw std::runtime_error("Local OCR asset read failed.");
        hash.add(std::span(buffer.data(),count));offset+=count;
    }
    return {hash.finish(),size};
}
std::string hex_digest(const Digest& digest) {
    constexpr char digits[] = "0123456789abcdef";
    std::string result; result.reserve(64);
    for (const auto b : digest) { result.push_back(digits[b >> 4]); result.push_back(digits[b & 15]); }
    return result;
}
Digest parse_digest(const std::string& hex) {
    if (hex.size() != 64) throw std::invalid_argument("SHA-256 must contain 64 lowercase hex digits.");
    Digest result{};
    auto value = [](char c) -> unsigned {
        if (c >= '0' && c <= '9') return static_cast<unsigned>(c - '0');
        if (c >= 'a' && c <= 'f') return static_cast<unsigned>(c - 'a' + 10);
        throw std::invalid_argument("Invalid SHA-256 digit.");
    };
    for (size_t i = 0; i < 32; ++i) result[i] = static_cast<std::uint8_t>(16U * value(hex[i * 2]) + value(hex[i * 2 + 1]));
    return result;
}
namespace {
bool verify_artifact_once(const std::filesystem::path& path, const ArtifactIdentity& identity,
    std::uint64_t limit, DWORD& open_error) {
    open_error = ERROR_SUCCESS;
    if (!identity.size || identity.size > limit) return false;
    Handle file(CreateFileW(path.c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_SEQUENTIAL_SCAN,nullptr));
    if (file.value == INVALID_HANDLE_VALUE) { open_error = GetLastError(); return false; }
    BY_HANDLE_FILE_INFORMATION info{};
    if (!GetFileInformationByHandle(file.value,&info) || (info.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY))) return false;
    const auto size = (static_cast<std::uint64_t>(info.nFileSizeHigh) << 32) | info.nFileSizeLow;
    if (size != identity.size) return false;
    Hash hash;
    std::array<std::byte,65536> buffer{};
    std::uint64_t read = 0;
    while (read < size) {
        DWORD count = 0;
        if (!ReadFile(file.value,buffer.data(),static_cast<DWORD>(std::min<std::uint64_t>(buffer.size(),size - read)),&count,nullptr) || !count) return false;
        hash.add(std::span(buffer.data(),count)); read += count;
    }
    return hash.finish() == identity.content;
}
bool verify_published_artifact(const std::filesystem::path& path, const ArtifactIdentity& identity,
    std::uint64_t limit) {
    // A rename exposes its destination before MoveFileEx closes its DELETE
    // handle. Keep strict sharing and retry only that transient open failure;
    // invalid bytes, metadata, sizes and all other errors still fail at once.
    // https://devblogs.microsoft.com/oldnewthing/20211022-00/?p=105822
    const auto deadline = GetTickCount64() + 250;
    for (;;) {
        DWORD open_error{};
        if (verify_artifact_once(path,identity,limit,open_error)) return true;
        if (open_error != ERROR_SHARING_VIOLATION || GetTickCount64() >= deadline) return false;
        Sleep(1);
    }
}
}
bool verify_artifact(const std::filesystem::path& path, const ArtifactIdentity& identity, std::uint64_t limit) {
    DWORD open_error{};
    return verify_artifact_once(path,identity,limit,open_error);
}
Publication publish_artifact(const std::filesystem::path& root, const ArtifactIdentity& identity,
    std::span<const std::byte> bytes, std::uint64_t limit) {
    if (!identity.size || identity.size > limit || bytes.size() != identity.size || sha256(bytes) != identity.content) return Publication::refused;
    std::filesystem::create_directories(root);
    const auto attr = GetFileAttributesW(root.c_str());
    if (attr == INVALID_FILE_ATTRIBUTES || (attr & FILE_ATTRIBUTE_REPARSE_POINT)) return Publication::refused;
    // Recipe identifies runtime/GPU/profile/model; full content digest prevents
    // shortened-name collisions and separates different verified plan bytes.
    const auto name = hex_digest(identity.recipe) + "-" + hex_digest(identity.content) + ".plan";
    const auto destination = root / name;
    if (std::filesystem::exists(destination))
        return verify_published_artifact(destination,identity,limit) ? Publication::identical_destination : Publication::refused;
    std::array<std::uint8_t,32> nonce{};
    checked(BCryptGenRandom(nullptr,nonce.data(),static_cast<ULONG>(nonce.size()),BCRYPT_USE_SYSTEM_PREFERRED_RNG));
    const auto temporary = root / (hex_digest(nonce) + ".tmp");
    bool written = false;
    {
        Handle file(CreateFileW(temporary.c_str(),GENERIC_WRITE,0,nullptr,CREATE_NEW,FILE_ATTRIBUTE_TEMPORARY,nullptr));
        if (file.value == INVALID_HANDLE_VALUE) return Publication::refused;
        size_t offset = 0;
        while (offset < bytes.size()) {
            DWORD count = 0;
            const auto requested = static_cast<DWORD>(std::min<size_t>(bytes.size() - offset,1024U * 1024U));
            if (!WriteFile(file.value,bytes.data() + offset,requested,&count,nullptr) || count != requested) break;
            offset += count;
        }
        written = offset == bytes.size() && FlushFileBuffers(file.value);
    }
    if (written && MoveFileExW(temporary.c_str(),destination.c_str(),MOVEFILE_WRITE_THROUGH)) return Publication::created;
    // Only our own uniquely-created temporary file can be removed.
    DeleteFileW(temporary.c_str());
    return written && verify_published_artifact(destination,identity,limit) ? Publication::identical_destination : Publication::refused;
}
ContentCache::ContentCache(size_t entries, size_t bytes) : max_entries_(entries), max_bytes_(bytes) {
    if (!entries || !bytes) throw std::invalid_argument("Cache requires finite entry/byte limits.");
}
std::optional<CachedText> ContentCache::find(const ContentKey& key, const Digest& confirmed) {
    if (key.policy != policy_ || confirmed != key.pixels) return {};
    for (auto i = entries_.begin(); i != entries_.end(); ++i) if (i->key == key) {
        entries_.splice(entries_.begin(),entries_,i);
        return entries_.front().value;
    }
    return {};
}
bool ContentCache::put(ContentKey key, CachedText value) {
    if (key.policy != policy_) return false;
    const auto size = entry_bytes(key,value);
    if (size > max_bytes_) return false;
    for (auto i = entries_.begin(); i != entries_.end(); ++i) if (i->key == key) {
        bytes_ -= i->bytes; entries_.erase(i); break;
    }
    while (!entries_.empty() && (entries_.size() >= max_entries_ || bytes_ > max_bytes_ - size)) {
        bytes_ -= entries_.back().bytes; entries_.pop_back();
    }
    entries_.push_front({std::move(key),std::move(value),size}); bytes_ += size;
    return true;
}
void ContentCache::privacy_generation(std::uint64_t generation) {
    if (generation <= policy_) throw std::invalid_argument("Cache privacy generation must advance.");
    policy_ = generation; entries_.clear(); bytes_ = 0;
}
PrecisionChoice select_precision(unsigned major, Refusal refusal, bool fp32) {
    if (refusal == Refusal::device_fault || refusal == Refusal::uncertain_completion) return {Precision::unavailable,true};
    if (refusal == Refusal::corrupt_artifact) return {Precision::unavailable,false};
    if (major >= 8 && refusal == Refusal::none) return {Precision::bf16,false};
    return {fp32 ? Precision::fp32 : Precision::unavailable,false};
}
}
