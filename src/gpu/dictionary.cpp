#include "dictionary.hpp"
#include <okuread/ocr/artifacts.hpp>
#include <okuread/ocr/verified_file.hpp>
#include <cstring>

namespace okuread::gpu_ocr {
std::vector<std::string> load_verified_dictionary(const std::filesystem::path& path,
                                                  std::string_view expected_sha256,
                                                  unsigned expected_classes) {
    const auto verified = [&] {
        try { return read_verified(path, 2ULL * 1024 * 1024); }
        catch (const std::runtime_error& e) { throw ModelVerificationError(e.what()); }
    }();
    if (!expected_sha256.empty() && hex_digest(verified.digest) != expected_sha256) {
        throw ModelVerificationError("OCR dictionary digest mismatch.");
    }
    const auto& bytes = verified.bytes;
    if (bytes.size() < 12 || std::memcmp(bytes.data(), "ORDICT01", 8) != 0) {
        throw ModelVerificationError("OCR dictionary header is invalid.");
    }
    auto read_u32 = [&](std::size_t offset) -> std::uint32_t {
        if (offset > bytes.size() - 4) {
            throw ModelVerificationError("OCR dictionary is truncated.");
        }
        std::uint32_t value{};
        std::memcpy(&value, bytes.data() + offset, 4);
        return value;
    };
    const std::uint32_t count = read_u32(8);
    if (expected_classes > 0 && count != expected_classes) {
        throw ModelVerificationError("OCR dictionary class count mismatch.");
    }
    std::vector<std::string> result;
    result.reserve(count);
    std::size_t offset = 12;
    for (std::uint32_t i = 0; i < count; ++i) {
        const std::uint32_t len = read_u32(offset);
        offset += 4;
        if (len > 64 || len > bytes.size() - offset || (len == 0 && i != 0)) {
            throw ModelVerificationError("OCR dictionary token is invalid.");
        }
        result.emplace_back(reinterpret_cast<const char*>(bytes.data() + offset), len);
        offset += len;
    }
    if (offset != bytes.size() || result.empty() || result.back() != " ") {
        throw ModelVerificationError("OCR dictionary termination is invalid.");
    }
    return result;
}

} // namespace okuread::gpu_ocr
