// Opt-in generated-tensor TensorRT GPU inference microbenchmark.
// Uses OkuRead's cached prototype::Engine (native FP16 preferred plan, no
// rebuild) and standard app-path CUDA graph replay (EngineWorkspace,
// EngineOutputScratch, Stream, same_shape_upcoming=2).
// No UI, no capture, no network, no engine preparation.
#include "engine.hpp"
#include <okuread/ocr/install_paths.hpp>

#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <io.h>
#include <iostream>
#include <numeric>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {
using namespace okuread::prototype;

const char* precision_name(PlanPrecision precision) noexcept {
    switch (precision) {
    case PlanPrecision::absent: return "absent";
    case PlanPrecision::fallback_float: return "fallback_float";
    case PlanPrecision::native_fp16: return "native_fp16";
    case PlanPrecision::strict_fp32: return "strict_fp32";
    case PlanPrecision::tf32_allowed: return "tf32_allowed";
    }
    return "unknown";
}

std::string json_escape(std::string_view text) {
    std::string out;
    out.reserve(text.size() + 8);
    for (unsigned char c : text) {
        if (c == '\\' || c == '"') {
            out.push_back('\\');
            out.push_back(static_cast<char>(c));
        } else if (c >= 0x20 && c < 0x7f) {
            out.push_back(static_cast<char>(c));
        } else {
            char buf[8]{};
            std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned>(c));
            out += buf;
        }
    }
    return out;
}

std::string replay_stats_json(const ReplayStats& s) {
    char buf[512]{};
    std::snprintf(
        buf, sizeof(buf),
        "{\"captures\":%llu,\"replays\":%llu,\"plain\":%llu,\"releases\":%llu,"
        "\"refused\":%llu,\"peak_observed_bytes\":%llu,\"nodes\":%llu,"
        "\"binds\":%llu,\"shortcuts\":%llu}",
        static_cast<unsigned long long>(s.captures),
        static_cast<unsigned long long>(s.replays),
        static_cast<unsigned long long>(s.plain),
        static_cast<unsigned long long>(s.releases),
        static_cast<unsigned long long>(s.refused),
        static_cast<unsigned long long>(s.peak_observed_bytes),
        static_cast<unsigned long long>(s.nodes),
        static_cast<unsigned long long>(s.binds),
        static_cast<unsigned long long>(s.shortcuts));
    return buf;
}

std::vector<float> read_tensor_file(const std::filesystem::path& path, size_t expected_elements) {
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    if (!in) throw std::runtime_error("Could not open input tensor file.");
    const auto size = in.tellg();
    const auto expected_bytes = expected_elements * sizeof(float);
    if (size < 0 || static_cast<size_t>(size) != expected_bytes) {
        throw std::runtime_error("Input tensor file size mismatch.");
    }
    in.seekg(0);
    std::vector<float> data(expected_elements);
    if (!in.read(reinterpret_cast<char*>(data.data()), static_cast<std::streamsize>(expected_bytes))) {
        throw std::runtime_error("Failed to read input tensor file.");
    }
    return data;
}

void write_tensor_file(const std::filesystem::path& path, const std::vector<float>& data) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) throw std::runtime_error("Could not open output tensor file.");
    const auto bytes = data.size() * sizeof(float);
    if (!out.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(bytes))) {
        throw std::runtime_error("Failed to write output tensor file.");
    }
}

struct Options {
    std::filesystem::path data_root;
    bool detect{false};
    std::int64_t batch{1};
    std::int64_t height{0};
    std::int64_t width{0};
    bool burst_mode{false};
    int oneshot_iters{60};
    std::filesystem::path input_path;
    std::filesystem::path output_path;
};

Options parse_args(int argc, char** argv) {
    Options opts;
    if (argc < 6) {
        throw std::invalid_argument(
            "Usage: oku_read_tensorrt_inference <data_root|auto> <det|rec> <batch> <height> <width> "
            "[--burst --input <path> --output <path> | --iters <N>]");
    }
    const std::string_view root_arg = argv[1];
    opts.data_root = (root_arg.empty() || root_arg == "auto")
        ? okuread::installation::data_root()
        : std::filesystem::path(root_arg);
    const std::string_view task_arg = argv[2];
    if (task_arg == "det") opts.detect = true;
    else if (task_arg == "rec") opts.detect = false;
    else throw std::invalid_argument("Task must be 'det' or 'rec'.");

    opts.batch = std::stoll(argv[3]);
    opts.height = std::stoll(argv[4]);
    opts.width = std::stoll(argv[5]);
    if (opts.batch < 1 || opts.batch > 32 || opts.height < 1 || opts.width < 1) {
        throw std::invalid_argument("Invalid tensor dimensions.");
    }

    for (int i = 6; i < argc; ++i) {
        const std::string_view flag = argv[i];
        if (flag == "--burst") {
            opts.burst_mode = true;
        } else if (flag == "--input" && i + 1 < argc) {
            opts.input_path = argv[++i];
        } else if (flag == "--output" && i + 1 < argc) {
            opts.output_path = argv[++i];
        } else if (flag == "--iters" && i + 1 < argc) {
            opts.oneshot_iters = std::stoi(argv[++i]);
            if (opts.oneshot_iters < 1 || opts.oneshot_iters > 10000) {
                throw std::invalid_argument("Invalid --iters value.");
            }
        } else {
            throw std::invalid_argument("Unknown or incomplete argument.");
        }
    }
    if (opts.burst_mode && (opts.input_path.empty() || opts.output_path.empty())) {
        throw std::invalid_argument("--burst requires --input and --output file paths.");
    }
    return opts;
}

