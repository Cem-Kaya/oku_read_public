#pragma once
#include "reading_blocks.hpp"

namespace okuread::reading_fixture {
inline constexpr std::uint64_t maximum_reading_host_pixels=4194304;
inline constexpr std::uint64_t maximum_reading_host_batch_pixels=maximum_source_batch_pixels*2;
struct ReadingHostPlan {
    SourceBox monitor,bounds;
    std::vector<std::size_t> paragraphs;
};
inline std::uint64_t host_pixels(SourceBox bounds){return std::uint64_t(bounds.width)*bounds.height;}
inline bool host_extent_fits(SourceBox bounds){
    return bounds.width>0 && bounds.height>0 && bounds.width<=8192 && bounds.height<=8192 && host_pixels(bounds)<=maximum_reading_host_pixels;
}
inline SourceBox padded_host_bounds(SourceBox monitor,SourceBox bounds){
    constexpr int slack=64;
    const auto x=std::max<std::int64_t>(monitor.x,std::int64_t(bounds.x)-slack);
    const auto y=std::max<std::int64_t>(monitor.y,std::int64_t(bounds.y)-slack);
    const auto right=std::min(monitor.right(),bounds.right()+slack),bottom=std::min(monitor.bottom(),bounds.bottom()+slack);
    const SourceBox padded{static_cast<int>(x),static_cast<int>(y),static_cast<int>(right-x),static_cast<int>(bottom-y)};
    return host_extent_fits(padded)?padded:bounds;
}
// Host allocation is independent of the paragraph/provider boundaries. Start
// with one tight extent per monitor, then partition only when its extent or
// the aggregate redirection-surface area would exceed the existing budget.
// Every paragraph stays intact and gets a fresh stock child in its generation.
inline std::vector<ReadingHostPlan> reading_hosts(const SourceLines& source,const std::vector<ReadingBlock>& paragraphs) {
    const auto area=[](SourceBox box){return std::uint64_t(box.width)*box.height;};
    const auto extent=[&](const std::vector<std::size_t>& ids){
        auto bounds=paragraphs.at(ids.at(0)).bounds;
        for(std::size_t i=1;i<ids.size();++i)bounds=united(bounds,paragraphs.at(ids[i]).bounds);
        return bounds;
    };
    std::vector<ReadingHostPlan> result;
    std::uint64_t base_pixels{};
    for(std::size_t i=0;i<paragraphs.size();++i) {
        const auto& block=paragraphs[i];
        const auto display=source.lines.at(block.lines.at(0)).monitor;
        if(block.bounds.width<1 || block.bounds.height<1 || block.bounds.width>8192 || block.bounds.height>8192 ||
           area(block.bounds)>maximum_reading_host_pixels)throw std::runtime_error("Native paragraph exceeds its host budget.");
        base_pixels+=area(block.bounds);
        auto host=std::find_if(result.begin(),result.end(),[&](const auto& plan){return same_monitor(plan.monitor,display);});
        if(host==result.end())result.push_back({display,block.bounds,{i}});
        else {host->bounds=united(host->bounds,block.bounds);host->paragraphs.push_back(i);}
    }
    if(base_pixels>maximum_reading_host_batch_pixels)throw std::runtime_error("Native paragraph extents exceed their budget.");
    for(;;) {
        std::uint64_t pixels{};std::size_t selected=result.size();std::uint64_t largest{};
        for(std::size_t i=0;i<result.size();++i) {
            const auto& host=result[i];const auto size=area(host.bounds);pixels+=size;
            if(host.bounds.width>8192 || host.bounds.height>8192 || size>maximum_reading_host_pixels) {
                selected=i;largest=UINT64_MAX;
            }else if(largest!=UINT64_MAX && host.paragraphs.size()>1 && size>largest){selected=i;largest=size;}
        }
        if(largest!=UINT64_MAX && pixels<=maximum_reading_host_batch_pixels)break;
        if(selected==result.size() || result[selected].paragraphs.size()<2)throw std::runtime_error("Native reading hosts exceed their budget.");
        auto& original=result[selected];auto ids=original.paragraphs;
        const bool horizontal=original.bounds.width>=original.bounds.height;
        std::stable_sort(ids.begin(),ids.end(),[&](auto a,auto b){
            const auto x=paragraphs[a].bounds,y=paragraphs[b].bounds;
            const auto ca=horizontal?std::int64_t(x.x)*2+x.width:std::int64_t(x.y)*2+x.height;
            const auto cb=horizontal?std::int64_t(y.x)*2+y.width:std::int64_t(y.y)*2+y.height;
            return ca!=cb?ca<cb:a<b;
        });
        const auto half=ids.size()/2;
        std::vector<std::size_t> left(ids.begin(),ids.begin()+half),right(ids.begin()+half,ids.end());
        ReadingHostPlan second{original.monitor,extent(right),std::move(right)};
        original.bounds=extent(left);original.paragraphs=std::move(left);
        result.insert(result.begin()+selected+1,std::move(second));
    }
    return result;
}
} // namespace okuread::reading_fixture
