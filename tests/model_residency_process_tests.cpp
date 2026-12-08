#include "broker.hpp"
#include "isolated_desktop.hpp"
#include <cstdio>
#include <functional>
#include <optional>

using namespace std::chrono_literals;
using namespace okuread::native_app;
using okuread::prototype::ModelRetention;
namespace {
unsigned checks{};
void check(bool value,const char* text){++checks;if(!value)throw std::runtime_error(text);}
void pump(){MSG message{};while(PeekMessageW(&message,nullptr,0,0,PM_REMOVE)){TranslateMessage(&message);DispatchMessageW(&message);}}
bool until(const std::function<bool()>& condition,std::chrono::milliseconds limit){
    const auto end=std::chrono::steady_clock::now()+limit;
    do{pump();if(condition())return true;MsgWaitForMultipleObjectsEx(0,nullptr,5,QS_ALLINPUT,MWMO_INPUTAVAILABLE);}while(std::chrono::steady_clock::now()<end);
    pump();return condition();
}
void hold(std::chrono::milliseconds delay){(void)until([]{return false;},delay);}
UINT_PTR prop(HWND owner,const wchar_t* key){return reinterpret_cast<UINT_PTR>(GetPropW(owner,key));}
struct Window {
    HWND value{};
    Window(){
        WNDCLASSW type{};type.lpfnWndProc=DefWindowProcW;type.hInstance=GetModuleHandleW(nullptr);type.lpszClassName=L"OkuReadRetentionContract";
        RegisterClassW(&type);value=CreateWindowExW(0,type.lpszClassName,L"",0,0,0,0,0,HWND_MESSAGE,nullptr,type.hInstance,nullptr);
        check(value!=nullptr,"message-only test owner failed");
    }
    ~Window(){DestroyWindow(value);}
};
void prepared(HWND owner){
    check(until([&]{return prop(owner,L"OkuRead.App.PreloadState")==2;},4s),"generated preload did not finish");
    check(prop(owner,L"OkuRead.App.ModelsLocation")==2,"ready model state not GPU");
    check(prop(owner,L"OkuRead.App.WorkerPid")!=0,"resident worker unavailable");
}
void no_idle_reads(HWND owner){
    check(!prop(owner,L"OkuRead.App.ReadStarts"),"retention started OCR");
    check(prop(owner,L"OkuRead.App.PreloadStarts")==1,"retention repeated preload");
}
}
int wmain(int argc,wchar_t** argv){
    if(!okuread::prototype::on_isolated_test_desktop())return 77;
    if(argc!=2)return 2;
    try{
        const std::filesystem::path directory=argv[1];
        {
            Window owner;Broker broker(owner.value,directory,L"--protocol-fixture",1536,4s,{},true,true,[]{return true;},ModelRetention{150ms,800ms});
            prepared(owner.value);const auto pid=prop(owner.value,L"OkuRead.App.WorkerPid");
            check(until([&]{return prop(owner.value,L"OkuRead.App.ModelsLocation")==1;},650ms),"GPU expiry did not acknowledge RAM state");
            check(prop(owner.value,L"OkuRead.App.WorkerPid")==pid,"GPU expiry killed warm worker");
            check(prop(owner.value,L"OkuRead.App.ModelMemoryBytes")==4096,"numeric fixture host bytes missing");
            check(until([&]{return !prop(owner.value,L"OkuRead.App.WorkerPid");},1200ms),"RAM expiry did not release worker");
            check(!prop(owner.value,L"OkuRead.App.ModelsLocation") && !prop(owner.value,L"OkuRead.App.ModelMemoryBytes"),"release retained stale model state");
            no_idle_reads(owner.value);check(!broker.take(),"idle release published a reading failure");
        }
        {
            Window owner;Broker broker(owner.value,directory,L"--protocol-fixture",1536,4s,{},false,true,[]{return true;},ModelRetention{150ms,800ms});
            broker.retention({150ms,800ms},true);prepared(owner.value);const auto pid=prop(owner.value,L"OkuRead.App.WorkerPid");
            hold(950ms);
            check(prop(owner.value,L"OkuRead.App.WorkerPid")==pid && prop(owner.value,L"OkuRead.App.ModelsLocation")==2,"auto did not keep models after both deadlines");
            no_idle_reads(owner.value);broker.retention({150ms,800ms},false);
            check(until([&]{return !prop(owner.value,L"OkuRead.App.WorkerPid");},800ms),"stopping auto reset expired activity clock");
            check(!broker.take(),"stopping auto published a reading failure");
        }
        {
            Window owner;Broker broker(owner.value,directory,L"--protocol-fixture",1536,4s,{},true,true,[]{return true;},ModelRetention{150ms,1200ms});
            prepared(owner.value);const auto pid=prop(owner.value,L"OkuRead.App.WorkerPid");
            check(until([&]{return prop(owner.value,L"OkuRead.App.ModelsLocation")==1;},650ms),"reload setup did not reach RAM state");
            broker.read({17,1},nullptr);std::optional<okuread::reading_fixture::RefreshUpdate> result;
            check(until([&]{result=broker.take();return result.has_value();},4s),"reload read did not return");
            check(!result->transport_failed && result->header.kind==1 && result->header.session==17 && result->header.request==1,"reload result authority/decoding failed");
            check(result->document_words==3 && result->document && !result->document->empty(),"reload lost generated reading text");
            check(prop(owner.value,L"OkuRead.App.WorkerPid")==pid && prop(owner.value,L"OkuRead.App.ModelsLocation")==2,"reload failed to retain worker and update state");
            check(prop(owner.value,L"OkuRead.App.ReadStarts")==1,"reload started duplicate OCR");
            check(until([&]{return prop(owner.value,L"OkuRead.App.ModelsLocation")==1;},650ms),"reload failed to restart GPU idle timer");
            broker.retention({0ms,0ms},false);
            check(until([&]{return !prop(owner.value,L"OkuRead.App.WorkerPid");},800ms),"zero retention did not release all state");
        }
        for(const auto* fixture:{L"--residency-invalid-protocol-fixture",L"--residency-silent-protocol-fixture"}){
            Window owner;Broker broker(owner.value,directory,fixture,1536,4s,{},true,true,[]{return true;},ModelRetention{150ms,9s});
            prepared(owner.value);
            check(until([&]{return !prop(owner.value,L"OkuRead.App.WorkerPid");},6500ms),"invalid/silent release acknowledgement was not bounded");
            check(!prop(owner.value,L"OkuRead.App.ModelsLocation"),"failed release kept stale model location");
            check(!broker.take(),"failed idle release invalidated unrelated reading document");
            no_idle_reads(owner.value);
        }
        std::printf("{\"passed\":true,\"checks\":%u,\"generated_protocol_only\":true,\"gpu_used\":false,\"capture_used\":false,\"text_saved\":false}\n",checks);return 0;
    }catch(const std::exception& failure){std::fprintf(stderr,"Retention contract failed after %u checks: %s\n",checks,failure.what());return 1;}
}
