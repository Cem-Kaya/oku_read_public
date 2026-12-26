#include <cstdlib>
#include <cstdio>
// TensorRT loading/profile and native-BF16 policy extracted from OkuFlow
// src/common/uct_tensorrt.cpp at c0e33a22bcdd9e711a114d3c155134b36242534d.
// Qt IO and publication are replaced by bounded native snapshots and OkuRead's
// tested nonreplacing publisher. Retain third_party/okuflow/LICENSE notices.
#include "engine.hpp"
#include "ocr_platform.hpp"
#ifndef _WIN32
#include <dlfcn.h>
#include <fcntl.h>
#include <unistd.h>
#endif
#include "isolated_desktop.hpp"
#include "native_precision.hpp"
#include "compact_medium.hpp"
#ifndef OKUREAD_TENSORRT_RTX
#include "model_plugins.hpp"
#endif
#include "plan_bytes.hpp"
#include "read_failure.hpp"
#include <okuread/prototype/ocr_types.hpp>
#include <okuread/ocr/artifacts.hpp>
#include <okuread/ocr/verified_file.hpp>
#include <okuread/ocr/resident_assets.hpp>
#include <okuread/ocr/install_paths.hpp>
#include <NvOnnxParser.h>
#if defined(OKUREAD_TENSORRT_RTX) != defined(TRT_MAJOR_RTX)
#error "The selected TensorRT SDK does not match the configured CUDA worker."
#endif
#include <algorithm>
#include <array>
#include <cctype>
#include <cstring>
#include <format>
#include <future>
#include <map>
#include <mutex>
#include <thread>
#include <optional>
#include <string_view>

