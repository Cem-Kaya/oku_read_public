#pragma once
#include <windows.h>
#include <tlhelp32.h>
#include <filesystem>
#include <vector>
#include <string>
#include <functional>
#include <stdexcept>
#include <algorithm>
namespace okuread::setup::closing {
inline constexpr char failure[]="OkuRead is still running and could not be closed. Close OkuRead from the notification area and run setup again.";
inline constexpr DWORD graceful_ms=20000, termination_ms=5000;
struct Handle {
    HANDLE h{};
    explicit Handle(HANDLE v=nullptr):h(v){}
    ~Handle(){if(h && h!=INVALID_HANDLE_VALUE)CloseHandle(h);}
    Handle(Handle&& v) noexcept:h(v.h){v.h=nullptr;}
    Handle(const Handle&)=delete;
    Handle& operator=(Handle&& v) noexcept {if(this!=&v){if(h && h!=INVALID_HANDLE_VALUE)CloseHandle(h);h=v.h;v.h=nullptr;}return *this;}
};
inline std::wstring canonical_path(const std::filesystem::path& path){
    Handle file(CreateFileW(path.c_str(),0,FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,nullptr,OPEN_EXISTING,FILE_FLAG_BACKUP_SEMANTICS,nullptr));
    if(file.h==INVALID_HANDLE_VALUE)throw std::runtime_error(failure);
    std::wstring result(32768,L'\0');const auto n=GetFinalPathNameByHandleW(file.h,result.data(),static_cast<DWORD>(result.size()),FILE_NAME_NORMALIZED|VOLUME_NAME_DOS);
    if(!n || n>=result.size())throw std::runtime_error(failure);result.resize(n);
    while(result.size()>4 && result.back()==L'\\')result.pop_back();return result;
}
inline bool selected(const std::wstring& folder,const std::wstring& image,const std::vector<BYTE>& user,const std::vector<BYTE>& owner){
    return user==owner && !user.empty() && image.size()>folder.size() && image[folder.size()]==L'\\' && CompareStringOrdinal(folder.data(),static_cast<int>(folder.size()),image.data(),static_cast<int>(folder.size()),TRUE)==CSTR_EQUAL;
}
inline std::vector<BYTE> sid_from_token(HANDLE token){
    DWORD bytes{};GetTokenInformation(token,TokenUser,nullptr,0,&bytes);std::vector<BYTE> buffer(bytes);
    if(!bytes || !GetTokenInformation(token,TokenUser,buffer.data(),bytes,&bytes))throw std::runtime_error(failure);
    const auto value=reinterpret_cast<TOKEN_USER*>(buffer.data())->User.Sid;std::vector<BYTE> result(GetLengthSid(value));
    if(!CopySid(static_cast<DWORD>(result.size()),result.data(),value))throw std::runtime_error(failure);return result;
}
inline std::vector<BYTE> sid(HANDLE process){
    HANDLE raw{};if(!OpenProcessToken(process,TOKEN_QUERY,&raw))throw std::runtime_error(failure);Handle token(raw);return sid_from_token(token.h);
}
struct Process {DWORD pid;Handle handle;};
inline std::vector<Process> processes(const std::wstring& folder,const std::vector<BYTE>& user){
    Handle snapshot(CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS,0));if(snapshot.h==INVALID_HANDLE_VALUE)throw std::runtime_error(failure);
    PROCESSENTRY32W entry{};entry.dwSize=sizeof(entry);std::vector<Process> result;
    for(BOOL more=Process32FirstW(snapshot.h,&entry);more;more=Process32NextW(snapshot.h,&entry)){
        Handle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION|SYNCHRONIZE,FALSE,entry.th32ProcessID));if(!process.h)continue;
        std::wstring image(32768,L'\0');DWORD size=static_cast<DWORD>(image.size());
        if(!QueryFullProcessImageNameW(process.h,0,image.data(),&size))continue;image.resize(size);
        // Canonicalize both sides through filesystem handles: long/short names,
        // case, junctions and extended path prefixes cannot widen the scope.
        try{if(selected(folder,canonical_path(image),user,sid(process.h)))result.push_back({entry.th32ProcessID,std::move(process)});}catch(const std::exception&){
            // An image under the textual target that cannot be verified fails closed.
            if(image.size()>folder.size()-4 && _wcsnicmp(image.c_str(),folder.c_str()+4,folder.size()-4)==0)throw;
        }
    }return result;
}
struct WindowContext {const std::vector<Process>* processes;};
inline BOOL CALLBACK close_window(HWND window,LPARAM data){
    const auto& list=*reinterpret_cast<WindowContext*>(data)->processes;DWORD pid{};GetWindowThreadProcessId(window,&pid);
    if(std::none_of(list.begin(),list.end(),[&](const Process& p){return p.pid==pid && WaitForSingleObject(p.handle.h,0)==WAIT_TIMEOUT;}))return TRUE;
    if(GetPropW(window,L"OkuRead.App.Native")){
        // 0.2.1-0.2.12 support Quit (1008); WM_CLOSE only clears the overlay.
        PostMessageW(window,WM_COMMAND,1008,0);
    }return TRUE;
}
inline BOOL CALLBACK close_desktop(LPWSTR name,LPARAM data){
    auto desktop=OpenDesktopW(name,0,FALSE,DESKTOP_READOBJECTS|DESKTOP_WRITEOBJECTS);
    if(desktop){EnumDesktopWindows(desktop,close_window,data);CloseDesktop(desktop);}return TRUE;
}
// Shared state machine; Backend is injectable for offline tests.
template<class Backend> bool drain(Backend& b,DWORD grace=graceful_ms){
    const bool running=b.scan();if(!running)return false;
    b.request();const auto start=b.now();
    while(b.scan() && b.now()-start<grace){b.request();b.pause();}
    if(b.scan()){
        b.terminate();const auto killed=b.now();
        while(b.scan() && b.now()-killed<termination_ms)b.pause();
        if(b.scan())throw std::runtime_error(failure);
    }return true;
}
inline bool close(const std::filesystem::path& directory,const std::vector<BYTE>& user,const std::function<void()>& pump={}){
    if(!std::filesystem::exists(directory))return false;
    struct Backend{
        std::wstring folder;const std::vector<BYTE>& user;const std::function<void()>& pump;std::vector<Process> list;
        bool scan(){list=processes(folder,user);return !list.empty();}
        ULONGLONG now(){return GetTickCount64();}
        void pause(){if(pump)pump();Sleep(50);}
        void request(){WindowContext c{&list};EnumDesktopsW(GetProcessWindowStation(),close_desktop,reinterpret_cast<LPARAM>(&c));}
        void terminate(){
            // Non-root children first; retain original handles to defeat PID reuse.
            std::stable_sort(list.begin(),list.end(),[](const Process& a,const Process& b){
                const auto root=[](const Process& p){std::wstring s(32768,L'\0');DWORD n=static_cast<DWORD>(s.size());return QueryFullProcessImageNameW(p.handle.h,0,s.data(),&n) && std::filesystem::path(s.substr(0,n)).filename()==L"oku_read.exe";};return !root(a) && root(b);
            });
            for(auto& p:list){
                if(WaitForSingleObject(p.handle.h,0)!=WAIT_TIMEOUT)continue;
                Handle kill(OpenProcess(PROCESS_TERMINATE|PROCESS_QUERY_LIMITED_INFORMATION|SYNCHRONIZE,FALSE,p.pid));
                // Original live handle prevents PID reuse; verify identity again before termination.
                if(WaitForSingleObject(p.handle.h,0)!=WAIT_TIMEOUT)continue;
                if(!kill.h || sid(kill.h)!=user || !TerminateProcess(kill.h,ERROR_INSTALL_FAILURE) || WaitForSingleObject(kill.h,termination_ms)!=WAIT_OBJECT_0)throw std::runtime_error(failure);
            }
        }
    } backend{canonical_path(directory),user,pump,{}};
    return drain(backend);
}
inline bool launch(bool full,int option,bool was_running,bool success,bool uninstall){
    return success && !uninstall && option!=0 && (option==1 || full || was_running);
}
}
