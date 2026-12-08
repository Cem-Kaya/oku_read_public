#include "control_placement.hpp"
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
            corner.lines.push_back({work, {{{work.x, work.y, 100, 18}, L"Occupied"}}});
            position = place_source_controls(corner, work, width, height, 8);
            check(covered_source_words(corner, position) == 0);
            SourceLines crowded;
            for (int y = work.y; y < work.bottom(); y += 40)
                crowded.lines.push_back(
                    {work,
                     {{{work.x, y, work.width, std::min(8, static_cast<int>(work.bottom() - y))}, L"Generated"}}});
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
