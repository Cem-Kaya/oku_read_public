#pragma once
// Bounded POSIX child-process supervision for Linux (Omarchy / WSL), mirroring
// src/native/process.hpp without changing parent-wide signal dispositions.
//
// Invariants:
//  - Child runs in its own process group (setpgid) with PR_SET_PDEATHSIG(SIGKILL)
//    and immediate getppid() race check.
//  - Exit status is observed via waitid(..., WEXITED | WNOWAIT | WNOHANG) while
//    the leader remains an unreaped zombie holding its PGID reservation; stop()
//    always sends SIGKILL to -pgid BEFORE reaping the leader so grandchildren
//    cannot survive and a reused PGID is never signalled.
//  - Only explicit stdin (AF_UNIX socketpair, nonblocking cancellable writes
//    with MSG_NOSIGNAL) and stdout (pipe2 O_CLOEXEC) cross the boundary; stderr
//    goes to /dev/null; unrelated descriptors >= 3 are marked O_CLOEXEC before
//    execv (fail-closed if close_range and /proc/self/fd fallback both fail).
//  - Child path between fork() and execv() calls only async-signal-safe syscalls.
//  - Exec and child-setup failures are reported over a dedicated O_CLOEXEC pipe
//    read with a bounded deadline; a post-fork RAII guard ensures constructor
//    failures never leak an unreaped child.
//  - Precondition: the parent process must not set SIGCHLD to SIG_IGN or
//    SA_NOCLDWAIT (otherwise the kernel auto-reaps children before waitid/waitpid).
#include "protocol.hpp"
#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <mutex>
#include <poll.h>
#include <source_location>
#include <span>
#include <stdexcept>
#include <string>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <vector>
#if defined(__linux__)
#include <linux/close_range.h>
#endif

