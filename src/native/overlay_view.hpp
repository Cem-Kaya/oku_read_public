#pragma once
// Native Win32 overlay application: shared control strip, drawing planes, and
// native accessibility reading hosts. Split across:
//   - overlay_window.cpp       (class registration, WndProc, message loop, run, close, virtual desktop)
//   - overlay_refresh.cpp      (refresh lifecycle, session authority, pause, auto-refresh)
//   - overlay_presentation.cpp (build_surfaces, reuse/restore/publish, exclusions, palette)
//   - overlay_toolbar.cpp      (status, hints, preparation, theme, settings flyout, DPI layout)
//   - overlay_report.cpp       (Report an issue: question, capture preconditions, browser)
#include "source_lines.hpp"
#include "overlay_surface.hpp"
#include "native_blocks.hpp"
#include "reading_hosts.hpp"
#include "block_visual.hpp"
#include "drawing_blocks.hpp"
#include "control_placement.hpp"
#include "auto_refresh.hpp"
#include "control_auto_hide.hpp"
#include "capture_exposure.hpp"
#include "settings_flyout.hpp"
#include "preparation_window.hpp"
#include "app_icon.hpp"
#include "update.hpp"
#include "refresh_stream.hpp"
#include "refresh_deadline.hpp"
#include "native_workflow.hpp"
#include "isolated_desktop.hpp"
#include <dwmapi.h>
#include <windows.h>
#include <commctrl.h>
#include <ole2.h>
#include <UIAutomation.h>
#include <winrt/base.h>
#include <array>
#include <functional>
#include <memory>
#include <optional>
#include <source_location>
#include <string>
#include <string_view>
#include <vector>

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
using okuread::prototype::AutoRefreshPolicy;
using winrt::com_ptr;

using native::line_class;
using native::plane_class;
using native::text_id;
inline constexpr wchar_t control_class[] = L"OkuReadSourceLinesControl-v1";
inline constexpr unsigned close_id = 1002, targets_id = 1003, status_id = 1004, refresh_id = 1005;
inline constexpr unsigned document_id = 1006, more_id = 1007, quit_id = quit_control_id, auto_refresh_id = 1009,
                          show_text_id = 1010, pause_id = 1013, minimize_id = 1014, report_id = 1015, update_id = 1016;

struct CoverageNumbers
{
    unsigned recognized{}, uncertain{};
};

unsigned word_count(const SourceLines &source);
std::wstring label(const SourceLine &source);
inline void demand(bool condition, const char *reason,
                   std::source_location where = std::source_location::current())
{
    native::demand(condition, reason, where);
}
void register_class(const wchar_t *name, WNDPROC procedure, HBRUSH brush = nullptr);

struct Application
{
    struct RuntimeHooks
    {
        std::function<void(okuread::RequestToken, HWND)> read;
        std::function<void()> cancel, quit, document, published, hide_document, stop_activation;
        std::function<void(HWND)> ready;
        std::function<bool(DWORD)> owns;
        std::function<bool(UINT, WPARAM, LPARAM)> message;
        std::function<std::optional<RefreshUpdate>()> take;
        std::function<void()> preferences;
        std::function<okuread::prototype::ShortcutChange(const okuread::prototype::ShortcutSet &, std::optional<unsigned>)> change_shortcuts;
        std::function<void(okuread::prototype::ModelRetention, bool)> retention;
        std::function<void(bool)> extra_models, automatic_hint_allowed;
        std::function<void(unsigned)> prefer_backend;
        std::function<unsigned()> available_backends;
        std::function<bool()> startup_enabled;
        std::function<bool(bool)> startup_changed;
        std::function<void()> status_changed;
        std::function<void(bool reading)> resumed;
        std::function<void()> capture_changed;
        // Report an issue (overlay_report.cpp). The barrier composes every
        // exposure before the report's capture, like a read's; the document
        // hook says whether Read document is shown without capture exclusion.
        std::function<bool()> report_barrier, report_document_capturable;
    } hooks;

    struct Presentation
    {
        SourceLines source;
        CoverageNumbers coverage;
        std::vector<std::unique_ptr<Surface>> surfaces;
        std::vector<ReadingBlock> paragraphs, visual_groups;
        std::vector<std::unique_ptr<native::BlockVisual>> group_surfaces;
        // Hosts come first: targets clear their annotations before the host destroys their child windows.
        std::vector<std::unique_ptr<native::ReadingHost>> reading_hosts;
        std::vector<std::unique_ptr<native::BlockTarget>> block_targets;
        Presentation(SourceLines value, CoverageNumbers counts) : source(std::move(value)), coverage(counts) {}
    };

    struct RegionDelete
    {
        void operator()(HRGN region) const noexcept
        {
            if (region)
                DeleteObject(region);
        }
    };
    struct ReusedWindows
    {
        std::vector<std::size_t> visuals, hosts, targets, planes;
        std::vector<bool> plane_swapped;
        std::vector<std::unique_ptr<std::remove_pointer_t<HRGN>, RegionDelete>> regions;
        std::vector<SourceBox> host_bounds;
        std::vector<std::unique_ptr<native::BlockTarget>> target_layouts;
        std::vector<bool> target_swapped;
        bool adopted{};
    } reused;

