// Window-free, generated-byte tests for the Linux POSIX process supervisor,
// incremental ORP3 framing, and XDG directory resolution.
// Mirrors tests/native_process_tests.cpp plus Linux-specific signal, process-group,
// grandchild-survival, blocked-write cancellation, closed-stdio, FD-leak,
// exec-error, stderr-flood, and XDG symlink/permission checks.
#include "process.hpp"
#include "xdg_paths.hpp"
#include "worker_snapshot_wire.hpp"
#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <sys/stat.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace {
using namespace okuread::linux_platform;
using Clock = std::chrono::steady_clock;

constexpr std::size_t payload_size = 2 * 1024 * 1024 + 137;
std::byte pattern(std::size_t i) noexcept { return static_cast<std::byte>((i * 73 + 19) % 251); }

bool write_all(int fd, const void* data, std::size_t n) noexcept {
    const auto* p = static_cast<const unsigned char*>(data);
    while (n > 0) {
        const ssize_t done = ::write(fd, p, n);
        if (done < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (done == 0) return false;
        p += static_cast<std::size_t>(done);
        n -= static_cast<std::size_t>(done);
    }
    return true;
}

int count_open_fds() {
    int count = 0;
    for (const auto& entry : std::filesystem::directory_iterator("/proc/self/fd")) {
        (void)entry;
        ++count;
    }
    return count;
}

std::filesystem::path make_exclusive_temp_dir(const char* prefix) {
    std::string tmpl = (std::filesystem::temp_directory_path() / (std::string(prefix) + "XXXXXX")).string();
    std::vector<char> buf(tmpl.begin(), tmpl.end());
    buf.push_back('\0');
    char* created = ::mkdtemp(buf.data());
    require(created != nullptr, "mkdtemp failed for exclusive test directory.");
    return std::filesystem::path(created);
}

int child_burst() {
    std::array<std::byte, 4093> data{};
    for (std::size_t offset = 0; offset < payload_size;) {
        const auto n = std::min(data.size(), payload_size - offset);
        for (std::size_t i = 0; i < n; ++i) data[i] = pattern(offset + i);
        if (!write_all(STDOUT_FILENO, data.data(), n)) return 2;
        offset += n;
    }
    return 0;
}

// Spawns a SIGTERM-ignoring grandchild, waits until the grandchild has
// installed SIG_IGN, and writes the grandchild's 4-byte pid_t to stdout.
// mode == 0: leader ignores SIGTERM and sleeps
// mode == 1: leader keeps default SIGTERM and sleeps
// mode == 2: leader exits immediately (0) while grandchild stays alive
int child_grandchild(int mode) {
    if (mode == 0) std::signal(SIGTERM, SIG_IGN);
    int ready_pipe[2]{-1, -1};
    if (::pipe2(ready_pipe, O_CLOEXEC) != 0) return 3;
    const pid_t gc = ::fork();
    if (gc == 0) {
        ::close(ready_pipe[0]);
        std::signal(SIGTERM, SIG_IGN);
        const char ok = 1;
        (void)write_all(ready_pipe[1], &ok, 1);
        ::close(ready_pipe[1]);
        ::sleep(30);
        ::_exit(0);
    }
    ::close(ready_pipe[1]);
    if (gc < 0) {
        ::close(ready_pipe[0]);
        return 3;
    }
    char ready = 0;
    while (::read(ready_pipe[0], &ready, 1) < 0 && errno == EINTR) {}
    ::close(ready_pipe[0]);
    const std::int32_t gcpid = static_cast<std::int32_t>(gc);
    if (!write_all(STDOUT_FILENO, &gcpid, sizeof(gcpid))) return 2;
    if (mode == 2) return 0;
    ::sleep(30);
    return 0;
}

int child_echo_stdin() {
    std::array<char, 256> buf{};
    for (;;) {
        const ssize_t n = ::read(STDIN_FILENO, buf.data(), buf.size());
        if (n < 0) {
            if (errno == EINTR) continue;
            return 2;
        }
        if (n == 0) break;
        if (!write_all(STDOUT_FILENO, buf.data(), static_cast<std::size_t>(n))) return 3;
    }
    // Also write to stderr to ensure stderr is validly open (/dev/null) and doesn't pollute stdout.
    const char noise[] = "stderr-should-go-to-devnull\n";
    if (::write(STDERR_FILENO, noise, sizeof(noise) - 1) < 0) return 4;
    return 0;
}

int child_check_sighup_dfl() {
    struct sigaction sa{};
    if (::sigaction(SIGHUP, nullptr, &sa) != 0) return 2;
    return sa.sa_handler == SIG_DFL ? 0 : 3;
}

int child_stderr_flood() {
    std::array<char, 4096> noise{};
    noise.fill('E');
    for (int i = 0; i < 64; ++i) {
        (void)write_all(STDERR_FILENO, noise.data(), noise.size());
    }
    const unsigned char ok = 0x5A;
    return write_all(STDOUT_FILENO, &ok, 1) ? 0 : 2;
}

int child_orp3_failure() {
    const auto pkt = okuread::prototype::encode_worker_failure_packet({9, 13}, "simulated failure");
    return write_all(STDOUT_FILENO, pkt.data(), pkt.size()) ? 0 : 2;
}

void assert_reaped_no_zombie(pid_t pid) {
    int status = 0;
    const pid_t rc = ::waitpid(pid, &status, WNOHANG);
    require(rc == -1 && errno == ECHILD, "Child PID was not cleanly reaped (zombie remains).");
}

void assert_pid_dead(pid_t pid, const char* msg) {
    // Because test_process_transport enables PR_SET_CHILD_SUBREAPER, orphaned
    // grandchildren are reparented here instead of a container PID 1 that may
    // never reap zombies. Reap the grandchild if it exited so kill(pid, 0)
    // deterministically observes ESRCH.
    const auto end = Clock::now() + std::chrono::milliseconds(1500);
    while (Clock::now() < end) {
        int status = 0;
        const pid_t reaped = ::waitpid(pid, &status, WNOHANG);
        if (reaped == pid) return;
        if (::kill(pid, 0) == -1 && errno == ESRCH) return;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    int status = 0;
    if (::waitpid(pid, &status, WNOHANG) == pid) return;
    require(::kill(pid, 0) == -1 && errno == ESRCH, msg);
}

pid_t read_grandchild_pid(Process& child) {
    std::vector<std::byte> bytes;
    const auto end = Clock::now() + std::chrono::seconds(2);
    while (bytes.size() < sizeof(std::int32_t) && Clock::now() < end) {
        (void)child.read_some(bytes, 16);
        if (bytes.size() < sizeof(std::int32_t)) child.wait_output(100);
    }
    require(bytes.size() == sizeof(std::int32_t), "Grandchild fixture did not report its PID.");
    std::int32_t gcpid = 0;
    std::memcpy(&gcpid, bytes.data(), sizeof(gcpid));
    require(gcpid > 1, "Grandchild PID invalid.");
    return static_cast<pid_t>(gcpid);
}

void test_closed_stdio_mask(const std::filesystem::path& self, int close_mask) {
    // Run inside a forked helper so parent's own stdio stays untouched.
    const pid_t helper = ::fork();
    require(helper >= 0, "fork() failed for closed-stdio helper.");
    if (helper == 0) {
        if (close_mask & 1) ::close(STDIN_FILENO);
        if (close_mask & 2) ::close(STDOUT_FILENO);
        if (close_mask & 4) ::close(STDERR_FILENO);
        try {
            Process child(self, {"--echo-stdin"});
            const std::string msg = "HELLO-STDIO";
            child.write(std::as_bytes(std::span<const char>(msg.data(), msg.size())));
            child.close_input();
            std::vector<std::byte> out;
            const auto end = Clock::now() + std::chrono::seconds(3);
            while (child.read_some(out, 1024)) {
                if (Clock::now() >= end) ::_exit(11);
                child.wait_output(100);
            }
            if (!child.wait(1000) || !child.exited() || child.exit_code() != 0) ::_exit(12);
            const std::string got(reinterpret_cast<const char*>(out.data()), out.size());
            if (got != msg) ::_exit(13);
            child.stop();
            ::_exit(0);
        } catch (...) {
            ::_exit(14);
        }
    }
    int status = 0;
    while (::waitpid(helper, &status, 0) < 0) {
        if (errno == EINTR) continue;
        require(false, "waitpid failed for closed-stdio helper.");
    }
    require(WIFEXITED(status) && WEXITSTATUS(status) == 0,
            "Child stdio setup failed when parent had closed fd(s) 0/1/2.");
}

void test_process_transport(const std::filesystem::path& self) {
    // Adopt orphaned grandchildren locally so Docker/CI containers whose PID 1
    // does not reap zombies cannot turn dead grandchildren into immortal zombies.
    (void)::prctl(PR_SET_CHILD_SUBREAPER, 1, 0, 0, 0);

    // 1. 2 MiB+ chunked payload integrity (mirrors Windows --burst).
    {
        Process child(self, {"--burst"});
        const pid_t pid = child.pid();
        std::vector<std::byte> bytes;
        const auto end = Clock::now() + std::chrono::seconds(8);
        while (child.read_some(bytes, payload_size)) {
            require(Clock::now() < end, "Chunked output did not finish.");
            child.wait_output(200);
        }
        require(child.wait(1000) && child.exited() && child.exit_code() == 0 && bytes.size() == payload_size,
                "Chunked child result is incomplete.");
        for (std::size_t i = 0; i < bytes.size(); ++i) {
            require(bytes[i] == pattern(i), "Chunked output bytes changed.");
        }
        child.stop();
        assert_reaped_no_zombie(pid);
    }

    // 2. Oversize bound refusal (mirrors Windows --burst bound).
    {
        Process child(self, {"--burst"});
        const pid_t pid = child.pid();
        std::vector<std::byte> bytes;
        bool refused = false;
        const auto end = Clock::now() + std::chrono::seconds(3);
        try {
            while (child.read_some(bytes, 512)) {
                require(Clock::now() < end, "Bound refusal did not finish.");
                child.wait_output(100);
            }
        } catch (const Failure&) {
            refused = true;
        }
        require(refused, "Oversize child output was accepted.");
        const auto t0 = Clock::now();
        child.stop();
        require(Clock::now() - t0 < std::chrono::milliseconds(1500), "Queued reader could not stop.");
        assert_reaped_no_zombie(pid);
    }

    // 3. Blocked hold timeout + clean stop/reap (mirrors Windows --hold).
    {
        Process child(self, {"--hold"});
        const pid_t pid = child.pid();
        const auto begin = Clock::now();
        child.wait_output(20);
        require(Clock::now() - begin < std::chrono::seconds(1), "Empty output wait exceeded bound.");
        const auto t0 = Clock::now();
        child.stop();
        require(Clock::now() - t0 < std::chrono::milliseconds(1500), "Blocked reader could not stop.");
        assert_reaped_no_zombie(pid);
    }

    // 4. Delayed wake + EOF (mirrors Windows --delayed).
    {
        Process child(self, {"--delayed"});
        std::vector<std::byte> bytes;
        const auto end = Clock::now() + std::chrono::seconds(3);
        while (child.read_some(bytes, 1)) {
            require(Clock::now() < end, "Delayed output wake failed.");
            child.wait_output(500);
        }
        require(child.wait(1000) && child.exited() && child.exit_code() == 0 &&
                bytes == std::vector<std::byte>{std::byte{0x47}},
                "Delayed output or EOF changed.");
    }

    // 5. Failed exec throws distinct exec error (does not look like crash).
    {
        bool threw_exec = false;
        try {
            Process missing(self.parent_path() / "nonexistent_okuread_binary_xyz", {});
        } catch (const Failure& f) {
            threw_exec = std::string_view(f.what()).find("exec failed") != std::string_view::npos;
        }
        require(threw_exec, "Missing binary did not report exec failure.");
    }

    // 6. Nonzero exit code vs signal death distinction.
    {
        Process child(self, {"--exit42"});
        require(child.wait(1000) && child.exited() && !child.signaled() && child.exit_code() == 42,
                "Nonzero exit code was not reported cleanly.");
    }
    {
        Process child(self, {"--self-kill"});
        require(child.wait(1000) && !child.exited() && child.signaled() && child.term_signal() == SIGKILL,
                "Signal death was not distinguished from normal exit.");
    }

    // 7a. SIGTERM-ignoring leader + SIGTERM-ignoring grandchild: BOTH die on stop().
    {
        Process child(self, {"--grandchild-hold"});
        const pid_t leader_pid = child.pid();
        const pid_t gc_pid = read_grandchild_pid(child);
        const auto t0 = Clock::now();
        child.stop();
        require(Clock::now() - t0 < std::chrono::milliseconds(1500),
                "Process-group stop hung on SIGTERM-ignoring leader + grandchild.");
        assert_reaped_no_zombie(leader_pid);
        assert_pid_dead(gc_pid, "Grandchild survived stop() when leader ignored SIGTERM.");
    }

    // 7b. Default-SIGTERM leader + SIGTERM-ignoring grandchild: BOTH die on stop().
    {
        Process child(self, {"--grandchild-default-leader"});
        const pid_t leader_pid = child.pid();
        const pid_t gc_pid = read_grandchild_pid(child);
        const auto t0 = Clock::now();
        child.stop();
        require(Clock::now() - t0 < std::chrono::milliseconds(1500),
                "Process-group stop hung on default-SIGTERM leader + grandchild.");
        assert_reaped_no_zombie(leader_pid);
        assert_pid_dead(gc_pid, "Grandchild survived stop() after leader exited on SIGTERM.");
    }

    // 7c. Already-exited leader + live SIGTERM-ignoring grandchild: grandchild dies on stop().
    {
        Process child(self, {"--grandchild-exited-leader"});
        const pid_t leader_pid = child.pid();
        const pid_t gc_pid = read_grandchild_pid(child);
        require(child.wait(1000) && child.exited() && child.exit_code() == 0,
                "Leader did not exit before stop() in exited-leader grandchild test.");
        require(::kill(gc_pid, 0) == 0, "Grandchild should still be alive before stop().");
        child.stop();
        assert_reaped_no_zombie(leader_pid);
        assert_pid_dead(gc_pid, "Grandchild survived stop() after leader had already exited.");
    }

    // 7d. stop() during concurrent write() blocked on a saturated stdin socket never deadlocks.
    {
        Process child(self, {"--hold"});
        const pid_t pid = child.pid();
        std::atomic<bool> writer_started{false};
        std::atomic<bool> writer_threw{false};
        std::thread writer([&] {
            std::vector<std::byte> big(2 * 1024 * 1024, std::byte{0x41});
            writer_started.store(true, std::memory_order_release);
            try {
                child.write(big, 15000);
            } catch (const Failure&) {
                writer_threw.store(true, std::memory_order_release);
            }
        });
        while (!writer_started.load(std::memory_order_acquire)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        const auto t0 = Clock::now();
        child.stop();
        const auto stop_dt = Clock::now() - t0;
        writer.join();
        require(stop_dt < std::chrono::milliseconds(1500),
                "stop() deadlocked or hung during blocked write().");
        require(writer_threw.load(std::memory_order_acquire),
                "Blocked write() did not fail cleanly when cancelled by stop().");
        assert_reaped_no_zombie(pid);
    }

    // 7e. Closed fd 0, fd 1, fd 2, and all three {0,1,2} in parent never break child stdio.
    test_closed_stdio_mask(self, 1); // fd 0 closed
    test_closed_stdio_mask(self, 2); // fd 1 closed
    test_closed_stdio_mask(self, 4); // fd 2 closed
    test_closed_stdio_mask(self, 7); // fds 0, 1, 2 all closed

    // 7f. Inherited SIG_IGN on SIGHUP is reset to SIG_DFL in child.
    {
        struct sigaction prev{}, ign{};
        ign.sa_handler = SIG_IGN;
        ::sigemptyset(&ign.sa_mask);
        require(::sigaction(SIGHUP, &ign, &prev) == 0, "Could not set SIGHUP=SIG_IGN.");
        Process child(self, {"--check-sighup-dfl"});
        (void)::sigaction(SIGHUP, &prev, nullptr);
        require(child.wait(1000) && child.exited() && child.exit_code() == 0,
                "Inherited SIG_IGN on SIGHUP was not reset to SIG_DFL in child.");
    }

    // 8. Write to dead child reports Failure without killing parent via SIGPIPE.
    {
        Process child(self, {"--exit42"});
        require(child.wait(1000), "Short child did not exit.");
        std::array<std::byte, 64> msg{};
        bool threw = false;
        for (int attempt = 0; attempt < 4 && !threw; ++attempt) {
            try { child.write(msg); }
            catch (const Failure&) { threw = true; }
        }
        require(threw, "Write to dead child did not report error.");
    }

    // 9. Stderr flood (256 KiB) never deadlocks or corrupts stdout.
    {
        Process child(self, {"--stderr-flood"});
        std::vector<std::byte> bytes;
        const auto end = Clock::now() + std::chrono::seconds(3);
        while (child.read_some(bytes, 16)) {
            require(Clock::now() < end, "Stderr flood deadlocked child.");
            child.wait_output(200);
        }
        require(child.wait(1000) && child.exited() && child.exit_code() == 0 &&
                bytes == std::vector<std::byte>{std::byte{0x5A}},
                "Stderr flood corrupted stdout.");
    }

    // 10. Repeated spawn/stop cycles do not leak file descriptors.
    {
        const int before = count_open_fds();
        for (int i = 0; i < 10; ++i) {
            Process child(self, {"--exit42"});
            require(child.wait(1000), "Repeat spawn child did not exit.");
            child.stop();
        }
        const int after = count_open_fds();
        require(after == before, "File descriptor leak detected across repeated spawns.");
    }

    // 11. Actual ORP3 failure packet received through Process supervisor + incremental framer.
    {
        Process child(self, {"--orp3-failure"});
        std::vector<std::byte> buf, pkt;
        const auto end = Clock::now() + std::chrono::seconds(3);
        while (child.read_some(buf, 65536)) {
            require(Clock::now() < end, "ORP3 failure child did not finish.");
            child.wait_output(200);
        }
        require(child.wait(1000) && child.exit_code() == 0, "ORP3 failure child exit mismatch.");
        require(try_pop_orp3_packet(buf, pkt) && buf.empty(), "Incremental ORP3 framer failed on failure packet.");
        const auto parsed = okuread::prototype::parse_worker_packet(pkt);
        require(parsed.kind == okuread::prototype::ipc::Kind::failure, "Expected ORP3 Kind::failure.");
        okuread::prototype::ipc::Reader r{parsed.payload};
        const auto tok = r.token();
        const auto msg = r.text();
        r.end();
        require(tok.session == 9 && tok.request == 13 && msg == "simulated failure",
                "ORP3 failure payload mismatch.");
    }

#ifdef OKUREAD_LINUX_WORKER_PATH
    // 12. Real oku_read_linux_worker (mandatory when built) emits ORP3 Kind::failure
    //     preserving caller session/request token even on invalid CLI arguments.
    {
        const std::filesystem::path worker(OKUREAD_LINUX_WORKER_PATH);
        require(std::filesystem::is_regular_file(worker),
                "Configured oku_read_linux_worker binary is missing.");
        Process child(worker, {"--width", "not-a-number", "--session", "41", "--request", "99"});
        std::vector<std::byte> buf, pkt;
        const auto end = Clock::now() + std::chrono::seconds(5);
        while (child.read_some(buf, 65536)) {
            require(Clock::now() < end, "Real worker bad-arg run did not finish.");
            child.wait_output(200);
        }
        require(child.wait(1000) && child.exited() && child.exit_code() == 1,
                "Real worker bad-arg run did not exit 1.");
        require(try_pop_orp3_packet(buf, pkt) && buf.empty(),
                "Real worker bad-arg run did not emit valid ORP3 packet.");
        const auto parsed = okuread::prototype::parse_worker_packet(pkt);
        require(parsed.kind == okuread::prototype::ipc::Kind::failure,
                "Real worker bad-arg run did not emit Kind::failure.");
        okuread::prototype::ipc::Reader r{parsed.payload};
        const auto tok = r.token();
        const auto msg = r.text();
        r.end();
        require(tok.session == 41 && tok.request == 99 && !msg.empty(),
                "Real worker bad-arg failure packet lost caller session/request token.");
    }
#endif
}

void test_incremental_orp3_framing() {
    using namespace okuread::prototype;
    const auto pkt = encode_worker_failure_packet({1, 2}, "ok");

    // Fragmented header + body + trailing bytes.
    std::vector<std::byte> stream;
    std::vector<std::byte> popped;
    for (std::size_t i = 0; i < 6; ++i) stream.push_back(pkt[i]);
    require(!try_pop_orp3_packet(stream, popped), "Fragmented 6-byte header must wait.");
    for (std::size_t i = 6; i < pkt.size() - 1; ++i) stream.push_back(pkt[i]);
    require(!try_pop_orp3_packet(stream, popped), "Premature EOF body must wait.");
    stream.push_back(pkt.back());
    stream.push_back(std::byte{0xAA}); // trailing byte belonging to next frame
    require(try_pop_orp3_packet(stream, popped) && popped == pkt && stream.size() == 1,
            "Framer must pop exact packet and preserve trailing bytes.");

    // Exact 4 MiB limit accepted vs 4 MiB + 1 refused.
    std::vector<std::byte> hdr(sizeof(ipc::Header));
    ipc::Header h{ipc::magic, ipc::maximum_payload, static_cast<std::uint32_t>(ipc::Kind::result)};
    std::memcpy(hdr.data(), &h, sizeof(h));
    require(!try_pop_orp3_packet(hdr, popped), "Exact 4 MiB header is valid and waits for payload.");

    h.bytes = ipc::maximum_payload + 1;
    std::memcpy(hdr.data(), &h, sizeof(h));
    bool refused_over = false;
    try { (void)try_pop_orp3_packet(hdr, popped); }
    catch (const Failure&) { refused_over = true; }
    require(refused_over, "4 MiB + 1 payload header must be refused.");
}

void test_xdg_paths() {
    // Pure resolution (never reads real owner env).
    const auto defaults = resolve_xdg_paths({"/home/alice", "", "", ""});
    require(defaults.config_dir == "/home/alice/.config/okuread" &&
            defaults.cache_dir == "/home/alice/.cache/okuread" &&
            defaults.data_dir == "/home/alice/.local/share/okuread",
            "Default XDG paths resolve under HOME.");

    // Relative XDG_*_HOME ignored per XDG spec (including relative paths with "..").
    const auto ignored_rel = resolve_xdg_paths({"/home/alice", "../rel/cfg", "rel/cache", "./data"});
    require(ignored_rel.config_dir == defaults.config_dir &&
            ignored_rel.cache_dir == defaults.cache_dir &&
            ignored_rel.data_dir == defaults.data_dir,
            "Relative XDG_*_HOME values must fall back to HOME defaults.");

    // Explicit absolute overrides respected; models live in data_dir, separate from cache_dir.
    const auto custom = resolve_xdg_paths({"/home/alice", "/etc/custom-cfg", "/var/tmp/c", "/srv/data"});
    require(custom.config_dir == "/etc/custom-cfg/okuread" &&
            custom.cache_dir == "/var/tmp/c/okuread" &&
            custom.data_dir == "/srv/data/okuread",
            "Explicit absolute XDG paths resolve cleanly.");

    auto throws_invalid = [](auto&& fn) {
        try { fn(); return false; } catch (const std::invalid_argument&) { return true; }
    };
    require(throws_invalid([] { (void)resolve_xdg_paths({"", "", "", ""}); }),
            "Empty HOME must be rejected.");
    require(throws_invalid([] { (void)resolve_xdg_paths({"relative/home", "", "", ""}); }),
            "Relative HOME must be rejected.");
    require(throws_invalid([] { (void)resolve_xdg_paths({"/home/alice", "/home/alice/../bob", "", ""}); }),
            "'..' traversal in absolute XDG_CONFIG_HOME must be rejected before normalization.");
    require(throws_invalid([] {
        std::string with_nul("/home/alice");
        with_nul.push_back('\0');
        with_nul += "/evil";
        (void)resolve_xdg_paths({with_nul, "", "", ""});
    }), "Embedded NUL in HOME must be rejected.");
    require(throws_invalid([] {
        std::string bad_leaf("oku");
        bad_leaf.push_back('\0');
        (void)resolve_xdg_paths({"/home/alice", "", "", ""}, bad_leaf);
    }), "Embedded NUL in app_name must be rejected.");

    // Private directory opening: symlinked parent allowed (dotfiles ~/.config),
    // symlinked okuread leaf refused, existing 0755 and 0500 dirs enforced to exact 0700.
    namespace fs = std::filesystem;
    const fs::path root = make_exclusive_temp_dir("okuread_xdg_test_");
    struct Cleanup {
        fs::path p;
        ~Cleanup() { std::error_code ec; fs::remove_all(p, ec); }
    } cleanup{root};

    fs::create_directories(root / "real_config");
    fs::create_symlink(root / "real_config", root / "linked_config");

    {
        const auto paths = resolve_xdg_paths({root.string(), (root / "linked_config").string(), "", ""});
        auto fd = open_private_app_dir(paths.config_dir);
        struct stat st{};
        require(::fstat(fd.value, &st) == 0 && S_ISDIR(st.st_mode) && (st.st_mode & 0777u) == 0700u,
                "open_private_app_dir allows symlinked parent and creates exact 0700 leaf.");
    }
    // Existing 0755 leaf tightened to 0700.
    {
        const fs::path loose = root / "real_config" / "loose_leaf";
        require(::mkdir(loose.c_str(), 0755) == 0, "mkdir 0755 failed.");
        require(::chmod(loose.c_str(), 0755) == 0, "chmod 0755 failed.");
        auto fd = open_private_app_dir(loose);
        struct stat st{};
        require(::fstat(fd.value, &st) == 0 && (st.st_mode & 0777u) == 0700u,
                "open_private_app_dir must tighten existing 0755 leaf to 0700.");
    }
    // Existing 0500 leaf fixed to exact 0700.
    {
        const fs::path readonly_leaf = root / "real_config" / "ro_leaf";
        require(::mkdir(readonly_leaf.c_str(), 0700) == 0, "mkdir ro_leaf failed.");
        require(::chmod(readonly_leaf.c_str(), 0500) == 0, "chmod 0500 failed.");
        auto fd = open_private_app_dir(readonly_leaf);
        struct stat st{};
        require(::fstat(fd.value, &st) == 0 && (st.st_mode & 0777u) == 0700u,
                "open_private_app_dir must enforce exact 0700 on 0500 leaf.");
    }
    // Symlinked leaf refused.
    fs::create_directories(root / "target_dir");
    fs::create_symlink(root / "target_dir", root / "real_config" / "symlink_leaf");
    bool refused_leaf_link = false;
    try { (void)open_private_app_dir(root / "real_config" / "symlink_leaf"); }
    catch (const std::runtime_error&) { refused_leaf_link = true; }
    require(refused_leaf_link, "open_private_app_dir must refuse a symlinked application directory.");
}

} // namespace

int main(int argc, char** argv) {
    if (argc == 2) {
        const std::string_view cmd(argv[1]);
        if (cmd == "--burst") return child_burst();
        if (cmd == "--hold") { ::sleep(20); return 0; }
        if (cmd == "--delayed") {
            ::usleep(60000);
            const unsigned char v = 0x47;
            return write_all(STDOUT_FILENO, &v, 1) ? 0 : 2;
        }
        if (cmd == "--exit42") return 42;
        if (cmd == "--self-kill") { ::kill(::getpid(), SIGKILL); return 1; }
        if (cmd == "--grandchild-hold") return child_grandchild(0);
        if (cmd == "--grandchild-default-leader") return child_grandchild(1);
        if (cmd == "--grandchild-exited-leader") return child_grandchild(2);
        if (cmd == "--echo-stdin") return child_echo_stdin();
        if (cmd == "--check-sighup-dfl") return child_check_sighup_dfl();
        if (cmd == "--stderr-flood") return child_stderr_flood();
        if (cmd == "--orp3-failure") return child_orp3_failure();
        return 77;
    }
    if (argc != 1) return 77;
    try {
        const auto self = executable_directory() / "oku_read_linux_process_tests";
        test_process_transport(self);
        test_incremental_orp3_framing();
        test_xdg_paths();
        std::puts("{\"event\":\"linux_process_transport\",\"passed\":true,\"chunked_bytes\":2097289,"
                  "\"bounded_queue_bytes\":65536,\"windows_created\":false,\"capture_used\":false}");
        return 0;
    } catch (const Failure& f) {
        std::fprintf(stderr, "FAIL linux_process_transport (line %u): %s\n", f.line, f.what());
        return 1;
    } catch (const std::exception& ex) {
        std::fprintf(stderr, "FAIL linux_process_transport exception: %s\n", ex.what());
        return 1;
    }
}
