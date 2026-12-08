#pragma once
// Documented Windows virtual-desktop APIs; only this process's own windows.
// Shell COM runs off the controls thread. The UI revokes the old snapshot
// before the worker moves the control window, and never changes the user's
// selected desktop. No global window enumeration, registry or private COM.
#include <windows.h>
#include <shobjidl.h>
#include <winrt/base.h>
#include "isolated_desktop.hpp"
#include <atomic>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>

namespace okuread::native_ui {
inline constexpr UINT desktop_depart_message=WM_APP+164,desktop_arrive_message=WM_APP+165,
                      desktop_command_message=WM_APP+166;
class VirtualDesktopFollower {
  public:
    using TestFactory=std::function<winrt::com_ptr<IVirtualDesktopManager>()>;
  private:
    enum class Phase {check,prepare,move};
    struct State {
        HWND root{};
        HANDLE stop{CreateEventW(nullptr,TRUE,FALSE,nullptr)},wake{CreateEventW(nullptr,FALSE,FALSE,nullptr)};
        std::mutex mutex;
        std::deque<std::pair<unsigned,std::uint64_t>> commands;
        std::uint64_t command_epoch{1};
        std::atomic<bool> suspended{};
        std::atomic<bool> available{};
        Phase phase{Phase::check};
        GUID destination{};
        TestFactory test_factory;
        std::uint64_t serial{};
        ~State(){if(stop)CloseHandle(stop);if(wake)CloseHandle(wake);}
        bool stopped() const{return WaitForSingleObject(stop,0)==WAIT_OBJECT_0;}
    };
    struct Beacon {
        HWND window{};
        void close(){if(window){DestroyWindow(window);window=nullptr;}}
        ~Beacon(){close();}
        bool create(HWND reference){
            // A newly shown unowned window belongs to the current desktop.
            // Its zero alpha, no-activate/tool styles and empty title keep it
            // out of reading, focus, Alt+Tab and the taskbar.
            RECT location{};if(!GetWindowRect(reference,&location))return false;
            window=CreateWindowExW(WS_EX_TOOLWINDOW|WS_EX_NOACTIVATE|WS_EX_LAYERED,L"STATIC",L"",
                WS_POPUP,location.left,location.top,1,1,nullptr,nullptr,GetModuleHandleW(nullptr),nullptr);
            if(!window || !SetLayeredWindowAttributes(window,0,0,LWA_ALPHA) ||
               !SetWindowDisplayAffinity(window,WDA_EXCLUDEFROMCAPTURE))return false;
            ShowWindow(window,SW_SHOWNOACTIVATE);return true;
        }
    };
    std::shared_ptr<State> state_;
    std::thread thread_;
    static void run(const std::shared_ptr<State>& state) noexcept {
        const auto initialized=CoInitializeEx(nullptr,COINIT_APARTMENTTHREADED);
        if(FAILED(initialized))return;
        (void)CoEnableCallCancellation(nullptr);
        try {
            winrt::com_ptr<IVirtualDesktopManager> manager;
            Beacon beacon;
            GUID last_desktop{};
            auto retry_at=ULONGLONG{};
            const HANDLE events[]{state->stop,state->wake};
            while(!state->stopped()){
                MSG message{};
                while(PeekMessageW(&message,nullptr,0,0,PM_REMOVE)){TranslateMessage(&message);DispatchMessageW(&message);}
                if(!state->suspended && IsWindow(state->root)){
                    if(!manager && GetTickCount64()>=retry_at){
                        if(state->test_factory)manager=state->test_factory();
                        else (void)CoCreateInstance(__uuidof(VirtualDesktopManager),nullptr,CLSCTX_ALL,IID_PPV_ARGS(manager.put()));
                        retry_at=GetTickCount64()+2000;
                    }
                    if(manager){
                        Phase phase;GUID destination{};std::uint64_t serial{};bool queued{};
                        {std::lock_guard lock(state->mutex);phase=state->phase;destination=state->destination;serial=state->serial;queued=!state->commands.empty();}
                        const bool relevant=IsWindowVisible(state->root) || GetPropW(state->root,L"OkuReadLines.Generation") ||
                            GetPropW(state->root,L"OkuRead.App.AutoRefresh") || queued || phase!=Phase::check;
                        BOOL current=TRUE;
                        const auto checked=manager->IsWindowOnCurrentVirtualDesktop(state->root,&current);
                        // A Shell call may return after bounded shutdown detached
                        // this worker. Never touch a retired/reused HWND afterward.
                        if(state->stopped())break;
                        if(state->suspended)continue;
                        DWORD owner{};GetWindowThreadProcessId(state->root,&owner);
                        if(owner!=GetCurrentProcessId())break;
                        state->available=SUCCEEDED(checked);
                        if(FAILED(checked)){manager=nullptr;}
                        else if(phase==Phase::check && !current && relevant){
                            beacon.close();
                            GUID source=last_desktop,observed{};
                            if(SUCCEEDED(manager->GetWindowDesktopId(state->root,&observed)) && observed!=GUID{})source=observed;
                            if(!state->stopped() && !state->suspended && beacon.create(state->root)){
                                GUID target{};BOOL on_current=FALSE;
                                // Shell registration of a new helper may lag one message turn.
                                for(unsigned attempt=0;attempt<8 && !state->stopped() && !state->suspended;++attempt){
                                    if(SUCCEEDED(manager->GetWindowDesktopId(beacon.window,&target)) && target!=GUID{} &&
                                       SUCCEEDED(manager->IsWindowOnCurrentVirtualDesktop(beacon.window,&on_current)) && on_current)break;
                                    WaitForSingleObject(state->stop,25);
                                }
                                if(target!=GUID{} && on_current && !state->stopped() && !state->suspended){
                                    std::lock_guard lock(state->mutex);
                                    if(target!=source){
                                        state->destination=target;state->phase=Phase::prepare;++state->serial;
                                        PostMessageW(state->root,desktop_depart_message,static_cast<WPARAM>(state->serial),0);
                                    }else{
                                        // A newly registered window can transiently report
                                        // false for IsWindowOnCurrentVirtualDesktop.
                                        for(const auto [command,epoch]:state->commands)
                                            PostMessageW(state->root,desktop_command_message,command,static_cast<LPARAM>(epoch));
                                        state->commands.clear();
                                    }
                                }
                            }
                        }else if(phase==Phase::move){
                            // Joining our new own window's desktop is the public API's
                            // auxiliary-window scenario. Only the main HWND moves;
                            // old text/document/preparation windows were already retired.
                            BOOL beacon_current=FALSE;
                            const bool valid=beacon.window && SUCCEEDED(manager->IsWindowOnCurrentVirtualDesktop(beacon.window,&beacon_current)) && beacon_current;
                            const auto moved=state->stopped() || state->suspended?E_ABORT:
                                current?S_OK:valid?manager->MoveWindowToDesktop(state->root,destination):E_ABORT;
                            BOOL arrived=FALSE;
                            const bool success=SUCCEEDED(moved) && SUCCEEDED(manager->IsWindowOnCurrentVirtualDesktop(state->root,&arrived)) && arrived;
                            if(success){GUID observed{};if(SUCCEEDED(manager->GetWindowDesktopId(state->root,&observed)) && observed!=GUID{})last_desktop=observed;else if(valid)last_desktop=destination;}
                            {std::lock_guard lock(state->mutex);state->phase=Phase::check;}
                            beacon.close();
                            if(success && !state->stopped() && !state->suspended)
                                PostMessageW(state->root,desktop_arrive_message,static_cast<WPARAM>(serial),0);
                        }else if(phase==Phase::check && current){
                            GUID observed{};if(SUCCEEDED(manager->GetWindowDesktopId(state->root,&observed)) && observed!=GUID{})last_desktop=observed;
                            std::deque<std::pair<unsigned,std::uint64_t>> commands;
                            {std::lock_guard lock(state->mutex);commands.swap(state->commands);}
                            for(const auto [command,epoch]:commands)if(!state->stopped())PostMessageW(state->root,desktop_command_message,command,static_cast<LPARAM>(epoch));
                        }
                    }
                }
                if(MsgWaitForMultipleObjects(2,events,FALSE,200,QS_ALLINPUT)==WAIT_OBJECT_0)break;
            }
        }catch(...){state->available=false;/* Shell failure cannot terminate the controls. */}
        (void)CoDisableCallCancellation(nullptr);CoUninitialize();
    }
  public:
    ~VirtualDesktopFollower(){stop();}
    void start(HWND root,TestFactory test_factory={}){
        if(test_factory && !prototype::on_isolated_test_desktop())throw std::runtime_error("Virtual desktop test backend requires the private desktop.");
        state_=std::make_shared<State>();state_->root=root;state_->test_factory=std::move(test_factory);
        if(!state_->stop || !state_->wake)throw std::runtime_error("Virtual desktop follower events failed.");
        thread_=std::thread([state=state_]{run(state);});
    }
    void stop() noexcept {
        if(!state_)return;
        SetEvent(state_->stop);SetEvent(state_->wake);
        if(thread_.joinable()){
            const auto handle=reinterpret_cast<HANDLE>(thread_.native_handle());
            if(WaitForSingleObject(handle,1000)==WAIT_TIMEOUT){
                (void)CoCancelCall(GetThreadId(handle),0);
                if(WaitForSingleObject(handle,500)==WAIT_TIMEOUT)thread_.detach();else thread_.join();
            }else thread_.join();
        }
        state_.reset();
    }
    void suspend(bool value){if(state_){state_->suspended=value;if(value){std::lock_guard lock(state_->mutex);state_->phase=Phase::check;++state_->serial;++state_->command_epoch;state_->commands.clear();}SetEvent(state_->wake);}}
    void cancel_commands(){if(state_){std::lock_guard lock(state_->mutex);++state_->command_epoch;state_->commands.clear();}}
    bool accepts_command(std::uint64_t epoch) const {if(!state_)return false;std::lock_guard lock(state_->mutex);return epoch==state_->command_epoch && !state_->suspended;}
    bool accepts(std::uint64_t serial) const {if(!state_)return false;std::lock_guard lock(state_->mutex);return state_->serial==serial && !state_->suspended;}
    bool prepare(std::uint64_t serial) const {
        if(!state_)return false;std::lock_guard lock(state_->mutex);
        return state_->phase==Phase::prepare && state_->serial==serial && !state_->suspended;
    }
    void prepared(std::uint64_t serial){
        if(!state_)return;std::lock_guard lock(state_->mutex);
        if(state_->phase==Phase::prepare && state_->serial==serial){state_->phase=Phase::move;SetEvent(state_->wake);}
    }
    // Requests that could activate an old window first wait for the Shell
    // check. Refresh/Close/Pause remain direct and immediately cancellable.
    bool command(unsigned action){
        if(!state_ || !state_->available || state_->suspended)return false;
        std::lock_guard lock(state_->mutex);
        if(state_->commands.size()<32)state_->commands.emplace_back(action,state_->command_epoch);
        SetEvent(state_->wake);
        return true;
    }
};
} // namespace okuread::native_ui
