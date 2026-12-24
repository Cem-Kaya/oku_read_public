#include "overlay_view.hpp"
#include <algorithm>
#include <cstdlib>
#include <utility>

namespace okuread::native_ui
{
void Application::hide() noexcept
{
    end_preparation();
    if (root)
        ShowWindow(root, SW_HIDE);
    hide_text();
}

bool Application::hide_text() noexcept
{
    const bool hidden = hide_presentation(*view);
    return retained_view && retained_view != view.get() ? hide_presentation(*retained_view) && hidden : hidden;
}

bool Application::hide_presentation(Presentation &shown) noexcept
{
    if (grouped)
    {
        std::array<HWND, maximum_source_lines * 2> windows{};
        std::size_t count{};
        for (const auto &visual : shown.group_surfaces)
            if (visual && (GetWindowLongPtrW(visual->plane, GWL_STYLE) & WS_VISIBLE))
                windows[count++] = visual->plane;
        for (const auto &host : shown.reading_hosts)
            if (host && host->root && (GetWindowLongPtrW(host->root, GWL_STYLE) & WS_VISIBLE))
                windows[count++] = host->root;
        auto batch = count ? BeginDeferWindowPos(static_cast<int>(count)) : nullptr;
        constexpr UINT flags = SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_NOACTIVATE | SWP_HIDEWINDOW;
        if (batch)
            for (std::size_t i = 0; i < count; ++i)
            {
                batch = DeferWindowPos(batch, windows[i], nullptr, 0, 0, 0, 0, flags);
                if (!batch)
                    break;
            }
        const bool committed = batch && EndDeferWindowPos(batch) != FALSE;
        bool hidden = true;
        for (std::size_t i = 0; i < count; ++i)
        {
            if (GetWindowLongPtrW(windows[i], GWL_STYLE) & WS_VISIBLE)
                ShowWindow(windows[i], SW_HIDE);
            hidden = hidden && !IsWindowVisible(windows[i]);
        }
        if (root)
            SetPropW(root, L"OkuRead.Latency.HideBatch", reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(committed)));
        return hidden;
    }
    for (const auto &line : shown.surfaces)
        if (line)
            line->hide();
    for (const auto &host : shown.reading_hosts)
        if (host)
            host->hide();
    for (const auto &visual : shown.group_surfaces)
        if (visual)
            visual->hide();
    return std::none_of(shown.surfaces.begin(), shown.surfaces.end(), [](const auto &line) {
        return line && (IsWindowVisible(line->root) || IsWindowVisible(line->plane));
    });
}

bool Application::capture_policy(DWORD policy, DWORD *failure) noexcept
{
    const auto remember = [failure](DWORD error) {
        if (failure && !*failure)
            *failure = error ? error : ERROR_GEN_FAILURE;
    };
    auto &exposure = okuread::native_app::capture_exposure();
    if (policy != WDA_EXCLUDEFROMCAPTURE)
        exposure.note(exposure.policy);
    const auto apply = [&](HWND window) {
        if (!window)
            return true;
        DWORD actual{};
        if (!GetWindowDisplayAffinity(window, &actual))
        {
            remember(GetLastError());
            exposure.note(exposure.policy_query);
            return false;
        }
        if (actual == policy)
            return true;
        exposure.note(exposure.transition);
        const bool verified = SetWindowDisplayAffinity(window, policy) && GetWindowDisplayAffinity(window, &actual);
        if (!verified || actual != policy)
            remember(verified ? ERROR_INVALID_DATA : GetLastError());
        exposure.note(exposure.transition);
        return verified && actual == policy;
    };
    bool safe = apply(root);
    if (private_desktop && policy == WDA_EXCLUDEFROMCAPTURE && GetPropW(root, L"OkuRead.Test.RefuseExclusion"))
    {
        remember(ERROR_NOT_SUPPORTED);
        safe = false;
    }
    safe = apply(hints) && safe;
    const auto all = [&](const Presentation &shown) {
        for (const auto &line : shown.surfaces)
            if (line)
            {
                safe = apply(line->root) && safe;
                safe = apply(line->plane) && safe;
            }
        for (const auto &host : shown.reading_hosts)
            if (host)
                safe = apply(host->root) && safe;
        for (const auto &visual : shown.group_surfaces)
            if (visual)
                safe = apply(visual->plane) && safe;
    };
    all(*view);
    if (retained_view && retained_view != view.get())
        all(*retained_view);
    return safe;
}

