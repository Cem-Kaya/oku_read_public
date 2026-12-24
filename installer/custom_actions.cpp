#include "setup_download.hpp"
#include "overlapped_io.hpp"
#include "setup_protocol.hpp"
#include "startup_registration.hpp"
#include "close_processes.hpp"
#include <msi.h>
#include <msiquery.h>
#include <sddl.h>
#include <userenv.h>
#include <chrono>
#include <cwchar>

namespace {
using namespace okuread;
using namespace okuread::setup;
struct MsiRecord {
    MSIHANDLE value{};
    explicit MsiRecord(UINT fields):value(MsiCreateRecord(fields)){require(value!=0,"MSI status is unavailable.");}
    ~MsiRecord(){MsiCloseHandle(value);}
};
std::wstring property(MSIHANDLE session,const wchar_t* name) {
    DWORD count{};wchar_t empty{};const auto status=MsiGetPropertyW(session,name,&empty,&count);
    require(status==ERROR_MORE_DATA || status==ERROR_SUCCESS,"An installer property is unavailable.");
    require(count<32768,"An installer property exceeds its bound.");std::wstring result(count+1,L'\0');++count;
    require(MsiGetPropertyW(session,name,result.data(),&count)==ERROR_SUCCESS,"An installer property is unavailable.");result.resize(count);return result;
}
void set_property(MSIHANDLE session,const wchar_t* name,const std::wstring& value) {
    require(MsiSetPropertyW(session,name,value.c_str())==ERROR_SUCCESS,"An installer transaction could not be scheduled.");
}
bool message(MSIHANDLE session,INSTALLMESSAGE type,MSIHANDLE record) {
    const auto result=MsiProcessMessage(session,type,record);
    if(result==IDCANCEL || result==IDABORT)return false;
    require(result!=-1,"The installer status channel failed.");return true;
}
bool pump(MSIHANDLE session) {
    MsiRecord record(3);MsiRecordSetInteger(record.value,1,2);MsiRecordSetInteger(record.value,2,0);MsiRecordSetInteger(record.value,3,0);
    return message(session,INSTALLMESSAGE_PROGRESS,record.value);
}
void status(MSIHANDLE session,const std::wstring& value) {
    MsiRecord record(1);MsiRecordSetStringW(record.value,0,L"[1]");MsiRecordSetStringW(record.value,1,value.c_str());
    if(!message(session,INSTALLMESSAGE_ACTIONDATA,record.value))throw Cancelled{};
}
void error(MSIHANDLE session,const std::string& text) {
    MsiRecord record(1);MsiRecordSetStringW(record.value,0,L"OkuRead setup: [1]");
    const std::wstring value(text.begin(),text.end());MsiRecordSetStringW(record.value,1,value.c_str());
    // MSI owns its final error UI. Custom errors must not wait for an
    // invisible acknowledgement during quiet/basic installation.
    MsiProcessMessage(session,INSTALLMESSAGE_INFO,record.value);
}
void launch_check(bool ok,const char* stage) {
    if(!ok){const auto code=GetLastError();throw std::runtime_error(std::string("launch stage=")+stage+" win32="+std::to_string(code));}
}
Handle user_token() {
    HANDLE raw{};
    if(!OpenThreadToken(GetCurrentThread(),TOKEN_QUERY|TOKEN_DUPLICATE|TOKEN_ASSIGN_PRIMARY,TRUE,&raw)){
        launch_check(GetLastError()==ERROR_NO_TOKEN,"thread-token");
        launch_check(OpenProcessToken(GetCurrentProcess(),TOKEN_QUERY|TOKEN_DUPLICATE|TOKEN_ASSIGN_PRIMARY,&raw)!=FALSE,"user-process-token");
    }
    return Handle(raw);
}
std::wstring token_sid(HANDLE token) {
    DWORD bytes{};GetTokenInformation(token,TokenUser,nullptr,0,&bytes);launch_check(bytes && bytes<65536,"token-user-size");
    std::vector<std::byte> buffer(bytes);launch_check(GetTokenInformation(token,TokenUser,buffer.data(),bytes,&bytes)!=FALSE,"token-user");
    LPWSTR value{};launch_check(ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER*>(buffer.data())->User.Sid,&value)!=FALSE,"token-user-sid");
    std::wstring result(value);LocalFree(value);return result;
}
DWORD token_session(HANDLE token) {
    DWORD value{},bytes{};launch_check(GetTokenInformation(token,TokenSessionId,&value,sizeof(value),&bytes)!=FALSE,"token-session");return value;
}
fs::path assets_root(HANDLE token) {
    PWSTR value{};require(SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData,KF_FLAG_DEFAULT,token,&value)),"The installing user's data folder is unavailable.");
    fs::path result=fs::path(value)/L"OkuRead/assets";CoTaskMemFree(value);ordinary_ancestors(result);return result;
}
struct Context {
    std::string id;fs::path root,application;std::wstring sid;bool interactive{},prepare_gpu{},extra_models{true},save_extra_models{},keep_plans{},cuda_assets{};
};
Context context(MSIHANDLE session) {
    const auto value=property(session,L"CustomActionData");std::vector<std::wstring> fields;size_t offset{};
    for(size_t i=0;i<=value.size();++i)if(i==value.size() || value[i]==L'\n'){fields.push_back(value.substr(offset,i-offset));offset=i+1;}
    require(fields.size()==10 && (fields[9]==L"0" || fields[9]==L"1") && (fields[8]==L"0" || fields[8]==L"1") && (fields[7]==L"0" || fields[7]==L"1") && (fields[6]==L"0" || fields[6]==L"1") && (fields[4]==L"0" || fields[4]==L"1") && (fields[5]==L"0" || fields[5]==L"1"),"Invalid installer transaction data.");
    require(fields[0].size()==32 && fields[0].find_first_not_of(L"0123456789abcdef")==std::wstring::npos,"Invalid installer transaction identity.");
    std::string id;for(const auto c:fields[0])id.push_back(static_cast<char>(c));
    Context c{std::move(id),fields[1],fields[2],fields[3],fields[4]==L"1",fields[5]==L"1",fields[6]==L"1",fields[7]==L"1",fields[8]==L"1",fields[9]==L"1"};
    require(installation::generation_id(c.id),"Invalid installer transaction identity.");
    auto token=user_token();require(token_sid(token.get())==c.sid && assets_root(token.get())==c.root,"Setup will not use a different user's folders.");
    ordinary_ancestors(c.application);require(c.application.is_absolute(),"Invalid installation folder.");return c;
}
struct Security {
    PSECURITY_DESCRIPTOR descriptor{};SECURITY_ATTRIBUTES attributes{sizeof(SECURITY_ATTRIBUTES),nullptr,FALSE};
    explicit Security(const std::wstring& sid) {
        const auto value=L"D:P(A;;GA;;;SY)(A;;GA;;;"+sid+L")";
        require(ConvertStringSecurityDescriptorToSecurityDescriptorW(value.c_str(),SDDL_REVISION_1,&descriptor,nullptr)!=FALSE,"Private setup communication could not be secured.");attributes.lpSecurityDescriptor=descriptor;
    }
    ~Security(){if(descriptor)LocalFree(descriptor);}
};
std::wstring quote(const std::wstring& value) {
    require(value.find_first_of(L"\"\r\n") == std::wstring::npos,"Invalid helper argument.");
    std::wstring result=L"\""+value;
    // CommandLineToArgvW doubles trailing backslashes inside quotes.
    for(size_t i=value.size();i && value[i-1]==L'\\';--i)result+=L'\\';return result+L'\"';
}
bool cuda_driver_present() {
#ifdef OKUREAD_HAS_DIRECTML_WORKER
    wchar_t system[MAX_PATH]{};
    const auto size=GetSystemDirectoryW(system,MAX_PATH);
    require(size && size<MAX_PATH,"The system directory could not be located.");
    return fs::is_regular_file(fs::path(system)/prototype::accelerator::tensor.system_driver);
#else
    return true;
#endif
}
bool run_helper(MSIHANDLE session,const Context& c,const wchar_t* mode,const Cancel& cancel) {
    auto token=user_token();const auto suffix=new_id();const std::wstring wide(suffix.begin(),suffix.end());
    const auto pipe_name=L"\\\\.\\pipe\\OkuReadSetup-"+wide,event_name=L"Global\\OkuReadSetup-"+wide;
    Security security(c.sid);
    Handle stopped(CreateEventW(&security.attributes,TRUE,FALSE,event_name.c_str()));require(stopped.valid() && GetLastError()!=ERROR_ALREADY_EXISTS,"The cancellation channel could not be created.");
    Handle pipe(CreateNamedPipeW(pipe_name.c_str(),PIPE_ACCESS_INBOUND|FILE_FLAG_OVERLAPPED|FILE_FLAG_FIRST_PIPE_INSTANCE,PIPE_TYPE_MESSAGE|PIPE_READMODE_MESSAGE|PIPE_WAIT|PIPE_REJECT_REMOTE_CLIENTS,1,4096,4096,0,&security.attributes));
    require(pipe.valid(),"The setup progress channel could not be created.");
    Handle io_event(CreateEventW(nullptr,TRUE,FALSE,nullptr));require(io_event.valid(),"The setup completion channel could not be created.");
    OVERLAPPED connected{};connected.hEvent=io_event.get();
    const auto connect=ConnectNamedPipe(pipe.get(),&connected);const auto connect_error=GetLastError();
    PendingPipeIo connecting(pipe.get(),connected,!connect && connect_error==ERROR_IO_PENDING);
    require(connect || connect_error==ERROR_IO_PENDING || connect_error==ERROR_PIPE_CONNECTED,"The setup progress channel failed.");
    Handle job(CreateJobObjectW(nullptr,nullptr));require(job.valid(),"Setup supervision is unavailable.");
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};limits.BasicLimitInformation.LimitFlags=JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    require(SetInformationJobObject(job.get(),JobObjectExtendedLimitInformation,&limits,sizeof(limits))!=FALSE,"Setup supervision could not be configured.");
    const auto executable=c.application/L"oku_read_setup_gpu.exe";
    const auto generation=c.root/L"generations"/c.id;
    const std::wstring generation_id(c.id.begin(),c.id.end());
    auto command=quote(executable.native())+L" "+mode+L" "+quote(generation.native())+L" "+quote(pipe_name)+L" "+quote(event_name)+L" "+generation_id;
    STARTUPINFOW startup{};startup.cb=sizeof(startup);PROCESS_INFORMATION process{};
    Handle process_token_raw;HANDLE process_raw{};require(OpenProcessToken(GetCurrentProcess(),TOKEN_QUERY,&process_raw)!=FALSE,"The setup process identity is unavailable.");process_token_raw=Handle(process_raw);
    const auto current_sid=token_sid(process_token_raw.get());DWORD current_session{};require(ProcessIdToSessionId(GetCurrentProcessId(),&current_session)!=FALSE,"The setup session is unavailable.");
    bool launched=false;
    if(current_sid==c.sid && current_session==token_session(token.get())) {
        launched=CreateProcessW(executable.c_str(),command.data(),nullptr,nullptr,FALSE,CREATE_SUSPENDED|CREATE_NO_WINDOW,nullptr,c.application.c_str(),&startup,&process)!=FALSE;
    } else {
        HANDLE primary_raw{};require(DuplicateTokenEx(token.get(),TOKEN_ALL_ACCESS,nullptr,SecurityImpersonation,TokenPrimary,&primary_raw)!=FALSE,"The installing user's process token could not be created.");Handle primary(primary_raw);
        LPVOID environment{};require(CreateEnvironmentBlock(&environment,primary.get(),FALSE)!=FALSE,"The installing user's environment is unavailable.");
        launched=CreateProcessAsUserW(primary.get(),executable.c_str(),command.data(),nullptr,nullptr,FALSE,CREATE_SUSPENDED|CREATE_NO_WINDOW|CREATE_UNICODE_ENVIRONMENT,environment,c.application.c_str(),&startup,&process)!=FALSE;DestroyEnvironmentBlock(environment);
    }
    require(launched,"The GPU setup helper could not start in your user session. No models were activated.");
    Handle child(process.hProcess),thread(process.hThread);
    struct EndChild {HANDLE process;bool assigned{};~EndChild(){if(!assigned)TerminateProcess(process,ERROR_INSTALL_FAILURE);}} end{child.get(),false};
    HANDLE child_raw{};require(OpenProcessToken(child.get(),TOKEN_QUERY,&child_raw)!=FALSE,"The GPU setup helper identity could not be verified.");Handle child_token(child_raw);
    require(token_sid(child_token.get())==c.sid && token_session(child_token.get())==token_session(token.get()),"The GPU setup helper started as a different user or session.");
    require(AssignProcessToJobObject(job.get(),child.get())!=FALSE,"The GPU setup helper could not be supervised.");end.assigned=true;
    require(ResumeThread(thread.get())!=static_cast<DWORD>(-1),"The GPU setup helper could not resume.");
    const auto started=std::chrono::steady_clock::now();bool cancelling=false,ready=false;
    auto cancelled_at=started;
    const auto check_wait=[&] {
        if(!cancelling && ((cancel && cancel()) || !pump(session))){cancelling=true;cancelled_at=std::chrono::steady_clock::now();SetEvent(stopped.get());}
        if(cancelling && std::chrono::steady_clock::now()-cancelled_at>std::chrono::seconds(10)){TerminateJobObject(job.get(),ERROR_INSTALL_USEREXIT);throw Cancelled{};}
        require(std::chrono::steady_clock::now()-started<std::chrono::minutes(30),"GPU setup exceeded its watchdog. No models were activated.");
    };
    if(!connect && connect_error==ERROR_IO_PENDING){
        while(WaitForSingleObject(io_event.get(),50)==WAIT_TIMEOUT) {
            check_wait();
            const auto child_state=WaitForSingleObject(child.get(),0);
            if(child_state==WAIT_TIMEOUT)continue;
            // A short probe can connect, send and exit between our two waits.
            if(WaitForSingleObject(io_event.get(),0)==WAIT_OBJECT_0)break;
            if(cancelling)throw Cancelled{};
#ifdef OKUREAD_HAS_DIRECTML_WORKER
            DWORD code{};
            if(child_state==WAIT_OBJECT_0 && GetExitCodeProcess(child.get(),&code) &&
               (std::wcscmp(mode,L"compatibility")==0 || std::wcscmp(mode,L"probe")==0) &&
               (code==prototype::worker_exit_dll_not_found || code==prototype::worker_exit_entry_point_not_found))
                return false;
#endif
            throw Error("GPU setup could not connect. Check your NVIDIA driver and retry.");
        }
        DWORD transferred{};const auto result=GetOverlappedResult(pipe.get(),&connected,&transferred,FALSE);connecting.completed();
        require(result!=FALSE,"The GPU setup progress connection failed.");
    }
    ULONG client_pid{};
    require(GetNamedPipeClientProcessId(pipe.get(),&client_pid)!=FALSE && client_pid==process.dwProcessId,"The setup progress channel belongs to a different process.");
    for(;;){
        ResetEvent(io_event.get());OVERLAPPED operation{};operation.hEvent=io_event.get();Message update;DWORD received{};
        const auto read=ReadFile(pipe.get(),&update,sizeof(update),&received,&operation);const auto read_error=GetLastError();
        PendingPipeIo reading(pipe.get(),operation,!read && read_error==ERROR_IO_PENDING);
        if(!read && read_error!=ERROR_IO_PENDING){require(read_error==ERROR_BROKEN_PIPE,"GPU setup sent invalid progress data.");break;}
        if(!read){while(WaitForSingleObject(io_event.get(),50)==WAIT_TIMEOUT)check_wait();const auto result=GetOverlappedResult(pipe.get(),&operation,&received,FALSE);const auto error_code=GetLastError();reading.completed();if(!result){require(error_code==ERROR_BROKEN_PIPE,"GPU setup progress failed.");break;}}
        require(received==sizeof(update) && update.magic==0x3153524f && update.devices>=1 && update.devices<=32 && update.device<32,"GPU setup sent an invalid status.");
        check_wait();if(cancelling)continue;
        const auto gpu=L" (GPU "+std::to_wstring(update.device+1)+L")";
        switch(update.stage){
        case Stage::inventory:status(session,L"Checking GPU compatibility"+gpu);break;
        case Stage::detector:status(session,L"Preparing the Medium text detector"+gpu);break;
        case Stage::recognizer:status(session,L"Preparing the Medium text recognizer"+gpu);break;
        case Stage::smoke_detector:status(session,L"Checking the prepared Medium detector in a fresh process"+gpu);break;
        case Stage::smoke_recognizer:status(session,L"Checking the prepared Medium recognizer in a fresh process"+gpu);break;
        case Stage::optional_models:status(session,L"Preparing available optional Tiny detector and Small recognizer"+gpu);break;
        case Stage::ready:ready=true;break;
        default:throw Error("GPU setup could not complete. Check GPU support, driver and available memory.");
        }
    }
    while(WaitForSingleObject(child.get(),50)==WAIT_TIMEOUT)check_wait();
    DWORD exit{};require(GetExitCodeProcess(child.get(),&exit)!=FALSE,"The GPU setup result is unavailable.");
    if(cancelling || exit==ERROR_INSTALL_USEREXIT)throw Cancelled{};
