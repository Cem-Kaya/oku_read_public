#pragma once
#include <cmath>
#include <cstdint>
#ifdef __CUDACC__
#define OKUREAD_COLOR_HD __host__ __device__
#else
#define OKUREAD_COLOR_HD
#endif

namespace okuread::color {
inline constexpr unsigned recipe_version = 1;
enum class Alpha : unsigned { opaque, straight, premultiplied_linear };
struct Bgra { std::uint8_t b{},g{},r{},a{255}; bool operator==(const Bgra&) const = default; };
struct Linear { float r{},g{},b{},a{1}; };
struct Recipe {
    float white_nits{80};
    Alpha alpha{Alpha::opaque};
    Linear background{0,0,0,1};
};
OKUREAD_COLOR_HD inline float finite_nonnegative(float value) {
    return value >= 0.0F && value <= 3.402823466e+38F ? value : 0.0F;
}
OKUREAD_COLOR_HD inline float clamp01(float value) {
    return value > 1 ? 1 : finite_nonnegative(value);
}
OKUREAD_COLOR_HD inline float linear_from_srgb(float value) {
    value = clamp01(value);
    return value <= 0.04045F ? value / 12.92F : powf((value + 0.055F) / 1.055F,2.4F);
}
OKUREAD_COLOR_HD inline std::uint8_t srgb_from_linear(float value) {
    value = clamp01(value);
    const float encoded = value <= 0.0031308F ? value * 12.92F : 1.055F * powf(value,1.0F / 2.4F) - 0.055F;
    return static_cast<std::uint8_t>(floorf(encoded * 255.0F + 0.5F));
}
OKUREAD_COLOR_HD inline Bgra canonical_scrgb(Linear pixel, const Recipe& recipe) {
    const float a = recipe.alpha == Alpha::opaque ? 1 : clamp01(pixel.a);
    const float weight = recipe.alpha == Alpha::premultiplied_linear ? 1 : a;
    // Invalid white level must be rejected before dispatch, never inferred.
    if (!(recipe.white_nits > 0) || recipe.white_nits > 10000) return {};
    const float scale = 80.0F / recipe.white_nits;
    const float r = finite_nonnegative(pixel.r) * weight + finite_nonnegative(recipe.background.r) * (1-a);
    const float g = finite_nonnegative(pixel.g) * weight + finite_nonnegative(recipe.background.g) * (1-a);
    const float b = finite_nonnegative(pixel.b) * weight + finite_nonnegative(recipe.background.b) * (1-a);
    return {srgb_from_linear(b*scale),srgb_from_linear(g*scale),srgb_from_linear(r*scale),255};
}
OKUREAD_COLOR_HD inline Bgra canonical_bgra8(Bgra pixel, const Recipe& recipe) {
    if (recipe.alpha == Alpha::opaque || pixel.a == 255) { pixel.a = 255; return pixel; }
    // This BGRA8 recipe declares straight sRGB alpha and linear compositing.
    Recipe sdr = recipe; sdr.white_nits = 80; sdr.alpha = Alpha::straight;
    return canonical_scrgb({linear_from_srgb(pixel.r/255.0F),linear_from_srgb(pixel.g/255.0F),
        linear_from_srgb(pixel.b/255.0F),pixel.a/255.0F},sdr);
}
OKUREAD_COLOR_HD inline float sdr_white_nits(unsigned displayconfig_level) {
    return 80.0F * static_cast<float>(displayconfig_level) / 1000.0F;
}
OKUREAD_COLOR_HD inline Linear overlay_scrgb(Bgra srgb, float white_nits) {
    const float scale = white_nits / 80.0F;
    return {linear_from_srgb(srgb.r/255.0F)*scale,linear_from_srgb(srgb.g/255.0F)*scale,
        linear_from_srgb(srgb.b/255.0F)*scale,srgb.a/255.0F};
}
}
#undef OKUREAD_COLOR_HD