void Application::show_text()
{
    const auto allowed = [&]() {
        return !workflow.paused() &&
               workflow.state() != okuread::prototype::WorkflowState::closed &&
               workflow.state() != okuread::prototype::WorkflowState::quitting;
    };
    if (!allowed())
    {
        hide_text();
        return;
    }
    auto phase = clock_now();
    exclusions(true);
    latency(L"OkuRead.Latency.ClipUs", phase);
    phase = clock_now();
    if (grouped)
    {
        if (planes_pending && workflow.snapshot())
        {
            planes_pending = false;
            publish_reused_planes(workflow.snapshot()->token);
        }
        std::vector<std::pair<HWND, bool>> windows;
        const auto change = [&](HWND window, bool visible) {
            if (window && ((GetWindowLongPtrW(window, GWL_STYLE) & WS_VISIBLE) != 0) != visible)
                windows.emplace_back(window, visible);
        };
        for (const auto &visual : view->group_surfaces)
            change(visual->plane, show_drawings);
        for (const auto &host : view->reading_hosts)
            change(host->root, true);
        if (retained_view)
        {
            for (const auto &visual : retained_view->group_surfaces)
                if (visual)
                    change(visual->plane, false);
            for (const auto &host : retained_view->reading_hosts)
                if (host)
                    change(host->root, false);
        }
        if (!allowed()) { hide_text(); return; }
        auto batch = windows.empty() ? nullptr : BeginDeferWindowPos(static_cast<int>(windows.size()));
        constexpr UINT flags = SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_NOACTIVATE;
        if (batch)
            for (const auto [window, visible] : windows)
            {
                batch = DeferWindowPos(batch, window, nullptr, 0, 0, 0, 0, flags | (visible ? SWP_SHOWWINDOW : SWP_HIDEWINDOW));
                if (!batch)
                    break;
            }
        if (batch && !allowed())
            for (const auto [window, visible] : windows)
            {
                (void)visible;
                batch = DeferWindowPos(batch, window, nullptr, 0, 0, 0, 0, flags | SWP_HIDEWINDOW);
                if (!batch)
                    break;
            }
        const bool committed = windows.empty() || (batch && EndDeferWindowPos(batch) != FALSE);
        if (!allowed()) { hide_text(); return; }
        if (!committed)
            for (const auto [window, visible] : windows)
            {
                if (!allowed()) { hide_text(); return; }
                ShowWindow(window, visible ? SW_SHOWNOACTIVATE : SW_HIDE);
            }
        if (!allowed()) { hide_text(); return; }
        for (const auto &target : view->block_targets)
            if (!(GetWindowLongPtrW(target->body, GWL_STYLE) & WS_VISIBLE))
            {
                if (!allowed()) { hide_text(); return; }
                ShowWindow(target->body, SW_SHOWNOACTIVATE);
            }
        if (retained_view)
            for (const auto &target : retained_view->block_targets)
                if (target && (GetWindowLongPtrW(target->body, GWL_STYLE) & WS_VISIBLE))
                {
                    if (!allowed()) { hide_text(); return; }
                    ShowWindow(target->body, SW_HIDE);
                }
        if (!allowed()) { hide_text(); return; }
        latency(L"OkuRead.Latency.RevealUs", phase);
        SetPropW(root, L"OkuRead.Latency.VisibilityBatch", reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(committed)));
        phase = clock_now();
        exclusions(true);
        latency(L"OkuRead.Latency.ReclipUs", phase);
        return;
    }
    for (const auto &line : view->surfaces)
    {
        if (!allowed()) { hide_text(); return; }
        ShowWindow(line->root, SW_SHOWNOACTIVATE);
        ShowWindow(line->plane, SW_SHOWNOACTIVATE);
    }
    if (show_drawings)
        for (const auto &visual : view->group_surfaces)
        {
            if (!allowed()) { hide_text(); return; }
            ShowWindow(visual->plane, SW_SHOWNOACTIVATE);
        }
    for (const auto &host : view->reading_hosts)
    {
        if (!allowed()) { hide_text(); return; }
        ShowWindow(host->root, SW_SHOWNOACTIVATE);
    }
    if (!allowed()) { hide_text(); return; }
    latency(L"OkuRead.Latency.RevealUs", phase);
    phase = clock_now();
    exclusions(true);
    latency(L"OkuRead.Latency.ReclipUs", phase);
}

void Application::set_show_text(bool enabled)
{
    const bool changed = enabled != show_drawings;
    show_drawings = enabled;
    if ((SendMessageW(show_button, BM_GETCHECK, 0, 0) == BST_CHECKED) != enabled)
        SendMessageW(show_button, BM_SETCHECK, enabled ? BST_CHECKED : BST_UNCHECKED, 0);
    SetPropW(root, L"OkuRead.App.ShowText", reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(enabled)));
    if (!workflow.paused() && workflow.overlay_open())
    {
        auto *shown = publishing && workflow.active_request() ? retained_view : view.get();
        if (shown)
            for (const auto &visual : shown->group_surfaces)
                if (visual)
                    ShowWindow(visual->plane, enabled ? SW_SHOWNOACTIVATE : SW_HIDE);
        if (!enabled && shown != view.get())
            for (const auto &visual : view->group_surfaces)
                if (visual)
                    visual->hide();
        if (!enabled && retained_view && shown != retained_view)
            for (const auto &visual : retained_view->group_surfaces)
                if (visual)
                    visual->hide();
    }
    if (changed)
    {
        NotifyWinEvent(EVENT_OBJECT_STATECHANGE, show_button, OBJID_CLIENT, CHILDID_SELF);
        announce(okuread::prototype::switch_line(okuread::prototype::Switch::show_text, enabled, workflow.paused()));
    }
}

