#include "overlay_canvas.hpp"
#include "isolated_desktop.hpp"
#include <QApplication>
#include <QAccessible>
#include <QFontDatabase>
#include <iostream>

namespace { void require(bool value,const char* message) { if(!value)throw std::runtime_error(message); } }
int main(int argc,char** argv) {
    if(!okuread::prototype::on_isolated_test_desktop())return 77;
    const bool native_cold=argc==2 && std::string_view(argv[1])=="--native-cold-fonts";
    qputenv("QT_QPA_PLATFORM",native_cold?"windows":"offscreen");QApplication app(argc,argv);if(!native_cold)QFontDatabase::addApplicationFont(QStringLiteral("C:/Windows/Fonts/segoeui.ttf"));
    try {
        using namespace okuread::prototype;
        if(native_cold) {
            SnapshotPage mixed;mixed.desktop={0,0,5120,1440};
            const QStringList scripts{QStringLiteral("Reading"),QStringLiteral("Şehir"),QStringLiteral("Γειά"),QStringLiteral("Привет"),QStringLiteral("مرحبا"),QStringLiteral("日本語"),QStringLiteral("읽기"),QStringLiteral("😀")};
            for(unsigned i=0;i<500;++i) { SnapshotWord word;word.text=scripts[i%scripts.size()]+QString::number(i);const float x=4.F+200.F*(i%25),y=4.F+65.F*(i/25);word.quad={x,y,x+175,y,x+175,y+35,x,y+35};word.confidence=.99F;word.ink_fitted=true;word.line=i/25;mixed.words.push_back(std::move(word)); }
            mixed.words.back().text=QString::fromUcs4(U"\U0010FFFF");
            const auto startup=prepare_render_fonts();const auto plan=build_render_plan(mixed,QApplication::palette());
            std::cout << "{\"event\":\"spatial_native_cold_fonts\",\"font_startup_ms\":" << startup << ",\"complete\":" << (plan.complete?"true":"false") << ",\"preparation_ms\":" << plan.preparation_ms << ",\"shaping_ms\":" << plan.stage_ms[0] << ",\"shaped_words\":" << plan.shaped_words << ",\"budget_ms\":50,\"generated_words\":500,\"desktop_used\":false}\n";
            require(plan.complete && plan.preparation_ms<=50 && plan.glyphs.size()==500,"Cold mixed-script font layout exceeded the existing response budget.");
            require(plan.glyphs.front().drawable && !plan.glyphs.back().drawable,"An unavailable glyph replaced source ink with a missing-font box.");
            require(!plan.clip.contains(mixed.words.back().bounds().center().toPoint()),"A missing-font word did not protect its original source ink.");
            clear_render_cache();return 0;
        }
        Canvas canvas;canvas.page.desktop={-1600,-200,1000,600};canvas.move(-1600,-200);canvas.resize(1000,600);
        for(unsigned i=0;i<3;++i) { SnapshotWord word;word.text=i==0?QStringLiteral("office"):i==1?QStringLiteral("Şehir"):QStringLiteral("Hidden");const float x=30+250.F*i;word.quad={x,80,x+180,90,x+170,140,x-5,130};word.confidence=i<2?.99F:.2F;word.ink_fitted=true;canvas.page.words.push_back(std::move(word)); }
        require(canvas.prepare(),"Generated spatial layout did not complete.");require(canvas.spatial.text==QStringLiteral("office Şehir"),"Spatial text lost words or exposed uncertain content.");
        const auto* root=QAccessible::queryAccessibleInterface(&canvas);require(root && root->role()==QAccessible::Window && root->childCount()==1,"Overlay has no child reading Document.");
        const auto* interface=root->child(0);require(interface && interface->role()==QAccessible::Document && interface->state().readOnly,"Overlay line is not a read-only accessible document.");
        auto* text=const_cast<QAccessibleInterface*>(interface)->textInterface();require(text && text->text(0,-1)==canvas.spatial.text && text->characterCount()==canvas.spatial.text.size(),"Overlay TextPattern source is incomplete.");
        for(int i=0;i<text->characterCount();++i)if(!canvas.spatial.text[i].isSpace()) {
            const auto box=text->characterRect(i);require(!box.isEmpty() && box.x()<0 && box.y()<0,"Character geometry lost the negative desktop origin.");
            const auto offset=text->offsetAtPoint(box.center());require(offset>=0 && offset<text->characterCount(),"Visible glyph cannot be found from its screen point.");
        }
        require(canvas.accessible_document_at(QPoint(-1590,-190))==nullptr && canvas.accessible_offset(QPoint(-1590,-190))==-1,"An unrelated desktop point was discovered as overlay text.");
        require(text->offsetAtPoint(QPoint(-1590,-190))>=0,"A selected Document did not return its nearest text position.");
        const auto visible=text->characterRect(0).center();const auto original_clip=canvas.plan.clip;
        canvas.plan.clip={};require(canvas.accessible_document_at(visible)==nullptr,"Clipped source ink was discovered through point reading.");canvas.plan.clip=original_clip;
        const auto glyphs=canvas.plan.glyphs;canvas.recolor();require(canvas.spatial.text==QStringLiteral("office Şehir") && canvas.plan.glyphs[0].character_ink==glyphs[0].character_ink,"Palette changes altered accessible geometry.");
        SnapshotPage dense;dense.desktop={-5120,0,5120,1440};
        for(unsigned i=0;i<500;++i) { SnapshotWord word;word.text=QStringLiteral("Reading%1").arg(i,3,10,QChar('0'));const float x=4.F+200.F*(i%25),y=4.F+65.F*(i/25);word.quad={x,y,x+175,y,x+175,y+35,x,y+35};word.confidence=.99F;word.ink_fitted=true;word.line=i/25;dense.words.push_back(std::move(word)); }
        clear_render_cache();const auto cold=build_render_plan(dense,QApplication::palette());const auto warm=build_render_plan(dense,QApplication::palette());
        std::cout << "{\"event\":\"spatial_layout_cold_warm\",\"generated_words\":500,\"cold_complete\":" << (cold.complete?"true":"false") << ",\"cold_ms\":" << cold.preparation_ms << ",\"warm_complete\":" << (warm.complete?"true":"false") << ",\"warm_ms\":" << warm.preparation_ms << ",\"budget_ms\":50}\n";
        require(cold.complete && warm.complete && cold.preparation_ms<=50 && warm.preparation_ms<=50 && cold.glyphs.size()==500 && warm.glyphs.size()==500,"The generated 500-word screen exceeded the existing layout response budget.");
        for(size_t i=0;i<500;++i)require(cold.glyphs[i].drawable && warm.glyphs[i].drawable && cold.glyphs[i].path==warm.glyphs[i].path && cold.glyphs[i].character_ink==warm.glyphs[i].character_ink,"Shape caching changed visible or accessible geometry.");
        clear_render_cache();
        std::cout << "{\"event\":\"spatial_overlay_generated\",\"passed\":true,\"negative_origin\":true,\"literal_unicode\":true,\"uncertain_hidden\":true,\"glyph_points\":true,\"desktop_used\":false}\n";
        return 0;
    }catch(const std::exception& error) { std::cerr << error.what() << '\n';return 1; }
}
