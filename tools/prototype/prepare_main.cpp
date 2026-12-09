#include "engine.hpp"
#include <okuread/ocr/install_paths.hpp>
#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <chrono>
#include <filesystem>
#include <iostream>
#include <string_view>
#include <vector>

namespace {
std::atomic<bool> stopped{};
BOOL WINAPI stop(DWORD event) {
    if(event==CTRL_C_EVENT || event==CTRL_BREAK_EVENT || event==CTRL_CLOSE_EVENT) { stopped=true;return TRUE; }
    return FALSE;
}
double since_ms(std::chrono::steady_clock::time_point began) {
    return std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-began).count();
}
double median(std::vector<float> samples) {
    std::nth_element(samples.begin(),samples.begin()+samples.size()/2,samples.end());return samples[samples.size()/2];
}
// Binds a maximum-shape input of generated zeros. No screen, image or text is
// involved; timing it compares the kernels a build chose.
void bind_zeros(okuread::prototype::Engine& engine,bool detection,cudaStream_t stream) {
    using namespace okuread::prototype;
    const std::array<std::int64_t,4> shape{detection?1:8,3,detection?960:48,detection?960:1024};
    const auto binding=engine.bind(shape);
    check(cudaMemsetAsync(binding.input,0,static_cast<size_t>(shape[0]*shape[1]*shape[2]*shape[3])*sizeof(float),stream),"bench_clear_input");
}
// Median GPU time of one inference over count runs, after warmup runs.
double timed_median_ms(okuread::prototype::Engine& engine,cudaStream_t stream,int warmup,int count) {
    using namespace okuread::prototype;
    cudaEvent_t begin{},end{};check(cudaEventCreate(&begin),"bench_event");check(cudaEventCreate(&end),"bench_event");
    for(int i=0;i<warmup;++i)engine.enqueue(stream);
    std::vector<float> samples;
    for(int i=0;i<count;++i) {
        check(cudaEventRecord(begin,stream),"bench_record");engine.enqueue(stream);check(cudaEventRecord(end,stream),"bench_record");
        check(cudaEventSynchronize(end),"bench_wait");float ms{};check(cudaEventElapsedTime(&ms,begin,end),"bench_elapsed");samples.push_back(ms);
    }
    check(cudaEventDestroy(begin),"bench_event");check(cudaEventDestroy(end),"bench_event");
    return median(std::move(samples));
}
double inference_median_ms(okuread::prototype::Engine& engine,bool detection,cudaStream_t stream) {
    bind_zeros(engine,detection,stream);return timed_median_ms(engine,stream,20,200);
}
struct Component { const char* name;bool detection,tiny,small; };
constexpr std::array<Component,4> components{{{"medium_detector",true,false,false},{"medium_recognizer",false,false,false},
    {"tiny_detector",true,true,false},{"small_recognizer",false,false,true}}};
