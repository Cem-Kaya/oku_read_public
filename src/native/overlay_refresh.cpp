#include "overlay_view.hpp"
#include <algorithm>
#include <utility>

namespace okuread::native_ui
{
void Application::auto_properties()
{
    SetPropW(root, L"OkuRead.App.AutoRefresh", reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(auto_refresh.enabled())));
    SetPropW(root, L"OkuRead.App.AutoArmed", reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(auto_refresh.armed())));
    SetPropW(root, L"OkuRead.App.AutoPaused", reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(auto_refresh.paused())));
}

void Application::schedule_auto()
{
    if (hooks.automatic_hint_allowed)
        hooks.automatic_hint_allowed(auto_refresh.enabled() && !auto_refresh.paused() && !flyout.opened() && !workflow.paused());
    KillTimer(root, 2);
    KillTimer(root, 6);
    SetPropW(root, L"OkuRead.App.AutoDueTick", nullptr);
    if (const auto wait = auto_refresh.delay(steady_now()))
    {
        SetPropW(root, L"OkuRead.App.AutoDueTick", reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(GetTickCount64() + wait->count())));
        if (wait->count() > 300)
            demand(SetTimer(root, 6, static_cast<UINT>(wait->count() - 300), nullptr) != 0, "Auto precursor timer failed.");
        demand(SetTimer(root, 2, static_cast<UINT>(std::clamp<std::int64_t>(wait->count(), 1, 3600000)), nullptr) != 0, "Auto refresh timer failed.");
    }
    auto_properties();
}

void Application::apply_retention()
{
    const bool active = auto_refresh.enabled() && !workflow.paused();
    SetPropW(root, L"OkuRead.App.AutoRetention", reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(active)));
    if (hooks.retention)
        hooks.retention(preferences.retention(), active);
    if (hooks.extra_models)
        hooks.extra_models(preferences.extra_models);
}

void Application::auto_stopped()
{
    if (hooks.automatic_hint_allowed)
        hooks.automatic_hint_allowed(false);
    KillTimer(root, 2);
    KillTimer(root, 6);
    SetPropW(root, L"OkuRead.App.AutoDueTick", nullptr);
    if (SendMessageW(auto_button, BM_GETCHECK, 0, 0) != BST_UNCHECKED)
    {
        SendMessageW(auto_button, BM_SETCHECK, BST_UNCHECKED, 0);
        NotifyWinEvent(EVENT_OBJECT_STATECHANGE, auto_button, OBJID_CLIENT, CHILDID_SELF);
    }
    auto_properties();
    apply_retention();
}

void Application::set_auto_refresh(bool enabled)
{
    if (enabled && capture_blocked && !check_idle_exclusion())
    {
        SendMessageW(auto_button, BM_SETCHECK, BST_UNCHECKED, 0);
        return;
    }
    if (enabled == auto_refresh.enabled())
        return;
    if (enabled)
    {
        auto_refresh.enable(steady_now());
        SendMessageW(auto_button, BM_SETCHECK, BST_CHECKED, 0);
        NotifyWinEvent(EVENT_OBJECT_STATECHANGE, auto_button, OBJID_CLIENT, CHILDID_SELF);
        schedule_auto();
        apply_retention();
        announce(okuread::prototype::switch_line(okuread::prototype::Switch::auto_refresh, true, workflow.paused()));
    }
    else
    {
        auto_refresh.disable();
        auto_stopped();
        announce(okuread::prototype::switch_line(okuread::prototype::Switch::auto_refresh, false, workflow.paused()));
    }
}

void Application::pause_auto(AutoRefreshPolicy::Pause reason, bool active)
{
    auto_refresh.pause(reason, active, steady_now());
    schedule_auto();
}

void Application::pause_control()
{
    if (!pause_button)
        return;
    const bool paused = workflow.paused();
    const auto *text = paused ? L"Res&ume" : L"&Pause";
    const auto glyph = paused ? L'\xE768' : L'\xE769';
    const bool changed = control_text(pause_button) != text;
    if (changed)
        SetWindowTextW(pause_button, text);
    if (control_icon(pause_button) != glyph)
        set_control_icon(pause_button, glyph);
    const bool enabled = !(paused && publishing);
    if ((IsWindowEnabled(pause_button) != FALSE) != enabled)
        EnableWindow(pause_button, enabled);
    set_control_emphasis(pause_button, paused, false);
    if (refresh)
        set_control_emphasis(refresh, false, paused);
    SetPropW(root, L"OkuRead.App.Paused", reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(paused)));
    if (changed)
        NotifyWinEvent(EVENT_OBJECT_NAMECHANGE, pause_button, OBJID_CLIENT, CHILDID_SELF);
}

