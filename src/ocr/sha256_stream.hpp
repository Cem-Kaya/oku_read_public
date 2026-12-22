#pragma once
// Incremental SHA-256 and random bytes from the operating system's
// cryptography library: CNG (BCrypt) on Windows, OpenSSL libcrypto on Linux.
// Every caller gets the same Sha256Stream interface and error wording.
#ifdef _WIN32
#include "bcrypt_sha256.hpp"

namespace okuread::detail {
inline void random_bytes(std::span<std::uint8_t> bytes) {
    checked_bcrypt(BCryptGenRandom(nullptr, bytes.data(), static_cast<ULONG>(bytes.size()),
                                   BCRYPT_USE_SYSTEM_PREFERRED_RNG));
}
} // namespace okuread::detail
#else
#include <okuread/ocr/artifacts.hpp>
#include <openssl/evp.h>
#include <sys/random.h>
#include <cerrno>
#include <span>
#include <stdexcept>

namespace okuread::detail {
[[noreturn]] inline void crypto_failed() { throw std::runtime_error("Local cryptographic operation failed."); }

struct Sha256Stream {
    EVP_MD_CTX* context{EVP_MD_CTX_new()};
    Sha256Stream() {
        if (!context || EVP_DigestInit_ex(context, EVP_sha256(), nullptr) != 1) {
            EVP_MD_CTX_free(context);
            crypto_failed();
        }
    }
    ~Sha256Stream() { EVP_MD_CTX_free(context); }
    Sha256Stream(const Sha256Stream&) = delete;
    Sha256Stream& operator=(const Sha256Stream&) = delete;
    void add(std::span<const std::byte> bytes) {
        if (!bytes.empty() && EVP_DigestUpdate(context, bytes.data(), bytes.size()) != 1) crypto_failed();
    }
    Digest finish() {
        Digest digest{};
        unsigned int length = 0;
        if (EVP_DigestFinal_ex(context, digest.data(), &length) != 1 || length != digest.size()) crypto_failed();
        return digest;
    }
};

inline void random_bytes(std::span<std::uint8_t> bytes) {
    while (!bytes.empty()) {
        const auto count = getrandom(bytes.data(), bytes.size(), 0);
        if (count < 0) {
            if (errno == EINTR) continue;
            crypto_failed();
        }
        bytes = bytes.subspan(static_cast<std::size_t>(count));
    }
}
} // namespace okuread::detail
#endif