namespace okuread::linux_platform {

struct Failure : std::runtime_error {
    unsigned line;
    Failure(const std::string& reason, unsigned where) : std::runtime_error(reason), line(where) {}
    Failure(const char* reason, unsigned where) : std::runtime_error(reason), line(where) {}
};

inline void require(bool value, const char* reason,
                    std::source_location where = std::source_location::current()) {
    if (!value) throw Failure(reason, where.line());
}

struct UniqueFd {
    int value{-1};
    UniqueFd() = default;
    explicit UniqueFd(int fd) noexcept : value(fd) {}
    ~UniqueFd() { reset(); }
    UniqueFd(const UniqueFd&) = delete;
    UniqueFd& operator=(const UniqueFd&) = delete;
    UniqueFd(UniqueFd&& other) noexcept : value(other.release()) {}
    UniqueFd& operator=(UniqueFd&& other) noexcept {
        if (this != &other) reset(other.release());
        return *this;
    }
    int release() noexcept {
        const int fd = value;
        value = -1;
        return fd;
    }
    void reset(int fd = -1) noexcept {
        if (value >= 0) ::close(value);
        value = fd;
    }
    explicit operator bool() const noexcept { return value >= 0; }
};

inline std::filesystem::path executable_directory() {
    std::array<char, 4096> buf{};
    const ssize_t n = ::readlink("/proc/self/exe", buf.data(), buf.size() - 1);
    require(n > 0 && static_cast<std::size_t>(n) < buf.size() - 1, "Application path unavailable.");
    buf[static_cast<std::size_t>(n)] = '\0';
    return std::filesystem::path(buf.data()).parent_path();
}

inline int pidfd_open_checked(pid_t pid) noexcept {
#ifdef SYS_pidfd_open
    return static_cast<int>(::syscall(SYS_pidfd_open, pid, 0u));
#else
    (void)pid;
    errno = ENOSYS;
    return -1;
#endif
}

inline int pidfd_send_signal_checked(int pidfd, int sig) noexcept {
#ifdef SYS_pidfd_send_signal
    return static_cast<int>(::syscall(SYS_pidfd_send_signal, pidfd, sig, nullptr, 0u));
#else
    (void)pidfd;
    (void)sig;
    errno = ENOSYS;
    return -1;
#endif
}

// Async-signal-safe helper: ensure fd >= 3 so dup2 onto 0/1/2 never collides
// with another descriptor or leaves FD_CLOEXEC set when src == dst.
inline int move_above_stdio_async_safe(int fd) noexcept {
    if (fd < 0 || fd >= 3) return fd;
    const int moved = ::fcntl(fd, F_DUPFD_CLOEXEC, 3);
    if (moved < 0) return -1;
    ::close(fd);
    return moved;
}

inline void write_child_errno_and_exit_async_safe(int err_fd, int err_code) noexcept {
    if (err_fd >= 0) {
        if (err_code == 0) err_code = EIO;
        (void)::write(err_fd, &err_code, sizeof(err_code));
    }
    ::_exit(127);
}

#if defined(__linux__) && defined(SYS_getdents64)
struct LinuxDirent64 {
    std::uint64_t d_ino;
    std::int64_t d_off;
    std::uint16_t d_reclen;
    std::uint8_t d_type;
    char d_name[1];
};
#endif

// Async-signal-safe, fail-closed descriptor isolation: marks every open
// descriptor >= 3 (except keep_err_fd) as FD_CLOEXEC. Returns 0 on success or
// a positive errno on failure.
inline int close_extra_fds_cloexec_async_safe(int keep_err_fd) noexcept {
#if defined(__linux__) && defined(SYS_close_range)
    if (keep_err_fd >= 3) {
        bool ok = true;
        if (keep_err_fd > 3) {
            if (::syscall(SYS_close_range, 3u, static_cast<unsigned>(keep_err_fd - 1),
                          CLOSE_RANGE_CLOEXEC) != 0) {
                ok = false;
            }
        }
        if (ok) {
            if (::syscall(SYS_close_range, static_cast<unsigned>(keep_err_fd + 1), ~0u,
                          CLOSE_RANGE_CLOEXEC) != 0) {
                ok = false;
            }
        }
        if (ok) return 0;
    } else if (::syscall(SYS_close_range, 3u, ~0u, CLOSE_RANGE_CLOEXEC) == 0) {
        return 0;
    }
#endif

#if defined(__linux__) && defined(SYS_getdents64)
    const int dir_fd = ::open("/proc/self/fd", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (dir_fd >= 0) {
        alignas(8) char buf[2048];
        for (;;) {
            const long nread = ::syscall(SYS_getdents64, dir_fd, buf, sizeof(buf));
            if (nread < 0) {
                const int err = errno;
                ::close(dir_fd);
                return err ? err : EIO;
            }
            if (nread == 0) break;
            for (long pos = 0; pos < nread;) {
                const auto* d = reinterpret_cast<const LinuxDirent64*>(buf + pos);
                pos += d->d_reclen;
                const char* name = d->d_name;
                if (name[0] == '.') continue;
                int fd = 0;
                bool numeric = true;
                for (const char* p = name; *p != '\0'; ++p) {
                    if (*p < '0' || *p > '9') { numeric = false; break; }
                    if (fd > 100000000) { numeric = false; break; }
                    fd = fd * 10 + (*p - '0');
                }
                if (!numeric || fd < 3 || fd == keep_err_fd || fd == dir_fd) continue;
                int flags = -1;
                do {
                    flags = ::fcntl(fd, F_GETFD);
                } while (flags < 0 && errno == EINTR);
                if (flags < 0) {
                    if (errno == EBADF) continue;
                    const int err = errno;
                    ::close(dir_fd);
                    return err ? err : EIO;
                }
                if ((flags & FD_CLOEXEC) == 0) {
                    int rc = -1;
                    do {
                        rc = ::fcntl(fd, F_SETFD, flags | FD_CLOEXEC);
                    } while (rc < 0 && errno == EINTR);
                    if (rc != 0) {
                        const int err = errno;
                        ::close(dir_fd);
                        return err ? err : EIO;
                    }
                }
            }
        }
        ::close(dir_fd);
        return 0;
    }
#endif

    return errno ? errno : ENOSYS;
}

class Process {
public:
    static constexpr std::size_t queue_chunk_bytes = 65536;
    static constexpr unsigned default_write_timeout_ms = 5000;
    static constexpr unsigned exec_handshake_timeout_ms = 5000;

    // Note: on Linux PR_SET_PDEATHSIG tracks the creating *thread*. Construct
    // Process from a thread that outlives the child (or call stop() before exit).
    Process(const std::filesystem::path& path, const std::vector<std::string>& args) {
        const std::string exec_path = path.string();
        require(!exec_path.empty(), "Child executable path is empty.");

        // Precompute argv and parent PID before fork (child does zero heap allocs).
        std::vector<std::string> owned_argv;
        owned_argv.reserve(args.size() + 1);
        owned_argv.push_back(exec_path);
        for (const auto& a : args) owned_argv.push_back(a);
        std::vector<char*> c_argv;
        c_argv.reserve(owned_argv.size() + 1);
        for (auto& s : owned_argv) c_argv.push_back(s.data());
        c_argv.push_back(nullptr);

        // Stdin uses an AF_UNIX socketpair so parent writes can use MSG_NOSIGNAL
        // without altering process-wide SIGPIPE handling.
        int in_socks[2]{-1, -1};
        require(::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, in_socks) == 0,
                "Child input socketpair failed.");
        UniqueFd parent_in(in_socks[0]);
        UniqueFd child_in(in_socks[1]);

        int out_pipe[2]{-1, -1};
        require(::pipe2(out_pipe, O_CLOEXEC) == 0, "Child output pipe failed.");
        UniqueFd parent_out(out_pipe[0]);
        UniqueFd child_out(out_pipe[1]);

        int err_pipe[2]{-1, -1};
        require(::pipe2(err_pipe, O_CLOEXEC) == 0, "Child exec-error pipe failed.");
        UniqueFd parent_err(err_pipe[0]);
        UniqueFd child_err(err_pipe[1]);

        int wake_pipe[2]{-1, -1};
        require(::pipe2(wake_pipe, O_CLOEXEC | O_NONBLOCK) == 0, "Reader wake pipe failed.");
        wake_read_.reset(wake_pipe[0]);
        wake_write_.reset(wake_pipe[1]);

        int in_wake_pipe[2]{-1, -1};
        require(::pipe2(in_wake_pipe, O_CLOEXEC | O_NONBLOCK) == 0, "Writer wake pipe failed.");
        input_wake_read_.reset(in_wake_pipe[0]);
        input_wake_write_.reset(in_wake_pipe[1]);

        const pid_t parent_pid = ::getpid();

        // Block signals around fork so child can safely reset handlers & mask.
        sigset_t all_sigs{}, saved_sigs{};
        ::sigfillset(&all_sigs);
        const bool masked = (::pthread_sigmask(SIG_BLOCK, &all_sigs, &saved_sigs) == 0);

        const pid_t child_pid = ::fork();
        if (child_pid < 0) {
            if (masked) (void)::pthread_sigmask(SIG_SETMASK, &saved_sigs, nullptr);
            throw Failure("fork() failed for child process.", std::source_location::current().line());
        }

        if (child_pid == 0) {
            // === CHILD: async-signal-safe syscalls only, fail closed ===
            // Close parent ends first so slots are freed cleanly.
            ::close(in_socks[0]);
            ::close(out_pipe[0]);
            ::close(err_pipe[0]);
            ::close(wake_pipe[0]);
            ::close(wake_pipe[1]);
            ::close(in_wake_pipe[0]);
            ::close(in_wake_pipe[1]);

            // Relocate child ends above stdio (0,1,2) so dup2 never collides
            // and never leaves FD_CLOEXEC set when src == dst.
            int cerr_fd = move_above_stdio_async_safe(err_pipe[1]);
            if (cerr_fd < 0) ::_exit(127);

            if (::setpgid(0, 0) != 0) {
                write_child_errno_and_exit_async_safe(cerr_fd, errno);
            }
            if (::prctl(PR_SET_PDEATHSIG, SIGKILL, 0, 0, 0) != 0) {
                write_child_errno_and_exit_async_safe(cerr_fd, errno);
            }
            if (::getppid() != parent_pid) {
                ::_exit(127);
            }

            int cin_fd = move_above_stdio_async_safe(in_socks[1]);
            int cout_fd = move_above_stdio_async_safe(out_pipe[1]);
            if (cin_fd < 0 || cout_fd < 0) {
                write_child_errno_and_exit_async_safe(cerr_fd, errno);
            }

            int devnull = ::open("/dev/null", O_WRONLY | O_CLOEXEC);
            if (devnull >= 0) devnull = move_above_stdio_async_safe(devnull);
            if (devnull < 0) {
                write_child_errno_and_exit_async_safe(cerr_fd, errno);
            }

            if (::dup2(cin_fd, STDIN_FILENO) < 0 ||
                ::dup2(cout_fd, STDOUT_FILENO) < 0 ||
                ::dup2(devnull, STDERR_FILENO) < 0) {
                write_child_errno_and_exit_async_safe(cerr_fd, errno);
            }
            ::close(cin_fd);
            ::close(cout_fd);
            ::close(devnull);

            const int close_err = close_extra_fds_cloexec_async_safe(cerr_fd);
            if (close_err != 0) {
                write_child_errno_and_exit_async_safe(cerr_fd, close_err);
            }

            // Reset standard signal handlers to SIG_DFL BEFORE unblocking signals.
            struct sigaction dfl{};
            dfl.sa_handler = SIG_DFL;
            ::sigemptyset(&dfl.sa_mask);
            constexpr int kResetSigs[] = {
                SIGHUP, SIGINT, SIGQUIT, SIGPIPE, SIGALRM,
                SIGTERM, SIGUSR1, SIGUSR2, SIGCHLD,
                SIGTSTP, SIGTTIN, SIGTTOU
            };
            for (int sig : kResetSigs) {
                (void)::sigaction(sig, &dfl, nullptr);
            }
            if (masked) {
                sigset_t empty{};
                ::sigemptyset(&empty);
                (void)::pthread_sigmask(SIG_SETMASK, &empty, nullptr);
            }

            ::execv(exec_path.c_str(), c_argv.data());
            write_child_errno_and_exit_async_safe(cerr_fd, errno);
        }

        // === PARENT ===
        if (masked) (void)::pthread_sigmask(SIG_SETMASK, &saved_sigs, nullptr);

        child_in.reset();
        child_out.reset();
        child_err.reset();

        // Race-safe process-group setup on parent side too.
        (void)::setpgid(child_pid, child_pid);
        pid_ = child_pid;
        pgid_ = child_pid;
        pidfd_.reset(pidfd_open_checked(child_pid));

        // Guard ensures any exception after fork() kills the group and reaps child_pid.
        struct PostForkGuard {
            Process* self;
            bool committed{false};
            ~PostForkGuard() {
                if (!committed) self->stop();
            }
        } guard{this};

        // Read exec-error pipe with bounded monotonic deadline: 0 bytes (EOF on
        // CLOEXEC) => execv succeeded; sizeof(int) bytes => child setup/exec failed.
        int exec_errno = 0;
        std::size_t got = 0;
        const auto hs_deadline = std::chrono::steady_clock::now() +
                                 std::chrono::milliseconds(exec_handshake_timeout_ms);
        while (got < sizeof(exec_errno)) {
            const auto now = std::chrono::steady_clock::now();
            if (now >= hs_deadline) {
                throw Failure("Child exec handshake timed out.", std::source_location::current().line());
            }
            const auto rem = std::chrono::duration_cast<std::chrono::milliseconds>(hs_deadline - now).count();
            struct pollfd pfd{parent_err.value, POLLIN, 0};
            const int prc = ::poll(&pfd, 1, static_cast<int>(std::clamp<long long>(rem, 1, 60000)));
            if (prc < 0) {
                if (errno == EINTR) continue;
                throw Failure("Child exec handshake poll failed.", std::source_location::current().line());
            }
            if (prc == 0) {
                throw Failure("Child exec handshake timed out.", std::source_location::current().line());
            }
            const ssize_t n = ::read(parent_err.value,
                                     reinterpret_cast<char*>(&exec_errno) + got,
                                     sizeof(exec_errno) - got);
            if (n < 0) {
                if (errno == EINTR) continue;
                break;
            }
            if (n == 0) break;
            got += static_cast<std::size_t>(n);
        }
        parent_err.reset();

        if (got == sizeof(exec_errno) && exec_errno != 0) {
            throw Failure(std::string("Child exec failed: ") + std::strerror(exec_errno),
                          std::source_location::current().line());
        }

        // Set O_NONBLOCK ONLY on parent's ends (independent open file descriptions).
        const int in_fl = ::fcntl(parent_in.value, F_GETFL);
        require(in_fl >= 0 && ::fcntl(parent_in.value, F_SETFL, in_fl | O_NONBLOCK) == 0,
                "Failed to configure non-blocking child stdin.");
        const int out_fl = ::fcntl(parent_out.value, F_GETFL);
        require(out_fl >= 0 && ::fcntl(parent_out.value, F_SETFL, out_fl | O_NONBLOCK) == 0,
                "Failed to configure non-blocking child stdout.");

        input_ = std::move(parent_in);
        output_ = std::move(parent_out);
        output_reader_ = std::thread([this] { receive(); });
        guard.committed = true;
    }

    ~Process() { stop(); }
    Process(const Process&) = delete;
    Process& operator=(const Process&) = delete;

    [[nodiscard]] pid_t pid() const noexcept {
        std::lock_guard lock(state_mutex_);
        return original_pid();
    }

    [[nodiscard]] bool running() const noexcept {
        std::lock_guard lock(state_mutex_);
        observe_exit_locked();
        return !observed_exit_ && !reaped_ && pid_ > 0;
    }

    [[nodiscard]] bool exited() const noexcept {
        std::lock_guard lock(state_mutex_);
        observe_exit_locked();
        return observed_exit_ && exited_;
    }

    [[nodiscard]] bool signaled() const noexcept {
        std::lock_guard lock(state_mutex_);
        observe_exit_locked();
        return observed_exit_ && signaled_;
    }

    [[nodiscard]] int exit_code() const noexcept {
        std::lock_guard lock(state_mutex_);
        observe_exit_locked();
        return exited_ ? exit_code_ : -1;
    }

    [[nodiscard]] int term_signal() const noexcept {
        std::lock_guard lock(state_mutex_);
        observe_exit_locked();
        return signaled_ ? term_signal_ : 0;
    }

    void close_input() noexcept {
        std::lock_guard lock(input_mutex_);
        if (input_) {
            (void)::shutdown(input_.value, SHUT_WR);
            input_.reset();
        }
    }

    void write(std::span<const std::byte> bytes, unsigned timeout_ms = default_write_timeout_ms) {
        std::lock_guard lock(input_mutex_);
        require(!stopping_.load(std::memory_order_acquire) && static_cast<bool>(input_),
                "Child input is closed.");
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
        while (!bytes.empty()) {
            if (stopping_.load(std::memory_order_acquire)) {
                throw Failure("Child write cancelled by stop().", std::source_location::current().line());
            }
            const std::size_t chunk = std::min<std::size_t>(bytes.size(), queue_chunk_bytes);
            const ssize_t n = ::send(input_.value, bytes.data(), chunk, MSG_NOSIGNAL | MSG_DONTWAIT);
            if (n > 0) {
                bytes = bytes.subspan(static_cast<std::size_t>(n));
                continue;
            }
            if (n == 0) {
                throw Failure("Child write returned zero bytes.", std::source_location::current().line());
            }
            if (errno == EINTR) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                const auto now = std::chrono::steady_clock::now();
                if (now >= deadline) {
                    throw Failure("Child write timed out.", std::source_location::current().line());
                }
                const auto rem = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count();
                struct pollfd fds[2]{
                    {input_.value, POLLOUT, 0},
                    {input_wake_read_.value, POLLIN, 0},
                };
                const int prc = ::poll(fds, 2, static_cast<int>(std::clamp<long long>(rem, 1, 60000)));
                if (prc < 0) {
                    if (errno == EINTR) continue;
                    throw Failure(std::string("Child write poll failed: ") + std::strerror(errno),
                                  std::source_location::current().line());
                }
                if ((fds[1].revents & POLLIN) || stopping_.load(std::memory_order_acquire)) {
                    throw Failure("Child write cancelled by stop().", std::source_location::current().line());
                }
                if (fds[0].revents & (POLLERR | POLLHUP | POLLNVAL)) {
                    throw Failure("Child input closed by peer.", std::source_location::current().line());
                }
                continue;
            }
            throw Failure(std::string("Child write failed: ") + std::strerror(errno),
                          std::source_location::current().line());
        }
    }

