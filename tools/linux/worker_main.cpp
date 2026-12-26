// One-shot offscreen Linux OCR worker fixture emitting framed ORP3 binary
// packets on stdout (matching the Windows worker -> snapshot decoder wire).
// Fixture tool only: CPU BGRA file input is for offscreen testing and is not
// the Omarchy Wayland/DMA-BUF capture interface (decision 0002).
#ifdef OKUREAD_USE_TENSORRT
#include "cuda_fixture.hpp"
#else
#include "ocr_pipeline.hpp"
#endif
#if !defined(OKUREAD_USE_CPU) && !defined(OKUREAD_USE_TENSORRT)
#include "model_pins.hpp"
#else
#include <sys/resource.h>
#endif
#include "snapshot_native.hpp"
#include "worker_snapshot_wire.hpp"
#include <cerrno>
#include <charconv>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <fcntl.h>
#include <fstream>
#include <limits>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <sys/prctl.h>
#include <unistd.h>
#include <vector>

namespace {

bool write_all_fd(int fd, std::span<const std::byte> data) {
    const auto* ptr = reinterpret_cast<const unsigned char*>(data.data());
    std::size_t remaining = data.size();
    while (remaining > 0) {
        const ssize_t n = ::write(fd, ptr, remaining);
        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (n == 0) return false;
        ptr += static_cast<std::size_t>(n);
        remaining -= static_cast<std::size_t>(n);
    }
    return true;
}

int parse_int_strict(std::string_view s, const char* flag) {
    if (s.empty()) throw std::invalid_argument(std::string("Empty integer value for ") + flag);
    int value = 0;
    const auto [ptr, ec] = std::from_chars(s.data(), s.data() + s.size(), value);
    if (ec != std::errc{} || ptr != s.data() + s.size()) {
        throw std::invalid_argument(std::string("Invalid integer value for ") + flag);
    }
    return value;
}

std::uint64_t parse_u64_strict(std::string_view s, const char* flag) {
    if (s.empty()) throw std::invalid_argument(std::string("Empty unsigned value for ") + flag);
    std::uint64_t value = 0;
    const auto [ptr, ec] = std::from_chars(s.data(), s.data() + s.size(), value);
    if (ec != std::errc{} || ptr != s.data() + s.size()) {
        throw std::invalid_argument(std::string("Invalid unsigned value for ") + flag);
    }
    return value;
}

} // namespace

