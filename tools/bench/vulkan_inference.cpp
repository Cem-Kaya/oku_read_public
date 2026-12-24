// Generated-tensor Vulkan (ncnn) GPU inference microbenchmark.
// The companion Python driver supplies identical FP32 input to both runtimes,
// interleaves balanced AB/BA bursts in persistent mode, and checks untimed
// outputs for finiteness, shape, and decision agreement.
#include "model_pins.hpp"
#include "ocr_pipeline.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <io.h>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

using namespace okuread::vulkan;
using namespace okuread::gpu_ocr;

namespace {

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

int parse_strict_int(std::string_view text, const char* label) {
    if (text.empty()) throw std::invalid_argument(std::string("Empty integer for ") + label);
    std::size_t pos = 0;
    const std::string s(text);
    const int value = std::stoi(s, &pos);
    if (pos != s.size()) throw std::invalid_argument(std::string("Invalid integer for ") + label);
    return value;
}

std::vector<float> read_tensor_file(const std::filesystem::path& path, std::size_t expected_elements) {
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    if (!in) throw std::runtime_error("Could not open input tensor file.");
    const auto size = in.tellg();
    const std::size_t expected_bytes = expected_elements * sizeof(float);
    if (size < 0 || static_cast<std::size_t>(size) != expected_bytes) {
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
    const std::size_t bytes = data.size() * sizeof(float);
    if (!out.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(bytes))) {
        throw std::runtime_error("Failed to write output tensor file.");
    }
}

struct Options {
    std::filesystem::path manifest_path;
    bool detect{false};
    int count{1};
    bool fp16{false};
    bool burst_mode{false};
    int oneshot_iters{60};
    std::filesystem::path input_path;
    std::filesystem::path output_path;
};

Options parse_args(int argc, char** argv) {
    Options opts;
    if (argc < 5) {
        throw std::invalid_argument(
            "Usage: oku_read_vulkan_inference <manifest.json> <det|rec> <count> <fp16|fp32> "
            "[--burst --input <path> --output <path> | --iters <N> [--input <path>] [--output <path>]]");
    }
    opts.manifest_path = argv[1];

    const std::string_view task_arg = argv[2];
    if (task_arg == "det") opts.detect = true;
    else if (task_arg == "rec") opts.detect = false;
    else throw std::invalid_argument("Task must be 'det' or 'rec'.");

    opts.count = parse_strict_int(argv[3], "count");
    if (opts.count < 1 || opts.count > 8) throw std::invalid_argument("Bad count (expected 1..8).");

    const std::string_view prec_arg = argv[4];
    if (prec_arg == "fp16") opts.fp16 = true;
    else if (prec_arg == "fp32") opts.fp16 = false;
    else throw std::invalid_argument("Precision must be 'fp16' or 'fp32'.");

    for (int i = 5; i < argc; ++i) {
        const std::string_view flag = argv[i];
        if (flag == "--burst") {
            opts.burst_mode = true;
        } else if (flag == "--input" && i + 1 < argc) {
            opts.input_path = argv[++i];
        } else if (flag == "--output" && i + 1 < argc) {
            opts.output_path = argv[++i];
        } else if (flag == "--iters" && i + 1 < argc) {
            opts.oneshot_iters = parse_strict_int(argv[++i], "--iters");
            if (opts.oneshot_iters < 1 || opts.oneshot_iters > 10000) {
                throw std::invalid_argument("Invalid --iters value (expected 1..10000).");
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

} // namespace

int main(int argc, char** argv) try {
    const Options opts = parse_args(argc, argv);
    const int h = opts.detect ? 960 : 48;
    const int w = opts.detect ? 960 : 512;
    const int expected_rows = opts.detect ? h : 64;
    const int expected_cols = opts.detect ? w : 18710;
    const std::size_t sample_input_elements =
        3ull * static_cast<std::size_t>(h) * static_cast<std::size_t>(w);
    const std::size_t total_input_elements =
        static_cast<std::size_t>(opts.count) * sample_input_elements;
    const std::size_t sample_output_elements =
        static_cast<std::size_t>(expected_rows) * static_cast<std::size_t>(expected_cols);
    const std::size_t total_output_elements =
        static_cast<std::size_t>(opts.count) * sample_output_elements;

    OcrPipelineConfig config;
    load_ncnn_manifest(opts.manifest_path, "det/medium", "rec/medium", config, kManifestSha256);

    NcEngineOptions options;
    options.backend = InferenceBackend::vulkan_gpu;
    options.fp16 = opts.fp16;
    options.expected_param_sha256 = opts.detect ? config.det_param_sha256 : config.rec_param_sha256;
    options.expected_bin_sha256 = opts.detect ? config.det_bin_sha256 : config.rec_bin_sha256;
    options.expected_param_bytes = opts.detect ? config.det_param_bytes : config.rec_param_bytes;
    options.expected_bin_bytes = opts.detect ? config.det_bin_bytes : config.rec_bin_bytes;

    ContextOptions context;
    context.preference = DevicePreference::gpu_only;
    options.runtime = std::make_shared<NcnnRuntime>([&](void* instance, std::span<void* const> candidates) {
        std::vector<VkPhysicalDevice> devices;
        devices.reserve(candidates.size());
        for (auto* device : candidates) devices.push_back(static_cast<VkPhysicalDevice>(device));
        return Context::select_physical_device(static_cast<VkInstance>(instance), devices, context);
    });
    if (options.runtime->is_cpu()) {
        throw std::runtime_error("Refusing CPU software Vulkan device.");
    }

    const auto& gpu = options.runtime->handles();
    context.borrowed = {
        static_cast<VkInstance>(gpu.instance),
        static_cast<VkPhysicalDevice>(gpu.physical),
        static_cast<VkDevice>(gpu.device),
        static_cast<VkQueue>(gpu.queue),
        gpu.queue_family,
    };
    Context ctx(context);
    NcnnEngine net(
        opts.detect ? config.det_param : config.rec_param,
        opts.detect ? config.det_bin : config.rec_bin,
        options);
    if (net.active_backend() != InferenceBackend::vulkan_gpu) {
        throw std::runtime_error("ncnn did not stay on vulkan_gpu backend.");
    }

    std::vector<float> host_input;
    if (!opts.input_path.empty()) {
        host_input = read_tensor_file(opts.input_path, total_input_elements);
    } else {
        _setmode(_fileno(stdin), _O_BINARY);
        host_input.resize(total_input_elements);
        if (std::fread(host_input.data(), sizeof(float), total_input_elements, stdin) != total_input_elements) {
            throw std::runtime_error("Short binary input on stdin.");
        }
    }

    std::vector<Buffer> inputs;
    std::vector<Buffer> outputs;
    std::vector<GpuInput> graphs;
    inputs.reserve(static_cast<std::size_t>(opts.count));
    outputs.reserve(static_cast<std::size_t>(opts.count));
    graphs.reserve(static_cast<std::size_t>(opts.count));

    const std::size_t input_bytes_per_sample = sample_input_elements * sizeof(float);
    const std::size_t output_bytes_per_sample = sample_output_elements * sizeof(float);
    for (int i = 0; i < opts.count; ++i) {
        const float* sample_ptr = host_input.data() + static_cast<std::size_t>(i) * sample_input_elements;
        auto& input = inputs.emplace_back(ctx.create_storage_buffer(input_bytes_per_sample));
        input.upload(sample_ptr, input_bytes_per_sample);
        outputs.push_back(ctx.create_storage_buffer(output_bytes_per_sample));
        graphs.push_back({{reinterpret_cast<std::uint64_t>(input.handle()), 0, input_bytes_per_sample}, h, w});
    }

    const auto run_once = [&]() {
        std::vector<std::uint8_t> filled(static_cast<std::size_t>(opts.count), 0);
        const GpuOutputSink sink = [&](std::size_t index, int rows, int cols) -> GpuTensor {
            if (index >= outputs.size()) {
                throw std::runtime_error("Output index out of range.");
            }
            if (rows != expected_rows || cols != expected_cols) {
                throw std::runtime_error("Unexpected output shape.");
            }
            if (filled[index] != 0) {
                throw std::runtime_error("Duplicate output write for sample index.");
            }
            filled[index] = 1;
            return {reinterpret_cast<std::uint64_t>(outputs[index].handle()), 0, output_bytes_per_sample};
        };
        if (opts.detect) net.run_detector_gpu(graphs, sink);
        else net.run_recognizer_gpu(graphs, sink);
        if (!std::all_of(filled.begin(), filled.end(), [](std::uint8_t v) { return v == 1; })) {
            throw std::runtime_error("Missing output sample from ncnn Vulkan inference.");
        }
    };

    const auto download_outputs = [&]() -> std::vector<float> {
        std::vector<float> host_output(total_output_elements);
        for (int i = 0; i < opts.count; ++i) {
            float* dst = host_output.data() + static_cast<std::size_t>(i) * sample_output_elements;
            outputs[static_cast<std::size_t>(i)].download(dst, output_bytes_per_sample);
        }
        return host_output;
    };

    const std::string out_shape_json = opts.detect
        ? ("[" + std::to_string(opts.count) + ",1," + std::to_string(h) + "," + std::to_string(w) + "]")
        : ("[" + std::to_string(opts.count) + "," + std::to_string(expected_rows) + "," + std::to_string(expected_cols) + "]");
    const std::string in_shape_json =
        "[" + std::to_string(opts.count) + ",3," + std::to_string(h) + "," + std::to_string(w) + "]";

    if (opts.burst_mode) {
        std::fprintf(
            stdout,
            "{\"event\":\"ready\",\"device\":\"%s\",\"task\":\"%s\",\"batch\":%d,"
            "\"precision\":\"%s\",\"backend\":\"vulkan_gpu\","
            "\"input_shape\":%s,\"output_shape\":%s,"
            "\"param_sha256\":\"%s\",\"bin_sha256\":\"%s\"}\n",
            json_escape(net.device_name()).c_str(),
            opts.detect ? "det" : "rec",
            opts.count,
            opts.fp16 ? "fp16" : "fp32",
            in_shape_json.c_str(),
            out_shape_json.c_str(),
            json_escape(net.param_sha256()).c_str(),
            json_escape(net.bin_sha256()).c_str());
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
                    run_once();
                }
                std::fprintf(stdout, "{\"event\":\"warmup\",\"count\":%d}\n", count);
                std::fflush(stdout);
            } else if (cmd == "BURST") {
                int count = 0;
                if (!(iss >> count) || count < 1 || count > 10000) {
                    throw std::invalid_argument("Invalid BURST count.");
                }
                std::vector<double> samples;
                samples.reserve(static_cast<std::size_t>(count));
                for (int i = 0; i < count; ++i) {
                    const auto start = std::chrono::steady_clock::now();
                    run_once();
                    const std::chrono::duration<double, std::milli> elapsed =
                        std::chrono::steady_clock::now() - start;
                    samples.push_back(elapsed.count());
                }
                std::fprintf(stdout, "{\"event\":\"burst\",\"count\":%d,\"ms\":[", count);
                for (std::size_t i = 0; i < samples.size(); ++i) {
                    if (i) std::fputc(',', stdout);
                    std::fprintf(stdout, "%.6f", samples[i]);
                }
                std::fprintf(stdout, "]}\n");
                std::fflush(stdout);
            } else if (cmd == "DUMP") {
                const auto host_output = download_outputs();
                write_tensor_file(opts.output_path, host_output);
                std::fprintf(stdout, "{\"event\":\"dump\",\"elements\":%zu,\"bytes\":%zu}\n",
                             host_output.size(), host_output.size() * sizeof(float));
                std::fflush(stdout);
            } else if (cmd == "QUIT") {
                std::fprintf(stdout, "{\"event\":\"quit\"}\n");
                std::fflush(stdout);
                break;
            } else {
                throw std::invalid_argument("Unknown command: " + cmd);
            }
        }
        return 0;
    }

    // One-shot mode: preserves earlier stderr/stdout contract.
    std::fprintf(stderr, "device=%s\n", net.device_name().c_str());
    std::fprintf(stderr, "precision=%s\n", opts.fp16 ? "fp16" : "fp32");
    std::fprintf(stderr, "output_shape=%s\n", out_shape_json.c_str());
    for (int i = 0; i < opts.oneshot_iters; ++i) {
        const auto start = std::chrono::steady_clock::now();
        run_once();
        const std::chrono::duration<double, std::milli> elapsed =
            std::chrono::steady_clock::now() - start;
        std::fprintf(stderr, "ms=%.6f\n", elapsed.count());
    }
    const auto host_output = download_outputs();
    if (!opts.output_path.empty()) {
        write_tensor_file(opts.output_path, host_output);
    } else {
        _setmode(_fileno(stdout), _O_BINARY);
        if (std::fwrite(host_output.data(), sizeof(float), total_output_elements, stdout) != total_output_elements) {
            throw std::runtime_error("Short binary output on stdout.");
        }
    }
    return 0;
} catch (const std::exception& e) {
    std::cerr << "error=" << e.what() << '\n';
    return 1;
}