#ifdef OKUREAD_HAS_DIRECTML_WORKER
    if(exit==prototype::accelerator::unavailable && !ready &&
       (std::wcscmp(mode,L"compatibility")==0 || std::wcscmp(mode,L"probe")==0))return false;
#endif
    require(exit==0 && ready,"GPU setup failed. Check GPU support, driver and available memory; no new models were activated.");
    return true;
}
bool retry(MSIHANDLE session,const std::string& text,bool interactive) {
    if(!interactive)return false;
    MsiRecord record(1);MsiRecordSetStringW(record.value,0,L"[1]\n\nChoose Retry to download this file again, or Cancel to keep your previous OkuRead installation.");
    const std::wstring value(text.begin(),text.end());MsiRecordSetStringW(record.value,1,value.c_str());
    const auto response=MsiProcessMessage(session,static_cast<INSTALLMESSAGE>(INSTALLMESSAGE_USER|MB_RETRYCANCEL|MB_ICONWARNING),record.value);
    return response==IDRETRY;
}
template<class Action>UINT guarded(MSIHANDLE session,Action action) {
    try{action();return ERROR_SUCCESS;}catch(const Cancelled&){return ERROR_INSTALL_USEREXIT;}
    catch(const std::exception& failure){error(session,failure.what());return ERROR_INSTALL_FAILURE;}
}
}