    // Matches Windows native_app::Process::read_some contract: checks bound
    // BEFORE appending and returns false ONLY when stdout is closed AND empty.
    bool read_some(std::vector<std::byte>& bytes, std::size_t bound) {
        std::lock_guard lock(output_mutex_);
        if (received_.empty()) return !output_closed_;
        require(bytes.size() <= bound && received_.size() <= bound - bytes.size(),
                "Child output exceeds its bound.");
        bytes.insert(bytes.end(), received_.begin(), received_.end());
        received_.clear();
        output_changed_.notify_all();
        return true;
    }

    void wait_output(unsigned ms) {
        std::unique_lock lock(output_mutex_);
        output_changed_.wait_for(lock, std::chrono::milliseconds(ms),
                                 [&] { return output_closed_ || !received_.empty(); });
    }

    // Waits until the child has exited (observed via waitid WNOWAIT without
    // releasing the PGID reservation until stop()).
    bool wait(unsigned ms) noexcept {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
        for (;;) {
            int pfd = -1;
            {
                std::lock_guard lock(state_mutex_);
                observe_exit_locked();
                if (observed_exit_ || reaped_ || pid_ <= 0) return true;
                pfd = pidfd_.value;
            }
            const auto now = std::chrono::steady_clock::now();
            if (now >= deadline) return false;
            const auto rem = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count();
            const int timeout_ms = static_cast<int>(std::clamp<long long>(rem, 1, 60000));
            if (pfd >= 0) {
                struct pollfd fds[1]{{pfd, POLLIN, 0}};
                const int rc = ::poll(fds, 1, timeout_ms);
                if (rc < 0 && errno == EINTR) continue;
            } else {
                std::this_thread::sleep_for(std::chrono::milliseconds(std::min(timeout_ms, 10)));
            }
        }
    }