std::string shape_json(const std::vector<std::int64_t>& shape) {
    std::string out = "[";
    for (size_t i = 0; i < shape.size(); ++i) {
        if (i) out.push_back(',');
        out += std::to_string(shape[i]);
    }
    out.push_back(']');
    return out;
}
} // namespace

int main(int argc, char** argv) try {
    const Options opts = parse_args(argc, argv);

    const std::array<std::int64_t, 4> shape{opts.batch, 3, opts.height, opts.width};
    const size_t input_elements = static_cast<size_t>(shape[0]) * static_cast<size_t>(shape[1]) *
                                  static_cast<size_t>(shape[2]) * static_cast<size_t>(shape[3]);
    const size_t input_bytes = input_elements * sizeof(float);

    std::vector<float> host_input;
    if (!opts.input_path.empty()) {
        host_input = read_tensor_file(opts.input_path, input_elements);
    } else {
        _setmode(_fileno(stdin), _O_BINARY);
        host_input.resize(input_elements);
        if (std::fread(host_input.data(), sizeof(float), input_elements, stdin) != input_elements) {
            throw std::runtime_error("Short binary input on stdin.");
        }
    }

    select_device(0);
    cudaDeviceProp props{};
    check(cudaGetDeviceProperties(&props, 0), "bench_device_properties");
    int cuda_runtime_ver = 0;
    check(cudaRuntimeGetVersion(&cuda_runtime_ver), "bench_cuda_runtime_version");

    Stream stream(StreamPriority::normal);
    EngineWorkspace workspace(stream.get());
    EngineOutputScratch stage_scratch(stream.get(), 0);
    const auto cancel = [] { return false; };
    const auto progress = [](const std::string&) {};

    // Strictly cached preferred plan only: allow_preparation=false, prepare_missing=false.
    Engine engine(
        opts.data_root, opts.detect, /*device=*/0, stream.get(),
        /*allow_preparation=*/false, cancel, progress,
        EnginePrecision::preferred, /*timing=*/nullptr,
        /*prepare_missing=*/false, /*preparation=*/{},
        /*proposal_tiny=*/false, /*recognizer_small=*/false,
        &workspace, opts.detect ? nullptr : &stage_scratch,
        /*files=*/nullptr, EngineProfile::standard);

    const TensorBinding binding = engine.bind(shape);
    check(cudaMemcpyAsync(binding.input, host_input.data(), input_bytes, cudaMemcpyHostToDevice, stream.get()),
          "bench_upload_input");
    stream.wait();

    const size_t output_elements = std::accumulate(
        binding.output_shape.begin(), binding.output_shape.end(), size_t{1}, std::multiplies<>{});
    const ModelPlan plan = engine.model_plan();

    if (opts.burst_mode) {
        std::vector<std::int64_t> in_shape(shape.begin(), shape.end());
        std::fprintf(
            stdout,
            "{\"event\":\"ready\",\"device\":\"%s\",\"compute_cap\":\"%d.%d\","
            "\"cuda_runtime\":%d,\"plan_digest\":\"%s\",\"plan_precision\":\"%s\","
            "\"bf16\":%s,\"input_shape\":%s,\"output_shape\":%s,"
            "\"memory_bytes\":%zu,\"replay_reservation_bytes\":%zu}\n",
            json_escape(props.name).c_str(), props.major, props.minor, cuda_runtime_ver,
            json_escape(plan.sha256).c_str(), precision_name(plan.precision),
            engine.bf16() ? "true" : "false", shape_json(in_shape).c_str(),
            shape_json(binding.output_shape).c_str(),
            engine.memory_bytes(), engine.replay_reservation_bytes());
        std::fflush(stdout);

        std::string line;
        while (std::getline(std::cin, line)) {
            while (!line.empty() && (line.back() == '\r' || line.back() == '\n' || line.back() == ' ')) {
                line.pop_back();
            }
            if (line.empty()) continue;

            std::istringstream iss(line);
            std::string cmd;
            iss >> cmd;
            if (cmd == "WARMUP") {
                int count = 0;
                if (!(iss >> count) || count < 0 || count > 10000) {
                    throw std::invalid_argument("Invalid WARMUP count.");
                }
                for (int i = 0; i < count; ++i) {
                    engine.enqueue(stream.get(), /*same_shape_upcoming=*/2);
                    stream.wait();
                }
                std::fprintf(stdout, "{\"event\":\"warmup\",\"count\":%d,\"replay_stats\":%s}\n",
                             count, replay_stats_json(engine.replay_stats()).c_str());
                std::fflush(stdout);
            } else if (cmd == "BURST") {
                int count = 0;
                if (!(iss >> count) || count < 1 || count > 10000) {
                    throw std::invalid_argument("Invalid BURST count.");
                }
                std::vector<double> samples;
                samples.reserve(static_cast<size_t>(count));
                for (int i = 0; i < count; ++i) {
                    const auto start = std::chrono::steady_clock::now();
                    engine.enqueue(stream.get(), /*same_shape_upcoming=*/2);
                    stream.wait();
                    samples.push_back(elapsed_ms(start));
                }
                std::fprintf(stdout, "{\"event\":\"burst\",\"count\":%d,\"ms\":[", count);
                for (size_t i = 0; i < samples.size(); ++i) {
                    if (i) std::fputc(',', stdout);
                    std::fprintf(stdout, "%.6f", samples[i]);
                }
                std::fprintf(stdout, "],\"replay_stats\":%s}\n",
                             replay_stats_json(engine.replay_stats()).c_str());
                std::fflush(stdout);
            } else if (cmd == "DUMP") {
                std::vector<float> host_output(output_elements);
                check(cudaMemcpyAsync(host_output.data(), binding.output, output_elements * sizeof(float),
                                      cudaMemcpyDeviceToHost, stream.get()),
                      "bench_download_output");
                stream.wait();
                write_tensor_file(opts.output_path, host_output);
                std::fprintf(stdout, "{\"event\":\"dump\",\"elements\":%zu,\"bytes\":%zu}\n",
                             output_elements, output_elements * sizeof(float));
                std::fflush(stdout);
            } else if (cmd == "QUIT") {
                std::fprintf(stdout, "{\"event\":\"quit\",\"replay_stats\":%s}\n",
                             replay_stats_json(engine.replay_stats()).c_str());
                std::fflush(stdout);
                break;
            } else {
                throw std::invalid_argument("Unknown command: " + cmd);
            }
        }
        return 0;
    }

    // One-shot mode: mirror tools/bench/vulkan_inference.cpp conventions.
    std::fprintf(stderr, "device=%s\n", props.name);
    std::fprintf(stderr, "compute_cap=%d.%d\n", props.major, props.minor);
    std::fprintf(stderr, "cuda_runtime=%d\n", cuda_runtime_ver);
    std::fprintf(stderr, "plan_digest=%s\n", plan.sha256.c_str());
    std::fprintf(stderr, "plan_precision=%s\n", precision_name(plan.precision));
    std::fprintf(stderr, "bf16=%d\n", engine.bf16() ? 1 : 0);
    std::fprintf(stderr, "output_shape=%s\n", shape_json(binding.output_shape).c_str());
    for (int i = 0; i < opts.oneshot_iters; ++i) {
        const auto start = std::chrono::steady_clock::now();
        engine.enqueue(stream.get(), /*same_shape_upcoming=*/2);
        stream.wait();
        std::fprintf(stderr, "ms=%.6f\n", elapsed_ms(start));
    }
    std::fprintf(stderr, "replay_stats=%s\n", replay_stats_json(engine.replay_stats()).c_str());

    std::vector<float> host_output(output_elements);
    check(cudaMemcpyAsync(host_output.data(), binding.output, output_elements * sizeof(float),
                          cudaMemcpyDeviceToHost, stream.get()),
          "bench_download_output");
    stream.wait();
    if (!opts.output_path.empty()) {
        write_tensor_file(opts.output_path, host_output);
    } else {
        _setmode(_fileno(stdout), _O_BINARY);
        if (std::fwrite(host_output.data(), sizeof(float), output_elements, stdout) != output_elements) {
            throw std::runtime_error("Short binary output on stdout.");
        }
    }
    return 0;
} catch (const std::exception& e) {
    std::fprintf(stderr, "error=%s\n", e.what());
    return 1;
}
