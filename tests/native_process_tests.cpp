// Window-free, generated-byte tests of the native bounded child transport.
#include "process.hpp"
#include <cstdio>

namespace {
using namespace okuread::native_app;
using Clock=std::chrono::steady_clock;
constexpr std::size_t payload_size=2*1024*1024+137;
std::byte pattern(std::size_t i){return static_cast<std::byte>((i*73+19)%251);}
int burst(){
    std::array<std::byte,4093> data{};
    for(std::size_t offset=0;offset<payload_size;){
        const auto n=std::min(data.size(),payload_size-offset);for(std::size_t i=0;i<n;++i)data[i]=pattern(offset+i);
        DWORD done{};if(!WriteFile(GetStdHandle(STD_OUTPUT_HANDLE),data.data(),static_cast<DWORD>(n),&done,nullptr) || done!=n)return 2;
        offset+=n;
    }return 0;
}
void tests(){
    const auto binary=module_directory()/L"oku_read_native_process_tests.exe";
    {
        Process child(binary,L"--burst");std::vector<std::byte> bytes;const auto end=Clock::now()+std::chrono::seconds(8);
        while(child.read_some(bytes,payload_size)){require(Clock::now()<end,"Chunked output did not finish.");child.wait_output(200);}
        require(child.wait(1000) && child.exit_code()==0 && bytes.size()==payload_size,"Chunked child result is incomplete.");
        for(std::size_t i=0;i<bytes.size();++i)require(bytes[i]==pattern(i),"Chunked output bytes changed.");
    }
    {
        Process child(binary,L"--burst");std::vector<std::byte> bytes;bool refused{};const auto end=Clock::now()+std::chrono::seconds(3);
        try{while(child.read_some(bytes,512)){require(Clock::now()<end,"Bound refusal did not finish.");child.wait_output(100);}}
        catch(const Failure&){refused=true;}
        require(refused,"Oversize child output was accepted.");
        const auto stop=Clock::now();child.stop();require(Clock::now()-stop<std::chrono::milliseconds(1500),"Queued reader could not stop.");
    }
    {
        Process child(binary,L"--hold");const auto begin=Clock::now();child.wait_output(20);
        require(Clock::now()-begin<std::chrono::seconds(1),"An empty output wait exceeded its bound.");
        const auto stop=Clock::now();child.stop();require(Clock::now()-stop<std::chrono::milliseconds(1500),"Blocked reader could not stop.");
    }
    {
        Process child(binary,L"--delayed");std::vector<std::byte> bytes;const auto end=Clock::now()+std::chrono::seconds(3);
        while(child.read_some(bytes,1)){require(Clock::now()<end,"Delayed output wake failed.");child.wait_output(500);}
        require(child.wait(1000) && child.exit_code()==0 && bytes==std::vector<std::byte>{std::byte{0x47}},"Delayed output or EOF changed.");
    }
}
}
int wmain(int argc,wchar_t** argv){
    if(argc==2){const std::wstring_view command(argv[1]);
        if(command==L"--burst")return burst();
        if(command==L"--hold"){Sleep(20000);return 0;}
        if(command==L"--delayed"){Sleep(60);const unsigned char value=0x47;DWORD done{};return WriteFile(GetStdHandle(STD_OUTPUT_HANDLE),&value,1,&done,nullptr) && done==1?0:2;}
        return 77;
    }
    if(argc!=1)return 77;
    try{tests();std::puts("{\"event\":\"native_process_transport\",\"passed\":true,\"chunked_bytes\":2097289,\"bounded_queue_bytes\":65536,\"cases\":4,\"windows_created\":false,\"capture_used\":false}");return 0;}
    catch(const Failure& failure){std::printf("{\"event\":\"native_process_transport\",\"passed\":false,\"check_line\":%u}\n",failure.line);return 1;}
    catch(...){return 2;}
}