    void stop() noexcept {
        // 1. Signal concurrent writer & reader to abort WITHOUT acquiring input_mutex_
        //    first, so a blocked write() can never deadlock stop().
        stopping_.store(true, std::memory_order_release);
        wake_writer();
        {
            std::lock_guard lock(output_mutex_);
            output_stopping_ = true;
        }
        wake_reader();
        output_changed_.notify_all();

        // 2. Terminate the child AND its entire process group while the leader
        //    is still unreaped (pinning pgid_ against PID/PGID reuse).
        bool still_unreaped = false;
        bool leader_running = false;
        {
            std::lock_guard lock(state_mutex_);
            observe_exit_locked();
            still_unreaped = (!reaped_ && pid_ > 0);
            leader_running = still_unreaped && !observed_exit_;
            if (leader_running) {
                if (pgid_ > 0) (void)::kill(-pgid_, SIGTERM);
                if (pidfd_) (void)pidfd_send_signal_checked(pidfd_.value, SIGTERM);
                else (void)::kill(pid_, SIGTERM);
            }
        }
        if (leader_running) {
            (void)wait(150);
        }
        if (still_unreaped) {
            {
                std::lock_guard lock(state_mutex_);
                if (!reaped_ && pid_ > 0) {
                    // Always SIGKILL the entire process group before reaping the
                    // leader so SIGTERM-ignoring or orphaned grandchildren die too.
                    if (pgid_ > 0) (void)::kill(-pgid_, SIGKILL);
                    if (pidfd_) (void)pidfd_send_signal_checked(pidfd_.value, SIGKILL);
                    else (void)::kill(pid_, SIGKILL);
                }
            }
            (void)wait(1000);
            {
                std::lock_guard lock(state_mutex_);
                reap_final_locked();
            }
        }

        // 3. Now that the writer has been woken and the child group is dead,
        //    close input and join the output reader thread.
        close_input();
        if (output_reader_.joinable()) {
            wake_reader();
            output_reader_.join();
        }

        std::lock_guard lock(state_mutex_);
        pidfd_.reset();
        output_.reset();
        wake_read_.reset();
        wake_write_.reset();
        input_wake_read_.reset();
        input_wake_write_.reset();
    }

private:
    pid_t original_pid() const noexcept { return pid_ > 0 ? pid_ : saved_pid_; }

