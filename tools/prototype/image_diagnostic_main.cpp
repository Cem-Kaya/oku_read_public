// Opt-in offline fixture tool. WIC decodes a user-supplied PNG in memory,
// uploads that file data once and runs the production GPU OCR pipeline.
// No desktop capture, window, input, image dump or recognized-text output.
#include "pipeline.hpp"
#include "reading_geometry.hpp"
#include "paper_cover.hpp"
#include "isolated_desktop.hpp"
#include "minimal_reading/source_export.hpp"
#include "block_visual.hpp"
#include "drawing_blocks.hpp"
#include "reading_document.hpp"
#include "rerender_fit.hpp"
#include <okuread/ocr/artifacts.hpp>
#include <okuread/ocr/install_paths.hpp>
#include <windows.h>
#include <wincodec.h>
#include <winrt/base.h>
#include <array>
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <string_view>
#include <atomic>
#include <thread>
#include <condition_variable>
#include <mutex>
#include <sstream>
#include <fstream>
#include <numeric>
#include <unordered_set>
#include <iterator>

namespace {
using namespace okuread::prototype;
struct FilePixels { int width{},height{};std::vector<BYTE> bytes; };
FilePixels pixels(IWICBitmapSource* source,WICRect rectangle) {
    UINT width{},height{};winrt::check_hresult(source->GetSize(&width,&height));
    if(rectangle.X<0 || rectangle.Y<0 || rectangle.Width<1 || rectangle.Height<1 || rectangle.Width>8192 || rectangle.Height>8192 ||
       static_cast<unsigned long long>(rectangle.X)+rectangle.Width>width || static_cast<unsigned long long>(rectangle.Y)+rectangle.Height>height)
        throw std::invalid_argument("Invalid fixture rectangle.");
    FilePixels result{rectangle.Width,rectangle.Height,std::vector<BYTE>(static_cast<size_t>(rectangle.Width)*rectangle.Height*4)};
    winrt::check_hresult(source->CopyPixels(&rectangle,rectangle.Width*4,static_cast<UINT>(result.bytes.size()),result.bytes.data()));return result;
}
FilePixels load(IWICImagingFactory* factory,const wchar_t* file,WICRect rectangle) {
    winrt::com_ptr<IWICBitmapDecoder> decoder;winrt::check_hresult(factory->CreateDecoderFromFilename(file,nullptr,GENERIC_READ,WICDecodeMetadataCacheOnDemand,decoder.put()));
    GUID container{};winrt::check_hresult(decoder->GetContainerFormat(&container));if(container!=GUID_ContainerFormatPng)throw std::invalid_argument("PNG fixture required.");
    winrt::com_ptr<IWICBitmapFrameDecode> frame;winrt::check_hresult(decoder->GetFrame(0,frame.put()));
    winrt::com_ptr<IWICFormatConverter> converted;winrt::check_hresult(factory->CreateFormatConverter(converted.put()));
    winrt::check_hresult(converted->Initialize(frame.get(),GUID_WICPixelFormat32bppBGRA,WICBitmapDitherTypeNone,nullptr,0,WICBitmapPaletteTypeCustom));
    return pixels(converted.get(),rectangle);
}
FilePixels fixture_scale(FilePixels input) {
    wchar_t value[32]{};const auto n=GetEnvironmentVariableW(L"OKUREAD_TEST_CAPTION_SCALE",value,32);
    if(!n)return input;if(n>=32 || !on_isolated_test_desktop())throw std::runtime_error("Private supplied-image scale required.");size_t used{};const auto scale=std::stod(value,&used);if(used!=n || !std::isfinite(scale) || scale<.5 || scale>4)throw std::runtime_error("Invalid supplied-image fixture scale.");
    const int w=static_cast<int>(std::lround(input.width*scale)),h=static_cast<int>(std::lround(input.height*scale));
    if(w<1 || h<1 || w>8192 || h>8192)throw std::runtime_error("Scaled fixture exceeds its bound.");
    FilePixels result{w,h,std::vector<BYTE>(static_cast<size_t>(w)*h*4)};
    for(int y=0;y<h;++y)for(int x=0;x<w;++x) {
        const double sx=(x+.5)/scale-.5,sy=(y+.5)/scale-.5;const int ix=static_cast<int>(std::floor(sx)),iy=static_cast<int>(std::floor(sy));const auto fx=sx-ix,fy=sy-iy;
        const auto sample=[&](int px,int py,int c){return input.bytes[(static_cast<size_t>(std::clamp(py,0,input.height-1))*input.width+std::clamp(px,0,input.width-1))*4+c];};
        for(int c=0;c<4;++c)result.bytes[(static_cast<size_t>(y)*w+x)*4+c]=static_cast<BYTE>(std::clamp(std::lround((sample(ix,iy,c)*(1-fx)+sample(ix+1,iy,c)*fx)*(1-fy)+(sample(ix,iy+1,c)*(1-fx)+sample(ix+1,iy+1,c)*fx)*fy),0L,255L));
    }
    return result;
}
FilePixels fixture_augment(FilePixels input) {
    // Private file fixtures only. These pixels came from a supplied PNG,
    // never an OS capture. No image is saved or returned to the caller.
    wchar_t value[256]{};const auto n=GetEnvironmentVariableW(L"OKUREAD_TEST_FILE_AUGMENT",value,256);
    if(!n)return input;
    if(n>=256 || !on_isolated_test_desktop())throw std::runtime_error("Private file augmentation required.");
    std::wstring specification(value);std::replace(specification.begin(),specification.end(),L',',L' ');
    std::wistringstream fields(specification);double w{},h{},ox{},oy{},px{},py{},contrast{},degrees{};
    if(!(fields>>w>>h>>ox>>oy>>px>>py>>contrast>>degrees) || !(fields>>std::ws).eof() ||
       !std::isfinite(w) || !std::isfinite(h) || !std::isfinite(ox) || !std::isfinite(oy) ||
       !std::isfinite(px) || !std::isfinite(py) || !std::isfinite(contrast) || !std::isfinite(degrees) ||
       w<1 || h<1 || w>8192 || h>8192 || w!=std::floor(w) || h!=std::floor(h) ||
       std::abs(ox)>8192 || std::abs(oy)>8192 || ox!=std::floor(ox) || oy!=std::floor(oy) ||
       std::abs(px)>1 || std::abs(py)>1 || contrast<.5 || contrast>1.5 || std::abs(degrees)>15)
        throw std::runtime_error("Invalid bounded file augmentation.");
    FilePixels result{static_cast<int>(w),static_cast<int>(h),std::vector<BYTE>(static_cast<size_t>(w)*static_cast<size_t>(h)*4)};
    const double angle=degrees*3.14159265358979323846/180.,cs=std::cos(angle),sn=std::sin(angle);
    const auto sample=[&](int x,int y,int c){return x>=0 && y>=0 && x<input.width && y<input.height?
        input.bytes[(static_cast<size_t>(y)*input.width+x)*4+c]:static_cast<BYTE>(c==3?255:16);};
    for(int y=0;y<result.height;++y)for(int x=0;x<result.width;++x) {
        const double dx=x+.5-ox-px-input.width*.5,dy=y+.5-oy-py-input.height*.5;
        const double sx=dx*cs+dy*sn+input.width*.5-.5,sy=-dx*sn+dy*cs+input.height*.5-.5;
        const int ix=static_cast<int>(std::floor(sx)),iy=static_cast<int>(std::floor(sy));const auto fx=sx-ix,fy=sy-iy;
        for(int c=0;c<4;++c) {
            auto v=(sample(ix,iy,c)*(1-fx)+sample(ix+1,iy,c)*fx)*(1-fy)+(sample(ix,iy+1,c)*(1-fx)+sample(ix+1,iy+1,c)*fx)*fy;
            if(c<3)v=128.+(v-128.)*contrast;
            result.bytes[(static_cast<size_t>(y)*result.width+x)*4+c]=static_cast<BYTE>(std::clamp(std::lround(v),0L,255L));
        }
    }
    return result;
}
// Re-render fit reference (council rounds 7-9): a frozen RGBA image made from
// hand-typed labels by tools/prototype/rerender_reference.py. Private file
// fixtures only; it must match the supplied file's size exactly.
std::optional<okuread::rerender_fit::Reference> fit_reference(IWICImagingFactory* factory,const FilePixels& input) {
    wchar_t file[32768]{};const auto n=GetEnvironmentVariableW(L"OKUREAD_TEST_FIT_REFERENCE",file,32768);
    if(!n)return std::nullopt;
    wchar_t ignored[4]{};
    if(n>=32768 || !on_isolated_test_desktop() || GetEnvironmentVariableW(L"OKUREAD_TEST_CAPTION_SCALE",ignored,4) || GetEnvironmentVariableW(L"OKUREAD_TEST_FILE_AUGMENT",ignored,4))
        throw std::runtime_error("Private unscaled fit reference required.");
    winrt::com_ptr<IWICBitmapDecoder> decoder;winrt::check_hresult(factory->CreateDecoderFromFilename(file,nullptr,GENERIC_READ,WICDecodeMetadataCacheOnDemand,decoder.put()));
    winrt::com_ptr<IWICBitmapFrameDecode> frame;winrt::check_hresult(decoder->GetFrame(0,frame.put()));
    UINT width{},height{};winrt::check_hresult(frame->GetSize(&width,&height));
    if(static_cast<int>(width)!=input.width || static_cast<int>(height)!=input.height)throw std::runtime_error("Fit reference size differs from the supplied file.");
    winrt::com_ptr<IWICFormatConverter> converted;winrt::check_hresult(factory->CreateFormatConverter(converted.put()));
    winrt::check_hresult(converted->Initialize(frame.get(),GUID_WICPixelFormat32bppBGRA,WICBitmapDitherTypeNone,nullptr,0,WICBitmapPaletteTypeCustom));
    auto bgra=pixels(converted.get(),{0,0,input.width,input.height});
    return okuread::rerender_fit::Reference{input.width,input.height,std::move(bgra.bytes)};
}
// Opt-in council pictures of a SUPPLIED file only: the file with the overlay
// composed on top, and the overlay alone. Refused off the private desktop.
std::wstring fit_picture_directory() {
    wchar_t value[32768]{};const auto n=GetEnvironmentVariableW(L"OKUREAD_TEST_FIT_PICTURES",value,32768);
    if(!n)return {};
    if(n>=32768 || !on_isolated_test_desktop())throw std::runtime_error("Private picture directory required.");
    return std::wstring(value,n);
}
void write_png(IWICImagingFactory* factory,const std::wstring& path,int width,int height,const BYTE* bgra) {
    winrt::com_ptr<IWICStream> stream;winrt::check_hresult(factory->CreateStream(stream.put()));
    winrt::check_hresult(stream->InitializeFromFilename(path.c_str(),GENERIC_WRITE));
    winrt::com_ptr<IWICBitmapEncoder> encoder;winrt::check_hresult(factory->CreateEncoder(GUID_ContainerFormatPng,nullptr,encoder.put()));
    winrt::check_hresult(encoder->Initialize(stream.get(),WICBitmapEncoderNoCache));
    winrt::com_ptr<IWICBitmapFrameEncode> frame;winrt::check_hresult(encoder->CreateNewFrame(frame.put(),nullptr));
    winrt::check_hresult(frame->Initialize(nullptr));winrt::check_hresult(frame->SetSize(width,height));
    WICPixelFormatGUID format=GUID_WICPixelFormat32bppBGRA;winrt::check_hresult(frame->SetPixelFormat(&format));
    if(format!=GUID_WICPixelFormat32bppBGRA)throw std::runtime_error("PNG encoder refused BGRA.");
    winrt::check_hresult(frame->WritePixels(height,width*4,static_cast<UINT>(static_cast<size_t>(width)*height*4),const_cast<BYTE*>(bgra)));
    winrt::check_hresult(frame->Commit());winrt::check_hresult(encoder->Commit());
}
struct FitOptions { const okuread::rerender_fit::Reference* reference{};IWICImagingFactory* factory{};std::wstring pictures; };
class FileSurface final {
public:
    FileSurface(const FilePixels& input,cudaStream_t stream):width_(input.width),height_(input.height),stream_(stream) {
        try {
            const cudaChannelFormatDesc format{8,8,8,8,cudaChannelFormatKindUnsigned};
            check(cudaMallocArray(&array_,&format,width_,height_,cudaArraySurfaceLoadStore),"file_fixture_array");
            check(cudaMemcpy2DToArrayAsync(array_,0,0,input.bytes.data(),static_cast<size_t>(width_)*4,static_cast<size_t>(width_)*4,height_,cudaMemcpyHostToDevice,stream_),"file_fixture_upload_only");
            cudaResourceDesc resource{};resource.resType=cudaResourceTypeArray;resource.res.array.array=array_;check(cudaCreateSurfaceObject(&surface_,&resource),"file_fixture_surface");
        }catch(...) { release();throw; }
    }
    ~FileSurface() { release(); }
    FileSurface(const FileSurface&)=delete;FileSurface& operator=(const FileSurface&)=delete;
    gpu::Image view() const { return {surface_,width_,height_,0,80,nullptr,0}; }
private:
    void release() noexcept { cudaStreamSynchronize(stream_);if(surface_)cudaDestroySurfaceObject(surface_);if(array_)cudaFreeArray(array_);surface_=0;array_=nullptr; }
    cudaArray_t array_{};cudaSurfaceObject_t surface_{};int width_{},height_{};cudaStream_t stream_{};
};
std::string compact(std::string value) {
    // Compare Unicode words, not the individual bytes of their UTF-8 form.
    // Punctuation normalization must not erase Turkish/other letters from
    // either a supplied reference or the recognized result.
    const auto folded=QString::fromUtf8(value).normalized(QString::NormalizationForm_KC).toCaseFolded();
    QString result;for(const auto ch:folded)if(ch.isLetterOrNumber() || ch.isMark() || ch==QChar('_'))result+=ch;
    return result.toUtf8().toStdString();
}
bool self_test(IWICImagingFactory* factory) {
    std::array<BYTE,13*7*4> source{};for(size_t i=0;i<source.size()/4;++i) { source[4*i]=static_cast<BYTE>(i);source[4*i+1]=17;source[4*i+2]=93;source[4*i+3]=255; }
    winrt::com_ptr<IWICBitmap> bitmap;winrt::check_hresult(factory->CreateBitmapFromMemory(13,7,GUID_WICPixelFormat32bppBGRA,13*4,static_cast<UINT>(source.size()),source.data(),bitmap.put()));
    const auto cropped=pixels(bitmap.get(),{2,3,5,2});
    for(int y=0;y<2;++y)for(int x=0;x<5;++x)for(int c=0;c<4;++c)if(cropped.bytes[static_cast<size_t>((y*5+x)*4+c)]!=source[static_cast<size_t>(((y+3)*13+x+2)*4+c)])return false;
    unsigned rejected{};for(const auto rectangle:{WICRect{-1,0,1,1},WICRect{0,0,0,1},WICRect{12,6,2,2},WICRect{0,0,8193,1}})try { const auto ignored=pixels(bitmap.get(),rectangle);(void)ignored; }catch(...) { ++rejected; }
    return rejected==4 && compact("\xC3\x87" "A")==compact("\xC3\xA7" "a") &&
           compact("\xC3\xA7")!="c" && compact("2,500")!="250" && compact("2,500")=="2500" &&
           compact("\xE0\xA4\x95\xE0\xA4\xBF")!=compact("\xE0\xA4\x95");
}
// Window-free cover check: each word's measured palette and its ink cover laid
// over the input exactly where the drawing anchors it (the native export's
// pixel box plus the cover's offset), without drawing any letters. Counts the
// palettes that read a third colour or an outline and the cover pixels far
// from the word's paper. OKUREAD_DIAGNOSTIC_COVER_IMAGE=<path> also writes the
// covered image and an approximate redraw as local PPMs for inspection (opt-in,
// announced below). The redraw reuses the source's own letter shapes (masked
// pixels at least 64 levels from the cover colour) in the measured foreground,
// with a one-pixel ring in the measured outline colour when there is one; it
// shows the colours the overlay would use, not its font.
void report_cover_oracle(const FilePixels& input,const OcrResult& result,bool curved) {
    FilePixels covered=input,redrawn=input;
    unsigned outlined{},chromatic{},covers{},filled{};unsigned long long masked{},distant{},residual{};
    // Every pixel some cover masks, then each drawn box's unmasked pixels far
    // from its paper: letter parts the overlay would leave visible.
    std::vector<std::uint8_t> any_mask(static_cast<size_t>(input.width)*input.height);
    struct DrawnBox{int x,y,w,h;const int* paper;};std::vector<DrawnBox> drawn_boxes;
    for(size_t index=0;index<result.words.size();++index) {
        const auto& word=result.words[index];
        const auto& c=word.colors;
        if(c.valid!=1)continue;
        const int fg_chroma=std::max({c.foreground[0],c.foreground[1],c.foreground[2]})-std::min({c.foreground[0],c.foreground[1],c.foreground[2]});
        outlined+=c.has_outline==1;chromatic+=fg_chroma>=48;
        unsigned word_masked{},word_far{};
        const auto& cover=word.ink_cover;
        const auto geometry=bounded_reading_geometry(word.quad,input.width,input.height);
        if(cover && geometry) {
            const auto& q=geometry->quad;float left=q[0],top=q[1];
            for(int k=1;k<4;++k){left=std::min(left,q[2*k]);top=std::min(top,q[2*k+1]);}
            const int rx=static_cast<int>(std::ceil(double(left)-.5))+cover->dx,ry=static_cast<int>(std::ceil(double(top)-.5))+cover->dy;
            ++covers;filled+=!cover->fill.empty();
            drawn_boxes.push_back({rx-cover->dx,ry-cover->dy,int(cover->box_width),int(cover->box_height),c.background});
            unsigned order{};
            std::vector<std::uint8_t> glyph(static_cast<size_t>(cover->width)*cover->height);
            for(unsigned y=0;y<cover->height;++y)for(unsigned x=0;x<cover->width;++x) {
                if(!cover->masked(x,y))continue;
                const std::uint8_t* rgb=nullptr;
                if(!cover->fill.empty())rgb=cover->fill.data()+3ULL*order;
                else if(cover->cell)rgb=cover->grid.data()+3ULL*((y/cover->cell)*cover->columns()+x/cover->cell);
                else rgb=cover->grid.data();
                ++order;++word_masked;
                int distance=0;for(int k=0;k<3;++k)distance=std::max(distance,std::abs(int(rgb[k])-c.background[k]));
                word_far+=distance>24;
                const int px=rx+static_cast<int>(x),py=ry+static_cast<int>(y);
                if(px<0 || py<0 || px>=covered.width || py>=covered.height)continue;
                any_mask[static_cast<size_t>(py)*input.width+px]=1;
                auto* out=covered.bytes.data()+(static_cast<size_t>(py)*covered.width+px)*4;
                const auto* source=input.bytes.data()+(static_cast<size_t>(py)*input.width+px)*4;
                int ink=0;for(int k=0;k<3;++k)ink=std::max(ink,std::abs(int(source[2-k])-int(rgb[k])));
                glyph[static_cast<size_t>(y)*cover->width+x]=ink>=64;
                out[0]=rgb[2];out[1]=rgb[1];out[2]=rgb[0];
                auto* drawn=redrawn.bytes.data()+(static_cast<size_t>(py)*redrawn.width+px)*4;
                drawn[0]=rgb[2];drawn[1]=rgb[1];drawn[2]=rgb[0];
            }
            for(unsigned y=0;y<cover->height;++y)for(unsigned x=0;x<cover->width;++x) {
                const int px=rx+static_cast<int>(x),py=ry+static_cast<int>(y);
                if(!cover->masked(x,y) || px<0 || py<0 || px>=redrawn.width || py>=redrawn.height)continue;
                const int* colour=nullptr;
                if(glyph[static_cast<size_t>(y)*cover->width+x])colour=c.foreground;
                else if(c.has_outline==1) {
                    bool ring=false;
                    for(int dy=-1;dy<=1 && !ring;++dy)for(int dx=-1;dx<=1;++dx){
                        const int nx=static_cast<int>(x)+dx,ny=static_cast<int>(y)+dy;
                        if(nx>=0 && ny>=0 && nx<cover->width && ny<cover->height && glyph[static_cast<size_t>(ny)*cover->width+nx]){ring=true;break;}
                    }
                    if(ring)colour=c.outline;
                }
                if(!colour)continue;
                auto* drawn=redrawn.bytes.data()+(static_cast<size_t>(py)*redrawn.width+px)*4;
                drawn[0]=static_cast<BYTE>(colour[2]);drawn[1]=static_cast<BYTE>(colour[1]);drawn[2]=static_cast<BYTE>(colour[0]);
            }
        }
        masked+=word_masked;distant+=word_far;
        if(index<512)
            std::printf("{\"event\":\"offline_word_appearance\",\"curved_enabled\":%s,\"index\":%zu,\"foreground\":[%d,%d,%d],\"background\":[%d,%d,%d],\"has_outline\":%d,\"outline\":[%d,%d,%d],\"paper_spread\":%u,\"cover_kind\":%u,\"cover_fill\":%s,\"masked\":%u,\"far_from_paper\":%u}\n",
                curved?"true":"false",index,c.foreground[0],c.foreground[1],c.foreground[2],c.background[0],c.background[1],c.background[2],c.has_outline,
                c.outline[0],c.outline[1],c.outline[2],unsigned(word.paper_spread),cover?unsigned(cover->kind):0U,cover && !cover->fill.empty()?"true":"false",word_masked,word_far);
    }
    std::vector<std::uint8_t> counted(any_mask.size());
    for(const auto& box:drawn_boxes)
        for(int y=std::max(0,box.y);y<std::min(input.height,box.y+box.h);++y)for(int x=std::max(0,box.x);x<std::min(input.width,box.x+box.w);++x) {
            const size_t at=static_cast<size_t>(y)*input.width+x;
            if(any_mask[at] || counted[at])continue;
            const auto* source=input.bytes.data()+at*4;
            int distance=0;for(int k=0;k<3;++k)distance=std::max(distance,std::abs(int(source[2-k])-box.paper[k]));
            if(distance>=64){counted[at]=1;++residual;}
        }
    wchar_t path[MAX_PATH]{};
    const auto length=GetEnvironmentVariableW(L"OKUREAD_DIAGNOSTIC_COVER_IMAGE",path,MAX_PATH);
    bool saved=false;
    if(length>0 && length<MAX_PATH-16) {
        saved=true;
        for(const auto* image:{&covered,&redrawn}) {
            std::wstring target(path);target+=curved?L".curved":L".flat";target+=image==&covered?L".cover.ppm":L".text.ppm";
            FILE* file=nullptr;
            if(_wfopen_s(&file,target.c_str(),L"wb") || !file){saved=false;continue;}
            std::fprintf(file,"P6\n%d %d\n255\n",image->width,image->height);
            for(size_t i=0;i<image->bytes.size();i+=4){const unsigned char rgb[3]{image->bytes[i+2],image->bytes[i+1],image->bytes[i]};std::fwrite(rgb,1,3,file);}
            saved=std::fclose(file)==0 && saved;
        }
    }
    std::printf("{\"event\":\"offline_cover_oracle\",\"curved_enabled\":%s,\"words\":%zu,\"outlined_palettes\":%u,\"chromatic_foregrounds\":%u,\"covers\":%u,\"filled_covers\":%u,\"masked_pixels\":%llu,\"far_from_paper_pixels\":%llu,\"residual_ink_pixels\":%llu,\"windows_created\":false,\"images_saved\":%s}\n",
        curved?"true":"false",result.words.size(),outlined,chromatic,covers,filled,masked,distant,residual,saved?"true":"false");
}
Snapshot file_snapshot(const FilePixels& input,const OcrResult& result) {
    Snapshot snapshot;SnapshotPage page;page.desktop={0,0,input.width,input.height};
    for(const auto& word:result.words) {
        const auto geometry=bounded_reading_geometry(word.quad,input.width,input.height);
        if(!geometry)throw std::runtime_error("A file word has no usable reading coordinates.");
        SnapshotWord value;value.text=QString::fromUtf8(word.text);value.quad=geometry->quad;value.confidence=word.confidence;
        value.verification=word.needs_verification || high_risk_token(value.text);value.geometry_valid=word.geometry_valid && !geometry->approximate;
        value.letters=word.letters;value.seeded_bands=word.seeded_core && word.letters.count;value.ink_fitted=word.ink_fitted && !geometry->approximate;value.from_curve=word.from_curve;value.curve_error=word.curve_error;value.line=word.line;
        value.has_colors=word.colors.valid==1;value.flat_paper=value.has_colors && word.paper_spread<=flat_paper_limit;value.ink_cover=word.ink_cover;
        const auto color=[](const int* rgb){return QColor(rgb[0],rgb[1],rgb[2]);};
        value.colors={color(word.colors.foreground),color(word.colors.background)};
        value.weight_tier=word.weight_tier;
        if(word.colors.valid==1 && word.colors.has_outline==1 && word.colors.outline_width>=1 && word.colors.outline_width<=4) {
            value.has_outline=true;
            value.outline_width=static_cast<std::uint8_t>(word.colors.outline_width);
            value.outline=(static_cast<std::uint32_t>(word.colors.outline[0]&255)<<16)|
                          (static_cast<std::uint32_t>(word.colors.outline[1]&255)<<8)|
                          static_cast<std::uint32_t>(word.colors.outline[2]&255);
        }
        page.words.push_back(std::move(value));
    }
    snapshot.pages.push_back(std::move(page));
    return snapshot;
}
okuread::reading_fixture::SourceExport native_source(const FilePixels& input,const OcrResult& result,
    okuread::reading_fixture::SourceCoverage* target_counts=nullptr,const QString& target={},bool best_effort=true) {
    const auto snapshot=file_snapshot(input,result);
    wchar_t strict[4]{};
    if(on_isolated_test_desktop() && GetEnvironmentVariableW(L"OKUREAD_TEST_STRICT_EXPORT",strict,4)==1 && strict[0]==L'1')best_effort=false;
    return okuread::reading_fixture::export_source_lines(snapshot,target_counts,target,true,best_effort);
}
struct ExpectedBox { size_t index{};okuread::reading_fixture::SourceBox box;bool drawable{};unsigned origin{0xffffffffU}; };
void report_boxes(const char* event,bool curved,const std::vector<ExpectedBox>& boxes){
    unsigned count{};
    for(const auto& item:boxes){if(count++==512)break;
        std::printf("{\"event\":\"%s\",\"curved_enabled\":%s,\"index\":%zu,\"raw_index\":%u,\"x\":%d,\"y\":%d,\"width\":%d,\"height\":%d,\"drawable\":%s}\n",
            event,curved?"true":"false",item.index,item.origin,item.box.x,item.box.y,item.box.width,item.box.height,item.drawable?"true":"false");
    }
}
// Round 9: the Read document exactly as the app builds it (snapshot_native.hpp:
// block_reading_text over the exported batch and the accepted words), checked
// in memory against the reading groups. Numbers and booleans only:
// - paragraphs_follow_groups: paragraph n is group n's rows joined, in order;
// - each accepted word's text is in the document exactly once, except a
//   silent second recognition (read through its host word, not again);
// - unplaced: accepted words with no position, appended after the groups.
void report_reading_document(const FilePixels& input,const OcrResult& result,const okuread::reading_fixture::SourceLines& batch,
                             const std::vector<okuread::reading_fixture::ReadingBlock>& blocks) {
    namespace rf=okuread::reading_fixture;
    const auto snapshot=file_snapshot(input,result);
    std::vector<rf::DocumentPage> pages;std::uint32_t origin{};
    for(const auto& page:snapshot.pages){
        auto& target=pages.emplace_back();target.monitor={page.desktop.x,page.desktop.y,page.desktop.width,page.desktop.height};
        for(const auto& word:page.words){if(word.can_read())target.words.push_back({origin,word.line,word.text.toStdWString(),word.quad});++origin;}
    }
    if(pages.front().words.empty())return;
    const auto document=rf::block_reading_text(batch,pages);
    std::vector<std::wstring> paragraphs;
    {std::size_t start=std::wstring_view(document).find(L'\n')+1;
     const auto end=document.size()>=2?document.size()-2:document.size(); // "\n\n" closes the monitor
     while(start<=end){const auto next=document.find(L'\n',start);const auto stop=next==std::wstring::npos || next>end?end:next;
         paragraphs.push_back(document.substr(start,stop-start));if(stop>=end)break;start=stop+1;}}
    bool follow=paragraphs.size()>=blocks.size();
    for(std::size_t i=0;i<blocks.size() && follow;++i)follow=paragraphs[i]==rf::paragraph_text(blocks[i].text);
    // Tokens of the document against the accepted words' tokens, minus silent
    // words (their origins are placed, so they are never appended either).
    std::unordered_set<std::uint32_t> silent_origins;std::size_t silent{};
    for(const auto& block:blocks)for(std::size_t n=block.lines.size()-block.silent;n<block.lines.size();++n)
        for(const auto& word:batch.lines[block.lines[n]].words){silent_origins.insert(word.origin);++silent;}
    const auto tokens=[](std::wstring_view text,std::vector<std::wstring>& into){
        std::size_t at{};while(at<text.size()){const auto end=text.find_first_of(L" \n\t",at);const auto stop=end==std::wstring_view::npos?text.size():end;
            if(stop>at)into.emplace_back(text.substr(at,stop-at));at=stop+1;}};
    std::vector<std::wstring> read,accepted;
    for(std::size_t i=0;i<paragraphs.size();++i)tokens(paragraphs[i],read);
    std::size_t accepted_words{};
    for(const auto& word:pages.front().words)if(!silent_origins.contains(word.origin)){tokens(word.text,accepted);++accepted_words;}
    // A row ending in a hyphen before a lower-case row joins without a space
    // (paragraph_text): each such join leaves two accepted tokens unmatched
    // and one joined token extra.
    std::size_t joins{};
    for(const auto& block:blocks){std::size_t at{};std::wstring_view text(block.text);
        while(true){const auto end=text.find(L'\n',at);if(end==std::wstring_view::npos)break;
            if(end>at && text[end-1]==L'-' && end+1<text.size() && std::iswlower(text[end+1]))++joins;at=end+1;}}
    std::sort(read.begin(),read.end());std::sort(accepted.begin(),accepted.end());
    std::vector<std::wstring> missing,extra;
    std::set_difference(accepted.begin(),accepted.end(),read.begin(),read.end(),std::back_inserter(missing));
    std::set_difference(read.begin(),read.end(),accepted.begin(),accepted.end(),std::back_inserter(extra));
    std::unordered_set<std::uint32_t> placed;
    for(const auto& line:batch.lines)for(const auto& word:line.words)placed.insert(word.origin);
    std::size_t unplaced{};for(const auto& word:pages.front().words)unplaced+=!placed.contains(word.origin);
    std::printf("{\"event\":\"offline_reading_document\",\"paragraphs\":%zu,\"groups\":%zu,\"paragraphs_follow_groups\":%s,\"accepted_words\":%zu,\"silent_words\":%zu,\"document_tokens\":%zu,\"accepted_tokens\":%zu,\"missing_tokens\":%zu,\"extra_tokens\":%zu,\"unplaced_words\":%zu,\"hyphen_joins\":%zu,\"characters\":%zu,\"recognized_text_saved\":false}\n",
        paragraphs.size(),blocks.size(),follow?"true":"false",accepted_words,silent,read.size(),accepted.size(),missing.size(),extra.size(),unplaced,joins,document.size());
}
// Numeric-only paragraph membership for local file regressions. This is the
// same transported source and grouping used by the native application; no
// recognized strings or source images leave memory.
void report_reading_groups(const FilePixels& input,const OcrResult& result,const std::vector<std::string>& expected,bool curved) {
    const auto exported=native_source(input,result);
    if(exported.batch.lines.empty())return;
    const auto source=okuread::reading_fixture::decode_source_lines(okuread::reading_fixture::encode_source_lines(exported.batch));
    const auto blocks=okuread::reading_fixture::reading_blocks(source);
    if(curved){
        // Cost of the grouping itself (what the app and the document pay per
        // read): median of 31 runs, microseconds.
        std::vector<double> us;
        for(unsigned n=0;n<31;++n){const auto t=std::chrono::steady_clock::now();const auto again=okuread::reading_fixture::reading_blocks(source);
            us.push_back(std::chrono::duration<double,std::micro>(std::chrono::steady_clock::now()-t).count());if(again.size()!=blocks.size())throw std::runtime_error("Unstable grouping.");}
        std::nth_element(us.begin(),us.begin()+15,us.end());
        std::printf("{\"event\":\"offline_reading_timing\",\"lines\":%zu,\"groups\":%zu,\"reading_blocks_us\":%.2f}\n",source.lines.size(),blocks.size(),us[15]);
        report_reading_document(input,result,exported.batch,blocks);
    }
    for(std::size_t group=0;group<blocks.size();++group){
        const auto& block=blocks[group];std::size_t ordinal{},word_index{};
        for(std::size_t position=0;position<block.lines.size();++position)for(std::size_t n=0;n<source.lines[block.lines[position]].words.size();++n){
            const auto line=block.lines[position];
            const auto& word=source.lines[line].words[n];const auto text=compact(winrt::to_string(word.text));
            // Every word of every group, numbers only (council grouping score).
            // "silent": a second recognition in the group, not in its text;
            // "source": where an added (moved or clipped) word was recognized.
            const auto target=word_index<block.targets.size()?block.targets[word_index]:word.box;++word_index;
            const bool silent=position+block.silent>=block.lines.size();
            if(curved){const auto at=okuread::reading_fixture::reading_box(word);const auto from=okuread::reading_fixture::source_box(word);
                // "ink": the measured foreground grouping compares (round 9), -1 without colours.
                // "target" (round 10): the box a screen reader and the pointer get for the word.
                std::printf("{\"event\":\"offline_reading_word\",\"group\":%zu,\"line\":%zu,\"ordinal\":%zu,\"drawing\":%u,\"characters\":%zu,\"x\":%d,\"y\":%d,\"width\":%d,\"height\":%d,\"reading\":[%d,%d,%d,%d],\"source\":[%d,%d,%d,%d],\"target\":[%d,%d,%d,%d],\"silent\":%s,\"ink\":%d}\n",
                group,line,ordinal,static_cast<unsigned>(word.drawing),word.text.size(),word.box.x,word.box.y,word.box.width,word.box.height,at.x,at.y,at.width,at.height,
                from.x,from.y,from.width,from.height,target.x,target.y,target.width,target.height,silent?"true":"false",word.has_colors?static_cast<int>(word.foreground&0xffffffU):-1);}
            // The wire preserves line and word order but omits the diagnostic origin.
            for(std::size_t i=0;i<expected.size();++i)if(text==expected[i])
                std::printf("{\"event\":\"offline_reading_member\",\"curved_enabled\":%s,\"index\":%zu,\"raw_index\":%u,\"group\":%zu,\"line\":%zu,\"source_ordinal\":%zu,\"silent\":%s,\"planned_draw\":%s,\"drawing\":%u,\"x\":%d,\"y\":%d,\"width\":%d,\"height\":%d}\n",
                    curved?"true":"false",i,exported.batch.lines.at(line).words.at(n).origin,group,line,ordinal,silent?"true":"false",okuread::reading_fixture::word_is_drawn(source,line,n)?"true":"false",static_cast<unsigned>(word.drawing),word.box.x,word.box.y,word.box.width,word.box.height);
            ++ordinal;
        }
        const auto b=block.bounds;
        std::size_t offset{},token{},spoken_words{};
        while(offset<block.text.size()){
            const auto end=block.text.find_first_of(L" \n\t\r",offset);
            const auto text=compact(winrt::to_string(std::wstring_view(block.text).substr(offset,end==std::wstring::npos?end:end-offset)));
            if(!text.empty())++spoken_words;
            for(std::size_t i=0;i<expected.size();++i)if(text==expected[i])
                std::printf("{\"event\":\"offline_reading_order\",\"curved_enabled\":%s,\"index\":%zu,\"group\":%zu,\"ordinal\":%zu}\n",curved?"true":"false",i,group,token);
            if(end==std::wstring::npos)break;
            offset=end+1;++token;
        }
        std::printf("{\"event\":\"offline_reading_group\",\"curved_enabled\":%s,\"group\":%zu,\"lines\":%zu,\"words\":%zu,\"spoken_words\":%zu,\"x\":%d,\"y\":%d,\"width\":%d,\"height\":%d}\n",
            curved?"true":"false",group,block.lines.size(),ordinal,spoken_words,b.x,b.y,b.width,b.height);
    }
}
struct NativeReadingEvidence {
    unsigned words{},matched{},invalid_boxes{};
    okuread::reading_fixture::SourceCoverage coverage;
    std::vector<bool> present;
    std::vector<ExpectedBox> boxes;
};
NativeReadingEvidence native_reading(const FilePixels& input,const OcrResult& result,const std::vector<std::string>& expected) {
    const auto exported=native_source(input,result);
    std::vector<bool> found(expected.size());std::vector<ExpectedBox> boxes;
    for(const auto& line:exported.batch.lines)for(const auto& word:line.words) {
        const auto text=compact(winrt::to_string(word.text));
        for(size_t i=0;i<expected.size();++i)if(text==expected[i]){found[i]=true;boxes.push_back({i,word.box,word.can_draw(),word.origin});}
    }
    return {exported.coverage.displayed_words,static_cast<unsigned>(std::count(found.begin(),found.end(),true)),exported.coverage.invalid_box_words,
            exported.coverage,std::move(found),std::move(boxes)};
}
// Optional private-file comparison. The harness supplies a fresh random key
// for this run only and never saves it. Per-word keyed identities let it
// compare multisets and placement across binaries without writing OCR text.
// This diagnostic executable is not part of the application/MSI payload.
std::string word_comparison_key() {
    wchar_t value[65]{};const auto n=GetEnvironmentVariableW(L"OKUREAD_TEST_WORD_COMPARISON_KEY",value,65);
    if(!n)return {};
    if(n!=64 || !on_isolated_test_desktop() || !std::all_of(value,value+n,[](wchar_t c){return (c>=L'0' && c<=L'9') || (c>=L'a' && c<=L'f');}))
        throw std::runtime_error("Private ephemeral word comparison required.");
    return winrt::to_string(std::wstring_view(value,n));
}
void report_word_set(const FilePixels& input,const OcrResult& result,bool curved,const std::string& key) {
    if(key.empty())return;
    const auto exported=native_source(input,result);
    std::vector<bool> positioned(result.words.size()),drawn(result.words.size());
    for(const auto& line:exported.batch.lines)for(const auto& word:line.words)if(word.origin<result.words.size()){
        positioned[word.origin]=true;drawn[word.origin]=word.can_draw();
    }
    for(std::size_t i=0;i<result.words.size();++i){
        const auto& word=result.words[i];ipc::Writer identity;identity.text(key);identity.text(word.text);
        const auto id=okuread::hex_digest(okuread::sha256(identity.bytes));
        const bool readable=okuread::verified_reading(word.confidence,word.needs_verification) && !high_risk_token(QString::fromUtf8(word.text));
        std::printf("{\"event\":\"offline_word_comparison\",\"curved_enabled\":%s,\"id\":\"%s\",\"raw_index\":%zu,\"readable\":%s,\"positioned\":%s,\"drawn\":%s,\"precise\":%s,\"fallback\":%s,\"recognized_text_saved\":false}\n",
            curved?"true":"false",id.c_str(),i,readable?"true":"false",positioned[i]?"true":"false",drawn[i]?"true":"false",word.geometry_valid && word.ink_fitted?"true":"false",word.reading_fallback?"true":"false");
    }
}
void report_source_collisions(const FilePixels& input,const OcrResult& result,const std::vector<std::string>& expected,bool curved) {
    namespace rf=okuread::reading_fixture;
    // Opt-in fixture metadata only. Text stays in memory; numeric indices let
    // a failed export be distinguished from a failed source-pixel fit.
    std::vector<std::optional<rf::SourceWord>> isolated(result.words.size());
    for(size_t i=0;i<result.words.size();++i) {
        OcrResult one;one.words.push_back(result.words[i]);const auto item=native_source(input,one,nullptr,{},false);
        if(item.batch.lines.size()==1 && item.batch.lines[0].words.size()==1)isolated[i]=item.batch.lines[0].words[0];
    }
    for(size_t i=0;i<result.words.size();++i) {
        if(!isolated[i])continue;
        const auto target=compact(result.words[i].text);const auto& a=*isolated[i];
        for(size_t index=0;index<expected.size();++index)if(target==expected[index]) {
            unsigned emitted{};
            for(size_t j=0;j<isolated.size() && emitted<256;++j) {
                if(i==j || !isolated[j] || !rf::source_boxes_overlap(a.box,isolated[j]->box))continue;
                const auto& b=*isolated[j];++emitted;
                std::printf("{\"event\":\"offline_expected_collision\",\"curved_enabled\":%s,\"index\":%zu,\"raw_index\":%zu,\"other_index\":%zu,\"drawable\":%s,\"other_drawable\":%s,\"other_line\":%u,\"other_characters\":%zu,\"target_box\":[%d,%d,%d,%d],\"other_box\":[%d,%d,%d,%d]}\n",
                    curved?"true":"false",index,i,j,a.can_draw()?"true":"false",b.can_draw()?"true":"false",result.words[j].line,result.words[j].text.size(),a.box.x,a.box.y,a.box.width,a.box.height,b.box.x,b.box.y,b.box.width,b.box.height);
            }
        }
    }
}
// Decision 0026, private scoring only: OKUREAD_TEST_COVER 0 none, 1 what the
// Settings option does (the seeded ink mask, the flat fill without one), 3 the
// round 7 option (flat paper only), kept as the scorer's comparison column.
unsigned test_number(const wchar_t* name,unsigned fallback,unsigned maximum) {
    wchar_t value[8]{};const auto n=GetEnvironmentVariableW(name,value,8);
    if(!n || n>=8 || !on_isolated_test_desktop())return fallback;
    unsigned result{};for(unsigned i=0;i<n;++i){if(value[i]<L'0' || value[i]>L'9')return fallback;result=result*10+static_cast<unsigned>(value[i]-L'0');}
    return result<=maximum?result:fallback;
}
okuread::reading_fixture::native::PaperCover test_cover() {
    using okuread::reading_fixture::native::PaperCover;
    switch(test_number(L"OKUREAD_TEST_COVER",0,3)){case 1:return PaperCover::ink;case 3:return PaperCover::flat;default:return PaperCover::none;}
}
struct RenderEvidence { unsigned planned{},surviving_known{};size_t alpha_pixels{};bool complete{};double preparation_ms{};std::vector<ExpectedBox> boxes; };
RenderEvidence render_fixture(const FilePixels& input,const OcrResult& result,const std::vector<std::string>& expected,int style_mode=-1,const FitOptions& fit={}) {
    namespace native=okuread::reading_fixture::native;
    const auto started=std::chrono::steady_clock::now();
    const auto exported=native_source(input,result);const auto& source=exported.batch;
    if(source.lines.empty()){RenderEvidence empty;empty.complete=true;return empty;}
    const auto blocks=okuread::reading_fixture::reading_blocks(source);
    const auto drawings=okuread::reading_fixture::drawing_blocks(source,blocks);
    struct Fonts {native::GlyphFontSet set{native::create_glyph_font_set(-32)};~Fonts(){native::destroy_glyph_font_set(set);}} fonts;
    native::demand(!fonts.set.empty(),"Native offline font unavailable.");
    const HFONT base_font=fonts.set.fonts[0];
    RenderEvidence evidence;std::vector<bool> known(expected.size());
    // Private placement audit: one numeric row per drawn word (export box and
    // actual raster ink bounds). No text or pixels leave this process.
    wchar_t placement_flag[4]{};
    const bool placement_rows=on_isolated_test_desktop() && GetEnvironmentVariableW(L"OKUREAD_TEST_PLACEMENT_ROWS",placement_flag,4)==1 && placement_flag[0]==L'1';
    // Private drawing comparison (council rounds 4 and 5): also draw every
    // block with each word's own exact glyph scale and its outline measured
    // by a path, as before the size grid, and print one numeric row per word
    // with the difference in drawn alpha.
    wchar_t compare_flag[4]{};
    const bool compare_rows=placement_rows && GetEnvironmentVariableW(L"OKUREAD_TEST_PLACEMENT_COMPARE",compare_flag,4)==1 && compare_flag[0]==L'1';
    const auto cover=test_cover();
    // Round 10: each word's reading target (what a screen reader and the
    // pointer get), printed beside its drawing box in the placement rows.
    const auto word_targets=placement_rows?okuread::reading_fixture::reading_targets(source):std::vector<std::vector<okuread::reading_fixture::SourceBox>>{};
    unsigned block_index{};
    // Fit score / pictures: the blocks composed into one plane at file
    // coordinates, and the drawn words to score against the reference.
    const bool fit_plane=fit.reference || !fit.pictures.empty();
    std::vector<std::uint32_t> plane(fit_plane?static_cast<size_t>(input.width)*input.height:0);
    // Round 8: with a cover the letters are also drawn without it, so the score
    // takes the cover's opacity and the drawn ink apart (rerender_fit.hpp).
    const bool ink_plane_needed=fit_plane && cover!=native::PaperCover::none;
    std::vector<std::uint32_t> ink_plane(ink_plane_needed?plane.size():0);
    struct DrawnWord { okuread::reading_fixture::SourceBox box;unsigned origin{},drawing{},block{};bool approximate{},displaced{},has_quad{};unsigned cover{},cover_pixels{},measured_cover{};bool flat_paper{},has_colors{}; };
    std::vector<DrawnWord> drawn_words;
    for(const auto& block:drawings){
        native::RasterWorkspace workspace;std::vector<native::RasterWorkspace::GlyphScales> scales;
        if(placement_rows)workspace.glyph_scale_log=&scales;
        native::BlockVisual visual(source,block,native::Appearance::source_colors,true);visual.cover=cover;visual.rasterize(base_font,&workspace,{},&fonts.set);
        std::optional<native::BlockVisual> exact;
        if(compare_rows) {
            native::RasterWorkspace reference;reference.snap_glyph_sizes=false;reference.compose_outlines=false;
            exact.emplace(source,block,native::Appearance::source_colors,true);exact->rasterize(base_font,&reference,{},&fonts.set);
        }
        std::optional<native::BlockVisual> bare;
        if(ink_plane_needed) {
            native::RasterWorkspace scratch;
            bare.emplace(source,block,native::Appearance::source_colors,true);bare->rasterize(base_font,&scratch,{},&fonts.set);
        }
        for(const auto& scale:scales)
            std::printf("{\"event\":\"placement_scale\",\"block\":%u,\"exact\":[%.9g,%.9g],\"drawn\":[%.9g,%.9g],\"placement\":%d,\"width_ratio\":%.4f,\"projected\":%s}\n",block_index,scale.exact_x,scale.exact_y,scale.drawn_x,scale.drawn_y,static_cast<int>(scale.placement),scale.width_ratio,scale.projected?"true":"false");
        ++block_index;
        const auto b=block.bounds;
        if(fit_plane){
            okuread::rerender_fit::compose_over(plane,input.width,input.height,visual.bitmap.pixels,b.x,b.y,b.width,b.height);
            if(bare)okuread::rerender_fit::compose_over(ink_plane,input.width,input.height,bare->bitmap.pixels,b.x,b.y,b.width,b.height);
            for(const auto line:block.lines)for(std::size_t w=0;w<source.lines[line].words.size();++w)if(okuread::reading_fixture::word_is_drawn(source,line,w)){
                const auto& word=source.lines[line].words[w];
                drawn_words.push_back({word.box,word.origin,static_cast<unsigned>(word.drawing),block_index-1,word.approximate,word.displaced,word.has_quad,
                    word.ink_cover?word.ink_cover->kind:0U,word.ink_cover?word.ink_cover->masked_pixels():0U,
                    word.origin<result.words.size() && result.words[word.origin].ink_cover?result.words[word.origin].ink_cover->kind:0U,word.flat_paper,word.has_colors});
            }
        }
        for(size_t i=0;i<static_cast<size_t>(b.width)*b.height;++i)evidence.alpha_pixels+=(visual.bitmap.pixels[i]>>24)!=0;
        for(const auto line:block.lines)for(std::size_t w=0;w<source.lines[line].words.size();++w){
            const auto& word=source.lines[line].words[w];
            if(!okuread::reading_fixture::word_is_drawn(source,line,w))continue;++evidence.planned;size_t ink{};
            if(placement_rows) {
                int left=word.box.right(),top=word.box.bottom(),right=word.box.x,bottom=word.box.y;
                std::uint64_t alpha_sum{},alpha_squares{};
                unsigned strong_pixels{};
                for(int y=word.box.y;y<word.box.bottom();++y)for(int x=word.box.x;x<word.box.right();++x){
                    const auto alpha=visual.bitmap.pixels[static_cast<size_t>(y-b.y)*b.width+x-b.x]>>24;
                    alpha_sum+=alpha;alpha_squares+=static_cast<std::uint64_t>(alpha)*alpha;
                    strong_pixels+=alpha>=128;
                    if(alpha>=16){
                        left=std::min(left,x);top=std::min(top,y);right=std::max(right,x+1);bottom=std::max(bottom,y+1);}
                }
                // Numeric provenance of the source word: fit reason and gates.
                const bool has_origin=word.origin<result.words.size();
                const int fit_reason=has_origin?int(result.words[word.origin].fit_reason):-1;
                const bool ink_fitted=has_origin && result.words[word.origin].ink_fitted,geometry_valid=has_origin && result.words[word.origin].geometry_valid,
                           from_curve=has_origin && result.words[word.origin].from_curve;
                std::printf("{\"event\":\"placement_word\",\"raw_index\":%u,\"drawing\":%d,\"approximate\":%s,\"displaced\":%s,\"has_quad\":%s,\"fit_reason\":%d,\"ink_fitted\":%s,\"geometry_valid\":%s,\"from_curve\":%s,\"weight_tier\":%u,\"has_outline\":%s,\"outline\":%u,\"outline_width\":%u,\"foreground\":%u,\"background\":%u,\"characters\":%zu,\"alpha_sum\":%llu,\"alpha_squares\":%llu,\"strong_pixels\":%u,\"box\":[%d,%d,%d,%d],\"ink\":[%d,%d,%d,%d],\"target\":[%d,%d,%d,%d]}\n",
                    word.origin,static_cast<int>(word.drawing),word.approximate?"true":"false",word.displaced?"true":"false",word.has_quad?"true":"false",
                    fit_reason,ink_fitted?"true":"false",geometry_valid?"true":"false",from_curve?"true":"false",static_cast<unsigned>(word.weight_tier),
                    word.has_outline?"true":"false",word.outline,static_cast<unsigned>(word.outline_width),word.foreground,word.background,word.text.size(),
                    static_cast<unsigned long long>(alpha_sum),static_cast<unsigned long long>(alpha_squares),strong_pixels,word.box.x,word.box.y,word.box.width,word.box.height,left,top,std::max(0,right-left),std::max(0,bottom-top),
                    word_targets[line][w].x,word_targets[line][w].y,word_targets[line][w].width,word_targets[line][w].height);
                if(exact) {
                    int exact_left=word.box.right(),exact_top=word.box.bottom(),exact_right=word.box.x,exact_bottom=word.box.y;
                    std::uint64_t exact_sum{},exact_squares{},difference{};unsigned exact_strong{},greatest{},changed{};
                    for(int y=word.box.y;y<word.box.bottom();++y)for(int x=word.box.x;x<word.box.right();++x){
                        const auto at=static_cast<size_t>(y-b.y)*b.width+x-b.x;
                        const auto before=exact->bitmap.pixels[at]>>24,after=visual.bitmap.pixels[at]>>24;
                        const auto gap=before>after?before-after:after-before;
                        exact_sum+=before;exact_squares+=static_cast<std::uint64_t>(before)*before;exact_strong+=before>=128;difference+=gap;greatest=std::max(greatest,static_cast<unsigned>(gap));changed+=gap>=64;
                        if(before>=16){exact_left=std::min(exact_left,x);exact_top=std::min(exact_top,y);exact_right=std::max(exact_right,x+1);exact_bottom=std::max(exact_bottom,y+1);}
                    }
                    std::printf("{\"event\":\"placement_delta\",\"raw_index\":%u,\"has_quad\":%s,\"alpha_sum\":%llu,\"exact_alpha_sum\":%llu,\"alpha_squares\":%llu,\"exact_alpha_squares\":%llu,\"strong_pixels\":%u,\"exact_strong_pixels\":%u,\"absolute_difference\":%llu,\"greatest_difference\":%u,\"pixels_changed_64\":%u,\"ink\":[%d,%d,%d,%d],\"exact_ink\":[%d,%d,%d,%d]}\n",
                        word.origin,word.has_quad?"true":"false",static_cast<unsigned long long>(alpha_sum),static_cast<unsigned long long>(exact_sum),static_cast<unsigned long long>(alpha_squares),static_cast<unsigned long long>(exact_squares),strong_pixels,exact_strong,
                        static_cast<unsigned long long>(difference),greatest,changed,left,top,std::max(0,right-left),std::max(0,bottom-top),
                        exact_left,exact_top,std::max(0,exact_right-exact_left),std::max(0,exact_bottom-exact_top));
                }
            }
            const bool separator=word.text.size()==1 && (word.text[0]==L'\u00b7' || word.text[0]==L'\u2022' ||
                word.text[0]==L'\u30fb' || word.text[0]==L'\uff65');
            int separator_left=word.box.right(),separator_top=word.box.bottom(),separator_right=word.box.x,separator_bottom=word.box.y;
            for(int y=word.box.y;y<word.box.bottom();++y)for(int x=word.box.x;x<word.box.right();++x) {
                const auto alpha=visual.bitmap.pixels[static_cast<size_t>(y-b.y)*b.width+x-b.x]>>24;ink+=alpha!=0;
                if(separator && alpha>=16){separator_left=std::min(separator_left,x);separator_top=std::min(separator_top,y);separator_right=std::max(separator_right,x+1);separator_bottom=std::max(separator_bottom,y+1);}
            }
            if(separator && style_mode>=0)
                std::printf("{\"event\":\"offline_separator_raster\",\"curved_enabled\":%s,\"raw_index\":%u,\"approximate\":%s,\"box\":[%d,%d,%d,%d],\"ink\":[%d,%d,%d,%d]}\n",
                    style_mode?"true":"false",word.origin,word.approximate?"true":"false",word.box.x,word.box.y,word.box.width,word.box.height,
                    separator_left,separator_top,std::max(0,separator_right-separator_left),std::max(0,separator_bottom-separator_top));
            if(ink){const auto text=compact(winrt::to_string(word.text));for(size_t i=0;i<expected.size();++i)if(text==expected[i]){
                known[i]=true;evidence.boxes.push_back({i,word.box,true,word.origin});
                if(style_mode>=0) {
                    size_t opaque{},bright{},dark{};std::uint64_t rgb[3]{};
                    int left=word.box.x+word.box.width,top=word.box.y+word.box.height,right=word.box.x,bottom=word.box.y;
                    for(int y=word.box.y;y<word.box.bottom();++y)for(int x=word.box.x;x<word.box.right();++x) {
                        const auto pixel=visual.bitmap.pixels[static_cast<size_t>(y-b.y)*b.width+x-b.x];
                        const auto alpha=pixel>>24;
                        if(alpha>=16){left=std::min(left,x);top=std::min(top,y);right=std::max(right,x+1);bottom=std::max(bottom,y+1);}
                        if(alpha<200)continue;
                        ++opaque;bright+=std::min({pixel&255U,(pixel>>8)&255U,(pixel>>16)&255U})>=180;dark+=std::max({pixel&255U,(pixel>>8)&255U,(pixel>>16)&255U})<=50;
                        for(unsigned c=0;c<3;++c)rgb[c]+=std::min(255U,((pixel>>(16-8*c))&255U)*255U/alpha);
                    }
                    std::printf("{\"event\":\"offline_expected_ink_style\",\"curved_enabled\":%s,\"index\":%zu,\"raw_index\":%u,\"approximate\":%s,\"displaced\":%s,\"source_foreground\":%u,\"has_outline\":%s,\"source_outline\":%u,\"outline_width\":%u,\"opaque_pixels\":%zu,\"bright_pixels\":%zu,\"dark_pixels\":%zu,\"rendered_rgb\":[%.4f,%.4f,%.4f],\"raster_bounds\":[%d,%d,%d,%d]}\n",style_mode?"true":"false",i,word.origin,word.approximate?"true":"false",word.displaced?"true":"false",word.foreground,word.has_outline?"true":"false",word.outline,static_cast<unsigned>(word.outline_width),opaque,bright,dark,
                        opaque?double(rgb[0])/opaque:0.,opaque?double(rgb[1])/opaque:0.,opaque?double(rgb[2])/opaque:0.,left,top,std::max(0,right-left),std::max(0,bottom-top));
                }
            }}
        }
    }
    evidence.complete=true;evidence.surviving_known=static_cast<unsigned>(std::count(known.begin(),known.end(),true));
    evidence.preparation_ms=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-started).count();
    if(fit.reference){
        namespace rf=okuread::rerender_fit;const auto& reference=*fit.reference;
        const auto* ink=ink_plane_needed?&ink_plane:nullptr;
        wchar_t probes[8192]{};
        const auto length=GetEnvironmentVariableW(L"OKUREAD_TEST_FIT_GAPS",probes,8192);
        if (length>=8192) throw std::runtime_error("Too many word gap probes.");
        std::wistringstream gaps(probes);
        for (int x,top,bottom; gaps>>x>>top>>bottom;) {
            if (x<0 || x>=input.width || top<0 || bottom>input.height || top>=bottom)
                throw std::runtime_error("Invalid word gap probe.");
            const auto& letters=ink ? *ink : plane;
            const int source_gap=rf::word_gap(input.width,x,top,bottom,[&](int cx,int cy){
                return reference.ink(static_cast<size_t>(cy)*input.width+cx);
            });
            const int drawn_gap=rf::word_gap(input.width,x,top,bottom,[&](int cx,int cy){
                return letters[static_cast<size_t>(cy)*input.width+cx]>>24;
            });
            std::printf("{\"event\":\"fit_gap\",\"x\":%d,\"top\":%d,\"bottom\":%d,\"source\":%d,\"drawn\":%d}\n",
                        x,top,bottom,source_gap,drawn_gap);
        }
        const auto print=[](const rf::Sums& v){
            std::printf("\"hidden\":%.4f,\"fill\":%.4f,\"fill_paper\":%.4f,\"fill_step\":%.1f,\"fill_step_pixels\":%llu,\"fill_visible\":%llu,\"seam_step\":%.1f,\"seam_edges\":%llu,\"seam_visible\":%llu,",
                v.hidden,v.fill,v.fill_paper,v.fill_step,static_cast<unsigned long long>(v.fill_step_pixels),static_cast<unsigned long long>(v.fill_visible),
                v.seam_step,static_cast<unsigned long long>(v.seam_edges),static_cast<unsigned long long>(v.seam_visible));
            std::printf("\"known\":%llu,\"pixels\":%llu,\"source\":%.4f,\"drawn\":%.4f,\"intersection\":%.4f,\"union\":%.4f,\"uncovered\":%.4f,\"spill\":%.4f,\"source_rgb\":[%.2f,%.2f,%.2f],\"source_pixels\":%llu,\"drawn_rgb\":[%.2f,%.2f,%.2f],\"drawn_pixels\":%llu",
                static_cast<unsigned long long>(v.known),static_cast<unsigned long long>(v.pixels),v.source,v.drawn,v.intersection,v.union_,v.uncovered,v.spill,
                v.source_pixels?v.source_rgb[0]/v.source_pixels:0.,v.source_pixels?v.source_rgb[1]/v.source_pixels:0.,v.source_pixels?v.source_rgb[2]/v.source_pixels:0.,static_cast<unsigned long long>(v.source_pixels),
                v.drawn_pixels?v.drawn_rgb[0]/v.drawn_pixels:0.,v.drawn_pixels?v.drawn_rgb[1]/v.drawn_pixels:0.,v.drawn_pixels?v.drawn_rgb[2]/v.drawn_pixels:0.,static_cast<unsigned long long>(v.drawn_pixels));};
        // One row per drawn word: its box padded by 3 px, known pixels only.
        for(const auto& word:drawn_words){
            const auto sums=rf::rectangle_sums(reference,input.bytes.data(),plane,word.box.x-3,word.box.y-3,word.box.width+6,word.box.height+6,ink);
            const int cx=std::clamp(word.box.x+word.box.width/2,0,input.width-1),cy=std::clamp(word.box.y+word.box.height/2,0,input.height-1);
            const auto centre=static_cast<size_t>(cy)*input.width+cx;
            const bool has_origin=word.origin<result.words.size();
            std::printf("{\"event\":\"fit_word\",\"cover\":%u,\"cover_pixels\":%u,\"measured_cover\":%u,\"flat_paper\":%s,\"has_colors\":%s,",word.cover,word.cover_pixels,word.measured_cover,word.flat_paper?"true":"false",word.has_colors?"true":"false");
            std::printf("\"raw_index\":%u,\"block\":%u,\"drawing\":%u,\"approximate\":%s,\"displaced\":%s,\"has_quad\":%s,\"ink_fitted\":%s,\"fit_reason\":%d,\"box\":[%d,%d,%d,%d],\"region\":%u,",
                word.origin,word.block,word.drawing,word.approximate?"true":"false",word.displaced?"true":"false",word.has_quad?"true":"false",
                has_origin && result.words[word.origin].ink_fitted?"true":"false",has_origin?int(result.words[word.origin].fit_reason):-1,
                word.box.x,word.box.y,word.box.width,word.box.height,reference.known(centre)?reference.region(centre):0U);
            if(has_origin) {
                const auto& measured_word=result.words[word.origin];
                std::printf("\"paper_insets\":%u,\"has_outline\":%s,",measured_word.ink_cover?unsigned(measured_word.ink_cover->paper_insets):0,
                            measured_word.colors.has_outline?"true":"false");
                std::printf("\"seeded_core\":%u,\"letter_bands\":%u,\"weight_tier\":%u,",
                            unsigned(measured_word.seeded_core),measured_word.letters.count,unsigned(measured_word.weight_tier));
                if (measured_word.seeded_core) {
                    std::printf("\"core_rgb\":[%d,%d,%d],\"source_quad\":[",
                                measured_word.colors.foreground[0],measured_word.colors.foreground[1],measured_word.colors.foreground[2]);
                    for(unsigned j=0;j<8;++j) std::printf("%s%.3f",j?",":"",measured_word.quad[j]);
                    std::printf("],\"bands\":[");
                    for(unsigned j=0;j<measured_word.letters.count;++j) {
                        const auto& band=measured_word.letters.values[j];
                        std::printf("%s[%u,%u,%u,%u]",j?",":"",unsigned(band.left),unsigned(band.top),
                                    unsigned(band.right),unsigned(band.bottom));
                    }
                    std::printf("],");
                }
            }
            print(sums);std::printf("}\n");
        }
        const auto image=rf::image_sums(reference,input.bytes.data(),plane,ink);
        for(unsigned region=1;region<256;++region)if(image.regions[region].known){
            std::printf("{\"event\":\"fit_region\",\"region\":%u,",region);print(image.regions[region]);std::printf("}\n");}
        std::printf("{\"event\":\"fit_outside\",\"drawn\":%.4f,\"strong_pixels\":%llu,\"fill\":%.4f,\"cover\":%u,\"drawn_words\":%zu,\"images_saved\":false,\"recognized_text_saved\":false}\n",
            image.drawn_outside,static_cast<unsigned long long>(image.strong_outside),image.fill_outside,static_cast<unsigned>(cover),drawn_words.size());
    }
    if(!fit.pictures.empty() && fit.factory){
        // The supplied file with the overlay composed over it (what a viewer
        // would see), and the overlay alone in straight alpha.
        std::vector<BYTE> composite(input.bytes),alone(plane.size()*4);
        for(size_t i=0;i<plane.size();++i){
            const auto p=plane[i];const auto alpha=p>>24;
            for(unsigned c=0;c<3;++c){
                const auto premultiplied=(p>>(8*c))&255U;
                composite[4*i+c]=static_cast<BYTE>(std::min(255U,premultiplied+(composite[4*i+c]*(255U-alpha)+127U)/255U));
                alone[4*i+c]=static_cast<BYTE>(alpha?std::min(255U,(premultiplied*255U+alpha/2)/alpha):0U);
            }
            composite[4*i+3]=255;alone[4*i+3]=static_cast<BYTE>(alpha);
        }
        write_png(fit.factory,fit.pictures+L"\\composite.png",input.width,input.height,composite.data());
        write_png(fit.factory,fit.pictures+L"\\overlay.png",input.width,input.height,alone.data());
        std::printf("{\"event\":\"fit_pictures\",\"supplied_file_only\":true,\"recognized_text_saved\":false}\n");
    }
    return evidence;
}

