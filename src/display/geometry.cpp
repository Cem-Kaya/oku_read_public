#include <okuread/display/geometry.hpp>
#include <algorithm>
#include <climits>
#include <limits>
#include <stdexcept>
#include <tuple>

namespace okuread {
bool Rect::valid() const noexcept { return width > 0 && height > 0; }
bool Rect::intersects(const Rect& other) const noexcept {
    return valid() && other.valid() && static_cast<std::int64_t>(x) + width > other.x &&
        static_cast<std::int64_t>(other.x) + other.width > x &&
        static_cast<std::int64_t>(y) + height > other.y && static_cast<std::int64_t>(other.y) + other.height > y;
}
bool Rect::contains(Point p) const noexcept {
    return valid() && p.x >= x && p.y >= y && static_cast<std::int64_t>(p.x) < static_cast<std::int64_t>(x) + width &&
        static_cast<std::int64_t>(p.y) < static_cast<std::int64_t>(y) + height;
}
std::vector<AxisTile> tile_axis(int length, int least) {
    if (length <= 0) throw std::invalid_argument("Tile axis must be positive.");
    const auto l = static_cast<std::int64_t>(length);
    const auto n = std::max<std::int64_t>({1, least, (l - 48 + 911) / 912});
    const auto needed = (l + (n - 1) * 48 + n - 1) / n;
    const auto side = ((needed + 31) / 32) * 32;
    if (side < 32 || side > 960) throw std::logic_error("Tile profile exceeded.");
    std::vector<AxisTile> result;
    result.reserve(static_cast<size_t>(n));
    for (std::int64_t i = 0; i < n; ++i) {
        const auto origin = n == 1 ? 0 : (2 * i * (l - side) + n - 1) / (2 * (n - 1));
        result.push_back({static_cast<int>(origin), static_cast<int>(side), static_cast<int>(std::min(side, l - origin))});
    }
    return result;
}
std::vector<Tile> tile_screen(Size size, unsigned scale) {
    if ((scale != 1 && scale != 2) || size.width <= 0 || size.height <= 0 ||
        size.width > std::numeric_limits<int>::max() / static_cast<int>(scale) ||
        size.height > std::numeric_limits<int>::max() / static_cast<int>(scale))
        throw std::invalid_argument("Invalid screen size or detection scale.");
    const auto xs = tile_axis(size.width * static_cast<int>(scale));
    const auto ys = tile_axis(size.height * static_cast<int>(scale));
    if (xs.size() > 1000000 / ys.size()) throw std::length_error("Tile descriptor limit exceeded; coverage unavailable.");
    std::vector<Tile> result;
    result.reserve(xs.size() * ys.size());
    for (const auto& y : ys) for (const auto& x : xs)
        result.push_back({{x.origin, y.origin, x.padded, y.padded}, {x.origin, y.origin, x.valid, y.valid}, scale});
    return result;
}
Size upright_size(Size size, Rotation rotation) noexcept {
    return rotation == Rotation::clockwise90 || rotation == Rotation::clockwise270 ? Size{size.height,size.width} : size;
}
Point source_point(Point p, Size source, Rotation rotation) {
    const auto upright = upright_size(source, rotation);
    if (!Rect{0,0,upright.width,upright.height}.contains(p)) throw std::out_of_range("Pixel outside surface.");
    switch (rotation) {
    case Rotation::identity: return p;
    case Rotation::clockwise90: return {p.y, source.height - 1 - p.x};
    case Rotation::clockwise180: return {source.width - 1 - p.x, source.height - 1 - p.y};
    case Rotation::clockwise270: return {source.width - 1 - p.y, p.x};
    }
    throw std::invalid_argument("Unknown rotation.");
}
Rect clamp_panel(Rect panel, const Rect& work) {
    if (!panel.valid() || !work.valid()) throw std::invalid_argument("Invalid panel/work area.");
    panel.width = std::min(panel.width, work.width); panel.height = std::min(panel.height, work.height);
    const auto right = static_cast<std::int64_t>(work.x) + work.width - panel.width;
    const auto bottom = static_cast<std::int64_t>(work.y) + work.height - panel.height;
    if (right > INT_MAX || bottom > INT_MAX) throw std::out_of_range("Desktop coordinate overflow.");
    panel.x = std::clamp(panel.x, work.x, static_cast<int>(right));
    panel.y = std::clamp(panel.y, work.y, static_cast<int>(bottom));
    return panel;
}
std::vector<Display> deduplicate_clones(std::vector<Display> paths) {
    std::sort(paths.begin(), paths.end(), [](const auto& a, const auto& b) {
        return std::tie(a.adapter,a.source,a.target) < std::tie(b.adapter,b.source,b.target);
    });
    paths.erase(std::unique(paths.begin(), paths.end(), [](const auto& a, const auto& b) {
        return a.adapter == b.adapter && a.source == b.source && a.desktop == b.desktop;
    }), paths.end());
    return paths;
}
}