int main(int argc, char** argv) {
    // Broken pipe reports EPIPE rather than killing the worker silently.
    std::signal(SIGPIPE, SIG_IGN);
    // Prevent core dumps from ever writing screen pixels to disk (fail closed).
    if (::prctl(PR_SET_DUMPABLE, 0, 0, 0, 0) != 0) {
        std::fprintf(stderr, "Worker failed to disable core dumps (PR_SET_DUMPABLE).\n");
        return 1;
    }

    // Protect the binary ORP3 stream from any library or Vulkan layer output:
    // move the original stdout to a private close-on-exec descriptor and point
    // fd 1 at stderr so stray library logs never corrupt protocol framing.
    // Fail closed if protection cannot be established.
    const int wire_fd = ::fcntl(STDOUT_FILENO, F_DUPFD_CLOEXEC, 3);
    if (wire_fd < 0 || ::dup2(STDERR_FILENO, STDOUT_FILENO) < 0) {
        if (wire_fd >= 0) ::close(wire_fd);
        std::fprintf(stderr, "Worker failed to isolate binary protocol stdout.\n");
        return 1;
    }
    struct FdGuard {
        int fd;
        ~FdGuard() { if (fd >= 0) ::close(fd); }
    } wire_guard{wire_fd};

    using namespace okuread;
#ifdef OKUREAD_USE_CPU
    // Lower only this worker's scheduling priority. Never raise inherited nice.
    (void)::nice(5);
#elif !defined(OKUREAD_USE_TENSORRT)
    using namespace okuread::vulkan;
#endif
#ifndef OKUREAD_USE_TENSORRT
    using namespace okuread::gpu_ocr;
#endif

    // Pre-scan --session / --request best-effort so argument-parsing failures
    // still carry the caller's request token when supplied.
    std::uint64_t session = 1, request = 1;
    for (int i = 1; i + 1 < argc; ++i) {
        const std::string_view arg(argv[i]);
        if (arg == "--session") {
            std::uint64_t v = 0;
            const std::string_view val(argv[i + 1]);
            const auto [ptr, ec] = std::from_chars(val.data(), val.data() + val.size(), v);
            if (ec == std::errc{} && ptr == val.data() + val.size()) session = v;
        } else if (arg == "--request") {
            std::uint64_t v = 0;
            const std::string_view val(argv[i + 1]);
            const auto [ptr, ec] = std::from_chars(val.data(), val.data() + val.size(), v);
            if (ec == std::errc{} && ptr == val.data() + val.size()) request = v;
        }
    }
    try {
#ifdef OKUREAD_USE_TENSORRT
        std::filesystem::path models;
#else
        OcrPipelineConfig cfg;
#endif
#if !defined(OKUREAD_USE_CPU) && !defined(OKUREAD_USE_TENSORRT)
        std::filesystem::path manifest_path;
        std::string manifest_sha256;
        std::string det_key = "det/medium";
        std::string rec_key = "rec/medium";
#endif
        std::filesystem::path bgra_path;
        int desktop_x = 0, desktop_y = 0, width = 0, height = 0, scale = 2;
        bool normalize_labels = true;
        bool self_decode_check = false;

        for (int i = 1; i < argc; ++i) {
            const std::string_view arg(argv[i]);
            auto next = [&](const char* flag) -> std::string_view {
                if (i + 1 >= argc) throw std::invalid_argument(std::string("Missing value for ") + flag);
                return argv[++i];
            };
#ifdef OKUREAD_USE_TENSORRT
            if (arg == "--models") models=next("--models");
#elif defined(OKUREAD_USE_CPU)
            if (arg == "--models") {
                const std::filesystem::path root(next("--models"));
                cfg.detector=root/"det/medium/inference.onnx";
                cfg.recognizer=root/"rec/medium/inference.onnx";
                cfg.tiny_detector=root/"det/tiny/inference.onnx";
                cfg.small_recognizer=root/"rec/small/inference.onnx";
                cfg.dictionary=root/"rec/medium/dictionary.bin";
            }
#else
            if (arg == "--manifest") manifest_path = next("--manifest");
            else if (arg == "--manifest-sha256") manifest_sha256 = std::string(next("--manifest-sha256"));
            else if (arg == "--det-key") det_key = std::string(next("--det-key"));
            else if (arg == "--rec-key") rec_key = std::string(next("--rec-key"));
            else if (arg == "--det-param") cfg.det_param = next("--det-param");
            else if (arg == "--det-bin") cfg.det_bin = next("--det-bin");
            else if (arg == "--rec-param") cfg.rec_param = next("--rec-param");
            else if (arg == "--rec-bin") cfg.rec_bin = next("--rec-bin");
            else if (arg == "--dict") cfg.dictionary = next("--dict");
            else if (arg == "--allow-unpinned-models") cfg.allow_unpinned_models = true;
#endif
            else if (arg == "--bgra") bgra_path = next("--bgra");
            else if (arg == "--x") desktop_x = parse_int_strict(next("--x"), "--x");
            else if (arg == "--y") desktop_y = parse_int_strict(next("--y"), "--y");
            else if (arg == "--width") width = parse_int_strict(next("--width"), "--width");
            else if (arg == "--height") height = parse_int_strict(next("--height"), "--height");
            else if (arg == "--scale") scale = parse_int_strict(next("--scale"), "--scale");
            else if (arg == "--session") session = parse_u64_strict(next("--session"), "--session");
            else if (arg == "--request") request = parse_u64_strict(next("--request"), "--request");
            else if (arg == "--no-normalize-labels") normalize_labels = false;
#if !defined(OKUREAD_USE_CPU) && !defined(OKUREAD_USE_TENSORRT)
            else if (arg == "--fp32") cfg.fp16 = false;
#endif
            else if (arg == "--self-decode-check") self_decode_check = true;
            else if (arg == "--backend") {
                const auto b = next("--backend");
#ifdef OKUREAD_USE_TENSORRT
                if (b != "cuda") throw std::invalid_argument("Expected CUDA backend.");
#elif defined(OKUREAD_USE_CPU)
                if (b != "cpu") throw std::invalid_argument("This worker only supports CPU OCR.");
#else
                if (b == "vulkan-gpu") {
                    cfg.vulkan_preference = DevicePreference::gpu_only;
                    cfg.inference_backend = InferenceBackend::vulkan_gpu;
                } else if (b == "vulkan-cpu") {
                    cfg.vulkan_preference = DevicePreference::cpu_only;
                    cfg.inference_backend = InferenceBackend::vulkan_cpu;
                } else if (b == "cpu") {
                    cfg.vulkan_preference = DevicePreference::prefer_gpu;
                    cfg.inference_backend = InferenceBackend::cpu;
                } else {
                    throw std::invalid_argument("Unknown backend: " + std::string(b));
                }
#endif
            } else {
                throw std::invalid_argument("Unknown option: " + std::string(arg));
            }
        }

#ifdef OKUREAD_USE_TENSORRT
        const bool missing_models = models.empty() || models.filename()!="models" || !normalize_labels;
#else
        const bool missing_models = cfg.dictionary.empty();
#endif
        if (bgra_path.empty() || missing_models ||
            width < 1 || height < 1 || width > 16384 || height > 16384 ||
            (scale != 1 && scale != 2)) {
            throw std::invalid_argument(
                "Invalid worker arguments: require --bgra, verified models, valid --width/--height (1..16384), --scale 1|2.");
        }
        const std::uint64_t expected_bytes_u64 =
            static_cast<std::uint64_t>(width) * static_cast<std::uint64_t>(height) * 4ULL;
        constexpr std::uint64_t kMaxBgraBytes = 128ULL * 1024ULL * 1024ULL;
        if (expected_bytes_u64 > kMaxBgraBytes) {
            throw std::invalid_argument("BGRA fixture dimensions exceed bounded allocation limit.");
        }
        const std::size_t expected_bytes = static_cast<std::size_t>(expected_bytes_u64);

#if !defined(OKUREAD_USE_CPU) && !defined(OKUREAD_USE_TENSORRT)
        if (!cfg.allow_unpinned_models) {
            if (manifest_path.empty() || (!manifest_sha256.empty() && manifest_sha256 != kManifestSha256))
                throw std::runtime_error("Use the pinned manifest or explicitly allow development models.");
            manifest_sha256 = kManifestSha256;
        }
        if (!manifest_path.empty()) {
            load_ncnn_manifest(manifest_path, det_key, rec_key, cfg, manifest_sha256, "rec/small", "det/tiny");
        }
#endif
        std::ifstream f(bgra_path, std::ios::binary | std::ios::ate);
        if (!f) throw std::runtime_error("Cannot open BGRA fixture: " + bgra_path.string());
        const auto pos = f.tellg();
        if (pos < 0 || static_cast<std::uint64_t>(pos) < expected_bytes_u64) {
            throw std::runtime_error("BGRA fixture is smaller than width*height*4.");
        }
        f.seekg(0);
        std::vector<std::uint8_t> pixels(expected_bytes);
#ifdef OKUREAD_USE_CPU
        struct Clear {
            std::vector<std::uint8_t>& data;
            ~Clear() { explicit_bzero(data.data(),data.size()); }
        } clear{pixels};
#endif
        if (!f.read(reinterpret_cast<char*>(pixels.data()), static_cast<std::streamsize>(expected_bytes))) {
            throw std::runtime_error("Incomplete read from BGRA fixture.");
        }

#ifdef OKUREAD_USE_TENSORRT
        const auto result=analyze_cuda_fixture(models.parent_path(),pixels,width,height,scale);
        const double elapsed=result.elapsed_ms;
#else
        OcrPipeline pipeline(cfg);
        const auto result = pipeline.analyze_bgra(pixels, width, height, {}, scale, normalize_labels);
        const double elapsed=result.timing.total_ms;
#endif
        const std::vector<prototype::WorkerSnapshotPage> pages{
            {{desktop_x, desktop_y, width, height}, result.words}
        };
        const prototype::WorkerSnapshotMetrics metrics{
            elapsed,
            expected_bytes_u64,
            0.0,
            0.0,
            false,
            0
        };
        const auto packet = prototype::encode_worker_snapshot_packet({session, request}, pages, metrics);

        if (self_decode_check) {
            const auto parsed = prototype::parse_worker_packet(packet);
            prototype::ipc::Reader r{parsed.payload};
            const auto snap = native_decode::decode_snapshot(r);
            const auto oan1 = native_decode::encode_app_stdout(snap, /*best_effort=*/false);
            if (oan1.code != 0) throw std::runtime_error("OAN1 self-decode failed.");
        }
        if (!write_all_fd(wire_fd, packet)) {
            std::fprintf(stderr, "Failed writing ORP3 result packet to wire descriptor.\n");
            return 1;
        }
        return 0;
    } catch (const std::exception& ex) {
        const auto fail_packet = prototype::encode_worker_failure_packet({session, request}, ex.what());
        (void)write_all_fd(wire_fd, fail_packet);
        std::fprintf(stderr, "Worker failure: %s\n", ex.what());
        return 1;
    }
}
