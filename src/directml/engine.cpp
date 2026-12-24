#include "engine.hpp"
#include <okuread/ocr/artifacts.hpp>
#include <okuread/ocr/verified_file.hpp>
#include <windows.h>
#include <d3d12.h>
#include <dxgi1_4.h>
#include <wrl/client.h>
// Resolve ONNX Runtime when an Engine is created, not during static
// initialization, so the worker can verify or delay-load the DLL first.
#define ORT_API_MANUAL_INIT
#pragma warning(push, 0)
#include <DirectML.h>
#include <onnxruntime_cxx_api.h>
#include <dml_provider_factory.h>
#pragma warning(pop)
#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <list>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace okuread::directml {
namespace {

using Microsoft::WRL::ComPtr;

constexpr std::uint64_t kMaxModelBytes = 512ULL * 1024 * 1024;
constexpr std::int64_t kClasses = 18710;
// Upper bounds on cached graphs. Memory pressure can lower them.
constexpr std::size_t kMaxDetectorGraphs = 8;
constexpr std::size_t kMaxRecognizerGraphs = 12;
// Symbolic dimension names in the shipped models. compile() rejects a model
// whose input is still dynamic after these are fixed.
constexpr const char* kDimensions[] = {"DynamicDimension.0", "DynamicDimension.1", "DynamicDimension.2"};

std::string hex(HRESULT result) {
    char text[16];
    std::snprintf(text, sizeof(text), "0x%08lX", static_cast<unsigned long>(result));
    return text;
}

void require(HRESULT result, const char* what) {
    if (FAILED(result)) throw UnsupportedError(std::string(what) + " (" + hex(result) + ").");
}

const OrtApi& initialize_runtime() {
    static const OrtApi* const api = [] {
        // Null when an older onnxruntime.dll, such as the one in System32, is loaded.
        const OrtApi* found = OrtGetApiBase()->GetApi(ORT_API_VERSION);
        if (found) Ort::InitApi(found);
        return found;
    }();
    if (!api) throw UnsupportedError("The loaded ONNX Runtime is too old for the DirectML engine.");
    return *api;
}

ComPtr<IDMLDevice> create_dml_device(ID3D12Device* device) {
    ComPtr<IDMLDevice> result;
    // Same minimum feature level that ONNX Runtime requests for its own devices.
    require(DMLCreateDevice1(device, DML_CREATE_DEVICE_FLAG_NONE, DML_FEATURE_LEVEL_5_0, IID_PPV_ARGS(&result)),
            "DirectML is not available on this device");
    return result;
}

bool same_object(IUnknown* a, IUnknown* b) {
    ComPtr<IUnknown> first, second;
    return a && b && SUCCEEDED(a->QueryInterface(IID_PPV_ARGS(&first))) &&
           SUCCEEDED(b->QueryInterface(IID_PPV_ARGS(&second))) && first == second;
}

std::vector<std::byte> read_model(const std::filesystem::path& path, std::string_view expected_sha256) {
    try {
        const Digest expected = parse_digest(std::string(expected_sha256));
        VerifiedBytes file = read_verified(path, kMaxModelBytes);
        if (file.digest != expected) throw std::runtime_error("OCR model does not match its pinned SHA-256.");
        return std::move(file.bytes);
    } catch (const std::runtime_error& e) {
        throw ModelVerificationError(e.what());
    } catch (const std::invalid_argument& e) {
        throw ModelVerificationError(e.what());
    }
}

// Lets ONNX Runtime bind a caller's buffer without copying it.
class Allocation {
public:
    Allocation(const OrtDmlApi& api, ID3D12Resource* resource) : api_(api) {
        Ort::ThrowOnError(api_.CreateGPUAllocationFromD3DResource(resource, &handle_));
    }
    ~Allocation() {
        if (OrtStatus* status = api_.FreeGPUAllocation(handle_)) Ort::GetApi().ReleaseStatus(status);
    }
    Allocation(const Allocation&) = delete;
    Allocation& operator=(const Allocation&) = delete;
    [[nodiscard]] void* get() const noexcept { return handle_; }

private:
    const OrtDmlApi& api_;
    void* handle_{};
};

struct Shape {
    int batch{}, height{}, width{};
    bool operator==(const Shape&) const = default;
};

struct Graph {
    Shape shape;
    Ort::Session session;
    std::string input_name, output_name;
    const OrtMemoryInfo* input_memory{}; // owned by the session
    const OrtMemoryInfo* output_memory{};
    std::chrono::steady_clock::time_point last_use{};
};

std::size_t float_bytes(std::span<const std::int64_t> dims) {
    std::size_t bytes = sizeof(float);
    for (const auto dim : dims) bytes *= static_cast<std::size_t>(dim);
    return bytes;
}

} // namespace