extern "C" __declspec(dllexport) UINT __stdcall ScheduleModels(MSIHANDLE session) {
    return guarded(session,[&]{
        require(property(session,L"RollbackDisabled")!=L"1","Enable Windows Installer rollback before installing OkuRead's models.");
        auto token=user_token();const auto sid=token_sid(token.get());require(sid==property(session,L"UserSID"),"Run the per-user installer as the account that will use OkuRead.");
        const auto root=assets_root(token.get());auto application=property(session,L"INSTALLFOLDER");
        require(!application.empty() && application.find_first_of(L"\r\n") == std::wstring::npos,"The installation folder is invalid.");
        const auto level=property(session,L"UILevel");const bool interactive=level==L"4" || level==L"5";
        const auto prepare=property(session,L"OKUREAD_PREPARE_GPU");
        require(prepare.empty() || prepare==L"0" || prepare==L"1","Invalid GPU preparation option.");
        const auto extras=property(session,L"OKUREAD_EXTRA_MODELS");
        const auto option=property(session,L"REMOVE")==L"ALL"?ExtraModelsOption{true,false}:extra_models_option(root,extras);
        // Repair must be able to replace a plan that no longer works, so it
        // prepares them all again. Updates keep them.
        const bool repair=!property(session,L"REINSTALL").empty();
        const auto id=new_id();const std::wstring wide(id.begin(),id.end());
        // Freeze the driver check across actions. The installed helper can
        // still decline CUDA before any download in the deferred action.
        const bool cuda_assets=property(session,L"REMOVE")!=L"ALL" && cuda_driver_present();
        const auto data=wide+L"\n"+root.native()+L"\n"+application+L"\n"+sid+L"\n"+(interactive?L"1":L"0")+L"\n"+(prepare==L"1"?L"1":L"0")+L"\n"+(option.enabled?L"1":L"0")+L"\n"+(option.persist?L"1":L"0")+L"\n"+(repair?L"0":L"1")+L"\n"+(cuda_assets?L"1":L"0");
        for(const auto name:{L"InstallModels",L"RollbackModels",L"CommitModels",L"RemoveModels"})set_property(session,name,data);
    });
}
extern "C" __declspec(dllexport) UINT __stdcall InstallModels(MSIHANDLE session) {
    return guarded(session,[&]{
        const auto c=context(session);
        Security security(c.sid);
        const auto lock_name=L"Global\\OkuReadModelSetup-"+c.sid;
        Handle lock(CreateMutexW(&security.attributes,FALSE,lock_name.c_str()));require(lock.valid() && WaitForSingleObject(lock.get(),0)==WAIT_OBJECT_0,"Another OkuRead model setup is running.");
        struct Unlock{HANDLE value;~Unlock(){ReleaseMutex(value);}} unlock{lock.get()};
        const auto started=std::chrono::steady_clock::now();
        bool cancel_requested=false;const Cancel cancel=[&]{
            require(std::chrono::steady_clock::now()-started<std::chrono::minutes(40),"Model installation exceeded its time budget. Retry with a working connection.");
            if(!cancel_requested)cancel_requested=!pump(session);return cancel_requested;
        };
        if(!c.cuda_assets) {
            status(session,L"Using the included models for DirectML, Vulkan and CPU. No CUDA download is needed.");
            if(c.save_extra_models)Transaction::begin(c.root,c.id).save_extra_models(c.extra_models);
            return;
        }
        auto transaction=Transaction::begin(c.root,c.id);
        const bool prepare=c.prepare_gpu;
        bool supported=true;
#ifdef OKUREAD_HAS_DIRECTML_WORKER
        status(session,L"Checking CUDA support");
        supported=run_helper(session,c,L"compatibility",cancel);
#endif
        if(supported && prepare){
            status(session,L"Checking GPU preparation support");
            supported=run_helper(session,c,L"probe",cancel);
        }
        if(!supported) {
            cancelled(cancel);
            status(session,L"CUDA is unavailable. Using the included models for DirectML, Vulkan and CPU.");
            MsiRecord record(0);
            MsiRecordSetStringW(record.value,0,L"OkuRead setup: CUDA preflight declined before download.");
            if(!message(session,INSTALLMESSAGE_INFO,record.value))throw Cancelled{};
            if(c.save_extra_models)transaction.save_extra_models(c.extra_models);
            transaction.mark_directml_only();
            return;
        }
        ULARGE_INTEGER available{};require(GetDiskFreeSpaceExW(c.root.c_str(),&available,nullptr,nullptr)!=FALSE && available.QuadPart>=3ULL*1024*1024*1024,"OkuRead needs at least 3 GiB of free space for model staging and GPU preparation.");
        const auto previous=c.root/L"generations"/transaction.previous;
        const auto fetch=[&](const Asset& asset,bool optional){
            cancelled(cancel);const auto destination=transaction.generation()/asset.relative;
            const auto model=asset.relative.starts_with(L"models/det/tiny/")?L"optional Tiny detector":asset.relative.starts_with(L"models/rec/small/")?L"optional Small recognizer":asset.relative.starts_with(L"models/det/")?L"Medium detector":L"Medium recognizer";
            const auto label=L"Downloading "+std::wstring(model)+L": "+fs::path(asset.relative).filename().wstring();
            status(session,label);
            if(!transaction.previous.empty() && matches(previous/asset.relative,asset.sha256,asset.bytes,cancel)){copy_verified(previous/asset.relative,destination,asset,cancel);return;}
            unsigned attempts{};
            for(;;){
                try{download_once(asset,destination,cancel,[&](const std::wstring&,std::uint64_t bytes,std::uint64_t total){status(session,label+L": "+std::to_wstring(bytes/1024)+L" / "+std::to_wstring((total+1023)/1024)+L" KiB");});break;}
                catch(const Cancelled&){throw;}
                catch(const std::exception& failure){cancelled(cancel);if(++attempts<3)continue;if(optional || !retry(session,failure.what(),c.interactive))throw;attempts=0;}
            }
        };
        const auto optional=install_optional(transaction.generation(),c.extra_models,[&](const Asset& asset){fetch(asset,true);});
        for(const auto& asset:assets)fetch(asset,false);
        copy_verified(c.application/L"setup/dictionary.bin",transaction.generation()/dictionary.relative,dictionary,cancel);
        unsigned kept{};
        if(c.keep_plans && !transaction.previous.empty()){status(session,L"Keeping prepared GPU engines");kept=keep_prepared_plans(previous,transaction.generation(),cancel);}
        if(prepare){run_helper(session,c,L"prepare",cancel);run_helper(session,c,L"inspect",cancel);}
        if(c.save_extra_models)transaction.save_extra_models(c.extra_models);
        status(session,L"Optional Tiny detector: "+std::wstring(optional[0]?L"installed":L"unavailable")+L"; optional Small recognizer: "+(optional[1]?L"installed":L"unavailable"));
        cancelled(cancel);write_new(transaction.generation()/L"ready.txt",std::string(manifest_id)+"\nready\n");
        status(session,L"Activating verified Medium models");transaction.publish();status(session,prepare?L"Medium models and GPU engines are ready.":L"Medium models are installed. Kept "+std::to_wstring(kept)+L" prepared GPU engines. CUDA prepares missing engines offline on first read.");
    });
}
extern "C" __declspec(dllexport) UINT __stdcall RollbackModels(MSIHANDLE session) {
    return guarded(session,[&]{const auto c=context(session);if(!c.cuda_assets && !c.save_extra_models)return;const auto journal=c.root/L"transactions"/(c.id+".txt");if(fs::exists(journal))Transaction::load(c.root,c.id).rollback();});
}
extern "C" __declspec(dllexport) UINT __stdcall CommitModels(MSIHANDLE session) {
    return guarded(session,[&]{const auto c=context(session);
        if(!c.cuda_assets) {
            if(c.save_extra_models)Transaction::load(c.root,c.id).commit_settings_only();
            return;
        }
        auto transaction=Transaction::load(c.root,c.id);
        if(transaction.directml_only()) { transaction.commit_settings_only(); return; }
        transaction.commit();
        // Cleanup cannot revoke an already validated active installation.
        try{(void)cleanup_owned_generations(c.root,c.id);}catch(const std::exception&){}
    });
}
extern "C" __declspec(dllexport) UINT __stdcall RemoveModels(MSIHANDLE session) {
    // Commit-only: model deletion cannot compromise a failed MSI uninstall's
    // rollback. Unknown content and reparse points are preserved.
    return guarded(session,[&]{const auto c=context(session);const auto id=active_id(c.root);
        // WiX RemoveRegistryValue runs only on installation. Remove only this
        // installation's opt-in Run value on the successful uninstall commit;
        // never remove the shared Run key or another installation's command.
        const native_app::StartupRegistration startup;
        const auto executable=c.application/L"oku_read.exe";
        if(startup.enabled(executable))require(startup.set(executable,false),"Windows startup could not be disabled for the removed installation.");
        (void)cleanup_owned_generations(c.root,{});
        if(!id.empty() && !fs::exists(c.root/L"generations"/id))require(DeleteFileW((c.root/L"active.txt").c_str())!=FALSE,"The removed model configuration could not be cleared.");
    });
}

