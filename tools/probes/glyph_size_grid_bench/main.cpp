// Speed council r4 probe (window-free, memory DC only; generated words).
//
// Question: GDI keeps one glyph-bitmap cache per font realization, that is per
// (font, transform scale). Which way of limiting the number of realizations is
// fast, and how many realizations does Windows keep warm?
//
//   unique   product recipe before r4: font -32, GM_ADVANCED, a scale that is
//            unique to the word.
//   grid     the same font and GM_ADVANCED, but the scale snapped to the size
//            grid (vertical: whole pixels of font height; horizontal: 1/steps).
//   sized    a font created at the grid height and average width,
//            GM_COMPATIBLE, plain TextOut.
//
// Each variant draws the same words twice in a row (first, second) and the
// second pass is the warm figure. "sizes" is how many distinct grid entries
// the word list touches. Numbers only: no window, capture or input.
//
// Usage: glyph_size_grid_bench <words> <min_px> <max_px> <width_steps> [quality]
#include <windows.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <map>
#include <random>
#include <string>
#include <vector>

namespace {
using Clock=std::chrono::steady_clock;
double ms(Clock::time_point since){return std::chrono::duration<double,std::milli>(Clock::now()-since).count();}
struct Canvas {
    HDC dc{};HBITMAP bitmap{};std::uint32_t* pixels{};int width{},height{};
    Canvas(int w,int h):width(w),height(h){
        BITMAPINFO info{};info.bmiHeader.biSize=sizeof(BITMAPINFOHEADER);info.bmiHeader.biWidth=w;info.bmiHeader.biHeight=-h;info.bmiHeader.biPlanes=1;info.bmiHeader.biBitCount=32;info.bmiHeader.biCompression=BI_RGB;
        dc=CreateCompatibleDC(nullptr);void* bits{};bitmap=CreateDIBSection(dc,&info,DIB_RGB_COLORS,&bits,nullptr,0);pixels=static_cast<std::uint32_t*>(bits);SelectObject(dc,bitmap);
        SetBkMode(dc,TRANSPARENT);SetTextColor(dc,RGB(0,0,0));SetTextAlign(dc,TA_LEFT|TA_TOP);
    }
    void clear(int w,int h){w=std::min(w,width);h=std::min(h,height);for(int y=0;y<h;++y)std::fill_n(pixels+static_cast<size_t>(y)*width,w,0x00ffffffU);}
};
DWORD quality=ANTIALIASED_QUALITY;
HFONT make(int height,int width){return CreateFontW(-height,width,0,0,FW_NORMAL,FALSE,FALSE,FALSE,DEFAULT_CHARSET,0,0,quality,DEFAULT_PITCH,L"Segoe UI");}
}
int wmain(int argc,wchar_t** argv){
    const int count=argc>1?_wtoi(argv[1]):512;const int low=argc>2?_wtoi(argv[2]):10;const int high=argc>3?_wtoi(argv[3]):60;
    const int steps=argc>4?_wtoi(argv[4]):32;if(argc>5)quality=static_cast<DWORD>(_wtoi(argv[5]));
    std::mt19937 random(20261124);std::vector<std::wstring> words;
    for(int i=0;i<count;++i){std::wstring w;const int n=3+static_cast<int>(random()%8);for(int k=0;k<n;++k)w.push_back(static_cast<wchar_t>((k==0 && random()%4==0?L'A':L'a')+random()%26));words.push_back(std::move(w));}
    const HFONT base=make(32,0);Canvas canvas(4096,512);
    TEXTMETRICW metric{};{const auto old=SelectObject(canvas.dc,base);GetTextMetricsW(canvas.dc,&metric);SelectObject(canvas.dc,old);}
    struct Job{double sx{},sy{};int w{},h{};};std::vector<Job> jobs;
    {const auto old=SelectObject(canvas.dc,base);
     for(const auto& word:words){SIZE natural{};GetTextExtentPoint32W(canvas.dc,word.data(),static_cast<int>(word.size()),&natural);
        const double sy=(low+(high-low)*static_cast<double>(random()%100000)/100000.0)/32.0,sx=sy*(0.90+0.43*static_cast<double>(random()%100000)/100000.0);
        jobs.push_back({sx,sy,static_cast<int>(std::ceil(natural.cx*sx))+4,static_cast<int>(std::ceil(natural.cy*sy))+4});}
     SelectObject(canvas.dc,old);}
    std::map<std::pair<int,int>,HFONT> fonts;std::map<std::pair<int,int>,int> grid;
    const auto snapped=[&](const Job& j){
        // Whole pixels of em height; the horizontal scale in 1/steps of the
        // vertical one (steps=0: whole pixels of average character width).
        const int height=std::max(1,static_cast<int>(std::lround(32*j.sy)));
        const int width=steps>0?std::max(1,static_cast<int>(std::lround(j.sx/(height/32.0)*steps))):std::max(1,static_cast<int>(std::lround(metric.tmAveCharWidth*j.sx)));
        return std::pair{height,width};};
    const auto pass=[&](int variant){
        const auto at=Clock::now();
        if(variant<2){SetGraphicsMode(canvas.dc,GM_ADVANCED);const auto old=SelectObject(canvas.dc,base);
            for(size_t i=0;i<words.size();++i){const auto& j=jobs[i];canvas.clear(j.w,j.h);XFORM t{};
                if(variant==0){t.eM11=static_cast<FLOAT>(j.sx);t.eM22=static_cast<FLOAT>(j.sy);}
                else{const auto [height,width]=snapped(j);t.eM22=static_cast<FLOAT>(height/32.0);t.eM11=steps>0?static_cast<FLOAT>(height/32.0*width/steps):static_cast<FLOAT>(static_cast<double>(width)/metric.tmAveCharWidth);grid[{height,width}]++;}
                SetWorldTransform(canvas.dc,&t);TextOutW(canvas.dc,0,0,words[i].data(),static_cast<int>(words[i].size()));}
            GdiFlush();ModifyWorldTransform(canvas.dc,nullptr,MWT_IDENTITY);SetGraphicsMode(canvas.dc,GM_COMPATIBLE);SelectObject(canvas.dc,old);
        } else {
            for(size_t i=0;i<words.size();++i){const auto& j=jobs[i];canvas.clear(j.w,j.h);const auto [height,width]=snapped(j);
                const int average=steps>0?std::max(1,static_cast<int>(std::lround(metric.tmAveCharWidth*height/32.0*width/steps))):width;
                auto& font=fonts[{height,average}];if(!font)font=make(height,average);
                const auto previous=SelectObject(canvas.dc,font);TextOutW(canvas.dc,0,0,words[i].data(),static_cast<int>(words[i].size()));SelectObject(canvas.dc,previous);}
            GdiFlush();
        }
        return ms(at);};
    const char* names[]{"unique","grid","sized"};
    for(int variant=0;variant<3;++variant){
        const double first=pass(variant),second=pass(variant),third=pass(variant);
        std::printf("{\"event\":\"glyph_size_grid_bench\",\"variant\":\"%s\",\"words\":%d,\"min_px\":%d,\"max_px\":%d,\"width_steps\":%d,\"font_quality\":%lu,\"sizes\":%zu,\"first_ms\":%.3f,\"second_ms\":%.3f,\"third_ms\":%.3f,\"second_us_per_word\":%.1f}\n",
            names[variant],count,low,high,steps,static_cast<unsigned long>(quality),variant==0?static_cast<size_t>(count):variant==1?grid.size():fonts.size(),first,second,third,1000.0*second/count);
        std::fflush(stdout);
    }
    // Pinned: one memory DC per grid size keeps that size's realization in
    // use, so Windows cannot drop it when more sizes are drawn than it keeps
    // warm on its own. The words are still drawn on the shared canvas DC.
    {
        std::vector<HDC> pins;const auto before=GetGuiResources(GetCurrentProcess(),GR_GDIOBJECTS);const auto at=Clock::now();
        for(const auto& [key,uses]:grid){(void)uses;const auto dc=CreateCompatibleDC(nullptr);SelectObject(dc,base);SetGraphicsMode(dc,GM_ADVANCED);
            XFORM t{};t.eM22=static_cast<FLOAT>(key.first/32.0);t.eM11=steps>0?static_cast<FLOAT>(key.first/32.0*key.second/steps):static_cast<FLOAT>(static_cast<double>(key.second)/metric.tmAveCharWidth);
            SetWorldTransform(dc,&t);SIZE extent{};GetTextExtentPoint32W(dc,L"x",1,&extent);pins.push_back(dc);}
        const double pin_ms=ms(at);const double first=pass(1),second=pass(1),third=pass(1);
        // Displace: several hundred other sizes, then draw the page again.
        {SetGraphicsMode(canvas.dc,GM_ADVANCED);const auto old=SelectObject(canvas.dc,base);
         for(int i=0;i<400;++i){XFORM t{};t.eM11=static_cast<FLOAT>(.3331+i*.00371);t.eM22=static_cast<FLOAT>(.3517+i*.00291);SetWorldTransform(canvas.dc,&t);TextOutW(canvas.dc,0,0,L"Wq",2);}
         GdiFlush();ModifyWorldTransform(canvas.dc,nullptr,MWT_IDENTITY);SetGraphicsMode(canvas.dc,GM_COMPATIBLE);SelectObject(canvas.dc,old);}
        const double after=pass(1);
        std::printf("{\"event\":\"glyph_size_grid_bench\",\"variant\":\"grid_pinned\",\"sizes\":%zu,\"pin_ms\":%.3f,\"first_ms\":%.3f,\"second_ms\":%.3f,\"third_ms\":%.3f,\"after_displacement_ms\":%.3f,\"second_us_per_word\":%.1f,\"gdi_objects_added\":%ld}\n",
            pins.size(),pin_ms,first,second,third,after,1000.0*second/count,static_cast<long>(GetGuiResources(GetCurrentProcess(),GR_GDIOBJECTS))-static_cast<long>(before));
        for(const auto dc:pins)DeleteDC(dc);
        {SetGraphicsMode(canvas.dc,GM_ADVANCED);const auto old=SelectObject(canvas.dc,base);
         for(int i=0;i<400;++i){XFORM t{};t.eM11=static_cast<FLOAT>(.3331+i*.00371);t.eM22=static_cast<FLOAT>(.3517+i*.00291);SetWorldTransform(canvas.dc,&t);TextOutW(canvas.dc,0,0,L"Wq",2);}
         GdiFlush();ModifyWorldTransform(canvas.dc,nullptr,MWT_IDENTITY);SetGraphicsMode(canvas.dc,GM_COMPATIBLE);SelectObject(canvas.dc,old);}
        const double unpinned=pass(1);
        std::printf("{\"event\":\"glyph_size_grid_bench\",\"variant\":\"grid_unpinned_after_displacement\",\"ms\":%.3f}\n",unpinned);
    }
    // After the sized pass, is the grid realization still warm (were the first
    // realizations evicted by the later ones)?
    const double again=pass(1);
    std::printf("{\"event\":\"glyph_size_grid_bench\",\"variant\":\"grid_after_sized\",\"ms\":%.3f,\"gdi_objects\":%lu}\n",again,GetGuiResources(GetCurrentProcess(),GR_GDIOBJECTS));
    for(auto& [key,font]:fonts){(void)key;DeleteObject(font);}
    DeleteObject(base);return 0;
}