struct Engine::Impl {
    bool detector{};
    std::vector<std::byte> model;
    ComPtr<ID3D12Device> device;
    ComPtr<ID3D12CommandQueue> queue;
    ComPtr<IDMLDevice> dml;
    ComPtr<IDXGIAdapter3> adapter; // null when video memory cannot be queried
    const OrtDmlApi* api{};
    std::optional<Ort::Env> env; // releasing even a null Ort::Env needs the runtime
    std::list<Graph> graphs; // most recently used first; destroyed before env

    [[nodiscard]] std::array<std::int64_t, 4> input_dims(const Shape& s) const {
        return {s.batch, 3, s.height, s.width};
    }

    [[nodiscard]] std::vector<std::int64_t> output_dims(const Shape& s) const {
        if (detector) return {s.batch, 1, s.height, s.width};
        return {s.batch, s.width / 8, kClasses};
    }

    // Whether this process uses more than percent of its local memory budget.
    [[nodiscard]] bool above_budget(std::uint64_t percent) const {
        DXGI_QUERY_VIDEO_MEMORY_INFO info{};
        return adapter && SUCCEEDED(adapter->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &info)) &&
               info.CurrentUsage > info.Budget / 100 * percent;
    }

    Graph compile(const Shape& shape) const {
        Ort::SessionOptions options;
        // DirectML requires sequential execution without memory patterns.
        options.DisableMemPattern();
        options.SetExecutionMode(ORT_SEQUENTIAL);
        options.SetGraphOptimizationLevel(ORT_ENABLE_ALL);
        options.SetIntraOpNumThreads(1);
        options.SetInterOpNumThreads(1);
        options.AddConfigEntry("session.disable_cpu_ep_fallback", "1");
        // Fixed dimensions let the recognizer's Shape and Slice nodes fold away
        // and the whole graph compile into one DirectML operator.
        options.AddFreeDimensionOverrideByName(kDimensions[0], shape.batch);
        if (detector) {
            options.AddFreeDimensionOverrideByName(kDimensions[1], shape.height);
            options.AddFreeDimensionOverrideByName(kDimensions[2], shape.width);
        } else {
            options.AddFreeDimensionOverrideByName(kDimensions[1], shape.width);
        }
        Ort::ThrowOnError(api->SessionOptionsAppendExecutionProvider_DML1(options, dml.Get(), queue.Get()));

        Graph graph{shape, Ort::Session(*env, model.data(), model.size(), options), {}, {}};
        const auto& session = graph.session;
        if (session.GetInputCount() != 1 || session.GetOutputCount() != 1)
            throw UnsupportedError("OCR model must have one input and one output.");

        const auto input_type = session.GetInputTypeInfo(0);
        const auto output_type = session.GetOutputTypeInfo(0);
        const auto input = input_type.GetTensorTypeAndShapeInfo();
        const auto output = output_type.GetTensorTypeAndShapeInfo();
        if (input.GetElementType() != ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT ||
            output.GetElementType() != ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT)
            throw UnsupportedError("OCR model input and output must be FP32.");
        const auto wanted = input_dims(shape);
        const auto actual = input.GetShape();
        if (!std::equal(actual.begin(), actual.end(), wanted.begin(), wanted.end()))
            throw UnsupportedError("OCR model input does not accept the requested fixed shape.");
        // Inference may leave an output dimension symbolic (-1). Run() still
        // rejects a bound output of any other shape.
        const auto expected = output_dims(shape);
        const auto inferred = output.GetShape();
        if (!std::equal(inferred.begin(), inferred.end(), expected.begin(), expected.end(),
                        [](std::int64_t a, std::int64_t b) { return a < 0 || a == b; }))
            throw UnsupportedError("OCR model output has an unexpected shape.");

        // Any other location would make ONNX Runtime copy the tensor.
        const auto inputs = session.GetMemoryInfoForInputs();
        const auto outputs = session.GetMemoryInfoForOutputs();
        if (inputs.at(0).GetAllocatorName() != "DML" || outputs.at(0).GetAllocatorName() != "DML")
            throw UnsupportedError("OCR model input or output is not on the DirectML device.");
        graph.input_memory = inputs[0];
        graph.output_memory = outputs[0];

        Ort::AllocatorWithDefaultOptions allocator;
        graph.input_name = session.GetInputNameAllocated(0, allocator).get();
        graph.output_name = session.GetOutputNameAllocated(0, allocator).get();
        return graph;
    }

    Graph& graph_for(const Shape& shape) {
        const auto found = std::find_if(graphs.begin(), graphs.end(),
                                        [&](const Graph& graph) { return graph.shape == shape; });
        if (found != graphs.end()) {
            found->last_use = std::chrono::steady_clock::now();
            graphs.splice(graphs.begin(), graphs, found);
            return graphs.front();
        }
        // Make room first, so the old and new graphs do not both peak. A
        // destroyed session waits for its own submitted work.
        const std::size_t limit = detector ? kMaxDetectorGraphs : kMaxRecognizerGraphs;
        while (!graphs.empty() && (graphs.size() >= limit || above_budget(75))) graphs.pop_back();
        graphs.push_front(compile(shape));
        graphs.front().last_use = std::chrono::steady_clock::now();
        return graphs.front();
    }

    void check_buffer(ID3D12Resource* resource, std::size_t bytes) const {
        if (!resource) throw std::invalid_argument("DirectML tensor buffer is missing.");
        const D3D12_RESOURCE_DESC desc = resource->GetDesc();
        if (desc.Dimension != D3D12_RESOURCE_DIMENSION_BUFFER ||
            !(desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS) || desc.Width < bytes)
            throw std::invalid_argument("DirectML tensor buffer is too small or lacks UAV access.");
        D3D12_HEAP_PROPERTIES heap{};
        if (FAILED(resource->GetHeapProperties(&heap, nullptr)) || heap.Type != D3D12_HEAP_TYPE_DEFAULT)
            throw std::invalid_argument("DirectML tensor buffer must be in a default heap.");
        ComPtr<ID3D12Device> owner;
        if (FAILED(resource->GetDevice(IID_PPV_ARGS(&owner))) || !same_object(owner.Get(), device.Get()))
            throw std::invalid_argument("DirectML tensor buffer belongs to another device.");
    }
};

