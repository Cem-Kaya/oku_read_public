#pragma once
#include "candidate_geometry.hpp"
#include "recognition_words.hpp"

namespace okuread::prototype {

// The primary check affects fallback eligibility. Check the complete set
// again after fallback so fresh readings obey the same painting veto.
inline void veto_unsupported_geometry(std::span<Word> words,std::span<const std::array<float,8>> unsupported) {
    if(unsupported.empty())return;
    for(auto& word:words) {
        if(std::any_of(unsupported.begin(),unsupported.end(),[&](const std::array<float,8>& block){
            return quad_intersection(word.quad.data(),block.data())>0;}))
            word.geometry_valid=false;
    }
}

namespace flat_retry {
inline constexpr float line_overlap=.85F, reversed_cosine=-.98F;
inline constexpr float label_height=48.F, title_ratio=2.F, tall_height=64.F, source_overlap=.8F;
inline constexpr double ordinary_coverage=.55, tall_coverage=.85, piece_coverage=.25;

// Another observation of an inverted line must sample the chosen direction.
inline bool same_reversed_line(const gpu::Quad& flat,const gpu::Quad& other) {
    const auto box=bounds(flat.xy),original=bounds(other.xy);
    if(intersection(original,box)<line_overlap*std::max(area(original),area(box)))return false;
    // Two fits of one line can differ by a degree or two. Its neighbour on a
    // tilted card shares the upright bounds, but hardly any of the frame.
    if(quad_intersection(flat.xy,other.xy)<.5F*std::max(quad_area(flat.xy),quad_area(other.xy)))return false;
    const auto& a=flat.xy;
    const auto& b=other.xy;
    const float dot=(a[2]-a[0])*(b[2]-b[0])+(a[3]-a[1])*(b[3]-b[1]);
    return dot<=reversed_cosine*width(flat)*width(other);
}

inline bool needed(const Candidate& flat,std::span<const Word> words,std::span<const Box> retry_sources) {
    if(!flat.recognition_retry)return false;
    // Partial readings can cover the band but still miss the whole word.
    if(flat.fragment_retry)return true;
    const auto box=bounds(flat.quad.xy);
    const auto band_height=height(flat.quad);
    double covered{};
    for(const auto& word:words) {
        if(!verified_reading(word.confidence,word.needs_verification) || !word.geometry_valid)continue;
        const auto word_box=bounds(word.quad.data());
        // A large title overlapping a short label does not account for it.
        if(band_height<=label_height && word_box.bottom-word_box.top>title_ratio*band_height)continue;
        covered+=intersection(box,word_box);
    }
    const double required=band_height>=tall_height?tall_coverage:ordinary_coverage;
    if(covered<area(box)*required)return true;
    // A merged line may hide a missing tile. Text alone counts for this
    // local check, even when the tile could not qualify its painting geometry.
    return std::any_of(retry_sources.begin(),retry_sources.end(),[&](Box piece) {
        if(area(piece)<=0 || intersection(piece,box)<source_overlap*area(piece))return false;
        double read{};
        for(const auto& word:words)
            if(verified_reading(word.confidence,word.needs_verification))
                read+=intersection(piece,bounds(word.quad.data()));
        return read<area(piece)*piece_coverage;
    });
}
}

inline constexpr unsigned horizontal_cuts=seam_cut_top | seam_cut_bottom;
inline unsigned horizontal_tile_cut(const Candidate& crop) {
    if(!crop.seam_group || crop.seam_window || !crop.clipped)return 0;
    const unsigned cut=crop.cut & horizontal_cuts;
    return cut==seam_cut_top || cut==seam_cut_bottom?cut:0;
}
inline bool opposing_tile_cuts(const Candidate& joined,const Candidate& split) {
    const auto cut=horizontal_tile_cut(joined);
    return cut && split.seam_group==joined.seam_group && horizontal_tile_cut(split)==(cut ^ horizontal_cuts);
}

// A verified whole line replaces its flat copies and the painting veto
// from a refused tile cut. Rebuild the spatial index after all erasures.
inline void prune_replaced_fallbacks(std::vector<Candidate>& flat,Index& index,
        std::vector<std::array<float,8>>& unsupported,std::span<const std::array<float,8>> cut_unsupported,
        std::span<const std::vector<gpu::Quad>> choices,const std::vector<bool>& use_window) {
    constexpr float replaced_fraction=.8F;
    for(size_t group=0;group<choices.size();++group) {
        if(!use_window.at(group))continue;
        const auto& frames=choices[group];
        std::erase_if(flat,[&](const Candidate& c) {
            return seam_window_replaced(c.quad,c.clipped?c.cut:0,frames);
        });
        std::erase_if(unsupported,[&](const std::array<float,8>& block) {
            const float block_area=quad_area(block.data());
            if(block_area<=0 || std::find(cut_unsupported.begin(),cut_unsupported.end(),block)==cut_unsupported.end())return false;
            return std::any_of(frames.begin(),frames.end(),[&](const gpu::Quad& frame) {
                return quad_intersection(block.data(),frame.xy)>=replaced_fraction*block_area;
            });
        });
    }
    index=Index{};
    for(size_t i=0;i<flat.size();++i)index.add(bounds(flat[i].quad.xy),i);
}

// Consume the index. Positions stay valid through both passes, then the
// final erase invalidates them and no subsequent stage can reuse them.
inline void suppress_duplicate_words(std::vector<Word>& words,std::span<const Candidate> candidates,
                                     Index word_index) {
    // Resolve clipped detector duplicates before source fitting/export can
    // let the fragment claim the complete word's screen position. Use fresh
    // metadata only; no retained text, image readback or confidence promotion.
    for(auto& fragment:words) {
        if(fragment.text.empty() || fragment.text.size()>2 || fragment.line>=candidates.size() || !candidates[fragment.line].clipped)continue;
        const auto& crop=candidates[fragment.line];
        for(const auto i:word_index.nearby(bounds(crop.quad.xy))) {
            const auto& whole=words[i];
            if(whole.line>=candidates.size() || candidates[whole.line].edge)continue;
            if(clipped_fragment_of_word(fragment,crop.quad,true,whole,candidates[whole.line].quad,false,crop.cut)) {
                fragment.text.clear();break;
            }
        }
    }
    // The selected tile arm may contain both a fused word from one half of
    // the line and the same text with its gap from the other half.
    for(auto& joined:words) {
        if(joined.text.size()<4 || joined.line>=candidates.size())continue;
        const auto& crop=candidates[joined.line];
        if(!horizontal_tile_cut(crop))continue;
        const auto nearby=word_index.nearby(bounds(joined.quad.data()));
        for(const auto first_index:nearby) {
            const auto& first=words[first_index];
            if(first.line==joined.line || first.line>=candidates.size() || first.text.size()<2 ||
               first.text.size()+2>joined.text.size() || !joined.text.starts_with(first.text))continue;
            const auto& split=candidates[first.line];
            if(!opposing_tile_cuts(crop,split))continue;
            if(std::any_of(nearby.begin(),nearby.end(),[&](size_t second_index) {
                const auto& second=words[second_index];
                return second.line==first.line && joined_seam_duplicate(joined,first,second);
            })) {
                joined.text.clear();
                break;
            }
        }
    }
    std::erase_if(words,[](const Word& word){return word.text.empty();});
}
}
