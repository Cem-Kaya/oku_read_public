#include "gpu_runtime.hpp"
#include "isolated_desktop.hpp"
#include <okuread/prototype/gpu.hpp>
#include <array>
#include <vector>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <stdexcept>
#include <string>

using namespace okuread::prototype;
namespace {
// What stands above the body.
enum Kind{
 Blend,   // one grey level between paper and ink
 Red,     // a pure red badge, whatever the text colours
 Orange,  // an orange badge, whatever the text colours
 Fringed, // four columns with the per-channel coverage of a two-pixel ClearType dot
 Surface, // a grey level over a strip of another hue than the measured background
 Shaded,  // a grey level over a strip at 47%: short of the midpoint, yet past a quarter
};
// Columns x0..x1-1 and rows y0..y1-1 at `level` percent of the way from paper
// to ink (40 is below the midpoint and above a quarter). All zero: nothing.
struct Shape{int x0,x1,y0,y1,level;};
// Detached marks above a body with no tall letter: three stems (rows 30..37,
// or a taller, wider body), plus what stands above them: a mark or a foreign
// shape, and for some cases a second one.
// rise: rows the top must stand above the top of the same word drawn without
// what stands above it; 0 when the fit must not change at all. Every other
// edge must be that word's edge, so the edge contract of a fit is measured
// here, never assumed.
// noise_row: a row of 18% pixels across the word, or 0.
// fringe: level of the row above the body across the whole word, as the
// anti-aliased top row of flat-topped letters, or 0. It is part of the word.
struct Case{const char* name;Shape mark;bool tall_body;int frame_top;int flags;int rise;int noise_row;Kind kind;Shape second;int fringe;};
struct Body{int width,bottom;};
Body body_of(const Case& item){return item.tall_body?Body{6,46}:Body{3,38};}
bool covers(const Shape& shape,int x,int y){return x>=shape.x0 && x<shape.x1 && y>=shape.y0 && y<shape.y1;}
// Coverage of red, green and blue in the four columns of a ClearType dot
// two pixels wide that starts one subpixel into its first pixel.
const int cleartype[4][3]{{0,0,11},{33,67,89},{100,100,89},{67,33,11}};
// Fits the word of one case, with or without what stands above its body.
gpu::OrientedFit fit_word(const Stream& stream,const Case& item,bool invert,bool marked){
 const int w=80,h=64;
 const Body stems=body_of(item);
 std::vector<unsigned char> pixels(size_t(w)*h*4,255);
 for(int y=0;y<h;++y)for(int x=0;x<w;++x){
  const bool body=y>=30 && y<stems.bottom && ((x>=20&&x<20+stems.width)||(x>=34&&x<34+stems.width)||(x>=48&&x<48+stems.width));
  const bool mark=marked && covers(item.mark,x,y),second=marked && covers(item.second,x,y);
  const bool top_row=item.fringe && y==29 && x>=20 && x<48+stems.width;
  const bool noise=item.noise_row && y==item.noise_row && x>=20 && x<51 && !mark;
  // Percent of the way from paper to ink, per channel in red, green, blue order.
  int cover[3]{};
  if(body)cover[0]=cover[1]=cover[2]=100;
  else if(mark && item.kind==Fringed)for(int c=0;c<3;++c)cover[c]=cleartype[x-item.mark.x0][c]*item.mark.level/100;
  else if(mark)cover[0]=cover[1]=cover[2]=item.mark.level;
  else if(second)cover[0]=cover[1]=cover[2]=item.second.level;
  else if(top_row)cover[0]=cover[1]=cover[2]=item.fringe;
  else if(noise)cover[0]=cover[1]=cover[2]=18;
  else if(item.kind==Shaded && y>=19 && y<30)cover[0]=cover[1]=cover[2]=47;
  const bool strip=item.kind==Surface && y>=19 && y<30;
  int rgb[3];for(int c=0;c<3;++c){const int paper=strip && c==2?60:255,value=paper-paper*cover[c]/100;rgb[c]=invert?255-value:value;}
  if(mark && item.kind==Red){rgb[0]=255;rgb[1]=0;rgb[2]=0;}
  if(mark && item.kind==Orange){rgb[0]=255;rgb[1]=160;rgb[2]=0;}
  const auto at=(size_t(y)*w+x)*4;for(int c=0;c<3;++c)pixels[at+c]=static_cast<unsigned char>(rgb[2-c]);
 }
 cudaArray_t array{};cudaSurfaceObject_t surface{};
 struct Release{const Stream& s;cudaArray_t& a;cudaSurfaceObject_t& p;~Release(){s.wait();if(p)cudaDestroySurfaceObject(p);if(a)cudaFreeArray(a);}}release{stream,array,surface};
 const cudaChannelFormatDesc format{8,8,8,8,cudaChannelFormatKindUnsigned};
 check(cudaMallocArray(&array,&format,w,h,cudaArraySurfaceLoadStore),"detached_mark_array");
 check(cudaMemcpy2DToArrayAsync(array,0,0,pixels.data(),w*4,w*4,h,cudaMemcpyHostToDevice,stream.get()),"detached_mark_upload");
 cudaResourceDesc resource{};resource.resType=cudaResourceTypeArray;resource.res.array.array=array;
 check(cudaCreateSurfaceObject(&surface,&resource),"detached_mark_surface");
 const gpu::Image image{surface,w,h,0,80,nullptr,0};
 gpu::Quad q{};const float top=float(item.frame_top);
 const float bottom_edge=float(stems.bottom+6);
 const std::array<float,8> box{4,top,76,top,76,bottom_edge,4,bottom_edge};std::copy(box.begin(),box.end(),q.xy);q.internalEdges=item.flags;
 gpu::Colors c{};c.valid=1;for(int j=0;j<3;++j){c.foreground[j]=invert?255:0;c.background[j]=invert?0:255;}
 DeviceBuffer<gpu::Quad> geometry;DeviceBuffer<gpu::Colors> colors;DeviceBuffer<gpu::OrientedFit> fits;HostBuffer<gpu::OrientedFit> host;
 check(cudaMemcpyAsync(geometry.reserve(1),&q,sizeof(q),cudaMemcpyHostToDevice,stream.get()),"detached_mark_geometry");
 check(cudaMemcpyAsync(colors.reserve(1),&c,sizeof(c),cudaMemcpyHostToDevice,stream.get()),"detached_mark_colors");
 gpu::InkFits(image,geometry.get(),geometry.get(),1,colors.get(),fits.reserve(1),stream.get());check(cudaGetLastError(),"detached_mark_kernel");
 check(cudaMemcpyAsync(host.reserve(1),fits.get(),sizeof(gpu::OrientedFit),cudaMemcpyDeviceToHost,stream.get()),"detached_mark_output");stream.wait();
 return *host.get();
}
void detached_marks(const Stream& stream){
 unsigned cases{},kept{},refused{};
 const int none=gpu::no_detached_ink_fit;
 const Case table[]{
  {"A solid dot three clear rows above the body was lost.",{20,23,25,27,100},false,14,0,5,0,Blend},
  {"A literal without detached marks acquired a dot.",{20,23,25,27,100},false,14,none,0,0,Blend},
  {"A solid mark beyond half the body height was adopted.",{20,23,22,24,100},false,14,0,0,0,Blend},
  {"A mark on the first frame row passed as a complete mark.",{20,23,25,27,100},false,25,0,0,0,Blend},
  {"A faint dot two clear rows above the body was lost.",{20,23,26,28,40},false,14,0,4,0,Blend},
  {"A literal without detached marks acquired a faint dot.",{20,23,26,28,40},false,14,none,0,0,Blend},
  {"A faint dot beyond half the body height was adopted.",{20,23,22,24,40},false,14,0,0,0,Blend},
  {"A faint mark on the first frame row was adopted.",{20,23,26,28,40},false,26,0,0,0,Blend},
  {"A faint shape taller than half the body was adopted.",{20,23,22,27,40},false,14,0,0,0,Blend},
  {"A faint mark joined to the body by one fringe row was lost.",{20,23,28,30,40},false,14,0,2,0,Blend},
  {"A faint rule line across the word was adopted as a mark.",{6,74,26,27,40},true,14,0,0,0,Blend},
  {"A solid rule line across the frame was adopted as a mark.",{0,80,26,27,100},true,14,0,0,0,Blend},
  {"A faint dot above a tall body was lost.",{20,26,25,27,40},true,14,0,5,0,Blend},
  {"A dot above the midpoint but off the core colour of bright text was lost.",{20,23,26,28,70},false,14,0,4,0,Blend},
  {"A faint blob in a noisy neighbourhood was adopted as a mark.",{20,23,26,28,40},false,14,0,0,25,Blend},
  {"A faint blob with noise in its own rows was adopted as a mark.",{20,23,26,28,40},false,14,0,0,27,Blend},
  // A rule segment that ends inside the frame is retained ink, and light
  // enough beside a large body: only its length tells it from an accent.
  {"A solid rule segment above the body was adopted as a mark.",{10,60,25,26,100},true,14,0,0,0,Blend},
  {"A short solid rule segment above the body was adopted as a mark.",{20,42,25,26,100},true,14,0,0,0,Blend},
  {"A faint rule segment above the body was adopted as a mark.",{20,45,26,27,40},true,14,0,0,0,Blend},
  {"A solid accent as wide as a letter above a tall body was lost.",{20,32,25,26,100},true,14,0,5,0,Blend},
  // A badge is compact and close like a dot, but not in the word's colours.
  // Red is ink for dark text and a faint mark for bright text; orange is the
  // other way round.
  {"A red badge above the body was adopted as a mark.",{20,23,25,27,100},false,14,0,0,0,Red},
  {"An orange badge above the body was adopted as a mark.",{20,23,26,28,100},false,14,0,0,0,Orange},
  {"A dot with ClearType colour fringes was lost.",{19,23,25,27,100},false,14,0,5,0,Fringed},
  {"A faint dot with ClearType colour fringes was lost.",{19,23,26,28,45},false,14,0,4,0,Fringed},
  // The surface under one word can differ from the background measured for
  // it: the rows above this body are saturated yellow under dark text and
  // saturated blue under bright text, both too close to the background in
  // luma to count as ink or noise. The dot is a blend of that surface and
  // the foreground, not of the measured background and the foreground.
  {"A faint dot on a surface of another hue than the measured background was lost.",{20,23,26,28,40},false,14,0,4,0,Surface},
  // The measured background can also be far lighter than the surface under
  // one word. A patch of that surface just past the measured midpoint is
  // retained ink, compact and close like a dot, and on the line from the
  // surface to the foreground; but it hardly leaves the surface above it.
  {"A patch of the surface under the word was adopted as a mark.",{20,23,25,27,52},false,14,0,0,0,Shaded},
  // A solid mark is judged on its own rows. Two dots span the word, so the
  // columns under them hold the whole anti-aliased top row of the body: one
  // run far longer than a mark may be, were it read as the mark. The word
  // without its dots already has that row as its top, one row above the
  // stems, so the dots stand four rows above it. At 70% the row is ink for
  // dark text and off the core colour of bright text.
  {"Solid dots above a body with an anti-aliased top row were lost.",{20,23,25,27,100},false,14,0,4,0,Blend,{48,51,25,27,100},40},
  {"Solid dots above a body whose top row is past the midpoint were lost.",{20,23,25,27,100},false,14,0,4,0,Blend,{48,51,25,27,100},70},
  {"Faint dots above a body with an anti-aliased top row were lost.",{20,23,25,27,40},false,14,0,4,0,Blend,{48,51,25,27,40},40},
  // Nothing between a mark and its body is skipped over. The segment is too
  // heavy to be detached ink and the line belongs to no word; the dot beyond
  // either is not this word's.
  {"A solid dot beyond a heavy rule segment was adopted as a mark.",{20,23,22,24,100},true,14,0,0,0,Blend,{10,60,26,28,100}},
  {"A solid dot beyond a rule line across the frame was adopted as a mark.",{20,23,22,24,100},true,14,0,0,0,Blend,{0,80,26,27,100}},
  {"A faint dot beyond a rule line across the frame was adopted as a mark.",{20,23,22,24,40},true,14,0,0,0,Blend,{0,80,26,27,100}},
 };
 const auto fitted=[](const gpu::OrientedFit& fit){return fit.fitted && fit.propagationComplete && fit.reason==gpu::OrientedFitReason::Fitted;};
 for(int invert=0;invert<2;++invert)for(const auto& item:table){
  const auto fail=[&](const char* message){throw std::runtime_error(std::string(message)+(invert?" (bright text: ":" (dark text: ")+item.name+")");};
  // The same word without what stands above it gives every edge its place.
  const auto bare=fit_word(stream,item,invert!=0,false);
  if(!fitted(bare))fail("The word without its mark lost its fit.");
  const Body stems=body_of(item);
  const double left=16,right=44+stems.width,top=30-item.frame_top,bottom=stems.bottom-item.frame_top;
  if(!(bare.u0<=left+.01 && bare.u0>=left-1.01 && bare.u1>=right-.01 && bare.u1<=right+1.01 &&
       bare.v0<=top+.01 && bare.v0>=top-1.01 && bare.v1>=bottom-.01 && bare.v1<=bottom+1.01))
   fail("The word without its mark was not fitted to its body.");
  const auto fit=fit_word(stream,item,invert!=0,true);
  if(!fitted(fit))fail("A detached-mark control lost its fit.");
  if(std::abs(bare.v0-fit.v0-item.rise)>.01){
   std::fprintf(stderr,"top %.4f, without the mark %.4f, expected rise %d\n",fit.v0,bare.v0,item.rise);
   throw std::runtime_error(std::string(item.name)+(invert?" (bright text)":" (dark text)"));
  }
  if(std::abs(fit.v1-bare.v1)>.01 || std::abs(fit.u0-bare.u0)>.01 || std::abs(fit.u1-bare.u1)>.01)fail("A detached mark moved an edge other than the top.");
  ++cases;if(item.rise)++kept;else ++refused;
 }
 std::printf("{\"event\":\"detached_mark_contract\",\"passed\":true,\"cases\":%u,\"kept\":%u,\"refused\":%u,\"capture_used\":false,\"images_saved\":false}\n",cases,kept,refused);
}
}
int main(){
 if(!on_isolated_test_desktop())return 77;
 try{
  select_device(0);Stream stream;detached_marks(stream);return 0;
 }catch(const std::exception& e){std::fprintf(stderr,"%s\n",e.what());return 1;}
}