bool Engine::supports_fp16(ID3D12Device* device) try {
    if (!device) throw std::invalid_argument("DirectML needs a D3D12 device.");
    const auto dml = create_dml_device(device);
    const DML_FEATURE_QUERY_TENSOR_DATA_TYPE_SUPPORT query{DML_TENSOR_DATA_TYPE_FLOAT16};
    DML_FEATURE_DATA_TENSOR_DATA_TYPE_SUPPORT support{};
    require(dml->CheckFeatureSupport(DML_FEATURE_TENSOR_DATA_TYPE_SUPPORT, sizeof(query), &query,
                                     sizeof(support), &support),
            "DirectML could not report FP16 support");
    return support.IsSupported != FALSE;
} catch (const UnsupportedError&) {
    return false;
}

Engine::Engine(ID3D12Device* device, ID3D12CommandQueue* queue, const std::filesystem::path& path,
               std::string_view expected_sha256, bool detector)
    : impl_(std::make_unique<Impl>()) {
    if (!device || !queue) throw std::invalid_argument("DirectML needs a D3D12 device and queue.");
    ComPtr<ID3D12Device> owner;
    if (queue->GetDesc().Type != D3D12_COMMAND_LIST_TYPE_DIRECT ||
        FAILED(queue->GetDevice(IID_PPV_ARGS(&owner))) || !same_object(owner.Get(), device))
        throw std::invalid_argument("DirectML needs a DIRECT queue of the given device.");

    auto& impl = *impl_;
    impl.detector = detector;
    impl.device = device;
    impl.queue = queue;
    impl.model = read_model(path, expected_sha256);

    const OrtApi& ort = initialize_runtime();
    impl.dml = create_dml_device(device);
    ComPtr<IDXGIFactory4> factory;
    if (SUCCEEDED(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory))) &&
        FAILED(factory->EnumAdapterByLuid(device->GetAdapterLuid(), IID_PPV_ARGS(&impl.adapter))))
        impl.adapter.Reset();
    try {
        impl.env.emplace(ORT_LOGGING_LEVEL_ERROR, "okuread");
        impl.env->DisableTelemetryEvents();
        const void* api{};
        Ort::ThrowOnError(ort.GetExecutionProviderApi("DML", ORT_API_VERSION, &api));
        impl.api = static_cast<const OrtDmlApi*>(api);
    } catch (const Ort::Exception& e) {
        throw UnsupportedError(std::string("DirectML cannot run the OCR model: ") + e.what());
    }
}

