#include "pipeline.hpp"
#include "isolated_desktop.hpp"
#include "renderer.hpp"
#include <QGuiApplication>
#include <QImage>
#include <QPainter>
#include <QFont>
#include <QFontDatabase>
#include <QRawFont>
#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <iostream>
#include <string_view>
#define ORT_API_MANUAL_INIT
#include <onnxruntime_cxx_api.h>

namespace {
using namespace okuread::prototype;
QString fixture_font;
std::string compact(std::string value) {
    value.erase(std::remove_if(value.begin(),value.end(),[](unsigned char c) { return !std::isalnum(c); }),value.end());
    std::transform(value.begin(),value.end(),value.begin(),[](unsigned char c) { return static_cast<char>(std::tolower(c)); });return value;
}
std::string text(const OcrResult& result) { std::string value;for(const auto& word:result.words){value+=word.text;value+=' ';}return value; }
void require(bool value,const char* message) { if(!value)throw std::runtime_error(message); }
class GeneratedImage {
public:
    GeneratedImage(const QImage& image,cudaStream_t stream):width_(image.width()),height_(image.height()),stream_(stream) {
        const cudaChannelFormatDesc format{8,8,8,8,cudaChannelFormatKindUnsigned};
        check(cudaMallocArray(&array_,&format,static_cast<size_t>(width_),static_cast<size_t>(height_),cudaArraySurfaceLoadStore),"generated_text_array");
        check(cudaMemcpy2DToArrayAsync(array_,0,0,image.constBits(),static_cast<size_t>(image.bytesPerLine()),
            static_cast<size_t>(width_)*4,static_cast<size_t>(height_),cudaMemcpyHostToDevice,stream_),"upload_generated_text_only");
        cudaResourceDesc desc{};desc.resType=cudaResourceTypeArray;desc.res.array.array=array_;
        check(cudaCreateSurfaceObject(&surface_,&desc),"generated_text_surface");
    }
    ~GeneratedImage() { check(cudaStreamSynchronize(stream_),"generated_fixture_completion");check(cudaDestroySurfaceObject(surface_),"generated_surface_release");check(cudaFreeArray(array_),"generated_array_release"); }
    GeneratedImage(const GeneratedImage&)=delete;GeneratedImage& operator=(const GeneratedImage&)=delete;
    gpu::Image view() const { return {surface_,width_,height_,0,80,nullptr,0}; }
private:cudaArray_t array_{};cudaSurfaceObject_t surface_{};int width_{},height_{};cudaStream_t stream_{};
};
QImage fixture(int width,int height,int size,const std::vector<QString>& lines) {
    QImage image(width,height,QImage::Format_ARGB32);image.fill(Qt::white);QPainter paint(&image);
    paint.setRenderHint(QPainter::TextAntialiasing);paint.setPen(Qt::black);
    QFont font(fixture_font);font.setPixelSize(size);paint.setFont(font);
    for(size_t i=0;i<lines.size();++i)paint.drawText(18,static_cast<int>(i+1)*(size+24),lines[i]);return image;
}
OcrResult analyze(Pipeline& pipeline,const QImage& image,std::span<const gpu::Region> masks={},unsigned scale=2,const Cancel& cancelled=[]{return false;},const Progress& progress=[](const std::string&){}) {
    GeneratedImage input(image,pipeline.stream());return pipeline.analyze(input.view(),masks,scale,cancelled,progress);
}
void report(std::string_view name,const OcrResult& result) {
    std::cout << "{\"event\":\"prototype_generated_ocr\",\"fixture\":\"" << name << "\",\"words\":" << result.words.size()
        << ",\"detector_calls\":" << result.detector_calls << ",\"recognizer_calls\":" << result.recognizer_calls
        << ",\"elapsed_ms\":" << result.elapsed_ms << ",\"context_tensor_bytes\":" << result.context_tensor_bytes
        << ",\"detector_peak\":" << result.detector_maximum << ",\"detector_above_threshold\":" << result.detector_threshold_pixels
        << ",\"curved_words\":" << result.curved_words << ",\"geometry_refusals\":" << result.geometry_refusals << ",\"source_ink_fitted\":" << result.ink_fitted
        << ",\"ink_gpu_fitted\":" << result.ink_gpu_fitted << ",\"ink_refusal_reasons\":[" << result.ink_fit_reasons[0] << ',' << result.ink_fit_reasons[1] << ',' << result.ink_fit_reasons[2] << ',' << result.ink_fit_reasons[3] << ',' << result.ink_fit_reasons[4] << ',' << result.ink_fit_reasons[5] << ',' << result.ink_fit_reasons[6] << ']'
        << ",\"complete\":" << (result.complete?"true":"false") << ",\"input\":\"generated_only\"}\n" << std::flush;
}
SnapshotPage metadata_page(QSize size,const OcrResult& result) {
    SnapshotPage page;page.desktop={0,0,size.width(),size.height()};
    for(const auto& word:result.words) {
        SnapshotWord copy;copy.text=QString::fromUtf8(word.text);copy.quad=word.quad;copy.confidence=word.confidence;copy.verification=word.needs_verification;
        copy.from_curve=word.from_curve;copy.curve_error=word.curve_error;copy.geometry_valid=word.geometry_valid;copy.ink_fitted=word.ink_fitted;copy.line=word.line;
        copy.has_colors=word.colors.valid!=0;copy.colors={QColor(word.colors.foreground[0],word.colors.foreground[1],word.colors.foreground[2]),QColor(word.colors.background[0],word.colors.background[1],word.colors.background[2])};page.words.push_back(std::move(copy));
    }
    return page;
}
void render_generated(const QString& name,const QImage& input,const OcrResult& result,unsigned expected) {
    const auto page=metadata_page(input.size(),result);
    const auto plan=build_render_plan(page,QGuiApplication::palette());require(plan.complete,"The generated renderer exceeded its response budget.");
    const auto drawn=std::count_if(plan.glyphs.begin(),plan.glyphs.end(),[](const Glyph& glyph) { return glyph.drawable; });
    require(drawn>=expected,"The generated renderer omitted qualified source words.");
    auto output=input.copy();{QPainter paint(&output);plan.paint(paint);}
    for(const auto& word:page.words)if(!word.can_draw()) {
        const auto protected_area=word.bounds().toAlignedRect().intersected(input.rect());
        for(int y=protected_area.top()+1;y<protected_area.bottom();++y)for(int x=protected_area.left()+1;x<protected_area.right();++x)
            require(output.pixel(x,y)==input.pixel(x,y),"A background plate erased rejected source ink.");
    }
    require(input.save(QStringLiteral("generated-%1-input.png").arg(name)) && output.save(QStringLiteral("generated-%1-output.png").arg(name)),"Could not retain generated renderer evidence.");
}
void input_diagnostic(const QImage& generated) {
    // Diagnostic tensors contain only this generated fixture. This executable
    // never captures a desktop and is not linked into the runtime worker.
    Stream stream;Engine detector(L"Z:\\Projects\\OkuRead\\local-work-data",true,0,stream.get(),false,[]{return false;},[](const std::string&){});
    GeneratedImage image(generated,stream.get());const int w=((generated.width()+31)/32)*32,h=((generated.height()+31)/32)*32;
    const std::array<std::int64_t,4> shape{1,3,h,w};const auto binding=detector.bind(shape);
    gpu::Normalize(image.view(),{{0,0,generated.width(),generated.height()},1},binding.input,w,h,stream.get());
    std::vector<float> actual(static_cast<size_t>(3*w*h)),reference(actual.size());
    check(cudaMemcpyAsync(actual.data(),binding.input,actual.size()*sizeof(float),cudaMemcpyDeviceToHost,stream.get()),"generated_input_diagnostic");stream.wait();
    double worst=0;const float means[3]{.485F,.456F,.406F},dev[3]{.229F,.224F,.225F};
    for(int y=0;y<h;++y)for(int x=0;x<w;++x)for(int c=0;c<3;++c) {
        float code=255;
        if(x<generated.width() && y<generated.height()) {
            const auto pixel=generated.pixel(x,y);code=static_cast<float>(c==0?qBlue(pixel):c==1?qGreen(pixel):qRed(pixel));
        }
        const auto index=static_cast<size_t>(c*w*h+y*w+x);reference[index]=(code/255-means[c])/dev[c];
        worst=std::max(worst,static_cast<double>(std::abs(reference[index]-actual[index])));
    }
    std::vector<float> output(static_cast<size_t>(binding.output_shape[2]*binding.output_shape[3]));
    detector.enqueue(stream.get());check(cudaMemcpyAsync(output.data(),binding.output,output.size()*sizeof(float),cudaMemcpyDeviceToHost,stream.get()),"generated_detector_diagnostic");stream.wait();
    const auto surface_peak=*std::max_element(output.begin(),output.end());
    check(cudaMemcpyAsync(binding.input,reference.data(),reference.size()*sizeof(float),cudaMemcpyHostToDevice,stream.get()),"upload_generated_cpu_reference_tensor");
    detector.enqueue(stream.get());check(cudaMemcpyAsync(output.data(),binding.output,output.size()*sizeof(float),cudaMemcpyDeviceToHost,stream.get()),"generated_cpu_input_detector_diagnostic");stream.wait();
    std::cout << "{\"event\":\"generated_input_diagnostic\",\"max_input_error\":" << worst << ",\"surface_input_peak\":" << surface_peak
        << ",\"cpu_reference_input_peak\":" << *std::max_element(output.begin(),output.end()) << "}\n" << std::flush;
    try {
        Engine fp32(L"Z:\\Projects\\OkuRead\\local-work-data",true,0,stream.get(),false,[]{return false;},[](const std::string&){},EnginePrecision::diagnostic_fp32);
        const auto comparison=fp32.bind(shape);
        check(cudaMemcpyAsync(comparison.input,reference.data(),reference.size()*sizeof(float),cudaMemcpyHostToDevice,stream.get()),"upload_generated_fp32_reference_tensor");
        fp32.enqueue(stream.get());check(cudaMemcpyAsync(output.data(),comparison.output,output.size()*sizeof(float),cudaMemcpyDeviceToHost,stream.get()),"generated_fp32_detector_diagnostic");stream.wait();
        std::cout << "{\"event\":\"generated_fp32_diagnostic\",\"peak\":" << *std::max_element(output.begin(),output.end()) << "}\n" << std::flush;
    } catch(const std::exception& error) { std::cerr << "Separate FP32 diagnostic: " << error.what() << '\n'; }
    const auto library=LoadLibraryExW(L"Z:\\Projects\\OkuRead\\local-work-data\\sdks\\onnxruntime-1.31.0\\lib\\onnxruntime.dll",nullptr,
        LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR|LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
    if(!library)throw std::runtime_error("Pinned generated-tensor CPU reference is unavailable.");
    const auto get_api=reinterpret_cast<const OrtApiBase*(ORT_API_CALL*)()>(GetProcAddress(library,"OrtGetApiBase"));
    if(!get_api)throw std::runtime_error("Pinned CPU reference API is unavailable.");
    Ort::InitApi(get_api()->GetApi(ORT_API_VERSION));
    Ort::Env env(ORT_LOGGING_LEVEL_ERROR,"okuread_generated_reference");
    Ort::SessionOptions options;options.SetIntraOpNumThreads(1);options.SetInterOpNumThreads(1);
    Ort::Session session(env,L"Z:\\Projects\\OkuRead\\local-work-data\\models\\det\\medium\\inference.onnx",options);
    Ort::AllocatorWithDefaultOptions allocator;
    const auto input_name=session.GetInputNameAllocated(0,allocator),output_name=session.GetOutputNameAllocated(0,allocator);
    const char* input_names[]{input_name.get()};const char* output_names[]{output_name.get()};
    const auto memory=Ort::MemoryInfo::CreateCpu(OrtArenaAllocator,OrtMemTypeDefault);
    auto tensor=Ort::Value::CreateTensor<float>(memory,reference.data(),reference.size(),shape.data(),shape.size());
    auto result=session.Run(Ort::RunOptions{nullptr},input_names,&tensor,1,output_names,1);
    const auto count=result[0].GetTensorTypeAndShapeInfo().GetElementCount();
    const auto probabilities=result[0].GetTensorData<float>();
    std::cout << "{\"event\":\"generated_cpu_onnx_diagnostic\",\"peak\":" << *std::max_element(probabilities,probabilities+count)
        << ",\"probability_count\":" << count << "}\n" << std::flush;
}
}
int main(int argc,char** argv) {
    if(!okuread::prototype::on_isolated_test_desktop())return 77;
    // The offscreen platform creates no desktop window and receives no input.
    qputenv("QT_QPA_PLATFORM","offscreen");QGuiApplication app(argc,argv);
    try {
        // Windows' offscreen plugin does not enumerate installed fonts. Load a
        // concrete system font explicitly and reject tofu before exercising OCR.
        wchar_t windows[MAX_PATH]{};require(GetWindowsDirectoryW(windows,MAX_PATH)>0,"Cannot locate the generated fixture font.");
        const auto path=QString::fromWCharArray(windows)+QStringLiteral("/Fonts/segoeui.ttf");
        const auto font_id=QFontDatabase::addApplicationFont(path);
        const auto families=QFontDatabase::applicationFontFamilies(font_id);
        require(!families.empty(),"The headless fixture font could not be loaded.");fixture_font=families.front();
        const auto face=QRawFont::fromFont(QFont(fixture_font));
        require(face.isValid() && face.supportsCharacter('A') && face.supportsCharacter('1'),"The headless fixture has missing letter/digit glyphs.");
        select_device(0);const auto began=std::chrono::steady_clock::now();
        Pipeline pipeline(L"Z:\\Projects\\OkuRead\\local-work-data",0,[](const std::string&){});
        std::cout << "{\"event\":\"prototype_pipeline_ready\",\"preparation_ms\":" << elapsed_ms(began)
            << ",\"detector_bf16\":" << (pipeline.detector_bf16()?"true":"false") << ",\"recognizer_bf16\":" << (pipeline.recognizer_bf16()?"true":"false") << "}\n" << std::flush;
        const auto normal=fixture(720,280,28,{QStringLiteral("OkuRead prototype"),QStringLiteral("Refresh the screen"),QStringLiteral("Keyboard access works"),QStringLiteral("Numbers 12345")});
        require(normal.save(QStringLiteral("generated-page.png")),"Cannot retain the generated fixture image.");
        unsigned ink=0;for(int y=0;y<normal.height();++y)for(int x=0;x<normal.width();++x)if(qGray(normal.pixel(x,y))<128)++ink;
        std::cout << "{\"event\":\"generated_fixture_ink\",\"dark_pixels\":" << ink << "}\n" << std::flush;
        require(ink>1000,"Generated fixture contains no readable source text.");
        auto result=analyze(pipeline,normal);report("normal",result);
        if(result.words.empty()) {
            normal.save(QStringLiteral("generated-page.png"));
            auto diagnostic=analyze(pipeline,normal,{},1);report("normal_scale1_diagnostic",diagnostic);input_diagnostic(normal);
            for(const auto size:{14,28,56,84}) {
                const auto page=fixture(960,960,size,{QStringLiteral("Read the screen"),QStringLiteral("Refresh the text"),QStringLiteral("Keyboard access"),QStringLiteral("Numbers 12345")});
                report("square_font"+std::to_string(size),analyze(pipeline,page,{},1));
            }
        }
        const auto observed=compact(text(result));
        for(const auto expected:{"okureadprototype","refreshthescreen","keyboardaccessworks","numbers12345"}) {
            if(observed.find(expected)==std::string::npos)std::cerr << "Generated fixture result: " << text(result) << '\n';
            require(observed.find(expected)!=std::string::npos,"Normal generated text was missed or changed.");
        }
        require(result.complete && !result.cancelled,"Generated snapshot did not complete.");
        require(result.ink_fitted>=9 && result.geometry_refusals<=1,"Source ink fitting refused the normal generated page.");
        render_generated(QStringLiteral("normal-render"),normal,result,9);
        require(std::any_of(result.words.begin(),result.words.end(),[](const Word& word){return word.text.find("12345")!=std::string::npos && !word.needs_verification;}),"Confident ordinary numbers were excluded from readable OCR.");
        const gpu::Region privacy{0,134,normal.width(),52};
        auto masked=analyze(pipeline,normal,std::span(&privacy,1));report("privacy",masked);
        require(compact(text(masked)).find("keyboard")==std::string::npos && compact(text(masked)).find("refreshthescreen")!=std::string::npos,"Privacy failed to suppress the generated sensitive row.");
        const auto small=fixture(720,150,11,{QStringLiteral("Small text stays on the GPU"),QStringLiteral("Refresh when the screen changes")});
        auto tiny=analyze(pipeline,small);report("small_text",tiny);
        if(compact(text(tiny)).find("smalltextstaysonthegpu")==std::string::npos)std::cerr << "Generated small fixture result: " << text(tiny) << '\n';
        require(compact(text(tiny)).find("smalltextstaysonthegpu")!=std::string::npos,"Small generated text did not meet the prototype fixture floor.");
        QImage colored(960,200,QImage::Format_ARGB32);const QColor paper(24,28,36),ink_color(245,223,50);colored.fill(paper);
        { QPainter paint(&colored);QFont font(fixture_font);font.setPixelSize(28);paint.setFont(font);paint.setPen(ink_color);paint.drawText(18,64,QStringLiteral("Source colors remain readable")); }
        const auto colors=analyze(pipeline,colored);report("source_colors",colors);
        require(compact(text(colors)).find("sourcecolorsremainreadable")!=std::string::npos,"Colored generated text was missed.");
        unsigned source_colors{};
        for(const auto& word:colors.words)if(word.colors.valid && word.ink_fitted) {
            bool same=true;for(int c=0;c<3;++c) {
                const int bg=c==0?paper.red():c==1?paper.green():paper.blue(),fg=c==0?ink_color.red():c==1?ink_color.green():ink_color.blue();
                same=same && std::abs(word.colors.background[c]-bg)<=2 && std::abs(word.colors.foreground[c]-fg)<=2;
            }
            source_colors+=same;
        }
        require(source_colors>=4,"GPU source background/ink colors differ from the generated source.");
        render_generated(QStringLiteral("color-render"),colored,colors,4);
        // Raster-only game-like HUD/dialogue: no source UIA text exists. Both
        // scenery states must reach the ordinary screen-reader document.
        for(int state=0;state<2;++state) {
            QImage game(1280,720,QImage::Format_ARGB32);game.fill(QColor(12,19,32));
            { QPainter paint(&game);QLinearGradient sky(0,0,1280,720);
              sky.setColorAt(0,state?QColor(48,25,65):QColor(17,45,65));sky.setColorAt(1,state?QColor(16,48,38):QColor(58,30,35));paint.fillRect(game.rect(),sky);
              paint.setPen(Qt::NoPen);paint.setBrush(state?QColor(34,58,51):QColor(53,40,63));
              for(int i=0;i<12;++i)paint.drawEllipse(50+i*109-state*37,110+(i%4)*83,150,180);
              paint.fillRect(QRect(20,15,440,75),QColor(12,15,22,205));paint.fillRect(QRect(690,15,560,75),QColor(12,15,22,205));
              paint.fillRect(QRect(20,100,300,60),QColor(12,15,22,205));
              paint.fillRect(QRect(150,540,970,120),QColor(10,12,18,210));QFont font(fixture_font);font.setPixelSize(30);paint.setFont(font);
              paint.setPen(Qt::white);paint.drawText(40,59,QStringLiteral("Quest complete"));paint.setPen(QColor(245,223,80));paint.drawText(715,59,QStringLiteral("Find the ancient key"));
              paint.setPen(Qt::white);paint.drawText(40,141,QStringLiteral("Health 85"));
              paint.setPen(Qt::white);paint.drawText(180,586,QStringLiteral("The gate is open"));paint.drawText(180,632,QStringLiteral("Return to the village")); }
            require(game.save(QStringLiteral("generated-game-input-%1.png").arg(state+1)),"Cannot retain the generated game source.");
            const auto result_game=analyze(pipeline,game);report(state?"game_hud_scenery_2":"game_hud_scenery_1",result_game);
            Snapshot snapshot;snapshot.pages.push_back(metadata_page(game.size(),result_game));
            const auto readable=compact(reading_text(snapshot,false).toUtf8().toStdString());
            for(const auto* phrase:{"questcomplete","health85","findtheancientkey","thegateisopen","returntothevillage"})
                require(readable.find(phrase)!=std::string::npos,"Raster-only game dialogue/HUD text did not reach the default screen-reader document.");
        }
        QImage flat(920,96,QImage::Format_ARGB32);flat.fill(QColor(238,224,192));
        { QPainter paint(&flat);QFont font(fixture_font);font.setPixelSize(32);paint.setFont(font);paint.setPen(Qt::black);paint.drawText(18,54,QStringLiteral("Curved pages keep the original source geometry")); }
        QImage curved(960,320,QImage::Format_ARGB32);curved.fill(QColor(238,224,192));
        for(int x=0;x<flat.width();++x) {
            const auto t=static_cast<double>(x)/flat.width();const auto shift=80+70*(2*t-1)*(2*t-1);
            for(int y=0;y<flat.height();++y) { const auto target=static_cast<int>(std::lround(y+shift));if(target<curved.height())curved.setPixel(x+20,target,flat.pixel(x,y)); }
        }
        require(curved.save(QStringLiteral("generated-curved-page.png")),"Cannot retain the generated curved page.");
        const auto curved_result=analyze(pipeline,curved,{},1);report("curved_page",curved_result);
        if(compact(text(curved_result)).find("curvedpageskeeptheoriginalsourcegeometry")==std::string::npos)std::cerr << "Generated curved result: " << text(curved_result) << '\n';
        require(compact(text(curved_result)).find("curvedpageskeeptheoriginalsourcegeometry")!=std::string::npos,"Generated curved-page text was lost or changed.");
        require(curved_result.curved_words>0 && std::any_of(curved_result.words.begin(),curved_result.words.end(),[](const Word& word) { return word.from_curve && word.geometry_valid && word.ink_fitted && word.curve_error>=0 && word.curve_error<=1; }),"The generated curved page bypassed qualified ribbon geometry.");
        render_generated(QStringLiteral("curve-render"),curved,curved_result,5);
        const auto seam=fixture(2048,160,28,{QStringLiteral("Whole screen text remains readable across tile boundaries")});
        auto joined=analyze(pipeline,seam);report("seam",joined);
        if(compact(text(joined)).find("wholescreentextremainsreadableacrosstileboundaries")==std::string::npos)std::cerr << "Generated seam fixture result: " << text(joined) << '\n';
        require(compact(text(joined)).find("wholescreentextremainsreadableacrosstileboundaries")!=std::string::npos,"Text across detector seams was lost or duplicated.");
        for(const auto dimensions:{QSize(5120,1440),QSize(768,1600)}) {
            QImage page(dimensions,QImage::Format_ARGB32);page.fill(Qt::white);
            { QPainter paint(&page);QFont font(fixture_font);font.setPixelSize(28);paint.setFont(font);paint.setPen(Qt::black);
              paint.drawText(18,52,QStringLiteral("Upper left"));paint.drawText(page.width()-220,52,QStringLiteral("Upper right"));
              paint.drawText(18,page.height()-24,QStringLiteral("Lower left"));paint.drawText(page.width()-220,page.height()-24,QStringLiteral("Lower right")); }
            const auto full=analyze(pipeline,page);report(dimensions.width()>dimensions.height()?"ultrawide_full_extent":"portrait_full_extent",full);
            const auto seen=compact(text(full));for(const auto expected:{"upperleft","upperright","lowerleft","lowerright"})
                require(seen.find(expected)!=std::string::npos,"Whole-screen extent coverage lost a generated corner label.");
        }
        QImage dense(720,480,QImage::Format_ARGB32);dense.fill(Qt::white);
        { QPainter paint(&dense);QFont font(fixture_font);font.setPixelSize(14);paint.setFont(font);paint.setPen(Qt::black);
          for(int y=0;y<20;++y)for(int x=0;x<15;++x)paint.drawText(10+x*47,22+y*23,QStringLiteral("read")); }
        auto crowded=analyze(pipeline,dense,{},1);report("dense_300",crowded);
        const auto correct=std::count_if(crowded.words.begin(),crowded.words.end(),[](const Word& word){return compact(word.text)=="read" && word.confidence>=.8F;});
        if(correct<270)std::cerr << "Generated dense correct word count: " << correct << '\n';
        require(crowded.complete && correct>=270,"Dense generated text failed the explicit 90-percent fixture floor.");
        require(crowded.ink_fitted>=270,"Dense generated source-ink geometry failed the explicit 90-percent fixture floor.");
        std::atomic<bool> cancel{};
        auto interrupted=analyze(pipeline,normal,{},2,[&]{return cancel.load();},[&](const std::string& progress){if(progress.starts_with("Recognizing text"))cancel=true;});
        require(interrupted.cancelled && interrupted.words.empty(),"Cancelled inference published text.");
        auto recovered=analyze(pipeline,normal);require(recovered.complete && compact(text(recovered)).find("refreshthescreen")!=std::string::npos,"A cancelled request broke subsequent OCR.");
        pipeline.wait();std::cout << "{\"event\":\"prototype_generated_ocr_result\",\"passed\":true,\"actual_desktop_qualified\":false}\n";return 0;
    } catch(const std::exception& error) { std::cerr << error.what() << '\n';return 1; }
}
