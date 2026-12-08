#include "virtual_desktop.hpp"
#include <cstdio>
#include <stdexcept>
using namespace okuread::native_ui;
namespace {
void check(bool ok,const char* message){if(!ok)throw std::runtime_error(message);}
struct Context {
    HWND root{};VirtualDesktopFollower* follower{};
    std::atomic<bool> outside{true},identifiers{true},beacon_current{true},prepared{};
    std::atomic<bool> block_next{},entered{},release{};
    std::atomic<unsigned> destroyed{};
    std::atomic<unsigned> moves{},queries{},bad{},departures{},arrivals{},executed{};
    std::uint64_t serial{};
    const GUID target{0x12345678,0x1234,0x5678,{1,2,3,4,5,6,7,8}};
    const GUID source{0x87654321,0x4321,0x8765,{8,7,6,5,4,3,2,1}};
};
struct FakeManager final:IVirtualDesktopManager {
    std::atomic<ULONG> references{1};std::shared_ptr<Context> context;
    explicit FakeManager(std::shared_ptr<Context> value):context(std::move(value)){}
    ~FakeManager(){++context->destroyed;}
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id,void** output)override{
        if(!output)return E_POINTER;*output=nullptr;
        if(id!=__uuidof(IUnknown) && id!=__uuidof(IVirtualDesktopManager))return E_NOINTERFACE;
        *output=static_cast<IVirtualDesktopManager*>(this);AddRef();return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef()override{return ++references;}
    ULONG STDMETHODCALLTYPE Release()override{const auto n=--references;if(!n)delete this;return n;}
    HRESULT STDMETHODCALLTYPE IsWindowOnCurrentVirtualDesktop(HWND window,BOOL* result)override{
        DWORD pid{};GetWindowThreadProcessId(window,&pid);if(pid!=GetCurrentProcessId())++context->bad;
        if(window==context->root && context->block_next.exchange(false)){
            context->entered=true;while(!context->release)Sleep(5);
        }
        *result=window==context->root?!context->outside.load():context->beacon_current.load();return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetWindowDesktopId(HWND window,GUID* result)override{
        ++context->queries;DWORD pid{};GetWindowThreadProcessId(window,&pid);
        if(pid!=GetCurrentProcessId())++context->bad;
        if(window==context->root){*result=context->identifiers?(context->outside?context->source:context->target):GUID{};return S_OK;}
        DWORD affinity{},flags{};BYTE alpha{};COLORREF colour{};
        if(pid!=GetCurrentProcessId() || window==context->root ||
           !GetLayeredWindowAttributes(window,&colour,&alpha,&flags) || alpha!=0 ||
           !GetWindowDisplayAffinity(window,&affinity) || affinity!=WDA_EXCLUDEFROMCAPTURE)++context->bad;
        *result=context->identifiers?context->target:GUID{};return S_OK;
    }
    HRESULT STDMETHODCALLTYPE MoveWindowToDesktop(HWND window,REFGUID target)override{
        if(window!=context->root || target!=context->target || !context->prepared)++context->bad;
        ++context->moves;context->outside=false;return S_OK;
    }
};
LRESULT CALLBACK procedure(HWND window,UINT message,WPARAM wp,LPARAM lp){
    auto* c=reinterpret_cast<Context*>(GetWindowLongPtrW(window,GWLP_USERDATA));
    if(message==WM_NCCREATE){c=static_cast<Context*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);SetWindowLongPtrW(window,GWLP_USERDATA,reinterpret_cast<LONG_PTR>(c));}
    if(c){
        if(message==desktop_depart_message){++c->departures;c->serial=wp;return 0;}
        if(message==desktop_arrive_message){if(c->follower->accepts(wp))++c->arrivals;return 0;}
        if(message==desktop_command_message){if(c->follower->accepts_command(static_cast<std::uint64_t>(lp)))++c->executed;return 0;}
    }
    return DefWindowProcW(window,message,wp,lp);
}
void pump(){MSG m{};while(PeekMessageW(&m,nullptr,0,0,PM_REMOVE)){TranslateMessage(&m);DispatchMessageW(&m);}}
template<class F>void wait(F condition){const auto end=GetTickCount64()+6000;while(!condition() && GetTickCount64()<end){pump();Sleep(5);}check(condition(),"Virtual desktop fixture timed out.");}
}
int main(){
    if(!okuread::prototype::on_isolated_test_desktop())return 77;
    const auto com=CoInitializeEx(nullptr,COINIT_APARTMENTTHREADED);if(FAILED(com))return 2;
    int result{};
    try{
        auto c=std::make_shared<Context>();VirtualDesktopFollower follower;c->follower=&follower;
        WNDCLASSW type{};type.lpfnWndProc=procedure;type.hInstance=GetModuleHandleW(nullptr);type.lpszClassName=L"OkuReadVirtualDesktopFixture-v1";
        check(RegisterClassW(&type)!=0,"Fixture class failed.");
        c->root=CreateWindowExW(WS_EX_TOOLWINDOW,type.lpszClassName,L"Generated desktop fixture",WS_POPUP,0,0,16,16,nullptr,nullptr,type.hInstance,c.get());
        check(c->root!=nullptr,"Fixture window failed.");
        ShowWindow(c->root,SW_SHOWNOACTIVATE);
        follower.start(c->root,[c]{winrt::com_ptr<IVirtualDesktopManager> value;value.attach(new FakeManager(c));return value;});
        wait([&]{return c->departures==1;});
        check(c->moves==0,"A window moved before old text was revoked.");
        c->prepared=true;follower.prepared(c->serial);
        wait([&]{return c->arrivals==1;});
        check(c->moves==1 && !c->bad,"Follower touched foreign windows or exposed its beacon.");

        c->identifiers=false;c->outside=true;const auto queries=c->queries.load();
        wait([&]{return c->queries>queries+8;});
        check(c->moves==1 && c->departures==1,"Unknown desktop identifier moved or cleared a window.");
        c->identifiers=true;wait([&]{return c->departures==2;});
        const auto stale=c->serial;follower.suspend(true);
        check(!follower.prepare(stale),"Suspension retained an old transition.");
        c->outside=false;follower.suspend(false);
        check(follower.command(42),"Command queue unavailable after a successful Shell check.");
        wait([&]{return c->executed==1;});

        check(follower.command(43),"Command enqueue failed.");
        MSG pending{};const auto end=GetTickCount64()+3000;
        while(!PeekMessageW(&pending,c->root,desktop_command_message,desktop_command_message,PM_NOREMOVE) && GetTickCount64()<end)Sleep(5);
        check(pending.message==desktop_command_message,"Queued command was not posted.");
        follower.cancel_commands();pump();check(c->executed==1,"A cancelled activation ran after Close.");

        c->outside=true;wait([&]{return c->departures==3;});
        c->block_next=true;follower.prepared(c->serial);
        wait([&]{return c->entered.load();});const auto moves=c->moves.load();
        follower.stop();pump();DestroyWindow(c->root);
        c->release=true;wait([&]{return c->destroyed.load()!=0;});
        check(c->moves==moves,"A late Shell response moved a window after shutdown.");
        check(!c->bad,"Virtual desktop backend invariants failed.");
        std::puts("{\"event\":\"native_virtual_desktop\",\"passed\":true,\"real_desktop_switches\":0,\"owner_input\":false}");
    }catch(const std::exception& e){std::fprintf(stderr,"%s\n",e.what());result=1;}
    CoUninitialize();return result;
}