    void wake_reader() noexcept {
        if (wake_write_) {
            const char byte = 1;
            (void)::write(wake_write_.value, &byte, 1);
        }
    }

    void wake_writer() noexcept {
        if (input_wake_write_) {
            const char byte = 1;
            (void)::write(input_wake_write_.value, &byte, 1);
        }
    }

    // Observes child exit WITHOUT reaping so pid_/pgid_ stay pinned until stop().
    void observe_exit_locked() const noexcept {
        if (observed_exit_ || reaped_ || pid_ <= 0) return;
        for (;;) {
            siginfo_t si{};
            si.si_pid = 0;
            const int rc = ::waitid(P_PID, static_cast<id_t>(pid_), &si,
                                    WEXITED | WNOWAIT | WNOHANG);
            if (rc == 0) {
                if (si.si_pid != pid_) return;
                observed_exit_ = true;
                if (si.si_code == CLD_EXITED) {
                    exited_ = true;
                    exit_code_ = si.si_status;
                } else if (si.si_code == CLD_KILLED || si.si_code == CLD_DUMPED) {
                    signaled_ = true;
                    term_signal_ = si.si_status;
                }
                return;
            }
            if (errno == EINTR) continue;
            if (errno == ECHILD) {
                observed_exit_ = true;
                reaped_ = true;
                saved_pid_ = pid_;
                pid_ = -1;
            }
            return;
        }
    }

