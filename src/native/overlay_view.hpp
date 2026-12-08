#pragma once
// Bounded multi-line extension of the owner-readable native Text-label test.
// One shared control strip, one native Text child per line. No capture here.
#include "source_lines.hpp"
#include "native_surfaces.hpp"
#include "native_blocks.hpp"
#include "reading_hosts.hpp"
#include "block_visual.hpp"
#include "drawing_blocks.hpp"
#include "control_placement.hpp"
#include "auto_refresh.hpp"
#include "capture_exposure.hpp"
#include "settings_flyout.hpp"
#include "preparation_window.hpp"
#include "app_icon.hpp"
#include "refresh_stream.hpp"
#include <dwmapi.h>
#include "native_workflow.hpp"
#include "isolated_desktop.hpp"
#include "private_window_checks.hpp"
#include <windows.h>
#include <commctrl.h>
#include <tlhelp32.h>
#include <ole2.h>
#include <UIAutomation.h>
#include <winrt/base.h>
#include <winrt/Windows.UI.h>
#include <winrt/Windows.UI.ViewManagement.h>
#include <array>
#include <cstdio>
#include <memory>
#include <optional>
#include <string_view>
#include <functional>

#ifndef OKUREAD_RASTER_WORKERS
#define OKUREAD_RASTER_WORKERS 2
#endif
#ifndef OKUREAD_UI_COMPOSITION_BARRIER
#define OKUREAD_UI_COMPOSITION_BARRIER 0
#endif