void Application::toggle_pause()
{
    if (closing || closing_overlay || clearing_view || (workflow.paused() && publishing))
        return;
    if (workflow.paused())
    {
        if (!workflow.snapshot())
        {
            refresh_request();
            return;
        }
        (void)workflow.dispatch(okuread::prototype::WorkflowCommand::toggle_pause);
        pause_auto(AutoRefreshPolicy::Pause::user, false);
        apply_retention();
        pause_control();
        publishing = true;
        try
        {
            build_surfaces(true);
            set_mode(workflow.hold_clicks());
            show_text();
        }
        catch (...)
        {
            hide_text();
            retire_surfaces();
            if (workflow.snapshot() && !workflow.paused())
                (void)workflow.overlay_unavailable(workflow.snapshot()->token);
        }
        publishing = false;
        settle_deferred_view();
        publication_properties();
        pause_control();
        if (std::exchange(deferred_refresh, false) && root && !closing)
            PostMessageW(root, refresh_message, 0, 0);
        if (workflow.overlay_open())
        {
            announce(description());
            schedule_auto();
            if (hooks.resumed)
                hooks.resumed(resuming_for_read);
        }
        return;
    }
    (void)workflow.dispatch(okuread::prototype::WorkflowCommand::toggle_pause);
    if (hooks.stop_activation)
        hooks.stop_activation();
    pause_auto(AutoRefreshPolicy::Pause::user, true);
    busy = false;
    stop_refresh_timers();
    auto_request = false;
    read_clock = {};
    auto_refresh.request_abandoned();
    end_preparation();
    apply_retention();
    hide_text();
    if (hooks.cancel)
        hooks.cancel();
    if (hooks.hide_document)
        hooks.hide_document();
    if (publishing)
        deferred_clear = true;
    else
        retire_surfaces();
    publication_properties();
    SetPropW(root, L"OkuReadLines.Busy", nullptr);
    SetPropW(root, L"OkuReadLines.Ready", reinterpret_cast<HANDLE>(1));
    enable_refresh(!channel_failed);
    pause_control();
    announce(description());
}

bool Application::automatic_start_allowed() const noexcept
{
    return auto_refresh.enabled() && !auto_refresh.paused() && !flyout.opened() &&
           !workflow.paused() && !busy && !workflow.active_request() && !publishing &&
           !clearing_view && !closing_overlay && !closing && !channel_failed && !reporting && !update_question;
}

void Application::auto_tick()
{
    const auto now = steady_now();
    if (!auto_refresh.take(now))
    {
        schedule_auto();
        return;
    }
    auto_properties();
    if (!automatic_start_allowed())
    {
        auto_refresh.skipped(now);
        schedule_auto();
        return;
    }
    const auto ticks = reinterpret_cast<UINT_PTR>(GetPropW(root, L"OkuRead.App.AutoTicks"));
    SetPropW(root, L"OkuRead.App.AutoTicks", reinterpret_cast<HANDLE>(ticks + 1));
    auto_request = true;
    refresh_request();
    if (!busy)
    {
        auto_request = false;
        auto_refresh.skipped(steady_now());
        schedule_auto();
    }
}

void Application::model_location(unsigned place)
{
    if (place > 2 || place == models_place)
        return;
    models_place = place;
    constexpr const wchar_t *place_names[]{L"Unloaded", L"RAM", L"GPU"};
    models_text = place_names[place];
    flyout.model_location(models_text);
}

void Application::arm_refresh_deadline(okuread::RequestToken token, UINT milliseconds)
{
    if (const auto old = refresh_deadline.clear())
        KillTimer(root, old);
    const auto id = refresh_deadline.arm(token);
    demand(SetTimer(root, id, milliseconds, nullptr) != 0, "Native refresh deadline failed.");
    if (GetPropW(root, L"OkuRead.App.Private"))
        SetPropW(root, L"OkuRead.Test.DeadlineTimer", reinterpret_cast<HANDLE>(id));
}

