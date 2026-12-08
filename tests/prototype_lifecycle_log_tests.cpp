#include "../tools/prototype/lifecycle_log.hpp"
#include <windows.h>
#include <algorithm>
#include <array>
#include <cstdio>
#include <stdexcept>
#include <string>
#include <string_view>

namespace {
void require(bool okay,const char* message) { if(!okay)throw std::runtime_error(message); }
struct File { HANDLE handle{INVALID_HANDLE_VALUE};~File() { if(handle!=INVALID_HANDLE_VALUE)CloseHandle(handle); } };
HANDLE reader(const wchar_t* path) { return CreateFileW(path,GENERIC_READ,FILE_SHARE_READ|FILE_SHARE_WRITE,nullptr,OPEN_EXISTING,0,nullptr); }
}
int wmain(int argc,wchar_t** argv) {
    if(argc!=2)return 77;
    std::wstring folder(argv[1]);std::replace(folder.begin(),folder.end(),L'/',L'\\');
    constexpr wchar_t root[]=L"Z:\\Projects\\OkuRead\\local-work-data\\";
    if(folder.find(L"..")!=std::wstring::npos || _wcsnicmp(folder.c_str(),root,wcslen(root)))return 77;
    const auto prefix=folder+L"\\lifecycle-log-"+std::to_wstring(GetCurrentProcessId())+L"-"+std::to_wstring(GetTickCount64());
    try {
        // Reproduce the old writer's precise exclusive-open operation without
        // creating a process, desktop, HWND or reading any application state.
        FILE* initial=_wfsopen(L"NUL",L"wb",_SH_DENYNO);require(initial!=nullptr,"The exclusive-open control could not initialize.");
        FILE* exclusive{};const auto old=prefix+L"-exclusive.jsonl";
        require(_wfreopen_s(&exclusive,old.c_str(),L"wb",initial)==0,"The old log writer could not open its generated fixture.");
        File denied{reader(old.c_str())};const auto error=GetLastError();std::fclose(exclusive);
        require(denied.handle==INVALID_HANDLE_VALUE && error==ERROR_SHARING_VIOLATION,"The old writer's negative control did not reproduce the sharing violation.");
        const auto shared=prefix+L"-shared.jsonl";
        {
            okuread::prototype::LifecycleLog log;require(log.open(shared.c_str()),"The shared numeric log did not open.");
            constexpr std::string_view first="{\"event\":\"numeric\",\"value\":1}\n",second="{\"event\":\"numeric\",\"value\":2}\n";
            require(std::fwrite(first.data(),1,first.size(),log.stream())==first.size() && std::fflush(log.stream())==0,"The first generated record was not flushed.");
            File read{reader(shared.c_str())};require(read.handle!=INVALID_HANDLE_VALUE,"A live log reader was denied while the observer writer was open.");
            std::array<char,256> bytes{};DWORD got{};
            require(ReadFile(read.handle,bytes.data(),static_cast<DWORD>(bytes.size()),&got,nullptr) && std::string_view(bytes.data(),got)==first,"The concurrent reader did not receive the first exact record.");
            require(std::fwrite(second.data(),1,second.size(),log.stream())==second.size() && std::fflush(log.stream())==0,"The second generated record was not flushed.");
            require(ReadFile(read.handle,bytes.data(),static_cast<DWORD>(bytes.size()),&got,nullptr) && std::string_view(bytes.data(),got)==second,"A held reader could not observe a subsequent flushed record.");
            File write{CreateFileW(shared.c_str(),GENERIC_WRITE,FILE_SHARE_READ|FILE_SHARE_WRITE,nullptr,OPEN_EXISTING,0,nullptr)};
            require(write.handle==INVALID_HANDLE_VALUE && GetLastError()==ERROR_SHARING_VIOLATION,"Another writer could change the live numeric log.");
        }
        File after{CreateFileW(shared.c_str(),GENERIC_WRITE,FILE_SHARE_READ|FILE_SHARE_WRITE,nullptr,OPEN_EXISTING,0,nullptr)};
        require(after.handle!=INVALID_HANDLE_VALUE,"The numeric log writer retained its file after destruction.");
        std::puts("{\"event\":\"lifecycle_log_file_sharing\",\"passed\":true,\"old_failure_reproduced\":true,\"concurrent_reader\":true,\"append_while_reading\":true,\"other_writer_refused\":true,\"windows_created\":false}");return 0;
    }catch(const std::exception& error) { std::fprintf(stderr,"%s\n",error.what());return 1; }
}