void Application::publication_properties()
{
    SetPropW(root, L"OkuReadLines.Count", reinterpret_cast<HANDLE>(view->source.lines.size()));
    SetPropW(root, L"OkuReadLines.Blocks", reinterpret_cast<HANDLE>(view->block_targets.size()));
    SetPropW(root, L"OkuReadLines.RecognizedWords", reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(view->coverage.recognized)));
    SetPropW(root, L"OkuReadLines.UncertainWords", reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(view->coverage.uncertain)));
    const auto *snapshot = workflow.snapshot();
    SetPropW(root, L"OkuReadLines.Generation", reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(snapshot ? snapshot->token.request : 0)));
    SetPropW(root, L"OkuRead.App.DocumentWords", reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(snapshot && !workflow.paused() ? snapshot->words : 0)));
}

void Application::exclusions(bool publication_commit)
{
    if (closing || !root)
        return;
    auto *shown = publishing && !publication_commit ? retained_view : view.get();
    if (!shown)
        return;
    RECT controls{};
    if (!strip_absent())
        GetWindowRect(root, &controls);
    for (const auto &line : shown->surfaces)
        if (line)
            line->exclude(controls);
    for (const auto &host : shown->reading_hosts)
        if (host)
            host->exclude(controls);
    for (const auto &visual : shown->group_surfaces)
        if (visual)
            visual->exclude(controls);
    if (shown != view.get())
        return;
    const auto covered = covered_source_words(
        view->source, {controls.left, controls.top, controls.right - controls.left, controls.bottom - controls.top});
    if (covered != covered_words)
    {
        covered_words = covered;
        const auto text = description();
        if (control_text(status) != text)
            set_status(text, !auto_refresh.enabled());
    }
    SetPropW(root, L"OkuReadLines.CoveredWords", reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(covered)));
}

void Application::set_mode(bool value)
{
    const auto phase = clock_now();
    const bool previous = workflow.hold_clicks();
    if (refreshable)
        (void)workflow.set_hold_clicks(value);
    value = workflow.hold_clicks();
    if ((SendMessageW(targets, BM_GETCHECK, 0, 0) == BST_CHECKED) == value)
        SendMessageW(targets, BM_SETCHECK, value ? BST_UNCHECKED : BST_CHECKED, 0);
    for (const auto &line : view->surfaces)
        line->mode(value);
    for (const auto &host : view->reading_hosts)
        host->mode(value);
    if (retained_view && retained_view != view.get())
        for (const auto &host : retained_view->reading_hosts)
            if (host)
                host->mode(value);
    SetPropW(root, L"OkuReadLines.ReadingTargets", reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(value && !workflow.paused())));
    latency(L"OkuRead.Latency.ModeUs", phase);
    if (value != previous)
    {
        NotifyWinEvent(EVENT_OBJECT_STATECHANGE, targets, OBJID_CLIENT, CHILDID_SELF);
        announce(okuread::prototype::switch_line(okuread::prototype::Switch::click_through, !value, workflow.paused()));
    }
}

void Application::clear_view() noexcept
{
    if (clearing_view)
        return;
    clearing_view = true;
    retire_surfaces();
    view->paragraphs.clear();
    view->visual_groups.clear();
    view->source.lines.clear();
    view->coverage = {};
    covered_words = 0;
    clearing_view = false;
}

void Application::retire_surfaces() noexcept
{
    const bool already_clearing = clearing_view;
    clearing_view = true;
    view->block_targets.clear();
    view->reading_hosts.clear();
    view->group_surfaces.clear();
    view->surfaces.clear();
    clearing_view = already_clearing;
}

void Application::settle_deferred_view() noexcept
{
    if (!deferred_clear)
        return;
    if (workflow.paused())
        retire_surfaces();
    else
        clear_view();
    deferred_clear = false;
    publication_properties();
    close_settled();
}

void Application::close_settled() noexcept
{
    if (root && !publishing && !deferred_clear && !workflow.snapshot() &&
        (workflow.state() == okuread::prototype::WorkflowState::closed ||
         workflow.state() == okuread::prototype::WorkflowState::quitting))
        SetPropW(root, L"OkuRead.Test.CloseSettled", reinterpret_cast<HANDLE>(1));
}

native::Appearance Application::appearance() const
{
    if (!grouped)
        return native::Appearance::diagnostic_outline;
    HIGHCONTRASTW contrast{sizeof(contrast)};
    const bool system = SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(contrast), &contrast, 0) &&
                        (contrast.dwFlags & HCF_HIGHCONTRASTON);
    return system || force_high_contrast ? native::Appearance::high_contrast : native::Appearance::source_colors;
}

native::RasterPool *Application::raster_workers()
{
    unsigned count = OKUREAD_RASTER_WORKERS;
    wchar_t value[4]{};
    if (okuread::prototype::on_isolated_test_desktop() && GetEnvironmentVariableW(L"OKUREAD_TEST_RASTER_FOUR", value, 4) == 1 && value[0] == L'1')
        count = 4;
    if (!raster_threads && count)
        raster_threads = std::make_unique<native::RasterPool>(count);
    return raster_threads.get();
}

native::PaperCover Application::cover_mode() const noexcept
{
    return preferences.cover_letters ? native::PaperCover::ink : native::PaperCover::none;
}

