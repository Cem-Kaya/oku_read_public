#include "line_appearance.hpp"
#include <cstdio>
#include <limits>
using namespace okuread::prototype;
namespace {
void require(bool condition,const char* message){if(!condition)throw std::runtime_error(message);}
struct Fixture {
    std::vector<Word> words{5};std::vector<gpu::Colors> colors{5};std::vector<gpu::OrientedFit> fits{5};
    Fixture(double scale=1,double angle=0,double ox=0,double oy=0) {
        for(unsigned i=0;i<5;++i) {
            auto& word=words[i];word.confidence=.999F;word.text="Probe";
            for(unsigned k=0;k<4;++k){const double u=(80*i+(k==0||k==3?0:70))*scale,v=(k<2?0:70)*scale;
                word.search_quad[2*k]=static_cast<float>(ox+u*std::cos(angle)-v*std::sin(angle));
                word.search_quad[2*k+1]=static_cast<float>(oy+u*std::sin(angle)+v*std::cos(angle));}
            word.quad=word.search_quad;colors[i]={{255,255,255},{0,0,0},1};
            fits[i]={5*scale,65*scale,20*scale,50*scale,1,4,1,gpu::OrientedFitReason::Fitted};
        }
        colors[4]={{0,0,0},{238,230,130},1};fits[4]={10*scale,50*scale,25*scale,40*scale,1,4,1,gpu::OrientedFitReason::Fitted};
    }
    auto proposals() const{return line_palette_windows(words,colors,fits);}
};
}
int main() {
    try {
        unsigned cases{};
        for(double scale:{.5,1.,2.,8.}){
            Fixture f(scale);const auto p=f.proposals().front();
            auto measured=f.words[4];std::copy(std::begin(p.quad.xy),std::end(p.quad.xy),measured.search_quad.begin());
            auto shifted=f.fits[0];shifted.v0=25*scale-p.quad.xy[1];shifted.v1=55*scale-p.quad.xy[1];
            require(complete_line_palette_fit(measured,shifted,p),"The search clipped a glyph within the accepted band error.");++cases;
        }
        for(double scale:{.5,1.,2.,3.,8.})for(double angle:{-.05,0.,.05})for(double origin:{0.,.125,901.75}) {
            Fixture f(scale,angle,origin,-origin);const auto proposed=f.proposals();
            require(proposed.size()==1 && proposed[0].index==4,"An isolated inverted small word was not measured.");
            const auto& p=proposed[0];require(measured_line_palette({{254,254,254},{1,1,0},1},p),"Own-pixel white measurement was refused.");
            require(!measured_line_palette(f.colors[4],p),"Neighbour styling was accepted without own-pixel confirmation.");
            require(complete_line_palette_fit(f.words[4],f.fits[0],p),"A full-height same-band refit was refused.");
            require(!complete_line_palette_fit(f.words[4],f.fits[4],p),"A half-height refit was accepted.");
            auto incomplete=f.fits[0];incomplete.propagationComplete=0;require(!complete_line_palette_fit(f.words[4],incomplete,p),"Incomplete source propagation was accepted.");
            auto shifted=f.fits[0];shifted.v0+=30*scale;shifted.v1+=30*scale;require(!complete_line_palette_fit(f.words[4],shifted,p),"A neighbouring-row refit was accepted.");
            ++cases;
        }
        {Fixture f;f.fits[4]=f.fits[0];require(f.proposals().empty(),"An intentionally inverse word at full size was restyled.");++cases;}
        {Fixture f;f.fits[4]=f.fits[0];f.words[4].geometry_valid=false;
         require(f.proposals().size()==1,"A vetoed inverse rectangle did not require own-pixel palette confirmation.");++cases;}
        {Fixture f;f.colors[4]={{235,0,0},{0,0,0},1};require(f.proposals().empty(),"An intentionally coloured word was restyled.");++cases;}
        {Fixture f;for(unsigned i=0;i<5;++i)f.words[i].line=i;require(f.proposals().empty(),"Separate paragraphs supplied appearance authority.");++cases;}
        {Fixture f;for(unsigned i=0;i<4;++i)f.words[i].needs_verification=true;require(f.proposals().empty(),"Uncertain words supplied appearance authority.");++cases;}
        {Fixture f;for(unsigned i=0;i<4;++i)f.words[i].from_curve=true;require(f.proposals().empty(),"Curved words supplied a straight line band.");++cases;}
        {Fixture f;for(unsigned i=0;i<4;++i)f.fits[i].propagationComplete=0;require(f.proposals().empty(),"Incomplete fits supplied a line band.");++cases;}
        {Fixture f;for(unsigned i=0;i<4;++i)f.colors[i].valid=0;require(f.proposals().empty(),"Invalid palettes supplied appearance authority.");++cases;}
        {Fixture f;f.fits[4].fitted=0;f.fits[4].reason=gpu::OrientedFitReason::UnanchoredInk;require(f.proposals().size()==1,"A refused inverse word could not be independently measured.");++cases;}
        {Fixture f;f.fits[4].v0=0;f.fits[4].v1=70;require(f.proposals().size()==1,"An oversized inverse fit could not be independently measured.");++cases;}
        {Fixture f;for(unsigned i=0;i<4;++i){f.fits[i].v0+=50*i;f.fits[i].v1+=50*i;}require(f.proposals().empty(),"Misaligned rows supplied a fictitious text band.");++cases;}
        {Fixture f;f.words[4].search_quad.fill(std::numeric_limits<float>::quiet_NaN());require(f.proposals().empty(),"Nonfinite source geometry was accepted.");++cases;}
        {Fixture f;auto p=f.proposals().front();require(!measured_line_palette({{255,255,255},{0,0,0},0},p),"An invalid new measurement was accepted.");++cases;}
        bool rejected{};try{Fixture f;(void)line_palette_windows(f.words,{},f.fits);}catch(const std::invalid_argument&){rejected=true;}
        require(rejected,"Mismatched metadata arrays were accepted.");++cases;
        std::printf("{\"event\":\"line_appearance_contract\",\"passed\":true,\"cases\":%u,\"windows_created\":false,\"capture_used\":false,\"gpu_used\":false}\n",cases);return 0;
    }catch(const std::exception& e){std::fprintf(stderr,"%s\n",e.what());return 1;}
}