    std::unique_ptr<Presentation> view;
    Presentation *retained_view{};
    HWND root{}, close{}, targets{}, status{}, refresh{};
    HWND more_button{}, minimize_button{}, quit_button{}, report_button{};
    // Report an issue: its question or capture is in progress (no reentry,
    // no read starts). Only the real runtime may capture, copy or open a
    // browser; the private desktop and fixtures never do (decision 0027).
    bool reporting{}, report_allowed{};
    HWND report_dialog{};
    HWND update_button{};
    updates::Client updater;
    std::optional<updates::Version> available_update;
    bool update_pending{}, updating{}, update_question{};
    void offer_update(updates::Version version);
    void ask_update(bool manual = false);
    void update_finished(bool success);
    std::uint64_t last_read_request{};
    HWND hints{};
    std::wstring hint_text;
    HFONT font{}, brand_font{}, glyph_font{};
    native::GlyphFontSet glyph_fonts{};
    com_ptr<IAccPropServices> names;
    bool closing{};
    bool grouped{}, force_high_contrast{}, text_only{};
    unsigned covered_words{};
    unsigned test_control_scale{};
    bool refreshable{}, busy{}, channel_failed{}, publishing{}, fail_replacement{};
    bool resuming_for_read{};
    bool deferred_refresh{}, planes_pending{};
    bool desktop_changing{}, desktop_controls_visible{}, desktop_manual_refresh{}, controls_minimized{};
    // Auto-hide (decision 0027): hidden by idle, not by the person; said once per run.
    bool controls_auto_hidden{}, auto_hide_said{}, private_desktop{};
    AutoRefreshPolicy::Time strip_active_since{};
    bool screenshots{true};
    bool screenshot_testing{true};
    HWND auto_button{}, show_button{}, pause_button{}, brand_label{}, testing_label{};
    LayoutRect testing_box;
    okuread::prototype::UiSettings preferences;
    AutoRefreshPolicy auto_refresh;
    SettingsFlyout flyout;
    PreparationWindow preparation;
    bool preparation_started{};
    okuread::prototype::RefreshDeadline refresh_deadline;
    std::optional<okuread::RequestToken> slow_read_token;
    ToolbarStyle style;
    ToolbarLayout toolbar;
    std::wstring models_text{L"Unloaded"};
    unsigned models_place{3};
    unsigned ocr_engines_mask{okuread::prototype::default_ocr_engines_mask};
    unsigned shortcut_mask{okuread::prototype::all_shortcuts_mask};
    bool tray_available{true};
    int status_line{};
    int toolbar_scroll{}, toolbar_viewport_height{};
    bool show_drawings{true}, auto_request{}, focus_settings{}, focus_parked{}, palette_pending{};
    unsigned test_auto_interval_ms{};
    SIZE test_work{};
    std::optional<okuread::prototype::Appearance> test_appearance;
    bool control_placed{}, deferred_clear{}, clearing_view{}, closing_overlay{}, test_close_publication{},
        test_pause_publication{}, test_fail_visual{}, test_close_targets{}, test_fail_target{},
        diagnostics_enabled{}, start_hidden{};
    unsigned test_retained_action{};
    LARGE_INTEGER read_clock{};
    okuread::prototype::NativeWorkflow workflow;
    std::unique_ptr<native::RasterPool> raster_threads;

    explicit Application(SourceLines value, CoverageNumbers counts, unsigned control_scale = 0,
                         bool reading_together = false, bool high_contrast = false, bool transparent_paper = false,
                         bool can_refresh = false, bool fail_publication = false);
    ~Application();

    static LARGE_INTEGER clock_now()
    {
        LARGE_INTEGER value{};
        QueryPerformanceCounter(&value);
        return value;
    }
    void latency(const wchar_t *name, LARGE_INTEGER start, LARGE_INTEGER end) const
    {
        LARGE_INTEGER frequency{};
        QueryPerformanceFrequency(&frequency);
        SetPropW(root, name, reinterpret_cast<HANDLE>(static_cast<UINT_PTR>((end.QuadPart - start.QuadPart) * 1000000 / frequency.QuadPart)));
    }
    void latency(const wchar_t *name, LARGE_INTEGER start) const { latency(name, start, clock_now()); }
    void finish_latency() const
    {
        if (read_clock.QuadPart)
        {
            latency(L"OkuRead.Latency.TotalUs", read_clock);
            SetPropW(root, L"OkuRead.Latency.Generation", GetPropW(root, L"OkuReadLines.Generation"));
        }
    }
    static AutoRefreshPolicy::Time steady_now() { return AutoRefreshPolicy::Clock::now(); }

