#include "ncnn_engine.hpp"
#include <okuread/ocr/artifacts.hpp>
#include <okuread/ocr/verified_file.hpp>
#include <ncnn/datareader.h>
#include <ncnn/gpu.h>
#include <ncnn/net.h>
#include <algorithm>
#include <cstring>
#include <mutex>
#include <stdexcept>

namespace okuread::vulkan {
namespace {

constexpr std::uint64_t kMaxParamBytes = 16ULL * 1024 * 1024;
constexpr std::uint64_t kMaxBinBytes = 512ULL * 1024 * 1024;
constexpr std::uint64_t kMaxDictBytes = 2ULL * 1024 * 1024;

// Bounds-checked ncnn::DataReader over a verified in-memory weight buffer so
// truncated or malformed .ncnn.bin payloads can never read past buffer end.
class BoundedMemoryReader final : public ncnn::DataReader {
public:
    BoundedMemoryReader(const unsigned char* data, std::size_t size) noexcept
        : data_(data), size_(size), pos_(0) {}

    std::size_t read(void* buf, std::size_t n) const override {
        if (pos_ >= size_) return 0;
        const std::size_t avail = size_ - pos_;
        const std::size_t to_copy = std::min(n, avail);
        if (to_copy > 0) {
            std::memcpy(buf, data_ + pos_, to_copy);
            pos_ += to_copy;
        }
        return to_copy;
    }

