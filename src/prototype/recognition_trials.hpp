#pragma once
#include "stack_fragments.hpp"
#include <okuread/prototype/orientation.hpp>
#include <map>

namespace okuread::prototype {

// Supplemental Medium reads have a separate budget. Each proposal owns a
// contiguous range of samples. The GPU runner only needs their source and
// frame, and never has to know which evidence can replace the primary read.
class RecognitionTrials {
    using Words = std::vector<Word>;
    enum class Kind { fragments, stack, tracking, inverted, spacing };
    struct Proposal {
        Kind kind;
        size_t begin;
        size_t count{};
        size_t column{};
        std::string hint;
    };
public:
    struct Sample {
        size_t source;
        gpu::Quad frame;
        Words words;
    };
    using Hints = std::map<size_t,std::string>;
    static constexpr size_t max_proposals=32, max_samples_per_proposal=4;

    std::span<const Sample> samples() const { return samples_; }
    void record(size_t index,Words words) { samples_.at(index).words=std::move(words); }

    // Group already verified runs before deciding if a compact retry is
    // needed. All replacements that depend on a retry wait until apply().
    template<class CanJoin>
    static RecognitionTrials prepare(std::span<const gpu::Quad> crops,std::span<Words> readings,
                                     const Hints& hints,size_t available,CanJoin can_join) {
        if(crops.size()!=readings.size())throw std::invalid_argument("Mismatched recognition trials.");
        RecognitionTrials batch;
        std::vector<gpu::Quad> tracked;
        size_t upright{};
        for(size_t i=0;i<crops.size();++i) {
            const auto& q=crops[i];
            const auto& words=readings[i];
            if(tracked.size()<max_tracked_examples && tracking_evidence(q,words)>=3)tracked.push_back(q);
            if(orientation::near_horizontal_right(q.xy) && !words.empty() &&
               std::all_of(words.begin(),words.end(),[](const auto& w){return w.confidence>=trial_policy::upright_word;}))++upright;
        }
        const bool upright_page=upright>=24 && upright*4>=crops.size()*3;
        const auto has_room=[&](size_t slots) {
            return batch.proposals_.size()<max_proposals && batch.samples_.size()+slots<=available;
        };
        batch.columns_=fragmented_stacks(crops,readings);
        for(size_t k=0;k<batch.columns_.size() && has_room(1);++k) {
            const auto& column=batch.columns_[k];
            if(!std::all_of(column.parts.begin(),column.parts.end(),can_join))continue;
            const auto source=column.parts.front();
            batch.start(Kind::fragments).column=k;
            for(int pitch:column_pitches) {
                if(batch.samples_.size()==available)break;
                auto frame=column.frame;
                frame.validWidth=pitch*gpu::StackCells(frame);
                batch.append(source,frame);
            }
        }
        for(size_t i=0;i<crops.size() && has_room(max_samples_per_proposal);++i) {
            const auto& q=crops[i];
            auto& original=readings[i];
            if(auto frame=stack_frame(q)) {
                if(std::any_of(original.begin(),original.end(),[](const Word& w) {
                    return !w.needs_verification && w.confidence>=trial_policy::stack_witness && w.text.size()>=2;
                }))continue;
                const auto hint=hints.find(i);
                batch.stack(i,*frame,hint==hints.end()?std::string{}:hint->second);
            } else if(tracked_style(q,original,tracked)) {
                group_tracked_letters(q,original);
                if(!tracking_evidence(q,original))continue;
                auto narrower=q;
                narrower.validWidth/=2;
                batch.start(Kind::tracking);
                batch.append(i,narrower);
            } else if(try_inverted(q,original,upright_page)) {
                if(auto opposite=reversed_crop(q)) {
                    batch.start(Kind::inverted);
                    batch.append(i,*opposite);
                }
            } else if(!upright_page && try_caption_spacing(q,original)) {
                auto wider=q;
                wider.validWidth=gpu::pack_width;
                batch.start(Kind::spacing);
                batch.append(i,wider);
            }
        }
        return batch;
    }

