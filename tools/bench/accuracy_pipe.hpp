#pragma once
// Memory-only benchmark protocol. No capture, file paths or product logging.
#include <windows.h>
#include <array>
#include <charconv>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <string_view>
#include <vector>

namespace okuread::bench
{
using Size = std::uint32_t;
static_assert(sizeof(wchar_t) == 2);
using Clock = std::chrono::steady_clock;
using Latency = std::array<std::uint64_t, 2>;
inline std::uint64_t elapsed_ns(Clock::time_point start)
{
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - start).count());
}

inline bool parse_repeats(std::string_view value, Size &runs)
{
    const auto end = value.data() + value.size();
    const auto parsed = std::from_chars(value.data(), end, runs);
    return parsed.ec == std::errc{} && parsed.ptr == end && runs <= 50;
}

inline bool pipe_only()
{
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
    return GetFileType(GetStdHandle(STD_INPUT_HANDLE)) == FILE_TYPE_PIPE &&
           GetFileType(GetStdHandle(STD_OUTPUT_HANDLE)) == FILE_TYPE_PIPE;
}

inline void read_pipe(void *buffer, DWORD bytes)
{
    auto *out = static_cast<std::byte *>(buffer);
    while (bytes)
    {
        DWORD got{};
        if (!ReadFile(GetStdHandle(STD_INPUT_HANDLE), out, bytes, &got, nullptr) || !got)
            throw std::runtime_error("Truncated input");
        out += got;
        bytes -= got;
    }
}
inline void write_pipe(const void *buffer, DWORD bytes)
{
    if (!bytes) return;
    DWORD sent{};
    if (!WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), buffer, bytes, &sent, nullptr) || sent != bytes)
        throw std::runtime_error("Result pipe failed");
}

template<class T>
T read_value()
{
    T value{};
    read_pipe(&value, sizeof(value));
    return value;
}

inline Size read_count(Size magic)
{
    const auto header = read_value<std::array<Size, 2>>();
    if (header[0] != magic || !header[1] || header[1] > 224)
        throw std::runtime_error("Invalid fixture header");
    return header[1];
}

struct Image
{
    Size width{}, height{};
    std::vector<std::uint8_t> pixels;
};

inline Image read_image(std::uint64_t &remaining)
{
    const auto [width, height] = read_value<std::array<Size, 2>>();
    if (!width || !height || width > 8192 || height > 8192 || width * height > 16 * 1024 * 1024)
        throw std::runtime_error("Invalid fixture size");
    const Size bytes = width * height * 4;
    if (bytes > remaining) throw std::runtime_error("Fixture budget exceeded");
    remaining -= bytes;
    Image image{width, height, std::vector<std::uint8_t>(bytes)};
    read_pipe(image.pixels.data(), bytes);
    return image;
}
} // namespace okuread::bench
