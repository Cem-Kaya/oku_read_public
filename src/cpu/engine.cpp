#include "engine.hpp"
#include "dictionary.hpp"
#include <okuread/ocr/verified_file.hpp>
#ifdef _WIN32
#include <windows.h>
#else
#include <sched.h>
#include <fstream>
#include <set>
#include <string.h>
#endif
#define ORT_API_MANUAL_INIT
#ifdef _MSC_VER
#pragma warning(push, 0)
#endif
#include <onnxruntime_cxx_api.h>
#ifdef _MSC_VER
#pragma warning(pop)
#endif
#include <array>
#include <new>
#include <cstdlib>
#include <string>
#include <bit>

namespace okuread::cpu {
unsigned physical_threads() noexcept {
#ifdef _WIN32
    // One lane per available physical core, regardless of SMT. Count
    // both efficiency and performance cores, across processor groups.
    DWORD_PTR allowed{},system{};
    const bool restricted=GetProcessAffinityMask(GetCurrentProcess(),&allowed,&system)
                          && allowed && allowed!=system;
    GROUP_AFFINITY group{};
    const bool filter=restricted && GetThreadGroupAffinity(GetCurrentThread(),&group);
    DWORD bytes{};
    GetLogicalProcessorInformationEx(RelationProcessorCore,nullptr,&bytes);
    auto data=std::unique_ptr<std::byte[]>(bytes ? new(std::nothrow) std::byte[bytes] : nullptr);
    unsigned cores=0;
    if (data && GetLogicalProcessorInformationEx(RelationProcessorCore,
            reinterpret_cast<PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX>(data.get()),&bytes)) {
        for (DWORD i=0;i<bytes;) {
            const auto* core=reinterpret_cast<PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX>(data.get()+i);
            if (!core->Size || core->Size>bytes-i) break;
            i+=core->Size;
            const auto& cpu=core->Processor;
            if (!filter || std::any_of(cpu.GroupMask,cpu.GroupMask+cpu.GroupCount,[&](const GROUP_AFFINITY& a) {
                return a.Group==group.Group && (a.Mask & allowed);
            })) ++cores;
        }
    }
    if (cores) return cores;
    if (filter) return static_cast<unsigned>(std::popcount(allowed));
#else
    // Respect taskset/cpuset restrictions and collapse SMT siblings.
    cpu_set_t allowed{};
    if (sched_getaffinity(0,sizeof(allowed),&allowed)==0) {
        try {
            std::set<std::string> cores;
            for (int i=0;i<CPU_SETSIZE;++i) {
                if (!CPU_ISSET(i,&allowed)) continue;
                std::ifstream input("/sys/devices/system/cpu/cpu"+std::to_string(i)+"/topology/thread_siblings_list");
                std::string siblings;
                if (!(input>>siblings)) return static_cast<unsigned>(CPU_COUNT(&allowed));
                cores.insert(std::move(siblings));
            }
            if (!cores.empty()) return static_cast<unsigned>(cores.size());
        } catch (...) { return static_cast<unsigned>(CPU_COUNT(&allowed)); }
    }
#endif
    return std::max(1u,std::thread::hardware_concurrency());
}

void Buffer::Delete::operator()(float* p) const noexcept {
#ifdef _WIN32
    SecureZeroMemory(p, bytes);
#else
    explicit_bzero(p,bytes);
#endif
    delete[] p;
}

bool Engine::supported() noexcept {
    static const auto* api = [] {
        const auto* p = OrtGetApiBase()->GetApi(ORT_API_VERSION);
        if (p) Ort::InitApi(p);
        return p;
    }();
    return api != nullptr;
}

namespace {
// Provider choice happens once, with verified weights and before any image
// is submitted. Never replay a read when an execution provider fails.
Ort::Session create_session(Ort::Env& env,const VerifiedBytes& model,unsigned threads) {
    const auto options_for_cpu=[threads] {
        Ort::SessionOptions options;
        options.SetIntraOpNumThreads(static_cast<int>(threads));
        options.SetExecutionMode(ExecutionMode::ORT_SEQUENTIAL);
        options.AddConfigEntry("session.intra_op.allow_spinning","0");
        options.DisableCpuMemArena();
        return options;
    };
    const auto load=[&](const Ort::SessionOptions& options) {
        return Ort::Session(env,model.bytes.data(),model.bytes.size(),options);
    };
#ifdef OKUREAD_CPU_ONEDNN
    // Some system builds bundle oneDNN. It selects processor-specific
    // kernels for supported operators, falling back to the CPU EP elsewhere.
    // Limit OpenMP in this dedicated worker before the provider initializes.
    const auto count=std::to_string(threads);
#ifdef _WIN32
    const bool limited=_putenv_s("OMP_NUM_THREADS",count.c_str())==0;
#else
    const bool limited=setenv("OMP_NUM_THREADS",count.c_str(),1)==0;
#endif
    try {
        const auto providers=Ort::GetAvailableProviders();
        if (limited && std::find(providers.begin(),providers.end(),"DnnlExecutionProvider")!=providers.end()) {
            const auto& api=Ort::GetApi();
            OrtDnnlProviderOptions* raw{};
            Ort::ThrowOnError(api.CreateDnnlProviderOptions(&raw));
            std::unique_ptr<OrtDnnlProviderOptions,decltype(api.ReleaseDnnlProviderOptions)>
                settings(raw,api.ReleaseDnnlProviderOptions);
            const char* key="use_arena";
            const char* value="0";
            Ort::ThrowOnError(api.UpdateDnnlProviderOptions(raw,&key,&value,1));
            auto options=options_for_cpu();
            options.AppendExecutionProvider_Dnnl(*settings);
            return load(options);
        }
    } catch (const Ort::Exception&) {
        // A system runtime can advertise a provider without its dependencies.
    }
#endif
#if defined(OKUREAD_CPU_ARM_BF16) && (defined(_M_ARM64) || defined(__aarch64__))
    try {
        auto options=options_for_cpu();
        // MLAS checks CPU capability before using any BF16 instructions.
        // Keep FP32 model I/O, including probabilities used by the decoder.
        options.AddConfigEntry("mlas.enable_gemm_fastmath_arm64_bfloat16","1");
        return load(options);
    } catch (const Ort::Exception&) {
        // Older runtimes may reject this optimization.
    }
#endif
    return load(options_for_cpu());
}
}

struct Engine::Impl {
    Ort::Session session{nullptr};
    Ort::MemoryInfo memory = Ort::MemoryInfo::CreateCpu(OrtDeviceAllocator, OrtMemTypeDefault);
    std::string input, output;
    bool detector;
    Impl(const Context& context, const VerifiedBytes& model, bool det) : detector(det) {
        static Ort::Env env=[] {
            Ort::Env local(ORT_LOGGING_LEVEL_ERROR, "OkuRead");
            local.DisableTelemetryEvents();
            return local;
        }();
        session=create_session(env,model,context.threads);
        Ort::AllocatorWithDefaultOptions alloc;
        input = session.GetInputNameAllocated(0, alloc).get();
        output = session.GetOutputNameAllocated(0, alloc).get();
    }
};

Engine::Engine(const Context& context, const std::filesystem::path& path, std::string_view pin, bool detector) {
    if (!supported()) throw std::runtime_error("Incompatible ONNX Runtime");
    VerifiedBytes model;
    try {
        model = read_verified(path, 96ULL << 20);
        if (model.digest != parse_digest(std::string(pin))) throw std::runtime_error("Wrong model digest");
    } catch (const std::exception& error) {
        throw gpu_ocr::ModelVerificationError(error.what());
    }
    impl_ = std::make_unique<Impl>(context, model, detector);
}
Engine::~Engine() = default;

void Engine::run(float* input, float* output, int batch, int h, int w) {
    auto& engine = *impl_;
    const std::array<std::int64_t,4> in{batch,3,h,w}, detector{batch,1,h,w};
    const std::array<std::int64_t,3> recognizer{batch,w/8,18710};
    const std::size_t n = static_cast<std::size_t>(batch) * w;
    auto x = Ort::Value::CreateTensor<float>(engine.memory, input, n * h * 3, in.data(), in.size());
    auto y = engine.detector
        ? Ort::Value::CreateTensor<float>(engine.memory, output, n * h, detector.data(), detector.size())
        : Ort::Value::CreateTensor<float>(engine.memory, output, n / 8 * 18710, recognizer.data(), recognizer.size());
    const char* from = engine.input.c_str();
    const char* to = engine.output.c_str();
    engine.session.Run(Ort::RunOptions{nullptr}, &from, &x, 1, &to, &y, 1);
}
}