template<class Result> void labelled_score(const Result& result) {
    wchar_t file[32768]{};const auto n=GetEnvironmentVariableW(L"OKUREAD_TEST_LABEL_TSV",file,32768);
    if(!n)return;
    if(n>=32768 || !on_isolated_test_desktop())throw std::runtime_error("Private label file required.");
    std::ifstream input{std::filesystem::path(file)};
    if(!input)throw std::runtime_error("Cannot open private label file.");
    struct Label {double x0,y0,x1,y1;std::string text;};std::vector<Label> labels;std::string row;
    while(std::getline(input,row)) {std::istringstream fields(row);Label l;
        if(!(fields>>l.x0>>l.y0>>l.x1>>l.y1) || fields.get()!='\t' || !std::getline(fields,l.text) || l.text.empty() || l.x1<=l.x0 || l.y1<=l.y0)throw std::runtime_error("Invalid private label row.");
        labels.push_back(std::move(l));
    }
    struct Pair {double iou;size_t l,w;};std::vector<Pair> pairs;std::vector<bool> overlaps(result.words.size());
    for(size_t w=0;w<result.words.size();++w){const auto& q=result.words[w].quad;
        double x0=q[0],x1=q[0],y0=q[1],y1=q[1];for(int k=2;k<8;k+=2){x0=std::min(x0,double(q[k]));x1=std::max(x1,double(q[k]));y0=std::min(y0,double(q[k+1]));y1=std::max(y1,double(q[k+1]));}
        for(size_t l=0;l<labels.size();++l){const auto& b=labels[l];const double a=std::max(0.,std::min(x1,b.x1)-std::max(x0,b.x0))*std::max(0.,std::min(y1,b.y1)-std::max(y0,b.y0));
            if(a>0)overlaps[w]=true;const double u=(x1-x0)*(y1-y0)+(b.x1-b.x0)*(b.y1-b.y0)-a;
            if(u>0 && a/u>.35)pairs.push_back({a/u,l,w});}
    }
    std::sort(pairs.begin(),pairs.end(),[](const Pair& a,const Pair& b){if(a.iou!=b.iou)return a.iou>b.iou;if(a.l!=b.l)return a.l<b.l;return a.w<b.w;});
    std::vector<int> assigned(labels.size(),-1);std::vector<bool> used(result.words.size());
    for(const auto& p:pairs)if(assigned[p.l]<0 && !used[p.w]){assigned[p.l]=int(p.w);used[p.w]=true;}
    for(size_t l=0;l<labels.size();++l){const auto a=QString::fromUtf8(labels[l].text).toUcs4();
        const auto b=assigned[l]<0?decltype(a){}:QString::fromUtf8(result.words[assigned[l]].text).toUcs4();
        std::vector<unsigned> d(b.size()+1);std::iota(d.begin(),d.end(),0);
        for(qsizetype i=0;i<a.size();++i){unsigned prev=d[0];d[0]=unsigned(i+1);for(qsizetype j=0;j<b.size();++j){unsigned old=d[j+1];d[j+1]=std::min({d[j+1]+1,d[j]+1,prev+unsigned(a[i]!=b[j])});prev=old;}}
        std::printf("{\"event\":\"label_metric\",\"index\":%zu,\"matched\":%s,\"characters\":%lld,\"errors\":%u,\"prediction_index\":%d}\n",l,a==b?"true":"false",static_cast<long long>(a.size()),d.back(),assigned[l]);
    }
    for(size_t w=0;w<result.words.size();++w) {
        const auto& word=result.words[w];const auto text=QString::fromUtf8(word.text);
        const bool readable=okuread::verified_reading(word.confidence,word.needs_verification) && !high_risk_token(text);
        std::printf("{\"event\":\"prediction_numeric\",\"index\":%zu,\"characters\":%lld,\"confidence\":%.9g,\"overlap\":%s,\"assigned\":%s,\"readable\":%s}\n",w,static_cast<long long>(text.toUcs4().size()),word.confidence,overlaps[w]?"true":"false",used[w]?"true":"false",readable?"true":"false");
    }
    std::printf("{\"event\":\"label_false_words\",\"count\":%zu,\"predictions\":%zu}\n",std::count(overlaps.begin(),overlaps.end(),false),result.words.size());
}