extern "C" __declspec(dllexport) UINT __stdcall CloseOkuRead(MSIHANDLE session) {
    return guarded(session,[&]{
        auto token=user_token();require(token_sid(token.get())==property(session,L"UserSID"),"Run setup as the account that uses OkuRead.");
        const auto option=property(session,L"OKUREAD_LAUNCH");require(option.empty() || option==L"0" || option==L"1","OKUREAD_LAUNCH must be 0 or 1.");
        if(option==L"0")set_property(session,L"WIXUI_EXITDIALOGOPTIONALCHECKBOX",L"");
        status(session,L"Closing OkuRead");
        try {
            const auto running=closing::close(property(session,L"INSTALLFOLDER"),closing::sid_from_token(token.get()),[&]{if(!pump(session))throw Cancelled{};});
            if(running)set_property(session,L"OKUREAD_WAS_RUNNING",L"1");
        } catch(const Cancelled&){throw;} catch(const std::exception&){
            MsiRecord record(0);MsiRecordSetStringW(record.value,0,L"OkuRead is still running and could not be closed. Close OkuRead from the notification area and run setup again.");
            MsiProcessMessage(session,property(session,L"UILevel")==L"5"?INSTALLMESSAGE_ERROR:INSTALLMESSAGE_INFO,record.value);throw;
        }
    });
}
namespace {
using LaunchLog=std::function<void(const std::string&)>;
TOKEN_ELEVATION_TYPE elevation_type(HANDLE token) {
    TOKEN_ELEVATION_TYPE type{};DWORD size{};
    launch_check(GetTokenInformation(token,TokenElevationType,&type,sizeof(type),&size)!=FALSE,"elevation-type");return type;
}
void token_diagnostics(HANDLE token,const LaunchLog& log) {
    DWORD size{};TOKEN_ELEVATION elevation{};
    launch_check(GetTokenInformation(token,TokenElevation,&elevation,sizeof(elevation),&size)!=FALSE,"elevated-flag");
    log("token_is_elevated="+std::to_string(elevation.TokenIsElevated));TOKEN_LINKED_TOKEN linked{};
    const bool available=GetTokenInformation(token,TokenLinkedToken,&linked,sizeof(linked),&size)!=FALSE;
    if(available)CloseHandle(linked.LinkedToken);
    log("token elevation_type="+std::to_string(elevation_type(token))+" linked_available="+std::to_string(available)+" shell_present="+std::to_string(GetShellWindow()!=nullptr)+" session="+std::to_string(token_session(token)));
    for(const auto object:{GetProcessWindowStation(),reinterpret_cast<HWINSTA>(GetThreadDesktop(GetCurrentThreadId()))}){
        wchar_t name[256]{};DWORD bytes{};
        if(GetUserObjectInformationW(object,UOI_NAME,name,sizeof(name),&bytes)){
            std::string safe;for(const wchar_t c:std::wstring(name))safe+=c>=32 && c<127?static_cast<char>(c):'?';log("desktop_object="+safe);
        }else log("desktop_object_error="+std::to_string(GetLastError()));
    }
    GetTokenInformation(token,TokenIntegrityLevel,nullptr,0,&size);
    std::vector<std::byte> buffer(size);
    launch_check(size && GetTokenInformation(token,TokenIntegrityLevel,buffer.data(),size,&size),"integrity");
    const auto sid=reinterpret_cast<TOKEN_MANDATORY_LABEL*>(buffer.data())->Label.Sid;
    log("integrity_rid="+std::to_string(*GetSidSubAuthority(sid,*GetSidSubAuthorityCount(sid)-1)));
}
// Shared by the MSI action and CPU-built runner probe, with no substitute launcher.
DWORD launch_application(const fs::path& folder,HANDLE token,const std::wstring& expected_sid,const LaunchLog& log) {
    token_diagnostics(token,log);
    launch_check(token_sid(token)==expected_sid,"installing-user");
    const auto session=token_session(token);const auto type=elevation_type(token);
    Handle limited;
    if(type==TokenElevationTypeFull){
        TOKEN_LINKED_TOKEN linked{};DWORD size{};
        if(GetTokenInformation(token,TokenLinkedToken,&linked,sizeof(linked),&size))limited=Handle(linked.LinkedToken);
        else log("launch stage=linked-token win32="+std::to_string(GetLastError()));
        const auto valid=[&](HANDLE candidate){return token_sid(candidate)==expected_sid && token_session(candidate)==session && elevation_type(candidate)==TokenElevationTypeLimited;};
        if(limited.valid() && !valid(limited.get()))limited=Handle{};
        if(!limited.valid()){
            DWORD pid{};GetWindowThreadProcessId(GetShellWindow(),&pid);
            Handle shell(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION,FALSE,pid));HANDLE raw{};
            if(shell.valid() && OpenProcessToken(shell.get(),TOKEN_QUERY|TOKEN_DUPLICATE|TOKEN_ASSIGN_PRIMARY,&raw)){
                Handle candidate(raw);if(valid(candidate.get()))limited=std::move(candidate);
            }
        }
        if(!limited.valid()){SetLastError(ERROR_NO_TOKEN);launch_check(false,"limited-token-unavailable");}
    }
    const auto selected=limited.valid()?limited.get():token;
    launch_check(token_sid(selected)==expected_sid && token_session(selected)==session,"selected-identity-session");
    HANDLE raw{};launch_check(OpenProcessToken(GetCurrentProcess(),TOKEN_QUERY,&raw)!=FALSE,"process-token");Handle own(raw);
    const bool direct=token_sid(own.get())==expected_sid && token_session(own.get())==session && elevation_type(own.get())==elevation_type(selected);
    const auto executable=folder/L"oku_read.exe";auto command=quote(executable.native())+L" --startup";
    STARTUPINFOW startup{};startup.cb=sizeof(startup);PROCESS_INFORMATION process{};
    constexpr DWORD flags=CREATE_NO_WINDOW|CREATE_SUSPENDED;
    if(direct){
        launch_check(CreateProcessW(executable.c_str(),command.data(),nullptr,nullptr,FALSE,flags,nullptr,folder.c_str(),&startup,&process)!=FALSE,"create-direct");
    }else{
        HANDLE primary_raw{};launch_check(DuplicateTokenEx(selected,TOKEN_ALL_ACCESS,nullptr,SecurityImpersonation,TokenPrimary,&primary_raw)!=FALSE,"duplicate-primary");Handle primary(primary_raw);
        LPVOID environment{};launch_check(CreateEnvironmentBlock(&environment,primary.get(),FALSE)!=FALSE,"environment");
        wchar_t desktop[]=L"winsta0\\default";startup.lpDesktop=desktop;
        bool created=CreateProcessAsUserW(primary.get(),executable.c_str(),command.data(),nullptr,nullptr,FALSE,flags|CREATE_UNICODE_ENVIRONMENT,environment,folder.c_str(),&startup,&process)!=FALSE;
        DWORD failure=GetLastError();
        if(!created){log("launch stage=create-as-user win32="+std::to_string(failure));created=CreateProcessWithTokenW(primary.get(),0,executable.c_str(),command.data(),flags|CREATE_UNICODE_ENVIRONMENT,environment,folder.c_str(),&startup,&process)!=FALSE;failure=GetLastError();}
        DestroyEnvironmentBlock(environment);SetLastError(failure);launch_check(created,"create-with-token");
    }
    Handle child(process.hProcess),thread(process.hThread);
    try {
        HANDLE child_raw{};launch_check(OpenProcessToken(child.get(),TOKEN_QUERY,&child_raw)!=FALSE,"child-token");Handle child_token(child_raw);
        launch_check(token_sid(child_token.get())==expected_sid && token_session(child_token.get())==session && elevation_type(child_token.get())==elevation_type(selected),"child-identity-session-elevation");
        log("child verified pid="+std::to_string(process.dwProcessId));token_diagnostics(child_token.get(),log);
        launch_check(ResumeThread(thread.get())!=static_cast<DWORD>(-1),"resume");
    }catch(...){TerminateProcess(child.get(),ERROR_INSTALL_FAILURE);WaitForSingleObject(child.get(),5000);throw;}
    log("launch created verified=1 direct="+std::to_string(direct));return process.dwProcessId;
}
}
extern "C" __declspec(dllexport) UINT __stdcall LaunchOkuRead(MSIHANDLE session) {
    // Post-commit launch must never fail or roll back an otherwise successful setup.
    try {
        const auto option=property(session,L"OKUREAD_LAUNCH");const int choice=option.empty()?-1:(option==L"1"?1:0);
        const bool full=property(session,L"UILevel")==L"5";
        if(!closing::launch(full,choice,property(session,L"OKUREAD_WAS_RUNNING")==L"1",true,property(session,L"REMOVE")==L"ALL"))return ERROR_SUCCESS;
        if(full && property(session,L"WIXUI_EXITDIALOGOPTIONALCHECKBOX")!=L"1")return ERROR_SUCCESS;
        auto token=user_token();
        (void)launch_application(property(session,L"INSTALLFOLDER"),token.get(),property(session,L"UserSID"),[&](const std::string& line){error(session,line);});
    }catch(const std::exception& failure){
        error(session,failure.what());
        error(session,"OkuRead is installed. Start it from the Start menu.");
        try{status(session,L"OkuRead is installed. Start it from the Start menu.");}catch(...){}
    }
    return ERROR_SUCCESS;
}
#ifdef OKUREAD_LAUNCH_PROBE
#include <iostream>
int wmain(int argc,wchar_t** argv){
    try {
        const LaunchLog log=[](const std::string& line){std::cout<<line<<std::endl;};
        auto token=user_token();token_diagnostics(token.get(),log);
        if(argc==3 && std::wstring_view(argv[1])==L"--inspect"){
            Handle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION,FALSE,std::stoul(argv[2])));HANDLE raw{};
            launch_check(process.valid() && OpenProcessToken(process.get(),TOKEN_QUERY,&raw),"inspect-token");Handle child(raw);
            launch_check(token_sid(child.get())==token_sid(token.get()) && token_session(child.get())==token_session(token.get()),"inspect-identity-session");
            if(elevation_type(token.get())==TokenElevationTypeFull)launch_check(elevation_type(child.get())==TokenElevationTypeLimited,"inspect-limited");
            token_diagnostics(child.get(),log);return 0;
        }
        if(argc==2){(void)launch_application(argv[1],token.get(),token_sid(token.get()),log);return 0;}
        return argc==1?0:1;
    }catch(const std::exception& e){std::cerr<<e.what()<<std::endl;return 1;}
}
#endif
