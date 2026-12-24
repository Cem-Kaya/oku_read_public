#include "control_placement.hpp"
#include "toolbar_layout.hpp"
#include "update_policy.hpp"
#include <cstdio>

using namespace okuread::reading_fixture;
int main()
{
    unsigned checks{};
    const auto check = [&](bool condition) {
        ++checks;
        if (!condition)
            throw std::runtime_error("Native control placement contract failed.");
    };
    try
    {
        for (const auto work : {SourceBox{0, 0, 640, 480}, SourceBox{-4000, -200, 3440, 1440},
                                SourceBox{2600, -1800, 1080, 1920}, SourceBox{-9000, 900, 8192, 1080}})
        {
            const int width = 240, height = 150;
            SourceLines empty;
            auto position = place_source_controls(empty, work, width, height, 8);
            check(position.x == work.x && position.y == work.y);
            SourceLines corner;
            corner.lines.push_back({work, {{{work.x, work.y, 100, 18}, OKUREAD_TEXT("Occupied")}}});
            position = place_source_controls(corner, work, width, height, 8);
            check(covered_source_words(corner, position) == 0);
            SourceLines crowded;
            for (int y = work.y; y < work.bottom(); y += 40)
                crowded.lines.push_back(
                    {work,
                     {{{work.x, y, work.width, std::min(8, static_cast<int>(work.bottom() - y))}, OKUREAD_TEXT("Generated")}}});
            position = place_source_controls(crowded, work, width, height, 8);
            check(covered_source_words(crowded, position) > 0);
            check(position.x >= work.x && position.y >= work.y && position.right() <= work.right() &&
                  position.bottom() <= work.bottom());
            check(crowded.lines.size() == static_cast<std::size_t>((work.height + 39) / 40));
        }
        unsigned refused{};
        for (const auto extent : {SourceBox{0, 0, 641, 100}, SourceBox{0, 0, 10, 481}, SourceBox{0, 0, 0, 10}})
            try
            {
                (void)place_source_controls({}, {0, 0, 640, 480}, extent.width, extent.height, 8);
            }
            catch (const std::exception &)
            {
                ++refused;
            }
        check(refused == 3);
        // Exercise both sides of the header wrap threshold, including a
        // large brand and a status that wraps below the three buttons.
        using namespace okuread::native_ui;
        StripInput strip;
        strip.report = true;
        strip.padding = 10;
        strip.gap = 4;
        strip.close_floor = 28;
        strip.close_size = 52;
        strip.brand_width = 192;
        strip.brand_height = 44;
        strip.status_width = 200;
        strip.status_row_height = 40;
        strip.status_height = [](int width) { return ((730 + width - 1) / width) * 40; };
        strip.tiles.widths = {155, 168, 173, 241, 158, 63};
        strip.tiles.height = [](std::size_t, int) { return 58; };
        using namespace okuread::native_ui::updates;
        const Version current{0, 2, 9};
        const std::string url = "https://github.com/Cem-Kaya/oku_read_public/releases/download/v";
        const std::string x64 = url + "0.2.10/OkuRead-0.2.10-x64.msi";
        const std::string arm = url + "1.0.0/OkuRead-1.0.0-arm64.msi";
        check(offer("OkuRead\r\n  URL: " + x64 + "\r\n", current, "x64") == Version{0, 2, 10});
        check(offer(arm, current, "arm64") == Version{1, 0, 0});
        check(!offer(x64, current, "arm64") && !offer(arm, current, "x64"));
        for (const auto bad : {"", "0.2.9", "0.2.8", "0.2.010", "0.2.10-beta", "0.2.10.0", "0.2", "0.2.65536",
                               "0.2.10 --force", "0.2.-1", "99999999999.1.0"})
            check(!offer(url + bad + "/OkuRead-" + bad + "-x64.msi", current, "x64"));
        check(!offer("No applicable installer found", current));
        check(!offer(x64 + "\n" + arm, current, "x64"));
        check(!offer(url + "0.3.0/OkuRead-0.2.10-x64.msi", current, "x64"));
        check(!offer(x64 + ".exe", current, "x64"));
        check(upgrade({1, 0, 42}) == L"upgrade --id OkuFlow.OkuRead --exact --source winget --disable-interactivity"
                                       L" --scope user --architecture " + std::wstring(architecture.begin(), architecture.end()) +
                                       L" --silent --version 1.0.42");
        for (const bool updating : {false, true})
        for (int width = 240; width <= 1080; ++width)
        {
            strip.update = updating;
            strip.available_width = width;
            const auto layout = strip_layout(strip);
            const LayoutRect bounds{0, 0, width, layout.height};
            check(layout.brand.width == strip.brand_width && layout.report.width >= strip.close_floor);
            check(layout.report.right() + strip.gap == layout.minimize.x);
            check(layout.minimize.right() + strip.gap == layout.commands[2].x);
            const LayoutRect items[]{layout.brand, layout.report, layout.minimize, layout.status, layout.pause,
                                     layout.commands[0], layout.commands[1], layout.commands[2],
                                     layout.switches[0], layout.switches[1], layout.switches[2]};
            for (std::size_t i = 0; i < std::size(items); ++i)
            {
                check(bounds.contains(items[i]));
                if (updating)
                {
                    check(bounds.contains(layout.update) && layout.update.width >= strip.close_floor);
                    check(layout.update.right() + strip.gap == layout.report.x && !layout.update.overlaps(items[i]));
                }
                else
                    check(layout.update.width == 0);
                for (std::size_t j = 0; j < i; ++j)
                    check(!items[i].overlaps(items[j]));
            }
        }
        std::printf(
            "{\"event\":\"native_control_placement\",\"passed\":true,\"checks\":%u,\"windows_created\":false}\n",
            checks);
        return 0;
    }
    catch (...)
    {
        return 1;
    }
}
