#pragma once
#include <okuread/prototype/gpu.hpp>
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <span>
#include <vector>
namespace okuread::prototype::regionalproof {
// A conservative sampling bound, never a replacement crop. The original GPU
// sampler still runs unchanged on a miss. Unproved geometry takes the original
// normalized-tensor proof path. Two pixels cover bilinear neighbours and float
// rounding for coordinates restricted to this bounded domain.
inline bool box(double left,double top,double right,double bottom,int w,int h,gpu::Region& out){
 if(w<1 || h<1 || w>30720 || h>30720)return false;
 for(auto v:{left,top,right,bottom})if(!std::isfinite(v) || std::abs(v)>65536)return false;
 if(right<left || bottom<top)return false;
 const auto l=std::clamp(int(std::floor(left))-2,0,w),t=std::clamp(int(std::floor(top))-2,0,h);
 const auto r=std::clamp(int(std::ceil(right))+2,0,w),b=std::clamp(int(std::ceil(bottom))+2,0,h);
 if(r<=l || b<=t)return false;out={l,t,r-l,b-t};return true;
}
inline bool detector(gpu::DetectorRegion region,int w,int h,gpu::Region& out){
 const auto r=region.scaled;const auto s=region.scale;
 if((s!=1 && s!=2) || r.x<0 || r.y<0 || r.width<1 || r.height<1 ||
    r.width>960 || r.height>960 || r.x>w*s-r.width || r.y>h*s-r.height)return false;
 return box(double(r.x)/s,double(r.y)/s,double(r.x+r.width)/s,double(r.y+r.height)/s,w,h,out);
}
inline bool recognizer(const gpu::Quad& q,int w,int h,gpu::Region& out){
 if(q.ribbon.valid || q.validWidth<1)return false; // curved sampling is unchanged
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
    rectangles.empty() || rectangles.size()>8 || uint64_t(width)*height*bpp>64ULL*1024*1024)return false;
 const size_t columns=(width+31)/32,rows=(height+31)/32;
 if(columns*rows>32768)return false;
 // Compact 32x32 source tiles avoid invalidating an unrelated word far along
 // the same scanline. Edge padding is canonical zero and bound to dimensions.
 // A fixed 4-KiB bitmap deduplicates tiles across the ordered sampling regions.
 std::array<uint64_t,512> bits{};
 for(const auto& r:rectangles){
  if(r.x<0 || r.y<0 || r.width<1 || r.height<1 || r.width>width || r.height>height ||
     r.x>width-r.width || r.y>height-r.height)return false;
  for(int y=r.y/32;y<=(r.y+r.height-1)/32;++y){
   const auto first=size_t(y)*columns+r.x/32;
   const auto last=size_t(y)*columns+(r.x+r.width-1)/32;
   const auto first_word=first/64,last_word=last/64;
   const auto lo=~uint64_t{}<<(first%64),hi=~uint64_t{}>>(63-last%64);
   if(first_word==last_word)bits[first_word]|=lo&hi;
   else{bits[first_word]|=lo;for(auto i=first_word+1;i<last_word;++i)bits[i]=~uint64_t{};bits[last_word]|=hi;}
  }
 }
 for(size_t i=0;i<bits.size();++i)for(auto v=bits[i];v;v&=v-1)out.push_back(i*64+std::countr_zero(v));
 return !out.empty();
}
}