Engine::~Engine() = default;

void Engine::prepare(int batch, int height, int width) {
    auto& impl = *impl_;
    const auto side = [](int value) { return value >= 32 && value <= 960 && value % 32 == 0; };
    const bool valid = impl.detector
        ? batch >= 1 && batch <= max_detector_batch && side(height) && side(width)
        : batch >= 1 && batch <= max_recognizer_batch && height == 48 &&
              (width == 256 || width == 512 || width == 1024);
    if (!valid) throw std::invalid_argument("Unsupported DirectML OCR tensor shape.");
    try {
        (void)impl.graph_for({batch, height, width});
    } catch (const Ort::Exception& e) {
        throw UnsupportedError(std::string("DirectML cannot compile the OCR model: ") + e.what());
    }
}

void Engine::run(ID3D12Resource* input, ID3D12Resource* output, int batch, int height, int width) {
    auto& impl = *impl_;
    if (impl.graphs.empty() || impl.graphs.front().shape != Shape{batch, height, width})
        prepare(batch, height, width);
    if (input == output) throw std::invalid_argument("DirectML input and output must be separate buffers.");

    const Shape shape{batch, height, width};
    const auto in_dims = impl.input_dims(shape);
    const auto out_dims = impl.output_dims(shape);
    const std::size_t in_bytes = float_bytes(in_dims);
    const std::size_t out_bytes = float_bytes(out_dims);
    impl.check_buffer(input, in_bytes);
    impl.check_buffer(output, out_bytes);

    try {
        auto& graph = impl.graphs.front();
        const Allocation in(*impl.api, input);
        const Allocation out(*impl.api, output);
        const Ort::Value in_value = Ort::Value::CreateTensor(graph.input_memory, in.get(), in_bytes, in_dims.data(),
                                                             in_dims.size(), ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT);
        Ort::Value out_value = Ort::Value::CreateTensor(graph.output_memory, out.get(), out_bytes, out_dims.data(),
                                                        out_dims.size(), ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT);
        const char* const in_name = graph.input_name.c_str();
        const char* const out_name = graph.output_name.c_str();
        graph.session.Run(Ort::RunOptions{nullptr}, &in_name, &in_value, 1, &out_name, &out_value, 1);
    } catch (const Ort::Exception& e) {
        // A failed run may leave partly recorded commands in its session.
        impl.graphs.pop_front();
        std::string message = std::string("DirectML inference failed: ") + e.what();
        const HRESULT removed = impl.device->GetDeviceRemovedReason();
        if (FAILED(removed)) message += " Device removed (" + hex(removed) + ").";
        throw std::runtime_error(message);
    }
}

bool Engine::evict_oldest(Engine& detector, Engine& recognizer) noexcept {
    auto& det = detector.impl_->graphs;
    auto& rec = recognizer.impl_->graphs;
    if (det.size() <= 1 && rec.size() <= 1) return false;
    if (rec.size() <= 1 || (det.size() > 1 && det.back().last_use <= rec.back().last_use))
        det.pop_back();
    else
        rec.pop_back();
    return true;
}

} // namespace okuread::directml
