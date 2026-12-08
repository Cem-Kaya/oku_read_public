#include "overlay_view.hpp"
#include "best_effort_source.hpp"

namespace
{
using namespace okuread::native_ui;
struct Inventory
{
    HWND control{};
    std::vector<HWND> lines, planes, blocks;
    unsigned extra{};
};
HMODULE input_module(DWORD pid)
{
    return private_input_module(pid);
}
Inventory inventory(DWORD pid)
{
    struct Context
    {
        DWORD pid;
        Inventory result;
    } context{pid, {}};
    EnumWindows(
        [](HWND window, LPARAM data) -> BOOL {
            auto &c = *reinterpret_cast<Context *>(data);
            DWORD owner{};
            GetWindowThreadProcessId(window, &owner);
            if (owner != c.pid || !IsWindowVisible(window))
                return TRUE;
            wchar_t name[128]{};
            GetClassNameW(window, name, 128);
            const std::wstring_view type{name};
            if (private_input_helper(window, c.pid))
                return TRUE;
            if (type == control_class)
            {
                if (c.result.control)
                    ++c.result.extra;
                c.result.control = window;
            }
            else if (type == line_class)
                c.result.lines.push_back(window);
            else if (type == plane_class)
                c.result.planes.push_back(window);
            else if (type == native::block_class)
                c.result.blocks.push_back(window);
            else
            {
                ++c.result.extra;
                std::printf("{\"event\":\"source_lines_extra_root\",\"class\":\"%"
                            "ls\",\"system_module_verified\":false}\n",
                            name);
            }
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&context));
    return context.result;
}
void own_executable(DWORD pid)
{
    Handle process{OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid)};
    wchar_t target[32768]{}, self[32768]{};
    DWORD count = 32768;
    demand(process.value && QueryFullProcessImageNameW(process.value, 0, target, &count) &&
               GetModuleFileNameW(nullptr, self, 32768) && _wcsicmp(target, self) == 0,
           "Native batch inspection is restricted to its own executable.");
}
void prepare_private_point(DWORD pid, POINT point, IUIAutomation *client)
{
    demand(okuread::prototype::on_isolated_test_desktop(), "Private point preparation refused the input desktop.");
    // The input flyout can appear after the first global UIA request. Prepare
    // each independent source point immediately before the strict oracle,
    // rather than hiding helpers only once at startup. Only this fixture's
    // module-verified Windows helper can be dismissed, never an app surface.
    for (unsigned attempt = 0; attempt < 4; ++attempt)
    {
        const auto window = GetAncestor(WindowFromPoint(point), GA_ROOT);
        DWORD owner{};
        GetWindowThreadProcessId(window, &owner);
        if (owner != pid || !private_input_helper(window, pid))
            return;
        com_ptr<IUIAutomationElement> hit;
        winrt::check_hresult(client->ElementFromPoint(point, hit.put()));
        CONTROLTYPEID role{};
        UIA_HWND native{};
        winrt::check_hresult(hit->get_CurrentControlType(&role));
        winrt::check_hresult(hit->get_CurrentNativeWindowHandle(&native));
        DWORD observed_owner{};
        GetWindowThreadProcessId(static_cast<HWND>(native), &observed_owner);
        const auto module = private_input_module(pid);
        const bool blocked =
            role != UIA_TextControlTypeId && observed_owner == pid && module &&
            reinterpret_cast<HMODULE>(GetClassLongPtrW(static_cast<HWND>(native), GCLP_HMODULE)) == module;
        demand(private_input_helper(window, pid), "Private input helper identity changed before dismissal.");
        demand(ShowWindowAsync(window, SW_HIDE) != FALSE, "Private Windows input helper could not be dismissed.");
        for (unsigned wait = 0; wait < 100 && IsWindowVisible(window); ++wait)
            Sleep(10);
        demand(!IsWindowVisible(window), "Private Windows input helper remained visible.");
        std::printf("{\"event\":\"source_lines_private_point_environment\",\"x\":%ld,\"y\":%ld,"
                    "\"dismissed_system_helper\":true,\"observed_type\":%d,\"verified_uia_occlusion\":%s,"
                    "\"own_pid_and_module_verified\":true,\"owner_desktop_changed\":false}\n",
                    point.x, point.y, role, blocked ? "true" : "false");
    }
    throw std::runtime_error("Private Windows input helper repeatedly obstructed a source point.");
}
std::vector<com_ptr<IUIAutomationElement>> inspect(DWORD pid, const SourceLines &source, CoverageNumbers coverage,
                                                   bool exercise)
{
    own_executable(pid);
    Inventory windows;
    for (unsigned i = 0; i < 250; ++i)
    {
        windows = inventory(pid);
        if (windows.control && GetPropW(windows.control, L"OkuReadLines.Ready"))
            break;
        Sleep(20);
    }
    if (!(windows.control && GetPropW(windows.control, L"OkuReadLines.Ready") && !windows.extra &&
          windows.blocks.empty() && windows.lines.size() == source.lines.size() &&
          windows.planes.size() == source.lines.size()))
    {
        std::printf("{\"event\":\"source_lines_inventory_failure\",\"controls\":%u,"
                    "\"lines\":%zu,\"planes\":%zu,"
                    "\"extra\":%u,\"expected_lines\":%zu}\n",
                    windows.control ? 1U : 0U, windows.lines.size(), windows.planes.size(), windows.extra,
                    source.lines.size());
        throw std::runtime_error("Unexpected native batch root inventory.");
    }
    demand(reinterpret_cast<UINT_PTR>(GetPropW(windows.control, L"OkuReadLines.Count")) == source.lines.size(),
           "Native batch line count differs.");
    auto client = automation();
    inspect_refresh_control(client.get(),windows.control);
    std::vector<com_ptr<IUIAutomationElement>> retained;
    demand(
        reinterpret_cast<UINT_PTR>(GetPropW(windows.control, L"OkuReadLines.RecognizedWords")) == coverage.recognized &&
            reinterpret_cast<UINT_PTR>(GetPropW(windows.control, L"OkuReadLines.UncertainWords")) == coverage.uncertain,
        "Native coverage status differs from the source export.");
    RECT control_bounds{};
    demand(GetWindowRect(windows.control, &control_bounds) != FALSE, "Native control bounds unavailable.");
    const auto occluded = covered_source_words(source, {control_bounds.left, control_bounds.top,
                                                        control_bounds.right - control_bounds.left,
                                                        control_bounds.bottom - control_bounds.top});
    demand(reinterpret_cast<UINT_PTR>(GetPropW(windows.control, L"OkuReadLines.CoveredWords")) == occluded,
           "Native controls covered-word count differs from independent geometry.");
    same_name(element(client.get(), GetDlgItem(windows.control, status_id)).get(),
              GetPropW(windows.control,L"OkuReadLines.RefreshFailed")?std::wstring(refresh_failed_label):status_text(source, coverage, occluded));
    std::uint64_t surface_bytes{}, presentation_us{};
    unsigned points{}, words{}, gaps{};
    std::vector<HWND> ordered(source.lines.size());
    for (const auto root : windows.lines)
    {
        const auto index = reinterpret_cast<UINT_PTR>(GetPropW(root, L"OkuReadLines.Index"));
        demand(index > 0 && index <= ordered.size() && !ordered[index - 1], "Native batch source indices are invalid.");
        ordered[index - 1] = root;
    }
    for (std::size_t i = 0; i < source.lines.size(); ++i)
    {
        const auto &line = source.lines[i];
        const auto b = line.bounds();
        const auto root = ordered[i], body = GetDlgItem(root, text_id),
                   plane = reinterpret_cast<HWND>(GetPropW(root, L"OkuReadLines.VisualPlane"));
        demand(GetWindow(root, GW_OWNER) == windows.control && GetWindow(plane, GW_OWNER) == root &&
                   std::find(windows.planes.begin(), windows.planes.end(), plane) != windows.planes.end(),
               "Native batch source ownership is invalid.");
        constexpr LONG_PTR styles = WS_EX_TRANSPARENT | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW | WS_EX_LAYERED;
        demand((GetWindowLongPtrW(plane, GWL_EXSTYLE) & styles) == styles, "Native batch drawing plane holds input.");
        for (const auto window : {root, body, plane})
        {
            RECT r{};
            GetWindowRect(window, &r);
            demand(r.left == b.x && r.top == b.y && r.right == b.right() && r.bottom == b.bottom(),
                   "Native batch source position changed.");
        }
        demand(!(GetWindowLongPtrW(body, GWL_STYLE) & (WS_HSCROLL | WS_VSCROLL)), "Native batch text scrolls.");
        demand(GetPropW(root, L"OkuReadLines.Ink") &&
                   reinterpret_cast<UINT_PTR>(GetPropW(root, L"OkuReadLines.Rasterizations")) == 1,
               "Native batch glyph cache is empty or unexpectedly rebuilt.");
        surface_bytes += std::uint64_t(b.width) * b.height * 4;
        presentation_us += reinterpret_cast<UINT_PTR>(GetPropW(root, L"OkuReadLines.PresentUs"));
        auto item = element(client.get(), body);
        same_name(item.get(), label(line));
        CONTROLTYPEID role{};
        winrt::check_hresult(item->get_CurrentControlType(&role));
        demand(role == UIA_TextControlTypeId, "Native batch line is not a Text element.");
        BOOL content{}, offscreen{};
        winrt::check_hresult(item->get_CurrentIsContentElement(&content));
        winrt::check_hresult(item->get_CurrentIsOffscreen(&offscreen));
        demand(content && !offscreen, "Native batch line is not visible UIA content.");
        com_ptr<IUnknown> pattern;
        const auto hr = item->GetCurrentPattern(UIA_TextPatternId, pattern.put());
        demand(FAILED(hr) || !pattern, "Native Text label falsely advertises text navigation.");
        retained.push_back(item);
        words += static_cast<unsigned>(line.words.size());
    }
    const auto check_points = [&](bool holds, const char *phase) {
        for (std::size_t i = 0; i < source.lines.size(); ++i)
        {
            const auto &line = source.lines[i];
            for (std::size_t w = 0; w < line.words.size(); ++w)
            {
                const auto &word = line.words[w];
                for (const int percent : {5, 20, 40, 60, 80, 95})
                {
                    POINT p{word.box.x + word.box.width * percent / 100, word.box.y + word.box.height / 2};
                    RECT controls{};
                    demand(GetWindowRect(windows.control, &controls) != FALSE, "Native control rectangle unavailable.");
                    if (PtInRect(&controls, p))
                    {
                        demand(GetAncestor(WindowFromPoint(p), GA_ROOT) == windows.control,
                               "Source text intercepted an own-control point.");
                        continue;
                    }
                    if (exercise)
                        prepare_private_point(pid, p, client.get());
                    const auto native = GetAncestor(WindowFromPoint(p), GA_ROOT);
                    demand((native == ordered[i]) == holds && native != windows.control,
                           "Native batch word click-through differs from its switch.");
                    com_ptr<IUIAutomationElement> item;
                    winrt::check_hresult(client->ElementFromPoint(p, item.put()));
                    int owner{};
                    winrt::check_hresult(item->get_CurrentProcessId(&owner));
                    demand(static_cast<DWORD>(owner) == pid, "Native batch source point discovered another process.");
                    CONTROLTYPEID type{};
                    winrt::check_hresult(item->get_CurrentControlType(&type));
                    BOOL same{};
                    winrt::check_hresult(client->CompareElements(retained[i].get(), item.get(), &same));
                    if (type != UIA_TextControlTypeId || !same)
                    {
                        UIA_HWND observed{};
                        RECT actual{};
                        item->get_CurrentNativeWindowHandle(&observed);
                        item->get_CurrentBoundingRectangle(&actual);
                        const auto body = GetDlgItem(ordered[i], text_id);
                        const auto plane = GetPropW(ordered[i], L"OkuReadLines.VisualPlane");
                        CONTROLTYPEID direct_type{};
                        retained[i]->get_CurrentControlType(&direct_type);
                        wchar_t observed_class[128]{}, native_class[128]{};
                        GetClassNameW(static_cast<HWND>(observed), observed_class, 128);
                        GetClassNameW(native, native_class, 128);
                        const auto system_input = input_module(pid);
                        const bool observed_system =
                            system_input && reinterpret_cast<HMODULE>(GetClassLongPtrW(static_cast<HWND>(observed),
                                                                                       GCLP_HMODULE)) == system_input;
                        const bool native_system =
                            system_input &&
                            reinterpret_cast<HMODULE>(GetClassLongPtrW(native, GCLP_HMODULE)) == system_input;
                        std::printf("{\"event\":\"source_lines_point_failure\",\"phase\":"
                                    "\"%s\",\"lines\":%zu,"
                                    "\"line\":%zu,\"word\":%zu,\"percent\":%d,\"holds\":%s,"
                                    "\"x\":%ld,\"y\":%ld,"
                                    "\"type\":%d,\"direct_type\":%d,\"same_element\":%s,"
                                    "\"hwnd\":%llu,"
                                    "\"root\":%llu,\"body\":%llu,\"plane\":%llu,\"native_"
                                    "root\":%llu,"
                                    "\"rect\":[%ld,%ld,%ld,%ld],\"body_visible\":%s,\"uia_class\":\"%ls\","
                                    "\"native_class\":\"%ls\",\"uia_system_input_module\":%s,\"native_system_input_"
                                    "module\":%s}\n",
                                    phase, source.lines.size(), i, w, percent, holds ? "true" : "false", p.x, p.y, type,
                                    direct_type, same ? "true" : "false",
                                    static_cast<unsigned long long>(reinterpret_cast<UINT_PTR>(observed)),
                                    static_cast<unsigned long long>(reinterpret_cast<UINT_PTR>(ordered[i])),
                                    static_cast<unsigned long long>(reinterpret_cast<UINT_PTR>(body)),
                                    static_cast<unsigned long long>(reinterpret_cast<UINT_PTR>(plane)),
                                    static_cast<unsigned long long>(reinterpret_cast<UINT_PTR>(native)), actual.left,
                                    actual.top, actual.right, actual.bottom, IsWindowVisible(body) ? "true" : "false",
                                    observed_class, native_class, observed_system ? "true" : "false",
                                    native_system ? "true" : "false");
                        std::fflush(stdout);
                    }
                    demand(type == UIA_TextControlTypeId, "Native batch source point is not a Text element.");
                    demand(same, "Native batch source point discovered the wrong Text element.");
                    same_name(item.get(), label(line));
                    ++points;
                }
            }
            for (std::size_t j = 1; j < line.words.size(); ++j)
            {
                const auto &a = line.words[j - 1].box;
                const auto &b = line.words[j].box;
                if (b.x - a.right() < 3)
                    continue;
                POINT p{static_cast<LONG>((a.right() + b.x) / 2), a.y + a.height / 2};
                demand(GetAncestor(WindowFromPoint(p), GA_ROOT) != ordered[i], "Native batch gap holds mouse clicks.");
                ++gaps;
            }
        }
    };
    const bool initial = GetPropW(windows.control, L"OkuReadLines.ReadingTargets") != nullptr;
    check_points(initial, "initial");
    if (exercise)
    {
        demand(okuread::prototype::on_isolated_test_desktop(),
               "Native batch mode mutation requires a private desktop.");
        PostMessageW(GetDlgItem(windows.control, targets_id), WM_KEYDOWN, VK_RETURN, 0x00010001);
        for (unsigned attempt = 0; attempt < 100 && !GetPropW(windows.control, L"OkuReadLines.EnterIgnored"); ++attempt)
            Sleep(10);
        DWORD_PTR response{};
        demand(SendMessageTimeoutW(windows.control, WM_NULL, 0, 0, SMTO_ABORTIFHUNG, 1000, &response) &&
                   IsWindowVisible(windows.control) && GetPropW(windows.control, L"OkuReadLines.EnterIgnored"),
               "Enter on the initial control closed the snapshot.");
        auto toggle_element = element(client.get(), GetDlgItem(windows.control, targets_id));
        com_ptr<IUIAutomationTogglePattern> toggle;
        winrt::check_hresult(toggle_element->GetCurrentPatternAs(
            UIA_TogglePatternId, __uuidof(IUIAutomationTogglePattern), toggle.put_void()));
        const auto change = [&](bool on) {
            winrt::check_hresult(toggle->Toggle());
            for (unsigned i = 0; i < 100; ++i)
            {
                if ((GetPropW(windows.control, L"OkuReadLines.ReadingTargets") != nullptr) == on)
                    return;
                Sleep(10);
            }
            throw std::runtime_error("Native batch Toggle did not settle.");
        };
        change(!initial);
        check_points(!initial, "toggled");
        change(initial);
        check_points(initial, "restored");
        for (const auto root : ordered)
            demand(reinterpret_cast<UINT_PTR>(GetPropW(root, L"OkuReadLines.Rasterizations")) == 1,
                   "Native batch input Toggle rerasterized glyphs.");
    }
    if (exercise)
    {
        auto wrong = label(source.lines.front()) + L" Negative control";
        bool refused{};
        try
        {
            same_name(retained.front().get(), wrong);
        }
        catch (const std::exception &)
        {
            refused = true;
        }
        demand(refused, "Native batch text comparator accepts an incorrect oracle.");
        const auto control = windows.control;
        RECT frame{}, button{};
        GetWindowRect(control, &frame);
        GetWindowRect(GetDlgItem(control, close_id), &button);
        const auto &word = source.lines.front().words.front().box;
        const POINT p{word.x + word.width / 2, word.y + word.height / 2};
        SetWindowPos(control, nullptr, frame.left + p.x - (button.left + button.right) / 2,
                     frame.top + p.y - (button.top + button.bottom) / 2, 0, 0,
                     SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        demand(GetAncestor(WindowFromPoint(p), GA_ROOT) == control,
               "Native source windows cover the moved Close control.");
        auto expected = element(client.get(), GetDlgItem(control, close_id));
        com_ptr<IUIAutomationElement> hit;
        winrt::check_hresult(client->ElementFromPoint(p, hit.put()));
        BOOL same{};
        winrt::check_hresult(client->CompareElements(expected.get(), hit.get(), &same));
        demand(same, "Native source text steals UIA discovery from its own Close control.");
        SetWindowPos(control, nullptr, frame.left, frame.top, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        for (const auto root : ordered)
            demand(reinterpret_cast<UINT_PTR>(GetPropW(root, L"OkuReadLines.Rasterizations")) == 1,
                   "Moving native controls rerasterized source text.");
        std::printf("{\"event\":\"source_lines_moved_controls\",\"passed\":true,"
                    "\"negative_text_oracle_verified\":true,"
                    "\"rasterizations_added\":0}\n");
    }
    std::printf("{\"event\":\"source_lines_resources\",\"lines\":%zu,\"create_"
                "us\":%llu,\"gdi_objects\":%llu,\"user_"
                "objects\":%llu}\n",
                source.lines.size(),
                static_cast<unsigned long long>(
                    reinterpret_cast<UINT_PTR>(GetPropW(windows.control, L"OkuReadLines.CreateUs"))),
                static_cast<unsigned long long>(
                    reinterpret_cast<UINT_PTR>(GetPropW(windows.control, L"OkuReadLines.GdiObjects"))),
                static_cast<unsigned long long>(
                    reinterpret_cast<UINT_PTR>(GetPropW(windows.control, L"OkuReadLines.UserObjects"))));
    RECT button{};
    GetWindowRect(GetDlgItem(windows.control, close_id), &button);
    demand(GetAncestor(WindowFromPoint({(button.left + button.right) / 2, (button.top + button.bottom) / 2}),
                       GA_ROOT) == windows.control,
           "Native batch Close is covered by source text.");
    std::printf("{\"event\":\"source_lines_contract\",\"passed\":true,\"lines\":%"
                "zu,\"words\":%u,\"recognized_words\":%u,\"uncertain_words\":%u,\"word_points\":%u,"
                "\"gaps\":%u,\"visible_roots\":%zu,\"drawing_planes\":%zu,"
                "\"extra_roots\":0,\"surface_bytes\":%llu,"
                "\"initial_raster_us\":%llu,\"toggle_rerasterizations\":0,"
                "\"scrolling\":false,\"speech_verified\":"
                "false,\"scanout_verified\":false,\"hwnd\":%llu}\n",
                source.lines.size(), words, coverage.recognized, coverage.uncertain, points, gaps,
                1 + windows.lines.size() + windows.planes.size(), windows.planes.size(),
                static_cast<unsigned long long>(surface_bytes), static_cast<unsigned long long>(presentation_us),
                static_cast<unsigned long long>(reinterpret_cast<UINT_PTR>(windows.control)));
    return retained;
}
std::vector<com_ptr<IUIAutomationElement>> inspect_blocks(DWORD pid, const SourceLines &source,
                                                          CoverageNumbers coverage, bool exercise, bool text_only)
{
    native::diagnostic_stage(10);
    own_executable(pid);
    const auto paragraphs = reading_blocks(source);
    const auto visual_groups = drawing_blocks(source, paragraphs);
    Inventory windows;
    for (unsigned attempt = 0; attempt < 250; ++attempt)
    {
        windows = inventory(pid);
        if (windows.control && GetPropW(windows.control, L"OkuReadLines.Ready"))
            break;
        Sleep(20);
    }
    std::vector<SourceBox> monitors;
    for (const auto &block : paragraphs)
    {
        const auto display = source.lines[block.lines.front()].monitor;
        if (std::none_of(monitors.begin(), monitors.end(), [&](const auto &other) { return same_monitor(other, display); }))
            monitors.push_back(display);
    }
    demand(windows.control && GetPropW(windows.control, L"OkuReadLines.Ready") && windows.lines.empty() &&
               !windows.extra && windows.blocks.size() == monitors.size() &&
               windows.planes.size() == visual_groups.size(),
           "Native paragraph root inventory is invalid.");
    demand(reinterpret_cast<UINT_PTR>(GetPropW(windows.control, L"OkuReadLines.Blocks")) == paragraphs.size(),
           "Native paragraph count is invalid.");
    demand((GetPropW(windows.control, L"OkuReadLines.TextOnly") != nullptr) == text_only,
           "Native paragraph background policy differs from its requested mode.");
    auto client = automation();
    inspect_refresh_control(client.get(),windows.control);
    std::vector<HWND> ordered(paragraphs.size());
    std::vector<com_ptr<IUIAutomationElement>> held(paragraphs.size());
    std::vector<std::size_t> line_owner(source.lines.size());
    std::uint64_t mask_bounds{}, surface_bytes{}, raster_us{};
    struct Children
    {
        std::vector<HWND> &ordered;
        unsigned invalid{};
    } children{ordered};
    for (const auto root : windows.blocks)
        EnumChildWindows(
            root,
            [](HWND child, LPARAM data) -> BOOL {
                auto &c = *reinterpret_cast<Children *>(data);
                const auto index = reinterpret_cast<UINT_PTR>(GetPropW(child, L"OkuReadBlocks.Index"));
                if (!index || index > c.ordered.size() || c.ordered[index - 1])
                    ++c.invalid;
                else
                    c.ordered[index - 1] = child;
                return TRUE;
            },
            reinterpret_cast<LPARAM>(&children));
    demand(!children.invalid, "Native paragraph index is invalid.");
    native::diagnostic_stage(11);
    for (std::size_t i = 0; i < paragraphs.size(); ++i)
    {
        native::failure_context.block = static_cast<unsigned>(i + 1);
        const auto &block = paragraphs[i];
        const auto b = block.bounds;
        const auto body = ordered[i];
        demand(body && GetWindow(GetAncestor(body, GA_ROOT), GW_OWNER) == windows.control &&
                   !(GetWindowLongPtrW(body, GWL_STYLE) & (WS_HSCROLL | WS_VSCROLL)),
               "Native paragraph ownership/scroll contract failed.");
        RECT actual{};
        demand(GetWindowRect(body, &actual) && actual.left == b.x && actual.top == b.y && actual.right == b.right() &&
                   actual.bottom == b.bottom(),
               "Native paragraph bounds do not match its source.");
        held[i] = element(client.get(), body);
        same_name(held[i].get(), block.text);
        com_ptr<IUIAutomationLegacyIAccessiblePattern> legacy;
        winrt::check_hresult(held[i]->GetCurrentPatternAs(UIA_LegacyIAccessiblePatternId,
                                                         __uuidof(IUIAutomationLegacyIAccessiblePattern),
                                                         legacy.put_void()));
        Bstr legacy_name;
        winrt::check_hresult(legacy->get_CurrentName(&legacy_name.value));
        demand(legacy_name.value &&
                   std::wstring_view(legacy_name.value, SysStringLen(legacy_name.value)) == block.text,
               "Native paragraph's legacy accessibility name differs from its literal text.");
        CONTROLTYPEID type{};
        winrt::check_hresult(held[i]->get_CurrentControlType(&type));
        demand(type == UIA_TextControlTypeId, "Native paragraph is not a system Text element.");
        com_ptr<IUnknown> pattern;
        const auto hr = held[i]->GetCurrentPattern(UIA_TextPatternId, pattern.put());
        demand(FAILED(hr) || !pattern, "Native paragraph falsely advertises caret/range navigation.");
        for (const auto line : block.lines)
            line_owner[line] = i;
        mask_bounds += std::uint64_t(b.width) * b.height;
    }
    for (const auto plane : windows.planes)
    {
        const auto index = reinterpret_cast<UINT_PTR>(GetPropW(plane, L"OkuReadBlocks.VisualIndex"));
        demand(index && index <= visual_groups.size() && GetWindow(plane, GW_OWNER) == windows.control,
               "Native paragraph drawing-plane identity is invalid.");
        const auto b = visual_groups[index - 1].bounds;
        RECT actual{};
        demand(GetWindowRect(plane, &actual) && actual.left == b.x && actual.top == b.y && actual.right == b.right() &&
                   actual.bottom == b.bottom(),
               "Native paragraph moved a source line.");
        demand(GetPropW(plane, L"OkuReadLines.Ink") &&
                   reinterpret_cast<UINT_PTR>(GetPropW(plane, L"OkuReadLines.Rasterizations")) == 1,
               "Native paragraph glyph cache is empty or unexpectedly rebuilt.");
        surface_bytes += std::uint64_t(b.width) * b.height * 4;
        raster_us += reinterpret_cast<UINT_PTR>(GetPropW(plane, L"OkuReadLines.PresentUs"));
    }
    unsigned points{}, continued{};
    for (const auto &block : paragraphs)
        continued += block.lines.size() > 1;
    const auto point_check = [&](bool holds) {
        native::diagnostic_stage(12);
        RECT controls{};
        demand(GetWindowRect(windows.control, &controls) != FALSE, "Native paragraph controls unavailable.");
        for (std::size_t i = 0; i < source.lines.size(); ++i)
        {
            native::failure_context.line = static_cast<unsigned>(i + 1);
            unsigned word_index{};
            for (const auto &word : source.lines[i].words)
            {
                native::failure_context.word = ++word_index;
                const auto block = line_owner[i];
                POINT point{word.box.x + word.box.width / 2, word.box.y + word.box.height / 2};
                if (PtInRect(&controls, point))
                {
                    demand(GetAncestor(WindowFromPoint(point), GA_ROOT) == windows.control,
                           "Native paragraph holds an own-control point.");
                    continue;
                }
                if (exercise)
                    prepare_private_point(pid, point, client.get());
                demand((WindowFromPoint(point) == ordered[block]) == holds, "Native paragraph click-through differs from its switch.");
                com_ptr<IUIAutomationElement> hit;
                winrt::check_hresult(client->ElementFromPoint(point, hit.put()));
                BOOL same{};
                winrt::check_hresult(client->CompareElements(hit.get(), held[block].get(), &same));
                demand(same, "Native source point does not discover its full paragraph Text element.");
                same_name(hit.get(), paragraphs[block].text);
                ++points;
            }
        }
    };
    const bool initial = GetPropW(windows.control, L"OkuReadLines.ReadingTargets") != nullptr;
    point_check(initial);
    if (exercise)
    {
        auto control = element(client.get(), GetDlgItem(windows.control, targets_id));
        com_ptr<IUIAutomationTogglePattern> toggle;
        winrt::check_hresult(
            control->GetCurrentPatternAs(UIA_TogglePatternId, __uuidof(IUIAutomationTogglePattern), toggle.put_void()));
        const auto change = [&](bool value) {
            winrt::check_hresult(toggle->Toggle());
            for (unsigned i = 0; i < 100; ++i)
            {
                if ((GetPropW(windows.control, L"OkuReadLines.ReadingTargets") != nullptr) == value)
                    return;
                Sleep(10);
            }
            throw std::runtime_error("Native paragraph input policy did not settle.");
        };
        change(!initial);
        point_check(!initial);
        change(initial);
        point_check(initial);
        bool wrong_refused{};
        try
        {
            same_name(held.front().get(), paragraphs.front().text + L" Wrong text");
        }
        catch (...)
        {
            wrong_refused = true;
        }
        demand(wrong_refused, "Native paragraph comparator accepted a wrong text oracle.");
        RECT frame{}, button{};
        demand(GetWindowRect(windows.control, &frame) && GetWindowRect(GetDlgItem(windows.control, close_id), &button),
               "Native paragraph Close bounds unavailable.");
        const auto &word = source.lines.front().words.front().box;
        const POINT point{word.x + word.width / 2, word.y + word.height / 2};
        SetWindowPos(windows.control, nullptr, frame.left + point.x - (button.left + button.right) / 2,
                     frame.top + point.y - (button.top + button.bottom) / 2, 0, 0,
                     SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        demand(GetAncestor(WindowFromPoint(point), GA_ROOT) == windows.control,
               "Native paragraph covers the moved Close control.");
        auto close_element = element(client.get(), GetDlgItem(windows.control, close_id));
        com_ptr<IUIAutomationElement> moved_hit;
        winrt::check_hresult(client->ElementFromPoint(point, moved_hit.put()));
        BOOL correct{};
        winrt::check_hresult(client->CompareElements(close_element.get(), moved_hit.get(), &correct));
        demand(correct, "Native paragraph steals UIA from the moved Close control.");
        SetWindowPos(windows.control, nullptr, frame.left, frame.top, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        same_name(held[line_owner.front()].get(), paragraphs[line_owner.front()].text);
    }
    for (const auto plane : windows.planes)
        demand(reinterpret_cast<UINT_PTR>(GetPropW(plane, L"OkuReadLines.Rasterizations")) == 1,
               "Native paragraph Toggle rerasterized glyphs.");
    std::printf("{\"event\":\"source_blocks_resources\",\"lines\":%zu,\"paragraphs\":%zu,\"create_us\":%llu,\"gdi_"
                "objects\":%llu,\"user_objects\":%llu,\"semantic_mask_bytes\":0}\n",
                source.lines.size(), paragraphs.size(),
                static_cast<unsigned long long>(
                    reinterpret_cast<UINT_PTR>(GetPropW(windows.control, L"OkuReadLines.CreateUs"))),
                static_cast<unsigned long long>(
                    reinterpret_cast<UINT_PTR>(GetPropW(windows.control, L"OkuReadLines.GdiObjects"))),
                static_cast<unsigned long long>(
                    reinterpret_cast<UINT_PTR>(GetPropW(windows.control, L"OkuReadLines.UserObjects"))));
    std::printf("{\"event\":\"source_lines_contract\",\"passed\":true,\"lines\":%zu,\"words\":%u,\"recognized_words\":%"
                "u,\"uncertain_words\":%u,\"paragraphs\":%zu,\"multiline_paragraphs\":%u,\"word_points\":%u,\"visible_"
                "roots\":%zu,\"drawing_planes\":%zu,\"extra_roots\":0,\"surface_bytes\":%llu,\"semantic_mask_bytes\":%"
                "llu,\"semantic_bounds_pixels\":%llu,\"initial_raster_us\":%llu,\"toggle_rerasterizations\":0,"
                "\"scrolling\":false,\"source_palette_carried\":true,\"contrast_outline\":false,\"text_pattern\":false,"
                "\"text_only\":%s,\"filled_word_background\":%s,\"reading_only_words\":%u,\"projected_words\":%u,"
                "\"speech_verified\":false,\"scanout_verified\":false,\"hwnd\":%llu}\n",
                source.lines.size(), word_count(source), coverage.recognized, coverage.uncertain, paragraphs.size(),
                continued, points, 1 + paragraphs.size() + visual_groups.size(), visual_groups.size(),
                static_cast<unsigned long long>(surface_bytes), static_cast<unsigned long long>(0),
                static_cast<unsigned long long>(mask_bounds), static_cast<unsigned long long>(raster_us),
                text_only ? "true" : "false", text_only ? "false" : "true", reading_only_count(source), projected_count(source),
                static_cast<unsigned long long>(reinterpret_cast<UINT_PTR>(windows.control)));
    return held;
}
SourceLines generated(unsigned count)
{
    MONITORINFO info{sizeof(info)};
    demand(GetMonitorInfoW(MonitorFromPoint({0, 0}, MONITOR_DEFAULTTOPRIMARY), &info) != FALSE,
           "Native batch fixture monitor is unavailable.");
    const auto m = info.rcWork;
    const auto reserved = std::min<LONG>((m.bottom - m.top) / 2, MulDiv(300, GetDpiForSystem(), 96));
    if(count==71) {
        const SourceBox monitor{m.left,m.top,m.right-m.left,m.bottom-m.top};
        const int x=m.left+40,y=m.top+reserved+24;
        SourceWord old{{x,y,100,24},L"Original"};old.origin=0;
        auto nearby=old;nearby.origin=1;nearby.text=L"Nearby";
        auto inset=old;inset.origin=2;inset.text=L"Inset";inset.box.width=200;
        SourceLines source{{{monitor,{old}}}};
        const std::array candidates{*approximate_candidate(nearby,monitor),*approximate_candidate(inset,monitor)};
        const auto completion=complete_approximate_drawing(source,candidates);
        demand(completion.added.size()==2,"Point fixture did not exercise both fallback placements.");
        auto decoded=decode_source_lines(encode_source_lines(source));
        const auto blocks=reading_blocks(decoded);
        demand(blocks.size()==3 && std::all_of(blocks.begin(),blocks.end(),[](const auto& block){return block.lines.size()==1;}),
               "Added fallback text contaminated an existing paragraph.");
        demand(decoded.lines[0].text()==L"Original" && decoded.lines[1].text()==L"Nearby" && decoded.lines[2].text()==L"Inset",
               "Fallback fixture changed complete literal names.");
        return decoded;
    }
    if (count == 1)
    {
        SourceLines source;
        const SourceBox monitor{m.left, m.top, m.right - m.left, m.bottom - m.top};
        for (int y = m.top; y + 8 <= m.bottom; y += 48)
            source.lines.push_back({monitor, {{{m.left, y, m.right - m.left, 8}, L"Crowded"}}});
        source.validate();
        return source;
    }
    if (count == 2)
    {
        const auto unit = (m.right - m.left - 24) / 8;
        demand(unit >= 8 && reserved + 20 < m.bottom - m.top, "Interleaved source fixture does not fit.");
        const SourceBox monitor{m.left, m.top, m.right - m.left, m.bottom - m.top};
        const int x = m.left + 12, y = m.top + reserved;
        SourceLines source;
        source.lines.push_back({monitor, {{{x, y, unit, 18}, L"Outer"}, {{x + 4 * unit, y, unit, 18}, L"line"}}});
        source.lines.push_back({monitor, {{{x + 2 * unit, y, unit, 18}, L"Inside"}}});
        source.validate();
        return source;
    }
    const auto rows = std::max<LONG>(1, (m.bottom - m.top - reserved - 20) / 34);
    const auto columns = (count + rows - 1) / rows;
    const auto cell = (m.right - m.left - 24) / static_cast<LONG>(columns);
    demand(cell >= 32 && m.bottom - m.top >= 300, "Native batch stress fixture cannot fit this display.");
    SourceLines result;
    for (unsigned i = 0; i < count; ++i)
    {
        SourceLine line;
        line.monitor = {m.left, m.top, m.right - m.left, m.bottom - m.top};
        const int x = m.left + 12 + (i / rows) * cell, y = m.top + reserved + (i % rows) * 34,
                  word_width = (cell - 28) / 4;
        const auto terms = std::array<std::wstring, 4>{L"Source", L"line", std::to_wstring(i + 1), L"cafÃ©"};
        for (unsigned j = 0; j < 4; ++j)
            line.words.push_back({{x + static_cast<int>(j) * (word_width + 6), y, word_width, 18}, terms[j]});
        if (count == 66)
        {
            const auto variant = i % 4;
            line.words[0].text = variant == 0 ? L"Ä°stanbul" : variant == 1 ? L"Î‘Î»Ï†Î±" : variant == 2 ? L"æ¼¢å­—" : L"1";
            if (i == 33)
                line.words = {{{x, y, 1, 4}, L"I"}};
        }
        if (count == 67)
        {
            // Generated-only names exercise native mnemonic/Unicode handling.
            // Do not replace the exact UIA oracle with normalized text.
            const std::array<std::wstring, 16> names{
                L"R&D", L"&Open", L"Save&", L"A&&B", L"&&", L"&", L"A\u00a0B", L"A\u2009B",
                L"A\u200bB", L"\"Quoted\"", L"(Play)", L"Caf\u00e9", L"e\u0301", L"\u0130stanbul",
                L"\U0001f680", std::wstring(300, L'W')};
            line.words[0].text = names[i % names.size()];
        }
        if (count == 68 || count == 69)
            for (unsigned j = 0; j < line.words.size(); ++j)
                line.words[j].drawing = static_cast<SourceWord::Drawing>(count == 69 ? 3U : j % 4);
        if (count == 70)
            for (unsigned j = 0; j < line.words.size(); ++j)
            {
                auto &word = line.words[j];
                const auto w = static_cast<float>(word.box.width);
                word.drawing = static_cast<SourceWord::Drawing>(j == 0 ? 0 : j == 1 ? 2 : j == 2 ? 3 : 1);
                word.has_quad = j != 3;
                if (word.has_quad)
                    word.quad = j == 0 ? std::array<float,8>{0,0,w,0,w,18,0,18}
                              : j == 1 ? std::array<float,8>{2,0,w,1,w-2,18,0,16}
                                       : std::array<float,8>{0,0,w,3,w,18,0,15};
            }
        result.lines.push_back(std::move(line));
    }
    result.validate();
    return result;
}
void protocol_check()
{
    SourceLine line{{-1920, -1080, 1920, 1080}, {{{-1800, -900, 70, 20}, L"First"}, {{-1700, -900, 80, 20}, L"cafÃ©"}}};
    SourceLines batch{{line}};
    const auto bytes = encode_source_lines(batch);
    demand(decode_source_lines(bytes).lines.front().text() == line.text(), "Native batch protocol changed Unicode.");
    auto reading_only = batch;
    reading_only.lines.front().words.front().drawing = SourceWord::Drawing::tilted;
    const auto independent = encode_source_lines(reading_only);
    const auto restored = decode_source_lines(independent);
    demand(restored.lines.front().text() == line.text() &&
               restored.lines.front().words.front().drawing == SourceWord::Drawing::tilted &&
               restored.lines.front().words.back().can_draw(),
           "Independent reading protocol lost text or drawing eligibility.");
    unsigned policy_refused{};
    for (unsigned fault = 0; fault < 3; ++fault)
    {
        auto bad = independent;
        if (fault == 0)
            bad.pop_back();
        else if (fault == 1)
            bad.push_back(std::byte{});
        else
        {
            const std::uint32_t invalid = 6;
            std::memcpy(bad.data() + bad.size() - sizeof(invalid), &invalid, sizeof(invalid));
        }
        try { (void)decode_source_lines(bad); }
        catch (const std::exception &) { ++policy_refused; }
    }
    demand(policy_refused == 3, "Native drawing-policy negative controls accepted invalid data.");
    auto warped = batch;
    auto &tilted = warped.lines[0].words[0];
    tilted.drawing = SourceWord::Drawing::tilted;
    tilted.has_quad = true;
    tilted.quad = {0.25F,0.125F,69.75F,3.125F,69.75F,19.75F,0.25F,16.75F};
    const auto projected = encode_source_lines(warped);
    const auto projected_copy = decode_source_lines(projected);
    demand(projected_copy.lines[0].words[0].quad == tilted.quad &&
               projected_copy.lines[0].words[0].can_draw() &&
               projected_copy.lines[0].text() == line.text(),
           "Source projection protocol lost fractional corners or changed readable text.");
    unsigned geometry_refused{};
    const auto line_length = encode_source_line(warped.lines[0]).size();
    const auto metadata = 12 + line_length;
    for (unsigned fault = 0; fault < 6; ++fault)
    {
        auto bad = projected;
        if (fault == 0)
            bad.pop_back();
        else if (fault == 1)
            bad.push_back(std::byte{});
        else
        {
            const std::uint32_t value = fault == 2 ? 4U : fault == 3 ? 2U : fault == 4 ? 0x7fc00000U : 0x47800000U;
            const auto offset = metadata + (fault == 2 ? 12 : fault == 3 ? 16 : 20);
            std::memcpy(bad.data() + offset, &value, sizeof(value));
        }
        try { (void)decode_source_lines(bad); }
        catch (const std::exception &) { ++geometry_refused; }
    }
    demand(geometry_refused == 6, "Native projected-geometry negative controls accepted invalid data.");
    unsigned refused{};
    for (const unsigned fault : {0U, 1U, 2U, 3U})
    {
        auto bad = bytes;
        if (fault == 0)
            bad.pop_back();
        else if (fault == 1)
            bad.push_back(std::byte{});
        else if (fault == 2)
            bad[0] = std::byte{};
        else
            std::fill(bad.begin() + 4, bad.begin() + 8, std::byte{});
        try
        {
            decode_source_lines(bad);
        }
        catch (const std::exception &)
        {
            ++refused;
        }
    }
    auto overlap = batch;
    overlap.lines.push_back(line);
    try
    {
        overlap.validate();
    }
    catch (const std::exception &)
    {
        ++refused;
    }
    demand(refused == 5, "Native batch negative control accepted invalid data.");
    std::printf("{\"event\":\"source_lines_protocol\",\"passed\":true,\"negative_"
                "cases\":5,\"windows_created\":false}\n");
}
void glyph_check()
{
    // Independent source ink comes from untransformed GDI at a different font
    // size. No HWND, screen DC, capture, image file or recognized text is used.
    Bitmap reference({0, 0, 420, 110});
    HFONT source_font = CreateFontW(-48, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0,
                                    ANTIALIASED_QUALITY, DEFAULT_PITCH, L"Segoe UI");
    HFONT replacement_font = CreateFontW(-32, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0,
                                         ANTIALIASED_QUALITY, DEFAULT_PITCH, L"Segoe UI");
    demand(source_font && replacement_font, "Generated glyph fonts failed.");
    try
    {
        std::fill_n(reference.pixels, 420 * 110, 0x00ffffffU);
        const auto old = SelectObject(reference.dc, source_font);
        SetTextColor(reference.dc, RGB(0, 0, 0));
        SetBkMode(reference.dc, TRANSPARENT);
        const std::array<std::wstring, 2> words{L"ace", L"Hyp"};
        SourceLine line{{0, 0, 420, 110}, {}};
        std::array<SourceBox, 2> expected;
        for (unsigned i = 0; i < words.size(); ++i)
        {
            const int start = 16 + static_cast<int>(i) * 200;
            demand(TextOutW(reference.dc, start, 12, words[i].data(), static_cast<int>(words[i].size())) != FALSE,
                   "Generated source text failed.");
            GdiFlush();
            int left = 420, top = 110, right{}, bottom{};
            for (int y = 0; y < 110; ++y)
                for (int x = start; x < start + 185; ++x)
                    if ((reference.pixels[y * 420 + x] & 0xffffffU) < 0xc0c0c0U)
                    {
                        left = std::min(left, x);
                        top = std::min(top, y);
                        right = std::max(right, x + 1);
                        bottom = std::max(bottom, y + 1);
                    }
            demand(right > left && bottom > top, "Independent generated source ink is empty.");
            expected[i] = {left, top, right - left, bottom - top};
            line.words.push_back({expected[i], words[i]});
        }
        SelectObject(reference.dc, old);
        line.validate();
        Surface rendered(line);
        rendered.rasterize(replacement_font);
        const auto bounds = line.bounds();
        std::array<unsigned, 2> heights{};
        unsigned max_edge_error{};
        for (unsigned i = 0; i < words.size(); ++i)
        {
            const auto box = expected[i];
            int left = box.width, top = box.height, right{}, bottom{};
            for (int y = 0; y < box.height; ++y)
                for (int x = 0; x < box.width; ++x)
                    if ((rendered.bitmap.pixels[static_cast<std::size_t>(box.y - bounds.y + y) * bounds.width + box.x -
                                                bounds.x + x] >>
                         24) >= 128)
                    {
                        left = std::min(left, x);
                        top = std::min(top, y);
                        right = std::max(right, x + 1);
                        bottom = std::max(bottom, y + 1);
                    }
            demand(right > left && bottom > top, "Replacement generated ink is empty.");
            heights[i] = bottom - top;
            max_edge_error =
                std::max<unsigned>(max_edge_error, std::max({left, top, box.width - right, box.height - bottom}));
        }
        demand(expected[0].height < expected[1].height && heights[0] < heights[1] && max_edge_error <= 3,
               "Generated source ink fit enlarged short words or moved their edges.");
        auto coloured = line;
        for (auto &word : coloured.words)
        {
            word.has_colors = true;
            word.foreground = 0x163d58;
            word.background = 0xdac7a1;
        }
        Surface clean(coloured, native::Appearance::source_colors);
        clean.rasterize(replacement_font);
        unsigned foreground_pixels{}, background_pixels{}, outside_pixels{};
        for (int y = 0; y < bounds.height; ++y)
            for (int x = 0; x < bounds.width; ++x)
            {
                const auto pixel = clean.bitmap.pixels[static_cast<std::size_t>(y) * bounds.width + x];
                const bool in_word = std::any_of(coloured.words.begin(), coloured.words.end(), [&](const auto &word) {
                    return x + bounds.x >= word.box.x && x + bounds.x < word.box.right() &&
                           y + bounds.y >= word.box.y && y + bounds.y < word.box.bottom();
                });
                if (in_word)
                {
                    demand((pixel >> 24) == 255, "Source background did not cover its original word box.");
                    foreground_pixels += pixel == 0xff163d58U;
                    background_pixels += pixel == 0xffdac7a1U;
                }
                else
                    outside_pixels += pixel != 0;
            }
        demand(foreground_pixels > 4 && background_pixels > 4 && outside_pixels == 0,
               "Native source palette or transparent inter-word gaps changed.");
        std::printf("{\"event\":\"source_palette_fit\",\"passed\":true,\"foreground_pixels\":%u,\"background_pixels\":%"
                    "u,\"outside_word_pixels\":%u,\"opposite_outline\":false,\"generated_only\":true,\"windows_"
                    "created\":false}\n",
                    foreground_pixels, background_pixels, outside_pixels);
        std::printf(
            "{\"event\":\"source_glyph_fit\",\"passed\":true,\"source_heights\":[%d,%d],\"replacement_heights\":[%u,%u]"
            ",\"maximum_inset_pixels\":%u,\"windows_created\":false,\"generated_only\":true}\n",
            expected[0].height, expected[1].height, heights[0], heights[1], max_edge_error);
    }
    catch (...)
    {
        DeleteObject(replacement_font);
        DeleteObject(source_font);
        throw;
    }
    DeleteObject(replacement_font);
    DeleteObject(source_font);
}
int check(unsigned count, CoverageNumbers coverage, unsigned control_scale, bool grouped, bool high_contrast,
          bool read_only, bool text_only)
{
    const auto source = generated(count);
    wchar_t self[32768]{};
    GetModuleFileNameW(nullptr, self, 32768);
    for (unsigned close_case = 0; close_case < (count <= 8 ? 4U : 1U); ++close_case)
    {
        std::wstring command = L"\"" + std::wstring(self) + L"\" --private-fixture --fixture " + std::to_wstring(count);
        command += L" --recognized-words " + std::to_wstring(coverage.recognized) + L" --uncertain-words " +
                   std::to_wstring(coverage.uncertain);
        if (control_scale)
            command += L" --control-scale " + std::to_wstring(control_scale);
        if (grouped)
            command += L" --reading-blocks";
        if (high_contrast)
            command += L" --high-contrast";
        if (text_only)
            command += L" --text-only";
        STARTUPINFOW startup{sizeof(startup)};
        startup.dwFlags = STARTF_USESTDHANDLES;
        startup.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
        startup.hStdOutput = GetStdHandle(STD_OUTPUT_HANDLE);
        startup.hStdError = GetStdHandle(STD_ERROR_HANDLE);
        PROCESS_INFORMATION process{};
        demand(CreateProcessW(self, command.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr,
                              &startup, &process) != FALSE,
               "Native batch fixture child failed.");
        Handle child{process.hProcess};
        CloseHandle(process.hThread);
        try
        {
            auto held = grouped ? inspect_blocks(process.dwProcessId, source, coverage, !read_only, text_only)
                                : inspect(process.dwProcessId, source, coverage, !read_only);
            const auto windows = inventory(process.dwProcessId);
            if (control_scale)
                demand(reinterpret_cast<UINT_PTR>(GetPropW(windows.control, L"OkuReadLines.ControlScalePercent")) ==
                           control_scale,
                       "Private large-text control scale was not applied.");
            if (close_case == 0)
            {
                auto client = automation();
                auto button = element(client.get(), GetDlgItem(windows.control, close_id));
                com_ptr<IUIAutomationInvokePattern> invoke;
                winrt::check_hresult(button->GetCurrentPatternAs(
                    UIA_InvokePatternId, __uuidof(IUIAutomationInvokePattern), invoke.put_void()));
                winrt::check_hresult(invoke->Invoke());
            }
            else if (close_case == 1)
                PostMessageW(grouped ? windows.blocks.front() : windows.lines.front(), WM_CLOSE, 0, 0);
            else if (close_case == 2)
                PostMessageW(windows.control, WM_SYSCOMMAND, SC_CLOSE, 0);
            else
                PostMessageW(GetDlgItem(windows.control, close_id), WM_KEYDOWN, VK_ESCAPE, 0x00010001);
            demand(WaitForSingleObject(child.value, 3000) == WAIT_OBJECT_0, "Native batch Close timed out.");
            DWORD exit{};
            GetExitCodeProcess(child.value, &exit);
            demand(exit == 0, "Native batch Close exited abnormally.");
            for (const auto &item : held)
            {
                Bstr name;
                const auto hr = item->get_CurrentName(&name.value);
                demand(FAILED(hr) || !name.value || !SysStringLen(name.value),
                       "Native batch stale provider still exposes text.");
            }
            const auto after = inventory(process.dwProcessId);
            demand(!after.control && after.lines.empty() && after.planes.empty() && after.blocks.empty() &&
                       !after.extra,
                   "Native batch windows survived Close.");
            std::printf("{\"event\":\"source_lines_close\",\"passed\":true,\"case\":%"
                        "u,\"lines\":%u}\n",
                        close_case, count);
        }
        catch (...)
        {
            TerminateProcess(child.value, 90);
            WaitForSingleObject(child.value, 3000);
            throw;
        }
    }
    return 0;
}
} // namespace
int wmain(int argc, wchar_t **argv)
{
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    try
    {
        bool fixture{}, reserved{}, checking{}, stdin_mode{}, mutate{}, protocol{}, glyphs{}, inventory_only{};
        bool grouped{}, high_contrast{}, read_only{}, text_only{}, refresh_session{},fail_replacement{};
        DWORD pid{};
        unsigned count = 3;
        std::optional<unsigned> recognized;
        unsigned uncertain{};
        unsigned control_scale{};
        for (int i = 1; i < argc; ++i)
        {
            const std::wstring_view flag(argv[i]);
            if (flag == L"--private-check")
                checking = true;
            else if (flag == L"--private-fixture")
                fixture = true;
            else if (flag == L"--desktop-reserved")
                reserved = true;
            else if (flag == L"--source-lines-stdin")
                stdin_mode = true;
            else if(flag==L"--refresh-session")
                refresh_session=true;
            else if(flag==L"--private-fail-replacement")
                fail_replacement=true;
            else if (flag == L"--private-inspect")
                mutate = true;
            else if (flag == L"--protocol-check")
                protocol = true;
            else if (flag == L"--glyph-check")
                glyphs = true;
            else if (flag == L"--reading-blocks")
                grouped = true;
            else if (flag == L"--text-only")
                text_only = true;
            else if (flag == L"--read-only-inspect")
                read_only = true;
            else if (flag == L"--high-contrast")
                high_contrast = true;
            else if ((flag == L"--inspect-pid" || flag == L"--private-inventory-pid") && i + 1 < argc)
            {
                inventory_only = flag == L"--private-inventory-pid";
                pid = std::stoul(argv[++i]);
            }
            else if (flag == L"--fixture" && i + 1 < argc)
                count = std::stoul(argv[++i]);
            else if (flag == L"--control-scale" && i + 1 < argc)
                control_scale = std::stoul(argv[++i]);
            else if ((flag == L"--recognized-words" || flag == L"--uncertain-words") && i + 1 < argc)
            {
                const std::wstring value(argv[++i]);
                demand(!value.empty() &&
                           std::all_of(value.begin(), value.end(), [](wchar_t c) { return c >= L'0' && c <= L'9'; }),
                       "Invalid numeric coverage argument.");
                const auto number = std::stoul(value);
                demand(number <= 65536, "Coverage argument exceeds the snapshot bound.");
                if (flag == L"--recognized-words")
                    recognized = number;
                else
                    uncertain = number;
            }
            else if (flag == L"--overlay" || flag == L"--transparent")
            {
            }
            else if (flag == L"--points" && i + 1 < argc)
                ++i;
            else
                throw std::runtime_error("Unknown native batch argument.");
        }
        if (protocol || glyphs)
        {
            demand(argc == 2, "Protocol check accepts no window modes.");
            if (protocol)
                protocol_check();
            else
                glyph_check();
            return 0;
        }
        demand(static_cast<int>(fixture) + reserved + checking + (pid != 0) == 1 && count > 0 &&
                   count <= maximum_source_lines,
               "Choose one bounded native batch mode.");
        if ((fixture || checking || mutate || inventory_only) && !okuread::prototype::on_isolated_test_desktop())
            return 77;
        demand(!control_scale || ((fixture || checking) && (control_scale == 100 || control_scale == 225)),
               "Control scaling override is only for generated private fixtures.");
        demand(!high_contrast || ((fixture || checking) && grouped),
               "High-contrast override is only for private paragraph fixtures.");
        demand(!read_only || checking, "Read-only fixture comparison is only for private checks.");
        demand(!text_only || grouped, "Text-only appearance requires the native paragraph path.");
        demand(!refresh_session || (stdin_mode && grouped && (fixture || reserved)),
               "Native refresh sessions require a live grouped window.");
        demand(!fail_replacement || (refresh_session && fixture),"Publication injection requires a private refresh fixture.");
        if (inventory_only)
        {
            own_executable(pid);
            const auto windows = inventory(pid);
            demand(windows.control && !windows.extra, "Native batch inventory is invalid.");
            std::printf("{\"event\":\"source_lines_inventory\",\"passed\":true,"
                        "\"hwnd\":%llu}\n",
                        static_cast<unsigned long long>(reinterpret_cast<UINT_PTR>(windows.control)));
            return 0;
        }
        native::diagnostic_stage(2);
        std::optional<RefreshUpdate> initial;
        if(refresh_session) {
            initial=read_refresh(GetStdHandle(STD_INPUT_HANDLE));
            demand(initial->header.kind==1 && initial->header.session==1 && initial->header.request==1 &&
                   !initial->source.lines.empty(),"Invalid initial native refresh snapshot.");
            recognized=initial->recognized;uncertain=initial->uncertain;
        }
        const auto source = initial?std::move(initial->source):stdin_mode ? input() : generated(count);
        demand(grouped || !reading_only_count(source),
               "Independent reading targets require the paragraph path.");
        const auto shown = word_count(source);
        const CoverageNumbers coverage{recognized.value_or(shown), uncertain};
        demand(coverage.recognized >= shown && coverage.uncertain <= coverage.recognized - shown,
               "Numeric coverage contradicts the source words.");
        if (checking || pid)
        {
            winrt::init_apartment(winrt::apartment_type::multi_threaded);
            if (checking)
                return check(count, coverage, control_scale, grouped, high_contrast, read_only, text_only);
            return (grouped ? inspect_blocks(pid, source, coverage, mutate, text_only) : inspect(pid, source, coverage, mutate))
                           .empty()
                       ? 1
                       : 0;
        }
        winrt::check_hresult(OleInitialize(nullptr));
        int result{};
        {
            Application app(source, coverage, control_scale, grouped, high_contrast, text_only,refresh_session,fail_replacement);
            result = app.run(reserved);
        }
        OleUninitialize();
        return result;
    }
    catch (const winrt::hresult_error &error)
    {
        native::report_failure(static_cast<unsigned>(error.code()));
        return 1;
    }
    catch (const std::exception &)
    {
        native::report_failure();
        return 1;
    }
}
