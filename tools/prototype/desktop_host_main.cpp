// Background GUI test host. Creates a private, never-switched desktop with
// CreateDesktopW, verifies by UOI_IO that it does not receive input, and starts
// oku_read_desktop_driver (or the complete native CTest batch) on it through
// STARTUPINFO.lpDesktop inside a
// kill-on-close job with UI restrictions. It never calls SwitchDesktop, sends
// input, creates windows, or inspects any process other than its own job.
// If any job process owns a window on the host's own (owner's) desktop, the
// job is terminated immediately and the run fails.
#include "isolated_desktop.hpp"
#include <okuread/ocr/install_paths.hpp>
#include <windows.h>
#include <objbase.h>
#include <algorithm>
#include <chrono>
#include <cwchar>
#include <cwctype>
#include <cstdio>
#include <fstream>
#include <filesystem>
#include <string>
#include <thread>
#include <vector>

namespace {
using okuread::prototype::desktop_receives_input;
unsigned inventory_errors{};
std::string narrow(const std::wstring& value) {
    std::string result;for(const auto c:value) { if(c=='"' || c=='\\')result+='\\';result+=c>=32 && c<127?static_cast<char>(c):'?'; }return result;
}
std::wstring object_name(HANDLE object) { wchar_t name[256]{};DWORD needed{};return GetUserObjectInformationW(object,UOI_NAME,name,sizeof(name)-sizeof(wchar_t),&needed)?name:L""; }
std::vector<DWORD> job_processes(HANDLE job) {
    struct { JOBOBJECT_BASIC_PROCESS_ID_LIST header;ULONG_PTR more[255]; } list{};
    if(!QueryInformationJobObject(job,JobObjectBasicProcessIdList,&list,sizeof(list),nullptr)) { ++inventory_errors;std::printf("{\"event\":\"inventory_error\",\"api\":\"job\",\"error\":%lu}\n",GetLastError());return {}; }
    std::vector<DWORD> result;for(DWORD i=0;i<list.header.NumberOfProcessIdsInList;++i)result.push_back(static_cast<DWORD>(list.header.ProcessIdList[i]));return result;
}
// Counts job-owned top-level windows on the calling thread's desktop.
unsigned windows_on_this_desktop(const std::vector<DWORD>& pids) {
    struct { const std::vector<DWORD>* pids;unsigned count,visited; } context{&pids,0,0};
    SetLastError(ERROR_SUCCESS);const bool enumerated=EnumWindows([](HWND window,LPARAM data)->BOOL {
        auto& c=*reinterpret_cast<decltype(context)*>(data);++c.visited;DWORD pid{};GetWindowThreadProcessId(window,&pid);
        for(const auto p:*c.pids)if(p==pid) { ++c.count;break; }return TRUE;
    },reinterpret_cast<LPARAM>(&context))!=FALSE;const auto error=GetLastError();
    // Like EnumDesktopWindows below, this Windows build reports FALSE/ERROR_SUCCESS
    // when the host desktop itself has no top-level windows (e.g. a windowless
    // headless desktop). Any nonzero error or partial enumeration still fails.
    if(!enumerated && (error!=ERROR_SUCCESS || context.visited!=0)) { ++inventory_errors;std::printf("{\"event\":\"inventory_error\",\"api\":\"host_windows\",\"error\":%lu}\n",error); }
    return context.count;
}
unsigned windows_on(HDESK desktop) {
    unsigned count{};SetLastError(ERROR_SUCCESS);const bool enumerated=EnumDesktopWindows(desktop,[](HWND,LPARAM data)->BOOL { ++*reinterpret_cast<unsigned*>(data);return TRUE; },reinterpret_cast<LPARAM>(&count))!=FALSE;const auto error=GetLastError();
    // This Windows build reports FALSE/ERROR_SUCCESS for a newly created or
    // fully emptied desktop. A nonzero error or partial enumeration is not
    // that measured empty case and must invalidate the run.
    if(!enumerated && (error!=ERROR_SUCCESS || count!=0)) { ++inventory_errors;std::printf("{\"event\":\"inventory_error\",\"api\":\"private_windows\",\"error\":%lu}\n",error); }return count;
}
}