void Application::refresh_palette()
{
    palette_pending = false;
    const auto repaint = [&](Presentation &shown) {
        for (const auto &line : shown.surfaces)
            if (line)
            {
                line->appearance = appearance();
                line->rasterize(glyph_font, nullptr, &glyph_fonts);
            }
        for (const auto &visual : shown.group_surfaces)
            if (visual)
            {
                visual->appearance = appearance();
                visual->cover = cover_mode();
                visual->rasterize(glyph_font, nullptr, {}, &glyph_fonts);
            }
    };
    repaint(*view);
    if (retained_view && retained_view != view.get())
        repaint(*retained_view);
}

void Application::restore_presentation(std::unique_ptr<Presentation> &previous) noexcept
{
    auto discarded = std::move(view);
    view = std::move(previous);
    retained_view = nullptr;
    const bool clearing = clearing_view;
    clearing_view = true;
    discarded.reset();
    clearing_view = clearing;
}

void Application::restore_reused(Presentation &previous) noexcept
{
    if (!reused.adopted)
        return;
    for (std::size_t i = 0; i < reused.target_layouts.size(); ++i)
        if (reused.target_swapped[i])
        {
            auto &target = *view->block_targets[i];
            target.swap_layout(*reused.target_layouts[i]);
            reused.target_swapped[i] = false;
            (void)target.place();
        }
    for (std::size_t i = 0; i < reused.hosts.size(); ++i)
        if (reused.hosts[i] != SIZE_MAX)
        {
            auto &host = *view->reading_hosts[i];
            std::swap(host.bounds, reused.host_bounds[i]);
            SetWindowPos(host.root, nullptr, host.bounds.x, host.bounds.y, host.bounds.width, host.bounds.height, SWP_NOZORDER | SWP_NOACTIVATE);
        }
    for (std::size_t i = 0; i < reused.planes.size(); ++i)
        if (reused.plane_swapped[i])
        {
            auto &old = *previous.group_surfaces[reused.planes[i]];
            auto &fresh = *view->group_surfaces[i];
            std::swap(old.plane, fresh.plane);
            old.clipped.reset();
            reused.plane_swapped[i] = false;
            try { old.bitmap.publish(old.plane, old.block.bounds); }
            catch (...) {}
        }
    const auto restore = [](auto &old, auto &fresh, const auto &map) {
        for (std::size_t i = 0; i < map.size(); ++i)
            if (map[i] != SIZE_MAX)
                old[map[i]] = std::move(fresh[i]);
    };
    restore(previous.group_surfaces, view->group_surfaces, reused.visuals);
    restore(previous.reading_hosts, view->reading_hosts, reused.hosts);
    restore(previous.block_targets, view->block_targets, reused.targets);
    order_targets(previous);
    for (std::size_t i = 0; i < previous.block_targets.size(); ++i)
        if (previous.block_targets[i])
            SetPropW(previous.block_targets[i]->body, L"OkuReadBlocks.Index", reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(i + 1)));
    for (std::size_t i = 0; i < previous.group_surfaces.size(); ++i)
        if (previous.group_surfaces[i])
            SetPropW(previous.group_surfaces[i]->plane, L"OkuReadBlocks.VisualIndex", reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(i + 1)));
    for (std::size_t i = 0; i < reused.hosts.size(); ++i)
        if (reused.hosts[i] != SIZE_MAX && reused.regions[i])
        {
            auto &host = *previous.reading_hosts[reused.hosts[i]];
            const auto fresh = host.words;
            host.words = reused.regions[i].release();
            reused.regions[i].reset(fresh);
            host.clipped.reset();
        }
    reused.adopted = false;
}

void Application::order_targets(Presentation &shown) noexcept
{
    for (const auto &host : shown.reading_hosts)
        if (host)
        {
            HWND after = HWND_TOP;
            for (std::size_t i = 0; i < shown.block_targets.size(); ++i)
            {
                const auto &target = shown.block_targets[i];
                if (!target || &target->host != host.get())
                    continue;
                if (GetWindow(target->body, GW_HWNDPREV) != after && !(after == HWND_TOP && !GetWindow(target->body, GW_HWNDPREV)))
                    SetWindowPos(target->body, after, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
                after = target->body;
            }
        }
}

void Application::publish_reused_planes(okuread::RequestToken token)
{
    for (std::size_t i = 0; i < reused.planes.size(); ++i)
        if (reused.planes[i] != SIZE_MAX)
        {
            demand(workflow.accepts(token), "Retained publication revoked.");
            auto &fresh = *view->group_surfaces[i];
            auto &old = *retained_view->group_surfaces[reused.planes[i]];
            RECT controls{};
            if (!strip_absent())
                GetWindowRect(root, &controls);
            std::unique_ptr<std::remove_pointer_t<HRGN>, RegionDelete> transition(CreateRectRgn(0, 0, 0, 0));
            demand(transition && CombineRgn(transition.get(), old.words, fresh.words, RGN_OR) != ERROR, "Retained drawing clip union failed.");
            old.clipped.reset();
            std::optional<RECT> uncached;
            native::clip_words(old.plane, united(old.block.bounds, fresh.block.bounds), transition.get(), controls, uncached);
            std::swap(fresh.plane, old.plane);
            fresh.clipped.reset();
            reused.plane_swapped[i] = true;
            fresh.present(clock_now().QuadPart);
            fresh.exclude(controls);
            SetPropW(fresh.plane, L"OkuReadBlocks.VisualIndex", reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(i + 1)));
        }
    if (retained_view && test_retained_action == 1)
    {
        test_retained_action = 0;
        throw std::runtime_error("Generated retained commit failure.");
    }
}

