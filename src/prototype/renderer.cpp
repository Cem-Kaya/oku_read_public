// Selected layout/projection/coverage algorithms from OkuFlow
// src/ui/ultra_clear_text_overlay.cpp at c0e33a22bcdd9e711a114d3c155134b36242534d.
// Adapted to immutable desktop snapshots, without camera or external transforms.
// See third_party/okuflow/LICENSE and provenance-rendering.json.
#include "renderer.hpp"
#include <QElapsedTimer>
#include <QFont>
#include <QHash>
#include <QCache>
#include <QTextLayout>
#include <QGlyphRun>
#include <algorithm>
#include <map>
#include <numeric>
#include <memory>

namespace okuread::prototype {
namespace {
struct ShapedText { QPainterPath path;QVector<QRectF> characters; };
QCache<QString,ShapedText>& shaped_cache() { static QCache<QString,ShapedText> cache(8*1024*1024);return cache; }
QFont render_font() {
    QFont font(QStringLiteral("Segoe UI"));font.setStyleHint(QFont::SansSerif);font.setPixelSize(100);font.setWeight(QFont::DemiBold);font.setHintingPreference(QFont::PreferNoHinting);
    // Automatic cross-family fallback can enumerate fonts during a snapshot.
    // Unsupported words retain source ink and remain in the reading document.
    font.setStyleStrategy(QFont::NoFontMerging);return font;
}
struct GlyphKey {
    QRawFont font;quint32 index{};
    bool operator==(const GlyphKey&) const = default;
};
size_t qHash(const GlyphKey& key,size_t seed=0) { return qHashMulti(seed,key.font,key.index); }
QCache<GlyphKey,QPainterPath>& outline_cache() { static QCache<GlyphKey,QPainterPath> cache(4*1024*1024);return cache; }
QPainterPath outline(const QRawFont& font,quint32 index) {
    const GlyphKey key{font,index};if(const auto* found=outline_cache().object(key))return *found;
    auto path=font.pathForGlyph(index);
    // Reuse each font outline across different words. Bound both caches and
    // charge for spare path capacity as well as keys and container overhead.
    const auto cost=static_cast<int>(2*path.elementCount()*sizeof(QPainterPath::Element)+sizeof(GlyphKey)+sizeof(QPainterPath)+128);
    if(cost<=outline_cache().maxCost())outline_cache().insert(key,new QPainterPath(path),std::max(1,cost));
    return path;
}
ShapedText shape(const QString& text,const QFont& font) {
    ShapedText result;result.characters.resize(text.size());QTextLayout layout(text,font);layout.beginLayout();auto line=layout.createLine();line.setLineWidth(1000000);layout.endLayout();
    std::map<qsizetype,QRectF> clusters;
    for(const auto& run:layout.glyphRuns(0,-1,QTextLayout::RetrieveAll)) {
        const auto glyphs=run.glyphIndexes();const auto positions=run.positions();const auto indices=run.stringIndexes();const auto raw=run.rawFont();
        for(qsizetype i=0;i<glyphs.size();++i) {
            if(!glyphs[i])return {};
            if(i>=positions.size() || i>=indices.size())continue;auto glyph=outline(raw,glyphs[i]);glyph.translate(positions[i]-QPointF(0,line.ascent()));
            result.path.addPath(glyph);const auto box=glyph.boundingRect();if(!box.isEmpty())clusters[indices[i]]=clusters[indices[i]].united(box);
        }
    }
    for(auto i=clusters.begin();i!=clusters.end();++i) {
        const auto next=std::next(i);const auto end=next==clusters.end()?text.size():next->first;
        for(auto at=std::max<qsizetype>(0,i->first);at<std::min(end,text.size());++at)result.characters[at]=i->second;
    }
    return result;
}
QPolygonF polygon(const SnapshotWord& word) {
    QPolygonF q;for(int i=0;i<4;++i)q<<QPointF(word.quad[i*2],word.quad[i*2+1]);return q;
}
QRect pixel_coverage(QRectF rectangle,const QRect& bounds) {
    const auto r=rectangle.intersected(QRectF(bounds));if(r.isEmpty())return {};
    // Pinned half-open pixel-centre rule: adjacent spans share no invented row.
    const auto x=static_cast<int>(std::ceil(r.left()-.5)),y=static_cast<int>(std::ceil(r.top()-.5));
    return {x,y,std::max(0,static_cast<int>(std::ceil(r.right()-.5))-x),std::max(0,static_cast<int>(std::ceil(r.bottom()-.5))-y)};
}
bool convex(const QPolygonF& q) {
    if(q.size()!=4)return false;double sign{};
    for(int i=0;i<4;++i) {
        const auto a=q[(i+1)%4]-q[i],b=q[(i+2)%4]-q[(i+1)%4];const auto cross=a.x()*b.y()-a.y()*b.x();
        if(!std::isfinite(cross) || std::abs(cross)<1e-6)return false;
        if(!sign)sign=cross;else if(sign*cross<=0)return false;
    }
    return true;
}
bool finite(const QPolygonF& q) {
    return std::all_of(q.begin(),q.end(),[](const QPointF& p) { return std::isfinite(p.x()) && std::isfinite(p.y()) && std::abs(p.x())<131072 && std::abs(p.y())<131072; });
}
QTransform frame_for(const QPolygonF& target,double w,double h,bool& okay) {
    QPolygonF unit;unit<<QPointF(0,0)<<QPointF(w,0)<<QPointF(w,h)<<QPointF(0,h);QTransform result;
    okay=convex(target) && QTransform::quadToQuad(unit,target,result) && result.isInvertible();return result;
}
}
double prepare_render_fonts() {
    static bool ready=false;if(ready)return 0;QElapsedTimer clock;clock.start();
    const auto warm=shape(QStringLiteral("OkuRead"),render_font());Q_UNUSED(warm);ready=true;return static_cast<double>(clock.nsecsElapsed())/1000000;
}
RenderPlan build_render_plan(const SnapshotPage& page,const QPalette& palette,bool high_contrast) {
    QElapsedTimer clock;clock.start();RenderPlan result;const QRect surface(0,0,page.desktop.width,page.desktop.height);result.clip=QRegion(surface);
    const auto n=page.words.size();result.glyphs.resize(n);
    struct Metrics { QRectF ink;double h{},height_ratio{},baseline_fraction{};QPolygonF quad;bool accepted{}; };
    std::vector<Metrics> metrics(n);std::map<unsigned,std::vector<size_t>> groups;QRegion protected_ink;
    const auto font=render_font();
    const auto protect=[&](const SnapshotWord& word) {
        const auto pad=std::max(0.0F,word.curve_error);const auto box=word.bounds().adjusted(-pad,-pad,pad,pad);const auto coverage=pixel_coverage(box,surface);
        protected_ink|=coverage.isEmpty()?QRegion(box.intersected(QRectF(surface)).toAlignedRect()):QRegion(coverage);
    };
    unsigned stage{};qint64 stage_started{};
    const auto account_stage=[&] { const auto now=clock.nsecsElapsed();result.stage_ms[stage]=static_cast<double>(now-stage_started)/1000000;stage_started=now; };
    const auto expired=[&] { if(clock.nsecsElapsed()<=50000000)return false;account_stage();result.complete=false;result.glyphs.clear();result.preparation_ms=static_cast<double>(clock.nsecsElapsed())/1000000;return true; };
    for(size_t i=0;i<n;++i) {
        if(expired())return result;const auto& word=page.words[i];auto& m=metrics[i];m.quad=polygon(word);
        if(!word.can_draw() || word.text.size()>1024 || !convex(m.quad)) {
            protect(word);++result.omitted;continue;
        }
        auto* shaped=shaped_cache().object(word.text);std::unique_ptr<ShapedText> uncached;if(!shaped) {
            ++result.shaped_words;
            uncached=std::make_unique<ShapedText>(shape(word.text,font));const auto cost=static_cast<int>(uncached->path.elementCount()*sizeof(QPainterPath::Element)+uncached->characters.size()*sizeof(QRectF)+word.text.size()*sizeof(QChar)+sizeof(ShapedText));
            shaped=uncached.get();if(cost<=shaped_cache().maxCost())shaped_cache().insert(word.text,uncached.release(),std::max(1,cost));
        } else ++result.shape_cache_hits;
        result.glyphs[i].path=shaped->path;result.glyphs[i].character_ink=shaped->characters;m.ink=shaped->path.boundingRect();m.h=std::hypot(m.quad[3].x()-m.quad[0].x(),m.quad[3].y()-m.quad[0].y());
        if(m.ink.isEmpty() || m.h<1) { protect(word);++result.omitted;continue; }m.accepted=true;groups[word.line].push_back(i);
    }
    account_stage();stage=1;
    for(const auto& [line,indices]:groups) {
        Q_UNUSED(line);std::vector<double> ratios;ratios.reserve(indices.size());for(const auto i:indices)ratios.push_back(metrics[i].h/metrics[i].ink.height());
        const auto middle=ratios.begin()+static_cast<std::ptrdiff_t>(ratios.size()/2);std::nth_element(ratios.begin(),middle,ratios.end());const auto shared=*middle;
        for(const auto i:indices) {
            if(expired())return result;auto& m=metrics[i];const auto warp=m.quad[2]-m.quad[1]-m.quad[3]+m.quad[0];
            const auto w=std::hypot(m.quad[1].x()-m.quad[0].x(),m.quad[1].y()-m.quad[0].y());
            const bool perspective=std::hypot(warp.x(),warp.y())>std::min(m.h,w)*.005;
            const auto local_scale=perspective?m.h/m.ink.height():shared;
            m.height_ratio=local_scale*m.ink.height()/m.h;m.baseline_fraction=-m.ink.top()*local_scale/m.h;
        }
    }
    account_stage();stage=2;
    // Pinned overlap rule: duplicate observations never double-paint; distinct
    // colliding words retain their source ink instead of covering one another.
    std::vector<size_t> order(n);std::iota(order.begin(),order.end(),0);
    std::stable_sort(order.begin(),order.end(),[&](size_t a,size_t b) { return page.words[a].bounds().top()<page.words[b].bounds().top(); });
    for(size_t a=0;a<n;++a) {
        if(expired())return result;const auto i=order[a];if(!metrics[i].accepted)continue;
        const auto first=page.words[i].bounds();
        for(size_t b=a+1;b<n && page.words[order[b]].bounds().top()<=first.bottom();++b) {
            const auto j=order[b];if(!metrics[j].accepted || !first.intersects(page.words[j].bounds()))continue;
            const auto intersection=metrics[i].quad.intersected(metrics[j].quad);if(intersection.isEmpty())continue;
            const auto area=[](const QPolygonF& q) { double sum{};for(qsizetype k=0;k<q.size();++k)sum+=q[k].x()*q[(k+1)%q.size()].y()-q[k].y()*q[(k+1)%q.size()].x();return std::abs(sum)*.5; };
            const auto shared=area(intersection),smaller=std::min(area(metrics[i].quad),area(metrics[j].quad));if(shared<.2*smaller)continue;
            if(page.words[i].text==page.words[j].text && shared>=.5*smaller) { metrics[j].accepted=false;++result.omitted; }
            else { metrics[i].accepted=metrics[j].accepted=false;protected_ink|=QRegion(first.united(page.words[j].bounds()).toAlignedRect());result.omitted+=2; }
        }
    }
    account_stage();stage=3;
    for(size_t i=0;i<n;++i) {
        if(expired())return result;auto& glyph=result.glyphs[i];const auto& word=page.words[i];const auto& m=metrics[i];if(!m.accepted)continue;
        const auto baseline=m.quad[1]-m.quad[0];const auto w=std::hypot(baseline.x(),baseline.y());const auto along=baseline/w;const QPointF across(-along.y(),along.x());
        const auto h=QPointF::dotProduct(m.quad[3]-m.quad[0],across);if(w<3 || h<6 || m.height_ratio*h<6) { ++result.omitted;protected_ink|=QRegion(pixel_coverage(word.bounds(),surface));continue; }
        bool okay{};const auto frame=frame_for(m.quad,w,h,okay);if(!okay) { ++result.omitted;continue; }
        const auto scale_y=m.height_ratio*h/m.ink.height(),base=m.baseline_fraction*h;
        const auto ink_top=base+m.ink.top()*scale_y,ink_bottom=base+m.ink.bottom()*scale_y;
        QPolygonF ink;ink<<frame.map(QPointF(0,ink_top))<<frame.map(QPointF(w,ink_top))<<frame.map(QPointF(w,ink_bottom))<<frame.map(QPointF(0,ink_bottom));
        QPolygonF reference;reference<<m.ink.topLeft()<<m.ink.topRight()<<m.ink.bottomRight()<<m.ink.bottomLeft();
        if(!finite(ink) || !QTransform::quadToQuad(reference,ink,glyph.to_source)) { ++result.omitted;continue; }
        const auto pad=h*.12,top=std::min(0.0,ink_top)-pad*.5,bottom=std::max(h,ink_bottom)+pad*.5;
        glyph.plate<<frame.map(QPointF(-pad,top))<<frame.map(QPointF(w+pad,top))<<frame.map(QPointF(w+pad,bottom))<<frame.map(QPointF(-pad,bottom));
        if(!finite(glyph.plate)) { ++result.omitted;continue; }
        glyph.has_source_colors=word.has_colors;if(word.has_colors)glyph.source_colors=ReadableColors(StableLineColors(word.colors));
        glyph.drawable=true;
    }
    result.apply_palette(palette,high_contrast);result.clip-=protected_ink;account_stage();result.preparation_ms=static_cast<double>(clock.nsecsElapsed())/1000000;return result;
}
void clear_render_cache() { shaped_cache().clear();outline_cache().clear(); }
void RenderPlan::apply_palette(const QPalette& palette,bool high_contrast) {
    const LineColors system{palette.color(QPalette::WindowText),palette.color(QPalette::Window)};
    for(auto& glyph:glyphs)if(glyph.drawable)glyph.colors=high_contrast || !glyph.has_source_colors?system:glyph.source_colors;
}
void RenderPlan::paint(QPainter& painter) const {
    if(!complete)return;painter.save();painter.setClipRegion(clip,Qt::IntersectClip);painter.setRenderHint(QPainter::Antialiasing);
    // Both passes consume the same cached drawable decision. A rejected glyph
    // can never leave an opaque plate covering the original text.
    for(const auto& glyph:glyphs)if(glyph.drawable) { painter.setPen(Qt::NoPen);painter.setBrush(glyph.colors.background);painter.drawPolygon(glyph.plate); }
    for(const auto& glyph:glyphs)if(glyph.drawable) { painter.save();painter.setTransform(glyph.to_source,true);painter.fillPath(glyph.path,glyph.colors.foreground);painter.restore(); }
    painter.restore();
}
}