// Loads the plans already prepared under several data roots and times them in
// alternating rounds, so GPU clock and load drift reach every plan alike.
int compare_plans(const std::vector<std::filesystem::path>& roots) {
    using namespace okuread::prototype;
    select_device(0);Stream stream;
    const auto cancel=[] { return stopped.load(); };
    for(const auto& component:components) {
        std::vector<std::unique_ptr<Engine>> engines;
        for(const auto& root:roots) {
            // No preparation: a missing plan is an error, never a new build.
            engines.push_back(std::make_unique<Engine>(root,component.detection,0,stream.get(),false,cancel,[](const std::string&) { },
                EnginePrecision::preferred,nullptr,false,EnginePreparation{},component.tiny,component.small));
            engines.back()->disable_replay_before_inference();bind_zeros(*engines.back(),component.detection,stream.get());
        }
        std::vector<std::vector<float>> rounds(roots.size());
        for(int round=0;round<12;++round)
            for(size_t i=0;i<engines.size();++i)rounds[i].push_back(static_cast<float>(timed_median_ms(*engines[i],stream.get(),5,40)));
        for(size_t i=0;i<engines.size();++i)
            std::cout << "{\"event\":\"plan_latency\",\"component\":\"" << component.name << "\",\"root\":\"" << roots[i].filename().string()
                << "\",\"median_ms\":" << median(rounds[i]) << ",\"plan_sha256\":\"" << engines[i]->plan_digest() << "\"}\n" << std::flush;
    }
    return 0;
}
// Builds every Medium and optional plan from an empty plan cache, in the
// reading pipeline's order, and reports each build's wall time.
int cold_setup(const std::filesystem::path& root,const okuread::prototype::EngineBuildTuning& tuning) {
    using namespace okuread::prototype;
    const auto engines=root/"engines";
    if(std::filesystem::exists(engines))
        for(const auto& item:std::filesystem::directory_iterator(engines))
            if(item.path().extension()==".plan") { std::cerr << "A cold setup measurement needs an empty plan cache.\n";return 2; }
    set_engine_build_tuning(tuning);select_device(0);Stream stream;
    const auto cancel=[] { return stopped.load(); };
    double total{};
    for(const auto& component:components) {
        const auto began=std::chrono::steady_clock::now();
        Engine engine(root,component.detection,0,stream.get(),true,cancel,[](const std::string&) { },EnginePrecision::preferred,
            nullptr,false,{},component.tiny,component.small);
        stream.wait();const auto build=since_ms(began);total+=build;
        const auto latency=inference_median_ms(engine,component.detection,stream.get());
        std::cout << "{\"event\":\"cold_build\",\"component\":\"" << component.name << "\",\"wall_ms\":" << build
            << ",\"precision\":\"" << (engine.bf16()?"FP16":"FP32") << "\",\"inference_median_ms\":" << latency
            << ",\"plan_sha256\":\"" << engine.plan_digest() << "\"}\n" << std::flush;
    }
    std::cout << "{\"event\":\"cold_setup\",\"total_build_ms\":" << total << ",\"builder_threads\":" << tuning.builder_threads
        << ",\"timing_cache\":" << (tuning.timing_cache?"true":"false") << ",\"timing_cache_bytes\":" << engine_timing_cache_bytes() << "}\n" << std::flush;
    return 0;
}
}
int main(int argc,char** argv) {
    const std::vector<std::string_view> args(argv+1,argv+argc);
    const bool benchmark=!args.empty() && args[0]=="--benchmark-cold-setup";
    const bool compare=args.size()>=3 && args[0]=="--compare-plans";
    if(!benchmark && !compare && (args.size()!=1 || (args[0]!="--prepare" && args[0]!="--inspect" && args[0]!="--prepare-fp32-diagnostic"))) {
        std::cerr << "Choose --prepare explicitly to compile local models, or --inspect to load verified prepared models.\n"
            "--benchmark-cold-setup [--builder-threads N] [--no-timing-cache] measures every build from an empty plan cache.\n"
            "--compare-plans ROOT ROOT... times the plans prepared under each data root against each other.\n";return 2;
    }
    try {
        SetErrorMode(SEM_FAILCRITICALERRORS|SEM_NOGPFAULTERRORBOX);SetConsoleCtrlHandler(stop,TRUE);
        using namespace okuread::prototype;
        if(compare)return compare_plans({args.begin()+1,args.end()});
        const auto root=okuread::installation::data_root();
        if(benchmark) {
            EngineBuildTuning tuning;
            for(size_t i=1;i<args.size();++i) {
                if(args[i]=="--no-timing-cache")tuning.timing_cache=false;
                else if(args[i]=="--builder-threads" && i+1<args.size()) {
                    const auto value=args[++i];
                    if(std::from_chars(value.data(),value.data()+value.size(),tuning.builder_threads).ec!=std::errc{} || tuning.builder_threads<1) {
                        std::cerr << "Builder threads must be a positive integer.\n";return 2;
                    }
                } else { std::cerr << "Unknown benchmark option.\n";return 2; }
            }
            return cold_setup(root,tuning);
        }
        select_device(0);Stream stream;
        const auto progress=[](const std::string& text) { std::cout << text << '\n' << std::flush; };
        const auto cancel=[] { return stopped.load(); };
        const auto dictionary=load_dictionary(root);
        const bool diagnostic=args[0]=="--prepare-fp32-diagnostic";
        for(const bool detection:{true,false}) {
            if(diagnostic && !detection)continue;
            std::cout << "{\"event\":\"model_preparation_start\",\"role\":\"" << (detection?"detector":"recognizer") << "\"}\n" << std::flush;
            Engine engine(root,detection,0,stream.get(),args[0]!="--inspect",cancel,progress,
                diagnostic?EnginePrecision::diagnostic_fp32:EnginePrecision::preferred);
            stream.wait();
            std::cout << "{\"event\":\"model_ready\",\"role\":\"" << (detection?"detector":"recognizer")
                << "\",\"precision\":\"" << (engine.bf16()?"FP16":"FP32") << "\",\"plan_sha256\":\"" << engine.plan_digest()
                << "\",\"dictionary_entries\":" << dictionary.size() << "}\n" << std::flush;
        }
        return 0;
    } catch(const std::exception& error) { std::cerr << error.what() << '\n';return 1; }
}