    // Reaps the leader ONCE after SIGKILL has already been delivered to -pgid_.
    void reap_final_locked() noexcept {
        if (reaped_ || pid_ <= 0) return;
        int status = 0;
        for (;;) {
            const pid_t rc = ::waitpid(pid_, &status, WNOHANG);
            if (rc == 0) {
                // If already observed as zombie, blocking waitpid returns immediately.
                if (observed_exit_) {
                    const pid_t brc = ::waitpid(pid_, &status, 0);
                    if (brc < 0 && errno == EINTR) continue;
                    if (brc > 0) {
                        record_waitpid_status_locked(status);
                    }
                    reaped_ = true;
                    saved_pid_ = pid_;
                    pid_ = -1;
                }
                return;
            }
            if (rc < 0) {
                if (errno == EINTR) continue;
                reaped_ = true;
                saved_pid_ = pid_;
                pid_ = -1;
                return;
            }
            record_waitpid_status_locked(status);
            reaped_ = true;
            saved_pid_ = pid_;
            pid_ = -1;
            return;
        }
    }

    void record_waitpid_status_locked(int status) noexcept {
        observed_exit_ = true;
        if (!exited_ && !signaled_) {
            if (WIFEXITED(status)) {
                exited_ = true;
                exit_code_ = WEXITSTATUS(status);
            } else if (WIFSIGNALED(status)) {
                signaled_ = true;
                term_signal_ = WTERMSIG(status);
            }
        }
    }

