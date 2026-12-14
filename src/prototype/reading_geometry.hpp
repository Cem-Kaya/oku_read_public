#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <optional>

namespace okuread::prototype {
struct ReadingGeometry { std::array<float,8> quad{};bool approximate{}; };
// Keep a finite out-of-image fit from rejecting an otherwise valid reading
// document. A clipped rectangle transports reading, never precise-fit authority.
// Nonfinite and wholly off-screen geometry still fails; decoder gates stay strict.
inline std::optional<ReadingGeometry> bounded_reading_geometry(const std::array<float,8>& quad,int width,int height) {
    if(width<=0 || height<=0)return {};
    bool bounded=true;float left=quad[0],right=left,top=quad[1],bottom=top;
    for(unsigned i=0;i<4;++i){
        const auto x=quad[2*i],y=quad[2*i+1];if(!std::isfinite(x) || !std::isfinite(y))return {};
        bounded=bounded && x>=0 && y>=0 && x<=width && y<=height;
        left=std::min(left,x);right=std::max(right,x);top=std::min(top,y);bottom=std::max(bottom,y);
    }
    if(!(right>left && bottom>top))return {};
    if(bounded)return ReadingGeometry{quad,false};
    struct Point{double x,y;};
    std::array<Point,12> polygon{},scratch{};unsigned count=4;double winding{};
    for(unsigned i=0;i<4;++i){
        polygon[i]={quad[2*i],quad[2*i+1]};
        const auto j=(i+1)%4,k=(i+2)%4;
        const double cross=(double(quad[2*j])-quad[2*i])*(double(quad[2*k+1])-quad[2*j+1])-
                           (double(quad[2*j+1])-quad[2*i+1])*(double(quad[2*k])-quad[2*j]);
        if(std::abs(cross)<=1e-8 || (winding && cross*winding<0))return {};
        winding=cross;
    }
    // Clip the actual convex polygon, not just its AABB: a diagonal quad can
    // miss the monitor entirely while its bounding rectangle overlaps a corner.
    for(unsigned edge=0;edge<4 && count;++edge){
        const auto coordinate=[&](Point p){return edge<2?p.x:p.y;};
        const double boundary=edge==1?width:edge==3?height:0;
        const auto inside=[&](Point p){return edge%2?coordinate(p)<=boundary:coordinate(p)>=boundary;};
        unsigned next{};
        for(unsigned i=0;i<count;++i){
            const auto a=polygon[i],b=polygon[(i+1)%count];const bool ia=inside(a),ib=inside(b);
            if(ia!=ib){
                const double fraction=(boundary-coordinate(a))/(coordinate(b)-coordinate(a));
                // The intersection is exactly on this edge. Recomputing both
                // coordinates can round zero slightly negative and cause the
                // strict decoder to reject the whole monitor's document.
                scratch[next++]=edge<2 ? Point{boundary,std::lerp(a.y,b.y,fraction)}
                                       : Point{std::lerp(a.x,b.x,fraction),boundary};
            }
            if(ib)scratch[next++]=b;
        }
        count=next;polygon=scratch;
    }
    if(count<3)return {};
    double area{};left=right=static_cast<float>(polygon[0].x);top=bottom=static_cast<float>(polygon[0].y);
    for(unsigned i=0;i<count;++i){
        const auto a=polygon[i],b=polygon[(i+1)%count];area+=a.x*b.y-a.y*b.x;
        left=std::min(left,static_cast<float>(a.x));right=std::max(right,static_cast<float>(a.x));
        top=std::min(top,static_cast<float>(a.y));bottom=std::max(bottom,static_cast<float>(a.y));
    }
    if(std::abs(area)<=1e-8)return {};
    if(!(right>left && bottom>top))return {};
    return ReadingGeometry{{left,top,right,top,right,bottom,left,bottom},true};
}
}
