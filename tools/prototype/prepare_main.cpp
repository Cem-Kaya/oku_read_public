#include "engine.hpp"
#include <okuread/ocr/install_paths.hpp>
#include <atomic>
#include <iostream>
#include <string_view>

namespace {
std::atomic<bool> stopped{};
BOOL WINAPI stop(DWORD event) {
    if(event==CTRL_C_EVENT || event==CTRL_BREAK_EVENT || event==CTRL_CLOSE_EVENT) { stopped=true;return TRUE; }
    return FALSE;
}
}
int main(int argc,char** argv) {
    if(argc!=2 || (std::string_view(argv[1])!="--prepare" && std::string_view(argv[1])!="--inspect" && std::string_view(argv[1])!="--prepare-fp32-diagnostic")) {
        std::cerr << "Choose --prepare explicitly to compile local models, or --inspect to load verified prepared models.\n";return 2;
    }
    try {
        SetErrorMode(SEM_FAILCRITICALERRORS|SEM_NOGPFAULTERRORBOX);SetConsoleCtrlHandler(stop,TRUE);
        using namespace okuread::prototype;select_device(0);Stream stream;
        const auto progress=[](const std::string& text) { std::cout << text << '\n' << std::flush; };
        const auto cancel=[] { return stopped.load(); };
        const auto root=okuread::installation::data_root();
        const auto dictionary=load_dictionary(root);
        const bool diagnostic=std::string_view(argv[1])=="--prepare-fp32-diagnostic";
        for(const bool detection:{true,false}) {
            if(diagnostic && !detection)continue;
            std::cout << "{\"event\":\"model_preparation_start\",\"role\":\"" << (detection?"detector":"recognizer") << "\"}\n" << std::flush;
            Engine engine(root,detection,0,stream.get(),std::string_view(argv[1])!="--inspect",cancel,progress,
                diagnostic?EnginePrecision::diagnostic_fp32:EnginePrecision::preferred);
            stream.wait();
            std::cout << "{\"event\":\"model_ready\",\"role\":\"" << (detection?"detector":"recognizer")
                << "\",\"precision\":\"" << (engine.bf16()?"FP16":"FP32") << "\",\"plan_sha256\":\"" << engine.plan_digest()
                << "\",\"dictionary_entries\":" << dictionary.size() << "}\n" << std::flush;
        }
        return 0;
    } catch(const std::exception& error) { std::cerr << error.what() << '\n';return 1; }
}