void Application::build_surfaces(bool restoring, Presentation *previous)
{
    auto phase = clock_now();
    native::RasterWorkspace raster;
    native::WindowTiming native_timing;
    wchar_t legacy_value[2]{};
    const bool legacy_targets = okuread::prototype::on_isolated_test_desktop() && GetEnvironmentVariableW(L"OKUREAD_TEST_LEGACY_TARGET_BUILD", legacy_value, 2) == 1 && legacy_value[0] == L'1';
    const auto ticket = workflow.active_request();
    const auto restored = workflow.snapshot() ? std::optional(workflow.snapshot()->token) : std::nullopt;
    const std::function<bool()> current = [&]() {
        publication_messages();
        return !publishing || (!closing && (restoring ? !workflow.paused() && workflow.overlay_open() && restored && workflow.snapshot() && workflow.snapshot()->token == *restored : ticket && workflow.accepts(*ticket)));
    };
    if (grouped && !view->source.lines.empty())
    {
        view->paragraphs = reading_blocks(view->source);
        view->visual_groups = drawing_blocks(view->source, view->paragraphs);
    }
    latency(L"OkuRead.Latency.GroupUs", phase);
    phase = clock_now();
    native::diagnostic_stage(6);
    if (!grouped)
        for (unsigned i = 0; i < view->source.lines.size(); ++i)
        {
            auto surface = std::make_unique<Surface>(view->source.lines[i], appearance());
            surface->create(root, i, glyph_font, false, screenshots, publishing, &glyph_fonts);
            if (!current()) { surface->hide(); throw std::runtime_error("Publication revoked."); }
            view->surfaces.push_back(std::move(surface));
        }
    native::BlockVisuals visuals;
    reused.visuals.assign(view->visual_groups.size(), SIZE_MAX);
    reused.planes.assign(view->visual_groups.size(), SIZE_MAX);
    reused.plane_swapped.assign(view->visual_groups.size(), false);
    std::vector<bool> used_visuals(previous ? previous->group_surfaces.size() : 0);
    for (unsigned i = 0; i < view->visual_groups.size(); ++i)
    {
        native::failure_context.block = i + 1;
        if (previous)
            for (std::size_t old = 0; old < previous->group_surfaces.size(); ++old)
            {
                const auto &prior = *previous->group_surfaces[old];
                if (!used_visuals[old] && prior.appearance == appearance() && prior.text_only == text_only && prior.cover == cover_mode() &&
                    prior.colors == native::RasterPalette::current() &&
                    same_block(prior.source, prior.block, view->source, view->visual_groups[i], true, cover_mode() != native::PaperCover::none))
                {
                    reused.visuals[i] = old;
                    used_visuals[old] = true;
                    break;
                }
            }
        if (reused.visuals[i] != SIZE_MAX)
            continue;
        if (previous)
            for (std::size_t old = 0; old < previous->group_surfaces.size(); ++old)
            {
                const auto &prior = *previous->group_surfaces[old];
                if (!used_visuals[old] && prior.block.bounds.x == view->visual_groups[i].bounds.x && prior.block.bounds.y == view->visual_groups[i].bounds.y &&
                    same_monitor(prior.source.lines[prior.block.lines.front()].monitor, view->source.lines[view->visual_groups[i].lines.front()].monitor))
                {
                    reused.planes[i] = old;
                    used_visuals[old] = true;
                    break;
                }
            }
        auto visual = std::make_unique<native::BlockVisual>(view->source, view->visual_groups[i], appearance(), text_only);
        visual->cover = cover_mode();
        visual->create_plane(root, i, screenshots && !busy, &native_timing);
        visuals.push_back(std::move(visual));
    }
    if (publishing && test_close_publication)
    {
        test_close_publication = false;
        PostMessageW(root, WM_TIMER, 1, 0);
        PostMessageW(root, WM_CLOSE, 0, 0);
    }
    if (publishing && test_pause_publication)
    {
        test_pause_publication = false;
        PostMessageW(root, WM_COMMAND, pause_id, 0);
    }
    const auto build_targets = [&](std::vector<std::unique_ptr<native::ReadingHost>> &hosts_out,
                                   std::vector<std::unique_ptr<native::BlockTarget>> &targets_out) {
        const auto target_phase = clock_now();
        std::vector<std::size_t> owners(view->paragraphs.size());
        auto host_plan = reading_hosts(view->source, view->paragraphs);
        reused.hosts.assign(host_plan.size(), SIZE_MAX);
        reused.host_bounds.resize(host_plan.size());
        std::vector<bool> used_hosts(previous ? previous->reading_hosts.size() : 0), used_targets(previous ? previous->block_targets.size() : 0);
        std::uint64_t host_budget{};
        for (const auto &plan : host_plan)
            host_budget += host_pixels(plan.bounds);
        for (std::size_t h = 0; h < host_plan.size(); ++h)
        {
            auto &plan = host_plan[h];
            const auto tight = plan.bounds;
            if (previous)
                for (std::size_t old = 0; old < previous->reading_hosts.size(); ++old)
                {
                    const auto &prior = *previous->reading_hosts[old];
                    if (used_hosts[old] || !same_monitor(prior.monitor, plan.monitor) || prior.bounds.x > tight.x || prior.bounds.y > tight.y)
                        continue;
                    const auto expanded = united(prior.bounds, tight);
                    if (!host_extent_fits(expanded) || host_budget - host_pixels(tight) + host_pixels(expanded) > maximum_reading_host_batch_pixels)
                        continue;
                    reused.hosts[h] = old;
                    used_hosts[old] = true;
                    plan.bounds = expanded;
                    break;
                }
            if (reused.hosts[h] == SIZE_MAX)
            {
                const auto padded = padded_host_bounds(plan.monitor, tight);
                if (host_budget - host_pixels(tight) + host_pixels(padded) <= maximum_reading_host_batch_pixels)
                    plan.bounds = padded;
            }
            host_budget = host_budget - host_pixels(tight) + host_pixels(plan.bounds);
            reused.host_bounds[h] = plan.bounds;
        }
        for (std::size_t i = 0; i < host_plan.size(); ++i)
            for (const auto paragraph : host_plan[i].paragraphs)
                owners[paragraph] = i;
        std::vector<std::vector<RECT>> host_words(host_plan.size());
        for (std::size_t i = 0; i < view->paragraphs.size(); ++i)
        {
            const auto bounds = host_plan[owners[i]].bounds;
            for (const auto line : view->paragraphs[i].lines)
                for (const auto &word : view->source.lines[line].words)
                    host_words[owners[i]].push_back({word.box.x - bounds.x, word.box.y - bounds.y,
                                                     static_cast<LONG>(word.box.right() - bounds.x), static_cast<LONG>(word.box.bottom() - bounds.y)});
        }
        reused.regions.resize(host_plan.size());
        reused.targets.assign(view->paragraphs.size(), SIZE_MAX);
        reused.target_layouts.resize(view->paragraphs.size());
        reused.target_swapped.assign(view->paragraphs.size(), false);
        std::vector<native::ReadingHost *> host_refs(host_plan.size());
        for (std::size_t h = 0; h < host_plan.size(); ++h)
        {
            const auto &plan = host_plan[h];
            if (reused.hosts[h] != SIZE_MAX)
            {
                const auto region = native::merged_region(host_words[h]);
                demand(region != nullptr, "Retained reading region failed.");
                auto &prior = *previous->reading_hosts[reused.hosts[h]];
                host_refs[h] = &prior;
                if (!EqualRgn(region, prior.words))
                    reused.regions[h].reset(region);
                if (!reused.regions[h])
                    DeleteObject(region);
                continue;
            }
            auto host = std::make_unique<native::ReadingHost>(plan.monitor, plan.bounds);
            host->create(root, screenshots && !busy, &native_timing);
            if (publishing)
                demand(!IsWindowVisible(host->root), "Reading window was revealed before commit.");
            host_refs[h] = host.get();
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
            if (previous && reused.hosts[owners[i]] != SIZE_MAX)
                for (std::size_t old = 0; old < previous->block_targets.size(); ++old)
                {
                    const auto &prior = *previous->block_targets[old];
                    if (!used_targets[old] && &prior.host == &host &&
                        same_reading_content(prior.source, prior.block, view->source, view->paragraphs[i]))
                    {
                        const auto distance = [&](const SourceBox &box) {
                            return std::max(std::abs(std::int64_t(box.x) - view->paragraphs[i].bounds.x), std::abs(std::int64_t(box.y) - view->paragraphs[i].bounds.y));
                        };
                        const auto chosen = distance(prior.block.bounds);
                        bool unambiguous = chosen <= overlay_anchor_pixels;
                        for (std::size_t other = 0; other < previous->block_targets.size() && unambiguous; ++other)
                            if (other != old)
                            {
                                const auto &alternative = *previous->block_targets[other];
                                if (&alternative.host == &host && same_reading_content(alternative.source, alternative.block, view->source, view->paragraphs[i]) && distance(alternative.block.bounds) <= chosen + 4)
                                    unambiguous = false;
                            }
                        for (std::size_t other = 0; other < view->paragraphs.size() && unambiguous; ++other)
                            if (other != i && owners[other] == owners[i] &&
                                same_reading_content(prior.source, prior.block, view->source, view->paragraphs[other]))
                            {
                                const auto &alternative = view->paragraphs[other].bounds;
                                const auto reverse_distance = std::max(std::abs(std::int64_t(alternative.x) - prior.block.bounds.x), std::abs(std::int64_t(alternative.y) - prior.block.bounds.y));
                                if (reverse_distance <= chosen + 4)
                                    unambiguous = false;
                            }
                        if (!unambiguous)
                            continue;
                        reused.targets[i] = old;
                        used_targets[old] = true;
                        if (prior.word_shaped != overlapping[i] || !same_block(prior.source, prior.block, view->source, view->paragraphs[i], false))
                        {
                            auto layout = std::make_unique<native::BlockTarget>(view->source, view->paragraphs[i], host);
                            layout->prepare_shape(overlapping[i]);
                            reused.target_layouts[i] = std::move(layout);
                        }
                        break;
                    }
                }
            if (reused.targets[i] != SIZE_MAX)
                continue;
            auto target = std::make_unique<native::BlockTarget>(view->source, view->paragraphs[i], host);
            target->create(i, names.get(), overlapping[i], &native_timing, reused.hosts[owners[i]] != SIZE_MAX, legacy_targets);
            if (publishing && test_close_targets && i == view->paragraphs.size() / 2)
            {
                test_close_targets = false;
                PostMessageW(root, WM_TIMER, 1, 0);
                PostMessageW(root, WM_CLOSE, 0, 0);
            }
            if (!current())
                throw std::runtime_error("Publication revoked.");
            if (publishing && test_fail_target && i == view->paragraphs.size() / 2)
            {
                test_fail_target = false;
                throw std::runtime_error("Generated target failure.");
            }
            targets_out.push_back(std::move(target));
        }
        for (std::size_t i = 0; i < host_refs.size(); ++i)
            if (reused.hosts[i] == SIZE_MAX)
            {
                host_refs[i]->seal(host_words[i], &native_timing);
                if (!publishing)
                    ShowWindow(host_refs[i]->root, SW_SHOWNOACTIVATE);
            }
        latency(L"OkuRead.Latency.TargetUs", target_phase);
    };
    auto *pool = raster_workers();
    const bool overlap = OKUREAD_PUBLICATION_OVERLAP && publishing;
    auto raster_phase = native::WindowTiming::now();
    native::RasterProfile::get().reset();
    native::RasterTotals totals;
    std::vector<std::unique_ptr<native::ReadingHost>> pending_hosts;
    std::vector<std::unique_ptr<native::BlockTarget>> pending_targets;
    bool targets_ready{};
    if (overlap)
    {
        native::PreparedRaster prepared(visuals.size());
        native::prepare_raster_visuals(prepared, visuals, glyph_font, pool, current, &glyph_fonts);
        if (prepared.parallel)
        {
            native::begin_plain_raster(prepared, pool);
            if (previous && test_retained_action == 4)
            {
                test_retained_action = 0;
                PostMessageW(root, WM_SYSCOLORCHANGE, 0, 0);
            }
            std::exception_ptr target_failure;
            native::FailureContext target_where;
            try
            {
                build_targets(pending_hosts, pending_targets);
                targets_ready = true;
            }
            catch (...)
            {
                target_failure = std::current_exception();
                target_where = native::failure_context;
                prepared.revoke();
            }
            std::exception_ptr raster_failure;
            try { totals = native::complete_raster_visuals(prepared, visuals, glyph_font, pool, publishing, raster, current, &glyph_fonts); }
            catch (...) { raster_failure = std::current_exception(); }
            if (target_failure && !prepared.plain.failure && !prepared.linked.failure)
            {
                const auto stage = native::failure_context.stage;
                native::failure_context = target_where;
                native::failure_context.stage = stage;
                std::rethrow_exception(target_failure);
            }
            if (raster_failure)
                std::rethrow_exception(raster_failure);
            if (target_failure)
                std::rethrow_exception(target_failure);
        }
        else
            totals = native::complete_raster_visuals(prepared, visuals, glyph_font, pool, publishing, raster, current, &glyph_fonts);
    }
    else
        totals = native::rasterize_visuals(visuals, glyph_font, pool, publishing, raster, current, &glyph_fonts);
    const auto serial_allocations = raster.allocations;
    if (palette_pending)
        refresh_palette();
    const auto ink_style = appearance();
    for (const auto &visual : visuals)
        if (visual->appearance != ink_style || visual->colors != native::RasterPalette::current())
        {
            visual->appearance = ink_style;
            visual->rasterize(glyph_font, &raster, current, &glyph_fonts);
        }
    totals.allocations += raster.allocations - serial_allocations;
    totals.peak_bytes = std::max(totals.peak_bytes, raster.peak_bytes);
    totals.workspace_peak_bytes = std::max(totals.workspace_peak_bytes, raster.peak_bytes);
    native_timing.mark(native::WindowTiming::visual_raster, raster_phase);
    {
        const auto &profile = native::RasterProfile::get();
        constexpr const wchar_t *parts[]{L"OkuRead.Latency.RasterGlyphsUs", L"OkuRead.Latency.RasterPixelsUs", L"OkuRead.Latency.RasterCopyUs", L"OkuRead.Latency.RasterClearUs", L"OkuRead.Latency.RasterPresentUs", L"OkuRead.Latency.RasterProjectedUs", L"OkuRead.Latency.RasterCompressedUs", L"OkuRead.Latency.RasterComposeUs", L"OkuRead.Latency.RasterProjectedGlyphUs"};
        static_assert(std::size(parts) == native::RasterProfile::count);
        for (unsigned k = 0; k < native::RasterProfile::count; ++k)
            SetPropW(root, parts[k], reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(profile.microseconds(static_cast<native::RasterProfile::Part>(k)))));
    }
    for (auto &visual : visuals)
    {
        if (publishing)
            demand(!IsWindowVisible(visual->plane), "Drawing window was revealed before commit.");
        else
            ShowWindow(visual->plane, SW_SHOWNOACTIVATE);
        if (!current()) { visual->hide(); throw std::runtime_error("Publication revoked."); }
        if (publishing && test_fail_visual) { test_fail_visual = false; throw std::runtime_error("Generated visual failure."); }
        view->group_surfaces.push_back(std::move(visual));
    }
    native::diagnostic_stage(7);
    SetPropW(root, L"OkuRead.Latency.RasterAllocations", reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(totals.allocations)));
    SetPropW(root, L"OkuRead.Latency.RasterPeakBytes", reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(totals.peak_bytes)));
    SetPropW(root, L"OkuRead.Latency.RasterWorkspacePeakBytes", reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(totals.workspace_peak_bytes)));
    SetPropW(root, L"OkuRead.Latency.RasterWorkers", reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(totals.workers)));
    latency(L"OkuRead.Latency.VisualUs", phase);
    phase = clock_now();
    if (targets_ready)
    {
        for (auto &host : pending_hosts)
            view->reading_hosts.push_back(std::move(host));
        for (auto &target : pending_targets)
            view->block_targets.push_back(std::move(target));
    }
    else
        build_targets(view->reading_hosts, view->block_targets);
    if (previous)
    {
        native::BlockVisuals final_visuals(reused.visuals.size());
        std::vector<std::unique_ptr<native::ReadingHost>> final_hosts(reused.hosts.size());
        std::vector<std::unique_ptr<native::BlockTarget>> final_targets(reused.targets.size());
        const auto adopt = [](auto &output, auto &old, auto &fresh, const auto &map) {
            std::size_t next{};
            for (std::size_t i = 0; i < map.size(); ++i)
                output[i] = map[i] == SIZE_MAX ? std::move(fresh[next++]) : std::move(old[map[i]]);
            fresh = std::move(output);
        };
        adopt(final_visuals, previous->group_surfaces, view->group_surfaces, reused.visuals);
        adopt(final_hosts, previous->reading_hosts, view->reading_hosts, reused.hosts);
        adopt(final_targets, previous->block_targets, view->block_targets, reused.targets);
        for (std::size_t i = 0; i < reused.hosts.size(); ++i)
            if (reused.hosts[i] != SIZE_MAX && reused.regions[i])
            {
                auto &host = *view->reading_hosts[i];
                const auto old = host.words;
                host.words = reused.regions[i].release();
                reused.regions[i].reset(old);
                host.clipped.reset();
            }
        reused.adopted = true;
        for (std::size_t i = 0; i < reused.hosts.size(); ++i)
            if (reused.hosts[i] != SIZE_MAX)
                std::swap(view->reading_hosts[i]->bounds, reused.host_bounds[i]);
        for (std::size_t i = 0; i < reused.hosts.size(); ++i)
            if (reused.hosts[i] != SIZE_MAX)
            {
                auto &host = *view->reading_hosts[i];
                const auto before = reused.host_bounds[i];
                if (!same_monitor(before, host.bounds))
                    demand(SetWindowPos(host.root, nullptr, host.bounds.x, host.bounds.y, host.bounds.width, host.bounds.height,
                                        SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOOWNERZORDER) != FALSE,
                           "Retained reading host resize failed.");
            }
        for (std::size_t i = 0; i < reused.target_layouts.size(); ++i)
            if (reused.target_layouts[i])
            {
                auto &target = *view->block_targets[i];
                target.swap_layout(*reused.target_layouts[i]);
                reused.target_swapped[i] = true;
                demand(target.place(), "Retained reading target move failed.");
            }
        if (test_retained_action == 2 || test_retained_action == 3)
        {
            const auto action = std::exchange(test_retained_action, 0U);
            if (action == 2)
                PostMessageW(root, WM_CLOSE, 0, 0);
            else
                PostMessageW(root, WM_COMMAND, pause_id, 0);
            if (!current())
                throw std::runtime_error("Retained publication revoked.");
        }
        for (std::size_t i = 0; i < view->block_targets.size(); ++i)
            SetPropW(view->block_targets[i]->body, L"OkuReadBlocks.Index", reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(i + 1)));
        for (std::size_t i = 0; i < view->group_surfaces.size(); ++i)
            if (reused.visuals[i] != SIZE_MAX)
                SetPropW(view->group_surfaces[i]->plane, L"OkuReadBlocks.VisualIndex", reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(i + 1)));
        order_targets(*view);
    }
    if (!previous)
        order_targets(*view);
    const auto kept = [](const auto &map) {
        return std::count_if(map.begin(), map.end(), [](auto i) { return i != SIZE_MAX; });
    };
    SetPropW(root, L"OkuRead.App.ReusedVisuals", reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(kept(reused.visuals))));
    SetPropW(root, L"OkuRead.App.UpdatedPlanes", reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(kept(reused.planes))));
    SetPropW(root, L"OkuRead.App.ReusedHosts", reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(kept(reused.hosts))));
    SetPropW(root, L"OkuRead.App.ReusedTargets", reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(kept(reused.targets))));
    native_timing.publish(root);
    SetPropW(root, L"OkuRead.Latency.Visuals", reinterpret_cast<HANDLE>(view->group_surfaces.size()));
    SetPropW(root, L"OkuRead.Latency.Targets", reinterpret_cast<HANDLE>(view->block_targets.size()));
    SetPropW(root, L"OkuRead.Latency.Hosts", reinterpret_cast<HANDLE>(view->reading_hosts.size()));
}
} // namespace okuread::native_ui