void Application::stop_refresh_timers() noexcept
{
    if (const auto old = refresh_deadline.clear())
        KillTimer(root, old);
    if (GetPropW(root, L"OkuRead.App.Private"))
        RemovePropW(root, L"OkuRead.Test.DeadlineTimer");
    KillTimer(root, 7);
    slow_read_token.reset();
}

void Application::fail_refresh(okuread::RequestToken token, okuread::prototype::WorkflowFailure cause, bool cancel)
{
    // A delayed reply must never retire the replacement's timers or cancel it.
    if (workflow.active_request() != token)
        return;
    stop_refresh_timers();
    auto effect = workflow.failed(token, cause);
    if (cancel && hooks.cancel)
        hooks.cancel();
    if (effect.start)
    {
        // The broker drains cancelled GPU work before taking the replacement.
        // Stay busy and capture-excluded across this handoff.
        if (!channel_failed)
        {
            begin_refresh(*effect.start);
            return;
        }
        // A dead channel cannot accept the queued read either.
        effect = workflow.failed(*effect.start, okuread::prototype::WorkflowFailure::reader_lost);
    }
    if (!effect.rejected)
    {
        finish_refresh(true);
        return;
    }
    // Close, Pause or a desktop change revoked the read with no successor.
    busy = false;
    auto_refresh.request_abandoned();
    SetPropW(root, L"OkuReadLines.Busy", nullptr);
    enable_refresh(!channel_failed);
    schedule_auto();
}

void Application::finish_refresh(bool failed, bool defer_latency)
{
    auto phase = clock_now();
    stop_refresh_timers();
    end_preparation();
    busy = false;
    const bool automatic = auto_request;
    auto_request = false;
    if (workflow.paused())
    {
        auto_refresh.request_abandoned();
        hide_text();
        publication_properties();
        SetPropW(root, L"OkuReadLines.Busy", nullptr);
        enable_refresh(!channel_failed);
        announce(description());
        schedule_auto();
        return;
    }
    if (workflow.state() == okuread::prototype::WorkflowState::closed ||
        workflow.state() == okuread::prototype::WorkflowState::quitting)
    {
        auto_refresh.request_abandoned();
        hide();
        return;
    }
    if (!control_placed && !view->source.lines.empty())
    {
        RECT frame{};
        MONITORINFO monitor{sizeof(monitor)};
        GetWindowRect(root, &frame);
        demand(GetMonitorInfoW(MonitorFromWindow(root, MONITOR_DEFAULTTOPRIMARY), &monitor) != FALSE, "Control work area unavailable.");
        const auto &work = monitor.rcWork;
        const auto position = place_source_controls(view->source, {work.left, work.top, work.right - work.left, work.bottom - work.top}, frame.right - frame.left, frame.bottom - frame.top, MulDiv(8, GetDpiForWindow(root), 96));
        SetWindowPos(root, nullptr, position.x, position.y, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        control_placed = true;
    }
    demand(capture_policy(screenshots ? WDA_NONE : WDA_EXCLUDEFROMCAPTURE), "Native refresh screenshot policy failed.");
    const bool refresh_available = !channel_failed;
    enable_refresh(refresh_available);
    SetPropW(root, L"OkuReadLines.Busy", nullptr);
    latency(L"OkuRead.Latency.ControlsUs", phase);
    if (palette_pending)
        refresh_palette();
    set_mode(workflow.hold_clicks());
    show_text();
    phase = clock_now();
    publication_properties();
    SetPropW(root, L"OkuReadLines.Ready", reinterpret_cast<HANDLE>(1));
    SetPropW(root, L"OkuReadLines.RefreshFailed", reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(failed)));
    latency(L"OkuRead.Latency.PublishMetadataUs", phase);
    phase = clock_now();
    set_status(failed ? workflow.brief() : description(), okuread::prototype::speak_status(automatic, failed));
    if (hooks.published)
        hooks.published();
    if (auto_refresh.request_finished(steady_now(), !failed))
    {
        auto_stopped();
        announce(L"Auto refresh off · " + workflow.brief());
    }
    else
        schedule_auto();
    latency(L"OkuRead.Latency.AnnounceUs", phase);
    if (read_clock.QuadPart)
        latency(L"OkuRead.Latency.ReadyUs", read_clock);
    if (!defer_latency)
        finish_latency();
}