    void receive() noexcept {
        std::array<std::byte, queue_chunk_bytes> chunk{};
        for (;;) {
            {
                std::unique_lock lock(output_mutex_);
                output_changed_.wait(lock, [&] { return output_stopping_ || received_.empty(); });
                if (output_stopping_) break;
            }

            struct pollfd fds[2]{
                {output_.value, POLLIN, 0},
                {wake_read_.value, POLLIN, 0},
            };
            const int rc = ::poll(fds, 2, -1);
            if (rc < 0) {
                if (errno == EINTR) continue;
                break;
            }
            if (fds[1].revents & POLLIN) {
                char drain[64];
                while (::read(wake_read_.value, drain, sizeof(drain)) > 0) {}
                std::lock_guard lock(output_mutex_);
                if (output_stopping_) break;
            }
            if (fds[0].revents & (POLLIN | POLLHUP | POLLERR)) {
                // Drain available bytes into one bounded chunk; on POLLIN|POLLHUP
                // keep reading until read() returns 0 (EOF) or EAGAIN.
                std::size_t filled = 0;
                bool eof = false;
                while (filled < chunk.size()) {
                    const ssize_t n = ::read(output_.value, chunk.data() + filled, chunk.size() - filled);
                    if (n > 0) {
                        filled += static_cast<std::size_t>(n);
                        continue;
                    }
                    if (n == 0) {
                        eof = true;
                        break;
                    }
                    if (errno == EINTR) continue;
                    if (errno == EAGAIN || errno == EWOULDBLOCK) break;
                    eof = true;
                    break;
                }
                std::lock_guard lock(output_mutex_);
                if (output_stopping_) break;
                if (filled > 0) {
                    try {
                        received_.assign(chunk.begin(), chunk.begin() + static_cast<std::ptrdiff_t>(filled));
                    } catch (...) {
                        output_closed_ = true;
                        output_changed_.notify_all();
                        return;
                    }
                }
                if (eof) {
                    output_closed_ = true;
                    output_changed_.notify_all();
                    return;
                }
                if (filled > 0) {
                    output_changed_.notify_all();
                }
            }
        }
        {
            std::lock_guard lock(output_mutex_);
            output_closed_ = true;
        }
        output_changed_.notify_all();
    }

