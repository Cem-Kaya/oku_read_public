#pragma once
#include <okuread/analysis/color.hpp>
#ifdef __CUDACC__
#define OKUREAD_MARKER_HD __host__ __device__
#else
#define OKUREAD_MARKER_HD
#endif

// Generated test content only; these are not screen pixels or OCR text.
OKUREAD_MARKER_HD inline okuread::color::Bgra marker_pixel(unsigned x, unsigned y, unsigned generation) {
    const auto checker = ((x/3U) ^ (y/5U)) & 1U;
    return {static_cast<std::uint8_t>((x/17U + generation*31U + checker*67U) & 255U),
        static_cast<std::uint8_t>((y/19U + generation*47U + checker*43U) & 255U),
        static_cast<std::uint8_t>((x/23U + y/29U + generation*59U + checker*89U) & 255U),255};
}
// The one native Close control occupies this height-derived central region.
// Omitted validation pixels are reported, never counted as matching pixels.
OKUREAD_MARKER_HD inline bool marker_control_pixel(int x, int y, int width, int height) {
    int controlHeight = height/16; if(controlHeight < 1)controlHeight=1;
    int controlWidth = controlHeight*6; if(controlWidth>width)controlWidth=width;
    return x >= (width-controlWidth)/2 && x < (width+controlWidth)/2 &&
        y >= (height-controlHeight)/2 && y < (height+controlHeight)/2;
}
#undef OKUREAD_MARKER_HD
