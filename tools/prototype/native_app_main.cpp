#include "overlay_view.hpp"
#include "broker.hpp"
#include "capture_exposure.hpp"
#include "document.hpp"
#include "private_paint.hpp"
#include "startup_registration.hpp"
#include "tray_status.hpp"
#include "virtual_desktop.hpp"
#include "isolated_desktop.hpp"
#include <initguid.h>
#include <knownfolders.h>
#include <shlobj.h>
#include <array>
#include <fstream>
#include <sstream>
#include <utility>
#include <shellapi.h>
#include <windowsx.h>
#include <wtsapi32.h>

namespace {
using namespace okuread::native_app;
using okuread::native_ui::Application;
using okuread::prototype::ShortcutAction;
using okuread::prototype::shortcut_of;
using okuread::prototype::shortcut_registered;
using okuread::prototype::all_shortcuts_mask;
using okuread::prototype::shortcut_count;
using okuread::prototype::Shortcut;
using okuread::prototype::ShortcutSet;
using okuread::prototype::ShortcutChange;
constexpr UINT tray_message=WM_APP+140,wake_message=WM_APP+141;
enum Menu:unsigned {read=2101,controls,document,hold,keep,screenshots,continuous,larger,smaller,quit,toggle,settings,auto_refresh,show_text,pause,options};
// The command each global shortcut runs, by its persisted action. Remapping
// changes the chord, never the command: the toggle still cancels an open read.
constexpr auto shortcut_commands=[]{
    using A=ShortcutAction;
    constexpr std::pair<A,Menu> map[]{{A::toggle_overlay,Menu::toggle},{A::show_controls,Menu::controls},{A::show_document,Menu::document},
        {A::pause,Menu::pause},{A::refresh,Menu::read},{A::auto_refresh,Menu::auto_refresh},{A::click_through,Menu::hold},
        {A::show_text,Menu::show_text},{A::settings,Menu::settings}};
    static_assert(std::size(map)==shortcut_count);
    std::array<Menu,shortcut_count> commands{};
    for(const auto& [action,command]:map)commands[okuread::prototype::shortcut_bit(action)]=command;
    return commands;
}();
static_assert([]{for(const auto command:shortcut_commands)if(command==Menu{})return false;return true;}(),"Every shortcut action needs a command.");
struct Config {bool isolated{},diagnostics{},screenshots{},keep_models{true},close_publication{},pause_publication{},fail_visual{},close_targets{},fail_target{},preload{},startup{};unsigned scale{},budget{1536},timeout{120000},auto_interval{},work_width{},work_height{};std::wstring fixture,settings_file,image_directory,appearance;bool high_contrast{},persist{true};};
// Only application preferences are stored here; a damaged file means defaults.
std::filesystem::path settings_path(const Config& config){
    if(config.isolated)return config.settings_file;
    PWSTR folder{};if(FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData,0,nullptr,&folder)))return {};
    std::filesystem::path path(folder);CoTaskMemFree(folder);return path/L"OkuRead"/L"settings.txt";
}
okuread::prototype::UiSettings load_settings(const std::filesystem::path& path){
    if(path.empty())return {};
    std::ifstream file(path,std::ios::binary);std::string text(okuread::prototype::maximum_settings_bytes+1,'\0');
    if(!file)return {};
    file.read(text.data(),static_cast<std::streamsize>(text.size()));text.resize(static_cast<std::size_t>(file.gcount()));
    return okuread::prototype::parse_settings(text).value_or(okuread::prototype::UiSettings{});
}
bool save_settings(const std::filesystem::path& path,const okuread::prototype::UiSettings& value){
    if(path.empty())return true;
    std::error_code error;std::filesystem::create_directories(path.parent_path(),error);
    auto temporary=path;temporary+=L".new";
    {std::ofstream file(temporary,std::ios::binary|std::ios::trunc);const auto text=okuread::prototype::serialize(value);file.write(text.data(),static_cast<std::streamsize>(text.size()));if(!file.flush())return false;}
    return MoveFileExW(temporary.c_str(),path.c_str(),MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH)!=FALSE;
}
struct Runtime {
    Config config;Application* app{};HWND root{};bool tray{},document_wanted{},document_focus{},private_startup{};
    int document_points{document_default_size},document_default_points{document_default_size};
    UINT taskbar_created{RegisterWindowMessageW(L"TaskbarCreated")},request_exit{RegisterWindowMessageW(L"OkuRead.RequestExit.v1")};unsigned shortcuts{};
    okuread::prototype::ShortcutRegistration registration;
    Handle instance,stop_event{CreateEventW(nullptr,TRUE,FALSE,nullptr)};
    std::thread wake_thread;std::atomic<std::shared_ptr<Document>> reader;std::unique_ptr<CompositionPacer> pacer;std::unique_ptr<Broker> broker;
    okuread::native_ui::VirtualDesktopFollower desktop_follower;
    std::uint64_t pending_desktop{};
    std::optional<DocumentPlacement> document_place; // Where the person left Read document, this session.
    std::filesystem::path menu_image; // Private design evidence only.
    // The tray repeats the strip's state, because the strip can be hidden.
    std::wstring tray_shown;bool tray_pending{},tray_anchored{},menu_point_known{};POINT menu_point{};
    [[nodiscard]] std::wstring tray_line() const{return tray_status(app->workflow,app->auto_refresh.enabled(),app->preparation.opened());}
    [[nodiscard]] std::wstring tray_text() const{
        return tray_tip(app->workflow,app->auto_refresh.enabled(),app->preparation.opened(),shortcuts,app->preferences.shortcuts);
    }
    // Called for every new status line. It only starts a timer, so the shell is
    // never called from inside a read or its publication.
    void tray_changed(){if(tray && !tray_pending){tray_pending=true;SetTimer(root,10,300,nullptr);}}
    void tray_refresh(){
        tray_pending=false;if(!tray)return;
        const auto text=tray_text();if(text==tray_shown)return;
        NOTIFYICONDATAW n{sizeof(n)};n.hWnd=root;n.uID=1;n.uFlags=NIF_TIP|NIF_SHOWTIP;wcsncpy_s(n.szTip,text.c_str(),_TRUNCATE);
        if(Shell_NotifyIconW(NIM_MODIFY,&n))tray_shown=text;
    }
    explicit Runtime(Config value,HANDLE event):config(std::move(value)),instance(event){}
    ~Runtime(){
        desktop_follower.stop();
        if(app)app->hooks={}; // No callback may outlive this runtime during HWND destruction.
        if(stop_event)SetEvent(stop_event.value);if(wake_thread.joinable())wake_thread.join();
        remove_tray();registration.stop([this](unsigned id){release_shortcut(id);});if(!config.isolated && root)WTSUnRegisterSessionNotification(root);
        broker.reset();pacer.reset();reader.store(nullptr);
    }
    void remove_tray() noexcept{if(tray){NOTIFYICONDATAW n{sizeof(n)};n.hWnd=root;n.uID=1;Shell_NotifyIconW(NIM_DELETE,&n);tray=false;}}
    void add_tray(){
        if(config.isolated)return;
        // NIF_SHOWTIP: version 4 icons show no standard tooltip without it.
        NOTIFYICONDATAW n{sizeof(n)};n.hWnd=root;n.uID=1;n.uFlags=NIF_MESSAGE|NIF_ICON|NIF_TIP|NIF_SHOWTIP;
        const auto text=tray_text();
        n.uCallbackMessage=tray_message;n.hIcon=app_icon(GetSystemMetrics(SM_CXSMICON),GetSystemMetrics(SM_CYSMICON));wcsncpy_s(n.szTip,text.c_str(),_TRUNCATE);
        tray=Shell_NotifyIconW(NIM_ADD,&n)!=FALSE;tray_shown=tray?text:std::wstring{};tray_anchored=false;
        if(tray){n.uVersion=NOTIFYICON_VERSION_4;tray_anchored=Shell_NotifyIconW(NIM_SETVERSION,&n)!=FALSE;}
    }
    static UINT modifiers(Shortcut key) noexcept {
        using enum okuread::prototype::ShortcutModifiers;
        switch(key.modifiers){
        case control_alt:return MOD_CONTROL|MOD_ALT;
        case control_alt_shift:return MOD_CONTROL|MOD_ALT|MOD_SHIFT;
        case control_shift:return MOD_CONTROL|MOD_SHIFT;
        }
        return 0;
    }
    bool acquire_shortcut(unsigned id,Shortcut key) const noexcept {
        if(config.isolated)return !GetPropW(root,L"OkuRead.Test.RefuseShortcut");
        return RegisterHotKey(root,static_cast<int>(id),modifiers(key)|MOD_NOREPEAT,key.key)!=FALSE;
    }
    void release_shortcut(unsigned id) const noexcept {
        if(!config.isolated)UnregisterHotKey(root,static_cast<int>(id));
    }
    ShortcutChange change_shortcuts(const ShortcutSet& keys,std::optional<unsigned> selected){
        const auto result=registration.change(app->preferences.shortcuts,keys,selected,
            [this](unsigned id,Shortcut key){return acquire_shortcut(id,key);},
            [this](unsigned id){release_shortcut(id);},
            [&]{
                try{
                    auto next=app->preferences;next.shortcuts=keys;
                    const auto path=settings_path(config);
                    if(path.empty())return config.isolated;
                    return save_settings(path,next);
                }catch(...){return false;}
            });
        if(result.error==okuread::prototype::ShortcutError::none){
            app->preferences.shortcuts=keys;
            shortcuts=result.registered;
            SetPropW(root,L"OkuRead.App.Shortcuts",reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(shortcuts)));
            app->shortcut_hints(shortcuts);
            tray_changed();
        }
        return result;
    }
    void new_reader(){const auto next=std::make_shared<Document>(root,config.isolated,document_default_points,module_directory());next->place(document_place);reader.store(next);}
    void ready(HWND window){
        root=window;
#if defined(OKUREAD_INSTALLED_LAYOUT) && defined(OKUREAD_WIN_GET_UPDATES)
        if(!config.isolated && config.fixture.empty() && !config.screenshots && !config.diagnostics)
            app->updater.check(root);
#endif
        const auto text_scale=static_cast<int>(reinterpret_cast<UINT_PTR>(GetPropW(root,L"OkuReadLines.ControlScalePercent")));
        document_default_points=std::clamp(MulDiv(document_default_size,text_scale,100),document_min_size,document_max_size);
        document_points=document_default_points;
        new_reader();
        if(config.isolated)private_watch_toolbar(root);
        // Reading-host and line roots have system menus too; record them like the strip's.
        okuread::reading_fixture::native::menu_exposure_hook.store(+[]() noexcept{capture_exposure().note(CaptureExposure::menu);});
        pacer=std::make_unique<CompositionPacer>([]{return SUCCEEDED(DwmFlush());});
        broker=std::make_unique<Broker>(root,module_directory(),config.fixture,config.budget,std::chrono::milliseconds(config.timeout),
            [this]{const auto view=reader.load();return view && view->hide_and_wait();},config.keep_models,!app->capture_blocked && !config.startup && (config.fixture.empty() || config.preload),
            [this]{
                // Private fault injection cannot be enabled on the input
                // desktop. Product requests always execute the real barrier.
                if(config.isolated){
                    const auto delay=std::min<UINT_PTR>(500,reinterpret_cast<UINT_PTR>(GetPropW(root,L"OkuRead.Test.CaptureBarrierDelay")));
                    if(delay){SetPropW(root,L"OkuRead.Test.CaptureBarrierEntered",reinterpret_cast<HANDLE>(1));Sleep(static_cast<DWORD>(delay));}
                    if(GetPropW(root,L"OkuRead.Test.FailCaptureBarrier"))return false;
                }
                wchar_t timing_flag[2]{};
                if(config.isolated && GetEnvironmentVariableW(L"OKUREAD_TEST_DWM_TIMING",timing_flag,2)==1 && timing_flag[0]==L'1'){
                    DWM_TIMING_INFO info{};info.cbSize=sizeof(info);const auto hr=DwmGetCompositionTimingInfo(nullptr,&info);
                    SetPropW(root,L"OkuRead.Latency.DwmTimingAvailable",reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(SUCCEEDED(hr))));
                    if(SUCCEEDED(hr)){
                        LARGE_INTEGER frequency{};QueryPerformanceFrequency(&frequency);
                        const auto period=static_cast<UINT_PTR>(info.qpcRefreshPeriod*1000000/frequency.QuadPart);
                        const auto compose=info.rateCompose.uiDenominator?static_cast<UINT_PTR>(1000ULL*info.rateCompose.uiNumerator/info.rateCompose.uiDenominator):0;
                        SetPropW(root,L"OkuRead.Latency.DwmRefreshPeriodUs",reinterpret_cast<HANDLE>(period));
                        SetPropW(root,L"OkuRead.Latency.DwmComposeMilliHz",reinterpret_cast<HANDLE>(compose));
                    }
                }
                wchar_t private_hide[2]{};
                const bool hide=config.isolated && GetEnvironmentVariableW(L"OKUREAD_TEST_BARRIER_HIDE_STRIP",private_hide,2)==1 && private_hide[0]==L'1' && IsWindowVisible(root);
                if(hide)ShowWindow(root,SW_HIDE);
                // Every own window was verified excluded before this request
                // was queued, and every own window is excluded before its
                // first show. DwmFlush only adds an ordering boundary after a
                // recorded exposure (screenshot testing, affinity changes,
                // menus, settings, screenshot-mode document). Without one, the
                // last successful flush already composed the excluded state.
                // Backpressure: finish composing the previous publication
                // (its background flush) before this capture, so capture and
                // OCR never compete with DWM draining it.
                const auto pacing=std::chrono::steady_clock::now();
                const bool settled=!pacer || pacer->settle(std::chrono::milliseconds(5000));
                SetPropW(root,L"OkuRead.Latency.PaceWaitUs",reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now()-pacing).count())));
                SetPropW(root,L"OkuRead.Latency.PaceTimeout",reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(!settled)));
                // Fail closed: the previous publication is still being composed,
                // so this read must not capture. The broker reports the failure
                // and the retained snapshot stays.
                if(!settled){if(hide)ShowWindow(root,SW_SHOWNOACTIVATE);return false;}
                wchar_t always_flag[2]{};
                const bool always=GetEnvironmentVariableW(L"OKUREAD_TEST_ALWAYS_COMPOSITION_FLUSH",always_flag,2)==1 && always_flag[0]==L'1';
                auto& exposure=capture_exposure();const auto seen=exposure.current();
                const bool needed=always || hide || !exposure.composed(seen);
                const bool flushed=!needed || SUCCEEDED(DwmFlush());
                if(needed && flushed)exposure.flushed(seen);
                SetPropW(root,L"OkuRead.Latency.CaptureBarrierFlushes",reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(needed)));
                SetPropW(root,L"OkuRead.Latency.CaptureExposureSource",reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(exposure.last_source())));
                if(hide)ShowWindow(root,SW_SHOWNOACTIVATE);
                if(config.isolated && GetPropW(root,L"OkuRead.Test.CaptureDrainHold")){
                    SetPropW(root,L"OkuRead.Test.CaptureDrainEntered",reinterpret_cast<HANDLE>(1));
                    const auto until=GetTickCount64()+5000;
                    while(GetPropW(root,L"OkuRead.Test.CaptureDrainHold") && GetTickCount64()<until)Sleep(1);
                }
                return flushed;
            },app->preferences.retention(),config.isolated?std::chrono::milliseconds(config.timeout):okuread::native_app::maximum_preparation,app->preferences.extra_models,
            config.fixture.empty()?static_cast<unsigned>(app->preferences.ocr_engine):0U);
        if(config.isolated)SetPropW(root,L"OkuRead.Test.BackendAvailabilityMessage",reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(backend_availability_message)));
        {
            const auto initial_override=config.isolated?static_cast<unsigned>(reinterpret_cast<UINT_PTR>(GetPropW(root,L"OkuRead.Test.AvailableBackends"))):0U;
            app->ocr_engines_available(initial_override?(initial_override&okuread::prototype::all_ocr_engines_mask):broker->available_backends());
        }
        registration.start(app->preferences.shortcuts,[this](unsigned id,Shortcut key){return acquire_shortcut(id,key);});
        shortcuts=registration.mask();
        if(!config.isolated){
            WTSRegisterSessionNotification(root,NOTIFY_FOR_THIS_SESSION);add_tray();
            // After the tray icon: Minimize names only a way back that exists.
            app->tray_available=tray;app->shortcut_hints(shortcuts);
            desktop_follower.start(root);
            if(config.startup && (!tray || shortcuts!=all_shortcuts_mask))app->start_hidden=false;
        }
        SetPropW(root,L"OkuRead.App.Native",reinterpret_cast<HANDLE>(1));
        if(okuread::prototype::owner_latency_run()){SetPropW(root,L"OkuRead.Latency.OwnerMode",reinterpret_cast<HANDLE>(1));SetWindowTextW(root,L"OkuRead - latency measurement");}
        SetPropW(root,L"OkuRead.App.Shortcuts",reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(shortcuts)));
        SetPropW(root,L"OkuRead.App.KeepModels",reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(config.keep_models)));
        SetPropW(root,L"OkuRead.App.Private",reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(config.isolated)));
        SetPropW(root,L"OkuRead.App.Diagnostics",reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(config.diagnostics)));
        SetPropW(root,L"OkuRead.App.StartedAtSignIn",reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(config.startup)));
        const auto wait_event=instance.value,stop=stop_event.value;
        wake_thread=std::thread([this,wait_event,stop]{const HANDLE events[]{stop,wait_event};while(WaitForMultipleObjects(2,events,FALSE,INFINITE)==WAIT_OBJECT_0+1)PostMessageW(root,wake_message,0,0);});
        if(!config.isolated && shortcuts!=all_shortcuts_mask){
            std::wstring unavailable;
            for(const auto& row:okuread::prototype::shortcut_rows)if(!shortcut_registered(shortcuts,row.id)){
                if(!unavailable.empty())unavailable+=L", ";
                unavailable+=shortcut_of(app->preferences.shortcuts,row.id).chord();
            }
            app->announce(L"Shortcut unavailable: "+unavailable+L". Change it in Settings, Keyboard shortcuts.");
        }
        if(!config.isolated && !tray)app->announce(shortcut_registered(shortcuts,ShortcutAction::show_controls)?L"The tray icon is unavailable. Use "+shortcut_of(app->preferences.shortcuts,ShortcutAction::show_controls).chord()+L" for controls or Quit here to exit."
                                                                     :L"The tray icon is unavailable. Use Quit here to exit.");
    }
    // Auto refresh never replaces a document somebody opened to read.
    void document_open(bool value){document_wanted=value;app->pause_auto(okuread::native_ui::AutoRefreshPolicy::Pause::document,value);}
    void resize_document(int points){
        document_points=std::clamp(points,document_min_size,document_max_size);
        if(const auto view=reader.load())view->set_points(document_points);
    }
    [[nodiscard]] bool document_dark() const noexcept{return !app->style.palette.high_contrast && okuread::native_ui::luminance(app->style.palette.window)<0.5;}
    [[nodiscard]] bool document_high_contrast() const noexcept{return app->style.palette.high_contrast;}
    // The summary line's "read at" time: first seen at publication, kept for
    // every reopen of the same snapshot (Opus, round 2).
    std::uint64_t facts_generation{},facts_time{};
    DocumentFacts facts(const okuread::prototype::WorkflowSnapshot& snapshot){
        if(snapshot.token.request!=facts_generation){
            FILETIME now{};GetSystemTimeAsFileTime(&now);
            facts_generation=snapshot.token.request;facts_time=(std::uint64_t(now.dwHighDateTime)<<32)|now.dwLowDateTime;
        }
        // After a failed read the document shows the earlier text and says so.
        // The reader's place is kept for this same snapshot only (Opus, round 4).
        const bool same=place_generation==snapshot.token.request;
        DocumentFacts value{snapshot.words,snapshot.lines,facts_time,app->workflow.state()==okuread::prototype::WorkflowState::error};
        value.text_scale=control_scale();value.failure=app->workflow.failure();value.quiet_capture=!app->screenshot_testing;
        if(same){value.caret=place_caret;value.top=place_top;}
        return value;
    }
    // The document's controls follow the strip's text scale, not its reading size.
    [[nodiscard]] int control_scale() const noexcept{
        const auto scale=static_cast<int>(reinterpret_cast<UINT_PTR>(GetPropW(root,L"OkuReadLines.ControlScalePercent")));
        return std::clamp(scale?scale:100,100,225);
    }
    std::uint64_t place_generation{};std::uint32_t place_caret{},place_top{};
    bool document_resume{}; // Read document was open, or asked for, when Pause hid it.
    // A read that ends with no snapshot text (nothing found, or failed with no
    // earlier text) keeps Read document open with the strip's own line, rather
    // than closing it without a word. Each notice is its own document generation,
    // apart from request numbers.
    // A notice keeps its generation and time until the next read is published,
    // so Read document pressed again focuses it instead of restarting it.
    std::uint64_t notice_serial{},notice_epoch{},notice_shown_epoch{~0ULL},notice_time{};
    [[nodiscard]] bool notice_due() const noexcept{
        const auto state=app->workflow.state();
        return !app->workflow.snapshot() && (state==okuread::prototype::WorkflowState::empty || state==okuread::prototype::WorkflowState::error);
    }
    void show_notice(bool activate){
        const auto view=reader.load();if(!view)return;
        if(notice_shown_epoch!=notice_epoch){
            FILETIME now{};GetSystemTimeAsFileTime(&now);
            notice_time=(std::uint64_t(now.dwHighDateTime)<<32)|now.dwLowDateTime;++notice_serial;notice_shown_epoch=notice_epoch;
        }
        DocumentFacts value{0,0,notice_time};
        value.no_text=true;value.text_scale=control_scale();value.stale=app->workflow.state()==okuread::prototype::WorkflowState::error;value.failure=app->workflow.failure();value.quiet_capture=!app->screenshot_testing;
        view->show(app->workflow.brief(),(1ULL<<63)|notice_serial,app->screenshots,document_points,activate,document_dark(),document_high_contrast(),value);
    }
    void show_document(){
        if(app->workflow.paused()){
            // Resume opens what was asked for, at the same place.
            if(app->workflow.snapshot())document_resume=true;
            app->show_controls();app->announce(L"Paused · Resume to read");return;
        }
        if(const auto* snapshot=app->workflow.snapshot()){
            document_open(true);
            // An automatic read already running would replace this text at once.
            // Publication opens the settled document, whether that read succeeds or fails.
            if(app->busy && app->auto_request){document_focus=true;return;}
            if(const auto view=reader.load())view->show(snapshot->text,snapshot->token.request,app->screenshots,document_points,true,document_dark(),document_high_contrast(),facts(*snapshot));
        }else if(app->busy && app->workflow.overlay_open()){
            // The first read is running: Read document opens when it ends.
            document_open(true);document_focus=true;app->announce(L"Reading the screen · Read document opens when done");
        }else if(app->workflow.overlay_open() && notice_due()){
            document_open(true);show_notice(true);
        }else{app->show_controls();app->announce(L"Nothing read yet · Refresh to read");}
    }
    // A read finishing never takes focus from another app the person moved to.
    [[nodiscard]] static bool okuread_in_front() noexcept{
        const auto front=GetForegroundWindow();if(!front)return true;
        DWORD pid{};GetWindowThreadProcessId(front,&pid);if(pid==GetCurrentProcessId())return true;
        wchar_t name[64]{};GetClassNameW(front,name,64);return std::wstring_view(name)==L"OkuReadNativeDocument-v1";
    }
    // The capture policy changed from Settings (decision 0025). An open Read document
    // follows it without taking focus from Settings.
    void capture_changed(){
        if(!document_wanted || app->workflow.paused())return;
        const auto view=reader.load();if(!view)return;
        if(const auto* snapshot=app->workflow.snapshot())view->show(snapshot->text,snapshot->token.request,app->screenshots,document_points,false,document_dark(),document_high_contrast(),facts(*snapshot));
        else if(app->workflow.overlay_open() && notice_due())show_notice(false);
    }
    void published(){
        ++notice_epoch;
        if(document_focus && !okuread_in_front())document_focus=false;
        if(const auto* snapshot=app->workflow.snapshot())(void)facts(*snapshot);
        if(app->workflow.paused())return;
        if(document_wanted){if(const auto view=reader.load()){
            if(const auto* snapshot=app->workflow.snapshot())view->show(snapshot->text,snapshot->token.request,app->screenshots,document_points,document_focus,document_dark(),document_high_contrast(),facts(*snapshot));
            else if(app->workflow.overlay_open() && notice_due())show_notice(document_focus);
            else{document_open(false);view->hide();}}}
        document_focus=false;
        if(config.diagnostics)std::fprintf(stderr,"{\"event\":\"native_app_snapshot\",\"request\":%llu,\"words\":%u,\"text_saved\":false}\n",
            static_cast<unsigned long long>(app->workflow.snapshot()?app->workflow.snapshot()->token.request:0),app->workflow.snapshot()?app->workflow.snapshot()->words:0);
    }
    void command(unsigned action,bool desktop_checked=false){
        // Closing cancels immediately. An opening toggle stays a toggle while
        // queued so it resolves against the current session on delivery.
        if(action==Menu::toggle && app->workflow.toggle_action()==okuread::prototype::WorkflowCommand::close_overlay){
            app->close_overlay();
            return;
        }
        if(!config.isolated && !desktop_checked &&
           (action==Menu::controls || action==Menu::settings || action==Menu::document || action==Menu::read ||
             action==Menu::toggle) && desktop_follower.command(action))return;
        switch(action){
        case Menu::toggle:
        case Menu::read:{DWORD foreground_pid{};GetWindowThreadProcessId(GetForegroundWindow(),&foreground_pid);const auto view=reader.load();document_focus=view && view->owns(foreground_pid);app->refresh_request();break;}
        case Menu::controls:app->show_controls();break;
        case Menu::document:app->close_settings(false);show_document();break;
        case Menu::hold:app->set_mode(!app->workflow.hold_clicks());break;
        case Menu::settings:if(!app->flyout.opened())app->show_controls();app->open_settings();break;
        case Menu::auto_refresh:app->set_auto_refresh(!app->auto_refresh.enabled());break;
        case Menu::show_text:app->set_show_text(!app->show_drawings);break;
        case Menu::pause:app->toggle_pause();break;
        case Menu::options:menu(true);break;
        case Menu::keep:config.keep_models=!config.keep_models;broker->residency(config.keep_models);SetPropW(root,L"OkuRead.App.KeepModels",reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(config.keep_models)));app->announce(config.keep_models?L"GPU models stay ready. Capture and OCR run only when requested.":L"GPU models are released after each read. Capture and OCR run only when requested.");break;
        case Menu::screenshots:
            if(!config.isolated && !config.screenshots && !config.diagnostics)break;
            app->screenshot_testing=true;app->screenshots_allowed(!app->screenshots);
            SetPropW(root,L"OkuRead.App.ScreenshotsShared",nullptr);if(document_wanted)show_document();app->announce(app->screenshots?L"Screenshot testing enabled. OkuRead saves no images or recognized text.":L"Screenshot testing disabled. OkuRead windows are excluded from capture.");break;
        case Menu::larger:resize_document(document_points+document_size_step);break;
        case Menu::smaller:resize_document(document_points-document_size_step);break;
        case Menu::quit:app->close_overlay(true);break;
        default:break;
        }
    }
    void shortcut(WPARAM id,LPARAM detail){
        const auto bit=registration.action(static_cast<unsigned>(id));
        if(!bit)return;
        const auto key=app->preferences.shortcuts[*bit];
        // An old WM_HOTKEY may still be queued after an ID has been reused.
        const auto pressed=static_cast<UINT>(LOWORD(detail)) & ~static_cast<UINT>(MOD_NOREPEAT);
        if((!config.isolated || detail) && (HIWORD(detail)!=key.key || pressed!=modifiers(key)))return;
        command(shortcut_commands.at(*bit));
    }
    void menu(bool desktop_checked=false){
        if(!config.isolated && !desktop_checked && desktop_follower.command(Menu::options))return;
        const auto popup=CreatePopupMenu();require(popup!=nullptr,"Options menu unavailable.");
        const auto item=[&](unsigned id,const std::wstring& text,UINT flags=MF_STRING){AppendMenuW(popup,flags,id,text.c_str());};
        // Tray and Settings share the display order. Derive each menu ID
        // from the same action that dispatches the registered shortcut.
        namespace labels=okuread::prototype::workflow_labels;
        const auto advanced=CreatePopupMenu();require(advanced!=nullptr,"Advanced menu unavailable.");
        AppendMenuW(popup,MF_STRING|MF_DISABLED,0,tray_menu_status(tray_line()).c_str());
        AppendMenuW(popup,MF_SEPARATOR,0,nullptr);
        for(const auto& row:okuread::prototype::shortcut_rows) {
            const auto action=row.id;
            if(action==ShortcutAction::auto_refresh)AppendMenuW(popup,MF_SEPARATOR,0,nullptr);
            if(action==ShortcutAction::settings && (config.isolated || config.screenshots || config.diagnostics))
                item(Menu::screenshots,L"Allow screens&hots for testing",MF_STRING|(app->screenshots?MF_CHECKED:0));
            std::wstring text=row.menu_text;
            if(action==ShortcutAction::toggle_overlay && app->workflow.overlay_open())text=L"Turn overlay &off";
            if(action==ShortcutAction::show_controls && app->preparation.opened())text=L"Show setup &controls";
            if(action==ShortcutAction::pause && app->workflow.paused())text=labels::resume.text;
            if(shortcut_registered(shortcuts,action))text+=L"\t"+shortcut_of(app->preferences.shortcuts,action).chord();
            const bool checked=(action==ShortcutAction::auto_refresh && app->auto_refresh.enabled()) ||
                               (action==ShortcutAction::click_through && !app->workflow.hold_clicks()) ||
                               (action==ShortcutAction::show_text && app->show_drawings);
            const auto parent=action==ShortcutAction::show_document?advanced:popup;
            AppendMenuW(parent,MF_STRING|(checked?MF_CHECKED:0),shortcut_commands.at(row.bit()),text.c_str());
        }
        AppendMenuW(advanced,MF_STRING|MF_GRAYED,0,(L"Models: "+app->models_text).c_str());
        // The same words and keys as the two buttons in Read document.
        AppendMenuW(advanced,MF_STRING,Menu::larger,L"&Larger text in Read document");
        AppendMenuW(advanced,MF_STRING,Menu::smaller,L"&Smaller text in Read document");
        AppendMenuW(popup,MF_POPUP,reinterpret_cast<UINT_PTR>(advanced),L"Ad&vanced");
        AppendMenuW(popup,MF_SEPARATOR,0,nullptr);item(Menu::quit,L"&Quit OkuRead");
        // A click or a double-click on the icon shows the controls: mark that item.
        SetMenuDefaultItem(popup,Menu::controls,FALSE);
        // Open at the icon (the shell's anchor) when it is known. A menu opened
        // from the keyboard must not appear wherever the mouse pointer was left.
        POINT point{};
        if(menu_point_known)point=menu_point;else GetCursorPos(&point);
        menu_point_known=false;
        SetForegroundWindow(root);
        capture_exposure().note(CaptureExposure::tray); // The tray menu is not a capture-excluded window.
        const auto selected=TrackPopupMenuEx(popup,TPM_RETURNCMD|TPM_RIGHTBUTTON,point.x,point.y,root,nullptr);DestroyMenu(popup);
        capture_exposure().note(CaptureExposure::tray);
        PostMessageW(root,WM_NULL,0,0);if(selected)command(selected);
    }
    // Display a registered button's hint on the pointer-free test desktop.
    void private_hint(int button_id){
        if(!app->hints)return;
        TOOLINFOW tool{};
        tool.cbSize=TTTOOLINFOW_V2_SIZE;tool.hwnd=root;
        tool.uFlags=TTF_TRACK|TTF_ABSOLUTE|TTF_IDISHWND;tool.uId=reinterpret_cast<UINT_PTR>(root);
        if(RemovePropW(root,L"OkuRead.Test.HintShown")){
            SendMessageW(app->hints,TTM_TRACKACTIVATE,FALSE,reinterpret_cast<LPARAM>(&tool));
            SendMessageW(app->hints,TTM_DELTOOLW,0,reinterpret_cast<LPARAM>(&tool));
        }
        const auto button=GetDlgItem(root,button_id);
        if(!button_id || !button)return;
        tool.lpszText=LPSTR_TEXTCALLBACKW;
        tool.lParam=reinterpret_cast<LPARAM>(button);
        if(!SendMessageW(app->hints,TTM_ADDTOOLW,0,reinterpret_cast<LPARAM>(&tool)))return;
        RECT anchor{};GetWindowRect(button,&anchor);
        SendMessageW(app->hints,TTM_TRACKPOSITION,0,MAKELPARAM(anchor.left,anchor.bottom));
        SendMessageW(app->hints,TTM_TRACKACTIVATE,TRUE,reinterpret_cast<LPARAM>(&tool));
        RECT tip{};GetWindowRect(app->hints,&tip);
        MONITORINFO monitor{sizeof(monitor)};
        if(GetMonitorInfoW(MonitorFromWindow(root,MONITOR_DEFAULTTONEAREST),&monitor)){
            const auto& work=monitor.rcWork;
            const auto x=std::clamp<int>(anchor.left,work.left,std::max<int>(work.left,work.right-(tip.right-tip.left)));
            const auto y=anchor.bottom+(tip.bottom-tip.top)<=work.bottom?anchor.bottom:std::max<LONG>(work.top,anchor.top-(tip.bottom-tip.top));
            SendMessageW(app->hints,TTM_TRACKPOSITION,0,MAKELPARAM(x,y));
        }
        SetPropW(root,L"OkuRead.Test.HintShown",reinterpret_cast<HANDLE>(1));
    }
    bool message(UINT message,WPARAM wp,LPARAM lp){
        namespace updates = okuread::native_ui::updates;
        if(message==updates::ready_message){
            if(auto version=app->updater.take_offer())app->offer_update(*version);
            return true;
        }
        if(message==updates::finished_message){
            if(auto result=app->updater.take_result())app->update_finished(*result);
            return true;
        }
        if(message==WM_TIMER && wp==updates::retry_timer){
            KillTimer(root,updates::retry_timer);
            if(app->update_pending)app->ask_update();
            return true;
        }
        if(config.isolated && message==WM_APP+203){
            app->offer_update({1,2,345});
            return true;
        }
        if(request_exit && message==request_exit){app->close_overlay(true);return true;}
        if(message==document_exposure_message){capture_exposure().note(CaptureExposure::document_menu);return true;} // Extra flushes only.
        if(!config.isolated && message==okuread::native_ui::desktop_depart_message){
            if(!desktop_follower.prepare(wp))return true;
            if(!app->leave_virtual_desktop()){
                pending_desktop=wp;SetTimer(root,5,25,nullptr);return true;
            }
            desktop_follower.prepared(wp);return true;
        }
        if(!config.isolated && message==WM_TIMER && wp==5){KillTimer(root,5);PostMessageW(root,okuread::native_ui::desktop_depart_message,static_cast<WPARAM>(pending_desktop),0);return true;}
        if(!config.isolated && message==okuread::native_ui::desktop_arrive_message){
            if(desktop_follower.accepts(wp))app->enter_virtual_desktop();return true;
        }
        if(!config.isolated && message==okuread::native_ui::desktop_command_message){
            if(desktop_follower.accepts_command(static_cast<std::uint64_t>(lp))){
                if(app->desktop_changing)(void)desktop_follower.command(static_cast<unsigned>(wp));
                else command(static_cast<unsigned>(wp),true);
            }return true;
        }
        if(config.isolated && message==WM_APP+167){
            if(wp==0)app->leave_virtual_desktop();else app->enter_virtual_desktop();return true;
        }
        if(message==model_preparation_message){if(const auto update=broker->take_preparation())app->preparation_update(update->token,update->progress);return true;}
        if(message==okuread::native_ui::preparation_cancel_message){app->cancel_preparation();return true;}
        if(message==okuread::native_ui::preparation_focus_strip_message){app->focus_strip_from_setup();return true;}
        if(message==model_residency_message && wp<=2){app->model_location(static_cast<unsigned>(wp));return true;}
        if(message==backend_availability_message){
            const auto override_mask=config.isolated?static_cast<unsigned>(reinterpret_cast<UINT_PTR>(GetPropW(root,L"OkuRead.Test.AvailableBackends"))):0U;
            const auto mask=override_mask?(override_mask&okuread::prototype::all_ocr_engines_mask)
                :(broker?broker->available_backends():okuread::prototype::default_ocr_engines_mask);
            app->ocr_engines_available(mask);
            return true;
        }
        if(message==model_preload_message){
            // A delayed idle announcement must not replace an active read,
            // retained snapshot or failure status. All accessibility events
            // remain on this UI thread.
            if(config.keep_models && !app->workflow.overlay_open())
                app->announce(wp?L"Models ready · Refresh to read":L"Press Refresh to read the screen");
            SetPropW(root,L"OkuRead.App.PreloadAnnounced",reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(wp?2:3)));return true;
        }
        if(message==WM_APP+191 && broker){
            if(app->auto_refresh.armed() && app->automatic_start_allowed())broker->scheduled_hint();
            return true;
        }
        if(message==taskbar_created){tray=false;add_tray();app->tray_available=tray;app->shortcut_hints(app->shortcut_mask);return true;}
        // Private tests only: which shortcuts Windows registered, and whether there is a tray icon.
        if(config.isolated && message==WM_APP+168){
            shortcuts=static_cast<unsigned>(wp)&all_shortcuts_mask;app->tray_available=lp!=0;app->shortcut_hints(shortcuts);
            registration.stop([](unsigned){});
            registration.start(app->preferences.shortcuts,[this](unsigned id,Shortcut){return (shortcuts&(1U<<(id-1)))!=0;});
            SetPropW(root,L"OkuRead.App.Shortcuts",reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(shortcuts)));return true;
        }
        if(config.isolated && message==WM_APP+169 && wp<okuread::prototype::workflow_failure_count){
            // Measure the real stock status child for all failure causes without starting a read.
            const auto line=okuread::prototype::failure_line(static_cast<okuread::prototype::WorkflowFailure>(wp),lp!=0);
            app->set_status(line,false);
            RECT area{};GetClientRect(app->status,&area);
            const auto dc=GetDC(app->status);
            unsigned rows{};
            {
                okuread::native_ui::GdiPick font(dc,app->style.font);
                const auto extent=okuread::native_ui::text_extent(dc,line,area.right);
                const auto row=okuread::native_ui::text_extent(dc,L"M").cy;
                if(row>0 && extent.cx<=area.right && extent.cy<=area.bottom)rows=static_cast<unsigned>(extent.cy/row);
            }
            ReleaseDC(app->status,dc);
            SetPropW(root,L"OkuRead.Test.FailureRows",reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(rows)));return true;
        }
        if(message==wake_message){command(Menu::controls);return true;}
        if(message==WM_HOTKEY){shortcut(wp,lp);return true;}
        if(message==WM_TIMER && wp==10){KillTimer(root,10);tray_refresh();return true;}
        if(message==tray_message){const auto event=LOWORD(lp);
            if(event==WM_CONTEXTMENU || event==NIN_KEYSELECT || event==WM_RBUTTONUP){
                if(tray_anchored){menu_point={GET_X_LPARAM(wp),GET_Y_LPARAM(wp)};menu_point_known=true;}
                menu();
            }else if(event==NIN_SELECT || event==WM_LBUTTONDBLCLK)command(Menu::controls);return true;}
        if(message==document_moved_message){
            if(const auto view=reader.load();view && view->accepts(static_cast<DWORD>(wp),static_cast<std::uint64_t>(lp)))document_place=view->note_placement();
            return true;
        }
        if(message==document_size_smaller_message || message==document_size_larger_message || message==document_size_reset_message){
            if(const auto view=reader.load();view && view->accepts(static_cast<DWORD>(wp),static_cast<std::uint64_t>(lp))){
                if(message==document_size_reset_message)resize_document(document_default_points);
                else resize_document(document_points+(message==document_size_larger_message?document_size_step:-document_size_step));
            }
            return true;
        }
        if(message==document_closed_message || message==document_refresh_message){
            if(const auto view=reader.load();view && view->accepts(static_cast<DWORD>(wp),static_cast<std::uint64_t>(lp))){
                if(message==document_closed_message){document_open(false);app->close_overlay();}else{document_focus=true;app->refresh_request();}
            }return true;
        }
        if(message==document_place_message){
            // Posted by the document process: only a caret and a scroll position,
            // kept for the current snapshot alone and clamped by the document.
            const auto view=reader.load();const auto* snapshot=app->workflow.snapshot();
            const auto sender=static_cast<DWORD>(static_cast<std::uint64_t>(lp)>>32);const auto generation=static_cast<std::uint32_t>(lp);
            if(view && snapshot && generation==static_cast<std::uint32_t>(snapshot->token.request) && view->reported_by(sender,snapshot->token.request)){
                place_generation=snapshot->token.request;place_caret=static_cast<std::uint32_t>(wp);place_top=static_cast<std::uint32_t>(static_cast<std::uint64_t>(wp)>>32);
                // Private tests: the report count, and how many reads had started when it
                // arrived, so a test can show the place came before its Refresh's read.
                if(config.isolated){
                    SetPropW(root,L"OkuRead.Test.PlaceCaret",reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(place_caret)+1));
                    SetPropW(root,L"OkuRead.Test.PlaceReports",reinterpret_cast<HANDLE>(reinterpret_cast<UINT_PTR>(GetPropW(root,L"OkuRead.Test.PlaceReports"))+1));
                    SetPropW(root,L"OkuRead.Test.PlaceReadStarts",reinterpret_cast<HANDLE>(reinterpret_cast<UINT_PTR>(GetPropW(root,L"OkuRead.App.ReadStarts"))+1));
                }
            }
            return true;
        }
        if(message==WM_APP+136){document_open(false);new_reader();app->show_controls(false);app->announce(app->workflow.snapshot()?okuread::prototype::document_failed_line:okuread::prototype::document_failed_no_text_line);return true;}
        if(message==WM_WTSSESSION_CHANGE){
            if(wp==WTS_SESSION_LOCK || wp==WTS_SESSION_LOGOFF){desktop_follower.suspend(true);app->close_overlay();(void)app->workflow.invalidate(okuread::prototype::WorkflowInvalidation::session_unavailable);app->announce(app->workflow.brief());}
            else if(wp==WTS_SESSION_UNLOCK){(void)app->workflow.desktop_restored();desktop_follower.suspend(false);app->announce(app->workflow.brief());}return true;
        }
        if(message==WM_POWERBROADCAST){
            if(wp==PBT_APMSUSPEND){desktop_follower.suspend(true);app->close_overlay();(void)app->workflow.invalidate(okuread::prototype::WorkflowInvalidation::session_unavailable);app->announce(app->workflow.brief());}
            else if(wp==PBT_APMRESUMEAUTOMATIC || wp==PBT_APMRESUMESUSPEND){(void)app->workflow.desktop_restored();desktop_follower.suspend(false);app->announce(app->workflow.brief());}return true;
        }
        if(config.isolated && message==WM_APP+150){command(static_cast<unsigned>(wp));return true;}
        if(config.isolated && message==WM_APP+184){
            // Observe the cursor chosen on our window thread without moving
            // the pointer or giving the private desktop physical input.
            const auto target=reinterpret_cast<HWND>(wp);
            if(GetWindowThreadProcessId(target,nullptr)==GetCurrentThreadId()){
                const auto previous=SetCursor(LoadCursorW(nullptr,IDC_ARROW));
                SendMessageW(target,WM_SETCURSOR,wp,lp);
                const auto cursor=SetCursor(previous);
                SetPropW(root,L"OkuRead.Test.HandCursor",reinterpret_cast<HANDLE>(
                    static_cast<UINT_PTR>(cursor==LoadCursorW(nullptr,IDC_HAND)?1:2)));
            }
            return true;
        }
        if(config.isolated && message==WM_APP+161 && wp<=4){app->test_retained_action=static_cast<unsigned>(wp);return true;}
        if(config.isolated && message==WM_APP+156){
            // A posted private sample runs between UI callbacks, rather than
            // counting the DC, bitmap, pen and brush owned by a live paint.
            // Flush completed deletes; retained handles remain counted.
            GdiFlush();
            SetPropW(root,L"OkuRead.Test.ResourceGdi",reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(GetGuiResources(GetCurrentProcess(),GR_GDIOBJECTS))));
            SetPropW(root,L"OkuRead.Test.ResourceUser",reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(GetGuiResources(GetCurrentProcess(),GR_USEROBJECTS))));
            SetPropW(root,L"OkuRead.Test.ResourceSample",reinterpret_cast<HANDLE>(wp));return true;
        }
        if(config.isolated && message==private_paint_message && wp==1004){private_paint(root,1004);return true;}
        if(config.isolated && message==WM_TIMER && wp==9){
            // Private design evidence: the open tray menu prints itself, then closes.
            KillTimer(root,9);
            if(private_menu_image(FindWindowW(L"#32768",nullptr),menu_image))SetPropW(root,L"OkuRead.Test.ImageSaved",reinterpret_cast<HANDLE>(1));
            EndMenu();return true;
        }
        if(config.isolated && message==private_image_message && wp==4){private_hint(static_cast<int>(lp));return true;}
        if(config.isolated && message==private_image_message && wp==3 && !config.image_directory.empty()){
            menu_image=std::filesystem::path(config.image_directory)/(L"ui-"+std::to_wstring(static_cast<unsigned>(lp))+L"-menu.bmp");
            SetTimer(root,9,250,nullptr);menu(true);KillTimer(root,9);return true;
        }
        if(config.isolated && message==private_image_message && !config.image_directory.empty()){
            const auto target=wp==2?app->preparation.window():wp?app->flyout.window():root;
            if(target){private_window_image(target,std::filesystem::path(config.image_directory)/(L"ui-"+std::to_wstring(static_cast<unsigned>(lp))+(wp==2?L"-setup.bmp":wp?L"-settings.bmp":L"-toolbar.bmp")));SetPropW(root,L"OkuRead.Test.ImageSaved",reinterpret_cast<HANDLE>(1));}
            return true;
        }
        return false;
    }
    Application::RuntimeHooks hooks(){
        Application::RuntimeHooks h;
        h.ready=[this](HWND root_window){ready(root_window);};h.read=[this](okuread::RequestToken token,HWND source){broker->read(token,source);};
        h.cancel=[this]{if(broker)broker->cancel();};h.quit=[this]{remove_tray();};h.take=[this]{return broker->take();};
        h.stop_activation=[this]{desktop_follower.cancel_commands();};
        h.document=[this]{command(Menu::document);};h.published=[this]{if(pacer)pacer->request();published();};
        h.change_shortcuts=[this](const ShortcutSet& keys,std::optional<unsigned> selected){return change_shortcuts(keys,selected);};
        h.preferences=[this]{
            if(config.persist)(void)save_settings(settings_path(config),app->preferences);
            if(document_wanted && !app->workflow.paused() && !app->busy){
                if(const auto view=reader.load())
                    if(const auto* snapshot=app->workflow.snapshot())
                        view->show(snapshot->text,snapshot->token.request,app->screenshots,document_points,false,document_dark(),document_high_contrast(),facts(*snapshot));
            }
        };
        h.extra_models=[this](bool enabled){if(broker)broker->extra_models(enabled);};
        h.prefer_backend=[this](unsigned value){if(broker && config.fixture.empty())broker->prefer_backend(value);};
        h.available_backends=[this]{
            const auto override_mask=config.isolated?static_cast<unsigned>(reinterpret_cast<UINT_PTR>(GetPropW(root,L"OkuRead.Test.AvailableBackends"))):0U;
            if(override_mask)return override_mask&okuread::prototype::all_ocr_engines_mask;
            return broker?broker->available_backends():okuread::prototype::default_ocr_engines_mask;
        };
        h.capture_changed=[this]{capture_changed();};
        // Report an issue (decision 0027). The real runtime only: a private
        // desktop or fixture never reaches a capture.
        h.report_barrier=[this]{
            if(config.isolated)return false;
            // Drain the previous publication. The capture module then performs
            // its own bounded flush after verifying the exclusion policy.
            return !pacer || pacer->settle(std::chrono::milliseconds(2000));
        };
        // Read document follows the screenshot switch (decision 0025): while
        // screenshots are allowed a shown document could be in the pictures.
        h.report_document_capturable=[this]{
            if(!app->screenshots)return false;
            for(HWND window=FindWindowExW(nullptr,nullptr,L"OkuReadNativeDocument-v1",nullptr);window;
                window=FindWindowExW(nullptr,window,L"OkuReadNativeDocument-v1",nullptr))
                if(IsWindowVisible(window))return true;
            return false;
        };
        h.status_changed=[this]{tray_changed();};
        h.automatic_hint_allowed=[this](bool allowed){if(broker)broker->automatic_hint_allowed(allowed);};
        h.retention=[this](okuread::prototype::ModelRetention value,bool automatic){if(broker)broker->retention(value,automatic);};
        h.startup_enabled=[this]{return config.isolated?private_startup:StartupRegistration{}.enabled(module_directory()/L"oku_read.exe");};
        h.startup_changed=[this](bool enabled){
            if(config.isolated){if(GetPropW(root,L"OkuRead.Test.FailStartup"))return false;private_startup=enabled;SetPropW(root,L"OkuRead.App.StartWithWindows",reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(enabled)));return true;}
            return StartupRegistration{}.set(module_directory()/L"oku_read.exe",enabled);
        };
        h.hide_document=[this]{
            const bool paused=app->workflow.paused();const auto* snapshot=app->workflow.snapshot();
            // Only Pause keeps a document to bring back; Close, a desktop change
            // or anything else that hides it while not paused forgets it.
            document_resume=paused && snapshot && (document_resume || document_wanted);
            // A read hides the document and the result brings it back, text or not.
            const bool reading=app->workflow.overlay_open() && app->workflow.state()==okuread::prototype::WorkflowState::busy;
            if(paused || (!snapshot && !reading)){document_open(false);document_focus=false;}
            if(const auto view=reader.load())view->hide();};
        // Resume restores what Pause hid, Read document included, at the same
        // place. It takes focus only when the person resumed from OkuRead itself.
        // Refresh while paused also resumes; the read hides the document at once,
        // so it is only marked wanted and opens with the result: no document
        // process starts in front of a read.
        h.resumed=[this](bool reading){
            if(!std::exchange(document_resume,false))return;
            const auto* snapshot=app->workflow.snapshot();if(!snapshot)return;
            document_open(true);
            if(reading)return;
            DWORD foreground{};GetWindowThreadProcessId(GetForegroundWindow(),&foreground);
            if(const auto view=reader.load())view->show(snapshot->text,snapshot->token.request,app->screenshots,document_points,foreground==GetCurrentProcessId(),document_dark(),document_high_contrast(),facts(*snapshot));
        };
        h.owns=[this](DWORD pid){const auto view=reader.load();return view && view->owns(pid);};h.message=[this](UINT m,WPARAM w,LPARAM l){return message(m,w,l);};return h;
    }
};
}
int WINAPI wWinMain(HINSTANCE,HINSTANCE,PWSTR,int){
    Config config;int count{};auto** arguments=CommandLineToArgvW(GetCommandLineW(),&count);if(!arguments)return 2;
    try{for(int i=1;i<count;++i){const std::wstring_view arg(arguments[i]);
        if(arg==L"--private-app")config.isolated=true;else if(arg==L"--diagnostics")config.diagnostics=true;
        else if(arg==L"--private-close-publication")config.close_publication=true;else if(arg==L"--private-fail-visual")config.fail_visual=true;else if(arg==L"--private-close-targets")config.close_targets=true;else if(arg==L"--private-fail-target")config.fail_target=true;
        else if(arg==L"--private-pause-publication")config.pause_publication=true;
        else if(arg==L"--allow-screenshots")config.screenshots=true;else if(arg==L"--release-models")config.keep_models=false;
        else if(arg==L"--private-preload")config.preload=true;
        else if(arg==L"--startup")config.startup=true;
        else if(arg==L"--private-high-contrast")config.high_contrast=true;
        else if(arg==L"--private-settings-file" && i+1<count)config.settings_file=arguments[++i];
        else if(arg==L"--private-image-directory" && i+1<count)config.image_directory=arguments[++i];
        else if(arg==L"--private-appearance" && i+1<count)config.appearance=arguments[++i];
        else if(arg==L"--private-auto-interval-ms" && i+1<count)config.auto_interval=static_cast<unsigned>(std::stoul(arguments[++i]));
        else if(arg==L"--private-work-area" && i+2<count){config.work_width=static_cast<unsigned>(std::stoul(arguments[++i]));config.work_height=static_cast<unsigned>(std::stoul(arguments[++i]));}
        else if(arg==L"--vram-budget-mib" && i+1<count)config.budget=static_cast<unsigned>(std::stoul(arguments[++i]));
        else if(arg==L"--control-scale" && i+1<count)config.scale=static_cast<unsigned>(std::stoul(arguments[++i]));
        else if(arg==L"--request-budget-ms" && i+1<count)config.timeout=static_cast<unsigned>(std::stoul(arguments[++i]));
        else if(arg==L"--private-image-file" && i+1<count){
            const std::wstring path(arguments[++i]);
            if(path.empty() || path.find_first_of(L"\"\r\n")!=std::wstring::npos || path.back()==L'\\')throw std::runtime_error("Invalid private image path.");
            config.fixture=L"--private-image-file \""+path+L"\"";
        }
        else if(arg==L"--private-worker" && i+1<count){
            const std::wstring_view fixture(arguments[++i]);
            constexpr std::pair<std::wstring_view,std::wstring_view> fixtures[]{
                {L"protocol",L"--protocol-fixture"},{L"silent",L"--silent-cancel-protocol-fixture"},
                {L"horizontal",L"--horizontal-protocol-fixture"},
                {L"caption",L"--caption-protocol-fixture"},
                {L"dense",L"--dense-protocol-fixture"},{L"fragmented128",L"--fragmented128-protocol-fixture"},
                {L"fragmented512",L"--fragmented512-protocol-fixture"},{L"changing",L"--changing-protocol-fixture"},
                {L"retained",L"--retained-protocol-fixture"},
                {L"monitors",L"--monitors-protocol-fixture"},{L"generated",L"--generated-ocr-once"},{L"capture",L"--private-generated-capture"},
                {L"invalid",L"--invalid-protocol-fixture"},{L"stall",L"--chatty-protocol-fixture"},
                {L"preload_failure",L"--preload-failure-protocol-fixture"},
                {L"preload_delay",L"--preload-delay-protocol-fixture"},
                {L"preload_stall",L"--preload-stall-protocol-fixture"},
                {L"preparation",L"--preparation-protocol-fixture"},{L"preparation_failure",L"--preparation-failure-protocol-fixture"},{L"preparation_read_failure",L"--preparation-read-failure-protocol-fixture"},
                {L"preparation_stall",L"--preparation-stall-protocol-fixture"},{L"preparation_invalid",L"--preparation-invalid-protocol-fixture"},
                {L"preparation_authority",L"--preparation-authority-protocol-fixture"},{L"preparation_multi",L"--preparation-multi-protocol-fixture"}};
            const auto found=std::find_if(std::begin(fixtures),std::end(fixtures),[&](const auto& item){return item.first==fixture;});
            if(found==std::end(fixtures))throw std::runtime_error("Unknown private fixture.");config.fixture=found->second;
        }
        else throw std::runtime_error("Unknown application option.");
    }}catch(...){LocalFree(arguments);return 77;}LocalFree(arguments);
    const bool isolated=okuread::prototype::on_isolated_test_desktop();
    if(config.isolated!=isolated || (!config.isolated && (!config.fixture.empty() || config.scale || config.close_publication || config.pause_publication || config.fail_visual || config.close_targets || config.fail_target || config.preload || config.timeout!=120000 || config.high_contrast || !config.settings_file.empty() || !config.image_directory.empty() || !config.appearance.empty() || config.auto_interval || config.work_width)) ||
       config.budget<512 || config.budget>8192 || config.scale>225 || config.timeout<100 || config.timeout>120000)return 77;
    if(config.isolated && config.fixture.empty())config.fixture=L"--protocol-fixture";
    const auto name=L"Local\\OkuReadNative-v1"+(config.isolated?L"-"+okuread::prototype::thread_desktop_name():std::wstring{});
    const auto event=CreateEventW(nullptr,FALSE,FALSE,name.c_str());if(!event)return 2;
    if(GetLastError()==ERROR_ALREADY_EXISTS){if(!config.startup)SetEvent(event);CloseHandle(event);return 0;}
    if(FAILED(OleInitialize(nullptr))){CloseHandle(event);return 2;}
    int result{};
    try{
        Application app({}, {},config.scale,true,config.high_contrast,true,true);
        app.preferences=load_settings(settings_path(config));
        app.start_hidden=config.startup;
        app.test_auto_interval_ms=config.auto_interval;app.test_work={static_cast<LONG>(config.work_width),static_cast<LONG>(config.work_height)};
        if(config.appearance==L"dark")app.test_appearance=okuread::prototype::Appearance::dark;
        else if(config.appearance==L"light")app.test_appearance=okuread::prototype::Appearance::light;
        Runtime runtime(config,event);runtime.app=&app;app.hooks=runtime.hooks();app.screenshots=config.screenshots;app.screenshot_testing=config.screenshots;app.diagnostics_enabled=config.diagnostics;app.test_close_publication=config.close_publication;app.test_pause_publication=config.pause_publication;app.test_fail_visual=config.fail_visual;app.test_close_targets=config.close_targets;app.test_fail_target=config.fail_target;
        // Only the real runtime may capture, copy or open a browser for a report.
        app.report_allowed=!config.isolated && config.fixture.empty() && !okuread::prototype::on_isolated_test_desktop();
        result=app.run(false);
    }catch(...){
        okuread::reading_fixture::native::report_failure();
        result=2;
    }
    if(result && !config.isolated)MessageBoxW(nullptr,L"OkuRead closed after an interface error. Capture and OCR have stopped. Reopen OkuRead to try again.",L"OkuRead",MB_OK|MB_ICONERROR|MB_TOPMOST);
    OleUninitialize();return result;
}