int wmain(int argc,wchar_t** argv) {
    SetErrorMode(SEM_FAILCRITICALERRORS|SEM_NOGPFAULTERRORBOX);
    if(argc<4)return 2;
    const std::wstring evidence=argv[1],scenario=argv[3];size_t used{};const auto timeout=std::stoul(argv[2],&used);
    const auto maximum_timeout=scenario==L"methods"?3600000UL:1200000UL;
    if(used!=wcslen(argv[2]) || timeout<1000 || timeout>maximum_timeout)return 2;
    const bool methods=scenario==L"methods";const bool owner_kit=scenario==L"owner-latency-kit";
    const bool file_app=scenario==L"file-app-latency" || scenario==L"file-app-preloaded-latency";
    const bool latency=scenario==L"offline-latency" || scenario==L"offline-latency-high" ||
        scenario==L"offline-latency-loaded" || scenario==L"offline-latency-loaded-high";
    const bool offline_image=latency || scenario==L"offline-image";
    if(!methods && !owner_kit && !file_app && !offline_image)return 2;
    if(offline_image) { if(argc<9 || argc>73)return 2;for(int i=4;i<argc;++i) { const std::wstring value(argv[i]);if(value.empty() || value.back()==L'\\' || value.find_first_of(L"\"\r\n")!=std::wstring::npos)return 2; } }
    else if(file_app){
        if(argc!=7)return 2;
        for(int i=4;i<argc;++i){const std::wstring value(argv[i]);if(value.empty() || value.back()==L'\\' || value.find_first_of(L"\"\r\n")!=std::wstring::npos)return 2;}
    }
    else if((argc!=4 && argc!=5 && argc!=6) || ((argc==5 || argc==6) && !methods))return 2;
    const std::wstring filter=methods && argc>=5?argv[4]:L"";
    unsigned desktop_count=1;
    if(methods && argc==6) {
        size_t count_used{};const auto parsed=std::stoul(argv[5],&count_used);
        if(count_used!=wcslen(argv[5]) || parsed<1 || parsed>8)return 2;
        desktop_count=static_cast<unsigned>(parsed);
    }
    if(filter.find_first_of(L"\"\r\n")!=std::wstring::npos)return 2;
    if(!okuread::installation::is_under_evidence(std::filesystem::path(evidence)))return 2;
    std::ofstream log(evidence+L"\\host.jsonl",std::ios::binary);if(!log)return 2;
    const auto write=[&](const std::string& line) { log<<line<<'\n';log.flush();std::printf("%s\n",line.c_str());std::fflush(stdout); };

    struct PrivateDesktop { std::wstring name; HDESK handle{}; };
    std::vector<PrivateDesktop> desktops;
    const auto close_all_desktops=[&] {
        for(auto& d:desktops)if(d.handle) { CloseDesktop(d.handle);d.handle=nullptr; }
    };
    const auto station=GetProcessWindowStation();const auto station_name=object_name(station);
    const auto host_desktop_name=object_name(GetThreadDesktop(GetCurrentThreadId()));
    bool host_input=false;const bool host_known=desktop_receives_input(GetThreadDesktop(GetCurrentThreadId()),host_input);
    // No DESKTOP_SWITCHDESKTOP: these handles cannot make any private desktop visible.
    const ACCESS_MASK access=DESKTOP_CREATEWINDOW|DESKTOP_CREATEMENU|DESKTOP_ENUMERATE|DESKTOP_READOBJECTS|DESKTOP_WRITEOBJECTS|READ_CONTROL;
    // Descendants of CTest must inherit these desktops, including when they do
    // not supply lpDesktop themselves. No input-desktop handle is passed.
    SECURITY_ATTRIBUTES private_security{sizeof(private_security),nullptr,TRUE};
    for(unsigned i=0;i<desktop_count;++i) {
        GUID guid{};if(FAILED(CoCreateGuid(&guid))) { close_all_desktops();return 3; }
        wchar_t text[64]{};StringFromGUID2(guid,text,64);
        std::wstring suffix;for(const auto c:std::wstring(text))if(iswxdigit(c))suffix+=c;
        const std::wstring name=std::wstring(okuread::prototype::isolated_desktop_prefix)+suffix;
        const auto desktop=CreateDesktopW(name.c_str(),nullptr,nullptr,0,access,&private_security);
        bool private_input=true;const bool private_known=desktop && desktop_receives_input(desktop,private_input);
        USEROBJECTFLAGS private_flags{};DWORD flags_size{};
        const bool private_inheritable=desktop && GetUserObjectInformationW(desktop,UOI_FLAGS,&private_flags,sizeof(private_flags),&flags_size) && private_flags.fInherit;
        const bool isolated=desktop && private_known && !private_input && private_inheritable && object_name(desktop)==name && name!=host_desktop_name;
        write("{\"event\":\"desktop_created\",\"index\":"+std::to_string(i)+",\"total\":"+std::to_string(desktop_count)+
            ",\"station\":\""+narrow(station_name)+"\",\"desktop\":\""+narrow(name)+"\",\"host_desktop\":\""+narrow(host_desktop_name)+
            "\",\"host_receives_input\":"+(host_known?(host_input?"true":"false"):"null")+",\"private_receives_input\":"+(private_known?(private_input?"true":"false"):"null")+
            ",\"private_handle_inheritable\":"+(private_inheritable?"true":"false")+",\"switch_access_requested\":false,\"isolated\":"+(isolated?"true":"false")+"}");
        if(!isolated) { if(desktop)CloseDesktop(desktop);close_all_desktops();write("{\"event\":\"host_result\",\"passed\":false,\"reason\":\"isolation_unproven\"}");return 3; }
        desktops.push_back({name,desktop});
    }

    const auto job=CreateJobObjectW(nullptr,nullptr);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};limits.BasicLimitInformation.LimitFlags=JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE|JOB_OBJECT_LIMIT_DIE_ON_UNHANDLED_EXCEPTION;
    // Documented UI restrictions: no desktop switching/creation, display or
    // system-parameter changes, clipboard, global atoms or logoff.
    JOBOBJECT_BASIC_UI_RESTRICTIONS ui{JOB_OBJECT_UILIMIT_DESKTOP|JOB_OBJECT_UILIMIT_DISPLAYSETTINGS|JOB_OBJECT_UILIMIT_SYSTEMPARAMETERS|JOB_OBJECT_UILIMIT_EXITWINDOWS|
        JOB_OBJECT_UILIMIT_READCLIPBOARD|JOB_OBJECT_UILIMIT_WRITECLIPBOARD|JOB_OBJECT_UILIMIT_GLOBALATOMS};
    if(!job || !SetInformationJobObject(job,JobObjectExtendedLimitInformation,&limits,sizeof(limits)) || !SetInformationJobObject(job,JobObjectBasicUIRestrictions,&ui,sizeof(ui))) {
        close_all_desktops();write("{\"event\":\"host_result\",\"passed\":false,\"reason\":\"job_unavailable\"}");return 3;
    }
    SECURITY_ATTRIBUTES inherit{sizeof(inherit),nullptr,TRUE};HANDLE read_end{},write_end{};
    if(!CreatePipe(&read_end,&write_end,&inherit,0) || !SetHandleInformation(read_end,HANDLE_FLAG_INHERIT,0)) { CloseHandle(job);close_all_desktops();return 3; }
    const auto null_input=CreateFileW(L"NUL",GENERIC_READ,FILE_SHARE_READ|FILE_SHARE_WRITE,&inherit,OPEN_EXISTING,0,nullptr);
    wchar_t self[MAX_PATH]{};GetModuleFileNameW(nullptr,self,MAX_PATH);std::wstring directory(self);directory=directory.substr(0,directory.find_last_of(L"\\/")+1);
    // A "headless" label does not make a native HWND invisible. Launch the
    // *whole* method batch inside this desktop/job, including its descendants.
    // The fixed CTest path comes from the same CMake installation as the build;
    // it is never resolved through an untrusted executable search path.
    const std::wstring driver=methods?OKUREAD_CTEST_EXECUTABLE:(file_app || owner_kit)?OKUREAD_PYTHON_EXECUTABLE:directory+L"oku_read_image_diagnostic.exe";
    std::wstring command=L"\""+driver+L"\" ";
    if(methods) {
        const std::wstring spec_path=evidence+L"\\ctest-resources.json";
        std::ofstream spec(spec_path,std::ios::binary);
        if(!spec) { CloseHandle(read_end);CloseHandle(write_end);if(null_input!=INVALID_HANDLE_VALUE)CloseHandle(null_input);CloseHandle(job);close_all_desktops();return 3; }
        spec<<"{\"version\":{\"major\":1,\"minor\":0},\"local\":[{\"desktops\":[";
        std::wstring desktop_list;
        for(size_t i=0;i<desktops.size();++i) {
            if(i) { spec<<',';desktop_list+=L';'; }
            spec<<"{\"id\":\""<<i<<"\",\"slots\":1}";
            desktop_list+=desktops[i].name;
        }
        spec<<"]}]}";
        spec.close();
        SetEnvironmentVariableW(L"OKUREAD_PRIVATE_DESKTOPS",desktop_list.c_str());
        const unsigned jobs=std::min(8U,std::max(std::max(2U,desktop_count),std::thread::hardware_concurrency()));
        command+=L"--test-dir \""+directory+L".\" -L \"^(headless|offscreen)$\" --parallel "+std::to_wstring(jobs)+
            L" --resource-spec-file \""+spec_path+L"\" --no-tests=error --output-on-failure --output-junit \""+evidence+L"\\ctest-results.xml\"";
        if(!filter.empty())command+=L" -R \""+filter+L"\"";
        write("{\"event\":\"private_method_batch\",\"method_tests\":true,\"parallel_jobs\":"+std::to_string(jobs)+",\"desktops\":"+std::to_string(desktop_count)+",\"filtered\":"+std::string(filter.empty()?"false":"true")+",\"windows_settings_changed\":false}");
    } else if(owner_kit){
        const auto script=(std::filesystem::path(OKUREAD_FILE_BENCH_SCRIPT).parent_path()/L"owner_latency.py").wstring();
        command+=L"-B \""+script+L"\" --through-powershell --build-directory \""+directory+L".\" --evidence-directory \""+evidence+L"\"";
        write("{\"event\":\"private_owner_latency_kit\",\"capture_used\":false,\"generated_capture_only\":true}");
    } else if(file_app){
        command+=L"-B \""+std::wstring(OKUREAD_FILE_BENCH_SCRIPT)+L"\" --directory \""+directory+L".\" --image \""+argv[4]+L"\" --repeats \""+argv[5]+L"\" --expected-native-sha \""+argv[6]+L"\"";
        if(scenario==L"file-app-preloaded-latency")command+=L" --preload";
        write("{\"event\":\"private_file_app_benchmark\",\"capture_used\":false,\"recognized_text_saved\":false}");
    } else {
        command+=scenario==L"offline-latency-high"?L"--latency-high-file":scenario==L"offline-latency-loaded"?L"--latency-loaded-file":
            scenario==L"offline-latency-loaded-high"?L"--latency-loaded-high-file":latency?L"--latency-file":L"--private-render";
        for(int i=4;i<argc;++i)command+=L" \""+std::wstring(argv[i])+L"\"";
        write("{\"event\":\"private_offline_image\",\"capture_used\":false,\"recognized_text_saved\":false}");
    }
    std::wstring target=station_name+L"\\"+desktops[0].name;STARTUPINFOW startup{sizeof(startup)};startup.lpDesktop=target.data();startup.dwFlags=STARTF_USESTDHANDLES;
    startup.hStdInput=null_input;startup.hStdOutput=write_end;startup.hStdError=write_end;PROCESS_INFORMATION process{};
    const bool started=CreateProcessW(driver.c_str(),command.data(),nullptr,nullptr,TRUE,CREATE_SUSPENDED|CREATE_NO_WINDOW,nullptr,evidence.c_str(),&startup,&process)!=FALSE;
    CloseHandle(write_end);if(null_input!=INVALID_HANDLE_VALUE)CloseHandle(null_input);
    if(!started || !AssignProcessToJobObject(job,process.hProcess)) {
        if(started) { TerminateProcess(process.hProcess,9);CloseHandle(process.hThread);CloseHandle(process.hProcess); }
        CloseHandle(job);close_all_desktops();write("{\"event\":\"host_result\",\"passed\":false,\"reason\":\"driver_not_started\"}");return 3;
    }
    ResumeThread(process.hThread);CloseHandle(process.hThread);
    std::ofstream driver_log(evidence+L"\\driver.jsonl",std::ios::binary);
    std::thread reader([&] { char buffer[4096];DWORD got{};while(ReadFile(read_end,buffer,sizeof(buffer),&got,nullptr) && got) { driver_log.write(buffer,got);driver_log.flush();fwrite(buffer,1,got,stdout);fflush(stdout); } });

    const auto begin=GetTickCount64();unsigned leaks{},peak_private{},peak_processes{};bool timed_out=false,leak_stopped=false;
    for(;;) {
        const auto pids=job_processes(job);peak_processes=std::max<unsigned>(peak_processes,static_cast<unsigned>(pids.size()));
        bool input_violation=false;unsigned current_private=0;
        for(const auto& d:desktops) {
            bool receives=true;
            if(!desktop_receives_input(d.handle,receives) || receives) { input_violation=true;break; }
            current_private+=windows_on(d.handle);
        }
        if(input_violation) { leak_stopped=true;TerminateJobObject(job,86);write("{\"event\":\"private_desktop_became_input_or_unknown\"}");break; }
        // Safety interlock: nothing from this job may own a window here.
        const auto leaked=windows_on_this_desktop(pids);peak_private=std::max(peak_private,current_private);
        if(inventory_errors) { leak_stopped=true;TerminateJobObject(job,86);write("{\"event\":\"isolation_inventory_failed\"}");break; }
        if(leaked) { leaks+=leaked;leak_stopped=true;TerminateJobObject(job,86);write("{\"event\":\"host_desktop_leak\",\"windows\":"+std::to_string(leaked)+"}");break; }
        if(WaitForSingleObject(process.hProcess,100)==WAIT_OBJECT_0)break;
        if(GetTickCount64()-begin>timeout) { timed_out=true;TerminateJobObject(job,124);write("{\"event\":\"host_watchdog_timeout\",\"timeout_ms\":"+std::to_string(timeout)+"}");break; }
    }
    WaitForSingleObject(process.hProcess,5000);DWORD driver_code=1;GetExitCodeProcess(process.hProcess,&driver_code);CloseHandle(process.hProcess);
    const auto natural_cleanup=GetTickCount64()+500;while(!job_processes(job).empty() && GetTickCount64()<natural_cleanup)Sleep(20);
    const auto residual=job_processes(job);
    for(const auto pid:residual) {
        const auto child=OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION,FALSE,pid);BOOL belongs{};wchar_t path[32768]{};DWORD length=32768;
        if(child) { if(IsProcessInJob(child,job,&belongs) && belongs && QueryFullProcessImageNameW(child,0,path,&length))write("{\"event\":\"job_cleanup_process\",\"pid\":"+std::to_string(pid)+",\"path\":\""+narrow(path)+"\"}");CloseHandle(child); }
    }
    if(!residual.empty())TerminateJobObject(job,125);
    const auto cleanup_deadline=GetTickCount64()+5000;while(!job_processes(job).empty() && GetTickCount64()<cleanup_deadline)Sleep(20);
    const auto after_cleanup=job_processes(job);
    reader.join();CloseHandle(read_end);
    unsigned remaining_windows=0;
    for(const auto& d:desktops)remaining_windows+=windows_on(d.handle);
    CloseHandle(job);
    unsigned closed_count=0,destroyed_count=0;
    for(auto& d:desktops) {
        if(CloseDesktop(d.handle)!=FALSE)++closed_count;
        d.handle=nullptr;
        const auto reopened=OpenDesktopW(d.name.c_str(),0,FALSE,DESKTOP_READOBJECTS);
        if(reopened==nullptr)++destroyed_count;
        else CloseDesktop(reopened);
    }
    const bool closed=closed_count==desktops.size();
    const bool destroyed=destroyed_count==desktops.size();
    const bool passed=driver_code==0 && !timed_out && !leaks && !leak_stopped && inventory_errors==0 && after_cleanup.empty() && remaining_windows==0 && closed && destroyed;
    write("{\"event\":\"host_result\",\"passed\":"+std::string(passed?"true":"false")+",\"method_tests\":"+(methods?"true":"false")+",\"desktops\":"+std::to_string(desktops.size())+
        ",\"driver_exit\":"+std::to_string(driver_code)+",\"timed_out\":"+(timed_out?"true":"false")+",\"host_desktop_leaks\":"+std::to_string(leaks)+
        ",\"leak_stopped\":"+(leak_stopped?"true":"false")+",\"cleanup_processes_before\":"+std::to_string(residual.size())+",\"residual_processes\":"+std::to_string(after_cleanup.size())+",\"peak_job_processes\":"+std::to_string(peak_processes)+",\"peak_private_windows\":"+std::to_string(peak_private)+
        ",\"private_windows_after_exit\":"+std::to_string(remaining_windows)+",\"desktop_closed\":"+(closed?"true":"false")+",\"desktop_destroyed\":"+(destroyed?"true":"false")+",\"elapsed_ms\":"+std::to_string(GetTickCount64()-begin)+"}");
    return passed?0:1;
}
