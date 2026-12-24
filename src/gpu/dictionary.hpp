#pragma once
#include <filesystem>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace okuread::gpu_ocr {
struct ModelVerificationError : std::runtime_error {
    using std::runtime_error::runtime_error;
};

// Pinned SHA-256 of the shipped ORDICT01 OCR dictionary (matches engine.cpp).
inline constexpr std::string_view kPinnedDictionarySha256 =
    "81cd1b0b70ba51cf7e7706cb9835c2b781f22f6b647863d4cd31b2c389ee787a";

// Loads the pinned ORDICT01 OCR dictionary (18,710 classes, final entry space)
// using okuread::read_verified().
[[nodiscard]] std::vector<std::string> load_verified_dictionary(
    const std::filesystem::path& path,
    std::string_view expected_sha256 = kPinnedDictionarySha256,
    unsigned expected_classes = 18710);

} // namespace okuread::gpu_ocr