namespace okuread::prototype {
namespace {
bool bucket_experiment() {
    static const bool enabled=[] {char value[4]{};return on_isolated_test_desktop() && experiment_value("OKUREAD_TEST_RECOGNIZER_BUCKETS",value,4)==1 && value[0]=='1';}();
    return enabled;
}
constexpr std::uint64_t plan_limit=1024ULL*1024*1024;
constexpr size_t envelope_size=116;
constexpr std::string_view dictionary_hash="81cd1b0b70ba51cf7e7706cb9835c2b781f22f6b647863d4cd31b2c389ee787a";
constexpr std::string_view tiny_dictionary_hash="818fc29eff7949c3ab45692583e7f2ef9c3d9e5e66e82ed863e84849891f01ff";

enum class ModelKind { detector, recognizer };
struct ModelSpec {
    ModelKind kind;
    const char* tier;
    std::string_view model_hash;
    std::string_view config_hash;
    std::string_view dict_hash;
    unsigned classes;
    bool compact{};
    bool is_detection() const noexcept { return kind==ModelKind::detector; }
    bool is_medium() const noexcept { return std::string_view(tier)=="medium"; }
    bool is_tiny() const noexcept { return std::string_view(tier)=="tiny"; }
    // The proposer reads several tiles in one call. Its kernels are short, so
    // a single tile leaves most of the GPU idle. Medium already fills it.
#ifdef OKUREAD_TENSORRT_RTX
    bool batches_tiles() const noexcept { return false; }
    int rows(bool) const noexcept { return gpu::recognition_batch; }
#else
    bool batches_tiles() const noexcept { return is_detection() && is_tiny(); }
    // Without the compact scores of an FP16 plan, sixteen rows return 153 MB.
    int rows(bool fp16) const noexcept { return fp16 && std::string_view(tier)=="small"?gpu::small_batch:gpu::recognition_batch; }
#endif
    // Known for the four models that every page uses.
    int backbone_units() const noexcept {
        if(compact || (std::string_view(tier)=="small" && is_detection()) || (is_tiny() && !is_detection()))return 0;
        return is_medium() && !is_detection()?14:13;
    }
    const PlanBuild& plan() const noexcept { return is_detection()?detector_plan:recognizer_plan; }
};
constexpr ModelSpec kDetMedium{ModelKind::detector,"medium","eb13b44b25bb36f89528b68720af8a61d9cf381176107f465db1757b65d086e1","7298d5ead546584af2504d03355f881ac7a7bc0eb1e282d3e159277c1d0af871",dictionary_hash,0};
constexpr ModelSpec kDetSmall{ModelKind::detector,"small","d73e0058b7a8086bbd57f3d10b8bcd4ff95363f67e06e2762b5e814fe9c9410e","193f435274bf9f0b5f71a929bbfbcf148282df7e633b34e7c373e8f44741b516",dictionary_hash,0};
constexpr ModelSpec kDetTiny{ModelKind::detector,"tiny","193bab7a04fca699a6c82e6abb5b81bdb28177f0abd4062552b04908dafb19f8","3ac018be6f97499a08faa3bbdeb33640968d9307f6736d152902747a9f259593",dictionary_hash,0};
constexpr ModelSpec kRecMedium{ModelKind::recognizer,"medium","9c09abf0957f7968c7586464b7397b84ad2387a0497a351af40e9acc71b673ba","991b700facf5b50a7de193468207d5f4255b538dde0d312ae3b7c7a9b6873129",dictionary_hash,18710};
constexpr ModelSpec kRecSmall{ModelKind::recognizer,"small","5435fd747c9e0efe15a96d0b378d5bd157e9492ed8fd80edf08f30d02fa24634","ab078671bb49f06228eadccd34f1bb501e157f7a047095ffb943ba81512c77d1",dictionary_hash,18710};
constexpr ModelSpec kRecTiny{ModelKind::recognizer,"tiny","9ef676d6ed3c88256a2d92c640c44f25b0c40947e111b14b8be8f594091563e6","66170210bad538e83fff3c4a3867e547d6bf20b50d64b20347c4b913f3034ea1",tiny_dictionary_hash,6906};

constexpr ModelSpec kCompactMedium=[] {
    auto spec=kRecMedium;
    spec.compact=true;
    return spec;
}();

const ModelSpec& default_detector_spec() {
    static const ModelSpec* selected=[] {
        char buffer[16]{};
        const auto length=on_isolated_test_desktop()?experiment_value("OKUREAD_TEST_DETECTOR_TIER",buffer,16):0;
        if(length>=sizeof(buffer))throw std::invalid_argument("Private detector tier exceeds its bound.");
        const std::string_view tier=length?std::string_view(buffer,length):std::string_view("medium");
        if(tier=="medium")return &kDetMedium;
        if(tier=="tiny")return &kDetTiny;
        if(tier=="small")return &kDetSmall;
        throw std::invalid_argument("Unknown private detector tier.");
    }();
    return *selected;
}
const ModelSpec& default_recognizer_spec() {
    static const ModelSpec* selected=[] {
        char buffer[16]{};
        const auto length=on_isolated_test_desktop()?experiment_value("OKUREAD_TEST_RECOGNIZER_TIER",buffer,16):0;
        if(length>=sizeof(buffer))throw std::invalid_argument("Private recognizer tier exceeds its bound.");
        const std::string_view tier=length?std::string_view(buffer,length):std::string_view("medium");
        if(tier=="medium")return &kRecMedium;
        if(tier=="tiny")return &kRecTiny;
        if(tier=="small")return &kRecSmall;
        throw std::invalid_argument("Unknown private recognizer tier.");
    }();
    return *selected;
}
const ModelSpec& resolve_model_spec(bool detection,bool proposal_tiny,bool recognizer_small,EngineProfile profile) {
    if(profile==EngineProfile::compact_retry) {
        if(detection || proposal_tiny || recognizer_small || &default_recognizer_spec()!=&kRecMedium || bucket_experiment())
            throw std::invalid_argument("Compact retries require the pinned Medium recognizer.");
        return kCompactMedium;
    }
    if(detection)return proposal_tiny?kDetTiny:default_detector_spec();
    return recognizer_small?kRecSmall:default_recognizer_spec();
}
// The builder and the cached-plan validator use the same shape contract.
nvinfer1::Dims4 input_profile(const ModelSpec& spec,nvinfer1::OptProfileSelector selector,bool fp16) {
    using nvinfer1::OptProfileSelector;
    const bool minimum=selector==OptProfileSelector::kMIN;
    const bool optimum=selector==OptProfileSelector::kOPT;
    if(spec.batches_tiles())return {minimum?1:gpu::proposal_batch,3,minimum?32:optimum?576:960,minimum?32:optimum?672:960};
    if(spec.is_detection())return {1,3,minimum?32:optimum?544:960,minimum?32:960};
    if(spec.compact)return {compact_retries::batch,3,48,compact_retries::input_width};
    if(bucket_experiment())return {minimum?1:32,3,48,minimum?256:optimum?512:1024};
#ifdef OKUREAD_TENSORRT_RTX
    // Dynamic N=1..8 can build but fail during RTX context creation.
    (void)fp16;
    return {8,3,48,1024};
#else
    return {minimum?1:spec.rows(fp16),3,48,1024};
#endif
}

ResidentAssets& model_bytes(){static ResidentAssets cache;return cache;}

std::vector<std::byte> pinned_snapshot(const std::filesystem::path& path,std::string_view digest,std::uint64_t limit) {
    auto verified=read_verified(path,limit);
    if(hex_digest(verified.digest)!=digest)throw std::runtime_error(worker_message::model_changed);
    return std::move(verified.bytes);
}
std::vector<std::byte> pinned_dictionary(const std::filesystem::path& path,std::string_view digest,std::uint64_t limit) {
    if(auto resident=model_bytes().read(path,limit)){
        if(hex_digest(resident->digest())!=digest){model_bytes().discard(path);throw std::runtime_error(worker_message::model_changed);}
        return {resident->bytes().begin(),resident->bytes().end()};
    }
    return pinned_snapshot(path,digest,limit);
}
Digest digest_text(const std::string& value) { return sha256(std::as_bytes(std::span(value.data(),value.size()))); }

class Logger final:public nvinfer1::ILogger {
public:
    void log(Severity severity,const char* message) noexcept override {
        if(severity>Severity::kERROR)return;
#ifndef _WIN32
        std::fprintf(stderr,"TensorRT: %s\n",message?message:"unknown error");
#else
        if(bucket_experiment())std::fprintf(stderr,"TensorRT bucket builder: %s\n",message?message:"unknown error");
#endif
        try { std::lock_guard lock(mutex_);error_=message?message:"TensorRT operation failed."; } catch(...) { }
    }
    std::string error() { std::lock_guard lock(mutex_);return error_; }
    void clear() { std::lock_guard lock(mutex_);error_.clear(); }
private:std::mutex mutex_;std::string error_;
};
#ifdef _WIN32
struct Libraries {
    using Factory=void*(*)(void*,int);
    using ParserFactory=void*(*)(void*,void*,int);
    HMODULE infer{},parser{};
    std::map<int,HMODULE> builder_resources;
    Factory runtime{},builder{};ParserFactory parse{};
    std::string version,inference_digest;
    double verification_ms{}, loading_ms{};
    std::filesystem::path bin;
    explicit Libraries(const std::filesystem::path& data):bin(installation::tensorrt_bin(data)) {
        auto phase=std::chrono::steady_clock::now();
        if(!SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_DEFAULT_DIRS) ||
            !AddDllDirectory(bin.c_str()) || !AddDllDirectory(installation::cuda_bin(data).c_str()))
            throw std::runtime_error("Cannot configure the private GPU runtime search directories.");
#ifdef OKUREAD_TENSORRT_RTX
        static_assert(TRT_MAJOR_RTX==1 && TRT_MINOR_RTX==8);
        const auto path=bin/"tensorrt_rtx_1_8.dll";
#else
        const auto path=bin/"nvinfer_11.dll";
#endif
        HeldVerifiedFile held_runtime(path,plan_limit);
        inference_digest=hex_digest(held_runtime.digest());
        verification_ms=elapsed_ms(phase);phase=std::chrono::steady_clock::now();
        infer=LoadLibraryExW(path.c_str(),nullptr,LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR|LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
        if(!infer)throw std::runtime_error(worker_message::runtime_unavailable);
        std::wstring loaded(32768,L'\0');const auto loaded_length=GetModuleFileNameW(infer,loaded.data(),static_cast<DWORD>(loaded.size()));
        if(!loaded_length || loaded_length>=loaded.size())throw std::runtime_error("TensorRT runtime path cannot be established.");
        loaded.resize(loaded_length);
        if(!held_runtime.path_still_same(loaded))throw std::runtime_error("TensorRT runtime path cannot be established.");
        using Version=int32_t(*)();std::array<int,4> actual{};
        const std::array<const char*,4> names{"getInferLibMajorVersion","getInferLibMinorVersion","getInferLibPatchVersion","getInferLibBuildVersion"};
        for(size_t i=0;i<names.size();++i) {
            const auto query=reinterpret_cast<Version>(GetProcAddress(infer,names[i]));
            if(!query)throw std::runtime_error("TensorRT runtime version cannot be established.");actual[i]=query();
        }
#ifdef OKUREAD_TENSORRT_RTX
        if(actual!=std::array<int,4>{TRT_MAJOR_RTX,TRT_MINOR_RTX,TRT_PATCH_RTX,TRT_BUILD_RTX})
            throw std::runtime_error(worker_message::runtime_too_old);
#else
        if(actual[0]!=11 || actual<std::array<int,4>{11,4,0,106})throw std::runtime_error(worker_message::runtime_too_old);
#endif
        version=std::format("{}.{}.{}.{}",actual[0],actual[1],actual[2],actual[3]);
        runtime=reinterpret_cast<Factory>(GetProcAddress(infer,"createInferRuntime_INTERNAL"));
        if(!runtime)throw std::runtime_error("TensorRT runtime factory is unavailable.");
        held_runtime.close();
        loading_ms=elapsed_ms(phase);
    }
    void prepare_builder(int device) {
#ifdef OKUREAD_TENSORRT_RTX
        (void)device;
        constexpr auto parser_name="tensorrt_onnxparser_rtx_1_8.dll";
#else
        constexpr auto parser_name="nvonnxparser_11.dll";
        // Called under build_mutex. The parser and factory are shared, but
        // every GPU architecture needs its own native TensorRT builder.
        cudaDeviceProp properties{};check(cudaGetDeviceProperties(&properties,device),"builder_device");
        const int sm=properties.major*10+properties.minor;
        if(!builder_resources.contains(sm)) {
            // TensorRT 11.4 can load its PTX DLL alone and still fail to
            // create a builder. Report a missing native file as repairable.
            const auto resource=bin/std::format("nvinfer_builder_resource_sm{}_11.dll",sm);
            const auto module=LoadLibraryExW(resource.c_str(),nullptr,LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR|LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
            if(!module)throw std::runtime_error(worker_message::preparation_unavailable);
            builder_resources.emplace(sm,module);
        }
#endif
        if(builder && parse)return;
        if(!parser)parser=LoadLibraryExW((bin/parser_name).c_str(),nullptr,LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR|LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
        if(!parser)throw std::runtime_error(worker_message::preparation_unavailable);
        builder=reinterpret_cast<Factory>(GetProcAddress(infer,"createInferBuilder_INTERNAL"));
        parse=reinterpret_cast<ParserFactory>(GetProcAddress(parser,"createNvOnnxParser_INTERNAL"));
        if(!builder || !parse)throw std::runtime_error(worker_message::preparation_unavailable);
    }
    // Keep exact vendor modules and private search cookies loaded until process
    // exit, including any vendor-owned worker/tactic resources.
};
#else
// The Linux worker links the native TensorRT SDK. Use the actual loaded
// library in plan identity, including across updates of a system package.
struct Libraries {
    std::string version,inference_digest;
    double verification_ms{},loading_ms{};
    explicit Libraries(const std::filesystem::path&) {
        const auto start=std::chrono::steady_clock::now();
        if(getInferLibMajorVersion()!=11 || getInferLibMinorVersion()<4)
            throw std::runtime_error(worker_message::runtime_too_old);
        version=std::format("linux-{}.{}.{}.{}",getInferLibMajorVersion(),getInferLibMinorVersion(),
                            getInferLibPatchVersion(),getInferLibBuildVersion());
        Dl_info loaded{};
        if(!dladdr(reinterpret_cast<void*>(&getInferLibVersion),&loaded) || !loaded.dli_fname)
            throw std::runtime_error(worker_message::runtime_unavailable);
        inference_digest=hex_digest(hash_file(std::filesystem::canonical(loaded.dli_fname),plan_limit).content);
        verification_ms=elapsed_ms(start);
    }
    void prepare_builder(int) {}
    static void* builder(Logger* logger,int) {return nvinfer1::createInferBuilder(*logger);}
    static void* runtime(Logger* logger,int) {return nvinfer1::createInferRuntime(*logger);}
    static void* parse(nvinfer1::INetworkDefinition* network,Logger* logger,int) {
        return nvonnxparser::createParser(*network,*logger);
    }
};
#endif
Libraries& libraries(const std::filesystem::path& data) { static auto* instance=new Libraries(data);return *instance; }

struct ProgressMonitor final:nvinfer1::IProgressMonitor {
    Cancel cancelled;explicit ProgressMonitor(Cancel stop):cancelled(std::move(stop)) { }
    void phaseStart(const char*,const char*,int32_t) noexcept override { }
    void phaseFinish(const char*) noexcept override { }
    bool stepComplete(const char*,int32_t) noexcept override { try { return !cancelled(); } catch(...) { return false; } }
};
struct PrecisionRefused:std::runtime_error { using std::runtime_error::runtime_error; };
bool supported_bf16_refusal(std::string error) {
    std::transform(error.begin(),error.end(),error.begin(),[](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if(error.find("memory")!=std::string::npos || error.find("cuda")!=std::string::npos || error.find("device")!=std::string::npos)return false;
    return error.find("could not find any implementation")!=std::string::npos ||
        error.find("unsupported fp16")!=std::string::npos || error.find("fp16 is not supported")!=std::string::npos ||
        error.find("unsupported bf16")!=std::string::npos || error.find("bfloat16 is not supported")!=std::string::npos;
}
// TensorRT picks each kernel by timing candidates on the GPU. Two builds on one
// GPU would perturb each other's timings and bake slower kernels into cached
// plans, so a process builds one plan at a time.
std::mutex build_mutex;
EngineBuildTuning build_tuning; // guarded by build_mutex
constexpr unsigned default_builder_threads=8;
// Kernel timings and compiled kernels recorded by one build are reused by the
// next build on the same GPU; the detectors and the recognizers share most
// layer shapes. TensorRT requires the logger of the builder that created an
// object to outlive it, so each cache has its own logger and builder instead
// of a build's, which ends with its Engine. Kept for the process lifetime,
// like the vendor modules.
#ifndef OKUREAD_TENSORRT_RTX
struct TimingCacheOwner {
    Logger logger;std::unique_ptr<nvinfer1::IBuilder> builder;std::unique_ptr<nvinfer1::IBuilderConfig> config;
    nvinfer1::ITimingCache* cache{};
};
std::map<int,TimingCacheOwner*>& timing_caches() { static auto* caches=new std::map<int,TimingCacheOwner*>();return *caches; }
// Requires build_mutex and lib.prepare_builder(device). Null if unavailable.
nvinfer1::ITimingCache* timing_cache(Libraries& lib,int device) {
    auto& owner=timing_caches()[device];
    if(!owner) {
        auto made=std::make_unique<TimingCacheOwner>();
        made->builder.reset(static_cast<nvinfer1::IBuilder*>(lib.builder(&made->logger,NV_TENSORRT_VERSION)));
        if(made->builder)made->config.reset(made->builder->createBuilderConfig());
        if(made->config)made->cache=made->config->createTimingCache(nullptr,0);
        owner=made.release();
    }
    return owner->cache;
}
#endif
std::vector<std::byte> build(Libraries& lib,Logger& logger,std::span<const std::byte> model,const ModelSpec& spec,bool bf16,
    int device,cudaStream_t stream,const Cancel& stop,EnginePrecision precision=EnginePrecision::preferred) {
    using namespace nvinfer1;
    std::lock_guard serial(build_mutex);
    const bool detection=spec.is_detection();
    lib.prepare_builder(device);logger.clear();
    ProgressMonitor progress(stop);native_precision::Weights weights;
#ifndef OKUREAD_TENSORRT_RTX
    model_plugins::Storage operations;
#endif
    compact_retries::PaddingWeights padding;
    std::unique_ptr<IBuilder> builder(static_cast<IBuilder*>(lib.builder(&logger,NV_TENSORRT_VERSION)));
    if(!builder)throw std::runtime_error("TensorRT builder could not start.");
#ifndef OKUREAD_TENSORRT_RTX
    if(bf16)model_plugins::register_creators(builder->getPluginRegistry());
#endif
    // CPU-side graph analysis and kernel compilation only; GPU timing is unchanged.
    (void)builder->setMaxThreads(build_tuning.builder_threads>0?build_tuning.builder_threads:
        static_cast<int32_t>(std::clamp(std::thread::hardware_concurrency(),1U,default_builder_threads)));
    std::unique_ptr<INetworkDefinition> network(builder->createNetworkV2(0));
    if(!network)throw std::runtime_error("TensorRT graph could not be created.");
    std::unique_ptr<nvonnxparser::IParser> parser(static_cast<nvonnxparser::IParser*>(lib.parse(network.get(),&logger,NV_ONNX_PARSER_VERSION)));
    if(!parser || !parser->parse(model.data(),model.size()))throw std::runtime_error("The pinned OCR graph could not be parsed.");
    if(spec.compact)padding.apply(*network);
    if(bf16) {
        try {
            (void)native_precision::Apply(*network,weights,stop);
#ifndef OKUREAD_TENSORRT_RTX
            // The same weights and arithmetic in operations that suit the GPU.
            const auto done=model_plugins::apply(*network,operations);const int units=spec.backbone_units();
            if(done.class_heads!=(detection?0:1) || done.detector_heads!=(detection && units?1:0) ||
               (units && (done.stems!=1 || done.units!=units || done.mixed!=units || done.encoders!=(detection?0:1))))
                throw std::runtime_error("Pinned OCR graph changed.");
#endif
        }
        catch(const std::runtime_error& error) {
            const std::string_view what(error.what());
            if(what.starts_with("Unsupported native FP16") || what.starts_with("No eligible native FP16") ||
               what.starts_with("Native FP16 weight overflow"))
                throw PrecisionRefused(error.what());
            throw;
        }
    }
    if(network->getNbInputs()!=1 || network->getNbOutputs()!=1)throw std::runtime_error("Pinned OCR graph I/O count changed.");
    std::unique_ptr<IBuilderConfig> config(builder->createBuilderConfig());
    if(!config)throw std::runtime_error("TensorRT preparation configuration is unavailable.");
    // FLOAT I/O alone does not distinguish the two diagnostic recipes.
    if(precision!=EnginePrecision::preferred) {
        const bool tf32=precision==EnginePrecision::diagnostic_tf32;
        if(tf32)config->setFlag(BuilderFlag::kTF32);
        else config->clearFlag(BuilderFlag::kTF32);
        if(config->getFlag(BuilderFlag::kTF32)!=tf32)throw std::runtime_error("Diagnostic TF32 flag mismatch.");
    }
    config->setProgressMonitor(&progress);config->setMemoryPoolLimit(MemoryPoolType::kWORKSPACE,(bucket_experiment() && !detection && spec.is_medium()?1024ULL:256ULL)*1024*1024);
    config->setMaxAuxStreams(0);config->setBuilderOptimizationLevel(spec.plan().optimization_level);config->setProfileStream(stream);
#ifdef OKUREAD_TENSORRT_RTX
    if(!config->setNbComputeCapabilities(1) || !config->setComputeCapability(ComputeCapability::kCURRENT,0))
        throw std::runtime_error("The RTX runtime cannot target this GPU.");
    if(!detection && !spec.compact && !bucket_experiment())
        network->getInput(0)->setDimensions(input_profile(spec,OptProfileSelector::kOPT,bf16));
#else
    // Strict device verification. A refused cache only loses the reuse.
    if(build_tuning.timing_cache)if(auto* cache=timing_cache(lib,device))(void)config->setTimingCache(*cache,false);
#endif
    auto* profile=builder->createOptimizationProfile();if(!profile)throw std::runtime_error("TensorRT profile allocation failed.");
    const auto* name=network->getInput(0)->getName();
    const auto minimum=input_profile(spec,OptProfileSelector::kMIN,bf16);
    const auto optimum=input_profile(spec,OptProfileSelector::kOPT,bf16);
    const auto maximum=input_profile(spec,OptProfileSelector::kMAX,bf16);
    if(!profile->setDimensions(name,OptProfileSelector::kMIN,minimum) || !profile->setDimensions(name,OptProfileSelector::kOPT,optimum) ||
        !profile->setDimensions(name,OptProfileSelector::kMAX,maximum) || config->addOptimizationProfile(profile)<0)
        throw std::runtime_error("Pinned OCR input profile is unsupported.");
    if(stop())throw std::runtime_error("Model preparation cancelled.");
    std::unique_ptr<IHostMemory> plan(builder->buildSerializedNetwork(*network,*config));
    check(cudaPeekAtLastError(),"preparation_runtime_state");check(cudaStreamSynchronize(stream),"preparation_completion");
    if(!plan) {
        if(stop())throw std::runtime_error("Model preparation cancelled.");
        if(bf16 && supported_bf16_refusal(logger.error()))throw PrecisionRefused("Native FP16 preparation is unsupported on this configuration.");
        throw std::runtime_error("OCR model preparation failed. The worker must be restarted before retrying.");
    }
    if(!plan->size() || plan->size()>plan_limit-envelope_size)throw std::runtime_error("Prepared OCR plan exceeds its bound.");
    const auto* bytes=static_cast<const std::byte*>(plan->data());return {bytes,bytes+plan->size()};
}
constexpr unsigned strict_fp32_receipt=3,tf32_receipt=4;
unsigned float_receipt(EnginePrecision precision,int major) {
    if(precision==EnginePrecision::diagnostic_fp32)return strict_fp32_receipt;
    if(precision==EnginePrecision::diagnostic_tf32)return tf32_receipt;
    return major>=8?1U:2U;
}
Digest recipe(const Libraries& lib,const cudaDeviceProp& properties,const ModelSpec& spec,bool bf16,unsigned refusal) {
    const auto* uuid=reinterpret_cast<const unsigned char*>(&properties.uuid);
    std::string identity;constexpr char hex[]="0123456789abcdef";
    for(size_t i=0;i<sizeof(properties.uuid);++i) { identity+=hex[uuid[i]>>4];identity+=hex[uuid[i]&15]; }
    int runtime{};check(cudaRuntimeGetVersion(&runtime),"recipe_cuda_version");
    const bool detection=spec.is_detection();
    const std::string profile=spec.compact
        ?std::format("compact-medium-v2-N{}-C3-H48-W{}-valid{}-readout{}-gates{}-attention{}",
                     compact_retries::batch,compact_retries::input_width,
                     compact_retries::valid_limit,compact_retries::readout_width,
                     hex_digest(sha256(std::as_bytes(std::span<const std::int32_t>{compact_retries::ChannelGate::indices()}))),
                     hex_digest(sha256(std::as_bytes(std::span<const std::int32_t>{compact_retries::Attention::indices()}))))
        :spec.batches_tiles()?std::format("N1..{}-C3-HW32..960-opt576x672",gpu::proposal_batch)
        :detection?"N1-C3-HW32..960-opt544x960"
#ifdef OKUREAD_TENSORRT_RTX
        :!bucket_experiment()?"RTX-N8-C3-H48-W1024"
#else
        :!bucket_experiment()?std::format("N1..{}-C3-H48-W1024",spec.rows(bf16))
#endif
        :spec.is_medium()?"R5B-N1..32-C3-H48-W256..1024-opt512-workspace1GiB":"R5B-N1..32-C3-H48-W256..1024-opt512";
    // Every change to this text makes each user prepare the model again. An
    // intended one also raises the version in plan_version.hpp.
    return digest_text(std::format("okuread-prototype-engine-v{}\n{}\n{}\n{}\n{}\n{}\n{}\n{}\n{}.{}\n{}\n{}\n{}\nopt{}-workspace256MiB-aux0-{}",
        spec.plan().version,spec.model_hash,spec.config_hash,spec.dict_hash,
        lib.version,lib.inference_digest,identity,runtime,properties.major,properties.minor,bf16?"FP16":"FP32",refusal,
        profile,spec.plan().optimization_level,
#ifdef OKUREAD_TENSORRT_RTX
        bf16?"native-fp16-graph-v1":
#else
        bf16?"native-fp16-graph-v3-stem-units-detector-heads-text-encoder-gelu-class-scores":
#endif
        refusal==strict_fp32_receipt?"diagnostic-fp32-no-tf32-v1":
        refusal==tf32_receipt?"diagnostic-fp32-allow-tf32-v1":
        "native-bf16-conv-matmul-v1"));
}
// payload: sha256(plan), already computed for the engine's plan digest.
std::vector<std::byte> envelope(unsigned version,std::span<const std::byte> plan,const Digest& payload,const Digest& key,const Digest& source,unsigned refusal) {
    const auto magic=plan_magic(version);
    std::vector<std::byte> result(envelope_size+plan.size());std::memcpy(result.data(),magic.data(),magic.size());
    std::memcpy(result.data()+8,key.data(),32);std::memcpy(result.data()+40,source.data(),32);
    std::memcpy(result.data()+72,payload.data(),32);
    const auto size=static_cast<std::uint64_t>(plan.size());std::memcpy(result.data()+104,&size,8);
    const auto reason=static_cast<std::uint32_t>(refusal);std::memcpy(result.data()+112,&reason,4);
    std::memcpy(result.data()+envelope_size,plan.data(),plan.size());return result;
}
std::optional<PlanBytes> cached(const std::filesystem::path& root,unsigned version,const Digest& key,const Digest& source,unsigned refusal,bool repair,std::string* payload_sha) {
    if(!std::filesystem::exists(root))return std::nullopt;
    const auto prefix=hex_digest(key)+"-";std::vector<std::filesystem::path> choices;
    for(const auto& item:std::filesystem::directory_iterator(root)) {
        const auto name=item.path().filename().string();
        if(name.starts_with(prefix) && name.ends_with(".plan"))choices.push_back(item.path());
        if(choices.size()>32)throw std::runtime_error("Too many OCR plan variants for one recipe.");
    }
    std::sort(choices.begin(),choices.end());
    bool damaged=false;
    for(const auto& path:choices) {
      try {
        const auto name=path.filename().string();
        if(name.size()!=64+1+64+5)throw std::runtime_error("Invalid OCR plan cache filename.");
        if(auto resident=model_bytes().read(path,plan_limit)){
            if(hex_digest(resident->digest())!=name.substr(65,64))throw std::runtime_error("Prepared OCR plan cache digest mismatch.");
            return unwrap_plan(std::move(resident),version,key,source,refusal,payload_sha);
        }else{
            auto verified=read_verified(path,plan_limit);
            if(hex_digest(verified.digest)!=name.substr(65,64))throw std::runtime_error("Prepared OCR plan cache digest mismatch.");
            return unwrap_plan(std::move(verified.bytes),version,key,source,refusal,payload_sha);
        }
      } catch(const std::exception&) {
        model_bytes().discard(path);
        damaged=true;
        if(!repair)continue;
        // Explicit preparation may preserve an invalid cache generation in a
        // quarantine subdirectory. Normal reading never rewrites/removes it.
        const auto quarantine=root/"quarantine";std::filesystem::create_directories(quarantine);bool moved=false;
        for(unsigned attempt=0;attempt<100 && !moved;++attempt) {
#ifdef _WIN32
            const auto target=quarantine/(path.filename().wstring()+L"."+std::to_wstring(GetCurrentProcessId())+L"."+
                std::to_wstring(GetTickCount64())+L"."+std::to_wstring(attempt)+L".refused");
            moved=MoveFileExW(path.c_str(),target.c_str(),0)!=FALSE;
            if(!moved && GetLastError()!=ERROR_ALREADY_EXISTS && GetLastError()!=ERROR_FILE_EXISTS)break;
#else
            const auto target=quarantine/(path.filename().string()+"."+std::to_string(getpid())+"."+
                std::to_string(attempt)+".refused");
            moved=renameat2(AT_FDCWD,path.c_str(),AT_FDCWD,target.c_str(),RENAME_NOREPLACE)==0;
            if(!moved && errno!=EEXIST)break;
#endif
        }
        if(!moved)throw std::runtime_error("A damaged prepared model could not be quarantined. No cache file was overwritten.");
      }
    }
    if(damaged && !repair)throw std::runtime_error("A prepared model is damaged. Use Options, Prepare local models to preserve it and rebuild safely.");
    return std::nullopt;
}
std::filesystem::path model_root(const std::filesystem::path& data,const ModelSpec& spec) {
    return (spec.is_detection()?data/"models/det":data/"models/rec")/spec.tier;
}
std::filesystem::path plan_root(const std::filesystem::path& data,const ModelSpec& spec) {
    return !spec.is_detection() && bucket_experiment()?data/"evidence/fivefold-round5b-20261112/plans":data/"engines";
}
using VerifiedModel=std::pair<std::vector<VerifiedAsset>,double>;
// Verify source pins before accepting a prepared plan. With host residency,
// reloads can reuse the digest while its original deny-write handle is held.
// Preparation separately reads and verifies the owned graph passed to the
// builder.
VerifiedModel verify_model(const std::filesystem::path& modelRoot,const Cancel& cancel) {
    const auto began=std::chrono::steady_clock::now();
    const std::vector<AssetRequest> requests{
        {modelRoot/"inference.onnx",256ULL*1024*1024,false},
        {modelRoot/"inference.yml",8ULL*1024*1024,false}};
    std::vector<VerifiedAsset> verified;
    if(model_bytes().enabled()){
        for(const auto& request:requests){
            const auto resident=model_bytes().read(request,cancel);
            if(!resident)throw std::runtime_error("Model residency changed during loading.");
            verified.push_back({resident->digest(),resident->identity(),{}});
        }
    }else verified=verify_assets(requests,cancel);
    return {std::move(verified),elapsed_ms(began)};
}
// The cached FP16 plan, else the cached FP32 plan with its refusal receipt.
PlanBytes lookup_plan(const std::filesystem::path& data,const Libraries& lib,const cudaDeviceProp& properties,const ModelSpec& spec,
    EnginePrecision precision,bool repair,const Digest& source,std::string& sha,bool& bf16) {
    const unsigned refusal=float_receipt(precision,properties.major);PlanBytes plan;
    if(precision==EnginePrecision::preferred && properties.major>=8) {
        const auto key=recipe(lib,properties,spec,true,0);
        if(auto bytes=cached(plan_root(data,spec),spec.plan().version,key,source,0,repair,&sha)) { plan=std::move(*bytes);bf16=true; }
    }
    if(plan.empty()) {
        const auto key=recipe(lib,properties,spec,false,refusal);
        if(auto bytes=cached(plan_root(data,spec),spec.plan().version,key,source,refusal,repair,&sha))plan=std::move(*bytes);
    }
    return plan;
}
size_t volume(const nvinfer1::Dims& dimensions) {
    if(dimensions.nbDims<1 || dimensions.nbDims>8)throw std::runtime_error("Invalid OCR tensor rank.");
    size_t result=1;
    for(int i=0;i<dimensions.nbDims;++i) {
        if(dimensions.d[i]<1 || dimensions.d[i]>32768 || result>(bucket_experiment()?512ULL:128ULL)*1024*1024/static_cast<size_t>(dimensions.d[i]))
            throw std::runtime_error("OCR tensor exceeds its supported shape.");
        result*=static_cast<size_t>(dimensions.d[i]);
    }
    return result;
}
} // namespace

namespace {
bool replay_test(const wchar_t* name) {
    static const bool private_test=on_isolated_test_desktop();if(!private_test)return false;
    wchar_t value[4]{};return experiment_value(name,value,4)==1 && value[0]==L'1';
}
// Extra execution contexts sharing the engine workspace. Each one
// keeps its own captured graph, so alternating tile shapes stop re-capturing
// (TensorRT: one execution context per captured graph). Spares are created
// after the request whose shape changes asked for them. One spare per engine
// measured as fast as three on the menu pages, with less memory. Private test
// desktops may set OKUREAD_TEST_SHAPE_CONTEXTS=0..7 for same-binary ablation,
// and OKUREAD_TEST_SHAPE_CONTEXT_ENGINES=d (Medium detector only) or p (Tiny
// proposer only) to measure each engine's share.
// Two more serve smaller batches, if the caller asks for them: eight and two
// rows of a recognizer besides its full batch (Medium: four and two), or a
// single tile of both shapes of the proposer after a small change on screen.
struct SpareContexts { unsigned shapes{},batches{}; };
SpareContexts spare_contexts(bool detection,bool proposal) {
    static const unsigned value=[] {
        wchar_t text[4]{};
        if(on_isolated_test_desktop() && experiment_value(L"OKUREAD_TEST_SHAPE_CONTEXTS",text,4)==1 && text[0]>=L'0' && text[0]<=L'7')
            return static_cast<unsigned>(text[0]-L'0');
        return 1U;
    }();
    static const wchar_t engines=[] {
        wchar_t text[4]{};
        if(on_isolated_test_desktop() && experiment_value(L"OKUREAD_TEST_SHAPE_CONTEXT_ENGINES",text,4)==1 && (text[0]==L'd' || text[0]==L'p'))return text[0];
        return L'b';
    }();
    const bool chosen=engines==L'b' || (detection && proposal==(engines==L'p'));
    if(!value || !chosen)return {};
    return {detection?value:0U,!detection || proposal?2U:0U};
}
// R4 asked for a spare on any shape change, including the first change away
// from the preload/wake scratch shape, so pages with one tile shape paid the
// memory and gained nothing. A spare is now asked for only when analysis
// switches from one page tile shape to another; scratch binds never count.
// Private test desktops may compare in the same binary:
// OKUREAD_TEST_SHAPE_CONTEXT_RULE=s restores the R4 rule (any switch, scratch
// included), =r asks only when analysis returns to a shape it left (A, B, A),
// which measured one read later on menu pages for the same memory.
wchar_t spare_rule() {
    static const wchar_t value=[] {
        wchar_t text[4]{};
        if(on_isolated_test_desktop() && experiment_value(L"OKUREAD_TEST_SHAPE_CONTEXT_RULE",text,4)==1 && (text[0]==L's' || text[0]==L'r'))return text[0];
        return L'a';
    }();
    return value;
}
bool capture_refusal(cudaError_t status) noexcept {
    switch(status) {
    case cudaSuccess:case cudaErrorMemoryAllocation:case cudaErrorNotSupported:
    case cudaErrorStreamCaptureUnsupported:case cudaErrorStreamCaptureInvalidated:
    case cudaErrorStreamCaptureMerge:
    case cudaErrorStreamCaptureUnjoined:case cudaErrorStreamCaptureIsolation:
    case cudaErrorStreamCaptureImplicit:return true;
    default:return false;
    }
}
}
EngineWorkspace::~EngineWorkspace() {
    if(memory_)check(cudaFree(memory_),"release_engine_workspace");
}

void* EngineWorkspace::attach(cudaStream_t stream,std::int64_t required,size_t alignment,size_t& charge) {
    if(stream!=stream_)throw std::logic_error("Shared engine workspace requires one stream.");
    const bool first=!initialized_;
    if(first) {
        initialized_=true;
        // The mandatory detector establishes the capacity. A larger plan on
        // another GPU gets its usual private context without moving live graphs.
        if(required>0) {
            const auto status=cudaMalloc(&memory_,static_cast<size_t>(required));
            if(status==cudaErrorMemoryAllocation) {
                const auto pending=cudaGetLastError();
                if(pending!=cudaErrorMemoryAllocation)check(pending,"engine_workspace_allocation");
                return nullptr;
            }
            check(status,"allocate_engine_workspace");
            if(alignment && reinterpret_cast<std::uintptr_t>(memory_)%alignment!=0) {
                check(cudaFree(memory_),"release_unaligned_engine_workspace");
                memory_=nullptr;
                return nullptr;
            }
            bytes_=required;
        }
    }
    if(required<=0 || required>bytes_)return nullptr;
    if(!first)charge=0;
    return memory_;
}

void EngineWorkspace::begin_inference(const void* context) {
    if(last_context_==context)return;
    // TensorRT owns these bytes from enqueue until completion, including
    // graph replay. Every context here runs on this one stream, so the next
    // one starts after the last has finished. attach() refuses other streams.
    // A private test desktop can restore the former wait of the host.
    static const bool drain=replay_test(L"OKUREAD_TEST_WORKSPACE_DRAIN");
    if(drain && last_context_)check(cudaStreamSynchronize(stream_),"handoff_engine_workspace");
    last_context_=context;
}

float* EngineOutputScratch::borrow(cudaStream_t stream,size_t elements,size_t& charge) {
    if(stream!=stream_)throw std::logic_error("Shared output scratch requires one stream.");
    const size_t required=elements*sizeof(float);
    if(!storage_.get()) {
        storage_.reserve(std::max(required,minimum_bytes_));
        charge=storage_.bytes();
    }
    // A larger profile can bind private output without moving another graph's address.
    return required<=storage_.bytes()?reinterpret_cast<float*>(storage_.get()):nullptr;
}

struct Engine::Impl {
    Logger logger;Libraries& lib;
    std::unique_ptr<nvinfer1::IRuntime> runtime;
    std::unique_ptr<nvinfer1::ICudaEngine> engine;
    std::unique_ptr<nvinfer1::IExecutionContext> context;
    DeviceBuffer<float> input,output;
    EngineWorkspace* workspace{};void* activation{};std::int64_t activation_bytes{};
    // A batch of small tiles needs far less memory than the plan's largest
    // batch of the largest tiles. Such an engine asks for each shape's own size.
    bool sized{};DeviceBuffer<std::byte> own_activation;int tile_limit{1};
    std::int64_t memory_for(std::span<const std::int64_t> shape) {
        nvinfer1::Dims dimensions{};dimensions.nbDims=4;std::copy(shape.begin(),shape.end(),dimensions.d);
        if(!context->setInputShape(input_name.c_str(),dimensions))throw std::runtime_error("OCR input shape was refused.");
        const auto bytes=context->updateDeviceMemorySizeForShapes();
        if(!bytes)throw std::runtime_error("OCR shape memory could not be established.");
        return static_cast<std::int64_t>(bytes);
    }
    EngineOutputScratch* shared_output{};
    size_t activation_charge{},output_charge{};
    std::string input_name,output_name,plan_sha;
    const ModelSpec* spec{};
    bool detection{},bf16{};
    PlanPrecision plan_precision{PlanPrecision::absent};
    // Room for a graph and two spare contexts. The proposer, with three, gets more.
    size_t replay_charge{64ULL*1024*1024};
    bool replay{},blocked{},warmed{},bound{},fail_bind{};
    cudaStream_t stream{};cudaGraph_t graph{};cudaGraphExec_t executable{};size_t graph_bytes{};
    std::array<std::int64_t,4> bound_shape{};TensorBinding bound_tensors;
    std::array<std::array<std::int64_t,4>,32> refused_shapes{};size_t refusal_count{};
    ReplayStats stats;
    // A parked context keeps its shape, tensor addresses and graph untouched.
    struct Parked {
        std::unique_ptr<nvinfer1::IExecutionContext> context;cudaGraph_t graph{};cudaGraphExec_t executable{};size_t graph_bytes{};
        std::array<std::int64_t,4> shape{};TensorBinding tensors;bool bound{},warmed{};std::uint64_t used{};
    };
    // Page tile shapes may ask for shape_spares contexts, batch sizes for all of spare_limit.
    std::vector<Parked> parked;std::uint64_t uses{};unsigned spare_limit{},shape_spares{};int device{};
    // How many spares to keep. batches_missed counts the calls that had to use a
    // larger batch because fewer than batches_wanted existed.
    unsigned spares_wanted{},batches_missed{},batches_wanted{};
    // Recent page tile shapes analysed (scratch binds excluded).
    std::array<std::array<std::int64_t,4>,8> analysed{};unsigned analysed_count{},analysed_next{};
    std::array<std::int64_t,4> last_analysed{};
    // True when analysis moves from one page tile shape to another (with rule
    // r: back to a shape it left), so a spare would keep both graphs. The
    // preload and request-wake scratch shape in between never counts.
    bool page_switch(const std::array<std::int64_t,4>& shape) noexcept {
        const auto end=analysed.begin()+analysed_count;
        const bool seen=std::find(analysed.begin(),end,shape)!=end;
        const bool result=analysed_count && shape!=last_analysed && (seen || spare_rule()!=L'r');
        if(!seen){analysed[analysed_next]=shape;analysed_next=(analysed_next+1)%analysed.size();analysed_count=std::min<unsigned>(analysed_count+1,static_cast<unsigned>(analysed.size()));}
        last_analysed=shape;
        return result;
    }
    // Each spare is charged a fixed share of this engine's replay reservation;
    // with every live graph it stays inside the reservation (admission). The
    // free-memory delta seen during creation is device-wide: in the app it also
    // counts the other engine's spare and the overlay renderer, so it is traced
    // but never charged. NVML measured about 18 MiB per spare with its graph.
    static constexpr size_t spare_charge=24ULL*1024*1024;
    size_t spare_bytes{};
    // Spares a request asked for are created off the inference thread after the
    // whole request ends (every monitor analysed), never after a cancelled one.
    // Every bind and enqueue first waits for a creation in flight, so creation
    // never overlaps inference on any path (analysis, request wake, warmup).
    // Loading never waits for them; overlapping creation slowed both in measurement.
    struct Created {std::vector<std::unique_ptr<nvinfer1::IExecutionContext>> contexts;size_t bytes{};double ms{};};
    std::future<Created> pending_contexts;
    bool create_wanted(bool all) noexcept {
        if(batches_missed>=(all?1U:patience)){spares_wanted=std::max(spares_wanted,batches_wanted);batches_missed=0;}
        const auto wanted=std::min(spares_wanted,spare_limit),kept=static_cast<unsigned>(parked.size());
        if(wanted<=kept || pending_contexts.valid())return false;
        const auto count=all?wanted-kept:1U;
        try {
            pending_contexts=std::async(std::launch::async,[engine=engine.get(),memory=activation,bytes=activation_bytes,sized=sized,device=device,count,replay_charge=replay_charge] {
                Created result;const auto began=std::chrono::steady_clock::now();
                if(cudaSetDevice(device)!=cudaSuccess)return result;
                // Optional: never created where a graph capture would be refused for headroom.
                size_t before{},after{},total{};
                if(cudaMemGetInfo(&before,&total)!=cudaSuccess || before<256ULL*1024*1024+replay_charge)return result;
                for(unsigned i=0;i<count;++i) {
                    std::unique_ptr<nvinfer1::IExecutionContext> extra(engine->createExecutionContext(nvinfer1::ExecutionContextAllocationStrategy::kUSER_MANAGED));
                    if(!extra)break;
                    if(!sized)extra->setDeviceMemoryV2(memory,bytes); // Otherwise bind() does, for its shape.
                    result.contexts.push_back(std::move(extra));
                }
                if(cudaMemGetInfo(&after,&total)==cudaSuccess && before>after)result.bytes=before-after;
                result.ms=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-began).count();
                return result;
            });
            return true;
        } catch(...) { spare_limit=kept;return false; }
    }
    size_t held_graph_bytes() const noexcept {
        size_t total=graph_bytes;for(const auto& slot:parked)total+=slot.graph_bytes;return total;
    }
    void adopt_spares() noexcept {
        if(!pending_contexts.valid())return;
        const auto began=std::chrono::steady_clock::now();
        Created created;
        try { created=pending_contexts.get(); } catch(...) { }
        // Admission: the spares and every graph must fit this engine's replay
        // reservation together. Spares that do not fit are dropped.
        const auto charge=created.contexts.size()*spare_charge;
        if(charge+spare_bytes+held_graph_bytes()>replay_charge)created.contexts.clear();
        else spare_bytes+=charge;
        // A refused context stops further requests; the engine keeps working with what it has.
        if(created.contexts.empty())spare_limit=static_cast<unsigned>(parked.size());
        try { for(auto& extra:created.contexts)parked.push_back({std::move(extra)}); } catch(...) { spare_limit=static_cast<unsigned>(parked.size()); }
        if(replay_test(L"OKUREAD_TEST_GRAPH_TRACE"))std::fprintf(stderr,"{\"event\":\"shape_context_adopted\",\"contexts\":%zu,\"wait_ms\":%.3f,\"create_ms\":%.3f,\"device_bytes\":%zu}\n",
            parked.size(),std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-began).count(),created.ms,created.bytes);
    }
    void release(cudaGraph_t& g,cudaGraphExec_t& e,size_t& bytes) noexcept {
        bytes=0;
        if(!g && !e)return;
        check(cudaStreamSynchronize(stream),"graph_retirement_drain");
        if(e){check(cudaGraphExecDestroy(e),"graph_exec_release");e=nullptr;}
        if(g){check(cudaGraphDestroy(g),"graph_release");g=nullptr;}
        ++stats.releases;
    }
    void clear_graph() noexcept {release(graph,executable,graph_bytes);}
    void park(Parked& slot) noexcept {
        std::swap(context,slot.context);std::swap(graph,slot.graph);std::swap(executable,slot.executable);std::swap(graph_bytes,slot.graph_bytes);
        std::swap(bound_shape,slot.shape);std::swap(bound_tensors,slot.tensors);std::swap(bound,slot.bound);std::swap(warmed,slot.warmed);
        slot.used=++uses;
    }
    ~Impl() {
        if(pending_contexts.valid())pending_contexts.wait();
        for(auto& slot:parked)release(slot.graph,slot.executable,slot.graph_bytes);
        clear_graph();
    }
    bool shape_refused() const noexcept {
        return std::find(refused_shapes.begin(),refused_shapes.begin()+refusal_count,bound_shape)!=refused_shapes.begin()+refusal_count;
    }
    void refuse(unsigned reason) noexcept {
        ++stats.refused;++stats.reasons[reason];
        if(!shape_refused()) {
            if(refusal_count==refused_shapes.size())blocked=true;
            else refused_shapes[refusal_count++]=bound_shape;
        }
    }
    bool fallback(cudaError_t status,unsigned reason,bool structural=false) {
        constexpr const char* stages[]{"graph_budget","graph_begin","graph_capture_end","graph_instantiate","graph_upload","graph_observed_guard"};
        // Capture/instantiation/upload submit no inference. A recoverable
        // refusal still requires the capture to be ended and prior work drained.
        // Unknown/asynchronous/device failures must not be cleared and retried.
        if(!capture_refusal(status) && !(structural && status==cudaErrorInvalidValue))
            gpu_fault(static_cast<int>(status),stages[reason]);
        const auto pending=cudaGetLastError();
        if(!capture_refusal(pending) && !(structural && pending==cudaErrorInvalidValue))
            gpu_fault(static_cast<int>(pending),stages[reason]);
        cudaStreamCaptureStatus capturing{};
        check(cudaStreamIsCapturing(stream,&capturing),"graph_capture_state");
        if(capturing!=cudaStreamCaptureStatusNone)gpu_fault(-1,"graph_capture_not_ended");
        check(cudaStreamSynchronize(stream),"graph_refusal_drain");
        if(replay_test(L"OKUREAD_TEST_GRAPH_TRACE"))
            std::fprintf(stderr,"{\"event\":\"graph_optional_refusal\",\"stage\":%u,\"status\":%d,\"pending_status\":%d,\"drained\":true}\n",reason,static_cast<int>(status),static_cast<int>(pending));
        clear_graph();logger.clear();refuse(reason);return false;
    }
    bool capture() {
        if(replay_test(L"OKUREAD_TEST_GRAPH_REFUSE")){refuse(0);return false;}
        size_t before{},after{},total{};check(cudaMemGetInfo(&before,&total),"graph_headroom");
        if(before<256ULL*1024*1024+replay_charge){refuse(0);return false;}
        if(replay_test(L"OKUREAD_TEST_GRAPH_DEVICE_ERROR"))
            return fallback(cudaErrorIllegalAddress,1);
        const auto began=replay_test(L"OKUREAD_TEST_GRAPH_BEGIN_REFUSE")?cudaErrorStreamCaptureUnsupported:
            cudaStreamBeginCapture(stream,cudaStreamCaptureModeThreadLocal);
        if(began!=cudaSuccess)return fallback(began,1);
        const bool enqueued=context->enqueueV3(stream);
        // Always end our capture, even when TensorRT rejected enqueue.
        const auto ended=cudaStreamEndCapture(stream,&graph);
        if(ended!=cudaSuccess || !enqueued || !graph)return fallback(ended,2);
        size_t nodes{};check(cudaGraphGetNodes(graph,nullptr,&nodes),"graph_node_inventory");
        if(nodes>8192)return fallback(cudaSuccess,3);
        const auto instantiated=replay_test(L"OKUREAD_TEST_GRAPH_INSTANTIATE_REFUSE")?cudaErrorMemoryAllocation:
            cudaGraphInstantiateWithFlags(&executable,graph,0);
        if(instantiated!=cudaSuccess)return fallback(instantiated,3,true);
        const auto uploaded=replay_test(L"OKUREAD_TEST_GRAPH_UPLOAD_REFUSE")?cudaErrorInvalidValue:
            cudaGraphUpload(executable,stream);
        if(uploaded!=cudaSuccess)return fallback(uploaded,4,true);
        check(cudaStreamSynchronize(stream),"graph_upload_complete");
        check(cudaMemGetInfo(&after,&total),"graph_observed_delta");
        const auto observed=before>after?before-after:0;
        stats.peak_observed_bytes=std::max<std::uint64_t>(stats.peak_observed_bytes,observed);
        if(observed>replay_charge || observed+spare_bytes+held_graph_bytes()>replay_charge)return fallback(cudaSuccess,5);
        graph_bytes=observed;
        ++stats.captures;stats.nodes=std::max<std::uint64_t>(stats.nodes,nodes);return true;
    }
    explicit Impl(const std::filesystem::path& data):lib(libraries(data)) { }
    void validate(EngineWorkspace* shared,size_t alignment) {
        using namespace nvinfer1;
        if(engine->getNbIOTensors()!=2 || engine->getNbOptimizationProfiles()!=1)throw std::runtime_error("OCR engine I/O inventory mismatch.");
        for(int i=0;i<2;++i) {
            const auto* name=engine->getIOTensorName(i);
            if(engine->getTensorDataType(name)!=DataType::kFLOAT || engine->getTensorLocation(name)!=TensorLocation::kDEVICE ||
                engine->getTensorFormat(name)!=TensorFormat::kLINEAR)throw std::runtime_error("OCR engine must expose linear FLOAT device tensors.");
            if(engine->getTensorIOMode(name)==TensorIOMode::kINPUT)input_name=name;else output_name=name;
        }
        if(input_name.empty() || output_name.empty())throw std::runtime_error("OCR engine directions are invalid.");
        for(const auto selector:{OptProfileSelector::kMIN,OptProfileSelector::kOPT,OptProfileSelector::kMAX}) {
            const auto shape=engine->getProfileShape(input_name.c_str(),0,selector);
            const auto expected=input_profile(*spec,selector,bf16);
            if(shape.nbDims!=4 || !std::equal(expected.d,expected.d+4,shape.d))
                throw std::runtime_error("Prepared OCR engine profile mismatch.");
        }
        if(sized) {
            // Start from the batch that suits the GPU's cache and lower it
            // until it fits what the Medium detector already reserved.
            context.reset(engine->createExecutionContext(ExecutionContextAllocationStrategy::kUSER_MANAGED));
            if(!context)throw std::runtime_error("OCR execution context could not be created.");
            for(tile_limit=gpu::proposal_tiles;tile_limit>=1;--tile_limit) {
                const auto required=memory_for(std::array<std::int64_t,4>{tile_limit,3,960,960});
                activation_charge=static_cast<size_t>(required);
                auto* memory=shared?shared->attach(stream,required,alignment,activation_charge):nullptr;
                if(!memory && tile_limit>1)continue;
                if(memory) { workspace=shared;activation=memory;activation_bytes=required; }
                else { activation=own_activation.reserve(static_cast<size_t>(required));activation_bytes=required;activation_charge=own_activation.bytes(); }
                break;
            }
            return;
        }
        const auto required=engine->getDeviceMemorySizeV2();
        activation_charge=static_cast<size_t>(std::max<std::int64_t>(0,required));
        void* memory=shared?shared->attach(stream,required,alignment,activation_charge):nullptr;
        context.reset(engine->createExecutionContext(memory?ExecutionContextAllocationStrategy::kUSER_MANAGED:
                                                             ExecutionContextAllocationStrategy::kSTATIC));
        if(!context)throw std::runtime_error("OCR execution context could not be created.");
        if(memory) {
            context->setDeviceMemoryV2(memory,required);
            workspace=shared;activation=memory;activation_bytes=required;
        }
    }
};
struct EngineFiles::State {
    struct Plan {PlanBytes bytes;std::string sha;bool bf16{};EnginePrecision precision{};};
    std::filesystem::path data;const ModelSpec* spec{};int device{-1};
    std::future<VerifiedModel> assets;
    // nullopt: no usable cached plan was found; the Engine repeats the lookup.
    std::future<std::optional<Plan>> plan;
};
static std::future<VerifiedModel> start_model_verification(const std::filesystem::path& model_root, const Cancel& cancel) {
    try {
        return std::async(std::launch::async,verify_model,model_root,cancel);
    } catch(const std::system_error&) {
        return {};
    } catch(const std::bad_alloc&) {
        return {};
    }
}
EngineFiles::EngineFiles(const std::filesystem::path& data,bool detection,const Cancel& cancel,bool proposal_tiny,bool recognizer_small,EngineProfile profile):
    state_(std::make_unique<State>()) {
    auto& s=*state_;s.data=data;s.spec=&resolve_model_spec(detection,proposal_tiny,recognizer_small,profile);
    s.assets=start_model_verification(model_root(data,*s.spec),cancel);
}
EngineFiles::~EngineFiles()=default;
void EngineFiles::prefetch_plan(int device,EnginePrecision precision) {
    auto& s=*state_;if(!s.assets.valid() || s.plan.valid())return;
    // Runtime loading stays on the constructing thread, as in Engine. Any
    // failure leaves the plan to the Engine, which reports it as before.
    try {
        cudaDeviceProp properties{};if(cudaGetDeviceProperties(&properties,device)!=cudaSuccess)return;
        const auto& lib=libraries(s.data);s.device=device;
        s.plan=std::async(std::launch::async,[&lib,properties,data=s.data,spec=s.spec,precision]()->std::optional<State::Plan> {
            try {
                State::Plan result;
                const auto source=parse_digest(std::string(spec->model_hash));
                result.precision=precision;
                result.bytes=lookup_plan(data,lib,properties,*spec,precision,false,source,result.sha,result.bf16);
                if(result.bytes.empty())return std::nullopt;
                return result;
            } catch(...) { return std::nullopt; }
        });
    } catch(...) { }
}
Engine::Engine(const std::filesystem::path& data,bool detection,int device,cudaStream_t stream,
    bool allowPreparation,const Cancel& cancel,const Progress& progress,EnginePrecision precision,EngineLoadTiming* timing,bool prepare_missing,const EnginePreparation& preparation,bool proposal_tiny,bool recognizer_small,EngineWorkspace* workspace,EngineOutputScratch* shared_output,EngineFiles* files,EngineProfile profile) {

    const auto& spec=resolve_model_spec(detection,proposal_tiny,recognizer_small,profile);
    if(files && (files->state_->data!=data || files->state_->spec!=&spec))
        throw std::logic_error("Prefetched OCR files belong to another engine.");
    const auto modelRoot=model_root(data,spec);
    // CPU-only stream verification overlaps runtime verification/loading.
    auto assets=files?std::move(files->state_->assets):start_model_verification(modelRoot,cancel);
    impl_=std::make_unique<Impl>(data);
    auto& p=*impl_;p.spec=&spec;p.detection=spec.is_detection();p.stream=stream;p.shared_output=shared_output;
    p.sized=spec.batches_tiles();if(p.sized)p.replay_charge=96ULL*1024*1024;
    if(timing){timing->runtime_verification_ms=p.lib.verification_ms;timing->runtime_loading_ms=p.lib.loading_ms;}
    auto phase=std::chrono::steady_clock::now();
    const auto sourceHash=parse_digest(std::string(spec.model_hash));
    const auto verified_assets=assets.valid()?assets.get():verify_model(modelRoot,cancel);
    if(verified_assets.first[0].digest!=sourceHash ||
       verified_assets.first[1].digest!=parse_digest(std::string(spec.config_hash))){
        model_bytes().discard(modelRoot/"inference.onnx");model_bytes().discard(modelRoot/"inference.yml");
        throw std::runtime_error(worker_message::model_changed);
    }
    if(timing){timing->assets_ms=verified_assets.second;timing->model_bytes=static_cast<size_t>(verified_assets.first[0].identity.size);}
    phase=std::chrono::steady_clock::now();
    cudaDeviceProp properties{};check(cudaGetDeviceProperties(&properties,device),"engine_device_properties");
    p.runtime.reset(static_cast<nvinfer1::IRuntime*>(p.lib.runtime(&p.logger,NV_TENSORRT_VERSION)));
    if(!p.runtime)throw std::runtime_error("TensorRT runtime creation failed.");
#ifndef OKUREAD_TENSORRT_RTX
    model_plugins::register_creators(p.runtime->getPluginRegistry());
#endif
    const bool diagnostic=precision!=EnginePrecision::preferred;
    if(precision==EnginePrecision::diagnostic_tf32 && properties.major<8)
        throw std::runtime_error("TF32 diagnostics require a TF32-capable GPU.");
    PlanBytes plan;bool needsBuild=false;unsigned refusal=float_receipt(precision,properties.major);
    // A prefetched plan was looked up exactly as below for ordinary inference
    // on this device. Anything else repeats the lookup here.
    auto prefetched=files && files->state_->plan.valid()?files->state_->plan.get():std::nullopt;
    if(prefetched && prefetched->precision==precision && !allowPreparation && files->state_->device==device) {
        plan=std::move(prefetched->bytes);p.plan_sha=std::move(prefetched->sha);p.bf16=prefetched->bf16;
    } else plan=lookup_plan(data,p.lib,properties,spec,precision,allowPreparation,sourceHash,p.plan_sha,p.bf16);
    prefetched.reset();
    if(plan.empty()) {
        if(!allowPreparation && !prepare_missing)throw std::runtime_error("OCR models need preparation. Choose Prepare models, then read the screen again.");
        // The pinned graph is needed only by the explicit builder. Re-read
        // and verify its owned bytes here; cached inference retains no ONNX
        // copy and never relies on a pathname-only verification receipt.
        const auto model=pinned_snapshot(modelRoot/"inference.onnx",spec.model_hash,256ULL*1024*1024);
        progress(spec.is_detection()?"Preparing the Medium text detector":"Preparing the Medium text recognizer");needsBuild=true;
        if(preparation)preparation(spec.is_detection(),PreparationPhase::optimizing);
        if(!diagnostic && properties.major>=8) {
            try { plan={build(p.lib,p.logger,model,spec,true,device,stream,cancel)};p.bf16=true;refusal=0; }
            catch(const PrecisionRefused&) { progress("FP16 is unsupported here; preparing the same Medium model in FP32"); }
        }
        if(plan.empty())plan={build(p.lib,p.logger,model,spec,false,device,stream,cancel,precision)};
    }
    if(cancel())throw std::runtime_error("Model preparation cancelled.");
    if(needsBuild && preparation)preparation(spec.is_detection(),PreparationPhase::validating);
    if(timing){timing->plan_ms=elapsed_ms(phase);timing->plan_bytes=plan.size();}
    phase=std::chrono::steady_clock::now();
    p.engine.reset(p.runtime->deserializeCudaEngine(plan.data(),plan.size()));check(cudaPeekAtLastError(),"deserialize_runtime_state");
    if(!p.engine)throw std::runtime_error("The prepared OCR engine was refused by this runtime.");
    if(timing)timing->deserialize_ms=elapsed_ms(phase);
    phase=std::chrono::steady_clock::now();p.validate(workspace,properties.textureAlignment);
    // The historical bf16 field now identifies native_precision's kHALF graph.
    p.plan_precision=p.bf16?PlanPrecision::native_fp16:
        refusal==strict_fp32_receipt?PlanPrecision::strict_fp32:
        refusal==tf32_receipt?PlanPrecision::tf32_allowed:PlanPrecision::fallback_float;
    p.replay=!allowPreparation && !diagnostic && p.bf16 && !replay_test(L"OKUREAD_TEST_GRAPH_DISABLED");
    // Spare contexts only share the user-managed workspace; they add no activation memory.
    const auto spares=p.replay && p.activation && !spec.compact?spare_contexts(spec.is_detection(),proposal_tiny):SpareContexts{};
    p.device=device;p.shape_spares=spares.shapes;p.spare_limit=spares.shapes+spares.batches;
    if(timing)timing->context_ms=elapsed_ms(phase);
    phase=std::chrono::steady_clock::now();std::optional<Digest> payload;
    if(p.plan_sha.empty()){payload=sha256(plan.view());p.plan_sha=hex_digest(*payload);}
    if(timing)timing->digest_ms=elapsed_ms(phase);
    if(needsBuild) {
        if(preparation)preparation(spec.is_detection(),PreparationPhase::saving);
        const auto key=recipe(p.lib,properties,spec,p.bf16,p.bf16?0:refusal);
        const auto bytes=envelope(spec.plan().version,plan.view(),payload?*payload:sha256(plan.view()),key,sourceHash,p.bf16?0:refusal);
        const ArtifactIdentity identity{key,sha256(bytes),bytes.size()};
        if(publish_artifact(plan_root(data,spec),identity,bytes,plan_limit)==Publication::refused)
            throw std::runtime_error("Prepared OCR engine could not be published safely.");
    }
    if(preparation)preparation(spec.is_detection(),PreparationPhase::ready);
}
Engine::~Engine()=default;
void set_engine_build_tuning(const EngineBuildTuning& tuning) { std::lock_guard serial(build_mutex);build_tuning=tuning; }
size_t engine_timing_cache_bytes() {
    std::lock_guard serial(build_mutex);size_t total{};
#ifndef OKUREAD_TENSORRT_RTX
    for(const auto& [device,owner]:timing_caches())if(owner->cache) {
        const std::unique_ptr<nvinfer1::IHostMemory> blob(owner->cache->serialize());if(blob)total+=blob->size();
    }
#endif
    return total;
}
TensorBinding Engine::bind(std::span<const std::int64_t> shape,bool scratch) {
    auto& p=*impl_;if(shape.size()!=4)throw std::invalid_argument("OCR input must have four dimensions.");
    p.adopt_spares(); // No path binds or enqueues while a spare is being created.
    const std::array<std::int64_t,4> requested{shape[0],shape[1],shape[2],shape[3]};
    const bool page_switch=p.spare_limit && !scratch && p.page_switch(requested);
    if(p.replay && p.bound && p.bound_shape==requested){++p.stats.shortcuts;return p.bound_tensors;}
    nvinfer1::Dims dimensions{};dimensions.nbDims=4;
    for(size_t i=0;i<4;++i) { if(shape[i]<1 || shape[i]>32768)throw std::invalid_argument("OCR input dimension is invalid.");dimensions.d[i]=shape[i]; }
    if(p.replay && p.bound && p.spare_limit) {
        const auto found=std::find_if(p.parked.begin(),p.parked.end(),[&](const Impl::Parked& slot){return slot.bound && slot.shape==requested;});
        if(found!=p.parked.end()) {
            // Tensor buffers only move when they grow; a moved buffer retires the parked graph.
            const bool current=found->tensors.input==p.input.get() &&
                (found->tensors.output==p.output.get() || (p.shared_output && found->tensors.output==p.shared_output->data()));
            if(current){p.park(*found);++p.stats.shortcuts;return p.bound_tensors;}
            p.release(found->graph,found->executable,found->graph_bytes);found->bound=false;
        }
        // Keep the current shape's context, and any graph, in the least recently used spare.
        if(!p.parked.empty()) {
            const auto victim=std::min_element(p.parked.begin(),p.parked.end(),[](const Impl::Parked& a,const Impl::Parked& b){
                return std::pair(a.bound,a.used)<std::pair(b.bound,b.used);});
            p.release(victim->graph,victim->executable,victim->graph_bytes);victim->bound=false;victim->warmed=false;
            p.park(*victim);
        }
        if((page_switch || spare_rule()==L's') && std::all_of(p.parked.begin(),p.parked.end(),[](const Impl::Parked& slot){return slot.bound;}))
            p.spares_wanted=std::max(p.spares_wanted,std::min(p.shape_spares,static_cast<unsigned>(p.parked.size())+1));
    }
    // Invalidate authority BEFORE any context mutation, including a mutation
    // that later fails. A subsequent old-shape retry must rebind the context.
    p.clear_graph();p.bound=false;p.warmed=false;p.bound_tensors={};
    if(!p.context->setInputShape(p.input_name.c_str(),dimensions))throw std::runtime_error("OCR input shape was refused.");
    ++p.stats.binds;
    if(p.fail_bind){p.fail_bind=false;throw std::runtime_error("Generated bind failure.");}
    if(p.sized) {
        const auto needed=static_cast<std::int64_t>(p.context->updateDeviceMemorySizeForShapes());
        if(needed<1)throw std::runtime_error("OCR shape memory could not be established.");
        // Reading never fails for lack of a few bytes here. The buffer moves only
        // after the stream has drained, and every graph holds its old address.
        if(needed>p.activation_bytes) {
            check(cudaStreamSynchronize(p.stream),"grow_shape_memory");
            for(auto& slot:p.parked){p.release(slot.graph,slot.executable,slot.graph_bytes);slot.bound=false;}
            p.activation=p.own_activation.reserve(static_cast<size_t>(needed));p.activation_bytes=needed;p.workspace=nullptr;
            p.activation_charge=p.own_activation.bytes();
        }
        p.context->setDeviceMemoryV2(p.activation,p.activation_bytes);
    }
    const auto result=p.context->getTensorShape(p.output_name.c_str());
    if(p.detection) {
        if(result.nbDims!=4 || result.d[0]!=shape[0] || result.d[1]!=1 || result.d[2]>960 || result.d[3]>960)
            throw std::runtime_error("Unexpected detector output shape.");
    } else if(result.nbDims!=3 || result.d[0]!=shape[0] || result.d[1]>1024 ||
              (result.d[2]!=p.spec->classes && !(p.bf16 && result.d[2]==gpu::class_scores)) ||
              (p.spec->compact && result.d[1]!=compact_retries::readout_width/8))
        throw std::runtime_error("Recognizer dictionary or output shape mismatch.");
    auto* input=p.input.reserve(volume(dimensions));
    const auto output_elements=volume(result);
    auto* output=p.shared_output?p.shared_output->borrow(p.stream,output_elements,p.output_charge):nullptr;
    if(!output)output=p.output.reserve(output_elements);
    if(!p.context->setTensorAddress(p.input_name.c_str(),input) || !p.context->setTensorAddress(p.output_name.c_str(),output))
        throw std::runtime_error("OCR device tensor binding failed.");
    TensorBinding tensors{input,output,{result.d,result.d+result.nbDims},static_cast<int>(p.spec->classes)};
    p.bound_shape=requested;p.bound_tensors=tensors;p.bound=true;return tensors;
}
void Engine::enqueue(cudaStream_t stream,unsigned upcoming) {
    auto& p=*impl_;
    if(!p.bound)throw std::logic_error("OCR inference requires a successful binding.");
    if(stream!=p.stream)throw std::logic_error("OCR inference stream differs from its binding owner.");
    p.adopt_spares();
    if(p.workspace)p.workspace->begin_inference(p.context.get());
    if(p.replay && !p.blocked) {
        const bool refused=p.shape_refused();
        const bool warmed=p.warmed || replay_test(L"OKUREAD_TEST_GRAPH_UNWARMED");
        // With spare contexts a second use of a shape keeps its graph across shape changes.
        if(p.executable || ((upcoming>=2 || !p.parked.empty()) && warmed && !refused && p.capture())) {
            // A failed launch may mean partial execution or a prior async
            // failure. Preserve the worker's completion-uncertain fatal policy.
            const auto launched=replay_test(L"OKUREAD_TEST_GRAPH_LAUNCH_FAULT")?cudaErrorUnknown:
                cudaGraphLaunch(p.executable,stream);
            check(launched,"graph_launch_completion_uncertain");++p.stats.replays;return;
        }
    }
    if(!impl_->context->enqueueV3(stream)) {
        check(cudaPeekAtLastError(),"enqueue_runtime_state");gpu_fault(-1,"enqueue_completion_uncertain");
    }
    p.warmed=true;++p.stats.plain;
}
std::string Engine::test_layer_information() const {
    if(!on_isolated_test_desktop())throw std::logic_error("Engine diagnostics require a private desktop.");
    std::unique_ptr<nvinfer1::IEngineInspector> inspector(impl_->engine->createEngineInspector());
    if(!inspector)return "null";
    inspector->setExecutionContext(impl_->context.get());
    const auto* value=inspector->getEngineInformation(nvinfer1::LayerInformationFormat::kJSON);
    std::string result=value?value:"null";std::erase(result,'\n');std::erase(result,'\r');return result;
}
bool Engine::bf16() const noexcept { return impl_->bf16; }
const std::string& Engine::plan_digest() const noexcept { return impl_->plan_sha; }
ModelPlan Engine::model_plan() const {
    return {impl_->plan_sha,impl_->plan_precision,impl_->stats.plain,impl_->stats.replays};
}
size_t Engine::memory_bytes() const noexcept {
    return impl_->activation_charge+impl_->input.bytes()+impl_->output.bytes()+impl_->output_charge;
}
size_t Engine::replay_reservation_bytes() const noexcept {return impl_->replay?impl_->replay_charge:0;}
ReplayStats Engine::replay_stats() const noexcept {return impl_->stats;}
void Engine::want_shapes(unsigned count) noexcept {
    auto& p=*impl_;
    if(count>1U+p.parked.size()){p.batches_wanted=count-1;++p.batches_missed;}
}
bool Engine::keeps_shapes(unsigned count) const noexcept {
    // Without captured graphs a change of shape costs nothing extra.
    return !impl_->replay || count<=1U+impl_->parked.size();
}
int Engine::rows_per_call() const noexcept {
    if(impl_->spec->is_detection())return 1;
    return impl_->spec->compact?compact_retries::batch:impl_->spec->rows(impl_->bf16);
}
int Engine::tiles_per_call(int height,int width) const noexcept {
    if(!impl_->sized || height<1 || width<1)return 1;
    return static_cast<int>(std::clamp<std::int64_t>(static_cast<std::int64_t>(impl_->tile_limit)*960*960/(static_cast<std::int64_t>(height)*width),1,gpu::proposal_batch));
}
bool Engine::create_requested_contexts(bool all) noexcept {return impl_->create_wanted(all);}
void Engine::adopt_requested_contexts() noexcept {impl_->adopt_spares();}
void Engine::test_fail_next_bind(){if(!on_isolated_test_desktop())throw std::logic_error("Binding fault requires a private test desktop.");impl_->fail_bind=true;}
void Engine::disable_replay_before_inference(){
    auto& p=*impl_;if(p.stats.plain || p.stats.captures || p.stats.refused)throw std::logic_error("Replay reservation is already in use.");
    p.replay=false;
}
void retain_model_bytes(bool enabled){model_bytes().enable(enabled);}
size_t retained_model_bytes(){return static_cast<size_t>(model_bytes().statistics().bytes);}
std::vector<std::string> load_dictionary(const std::filesystem::path& data) {
    const auto& spec=default_recognizer_spec();
    const auto bytes=pinned_dictionary(data/"models/rec"/(spec.is_tiny()?"tiny":"medium")/"dictionary.bin",spec.dict_hash,2ULL*1024*1024);
    if(bytes.size()<12 || std::memcmp(bytes.data(),"ORDICT01",8))throw std::runtime_error("OCR dictionary header is invalid.");
    auto number=[&](size_t offset) { std::uint32_t value{};if(offset>bytes.size()-4)throw std::runtime_error("OCR dictionary is truncated.");std::memcpy(&value,bytes.data()+offset,4);return value; };
    const auto count=number(8);if(count!=spec.classes)throw std::runtime_error("OCR dictionary class count changed.");
    std::vector<std::string> result;result.reserve(count);size_t offset=12;
    for(unsigned i=0;i<count;++i) {
        const auto size=number(offset);offset+=4;
        if(size>64 || size>bytes.size()-offset || (!size && i!=0))throw std::runtime_error("OCR dictionary token is invalid.");
        result.emplace_back(reinterpret_cast<const char*>(bytes.data()+offset),size);offset+=size;
    }
    if(offset!=bytes.size() || result.back()!=" ")throw std::runtime_error("OCR dictionary termination changed.");return result;
}
} // namespace okuread::prototype