void Application::refresh_request()
{
    if (desktop_changing)
    {
        desktop_manual_refresh = true;
        return;
    }
    if (!refreshable || publishing || clearing_view || closing_overlay || closing || channel_failed)
        return;
    if (capture_blocked && !check_idle_exclusion())
        return;
    // Report an issue's question or capture is open: no read starts under it,
    // so its pictures and the exclusion it holds stay as the person agreed.
    if (reporting || update_question)
    {
        if (!auto_request)
            announce(update_question ? L"Close the update question to read" : L"Report an issue is open \u00b7 Close it to read");
        return;
    }
    if (workflow.paused() && workflow.snapshot())
    {
        resuming_for_read = true;
        toggle_pause();
        resuming_for_read = false;
        if (workflow.paused() || !workflow.overlay_open())
            return;
    }
    if (busy)
        auto_request = false;
    if (auto_request && !automatic_start_allowed())
        return;
    const auto effect = workflow.dispatch(okuread::prototype::WorkflowCommand::refresh);
    if (!auto_request)
    {
        pause_auto(AutoRefreshPolicy::Pause::user, false);
        pause_control();
        apply_retention();
    }
    // An automatic read never brings back a strip that Auto-hide put away.
    if (effect.show_controls && !controls_minimized && (!auto_request || (!IsWindowVisible(root) && !controls_auto_hidden)))
    {
        ShowWindow(root, SW_SHOWNOACTIVATE);
        strip_shown(); // Also when it was already shown, e.g. opened from the tray before this read.
    }
    if (effect.cancel)
    {
        end_preparation();
        if (hooks.cancel)
            hooks.cancel();
    }
    if (!effect.start)
        return;
    begin_refresh(*effect.start);
}

void Application::begin_refresh(okuread::RequestToken token)
{
    last_read_request = token.request;
    end_preparation();
    for (const auto *key : {L"OkuRead.App.PreparationComponent", L"OkuRead.App.PreparationComponents", L"OkuRead.App.PreparationPhase"})
        SetPropW(root, key, nullptr);
    read_clock = clock_now();
    if (!auto_request)
        close_settings(false);
    auto_refresh.request_started(steady_now());
    KillTimer(root, 2);
    auto_properties();
    SetPropW(root, L"OkuRead.Test.CloseSettled", nullptr);
    for (const auto *phase : {L"ReadyUs", L"TotalUs", L"HideUs", L"HideBatch", L"GroupUs", L"VisualUs", L"TargetUs", L"ModeUs", L"ControlsUs",
                              L"ClipUs", L"RevealUs", L"AnnounceUs", L"RetireUs", L"VisualCreateUs", L"VisualPolicyUs", L"VisualRegionUs",
                              L"VisualRasterUs", L"TargetCreateUs", L"TargetChildUs", L"TargetNamesUs", L"TargetPolicyUs", L"TargetRegionUs",
                              L"TargetModeUs", L"Visuals", L"Targets", L"Hosts", L"RetireNamesUs", L"VisibilityBatch", L"RasterAllocations", L"RasterPeakBytes",
                              L"RasterWorkspacePeakBytes", L"RasterWorkers", L"PreflightUs", L"UIFlushUs", L"UIFlushCalls", L"ReadQueueUs",
                              L"DocumentHideUs", L"CaptureBarrierUs", L"CaptureBarrierCalls", L"CaptureBarrierPassed", L"CaptureBarrierFlushes", L"CaptureExposureSource", L"PaceWaitUs", L"PaceTimeout", L"BrokerFinishUs",
                              L"ResultQueueUs", L"PublishPrepareUs", L"PublishCommitUs", L"PublishMetadataUs", L"ReclipUs", L"BuildSurfacesUs", L"PostCommitUs", L"WakeLeadUs"})
    {
        const auto name = std::wstring(L"OkuRead.Latency.") + phase;
        SetPropW(root, name.c_str(), nullptr);
    }
    busy = true;
    if (!auto_request)
        enable_refresh(false);
    SetPropW(root, L"OkuReadLines.Busy", reinterpret_cast<HANDLE>(1));
    SetPropW(root, L"OkuReadLines.Ready", nullptr);
    const auto hiding = clock_now();
    const bool hidden = !flyout.opened();
    const bool excluded = capture_policy(WDA_EXCLUDEFROMCAPTURE);
    latency(L"OkuRead.Latency.HideUs", hiding);
    SetPropW(root, L"OkuRead.App.CaptureRetained", reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(hidden && excluded)));
    if (hooks.hide_document)
        hooks.hide_document();
    bool composed = true;
    if (hidden && excluded && OKUREAD_UI_COMPOSITION_BARRIER)
    {
        const auto barrier = clock_now();
        composed = SUCCEEDED(DwmFlush());
        latency(L"OkuRead.Latency.UIFlushUs", barrier);
        SetPropW(root, L"OkuRead.Latency.UIFlushCalls", reinterpret_cast<HANDLE>(1));
    }
    if (!hidden || !excluded || !composed || !workflow.accepts(token))
    {
        fail_refresh(token, okuread::prototype::WorkflowFailure::capture_exclusion);
        return;
    }
    if (!auto_request)
        set_status(description(), true);
    if (!workflow.accepts(token))
    {
        fail_refresh(token, okuread::prototype::WorkflowFailure::ocr_worker);
        return;
    }
    arm_refresh_deadline(token, 125000);
    KillTimer(root, 7);
    slow_read_token.reset();
    if (!auto_request)
    {
        slow_read_token = token;
        UINT slow_ms = 5000;
        if (okuread::prototype::on_isolated_test_desktop())
            if (const auto test_ms = reinterpret_cast<UINT_PTR>(GetPropW(root, L"OkuRead.Test.SlowReadMs")))
                slow_ms = static_cast<UINT>(std::clamp<UINT_PTR>(test_ms, 50, 30000));
        (void)SetTimer(root, 7, slow_ms, nullptr);
    }
    latency(L"OkuRead.Latency.PreflightUs", read_clock);
    if (hooks.read)
        hooks.read(token, nullptr);
}

