#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace okuread {
struct Point { int x{}, y{}; bool operator==(const Point&) const = default; };
struct Size { int width{}, height{}; bool operator==(const Size&) const = default; };
struct Rect {
    int x{}, y{}, width{}, height{};
    bool operator==(const Rect&) const = default;
    [[nodiscard]] bool valid() const noexcept;
    [[nodiscard]] bool intersects(const Rect& other) const noexcept;
    [[nodiscard]] bool contains(Point point) const noexcept;
};
enum class Rotation { identity, clockwise90, clockwise180, clockwise270 };
struct AxisTile { int origin{}, padded{}, valid{}; };
struct Tile { Rect scaled; Rect valid; unsigned scale{1}; };
// Uniform tiles of at most 960 pixels, or at least `least` of them.
[[nodiscard]] std::vector<AxisTile> tile_axis(int length, int least = 1);
[[nodiscard]] std::vector<Tile> tile_screen(Size size, unsigned scale = 1);
[[nodiscard]] Point source_point(Point upright, Size source, Rotation rotation);
[[nodiscard]] Size upright_size(Size source, Rotation rotation) noexcept;
[[nodiscard]] Rect clamp_panel(Rect panel, const Rect& work_area);
struct Display {
    std::uint64_t adapter{}, target{}, source{}, epoch{1};
    std::string stable_id, friendly_name;
    Rect desktop;
    unsigned dpi{96}, refresh_numerator{60}, refresh_denominator{1};
    Rotation rotation{Rotation::identity};
    bool hdr{}, supported{};
    unsigned sdr_white_level{1000};
    bool operator==(const Display&) const = default;
};
// Clone paths share an adapter/source; distinct adjacent displays remain distinct.
[[nodiscard]] std::vector<Display> deduplicate_clones(std::vector<Display> paths);
}