    [[nodiscard]] std::size_t position() const noexcept { return pos_; }

private:
    const unsigned char* data_;
    std::size_t size_;
    mutable std::size_t pos_;
};

// Ref-counted process-lifetime ncnn Vulkan instance so multiple NcnnEngine
// instances share one VkInstance safely without premature teardown.
struct NcnnGpuGuard {
    NcnnGpuGuard() {
        std::lock_guard lock(mutex_);
        if (refs_ == 0) {
            ncnn::create_gpu_instance();
        }
        ++refs_;
    }
    ~NcnnGpuGuard() {
        std::lock_guard lock(mutex_);
        if (refs_ > 0 && --refs_ == 0) {
            ncnn::destroy_gpu_instance();
        }
    }
    NcnnGpuGuard(const NcnnGpuGuard&) = delete;
    NcnnGpuGuard& operator=(const NcnnGpuGuard&) = delete;
private:
    static inline std::mutex mutex_;
    static inline int refs_{0};
};

int select_ncnn_gpu(InferenceBackend backend) {
    const int count = ncnn::get_gpu_count();
    int fallback_gpu = -1;
    for (int i = 0; i < count; ++i) {
        const auto& info = ncnn::get_gpu_info(i);
        const bool is_cpu = (info.type() == 3u) ||
                            (std::string_view(info.device_name()).find("llvmpipe") != std::string_view::npos);
        if (backend == InferenceBackend::vulkan_cpu) {
            if (is_cpu) return i;
        } else if (backend == InferenceBackend::vulkan_gpu) {
            if (!is_cpu) {
                if (info.type() == 0u) return i; // discrete GPU first
                if (fallback_gpu < 0) fallback_gpu = i; // integrated / virtual GPU
            }
        }
    }
    return fallback_gpu;
}

} // namespace

struct NcnnEngine::Impl {
    std::unique_ptr<NcnnGpuGuard> gpu_guard;
    ncnn::Net net;
    std::vector<std::byte> verified_bin; // kept alive for load_model(const unsigned char*)
    std::string device_name;
    std::string param_sha;
    std::string bin_sha;
    InferenceBackend backend{InferenceBackend::cpu};
};

NcnnEngine::NcnnEngine(const std::filesystem::path& param_path,
                       const std::filesystem::path& bin_path,
                       const NcEngineOptions& options)
    : impl_(std::make_unique<Impl>()) {
    auto param_file = read_verified(param_path, kMaxParamBytes);
    auto bin_file = read_verified(bin_path, kMaxBinBytes);

    impl_->param_sha = hex_digest(param_file.digest);
    impl_->bin_sha = hex_digest(bin_file.digest);
    if (!options.expected_param_sha256.empty() && impl_->param_sha != options.expected_param_sha256) {
        throw std::runtime_error("Verified ncnn param digest mismatch.");
    }
    if (!options.expected_bin_sha256.empty() && impl_->bin_sha != options.expected_bin_sha256) {
        throw std::runtime_error("Verified ncnn weights digest mismatch.");
    }
    if (options.expected_param_bytes != 0 && param_file.bytes.size() != options.expected_param_bytes) {
        throw std::runtime_error("Verified ncnn param size mismatch.");
    }
    if (options.expected_bin_bytes != 0 && bin_file.bytes.size() != options.expected_bin_bytes) {
        throw std::runtime_error("Verified ncnn weights size mismatch.");
    }

    impl_->backend = options.backend;
    impl_->net.opt.num_threads = std::max(1, options.cpu_threads);
    impl_->net.opt.use_fp16_arithmetic = false;
    impl_->net.opt.use_bf16_storage = false;

    if (options.backend == InferenceBackend::vulkan_gpu || options.backend == InferenceBackend::vulkan_cpu) {
        impl_->gpu_guard = std::make_unique<NcnnGpuGuard>();
        const int gpu_idx = select_ncnn_gpu(options.backend);
        if (gpu_idx < 0) {
            throw std::runtime_error("No matching Vulkan device available for ncnn inference.");
        }
        impl_->net.opt.use_vulkan_compute = true;
        const bool use_fp16 = options.fp16 && (options.backend == InferenceBackend::vulkan_gpu);
        impl_->net.opt.use_fp16_packed = use_fp16;
        impl_->net.opt.use_fp16_storage = use_fp16;
        impl_->net.set_vulkan_device(gpu_idx);
        impl_->device_name = ncnn::get_gpu_info(gpu_idx).device_name();
    } else {
        impl_->net.opt.use_vulkan_compute = false;
        impl_->net.opt.use_fp16_packed = false;
        impl_->net.opt.use_fp16_storage = false;
        impl_->device_name = "ncnn-cpu";
    }

    // Null-terminate the verified param text in memory.
    std::string param_text(reinterpret_cast<const char*>(param_file.bytes.data()), param_file.bytes.size());
    if (impl_->net.load_param_mem(param_text.c_str()) != 0) {
        throw std::runtime_error("Failed to parse verified ncnn param graph.");
    }

    impl_->verified_bin = std::move(bin_file.bytes);
    if (impl_->verified_bin.empty()) {
        throw std::runtime_error("Verified ncnn weight buffer is empty.");
    }
    // Load through a bounds-checked DataReader so truncated or corrupted
    // weights never read past the verified buffer. DataReader copies weights
    // into ncnn's own layer buffers, so release the temporary copy afterward.
    BoundedMemoryReader reader(reinterpret_cast<const unsigned char*>(impl_->verified_bin.data()),
                               impl_->verified_bin.size());
    if (impl_->net.load_model(reader) != 0 || reader.position() == 0 || reader.position() > impl_->verified_bin.size()) {
        throw std::runtime_error("Failed to load verified ncnn model weights from memory.");
    }
    impl_->verified_bin.clear();
    impl_->verified_bin.shrink_to_fit();
}

NcnnEngine::~NcnnEngine() {
    // Destroy Net before releasing the GPU instance guard.
    if (impl_) {
        impl_->net.clear();
        impl_->gpu_guard.reset();
    }
}

const std::string& NcnnEngine::device_name() const noexcept { return impl_->device_name; }
const std::string& NcnnEngine::param_sha256() const noexcept { return impl_->param_sha; }
const std::string& NcnnEngine::bin_sha256() const noexcept { return impl_->bin_sha; }
InferenceBackend NcnnEngine::active_backend() const noexcept { return impl_->backend; }

DetectorOutput NcnnEngine::run_detector(std::span<const float> nchw, int height, int width) const {
    if (height < 32 || width < 32 || height > 960 || width > 960 ||
        (height % 32) != 0 || (width % 32) != 0) {
        throw std::invalid_argument("Invalid detector input shape.");
    }
    const std::size_t plane = static_cast<std::size_t>(height) * static_cast<std::size_t>(width);
    if (nchw.size() < 3 * plane) {
        throw std::invalid_argument("Detector input tensor is smaller than 3*H*W.");
    }

    ncnn::Mat in(width, height, 3);
    for (int c = 0; c < 3; ++c) {
        std::memcpy(static_cast<float*>(in.channel(c)), nchw.data() + static_cast<std::size_t>(c) * plane,
                    plane * sizeof(float));
    }

    ncnn::Extractor ex = impl_->net.create_extractor();
    if (ex.input("in0", in) != 0) {
        throw std::runtime_error("ncnn detector input binding failed.");
    }
    ncnn::Mat out;
    if (ex.extract("out0", out) != 0) {
        throw std::runtime_error("ncnn detector inference failed.");
    }
    if (out.dims != 3 || out.c != 1 || out.h < 1 || out.w < 1) {
        throw std::runtime_error("Unexpected ncnn detector output dimensions.");
    }

    DetectorOutput result;
    result.height = out.h;
    result.width = out.w;
    result.map.resize(static_cast<std::size_t>(out.h) * static_cast<std::size_t>(out.w));
    const float* ch0 = static_cast<const float*>(out.channel(0));
    std::memcpy(result.map.data(), ch0, result.map.size() * sizeof(float));
    return result;
}

RecognizerOutput NcnnEngine::run_recognizer(std::span<const float> nchw, int width) const {
    if (width < 32 || width > 1024 || (width % 8) != 0) {
        throw std::invalid_argument("Invalid recognizer input width.");
    }
    const std::size_t plane = 48u * static_cast<std::size_t>(width);
    if (nchw.size() < 3 * plane) {
        throw std::invalid_argument("Recognizer input tensor is smaller than 3*48*W.");
    }

    ncnn::Mat in(width, 48, 3);
    for (int c = 0; c < 3; ++c) {
        std::memcpy(static_cast<float*>(in.channel(c)), nchw.data() + static_cast<std::size_t>(c) * plane,
                    plane * sizeof(float));
    }

    ncnn::Extractor ex = impl_->net.create_extractor();
    if (ex.input("in0", in) != 0) {
        throw std::runtime_error("ncnn recognizer input binding failed.");
    }
    ncnn::Mat out;
    if (ex.extract("out0", out) != 0) {
        throw std::runtime_error("ncnn recognizer inference failed.");
    }
    if (out.dims != 2 || out.h < 1 || out.w < 1) {
        throw std::runtime_error("Unexpected ncnn recognizer output dimensions.");
    }

    RecognizerOutput result;
    result.steps = out.h;
    result.classes = out.w;
    result.probs.resize(static_cast<std::size_t>(out.h) * static_cast<std::size_t>(out.w));
    for (int y = 0; y < out.h; ++y) {
        const float* row = out.row(y);
        std::memcpy(result.probs.data() + static_cast<std::size_t>(y) * static_cast<std::size_t>(out.w),
                    row, static_cast<std::size_t>(out.w) * sizeof(float));
    }
    return result;
}

std::vector<std::string> load_verified_dictionary(const std::filesystem::path& path,
                                                  std::string_view expected_sha256,
                                                  unsigned expected_classes) {
    const auto verified = read_verified(path, kMaxDictBytes);
    if (!expected_sha256.empty() && hex_digest(verified.digest) != expected_sha256) {
        throw std::runtime_error("OCR dictionary digest mismatch.");
    }
    const auto& bytes = verified.bytes;
    if (bytes.size() < 12 || std::memcmp(bytes.data(), "ORDICT01", 8) != 0) {
        throw std::runtime_error("OCR dictionary header is invalid.");
    }
    auto read_u32 = [&](std::size_t offset) -> std::uint32_t {
        if (offset > bytes.size() - 4) {
            throw std::runtime_error("OCR dictionary is truncated.");
        }
        std::uint32_t value{};
        std::memcpy(&value, bytes.data() + offset, 4);
        return value;
    };
    const std::uint32_t count = read_u32(8);
    if (expected_classes > 0 && count != expected_classes) {
        throw std::runtime_error("OCR dictionary class count mismatch.");
    }
    std::vector<std::string> result;
    result.reserve(count);
    std::size_t offset = 12;
    for (std::uint32_t i = 0; i < count; ++i) {
        const std::uint32_t len = read_u32(offset);
        offset += 4;
        if (len > 64 || len > bytes.size() - offset || (len == 0 && i != 0)) {
            throw std::runtime_error("OCR dictionary token is invalid.");
        }
        result.emplace_back(reinterpret_cast<const char*>(bytes.data() + offset), len);
        offset += len;
    }
    if (offset != bytes.size() || result.empty() || result.back() != " ") {
        throw std::runtime_error("OCR dictionary termination is invalid.");
    }
    return result;
}

} // namespace okuread::vulkan
