#pragma once
// XDG Base Directory path resolution and private application-directory opening
// for Linux (Omarchy / WSL).
//
// Rules (per XDG Base Directory Spec & decision 0028):
//  - Pure resolver takes explicit environment values so unit tests never touch
//    the owner's real $HOME or $XDG_* directories.
//  - Empty or relative XDG_*_HOME values are ignored (fall back to $HOME defaults).
//  - Embedded NUL bytes are always rejected; any ".." component in HOME or an
//    absolute XDG_*_HOME value is rejected BEFORE normalization.
//  - Models belong in data_dir (XDG_DATA_HOME/okuread), never cache_dir.
//  - Parent directories (e.g. ~/.config) may be user-managed symlinks; newly
//    created parent components use mode 0700; OkuRead's own leaf directory is
//    opened with O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC and verified to be owned
//    by geteuid() with exact mode 0700.
//  - Installed-layout paths remain refused on Linux until an Arch package design
//    is approved (decision 0028).
#include "process.hpp"
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <pwd.h>
#include <stdexcept>
#include <string>
#include <string_view>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

namespace okuread::linux_platform {

struct XdgEnv {
    std::string home;
    std::string config_home;
    std::string cache_home;
    std::string data_home;
};

struct XdgPaths {
    std::filesystem::path config_dir; // settings (XDG_CONFIG_HOME/okuread)
    std::filesystem::path cache_dir;  // disposable cache (XDG_CACHE_HOME/okuread)
    std::filesystem::path data_dir;   // local OCR models & assets (XDG_DATA_HOME/okuread)
};

namespace detail {

inline bool has_nul(std::string_view raw) noexcept {
    return raw.find('\0') != std::string_view::npos;
}

// Inspect raw path string BEFORE normalization so ".." segments cannot hide.
inline bool has_parent_traversal(std::string_view raw) noexcept {
    std::size_t pos = 0;
    while (pos <= raw.size()) {
        std::size_t slash = raw.find('/', pos);
        if (slash == std::string_view::npos) slash = raw.size();
        const std::string_view part = raw.substr(pos, slash - pos);
        if (part == "..") return true;
        if (slash == raw.size()) break;
        pos = slash + 1;
    }
    return false;
}

inline bool is_safe_absolute_dir(std::string_view raw) noexcept {
    if (raw.empty() || raw.front() != '/' || has_nul(raw)) return false;
    return !has_parent_traversal(raw);
}

inline bool is_valid_leaf_name(std::string_view name) noexcept {
    return !name.empty() && !has_nul(name) &&
           name.find('/') == std::string_view::npos &&
           name != "." && name != "..";
}

inline std::filesystem::path resolve_base(std::string_view xdg_var,
                                          const std::filesystem::path& home_path,
                                          std::string_view default_rel) {
    if (has_nul(xdg_var)) {
        throw std::invalid_argument("XDG base directory contains embedded NUL.");
    }
    // Per XDG Base Directory Spec, empty or relative XDG_*_HOME values are
    // ignored and fall back to $HOME defaults (even if they contain "..").
    if (xdg_var.empty() || xdg_var.front() != '/') {
        return home_path / default_rel;
    }
    if (has_parent_traversal(xdg_var)) {
        throw std::invalid_argument("Absolute XDG base directory contains '..' traversal.");
    }
    return std::filesystem::path(xdg_var);
}

// Create missing components of `parent_dir` with mode 0700 without touching
// existing directories (which may be user-managed symlinks such as ~/.config).
inline void ensure_parent_dirs_0700(const std::filesystem::path& parent_dir) {
    std::filesystem::path cur;
    for (const auto& part : parent_dir) {
        cur /= part;
        if (cur == "/" || cur.empty()) continue;
        struct stat st{};
        if (::stat(cur.c_str(), &st) == 0) {
            if (!S_ISDIR(st.st_mode)) {
                throw std::runtime_error("Parent XDG component is not a directory.");
            }
            continue;
        }
        if (::mkdir(cur.c_str(), 0700) != 0 && errno != EEXIST) {
            throw std::runtime_error(std::string("Cannot create parent XDG directory: ") +
                                     std::strerror(errno));
        }
    }
}

} // namespace detail

inline XdgPaths resolve_xdg_paths(const XdgEnv& env, std::string_view app_name = "okuread") {
    if (!detail::is_safe_absolute_dir(env.home)) {
        throw std::invalid_argument("HOME must be an absolute path without NUL or '..' traversal.");
    }
    if (!detail::is_valid_leaf_name(app_name)) {
        throw std::invalid_argument("Invalid application directory name.");
    }
    const std::filesystem::path home_path(env.home);
    return {
        detail::resolve_base(env.config_home, home_path, ".config") / app_name,
        detail::resolve_base(env.cache_home, home_path, ".cache") / app_name,
        detail::resolve_base(env.data_home, home_path, ".local/share") / app_name,
    };
}

inline XdgEnv read_xdg_env() {
    auto get_env = [](const char* name) -> std::string {
        const char* val = std::getenv(name);
        return val ? std::string(val) : std::string{};
    };
    XdgEnv env{
        get_env("HOME"),
        get_env("XDG_CONFIG_HOME"),
        get_env("XDG_CACHE_HOME"),
        get_env("XDG_DATA_HOME"),
    };
    if (env.home.empty()) {
        long bufsize = ::sysconf(_SC_GETPW_R_SIZE_MAX);
        if (bufsize < 0 || bufsize > 65536) bufsize = 4096;
        std::vector<char> buf(static_cast<std::size_t>(bufsize));
        struct passwd pwd{};
        struct passwd* result = nullptr;
        if (::getpwuid_r(::geteuid(), &pwd, buf.data(), buf.size(), &result) == 0 &&
            result != nullptr && result->pw_dir != nullptr && result->pw_dir[0] == '/') {
            env.home = result->pw_dir;
        }
    }
    return env;
}

// Opens or creates OkuRead's private application directory (e.g. paths.config_dir)
// with exact mode 0700. Parent directories (such as a dotfiles-symlinked ~/.config)
// may be symlinks; newly created parent directories get mode 0700. The leaf
// directory itself is opened via openat(..., O_NOFOLLOW) and verified to be a
// real directory owned by geteuid() with exact mode 0700.
inline UniqueFd open_private_app_dir(const std::filesystem::path& app_dir) {
    const std::string raw = app_dir.string();
    if (!detail::is_safe_absolute_dir(raw)) {
        throw std::invalid_argument("Application directory must be an absolute path without NUL or '..'.");
    }
    // Strip trailing slashes so filename() / parent_path() split cleanly.
    std::string trimmed = raw;
    while (trimmed.size() > 1 && trimmed.back() == '/') trimmed.pop_back();
    const std::filesystem::path clean_path(trimmed);
    const std::filesystem::path parent_dir = clean_path.parent_path();
    const std::string leaf = clean_path.filename().string();
    if (parent_dir.empty() || !detail::is_valid_leaf_name(leaf)) {
        throw std::invalid_argument("Invalid application directory path.");
    }

    detail::ensure_parent_dirs_0700(parent_dir);

    UniqueFd parent_fd(::open(parent_dir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC));
    if (!parent_fd) {
        throw std::runtime_error(std::string("Cannot open parent XDG directory: ") + std::strerror(errno));
    }

    if (::mkdirat(parent_fd.value, leaf.c_str(), 0700) != 0 && errno != EEXIST) {
        throw std::runtime_error(std::string("Cannot create private app directory: ") + std::strerror(errno));
    }

    UniqueFd leaf_fd(::openat(parent_fd.value, leaf.c_str(),
                              O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
    if (!leaf_fd) {
        throw std::runtime_error(std::string("Refused private app directory (symlink or inaccessible): ") +
                                 std::strerror(errno));
    }

    struct stat st{};
    if (::fstat(leaf_fd.value, &st) != 0 || !S_ISDIR(st.st_mode)) {
        throw std::runtime_error("Private app directory stat failed.");
    }
    if (st.st_uid != ::geteuid()) {
        throw std::runtime_error("Private app directory is not owned by the current user.");
    }
    if ((st.st_mode & 0777u) != 0700u) {
        if (::fchmod(leaf_fd.value, 0700) != 0) {
            throw std::runtime_error("Cannot enforce private app directory permissions to 0700.");
        }
        if (::fstat(leaf_fd.value, &st) != 0 || !S_ISDIR(st.st_mode) || (st.st_mode & 0777u) != 0700u) {
            throw std::runtime_error("Private app directory permissions remained non-0700 after fchmod.");
        }
    }
    return leaf_fd;
}

} // namespace okuread::linux_platform
