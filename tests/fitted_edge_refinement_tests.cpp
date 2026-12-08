#include "gpu_runtime.hpp"
#include "isolated_desktop.hpp"
#include <okuread/prototype/gpu.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <stdexcept>
#include <vector>

using namespace okuread::prototype;
namespace {
void require(bool value,const char* message){if(!value)throw std::runtime_error(message);}
}
int main(){
 if(!on_isolated_test_desktop())return 77;
 try{
  select_device(0);Stream stream;
  unsigned cases{},coarse{},scene_controls{},cleartype_cases{},strict_cases{},rotated_cases{},exterior_cases{},bright_aa_cases{};
  double worst{};
  constexpr double kTrailingPad=0.4;
  for(int scale:{1,3})for(double fx:{0.0,.3,.7})for(double fy:{0.0,.45,.8})for(double tilt:{0.0,.004})for(int palette_mode=0;palette_mode<6;++palette_mode){
   const int w=220*scale,h=90*scale;
   // 0: dark on light; 1: light on dark; 2: bright core; 3: bright core + red scene;
   // 4: dark on light + 5-tap ClearType fringes; 5: bright core + explicit strict_foreground_fit.
   const int fg=(palette_mode==0||palette_mode==4)?20:palette_mode==1?200:245;
   const int bg=(palette_mode==0||palette_mode==4)?250:palette_mode==1?30:20;
   const bool scene=palette_mode==3;
   const bool cleartype=palette_mode==4;
   const bool strict=palette_mode==5;
   std::vector<unsigned char> pixels(size_t(w)*h*4,255);
   std::vector<double> strength(size_t(w)*h,0.0);
   // Three solid stems, then explicit 1-px + outer anti-aliased fringes that do not scale.
   const int x0=40*scale,x1=108*scale,y0=30*scale,y1=52*scale;
   for(int y=y0;y<y1;++y)for(int x=0;x<w;++x){
    const int u=x/scale;
    if((u>=40 && u<48)||(u>=70 && u<78)||(u>=100 && u<108))strength[size_t(y)*w+x]=1;
   }
   for(int y=y0;y<y1;++y){strength[size_t(y)*w+x0-1]=.4;strength[size_t(y)*w+x0-2]=.3;strength[size_t(y)*w+x0-3]=.1;
                          strength[size_t(y)*w+x1]=.45;strength[size_t(y)*w+x1+1]=.2;}
   for(int x=x0;x<x1;++x){
    if(strength[size_t(y0)*w+x]<1)continue;
    strength[size_t(y0-1)*w+x]=.35;strength[size_t(y1)*w+x]=.3;strength[size_t(y1+1)*w+x]=.27;
   }
   for(size_t i=0;i<strength.size();++i){
    const auto value=static_cast<unsigned char>(std::lround(bg+strength[i]*(fg-bg)));
    for(int c=0;c<3;++c)pixels[i*4+c]=value;pixels[i*4+3]=255;
   }
   // BGRA red of luma ~104: inside the fringe luma band, not a blend or ClearType fringe.
   if(scene)for(int y=y0;y<y1;++y)for(int x:{x0-1,x0-2}){const auto i=(size_t(y)*w+x)*4;pixels[i]=40;pixels[i+1]=40;pixels[i+2]=255;}
   // 5-tap ClearType fringes on black-on-white: left (R=227,G=170,B=85), right (R=85,G=170,B=227).
   if(cleartype)for(int y=y0;y<y1;++y){
    const auto il=(size_t(y)*w+x0-1)*4;pixels[il]=85;pixels[il+1]=170;pixels[il+2]=227;
    const auto ir=(size_t(y)*w+x1)*4;pixels[ir]=227;pixels[ir+1]=170;pixels[ir+2]=85;
   }
   // Ground truth under the 1-px fringe + fixed trailing allowance contract.
   const double gl=(scene||strict)?x0:x0-1;
   const double gr=(strict?x1:x1+1)+kTrailingPad;
   const double gt=strict?y0:y0-1;
   const double gb=(strict?y1:y1+1)+kTrailingPad;
   cudaArray_t array{};cudaSurfaceObject_t surface{};
   struct Release{const Stream& s;cudaArray_t& a;cudaSurfaceObject_t& p;~Release(){s.wait();if(p)cudaDestroySurfaceObject(p);if(a)cudaFreeArray(a);}}release{stream,array,surface};
   const cudaChannelFormatDesc format{8,8,8,8,cudaChannelFormatKindUnsigned};
   check(cudaMallocArray(&array,&format,w,h,cudaArraySurfaceLoadStore),"edge_refinement_array");
   check(cudaMemcpy2DToArrayAsync(array,0,0,pixels.data(),w*4,w*4,h,cudaMemcpyHostToDevice,stream.get()),"edge_refinement_upload");
   cudaResourceDesc resource{};resource.resType=cudaResourceTypeArray;resource.res.array.array=array;
   check(cudaCreateSurfaceObject(&surface,&resource),"edge_refinement_surface");
   const gpu::Image image{surface,w,h,0,80,nullptr,0};
   const double ox=10*scale+fx,oy=12*scale+fy,fw=170.0*scale,fh=64.0*scale,c=std::cos(tilt),s=std::sin(tilt);
   gpu::Quad q{};
   const std::array<double,8> xy{ox,oy,ox+fw*c,oy+fw*s,ox+fw*c-fh*s,oy+fw*s+fh*c,ox-fh*s,oy+fh*c};
   for(int k=0;k<8;++k)q.xy[k]=static_cast<float>(xy[k]);
   if(strict)q.internalEdges=gpu::strict_foreground_fit;
   gpu::Colors colors{};colors.valid=1;for(int k=0;k<3;++k){colors.foreground[k]=fg;colors.background[k]=bg;}
   DeviceBuffer<gpu::Quad> geometry;DeviceBuffer<gpu::Colors> palette;DeviceBuffer<gpu::OrientedFit> fits;HostBuffer<gpu::OrientedFit> host;
   check(cudaMemcpyAsync(geometry.reserve(1),&q,sizeof(q),cudaMemcpyHostToDevice,stream.get()),"edge_refinement_geometry");
   check(cudaMemcpyAsync(palette.reserve(1),&colors,sizeof(colors),cudaMemcpyHostToDevice,stream.get()),"edge_refinement_palette");
   gpu::InkFits(image,geometry.get(),geometry.get(),1,palette.get(),fits.reserve(1),stream.get());check(cudaGetLastError(),"edge_refinement_kernel");
   check(cudaMemcpyAsync(host.reserve(1),fits.get(),sizeof(gpu::OrientedFit),cudaMemcpyDeviceToHost,stream.get()),"edge_refinement_fit");stream.wait();
   const auto fit=*host.get();
   require(fit.fitted && fit.propagationComplete && fit.reason==gpu::OrientedFitReason::Fitted,"Generated word did not obtain a complete fit.");
   const auto at=[&](double u,double v){return std::array<double,2>{ox+u*c-v*s,oy+u*s+v*c};};
   double l=1e9,r=-1e9,t=1e9,b=-1e9;
   for(int k=0;k<4;++k){const auto p=at(k==0||k==3?fit.u0:fit.u1,k<2?fit.v0:fit.v1);l=std::min(l,p[0]);r=std::max(r,p[0]);t=std::min(t,p[1]);b=std::max(b,p[1]);}
   const double over=tilt*fh+tilt*(x1-x0+6)+.03;
   const double error=std::max({gl-l,r-gr,gt-t,b-gb,0.0});
   require(l<=gl+.03 && r>=gr-.03 && t<=gt+.03 && b>=gb-.03,"A fitted edge stayed inside the source ink or its 1-px fringe.");
   require(error<=over,"A fitted edge extended beyond the 1-px fringe contract.");
   worst=std::max(worst,error);++cases;
   if(scale>1)++coarse;
   if(scene)++scene_controls;
   if(cleartype)++cleartype_cases;
   if(strict)++strict_cases;
  }
  // 90-degree rotated frame control: Jacobian leading-edge mapping must work
  // at any orientation, not only near-upright frames.
  for(double fxy:{0.0,.35,.75}){
   const int w=140,h=220;
   std::vector<unsigned char> pixels(size_t(w)*h*4,250);
   // Vertical word spanning y in [50,118), x in [40,62) with 1-px AA fringe.
   for(int y=50;y<118;++y)for(int x=40;x<62;++x){
    if((y>=50&&y<58)||(y>=80&&y<88)||(y>=110&&y<118))for(int c=0;c<3;++c)pixels[(size_t(y)*w+x)*4+c]=20;
   }
   for(int x=40;x<62;++x){
    for(int c=0;c<3;++c){pixels[(size_t(49)*w+x)*4+c]=158;pixels[(size_t(118)*w+x)*4+c]=146;}
   }
   for(int y=50;y<118;++y){
    if(!((y>=50&&y<58)||(y>=80&&y<88)||(y>=110&&y<118)))continue;
    for(int c=0;c<3;++c){pixels[(size_t(y)*w+39)*4+c]=160;pixels[(size_t(y)*w+62)*4+c]=160;}
   }
   cudaArray_t array{};cudaSurfaceObject_t surface{};
   struct Release{const Stream& s;cudaArray_t& a;cudaSurfaceObject_t& p;~Release(){s.wait();if(p)cudaDestroySurfaceObject(p);if(a)cudaFreeArray(a);}}release{stream,array,surface};
   const cudaChannelFormatDesc format{8,8,8,8,cudaChannelFormatKindUnsigned};
   check(cudaMallocArray(&array,&format,w,h,cudaArraySurfaceLoadStore),"edge_rot_array");
   check(cudaMemcpy2DToArrayAsync(array,0,0,pixels.data(),w*4,w*4,h,cudaMemcpyHostToDevice,stream.get()),"edge_rot_upload");
   cudaResourceDesc resource{};resource.resType=cudaResourceTypeArray;resource.res.array.array=array;
   check(cudaCreateSurfaceObject(&surface,&resource),"edge_rot_surface");
   const gpu::Image image{surface,w,h,0,80,nullptr,0};
   // u runs +y (downward), v runs -x (leftward): ox=85+fxy, oy=20+fxy, fw=170, fh=64.
   const double ox=85.0+fxy,oy=20.0+fxy,fw=170.0,fh=64.0;
   gpu::Quad q{};
   const std::array<double,8> xy{ox,oy,ox,oy+fw,ox-fh,oy+fw,ox-fh,oy};
   for(int k=0;k<8;++k)q.xy[k]=static_cast<float>(xy[k]);
   gpu::Colors colors{};colors.valid=1;for(int k=0;k<3;++k){colors.foreground[k]=20;colors.background[k]=250;}
   DeviceBuffer<gpu::Quad> geometry;DeviceBuffer<gpu::Colors> palette;DeviceBuffer<gpu::OrientedFit> fits;HostBuffer<gpu::OrientedFit> host;
   check(cudaMemcpyAsync(geometry.reserve(1),&q,sizeof(q),cudaMemcpyHostToDevice,stream.get()),"edge_rot_geometry");
   check(cudaMemcpyAsync(palette.reserve(1),&colors,sizeof(colors),cudaMemcpyHostToDevice,stream.get()),"edge_rot_palette");
   gpu::InkFits(image,geometry.get(),geometry.get(),1,palette.get(),fits.reserve(1),stream.get());check(cudaGetLastError(),"edge_rot_kernel");
   check(cudaMemcpyAsync(host.reserve(1),fits.get(),sizeof(gpu::OrientedFit),cudaMemcpyDeviceToHost,stream.get()),"edge_rot_fit");stream.wait();
   const auto fit=*host.get();
   require(fit.fitted && fit.propagationComplete && fit.reason==gpu::OrientedFitReason::Fitted,"Rotated word did not fit.");
   // In image space: y in [49, 119+kTrailingPad], x in [39-kTrailingPad, 63].
   const double y_min=oy+fit.u0, y_max=oy+fit.u1, x_max=ox-fit.v0, x_min=ox-fit.v1;
   require(std::abs(y_min-49.0)<=.03 && std::abs(y_max-(119.0+kTrailingPad))<=.03 &&
           std::abs(x_max-63.0)<=.03 && std::abs(x_min-(39.0-kTrailingPad))<=.03,
           "Rotated word edges did not map through the local Jacobian accurately.");
   ++rotated_cases;
  }
  // Exterior-component guard control on step>1 (scale=3): an opposite-edge-
  // spanning bar sitting just outside the word must not be entered by march or fringe.
  {
   const int scale=3,w=220*scale,h=90*scale;
   std::vector<unsigned char> pixels(size_t(w)*h*4,250);
   const int x0=40*scale,x1=108*scale,y0=30*scale,y1=52*scale;
   for(int y=y0;y<y1;++y)for(int x=0;x<w;++x){
    const int u=x/scale;
    if((u>=40 && u<48)||(u>=70 && u<78)||(u>=100 && u<108))for(int c=0;c<3;++c)pixels[(size_t(y)*w+x)*4+c]=20;
   }
   // Full-height exterior dark bar at x in [x0-6, x0-3) (1 coarse cell left of x0, separated by 3 px bg).
   for(int y=0;y<h;++y)for(int x=x0-6;x<x0-3;++x)for(int c=0;c<3;++c)pixels[(size_t(y)*w+x)*4+c]=20;
   cudaArray_t array{};cudaSurfaceObject_t surface{};
   struct Release{const Stream& s;cudaArray_t& a;cudaSurfaceObject_t& p;~Release(){s.wait();if(p)cudaDestroySurfaceObject(p);if(a)cudaFreeArray(a);}}release{stream,array,surface};
   const cudaChannelFormatDesc format{8,8,8,8,cudaChannelFormatKindUnsigned};
   check(cudaMallocArray(&array,&format,w,h,cudaArraySurfaceLoadStore),"edge_ext_array");
   check(cudaMemcpy2DToArrayAsync(array,0,0,pixels.data(),w*4,w*4,h,cudaMemcpyHostToDevice,stream.get()),"edge_ext_upload");
   cudaResourceDesc resource{};resource.resType=cudaResourceTypeArray;resource.res.array.array=array;
   check(cudaCreateSurfaceObject(&surface,&resource),"edge_ext_surface");
   const gpu::Image image{surface,w,h,0,80,nullptr,0};
   const double ox=10.0*scale,oy=12.0*scale,fw=170.0*scale,fh=64.0*scale;
   gpu::Quad q{};
   const std::array<double,8> xy{ox,oy,ox+fw,oy,ox+fw,oy+fh,ox,oy+fh};
   for(int k=0;k<8;++k)q.xy[k]=static_cast<float>(xy[k]);
   gpu::Colors colors{};colors.valid=1;for(int k=0;k<3;++k){colors.foreground[k]=20;colors.background[k]=250;}
   DeviceBuffer<gpu::Quad> geometry;DeviceBuffer<gpu::Colors> palette;DeviceBuffer<gpu::OrientedFit> fits;HostBuffer<gpu::OrientedFit> host;
   check(cudaMemcpyAsync(geometry.reserve(1),&q,sizeof(q),cudaMemcpyHostToDevice,stream.get()),"edge_ext_geometry");
   check(cudaMemcpyAsync(palette.reserve(1),&colors,sizeof(colors),cudaMemcpyHostToDevice,stream.get()),"edge_ext_palette");
   gpu::InkFits(image,geometry.get(),geometry.get(),1,palette.get(),fits.reserve(1),stream.get());check(cudaGetLastError(),"edge_ext_kernel");
   check(cudaMemcpyAsync(host.reserve(1),fits.get(),sizeof(gpu::OrientedFit),cudaMemcpyDeviceToHost,stream.get()),"edge_ext_fit");stream.wait();
   const auto fit=*host.get();
   require(fit.fitted && fit.propagationComplete && fit.reason==gpu::OrientedFitReason::Fitted,"Exterior-guard word did not fit.");
   require(ox+fit.u0>=x0-.03 && ox+fit.u1<=x1+kTrailingPad+.03,"Step>1 refinement crossed into an adjacent exterior component.");
   ++exterior_cases;
  }
  // Bright-core step==1 anti-aliased stroke reclamation: thin descender (including a 1-row
  // midpoint dip), contiguous ascender, and trailing letter separated by a 2-px gap that fall
  // below color_policy::Compatible (+-24 of fg=245) yet pass retainedBit + colorOk; plus
  // bright-luma coloured-scene, strict_foreground_fit, and no_detached_ink_fit refusal controls.
  for(int mode=0;mode<4;++mode){
   const int w=140,h=80;
   const int fg=245,bg=20;
   std::vector<unsigned char> pixels(size_t(w)*h*4,255);
   for(size_t i=0;i<size_t(w)*h;++i){for(int c=0;c<3;++c)pixels[i*4+c]=bg;pixels[i*4+3]=255;}
   const auto setGray=[&](int x,int y,double st){
    const auto v=static_cast<unsigned char>(std::lround(bg+st*(fg-bg)));
    const auto i=(size_t(y)*w+x)*4;for(int c=0;c<3;++c)pixels[i+c]=v;
   };
   // Solid bright-core stems: x in [40,68), y in [30,40).
   for(int y=30;y<40;++y)for(int x=40;x<68;++x){
    if((x>=40&&x<46)||(x>=52&&x<58)||(x>=62&&x<68))setGray(x,y,1.0);
   }
   if(mode==1){
    // Bright-luma yellow/orange scene patches (luma ~186 > threshold 132) must be rejected by colorOk.
    for(int y=30;y<40;++y)for(int x=70;x<72;++x){const auto i=(size_t(y)*w+x)*4;pixels[i]=20;pixels[i+1]=225;pixels[i+2]=255;}
    for(int y=40;y<42;++y)for(int x=44;x<46;++x){const auto i=(size_t(y)*w+x)*4;pixels[i]=20;pixels[i+1]=225;pixels[i+2]=255;}
   }else{
    // Contiguous AA ascender (y=28..29, 70%) + 1-px AA fringe (y=27, 32%).
    for(int x=44;x<46;++x){setGray(x,29,.70);setGray(x,28,.70);setGray(x,27,.32);}
    // AA descender: y=40 (70%), 1-row dip y=41 (42%), descender hook y=42 (72%), 1-px fringe y=43 (32%).
    for(int x=44;x<46;++x){setGray(x,40,.70);setGray(x,41,.42);setGray(x,42,.72);setGray(x,43,.32);}
    // Thin AA trailing letter at x=70..71 (2-px gap x=68..69), 72%, + 1-px fringe x=72 (35%).
    for(int y=30;y<40;++y){setGray(70,y,.72);setGray(71,y,.72);setGray(72,y,.35);}
   }
   cudaArray_t array{};cudaSurfaceObject_t surface{};
   struct Release{const Stream& s;cudaArray_t& a;cudaSurfaceObject_t& p;~Release(){s.wait();if(p)cudaDestroySurfaceObject(p);if(a)cudaFreeArray(a);}}release{stream,array,surface};
   const cudaChannelFormatDesc format{8,8,8,8,cudaChannelFormatKindUnsigned};
   check(cudaMallocArray(&array,&format,w,h,cudaArraySurfaceLoadStore),"bright_aa_array");
   check(cudaMemcpy2DToArrayAsync(array,0,0,pixels.data(),w*4,w*4,h,cudaMemcpyHostToDevice,stream.get()),"bright_aa_upload");
   cudaResourceDesc resource{};resource.resType=cudaResourceTypeArray;resource.res.array.array=array;
   check(cudaCreateSurfaceObject(&surface,&resource),"bright_aa_surface");
   const gpu::Image image{surface,w,h,0,80,nullptr,0};
   const double ox=26.0,oy=18.0,fw=60.0,fh=34.0;
   gpu::Quad q{};
   const std::array<double,8> xy{ox,oy,ox+fw,oy,ox+fw,oy+fh,ox,oy+fh};
   for(int k=0;k<8;++k)q.xy[k]=static_cast<float>(xy[k]);
   if(mode==2)q.internalEdges=gpu::strict_foreground_fit;
   else if(mode==3)q.internalEdges=gpu::no_detached_ink_fit;
   gpu::Colors colors{};colors.valid=1;for(int k=0;k<3;++k){colors.foreground[k]=fg;colors.background[k]=bg;}
   DeviceBuffer<gpu::Quad> geometry;DeviceBuffer<gpu::Colors> palette;DeviceBuffer<gpu::OrientedFit> fits;HostBuffer<gpu::OrientedFit> host;
   check(cudaMemcpyAsync(geometry.reserve(1),&q,sizeof(q),cudaMemcpyHostToDevice,stream.get()),"bright_aa_geometry");
   check(cudaMemcpyAsync(palette.reserve(1),&colors,sizeof(colors),cudaMemcpyHostToDevice,stream.get()),"bright_aa_palette");
   gpu::InkFits(image,geometry.get(),geometry.get(),1,palette.get(),fits.reserve(1),stream.get());check(cudaGetLastError(),"bright_aa_kernel");
   check(cudaMemcpyAsync(host.reserve(1),fits.get(),sizeof(gpu::OrientedFit),cudaMemcpyDeviceToHost,stream.get()),"bright_aa_fit");stream.wait();
   const auto fit=*host.get();
   require(fit.fitted && fit.propagationComplete && fit.reason==gpu::OrientedFitReason::Fitted,"Bright-core AA word did not fit.");
   const double l=ox+fit.u0,r=ox+fit.u1,t=oy+fit.v0,b=oy+fit.v1;
   if(mode==0){
    require(std::abs(l-40.0)<=.03 && std::abs(r-(73.0+kTrailingPad))<=.03 &&
            std::abs(t-27.0)<=.03 && std::abs(b-(44.0+kTrailingPad))<=.03,
            "Bright-core AA reclamation missed a thin descender, ascender, or trailing letter.");
   }else if(mode==1){
    require(std::abs(l-40.0)<=.03 && r<=68.0+kTrailingPad+.03 &&
            std::abs(t-30.0)<=.03 && b<=40.0+kTrailingPad+.03,
            "Bright-core AA reclamation absorbed a coloured bright-luma scene patch.");
   }else if(mode==2){
    require(std::abs(l-40.0)<=.03 && r<=68.0+kTrailingPad+.03 &&
            t>=30.0-.03 && b<=40.0+kTrailingPad+.03,
            "strict_foreground_fit reclaimed non-compatible bright-core AA pixels.");
   }else{
    require(std::abs(l-40.0)<=.03 && std::abs(r-(73.0+kTrailingPad))<=.03 &&
            std::abs(t-27.0)<=.03 && std::abs(b-(42.0+kTrailingPad))<=.03,
            "no_detached_ink_fit bridged a vertical midpoint gap on the bottom edge.");
   }
   ++bright_aa_cases;
  }
  std::printf("{\"event\":\"fitted_edge_refinement\",\"passed\":true,\"cases\":%u,\"coarse_grid_cases\":%u,\"scene_colour_controls\":%u,\"cleartype_cases\":%u,\"strict_cases\":%u,\"rotated_cases\":%u,\"exterior_cases\":%u,\"bright_aa_cases\":%u,\"worst_overhang_px\":%.4f,\"capture_used\":false,\"images_saved\":false}\n",
              cases,coarse,scene_controls,cleartype_cases,strict_cases,rotated_cases,exterior_cases,bright_aa_cases,worst);
  return 0;
 }catch(const std::exception& e){std::fprintf(stderr,"%s\n",e.what());return 1;}
}
