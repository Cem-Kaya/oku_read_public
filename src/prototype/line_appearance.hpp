#pragma once
#include "pipeline.hpp"
#include <span>
#include <unordered_map>

namespace okuread::prototype {
struct LinePaletteWindow {
    std::size_t index{};
    gpu::Quad quad;
    gpu::Colors reference;
    double top{},bottom{},ox{},oy{},nx{},ny{};
};
inline bool similar_source_color(const int* a,const int* b,int tolerance=24) noexcept {
    for(unsigned c=0;c<3;++c)if(std::abs(a[c]-b[c])>tolerance)return false;
    return true;
}
inline int source_luma(const int* rgb) noexcept {return (77*rgb[0]+150*rgb[1]+29*rgb[2])/256;}
inline std::array<double,2> source_fit_band(const Word& word,const gpu::OrientedFit& fit,
                                         const LinePaletteWindow& reference) noexcept {
    const auto& q=word.search_quad;
    const auto w=std::hypot(q[2]-double(q[0]),q[3]-double(q[1])),h=std::hypot(q[6]-double(q[0]),q[7]-double(q[1]));
    if(!(w>0 && h>0))return {};
    std::array<double,2> band{1e30,-1e30};
    for(unsigned k=0;k<4;++k) {
        const auto u=(k==0||k==3?fit.u0:fit.u1)/w,v=(k<2?fit.v0:fit.v1)/h;
        const auto x=q[0]*(1-u)*(1-v)+q[2]*u*(1-v)+q[4]*u*v+q[6]*(1-u)*v;
        const auto y=q[1]*(1-u)*(1-v)+q[3]*u*(1-v)+q[5]*u*v+q[7]*(1-u)*v;
        const auto row=(x-reference.ox)*reference.nx+(y-reference.oy)*reference.ny;
        band[0]=std::min(band[0],row);band[1]=std::max(band[1],row);
    }
    return band;
}
// Only propose an independent colour measurement. A neighbouring colour is
// never painted into this word. The GPU must find the same palette in this
// word's own source pixels and completely refit its own glyphs before adoption.
inline std::vector<LinePaletteWindow> line_palette_windows(std::span<const Word> words,
        std::span<const gpu::Colors> colors,std::span<const gpu::OrientedFit> fits) {
    if(words.size()!=colors.size() || words.size()!=fits.size())throw std::invalid_argument("Mismatched source appearance metadata.");
    std::unordered_map<unsigned,std::vector<std::size_t>> groups;
    const auto eligible=[](const Word& w) {
        return !w.from_curve && !w.reading_fallback && !w.needs_verification && std::isfinite(w.confidence) && w.confidence>=.8F;
    };
    for(std::size_t i=0;i<words.size();++i)if(eligible(words[i]) && colors[i].valid==1)groups[words[i].line].push_back(i);
    std::vector<LinePaletteWindow> result;
    for(const auto& [line,indices]:groups) {
        (void)line;if(indices.size()<3)continue;
        struct Cluster {std::size_t first{};std::vector<std::size_t> members;};
        std::vector<Cluster> clusters;std::size_t donors{};
        for(const auto i:indices) {
            const auto& f=fits[i];const auto& c=colors[i];
            if(!f.fitted || !f.propagationComplete || f.reason!=gpu::OrientedFitReason::Fitted ||
               !std::isfinite(f.u0) || !std::isfinite(f.u1) || !std::isfinite(f.v0) || !std::isfinite(f.v1) || f.v1<=f.v0 || std::abs(source_luma(c.foreground)-source_luma(c.background))<24)continue;
            ++donors;auto found=std::find_if(clusters.begin(),clusters.end(),[&](const Cluster& cluster) {
                return similar_source_color(c.foreground,colors[cluster.first].foreground) && similar_source_color(c.background,colors[cluster.first].background,32);
            });
            // Bounded even for a hostile line containing thousands of palettes.
            if(found!=clusters.end())found->members.push_back(i);
            else if(clusters.size()<16)clusters.push_back({i,{i}});
        }
        if(clusters.empty())continue;
        const auto& best=*std::max_element(clusters.begin(),clusters.end(),[](const Cluster& a,const Cluster& b){return a.members.size()<b.members.size();});
        if(best.members.size()<2 || best.members.size()*5<donors*3)continue;
        LinePaletteWindow reference;reference.reference=colors[best.first];
        const auto& axis=words[best.first].search_quad;
        const auto width=std::hypot(axis[2]-double(axis[0]),axis[3]-double(axis[1]));if(!(width>=1 && std::isfinite(width)))continue;
        reference.ox=axis[0];reference.oy=axis[1];reference.nx=-(axis[3]-double(axis[1]))/width;reference.ny=(axis[2]-double(axis[0]))/width;
        std::vector<double> tops,bottoms;
        for(const auto i:best.members){const auto band=source_fit_band(words[i],fits[i],reference);tops.push_back(band[0]);bottoms.push_back(band[1]);}
        std::sort(tops.begin(),tops.end());std::sort(bottoms.begin(),bottoms.end());reference.top=(tops[(tops.size()-1)/2]+tops[tops.size()/2])*.5;reference.bottom=(bottoms[(bottoms.size()-1)/2]+bottoms[bottoms.size()/2])*.5;
        const auto height=reference.bottom-reference.top;if(!(height>=4 && std::isfinite(height)))continue;
        unsigned aligned{};for(const auto i:best.members){const auto band=source_fit_band(words[i],fits[i],reference);aligned+=std::abs(band[0]-reference.top)<=std::max(2.,height*.15) && std::abs(band[1]-reference.bottom)<=std::max(2.,height*.15);}
        if(aligned<2 || aligned*5<best.members.size()*3)continue;
        for(const auto i:indices) {
            const auto& c=colors[i];const auto& f=fits[i];
            if(similar_source_color(c.foreground,reference.reference.foreground) || !similar_source_color(c.foreground,reference.reference.background,32))continue;
            if((source_luma(c.foreground)-source_luma(c.background))*(source_luma(reference.reference.foreground)-source_luma(reference.reference.background))>=0)continue;
            // Preserve intentional inverse styling on a drawable word. A
            // vetoed straight word needs its own source-palette confirmation
            // before recovery, even when a fit of the label/background had
            // approximately the same height as the neighbouring letters.
            if(f.fitted && words[i].geometry_valid){const auto band=source_fit_band(words[i],f,reference);if(band[1]-band[0]>=height*.8 && band[1]-band[0]<=height*1.25)continue;}
            const auto& q=words[i].search_quad;const auto h=std::hypot(q[6]-double(q[0]),q[7]-double(q[1]));
            if(!(h>=height && std::isfinite(h)))continue;
            const auto delta=(q[6]-double(q[0]))/h*reference.nx+(q[7]-double(q[1]))/h*reference.ny;
            if(!std::isfinite(delta) || delta<.98)continue;
            const auto base=(q[0]-reference.ox)*reference.nx+(q[1]-reference.oy)*reference.ny;
            // Search beyond the accepted .2-height band error. A tighter
            // crop can clip valid glyphs before the independent fit gets to
            // apply that unchanged acceptance limit.
            const auto padding=std::max(3.,height*.25),low=std::max(0.,(reference.top-padding-base)/delta),high=std::min(h,(reference.bottom+padding-base)/delta);
            if(high-low<height || reference.top<base || reference.bottom>base+h*delta)continue;
            auto item=reference;item.index=i;
            for(unsigned k=0;k<4;++k){const double u=k==0||k==3?0.:1.,v=(k<2?low:high)/h;
                item.quad.xy[2*k]=static_cast<float>(q[0]*(1-u)*(1-v)+q[2]*u*(1-v)+q[4]*u*v+q[6]*(1-u)*v);
                item.quad.xy[2*k+1]=static_cast<float>(q[1]*(1-u)*(1-v)+q[3]*u*(1-v)+q[5]*u*v+q[7]*(1-u)*v);}
            result.push_back(item);
        }
    }
    std::sort(result.begin(),result.end(),[](const auto& a,const auto& b){return a.index<b.index;});return result;
}
inline bool measured_line_palette(const gpu::Colors& measured,const LinePaletteWindow& window) noexcept {
    return measured.valid==1 && similar_source_color(measured.foreground,window.reference.foreground) &&
        similar_source_color(measured.background,window.reference.background,32);
}
inline bool complete_line_palette_fit(const Word& word,const gpu::OrientedFit& fit,const LinePaletteWindow& window) noexcept {
    if(!fit.fitted || !fit.propagationComplete || fit.reason!=gpu::OrientedFitReason::Fitted)return false;
    const auto& q=word.search_quad;const auto search_height=std::hypot(q[6]-double(q[0]),q[7]-double(q[1]));
    if(fit.v0<1 || fit.v1>search_height-1)return false; // Never qualify a vertically clipped new crop.
    const auto band=source_fit_band(word,fit,window);const auto height=window.bottom-window.top,tolerance=std::max(2.,height*.2);
    return band[1]-band[0]>=height*.8 && band[1]-band[0]<=height*1.25 &&
        std::abs(band[0]-window.top)<=tolerance && std::abs(band[1]-window.bottom)<=tolerance;
}
}
