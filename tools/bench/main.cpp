#include <okuread/display/geometry.hpp>
#include <iostream>
#include <string_view>

int main(int argc, char** argv) {
    if (argc != 2 || std::string_view(argv[1]) != "--geometry") {
        std::cout << "OkuRead bench: --geometry runs headless layout accounting.\n"
            "OCR service/quality and game acceptance are not qualified.\n";
        return argc == 1 ? 0 : 2;
    }
    for (const auto size : {okuread::Size{1024,768},{1600,1200},{1920,1080},{1920,1200},
        {1080,1920},{2560,1080},{2560,1440},{3840,1080},{3440,1440},{5760,1080},
        {5120,1440},{3840,2160},{7680,2160},{2160,7680},{15360,2160},{1,1},{33,17}}) {
        const auto tiles = okuread::tile_screen(size);
        std::uint64_t processed = 0;
        for (const auto& tile : tiles) processed += static_cast<std::uint64_t>(tile.scaled.width) * tile.scaled.height;
        std::cout << "{\"kind\":\"geometry_arithmetic\",\"width\":" << size.width << ",\"height\":" << size.height
            << ",\"tiles\":" << tiles.size() << ",\"tile_width\":" << tiles.front().scaled.width
            << ",\"tile_height\":" << tiles.front().scaled.height << ",\"processed_pixels\":" << processed
            << ",\"runtime_performance_measurement\":false}\n";
    }
}
