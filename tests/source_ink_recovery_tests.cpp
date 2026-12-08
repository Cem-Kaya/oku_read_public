#include "gpu_runtime.hpp"
#include "isolated_desktop.hpp"
#include <okuread/prototype/gpu.hpp>
#include <array>
#include <vector>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <cstdio>

using namespace okuread::prototype;
void require(bool value,const char* message){if(!value)throw std::runtime_error(message);}
bool equal(const gpu::OrientedFit& a,const gpu::OrientedFit& b){
 return a.u0==b.u0 && a.u1==b.u1 && a.v0==b.v0 && a.v1==b.v1 && a.fitted==b.fitted && a.reason==b.reason && a.propagationComplete==b.propagationComplete;
}
void outlined_source(const Stream& stream){
 unsigned checked{};
 for(int scale:{1,2,3})for(int style=0;style<5;++style){
  const int w=180*scale,h=80*scale;
  std::vector<unsigned char> pixels(size_t(w)*h*4,255);
  for(int y=0;y<h;++y)for(int x=0;x<w;++x){
   const int u=x/scale,v=y/scale;
   const bool outer=v>=18 && v<62 && ((u>=20 && u<44)||(u>=70 && u<94)||(u>=120 && u<144));
   const bool core=style==4?(v>=22 && v<58 && ((u>=24 && u<40)||(u>=74 && u<90)||(u>=124 && u<140))):
       (v>=24 && v<56 && ((u>=28 && u<36)||(u>=78 && u<86)||(u>=128 && u<136)));
   int value=style==2?255:205;
   if(outer)value=style==4?250:24;
   if(core)value=style==0 || style==3?250:style==4?24:value;
   // An unoutlined highlight cannot replace ordinary dark source ink.
   if(style==1 && u>=152 && u<166 && v>=8 && v<16)value=250;
   if(style==3 && outer && !core)value=205;
   const auto at=(size_t(y)*w+x)*4;
   for(int c=0;c<3;++c)pixels[at+c]=static_cast<unsigned char>(value);
  }
  cudaArray_t array{};cudaSurfaceObject_t surface{};
  struct Release{const Stream& s;cudaArray_t& a;cudaSurfaceObject_t& p;~Release(){s.wait();if(p)cudaDestroySurfaceObject(p);if(a)cudaFreeArray(a);}}release{stream,array,surface};
  const cudaChannelFormatDesc format{8,8,8,8,cudaChannelFormatKindUnsigned};
  check(cudaMallocArray(&array,&format,w,h,cudaArraySurfaceLoadStore),"outlined_source_array");
  check(cudaMemcpy2DToArrayAsync(array,0,0,pixels.data(),w*4,w*4,h,cudaMemcpyHostToDevice,stream.get()),"outlined_source_upload");
  cudaResourceDesc resource{};resource.resType=cudaResourceTypeArray;resource.res.array.array=array;
  check(cudaCreateSurfaceObject(&surface,&resource),"outlined_source_surface");
  const gpu::Image image{surface,w,h,0,80,nullptr,0};
  gpu::Quad q;const std::array<float,8> box{float(5*scale),float(5*scale),float(175*scale),float(5*scale),float(175*scale),float(75*scale),float(5*scale),float(75*scale)};
  std::copy(box.begin(),box.end(),q.xy);
  DeviceBuffer<gpu::Quad> geometry;DeviceBuffer<gpu::Colors> colors;DeviceBuffer<gpu::OrientedFit> fits;
  HostBuffer<gpu::Colors> measured;HostBuffer<gpu::OrientedFit> fitted;
  check(cudaMemcpyAsync(geometry.reserve(1),&q,sizeof(q),cudaMemcpyHostToDevice,stream.get()),"outlined_source_geometry");
  gpu::LineColors(image,geometry.get(),1,colors.reserve(1),stream.get());
  gpu::InkFits(image,geometry.get(),geometry.get(),1,colors.get(),fits.reserve(1),stream.get());
  check(cudaMemcpyAsync(measured.reserve(1),colors.get(),sizeof(gpu::Colors),cudaMemcpyDeviceToHost,stream.get()),"outlined_source_palette");
  check(cudaMemcpyAsync(fitted.reserve(1),fits.get(),sizeof(gpu::OrientedFit),cudaMemcpyDeviceToHost,stream.get()),"outlined_source_fit");stream.wait();
  const auto& c=*measured.get();require(c.valid==1,"Generated source lost its palette.");
  if(style==0){
   for(int channel=0;channel<3;++channel)require(c.foreground[channel]==250 && c.background[channel]==205,"The outline replaced the light glyph core or its measured surface.");
   require(c.has_outline==1 && c.outline_width>=1 && c.outline_width<=3,"Outlined light glyph did not record its dark outline.");
   for(int channel=0;channel<3;++channel)require(c.outline[channel]<=40,"Recorded outline colour did not match the dark rim.");
   const auto& fit=*fitted.get();require(fit.fitted && fit.propagationComplete,"Outlined source did not obtain a complete fit.");
   const double tolerance=2*scale;
   require(std::abs(fit.u0-23*scale)<=tolerance && std::abs(fit.u1-131*scale)<=tolerance &&
           std::abs(fit.v0-19*scale)<=tolerance && std::abs(fit.v1-51*scale)<=tolerance,"Outlined source fitted the surface or a partial letter.");
  }else if(style==1 || style==2 || style==4){
   for(int channel=0;channel<3;++channel)require(c.foreground[channel]==24,"A highlight, white paper or inverse outline changed dark text.");
   require(c.has_outline==0,"Unoutlined dark text or inverse outline acquired a false dark outline.");
  }else{
   for(int channel=0;channel<3;++channel)require(c.foreground[channel]==250 && c.background[channel]==205,"Unoutlined light text acquired a manufactured dark rim.");
   require(c.has_outline==0,"Unoutlined light text acquired a false dark outline.");
  }
  ++checked;
 }
 // Additional colour-rescue and outline-specificity controls:
 // 0: white core with anti-aliased midtone dark rim on grey wall -> rescues white core + matched dark outline.
 // 1: chromatic red core with black outline on blue sky -> rescues red core + sky bg + black outline + complete fit.
 // 2: plain white text on dark-mode UI background -> never fabricates an outline.
 for(int extra=0;extra<3;++extra){
  const int w=200,h=90;
  std::vector<unsigned char> pixels(size_t(w)*h*4,255);
  for(int y=0;y<h;++y)for(int x=0;x<w;++x){
   const bool outer=y>=20 && y<70 && ((x>=24 && x<48)||(x>=80 && x<104)||(x>=136 && x<160));
   const bool core=y>=23 && y<67 && ((x>=27 && x<45)||(x>=83 && x<101)||(x>=139 && x<157));
   int rgb[3]{168,168,168};
   if(extra==0){
    if(outer){rgb[0]=rgb[1]=rgb[2]=56;}
    if(core){rgb[0]=rgb[1]=rgb[2]=248;}
   }else if(extra==1){
    rgb[0]=76;rgb[1]=176;rgb[2]=208; // blue sky
    if(outer){rgb[0]=rgb[1]=rgb[2]=16;} // black outline
    if(core){rgb[0]=156;rgb[1]=14;rgb[2]=16;} // chromatic red fill
   }else{
    rgb[0]=rgb[1]=rgb[2]=22; // dark-mode UI surface
    if(core){rgb[0]=rgb[1]=rgb[2]=242;} // plain white UI text
   }
   const auto at=(size_t(y)*w+x)*4;
   pixels[at+0]=static_cast<unsigned char>(rgb[2]);
   pixels[at+1]=static_cast<unsigned char>(rgb[1]);
   pixels[at+2]=static_cast<unsigned char>(rgb[0]);
   pixels[at+3]=255;
  }
  cudaArray_t array{};cudaSurfaceObject_t surface{};
  struct Release{const Stream& s;cudaArray_t& a;cudaSurfaceObject_t& p;~Release(){s.wait();if(p)cudaDestroySurfaceObject(p);if(a)cudaFreeArray(a);}}release{stream,array,surface};
  const cudaChannelFormatDesc format{8,8,8,8,cudaChannelFormatKindUnsigned};
  check(cudaMallocArray(&array,&format,w,h,cudaArraySurfaceLoadStore),"extra_outlined_array");
  check(cudaMemcpy2DToArrayAsync(array,0,0,pixels.data(),w*4,w*4,h,cudaMemcpyHostToDevice,stream.get()),"extra_outlined_upload");
  cudaResourceDesc resource{};resource.resType=cudaResourceTypeArray;resource.res.array.array=array;
  check(cudaCreateSurfaceObject(&surface,&resource),"extra_outlined_surface");
  const gpu::Image image{surface,w,h,0,80,nullptr,0};
  gpu::Quad q{};const std::array<float,8> box{6,6,194,6,194,84,6,84};
  std::copy(box.begin(),box.end(),q.xy);
  DeviceBuffer<gpu::Quad> geometry;DeviceBuffer<gpu::Colors> colors;DeviceBuffer<gpu::OrientedFit> fits;
  HostBuffer<gpu::Colors> measured;HostBuffer<gpu::OrientedFit> fitted;
  check(cudaMemcpyAsync(geometry.reserve(1),&q,sizeof(q),cudaMemcpyHostToDevice,stream.get()),"extra_outlined_geometry");
  gpu::LineColors(image,geometry.get(),1,colors.reserve(1),stream.get());
  gpu::InkFits(image,geometry.get(),geometry.get(),1,colors.get(),fits.reserve(1),stream.get());
  check(cudaMemcpyAsync(measured.reserve(1),colors.get(),sizeof(gpu::Colors),cudaMemcpyDeviceToHost,stream.get()),"extra_outlined_palette");
  check(cudaMemcpyAsync(fitted.reserve(1),fits.get(),sizeof(gpu::OrientedFit),cudaMemcpyDeviceToHost,stream.get()),"extra_outlined_fit");stream.wait();
  const auto& c=*measured.get();const auto& fit=*fitted.get();
  require(c.valid==1,"Extra outlined control lost its palette.");
  if(extra==0){
   for(int ch=0;ch<3;++ch)require(c.foreground[ch]>=230 && c.outline[ch]<=70,"Midtone-rimmed white caption lost its white core or dark rim.");
   require(c.has_outline==1 && c.outline_width>=1 && c.outline_width<=4 && fit.fitted,"Midtone-rimmed white caption did not fit or record outline.");
  }else if(extra==1){
   require(c.foreground[0]>=150 && c.foreground[1]<=35 && c.foreground[2]<=35,"Chromatic outlined title did not rescue its red core.");
   require(c.background[2]>=170 && c.has_outline==1 && c.outline_width>=1 && c.outline_width<=4,"Chromatic outlined title lost its sky background or outline.");
   for(int ch=0;ch<3;++ch)require(c.outline[ch]<=40,"Chromatic outlined title did not record its black outline.");
   require(fit.fitted && fit.propagationComplete && fit.reason==gpu::OrientedFitReason::Fitted,"Chromatic outlined title did not obtain a fitted red-core box.");
  }else{
   for(int ch=0;ch<3;++ch)require(c.foreground[ch]>=220 && c.background[ch]<=40,"Dark-mode UI text changed its palette.");
   require(c.has_outline==0,"Dark-mode white UI text acquired a spurious outline.");
  }
  ++checked;
 }
 std::printf("{\"event\":\"outlined_source_palette\",\"passed\":true,\"cases\":%u,\"own_source_pixels\":true,\"capture_used\":false}\n",checked);
}
int main(){
 if(!on_isolated_test_desktop())return 77;
 try{
  select_device(0);Stream stream;unsigned cases{},recovered{},refused{},unchanged{},accents{};
  for(int invert=0;invert<2;++invert)for(int scale:{1,2,3})for(float fraction:{0.F,.125F})for(int mode=0;mode<11;++mode){
   if(mode==7 && scale!=1)continue;
   const int w=90*scale,h=64*scale,mx=9,my=7,iw=w+2*mx,ih=h+2*my;
   std::vector<unsigned char> pixels(size_t(iw)*ih*4,255);
   for(int y=0;y<ih;++y)for(int x=0;x<iw;++x){
    const int u=x-mx,v=y-my;const bool within=u>=0&&v>=0&&u<w&&v<h;
    bool body=within && v>=15*scale&&v<45*scale && ((u>=10*scale&&u<18*scale)||(u>=30*scale&&u<38*scale)||(u>=50*scale&&u<58*scale));
    if(mode==6)body=within && ((v>=12*scale&&v<22*scale)||(v>=42*scale&&v<52*scale)) && u>=10*scale&&u<58*scale;
    const bool accent=mode==3 && within && u>=13*scale&&u<16*scale && v>=5*scale&&v<8*scale;
    const bool tiny=mode==7 && u==14 && v==13;
    const bool highlight=mode==8 && u==43*scale && v==55*scale;
    bool noise=mode!=0 && within && u>=40*scale&&u<48*scale && v<(mode==7?5:8)*scale;
    if(mode==2 || mode==4)noise=within && u>=23*scale&&u<25*scale && v<(mode==2?32:15)*scale;
    if(mode==9)noise=within && u>=85*scale && v>=25*scale && v<33*scale;
    if(mode==10)noise=within && u>=40*scale && u<48*scale && v>=50*scale;
    int rgb[3]{0,0,0};if(noise){rgb[0]=rgb[1]=255;}if(body||accent||tiny||highlight)rgb[0]=rgb[1]=rgb[2]=255;
    const auto i=(size_t(y)*iw+x)*4;for(int c=0;c<3;++c)pixels[i+c]=static_cast<unsigned char>(invert?255-rgb[2-c]:rgb[2-c]);pixels[i+3]=255;
   }
   cudaArray_t array{};cudaSurfaceObject_t surface{};
   struct Release{const Stream& s;cudaArray_t& a;cudaSurfaceObject_t& p;~Release(){s.wait();if(p)cudaDestroySurfaceObject(p);if(a)cudaFreeArray(a);}}release{stream,array,surface};
   const cudaChannelFormatDesc format{8,8,8,8,cudaChannelFormatKindUnsigned};
   check(cudaMallocArray(&array,&format,iw,ih,cudaArraySurfaceLoadStore),"band_contract_array");
   check(cudaMemcpy2DToArrayAsync(array,0,0,pixels.data(),iw*4,iw*4,ih,cudaMemcpyHostToDevice,stream.get()),"band_contract_generated_upload");
   cudaResourceDesc resource{};resource.resType=cudaResourceTypeArray;resource.res.array.array=array;check(cudaCreateSurfaceObject(&surface,&resource),"band_contract_surface");
   const gpu::Image image{surface,iw,ih,0,80,nullptr,0};gpu::Quad q{};
   const std::array<float,8> xy{mx+fraction,my+fraction,mx+w+fraction,my+fraction,mx+w+fraction,my+h+fraction,mx+fraction,my+h+fraction};std::copy(xy.begin(),xy.end(),q.xy);
   gpu::Colors c{};c.valid=1;for(int j=0;j<3;++j){c.foreground[j]=invert?0:255;c.background[j]=invert?255:0;}
   if(mode==5)for(int j=0;j<3;++j)c.foreground[j]=invert?35:220;
   DeviceBuffer<gpu::Quad> geometry,detected;DeviceBuffer<gpu::Colors> colors;DeviceBuffer<gpu::OrientedFit> fits;HostBuffer<gpu::OrientedFit> host;
   geometry.reserve(1);detected.reserve(1);colors.reserve(1);fits.reserve(1);host.reserve(1);
   check(cudaMemcpyAsync(colors.get(),&c,sizeof(c),cudaMemcpyHostToDevice,stream.get()),"band_contract_colors");
   auto source=q;if(mode==9){source.xy[0]=source.xy[6]=mx+8*scale+fraction;source.xy[2]=source.xy[4]=mx+60*scale+fraction;}
   check(cudaMemcpyAsync(detected.get(),&source,sizeof(source),cudaMemcpyHostToDevice,stream.get()),"band_contract_detected");
   const auto run=[&](int flags){
    q.internalEdges=flags;check(cudaMemcpyAsync(geometry.get(),&q,sizeof(q),cudaMemcpyHostToDevice,stream.get()),"band_contract_geometry");
    gpu::InkFits(image,geometry.get(),detected.get(),1,colors.get(),fits.get(),stream.get());check(cudaGetLastError(),"band_contract_kernel");
    check(cudaMemcpyAsync(host.get(),fits.get(),sizeof(gpu::OrientedFit),cudaMemcpyDeviceToHost,stream.get()),"band_contract_numeric_output");stream.wait();return *host.get();
   };
   const auto original=run(0);
   require(equal(original,run(gpu::foreground_band_fit)),"Band-only flag bypassed explicit foreground sampling.");
   const auto retry=run(gpu::foreground_band_fit|gpu::strict_foreground_fit);
   if(mode==0){require(original.fitted && equal(original,retry),"Clean glyphs changed under retry.");++unchanged;}
   else if(mode==1 || mode==3 || mode==7 || mode==8 || mode==9 || mode==10){
    require(!original.fitted && original.reason==gpu::OrientedFitReason::UnanchoredInk,"Positive control did not exercise the original edge rejection.");
    require(retry.fitted && retry.propagationComplete && retry.reason==gpu::OrientedFitReason::Fitted,"Exterior scene color still vetoed the complete foreground fit.");
    const double tolerance=scale+1;
    require(std::abs(retry.u0-10*scale)<=tolerance && std::abs(retry.u1-58*scale)<=tolerance,"Recovery stretched into unrelated horizontal content.");
    require(std::abs(retry.v1-45*scale)<=tolerance,"Recovery stretched into unrelated vertical content.");
    if(mode==3){require(std::abs(retry.v0-5*scale)<=tolerance,"A detached foreground accent was lost.");++accents;}
    else if(mode==7){require(std::abs(retry.v0-13)<=tolerance,"A small adjacent foreground dot was lost.");++accents;}
    else require(std::abs(retry.v0-15*scale)<=tolerance,"Recovery retained scene ink above the letters.");
    ++recovered;
   }else{
    require(!retry.fitted,"Overlapping colored stroke, unsupported palette or ambiguous bands acquired a fit.");++refused;
   }
   ++cases;
  }
  outlined_source(stream);
  {
   // GPU stroke thickness measurement: 2*inkArea/inkEdges*sampleStep must
   // clearly separate thin (2 px) vs bold (8 px) vertical strokes.
   const int w=180,h=80;
   double measured_sw[2]{};
   for(int kind=0;kind<6;++kind){
    const int bar=kind==0?2:(kind==1?8:12);
    std::vector<unsigned char> pixels(size_t(w)*h*4,255);
    for(int y=16;y<(kind==4?37:64);++y)for(int x=0;x<w;++x){
     const bool stroke=(kind==3 && x>=20 && x<137) || (x>=20 && x<20+bar)||(x>=55 && x<55+bar)||(x>=90 && x<90+bar)||(x>=125 && x<125+bar);
     if(!stroke)continue;
     const auto at=(size_t(y)*w+x)*4;for(int c=0;c<3;++c)pixels[at+c]=kind==4 && c==2 ? 180 : (kind==2 && (x-20)%35>=3 ? 64 : 16);
    }
    cudaArray_t array{};cudaSurfaceObject_t surface{};
    struct Release{const Stream& s;cudaArray_t& a;cudaSurfaceObject_t& p;~Release(){s.wait();if(p)cudaDestroySurfaceObject(p);if(a)cudaFreeArray(a);}}release{stream,array,surface};
    const cudaChannelFormatDesc format{8,8,8,8,cudaChannelFormatKindUnsigned};
    check(cudaMallocArray(&array,&format,w,h,cudaArraySurfaceLoadStore),"stroke_test_array");
    check(cudaMemcpy2DToArrayAsync(array,0,0,pixels.data(),w*4,w*4,h,cudaMemcpyHostToDevice,stream.get()),"stroke_test_upload");
    cudaResourceDesc resource{};resource.resType=cudaResourceTypeArray;resource.res.array.array=array;
    check(cudaCreateSurfaceObject(&surface,&resource),"stroke_test_surface");
    const gpu::Image image{surface,w,h,0,80,nullptr,0};
    gpu::Quad q{};const std::array<float,8> box{5,5,175,5,175,75,5,75};std::copy(box.begin(),box.end(),q.xy);
    q.internalEdges=4<<8;
    gpu::Colors c{};c.valid=1;c.has_outline=kind==4;c.outline_width=c.has_outline;
    if(kind==4)for(auto& ch:c.outline)ch=100;
    for(int ch=0;ch<3;++ch){c.foreground[ch]=16;c.background[ch]=255;}
    if(kind==4)c.foreground[0]=180;
    if(kind==5){
     c.has_outline=1;c.outline_width=2;
     for(auto& ch:c.outline)ch=196;
    }
    DeviceBuffer<gpu::Quad> dq;DeviceBuffer<gpu::Colors> dc;DeviceBuffer<gpu::OrientedFit> df;HostBuffer<gpu::OrientedFit> hf;
    check(cudaMemcpyAsync(dq.reserve(1),&q,sizeof(q),cudaMemcpyHostToDevice,stream.get()),"stroke_q");
    check(cudaMemcpyAsync(dc.reserve(1),&c,sizeof(c),cudaMemcpyHostToDevice,stream.get()),"stroke_c");
    gpu::InkFits(image,dq.get(),dq.get(),1,dc.get(),df.reserve(1),stream.get());
    check(cudaMemcpyAsync(hf.reserve(1),df.get(),sizeof(gpu::OrientedFit),cudaMemcpyDeviceToHost,stream.get()),"stroke_f");stream.wait();
    const auto fit=*hf.get();
    // A trial fit saves geometry evidence but performs no display growth. The
    // selected pass must reproduce every measurement and the cover must use it.
    DeviceBuffer<unsigned> pool;
    q.componentRoot=0;q.validWidth=8192;
    check(cudaMemcpyAsync(dq.get(),&q,sizeof(q),cudaMemcpyHostToDevice,stream.get()),"shared_mask_quad");
    gpu::InkFits(image,dq.get(),dq.get(),1,dc.get(),df.get(),stream.get(),pool.reserve(q.validWidth));
    check(cudaMemcpyAsync(hf.get(),df.get(),sizeof(fit),cudaMemcpyDeviceToHost,stream.get()),"shared_mask_pending");
    stream.wait();
    require(hf.get()->maskOffset==0 && !hf.get()->coreRgb && !hf.get()->inkArea,"Speculative fit measured its own mask.");
    gpu::FinishInkFits(image,dq.get(),1,dc.get(),df.get(),pool.get(),stream.get());
    check(cudaMemcpyAsync(hf.get(),df.get(),sizeof(fit),cudaMemcpyDeviceToHost,stream.get()),"shared_mask_selected");
    stream.wait();
    const auto& final=*hf.get();
    require(equal(fit,final) && fit.inkArea==final.inkArea && fit.inkEdges==final.inkEdges &&
            fit.sampleStep==final.sampleStep && fit.coreRgb==final.coreRgb && fit.rimRgb==final.rimRgb &&
            std::memcmp(&fit.letters,&final.letters,sizeof(fit.letters))==0,"Selected mask changed a measurement.");
    if(kind==4){
     q.componentRoot=-2;q.validWidth=0;
     check(cudaMemcpyAsync(dq.get(),&q,sizeof(q),cudaMemcpyHostToDevice,stream.get()),"overflow_mask_quad");
     gpu::InkFits(image,dq.get(),dq.get(),1,dc.get(),df.get(),stream.get(),pool.get());
     check(cudaMemcpyAsync(hf.get(),df.get(),sizeof(fit),cudaMemcpyDeviceToHost,stream.get()),"overflow_mask_pending");
     stream.wait();
     require(hf.get()->maskOffset==-2 && !hf.get()->inkArea && !hf.get()->coreRgb,
             "Over-budget speculative fit performed a second measurement.");
    }
    if(kind==2){
     const gpu::InkMaskRequest request{15,14,130,52,8,0,0,0,0};
     DeviceBuffer<gpu::InkMaskRequest> dr;DeviceBuffer<unsigned char> scratch,record;
     check(cudaMemcpyAsync(dr.reserve(1),&request,sizeof(request),cudaMemcpyHostToDevice,stream.get()),"shared_cover_request");
     const int stride=(request.width+7)/8;
     const int columns=(request.width+request.cell-1)/request.cell,rows=(request.height+request.cell-1)/request.cell;
     const int bytes=gpu::ink_mask_header+stride*request.height+3*columns*rows;
     gpu::InkMasks(image,dr.get(),1,dc.get(),scratch.reserve(130*52),record.reserve(bytes),stream.get(),pool.get());
     std::vector<unsigned char> raw(bytes);
     check(cudaMemcpyAsync(raw.data(),record.get(),raw.size(),cudaMemcpyDeviceToHost,stream.get()),"shared_cover_result");
     stream.wait();
     const auto covered=[&](int x,int y){x-=request.x;y-=request.y;return (raw[gpu::ink_mask_header+y*stride+x/8]>>(x%8))&1u;};
     require(raw[5]==1 && covered(26,40) && !covered(31,40),
             "Cover independently reseeded the weak tail beyond the measured core.");
    }
    require(fit.fitted && fit.inkArea>0 && fit.inkEdges>0 && fit.sampleStep==1,"GPU stroke measurement produced empty stats.");
    if(kind==2){
     require(fit.coreRgb==0x1101010 && fit.inkArea==4*7*48 && fit.letters.count==4,
             "Seeded display core crossed its four-cell growth bound or lost a letter.");
    }else if(kind==3){
     require(!fit.coreRgb && fit.inkArea==117*48,"A leaking solid region replaced the original measurement.");
    }else if(kind==4){
     require(fit.coreRgb && fit.letters.count==4,"Small outlined cores lost their four letter bands.");
    }else if(kind==5){
     require(!fit.coreRgb && fit.inkArea==4*12*48,"A shadow close to the paper replaced the original weight measurement.");
    }else measured_sw[kind]=(2.0*fit.inkArea/fit.inkEdges)*fit.sampleStep;
   }
   require(measured_sw[0]>1.5 && measured_sw[0]<2.5 && measured_sw[1]>6.0 && measured_sw[1]<8.5 && measured_sw[1]>measured_sw[0]*2.5,
           "GPU stroke thickness measurement did not separate thin and thick strokes.");
  }
  std::printf("{\"event\":\"foreground_band_contract\",\"passed\":true,\"cases\":%u,\"recovered\":%u,\"refused\":%u,\"unchanged\":%u,\"accent_controls\":%u,\"capture_used\":false,\"images_saved\":false}\n",cases,recovered,refused,unchanged,accents);return 0;
 }catch(const std::exception& e){std::fprintf(stderr,"%s\n",e.what());return 1;}
}
