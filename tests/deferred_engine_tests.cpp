#include "engine.hpp"
#include "isolated_desktop.hpp"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string_view>

using namespace okuread::prototype;
int wmain(int argc,wchar_t** argv) {
    if(!on_isolated_test_desktop())return 77;
    try {
        if(argc!=3)return 2;
        const auto data=std::filesystem::absolute(argv[1]).lexically_normal();
        if(!data.native().starts_with(L"Z:\\Projects\\OkuRead\\local-work-data\\evidence\\deferred-engines-"))return 2;
        // A "-prefetch" suffix verifies files through EngineFiles first, as a
        // pipeline does; results and refusals must equal the serial path.
        std::wstring_view mode=argv[2];const bool prefetch=mode.ends_with(L"-prefetch");
        if(prefetch)mode.remove_suffix(9);
        select_device(0);Stream stream;
        const Cancel cancel=[]{return false;};const Progress progress=[](const std::string&){};
        for(const bool detector:{true,false}) {
            std::unique_ptr<EngineFiles> files;
            if(prefetch){files=std::make_unique<EngineFiles>(data,detector,cancel);files->prefetch_plan(0);}
            if(mode==L"missing" || mode==L"damaged") {
                bool refused{};
                try { Engine engine(data,detector,0,stream.get(),false,cancel,progress,EnginePrecision::preferred,nullptr,mode==L"damaged",{},false,false,nullptr,nullptr,files.get()); }
                catch(const std::runtime_error& e) {
                    const std::string_view message=e.what();
                    refused=mode==L"missing"?message.find("need preparation")!=message.npos:message.find("damaged")!=message.npos;
                }
                if(!refused)return 3;
                if(mode==L"damaged")break;
                continue;
            }
            if(mode!=L"build" && mode!=L"reload")return 2;
            std::vector<PreparationPhase> phases;
            const EnginePreparation preparation=[&](bool detection,PreparationPhase phase){
                if(detection!=detector)throw std::runtime_error("Preparation component identity changed.");phases.push_back(phase);
            };
            Engine engine(data,detector,0,stream.get(),false,cancel,progress,EnginePrecision::preferred,nullptr,mode==L"build",preparation,false,false,nullptr,nullptr,files.get());
            const std::vector<PreparationPhase> expected=mode==L"build"?
                std::vector{PreparationPhase::optimizing,PreparationPhase::validating,PreparationPhase::saving,PreparationPhase::ready}:
                std::vector{PreparationPhase::ready};
            if(phases!=expected)throw std::runtime_error("Engine preparation checkpoints differ from completed work.");
            const std::array<std::int64_t,4> shape{1,3,detector?32:48,detector?32:1024};
            const auto tensor=engine.bind(shape);
            check(cudaMemsetAsync(tensor.input,0,static_cast<size_t>(shape[0]*shape[1]*shape[2]*shape[3])*sizeof(float),stream.get()),"deferred_zero_input");
            engine.enqueue(stream.get());stream.wait();
            std::vector<float> values(16);
            check(cudaMemcpy(values.data(),tensor.output,values.size()*sizeof(float),cudaMemcpyDeviceToHost),"deferred_numeric_output");
            if(!std::all_of(values.begin(),values.end(),[](float v){return std::isfinite(v);}))return 4;
            std::printf("{\"event\":\"deferred_engine\",\"prefetch\":%s,\"detector\":%s,\"digest\":\"%s\",\"numeric_output\":true,\"preparation_checkpoints\":%zu}\n",prefetch?"true":"false",detector?"true":"false",engine.plan_digest().c_str(),phases.size());
        }
        std::puts("{\"event\":\"deferred_engine_case\",\"passed\":true,\"capture_used\":false}");
        return 0;
    }catch(const std::exception& e){std::fprintf(stderr,"Deferred engine fixture: %s\n",e.what());return 1;}
}
