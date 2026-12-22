#pragma once
// POSIX primitives for verified local asset files (Linux builds).
//
// Linux has no deny-write share mode, so a reader cannot stop another writer.
// Instead every read is checked twice: the file must be an ordinary file
// reached without a final symbolic link, and its identity (device, inode,
// size, modification and status-change times) must be unchanged after the
// last byte, with no byte beyond the declared size. Bytes that consumers keep
// are the exact bytes that were hashed. Installed models are protected by
// living in a root-owned, read-only location.
#ifndef _WIN32
#include <okuread/ocr/verified_file.hpp>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <stdexcept>

namespace okuread::detail {
// One owned file descriptor.
struct Descriptor {
    int value{-1};
    Descriptor() = default;
    explicit Descriptor(int descriptor) noexcept : value(descriptor) {}
    ~Descriptor() { reset(); }
    Descriptor(const Descriptor&) = delete;
    Descriptor& operator=(const Descriptor&) = delete;
    Descriptor(Descriptor&& other) noexcept : value(other.release()) {}
    Descriptor& operator=(Descriptor&& other) noexcept {
        if (this != &other) {
            reset();
            value = other.release();
        }
        return *this;
    }
    [[nodiscard]] explicit operator bool() const noexcept { return value >= 0; }
    int release() noexcept {
        const auto descriptor = value;
        value = -1;
        return descriptor;
    }
    void reset() noexcept {
        if (value >= 0) ::close(value);
        value = -1;
    }
};

// Opens an existing file read-only without following a final symbolic link,
// relative to `directory` (AT_FDCWD for the working directory). O_NONBLOCK
// keeps a FIFO from blocking the open; it is rejected afterwards because it is
// not an ordinary file. Returns -1 and leaves errno set.
inline int open_read_only_at(int directory, const char* name) noexcept {
    int descriptor;
    do descriptor = ::openat(directory, name, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NOCTTY | O_NONBLOCK);
    while (descriptor < 0 && errno == EINTR);
    return descriptor;
}
inline int open_read_only(const std::filesystem::path& path) noexcept {
    return open_read_only_at(AT_FDCWD, path.c_str());
}

inline std::int64_t nanoseconds(const timespec& value) noexcept {
    return static_cast<std::int64_t>(value.tv_sec) * 1'000'000'000LL + value.tv_nsec;
}

// Identity of an open descriptor, or nothing when it is not an ordinary file.
[[nodiscard]] inline bool ordinary_identity(int descriptor, FileIdentity& identity) noexcept {
    struct stat info{};
    if (::fstat(descriptor, &info) != 0 || !S_ISREG(info.st_mode) || info.st_size < 0) return false;
    identity.size = static_cast<std::uint64_t>(info.st_size);
    identity.volume_serial = static_cast<std::uint64_t>(info.st_dev);
    identity.file_index = static_cast<std::uint64_t>(info.st_ino);
    identity.write_time = nanoseconds(info.st_mtim);
    identity.change_time = nanoseconds(info.st_ctim);
    return true;
}

// Reads up to `count` bytes, retrying interrupted calls. Returns the number
// read (0 at end of file) or -1 on failure.
inline std::ptrdiff_t read_some(int descriptor, std::byte* destination, std::size_t count) noexcept {
    for (;;) {
        const auto result = ::read(descriptor, destination, count);
        if (result >= 0 || errno != EINTR) return result;
    }
}

inline std::ptrdiff_t write_some(int descriptor, const std::byte* source, std::size_t count) noexcept {
    for (;;) {
        const auto result = ::write(descriptor, source, count);
        if (result >= 0 || errno != EINTR) return result;
    }
}
} // namespace okuread::detail
#endif