namespace okuread::native_ui
{
using namespace okuread::reading_fixture;
using native::Bitmap;
using native::Surface;
using winrt::com_ptr;
using okuread::prototype::AutoRefreshPolicy;
constexpr wchar_t control_class[] = L"OkuReadSourceLinesControl-v1", line_class[] = L"OkuReadSourceLine-v1",
                  plane_class[] = L"OkuReadSourceLineDrawing-v1";
constexpr unsigned text_id = 1001, close_id = 1002, targets_id = 1003, status_id = 1004, refresh_id = 1005;
constexpr unsigned document_id=1006,more_id=1007,quit_id=quit_control_id,auto_refresh_id=1009,show_text_id=1010,pause_id=1013,minimize_id=1014;
constexpr auto targets_label = okuread::prototype::workflow_labels::hold_clicks.text;
constexpr wchar_t close_label[] = L"&Close test";
constexpr wchar_t refresh_failed_label[]=L"The screen read failed. The previous snapshot is still available. Press Refresh to try again.";
constexpr wchar_t source_unavailable_label[]=L"Select the app to read, then return to Refresh. The previous snapshot is still available.";
struct CoverageNumbers
{
    unsigned recognized{}, uncertain{};
};
unsigned word_count(const SourceLines &source)
{
    unsigned count{};
    for (const auto &line : source.lines)
        count += static_cast<unsigned>(line.words.size());
    return count;
}
unsigned reading_only_count(const SourceLines &source)
{
    unsigned count{};
    for (const auto &line : source.lines)
        for (const auto &word : line.words)
            count += !word.can_draw();
    return count;
}
unsigned projected_count(const SourceLines &source)
{
    unsigned count{};
    for (const auto &line : source.lines)
        for (const auto &word : line.words)
            count += word.has_quad && word.can_draw();
    return count;
}
std::wstring status_text(const SourceLines &source, CoverageNumbers counts, unsigned covered = 0)
{
    const auto shown = word_count(source), hidden = counts.recognized - shown;
    std::wstring result = L"Readable: " + std::to_wstring(shown);
    if (hidden)
        result += L" of " + std::to_wstring(counts.recognized) + L" recognized words.\n" + std::to_wstring(hidden) +
                  L" not placed; " + std::to_wstring(counts.uncertain) + L" uncertain.";
    else
        result += L" words on " + std::to_wstring(source.lines.size()) + L" lines.";
    if (const auto only = reading_only_count(source))
        result += L"\n" + std::to_wstring(only) + L" readable over original text, without redrawing.";
    if (covered)
        result += L"\nControls cover " + std::to_wstring(covered) + L" words. Move this strip to uncover them.";
    return result + L"\nCapture and OCR stopped.";
}
void demand(bool condition, const char *reason,
            std::source_location where = std::source_location::current())
{
    native::demand(condition, reason, where);
}
struct Handle
{
    HANDLE value{};
    ~Handle()
    {
        if (value && value != INVALID_HANDLE_VALUE)
            CloseHandle(value);
    }
};
struct Bstr
{
    BSTR value{};
    ~Bstr()
    {
        SysFreeString(value);
    }
};
std::wstring label(const SourceLine &source)
{
    auto text = source.text();
    std::replace(text.begin(), text.end(), L'\t', L' ');
    return text;
}
com_ptr<IUIAutomation> automation()
{
    com_ptr<IUIAutomation> result;
    winrt::check_hresult(CoCreateInstance(__uuidof(CUIAutomation), nullptr, CLSCTX_INPROC_SERVER,
                                          __uuidof(IUIAutomation), result.put_void()));
    return result;
}
com_ptr<IUIAutomationElement> element(IUIAutomation *client, HWND window)
{
    com_ptr<IUIAutomationElement> result;
    winrt::check_hresult(client->ElementFromHandle(window, result.put()));
    return result;
}
void same_name(IUIAutomationElement *item, const std::wstring &expected)
{
    Bstr name;
    winrt::check_hresult(item->get_CurrentName(&name.value));
    demand(name.value && std::wstring_view(name.value, SysStringLen(name.value)) == expected,
           "Native batch label differs from the expected line.");
}
void inspect_refresh_control(IUIAutomation* client,HWND root)
{
    const auto button=GetDlgItem(root,refresh_id);
    if(!button)return;
    const auto item=element(client,button);
    same_name(item.get(),okuread::prototype::workflow_labels::refresh.name);
    CONTROLTYPEID type{};BOOL focusable{},offscreen{};
    winrt::check_hresult(item->get_CurrentControlType(&type));
    winrt::check_hresult(item->get_CurrentIsKeyboardFocusable(&focusable));
    winrt::check_hresult(item->get_CurrentIsOffscreen(&offscreen));
    com_ptr<IUIAutomationInvokePattern> invoke;
    winrt::check_hresult(item->GetCurrentPatternAs(UIA_InvokePatternId,__uuidof(IUIAutomationInvokePattern),invoke.put_void()));
    RECT bounds{},client_bounds{};
    demand(type==UIA_ButtonControlTypeId && focusable && !offscreen && invoke &&
           GetWindowRect(button,&bounds) && GetClientRect(root,&client_bounds),"Native Refresh is not accessible.");
    MapWindowPoints(root,nullptr,reinterpret_cast<POINT*>(&client_bounds),2);
    demand(bounds.left>=client_bounds.left && bounds.top>=client_bounds.top &&
           bounds.right<=client_bounds.right && bounds.bottom<=client_bounds.bottom,"Native Refresh is clipped.");
}
void register_class(const wchar_t *name, WNDPROC procedure, HBRUSH brush = nullptr)
{
    WNDCLASSEXW type{sizeof(type)};
    type.lpfnWndProc = procedure;
    type.hInstance = GetModuleHandleW(nullptr);
    type.lpszClassName = name;
    type.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    type.hbrBackground = brush;
    if(std::wstring_view(name)==control_class)okuread::native_app::app_class_icons(type);
    demand(RegisterClassExW(&type) != 0, "Native batch class registration failed.");
}
SourceLines input()
{
    std::vector<std::byte> bytes;
    std::array<std::byte, 4096> chunk{};
    DWORD got{};
    while (ReadFile(GetStdHandle(STD_INPUT_HANDLE), chunk.data(), static_cast<DWORD>(chunk.size()), &got, nullptr) &&
           got)
    {
        demand(bytes.size() + got <= maximum_source_batch_wire_bytes, "Native batch input exceeds its bound.");
        bytes.insert(bytes.end(), chunk.begin(), chunk.begin() + got);
    }
    return decode_source_lines(bytes);
}

struct Application
{
    struct RuntimeHooks {
        // The runtime flushes composition on its broker after all own-window
        // hide acknowledgements, before allowing the worker to capture.
        std::function<void(okuread::RequestToken,HWND)> read;
        std::function<void()> cancel,quit,document,published,hide_document,stop_activation;
        std::function<void(HWND)> ready;
        std::function<bool(DWORD)> owns;
        std::function<bool(UINT,WPARAM,LPARAM)> message;
        std::function<std::optional<RefreshUpdate>()> take;
        std::function<void()> preferences;
        std::function<void(okuread::prototype::ModelRetention,bool)> retention;
        std::function<void(bool)> extra_models,automatic_hint_allowed;
        std::function<bool()> startup_enabled;
        std::function<bool(bool)> startup_changed;
        std::function<void()> status_changed; // The strip's status line has new text.
        // Resume restored the snapshot; reading: a Refresh resumed, and its read starts next.
        std::function<void(bool reading)> resumed;
        // The capture policy changed while Read document may be open (decision 0025).
        std::function<void()> capture_changed;
    } hooks;
    struct Presentation {
        SourceLines source;
        CoverageNumbers coverage;
        std::vector<std::unique_ptr<Surface>> surfaces;
        std::vector<ReadingBlock> paragraphs, visual_groups;
        std::vector<std::unique_ptr<native::BlockVisual>> group_surfaces;
        // Hosts come first: targets clear their annotations before the host
        // destroys their child windows.
        std::vector<std::unique_ptr<native::ReadingHost>> reading_hosts;
        std::vector<std::unique_ptr<native::BlockTarget>> block_targets;
        Presentation(SourceLines value, CoverageNumbers counts):source(std::move(value)),coverage(counts) {}
    };
    std::unique_ptr<Presentation> view;
    // During preparation, Close/Pause must also hide the still-published view.
    Presentation* retained_view{};
    struct RegionDelete {void operator()(HRGN region) const noexcept {if(region)DeleteObject(region);}};
    struct ReusedWindows {
        std::vector<std::size_t> visuals,hosts,targets,planes;
        std::vector<bool> plane_swapped;
        std::vector<std::unique_ptr<std::remove_pointer_t<HRGN>,RegionDelete>> regions;
        std::vector<SourceBox> host_bounds;
        std::vector<std::unique_ptr<native::BlockTarget>> target_layouts;
        std::vector<bool> target_swapped;
        bool adopted{};
    } reused;
    HWND root{}, close{}, targets{}, status{}, refresh{};
    HWND more_button{},minimize_button{},quit_button{},pending_source{};
    HWND hints{};
    std::wstring hint_text;
    HWND source_foreground{};
    DWORD source_process{};
    HFONT font{}, brand_font{}, glyph_font{};
    native::GlyphFontSet glyph_fonts{};
    com_ptr<IAccPropServices> names;
    bool closing{};
    bool grouped{}, force_high_contrast{}, text_only{};
    unsigned covered_words{};
    unsigned test_control_scale{};
    bool refreshable{}, busy{}, channel_failed{},publishing{},fail_replacement{};
    bool resuming_for_read{}; // Refresh while paused resumes first (hooks.resumed).
    bool deferred_refresh{},planes_pending{};
    bool desktop_changing{},desktop_controls_visible{},desktop_manual_refresh{},controls_minimized{};
    bool screenshots{true};
    // The test-only path (--allow-screenshots, the private tray item) shows a badge
    // and a title note. The Settings switch (decision 0025) shows neither.
    bool screenshot_testing{true};
    // Release toolbar state. Show text affects drawing planes alone: providers,
    // workflow, snapshot and hit targets never read it.
    HWND auto_button{},show_button{},pause_button{},brand_label{},testing_label{};
    LayoutRect testing_box;
    okuread::prototype::UiSettings preferences;
    AutoRefreshPolicy auto_refresh;
    SettingsFlyout flyout;
    PreparationWindow preparation;
    bool preparation_started{};
    std::optional<okuread::RequestToken> slow_read_token;
    ToolbarStyle style;
    ToolbarLayout toolbar;
    std::wstring models_text{L"Unloaded"};
    unsigned models_place{3};
    unsigned shortcut_mask{okuread::prototype::all_shortcuts_mask};
    bool tray_available{true}; // The runtime clears it when Windows gave no tray icon.
    int status_line{};
    int toolbar_scroll{},toolbar_viewport_height{};
    bool show_drawings{true},auto_request{},focus_settings{},focus_parked{},palette_pending{};
    unsigned test_auto_interval_ms{};
    SIZE test_work{};
    std::optional<okuread::prototype::Appearance> test_appearance;
    bool control_placed{},deferred_clear{},clearing_view{},closing_overlay{},test_close_publication{},test_pause_publication{},test_fail_visual{},test_close_targets{},test_fail_target{},diagnostics_enabled{},start_hidden{};
    unsigned test_retained_action{}; // Set only by the isolated application's private message.
    LARGE_INTEGER read_clock{};
    static LARGE_INTEGER clock_now(){LARGE_INTEGER value{};QueryPerformanceCounter(&value);return value;}
    void latency(const wchar_t* name,LARGE_INTEGER start,LARGE_INTEGER end) const {
        LARGE_INTEGER frequency{};QueryPerformanceFrequency(&frequency);
        SetPropW(root,name,reinterpret_cast<HANDLE>(static_cast<UINT_PTR>((end.QuadPart-start.QuadPart)*1000000/frequency.QuadPart)));
    }
    void latency(const wchar_t* name,LARGE_INTEGER start) const {latency(name,start,clock_now());}
    void finish_latency() const {
        if(read_clock.QuadPart){latency(L"OkuRead.Latency.TotalUs",read_clock);SetPropW(root,L"OkuRead.Latency.Generation",GetPropW(root,L"OkuReadLines.Generation"));}
    }
    okuread::prototype::NativeWorkflow workflow;
    std::unique_ptr<RefreshStream> stream;
    std::unique_ptr<native::RasterPool> raster_threads;
    bool product() const noexcept{return static_cast<bool>(hooks.read);}
    std::wstring window_title() const {
        // The title is spoken when the strip takes focus: no shortcut Windows refused.
        std::wstring title=product()?((shortcut_mask&1U)?L"OkuRead — Ctrl+Alt+G":L"OkuRead"):text_only?L"OkuRead — text-only snapshot test":L"OkuRead — snapshot test";
        if(screenshots && screenshot_testing)title+=L" (screenshots allowed)";
        if(diagnostics_enabled)title+=L" (numeric diagnostics on)";
        return title;
    }
    std::wstring testing_notice() const {
        std::wstring text=screenshots && screenshot_testing?L"Screenshot testing on":L"";
        if(diagnostics_enabled){if(!text.empty())text+=L" \u00b7 ";text+=L"Numeric diagnostics on";}
        return text;
    }
    bool own_process(DWORD process) const{return process==GetCurrentProcessId() || (hooks.owns && hooks.owns(process));}
    std::wstring description() const {
        if(!product())return status_text(view->source,view->coverage,covered_words);
        // Click through Off is easy to forget: words then take clicks. Say so in
        // the steady status (Neon, round 2) instead of drawing over the screen.
        auto text=workflow.brief();
        if(workflow.hold_clicks() && workflow.overlay_open() && !workflow.paused() && !busy)
            text+=L" · Clicks on words";
        return text;
    }
    explicit Application(SourceLines value, CoverageNumbers counts, unsigned control_scale = 0,
                         bool reading_together = false, bool high_contrast = false, bool transparent_paper = false, bool can_refresh = false,bool fail_publication=false)
        : grouped(reading_together), force_high_contrast(high_contrast),
          text_only(transparent_paper), test_control_scale(control_scale), refreshable(can_refresh),fail_replacement(fail_publication)
    {
        view=std::make_unique<Presentation>(std::move(value),counts);
    }
    ~Application()
    {
        closing = true;
        preparation.close();
        hide();
        stream.reset();
        view->block_targets.clear();
        view->reading_hosts.clear();
        view->group_surfaces.clear();
        view->surfaces.clear();
        if (root && IsWindow(root))
            DestroyWindow(root);
        if (font)
            DeleteObject(font);
        if (brand_font)
            DeleteObject(brand_font);
        native::destroy_glyph_font_set(glyph_fonts);
        glyph_font = nullptr;
    }
    void hide() noexcept
    {
        end_preparation();
        if (root)
            ShowWindow(root, SW_HIDE);
        hide_text();
    }
    bool hide_text() noexcept
    {
        const bool hidden=hide_presentation(*view);
        return retained_view && retained_view!=view.get()?hide_presentation(*retained_view) && hidden:hidden;
    }
    bool hide_presentation(Presentation& shown) noexcept
    {
        if(grouped){
            // No allocation or provider call on Close. Hide the owned popup
            // windows together, and verify every HWND before capture begins.
            std::array<HWND,maximum_source_lines*2> windows{};
            std::size_t count{};
            for(const auto& visual:shown.group_surfaces)if(visual)
                if(GetWindowLongPtrW(visual->plane,GWL_STYLE)&WS_VISIBLE)windows[count++]=visual->plane;
            for(const auto& host:shown.reading_hosts)if(host)
                if(host->root && (GetWindowLongPtrW(host->root,GWL_STYLE)&WS_VISIBLE))windows[count++]=host->root;
            auto batch=count?BeginDeferWindowPos(static_cast<int>(count)):nullptr;
            constexpr UINT flags=SWP_NOMOVE|SWP_NOSIZE|SWP_NOZORDER|SWP_NOOWNERZORDER|SWP_NOACTIVATE|SWP_HIDEWINDOW;
            if(batch)for(std::size_t i=0;i<count;++i){batch=DeferWindowPos(batch,windows[i],nullptr,0,0,0,0,flags);if(!batch)break;}
            const bool committed=batch && EndDeferWindowPos(batch)!=FALSE;
            // Failure is safe: individual hides finish the operation. Also
            // cover a window made visible again by a nested native callback.
            bool hidden=true;
            for(std::size_t i=0;i<count;++i){
                if(GetWindowLongPtrW(windows[i],GWL_STYLE)&WS_VISIBLE)ShowWindow(windows[i],SW_HIDE);
                hidden=hidden && !IsWindowVisible(windows[i]);
            }
            if(root)SetPropW(root,L"OkuRead.Latency.HideBatch",reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(committed)));
            return hidden;
        }
        for (const auto &line : shown.surfaces)if(line)
            line->hide();
        for (const auto &host : shown.reading_hosts)if(host)
            host->hide();
        for (const auto &visual : shown.group_surfaces)if(visual)
            visual->hide();
        return std::none_of(shown.surfaces.begin(),shown.surfaces.end(),[](const auto& line){return line && (IsWindowVisible(line->root) || IsWindowVisible(line->plane));});
    }
    bool capture_policy(DWORD policy) noexcept {
        // Any affinity change, and any window left capturable, is composition
        // evidence the broker barrier must flush before the next capture.
        auto& exposure=okuread::native_app::capture_exposure();
        if(policy!=WDA_EXCLUDEFROMCAPTURE)exposure.note(exposure.policy);
        const auto apply=[&](HWND window){
            if(!window)return true;
            DWORD actual{};
            if(!GetWindowDisplayAffinity(window,&actual)){exposure.note(exposure.policy_query);return false;}
            if(actual==policy)return true;
            exposure.note(exposure.transition);
            const bool applied=SetWindowDisplayAffinity(window,policy) && GetWindowDisplayAffinity(window,&actual) && actual==policy;
            exposure.note(exposure.transition);return applied;
        };
        bool safe=apply(root);
        safe=apply(hints) && safe;
        const auto all=[&](const Presentation& shown){
            for(const auto& line:shown.surfaces)if(line){safe=apply(line->root) && safe;safe=apply(line->plane) && safe;}
            for(const auto& host:shown.reading_hosts)if(host)safe=apply(host->root) && safe;
            for(const auto& visual:shown.group_surfaces)if(visual)safe=apply(visual->plane) && safe;
        };
        all(*view);if(retained_view && retained_view!=view.get())all(*retained_view);
        return safe;
    }
    void show_text()
    {
        const auto allowed=[&](){return !product() || (!workflow.paused() && workflow.state()!=okuread::prototype::WorkflowState::closed && workflow.state()!=okuread::prototype::WorkflowState::quitting);};
        if(!allowed()){hide_text();return;}
        auto phase=clock_now();
        // The new windows are hidden until their word holes and control cutout
        // are committed. Avoid visible per-paragraph construction/reclipping.
        exclusions(true);latency(L"OkuRead.Latency.ClipUs",phase);phase=clock_now();
        if(grouped){
            // HWNDs swap here: collect the visibility batch AFTER the swap.
            // Clipping and controls are ready before any kept pixels change.
            if(planes_pending && workflow.snapshot()){
                planes_pending=false;publish_reused_planes(workflow.snapshot()->token);
            }
            std::vector<std::pair<HWND,bool>> windows;
            const auto change=[&](HWND window,bool visible){
                if(window && ((GetWindowLongPtrW(window,GWL_STYLE)&WS_VISIBLE)!=0)!=visible)windows.emplace_back(window,visible);
            };
            for(const auto& visual:view->group_surfaces)change(visual->plane,show_drawings);
            for(const auto& host:view->reading_hosts)change(host->root,true);
            if(retained_view){
                for(const auto& visual:retained_view->group_surfaces)if(visual)change(visual->plane,false);
                for(const auto& host:retained_view->reading_hosts)if(host)change(host->root,false);
            }
            if(!allowed()){hide_text();return;}
            // These popup windows share an owner. Preserve their z-order and
            // foreground; only commit their visibility together.
            auto batch=windows.empty()?nullptr:BeginDeferWindowPos(static_cast<int>(windows.size()));
            constexpr UINT flags=SWP_NOMOVE|SWP_NOSIZE|SWP_NOZORDER|SWP_NOOWNERZORDER|SWP_NOACTIVATE;
            if(batch)for(const auto [window,visible]:windows){batch=DeferWindowPos(batch,window,nullptr,0,0,0,0,flags|(visible?SWP_SHOWWINDOW:SWP_HIDEWINDOW));if(!batch)break;}
            if(batch && !allowed())for(const auto [window,visible]:windows){(void)visible;batch=DeferWindowPos(batch,window,nullptr,0,0,0,0,flags|SWP_HIDEWINDOW);if(!batch)break;}
            const bool committed=windows.empty() || (batch && EndDeferWindowPos(batch)!=FALSE);
            if(!allowed()){hide_text();return;}
            if(!committed)for(const auto [window,visible]:windows){if(!allowed()){hide_text();return;}ShowWindow(window,visible?SW_SHOWNOACTIVATE:SW_HIDE);}
            if(!allowed()){hide_text();return;}
            // DeferWindowPos batches must share a parent. Keep child visibility
            // out of the top-level batch; only new/retired children on a kept
            // host need a state change. All glyph pixels are already staged.
            for(const auto& target:view->block_targets)if(!(GetWindowLongPtrW(target->body,GWL_STYLE)&WS_VISIBLE)) {
                if(!allowed()){hide_text();return;}ShowWindow(target->body,SW_SHOWNOACTIVATE);
            }
            if(retained_view)for(const auto& target:retained_view->block_targets)if(target && (GetWindowLongPtrW(target->body,GWL_STYLE)&WS_VISIBLE)) {
                if(!allowed()){hide_text();return;}ShowWindow(target->body,SW_HIDE);
            }
            if(!allowed()){hide_text();return;}
            latency(L"OkuRead.Latency.RevealUs",phase);
            SetPropW(root,L"OkuRead.Latency.VisibilityBatch",reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(committed)));
            phase=clock_now();exclusions(true);latency(L"OkuRead.Latency.ReclipUs",phase);return;
        }
        for(const auto& line:view->surfaces) {
            if(!allowed()){hide_text();return;}
            ShowWindow(line->root,SW_SHOWNOACTIVATE);ShowWindow(line->plane,SW_SHOWNOACTIVATE);
        }
        if(show_drawings)for(const auto& visual:view->group_surfaces){if(!allowed()){hide_text();return;}ShowWindow(visual->plane,SW_SHOWNOACTIVATE);}
        for(const auto& host:view->reading_hosts){if(!allowed()){hide_text();return;}ShowWindow(host->root,SW_SHOWNOACTIVATE);}
        if(!allowed()){hide_text();return;}
        latency(L"OkuRead.Latency.RevealUs",phase);phase=clock_now();exclusions(true);latency(L"OkuRead.Latency.ReclipUs",phase);
    }
    std::wstring transcript() const
    {
        std::wstring text;
        for(const auto& line:view->source.lines) { if(!text.empty())text+=L'\n';text+=label(line); }
        return text;
    }
    void set_status(const std::wstring& text,bool speak)
    {
        if(control_text(status)!=text){
            SetWindowTextW(status,text.c_str());
            if(product() && toolbar.width)fit_status();
            if(product() && hooks.status_changed)hooks.status_changed();
        }
        if(speak){
            NotifyWinEvent(EVENT_OBJECT_NAMECHANGE,status,OBJID_CLIENT,CHILDID_SELF);
            NotifyWinEvent(EVENT_SYSTEM_ALERT,status,OBJID_CLIENT,CHILDID_SELF);
            if(product())NotifyWinEvent(EVENT_OBJECT_LIVEREGIONCHANGED,status,OBJID_CLIENT,CHILDID_SELF);
        }
        if(product()){
            const auto spoken=reinterpret_cast<UINT_PTR>(GetPropW(root,L"OkuRead.App.StatusSpoken"));
            if(speak)SetPropW(root,L"OkuRead.App.StatusSpoken",reinterpret_cast<HANDLE>(spoken+1));
        }
    }
    void announce(const std::wstring& text){set_status(text,true);}
    void shortcut_hints(unsigned available){
        shortcut_mask=available;
        if(root)SetPropW(root,L"OkuRead.App.ShortcutHints",reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(available)));
        if(root && product() && !GetPropW(root,L"OkuRead.Latency.OwnerMode"))SetWindowTextW(root,window_title().c_str());
        if(!names)return;
        using namespace okuread::prototype;
        namespace labels=workflow_labels;
        const auto set=[&](HWND control,const MSAAPROPID& property,const std::wstring& value){
            (void)names->SetHwndPropStr(control,static_cast<DWORD>(OBJID_CLIENT),CHILDID_SELF,property,value.c_str());
        };
        // A shortcut is said once (control_help): UI Automation reads it from
        // AcceleratorKey, MSAA from the start of the description. A shortcut
        // Windows refused is named nowhere.
        const auto hint=[&](HWND control,const WorkflowLabel& label,const wchar_t* chord,unsigned bit){
            const bool enabled=(available&(1U<<bit))!=0;
            set(control,PROPID_ACC_DESCRIPTION,control_help(label,chord,enabled,HelpFor::description));
            set(control,HelpText_Property_GUID,control_help(label,chord,enabled,HelpFor::help_text));
            set(control,AcceleratorKey_Property_GUID,enabled?chord:L"");
        };
        if(minimize_button){
            const auto back=minimize_help((available&(1U<<1))!=0,tray_available);
            set(minimize_button,PROPID_ACC_DESCRIPTION,back);set(minimize_button,HelpText_Property_GUID,back);
        }
        hint(close,labels::close_overlay,workflow_shortcuts[0].chord,0);
        const std::array<HWND,6> buttons{pause_button,refresh,auto_button,targets,show_button,more_button};
        const std::array<WorkflowLabel,6> labels_for{labels::pause,labels::refresh,labels::auto_refresh,labels::click_through,labels::show_text,labels::settings};
        for(unsigned i=0;i<buttons.size();++i)
            hint(buttons[i],labels_for[i],toolbar_shortcuts[i].chord,static_cast<unsigned>(workflow_shortcuts.size())+i);
    }
    // Hover hints: each strip button's full name and its global shortcut, so
    // the icon-only Settings, Minimize and Close buttons also have visible
    // words. A stock tooltip owned by the strip; it follows the strip's
    // capture policy, so it is excluded from every read.
    void create_hints(){
        INITCOMMONCONTROLSEX classes{sizeof(classes),ICC_WIN95_CLASSES};
        if(!InitCommonControlsEx(&classes))return;
        hints=CreateWindowExW(WS_EX_NOACTIVATE|WS_EX_TOPMOST|WS_EX_TOOLWINDOW,TOOLTIPS_CLASSW,nullptr,WS_POPUP|TTS_ALWAYSTIP|TTS_NOPREFIX,
            CW_USEDEFAULT,CW_USEDEFAULT,CW_USEDEFAULT,CW_USEDEFAULT,root,nullptr,GetModuleHandleW(nullptr),nullptr);
        if(!hints)return;
        DWORD actual{};
        if(!SetWindowDisplayAffinity(hints,WDA_EXCLUDEFROMCAPTURE) ||
           !GetWindowDisplayAffinity(hints,&actual) || actual!=WDA_EXCLUDEFROMCAPTURE){DestroyWindow(hints);hints=nullptr;return;}
        for(const auto control:{pause_button,refresh,auto_button,targets,show_button,more_button,minimize_button,close}){
            TOOLINFOW tool{};tool.cbSize=TTTOOLINFOW_V2_SIZE;tool.uFlags=TTF_IDISHWND|TTF_SUBCLASS;tool.hwnd=root;
            tool.uId=reinterpret_cast<UINT_PTR>(control);tool.lParam=reinterpret_cast<LPARAM>(control);
            tool.lpszText=LPSTR_TEXTCALLBACKW;
            if(!SendMessageW(hints,TTM_ADDTOOLW,0,reinterpret_cast<LPARAM>(&tool))){
                DestroyWindow(hints);hints=nullptr;return;
            }
        }
        // Allow time to pan across a magnified hint. Moving away still dismisses it.
        SendMessageW(hints,TTM_SETDELAYTIME,TTDT_AUTOPOP,30000);
        hint_style();
    }
    void hint_style(){
        if(!hints)return;
        SendMessageW(hints,WM_SETFONT,reinterpret_cast<WPARAM>(font),FALSE);
        const auto& p=style.palette;
        // Contrast themes keep the system tooltip colours.
        SendMessageW(hints,TTM_SETTIPBKCOLOR,p.high_contrast?GetSysColor(COLOR_INFOBK):colorref(p.control),0);
        SendMessageW(hints,TTM_SETTIPTEXTCOLOR,p.high_contrast?GetSysColor(COLOR_INFOTEXT):colorref(p.text),0);
        const auto pad=style.scale(6);RECT margin{pad,pad/2,pad,pad/2};
        SendMessageW(hints,TTM_SETMARGIN,0,reinterpret_cast<LPARAM>(&margin));
        MONITORINFO monitor{sizeof(monitor)};
        if(GetMonitorInfoW(MonitorFromWindow(root,MONITOR_DEFAULTTONEAREST),&monitor))
            SendMessageW(hints,TTM_SETMAXTIPWIDTH,0,std::max<LONG>(1,usable_work(monitor.rcWork).width/2));
    }
    [[nodiscard]] std::wstring hint_for(HWND control) const{
        using namespace okuread::prototype;
        auto text=control_text(control);std::erase(text,L'&');
        const wchar_t* chord{};unsigned bit{};
        const std::array<HWND,6> buttons{pause_button,refresh,auto_button,targets,show_button,more_button};
        for(unsigned i=0;i<buttons.size();++i)
            if(buttons[i]==control){chord=toolbar_shortcuts[i].chord;bit=static_cast<unsigned>(workflow_shortcuts.size())+i;}
        if(control==close){chord=workflow_shortcuts[0].chord;bit=0;}
        if(control==minimize_button){chord=workflow_shortcuts[1].chord;bit=1;}
        if(!chord || !(shortcut_mask&(1U<<bit)))return text;
        if(control==minimize_button && preparation.opened())return text+L" ("+chord+L" focuses Cancel)";
        return text+L" ("+chord+(control==minimize_button?L" shows them again)":L")");
    }
    // Windows drops the keyboard focus when the focused control is disabled
    // (EnableWindow sets it to no window). A read started with Enter, Space or
    // Alt+R on Refresh would leave the strip without focus: Tab, arrows and
    // Escape then do nothing, during the read and after it. Park the focus on
    // the strip for the read and give it back to Refresh when the read ends.
    void enable_refresh(bool value){
        if(!refresh)return;
        const bool focused=GetFocus()==refresh;
        if((IsWindowEnabled(refresh)!=FALSE)!=value)EnableWindow(refresh,value);
        if(!product())return;
        if(!value && focused){focus_parked=true;SetFocus(root);}
        else if(value && focus_parked){
            focus_parked=false;
            // Only when the person is still on the strip and OkuRead is still the
            // active app (Opus, round 3): never take focus from another window.
            if(GetFocus()==root && GetActiveWindow()==root && IsWindowVisible(root))SetFocus(resting_focus());
        }
    }
    // Where focus belongs when the strip takes it: the step the status line names.
    [[nodiscard]] HWND resting_focus() const{
        if(workflow.paused() && pause_button && IsWindowEnabled(pause_button))return pause_button;
        if(refresh && IsWindowEnabled(refresh))return refresh;
        return root;
    }
    // Shown and spoken once when one-time setup opens: how long, and the key
    // that reaches Cancel (only when Windows registered it).
    [[nodiscard]] std::wstring setup_line() const{
        // Short, so it stays on one line at large text (round 3 ballots); the
        // card itself says how long setup takes.
        std::wstring line=L"One-time setup";
        // F6 from the strip reaches Cancel when Windows refused Ctrl+Alt+O (Neon, UI round 5).
        line+=(shortcut_mask&(1U<<1))?L" · Ctrl+Alt+O for Cancel":L" · F6 for Cancel";
        return line;
    }
    void preparation_update(okuread::RequestToken token,const okuread::prototype::PreparationProgress& progress){
        if(!busy || closing || !workflow.accepts(token) || workflow.active_request()!=token)return;
        progress.validate();
        if(!preparation_started){
            preparation_started=true;
            // Model optimization has its own bounded deadline. Warm reads keep
            // their short deadline; updates never keep extending this timer.
            demand(SetTimer(root,1,1205000,nullptr)!=0,"Preparation UI deadline failed.");
        }
        SetPropW(root,L"OkuRead.App.PreparationComponent",reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(progress.component)));
        SetPropW(root,L"OkuRead.App.PreparationComponents",reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(progress.components)));
        SetPropW(root,L"OkuRead.App.PreparationPhase",reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(progress.phase)));
        if(progress.finished()){
            preparation.close();SetPropW(root,L"OkuRead.App.PreparationOpen",nullptr);
            demand(SetTimer(root,1,125000,nullptr)!=0,"Read UI deadline failed.");
            announce(L"Setup finished · Reading the screen");return;
        }
        MONITORINFO monitor{sizeof(monitor)};
        demand(GetMonitorInfoW(MonitorFromWindow(root,MONITOR_DEFAULTTONEAREST),&monitor)!=FALSE,"Preparation work area unavailable.");
        const bool opening=!preparation.opened();
        // Before the card is placed, so it opens beside the strip's final height.
        set_status(setup_line(),opening);
        preparation.update(root,style,names.get(),usable_work(monitor.rcWork),progress);
        if(opening){const auto shows=reinterpret_cast<UINT_PTR>(GetPropW(root,L"OkuRead.App.PreparationShows"));SetPropW(root,L"OkuRead.App.PreparationShows",reinterpret_cast<HANDLE>(shows+1));}
        SetPropW(root,L"OkuRead.App.PreparationOpen",reinterpret_cast<HANDLE>(1));
    }
    // F6 on the setup card: back to the strip, shown and no longer minimized.
    void focus_strip_from_setup(){
        if(!product() || !root)return;
        controls_minimized=false;SetPropW(root,L"OkuRead.App.ControlsMinimized",nullptr);
        ShowWindow(root,SW_SHOWNORMAL);SetForegroundWindow(root);SetFocus(resting_focus());exclusions();
    }
    void end_preparation() noexcept{
        preparation.close();preparation_started=false;
        if(root)SetPropW(root,L"OkuRead.App.PreparationOpen",nullptr);
    }
    void cancel_preparation(){
        if(!preparation.opened() || !busy)return;
        const auto active=workflow.active_request();
        if(!active || !workflow.accepts(*active)){end_preparation();return;}
        const bool focused=GetForegroundWindow()==preparation.window();
        // Revoke the recurring schedule before status/provider callbacks can
        // reenter. Cancel cannot leave an automatic retry armed.
        if(auto_refresh.enabled()){auto_refresh.disable();auto_stopped();}
        // Strip, tray and Read document all say "Setup cancelled" (Opus, UI round 5).
        (void)workflow.failed(*active,okuread::prototype::WorkflowFailure::setup_cancelled);
        if(hooks.cancel)hooks.cancel();
        // finish_refresh speaks the line once (Sol, Fable).
        finish_refresh(true);
        if(focused)show_controls();
    }
    // The checkboxes remain the single visible and accessible truth.
    static AutoRefreshPolicy::Time steady_now(){return AutoRefreshPolicy::Clock::now();}
    [[nodiscard]] bool hold_requested() const{
        const bool checked=SendMessageW(targets,BM_GETCHECK,0,0)==BST_CHECKED;
        return product()?!checked:checked;
    }
    void auto_properties(){
        SetPropW(root,L"OkuRead.App.AutoRefresh",reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(auto_refresh.enabled())));
        SetPropW(root,L"OkuRead.App.AutoArmed",reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(auto_refresh.armed())));
        SetPropW(root,L"OkuRead.App.AutoPaused",reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(auto_refresh.paused())));
    }
    void schedule_auto(){
        if(hooks.automatic_hint_allowed)hooks.automatic_hint_allowed(auto_refresh.enabled() && !auto_refresh.paused() && !flyout.opened() && !workflow.paused());
        KillTimer(root,2);KillTimer(root,6);SetPropW(root,L"OkuRead.App.AutoDueTick",nullptr);
        if(const auto wait=auto_refresh.delay(steady_now())){
            SetPropW(root,L"OkuRead.App.AutoDueTick",reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(GetTickCount64()+wait->count())));
            if(wait->count()>300)demand(SetTimer(root,6,static_cast<UINT>(wait->count()-300),nullptr)!=0,"Auto precursor timer failed.");
            demand(SetTimer(root,2,static_cast<UINT>(std::clamp<std::int64_t>(wait->count(),1,3600000)),nullptr)!=0,"Auto refresh timer failed.");
        }
        auto_properties();
    }
    void apply_retention(){
        const bool active=auto_refresh.enabled() && !workflow.paused();
        SetPropW(root,L"OkuRead.App.AutoRetention",reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(active)));
        if(hooks.retention)hooks.retention(preferences.retention(),active);
        if(hooks.extra_models)hooks.extra_models(preferences.extra_models);
    }
    void auto_stopped(){
        if(hooks.automatic_hint_allowed)hooks.automatic_hint_allowed(false);
        // Every path that turns the policy off lands here; no retained timer
        // or visible switch may claim a schedule that no longer exists.
        KillTimer(root,2);KillTimer(root,6);SetPropW(root,L"OkuRead.App.AutoDueTick",nullptr);
        if(SendMessageW(auto_button,BM_GETCHECK,0,0)!=BST_UNCHECKED){
            SendMessageW(auto_button,BM_SETCHECK,BST_UNCHECKED,0);
            NotifyWinEvent(EVENT_OBJECT_STATECHANGE,auto_button,OBJID_CLIENT,CHILDID_SELF);
        }
        auto_properties();apply_retention();
    }
    void set_auto_refresh(bool enabled){
        if(enabled==auto_refresh.enabled() || !product())return;
        if(enabled){
            auto_refresh.enable(steady_now());
            SendMessageW(auto_button,BM_SETCHECK,BST_CHECKED,0);
            NotifyWinEvent(EVENT_OBJECT_STATECHANGE,auto_button,OBJID_CLIENT,CHILDID_SELF);
            schedule_auto();apply_retention();
            announce(okuread::prototype::switch_line(okuread::prototype::Switch::auto_refresh,true,workflow.paused()));
        }else{
            auto_refresh.disable();auto_stopped();announce(okuread::prototype::switch_line(okuread::prototype::Switch::auto_refresh,false,workflow.paused()));
        }
    }
    void pause_auto(AutoRefreshPolicy::Pause reason,bool active){
        auto_refresh.pause(reason,active,steady_now());schedule_auto();
    }
    void pause_control(){
        if(!pause_button)return;
        const bool paused=workflow.paused();
        const auto* text=paused?L"Res&ume":L"&Pause"; // Alt+R stays Refresh.
        const auto glyph=paused?L'\xE768':L'\xE769';
        const bool changed=control_text(pause_button)!=text;
        if(changed)SetWindowTextW(pause_button,text);
        if(control_icon(pause_button)!=glyph)set_control_icon(pause_button,glyph);
        const bool enabled=!(paused && publishing);
        if((IsWindowEnabled(pause_button)!=FALSE)!=enabled)EnableWindow(pause_button,enabled);
        set_control_emphasis(pause_button,paused,false);
        if(refresh)set_control_emphasis(refresh,false,paused);
        SetPropW(root,L"OkuRead.App.Paused",reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(paused)));
        if(changed)NotifyWinEvent(EVENT_OBJECT_NAMECHANGE,pause_button,OBJID_CLIENT,CHILDID_SELF);
    }
    void toggle_pause(){
        if(!product() || closing || closing_overlay || clearing_view || (workflow.paused() && publishing))return;
        if(workflow.paused()){
            if(!workflow.snapshot()){refresh_request();return;}
            (void)workflow.dispatch(okuread::prototype::WorkflowCommand::toggle_pause);
            pause_auto(AutoRefreshPolicy::Pause::user,false);apply_retention();pause_control();
            // Recreate the retired stock providers from the same retained source.
            // No capture or model call is made to restore this snapshot.
            publishing=true;
            try{build_surfaces(true);set_mode(workflow.hold_clicks());show_text();}
            catch(...){hide_text();retire_surfaces();if(workflow.snapshot() && !workflow.paused())(void)workflow.overlay_unavailable(workflow.snapshot()->token);}
            publishing=false;settle_deferred_view();publication_properties();pause_control();
            if(std::exchange(deferred_refresh,false) && root && !closing)PostMessageW(root,refresh_message,0,0);
            if(workflow.overlay_open()){announce(description());schedule_auto();if(hooks.resumed)hooks.resumed(resuming_for_read);}
            return;
        }
        (void)workflow.dispatch(okuread::prototype::WorkflowCommand::toggle_pause);
        if(hooks.stop_activation)hooks.stop_activation();
        pause_auto(AutoRefreshPolicy::Pause::user,true);
        busy=false;KillTimer(root,1);KillTimer(root,7);slow_read_token.reset();auto_request=false;read_clock={};auto_refresh.request_abandoned();
        end_preparation();
        apply_retention();hide_text();
        if(hooks.cancel)hooks.cancel();if(hooks.hide_document)hooks.hide_document();
        if(publishing)deferred_clear=true;else retire_surfaces();
        publication_properties();SetPropW(root,L"OkuReadLines.Busy",nullptr);
        SetPropW(root,L"OkuReadLines.Ready",reinterpret_cast<HANDLE>(1));
        enable_refresh(!channel_failed);pause_control();announce(description());
    }
    // A cancelled request still owns the worker until its completion drains.
    // Auto never queues behind it: a deferred start would outlive this policy
    // decision and lose its automatic origin when the visible busy flag clears.
    [[nodiscard]] bool automatic_start_allowed() const noexcept{
        return auto_refresh.enabled() && !auto_refresh.paused() && !flyout.opened() &&
               !workflow.paused() && !busy && !workflow.active_request() && !publishing &&
               !clearing_view && !closing_overlay && !closing && !channel_failed;
    }
    void auto_tick(){
        const auto now=steady_now();
        if(!auto_refresh.take(now)){schedule_auto();return;}
        auto_properties();
        if(!automatic_start_allowed()){
            // Nothing was captured and nothing is owed: wait one whole interval.
            auto_refresh.skipped(now);schedule_auto();return;
        }
        const auto ticks=reinterpret_cast<UINT_PTR>(GetPropW(root,L"OkuRead.App.AutoTicks"));
        SetPropW(root,L"OkuRead.App.AutoTicks",reinterpret_cast<HANDLE>(ticks+1));
        auto_request=true;refresh_request();
        if(!busy){auto_request=false;auto_refresh.skipped(steady_now());schedule_auto();}
    }
    void set_show_text(bool enabled){
        const bool changed=enabled!=show_drawings;
        show_drawings=enabled;
        if(product()){
            if((SendMessageW(show_button,BM_GETCHECK,0,0)==BST_CHECKED)!=enabled)
                SendMessageW(show_button,BM_SETCHECK,enabled?BST_CHECKED:BST_UNCHECKED,0);
        }
        SetPropW(root,L"OkuRead.App.ShowText",reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(enabled)));
        // The retained snapshot is visible during reads now. Commands must
        // affect it immediately, without exposing a staged future result.
        if(!workflow.paused() && product() && workflow.overlay_open()) {
            auto* shown=publishing && workflow.active_request()?retained_view:view.get();
            if(shown)for(const auto& visual:shown->group_surfaces)if(visual)
                ShowWindow(visual->plane,enabled?SW_SHOWNOACTIVATE:SW_HIDE);
            if(!enabled && shown!=view.get())for(const auto& visual:view->group_surfaces)if(visual)visual->hide();
            if(!enabled && retained_view && shown!=retained_view)for(const auto& visual:retained_view->group_surfaces)if(visual)visual->hide();
        }
        if(changed && product()){
            NotifyWinEvent(EVENT_OBJECT_STATECHANGE,show_button,OBJID_CLIENT,CHILDID_SELF);
            announce(okuread::prototype::switch_line(okuread::prototype::Switch::show_text,enabled,workflow.paused()));
        }
    }
    void model_location(unsigned place){
        if(place>2 || place==models_place)return;
        models_place=place;
        constexpr const wchar_t* place_names[]{L"Unloaded",L"RAM",L"GPU"};
        models_text=place_names[place];
        flyout.model_location(models_text);
    }
    [[nodiscard]] okuread::prototype::Appearance appearance_choice() const{return test_appearance?*test_appearance:preferences.appearance;}
    static bool system_light() noexcept{
        try{return winrt::Windows::UI::ViewManagement::UISettings().GetColorValue(winrt::Windows::UI::ViewManagement::UIColorType::Background).R>127;}
        catch(...){return false;}
    }
    void shape_toolbar(){
        if(style.palette.high_contrast)SetWindowRgn(root,nullptr,TRUE);
        else round_window(root,style.scale(24));
    }
    void apply_theme(){
        if(!product())return;
        style.apply(resolve_palette(appearance_choice(),system_light(),system_contrast(force_high_contrast)));
        const auto stored=[](Rgb c){return reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(0x1000000U|colorref(c)));};
        SetPropW(root,L"OkuRead.Test.TextColor",stored(style.palette.text));
        SetPropW(root,L"OkuRead.Test.WindowColor",stored(style.palette.window));
        caption_theme(root,style.palette);
        hint_style();
        if(toolbar.width)shape_toolbar();
        RedrawWindow(root,nullptr,nullptr,RDW_INVALIDATE|RDW_ERASE|RDW_ALLCHILDREN);
        flyout.repaint();
        preparation.reflow();
    }
    void close_settings(bool restore_focus){
        if(!flyout.opened())return;
        flyout.close(restore_focus);
        SetPropW(root,L"OkuRead.App.SettingsFocus",reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(GetFocus()?GetDlgCtrlID(GetFocus()):0)));
        SetPropW(root,L"OkuRead.App.SettingsOpen",nullptr);
        pause_auto(AutoRefreshPolicy::Pause::settings,false);
    }
    void open_settings(){
        if(flyout.opened()){close_settings(true);return;}
        MONITORINFO info{sizeof(info)};
        demand(GetMonitorInfoW(MonitorFromWindow(root,MONITOR_DEFAULTTONEAREST),&info)!=FALSE,"Settings work area unavailable.");
        pause_auto(AutoRefreshPolicy::Pause::settings,true);
        SettingsFlyout::Input input;
        input.owner=root;input.anchor=more_button;input.style=&style;input.settings=preferences;input.work=usable_work(info.rcWork);
        input.affinity=screenshots && !busy?WDA_NONE:WDA_EXCLUDEFROMCAPTURE;input.properties=names.get();
        if(screenshots && screenshot_testing)input.notice=L"Screenshot testing is on. Exclusion returns before every read.";
        input.screenshots=screenshots;
        input.screenshots_changed=[this](bool enabled){return share_screenshots(enabled);};
        input.changed=[this](const okuread::prototype::UiSettings& value,bool){preferences_changed(value);};
        input.startup_enabled=hooks.startup_enabled && hooks.startup_enabled();
        input.startup_changed=hooks.startup_changed;
        input.model_location=models_text;
        input.document_shortcut_available=(shortcut_mask&(1U<<2))!=0;input.shortcuts=shortcut_mask;
        {
            using namespace okuread::prototype;
            input.document_description=control_help(workflow_labels::read_document,workflow_shortcuts[2].chord,input.document_shortcut_available,HelpFor::description);
            input.document_help=control_help(workflow_labels::read_document,workflow_shortcuts[2].chord,input.document_shortcut_available,HelpFor::help_text);
        }
        flyout.open(std::move(input));
        SetPropW(root,L"OkuRead.App.SettingsOpen",reinterpret_cast<HANDLE>(1));
    }
    void preferences_changed(const okuread::prototype::UiSettings& value){
        const bool appearance_changed=value.appearance!=preferences.appearance;
        const bool cover_changed=value.cover_letters!=preferences.cover_letters;
        preferences=value;
        if(cover_changed){
            // The text on screen follows at once; a publication in flight repaints when it ends.
            SetPropW(root,L"OkuRead.App.CoverLetters",reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(value.cover_letters)));
            if(publishing)palette_pending=true;else refresh_palette();
        }
        if(!test_auto_interval_ms)auto_refresh.interval(std::chrono::milliseconds(value.interval_ms),steady_now());
        if(appearance_changed)apply_theme();
        apply_retention();
        if(hooks.preferences)hooks.preferences();
    }
    [[nodiscard]] LayoutRect usable_work(RECT work) const noexcept{
        LayoutRect result{work.left,work.top,work.right-work.left,work.bottom-work.top};
        if(test_work.cx)result.width=std::min<int>(result.width,test_work.cx);
        if(test_work.cy)result.height=std::min<int>(result.height,test_work.cy);
        return result;
    }
    void align_status_vertical(int measured_height){
        if(!status)return;
        const bool center=measured_height<=status_line && toolbar.status.height>status_line;
        const auto current=GetWindowLongPtrW(status,GWL_STYLE);
        const auto next=center?(current|SS_CENTERIMAGE):(current&~static_cast<LONG_PTR>(SS_CENTERIMAGE));
        if(next!=current){SetWindowLongPtrW(status,GWL_STYLE,next);InvalidateRect(status,nullptr,TRUE);}
    }
    void fit_status(){
        // Only a change in wrapped height moves the strip.
        const auto dc=GetDC(root);
        int height{};
        {
            GdiPick picked(dc,style.font);
            height=text_extent(dc,control_text(status),std::max(toolbar.status.width,1)).cy;
        }
        ReleaseDC(root,dc);
        const int floor_height=toolbar.status.y==toolbar.brand.y?std::max(status_line,toolbar.brand.height):status_line;
        if(height>toolbar.status.height || (height<toolbar.status.height && toolbar.status.height>floor_height))layout_toolbar();
        else align_status_vertical(height);
    }
    void place_toolbar_controls(){
        const auto place=[&](HWND item,const LayoutRect& box){MoveWindow(item,box.x,box.y-toolbar_scroll,box.width,box.height,TRUE);};
        place(status,toolbar.status);place(brand_label,toolbar.brand);
        place(pause_button,toolbar.pause);
        place(minimize_button,toolbar.minimize);
        if(testing_label && !testing_notice().empty())place(testing_label,testing_box);
        const std::array<HWND,3> commands{refresh,more_button,close};
        const std::array<HWND,3> switches{auto_button,targets,show_button};
        for(std::size_t i=0;i<commands.size();++i)place(commands[i],toolbar.commands[i]);
        for(std::size_t i=0;i<switches.size();++i)place(switches[i],toolbar.switches[i]);
    }
    void scroll_toolbar_to(int position){
        const auto value=std::clamp(position,0,std::max(0,toolbar.height-toolbar_viewport_height));
        if(value==toolbar_scroll)return;
        toolbar_scroll=value;SCROLLINFO info{sizeof(info),SIF_POS};info.nPos=value;SetScrollInfo(root,SB_VERT,&info,TRUE);
        place_toolbar_controls();InvalidateRect(root,nullptr,TRUE);
    }
    void ensure_toolbar_control(HWND child){
        if(!product() || !toolbar.width || !child || GetParent(child)!=root)return;
        RECT box{};GetWindowRect(child,&box);MapWindowPoints(nullptr,root,reinterpret_cast<POINT*>(&box),2);
        if(box.top<0)scroll_toolbar_to(toolbar_scroll+box.top);
        else if(box.bottom>toolbar_viewport_height)scroll_toolbar_to(toolbar_scroll+box.bottom-toolbar_viewport_height);
    }
    void layout_toolbar(){
        const std::array<HWND,6> tiles{pause_button,refresh,auto_button,targets,show_button,more_button};
        MONITORINFO monitor{sizeof(monitor)};
        demand(GetMonitorInfoW(MonitorFromWindow(root,MONITOR_DEFAULTTONEAREST),&monitor)!=FALSE,"Control work area unavailable.");
        const auto work=usable_work(monitor.rcWork);
        const auto dc=GetDC(root);
        {
            GdiPick picked(dc,style.font);
            const auto dpi=static_cast<int>(GetDpiForWindow(root));
            RECT frame{0,0,100,100};
            AdjustWindowRectExForDpi(&frame,static_cast<DWORD>(GetWindowLongPtrW(root,GWL_STYLE))&~WS_VSCROLL,FALSE,WS_EX_TOPMOST|WS_EX_APPWINDOW,static_cast<UINT>(dpi));
            const int chrome_width=(frame.right-frame.left)-100,chrome_height=(frame.bottom-frame.top)-100;
            StripInput in;
            in.padding=style.scale(10);in.gap=style.scale(4);
            in.available_width=work.width-chrome_width;
            for(std::size_t i=0;i<tiles.size();++i)in.tiles.widths.push_back(compact_width(dc,style,tiles[i],i>=2 && i<=4));
            // Pause/Resume must not resize the strip on each click.
            in.tiles.widths[0]=std::max<int>(in.tiles.widths[0],text_extent(dc,L"Resume").cx+style.scale(26)+text_extent(dc,L"M").cy);
            in.tiles.height=[&](std::size_t i,int width){return compact_height(dc,style,tiles[i],width,i>=2 && i<=4);};
            {
                GdiPick picked_brand(dc,brand_font?brand_font:style.font);
                in.brand_width=text_extent(dc,L"OkuRead").cx+style.scale(8);
                in.brand_height=text_extent(dc,L"M").cy;
            }
            in.close_size=std::max(style.scale(28),in.brand_height+style.scale(4));
            in.close_floor=style.scale(28); // Never below 28 px at 100 %; the name is never cut.
            const auto status_value=control_text(status);
            in.status_width=std::max<int>(text_extent(dc,L"Ready \u00b7 65536 words").cx,std::min<int>(text_extent(dc,status_value).cx,text_extent(dc,L"Ready \u00b7 65536 words").cx*2));
            status_line=text_extent(dc,L"M").cy;
            in.status_row_height=status_line;
            in.status_height=[&](int width){return text_extent(dc,status_value,std::max(width,1)).cy;};
            const auto measure_strip=[&](const StripInput& input){
                auto result=strip_layout(input);const auto notice=testing_notice();
                if(!notice.empty()){
                    const int width=result.width-2*input.padding;
                    const int height=text_extent(dc,notice,std::max(width,1)).cy;
                    testing_box={input.padding,result.height-input.padding+input.gap,width,height};
                    result.height=testing_box.bottom()+input.padding;
                }
                return result;
            };
            toolbar=measure_strip(in);
            const auto maximum_height=std::max(1,work.height-chrome_height);
            const bool scroll=toolbar.height>maximum_height;
            const auto scroll_width=scroll?GetSystemMetricsForDpi(SM_CXVSCROLL,static_cast<UINT>(dpi)):0;
            if(scroll){in.available_width-=scroll_width;toolbar=measure_strip(in);}
            align_status_vertical(in.status_height(std::max(toolbar.status.width,1)));
            toolbar_viewport_height=std::min(toolbar.height,maximum_height);
            toolbar_scroll=std::clamp(toolbar_scroll,0,std::max(0,toolbar.height-toolbar_viewport_height));
            ShowScrollBar(root,SB_VERT,scroll);
            SCROLLINFO scrolling{sizeof(scrolling),SIF_RANGE|SIF_PAGE|SIF_POS};
            scrolling.nMax=toolbar.height-1;scrolling.nPage=static_cast<UINT>(toolbar_viewport_height);scrolling.nPos=toolbar_scroll;
            SetScrollInfo(root,SB_VERT,&scrolling,TRUE);
            RECT old{};GetWindowRect(root,&old);
            const int fw=toolbar.width+chrome_width+scroll_width,fh=toolbar_viewport_height+chrome_height;
            SetPropW(root,L"OkuRead.App.ToolbarFits",reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(fh<=work.height && fw<=work.width)));
            SetPropW(root,L"OkuRead.App.ToolbarScrolls",reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(scroll)));
            const auto x=std::clamp<int>(old.left,work.x,std::max(work.x,work.right()-fw));
            const auto y=std::clamp<int>(old.top,work.y,std::max(work.y,work.bottom()-fh));
            SetWindowPos(root,nullptr,x,y,fw,fh,SWP_NOZORDER|SWP_NOACTIVATE);
            shape_toolbar();
        }
        ReleaseDC(root,dc);
        place_toolbar_controls();
    }
    double control_text_scale() const{
        if(test_control_scale)return std::clamp(test_control_scale/100.0,1.0,2.25);
        try{return std::clamp(winrt::Windows::UI::ViewManagement::UISettings().TextScaleFactor(),1.0,2.25);}
        catch(const winrt::hresult_error&){return 1.0;}
    }
    void rescale_controls(int dpi){
        const auto height=static_cast<int>(std::lround(MulDiv(11,dpi,72)*control_text_scale()));
        const auto replacement=CreateFontW(-height,0,0,0,FW_NORMAL,FALSE,FALSE,FALSE,DEFAULT_CHARSET,0,0,DEFAULT_QUALITY,DEFAULT_PITCH,L"Segoe UI");
        demand(replacement!=nullptr,"Native control font failed.");
        const auto next_brand=CreateFontW(-height,0,0,0,FW_SEMIBOLD,FALSE,FALSE,FALSE,DEFAULT_CHARSET,0,0,DEFAULT_QUALITY,DEFAULT_PITCH,L"Segoe UI");
        const auto previous=font;font=replacement;style.fonts(font,height,dpi);
        const auto previous_brand=brand_font;if(next_brand)brand_font=next_brand;
        for(const auto child:{status,testing_label,refresh,pause_button,more_button,minimize_button,close,auto_button,targets,show_button})
            SendMessageW(child,WM_SETFONT,reinterpret_cast<WPARAM>(font),FALSE);
        SendMessageW(brand_label,WM_SETFONT,reinterpret_cast<WPARAM>(brand_font?brand_font:font),FALSE);
        hint_style();
        if(previous)DeleteObject(previous);
        if(previous_brand && previous_brand!=brand_font)DeleteObject(previous_brand);
        SetPropW(root,L"OkuReadLines.ControlScalePercent",reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(std::lround(control_text_scale()*100))));
        layout_toolbar();RedrawWindow(root,nullptr,nullptr,RDW_INVALIDATE|RDW_ERASE|RDW_ALLCHILDREN);
        preparation.reflow();
    }
    void publication_properties()
    {
        SetPropW(root,L"OkuReadLines.Count",reinterpret_cast<HANDLE>(view->source.lines.size()));
        SetPropW(root,L"OkuReadLines.Blocks",reinterpret_cast<HANDLE>(view->block_targets.size()));
        SetPropW(root,L"OkuReadLines.RecognizedWords",reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(view->coverage.recognized)));
        SetPropW(root,L"OkuReadLines.UncertainWords",reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(view->coverage.uncertain)));
        const auto* snapshot=workflow.snapshot();
        SetPropW(root,L"OkuReadLines.Generation",reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(snapshot?snapshot->token.request:0)));
        if(product())SetPropW(root,L"OkuRead.App.DocumentWords",reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(snapshot && !workflow.paused()?snapshot->words:0)));
    }
    void finish_refresh(bool failed,bool defer_latency=false)
    {
        auto phase=clock_now();
        end_preparation();
        busy=false;KillTimer(root,1);KillTimer(root,7);slow_read_token.reset();
        const bool automatic=auto_request;auto_request=false;
        if(product() && workflow.paused()){
            auto_refresh.request_abandoned();hide_text();publication_properties();
            SetPropW(root,L"OkuReadLines.Busy",nullptr);enable_refresh(!channel_failed);
            announce(description());schedule_auto();return;
        }
        if(product() && (workflow.state()==okuread::prototype::WorkflowState::closed || workflow.state()==okuread::prototype::WorkflowState::quitting)){auto_refresh.request_abandoned();hide();return;}
        if(product() && !control_placed && !view->source.lines.empty()){
            RECT frame{};MONITORINFO monitor{sizeof(monitor)};GetWindowRect(root,&frame);
            demand(GetMonitorInfoW(MonitorFromWindow(root,MONITOR_DEFAULTTOPRIMARY),&monitor)!=FALSE,"Control work area unavailable.");
            const auto& work=monitor.rcWork;const auto position=place_source_controls(view->source,{work.left,work.top,work.right-work.left,work.bottom-work.top},frame.right-frame.left,frame.bottom-frame.top,MulDiv(8,GetDpiForWindow(root),96));
            SetWindowPos(root,nullptr,position.x,position.y,0,0,SWP_NOSIZE|SWP_NOZORDER|SWP_NOACTIVATE);control_placed=true;
        }
        demand(capture_policy(screenshots?WDA_NONE:WDA_EXCLUDEFROMCAPTURE),"Native refresh screenshot policy failed.");
        const bool refresh_available=!channel_failed;
        enable_refresh(refresh_available);
        SetPropW(root,L"OkuReadLines.Busy",nullptr);
        latency(L"OkuRead.Latency.ControlsUs",phase);
        if(palette_pending)refresh_palette();
        set_mode(workflow.hold_clicks());
        show_text();phase=clock_now();publication_properties();
        SetPropW(root,L"OkuReadLines.Ready",reinterpret_cast<HANDLE>(1));
        SetPropW(root,L"OkuReadLines.RefreshFailed",reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(failed)));
        latency(L"OkuRead.Latency.PublishMetadataUs",phase);
        phase=clock_now();
        // The workflow's own line, which names setup when setup stopped, so the
        // strip, tray and Read document agree (Opus, UI round 5).
        set_status(failed?(product()?workflow.brief():std::wstring(refresh_failed_label)):description(),okuread::prototype::speak_status(automatic,failed));
        if(product() && hooks.published)hooks.published();
        if(product()){
            if(auto_refresh.request_finished(steady_now(),!failed)){auto_stopped();announce(L"Auto refresh off · "+workflow.brief());}
            else schedule_auto();
        }
        latency(L"OkuRead.Latency.AnnounceUs",phase);
        if(read_clock.QuadPart)latency(L"OkuRead.Latency.ReadyUs",read_clock);
        if(!defer_latency)finish_latency();
    }
    void remember_source(HWND window) noexcept
    {
        if(product())return; // Only legacy generated fixtures need a source HWND.
        const auto candidate=window?GetAncestor(window,GA_ROOT):nullptr;
        DWORD process{};
        if(candidate)GetWindowThreadProcessId(candidate,&process);
        if(candidate && process && !own_process(process)) {
            source_foreground=candidate;source_process=process;
        }
        // WM_ACTIVATE explicitly permits a null other-window handle. Own
        // windows and these incomplete notifications do not revoke the last
        // external app; refresh_source validates its HWND and process at use.
    }
    HWND refresh_source() noexcept
    {
        // A UIA command can arrive while another app is still foreground.
        // Activation messages retain the previous app when our strip takes focus.
        const auto current=GetForegroundWindow();
        DWORD current_process{};
        if(current)GetWindowThreadProcessId(current,&current_process);
        if(current_process && !own_process(current_process))remember_source(current);
        DWORD process{};
        if(source_foreground && IsWindow(source_foreground))GetWindowThreadProcessId(source_foreground,&process);
        if(!process || process!=source_process || own_process(process))return nullptr;
        return source_foreground;
    }
    void toggle_overlay()
    {
        if(workflow.overlay_open())close_overlay();
        else refresh_request();
    }
    void refresh_request()
    {
        if(desktop_changing){desktop_manual_refresh=true;return;}
        if(!refreshable || publishing || clearing_view || closing_overlay || closing || channel_failed)return;
        if(product() && workflow.paused() && workflow.snapshot()){
            resuming_for_read=true;toggle_pause();resuming_for_read=false;
            if(workflow.paused() || !workflow.overlay_open())return;
        }
        if(busy && !product())return;
        if(busy)auto_request=false; // A person replaced the automatic read.
        if(auto_request && !automatic_start_allowed())return;
        const auto source=product()?nullptr:refresh_source();
        if(!source && !product()) {
            SetPropW(root,L"OkuReadLines.RefreshFailed",reinterpret_cast<HANDLE>(1));
            announce(source_unavailable_label);return;
        }
        pending_source=source;
        const auto effect=workflow.dispatch(okuread::prototype::WorkflowCommand::refresh);
        if(product() && !auto_request){pause_auto(AutoRefreshPolicy::Pause::user,false);pause_control();apply_retention();}
        if(product() && effect.show_controls && !controls_minimized && (!auto_request || !IsWindowVisible(root)))ShowWindow(root,SW_SHOWNOACTIVATE);
        if(effect.cancel){end_preparation();if(hooks.cancel)hooks.cancel();}
        if(!effect.start)return;
        begin_refresh(*effect.start,source);
    }
    void begin_refresh(okuread::RequestToken token,HWND source)
    {
        end_preparation();
        for(const auto* key:{L"OkuRead.App.PreparationComponent",L"OkuRead.App.PreparationComponents",L"OkuRead.App.PreparationPhase"})SetPropW(root,key,nullptr);
        read_clock=clock_now();
        if(product()){
            // Own surfaces stay visible but are verified excluded from capture.
            // Nothing is scheduled until this request has finished.
            if(!auto_request)close_settings(false);
            auto_refresh.request_started(steady_now());KillTimer(root,2);auto_properties();
        }
        SetPropW(root,L"OkuRead.Test.CloseSettled",nullptr);
        for(const auto* phase:{L"ReadyUs",L"TotalUs",L"HideUs",L"HideBatch",L"GroupUs",L"VisualUs",L"TargetUs",L"ModeUs",L"ControlsUs",
            L"ClipUs",L"RevealUs",L"AnnounceUs",L"RetireUs",L"VisualCreateUs",L"VisualPolicyUs",L"VisualRegionUs",
            L"VisualRasterUs",L"TargetCreateUs",L"TargetChildUs",L"TargetNamesUs",L"TargetPolicyUs",L"TargetRegionUs",
            L"TargetModeUs",L"Visuals",L"Targets",L"Hosts",L"RetireNamesUs",L"VisibilityBatch",L"RasterAllocations",L"RasterPeakBytes",
            L"RasterWorkspacePeakBytes",L"RasterWorkers",L"PreflightUs",L"UIFlushUs",L"UIFlushCalls",L"ReadQueueUs",
            L"DocumentHideUs",L"CaptureBarrierUs",L"CaptureBarrierCalls",L"CaptureBarrierPassed",L"CaptureBarrierFlushes",L"CaptureExposureSource",L"PaceWaitUs",L"PaceTimeout",L"BrokerFinishUs",
            L"ResultQueueUs",L"PublishPrepareUs",L"PublishCommitUs",L"PublishMetadataUs",L"ReclipUs",L"BuildSurfacesUs",L"PostCommitUs",L"WakeLeadUs"}){
            const auto name=std::wstring(L"OkuRead.Latency.")+phase;SetPropW(root,name.c_str(),nullptr);
        }
        busy=true;
        // Automatic work leaves the action available. A manual Refresh can
        // replace an automatic read through the existing request authority.
        if(!product() || !auto_request)enable_refresh(false);
        SetPropW(root,L"OkuReadLines.Busy",reinterpret_cast<HANDLE>(1));
        SetPropW(root,L"OkuReadLines.Ready",nullptr);
        // Every top-level drawing AND reading window must be excluded before
        // the broker's composition barrier. Keeping them visible avoids the
        // blank interval while capture, inference and publication are in flight.
        const auto hiding=clock_now();
        const bool hidden=product()? !flyout.opened():hide_text() && !flyout.opened();
        const bool excluded=capture_policy(WDA_EXCLUDEFROMCAPTURE);
        latency(L"OkuRead.Latency.HideUs",hiding);
        SetPropW(root,L"OkuRead.App.CaptureRetained",reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(product() && hidden && excluded)));
        // The excluded control strip stays visible. Screen OCR needs no
        // foreign HWND and never reads password/accessibility properties.
        if(product() && hooks.hide_document)hooks.hide_document();
        // The product broker performs the barrier after the document process
        // has also hidden. Repeating it here blocks the GUI for an additional
        // present without adding an ordering boundary. The pipe-only fixture
        // still needs its own barrier; the macro retains a measured control.
        bool composed=true;
        if(hidden && excluded && (!product() || OKUREAD_UI_COMPOSITION_BARRIER)){
            const auto barrier=clock_now();composed=SUCCEEDED(DwmFlush());
            latency(L"OkuRead.Latency.UIFlushUs",barrier);
            SetPropW(root,L"OkuRead.Latency.UIFlushCalls",reinterpret_cast<HANDLE>(1));
        }
        if(!hidden || !excluded || !composed) {
            (void)workflow.failed(token,okuread::prototype::WorkflowFailure::capture_exclusion);
            finish_refresh(true);return;
        }
        if(!product() || !auto_request)
            set_status(product()?description():L"Reading the screen. The previous snapshot is retained and will return if this read fails.",true);
        demand(SetTimer(root,1,125000,nullptr)!=0,"Native refresh deadline failed.");
        // A read started by hand that is still running after a while says so
        // once, with the step that works from any app (Neon, UI round 5).
        KillTimer(root,7);slow_read_token.reset();
        if(product() && !auto_request){
            slow_read_token=token;
            UINT slow_ms=5000;
            if(okuread::prototype::on_isolated_test_desktop())
                if(const auto test_ms=reinterpret_cast<UINT_PTR>(GetPropW(root,L"OkuRead.Test.SlowReadMs")))slow_ms=static_cast<UINT>(std::clamp<UINT_PTR>(test_ms,50,30000));
            (void)SetTimer(root,7,slow_ms,nullptr);
        }
        latency(L"OkuRead.Latency.PreflightUs",read_clock);
        if(product())hooks.read(token,source);
        else stream->send_event(101,token.session,token.request,reinterpret_cast<std::uint64_t>(source));
    }
    std::optional<RefreshUpdate> next_update(){return product()?hooks.take():stream->take();}
    void receive_refresh()
    {
        while(auto update=next_update()) {
            const auto received=clock_now();
            const auto active=workflow.active_request();
            if(update->transport_failed) {
                channel_failed=true;
                if(active)(void)workflow.failed(*active,okuread::prototype::WorkflowFailure::reader_lost);
                if(busy)finish_refresh(true);
                enable_refresh(false);continue;
            }
            const okuread::RequestToken token{update->header.session,update->header.request};
            if(product() && active && *active==token && (!workflow.accepts(token) || closing)) {
                const auto effect=workflow.failed(token,okuread::prototype::WorkflowFailure::ocr_worker);
                if(effect.start)begin_refresh(*effect.start,pending_source);
                else {
                    busy=false;KillTimer(root,1);KillTimer(root,7);slow_read_token.reset();auto_refresh.request_abandoned();
                    SetPropW(root,L"OkuReadLines.Busy",nullptr);enable_refresh(!channel_failed);
                    schedule_auto();
                }
                continue;
            }
            if(!active || *active!=token || !workflow.accepts(token) || closing)continue;
            if(update->posted.QuadPart)latency(L"OkuRead.Latency.ResultQueueUs",update->posted,received);
            if(update->header.kind==2) {
                // The broker names the cause when it knows one (Opus, UI round 5).
                // A read that stopped while the setup card is open, with no named
                // cause, is a setup that did not finish (finished steps are kept).
                auto cause=update->failure<okuread::prototype::workflow_failure_count?static_cast<okuread::prototype::WorkflowFailure>(update->failure):okuread::prototype::WorkflowFailure::ocr_worker;
                if((cause==okuread::prototype::WorkflowFailure::ocr_worker || cause==okuread::prototype::WorkflowFailure::timed_out) && preparation.opened())cause=okuread::prototype::WorkflowFailure::setup;
                (void)workflow.failed(token,cause);
                finish_refresh(true);if(stream)stream->send_event(104,token.session,token.request);continue;
            }
            auto previous_workflow=workflow;
            const bool retaining=product() && grouped && auto_request && workflow.snapshot() && workflow.snapshot()->token.session==token.session;
            OverlayStability stability;
            const auto snapped=retaining?stabilize_overlay(view->source,update->source,&stability):0;
            SetPropW(root,L"OkuRead.App.StabilizedLines",reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(snapped)));
            SetPropW(root,L"OkuRead.App.StabilizedWords",reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(stability.words)));
            SetPropW(root,L"OkuRead.App.StabilizedProjectedWords",reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(stability.projected_words)));
            SetPropW(root,L"OkuRead.App.FollowedMotionWords",reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(stability.motion_words)));
            SetPropW(root,L"OkuRead.App.StabilizationAbandoned",reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(stability.abandoned)));
            SetPropW(root,L"OkuRead.App.RevertedWords",reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(stability.reverted_words)));
            SetPropW(root,L"OkuRead.App.ConsensusWords",reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(stability.consensus_words)));
            SetPropW(root,L"OkuRead.App.ShapeRejections",reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(stability.shape_rejections)));
            SetPropW(root,L"OkuRead.App.PositionRejections",reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(stability.position_rejections)));
            SetPropW(root,L"OkuRead.App.AmbiguousWords",reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(stability.ambiguous_words)));
            SetPropW(root,L"OkuRead.App.ColourChanges",reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(stability.colour_changes)));
            auto replacement=std::make_unique<Presentation>(std::move(update->source),CoverageNumbers{update->recognized,update->uncertain});
            auto previous=std::move(view);
            retained_view=previous.get();reused={};
            struct PublicationGuard { Application& app;explicit PublicationGuard(Application& value):app(value){app.publishing=true;}~PublicationGuard(){app.planes_pending=false;app.retained_view=nullptr;app.reused={};app.publishing=false;app.settle_deferred_view();app.pause_control();if(std::exchange(app.deferred_refresh,false) && app.root && !app.closing)PostMessageW(app.root,refresh_message,0,0);} } guard{*this};
            view=std::move(replacement);
            try {
                latency(L"OkuRead.Latency.PublishPrepareUs",received);
                const auto building=clock_now();
                build_surfaces(false,retaining?previous.get():nullptr);
                latency(L"OkuRead.Latency.BuildSurfacesUs",building);
                const auto committing=clock_now();
                if(fail_replacement) { fail_replacement=false;throw std::runtime_error("Generated native publication failure."); }
                if(!workflow.accepts(token)) {
                    hide_text();restore_reused(*previous);restore_presentation(previous);deferred_clear=true;
                    (void)workflow.failed(token,okuread::prototype::WorkflowFailure::ocr_worker);return;
                }
                (void)workflow.completed(token,update->document?std::move(*update->document):transcript(),update->document?update->document_words:word_count(view->source),update->document?update->document_lines:static_cast<unsigned>(view->source.lines.size()));
                latency(L"OkuRead.Latency.PublishCommitUs",committing);
                const auto post_commit=clock_now();
                planes_pending=true;
                set_mode(workflow.hold_clicks());
                finish_refresh(false,true);
                latency(L"OkuRead.Latency.PostCommitUs",post_commit);
                const auto retirement=clock_now();
                retained_view=nullptr;
                previous->block_targets.clear();latency(L"OkuRead.Latency.RetireNamesUs",retirement);
                previous.reset(); // Old providers retire only after the replacement is ready.
                latency(L"OkuRead.Latency.RetireUs",retirement);
                finish_latency();
            }catch(...) {
                // Why placement failed, as three numbers the owner can report:
                // the publication stage, the source line of the failed check
                // (0 when the failure was not a check) and a three-digit
                // FNV-1a code of the failure's fixed message. Nothing is saved.
                const auto placement_where=native::failure_context;
                const auto placement_reason=[]()->unsigned{
                    std::string text;try{throw;}catch(const std::exception& error){text=error.what();}catch(...){text="unknown";}
                    std::uint32_t hash=2166136261U;for(const unsigned char c:text){hash^=c;hash*=16777619U;}
                    return hash%1000U;}();
                if(root){
                    SetPropW(root,L"OkuRead.App.PlacementFailureStage",reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(placement_where.stage)));
                    SetPropW(root,L"OkuRead.App.PlacementFailureLine",reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(placement_where.check_line)));
                    SetPropW(root,L"OkuRead.App.PlacementFailureReason",reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(placement_reason+1)));
                }
                restore_reused(*previous);
                if(product() && !workflow.accepts(token)){
                    hide_text();restore_presentation(previous);deferred_clear=true;
                    (void)workflow.failed(token,okuread::prototype::WorkflowFailure::ocr_worker);continue;
                }
                if(product() && !retaining && update->document && !closing && root && workflow.accepts(token)) {
                    hide_text();view->surfaces.clear();view->group_surfaces.clear();view->block_targets.clear();view->reading_hosts.clear();
                    view->source.lines.clear();view->paragraphs.clear();view->visual_groups.clear();
                    (void)workflow.completed(token,std::move(*update->document),update->document_words,update->document_lines);
                    (void)workflow.overlay_unavailable(token);finish_refresh(false);
                    announce(okuread::prototype::placement_failed_line(
                             std::to_wstring(placement_where.stage)+L" "+std::to_wstring(placement_where.check_line)+L" "+std::to_wstring(placement_reason)));continue;
                }
                if(retaining)hide_presentation(*view);else hide_text();
                restore_presentation(previous);
                if(closing || !root)return;
                const bool holds=workflow.hold_clicks();workflow=std::move(previous_workflow);
                (void)workflow.set_hold_clicks(holds);
                (void)workflow.failed(token,okuread::prototype::WorkflowFailure::invalid_result);
                finish_refresh(true);
            }
            if(closing || !root)return;
            if(stream)stream->send_event(104,token.session,token.request);
        }
    }
    void exclusions(bool publication_commit=false)
    {
        if (closing || !root)
            return;
        auto* shown=publishing && !publication_commit?retained_view:view.get();
        if(!shown)return;
        RECT controls{};
        if(!controls_minimized)GetWindowRect(root, &controls);
        for (const auto &line : shown->surfaces)if(line)
            line->exclude(controls);
        for (const auto &host : shown->reading_hosts)if(host)
            host->exclude(controls);
        for (const auto &visual : shown->group_surfaces)if(visual)
            visual->exclude(controls);
        if(shown!=view.get())return;
        const auto covered = covered_source_words(
            view->source, {controls.left, controls.top, controls.right - controls.left, controls.bottom - controls.top});
        if (covered != covered_words)
        {
            covered_words = covered;
            const auto text=description();
            if(control_text(status)!=text)set_status(text,!(product() && auto_refresh.enabled()));
        }
        SetPropW(root, L"OkuReadLines.CoveredWords", reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(covered)));
    }
    void set_mode(bool value)
    {
        const auto phase=clock_now();
        const bool previous=workflow.hold_clicks();
        if(refreshable)(void)workflow.set_hold_clicks(value);
        if(product()){
            value=workflow.hold_clicks();
            if((SendMessageW(targets,BM_GETCHECK,0,0)==BST_CHECKED)==value)
                SendMessageW(targets,BM_SETCHECK,value?BST_UNCHECKED:BST_CHECKED,0);
        }
        for (const auto &line : view->surfaces)
            line->mode(value);
        for (const auto &host : view->reading_hosts)
            host->mode(value);
        if(retained_view && retained_view!=view.get())for(const auto& host:retained_view->reading_hosts)if(host)host->mode(value);
        SetPropW(root, L"OkuReadLines.ReadingTargets", reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(value && !workflow.paused())));
        latency(L"OkuRead.Latency.ModeUs",phase);
        if(product() && value!=previous){
            NotifyWinEvent(EVENT_OBJECT_STATECHANGE,targets,OBJID_CLIENT,CHILDID_SELF);
            announce(okuread::prototype::switch_line(okuread::prototype::Switch::click_through,!value,workflow.paused()));
        }
    }
    void clear_view() noexcept{
        if(clearing_view)return;clearing_view=true;
        retire_surfaces();
        view->paragraphs.clear();view->visual_groups.clear();view->source.lines.clear();view->coverage={};covered_words=0;
        clearing_view=false;
    }
    void retire_surfaces() noexcept{
        // Removing native annotations may enter accessibility clients. Keep
        // reentrant commands away from containers while their destructors run.
        const bool already_clearing=clearing_view;clearing_view=true;
        view->block_targets.clear();view->reading_hosts.clear();view->group_surfaces.clear();view->surfaces.clear();
        clearing_view=already_clearing;
    }
    void settle_deferred_view() noexcept{
        if(!deferred_clear)return;
        if(workflow.paused())retire_surfaces();else clear_view();
        deferred_clear=false;publication_properties();close_settled();
    }
    void close_settled() noexcept{
        // Hiding/revocation happens before deferred provider retirement.
        // A hidden root alone is not an acknowledgement that a reentrant
        // Close has unwound the publication stack and retired its targets.
        if(root && !publishing && !deferred_clear && !workflow.snapshot() &&
           (workflow.state()==okuread::prototype::WorkflowState::closed || workflow.state()==okuread::prototype::WorkflowState::quitting))
            SetPropW(root,L"OkuRead.Test.CloseSettled",reinterpret_cast<HANDLE>(1));
    }
    void close_overlay(bool quit=false)
    {
        if(!product()) {SendMessageW(root,WM_CLOSE,0,0);return;}
        if(closing_overlay || clearing_view || closing)return;
        SetPropW(root,L"OkuRead.Test.CloseSettled",nullptr);
        struct Guard{bool& value;Guard(bool& flag):value(flag){value=true;}~Guard(){value=false;}} guard{closing_overlay};
        if(hooks.stop_activation)hooks.stop_activation();
        desktop_controls_visible=desktop_manual_refresh=false;
        controls_minimized=false;SetPropW(root,L"OkuRead.App.ControlsMinimized",nullptr);
        desktop_changing=false;pause_auto(AutoRefreshPolicy::Pause::desktop,false);
        SetPropW(root,L"OkuRead.App.DesktopChanging",nullptr);
        if(publishing)SetPropW(root,L"OkuRead.Test.CloseDuringPublication",reinterpret_cast<HANDLE>(1));
        (void)workflow.dispatch(quit?okuread::prototype::WorkflowCommand::quit:okuread::prototype::WorkflowCommand::close_overlay);
        busy=false;KillTimer(root,1);KillTimer(root,7);slow_read_token.reset();auto_request=false;
        // Close, lock, suspend and display changes all arrive here. Auto
        // refresh ends with the session and only a person can turn it on again.
        auto_refresh.request_abandoned();
        const bool auto_was_on=auto_refresh.enabled();auto_refresh.disable();
        if(auto_was_on)auto_stopped();else{KillTimer(root,2);auto_properties();}
        pause_auto(AutoRefreshPolicy::Pause::user,false);pause_control();
        close_settings(false);show_drawings=true;
        hide();
        if(hooks.cancel)hooks.cancel();if(hooks.hide_document)hooks.hide_document();
        if(publishing)deferred_clear=true;else clear_view();publication_properties();
        SetPropW(root,L"OkuReadLines.Busy",nullptr);SetPropW(root,L"OkuReadLines.Ready",reinterpret_cast<HANDLE>(1));
        enable_refresh(!channel_failed);SendMessageW(targets,BM_SETCHECK,BST_CHECKED,0);
        SendMessageW(show_button,BM_SETCHECK,BST_CHECKED,0);SetPropW(root,L"OkuRead.App.ShowText",reinterpret_cast<HANDLE>(1));
        SetPropW(root,L"OkuReadLines.ReadingTargets",nullptr);
        announce(workflow.brief());
        close_settled();
        if(quit){closing=true;if(hooks.quit)hooks.quit();PostQuitMessage(0);}
    }
    bool leave_virtual_desktop(){
        if(desktop_changing)return true;
        if(publishing || clearing_view || closing_overlay || closing)return false;
        desktop_controls_visible=!controls_minimized && (IsWindowVisible(root) || workflow.overlay_open());
        desktop_changing=true;desktop_manual_refresh=false;
        pause_auto(AutoRefreshPolicy::Pause::desktop,true);
        (void)workflow.virtual_desktop_changed();
        busy=false;auto_request=false;read_clock={};KillTimer(root,1);KillTimer(root,7);slow_read_token.reset();
        auto_refresh.request_abandoned();end_preparation();close_settings(false);
        hide_text();ShowWindow(root,SW_HIDE);
        if(hooks.cancel)hooks.cancel();if(hooks.hide_document)hooks.hide_document();
        clear_view();publication_properties();pause_control();
        source_foreground=pending_source=nullptr;source_process=0;
        SetPropW(root,L"OkuReadLines.Busy",nullptr);SetPropW(root,L"OkuReadLines.Ready",reinterpret_cast<HANDLE>(1));
        enable_refresh(!channel_failed);
        SetPropW(root,L"OkuRead.App.DesktopChanging",reinterpret_cast<HANDLE>(1));
        return true;
    }
    void enter_virtual_desktop(){
        if(!desktop_changing || closing)return;
        desktop_changing=false;
        SetPropW(root,L"OkuRead.App.DesktopChanging",nullptr);
        pause_auto(AutoRefreshPolicy::Pause::desktop,false);
        demand(capture_policy(screenshots?WDA_NONE:WDA_EXCLUDEFROMCAPTURE),"Virtual desktop capture policy failed.");
        if(desktop_controls_visible)ShowWindow(root,SW_SHOWNOACTIVATE);
        const bool requested=desktop_manual_refresh;desktop_manual_refresh=false;
        if(requested || (auto_refresh.enabled() && !workflow.paused())){
            auto_request=!requested;refresh_request();
        }else if(desktop_controls_visible){
            announce(workflow.paused()?L"Paused":L"Desktop changed · Refresh to read");
        }
    }
    void minimize_controls(){
        if(!product())return;
        close_settings(false);controls_minimized=true;
        exclusions();
        SetPropW(root,L"OkuRead.App.ControlsMinimized",reinterpret_cast<HANDLE>(1));
        announce(okuread::prototype::minimized_line((shortcut_mask&(1U<<1))!=0,tray_available));
        ShowWindow(root,SW_HIDE);
    }
    void show_controls(bool focus=true){
        const bool was_minimized=controls_minimized;
        controls_minimized=false;SetPropW(root,L"OkuRead.App.ControlsMinimized",nullptr);
        if(preparation.opened()){
            if(!IsWindowVisible(root))ShowWindow(root,SW_SHOWNOACTIVATE);
            if(focus)preparation.focus();
            return;
        }
        (void)workflow.dispatch(okuread::prototype::WorkflowCommand::show_controls);
        ShowWindow(root,focus?SW_SHOWNORMAL:SW_SHOWNOACTIVATE);if(focus){SetForegroundWindow(root);SetFocus(product()?resting_focus():refresh);}exclusions();
        if(was_minimized)announce(description());
    }
    // Settings, Advanced (decision 0025): ordinary screenshots show OkuRead's text.
    // No badge, no title note; kept in memory only, so it is off at the next start.
    // Every read still excludes every OkuRead window first (begin_refresh).
    bool share_screenshots(bool enabled){
        screenshot_testing=false;
        // A window that refuses the change leaves everything excluded, which is the safe side.
        try{screenshots_allowed(enabled);}
        catch(...){screenshots=false;(void)capture_policy(WDA_EXCLUDEFROMCAPTURE);flyout.affinity(WDA_EXCLUDEFROMCAPTURE);}
        SetPropW(root,L"OkuRead.App.ScreenshotsShared",reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(screenshots)));
        if(hooks.capture_changed)hooks.capture_changed();
        return screenshots==enabled;
    }
    void screenshots_allowed(bool allowed){
        screenshots=allowed;const DWORD policy=allowed && !busy?WDA_NONE:WDA_EXCLUDEFROMCAPTURE;
        demand(capture_policy(policy),"Native capture policy failed.");
        flyout.affinity(policy);
        SetWindowTextW(root,window_title().c_str());
        if(product() && testing_label){SetWindowTextW(testing_label,testing_notice().c_str());ShowWindow(testing_label,testing_notice().empty()?SW_HIDE:SW_SHOW);layout_toolbar();}
    }
    static LRESULT CALLBACK procedure(HWND window, UINT message, WPARAM wp, LPARAM lp) noexcept
    {
        auto *self = reinterpret_cast<Application *>(GetWindowLongPtrW(window, GWLP_USERDATA));
        if (message == WM_NCCREATE)
        {
            self = static_cast<Application *>(reinterpret_cast<CREATESTRUCTW *>(lp)->lpCreateParams);
            self->root = window;
            SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        }
        if (!self)
            return DefWindowProcW(window, message, wp, lp);
        try
        {
            if(self->hooks.message && self->hooks.message(message,wp,lp))return 0;
            switch (message)
            {
            case WM_NOTIFY:{
                auto* info=reinterpret_cast<NMTTDISPINFOW*>(lp);
                if(self->hints && info && info->hdr.hwndFrom==self->hints && info->hdr.code==TTN_GETDISPINFOW){
                    self->hint_text=self->hint_for(reinterpret_cast<HWND>(info->lParam));
                    info->lpszText=self->hint_text.data();info->hinst=nullptr;return 0;
                }
                break;
            }
            case WM_EXITSIZEMOVE:
                self->hint_style();
                break;
            case WM_SHOWWINDOW:
                if(!wp && self->hints)SendMessageW(self->hints,TTM_POP,0,0);
                break;
            case WM_ENTERMENULOOP:
            case WM_EXITMENULOOP:
                // System and tray menus are not capture-excluded windows.
                okuread::native_app::capture_exposure().note(okuread::native_app::CaptureExposure::menu);
                break;
            case WM_ENTERSIZEMOVE:
                if(self->product())self->control_placed=true;
                break;
            case WM_ACTIVATE:
                // On deactivation lParam is the app the person just selected.
                // Retain it even if the next activation has no other HWND.
                if(self->refreshable)
                    self->remember_source(reinterpret_cast<HWND>(lp));
                break;
            case refresh_message:
                if(self->publishing){self->deferred_refresh=true;return 0;}
                if((self->stream || self->hooks.take) && !self->closing)self->receive_refresh();
                return 0;
            case WM_TIMER:
                if(wp==6){KillTimer(window,6);PostMessageW(window,WM_APP+191,0,0);return 0;}
                if(wp==2) {KillTimer(window,2);self->auto_tick();return 0;}
                if(wp==7){
                    KillTimer(window,7);
                    const auto expected=std::exchange(self->slow_read_token,std::nullopt);
                    const auto active=self->workflow.active_request();
                    if(self->product() && self->busy && !self->auto_request && !self->preparation.opened() &&
                       !self->publishing && !self->closing && expected && active && *active==*expected){
                        self->announce(L"Still reading · Pause to stop");
                        const auto said=reinterpret_cast<UINT_PTR>(GetPropW(window,L"OkuRead.App.SlowReadSaid"));
                        SetPropW(window,L"OkuRead.App.SlowReadSaid",reinterpret_cast<HANDLE>(said+1));
                    }
                    return 0;
                }
                if(wp==1 && self->busy) {
                    // The worker has already completed once publication
                    // begins. Never let a queued read timer reveal half of
                    // the replacement during a cooperative UI checkpoint.
                    if(self->publishing)return 0;
                    if(const auto active=self->workflow.active_request())
                        (void)self->workflow.failed(*active,self->preparation.opened()?okuread::prototype::WorkflowFailure::setup:okuread::prototype::WorkflowFailure::timed_out);
                    self->finish_refresh(true);
                }
                return 0;
            case WM_COMMAND:
                if(LOWORD(wp)==minimize_id && self->product()){self->minimize_controls();return 0;}
                if(LOWORD(wp)==refresh_id) { self->refresh_request();return 0; }
                if(LOWORD(wp)==pause_id) { self->toggle_pause();return 0; }
                if(LOWORD(wp)==document_id && self->hooks.document){
                    if(lp && reinterpret_cast<HWND>(lp)!=self->flyout.window())return 0;
                    self->close_settings(false);self->hooks.document();return 0;
                }
                if(LOWORD(wp)==more_id && self->product()){self->open_settings();return 0;}
                if(LOWORD(wp)==auto_refresh_id && self->auto_button){self->set_auto_refresh(SendMessageW(self->auto_button,BM_GETCHECK,0,0)==BST_CHECKED);return 0;}
                if(LOWORD(wp)==show_text_id && self->show_button){self->set_show_text(SendMessageW(self->show_button,BM_GETCHECK,0,0)==BST_CHECKED);return 0;}
                if(LOWORD(wp)==quit_id && self->product()){self->close_overlay(true);return 0;}
                if (LOWORD(wp) == close_id)
                {
                    SendMessageW(window, WM_CLOSE, 0, 0);
                    return 0;
                }
                if (LOWORD(wp) == targets_id)
                {
                    self->set_mode(self->hold_requested());
                    return 0;
                }
                break;
            case toolbar_focus_message:
                self->ensure_toolbar_control(reinterpret_cast<HWND>(wp));return 0;
            case private_toolbar_focus_message:
                if(okuread::prototype::on_isolated_test_desktop() && self->product()){
                    const auto child=reinterpret_cast<HWND>(wp);
                    if(child && GetParent(child)==window && IsWindowEnabled(child))SetFocus(child);
                }
                return 0;
            case WM_MOUSEWHEEL:
                if(self->product() && self->toolbar_viewport_height){self->scroll_toolbar_to(self->toolbar_scroll-GET_WHEEL_DELTA_WPARAM(wp)*self->style.scale(48)/WHEEL_DELTA);return 0;}
                break;
            case WM_VSCROLL:
                if(self->product() && self->toolbar_viewport_height){
                    SCROLLINFO info{sizeof(info),SIF_ALL};GetScrollInfo(window,SB_VERT,&info);
                    const auto page=std::max(1,self->toolbar_viewport_height-self->style.scale(24));
                    switch(LOWORD(wp)){
                    case SB_LINEUP:self->scroll_toolbar_to(self->toolbar_scroll-self->style.scale(48));break;
                    case SB_LINEDOWN:self->scroll_toolbar_to(self->toolbar_scroll+self->style.scale(48));break;
                    case SB_PAGEUP:self->scroll_toolbar_to(self->toolbar_scroll-page);break;
                    case SB_PAGEDOWN:self->scroll_toolbar_to(self->toolbar_scroll+page);break;
                    case SB_TOP:self->scroll_toolbar_to(0);break;
                    case SB_BOTTOM:self->scroll_toolbar_to(self->toolbar.height);break;
                    case SB_THUMBPOSITION:case SB_THUMBTRACK:self->scroll_toolbar_to(info.nTrackPos);break;
                    default:break;
                    }
                    return 0;
                }
                break;
            case settings_dismiss_message:
                if(self->product()){
                    self->focus_settings=wp==0 && GetForegroundWindow()!=window;
                    self->close_settings(wp!=0 || GetForegroundWindow()==window);
                    return 0;
                }
                break;
            case WM_ERASEBKGND:
                if(self->product() && self->style.window){
                    RECT area{};GetClientRect(window,&area);paint_shell(reinterpret_cast<HDC>(wp),area,self->style,self->style.palette.high_contrast?0:24);return 1;
                }
                break;
            case WM_PAINT:
                if(self->product() && self->style.window){
                    PAINTSTRUCT paint{};const auto dc=BeginPaint(window,&paint);
                    RECT area{};GetClientRect(window,&area);paint_shell(dc,area,self->style,self->style.palette.high_contrast?0:24);
                    EndPaint(window,&paint);return 0;
                }
                break;
            case WM_PRINTCLIENT:
                if(self->product() && self->style.window){
                    RECT area{};GetClientRect(window,&area);paint_shell(reinterpret_cast<HDC>(wp),area,self->style,self->style.palette.high_contrast?0:24);return 0;
                }
                break;
            case WM_NCHITTEST:
                if(self->product()){
                    POINT point{static_cast<short>(LOWORD(lp)),static_cast<short>(HIWORD(lp))};ScreenToClient(window,&point);
                    if(point.y>=0 && point.y<self->toolbar.brand.bottom()-self->toolbar_scroll &&
                       (self->toolbar.brand_alone || point.x<self->toolbar.minimize.x))return HTCAPTION;
                }
                break;
            case WM_CTLCOLORSTATIC:
                if(self->product() && self->style.window){
                    const auto child=reinterpret_cast<HWND>(lp);
                    const bool secondary=child==self->testing_label || child==self->brand_label;
                    SetTextColor(reinterpret_cast<HDC>(wp),colorref(secondary?self->style.palette.muted:self->style.palette.text));
                    SetBkColor(reinterpret_cast<HDC>(wp),colorref(self->style.palette.window));
                    return reinterpret_cast<LRESULT>(self->style.window);
                }
                break;
            case WM_THEMECHANGED:
                self->apply_theme();
                break;
            case WM_SETTINGCHANGE:
                if(self->product() && self->toolbar.width){self->close_settings(true);self->apply_theme();self->rescale_controls(static_cast<int>(GetDpiForWindow(window)));}
                break;
            case WM_DPICHANGED:
                if(self->product())okuread::native_app::app_window_icons(window);
                if(self->product() && self->toolbar.width){
                    self->close_settings(false);
                    const auto* suggested=reinterpret_cast<const RECT*>(lp);
                    SetWindowPos(window,nullptr,suggested->left,suggested->top,suggested->right-suggested->left,suggested->bottom-suggested->top,SWP_NOZORDER|SWP_NOACTIVATE);
                    self->rescale_controls(HIWORD(wp));return 0;
                }
                break;
            case WM_SETFOCUS:
                if(self->focus_settings && self->more_button){self->focus_settings=false;SetFocus(self->more_button);return 0;}
                if(self->product()){
                    // Paused: Resume. During a read started from Refresh: the strip itself.
                    if(const auto target=self->resting_focus();target!=window)SetFocus(target);
                    return 0;
                }
                if(self->refresh)SetFocus(self->refresh);
                else if (self->targets)
                    SetFocus(self->targets);
                return 0;
            case WM_CLOSE:
                if(self->product()){self->close_overlay();return 0;}
                if (!self->closing)
                {
                    (void)self->workflow.dispatch(okuread::prototype::WorkflowCommand::close_overlay);
                    self->closing = true;
                    self->hide();
                    DestroyWindow(window);
                }
                return 0;
            case WM_DESTROY:
                PostQuitMessage(0);
                return 0;
            case WM_NCDESTROY:
                self->root = nullptr;
                SetWindowLongPtrW(window, GWLP_USERDATA, 0);
                break;
            case WM_SYSCOMMAND:
                if(self->product() && (wp&0xfff0)==SC_MINIMIZE){self->minimize_controls();return 0;}
                break;
            case WM_WINDOWPOSCHANGED:
                if (!self->closing)
                    self->exclusions();
                break;
            case WM_SYSCOLORCHANGE:
                // Never introduce linked-font GDI work while a plain raster
                // job is in flight. Publication drains it before repainting.
                if(self->publishing){
                    self->palette_pending=true;
                    const auto count=reinterpret_cast<UINT_PTR>(GetPropW(window,L"OkuRead.Test.PaletteDeferred"));
                    SetPropW(window,L"OkuRead.Test.PaletteDeferred",reinterpret_cast<HANDLE>(count+1));
                }else self->refresh_palette();
                self->set_mode(self->hold_requested());
                self->apply_theme();
                break;
            case WM_DISPLAYCHANGE:
                if(self->product()){
                    self->close_overlay();
                    (void)self->workflow.invalidate(okuread::prototype::WorkflowInvalidation::display_changed);
                    self->announce(self->workflow.brief());return 0;
                }
                self->closing = true;
                self->hide();
                PostQuitMessage(3);
                return 0;
            default:
                break;
            }
        }
        catch (...)
        {
            if(!self->product() || self->diagnostics_enabled)native::report_failure();
            self->hide();
            PostQuitMessage(1);
            return 0;
        }
        return DefWindowProcW(window, message, wp, lp);
    }
    native::Appearance appearance() const
    {
        if (!grouped)
            return native::Appearance::diagnostic_outline;
        HIGHCONTRASTW contrast{sizeof(contrast)};
        const bool system = SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(contrast), &contrast, 0) &&
                            (contrast.dwFlags & HCF_HIGHCONTRASTON);
        return system || force_high_contrast ? native::Appearance::high_contrast : native::Appearance::source_colors;
    }
    void publication_messages()
    {
        if(!product() || !publishing)return;
        // Only our GUI thread's queue. In particular, allow pending Close,
        // hotkeys and sent accessibility/hit-test queries between allocations.
        // The publication guard defers destructive clears, and the caller
        // rechecks session authority after every potentially reentrant step.
        MSG message{};
        const auto began=GetTickCount64();
        for(unsigned count=0;count<16 && GetTickCount64()-began<2 && PeekMessageW(&message,nullptr,0,0,PM_REMOVE);++count){
            if(message.message==WM_QUIT){PostQuitMessage(static_cast<int>(message.wParam));break;}
            dispatch_message(message);
        }
    }
    void dispatch_message(MSG &message)
    {
        // Use the same keyboard/dialog routing during publication and idle.
        if(preparation.route(message))return;
        if(flyout.route(message))return;
        // Alt+P pauses; it stays the way back as well, like Ctrl+Alt+Shift+P.
        // (The button shows Alt+U while paused, so that Alt+R stays Refresh.)
        if(product() && message.message==WM_SYSCHAR && (message.wParam==L'p' || message.wParam==L'P') && workflow.paused() &&
           (message.hwnd==root || IsChild(root,message.hwnd))){toggle_pause();return;}
        // Focus is parked on the strip while a read started from Refresh runs:
        // Enter does nothing until that read ends, as on the disabled button.
        if(product() && message.message==WM_KEYDOWN && message.wParam==VK_RETURN && focus_parked && GetFocus()==root)return;
        // F6 moves between the strip and the setup card (Neon, UI round 5).
        if(product() && message.message==WM_KEYDOWN && message.wParam==VK_F6 && preparation.opened() &&
           (message.hwnd==root || IsChild(root,message.hwnd))){preparation.focus();return;}
        if(product() && message.message==WM_KEYDOWN){
            if(message.wParam==VK_RETURN && (GetFocus()==targets || GetFocus()==auto_button || GetFocus()==show_button)){
                SendMessageW(GetFocus(),BM_CLICK,0,0);return;
            }
            const std::array<HWND,6> items{pause_button,refresh,auto_button,targets,show_button,more_button};
            const auto current=std::find(items.begin(),items.end(),GetFocus());
            if(current!=items.end() && (message.wParam==VK_LEFT || message.wParam==VK_RIGHT || message.wParam==VK_UP || message.wParam==VK_DOWN || message.wParam==VK_HOME || message.wParam==VK_END)){
                const int direction=message.wParam==VK_LEFT || message.wParam==VK_UP ? -1 : 1;
                int index=message.wParam==VK_HOME ? -1 : message.wParam==VK_END ? static_cast<int>(items.size()) : static_cast<int>(current-items.begin());
                const int step=message.wParam==VK_HOME ? 1 : message.wParam==VK_END ? -1 : direction;
                for(std::size_t count=0;count<items.size();++count){index=(index+step+static_cast<int>(items.size()))%static_cast<int>(items.size());if(IsWindowEnabled(items[index])){SetFocus(items[index]);break;}}
                return;
            }
        }
        if(message.message==WM_KEYDOWN && message.wParam==VK_RETURN && GetFocus()!=close &&
           (!product() || GetFocus()==refresh || GetFocus()==root || GetFocus()==targets || GetFocus()==auto_button || GetFocus()==show_button)){
            if(refreshable){refresh_request();return;}
            const auto ignored=reinterpret_cast<UINT_PTR>(GetPropW(root,L"OkuReadLines.EnterIgnored"));
            SetPropW(root,L"OkuReadLines.EnterIgnored",reinterpret_cast<HANDLE>(ignored+1));return;
        }
        if(message.message==WM_KEYDOWN && message.wParam==VK_RETURN && product() &&
           (GetFocus()==more_button || GetFocus()==pause_button || GetFocus()==minimize_button || GetFocus()==close)){
            SendMessageW(GetFocus(),BM_CLICK,0,0);return;
        }
        if(message.message==WM_KEYDOWN && message.wParam==VK_ESCAPE){SendMessageW(root,WM_CLOSE,0,0);return;}
        if(!IsDialogMessageW(root,&message)){TranslateMessage(&message);DispatchMessageW(&message);}
    }
    // Parked workers retain no glyph data; all jobs drain before publication
    // returns and before the application destroys fonts or source generations.
    native::RasterPool* raster_workers()
    {
        unsigned count=OKUREAD_RASTER_WORKERS;
        wchar_t value[4]{};
        if(okuread::prototype::on_isolated_test_desktop() && GetEnvironmentVariableW(L"OKUREAD_TEST_RASTER_FOUR",value,4)==1 && value[0]==L'1')count=4;
        if(!raster_threads && count)
            raster_threads=std::make_unique<native::RasterPool>(count);
        return raster_threads.get();
    }
    // Decision 0026: the Settings option "Cover original letters" (round 8: the
    // seeded ink mask, with the round 7 fill on flat paper as its fallback).
    [[nodiscard]] native::PaperCover cover_mode() const noexcept{
        return product() && preferences.cover_letters?native::PaperCover::ink:native::PaperCover::none;
    }
    void refresh_palette() {
        palette_pending=false;
        const auto repaint=[&](Presentation& shown){
            for(const auto& line:shown.surfaces)if(line){line->appearance=appearance();line->rasterize(glyph_font,nullptr,&glyph_fonts);}
            for(const auto& visual:shown.group_surfaces)if(visual){visual->appearance=appearance();visual->cover=cover_mode();visual->rasterize(glyph_font,nullptr,{},&glyph_fonts);}
        };
        repaint(*view);if(retained_view && retained_view!=view.get())repaint(*retained_view);
    }
    // Rollback occurs before disposing either data owner. Kept objects never
    // change their Name or capture a reference into the new Presentation.
    void restore_presentation(std::unique_ptr<Presentation>& previous) noexcept {
        auto discarded=std::move(view);view=std::move(previous);retained_view=nullptr;
        const bool clearing=clearing_view;clearing_view=true;discarded.reset();clearing_view=clearing;
    }
    void restore_reused(Presentation& previous) noexcept {
        if(!reused.adopted)return;
        for(std::size_t i=0;i<reused.target_layouts.size();++i)if(reused.target_swapped[i]){
            auto& target=*view->block_targets[i];target.swap_layout(*reused.target_layouts[i]);
            reused.target_swapped[i]=false;(void)target.place();
        }
        for(std::size_t i=0;i<reused.hosts.size();++i)if(reused.hosts[i]!=SIZE_MAX){
            auto& host=*view->reading_hosts[i];std::swap(host.bounds,reused.host_bounds[i]);
            SetWindowPos(host.root,nullptr,host.bounds.x,host.bounds.y,host.bounds.width,host.bounds.height,SWP_NOZORDER|SWP_NOACTIVATE);
        }
        for(std::size_t i=0;i<reused.planes.size();++i)if(reused.plane_swapped[i]) {
            auto& old=*previous.group_surfaces[reused.planes[i]];
            auto& fresh=*view->group_surfaces[i];
            std::swap(old.plane,fresh.plane);old.clipped.reset();
            reused.plane_swapped[i]=false;
            // Rolling back a failed USER/GDI operation must not throw and
            // swap a second time. Best effort restore of generated pixels.
            try{old.bitmap.publish(old.plane,old.block.bounds);}catch(...){}
        }
        const auto restore=[](auto& old,auto& fresh,const auto& map){
            for(std::size_t i=0;i<map.size();++i)if(map[i]!=SIZE_MAX)old[map[i]]=std::move(fresh[i]);
        };
        restore(previous.group_surfaces,view->group_surfaces,reused.visuals);
        restore(previous.reading_hosts,view->reading_hosts,reused.hosts);
        restore(previous.block_targets,view->block_targets,reused.targets);
        order_targets(previous);
        for(std::size_t i=0;i<previous.block_targets.size();++i)if(previous.block_targets[i])
            SetPropW(previous.block_targets[i]->body,L"OkuReadBlocks.Index",reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(i+1)));
        for(std::size_t i=0;i<previous.group_surfaces.size();++i)if(previous.group_surfaces[i])
            SetPropW(previous.group_surfaces[i]->plane,L"OkuReadBlocks.VisualIndex",reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(i+1)));
        for(std::size_t i=0;i<reused.hosts.size();++i)if(reused.hosts[i]!=SIZE_MAX && reused.regions[i]) {
            auto& host=*previous.reading_hosts[reused.hosts[i]];
            const auto fresh=host.words;host.words=reused.regions[i].release();reused.regions[i].reset(fresh);host.clipped.reset();
        }
        reused.adopted=false;
    }
    void order_targets(Presentation& shown) noexcept {
        for(const auto& host:shown.reading_hosts)if(host){
            HWND after=HWND_TOP;
            for(std::size_t i=0;i<shown.block_targets.size();++i){
                const auto& target=shown.block_targets[i];if(!target || &target->host!=host.get())continue;
                // Creation time must not become the screen reader's order.
                // IDs are unique per host for the full HWND lifetime.
                if(GetWindow(target->body,GW_HWNDPREV)!=after && !(after==HWND_TOP && !GetWindow(target->body,GW_HWNDPREV)))
                    SetWindowPos(target->body,after,0,0,0,0,SWP_NOMOVE|SWP_NOSIZE|SWP_NOACTIVATE|SWP_NOOWNERZORDER);
                after=target->body;
            }
        }
    }
    void publish_reused_planes(okuread::RequestToken token) {
        for(std::size_t i=0;i<reused.planes.size();++i)if(reused.planes[i]!=SIZE_MAX) {
            demand(workflow.accepts(token),"Retained publication revoked.");
            auto& fresh=*view->group_surfaces[i];auto& old=*retained_view->group_surfaces[reused.planes[i]];
            RECT controls{};if(!controls_minimized)GetWindowRect(root,&controls);
            // The region must admit both old and new word pixels while the
            // kept layered window changes size/pixels. Applying only the old
            // region until after UpdateLayeredWindow can clip new words for
            // one composition. The exact fresh region follows immediately.
            std::unique_ptr<std::remove_pointer_t<HRGN>,RegionDelete> transition(CreateRectRgn(0,0,0,0));
            demand(transition && CombineRgn(transition.get(),old.words,fresh.words,RGN_OR)!=ERROR,"Retained drawing clip union failed.");
            old.clipped.reset();std::optional<RECT> uncached;
            native::clip_words(old.plane,united(old.block.bounds,fresh.block.bounds),transition.get(),controls,uncached);
            std::swap(fresh.plane,old.plane);fresh.clipped.reset();reused.plane_swapped[i]=true;
            fresh.present(clock_now().QuadPart);
            fresh.exclude(controls);
            SetPropW(fresh.plane,L"OkuReadBlocks.VisualIndex",reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(i+1)));
        }
        if(retained_view && test_retained_action==1) {
            test_retained_action=0;throw std::runtime_error("Generated retained commit failure.");
        }
    }
    void build_surfaces(bool restoring=false,Presentation* previous=nullptr) {
        auto phase=clock_now();
        native::RasterWorkspace raster;
        native::WindowTiming native_timing;
        wchar_t legacy_value[2]{};
        const bool legacy_targets=okuread::prototype::on_isolated_test_desktop() && GetEnvironmentVariableW(L"OKUREAD_TEST_LEGACY_TARGET_BUILD",legacy_value,2)==1 && legacy_value[0]==L'1';
        const auto ticket=workflow.active_request();
        const auto restored=workflow.snapshot()?std::optional(workflow.snapshot()->token):std::nullopt;
        // Construct the callback before starting any raster worker. Passing
        // it to the mandatory drain must not allocate a temporary function
        // object that could throw before the drain is entered.
        const std::function<bool()> current=[&](){publication_messages();return !product() || !publishing || (!closing && (restoring ? !workflow.paused() && workflow.overlay_open() && restored && workflow.snapshot() && workflow.snapshot()->token==*restored : ticket && workflow.accepts(*ticket)));};
        if(grouped && !view->source.lines.empty()) {
            view->paragraphs=reading_blocks(view->source);
            view->visual_groups=drawing_blocks(view->source,view->paragraphs);
        }
        latency(L"OkuRead.Latency.GroupUs",phase);phase=clock_now();
        native::diagnostic_stage(6);
        if (!grouped)
            for (unsigned i = 0; i < view->source.lines.size(); ++i)
            {
                auto surface = std::make_unique<Surface>(view->source.lines[i], appearance());
                surface->create(root, i, glyph_font,false,screenshots,publishing,&glyph_fonts);
                if(!current()){surface->hide();throw std::runtime_error("Publication revoked.");}
                view->surfaces.push_back(std::move(surface));
            }
        native::BlockVisuals visuals;
        reused.visuals.assign(view->visual_groups.size(),SIZE_MAX);
        reused.planes.assign(view->visual_groups.size(),SIZE_MAX);
        reused.plane_swapped.assign(view->visual_groups.size(),false);
        std::vector<bool> used_visuals(previous?previous->group_surfaces.size():0);
        for (unsigned i = 0; i < view->visual_groups.size(); ++i)
        {
            native::failure_context.block = i + 1;
            if(previous)for(std::size_t old=0;old<previous->group_surfaces.size();++old) {
                const auto& prior=*previous->group_surfaces[old];
                if(!used_visuals[old] && prior.appearance==appearance() && prior.text_only==text_only && prior.cover==cover_mode() &&
                   prior.colors==native::RasterPalette::current() &&
                   same_block(prior.source,prior.block,view->source,view->visual_groups[i],true,cover_mode()!=native::PaperCover::none)) {
                    reused.visuals[i]=old;used_visuals[old]=true;break;
                }
            }
            if(reused.visuals[i]!=SIZE_MAX)continue;
            // Content changed inside the same packed allocation: stage its
            // new pixels separately, then publish onto the EXISTING plane.
            // The visible HWND is never hidden, cleared or destroyed.
            if(previous)for(std::size_t old=0;old<previous->group_surfaces.size();++old) {
                const auto& prior=*previous->group_surfaces[old];
                if(!used_visuals[old] && prior.block.bounds.x==view->visual_groups[i].bounds.x && prior.block.bounds.y==view->visual_groups[i].bounds.y &&
                   same_monitor(prior.source.lines[prior.block.lines.front()].monitor,view->source.lines[view->visual_groups[i].lines.front()].monitor)) {
                    reused.planes[i]=old;used_visuals[old]=true;break;
                }
            }
            auto visual = std::make_unique<native::BlockVisual>(view->source, view->visual_groups[i], appearance(), text_only);
            visual->cover=cover_mode();
            visual->create_plane(root, i, screenshots && !busy, &native_timing);
            visuals.push_back(std::move(visual));
        }
        if(product() && publishing && test_close_publication){
            test_close_publication=false;PostMessageW(root,WM_TIMER,1,0);PostMessageW(root,WM_CLOSE,0,0);
        }
        if(product() && publishing && test_pause_publication){
            test_pause_publication=false;PostMessageW(root,WM_COMMAND,pause_id,0);
        }
        // Hidden reading hosts/targets for this generation. Nothing here
        // touches raster bitmaps, so this may run while the plain raster
        // job is in flight; windows stay hidden until the normal commit
        // either way. Call sites declare hosts before targets so that, on
        // unwind, each target clears its annotations before its host
        // destroys the child window (as Presentation member order does).
        const auto build_targets=[&](std::vector<std::unique_ptr<native::ReadingHost>>& hosts_out,
                                     std::vector<std::unique_ptr<native::BlockTarget>>& targets_out){
            const auto target_phase=clock_now();
        // Tight per-monitor hosts, partitioned when sparse paragraph extents
        // would otherwise create an oversized DWM redirection surface.
        std::vector<std::size_t> owners(view->paragraphs.size());
        auto host_plan=reading_hosts(view->source,view->paragraphs);
        reused.hosts.assign(host_plan.size(),SIZE_MAX);
        reused.host_bounds.resize(host_plan.size());
        std::vector<bool> used_hosts(previous?previous->reading_hosts.size():0),used_targets(previous?previous->block_targets.size():0);
        std::uint64_t host_budget{};
        for(const auto& plan:host_plan)host_budget+=host_pixels(plan.bounds);
        // Retain a host's origin and let its allocation grow to the right or
        // down, within the same monitor and the existing resource budget.
        // New lines/edge edits must not invalidate all unrelated providers.
        for(std::size_t h=0;h<host_plan.size();++h){
            auto& plan=host_plan[h];const auto tight=plan.bounds;
            if(previous)for(std::size_t old=0;old<previous->reading_hosts.size();++old){
                const auto& prior=*previous->reading_hosts[old];
                if(used_hosts[old] || !same_monitor(prior.monitor,plan.monitor) || prior.bounds.x>tight.x || prior.bounds.y>tight.y)continue;
                const auto expanded=united(prior.bounds,tight);
                if(!host_extent_fits(expanded) || host_budget-host_pixels(tight)+host_pixels(expanded)>maximum_reading_host_batch_pixels)continue;
                reused.hosts[h]=old;used_hosts[old]=true;plan.bounds=expanded;break;
            }
            if(reused.hosts[h]==SIZE_MAX){
                const auto padded=padded_host_bounds(plan.monitor,tight);
                if(host_budget-host_pixels(tight)+host_pixels(padded)<=maximum_reading_host_batch_pixels)plan.bounds=padded;
            }
            host_budget=host_budget-host_pixels(tight)+host_pixels(plan.bounds);
            reused.host_bounds[h]=plan.bounds;
        }
        for(std::size_t i=0;i<host_plan.size();++i)for(const auto paragraph:host_plan[i].paragraphs)owners[paragraph]=i;
        std::vector<std::vector<RECT>> host_words(host_plan.size());
        for(std::size_t i=0;i<view->paragraphs.size();++i) {
            const auto bounds=host_plan[owners[i]].bounds;
            for(const auto line:view->paragraphs[i].lines)for(const auto& word:view->source.lines[line].words)
                host_words[owners[i]].push_back({word.box.x-bounds.x,word.box.y-bounds.y,
                    static_cast<LONG>(word.box.right()-bounds.x),static_cast<LONG>(word.box.bottom()-bounds.y)});
        }
        reused.regions.resize(host_plan.size());
        reused.targets.assign(view->paragraphs.size(),SIZE_MAX);
        reused.target_layouts.resize(view->paragraphs.size());
        reused.target_swapped.assign(view->paragraphs.size(),false);
        std::vector<native::ReadingHost*> host_refs(host_plan.size());
        for (std::size_t h=0;h<host_plan.size();++h)
        {
            const auto& plan=host_plan[h];
            if(reused.hosts[h]!=SIZE_MAX) {
                const auto region=native::merged_region(host_words[h]);
                demand(region!=nullptr,"Retained reading region failed.");
                auto& prior=*previous->reading_hosts[reused.hosts[h]];host_refs[h]=&prior;
                if(!EqualRgn(region,prior.words))reused.regions[h].reset(region);
                if(!reused.regions[h])DeleteObject(region);
            }
            if(reused.hosts[h]!=SIZE_MAX)continue;
            auto host = std::make_unique<native::ReadingHost>(plan.monitor, plan.bounds);
            host->create(root,screenshots && !busy,&native_timing);
            if(publishing)demand(!IsWindowVisible(host->root),"Reading window was revealed before commit.");
            host_refs[h]=host.get();
            hosts_out.push_back(std::move(host));
        }
        std::vector<bool> overlapping(view->paragraphs.size());
        for (std::size_t a = 0; a < view->paragraphs.size(); ++a)
            for (std::size_t b = a + 1; b < view->paragraphs.size(); ++b)
            {
                const auto &x = view->paragraphs[a].bounds, &y = view->paragraphs[b].bounds;
                if (owners[a] == owners[b] && x.x < y.right() && y.x < x.right() && x.y < y.bottom() && y.y < x.bottom())
                    overlapping[a] = overlapping[b] = true;
            }
        for (unsigned i = 0; i < view->paragraphs.size(); ++i)
        {
            native::failure_context.block = i + 1;
            auto &host = *host_refs[owners[i]];
            if(previous && reused.hosts[owners[i]]!=SIZE_MAX)for(std::size_t old=0;old<previous->block_targets.size();++old) {
                const auto& prior=*previous->block_targets[old];
                if(!used_targets[old] && &prior.host==&host &&
                   same_reading_content(prior.source,prior.block,view->source,view->paragraphs[i])) {
                    // Same text alone is not an occurrence identity: only a
                    // unique nearest paragraph may retain a moved provider.
                    const auto distance=[&](const SourceBox& box){return std::max(std::abs(std::int64_t(box.x)-view->paragraphs[i].bounds.x),std::abs(std::int64_t(box.y)-view->paragraphs[i].bounds.y));};
                    const auto chosen=distance(prior.block.bounds);
                    bool unambiguous=chosen<=overlay_anchor_pixels;
                    for(std::size_t other=0;other<previous->block_targets.size() && unambiguous;++other)if(other!=old){
                        const auto& alternative=*previous->block_targets[other];
                        if(&alternative.host==&host && same_reading_content(alternative.source,alternative.block,view->source,view->paragraphs[i]) && distance(alternative.block.bounds)<=chosen+4)unambiguous=false;
                    }
                    // Mutual occurrence identity: an earlier newly inserted
                    // copy must not steal an unchanged paragraph's provider.
                    for(std::size_t other=0;other<view->paragraphs.size() && unambiguous;++other)if(other!=i && owners[other]==owners[i] &&
                        same_reading_content(prior.source,prior.block,view->source,view->paragraphs[other])){
                        const auto& alternative=view->paragraphs[other].bounds;
                        const auto reverse_distance=std::max(std::abs(std::int64_t(alternative.x)-prior.block.bounds.x),std::abs(std::int64_t(alternative.y)-prior.block.bounds.y));
                        if(reverse_distance<=chosen+4)unambiguous=false;
                    }
                    // Exact geometry remains valid even after a large manual
                    // change; larger Auto moves get fresh providers.
                    if(!unambiguous)continue;
                    reused.targets[i]=old;used_targets[old]=true;
                    if(prior.word_shaped!=overlapping[i] || !same_block(prior.source,prior.block,view->source,view->paragraphs[i],false)){
                        auto layout=std::make_unique<native::BlockTarget>(view->source,view->paragraphs[i],host);
                        layout->prepare_shape(overlapping[i]);reused.target_layouts[i]=std::move(layout);
                    }
                    break;
                }
            }
            if(reused.targets[i]!=SIZE_MAX)continue;
            auto target = std::make_unique<native::BlockTarget>(view->source, view->paragraphs[i], host);
            target->create(i, names.get(),overlapping[i],&native_timing,reused.hosts[owners[i]]!=SIZE_MAX,legacy_targets);
            if(product() && publishing && test_close_targets && i==view->paragraphs.size()/2){
                test_close_targets=false;PostMessageW(root,WM_TIMER,1,0);PostMessageW(root,WM_CLOSE,0,0);
            }
            if(!current())throw std::runtime_error("Publication revoked.");
            if(product() && publishing && test_fail_target && i==view->paragraphs.size()/2){test_fail_target=false;throw std::runtime_error("Generated target failure.");}
            targets_out.push_back(std::move(target));
        }
        for (std::size_t i = 0; i < host_refs.size(); ++i)if(reused.hosts[i]==SIZE_MAX)
        {
            host_refs[i]->seal(host_words[i],&native_timing);
            if(!publishing)ShowWindow(host_refs[i]->root,SW_SHOWNOACTIVATE);
        }
            latency(L"OkuRead.Latency.TargetUs",target_phase);
        };
        // Pumped palette changes may repaint the published view. Keep new
        // bitmaps outside it while workers hold them.
        auto* pool=raster_workers();
        const bool overlap=OKUREAD_PUBLICATION_OVERLAP && product() && publishing;
        auto raster_phase=native::WindowTiming::now();native::RasterProfile::get().reset();
        native::RasterTotals totals;
        std::vector<std::unique_ptr<native::ReadingHost>> pending_hosts;
        std::vector<std::unique_ptr<native::BlockTarget>> pending_targets;
        bool targets_ready{};
        if(overlap){
            native::PreparedRaster prepared(visuals.size());
            native::prepare_raster_visuals(prepared,visuals,glyph_font,pool,current,&glyph_fonts);
            if(prepared.parallel){
                native::begin_plain_raster(prepared,pool);
                if(previous && test_retained_action==4){test_retained_action=0;PostMessageW(root,WM_SYSCOLORCHANGE,0,0);}
                std::exception_ptr target_failure;native::FailureContext target_where;
                try{build_targets(pending_hosts,pending_targets);targets_ready=true;}
                catch(...){target_failure=std::current_exception();target_where=native::failure_context;prepared.revoke();}
                // Always drain: no worker may outlive this stack frame, and
                // the ordered linked stage still runs alone inside complete.
                std::exception_ptr raster_failure;
                try{totals=native::complete_raster_visuals(prepared,visuals,glyph_font,pool,product() && publishing,raster,current,&glyph_fonts);}
                catch(...){raster_failure=std::current_exception();}
                // Serial order reports an independent raster failure first;
                // a revocation caused by the target side keeps its context.
                if(target_failure && !prepared.plain.failure && !prepared.linked.failure){
                    const auto stage=native::failure_context.stage;native::failure_context=target_where;native::failure_context.stage=stage;
                    std::rethrow_exception(target_failure);}
                if(raster_failure)std::rethrow_exception(raster_failure);
                if(target_failure)std::rethrow_exception(target_failure);
            }else{
                totals=native::complete_raster_visuals(prepared,visuals,glyph_font,pool,product() && publishing,raster,current,&glyph_fonts);
            }
        }else{
            totals=native::rasterize_visuals(visuals,glyph_font,pool,product() && publishing,raster,current,&glyph_fonts);
        }
        const auto serial_allocations=raster.allocations;
        if(palette_pending)refresh_palette();
        const auto ink_style=appearance();
        for (const auto &visual : visuals)
            if(visual->appearance!=ink_style || visual->colors!=native::RasterPalette::current()){
                visual->appearance=ink_style;visual->rasterize(glyph_font,&raster,current,&glyph_fonts);
            }
        totals.allocations+=raster.allocations-serial_allocations;
        totals.peak_bytes=std::max(totals.peak_bytes,raster.peak_bytes);
        totals.workspace_peak_bytes=std::max(totals.workspace_peak_bytes,raster.peak_bytes);
        native_timing.mark(native::WindowTiming::visual_raster,raster_phase);
        {
            const auto& profile=native::RasterProfile::get();
            constexpr const wchar_t* parts[]{L"OkuRead.Latency.RasterGlyphsUs",L"OkuRead.Latency.RasterPixelsUs",L"OkuRead.Latency.RasterCopyUs",L"OkuRead.Latency.RasterClearUs",L"OkuRead.Latency.RasterPresentUs",L"OkuRead.Latency.RasterProjectedUs",L"OkuRead.Latency.RasterCompressedUs",L"OkuRead.Latency.RasterComposeUs",L"OkuRead.Latency.RasterProjectedGlyphUs"};
            static_assert(std::size(parts)==native::RasterProfile::count);
            for(unsigned k=0;k<native::RasterProfile::count;++k)SetPropW(root,parts[k],reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(profile.microseconds(static_cast<native::RasterProfile::Part>(k)))));
        }
        for (auto &visual : visuals)
        {
            if(publishing)demand(!IsWindowVisible(visual->plane),"Drawing window was revealed before commit.");
            else ShowWindow(visual->plane,SW_SHOWNOACTIVATE);
            if(!current()){visual->hide();throw std::runtime_error("Publication revoked.");}
            if(product() && publishing && test_fail_visual){test_fail_visual=false;throw std::runtime_error("Generated visual failure.");}
            view->group_surfaces.push_back(std::move(visual));
        }
        native::diagnostic_stage(7);
        SetPropW(root,L"OkuRead.Latency.RasterAllocations",reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(totals.allocations)));
        SetPropW(root,L"OkuRead.Latency.RasterPeakBytes",reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(totals.peak_bytes)));
        SetPropW(root,L"OkuRead.Latency.RasterWorkspacePeakBytes",reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(totals.workspace_peak_bytes)));
        SetPropW(root,L"OkuRead.Latency.RasterWorkers",reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(totals.workers)));
        latency(L"OkuRead.Latency.VisualUs",phase);phase=clock_now();
        if(targets_ready){
            for(auto& host:pending_hosts)view->reading_hosts.push_back(std::move(host));
            for(auto& target:pending_targets)view->block_targets.push_back(std::move(target));
        }else{
            build_targets(view->reading_hosts,view->block_targets);
        }
        // Allocate final slot vectors before moving a retained object. From
        // here to adoption there are no callbacks or throwing allocations.
        if(previous) {
            native::BlockVisuals final_visuals(reused.visuals.size());
            std::vector<std::unique_ptr<native::ReadingHost>> final_hosts(reused.hosts.size());
            std::vector<std::unique_ptr<native::BlockTarget>> final_targets(reused.targets.size());
            const auto adopt=[](auto& output,auto& old,auto& fresh,const auto& map){
                std::size_t next{};
                for(std::size_t i=0;i<map.size();++i)output[i]=map[i]==SIZE_MAX?std::move(fresh[next++]):std::move(old[map[i]]);
                fresh=std::move(output);
            };
            adopt(final_visuals,previous->group_surfaces,view->group_surfaces,reused.visuals);
            adopt(final_hosts,previous->reading_hosts,view->reading_hosts,reused.hosts);
            adopt(final_targets,previous->block_targets,view->block_targets,reused.targets);
            for(std::size_t i=0;i<reused.hosts.size();++i)if(reused.hosts[i]!=SIZE_MAX && reused.regions[i]) {
                auto& host=*view->reading_hosts[i];
                const auto old=host.words;host.words=reused.regions[i].release();reused.regions[i].reset(old);host.clipped.reset();
            }
            reused.adopted=true;
            for(std::size_t i=0;i<reused.hosts.size();++i)if(reused.hosts[i]!=SIZE_MAX){
                std::swap(view->reading_hosts[i]->bounds,reused.host_bounds[i]);
            }
            for(std::size_t i=0;i<reused.hosts.size();++i)if(reused.hosts[i]!=SIZE_MAX){
                auto& host=*view->reading_hosts[i];
                const auto before=reused.host_bounds[i];
                if(!same_monitor(before,host.bounds))demand(SetWindowPos(host.root,nullptr,host.bounds.x,host.bounds.y,host.bounds.width,host.bounds.height,
                    SWP_NOZORDER|SWP_NOACTIVATE|SWP_NOOWNERZORDER)!=FALSE,"Retained reading host resize failed.");
            }
            for(std::size_t i=0;i<reused.target_layouts.size();++i)if(reused.target_layouts[i]){
                auto& target=*view->block_targets[i];target.swap_layout(*reused.target_layouts[i]);reused.target_swapped[i]=true;
                demand(target.place(),"Retained reading target move failed.");
            }
            if(test_retained_action==2 || test_retained_action==3) {
                const auto action=std::exchange(test_retained_action,0U);
                if(action==2)PostMessageW(root,WM_CLOSE,0,0);
                else PostMessageW(root,WM_COMMAND,pause_id,0);
                if(!current())throw std::runtime_error("Retained publication revoked.");
            }
            for(std::size_t i=0;i<view->block_targets.size();++i)
                SetPropW(view->block_targets[i]->body,L"OkuReadBlocks.Index",reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(i+1)));
            for(std::size_t i=0;i<view->group_surfaces.size();++i)if(reused.visuals[i]!=SIZE_MAX)
                SetPropW(view->group_surfaces[i]->plane,L"OkuReadBlocks.VisualIndex",reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(i+1)));
            order_targets(*view);
        }
        if(!previous)order_targets(*view);
        const auto kept=[](const auto& map){return std::count_if(map.begin(),map.end(),[](auto i){return i!=SIZE_MAX;});};
        SetPropW(root,L"OkuRead.App.ReusedVisuals",reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(kept(reused.visuals))));
        SetPropW(root,L"OkuRead.App.UpdatedPlanes",reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(kept(reused.planes))));
        SetPropW(root,L"OkuRead.App.ReusedHosts",reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(kept(reused.hosts))));
        SetPropW(root,L"OkuRead.App.ReusedTargets",reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(kept(reused.targets))));
        native_timing.publish(root);
        SetPropW(root,L"OkuRead.Latency.Visuals",reinterpret_cast<HANDLE>(view->group_surfaces.size()));
        SetPropW(root,L"OkuRead.Latency.Targets",reinterpret_cast<HANDLE>(view->block_targets.size()));
        SetPropW(root,L"OkuRead.Latency.Hosts",reinterpret_cast<HANDLE>(view->reading_hosts.size()));
    }
    int run(bool reserved)
    {
        LARGE_INTEGER began{}, frequency{};
        QueryPerformanceCounter(&began);
        QueryPerformanceFrequency(&frequency);
        if(!view->source.lines.empty())view->source.validate();else demand(product(),"Native initial snapshot missing.");
        if(product() && !start_hidden) {
            remember_source(GetForegroundWindow());
            (void)workflow.dispatch(okuread::prototype::WorkflowCommand::show_controls);
        }else if(refreshable && !product()) {
            remember_source(GetForegroundWindow());
            const auto first=workflow.dispatch(okuread::prototype::WorkflowCommand::refresh);
            demand(first.start.has_value(),"Native initial snapshot authority failed.");
            (void)workflow.completed(*first.start,transcript(),word_count(view->source),static_cast<unsigned>(view->source.lines.size()));
        }
        native::diagnostic_stage(3);
        register_class(control_class, procedure, GetSysColorBrush(COLOR_WINDOW));
        register_class(line_class, Surface::procedure);
        register_class(plane_class, DefWindowProcW);
        if (grouped)
        {
            winrt::check_hresult(CoCreateInstance(CLSID_AccPropServices, nullptr, CLSCTX_INPROC_SERVER,
                                                  __uuidof(IAccPropServices), names.put_void()));
            register_class(native::block_class, native::ReadingHost::procedure,
                           static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
        }
        MONITORINFO primary{sizeof(primary)};
        demand(GetMonitorInfoW(MonitorFromPoint({0,0},MONITOR_DEFAULTTOPRIMARY),&primary)!=FALSE,"Native control monitor missing.");
        const auto monitor = view->source.lines.empty()?SourceBox{primary.rcMonitor.left,primary.rcMonitor.top,primary.rcMonitor.right-primary.rcMonitor.left,primary.rcMonitor.bottom-primary.rcMonitor.top}:view->source.lines.front().monitor;
        RECT hint{monitor.x, monitor.y, static_cast<LONG>(monitor.right()), static_cast<LONG>(monitor.bottom())};
        MONITORINFO information{sizeof(information)};
        demand(GetMonitorInfoW(MonitorFromRect(&hint, MONITOR_DEFAULTTONEAREST), &information) != FALSE,
               "Native batch control monitor is unavailable.");
        const auto work = information.rcWork;
        native::diagnostic_stage(4);
        const auto title = window_title();
        root = CreateWindowExW(WS_EX_TOPMOST | WS_EX_APPWINDOW, control_class,
                               title.c_str(), product() ? WS_POPUP | WS_SYSMENU | WS_CLIPCHILDREN : WS_CAPTION | WS_SYSMENU, work.left,
                               work.top, 1, 1, nullptr, nullptr, GetModuleHandleW(nullptr), this);
        demand(root != nullptr, "Native batch control root failed.");
        if(product())okuread::native_app::app_window_icons(root);
        const auto dpi = GetDpiForWindow(root);
        const auto padding = MulDiv(8, dpi, 96), gap = MulDiv(6, dpi, 96);
        const double text_scale = control_text_scale();
        const auto font_height = static_cast<int>(std::lround(MulDiv(product()?11:16, dpi, 72) * text_scale));
        SetPropW(root, L"OkuReadLines.ControlScalePercent",
                 reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(std::lround(text_scale * 100))));
        font = CreateFontW(-font_height, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0,
                           DEFAULT_QUALITY, DEFAULT_PITCH, L"Segoe UI");
        if(product())
            brand_font = CreateFontW(-font_height, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0,
                                     DEFAULT_QUALITY, DEFAULT_PITCH, L"Segoe UI");
        native::diagnostic_stage(5);
        glyph_fonts = native::create_glyph_font_set(-32);
        glyph_font = glyph_fonts.fonts[0];
        demand(font && glyph_font, "Native batch fonts failed.");
        // Measure the outline tables now, while the models load, so that the first read does not.
        native::prepare_glyph_font_set(glyph_fonts);
        const auto description = this->description();
        if(refreshable)
            refresh=CreateWindowExW(0,L"BUTTON",okuread::prototype::workflow_labels::refresh.text,WS_CHILD|WS_VISIBLE|WS_TABSTOP|BS_DEFPUSHBUTTON,
                0,0,1,1,root,reinterpret_cast<HMENU>(static_cast<UINT_PTR>(refresh_id)),GetModuleHandleW(nullptr),nullptr);
        status = CreateWindowExW(0, L"STATIC", description.c_str(), WS_CHILD | WS_VISIBLE | SS_LEFT | SS_NOPREFIX, 0, 0,
                                 1, 1, root, reinterpret_cast<HMENU>(static_cast<UINT_PTR>(status_id)),
                                 GetModuleHandleW(nullptr), nullptr);
        targets = CreateWindowExW(
            0, L"BUTTON", targets_label, WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX | BS_MULTILINE, 0, 0, 1,
            1, root, reinterpret_cast<HMENU>(static_cast<UINT_PTR>(targets_id)), GetModuleHandleW(nullptr), nullptr);
        close = CreateWindowExW(
            0, L"BUTTON", close_label, WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON | BS_MULTILINE, 0, 0, 1, 1,
            root, reinterpret_cast<HMENU>(static_cast<UINT_PTR>(close_id)), GetModuleHandleW(nullptr), nullptr);
        if(product()){
            namespace labels=okuread::prototype::workflow_labels;
            SetWindowTextW(close,labels::close_overlay.text);
            const auto button=[&](const wchar_t* text,unsigned id,DWORD kind=BS_PUSHBUTTON){return CreateWindowExW(0,L"BUTTON",text,WS_CHILD|WS_VISIBLE|WS_TABSTOP|BS_MULTILINE|kind,0,0,1,1,root,reinterpret_cast<HMENU>(static_cast<UINT_PTR>(id)),GetModuleHandleW(nullptr),nullptr);};
            more_button=button(labels::settings.text,more_id);
            minimize_button=button(labels::minimize.text,minimize_id);
            pause_button=button(labels::pause.text,pause_id);
            auto_button=button(labels::auto_refresh.text,auto_refresh_id,BS_AUTOCHECKBOX);show_button=button(labels::show_text.text,show_text_id,BS_AUTOCHECKBOX);
            brand_label=CreateWindowExW(0,L"STATIC",L"OkuRead",WS_CHILD|WS_VISIBLE|SS_LEFT|SS_CENTERIMAGE|SS_NOPREFIX,0,0,1,1,root,nullptr,GetModuleHandleW(nullptr),nullptr);
            testing_label=CreateWindowExW(0,L"STATIC",testing_notice().c_str(),WS_CHILD|SS_LEFT|SS_NOPREFIX,0,0,1,1,root,reinterpret_cast<HMENU>(static_cast<UINT_PTR>(1012)),GetModuleHandleW(nullptr),nullptr);
            ShowWindow(testing_label,testing_notice().empty()?SW_HIDE:SW_SHOW);
            demand(pause_button && more_button && minimize_button && auto_button && show_button && brand_label && testing_label,"Native application controls failed.");
            SetWindowTextW(targets,labels::click_through.text);
            // Defaults: Auto refresh off, Click through on, Show text on.
            SendMessageW(targets,BM_SETCHECK,BST_CHECKED,0);SendMessageW(show_button,BM_SETCHECK,BST_CHECKED,0);
            HWND previous=HWND_TOP;
            for(const auto child:{brand_label,status,pause_button,refresh,auto_button,targets,show_button,more_button,minimize_button,close}){
                SetWindowPos(child,previous,0,0,0,0,SWP_NOMOVE|SWP_NOSIZE|SWP_NOACTIVATE);previous=child;
            }
            auto_refresh.interval(std::chrono::milliseconds(test_auto_interval_ms?test_auto_interval_ms:preferences.interval_ms),steady_now());
        }
        demand(status && targets && close, "Native batch control children failed.");
        demand(!refreshable || refresh,"Native refresh button failed.");
        if(refresh)SendMessageW(refresh,WM_SETFONT,reinterpret_cast<WPARAM>(font),TRUE);
        for (const auto child : {status, targets, close})
            SendMessageW(child, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
        if(product()){
            for(const auto child:{pause_button,more_button,minimize_button,auto_button,show_button,testing_label})SendMessageW(child,WM_SETFONT,reinterpret_cast<WPARAM>(font),TRUE);
            SendMessageW(brand_label,WM_SETFONT,reinterpret_cast<WPARAM>(brand_font?brand_font:font),TRUE);
            style.fonts(font,font_height,static_cast<int>(dpi));
            apply_theme();
            set_control_icon(refresh,L'\xE72C');
            set_control_icon(pause_button,L'\xE769');
            set_control_icon(more_button,L'\xE713');set_control_icon(close,L'\xE711');
            set_control_icon(minimize_button,L'\xE921');
            // Short labels keep the access key, so its underline shows with the
            // keyboard cues. Refresh and Show text show their whole name.
            compact_label(auto_button,L"&Auto");compact_label(more_button,L"");
            paint_as(refresh,ControlKind::compact_primary,style);
            for(const auto child:{pause_button,more_button})paint_as(child,ControlKind::compact,style);
            paint_as(close,ControlKind::icon_button,style);
            paint_as(minimize_button,ControlKind::icon_button,style);
            for(const auto child:{auto_button,targets,show_button})paint_as(child,ControlKind::compact_toggle,style);
            SetPropW(root,L"OkuRead.App.ShowText",reinterpret_cast<HANDLE>(1));
            SetPropW(root,L"OkuRead.App.CoverLetters",reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(preferences.cover_letters)));
            auto_properties();
            if(names){
                VARIANT polite{};polite.vt=VT_I4;polite.lVal=1; // UIAutomationCore LiveSetting Polite.
                (void)names->SetHwndProp(status,static_cast<DWORD>(OBJID_CLIENT),CHILDID_SELF,LiveSetting_Property_GUID,polite);
            }
            create_hints();
            shortcut_hints(okuread::prototype::all_shortcuts_mask);
            layout_toolbar();
            BOOL cues=FALSE;SystemParametersInfoW(SPI_GETKEYBOARDCUES,0,&cues,0);
            if(!cues)SendMessageW(root,WM_CHANGEUISTATE,MAKEWPARAM(UIS_SET,UISF_HIDEACCEL),0);
        }else{
        const auto dc = GetDC(root);
        const auto old = SelectObject(dc, font);
        const auto measure = [&](const wchar_t *text) {
            RECT rectangle{};
            DrawTextW(dc, text, -1, &rectangle, DT_CALCRECT | DT_SINGLELINE);
            return SIZE{rectangle.right, rectangle.bottom};
        };
        const auto toggle_extent = measure(targets_label), close_extent = measure(close_label);
        const LONG toggle_width = toggle_extent.cx + GetSystemMetricsForDpi(SM_CXMENUCHECK, dpi) + 2 * padding,
                   close_width = close_extent.cx + 2 * padding;
        const LONG available_width = work.right - work.left - 4 * padding;
        const bool side_by_side = toggle_width + gap + close_width <= available_width;
        const LONG content_width = side_by_side ? toggle_width + gap + close_width:std::min<LONG>(std::max(toggle_width, close_width), available_width);
        demand(content_width > 4 * padding, "Native batch controls do not fit the display.");
        const auto height = [&](const wchar_t *text) {
            RECT r{0, 0, content_width - 2 * padding, 0};
            DrawTextW(dc, text, -1, &r, DT_CALCRECT | DT_WORDBREAK | DT_NOPREFIX);
            return r.bottom;
        };
        // Reserve the warning's measured height so moving over view->source words
        // cannot clip status text or push Close out of the window.
        const auto status_height = std::max({height(description.c_str()),
                                            height(status_text(view->source, view->coverage, word_count(view->source)).c_str()),
                                            refreshable?height(source_unavailable_label):0L,
                                            refreshable?height(refresh_failed_label):0L,
                                            refreshable?height(L"Reading the screen. The previous snapshot is retained and will return if this read fails."):0L}),
                   toggle_height = height(targets_label) + 2 * padding,
                   close_height = height(close_label) + 2 * padding, row_height = std::max(toggle_height, close_height);
        SelectObject(dc, old);
        ReleaseDC(root, dc);
        const LONG refresh_space=refreshable?row_height+gap:0;
        RECT frame{0, 0, content_width + 2 * padding,
                   refresh_space+status_height + 2 * padding + gap +
                       (side_by_side ? row_height : toggle_height + gap + close_height)};
        demand(AdjustWindowRectExForDpi(&frame, static_cast<DWORD>(GetWindowLongPtrW(root, GWL_STYLE)), FALSE,
                                        WS_EX_TOPMOST | WS_EX_APPWINDOW, dpi) != FALSE,
               "Native batch control frame failed.");
        const auto fw = frame.right - frame.left, fh = frame.bottom - frame.top;
        demand(fw <= work.right - work.left && fh <= work.bottom - work.top,
               "Native batch controls exceed the display.");
        const auto position = place_source_controls(
            view->source, {work.left, work.top, work.right - work.left, work.bottom - work.top}, fw, fh, padding);
        SetWindowPos(root, HWND_TOPMOST, position.x, position.y, fw, fh, SWP_NOACTIVATE);
        if(refresh)MoveWindow(refresh,padding,padding,content_width,row_height,TRUE);
        MoveWindow(status, padding, padding+refresh_space, content_width, status_height, TRUE);
        MoveWindow(targets, padding, refresh_space+status_height + padding + gap, side_by_side ? toggle_width : content_width,
                   side_by_side ? row_height : toggle_height, TRUE);
        MoveWindow(close, side_by_side ? padding + toggle_width + gap : padding,
                   refresh_space+status_height + padding + gap + (side_by_side ? 0 : toggle_height + gap),
                   side_by_side ? close_width : content_width, side_by_side ? row_height : close_height, TRUE);
        }
        demand(SetWindowDisplayAffinity(root, screenshots?WDA_NONE:WDA_EXCLUDEFROMCAPTURE) != FALSE, "Native batch control screenshot policy failed.");
        build_surfaces();
        native::diagnostic_stage(8);
        exclusions();
        LARGE_INTEGER ready{};
        QueryPerformanceCounter(&ready);
        SetPropW(root, L"OkuReadLines.CreateUs",
                 reinterpret_cast<HANDLE>(
                     static_cast<UINT_PTR>((ready.QuadPart - began.QuadPart) * 1000000 / frequency.QuadPart)));
        SetPropW(root, L"OkuReadLines.GdiObjects",
                 reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS))));
        SetPropW(root, L"OkuReadLines.UserObjects",
                 reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(GetGuiResources(GetCurrentProcess(), GR_USEROBJECTS))));
        SetPropW(root, L"OkuReadLines.Count", reinterpret_cast<HANDLE>(view->source.lines.size()));
        SetPropW(root, L"OkuReadLines.Blocks", reinterpret_cast<HANDLE>(view->block_targets.size()));
        SetPropW(root, L"OkuReadLines.Grouped", reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(grouped)));
        SetPropW(root, L"OkuReadLines.TextOnly", reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(text_only)));
        SetPropW(root, L"OkuReadLines.RecognizedWords",
                 reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(view->coverage.recognized)));
        SetPropW(root, L"OkuReadLines.UncertainWords",
                 reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(view->coverage.uncertain)));
        native::diagnostic_stage(9);
        if(product()){screenshots_allowed(screenshots);if(hooks.ready)hooks.ready(root);}
        if(!start_hidden){ShowWindow(root, SW_SHOWNORMAL);SetFocus(refresh?refresh:targets);}
        if (reserved)
            SetForegroundWindow(root);
        SetPropW(root, L"OkuReadLines.Ready", reinterpret_cast<HANDLE>(1));
        if(refreshable && !product()) {
            publication_properties();
            stream=std::make_unique<RefreshStream>(root);
            stream->send_event(103,1,1);
        }
        MSG message{};
        BOOL received{};
        while ((received = GetMessageW(&message, nullptr, 0, 0)) > 0)
        {
            dispatch_message(message);
        }
        return received < 0 ? 2 : static_cast<int>(message.wParam);
    }
};

} // namespace okuread::native_ui
