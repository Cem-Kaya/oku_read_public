#include "overlay_clusters.hpp"
#include <QElapsedTimer>
#include <map>

namespace okuread::prototype {
namespace {
bool has_spatial_ink(const SnapshotWord& word,const Glyph& glyph,const QRegion& clip) {
    if(!glyph.drawable || glyph.character_ink.size()!=word.text.size())return false;
    for(const auto& ink:glyph.character_ink) {
        const auto box=glyph.to_source.mapRect(ink);
        if(ink.isEmpty() || box.isEmpty() || !clip.intersects(box.toAlignedRect()))return false;
    }
    return true;
}
bool nearby(const QRectF& first,const QRectF& second) {
    const auto height=std::min(first.height(),second.height());
    const auto horizontal=std::max({0.,first.left()-second.right(),second.left()-first.right()});
    const auto vertical=std::max({0.,first.top()-second.bottom(),second.top()-first.bottom()});
    return horizontal<=2*height && vertical<=height*.5;
}
}
ClusterLayout build_overlay_clusters(const SnapshotPage& page,const RenderPlan& plan,ClusterBudget& budget) {
    QElapsedTimer clock;clock.start();ClusterLayout result;
    if(!plan.complete)return result;
    struct Group { std::vector<size_t> indices;QRectF last,bounds; };
    std::vector<Group> groups;std::map<unsigned,size_t> last_line;
    for(size_t i=0;i<page.words.size() && i<plan.glyphs.size();++i) {
        const auto& word=page.words[i];const auto& glyph=plan.glyphs[i];
        if(!has_spatial_ink(word,glyph,plan.clip))continue;
        const auto bounds=glyph.plate.boundingRect().united(glyph.to_source.mapRect(glyph.path.boundingRect()));
        auto found=last_line.find(word.line);
        if(found==last_line.end() || !nearby(groups[found->second].last,word.bounds())) {
            last_line[word.line]=groups.size();groups.push_back({});found=last_line.find(word.line);
        }
        auto& group=groups[found->second];group.indices.push_back(i);group.last=word.bounds();group.bounds|=bounds;
    }
    const QRect surface(0,0,page.desktop.width,page.desktop.height);
    for(auto& group:groups) {
        // One physical pixel of transparent margin preserves antialiased edges.
        const auto bounds=group.bounds.toAlignedRect().adjusted(-1,-1,1,1).intersected(surface);
        const auto pixels=static_cast<std::uint64_t>(bounds.width())*static_cast<std::uint64_t>(bounds.height());
        if(bounds.isEmpty() || !budget.windows || pixels>budget.pixels) { result.omitted_words+=static_cast<unsigned>(group.indices.size());continue; }
        OverlayCluster cluster;cluster.source_indices=std::move(group.indices);
        cluster.page.desktop={page.desktop.x+bounds.x(),page.desktop.y+bounds.y(),bounds.width(),bounds.height()};
        cluster.plan.clip=(plan.clip&QRegion(bounds)).translated(-bounds.topLeft());
        const auto shift=QTransform::fromTranslate(-bounds.x(),-bounds.y());
        for(const auto index:cluster.source_indices) {
            auto word=page.words[index];for(size_t k=0;k<word.quad.size();k+=2) { word.quad[k]-=static_cast<float>(bounds.x());word.quad[k+1]-=static_cast<float>(bounds.y()); }
            cluster.page.words.push_back(std::move(word));auto glyph=plan.glyphs[index];
            glyph.to_source=glyph.to_source*shift;glyph.plate.translate(-QPointF(bounds.topLeft()));cluster.plan.glyphs.push_back(std::move(glyph));
        }
        --budget.windows;budget.pixels-=pixels;result.clusters.push_back(std::move(cluster));
    }
    result.preparation_ms=clock.nsecsElapsed()/1e6;return result;
}
}
