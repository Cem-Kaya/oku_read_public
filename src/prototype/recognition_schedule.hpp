#pragma once
#include "analysis_options.hpp"
#include <numeric>

namespace okuread::prototype {
inline constexpr float small_recognizer_height=48.F;
inline bool small_recognition_crop(const gpu::Quad& crop) {
    return recognition_height(crop)<=small_recognizer_height;
}
inline int recognition_bucket(const gpu::Quad& crop) {
    return crop.validWidth<=256?256:crop.validWidth<=512?512:gpu::pack_width;
}

// Positions index the uploaded geometry. Entries in order identify the
// corresponding source windows. A fallback keeps the earlier prefix intact.
struct RecognitionSchedule {
    std::vector<size_t> order;
    std::vector<RecognizerCall> calls;
    std::optional<size_t> spare_small_call;

    // Only the last packed Small call can gain an independent row. An
    // unpacked Medium tail has no slot offsets, so shifting its starts is safe.
    bool append_speculative(size_t source_index,int valid_width) {
        if(!spare_small_call || order.size()!=source_index)return false;
        auto& last=calls.at(*spare_small_call);
        if(!append_independent_row(last,valid_width))return false;
        order.insert(order.begin()+static_cast<std::ptrdiff_t>(last.first+last.count-1),source_index);
        for(size_t i=*spare_small_call+1;i<calls.size();++i)++calls[i].first;
        return true;
    }
};

inline RecognitionSchedule plan_recognition(std::span<const gpu::Quad> crops,
        std::span<const gpu::Quad> model_crops,size_t begin,const RecognitionModes& mode,const PackPolicy& pack_policy) {
    if(begin>crops.size() || crops.size()!=model_crops.size())throw std::invalid_argument("Invalid recognition source range.");
    RecognitionSchedule plan;
    // Match the original stable sorts: the private bucket experiment groups
    // widths first, then Small before Medium within each width.
    struct Route {
        int width;
        bool medium;
        bool operator==(const Route&) const = default;
        bool operator<(const Route& b) const {return width==b.width?medium<b.medium:width<b.width;}
    };
    const auto key=[&](size_t i) {
        return Route{mode.buckets?recognition_bucket(crops[i]):gpu::pack_width,
                     !mode.routed || !small_recognition_crop(crops[i])};
    };
    if(mode.routed || mode.buckets) {
        plan.order.resize(crops.size());
        std::iota(plan.order.begin(),plan.order.end(),size_t{});
        std::stable_sort(plan.order.begin()+begin,plan.order.end(),[&](size_t a,size_t b){return key(a)<key(b);});
    }
    const auto source=[&](size_t i){return plan.order.empty()?i:plan.order[i];};
    std::vector<int> valid_widths(crops.size());
    for(size_t i=begin;i<crops.size();++i)valid_widths[i]=model_crops[source(i)].validWidth;
    for(size_t run=begin;run<crops.size();) {
        const auto route=key(source(run));
        size_t end=run+1;
        while(end<crops.size() && key(source(end))==route)++end;
        const bool dense_run=pack_policy.dense_crops && end-run>=static_cast<size_t>(pack_policy.dense_crops);
        const bool small_run=!route.medium;
        const auto labels=mode.packed && small_run && pack_policy.compact_labels
            ?label_packing(std::span(valid_widths).subspan(run,end-run)):LabelPacking{};
        const bool pack_run=mode.packed && (pack_policy.medium || (small_run && (dense_run || labels.columns || pack_policy.small_runs)));
        const int row_columns=dense_run?gpu::pack_width:labels.columns?labels.columns:pack_policy.row_columns;
        const int gap=labels.columns?labels.gap:std::max(0,pack_policy.gap);
        // A run that must not share rows still uses the packed form with one
        // crop per row. The pixels are the same, but its calls can be queued
        // together and a refresh reuses single labels instead of whole calls.
        const bool alone=!pack_run && small_run && mode.reuse_regions && mode.packed && route.width==gpu::pack_width;
        auto part=plan_recognizer_calls(valid_widths,run,end,pack_run || alone,gap,mode.buckets?32:gpu::recognition_batch,
            route.width,pack_policy.row_crops,row_columns,alone?run:std::dynamic_extent);
        plan.calls.insert(plan.calls.end(),part.begin(),part.end());
        // Only an unpacked Medium tail can move without rewriting slot.crop.
        if(small_run && pack_run && !pack_policy.medium && !mode.buckets)
            plan.spare_small_call=plan.calls.size()-1;
        run=end;
    }
    return plan;
}
}