void Application::receive_refresh()
{
    while (auto update = next_update())
    {
        const auto received = clock_now();
        const auto active = workflow.active_request();
        if (update->transport_failed)
        {
            channel_failed = true;
            if (active)
                fail_refresh(*active, okuread::prototype::WorkflowFailure::reader_lost);
            enable_refresh(false);
            continue;
        }
        const okuread::RequestToken token{update->header.session, update->header.request};
        if (!active || *active != token)
            continue;
        if (!workflow.accepts(token) || closing)
        {
            fail_refresh(token, okuread::prototype::WorkflowFailure::ocr_worker);
            continue;
        }
        if (update->posted.QuadPart)
            latency(L"OkuRead.Latency.ResultQueueUs", update->posted, received);
        if (update->header.kind == 2)
        {
            auto cause = update->failure < okuread::prototype::workflow_failure_count
                             ? static_cast<okuread::prototype::WorkflowFailure>(update->failure)
                             : okuread::prototype::WorkflowFailure::ocr_worker;
            if ((cause == okuread::prototype::WorkflowFailure::ocr_worker ||
                 cause == okuread::prototype::WorkflowFailure::timed_out) &&
                preparation.opened())
                cause = okuread::prototype::WorkflowFailure::setup;
            fail_refresh(token, cause);
            continue;
        }
        auto previous_workflow = workflow;
        const bool retaining = grouped && auto_request && workflow.snapshot() && workflow.snapshot()->token.session == token.session;
        OverlayStability stability;
        const auto snapped = retaining ? stabilize_overlay(view->source, update->source, &stability) : 0;
        SetPropW(root, L"OkuRead.App.StabilizedLines", reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(snapped)));
        SetPropW(root, L"OkuRead.App.StabilizedWords", reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(stability.words)));
        SetPropW(root, L"OkuRead.App.StabilizedProjectedWords", reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(stability.projected_words)));
        SetPropW(root, L"OkuRead.App.FollowedMotionWords", reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(stability.motion_words)));
        SetPropW(root, L"OkuRead.App.StabilizationAbandoned", reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(stability.abandoned)));
        SetPropW(root, L"OkuRead.App.RevertedWords", reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(stability.reverted_words)));
        SetPropW(root, L"OkuRead.App.ConsensusWords", reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(stability.consensus_words)));
        SetPropW(root, L"OkuRead.App.ShapeRejections", reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(stability.shape_rejections)));
        SetPropW(root, L"OkuRead.App.PositionRejections", reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(stability.position_rejections)));
        SetPropW(root, L"OkuRead.App.AmbiguousWords", reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(stability.ambiguous_words)));
        SetPropW(root, L"OkuRead.App.ColourChanges", reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(stability.colour_changes)));
        auto replacement = std::make_unique<Presentation>(std::move(update->source), CoverageNumbers{update->recognized, update->uncertain});
        auto previous = std::move(view);
        retained_view = previous.get();
        reused = {};
        struct PublicationGuard
        {
            Application &app;
            explicit PublicationGuard(Application &value) : app(value) { app.publishing = true; }
            ~PublicationGuard()
            {
                app.planes_pending = false;
                app.retained_view = nullptr;
                app.reused = {};
                app.publishing = false;
                app.settle_deferred_view();
                app.pause_control();
                if (std::exchange(app.deferred_refresh, false) && app.root && !app.closing)
                    PostMessageW(app.root, refresh_message, 0, 0);
            }
        } guard{*this};
        view = std::move(replacement);
        try
        {
            latency(L"OkuRead.Latency.PublishPrepareUs", received);
            const auto building = clock_now();
            build_surfaces(false, retaining ? previous.get() : nullptr);
            latency(L"OkuRead.Latency.BuildSurfacesUs", building);
            const auto committing = clock_now();
            if (fail_replacement)
            {
                fail_replacement = false;
                throw std::runtime_error("Generated native publication failure.");
            }
            if (!workflow.accepts(token))
            {
                hide_text();
                restore_reused(*previous);
                restore_presentation(previous);
                deferred_clear = true;
                (void)workflow.failed(token, okuread::prototype::WorkflowFailure::ocr_worker);
                return;
            }
            (void)workflow.completed(token, update->document ? std::move(*update->document) : transcript(), update->document ? update->document_words : word_count(view->source), update->document ? update->document_lines : static_cast<unsigned>(view->source.lines.size()));
            latency(L"OkuRead.Latency.PublishCommitUs", committing);
            const auto post_commit = clock_now();
            planes_pending = true;
            set_mode(workflow.hold_clicks());
            finish_refresh(false, true);
            latency(L"OkuRead.Latency.PostCommitUs", post_commit);
            const auto retirement = clock_now();
            retained_view = nullptr;
            previous->block_targets.clear();
            latency(L"OkuRead.Latency.RetireNamesUs", retirement);
            previous.reset();
            latency(L"OkuRead.Latency.RetireUs", retirement);
            finish_latency();
        }
        catch (...)
        {
            const auto placement_where = native::failure_context;
            const auto placement_reason = []() -> unsigned {
                std::string text;
                try { throw; }
                catch (const std::exception &error) { text = error.what(); }
                catch (...) { text = "unknown"; }
                std::uint32_t hash = 2166136261U;
                for (const unsigned char c : text) { hash ^= c; hash *= 16777619U; }
                return hash % 1000U;
            }();
            if (root)
            {
                SetPropW(root, L"OkuRead.App.PlacementFailureStage", reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(placement_where.stage)));
                SetPropW(root, L"OkuRead.App.PlacementFailureLine", reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(placement_where.check_line)));
                SetPropW(root, L"OkuRead.App.PlacementFailureReason", reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(placement_reason + 1)));
            }
            restore_reused(*previous);
            if (!workflow.accepts(token))
            {
                hide_text();
                restore_presentation(previous);
                deferred_clear = true;
                (void)workflow.failed(token, okuread::prototype::WorkflowFailure::ocr_worker);
                continue;
            }
            if (!retaining && update->document && !closing && root && workflow.accepts(token))
            {
                hide_text();
                view->surfaces.clear();
                view->group_surfaces.clear();
                view->block_targets.clear();
                view->reading_hosts.clear();
                view->source.lines.clear();
                view->paragraphs.clear();
                view->visual_groups.clear();
                (void)workflow.completed(token, std::move(*update->document), update->document_words, update->document_lines);
                (void)workflow.overlay_unavailable(token);
                finish_refresh(false);
                announce(okuread::prototype::placement_failed_line(
                    std::to_wstring(placement_where.stage) + L" " + std::to_wstring(placement_where.check_line) + L" " + std::to_wstring(placement_reason)));
                continue;
            }
            if (retaining)
                hide_presentation(*view);
            else
                hide_text();
            restore_presentation(previous);
            if (closing || !root)
                return;
            const bool holds = workflow.hold_clicks();
            workflow = std::move(previous_workflow);
            (void)workflow.set_hold_clicks(holds);
            fail_refresh(token, okuread::prototype::WorkflowFailure::invalid_result);
        }
        if (closing || !root)
            return;
    }
}
} // namespace okuread::native_ui
