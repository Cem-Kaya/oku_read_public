#pragma once
#include <okuread/prototype/ocr_types.hpp>
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <span>
#include <vector>
namespace okuread::prototype::regionalproof {
// A conservative sampling bound, never a replacement crop. The original GPU
// sampler still runs unchanged on a miss. Unproved geometry requires a fresh
// tensor. Two pixels cover bilinear neighbours and float rounding for
// coordinates restricted to this bounded domain.
inline bool box(double left,double top,double right,double bottom,int w,int h,gpu::Region& out){
 if(w<1 || h<1 || w>30720 || h>30720)return false;
 for(auto v:{left,top,right,bottom})if(!std::isfinite(v) || std::abs(v)>65536)return false;
 if(right<left || bottom<top)return false;
 const auto l=std::clamp(int(std::floor(left))-2,0,w),t=std::clamp(int(std::floor(top))-2,0,h);
 const auto r=std::clamp(int(std::ceil(right))+2,0,w),b=std::clamp(int(std::ceil(bottom))+2,0,h);
 if(r<=l || b<=t)return false;out={l,t,r-l,b-t};return true;
}
inline bool detector(gpu::DetectorRegion region,int w,int h,gpu::Region& out){
 const auto r=region.scaled;const double s=double(region.scale)/region.divisor;
 if(w<1 || h<1 || w>30720 || h>30720 || (region.scale!=1 && region.scale!=2) ||
    (region.divisor!=1 && (region.divisor!=3 || region.scale!=2)) ||
    r.x<0 || r.y<0 || r.width<1 || r.height<1 ||
    r.width>960 || r.height>960 || r.x>region.extent(w)-r.width || r.y>region.extent(h)-r.height)return false;
 return box(double(r.x)/s,double(r.y)/s,double(r.x+r.width)/s,double(r.y+r.height)/s,w,h,out);
}
// TextGate with both thresholds at one marks every 32x32 cell containing
// even one change of one canonical colour level to the right or below.
// A connected rectangle with no such edge is a single colour throughout.
// Include the sampler's halo and refuse any incomplete proof.
inline bool uniform_detector_tile(gpu::DetectorRegion region,int width,int height,
                                  std::span<const std::uint8_t> edges) {
 gpu::Region area{};
 if(!detector(region,width,height,area))return false;
 const int columns=(width+31)/32;
 if(edges.size()!=size_t(columns)*((height+31)/32))return false;
 for(int y=area.y/32;y<=(area.y+area.height-1)/32;++y)
  for(int x=area.x/32;x<=(area.x+area.width-1)/32;++x)
   if(edges[size_t(y)*columns+x])return false;
 return true;
}
// NormalizeWindows samples at source + (i + 0.5) * divisor - 0.5.
// The last sample may extend beyond an edge and is clamped to the image.
inline bool window(const gpu::WindowSlot& s,int w,int h,gpu::Region& out){
 if((s.divisor!=1 && s.divisor!=2 && s.divisor!=4) ||
    s.columns<1 || s.columns>960 || s.rows<1 || s.rows>960 ||
    s.source_x<0 || s.source_y<0 || w<1 || h<1 ||
    s.source_x>w-1-(s.columns-1)*s.divisor || s.source_y>h-1-(s.rows-1)*s.divisor)return false;
 return box(s.source_x,s.source_y,double(s.source_x)+s.columns*s.divisor,
            double(s.source_y)+s.rows*s.divisor,w,h,out);
}
inline bool recognizer(const gpu::Quad& q,int w,int h,gpu::Region& out){
 if(q.validWidth<1)return false;
 if(q.ribbon.valid){
  const auto& g=q.ribbon;
  const double fields[]{g.ox,g.oy,g.ux,g.uy,g.vx,g.vy,g.a,g.b,g.c,g.h0,g.h1};
  for(const double field:fields)if(!std::isfinite(field) || std::abs(field)>65536)return false;
  if(!g.Inside(w,h))return false;
  // A transverse slice is linear in v. Both edges bend away from
  // their endpoint chords by at most Error(0,1) over this window.
  const double bend=g.Error(0,1);
  auto origin=g.At(0,0);
  double l=origin.x,r=l,t=origin.y,b=t;
  for(int u=0;u<2;++u)for(int v=0;v<2;++v){
   const auto p=g.At(u,v);
   l=std::min(l,p.x);r=std::max(r,p.x);t=std::min(t,p.y);b=std::max(b,p.y);
  }
  return box(l-bend,t-bend,r+bend,b+bend,w,h,out);
 }
 double l=q.xy[0],r=l,t=q.xy[1],b=t;
 for(int i=0;i<4;++i){const auto x=q.xy[2*i],y=q.xy[2*i+1];
  if(!std::isfinite(x) || !std::isfinite(y) || std::abs(x)>65536 || std::abs(y)>65536)return false;
  l=std::min(l,double(x));r=std::max(r,double(x));t=std::min(t,double(y));b=std::max(b,double(y));
 }
 return box(l,t,r,b,w,h,out);
}
inline bool leaves(int width,int height,int bpp,std::span<const gpu::Region> rectangles,std::vector<size_t>& out){
 out.clear();
 if(width<1 || height<1 || width>30720 || height>30720 || (bpp!=4 && bpp!=8) ||
    rectangles.empty() || rectangles.size()>gpu::pack_capacity || uint64_t(width)*height*bpp>64ULL*1024*1024)return false;
 const size_t columns=(width+31)/32,rows=(height+31)/32;
 if(columns*rows>32768)return false;
 const auto inside=[&](const gpu::Region& r){
  return r.x>=0 && r.y>=0 && r.width>=1 && r.height>=1 && r.width<=width && r.height<=height &&
         r.x<=width-r.width && r.y<=height-r.height;
 };
 if(rectangles.size()==1){ // Almost every label is alone and needs no bitmap.
  const auto& r=rectangles.front();
  if(!inside(r))return false;
  for(int y=r.y/32;y<=(r.y+r.height-1)/32;++y)
   for(int x=r.x/32;x<=(r.x+r.width-1)/32;++x)out.push_back(size_t(y)*columns+x);
  return true;
 }
 // Compact 32x32 source tiles avoid invalidating an unrelated word far along
 // the same scanline. Edge padding is canonical zero and bound to dimensions.
 // A fixed 4-KiB bitmap deduplicates tiles across the ordered sampling regions.
 std::array<uint64_t,512> bits{};
 for(const auto& r:rectangles){
  if(!inside(r))return false;
  for(int y=r.y/32;y<=(r.y+r.height-1)/32;++y){
   const auto first=size_t(y)*columns+r.x/32;
   const auto last=size_t(y)*columns+(r.x+r.width-1)/32;
   const auto first_word=first/64,last_word=last/64;
   const auto lo=~uint64_t{}<<(first%64),hi=~uint64_t{}>>(63-last%64);
   if(first_word==last_word)bits[first_word]|=lo&hi;
   else{bits[first_word]|=lo;for(auto i=first_word+1;i<last_word;++i)bits[i]=~uint64_t{};bits[last_word]|=hi;}
  }
 }
 for(size_t i=0;i<(columns*rows+63)/64;++i)for(auto v=bits[i];v;v&=v-1)out.push_back(i*64+std::countr_zero(v));
 return !out.empty();
}
}
