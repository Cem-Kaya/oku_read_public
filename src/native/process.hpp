#pragma once
#include <windows.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <span>
#include <source_location>
#include <stdexcept>
#include <string>
#include <vector>
#include <condition_variable>
#include <mutex>
#include <thread>

namespace okuread::native_app {
struct Handle {
    HANDLE value{};
    Handle()=default;explicit Handle(HANDLE h):value(h) {}
    ~Handle(){reset();}
    Handle(const Handle&)=delete;Handle& operator=(const Handle&)=delete;
    Handle(Handle&& other) noexcept:value(other.release()) {}
    Handle& operator=(Handle&& other) noexcept {if(this!=&other)reset(other.release());return *this;}
    HANDLE release() noexcept {const auto h=value;value=nullptr;return h;}
    void reset(HANDLE h=nullptr) noexcept {if(value && value!=INVALID_HANDLE_VALUE)CloseHandle(value);value=h;}
    explicit operator bool() const noexcept {return value && value!=INVALID_HANDLE_VALUE;}
};
struct Failure:std::runtime_error{unsigned line;Failure(const char* reason,unsigned where):std::runtime_error(reason),line(where){}};
inline void require(bool value,const char* reason,std::source_location where=std::source_location::current()){if(!value)throw Failure(reason,where.line());}
inline std::filesystem::path module_directory(){
    std::wstring path(32768,L'\0');const auto n=GetModuleFileNameW(nullptr,path.data(),static_cast<DWORD>(path.size()));
    require(n && n<path.size(),"Application path unavailable.");path.resize(n);return std::filesystem::path(path).parent_path();
}
// Only explicitly inherited anonymous-pipe handles cross this boundary. A job
// pins child lifetime; destruction never targets an unrelated/reused PID.
class Process {
    Handle process_,job_,input_,output_;
    DWORD pid_{};
    std::mutex output_mutex_;std::condition_variable output_changed_;
    std::vector<std::byte> received_;bool output_closed_{},output_stopping_{};
    std::thread output_reader_;
    void receive() noexcept {
        std::array<std::byte,65536> chunk{};
        for(;;){
            {std::unique_lock lock(output_mutex_);output_changed_.wait(lock,[&]{return output_stopping_ || received_.empty();});if(output_stopping_)break;}
            DWORD count{};const bool ok=ReadFile(output_.value,chunk.data(),static_cast<DWORD>(chunk.size()),&count,nullptr)!=FALSE;
            std::lock_guard lock(output_mutex_);
            if(!ok || !count || output_stopping_){output_closed_=true;output_changed_.notify_all();return;}
            try{received_.assign(chunk.begin(),chunk.begin()+count);}catch(...){output_closed_=true;output_changed_.notify_all();return;}
            output_changed_.notify_all();
        }
        {std::lock_guard lock(output_mutex_);output_closed_=true;}output_changed_.notify_all();
    }
public:
    Process(const std::filesystem::path& path,const std::wstring& args){
        SECURITY_ATTRIBUTES sa{sizeof(sa),nullptr,TRUE};HANDLE r{},w{};
        require(CreatePipe(&r,&w,&sa,65536)!=FALSE,"Child input pipe failed.");Handle child_input(r);input_.reset(w);
        require(SetHandleInformation(input_.value,HANDLE_FLAG_INHERIT,0)!=FALSE,"Child input isolation failed.");
        require(CreatePipe(&r,&w,&sa,65536)!=FALSE,"Child output pipe failed.");output_.reset(r);Handle child_output(w);
        require(SetHandleInformation(output_.value,HANDLE_FLAG_INHERIT,0)!=FALSE,"Child output isolation failed.");
        Handle errors(CreateFileW(L"NUL",GENERIC_WRITE,FILE_SHARE_READ|FILE_SHARE_WRITE,&sa,OPEN_EXISTING,0,nullptr));
        job_.reset(CreateJobObjectW(nullptr,nullptr));require(errors && job_,"Child isolation failed.");
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};limits.BasicLimitInformation.LimitFlags=JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        require(SetInformationJobObject(job_.value,JobObjectExtendedLimitInformation,&limits,sizeof(limits))!=FALSE,"Child job policy failed.");
        SIZE_T bytes{};InitializeProcThreadAttributeList(nullptr,1,0,&bytes);std::vector<std::byte> storage(bytes);
        auto* attributes=reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
        require(InitializeProcThreadAttributeList(attributes,1,0,&bytes)!=FALSE,"Child handle list failed.");
        struct AttributeGuard{LPPROC_THREAD_ATTRIBUTE_LIST value;~AttributeGuard(){DeleteProcThreadAttributeList(value);}} guard{attributes};
        const std::array<HANDLE,3> handles{child_input.value,child_output.value,errors.value};
        require(UpdateProcThreadAttribute(attributes,0,PROC_THREAD_ATTRIBUTE_HANDLE_LIST,const_cast<HANDLE*>(handles.data()),sizeof(handles),nullptr,nullptr)!=FALSE,"Child handle isolation failed.");
        STARTUPINFOEXW startup{};startup.StartupInfo.cb=sizeof(startup);startup.lpAttributeList=attributes;
        startup.StartupInfo.dwFlags=STARTF_USESTDHANDLES;
        startup.StartupInfo.hStdInput=child_input.value;startup.StartupInfo.hStdOutput=child_output.value;startup.StartupInfo.hStdError=errors.value;
        auto command=L"\""+path.wstring()+L"\" "+args;PROCESS_INFORMATION child{};
        require(CreateProcessW(path.c_str(),command.data(),nullptr,nullptr,TRUE,CREATE_SUSPENDED|CREATE_NO_WINDOW|EXTENDED_STARTUPINFO_PRESENT,
            nullptr,path.parent_path().c_str(),&startup.StartupInfo,&child)!=FALSE,"Child could not start.");
        process_.reset(child.hProcess);Handle thread(child.hThread);pid_=child.dwProcessId;
        if(!AssignProcessToJobObject(job_.value,process_.value) || ResumeThread(thread.value)==static_cast<DWORD>(-1)){
            TerminateProcess(process_.value,2);WaitForSingleObject(process_.value,1000);throw std::runtime_error("Child containment failed.");
        }
        output_reader_=std::thread([this]{receive();});
    }
    ~Process(){stop();}
    Process(const Process&)=delete;Process& operator=(const Process&)=delete;
    DWORD pid() const noexcept{return pid_;}
    bool running() const noexcept{return process_ && WaitForSingleObject(process_.value,0)==WAIT_TIMEOUT;}
    DWORD exit_code() const noexcept{DWORD code=2;if(process_)GetExitCodeProcess(process_.value,&code);return code;}
    void close_input() noexcept{input_.reset();}
    void write(std::span<const std::byte> bytes){
        while(!bytes.empty()){DWORD done{};require(WriteFile(input_.value,bytes.data(),static_cast<DWORD>(std::min<std::size_t>(bytes.size(),65536)),&done,nullptr) && done,"Child write failed.");bytes=bytes.subspan(done);}
    }
    bool read_some(std::vector<std::byte>& bytes,std::size_t bound){
        std::lock_guard lock(output_mutex_);
        if(received_.empty())return !output_closed_;
        require(bytes.size()<=bound && received_.size()<=bound-bytes.size(),"Child output exceeds its bound.");
        bytes.insert(bytes.end(),received_.begin(),received_.end());received_.clear();output_changed_.notify_all();return true;
    }
    void wait_output(DWORD ms){std::unique_lock lock(output_mutex_);output_changed_.wait_for(lock,std::chrono::milliseconds(ms),[&]{return output_closed_ || !received_.empty();});}
    bool wait(DWORD ms) const noexcept{return !process_ || WaitForSingleObject(process_.value,ms)==WAIT_OBJECT_0;}
    void stop() noexcept{
        close_input();if(job_)TerminateJobObject(job_.value,2);if(running())WaitForSingleObject(process_.value,1000);
        {std::lock_guard lock(output_mutex_);output_stopping_=true;}output_changed_.notify_all();
        if(output_reader_.joinable()){
            // A cancellation issued in the gap before ReadFile is not queued
            // for that later call. Repeat until the stopped reader has exited.
            while(WaitForSingleObject(output_reader_.native_handle(),1)==WAIT_TIMEOUT)CancelSynchronousIo(output_reader_.native_handle());
            output_reader_.join();
        }
        process_.reset();output_.reset();job_.reset();
    }
};
} // namespace okuread::native_app