    template<class Masked,class Reverse>
    void apply(std::span<Words> readings,Masked masked,Reverse reverse) {
        // Single-line retries settle before a column can supersede its parts.
        for(const auto& p:proposals_) {
            auto& sample=samples_[p.begin];
            auto& original=readings[sample.source];
            auto& retry=sample.words;
            if(p.kind==Kind::stack || p.kind==Kind::fragments)continue;
            if(p.kind==Kind::tracking)group_tracked_letters(sample.frame,retry);
            // A masked replacement must not erase an otherwise visible
            // primary word or redirect its later flat fallback.
            if(std::any_of(retry.begin(),retry.end(),masked))continue;
            switch(p.kind) {
            case Kind::spacing:
                if(confirm_caption_spacing(original,retry))original=std::move(retry);
                break;
            case Kind::inverted:
                if(prefer_inverted(original,retry)) {
                    reverse(sample.source,sample.frame);
                    original=std::move(retry);
                }
                break;
            case Kind::tracking:
                if(confirm_tracking(original,retry)) {
                    for(auto& w:retry)w.tracked_letters=true;
                    original=std::move(retry);
                }
                break;
            case Kind::stack:
            case Kind::fragments:break;
            }
        }
        for(const auto& p:proposals_) {
            if(p.kind!=Kind::stack && p.kind!=Kind::fragments)continue;
            auto reading=column_reading(std::span(samples_).subspan(p.begin,p.count),p.hint);
            if(!reading || masked(*reading))continue;
            auto& original=readings[samples_[p.begin].source];
            if(p.kind==Kind::fragments) {
                const auto& column=columns_[p.column];
                if(!column.confirms(reading->text))continue;
                for(auto i:column.parts)readings[i].clear();
            } else {
                if(!prefer_opposite_vertical(original,std::span(&*reading,1)))continue;
                original.clear();
            }
            original.push_back(std::move(*reading));
        }
    }

private:
    static constexpr size_t max_tracked_examples=32;
    static constexpr std::array column_pitches{24,28,32};
    std::vector<Proposal> proposals_;
    std::vector<Sample> samples_;
    std::vector<StackFragments> columns_;

    Proposal& start(Kind kind) {
        return proposals_.emplace_back(Proposal{kind,samples_.size()});
    }
    void append(size_t source,const gpu::Quad& frame) {
        samples_.push_back({source,frame,{}});
        ++proposals_.back().count;
    }
    void stack(size_t source,gpu::Quad frame,std::string hint) {
        const auto ratio=recognition_width(frame)/recognition_height(frame);
        const auto estimate=int(std::round(ratio*1.1F));
        start(Kind::stack).hint=hint;
        const auto sample=[&](int cells,int pitch) {
            frame.validWidth=pitch*cells;
            gpu::SetStackCells(frame,cells);
            append(source,frame);
        };
        for(int n=std::max(trial_policy::minimum_cells,estimate-1);n<=std::min(trial_policy::maximum_cells,estimate+1);++n)sample(n,column_pitches.back());
        const int n=static_cast<int>(hint.size());
        if(n>=trial_policy::minimum_cells && n<=trial_policy::maximum_cells && std::abs(n-estimate)<=2)sample(n,column_pitches.front());
    }
    // A top-down hint may break a tie. It cannot supply a missing reading.
    static std::optional<Word> column_reading(std::span<const Sample> samples,std::string_view hint) {
        std::optional<Word> first,second;
        for(const auto& s:samples)if(auto reading=stack_reading(s.frame,s.words)) {
            if(!first)first=std::move(reading);
            else if(first->text!=reading->text) {
                if(!second)second=std::move(reading);
                else if(second->text!=reading->text)return {}; // Three conflicting readings.
            }
        }
        if(!second || first->text==hint)return first;
        if(second->text==hint)return second;
        return {};
    }
};
}
