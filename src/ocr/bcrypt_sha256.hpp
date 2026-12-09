#pragma once
#include <okuread/ocr/artifacts.hpp>
#include <windows.h>
#include <bcrypt.h>
#include <algorithm>
#include <span>
#include <stdexcept>
#include <vector>

namespace okuread::detail {
inline void checked_bcrypt(NTSTATUS status) {
    if (status < 0) throw std::runtime_error("Local cryptographic operation failed.");
}

struct Sha256Stream {
    BCRYPT_ALG_HANDLE algorithm{};
    BCRYPT_HASH_HANDLE hash{};
    std::vector<UCHAR> state;
    Sha256Stream() {
        checked_bcrypt(BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0));
        try {
            DWORD length = 0, returned = 0;
            checked_bcrypt(BCryptGetProperty(algorithm, BCRYPT_OBJECT_LENGTH, reinterpret_cast<PUCHAR>(&length),
                                             sizeof(length), &returned, 0));
            state.resize(length);
            checked_bcrypt(BCryptCreateHash(algorithm, &hash, state.data(), length, nullptr, 0, 0));
        } catch (...) {
            BCryptCloseAlgorithmProvider(algorithm, 0);
            throw;
        }
    }
    ~Sha256Stream() {
        if (hash) BCryptDestroyHash(hash);
        if (algorithm) BCryptCloseAlgorithmProvider(algorithm, 0);
    }
    Sha256Stream(const Sha256Stream&) = delete;
    Sha256Stream& operator=(const Sha256Stream&) = delete;
    void add(std::span<const std::byte> bytes) {
        while (!bytes.empty()) {
            const auto count = static_cast<ULONG>(std::min<size_t>(bytes.size(), 1024U * 1024U));
            checked_bcrypt(BCryptHashData(hash, reinterpret_cast<PUCHAR>(const_cast<std::byte*>(bytes.data())), count, 0));
            bytes = bytes.subspan(count);
        }
    }
    Digest finish() {
        Digest digest{};
        checked_bcrypt(BCryptFinishHash(hash, digest.data(), static_cast<ULONG>(digest.size()), 0));
        return digest;
    }
};
} // namespace okuread::detail