    mutable std::mutex state_mutex_;
    mutable pid_t pid_{-1};
    mutable pid_t saved_pid_{-1};
    pid_t pgid_{-1};
    mutable bool observed_exit_{false};
    mutable bool reaped_{false};
    mutable bool exited_{false};
    mutable bool signaled_{false};
    mutable int exit_code_{-1};
    mutable int term_signal_{0};
    UniqueFd pidfd_;

    std::atomic<bool> stopping_{false};
    std::mutex input_mutex_;
    UniqueFd input_;
    UniqueFd output_;
    UniqueFd wake_read_;
    UniqueFd wake_write_;
    UniqueFd input_wake_read_;
    UniqueFd input_wake_write_;

    std::mutex output_mutex_;
    std::condition_variable output_changed_;
    std::vector<std::byte> received_;
    bool output_closed_{false};
    bool output_stopping_{false};
    std::thread output_reader_;
};

// Incremental ORP3 packet framer over a streaming byte buffer reusing the
// shared okuread::prototype::ipc::Header, magic, and maximum_payload constants.
// Returns true and pops one complete framed packet into `out_packet` when
// available; returns false when more bytes are needed; throws Failure on
// invalid magic or oversize payload header.
inline bool try_pop_orp3_packet(std::vector<std::byte>& stream_buf,
                                std::vector<std::byte>& out_packet) {
    using okuread::prototype::ipc::Header;
    if (stream_buf.size() < sizeof(Header)) return false;
    Header hdr{};
    std::memcpy(&hdr, stream_buf.data(), sizeof(Header));
    require(hdr.magic == okuread::prototype::ipc::magic, "Invalid ORP3 packet magic.");
    require(hdr.bytes <= okuread::prototype::ipc::maximum_payload,
            "ORP3 packet payload exceeds 4 MiB bound.");

    const std::size_t total = sizeof(Header) + static_cast<std::size_t>(hdr.bytes);
    if (stream_buf.size() < total) return false;

    out_packet.assign(stream_buf.begin(), stream_buf.begin() + static_cast<std::ptrdiff_t>(total));
    stream_buf.erase(stream_buf.begin(), stream_buf.begin() + static_cast<std::ptrdiff_t>(total));
    return true;
}

} // namespace okuread::linux_platform