class CompetingLoad final {
    std::atomic_bool stop_{};
    std::atomic<std::uint64_t> batches_{};
    std::thread thread_;
    std::mutex mutex_;
    std::condition_variable started_;
    bool ready_{},failed_{};
public:
    CompetingLoad(gpu::Image image,bool enabled){
        if(!enabled)return;
        // Test-only, file pixels, separate ordinary-priority stream in the
        // same CUDA primary context. No capture, presentation or inference.
        thread_=std::thread([this,image]{
            try{
                select_device(0);Stream stream;DeviceBuffer<float> buffer;
                auto* output=buffer.reserve(3*960*960);
                {std::lock_guard lock(mutex_);ready_=true;}started_.notify_one();
                const gpu::DetectorRegion region{{0,0,std::min(960,image.width),std::min(960,image.height)},1};
                while(!stop_){
                    for(unsigned i=0;i<32;++i)gpu::Normalize(image,region,output,960,960,stream.get());
                    stream.wait();++batches_;
                }
            }catch(...){std::lock_guard lock(mutex_);failed_=true;ready_=true;started_.notify_one();}
        });
        std::unique_lock lock(mutex_);started_.wait(lock,[&]{return ready_;});
        if(failed_){lock.unlock();thread_.join();throw std::runtime_error("Competing file workload could not start.");}
    }
    ~CompetingLoad(){stop_=true;if(thread_.joinable())thread_.join();}
    std::uint64_t batches() const noexcept{return batches_;}
};
int latency_fixture(IWICImagingFactory* factory,int argc,wchar_t** argv,bool high,bool competing) {
    // File pixels only, on a never-switched private desktop. Measure cold
    // model loading separately from repeated reads; never print OCR strings.
    if(!on_isolated_test_desktop() || argc!=8)return 77;
    const auto flag=[](const wchar_t* name){wchar_t value[4]{};return GetEnvironmentVariableW(name,value,4)==1 && value[0]==L'1';};
    WICRect rectangle{};int* values[]{&rectangle.X,&rectangle.Y,&rectangle.Width,&rectangle.Height};
    for(int i=0;i<4;++i){size_t used{};*values[i]=std::stoi(argv[i+3],&used);if(used!=wcslen(argv[i+3]))return 77;}
    size_t used{};const auto repeats=std::stoul(argv[7],&used);if(used!=wcslen(argv[7]) || repeats<1 || repeats>32)return 77;
    const auto total=std::chrono::steady_clock::now();const auto input=load(factory,argv[2],rectangle);
    const auto decode_ms=elapsed_ms(total);const auto models_begin=std::chrono::steady_clock::now();
    PipelineSetupTiming setup;
    select_device(0);const auto device_ms=elapsed_ms(models_begin);
    // Private model reload probe: construct and release the pipeline in this
    // process, as the worker does after its GPU idle release. Index 0 is the
    // cold load. The measured pipeline below is then itself a reload.
    const auto number=[](const wchar_t* name,unsigned long fallback,unsigned long bound){
        wchar_t value[16]{};const auto n=GetEnvironmentVariableW(name,value,16);if(!n || n>=16)return fallback;
        wchar_t* end{};const auto parsed=wcstoul(value,&end,10);return *end?fallback:std::min(parsed,bound);};
    if(const auto reloads=number(L"OKUREAD_TEST_MODEL_RELOADS",0,16)){
        const auto gap=number(L"OKUREAD_TEST_MODEL_RELOAD_GAP_MS",0,60000);
        for(unsigned long index=0;index<=reloads;++index){
            if(index && gap)Sleep(gap);
            PipelineSetupTiming reload;const auto began=std::chrono::steady_clock::now();
            {Pipeline loaded(okuread::installation::data_root(),0,[](const std::string&){},&reload,
                high?StreamPriority::highest:StreamPriority::normal,{},false,false);
             const auto load_ms=elapsed_ms(began);
             // assets_ms is the verification task's own duration; plan_ms is
             // the main thread's plan wait (prefetched) or lookup (serial).
             std::printf("{\"event\":\"latency_model_reload\",\"index\":%lu,\"gap_ms\":%lu,\"load_ms\":%.4f,\"buffers_ms\":%.4f",index,index?gap:0UL,load_ms,reload.buffers_ms);
             for(unsigned engine=0;engine<2;++engine)std::printf(",\"e%u_assets_ms\":%.4f,\"e%u_plan_ms\":%.4f,\"e%u_deserialize_ms\":%.4f,\"e%u_context_ms\":%.4f",
                 engine,reload.engines[engine].assets_ms,engine,reload.engines[engine].plan_ms,engine,reload.engines[engine].deserialize_ms,engine,reload.engines[engine].context_ms);
             std::printf("}\n");}
            std::printf("{\"event\":\"latency_model_reload_release\",\"index\":%lu,\"total_ms\":%.4f}\n",index,elapsed_ms(began));
        }
    }
    Pipeline pipeline(okuread::installation::data_root(),0,[](const std::string&){},&setup,
                      high?StreamPriority::highest:StreamPriority::normal,{},false,flag(L"OKUREAD_TEST_PREPARE_DETECTOR"));
    const auto models_ms=elapsed_ms(models_begin);const auto upload_begin=std::chrono::steady_clock::now();
    FileSurface surface(input,pipeline.stream());pipeline.wait();
    const auto upload_ms=elapsed_ms(upload_begin);
    if(flag(L"OKUREAD_TEST_GRADIENT_GATE")){
        DeviceBuffer<int> cell_buffer,count_buffer;auto* cells=cell_buffer.reserve(2048);auto* count=count_buffer.reserve(1);
        for(const int contrast:{4,8,16,32})for(const int density:{1,4,16,64}){
            const auto gate_begin=std::chrono::steady_clock::now();
            gpu::TextGate(surface.view(),contrast,density,count,cells,2048,pipeline.stream());
            int found{};check(cudaMemcpyAsync(&found,count,sizeof(int),cudaMemcpyDeviceToHost,pipeline.stream()),"gate_count");pipeline.wait();
            std::vector<int> worklist(found<=2048?found:0);
            if(!worklist.empty()){check(cudaMemcpyAsync(worklist.data(),cells,worklist.size()*sizeof(int),cudaMemcpyDeviceToHost,pipeline.stream()),"gate_worklist");pipeline.wait();}
            std::sort(worklist.begin(),worklist.end());
            std::printf("{\"event\":\"gradient_gate\",\"contrast\":%d,\"density\":%d,\"count\":%d,\"overflow\":%s,\"metadata_bytes\":%zu,\"ms\":%.6f,\"cells\":[",contrast,density,found,found>2048?"true":"false",sizeof(int)+worklist.size()*sizeof(int),elapsed_ms(gate_begin));
            for(size_t k=0;k<worklist.size();++k)std::printf("%s%d",k?",":"",worklist[k]);std::printf("]}\n");
        }
    }

    std::printf("{\"event\":\"latency_setup\",\"decode_ms\":%.4f,\"models_ms\":%.4f,\"file_upload_ms\":%.4f,\"capture_used\":false}\n",decode_ms,models_ms,upload_ms);
    std::printf("{\"event\":\"latency_runtime_setup\",\"device_init_ms\":%.4f,\"runtime_verification_ms\":%.4f,\"runtime_loading_ms\":%.4f}\n",
        device_ms,setup.engines[0].runtime_verification_ms,setup.engines[0].runtime_loading_ms);
    int least{},greatest{},priority{};
    check(cudaDeviceGetStreamPriorityRange(&least,&greatest),"profile_priority_range");
    check(cudaStreamGetPriority(pipeline.stream(),&priority),"profile_stream_priority");
    std::printf("{\"event\":\"latency_gpu_policy\",\"stream_priority\":%d,\"least_priority\":%d,\"greatest_priority\":%d,\"detector_bf16\":%s,\"recognizer_bf16\":%s,\"dictionary_ms\":%.4f,\"buffers_ms\":%.4f}\n",
        priority,least,greatest,pipeline.detector_bf16()?"true":"false",pipeline.recognizer_bf16()?"true":"false",setup.dictionary_ms,setup.buffers_ms);
    for(unsigned i=0;i<setup.engines.size();++i){const auto& engine=setup.engines[i];
        std::printf("{\"event\":\"latency_model_setup\",\"engine\":%u,\"assets_ms\":%.4f,\"plan_ms\":%.4f,\"deserialize_ms\":%.4f,\"context_ms\":%.4f,\"digest_ms\":%.4f,\"model_bytes\":%zu,\"plan_bytes\":%zu}\n",
            i,engine.assets_ms,engine.plan_ms,engine.deserialize_ms,engine.context_ms,engine.digest_ms,engine.model_bytes,engine.plan_bytes);
    }
    CompetingLoad background(surface.view(),competing);
    const auto competing_begin=std::chrono::steady_clock::now();
    const unsigned monitors_per_request=[&] {
        wchar_t text[4]{};
        if(GetEnvironmentVariableW(L"OKUREAD_TEST_MONITORS_PER_REQUEST",text,4)==1 && text[0]>=L'2' && text[0]<=L'4')return static_cast<unsigned>(text[0]-L'0');
        return 1U;
    }();
    for(unsigned iteration=0;iteration<repeats;++iteration){
        if(iteration==1)SetEnvironmentVariableW(L"OKUREAD_TEST_PROBABILITY_GATE_EVIDENCE",L"0");
        const auto begin=std::chrono::steady_clock::now();PipelineTiming timing;const auto waits=pipeline.test_wait_count();
        if(flag(L"OKUREAD_TEST_REQUEST_WARMUP")){pipeline.test_request_warmup();pipeline.wait();}
        std::printf("{\"event\":\"latency_request_warmup\",\"iteration\":%u,\"gpu_ms\":%.4f}\n",iteration,pipeline.test_request_warmup_ms());
        const auto audit=[&](const gpu::Quad& q,bool merged,bool edge){
            if(iteration || !merged || !flag(L"OKUREAD_TEST_DETECTION_AUDIT"))return;
            std::printf("{\"event\":\"detector_quad\",\"edge\":%s,\"score\":%.9g,\"quad\":[%.9g,%.9g,%.9g,%.9g,%.9g,%.9g,%.9g,%.9g]}\n",edge?"true":"false",q.score,q.xy[0],q.xy[1],q.xy[2],q.xy[3],q.xy[4],q.xy[5],q.xy[6],q.xy[7]);
        };
        auto result=pipeline.analyze(surface.view(),{},2,[]{return false;},[](const std::string&){},true,{},audit,flag(L"OKUREAD_TEST_ENQUEUE_AHEAD")?nullptr:&timing);
        // OKUREAD_TEST_MONITORS_PER_REQUEST=2..4: one request analyses the image once per
        // simulated monitor on this device, as the worker does for several monitors.
        // Each extra analysis is timed; the first one's result is reported below.
        for(unsigned monitor=1;monitor<monitors_per_request;++monitor) {
            const auto extra_begin=std::chrono::steady_clock::now();
            const auto extra=pipeline.analyze(surface.view(),{},2,[]{return false;},[](const std::string&){},true,{},{},nullptr);
            std::printf("{\"event\":\"latency_extra_monitor\",\"iteration\":%u,\"monitor\":%u,\"ocr_ms\":%.4f,\"wall_ms\":%.4f,\"words\":%zu}\n",
                iteration,monitor,extra.elapsed_ms,elapsed_ms(extra_begin),extra.words.size());
        }
        pipeline.create_spare_contexts();
        std::printf("{\"event\":\"latency_context_memory\",\"bytes\":%zu,\"replay_reserved_bytes\":%zu}\n",result.context_tensor_bytes,pipeline.replay_reservation_bytes());
        std::printf("{\"event\":\"latency_waits\",\"iteration\":%u,\"waits\":%llu}\n",iteration,static_cast<unsigned long long>(pipeline.test_wait_count()-waits));
        const auto accepted_source=native_source(input,result);
        std::vector<bool> accepted(result.words.size());std::vector<unsigned> accepted_indices;
        for(const auto& line:accepted_source.batch.lines)for(const auto& word:line.words)if(word.origin<accepted.size())accepted[word.origin]=true;
        for(size_t i=0;i<accepted.size();++i)if(accepted[i])accepted_indices.push_back(static_cast<unsigned>(i));
        if(accepted_indices.size()!=accepted_source.coverage.displayed_words)throw std::runtime_error("Private accepted-word index mapping is incomplete.");
        // The reading document can retain words omitted by native visual
        // export. Protect the superset of every raw OCR word in the private
        // feasibility gate; visual export must never define reading coverage.
        std::vector<unsigned> coarse_indices(result.words.size());
        for(size_t i=0;i<coarse_indices.size();++i)coarse_indices[i]=static_cast<unsigned>(i);
        if(iteration==0)pipeline.test_coarse_evidence(surface.view(),result,coarse_indices);
        const auto rendered=flag(L"OKUREAD_TEST_QUALITY_ONLY")?RenderEvidence{}:render_fixture(input,result,{});const auto all_ms=elapsed_ms(begin);
        ipc::Writer identity;
        size_t audit_index{};const auto audit_key=word_comparison_key();
        for(const auto& word:result.words){const auto word_begin=identity.bytes.size();identity.text(word.text);for(const auto xy:word.quad)identity.value(xy);
            for(const auto xy:word.search_quad)identity.value(xy);identity.value(word.curve_error);identity.value(word.independently_qualified_rectangle);
            identity.value(word.confidence);identity.value(word.line);identity.value(word.geometry_valid);identity.value(word.ink_fitted);
            identity.value(word.needs_verification);identity.value(word.from_curve);identity.value(word.reading_fallback);
            identity.value(word.colors.valid);for(unsigned c=0;c<3;++c){identity.value(word.colors.foreground[c]);identity.value(word.colors.background[c]);}
            if(flag(L"OKUREAD_TEST_WORD_AUDIT")) {
                if(audit_key.empty())throw std::runtime_error("Word audit requires an ephemeral private comparison key.");
                ipc::Writer keyed_word;keyed_word.text(audit_key);keyed_word.bytes.insert(keyed_word.bytes.end(),identity.bytes.begin()+static_cast<std::ptrdiff_t>(word_begin),identity.bytes.end());
                ipc::Writer keyed_text;keyed_text.text(audit_key);keyed_text.text(word.text);
                ipc::Writer keyed_normal;keyed_normal.text(audit_key);keyed_normal.text(compact(word.text));
                const auto word_sha=okuread::hex_digest(okuread::sha256(keyed_word.bytes));
                const auto text_sha=okuread::hex_digest(okuread::sha256(keyed_text.bytes));
                const auto normal_sha=okuread::hex_digest(okuread::sha256(keyed_normal.bytes));
                std::printf("{\"event\":\"latency_word_audit\",\"index\":%zu,\"accepted\":%s,\"word_sha256\":\"%s\",\"text_sha256\":\"%s\",\"normal_sha256\":\"%s\",\"quad\":[",audit_index,accepted[audit_index]?"true":"false",word_sha.c_str(),text_sha.c_str(),normal_sha.c_str());
                for(unsigned k=0;k<8;++k)std::printf("%s%.9g",k?",":"",word.quad[k]);
                std::printf("],\"attributes\":{\"confidence\":%.9g,\"line\":%u,\"curve_error\":%.9g,\"rectangle\":%s,\"geometry_valid\":%s,\"ink_fitted\":%s,\"needs_verification\":%s,\"from_curve\":%s,\"reading_fallback\":%s,\"color_valid\":%d,\"colors\":[",
                    word.confidence,word.line,word.curve_error,word.independently_qualified_rectangle?"true":"false",word.geometry_valid?"true":"false",word.ink_fitted?"true":"false",word.needs_verification?"true":"false",word.from_curve?"true":"false",word.reading_fallback?"true":"false",word.colors.valid);
                for(unsigned k=0;k<3;++k)std::printf("%s%d,%d",k?",":"",word.colors.foreground[k],word.colors.background[k]);
                std::printf("],\"search_quad\":[");for(unsigned k=0;k<8;++k)std::printf("%s%.9g",k?",":"",word.search_quad[k]);
                std::printf("]}}\n");++audit_index;
            }
        }
        if(iteration==0)labelled_score(result);
        const auto digest=okuread::hex_digest(okuread::sha256(identity.bytes));
        const auto token_digest=okuread::hex_digest(pipeline.test_token_identity());
        std::printf("{\"event\":\"latency_token_identity\",\"iteration\":%u,\"sha256\":\"%s\"}\n",iteration,token_digest.c_str());
        std::printf("{\"event\":\"latency_components\",\"iteration\":%u,\"stages_ms\":[",iteration);
        for(unsigned k=0;k<9;++k)std::printf("%s%.5f",k?",":"",timing.component_stages_ms[k]);std::printf("]}\n");
        std::printf("{\"event\":\"latency_gpu\",\"iteration\":%u,\"detector_enqueue_ms\":%.4f,\"recognizer_enqueue_ms\":%.4f,\"detector_gpu_ms\":%.4f,\"components_gpu_ms\":%.4f}\n",
            iteration,timing.detector_enqueue_ms,timing.recognizer_enqueue_ms,timing.detector_gpu_ms,timing.components_gpu_ms);
        std::printf("{\"event\":\"latency_iteration\",\"iteration\":%u,\"total_ms\":%.4f,\"ocr_ms\":%.4f,\"detection_ms\":%.4f,\"primary_ms\":%.4f,\"fallback_ms\":%.4f,\"ink_ms\":%.4f,\"post_ms\":%.4f,\"render_ms\":%.4f,\"detector_calls\":%u,\"recognizer_calls\":%u,\"words\":%zu,\"drawn_words\":%u,\"alpha_pixels\":%zu,\"content_sha256\":\"%s\",\"complete\":%s,\"capture_used\":false,\"images_saved\":false,\"recognized_text_saved\":false}\n",
            iteration,all_ms,result.elapsed_ms,timing.detection_ms,timing.primary_ms,timing.fallback_ms,timing.ink_ms,timing.post_ms,rendered.preparation_ms,
            result.detector_calls,result.recognizer_calls,result.words.size(),rendered.planned,rendered.alpha_pixels,digest.c_str(),result.complete && rendered.complete?"true":"false");
        std::fflush(stdout);
    }
    std::printf("{\"event\":\"latency_competing_work\",\"enabled\":%s,\"completed_batches\":%llu,\"kernels_per_batch\":32,\"tensor_bytes\":%u,\"elapsed_ms\":%.4f,\"same_cuda_context\":true,\"physical_input_verified\":false}\n",
        competing?"true":"false",static_cast<unsigned long long>(background.batches()),3*960*960*4,elapsed_ms(competing_begin));
    return 0;
}
}
int wmain(int argc,wchar_t** argv) {
    const auto mode=argc>1?std::wstring_view(argv[1]):std::wstring_view{};
    const bool high=mode==L"--latency-high-file" || mode==L"--latency-loaded-high-file";
    const bool competing=mode==L"--latency-loaded-file" || mode==L"--latency-loaded-high-file";
    const bool latency=mode==L"--latency-file" || high || competing;
    const bool private_render=latency || (argc>1 && std::wstring_view(argv[1])==L"--private-render");
    if(private_render && !on_isolated_test_desktop())return 77;
    unsigned stage{};
    try {
        winrt::init_apartment(private_render?winrt::apartment_type::single_threaded:winrt::apartment_type::multi_threaded);
        const auto factory=winrt::create_instance<IWICImagingFactory>(CLSID_WICImagingFactory);
        if(latency)return latency_fixture(factory.get(),argc,argv,high,competing);
        if(argc==2 && std::wstring_view(argv[1])==L"--self-test") {
            const bool okay=self_test(factory.get());std::printf("{\"event\":\"file_image_decode_contract\",\"passed\":%s,\"negative_cases\":4,\"windows_created\":false,\"capture_used\":false}\n",okay?"true":"false");return okay?0:1;
        }
        if(argc<7 || argc>71 || (!private_render && std::wstring_view(argv[1])!=L"--image"))return 77;
        stage=1;WICRect rectangle{};int* values[]{&rectangle.X,&rectangle.Y,&rectangle.Width,&rectangle.Height};
        for(int i=0;i<4;++i) { size_t used{};*values[i]=std::stoi(argv[i+3],&used);if(used!=wcslen(argv[i+3]))return 77; }
        std::vector<std::string> expected;for(int i=7;i<argc;++i) { if(wcslen(argv[i])>128)return 77;expected.push_back(compact(winrt::to_string(std::wstring_view(argv[i]))));if(expected.back().empty())return 77; }
        const auto input=fixture_augment(fixture_scale(load(factory.get(),argv[2],rectangle)));
        const auto comparison_key=word_comparison_key();
        const auto reference=private_render?fit_reference(factory.get(),input):std::nullopt;
        const auto pictures=private_render?fit_picture_directory():std::wstring{};
        stage=2;select_device(0);Pipeline pipeline(okuread::installation::data_root(),0,[](const std::string&){});FileSurface surface(input,pipeline.stream());
        for(const bool curved:{true,false}) {
            unsigned raw_primary{},raw_fallback{},raw_primary_matches{},raw_fallback_matches{},raw_detections{},collected_detections{};
            stage=3;const auto result=pipeline.analyze(surface.view(),{},2,[]{return false;},[](const std::string&){},curved,
                [&](const Word& word,const gpu::Quad& crop,bool fallback) {
                    ++(fallback?raw_fallback:raw_primary);
                    const auto text=compact(word.text);
                    for(const auto& wanted:expected)if(text==wanted)++(fallback?raw_fallback_matches:raw_primary_matches);
                    if(raw_primary+raw_fallback<=512) {
                        std::printf("{\"event\":\"offline_recognition_geometry\",\"curved_enabled\":%s,\"fallback\":%s,\"characters\":%zu,\"confidence\":%.6f,\"verification\":%s,\"policy_refused\":%s,\"valid_width\":%d,\"crop\":[",
                            curved?"true":"false",fallback?"true":"false",word.text.size(),word.confidence,word.needs_verification?"true":"false",high_risk_token(QString::fromUtf8(word.text))?"true":"false",crop.validWidth);
                        for(unsigned i=0;i<8;++i)std::printf("%s%.5f",i?",":"",crop.xy[i]);
                        std::printf("],\"word\":[");for(unsigned i=0;i<8;++i)std::printf("%s%.5f",i?",":"",word.quad[i]);
                        std::printf("]}\n");
                    }
                },[&](const gpu::Quad& quad,bool collected,bool edge){
                    auto& count=collected?collected_detections:raw_detections;
                    if(count++<256){
                        std::printf("{\"event\":\"offline_detection_geometry\",\"curved_enabled\":%s,\"collected\":%s,\"edge\":%s,\"score\":%.6f,\"quad\":[",
                            curved?"true":"false",collected?"true":"false",edge?"true":"false",quad.score);
                        for(unsigned i=0;i<8;++i)std::printf("%s%.5f",i?",":"",quad.xy[i]);std::printf("]}\n");
                    }
                },nullptr,[&](const Word& word,const gpu::OrientedFit& fit){
                    const auto value=compact(word.text);
                    for(size_t index=0;index<expected.size();++index)if(value==expected[index]) {
                        std::printf("{\"event\":\"offline_expected_ink_fit\",\"curved_enabled\":%s,\"index\":%zu,\"reason\":%d,\"fitted\":%d,\"propagation_complete\":%d,\"propagation_passes\":%d,\"geometry_valid\":%s,\"from_curve\":%s,\"fallback\":%s,\"confidence\":%.7f,\"foreground\":[%d,%d,%d],\"background\":[%d,%d,%d],\"fit\":[%.7f,%.7f,%.7f,%.7f],\"search\":[",
                            curved?"true":"false",index,static_cast<int>(fit.reason),fit.fitted,fit.propagationComplete,fit.propagationPasses,word.geometry_valid?"true":"false",word.from_curve?"true":"false",word.reading_fallback?"true":"false",word.confidence,
                            word.colors.foreground[0],word.colors.foreground[1],word.colors.foreground[2],word.colors.background[0],word.colors.background[1],word.colors.background[2],fit.u0,fit.u1,fit.v0,fit.v1);
                        for(unsigned k=0;k<8;++k)std::printf("%s%.7f",k?",":"",word.search_quad[k]);
                        std::printf("],\"word\":[");for(unsigned k=0;k<8;++k)std::printf("%s%.7f",k?",":"",word.quad[k]);std::printf("]}\n");
                    }
                });
            report_word_set(input,result,curved,comparison_key);
            ipc::Writer reading_identity;
            for(const auto& word:result.words){reading_identity.text(word.text);reading_identity.value(word.confidence);reading_identity.value(word.line);reading_identity.value(word.needs_verification);}
            const auto reading_digest=okuread::hex_digest(okuread::sha256(reading_identity.bytes));
            std::printf("{\"event\":\"offline_reading_digest\",\"curved_enabled\":%s,\"words\":%zu,\"sha256\":\"%s\",\"recognized_text_saved\":false}\n",curved?"true":"false",result.words.size(),reading_digest.c_str());
            std::printf("{\"event\":\"offline_recognition_stages\",\"curved_enabled\":%s,\"primary_words\":%u,\"fallback_words\":%u,\"primary_matches\":%u,\"fallback_matches\":%u,\"images_saved\":false,\"recognized_text_saved\":false}\n",
                curved?"true":"false",raw_primary,raw_fallback,raw_primary_matches,raw_fallback_matches);
            std::vector<bool> found(expected.size()),readable_found(expected.size()),placed(expected.size());unsigned confident{},eligible{};
            unsigned final_geometry_count{};
            for(const auto& word:result.words) {
                if(final_geometry_count++<512){
                    std::printf("{\"event\":\"offline_final_geometry\",\"curved_enabled\":%s,\"fallback\":%s,\"ink_fitted\":%s,\"geometry_valid\":%s,\"colors_valid\":%d,\"word\":[",curved?"true":"false",word.reading_fallback?"true":"false",word.ink_fitted?"true":"false",word.geometry_valid?"true":"false",word.colors.valid);
                    for(unsigned i=0;i<8;++i)std::printf("%s%.5f",i?",":"",word.quad[i]);std::printf("]}\n");
                }
                const bool readable=okuread::verified_reading(word.confidence,word.needs_verification) && !high_risk_token(QString::fromUtf8(word.text));const bool draw=readable && word.geometry_valid && word.ink_fitted;confident+=readable;eligible+=draw;
                const auto value=compact(word.text);for(size_t i=0;i<expected.size();++i)if(value==expected[i]) {
                    found[i]=true;readable_found[i]=readable_found[i] || readable;placed[i]=placed[i] || draw;
                    std::printf("{\"event\":\"offline_expected_instance\",\"curved_enabled\":%s,\"index\":%zu,\"raw_index\":%u,\"readable\":%s,\"precise_fit\":%s}\n",curved?"true":"false",i,final_geometry_count-1,readable?"true":"false",draw?"true":"false");
                }
            }
            report_cover_oracle(input,result,curved);
            const auto native=native_reading(input,result,expected);
            if(private_render)report_reading_groups(input,result,expected,curved);
            wchar_t overlap_trace[4]{};
            if(private_render && GetEnvironmentVariableW(L"OKUREAD_TEST_OVERLAP_TRACE",overlap_trace,4)==1 && overlap_trace[0]==L'1')
                report_source_collisions(input,result,expected,curved);
            for(size_t index=0;index<expected.size();++index) {
                okuread::reading_fixture::SourceCoverage target;
                const auto ignored=native_source(input,result,&target,QString::fromStdString(expected[index]));(void)ignored;
                std::printf("{\"event\":\"offline_expected_export\",\"curved_enabled\":%s,\"index\":%zu,\"recognized\":%u,\"displayed\":%u,\"uncertain\":%u,\"unsupported\":%u,\"invalid_box\":%u,\"overlap\":%u,\"budget\":%u,\"reading_only\":%u,\"reading_only_ink\":%u}\n",
                    curved?"true":"false",index,target.recognized_words,target.displayed_words,target.uncertain_words,target.unsupported_token_words,target.invalid_box_words,target.overlap_words,target.budget_words,target.reading_only_words,target.reading_only_ink_words);
            }
            report_boxes("offline_native_expected_box",curved,native.boxes);
            const auto& coverage=native.coverage;
            std::printf("{\"event\":\"offline_native_coverage\",\"curved_enabled\":%s,\"recognized_words\":%u,\"displayed_words\":%u,\"uncertain_words\":%u,\"geometry_words\":%u,\"ink_words\":%u,\"curved_words\":%u,\"rotated_words\":%u,\"unsupported_token_words\":%u,\"invalid_box_words\":%u,\"overlap_words\":%u,\"budget_words\":%u,\"reading_only_words\":%u}\n",
                curved?"true":"false",coverage.recognized_words,coverage.displayed_words,coverage.uncertain_words,coverage.geometry_words,coverage.ink_words,
                coverage.curved_words,coverage.rotated_words,coverage.unsupported_token_words,coverage.invalid_box_words,coverage.overlap_words,coverage.budget_words,coverage.reading_only_words);
            for(size_t i=0;i<expected.size();++i)
                std::printf("{\"event\":\"offline_expected_token\",\"curved_enabled\":%s,\"index\":%zu,\"recognized\":%s,\"readable\":%s,\"drawable\":%s,\"positioned\":%s}\n",
                    curved?"true":"false",i,found[i]?"true":"false",readable_found[i]?"true":"false",placed[i]?"true":"false",native.present[i]?"true":"false");
            const auto fallback_drawable=std::count_if(result.words.begin(),result.words.end(),[](const auto& word) {
                return word.reading_fallback && word.geometry_valid;
            });
            const bool guarded=std::all_of(result.words.begin(),result.words.end(),[](const auto& word){
                return !word.reading_fallback || !word.geometry_valid || (word.ink_fitted && !word.from_curve && okuread::verified_reading(word.confidence,word.needs_verification) && word.colors.valid==1);
            });
            if(!guarded)throw std::runtime_error("An unfitted fallback acquired drawing authority.");
            std::printf("{\"event\":\"offline_fallback_drawing_guard\",\"curved_enabled\":%s,\"fallback_words\":%zu,\"drawable_fallback_words\":%zu,\"passed\":true}\n",
                curved?"true":"false",static_cast<size_t>(std::count_if(result.words.begin(),result.words.end(),[](const auto& word) { return word.reading_fallback; })),static_cast<size_t>(fallback_drawable));
            std::printf("{\"event\":\"offline_native_reading\",\"curved_enabled\":%s,\"flat_fallback_regions\":%u,\"flat_fallback_crops\":%u,\"readable_matched_tokens\":%zu,\"native_readable_words\":%u,\"native_readable_matched_tokens\":%u,\"native_invalid_box_words\":%u,\"images_saved\":false,\"recognized_text_saved\":false}\n",
                curved?"true":"false",result.flat_fallback_regions,result.flat_fallback_crops,
                static_cast<size_t>(std::count(readable_found.begin(),readable_found.end(),true)),native.words,native.matched,native.invalid_boxes);
            std::printf("{\"event\":\"offline_file_ocr\",\"curved_enabled\":%s,\"width\":%d,\"height\":%d,\"words\":%zu,\"readable_words\":%u,\"eligible_replacement_words\":%u,\"curved_words\":%u,\"geometry_refusals\":%u,\"ink_fitted\":%u,\"elapsed_ms\":%.4f,\"detector_calls\":%u,\"recognizer_calls\":%u,\"expected_tokens\":%zu,\"matched_tokens\":%zu,\"placed_tokens\":%zu,\"ink_fit_reasons\":[%u,%u,%u,%u,%u,%u,%u],\"row_colour_votes\":%u,\"complete\":%s,\"capture_used\":false,\"windows_created\":%s,\"images_saved\":false,\"recognized_text_saved\":false}\n",
                curved?"true":"false",input.width,input.height,result.words.size(),confident,eligible,result.curved_words,result.geometry_refusals,result.ink_fitted,result.elapsed_ms,result.detector_calls,result.recognizer_calls,expected.size(),static_cast<size_t>(std::count(found.begin(),found.end(),true)),static_cast<size_t>(std::count(placed.begin(),placed.end(),true)),result.ink_fit_reasons[0],result.ink_fit_reasons[1],result.ink_fit_reasons[2],result.ink_fit_reasons[3],result.ink_fit_reasons[4],result.ink_fit_reasons[5],result.ink_fit_reasons[6],result.row_colour_votes,result.complete?"true":"false",private_render?"true":"false");
            std::fflush(stdout);
            if(private_render) {
                const FitOptions fit{curved && reference?&*reference:nullptr,factory.get(),curved?pictures:std::wstring{}};
                const auto rendered=render_fixture(input,result,expected,curved?1:0,fit);
                report_boxes("offline_drawn_expected_box",curved,rendered.boxes);
                std::printf("{\"event\":\"offline_file_render\",\"curved_enabled\":%s,\"complete\":%s,\"planned_words\":%u,\"surviving_known_tokens\":%u,\"alpha_pixels\":%zu,\"preparation_ms\":%.4f,\"native_drawing\":true,\"images_saved\":false,\"recognized_text_saved\":false,\"capture_used\":false}\n",curved?"true":"false",rendered.complete?"true":"false",rendered.planned,rendered.surviving_known,rendered.alpha_pixels,rendered.preparation_ms);std::fflush(stdout);
            }
        }
        return 0;
    }catch(const std::exception& error) {
        const auto message=std::string_view(error.what());
        const auto digest=okuread::hex_digest(okuread::sha256(std::as_bytes(std::span(message.data(),message.size()))));
        std::printf("{\"event\":\"offline_exception_identity\",\"sha256\":\"%s\"}\n",digest.c_str());
        std::printf("{\"event\":\"offline_file_ocr_failure\",\"stage\":%u,\"images_saved\":false,\"recognized_text_saved\":false}\n",stage);return 1;
    }catch(...) { std::printf("{\"event\":\"offline_file_ocr_failure\",\"stage\":%u,\"images_saved\":false,\"recognized_text_saved\":false}\n",stage);return 1; }
}
