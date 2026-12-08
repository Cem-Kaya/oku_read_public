#include "gpu_runtime.hpp"
#include "isolated_desktop.hpp"
#include "peripheral_ink.hpp"
#include <array>
#include <vector>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>

using namespace okuread::prototype;
namespace {
unsigned cases{},positive{},negative{},accent{},guards{},boundary_refusals{};
void require(bool value,const char* message){if(!value)throw std::runtime_error(message);}
void authority_contract(){
    for(const auto text:{"for","maybe","computer","81","STRUCTURE"})
        require(!source_detached_marks(text),"Plain ASCII acquired a detached neighbouring stroke.");
    for(const auto text:{"his","family","j","a.b","a_b","\xc4\xb0","\xc3\xa9",""})
        require(source_detached_marks(text),"A possible real dot/accent was excluded.");
    Word word;word.geometry_valid=true;word.confidence=.99F;
    gpu::Colors color;color.valid=1;
    gpu::OrientedFit fit;fit.propagationComplete=1;fit.reason=gpu::OrientedFitReason::UnanchoredInk;
    require(can_retry_peripheral_ink(word,color,fit,fit),"Eligible complete refusal did not enter peripheral retry.");++guards;
    {auto primary=word;primary.geometry_valid=false;primary.independently_qualified_rectangle=true;
     require(can_retry_peripheral_ink(primary,color,fit,fit),"A refused optional ribbon erased independent rectangle authority.");++guards;
     primary.from_curve=true;
     require(!can_retry_peripheral_ink(primary,color,fit,fit),"A warped word acquired rectangle retry authority.");++guards;}
    {auto fallback=word;fallback.geometry_valid=false;fallback.reading_fallback=true;fallback.independently_qualified_rectangle=true;
     require(can_retry_peripheral_ink(fallback,color,fit,fit),"An independently recognized flat fallback lost complete-fit retry authority.");++guards;
     fallback.independently_qualified_rectangle=false;
     require(!can_retry_peripheral_ink(fallback,color,fit,fit),"A fallback without rectangle authority entered retry.");++guards;
     fallback.geometry_valid=true;
     require(!can_retry_peripheral_ink(fallback,color,fit,fit),"A fallback bypassed its independent rectangle requirement.");++guards;}
    for(int stage=0;stage<2;++stage)for(int reason=0;reason<7;++reason)for(int complete=0;complete<2;++complete)for(int fitted=0;fitted<2;++fitted){
        auto altered=fit;altered.reason=static_cast<gpu::OrientedFitReason>(reason);altered.propagationComplete=complete;altered.fitted=fitted;
        const bool expected=reason==2 && complete==1 && fitted==0;
        require(can_retry_peripheral_ink(word,color,stage?fit:altered,stage?altered:fit)==expected,"Incomplete, successful or other refused fit acquired retry authority.");++guards;
    }
    for(int mode=0;mode<8;++mode){auto w=word;auto c=color;
        if(mode==0)w.from_curve=true;if(mode==1)w.reading_fallback=true;if(mode==2)w.needs_verification=true;
        if(mode==3)w.geometry_valid=false;if(mode==4)w.confidence=.799F;if(mode==5)w.confidence=std::numeric_limits<float>::quiet_NaN();
        if(mode==6)c.valid=0;if(mode==7)c.valid=2;
        require(!can_retry_peripheral_ink(w,c,fit,fit),"Unqualified word acquired peripheral retry authority.");++guards;
    }
}
void pixel_case(const Stream& stream,int palette,int scale,float phase,int degrees,int mode){
    const double angle=degrees*3.14159265358979323846/180.,cs=std::cos(angle),sn=std::sin(angle);
    const int w=100*scale,h=80*scale,margin=12;
    const int iw=static_cast<int>(std::ceil(std::abs(cs)*w+std::abs(sn)*h))+2*margin+2;
    const int ih=static_cast<int>(std::ceil(std::abs(sn)*w+std::abs(cs)*h))+2*margin+2;
    const double ox=margin+(sn>0?sn*h:0)+phase,oy=margin+(sn<0?-sn*w:0)+phase;
    std::array<int,3> fg=palette==0?std::array{245,225,85}:palette==1?std::array{255,255,255}:std::array{0,0,0};
    std::array<int,3> bg=palette==2?std::array{255,255,255}:std::array{0,0,0};
    const std::array<int,3> foreign=palette==2?std::array{90,90,90}:std::array{170,170,170};
    if(mode==12){fg={90,90,90};bg={70,70,70};}
    const double top=16.*scale,bottom=mode==16?top+8.:56.*scale;
    std::vector<unsigned char> pixels(static_cast<size_t>(iw)*ih*4);
    for(int y=0;y<ih;++y)for(int x=0;x<iw;++x){
        const double dx=x+.5-ox,dy=y+.5-oy,u=(dx*cs+dy*sn)/scale,v=(-dx*sn+dy*cs)/scale;
        int glyph=-1;for(int j=0;j<4;++j){const double start=10.+20*j;if(u>=start && u<start+8 && v>=top/scale && v<bottom/scale)glyph=j;}
        auto color=bg;if(glyph>=0)color=fg;
        if(((mode==7 || mode==19) && glyph==0)||(mode==8 && glyph==1)||(mode==9 && glyph==3))color=foreign;
        bool scene=false;
        if(mode!=0){
            // A distinct scene piece reaches the top search edge. All modes
            // except clean start with a real UnanchoredInk nuisance.
            double end=15.;if(mode==2 || mode==7 || mode==8 || mode==9 || mode==11 || mode==12 || mode==13 || mode==14 || mode==15 || mode==16 || mode==17 || mode==18 || mode==19)end=18.;
            if(mode==4)end=28.;
            scene=u>=40 && u<46 && v>=-8 && v<end;
            if(mode==3 || mode==5)scene=u>=40 && u<46 && v>=(mode==3?54.:44.) && v<88.;
            if(mode==6)scene=u>=-8 && u<8 && v>=30 && v<37;
            if(mode==10){scene=u>=40 && u<46 && v>=-8 && v<18;scene=scene || (u>=42 && u<43 && v>=-8 && v<32);}
            if(mode==17)scene=scene || (u>=41 && u<45 && v>=29 && v<43);
            if(mode==18)scene=scene || (u>=40 && u<108 && v>=-8 && v<4) || (u>=40 && u<46 && v>=0 && v<32) || (u>=21 && u<25 && v>=-8 && v<18);
            if(mode==19)scene=scene || (u>=-8 && u<18 && v>=-8 && v<4) || (u>=10 && u<18 && v>=-8 && v<56);
            if(mode>=20)scene=(u>=80 && u<84 && v>=-8 && v<32);
        }
        if(scene)color=foreign;
        if(mode==14 && u>=13 && u<16 && v>=9 && v<12)color=fg;
        if(mode==15 && u>=13 && u<16 && v>=61 && v<64)color=fg;
        const auto at=(static_cast<size_t>(y)*iw+x)*4;
        for(int c=0;c<3;++c)pixels[at+c]=static_cast<unsigned char>(color[2-c]);pixels[at+3]=255;
    }
    const auto point=[&](double u,double v){return std::array{static_cast<float>(ox+u*cs-v*sn),static_cast<float>(oy+u*sn+v*cs)};};
    const auto quad=[&](double l,double t,double r,double b){gpu::Quad q;const std::array p{point(l,t),point(r,t),point(r,b),point(l,b)};
        for(unsigned k=0;k<4;++k){q.xy[2*k]=p[k][0];q.xy[2*k+1]=p[k][1];}return q;};
    const auto search=quad(mode==13?14.*scale:0.,0.,w,h);
    const auto detected=quad(9.*scale,12.*scale,(mode==20?81.:mode==21?84.:79.)*scale,60.*scale);
    gpu::Colors colors;colors.valid=mode==11?0:1;for(int c=0;c<3;++c){colors.foreground[c]=fg[c];colors.background[c]=bg[c];}
    cudaArray_t array{};cudaSurfaceObject_t surface{};
    struct Release{const Stream& s;cudaArray_t& a;cudaSurfaceObject_t& p;~Release(){s.wait();if(p)cudaDestroySurfaceObject(p);if(a)cudaFreeArray(a);}}release{stream,array,surface};
    const cudaChannelFormatDesc format{8,8,8,8,cudaChannelFormatKindUnsigned};
    check(cudaMallocArray(&array,&format,iw,ih,cudaArraySurfaceLoadStore),"peripheral_generated_array");
    check(cudaMemcpy2DToArrayAsync(array,0,0,pixels.data(),iw*4,iw*4,ih,cudaMemcpyHostToDevice,stream.get()),"peripheral_generated_upload");
    cudaResourceDesc resource{};resource.resType=cudaResourceTypeArray;resource.res.array.array=array;check(cudaCreateSurfaceObject(&surface,&resource),"peripheral_generated_surface");
    const gpu::Image image{surface,iw,ih,0,80,nullptr,0};
    DeviceBuffer<gpu::Quad> qs,ds;DeviceBuffer<gpu::Colors> palette_buffer;DeviceBuffer<gpu::OrientedFit> fits;HostBuffer<gpu::OrientedFit> host;
    qs.reserve(1);ds.reserve(1);palette_buffer.reserve(1);fits.reserve(1);host.reserve(1);
    check(cudaMemcpyAsync(ds.get(),&detected,sizeof(detected),cudaMemcpyHostToDevice,stream.get()),"peripheral_detected");
    check(cudaMemcpyAsync(palette_buffer.get(),&colors,sizeof(colors),cudaMemcpyHostToDevice,stream.get()),"peripheral_palette");
    const auto run=[&](int flags){auto q=search;q.internalEdges=flags;check(cudaMemcpyAsync(qs.get(),&q,sizeof(q),cudaMemcpyHostToDevice,stream.get()),"peripheral_search");
        gpu::InkFits(image,qs.get(),ds.get(),1,palette_buffer.get(),fits.get(),stream.get());check(cudaGetLastError(),"peripheral_test_kernel");
        check(cudaMemcpyAsync(host.get(),fits.get(),sizeof(gpu::OrientedFit),cudaMemcpyDeviceToHost,stream.get()),"peripheral_numeric_fit");stream.wait();return *host.get();};
    const auto ordinary=run(0),band=run(gpu::strict_foreground_fit|gpu::foreground_band_fit);
    const auto fit=run(gpu::strict_foreground_fit|gpu::foreground_band_fit|gpu::peripheral_scene_fit);
    // Mode 6 lies entirely outside both the measured and recognized span;
    // it is side scenery, not a clipped prefix. Modes 7/19 cover prefixes.
    bool expect=mode==0 || mode==1 || mode==2 || mode==3 || mode==6 || mode==14 || mode==15 || mode==20;
    // A coarse/rotated sampling grid may move the exterior side patch onto
    // the protected endpoint. Retaining the original is then conservative;
    // accepting it still has to pass the complete-word geometry oracle.
    if(mode==6 && !fit.fitted){
        require(fit.propagationComplete && fit.reason==gpu::OrientedFitReason::UnanchoredInk,"Boundary scenery failed for an unrelated reason.");++boundary_refusals;
    }else if(expect){
        if(!fit.fitted)std::printf("{\"event\":\"peripheral_case_failure\",\"palette\":%d,\"scale\":%d,\"phase\":%.3f,\"degrees\":%d,\"mode\":%d,\"ordinary\":%d,\"band\":%d,\"final\":%d}\n",palette,scale,phase,degrees,mode,int(ordinary.reason),int(band.reason),int(fit.reason));
        require(fit.fitted && fit.propagationComplete && fit.reason==gpu::OrientedFitReason::Fitted,"Separated or shallow scenery refused complete text.");
        const double tolerance=std::max(2.,scale*1.5);
        require(std::abs(fit.u0-10*scale)<=tolerance && std::abs(fit.u1-78*scale)<=tolerance,"Recovered text lost an endpoint or included scene ink.");
        const double expected_top=mode==14?9.*scale:top,expected_bottom=mode==15?64.*scale:bottom;
        require(std::abs(fit.v0-expected_top)<=tolerance && std::abs(fit.v1-expected_bottom)<=tolerance,"Recovered text lost accents or stretched into scenery.");
        ++positive;if(mode==14 || mode==15)++accent;
    }else{
        if(fit.fitted)std::printf("{\"event\":\"peripheral_case_failure\",\"palette\":%d,\"scale\":%d,\"phase\":%.3f,\"degrees\":%d,\"mode\":%d,\"ordinary\":%d,\"band\":%d,\"final\":%d}\n",palette,scale,phase,degrees,mode,int(ordinary.reason),int(band.reason),int(fit.reason));
        require(!fit.fitted,"Clipped, interior-coloured, central or unsupported text acquired a partial fit.");++negative;
    }
    ++cases;
}
// Outlined display text: five letters of white fill in a dark outline enclose
// five tall fills; five solid dark bars enclose none; a thin dark ring (an O)
// encloses one; an open ring (a U) and the short light specks of a dark
// picture band enclose none.
unsigned fill_cases{};
void outline_fill_contract(){
    require(outline_fills_required("COOLBUT")==6 && outline_fills_required("WHOASKED")==6,"Meme caption fill budget changed.");
    require(outline_fills_required("OOO")==6 && outline_fills_required("HI")==3 && outline_fills_required("LITERALLYME")==9,"Fill budget ignored letters or counters.");
    require(outline_fills_required("\xc3\x96\xc3\x96")==5 && outline_fills_required("100%")==6 && outline_fills_required("")==3,"Fill budget undercounted possible counters.");
    Stream stream;
    for(int scale:{1,2,4})for(int degrees:{-7,0,7})for(int pattern=0;pattern<5;++pattern){
        const double angle=degrees*3.14159265358979323846/180.,cs=std::cos(angle),sn=std::sin(angle);
        const int w=130*scale,h=60*scale,margin=12;
        const int iw=static_cast<int>(std::ceil(std::abs(cs)*w+std::abs(sn)*h))+2*margin+2;
        const int ih=static_cast<int>(std::ceil(std::abs(sn)*w+std::abs(cs)*h))+2*margin+2;
        const double ox=margin+(sn>0?sn*h:0),oy=margin+(sn<0?-sn*w:0);
        std::vector<unsigned char> pixels(static_cast<size_t>(iw)*ih*4);
        for(int y=0;y<ih;++y)for(int x=0;x<iw;++x){
            const double dx=x+.5-ox,dy=y+.5-oy,u=(dx*cs+dy*sn)/scale,v=(-dx*sn+dy*cs)/scale;
            bool dark=false;
            for(int j=0;j<5;++j){
                const double l=8+24.*j,r=l+18,t=10,b=50;
                const bool inside=u>=l && u<r && v>=t && v<b,core=u>=l+3 && u<r-3 && v>=t+3 && v<b-3;
                if(pattern==0 && inside && !core)dark=true;                 // outlined letters
                if(pattern==1 && inside)dark=true;                          // solid dark letters
                if(pattern==2 && j==0 && inside && !core)dark=true;        // one thin ring
                if(pattern==3 && j==0 && inside && !core && v>=13)dark=true; // an open ring
            }
            // A dark picture band along the frame's bottom with short light specks.
            if(pattern==4 && v>=36)dark=!(std::fmod(u,10.)>=4 && std::fmod(u,10.)<8 && std::fmod(v,10.)>=3 && std::fmod(v,10.)<7);
            const auto at=(static_cast<size_t>(y)*iw+x)*4;
            for(int c=0;c<3;++c)pixels[at+c]=dark?5:250;pixels[at+3]=255;
        }
        gpu::Quad frame;
        const auto point=[&](double u,double v){return std::array{static_cast<float>(ox+u*cs*scale-v*sn*scale),static_cast<float>(oy+u*sn*scale+v*cs*scale)};};
        const std::array p{point(0,0),point(130,0),point(130,60),point(0,60)};
        for(unsigned k=0;k<4;++k){frame.xy[2*k]=p[k][0];frame.xy[2*k+1]=p[k][1];}
        gpu::Colors colors;colors.valid=1;for(int c=0;c<3;++c){colors.foreground[c]=250;colors.background[c]=5;}
        cudaArray_t array{};cudaSurfaceObject_t surface{};
        struct Release{const Stream& s;cudaArray_t& a;cudaSurfaceObject_t& p;~Release(){s.wait();if(p)cudaDestroySurfaceObject(p);if(a)cudaFreeArray(a);}}release{stream,array,surface};
        const cudaChannelFormatDesc format{8,8,8,8,cudaChannelFormatKindUnsigned};
        check(cudaMallocArray(&array,&format,iw,ih,cudaArraySurfaceLoadStore),"outline_fill_array");
        check(cudaMemcpy2DToArrayAsync(array,0,0,pixels.data(),iw*4,iw*4,ih,cudaMemcpyHostToDevice,stream.get()),"outline_fill_upload");
        cudaResourceDesc resource{};resource.resType=cudaResourceTypeArray;resource.res.array.array=array;check(cudaCreateSurfaceObject(&surface,&resource),"outline_fill_surface");
        const gpu::Image image{surface,iw,ih,0,80,nullptr,0};
        DeviceBuffer<gpu::Quad> frames;DeviceBuffer<gpu::Colors> palette;DeviceBuffer<int> io;HostBuffer<int> host;
        frames.reserve(1);palette.reserve(1);io.reserve(2);host.reserve(2);
        const std::array<int,2> tall{static_cast<int>(25*scale),0};
        check(cudaMemcpyAsync(frames.get(),&frame,sizeof(frame),cudaMemcpyHostToDevice,stream.get()),"outline_fill_frame");
        check(cudaMemcpyAsync(palette.get(),&colors,sizeof(colors),cudaMemcpyHostToDevice,stream.get()),"outline_fill_palette");
        check(cudaMemcpyAsync(io.get(),tall.data(),sizeof(tall),cudaMemcpyHostToDevice,stream.get()),"outline_fill_heights");
        gpu::OutlineFills(image,frames.get(),palette.get(),1,io.get(),stream.get());
        gpu::OutlineFills(image,frames.get(),palette.get(),1,io.get()+1,stream.get());
        check(cudaMemcpyAsync(host.get(),io.get(),sizeof(tall),cudaMemcpyDeviceToHost,stream.get()),"outline_fill_counts");stream.wait();
        const int expected=pattern==0?5:pattern==2?1:0;
        if(host.get()[0]!=expected)std::printf("{\"event\":\"outline_fill_case_failure\",\"scale\":%d,\"degrees\":%d,\"pattern\":%d,\"fills\":%d,\"expected\":%d}\n",scale,degrees,pattern,host.get()[0],expected);
        require(host.get()[0]==expected,"Outline fills miscounted enclosed light.");
        require(host.get()[1]==0,"A request without a fill height counted fills.");
        ++fill_cases;
    }
}
}
int main(){
    if(!on_isolated_test_desktop())return 77;
    try{
        authority_contract();select_device(0);outline_fill_contract();Stream stream;unsigned attempted{},failed{};
        for(int palette=0;palette<3;++palette)for(int scale:{1,2,4})for(float phase:{0.F,.25F,.625F})for(int degrees:{-20,-7,0,7,20})for(int mode=0;mode<22;++mode){
            ++attempted;
            try{pixel_case(stream,palette,scale,phase,degrees,mode);}
            catch(const std::exception&){++failed;std::printf("{\"event\":\"peripheral_failed_case\",\"palette\":%d,\"scale\":%d,\"phase\":%.3f,\"degrees\":%d,\"mode\":%d}\n",palette,scale,phase,degrees,mode);}
        }
        std::printf("{\"event\":\"peripheral_ink_contract\",\"passed\":%s,\"pixel_cases\":%u,\"passed_cases\":%u,\"failures\":%u,\"positive\":%u,\"negative\":%u,\"accent\":%u,\"boundary_refusals\":%u,\"authority_checks\":%u,\"outline_fill_cases\":%u,\"capture_used\":false,\"images_saved\":false,\"recognized_text_saved\":false}\n",failed?"false":"true",attempted,cases,failed,positive,negative,accent,boundary_refusals,guards,fill_cases);return failed?1:0;
    }catch(const std::exception& e){std::fprintf(stderr,"%s\n",e.what());return 1;}
}
