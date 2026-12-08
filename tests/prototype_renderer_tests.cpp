#include "renderer.hpp"
#include "isolated_desktop.hpp"
#include <okuread/prototype/ribbon.hpp>
#include <QFontDatabase>
#include <QGuiApplication>
#include <QImage>
#include <iostream>

namespace {
using namespace okuread::prototype;
void require(bool value,const char* reason) { if(!value)throw std::runtime_error(reason); }
SnapshotWord word(QString text,std::array<float,8> quad) {
    SnapshotWord w;w.text=std::move(text);w.quad=quad;w.confidence=.99F;w.ink_fitted=true;w.has_colors=true;
    w.colors={QColor(95,88,71),QColor(146,132,99)};return w;
}
}
int main(int argc,char** argv) {
    if(!okuread::prototype::on_isolated_test_desktop())return 77;
    qputenv("QT_QPA_PLATFORM","offscreen");QGuiApplication app(argc,argv);QFontDatabase::addApplicationFont(QStringLiteral("C:/Windows/Fonts/segoeui.ttf"));
    try {
        std::array<ribbon::Bin,ribbon::kBins> bins{};
        for(size_t i=0;i<bins.size();++i) {
            const double t=(i+.5)/bins.size(),center=80-30*t+30*t*t;bins[i]={10,center-4,center+4,t*10};
        }
        const auto curve=ribbon::Fit(bins.data(),60,300,1,0,1,1,512,256,false);
        require(curve.valid && !curve.unsupported && std::abs(curve.a-80)<1e-9 && std::abs(curve.b+30)<1e-9 && std::abs(curve.c-30)<1e-9,"Pinned ribbon fitting changed the analytic quadratic.");
        const auto middle=curve.At(.5,.5);
        require(std::abs(middle.x-180)<1e-9 && std::abs(middle.y-72.5)<1e-9 && std::abs(curve.Error(0,.2)-.3)<1e-9,"Ribbon reprojection/error lost its analytic source geometry.");
        require(!curve.Inside(512,50),"A ribbon outside the source was accepted.");
        for(size_t i=3;i<9;++i)bins[i]={};
        require(!ribbon::Fit(bins.data(),60,300,1,0,1,1,512,256,false).valid,"A ribbon extrapolated through missing component support.");
        const QPalette palette;
        for(const auto points:{std::array<float,8>{80,70,480,110,450,230,65,190},std::array<float,8>{120,80,490,40,550,155,100,185}}) {
            SnapshotPage page;page.desktop={-700,150,640,320};page.words.push_back(word(QStringLiteral("Changing"),points));
            auto plan=build_render_plan(page,palette);require(plan.complete && plan.glyphs.size()==1 && plan.glyphs[0].drawable,"A supported four-corner word was refused.");
            const auto& glyph=plan.glyphs[0];const auto bounds=glyph.path.boundingRect();const std::array<QPointF,4> reference{bounds.topLeft(),bounds.topRight(),bounds.bottomRight(),bounds.bottomLeft()};
            QImage layer(640,320,QImage::Format_ARGB32_Premultiplied);layer.fill(Qt::transparent);{QPainter painter(&layer);plan.paint(painter);}
            require(qAlpha(layer.pixel(0,0))==0 && qAlpha(layer.pixel(639,319))==0,"The visual layer filled the desktop background.");
            require(qAlpha(layer.pixel(250,140))>0,"The transparency check did not actually draw a replacement.");
            require(layer.save(QStringLiteral("generated-transparent-overlay.png")),"Cannot retain the generated transparent-layer evidence.");
            for(int k=0;k<4;++k) {
                const auto mapped=glyph.to_source.map(reference[k]);
                require(std::hypot(mapped.x()-points[k*2],mapped.y()-points[k*2+1])<1e-6,"Reprojection lost perspective/skew at a source corner.");
            }
            const auto a=RelativeLuminance(glyph.colors.foreground),b=RelativeLuminance(glyph.colors.background);
            require((std::max(a,b)+.05)/(std::min(a,b)+.05)>=6.99,"Replacement colors failed the 7:1 design floor.");
            QImage output(640,320,QImage::Format_ARGB32);output.fill(QColor(146,132,99));{QPainter painter(&output);plan.paint(painter);}
            require(output.save(QStringLiteral("generated-perspective-render.png")),"Cannot retain generated perspective evidence.");
            page.words[0].verification=true;const auto rejected=build_render_plan(page,palette);
            auto unchanged=output.copy();{QPainter painter(&unchanged);rejected.paint(painter);}require(unchanged==output,"A rejected word left a background-only plate.");
            QPalette high;high.setColor(QPalette::Window,Qt::black);high.setColor(QPalette::WindowText,Qt::yellow);
            page.words[0].verification=false;const auto contrast=build_render_plan(page,high,true);
            require(contrast.glyphs[0].colors.foreground==QColor(Qt::yellow) && contrast.glyphs[0].colors.background==QColor(Qt::black),"High contrast did not override source colors.");
            const auto original=plan.glyphs[0];const auto clip=plan.clip;const auto preparation=plan.preparation_ms;
            plan.apply_palette(high,true);
            require(plan.glyphs[0].colors.foreground==QColor(Qt::yellow) && plan.glyphs[0].colors.background==QColor(Qt::black),"An existing snapshot did not adopt a changed accessibility palette.");
            require(plan.glyphs[0].path==original.path && plan.glyphs[0].to_source==original.to_source && plan.glyphs[0].plate==original.plate && plan.clip==clip && plan.preparation_ms==preparation,"A palette change rebuilt or changed snapshot geometry.");
            plan.apply_palette(high,false);
            require(plan.glyphs[0].colors.foreground==original.colors.foreground && plan.glyphs[0].colors.background==original.colors.background,"Leaving high contrast did not restore the cached source colors.");
            page.words[0].has_colors=false;auto fallback=build_render_plan(page,palette);fallback.apply_palette(high,false);
            require(fallback.glyphs[0].drawable && fallback.glyphs[0].colors.foreground==QColor(Qt::yellow) && fallback.glyphs[0].colors.background==QColor(Qt::black),"A word without source colors retained a stale application palette.");
            auto refused=rejected;refused.apply_palette(high,true);auto still_unchanged=output.copy();{QPainter painter(&still_unchanged);refused.paint(painter);}
            require(still_unchanged==output,"Changing the palette resurrected a refused word or its plate.");
        }
        require(high_risk_token(QStringLiteral("x_2")) && high_risk_token(QStringLiteral("|")) && high_risk_token(QStringLiteral("١٢٣")) && !high_risk_token(QStringLiteral("report_file.txt")),"Pinned token policy changed.");
        std::cout << "{\"event\":\"prototype_renderer_geometry\",\"passed\":true,\"four_corner_projection\":true,\"high_contrast\":true,\"palette_transition_preserves_geometry\":true,\"rejected_plate_absent\":true,\"desktop_used\":false}\n";
        return 0;
    } catch(const std::exception& error) { std::cerr << error.what() << '\n';return 1; }
}
