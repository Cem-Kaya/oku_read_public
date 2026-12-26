#pragma once
#include <okuread/prototype/ocr_types.hpp>
#include <okuread/prototype/orientation.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <numeric>
#include <span>
#include <vector>

namespace okuread::prototype {
// Horizontal inner tile cuts reached by the observations behind a frame.
struct DetectionTileEnds {
    float left{std::numeric_limits<float>::infinity()};
    float right{-std::numeric_limits<float>::infinity()};

    void include(const DetectionTileEnds& other) noexcept {
        left=std::min(left,other.left);
        right=std::max(right,other.right);
    }
};

// A pair of clipped halves can grow past both cuts that justified stitching.
// In compact, nearly horizontal text, a separate interior label after a gap
// can then borrow the aggregate's stale edge bit. Check the recorded cuts
// before allowing that extension. Leave overlapping observations eligible.
inline bool closed_tile_gap(const gpu::Quad& line,const DetectionTileEnds& ends,const gpu::Quad& other) noexcept {
    if(ends.left>ends.right)return false;
    const auto horizontal=[](const gpu::Quad& q) {
        return std::abs(q.xy[3]-q.xy[1])<=.02F*std::abs(q.xy[2]-q.xy[0]);
    };
    if(!horizontal(line) || !horizontal(other))return false;
    const auto left=[](const gpu::Quad& q){return std::min({q.xy[0],q.xy[2],q.xy[4],q.xy[6]});};
    const auto right=[](const gpu::Quad& q){return std::max({q.xy[0],q.xy[2],q.xy[4],q.xy[6]});};
    const auto line_left=left(line),line_right=right(line);
    if(line_left>=ends.left-.5F || line_right<=ends.right+.5F)return false;
    const auto gap=std::max(left(other)-line_right,line_left-right(other));
    if(gap<=0)return false;
    const auto height=[](const gpu::Quad& q){return std::hypot(q.xy[6]-q.xy[0],q.xy[7]-q.xy[1]);};
    const auto a=height(line),b=height(other);
    return std::max(a,b)<=48.F && gap>=.5F*std::min(a,b);
}

using QuadPoints=std::array<std::array<double,2>,4>;
inline double doubled_area(std::span<const std::array<double,2>> p) noexcept {
    double sum{};
    for(size_t k=0;k<p.size();++k){const auto& a=p[k];const auto& b=p[(k+1)%p.size()];sum+=a[0]*b[1]-b[0]*a[1];}
    return sum;
}
// The corners of a text frame, all turned the same way. A finite frame that is
// not convex counts as its upright box, so that its area and its overlaps
// agree. A frame with a non-finite corner has no area.
inline QuadPoints quad_points(const float* q) noexcept {
    QuadPoints p{};
    for(unsigned k=0;k<8;++k)if(!std::isfinite(q[k]))return p;
    for(unsigned k=0;k<4;++k)p[k]={double(q[2*k]),double(q[2*k+1])};
    unsigned left{},right{};
    for(unsigned k=0;k<4;++k) {
        const auto& a=p[k];const auto& b=p[(k+1)%4];const auto& c=p[(k+2)%4];
        const double cross=(b[0]-a[0])*(c[1]-b[1])-(b[1]-a[1])*(c[0]-b[0]);
        left+=cross>1e-9;right+=cross<-1e-9;
    }
    if(left && !right)return p;
    if(right && !left){std::swap(p[1],p[3]);return p;}
    double l=p[0][0],t=p[0][1],r=l,b=t;
    for(const auto& c:p){l=std::min(l,c[0]);t=std::min(t,c[1]);r=std::max(r,c[0]);b=std::max(b,c[1]);}
    return {{{l,t},{r,t},{r,b},{l,b}}};
}
inline float quad_area(const float* q) noexcept { return static_cast<float>(doubled_area(quad_points(q))*.5); }

// The area two text frames share. For level text this equals the overlap of
// the upright bounds. The bounds of two tilted words can overlap although
// their frames never touch.
inline float quad_intersection(const float* a,const float* b) noexcept {
    const auto subject=quad_points(a),clip=quad_points(b);
    for(unsigned k=0;k<2;++k) {
        const auto range=[&](const QuadPoints& p){return std::minmax({p[0][k],p[1][k],p[2][k],p[3][k]});};
        const auto x=range(subject),y=range(clip);
        // A frame without any extent, such as a non-finite one, shares nothing.
        if(x.second<=x.first || y.second<=y.first || x.second<=y.first || y.second<=x.first)return 0.F;
    }
    // Sutherland-Hodgman. A convex quad cut by four half planes has at most
    // eight corners.
    std::array<std::array<double,2>,8> from{},to{};
    std::copy(subject.begin(),subject.end(),from.begin());
    size_t count=4;
    for(unsigned e=0;e<4 && count>=3;++e) {
        const auto& p=clip[e];const auto& q=clip[(e+1)%4];
        const auto side=[&](const std::array<double,2>& c){return (q[0]-p[0])*(c[1]-p[1])-(q[1]-p[1])*(c[0]-p[0]);};
        size_t kept{};
        const auto keep=[&](std::array<double,2> c){if(kept<to.size())to[kept++]=c;};
        for(size_t i=0;i<count;++i) {
            const auto& before=from[(i+count-1)%count];const auto& at=from[i];
            const double u=side(before),v=side(at);
            if((u<0)!=(v<0)) {
                const double s=u/(u-v);
                keep({before[0]+s*(at[0]-before[0]),before[1]+s*(at[1]-before[1])});
            }
            if(v>=0)keep(at);
        }
        count=kept;from=to;
    }
    return count<3?0.F:static_cast<float>(std::abs(doubled_area({from.data(),count}))*.5);
}

// Whether two frames lie within `reach` of each other across every edge. For
// level text this equals growing the upright bounds by `reach`.
inline bool quads_within_reach(const QuadPoints& a,const QuadPoints& b,double reach) noexcept {
    for(const auto* edges:{&a,&b})for(unsigned e=0;e<4;++e) {
        const auto& p=(*edges)[e];const auto& q=(*edges)[(e+1)%4];
        const double x=p[1]-q[1],y=q[0]-p[0],length=std::hypot(x,y);
        if(!(length>1e-9))continue;
        const auto range=[&](const QuadPoints& c) {
            const auto at=[&](unsigned k){return (c[k][0]*x+c[k][1]*y)/length;};
            return std::minmax({at(0),at(1),at(2),at(3)});
        };
        const auto u=range(a),v=range(b);
        if(u.first-reach>=v.second || v.first-reach>=u.second)return false;
    }
    return true;
}

inline bool seam_window_overlaps_curve(const gpu::Quad& curve,const gpu::Quad& detection) noexcept {
    const float curve_area=quad_area(curve.xy);
    return curve_area>0 && quad_intersection(curve.xy,detection.xy)>.3F*curve_area;
}

inline bool provisional_edge_fragment(const gpu::Quad&,bool,const gpu::Quad&,bool) noexcept;
// Whether two parallel frames lie on one line of text: across the wider
// frame's baseline (or their symmetric mean when widths are equal) they share
// at least half of the thinner one's height.
// Upright bounds of tilted lines grow with their length, so the bounds of two
// neighbouring lines on a tilted card can overlap by most of their area while
// their letters never touch. For level text this holds whenever the bounds
// overlap by more than half of the smaller one, so it changes nothing there.
inline bool share_text_band(const gpu::Quad& a,const gpu::Quad& b) noexcept {
    for(unsigned k=0;k<8;++k)if(!std::isfinite(a.xy[k]) || !std::isfinite(b.xy[k]))return false;
    const auto width=[](const gpu::Quad& q){return std::hypot(q.xy[2]-q.xy[0],q.xy[3]-q.xy[1]);};
    const auto height=[](const gpu::Quad& q){return std::hypot(q.xy[6]-q.xy[0],q.xy[7]-q.xy[1]);};
    const auto aw=width(a),bw=width(b),ah=height(a),bh=height(b);
    if(!(aw>0 && bw>0 && ah>0 && bh>0))return false;
    float ux{},uy{};
    if(aw>bw){ux=(a.xy[2]-a.xy[0])/aw;uy=(a.xy[3]-a.xy[1])/aw;}
    else if(bw>aw){ux=(b.xy[2]-b.xy[0])/bw;uy=(b.xy[3]-b.xy[1])/bw;}
    else {
        const auto ax=(a.xy[2]-a.xy[0])/aw,ay=(a.xy[3]-a.xy[1])/aw;
        const auto bx=(b.xy[2]-b.xy[0])/bw,by=(b.xy[3]-b.xy[1])/bw;
        const float sign=ax*bx+ay*by<0?-1.F:1.F;
        const auto mx=ax+sign*bx,my=ay+sign*by,m=std::hypot(mx,my);
        if(!(m>0))return false;
        ux=mx/m;uy=my/m;
    }
    float dx{},dy{};
    for(unsigned k=0;k<4;++k){dx+=(b.xy[2*k]-a.xy[2*k])*.25F;dy+=(b.xy[2*k+1]-a.xy[2*k+1])*.25F;}
    const auto offset=std::abs(-dx*uy+dy*ux);
    return (ah+bh)*.5F-offset>=.5F*std::min(ah,bh);
}
// Tile-edge fragments have noisy moment angles. Use the WIDER observation's
// baseline for continuation, just as the union uses its frame. Otherwise a
// two-letter seam fragment can tilt the distance test enough to reject the
// rest of a large heading. Apply that correction only to a short clipped
// fragment beside a dominant observation; ordinary joins keep their existing
// crop geometry/decisions. The short-fragment correction is arrival-order safe.
inline bool compatible_detection_frames(const gpu::Quad& a,bool a_edge,const gpu::Quad& b,bool b_edge,
                                        bool cross_tile_continuation=true,bool opposite_vertical_cuts=false) noexcept {
    if(a.ribbon.valid || b.ribbon.valid || a.ribbon.unsupported || b.ribbon.unsupported)return false;
    for(unsigned k=0;k<8;++k)if(!std::isfinite(a.xy[k]) || !std::isfinite(b.xy[k]))return false;
    const auto bounds=[](const gpu::Quad& q){
        std::array<float,4> r{q.xy[0],q.xy[1],q.xy[0],q.xy[1]};
        for(unsigned k=1;k<4;++k){r[0]=std::min(r[0],q.xy[2*k]);r[1]=std::min(r[1],q.xy[2*k+1]);r[2]=std::max(r[2],q.xy[2*k]);r[3]=std::max(r[3],q.xy[2*k+1]);}return r;
    };
    const auto aa=bounds(a),bb=bounds(b);
    const auto overlap=std::max(0.F,std::min(aa[2],bb[2])-std::max(aa[0],bb[0]))*std::max(0.F,std::min(aa[3],bb[3])-std::max(aa[1],bb[1]));
    // Most neighbours are whole lines that do not touch. Only a cut line continues beyond its box.
    if(!(overlap>0) && !a_edge && !b_edge)return false;
    const auto aw=std::hypot(a.xy[2]-a.xy[0],a.xy[3]-a.xy[1]),bw=std::hypot(b.xy[2]-b.xy[0],b.xy[3]-b.xy[1]);
    const auto ah=std::hypot(a.xy[6]-a.xy[0],a.xy[7]-a.xy[1]),bh=std::hypot(b.xy[6]-b.xy[0],b.xy[7]-b.xy[1]);
    if(aw<2 || bw<2 || ah<2 || bh<2 || ah>bh*2 || bh>ah*2)return false;
    const auto ax=(a.xy[2]-a.xy[0])/aw,ay=(a.xy[3]-a.xy[1])/aw,bx=(b.xy[2]-b.xy[0])/bw,by=(b.xy[3]-b.xy[1])/bw;
    const float cosine=ax*bx+ay*by;
    // On opposite sides of a horizontal tile seam the same vertical
    // label can have opposite principal-axis signs. The union uses the
    // wider baseline and recognition will check both reading directions.
    const bool reversed=cosine<=-.985F && opposite_vertical_cuts && cross_tile_continuation && a_edge && b_edge &&
        orientation::near_vertical(ax,ay) && orientation::near_vertical(bx,by);
    if(cosine<.985F && !reversed)return false;
    if(reversed && (std::min(aa[3],bb[3])-std::max(aa[1],bb[1])<.5F*std::min(ah,bh) ||
                    std::max(aa[3],bb[3])-std::min(aa[1],bb[1])>19*std::min(ah,bh)))return false;
    if(overlap>.55F*std::min((aa[2]-aa[0])*(aa[3]-aa[1]),(bb[2]-bb[0])*(bb[3]-bb[1])) && share_text_band(a,b)) {
        // Two pieces of one steep line can share a band without touching.
        const auto smaller=std::min(quad_area(a.xy),quad_area(b.xy));
        if(smaller>0 && quad_intersection(a.xy,b.xy)>.25F*smaller)return true;
    }
    if(!cross_tile_continuation || (!a_edge && !b_edge))return false;
    const bool provisional=provisional_edge_fragment(a,a_edge,b,b_edge);
    const auto ux=provisional && bw>aw?bx:ax,uy=provisional && bw>aw?by:ay;
    const auto dx=(bb[0]+bb[2]-aa[0]-aa[2])*.5F,dy=(bb[1]+bb[3]-aa[1]-aa[3])*.5F;
    return std::abs(-dx*uy+dy*ux)<std::min(ah,bh)*.35F && std::abs(dx*ux+dy*uy)<(aw+bw)*.5F+std::min(ah,bh);
}
// Re-framing is justified only for a SHORT clipped fragment beside a
// dominant observation. Comparable tile halves carry real corner geometry;
// flattening either can change stylized-letter crops and their word spacing.
// If both baselines already agree about continuation, preserve the established
// crop exactly. Correct only the contradictory short-fragment observation.
inline bool provisional_edge_fragment(const gpu::Quad& a,bool a_edge,const gpu::Quad& b,bool b_edge) noexcept {
    const auto aw=std::hypot(a.xy[2]-a.xy[0],a.xy[3]-a.xy[1]),bw=std::hypot(b.xy[2]-b.xy[0],b.xy[3]-b.xy[1]);
    const auto& short_quad=aw<bw?a:b;
    const auto narrow=std::min(aw,bw),wide=std::max(aw,bw);
    const auto h=std::hypot(short_quad.xy[6]-short_quad.xy[0],short_quad.xy[7]-short_quad.xy[1]);
    if(!(aw<bw?a_edge:b_edge) || narrow<2 || h<2 || wide<4*narrow || narrow>2*h)return false;
    const auto bounds=[](const gpu::Quad& q){
        std::array<float,4> box{q.xy[0],q.xy[1],q.xy[0],q.xy[1]};
        for(unsigned k=1;k<4;++k){box[0]=std::min(box[0],q.xy[2*k]);box[1]=std::min(box[1],q.xy[2*k+1]);box[2]=std::max(box[2],q.xy[2*k]);box[3]=std::max(box[3],q.xy[2*k+1]);}return box;
    };
    const auto aa=bounds(a),bb=bounds(b);
    const auto dx=(bb[0]+bb[2]-aa[0]-aa[2])*.5F,dy=(bb[1]+bb[3]-aa[1]-aa[3])*.5F;
    const auto ah=std::hypot(a.xy[6]-a.xy[0],a.xy[7]-a.xy[1]),bh=std::hypot(b.xy[6]-b.xy[0],b.xy[7]-b.xy[1]);
    const auto agrees=[&](const gpu::Quad& q,float width){
        const auto ux=(q.xy[2]-q.xy[0])/width,uy=(q.xy[3]-q.xy[1])/width;
        return std::abs(-dx*uy+dy*ux)<std::min(ah,bh)*.35F && std::abs(dx*ux+dy*uy)<(aw+bw)*.5F+std::min(ah,bh);
    };
    return agrees(a,aw)!=agrees(b,bw);
}
// A genuine tile continuation keeps the wider observation's baseline. The
// short fragment's moment angle is provisional: projecting its tilted corners
// into that frame inflates the line's height and can spoil neighbouring fits.
// Re-express its centre and OWN extents there before taking the union. This
// preserves its height, including ascenders/descenders, without the tilt pad.
// Call only after provisional_edge_fragment, or to continue a line already
// corrected in this detector pass. Its next tile must not re-inflate that
// band. Other observations keep their original corner-preserving union.
inline gpu::Quad union_continuation_frames(const gpu::Quad& a,const gpu::Quad& b) noexcept {
    const auto width=[](const gpu::Quad& q){return std::hypot(q.xy[2]-q.xy[0],q.xy[3]-q.xy[1]);};
    const auto& wide=width(a)>=width(b)?a:b;const auto& narrow=width(a)>=width(b)?b:a;
    auto result=wide;
    const auto w=std::max(1.F,width(wide));
    const auto ux=(wide.xy[2]-wide.xy[0])/w,uy=(wide.xy[3]-wide.xy[1])/w,vx=-uy,vy=ux;
    float cx{},cy{};
    for(unsigned k=0;k<4;++k){cx+=narrow.xy[2*k]*.25F;cy+=narrow.xy[2*k+1]*.25F;}
    const auto centre_u=cx*ux+cy*uy,centre_v=cx*vx+cy*vy;
    const auto half_w=width(narrow)*.5F,half_h=std::hypot(narrow.xy[6]-narrow.xy[0],narrow.xy[7]-narrow.xy[1])*.5F;
    float u0=centre_u-half_w,u1=centre_u+half_w,v0=centre_v-half_h,v1=centre_v+half_h;
    for(unsigned k=0;k<4;++k){
        const auto u=wide.xy[2*k]*ux+wide.xy[2*k+1]*uy,v=wide.xy[2*k]*vx+wide.xy[2*k+1]*vy;
        u0=std::min(u0,u);u1=std::max(u1,u);v0=std::min(v0,v);v1=std::max(v1,v);
    }
    for(unsigned k=0;k<4;++k){
        const auto u=k==0 || k==3?u0:u1,v=k<2?v0:v1;
        result.xy[2*k]=u*ux+v*vx;result.xy[2*k+1]=u*uy+v*vy;
    }
    result.score=std::min(a.score,b.score);
    result.validWidth=std::max(1,static_cast<int>(std::ceil(48*(u1-u0)/std::max(1.F,v1-v0))));
    return result;
}
// Large text cut by a tile seam: the piece left in the neighbouring tile is
// one or two letters, about as tall as it is wide, so its minimum-area
// rectangle can turn by 45 or 90 degrees (the cut "W" of a meme caption).
// Neither the angle rule above nor the provisional fragment rule accepts it,
// so the caption was drawn as three pieces: two huge tilted letters and a
// clipped middle. A seam piece is that line's continuation when it sits on
// the band of a much wider seam observation and sticks out past one of its
// ends. This recovers turned fragments. Aligned pieces and text under
// 24 px keep the ordinary continuation rules.
inline bool seam_piece_continues_line(const gpu::Quad& line,bool line_edge,const gpu::Quad& piece,bool piece_edge) noexcept {
    if(!line_edge || !piece_edge || line.ribbon.valid || line.ribbon.unsupported || piece.ribbon.valid || piece.ribbon.unsupported)return false;
    for(unsigned k=0;k<8;++k)if(!std::isfinite(line.xy[k]) || !std::isfinite(piece.xy[k]))return false;
    const auto lw=std::hypot(line.xy[2]-line.xy[0],line.xy[3]-line.xy[1]),lh=std::hypot(line.xy[6]-line.xy[0],line.xy[7]-line.xy[1]);
    const auto pw=std::hypot(piece.xy[2]-piece.xy[0],piece.xy[3]-piece.xy[1]),ph=std::hypot(piece.xy[6]-piece.xy[0],piece.xy[7]-piece.xy[1]);
    if(lh<24 || lw<2*lh || pw<2 || ph<2)return false;
    const auto side=std::min(pw,ph);
    if(side>1.5F*lh || lw<2*side)return false;
    const auto ux=(line.xy[2]-line.xy[0])/lw,uy=(line.xy[3]-line.xy[1])/lw,vx=-uy,vy=ux;
    const auto projected=(piece.xy[2]-piece.xy[0])*ux+(piece.xy[3]-piece.xy[1])*uy;
    if(std::abs(projected)>=.985F*pw)return false;
    float u0=1e30F,u1=-1e30F,v0=1e30F,v1=-1e30F,cu{},cv{};
    for(unsigned k=0;k<4;++k){
        const auto x=piece.xy[2*k]-line.xy[0],y=piece.xy[2*k+1]-line.xy[1],u=x*ux+y*uy,v=x*vx+y*vy;
        u0=std::min(u0,u);u1=std::max(u1,u);v0=std::min(v0,v);v1=std::max(v1,v);cu+=u*.25F;cv+=v*.25F;
    }
    if(std::abs(cv-lh*.5F)>lh*.25F || v1-v0>2*lh || v1-v0<lh*.5F)return false;
    const auto reach=lh*.5F;
    const bool before=u0<-2 && cu<reach && u1>-reach && -u0<=2*lh;
    const bool after=u1>lw+2 && cu>lw-reach && u0<lw+reach && u1-lw<=2*lh;
    return before || after;
}
// The continuation keeps the line's frame and band. The piece adds only its
// centre plus half of its shorter side along the line: its rotated corners
// reach well past the letters the detector found.
inline gpu::Quad union_seam_piece(const gpu::Quad& line,const gpu::Quad& piece) noexcept {
    auto result=line;
    const auto lw=std::max(1.F,std::hypot(line.xy[2]-line.xy[0],line.xy[3]-line.xy[1]));
    const auto ux=(line.xy[2]-line.xy[0])/lw,uy=(line.xy[3]-line.xy[1])/lw,vx=-uy,vy=ux;
    const auto side=std::min(std::hypot(piece.xy[2]-piece.xy[0],piece.xy[3]-piece.xy[1]),std::hypot(piece.xy[6]-piece.xy[0],piece.xy[7]-piece.xy[1]));
    float pu0=1e30F,pu1=-1e30F,cu{};
    for(unsigned k=0;k<4;++k){const auto u=piece.xy[2*k]*ux+piece.xy[2*k+1]*uy;pu0=std::min(pu0,u);pu1=std::max(pu1,u);cu+=u*.25F;}
    float u0=1e30F,u1=-1e30F,v0=1e30F,v1=-1e30F;
    for(unsigned k=0;k<4;++k){
        const auto u=line.xy[2*k]*ux+line.xy[2*k+1]*uy,v=line.xy[2*k]*vx+line.xy[2*k+1]*vy;
        u0=std::min(u0,u);u1=std::max(u1,u);v0=std::min(v0,v);v1=std::max(v1,v);
    }
    u0=std::min(u0,std::max(pu0,cu-side*.5F));u1=std::max(u1,std::min(pu1,cu+side*.5F));
    for(unsigned k=0;k<4;++k){
        const auto u=k==0 || k==3?u0:u1,v=k<2?v0:v1;
        result.xy[2*k]=u*ux+v*vx;result.xy[2*k+1]=u*uy+v*vy;
    }
    result.score=std::min(line.score,piece.score);
    result.validWidth=std::max(1,static_cast<int>(std::ceil(48*(u1-u0)/std::max(1.F,v1-v0))));
    return result;
}
// A seam-clipped component's moments are not a reliable text baseline. If
// an independent interior detection covers that fragment, retain its frame
// rather than rotating/expanding it using the fragment's provisional angle.
inline bool complete_detection_covers_fragment(const gpu::Quad& complete,bool complete_edge,
                                               const gpu::Quad& fragment,bool fragment_edge) noexcept {
    if(complete_edge || !fragment_edge || complete.ribbon.valid || complete.ribbon.unsupported ||
       fragment.ribbon.valid || fragment.ribbon.unsupported)return false;
    const auto frame=[](const gpu::Quad& q) {
        std::array<double,8> result{q.xy[0],q.xy[1],q.xy[0],q.xy[1]};
        for(unsigned k=0;k<4;++k){
            if(!std::isfinite(q.xy[2*k]) || !std::isfinite(q.xy[2*k+1]))return std::array<double,8>{};
            result[0]=std::min(result[0],double(q.xy[2*k]));result[1]=std::min(result[1],double(q.xy[2*k+1]));
            result[2]=std::max(result[2],double(q.xy[2*k]));result[3]=std::max(result[3],double(q.xy[2*k+1]));
        }
        result[4]=std::hypot(q.xy[2]-double(q.xy[0]),q.xy[3]-double(q.xy[1]));
        result[5]=std::hypot(q.xy[6]-double(q.xy[0]),q.xy[7]-double(q.xy[1]));
        result[6]=(q.xy[2]-double(q.xy[0]))/std::max(1.,result[4]);
        result[7]=(q.xy[3]-double(q.xy[1]))/std::max(1.,result[4]);return result;
    };
    const auto c=frame(complete),f=frame(fragment);
    if(c[4]<f[4]*1.25 || f[4]<2 || c[5]<2 || f[5]<2 || c[5]>f[5]*2 || f[5]>c[5]*2 ||
       c[6]*f[6]+c[7]*f[7]<.985)return false;
    double first=1e30,last=-1e30;
    for(unsigned k=0;k<4;++k){
        const auto u=(fragment.xy[2*k]-double(complete.xy[0]))*c[6]+(fragment.xy[2*k+1]-double(complete.xy[1]))*c[7];
        first=std::min(first,u);last=std::max(last,u);
    }
    // Allow only sub-character detector padding beyond the complete frame.
    // A real continuation outside it still needs the ordinary seam union.
    const auto padding=std::min(c[5],f[5])*.25;
    if(first < -padding || last > c[4]+padding)return false;
    const auto area=[](const auto& b){return (b[2]-b[0])*(b[3]-b[1]);};
    const auto overlap=std::max(0.,std::min(c[2],f[2])-std::max(c[0],f[0]))*
                       std::max(0.,std::min(c[3],f[3])-std::max(c[1],f[1]));
    const auto dx=(f[0]+f[2]-c[0]-c[2])*.5,dy=(f[1]+f[3]-c[1]-c[3])*.5;
    return area(c)>=area(f)*1.25 && overlap>=area(f)*.55 &&
           std::abs(-dx*c[7]+dy*c[6])<std::min(c[5],f[5])*.5;
}
// Large text cut by a tile seam is detected again, whole (seam council r1).
//
// A seam that runs ALONG a line (a horizontal seam through upright text) leaves
// half of every letter in each tile. No rule above can repair that: the halves
// are read separately and drawn as two half-height copies of the line. Such
// pieces are detected once more in a window centred on them, at a detector
// scale where the whole line fits in one tensor. A window detection is used
// only when it agrees with the pieces of the tile pass (seam_window_agrees)
// and then replaces them (seam_window_replaced); otherwise the stitched
// result stays.
// A seam ACROSS a line leaves whole letters on each side, which the rules
// above join. For display text that is not enough: every tile's piece brings
// its own angle wobble and band into the stitched frame, and the end letters
// of an outlined caption come out as tilted pieces no rule joins (the owner's
// meme captions). Such pieces ask too, from 64 px, but only for a window at
// full size. The tiles hold their letters whole and at twice their size; a
// re-frame at half or quarter size has nothing to add, and it changed
// readings the tile pass had right (accuracy pages title2 and play_menu).
inline constexpr unsigned char seam_cut_left=1,seam_cut_top=2,seam_cut_right=4,seam_cut_bottom=8;
// Use the long axis only when the aspect ratio supports it. A nearly
// square letter fragment cannot by itself justify a reduced-scale re-read.
inline bool seam_cut_along(float width,float height,unsigned cut) noexcept {
    return (width>=1.5F*height && (cut&(seam_cut_top|seam_cut_bottom))) ||
           (height>=1.5F*width && (cut&(seam_cut_left|seam_cut_right)));
}
// `thickness` is the short side of the piece's frame. Cut along its length: a
// window as soon as 24 px of the line show (shorter text is whole inside the
// 24 px minimum tile overlap). Cut across its length: from 64 px; below that
// the join rules place it well.
inline bool seam_cut_needs_window(float width,float height,float thickness,unsigned cut) noexcept {
    if(!cut || !std::isfinite(width) || !std::isfinite(height) || !std::isfinite(thickness) || width<2 || height<2)return false;
    return thickness>=(seam_cut_along(width,height,cut)?24.F:64.F);
}
// `along`: a seam cut the piece along its length (seam_cut_along).
// `quad`: the piece's frame, when known. Separate tilted lines whose upright
// bounds overlap keep separate windows.
struct SeamCut { float left{},top{},right{},bottom{},thickness{};bool along{true};std::array<float,8> quad{}; };
struct SeamWindow {
    int x{},y{},width{},height{},divisor{1}; // source pixels; x and y are multiples of divisor
    float left{},top{},right{},bottom{};     // the cut pieces it was planned for
    [[nodiscard]] int columns() const noexcept { return (width+divisor-1)/divisor; } // detector pixels
    [[nodiscard]] int rows() const noexcept { return (height+divisor-1)/divisor; }
};
inline constexpr int seam_window_limit=8,seam_window_side=960;
// One window per group of touching cut pieces, the thickest text first, at
// most seam_window_limit. The detector reads the window at 1/divisor of the
// source: 1 while the thickest piece is at most 128 px, 2 up to 256, 4 above,
// and coarser when the window would not fit the tensor (`columns` x `rows`
// detector pixels: the pipeline passes the tile pass's own tensor, so that a
// window costs no change of the detector's input shape). A line too long for
// that tensor at every scale is planned for a tensor of its own, at most
// seam_window_side a side. A group that fits at no scale, or whose text would
// fall under 12 detector pixels, gets no window. A group with no piece cut
// along its length is read at full size or not at all.
inline std::vector<SeamWindow> seam_windows(std::span<const SeamCut> cuts,int image_width,int image_height,int columns=seam_window_side,int rows=seam_window_side) {
    std::vector<SeamWindow> result;
    if(image_width<1 || image_height<1 || columns<32 || rows<32)return result;
    std::vector<SeamCut> pieces;
    for(const auto& c:cuts)
        if(std::isfinite(c.left) && std::isfinite(c.top) && std::isfinite(c.right) && std::isfinite(c.bottom) && std::isfinite(c.thickness) &&
           c.right>c.left && c.bottom>c.top && c.thickness>=2 && c.left<image_width && c.top<image_height && c.right>0 && c.bottom>0)pieces.push_back(c);
    std::vector<QuadPoints> frames;frames.reserve(pieces.size());
    for(const auto& c:pieces) {
        const float box[8]{c.left,c.top,c.right,c.top,c.right,c.bottom,c.left,c.bottom};
        frames.push_back(quad_points(quad_area(c.quad.data())>0?c.quad.data():box));
    }
    // Pieces of one line overlap (their tiles do) or lie within a quarter of
    // their thickness. Separate lines further apart keep separate windows.
    // Each group is a connected set, rooted at its first piece.
    std::vector<size_t> root(pieces.size());std::iota(root.begin(),root.end(),size_t{});
    const auto find=[&](size_t i){while(root[i]!=i)i=root[i]=root[root[i]];return i;};
    for(size_t i=0;i<pieces.size();++i)for(size_t j=i+1;j<pieces.size();++j) {
        const auto& a=pieces[i];const auto& b=pieces[j];
        const float reach=.25F*std::min(a.thickness,b.thickness);
        if(!(a.left-reach<b.right && b.left-reach<a.right && a.top-reach<b.bottom && b.top-reach<a.bottom))continue;
        const auto x=find(i),y=find(j);
        if(x!=y && quads_within_reach(frames[i],frames[j],reach))root[std::max(x,y)]=std::min(x,y);
    }
    std::vector<SeamCut> groups;std::vector<size_t> slot(pieces.size());
    for(size_t i=0;i<pieces.size();++i) {
        const auto first=find(i);
        if(first==i){slot[i]=groups.size();groups.push_back(pieces[i]);continue;}
        auto& a=groups[slot[first]];const auto& b=pieces[i];
        a={std::min(a.left,b.left),std::min(a.top,b.top),std::max(a.right,b.right),std::max(a.bottom,b.bottom),std::max(a.thickness,b.thickness),a.along || b.along};
    }
    std::stable_sort(groups.begin(),groups.end(),[](const SeamCut& a,const SeamCut& b){return a.thickness>b.thickness;});
    for(const auto& g:groups) {
        if(result.size()>=static_cast<size_t>(seam_window_limit))break;
        const auto plan=[&](int limit_columns,int limit_rows) {
            for(int divisor=g.thickness<=128?1:g.thickness<=256?2:4;divisor<=(g.along?4:1);divisor*=2) {
                if(g.thickness/divisor<12)break;
                // Context for the detector: 48 of its pixels, or half the text's thickness.
                const float halo=std::max(48.F*divisor,.5F*g.thickness);
                const auto axis=[&](float low,float high,int limit,int& origin,int& extent) {
                    int lo=std::max(0,static_cast<int>(std::floor((low-halo)/divisor))*divisor);
                    int hi=std::min(limit,static_cast<int>(std::ceil((high+halo)/divisor))*divisor);
                    // Fill the tensor's 32-pixel padding with source pixels where the image has them.
                    const int cells=(hi-lo+divisor-1)/divisor,padded=std::max(32,(cells+31)/32*32);
                    int need=padded*divisor-(hi-lo);
                    const int before=std::min(need/2/divisor*divisor,lo);lo-=before;need-=before;
                    const int after=std::min(need,limit-hi);hi+=after;need-=after;
                    lo-=std::min(need/divisor*divisor,lo);
                    origin=lo;extent=hi-lo;
                };
                SeamWindow window;window.divisor=divisor;window.left=g.left;window.top=g.top;window.right=g.right;window.bottom=g.bottom;
                axis(g.left,g.right,image_width,window.x,window.width);axis(g.top,g.bottom,image_height,window.y,window.height);
                if(window.width<1 || window.height<1 || window.columns()>limit_columns || window.rows()>limit_rows)continue;
                result.push_back(window);return true;
            }
            return false;
        };
        if(!plan(columns,rows) && (columns<seam_window_side || rows<seam_window_side))plan(seam_window_side,seam_window_side);
    }
    return result;
}
// Where a window sits in the detector tensor it shares with other windows.
struct SeamPlace { int window{},x{},y{}; };
// One detector call: a `columns` x `rows` tensor and the windows read in it.
struct SeamSheet { int columns{},rows{};std::vector<SeamPlace> places; };
inline constexpr int seam_sheet_gutter=32;
// The windows of one read, packed into as few detector tensors as possible:
// shelves, the tallest window first, in the tile pass's own tensor (`columns`
// x `rows`), so that a page with several cut lines pays one inference for all
// of them. Slots start on the detector's 32-pixel grid and keep a white gutter
// of seam_sheet_gutter pixels between them: no detection spans two windows. A
// window larger than that tensor gets a tensor of its own. `together=false`
// (measurement only) gives every window its own tensor.
inline std::vector<SeamSheet> seam_sheets(std::span<const SeamWindow> windows,int columns,int rows,bool together=true) {
    std::vector<SeamSheet> sheets;
    struct Shelf { size_t sheet;int y,height,used; };
    std::vector<Shelf> shelves;
    std::vector<int> free_row; // per sheet: its first free row, or -1 when the sheet takes no further window
    std::vector<int> order(windows.size());std::iota(order.begin(),order.end(),0);
    std::stable_sort(order.begin(),order.end(),[&](int a,int b){return windows[static_cast<size_t>(a)].rows()>windows[static_cast<size_t>(b)].rows();});
    const auto grid=[](int value){return (value+31)/32*32;};
    for(const int index:order) {
        const auto& window=windows[static_cast<size_t>(index)];
        if(window.columns()<1 || window.rows()<1 || window.columns()>seam_window_side || window.rows()>seam_window_side)continue;
        const int c=grid(window.columns()),r=grid(window.rows());
        if(c>columns || r>rows){sheets.push_back({c,r,{{index,0,0}}});free_row.push_back(-1);continue;}
        if(!together){sheets.push_back({columns,rows,{{index,0,0}}});free_row.push_back(-1);continue;}
        auto shelf=std::find_if(shelves.begin(),shelves.end(),[&](const Shelf& s){return r<=s.height && s.used+c<=columns;});
        if(shelf==shelves.end()) {
            size_t sheet=0;
            while(sheet<sheets.size() && (free_row[sheet]<0 || free_row[sheet]+r>rows))++sheet;
            if(sheet==sheets.size()){sheets.push_back({columns,rows,{}});free_row.push_back(0);}
            shelves.push_back({sheet,free_row[sheet],r,0});free_row[sheet]+=r+seam_sheet_gutter;shelf=shelves.end()-1;
        }
        sheets[shelf->sheet].places.push_back({index,shelf->used,shelf->y});shelf->used+=c+seam_sheet_gutter;
    }
    return sheets;
}
inline float seam_thickness(const gpu::Quad& q) noexcept {
    return std::min(std::hypot(q.xy[2]-q.xy[0],q.xy[3]-q.xy[1]),std::hypot(q.xy[6]-q.xy[0],q.xy[7]-q.xy[1]));
}
// A piece's extent along and across a frame's line. The line runs along the
// frame's long side (its second edge for vertical text).
// (dx,dy): the image direction in which `c` grows.
struct SeamExtent { float a0{},a1{},c0{},c1{},length{},thickness{};bool valid{};float dx{},dy{}; };
inline SeamExtent seam_extent(const gpu::Quad& frame,const gpu::Quad& piece) noexcept {
    SeamExtent e;
    for(unsigned k=0;k<8;++k)if(!std::isfinite(frame.xy[k]) || !std::isfinite(piece.xy[k]))return e;
    const float width=std::hypot(frame.xy[2]-frame.xy[0],frame.xy[3]-frame.xy[1]),height=std::hypot(frame.xy[6]-frame.xy[0],frame.xy[7]-frame.xy[1]);
    if(width<2 || height<2)return e;
    const auto ux=(frame.xy[2]-frame.xy[0])/width,uy=(frame.xy[3]-frame.xy[1])/width,vx=-uy,vy=ux;
    float u0=1e30F,u1=-1e30F,v0=1e30F,v1=-1e30F;
    for(unsigned k=0;k<4;++k) {
        const auto x=piece.xy[2*k]-frame.xy[0],y=piece.xy[2*k+1]-frame.xy[1],u=x*ux+y*uy,v=x*vx+y*vy;
        u0=std::min(u0,u);u1=std::max(u1,u);v0=std::min(v0,v);v1=std::max(v1,v);
    }
    if(height>width)e={v0,v1,u0,u1,height,width,false,ux,uy};else e={u0,u1,v0,v1,width,height,false,vx,vy};
    e.valid=e.a1>e.a0 && e.c1>e.c0;return e;
}
// Share of the piece inside the frame, its band widened by `pad` of its thickness on every side.
inline bool seam_cuts_band(const SeamExtent& e,unsigned cut) noexcept {
    const unsigned sides=(std::abs(e.dx)>.38F?(seam_cut_left|seam_cut_right):0) |
                         (std::abs(e.dy)>.38F?(seam_cut_top|seam_cut_bottom):0);
    return (cut&sides)!=0;
}
inline float seam_window_cover(const gpu::Quad& frame,const gpu::Quad& piece,float pad=.25F) noexcept {
    const auto e=seam_extent(frame,piece);if(!e.valid)return 0;
    const float margin=pad*e.thickness;
    const float along=std::max(0.F,std::min(e.a1,e.length+margin)-std::max(e.a0,-margin)),across=std::max(0.F,std::min(e.c1,e.thickness+margin)-std::max(e.c0,-margin));
    return along*across/((e.a1-e.a0)*(e.c1-e.c0));
}
// A cut piece belongs to the detection's line: the middle of its band lies in
// the detection's band, most of its band in that band widened by a quarter,
// and they share half of the shorter one's length. A smaller line just under
// a title has its middle outside. The piece may run on past the detection:
// the tile pass can have stitched the same halves of two neighbouring lines.
inline bool seam_window_supports(const gpu::Quad& detection,const gpu::Quad& piece) noexcept {
    if(detection.ribbon.valid || detection.ribbon.unsupported || piece.ribbon.valid || piece.ribbon.unsupported)return false;
    const auto e=seam_extent(detection,piece);if(!e.valid)return false;
    const float margin=.25F*e.thickness;
    const float across=std::max(0.F,std::min(e.c1,e.thickness+margin)-std::max(e.c0,-margin)),along=std::max(0.F,std::min(e.a1,e.length)-std::max(e.a0,0.F));
    const float middle=(e.c0+e.c1)/2;
    return middle>=0 && middle<=e.thickness && across>=.6F*(e.c1-e.c0) && along>=.5F*std::min(e.length,e.a1-e.a0);
}
// A piece of the tile pass that a seam cut: its flat frame, the sides of its
// tile that cut it, and whether it counts as evidence for a line (a piece the
// tile pass took for a curve does not, but it must still fit the detection).
struct SeamPiece { gpu::Quad quad;unsigned char cut{};bool evidence{true}; };
// Whether a piece of the tile pass fits a detection whose band holds it. It
// spans the band (both edges within 15% of the band's thickness), or a seam
// cut it on every side where it stops short: the half of a line cut along its
// length. Anything else is a complete observation of something thinner than
// the detection, which therefore holds a second line: a smaller row above a
// title, or the small words of a row whose words grow along it.
inline bool seam_piece_fits(const gpu::Quad& detection,const gpu::Quad& piece,unsigned cut) noexcept {
    const auto e=seam_extent(detection,piece);if(!e.valid)return false;
    const float slack=.15F*e.thickness;
    const auto sides=[&](float sign) {
        const float x=sign*e.dx,y=sign*e.dy;
        return static_cast<unsigned>((x>.38F?seam_cut_right:0)|(x<-.38F?seam_cut_left:0)|(y>.38F?seam_cut_bottom:0)|(y<-.38F?seam_cut_top:0));
    };
    return (e.c0<=slack || (cut&sides(-1))) && (e.c1>=e.thickness-slack || (cut&sides(1)));
}
// A speck: a piece shorter along the detection's line than its band is
// thick. Part of a letter at a seam across the line, or a dot; never a line.
inline bool seam_piece_speck(const gpu::Quad& detection,const gpu::Quad& piece) noexcept {
    const auto e=seam_extent(detection,piece);return e.valid && e.a1-e.a0<e.thickness;
}
// A window detection is used only when it agrees with the pieces of the tile
// pass in its band. `cut_pieces`: every piece of the read that a seam cut;
// `whole_pieces`: its flat pieces no seam cut; `divisor`: the window's scale.
//  - It is at least 24 detector pixels thick. The tile pass reads text at
//    twice its size; a window that shows it smaller than the smallest piece
//    that may ask for one is no better evidence (tune-09, tune-19: rows of
//    16 px text re-framed at half size).
//  - One of its pieces asked for the window (seam_cut_needs_window): a row
//    that merely stands in a window planned for another line is left alone.
//    A piece cut only across its length asks only in a window at full size.
//  - Every piece in its band fits it (seam_piece_fits), cut or whole: a
//    complete, thinner line inside the band is a second line, whatever its
//    size. Short clipped slivers can be omitted as evidence. An uncut
//    observation gets the same band check as any other complete piece.
//  - It is no thinner than 0.6 and no thicker than 1.95 of the thickest piece:
//    two halves of a line cut along its length add up to less than twice the
//    larger half, two lines stacked in one detection to more.
//    When no piece cut along its length asked, the pieces hold whole letters
//    and their band is nearly right: 0.8 to 1.25. The owner's captions come
//    back 5 to 10% thinner. A band that shrinks by more changes what the
//    recognizer reads: on accuracy page caption_browser_frame (72 -> 48 px)
//    five words became three, the word spaces lost.
//  - Along the line the pieces leave no gap wider than half its thickness and
//    reach within one thickness of both its ends: it never bridges labels the
//    tile pass kept apart, and never reaches a neighbour they did not.
// Curved hypotheses are never used here. The pipeline offers a curved piece
// for replacement only as its flat frame, and only when a seam cut it.
// The verdicts follow the rules above; `piece` is the cut piece (misfit) or
// whole piece (second_line) that refused the detection.
enum class SeamVerdict { agrees,thin,misfit,no_piece,not_asked,thickness,second_line,gap };
struct SeamJudgement { SeamVerdict verdict{SeamVerdict::agrees};int piece{-1}; };
inline const char* seam_verdict_name(SeamVerdict verdict) noexcept {
    switch(verdict) {
        case SeamVerdict::agrees:return "agrees";case SeamVerdict::thin:return "thin";case SeamVerdict::misfit:return "misfit";
        case SeamVerdict::no_piece:return "no_piece";case SeamVerdict::not_asked:return "not_asked";case SeamVerdict::thickness:return "thickness";
        case SeamVerdict::second_line:return "second_line";case SeamVerdict::gap:return "gap";
    }
    return "";
}
inline SeamJudgement seam_window_judge(const gpu::Quad& detection,std::span<const SeamPiece> cut_pieces,std::span<const gpu::Quad> whole_pieces={},int divisor=1) {
    const float thickness=seam_thickness(detection);float thickest{},length{};
    if(divisor<1 || thickness<24.F*static_cast<float>(divisor))return {SeamVerdict::thin};
    std::vector<std::array<float,2>> spans;bool asked=false,along=false;
    for(size_t index=0;index<cut_pieces.size();++index) {
        const auto& piece=cut_pieces[index];
        if(!seam_window_supports(detection,piece.quad))continue;
        if(!seam_piece_fits(detection,piece.quad,piece.cut)) {
            if(seam_piece_speck(detection,piece.quad))continue;
            return {SeamVerdict::misfit,static_cast<int>(index)};
        }
        if(!piece.evidence)continue;
        const auto e=seam_extent(detection,piece.quad);length=e.length;const float piece_thickness=seam_thickness(piece.quad);
        // A cut of the proposed line's thickness is measured in the
        // proposed frame. A side-cut letter turned by the tile detector
        // cannot justify a reduced-scale replacement of a horizontal line.
        const bool piece_along=seam_cuts_band(e,piece.cut);
        if(piece.cut && piece_thickness>=(piece_along?24.F:64.F) && (divisor==1 || piece_along)) {
            asked=true;along=along || piece_along;
        }
        spans.push_back({std::max(e.a0,0.F),std::min(e.a1,e.length)});thickest=std::max(thickest,piece_thickness);
    }
    if(spans.empty())return {SeamVerdict::no_piece};
    if(!asked)return {SeamVerdict::not_asked};
    if(thickness<(along?.6F:.8F)*thickest || thickness>(along?1.95F:1.25F)*thickest)return {SeamVerdict::thickness};
    for(size_t index=0;index<whole_pieces.size();++index) {
        const auto& piece=whole_pieces[index];
        if(!seam_window_supports(detection,piece))continue;
        if(!seam_piece_fits(detection,piece,0))return {SeamVerdict::second_line,static_cast<int>(index)};
    }
    std::sort(spans.begin(),spans.end());
    if(spans.front()[0]>thickness)return {SeamVerdict::gap};
    float reached=spans.front()[1];
    for(const auto& span:spans) {
        if(span[0]>reached+.5F*thickness)return {SeamVerdict::gap};
        reached=std::max(reached,span[1]);
    }
    return {reached>=length-thickness?SeamVerdict::agrees:SeamVerdict::gap};
}
inline bool seam_window_agrees(const gpu::Quad& detection,std::span<const SeamPiece> cut_pieces,std::span<const gpu::Quad> whole_pieces={},int divisor=1) {
    return seam_window_judge(detection,cut_pieces,whole_pieces,divisor).verdict==SeamVerdict::agrees;
}
// Whether a cut piece belongs to an accepted detection's line: in its band and fitting it.
inline bool seam_piece_of_line(const gpu::Quad& detection,const gpu::Quad& piece,unsigned cut) noexcept {
    return seam_window_supports(detection,piece) && seam_piece_fits(detection,piece,cut);
}
// Whether the accepted window detections replace a flat piece of the tile pass
// (`cut`: the tile sides that cut it, 0 for a whole piece).
//  - A piece a seam cut: the detections whose line it belongs to cover its
//    length, leaving at most half a thickness at each end and one thickness
//    between two of them (the gap between two lines whose halves were stitched
//    together). Anything longer could hold a word the detections do not.
//  - A cut speck that belongs to no detection's line goes when it lies at
//    least 80% inside one detection's own frame: a part of one of its letters.
//  - An uncut piece is a complete observation. Only a duplicate goes: at
//    least 80% inside one detection's own frame and at least half as thick.
//    A smaller line just under a title stays.
inline bool seam_window_replaced(const gpu::Quad& piece,unsigned cut,std::span<const gpu::Quad> accepted) {
    if(piece.ribbon.valid || piece.ribbon.unsupported)return false;
    if(!cut) {
        return std::any_of(accepted.begin(),accepted.end(),[&](const gpu::Quad& d){
            return seam_window_cover(d,piece,0)>=.8F && seam_thickness(piece)>=.5F*seam_thickness(d);});
    }
    std::vector<std::array<float,2>> spans;float thickness{},length{};
    for(const auto& d:accepted) {
        if(!seam_piece_of_line(d,piece,cut))continue;
        // The detection's reach along the piece's own line.
        const auto e=seam_extent(piece,d);if(!e.valid)continue;
        length=e.length;spans.push_back({std::max(e.a0,0.F),std::min(e.a1,e.length)});thickness=std::max(thickness,seam_thickness(d));
    }
    if(spans.empty())return std::any_of(accepted.begin(),accepted.end(),[&](const gpu::Quad& d){return seam_piece_speck(d,piece) && seam_window_cover(d,piece,0)>=.8F;});
    std::sort(spans.begin(),spans.end());
    if(spans.front()[0]>.5F*thickness)return false;
    float reached=spans.front()[1];
    for(const auto& span:spans) {
        if(span[0]>reached+thickness)return false;
        reached=std::max(reached,span[1]);
    }
    return reached>=length-.5F*thickness;
}
// The last letter of a line that ends inside a tile overlap leaves a sliver
// in the next tile: a cut piece of a letter or two whose rectangle often
// turns by 90 degrees. When it lies wholly inside a line's frame, the line's
// crop already reads its pixels, and reading it again speaks a stray letter.
// Only a sliver qualifies: turned across the line, or thinner than .6 line
// heights along or across it, and cut on a side past which the line goes on.
// An upright whole word in a dense grid is clipped by a proposal tile's
// border, too, and can lie inside a wider line; it keeps its own reading,
// which often keeps a word gap that the line's crop loses. (Opus, seam
// council round 1.) cut: the piece's seam_cut_* sides.
inline bool seam_sliver_inside_line(const gpu::Quad& line,const gpu::Quad& piece,unsigned cut) noexcept {
    if(!cut || line.ribbon.valid || line.ribbon.unsupported || piece.ribbon.valid || piece.ribbon.unsupported)return false;
    for(unsigned k=0;k<8;++k)if(!std::isfinite(line.xy[k]) || !std::isfinite(piece.xy[k]))return false;
    const auto lw=std::hypot(line.xy[2]-line.xy[0],line.xy[3]-line.xy[1]),lh=std::hypot(line.xy[6]-line.xy[0],line.xy[7]-line.xy[1]);
    const auto pw=std::hypot(piece.xy[2]-piece.xy[0],piece.xy[3]-piece.xy[1]),ph=std::hypot(piece.xy[6]-piece.xy[0],piece.xy[7]-piece.xy[1]);
    if(lh<8 || lw<2*lh || pw<1 || ph<1 || std::max(pw,ph)>1.5F*lh)return false;
    const auto ux=(line.xy[2]-line.xy[0])/lw,uy=(line.xy[3]-line.xy[1])/lw,vx=-uy,vy=ux;
    // Screen sides at the low and high ends of the line's axes. Only a seam
    // across upright text or text turned by about 90 degrees has sides.
    unsigned u_low{},u_high{},v_low{},v_high{};
    if(std::abs(vy)>=.866F){v_low=vy>0?seam_cut_top:seam_cut_bottom;v_high=vy>0?seam_cut_bottom:seam_cut_top;u_low=ux>0?seam_cut_left:seam_cut_right;u_high=ux>0?seam_cut_right:seam_cut_left;}
    else if(std::abs(vx)>=.866F){v_low=vx>0?seam_cut_left:seam_cut_right;v_high=vx>0?seam_cut_right:seam_cut_left;u_low=uy>0?seam_cut_top:seam_cut_bottom;u_high=uy>0?seam_cut_bottom:seam_cut_top;}
    else return false;
    const auto tolerance=.1F*lh;
    float u0=1e30F,u1=-1e30F,v0=1e30F,v1=-1e30F;
    for(unsigned k=0;k<4;++k) {
        const auto x=piece.xy[2*k]-line.xy[0],y=piece.xy[2*k+1]-line.xy[1],u=x*ux+y*uy,v=x*vx+y*vy;
        if(u<-tolerance || u>lw+tolerance || v<-tolerance || v>lh+tolerance)return false;
        u0=std::min(u0,u);u1=std::max(u1,u);v0=std::min(v0,v);v1=std::max(v1,v);
    }
    const bool turned=std::abs(((piece.xy[2]-piece.xy[0])*ux+(piece.xy[3]-piece.xy[1])*uy)/pw)<=.5F;
    if(!turned && u1-u0>.6F*lh && v1-v0>.6F*lh)return false;
    // The cut faces the rest of the line: the side the tile border clipped
    // has more of the line beyond it.
    return ((cut&u_high) && lw>u1+.25F*lh) || ((cut&u_low) && u0>.25F*lh) ||
           ((cut&v_high) && lh>v1+.1F*lh) || ((cut&v_low) && v0>.1F*lh);
}
}
