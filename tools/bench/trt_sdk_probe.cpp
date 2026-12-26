// Opt-in only. Compile the same probe against each SDK and run in separate
// processes so that SDKs with identical DLL names cannot share a loader.
#include <cuda_runtime_api.h>
#include <NvInfer.h>
#include <NvOnnxParser.h>
#include "prototype/native_precision.hpp"
#include "okuread/ocr/plan_version.hpp"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

namespace {
using namespace nvinfer1;
using Clock = std::chrono::steady_clock;
using Path = std::filesystem::path;

struct Logger final : ILogger {
    void log(Severity severity, const char* message) noexcept override {
        if (severity <= Severity::kWARNING) std::cerr << message << '\n';
    }
} logger;

double ms(Clock::time_point start) {
    return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
}
void require(bool ok, const char* error) {
    if (!ok) throw std::runtime_error(error);
}
void check(cudaError_t result) {
    if (result != cudaSuccess) throw std::runtime_error(cudaGetErrorString(result));
}
template<class T> auto own(T* object) {
    require(object != nullptr, "TensorRT object creation failed");
    return std::unique_ptr<T>(object);
}
std::vector<char> read(const Path& path) {
    auto size = std::filesystem::file_size(path);
    require(size > 0 && size <= (1ULL << 30), "invalid file length");
    std::vector<char> bytes(size);
    std::ifstream in(path, std::ios::binary);
    in.exceptions(std::ios::failbit | std::ios::badbit);
    in.read(bytes.data(), size);
    return bytes;
}
void write(const Path& path, const void* data, size_t size) {
    std::ofstream out(path, std::ios::binary);
    out.exceptions(std::ios::failbit | std::ios::badbit);
    out.write(static_cast<const char*>(data), size);
    out.close();
}

// The Medium profiles and the native FP16 rewrite of engine.cpp. Both SDKs get
// the same graph, so the standard runtime's own operations are left out.
void build(const std::string& task, const Path& model, const Path& plan, cudaStream_t stream) {
    require(task == "det" || task == "rec" || task == "rec1" || task == "rec8", "invalid task");
    const bool det = task == "det";
    const int fixed = task == "rec1" ? 1 : task == "rec8" ? 8 : 0;
    const auto bytes = read(model);
    const auto start = Clock::now();
    okuread::prototype::native_precision::Weights weights;
    auto builder = own(createInferBuilder(logger));
    auto network = own(builder->createNetworkV2(0));
    auto parser = own(nvonnxparser::createParser(*network, logger));
    require(parser->parse(bytes.data(), bytes.size()), "ONNX parse failed");
    okuread::prototype::native_precision::Apply(*network, weights, [] { return false; });
    auto config = own(builder->createBuilderConfig());
    config->setMemoryPoolLimit(MemoryPoolType::kWORKSPACE, 256ULL << 20);
    config->setMaxAuxStreams(0);
    config->setProfileStream(stream);
    config->setBuilderOptimizationLevel((det ? okuread::detector_plan : okuread::recognizer_plan).optimization_level);
#ifdef TRT_MAJOR_RTX
    require(config->setNbComputeCapabilities(1) &&
            config->setComputeCapability(ComputeCapability::kCURRENT, 0), "cannot target this GPU");
#endif
    auto* profile = builder->createOptimizationProfile();
    const char* input = network->getInput(0)->getName();
    if (fixed) network->getInput(0)->setDimensions(Dims4{fixed,3,48,1024});
    const Dims4 min = det ? Dims4{1,3,32,32} : Dims4{fixed ? fixed : 1,3,48,1024};
    const Dims4 opt = det ? Dims4{1,3,544,960} : Dims4{fixed ? fixed : 8,3,48,1024};
    const Dims4 max = det ? Dims4{1,3,960,960} : opt;
    require(profile && profile->setDimensions(input, OptProfileSelector::kMIN, min) &&
            profile->setDimensions(input, OptProfileSelector::kOPT, opt) &&
            profile->setDimensions(input, OptProfileSelector::kMAX, max) &&
            config->addOptimizationProfile(profile) == 0, "profile rejected");
    auto engine = own(builder->buildSerializedNetwork(*network, *config));
    check(cudaStreamSynchronize(stream));
    const double elapsed = ms(start);
    write(plan, engine->data(), engine->size());
    std::cout << "{\"build_ms\":" << elapsed << ",\"plan_bytes\":" << engine->size() << "}" << std::endl;
}

// Implements the same line protocol as tensorrt_inference.cpp. Only locally
// generated, trusted plans may be used. Never open plans from a download.
void run(const Path& plan, Dims4 shape, const Path& input, const Path& output, cudaStream_t stream) {
    const auto bytes = read(plan);
    const auto data = read(input);
    auto volume = [](const Dims& dims) {
        size_t size = sizeof(float);
        require(dims.nbDims >= 1 && dims.nbDims <= 4, "invalid tensor rank");
        for (int i = 0; i < dims.nbDims; ++i) {
            require(dims.d[i] > 0 && dims.d[i] <= (1ULL << 30) / size, "invalid tensor dimension");
            size *= dims.d[i];
        }
        return size;
    };
    require(data.size() == volume(shape), "invalid input");
    const auto start = Clock::now();
    auto runtime = own(createInferRuntime(logger));
    auto engine = own(runtime->deserializeCudaEngine(bytes.data(), bytes.size()));
#ifdef TRT_MAJOR_RTX
    // Complete specialization before capture so replay never pins fallback kernels.
    auto config = own(engine->createRuntimeConfig());
    config->setDynamicShapesKernelSpecializationStrategy(DynamicShapesKernelSpecializationStrategy::kEAGER);
    auto context = own(engine->createExecutionContext(config.get()));
#else
    auto context = own(engine->createExecutionContext());
#endif
    require(engine->getNbIOTensors() == 2, "unexpected I/O count");
    auto in = engine->getIOTensorName(0), out = engine->getIOTensorName(1);
    if (engine->getTensorIOMode(in) == TensorIOMode::kOUTPUT) std::swap(in, out);
    require(engine->getTensorDataType(in) == DataType::kFLOAT && engine->getTensorDataType(out) == DataType::kFLOAT &&
            context->setInputShape(in, shape), "invalid I/O");
    const auto dims = context->getTensorShape(out);
    const auto size = volume(dims);
    void *x{}, *y{};
    check(cudaMalloc(&x, data.size()));
    check(cudaMalloc(&y, size));
    require(context->setTensorAddress(in, x) && context->setTensorAddress(out, y), "binding failed");
    check(cudaMemcpyAsync(x, data.data(), data.size(), cudaMemcpyHostToDevice, stream));
    require(context->enqueueV3(stream), "first inference failed");
    check(cudaStreamSynchronize(stream));
    const double first = ms(start);
    cudaGraph_t graph{};
    cudaGraphExec_t exec{};
    check(cudaStreamBeginCapture(stream, cudaStreamCaptureModeThreadLocal));
    require(context->enqueueV3(stream), "graph capture failed");
    check(cudaStreamEndCapture(stream, &graph));
    check(cudaGraphInstantiateWithFlags(&exec, graph, 0));
    check(cudaGraphDestroy(graph));
    check(cudaGraphUpload(exec, stream));
    check(cudaStreamSynchronize(stream));
    int cudaVersion{};
    cudaDeviceProp gpu{};
    check(cudaRuntimeGetVersion(&cudaVersion));
    check(cudaGetDeviceProperties(&gpu, 0));
    std::cout << "{\"event\":\"ready\",\"sdk\":\"" << NV_TENSORRT_MAJOR << '.' << NV_TENSORRT_MINOR
              << '.' << NV_TENSORRT_PATCH << '.' << NV_TENSORRT_BUILD << "\",\"cuda_runtime\":" << cudaVersion
              << ",\"sm\":" << gpu.major * 10 + gpu.minor << ",\"load_first_ms\":" << first
              << ",\"output_shape\":[";
    for (int i = 0; i < dims.nbDims; ++i) std::cout << (i ? "," : "") << dims.d[i];
    std::cout << "]}" << std::endl;
    std::string op;
    while (std::cin >> op) {
        if (op == "QUIT") {
            std::cout << "{\"event\":\"quit\"}" << std::endl;
            break;
        }
        if (op == "DUMP") {
            std::vector<char> result(size);
            check(cudaMemcpy(result.data(), y, size, cudaMemcpyDeviceToHost));
            write(output, result.data(), size);
            std::cout << "{\"event\":\"dump\"}" << std::endl;
            continue;
        }
        int count{};
        require((op == "WARMUP" || op == "BURST") && (std::cin >> count) && count > 0 && count <= 10000,
                "invalid command");
        std::vector<double> samples(count);
        for (auto& elapsed : samples) {
            const auto before = Clock::now();
            check(cudaGraphLaunch(exec, stream));
            check(cudaStreamSynchronize(stream));
            elapsed = ms(before);
        }
        std::cout << "{\"event\":\"" << (op == "BURST" ? "burst" : "warmup") << "\",\"ms\":[";
        for (int i = 0; i < count; ++i) std::cout << (i ? "," : "") << samples[i];
        std::cout << "]}" << std::endl;
    }
    check(cudaGraphExecDestroy(exec));
    check(cudaFree(y));
    check(cudaFree(x));
}
} // namespace

int main(int argc, char** argv) try {
    require(getInferLibMajorVersion() == NV_TENSORRT_MAJOR && getInferLibMinorVersion() == NV_TENSORRT_MINOR &&
            getInferLibPatchVersion() == NV_TENSORRT_PATCH && getInferLibBuildVersion() == NV_TENSORRT_BUILD,
            "runtime DLL does not match SDK headers");
    check(cudaSetDevice(0));
    cudaStream_t stream{};
    check(cudaStreamCreateWithFlags(&stream, cudaStreamNonBlocking));
    if (argc == 5 && std::string(argv[1]) == "--build") {
        build(argv[2], argv[3], argv[4], stream);
    } else {
        require(argc == 11 && std::string(argv[6]) == "--burst" && std::string(argv[7]) == "--input" &&
                std::string(argv[9]) == "--output", "use compare_trt_sdks.py");
        const std::string task = argv[2];
        require(task == "det" || task == "rec" || task == "rec1" || task == "rec8", "invalid task");
        run(Path(argv[1]) / (task + ".plan"),
            Dims4{std::stoi(argv[3]), 3, std::stoi(argv[4]), std::stoi(argv[5])}, argv[8], argv[10], stream);
    }
    check(cudaStreamDestroy(stream));
    return 0;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
