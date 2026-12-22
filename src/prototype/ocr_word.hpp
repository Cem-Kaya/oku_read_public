#pragma once
// CUDA-free OCR word, ink-fit qualification, and result summary types shared
// by portable OCR policy headers, workers, and window-free CPU tests.
#include "reading_confidence.hpp"
#include <okuread/prototype/ocr_types.hpp>
#include <okuread/prototype/ink_cover.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace okuread::prototype {
struct Word {
    std::string text;
    std::array<float,8> quad{};
    std::array<float,8> search_quad{};
    gpu::Colors colors;
    float confidence{};
    float curve_error{};
    unsigned line{};
    bool needs_verification{};
    bool tracked_letters{};
    bool from_curve{},geometry_valid{true},ink_fitted{},reading_fallback{};
    // Original unwarped recognition authority, before an overlapping optional
    // ribbon hypothesis vetoes visual geometry. Never serialized as text.
    bool independently_qualified_rectangle{};
    // Reading-order key: the recognition quad's first edge before any ink fit,
    // so drawing refinements cannot reorder the worker's line order. (The
    // native export still orders a line's drawn boxes by x, as in 0.2.18.)
    std::array<float,4> order_edge{};
    // Final OrientedFitReason (diagnostics only; 255 when no fit ran).
    std::uint8_t fit_reason{255};
    bool seeded_core{}; // Signals measured core bands when a qualified layout is exported.
    // GPU-measured stroke weight tier (0=Regular, 1=Semibold, 2=Bold, 3=Black).
    std::uint8_t weight_tier{};
    LetterBands letters;
    // Decision 0026: paper spread around the exported box (paper_cover.hpp); 255 unknown.
    std::uint8_t paper_spread{255};
    // Round 8, decision 0026 amended: the seeded ink mask of the exported box and
    // the background around it, for the opt-in cover. Null when not measured.
    SharedInkCover ink_cover;
};
// A failed ribbon does not invalidate an independently detected rectangle.
// Give that retry drawing authority only after a complete source-pixel ink fit;
// never reuse the rejected ribbon, a partial fit or an out-of-image mapping.
inline bool qualified_unwarped_ink(const Word& word,const gpu::OrientedFit& fit,int width,int height) noexcept {
    if(word.from_curve || !verified_reading(word.confidence,word.needs_verification) ||
       !word.ink_fitted || word.colors.valid!=1 || fit.fitted!=1 || fit.propagationComplete!=1 || fit.reason!=gpu::OrientedFitReason::Fitted ||
       width<1 || height<1 || !std::isfinite(fit.u0) || !std::isfinite(fit.u1) || !std::isfinite(fit.v0) || !std::isfinite(fit.v1) ||
       fit.u0<0 || fit.v0<0 || fit.u1<=fit.u0 || fit.v1<=fit.v0)return false;
    for(unsigned k=0;k<4;++k) {
        const auto x=word.quad[2*k],y=word.quad[2*k+1];
        if(!std::isfinite(x) || !std::isfinite(y) || x<0 || y<0 || x>width || y>height)return false;
        const unsigned a=(k+1)%4,b=(k+2)%4;
        const double cross=(word.quad[2*a]-double(x))*(word.quad[2*b+1]-double(y))-
                           (word.quad[2*a+1]-double(y))*(word.quad[2*b]-double(x));
        if(!std::isfinite(cross) || cross<=1e-6)return false;
    }
    return true;
}
inline bool qualified_flat_fallback(const Word& word,const gpu::OrientedFit& fit,int width,int height) noexcept {
    return word.reading_fallback && qualified_unwarped_ink(word,fit,width,height);
}
// Map a local ink fit through a search quad (bilinear, as the host does).
inline std::array<double,8> fitted_quad(const std::array<float,8>& q,const gpu::OrientedFit& fit) noexcept {
    const auto w=std::hypot(q[2]-double(q[0]),q[3]-double(q[1])),h=std::hypot(q[6]-double(q[0]),q[7]-double(q[1]));
    std::array<double,8> out{};
    if(!(w>0 && h>0))return out;
    for(int k=0;k<4;++k) {
        const double u=std::clamp(k==0||k==3?fit.u0:fit.u1,0.0,w)/w,v=std::clamp(k<2?fit.v0:fit.v1,0.0,h)/h;
        out[k*2]=q[0]*(1-u)*(1-v)+q[2]*u*(1-v)+q[4]*u*v+q[6]*(1-u)*v;
        out[k*2+1]=q[1]*(1-u)*(1-v)+q[3]*u*(1-v)+q[5]*u*v+q[7]*(1-u)*v;
    }
    return out;
}
// Detector line angles carry a small wobble, so straight text can receive a
// slightly tilted frame; its fitted rectangle and axis-aligned box then grow
// by about w*sin(angle) and reach the next line. A near-flat tilted fit is a
// candidate for one upright refit of the same search size.
inline bool upright_refit_candidate(const std::array<double,8>& tilted) noexcept {
    const double dx=std::hypot(tilted[2]-tilted[0],tilted[3]-tilted[1]);
    const double rise=std::max(std::abs(tilted[3]-tilted[1]),std::abs(tilted[5]-tilted[7]));
    return dx>0 && rise>1.0 && rise<=.10*dx;
}
// Keep the upright fit only when its own ink says the text is upright: a
// complete fit of about the same width, centred in place, and SHORTER than
// the tilted fit's height (straight ink in a tilted frame is taller than in
// an upright one; genuinely rotated ink is the reverse).
// The upright fit may not touch its search's top or bottom row (clipped ink
// is also shorter) and may shrink by no more than the tilted rise plus two
// pixels, so a dropped dot or accent cannot pass as an upright reading.
inline bool prefer_upright_fit(const gpu::OrientedFit& tilted,const std::array<double,8>& tilted_quad,
                               const gpu::OrientedFit& upright,const std::array<double,8>& upright_quad,double upright_height) noexcept {
    if(!upright.fitted || !upright.propagationComplete || upright.reason!=gpu::OrientedFitReason::Fitted)return false;
    const double tw=tilted.u1-tilted.u0,th=tilted.v1-tilted.v0,uw=upright.u1-upright.u0,uh=upright.v1-upright.v0;
    if(!(tw>0 && th>0 && uw>0 && uh>0) || uw<.9*tw || uw>1.1*tw || uh>th-.5)return false;
    if(upright.v0<1 || upright.v1>upright_height-1)return false;
    const double rise=std::max(std::abs(tilted_quad[3]-tilted_quad[1]),std::abs(tilted_quad[5]-tilted_quad[7]));
    if(uh<std::max(.75*th,th-rise-2.0))return false;
    const auto centre=[](const std::array<double,8>& q,int c){return (q[c]+q[c+2]+q[c+4]+q[c+6])*.25;};
    const double drift=std::max(2.0,.15*th);
    return std::abs(centre(tilted_quad,0)-centre(upright_quad,0))<=drift && std::abs(centre(tilted_quad,1)-centre(upright_quad,1))<=drift;
}
struct OcrResult {
    std::vector<Word> words;
    bool complete{true},cancelled{};
    unsigned detector_calls{},recognizer_calls{},eligible_components{},low_confidence{};
    unsigned detector_threshold_pixels{};
    unsigned curved_words{},geometry_refusals{},ink_fitted{};
    unsigned flat_fallback_regions{},flat_fallback_crops{};
    unsigned ink_gpu_fitted{};std::array<unsigned,gpu::oriented_fit_reason_count> ink_fit_reasons{}; unsigned row_colour_votes{}; // Council round 8: outlined words recoloured by their row.
    float detector_maximum{};
    double elapsed_ms{};
    std::size_t context_tensor_bytes{};
};
static_assert(std::tuple_size_v<decltype(OcrResult::ink_fit_reasons)> ==
              static_cast<std::size_t>(gpu::OrientedFitReason::Fitted) + 1);
}