    // Toolbar, status, hints, theme, settings, preparation (overlay_toolbar.cpp)
    [[nodiscard]] std::wstring window_title() const;
    [[nodiscard]] std::wstring testing_notice() const;
    [[nodiscard]] std::wstring description() const;
    [[nodiscard]] std::wstring transcript() const;
    void set_status(const std::wstring &text, bool speak);
    void announce(const std::wstring &text) { set_status(text, true); }
    void shortcut_hints(unsigned available);
    void create_hints();
    void hint_style();
    [[nodiscard]] std::wstring hint_for(HWND control) const;
    void enable_refresh(bool value);
    [[nodiscard]] HWND resting_focus() const;
    [[nodiscard]] std::wstring setup_line() const;
    void preparation_update(okuread::RequestToken token, const okuread::prototype::PreparationProgress &progress);
    void focus_strip_from_setup();
    void end_preparation() noexcept;
    void cancel_preparation();
    [[nodiscard]] bool hold_requested() const;
    [[nodiscard]] okuread::prototype::Appearance appearance_choice() const { return test_appearance ? *test_appearance : preferences.appearance; }
    static bool system_light() noexcept;
    void shape_toolbar();
    void apply_theme();
    void close_settings(bool restore_focus);
    void open_settings();
    void ocr_engines_available(unsigned mask);
    void preferences_changed(const okuread::prototype::UiSettings &value);
    [[nodiscard]] LayoutRect usable_work(RECT work) const noexcept;
    void align_status_vertical(int measured_height);
    void fit_status();
    void place_toolbar_controls();
    void scroll_toolbar_to(int position);
    void ensure_toolbar_control(HWND child);
    void layout_toolbar();
    [[nodiscard]] double control_text_scale() const;
    void rescale_controls(int dpi);

    // Refresh lifecycle, pause, auto-refresh (overlay_refresh.cpp)
    void auto_properties();
    void schedule_auto();
    void apply_retention();
    void auto_stopped();
    void set_auto_refresh(bool enabled);
    void pause_auto(AutoRefreshPolicy::Pause reason, bool active);
    void pause_control();
    void toggle_pause();
    [[nodiscard]] bool automatic_start_allowed() const noexcept;
    void auto_tick();
    void model_location(unsigned place);
    void arm_refresh_deadline(okuread::RequestToken token, UINT milliseconds);
    void stop_refresh_timers() noexcept;
    void fail_refresh(okuread::RequestToken token, okuread::prototype::WorkflowFailure cause, bool cancel = false);
    void finish_refresh(bool failed, bool defer_latency = false);
    void refresh_request();
    void begin_refresh(okuread::RequestToken token);
    std::optional<RefreshUpdate> next_update() { return hooks.take ? hooks.take() : std::nullopt; }
    void receive_refresh();

    // Presentation, surfaces, exclusions, reuse/rollback (overlay_presentation.cpp)
    void hide() noexcept;
    bool hide_text() noexcept;
    bool hide_presentation(Presentation &shown) noexcept;
    bool capture_policy(DWORD policy, DWORD *failure = nullptr) noexcept;
    bool capture_blocked{};
    bool check_idle_exclusion();
    void show_text();
    void set_show_text(bool enabled);
    void publication_properties();
    void exclusions(bool publication_commit = false);
    void set_mode(bool value);
    void clear_view() noexcept;
    void retire_surfaces() noexcept;
    void settle_deferred_view() noexcept;
    void close_settled() noexcept;
    [[nodiscard]] native::Appearance appearance() const;
    native::RasterPool *raster_workers();
    [[nodiscard]] native::PaperCover cover_mode() const noexcept;
    void refresh_palette();
    void restore_presentation(std::unique_ptr<Presentation> &previous) noexcept;
    void restore_reused(Presentation &previous) noexcept;
    void order_targets(Presentation &shown) noexcept;
    void publish_reused_planes(okuread::RequestToken token);
    void build_surfaces(bool restoring = false, Presentation *previous = nullptr);

    // Report an issue: question, pictures and browser (overlay_report.cpp)
    void report_issue();

    // Window lifecycle, WndProc, message routing, virtual desktop, screenshots (overlay_window.cpp)
    void close_overlay(bool quit = false);
    bool leave_virtual_desktop();
    void enter_virtual_desktop();
    void minimize_controls();
    void show_controls(bool focus = true);
    // Auto-hide (overlay_window.cpp)
    [[nodiscard]] bool strip_absent() const noexcept { return controls_minimized || controls_auto_hidden; }
    [[nodiscard]] okuread::prototype::AutoHideFacts auto_hide_facts() const;
    [[nodiscard]] std::chrono::milliseconds auto_hide_limit() const;
    void arm_auto_hide();
    void auto_hide_tick();
    void strip_shown();
    void auto_hide_changed();
    bool share_screenshots(bool enabled);
    void screenshots_allowed(bool allowed);
    static LRESULT CALLBACK procedure(HWND window, UINT message, WPARAM wp, LPARAM lp) noexcept;
    void publication_messages();
    void dispatch_message(MSG &message);
    int run(bool reserved);
};

} // namespace okuread::native_ui
